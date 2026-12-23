// node --test studio/web/
import test from "node:test";
import assert from "node:assert/strict";
import { detectStars, ettr, histPercentile, sharpness, rgbaToGray, histNv12, waveNv12, histRgba, validateJob, jobSeconds, jobBytes, hdrOffsets, fmtDuration, fmtBytes, EASE, parentPath, joinPath, safeName, renderName, FALSE_COLOR, SHOT_S, BYTES_PER_SHOT } from "./logic.js";

const W = 32, H = 32;
const checker = (cell) => Uint8Array.from({ length: W * H }, (_, i) => (((i % W) / cell | 0) + ((i / W | 0) / cell | 0)) % 2 ? 230 : 20);
const boxBlur = (g) => g.map((v, i) => { // 3x3 mean, edges kept
  const x = i % W, y = (i / W) | 0;
  if (!x || !y || x === W - 1 || y === H - 1) return v;
  let s = 0;
  for (let dy = -1; dy <= 1; dy++) for (let dx = -1; dx <= 1; dx++) s += g[i + dy * W + dx];
  return s / 9;
});

test("sharpness: flat is 0, detail beats its blur, ROI limits the area", () => {
  assert.equal(sharpness(new Uint8Array(W * H).fill(90), W, H), 0);
  const sharp = checker(4), soft = boxBlur(boxBlur(sharp));
  assert.ok(sharpness(sharp, W, H) > 2 * sharpness(soft, W, H));
  const half = new Uint8Array(W * H).fill(50);
  half.set(sharp.subarray(0, W * 16)); // detail only in the top half
  assert.equal(sharpness(half, W, H, [0, 20, W, H]), 0);
  assert.ok(sharpness(half, W, H, [0, 0, W, 14]) > 0);
});

test("rgbaToGray uses BT.601 weights", () => {
  assert.deepEqual([...rgbaToGray(Uint8Array.from([255, 0, 0, 255, 0, 255, 0, 255, 255, 255, 255, 255]))], [76, 149, 255]);
});

test("histNv12: grey and saturated pixels land in the right bins", () => {
  const y = new Uint8Array(4).fill(200), uv = Uint8Array.from([128, 128]); // 2x2 neutral 200
  const h = histNv12(y, uv, 2, 2, 1);
  assert.equal(h.n, 4);
  assert.equal(h.r[50], 4); assert.equal(h.g[50], 4); assert.equal(h.b[50], 4);
  assert.equal(h.hi, 4);
  const red = histNv12(new Uint8Array(4).fill(76), Uint8Array.from([85, 255]), 2, 2, 2); // ~pure red, one sample
  assert.equal(red.n, 1);
  assert.ok(red.r[63] === 1 && red.g[0] === 1 && red.b[0] === 1, "clamped to 0..255");
});

test("histRgba counts shadows, mids, highlights", () => {
  const h = histRgba(Uint8Array.from([0, 0, 0, 255, 128, 128, 128, 255, 255, 255, 255, 255]));
  assert.deepEqual([h.lo, h.mid, h.hi, h.n], [1, 1, 1, 3]);
});

test("validateJob accepts the contract examples and refuses bad input", () => {
  assert.equal(validateJob({ type: "stack", frames: 10, step: 40, settle_ms: 300, return: true }), null);
  assert.equal(validateJob({ type: "pull", from: 0, to: 800, duration_s: 5, ease: "inout" }), null);
  assert.equal(validateJob({ type: "interval", every_s: 10, frames: 100, bulb_s: null }), null);
  assert.match(validateJob({ type: "stack", frames: 1, step: 40, settle_ms: 300 }), /Frames/);
  assert.equal(validateJob({ type: "hdr", ev: [-2, 0, 2] }), null);
  assert.match(validateJob({ type: "hdr", ev: hdrOffsets(9, 2) }), /Offsets/);
  assert.deepEqual(hdrOffsets(5, 1), [-2, -1, 0, 1, 2]);
  assert.equal(jobBytes({ type: "hdr", ev: [0, 1, 2] }), 3 * BYTES_PER_SHOT);
  assert.match(validateJob({ type: "stack", frames: 5, step: 0, settle_ms: 300 }), /step/);
  assert.match(validateJob({ type: "stack", frames: 5.5, step: 10, settle_ms: 300 }), /Frames/);
  assert.match(validateJob({ type: "pull", from: 10, to: 10, duration_s: 5 }), /same/);
  assert.match(validateJob({ type: "pull", from: 0, to: 10, duration_s: NaN }), /Duration/);
  assert.match(validateJob({ type: "interval", every_s: 30, frames: 10, bulb_s: 30 }), /bulb/);
  assert.equal(validateJob({ type: "interval", every_s: 35, frames: 10, bulb_s: 30 }), null);
  const ramp = (o, r) => validateJob({ type: "interval", every_s: 10, frames: 10, bulb_s: null, ...o, ramp: { shutter_max_s: 6, iso_max: 3200, ...r } });
  assert.equal(ramp(), null);
  assert.equal(ramp({}, { shutter_max_s: null }), null);
  assert.match(ramp({}, { shutter_max_s: 6.5 }), /Longest shutter/);
  assert.match(ramp({ every_s: 60 }, { shutter_max_s: 40 }), /Longest shutter/);
  assert.match(ramp({ every_s: 4 }, { shutter_max_s: null }), /interval/);
  assert.match(ramp({ bulb_s: 2 }), /bulb/);
  assert.match(ramp({}, { iso_max: null }), /ISO/);
  assert.match(validateJob({ type: "hdr" }), /Frames/);
  assert.match(validateJob({ type: "bracket" }), /Unknown/);
});

test("job time and space estimates", () => {
  assert.equal(jobSeconds({ type: "stack", frames: 10, settle_ms: 500 }), 10 * (SHOT_S + 0.5));
  assert.equal(jobSeconds({ type: "pull", duration_s: 3.5 }), 3.5);
  assert.equal(jobSeconds({ type: "interval", every_s: 5, frames: 120, bulb_s: null }), 119 * 5 + SHOT_S);
  assert.equal(jobSeconds({ type: "interval", every_s: 60, frames: 3, bulb_s: 45 }), 165);
  assert.equal(jobBytes({ type: "interval", frames: 100 }), 100 * BYTES_PER_SHOT);
  assert.equal(jobBytes({ type: "pull", from: 0, to: 1 }), 0);
});

test("formatting", () => {
  assert.equal(fmtDuration(600), "10m 00s");
  assert.equal(fmtDuration(42.4), "42s");
  assert.equal(fmtDuration(3 * 3600 + 5 * 60 + 9), "3h 05m");
  assert.equal(fmtBytes(3.1e9), "3.1 GB");
  assert.equal(fmtBytes(28.6e6), "29 MB");
  assert.equal(fmtBytes(null), "—");
  assert.equal(fmtBytes(16620), "16.6 KB");
  assert.equal(fmtBytes(760), "760 B");
});

test("easing ends at 0 and 1, inout is symmetric", () => {
  for (const f of Object.values(EASE)) { assert.equal(f(0), 0); assert.equal(f(1), 1); }
  assert.equal(EASE.inout(0.5), 0.5);
  assert.ok(Math.abs(EASE.inout(0.2) + EASE.inout(0.8) - 1) < 1e-12);
});

test("camera paths", () => {
  assert.equal(parentPath("C:\\DCIM\\101_2611\\IMGP4425.DNG"), "C:\\DCIM\\101_2611");
  assert.equal(parentPath("C:\\DCIM"), "C:\\");
  assert.equal(parentPath("C:\\DCIM\\"), "C:\\");
  assert.equal(joinPath("C:\\", "DCIM"), "C:\\DCIM");
  assert.equal(joinPath("C:\\DCIM", "X.JPG"), "C:\\DCIM\\X.JPG");
});

test("false colour bands are ordered and end open", () => {
  const tops = FALSE_COLOR.map((b) => b[0]);
  assert.deepEqual(tops, [...tops].sort((a, b) => a - b));
  assert.equal(tops.at(-1), Infinity);
});

import { MD_MODES, mdPosition, framingKeys, fmtFraming, FRAMING_STEPS_PER_PX, FRAMING_MAX_STEPS } from "./logic.js";

test("mode dial: SW_md indexes, and /api/exposure modes map back", () => {
  const idx = Object.fromEntries(MD_MODES);
  assert.deepEqual([idx.P, idx.Sv, idx.Tv, idx.Av, idx.TAv, idx.M, idx.B, idx.AUTO, idx.U1, idx.U5], [1, 2, 3, 4, 5, 6, 7, 0, 9, 13]);
  assert.equal(new Set(MD_MODES.map(([, i]) => i)).size, MD_MODES.length);
  for (const [m, i] of MD_MODES) assert.equal(MD_MODES[mdPosition(m)][1], i);
  assert.equal(mdPosition("Bulb"), -1);
  assert.equal(mdPosition(null), -1);
});

test("framing: offset -> arrow presses, rounded, capped, x first", () => {
  const px = 1 / FRAMING_STEPS_PER_PX;
  assert.deepEqual(framingKeys(0, 0), []);
  assert.deepEqual(framingKeys(px * 0.4, -px * 0.4), []); // under half a step
  assert.deepEqual(framingKeys(2 * px, -px), ["right", "right", "up"]);
  assert.deepEqual(framingKeys(-px, 3 * px), ["left", "down", "down", "down"]);
  assert.equal(framingKeys(1e6, -1e6).length, 2 * FRAMING_MAX_STEPS);
  assert.equal(fmtFraming(0, 0), "0");
  assert.equal(fmtFraming(-16, -1), "↑1 ←16");
  assert.equal(fmtFraming(2, 3), "↓3 →2");
});

test("waveNv12: counts luma per column band, every step-th row", () => {
  const w = 8, h = 8, y = new Uint8Array(w * h).fill(10);
  for (let r = 0; r < h; r++) y[r * w + 7] = 200;
  const c = waveNv12(y, w, h, 4, 4); // rows 0 and 4, 2 px per band
  assert.equal(c[10 * 4 + 0], 4);
  assert.equal(c[10 * 4 + 3], 2);
  assert.equal(c[200 * 4 + 3], 2);
  assert.equal(c.reduce((a, b) => a + b), 2 * w);
});

import { statusScreen } from "./logic.js";
test("statusScreen formats and dashes unknowns", () => {
  assert.deepEqual(statusScreen(), { mode: "—", shutter: "—", aperture: "—", iso: "—", ev: "—", batt: "—", gui: "—", shots: "—", af: "—", wb: "—", ci: "—", drive: "—", meter: "—", temp: "—" });
  const r = statusScreen({ mode: "Av", shutter: "1/30", aperture: "F2.8", iso: "1600", ev: "0.7" }, { battery: 80, sd_free: 12.3e9, gui_mode: 1, gui_mode_name: "StatusScreen" });
  assert.deepEqual([r.ev, r.batt, r.gui, r.shots], ["+0.7", "80%", "StatusScreen (1)", "≈439"]);
  assert.equal(statusScreen({ af_mode: "AF-S", af_area: "Auto" }).af, "AF-S · Auto");
  assert.equal(statusScreen({}, { temps: [{ id: 0, name: "Cis", c: 41.6, ad: 552, level: "ok" }] }).temp, "42° n/a n/a");
});

import { tempChip } from "./logic.js";
test("tempChip: worst level first, then hottest; n/a for AD 0; dash before the first read", () => {
  const t = (id, name, c, level) => ({ id, name, c, ad: 500, level });
  assert.deepEqual(tempChip(null), { text: "—", values: "—", level: null, rows: [] });
  const r = tempChip([t(0, "Cis", 61.2, "warn"), t(1, "Ccd", 70, null), t(4, "Wifi", 64, "ok"), t(5, "Sd1", 62, "ok")]);
  assert.deepEqual([r.text, r.level, r.name], ["S 61° B n/a SD 62°", "warn", "Cis"]); // worst level wins; Ccd is not monitored
  assert.deepEqual(r.rows[0], { name: "Cis", c: "61.2", ad: "500", level: "warn" });
  assert.equal(tempChip([t(0, "Cis", 40, "ok"), t(2, "M100", 66, "stop")]).level, "stop");
  const emu = tempChip([0, 1, 2].map((id) => ({ id, name: "x", c: null, ad: 0, level: null })));
  assert.deepEqual([emu.text, emu.level, emu.rows[0].c], ["n/a", null, "n/a"]);
});

import { vectorscopeNv12, vecPos, paradeNv12, focusCells, pushHist } from "./logic.js";
test("vectorscope: neutral grey in the centre, a colour where its Cb/Cr say", () => {
  const w = 8, h = 8, uv = new Uint8Array(w * h / 2).fill(128);
  assert.equal(vectorscopeNv12(uv, w, h, 128, 1)[63 * 128 + 64], 16);
  for (let i = 0; i < uv.length; i += 2) { uv[i] = 90; uv[i + 1] = 240; }
  assert.equal(vectorscopeNv12(uv, w, h, 128, 1)[(127 - 120) * 128 + 45], 16);
  assert.deepEqual(vecPos(0, 0), [0.5, 0.5]);
});
test("parade: mid grey fills one level per channel", () => {
  const w = 16, h = 8, y = new Uint8Array(w * h).fill(100), uv = new Uint8Array(w * h / 2).fill(128);
  const p = paradeNv12(y, uv, w, h, 4, 1);
  for (const c of "rgb") assert.equal(p[c][100 * 4 + 1], 8 * 2);
});
test("focusCells finds the textured cell; pushHist trims", () => {
  const w = 60, h = 40, y = new Uint8Array(w * h).fill(100);
  for (let r = 0; r < 10; r++) for (let x = 40; x < 50; x++) y[(r + 20) * w + x] = (x + r) & 1 ? 255 : 0;
  const f = focusCells(y, w, h, 6, 4);
  assert.equal(f.best, 2 * 6 + 4);
  assert.ok(f.global > 0);
  const hst = [];
  for (const t of [0, 4000, 9000]) pushHist(hst, t, 1, 8000);
  assert.deepEqual(hst.map((p) => p[0]), [4000, 9000]);
});
import { srgbToLin, evFromGrey, screenToSource, spotSample, aspectRect, parseCube } from "./logic.js";
test("spot meter: middle grey is 0 EV, one stop is +-1, flip and loupe map like the shader", () => {
  const g = 0.4614; // sRGB code of 18% linear
  assert.ok(Math.abs(evFromGrey(g)) < 0.01);
  assert.ok(Math.abs(evFromGrey(0.634) - 1) < 0.01); // 36% linear
  assert.deepEqual(screenToSource(0.25, 0.5, true, 1, [0.5, 0.5]), [0.75, 0.5]);
  assert.deepEqual(screenToSource(0.5, 0.5, false, 2, [0.3, 0.6]), [0.3, 0.6]);
  const w = 4, h = 4, y = new Uint8Array(16).fill(128), uv = new Uint8Array(8).fill(128);
  const s = spotSample(y, uv, w, h, 0.5, 0.5, 1);
  assert.deepEqual([s.r, s.g, s.b], [128, 128, 128]);
  assert.ok(Math.abs(s.luma - 128 / 255) < 1e-9);
});
test("aspect masks keep the right area", () => {
  assert.equal(aspectRect("none"), null);
  const [x, y, w, h] = aspectRect("1:1");
  assert.ok(Math.abs(w - 1 / 1.5) < 1e-9 && h === 1 && Math.abs(x - (1 - w) / 2) < 1e-9 && y === 0);
  const r = aspectRect("2.39:1");
  assert.ok(Math.abs(r[3] - 1.5 / 2.39) < 1e-9 && r[2] === 1);
});
test("parseCube: size, order, domain, errors", () => {
  const rows = [];
  for (let b = 0; b < 2; b++) for (let g = 0; g < 2; g++) for (let r = 0; r < 2; r++) rows.push(`${r} ${g} ${b}`);
  const c = parseCube(`# x\nTITLE "t"\nLUT_3D_SIZE 2\n${rows.join("\n")}\n`);
  assert.equal(c.size, 2); assert.equal(c.title, "t");
  assert.deepEqual([...c.data.slice(3, 6)], [1, 0, 0]); // second row: red fastest
  const d = parseCube(`LUT_3D_SIZE 2\nDOMAIN_MAX 2 2 2\n${rows.map((r) => r.split(" ").map((v) => v * 2).join(" ")).join("\n")}`);
  assert.equal(d.data[21], 1);
  assert.throws(() => parseCube("LUT_3D_SIZE 2\n0 0 0"), /rows/);
  assert.throws(() => parseCube("LUT_1D_SIZE 4\n"), /1D/);
  for (const n of [17, 33, 65]) assert.equal(parseCube(`LUT_3D_SIZE ${n}\n` + "0 0 0\n".repeat(n ** 3)).data.length, n ** 3 * 3);
});
import { roiGrid, motionScore, bgAdapt, trapScore, trapThreshold, trapFire, avgPush, lightenPush, ratingFilter, galleryFilter, zoomPan, panClamp, nv12ToRgba } from "./logic.js";
test("trap detector: still scene scores 0, a moving block and a flash score, noise below the threshold does not", () => {
  const w = 96, h = 64, roi = [0.25, 0.25, 0.75, 0.75], plane = (fn) => Uint8Array.from({ length: w * h }, (_, i) => fn(i % w, (i / w) | 0));
  const bg = roiGrid(plane(() => 60), w, h, roi, 16);
  assert.deepEqual([bg.gw, bg.gh], [16, 10]); // 48x32 px in 3 px blocks
  assert.equal(trapScore(motionScore(roiGrid(plane(() => 60), w, h, roi, 16).g, bg.g), false), 0);
  const noisy = motionScore(roiGrid(plane((x, y) => 60 + ((x * 7 + y * 13) % 9) - 4), w, h, roi, 16).g, bg.g);
  assert.equal(noisy.frac, 0); // +-4 levels of noise stay under noise = 10
  const blob = motionScore(roiGrid(plane((x, y) => (x >= 39 && x < 51 && y >= 25 && y < 37 ? 200 : 60)), w, h, roi, 16).g, bg.g);
  assert.ok(Math.abs(blob.frac - 16 / 160) < 1e-9, `${blob.frac}`); // a 12x12 px block on the block grid = 4x4 cells of 160
  assert.ok(trapScore(blob, false) > trapThreshold(80));
  const flash = motionScore(roiGrid(plane(() => 111), w, h, roi, 16).g, bg.g);
  assert.ok(Math.abs(trapScore(flash, true) - 20) < 1e-9); // +51 levels = 20 % of full scale
  assert.equal(trapScore(motionScore(bg.g, roiGrid(plane(() => 111), w, h, roi, 16).g), true), 0); // darker: no lightning
  const b = Float32Array.of(0, 100);
  assert.deepEqual([...bgAdapt(b, Float32Array.of(100, 100), 0.1)], [10, 100]);
  assert.deepEqual([trapThreshold(0), trapThreshold(80), trapThreshold(100)].map((x) => +x.toFixed(6)), [25, 1, 0]);
});

test("trapFire: only armed, idle, under the shot limit, over the threshold and after the cooldown", () => {
  const t = { armed: true, busy: false, shots: 0, max: 10, last: -Infinity, cooldown: 3000, thr: 2 };
  assert.equal(trapFire(t, 3, 0), true);
  assert.equal(trapFire({ ...t, armed: false }, 3, 0), false);
  assert.equal(trapFire({ ...t, busy: true }, 3, 0), false);
  assert.equal(trapFire({ ...t, shots: 10 }, 3, 0), false);
  assert.equal(trapFire(t, 1.9, 0), false);
  assert.equal(trapFire({ ...t, thr: 0 }, 0, 0), false); // sensitivity 100 still needs some change
  assert.equal(trapFire({ ...t, last: 1000 }, 3, 3999), false);
  assert.equal(trapFire({ ...t, last: 1000 }, 3, 4000), true);
});

test("avgPush: box mean of the last n frames, exponential mean, restart on size change", () => {
  const a = {}, f = (v) => Uint8Array.of(v, v);
  assert.deepEqual([...avgPush(a, f(10), 3)], [10, 10]);
  avgPush(a, f(20), 3);
  assert.deepEqual([...avgPush(a, f(60), 3)], [30, 30]);
  assert.deepEqual([...avgPush(a, f(100), 3)], [60, 60]); // 10 dropped out
  assert.deepEqual([...avgPush(a, f(0), 2)], [50, 50]); // a smaller n drops the oldest
  assert.deepEqual([...avgPush(a, Uint8Array.of(7, 7, 7), 2)], [7, 7, 7]);
  const e = {};
  avgPush(e, f(0), 3, true);
  assert.deepEqual([...avgPush(e, f(100), 3, true)], [50, 50]); // k = 2 / (3 + 1)
  assert.deepEqual([...avgPush(e, f(100), 3, true)], [75, 75]);
});

test("nv12ToRgba: neutral chroma gives grey, Cr pushes red", () => {
  const nv = Uint8Array.of(100, 100, 100, 100, 128, 128); // 2x2
  assert.deepEqual([...nv12ToRgba(nv, 2, 2).slice(0, 4)], [100, 100, 100, 255]);
  const red = nv12ToRgba(Uint8Array.of(100, 100, 100, 100, 128, 200), 2, 2);
  assert.ok(red[0] > 190 && red[1] < 60 && red[2] === 100);
});

// ---- astro focus aid and ETTR ----
function sky(stars, w = 200, h = 120) { // dark sky level 20, deterministic +-1 noise, Gaussian stars [x, y, sigma, amp]
  const y = new Uint8Array(w * h);
  for (let i = 0; i < y.length; i++) y[i] = 20 + ((i * 2654435761 >>> 28) % 3) - 1;
  for (const [sx, sy, sg, a] of stars) for (let r = 0; r < h; r++) for (let x = 0; x < w; x++) y[r * w + x] += a * Math.exp(-((x - sx) ** 2 + (r - sy) ** 2) / (2 * sg * sg));
  return y;
}
test("detectStars: Gaussian sigma gives FWHM 2.355 sigma and HFR 1.25 sigma", () => {
  for (const sg of [1.5, 2, 3]) {
    const st = detectStars(sky([[50.3, 40.6, sg, 150], [120, 70, sg, 100]]), 200, 120);
    assert.equal(st.length, 2);
    for (const s of st) {
      assert.ok(Math.abs(s.fwhm - 2.355 * sg) < 0.2 * 2.355 * sg, `fwhm ${s.fwhm} sigma ${sg}`);
      assert.ok(Math.abs(s.hfr - 1.2533 * sg) < 0.2 * 1.2533 * sg, `hfr ${s.hfr} sigma ${sg}`);
    }
    assert.ok(Math.abs(st[0].x - 50.3) < 0.3 && Math.abs(st[0].y - 40.6) < 0.3);
  }
});
test("detectStars: empty dark frame, hot pixel and the cap", () => {
  assert.equal(detectStars(sky([])).length, 0);
  const hot = sky([]); hot[60 * 200 + 100] = 255;
  assert.equal(detectStars(hot).length, 0);
  const many = Array.from({ length: 50 }, (_, i) => [15 + (i % 10) * 18, 15 + (i / 10 | 0) * 20, 2, 120]);
  assert.equal(detectStars(sky(many), 200, 120, { max: 30 }).length, 30);
});
test("ettr: headroom and clipped share", () => {
  const e = ettr(new Uint8Array(1000).fill(128));
  assert.equal(e.clipped, 0); assert.ok(Math.abs(e.ev - 2.15) < 0.05, `ev ${e.ev}`); // sRGB 128 = 21.6% linear, 250 = 95.6%: 2.15 EV
  const c = ettr(Uint8Array.from({ length: 1000 }, (_, i) => (i < 20 ? 255 : 100)));
  assert.equal(c.clipped, 0.02); assert.ok(c.ev <= 0.01);
  assert.equal(histPercentile([0, 5, 5], 0.5), 1);
});
test("Art-Director overlay maths: clean, transform, contain, drag, wheel", async () => {
  const { adClean, adTransform, containRect, adDrag, adWheel, AD_DEFAULTS } = await import("./logic.js");
  assert.deepEqual(adClean(null), AD_DEFAULTS);
  const c = adClean({ on: true, opacity: 9, scale: -1, x: "a", rot: 400, src: "file", name: "g.svg" });
  assert.deepEqual([c.on, c.opacity, c.scale, c.x, c.rot, c.src], [true, 1, 0.1, 0, 180, "file"]);
  assert.equal(adTransform({ x: 5, y: -2, rot: 10, scale: 1.5 }), "translate(5%,-2%) rotate(10deg) scale(1.5)");
  assert.deepEqual(containRect(300, 200, 1, 1), [50, 0, 200, 200]);
  assert.deepEqual(containRect(300, 200, 3, 1), [0, 50, 300, 100]);
  assert.deepEqual(containRect(300, 200, 0, 0), [0, 0, 300, 200]);
  const d = adDrag({ x: 0, y: 0 }, 30, -20, 300, 200);
  assert.deepEqual([d.x, d.y], [10, -10]);
  assert.ok(adWheel({ scale: 1 }, -100).scale > 1 && adWheel({ scale: 1 }, 100).scale < 1);
  assert.equal(adWheel({ scale: 5 }, -1e5).scale, 5);
});

test("roiToSource and viewTransform follow flip and loupe like screenToSource", async () => {
  const { roiToSource, viewTransform } = await import("./logic.js");
  const close = (a, b) => a.forEach((v, i) => assert.ok(Math.abs(v - b[i]) < 1e-9, `${a} vs ${b}`));
  close(roiToSource([0.2, 0.3, 0.4, 0.5], false, 1, [0.5, 0.5]), [0.2, 0.3, 0.4, 0.5]);
  close(roiToSource([0.2, 0.3, 0.4, 0.5], true, 1, [0.5, 0.5]), [0.6, 0.3, 0.8, 0.5]); // mirrored: min/max swap back
  close(roiToSource([0.25, 0.25, 0.75, 0.75], false, 2, [0.25, 0.25]), [0.125, 0.125, 0.375, 0.375]);
  close(roiToSource([0, 0, 1, 1], false, 2, [0.25, 0.25]), [0, 0, 0.5, 0.5]);
  assert.equal(viewTransform(false, 1, [0.5, 0.5]), "translate(0%,0%) scale(1)");
  assert.equal(viewTransform(true, 2, [0.25, 0.25]), "translate(100%,0) scale(-1,1) translate(0%,0%) scale(2)");
});

test("lightenPush: per-pixel luma max, chroma follows the brighter block, restart on reset", () => {
  const a = {}, f = (y, u, v) => new Uint8Array([y, y, y, y, u, v]); // 2x2 NV12
  assert.deepEqual([...lightenPush(a, f(10, 1, 2), 2, 2)], [10, 10, 10, 10, 1, 2]);
  assert.deepEqual([...lightenPush(a, f(5, 7, 8), 2, 2)], [10, 10, 10, 10, 1, 2]);
  assert.deepEqual([...lightenPush(a, new Uint8Array([20, 3, 3, 3, 9, 9]), 2, 2)], [20, 10, 10, 10, 9, 9]);
  for (const k of Object.keys(a)) delete a[k];
  assert.deepEqual([...lightenPush(a, f(1, 4, 4), 2, 2)], [1, 1, 1, 1, 4, 4]);
});

test("ratingFilter: all, picked, rejected, hide rejects, at least N stars", () => {
  const p = { rating: 3, pick: true }, x = { rating: 5, pick: false };
  assert.deepEqual(["all", "picked", "rejected", "hide", "s3", "s4"].map((m) => [p, x, undefined].map((r) => ratingFilter(m, r))),
    [[true, true, true], [true, false, false], [false, true, false], [true, false, true], [true, true, false], [false, true, false]]);
});
test("galleryFilter: stars, colour, pick and text all have to match", () => {
  const r = { rating: 4, pick: true, color: "red", note: "Hero shot", comments: [{ text: "needs more light" }] };
  const f = (o, x = r, n = "IMGP0001.PEF") => galleryFilter(o, x, n);
  assert.deepEqual([f({}), f({ mode: "s4", color: "red", text: "HERO" }), f({ mode: "s5" }), f({ color: "blue" }), f({ color: "none" }), f({ color: "none" }, {})],
    [true, true, false, false, false, true]);
  assert.deepEqual([f({ text: "more light" }), f({ text: "imgp0001" }), f({ text: "nope" }), f({ text: "x" }, {}, "")], [true, true, false, false]);
});
test("zoomPan: the point under the cursor stays, never leaves the pane, 1x resets the offset", () => {
  const v = zoomPan({ z: 1, x: 0, y: 0 }, 2, 50, 40, 100, 80);
  assert.deepEqual(v, { z: 2, x: -50, y: -40 });
  assert.deepEqual(zoomPan(v, 1000, 0, 0, 100, 80).z, 16);
  assert.deepEqual(zoomPan(v, 0.1, 50, 40, 100, 80), { z: 1, x: 0, y: 0 });
  assert.deepEqual(panClamp({ z: 2, x: 30, y: -500 }, 100, 80), { z: 2, x: 0, y: -80 });
});

import { sweepPlan } from "./logic.js";
test("sweepPlan finds near and far subjects from synthetic curves", () => {
  const pos = Array.from({ length: 31 }, (_, i) => -600 + i * 40);
  const bell = (c, a, s = 80) => pos.map((p) => 2 + a * Math.exp(-((p - c) ** 2) / (2 * s * s)));
  const { cells, plan } = sweepPlan(pos, [bell(-300, 50), bell(-300, 40), bell(200, 60), pos.map(() => 3)]);
  assert.deepEqual(cells.map((c) => c.valid), [true, true, true, false]);
  assert.ok(Math.abs(cells[0].pos + 300) < 5 && Math.abs(cells[2].pos - 200) < 5);
  assert.ok(Math.abs(plan.start + 300) < 5 && Math.abs(plan.end - 200) < 5);
  assert.ok(plan.step > 40 && plan.step < 160 && plan.frames >= 2 && plan.frames * plan.step >= 500);
  assert.equal(sweepPlan(pos, [pos.map(() => 3)]).plan, null);
});

import { tempCue, jobCue, isNewShot, CUES } from "./logic.js";
test("tether review cues: temp rises only, jobs end, a shot counts once", () => {
  assert.equal(tempCue("ok", "warn"), "warn");
  assert.equal(tempCue("warn", "stop"), "stop");
  assert.equal(tempCue(null, "ok"), null);
  assert.equal(tempCue("stop", "warn"), null);
  assert.equal(tempCue("warn", "warn"), null);
  assert.equal(jobCue("done"), "done");
  assert.equal(jobCue("failed"), "error");
  assert.equal(jobCue("running"), null);
  const seen = new Set();
  assert.equal(isNewShot(seen, "a"), true);
  assert.equal(isNewShot(seen, "a"), false);
  assert.equal(isNewShot(seen, null), false);
  assert.ok(CUES.warn.length && CUES.stop.length);
});
import { focusMask, clipMask, srgbToLab, deltaE76, patchStats } from "./logic.js";
test("srgbToLab matches reference values", () => {
  const near = (a, b) => a.forEach((v, i) => assert.ok(Math.abs(v - b[i]) < 0.1, `${a} vs ${b}`));
  near(srgbToLab([255, 255, 255]), [100, 0, 0]);
  near(srgbToLab([0, 0, 0]), [0, 0, 0]);
  near(srgbToLab([255, 0, 0]), [53.24, 80.09, 67.2]);
  near(srgbToLab([0, 255, 0]), [87.73, -86.18, 83.18]);
  near(srgbToLab([0, 0, 255]), [32.3, 79.19, -107.86]);
  near(srgbToLab([128, 128, 128]), [53.59, 0, 0]);
  assert.ok(Math.abs(deltaE76(srgbToLab([255, 255, 255]), srgbToLab([0, 0, 0])) - 100) < 0.01);
});
test("focusMask marks edges only, thresholded", () => {
  const w = 8, h = 8, g = Uint8Array.from({ length: 64 }, (_, i) => (i % 8 < 4 ? 0 : 255)), out = new Uint8Array(64);
  focusMask(g, w, h, 500, out);
  assert.equal(out[3 * 8 + 3], 1); assert.equal(out[3 * 8 + 4], 1); assert.equal(out[3 * 8 + 1], 0); assert.equal(out[0], 0);
  out.fill(0); focusMask(g, w, h, 2000, out);
  assert.equal(out.reduce((a, b) => a + b), 0);
});
test("clipMask and patchStats", () => {
  const px = [[255, 10, 10], [0, 0, 0], [128, 128, 128], [252, 252, 252]], rgba = new Uint8Array(16);
  px.forEach((p, i) => rgba.set([...p, 255], 4 * i));
  const out = new Uint8Array(4); clipMask(rgba, 4, 1, out);
  assert.deepEqual([...out], [1, 2, 0, 1]);
  const s = patchStats(rgba, 4, 1, 1, 0, 0); // the last pixel
  assert.equal(s.blown, 100); assert.equal(s.white, 252);
  assert.equal(patchStats(rgba, 4, 1, 0.5, 0, 5).blown, 25);
});

test("look: WB from a grey patch, EV/contrast table, LUT, prefs", async () => {
  const L = await import("./logic.js");
  const w = L.wbFromPatch(200, 180, 150); // warm cast: red down, blue up
  assert.ok(w[0] < 1 && w[2] > 1 && w[1] === 1);
  assert.deepEqual(L.wbFromPatch(128, 128, 128), [1, 1, 1]);
  const m = w.map((x, c) => L.lookTable(0, 0, x)[[200, 180, 150][c]]); // the multiplied patch is neutral (within rounding)
  assert.ok(Math.max(...m) - Math.min(...m) <= 2, String(m));
  assert.ok(L.lookTable(0, 0, 1).every((v, i) => v === i));
  assert.ok(L.lookTable(1, 0, 1)[100] > 100 && L.lookTable(-1, 0, 1)[100] < 100); // EV
  const c = L.lookTable(0, 0.5, 1);
  assert.ok(c[200] > 200 && c[50] < 50 && Math.abs(c[128] - 128) < 3); // contrast pivots at mid-grey
  const o = [0, 0, 0];
  L.lutApply({ size: 2, data: Float32Array.from({ length: 24 }, (_, i) => (i % 3 === 0 ? 0 : 1)) }, 255, 255, 255, o, 0); // a LUT that zeroes red
  assert.deepEqual(o, [0, 255, 255]);
  assert.deepEqual(L.lookClean({ ev: 99, wb: [1, 2], quality: "x", on: 1 }), { on: false, ev: 3, contrast: 0, wb: [1, 1, 1], rawWb: null, quality: "full" });
  assert.deepEqual(L.lookClean({ rawWb: [2, 1, 1.5], quality: "raw" }).rawWb, [2, 1, 1.5]);
  assert.ok(L.lookIdentity(L.lookClean({}), null) && !L.lookIdentity(L.lookClean({ ev: 1 }), null));
});
test("session names and the naming template match session.rs", () => {
  assert.ok(safeName("Client_2026-11-28"));
  for (const bad of ["", "..", ".x", "a/b", "a\\b", "x y", "thumbs", "RAW", "x".repeat(65)]) assert.equal(safeName(bad), false, bad);
  const v = (sub, seq) => ({ session: "Shoot1", sub, date: "2026-11-28", seq, orig: "IMGP0001", iso: 400, lens: "35mm" });
  assert.equal(renderName("{session}_{sub}_{seq:04}", v("LookA", 7)), "Shoot1_LookA_0007");
  assert.equal(renderName("{session}_{sub}_{seq:04}", v("", 7)), "Shoot1_0007");
  assert.equal(renderName("{date}_{orig}_ISO{iso}_{lens}_{seq}", v("", 12)), "2026-11-28_IMGP0001_ISO400_35mm_12");
  assert.equal(renderName("a b/c\\d {seq:2}", v("", 3)), "a-b-c-d-03");
  assert.equal(renderName("{sub}", v("", 1)), "IMGP0001");
  assert.equal(renderName("..{session}", v("", 1)), "Shoot1");
  assert.equal(renderName("x".repeat(100), v("", 1)).length, 48);
  for (const bad of ["", "{nope}", "{seq:x}", "{seq:99}", "{iso:2}", "a{b", "a}b", "{"]) assert.equal(renderName(bad, v("", 1)), null, bad);
});

import { backupChip } from "./logic.js";
test("backupChip: none, green, amber, red", () => {
  assert.equal(backupChip({ target: "", queued: 0 }), null);
  assert.equal(backupChip({ target: "/mnt/b", queued: 0, last_error: null }).level, "green");
  assert.equal(backupChip({ target: "/mnt/b", queued: 2, last_error: null }).level, "amber");
  const r = backupChip({ target: "/mnt/b", queued: 2, last_error: "x: not available" });
  assert.deepEqual([r.level, r.title], ["red", "x: not available"]);
});

import { backdropToAlpha } from "./logic.js";
test("backdropToAlpha clears the white border region only, keeps enclosed white and dark pixels", () => {
  const w = 5, h = 5, px = []; // white frame, dark ring, white centre (lettering on the body)
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
    const v = x === 0 || y === 0 || x === 4 || y === 4 || (x === 2 && y === 2) ? 255 : 20;
    px.push(v, v, v, 255);
  }
  const out = backdropToAlpha(new Uint8ClampedArray(px), w, h), a = (x, y) => out[(y * w + x) * 4 + 3];
  assert.equal(a(0, 0), 0);
  assert.equal(a(4, 2), 0);
  assert.equal(a(1, 1), 255);
  assert.equal(a(2, 2), 255, "white inside the body is not backdrop");
  const soft = backdropToAlpha(new Uint8ClampedArray([240, 240, 240, 255]), 1, 1);
  assert.ok(soft[3] > 0 && soft[3] < 255, "near-white edge pixels fade");
});

import { sideFolded, sideToggled, popPlace, tempShown, frameStaleMs } from "./logic.js";
test("sidebar toggle: auto folds only when narrow; a saved closed can always be opened", () => {
  assert.equal(sideFolded("auto", true), true);
  assert.equal(sideFolded("auto", false), false);
  assert.equal(sideFolded("open", true), false);
  assert.equal(sideToggled("auto", true), "open");
  assert.equal(sideToggled("closed", false), "open");
  assert.equal(sideToggled("open", true), "closed");
  assert.equal(sideToggled("auto", false), "closed");
});
test("popPlace: below, flipped above, clamped, height-capped, never over the anchor", () => {
  const a = { left: 900, right: 1000, top: 500, bottom: 530 };
  assert.deepEqual(popPlace(a, 190, 200, 1280, 800), { x: 900, y: 534, maxH: 0, maxW: 190 });
  assert.deepEqual(popPlace(a, 190, 418, 1280, 800), { x: 900, y: 78, maxH: 0, maxW: 190 }); // no room below: above
  const off = popPlace({ left: 0, right: 0, top: 0, bottom: 0 }, 2000, 100, 1280, 800); // hidden anchor, too wide
  assert.ok(off.maxW === 1264 && off.x === 8 && off.y >= 8);
  assert.equal(popPlace(a, 400, 100, 1280, 800, "right").x, 600);
  assert.equal(popPlace({ ...a, left: 1200 }, 190, 100, 1280, 800).x, 1082);
  const tall = popPlace({ left: 10, right: 50, top: 300, bottom: 330 }, 190, 900, 1280, 800);
  assert.ok(tall.maxH > 0 && tall.y >= 334 && tall.y + tall.maxH <= 800 - 8);
});
test("tempShown: the reading the chip colours by, short label; frameStaleMs adapts", () => {
  const t = (id, name, c, level) => ({ id, name, c, ad: 500, level });
  assert.equal(tempShown(null), null);
  assert.deepEqual(tempShown([t(0, "Cis", 58, "ok"), t(5, "Sd1", 69, "warn"), t(2, "M100", 61, "ok")]), { text: "SD 69°", name: "Sd1", c: 69, level: "warn" });
  assert.equal(tempShown([t(0, "Cis", 51, "ok"), t(2, "M100", 48, "ok")]).text, "S 51°");
  assert.equal(tempShown([t(0, "Cis", 55, "ok"), t(5, "Sd1", 64, "ok")]).text, "SD 64°", "4 below the SD limit is nearer than 5 below the sensor's");
  assert.equal(tempShown([t(4, "Wifi", 66, "warn"), t(0, "Cis", 40, "ok")]).text, "S 40°", "Wi-Fi is not on the chip");
  assert.equal(frameStaleMs(33), 1500);
  assert.equal(frameStaleMs(2000), 6000);
});

import { frameIntervals } from "./logic.js";
test("frameIntervals: median of recent intervals; steady rates, a rate drop, one long stall", () => {
  const feed = (dts, st = { recent: [] }) => dts.reduce((a, dt) => frameIntervals(a.recent, dt), st);
  const at30 = feed(Array(20).fill(33));
  assert.equal(at30.intervalMs, 33);
  assert.equal(frameStaleMs(at30.intervalMs), 1500);
  const slow = feed(Array(20).fill(2000));
  assert.equal(frameStaleMs(slow.intervalMs), 6000, "0.5 fps: the dot stays on between frames");
  const drop = feed(Array(5).fill(2000), at30);
  assert.equal(drop.intervalMs, 2000, "30 -> 0.5 fps: the slower rate is taken after five frames");
  const stall = feed([60000, 33, 33], at30);
  assert.equal(stall.intervalMs, 33, "a single 60 s stall does not stretch the timeout");
  assert.equal(frameStaleMs(stall.intervalMs), 1500);
});

import { parseMods, modStateText } from "./logic.js";
test("parseMods: the agent's `mod` answer", () => {
  const { ok, msg, mods } = parseMods("mod ok\r\nzebra_high|Zebra high|on|live|1|200|255|5|n||240\r\neye_af_side|Eye AF|off|live|0|1|2|1|n|right,left|1\r\n" +
    "crop_43_mode|Crop|on|unknown|1|0|1|1|t|1.3x,1.7x|1.7x\r\ndebug_banner|Label|restart|restart|1|0|1|1|t|.,none|a|b\r\n");
  assert.ok(ok);
  assert.equal(msg, "");
  assert.deepEqual(mods[0], { key: "zebra_high", label: "Zebra high", state: "on", takes: "live", want: true, min: 200, max: 255, step: 5, value: "240", options: [] });
  assert.deepEqual(mods[1].options, [{ text: "right", value: "1" }, { text: "left", value: "2" }]);
  assert.deepEqual(mods[2].options[1], { text: "1.7x", value: "1.7x" });
  assert.equal(mods[3].value, "a|b");
  assert.deepEqual(mods.map(modStateText), ["on", "off", "on, effect not known", "needs restart"]);
  const bad = parseMods("mod err nothing changed: 0x4052255c holds 0x00000000, not what the mod expects\r\n");
  assert.deepEqual([bad.ok, bad.msg.slice(0, 15), bad.mods], [false, "nothing changed", []]);
});
