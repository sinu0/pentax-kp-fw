// Host-side capture aids that extend the camera without changing it: the motion / lightning trap (fires the existing
// /api/shoot through the shutter button) and the live average, an ND-filter preview. Frames arrive as a renderer entry (core.js renderers) that never draws.
import { $, S, log, toast, renderers } from "./core.js";
import { roiToSource, viewTransform, roiGrid, motionScore, bgAdapt, trapScore, trapThreshold, trapFire, avgPush, lightenPush, nv12ToRgba } from "./logic.js";

const shootBtn = $("#shoot"), ov = $("#trap-ov"), ctx = ov.getContext("2d");
// Never armed at load: nothing here is saved, so a reload always starts disarmed.
const trap = { on: false, armed: false, roi: [0.3, 0.25, 0.7, 0.6], bg: null, key: "", lastT: 0, shots: 0, last: -Infinity, pending: 0, lat: null, rt: null, fired: 0 };
const num = (id, lo, hi, d) => { const v = Number($(id).value); return Number.isFinite(v) ? Math.min(hi, Math.max(lo, v)) : d; };
const lightning = () => $('input[name="trap-mode"]:checked').value === "lightning";
const maxShots = () => Math.round(num("#trap-max", 1, 100, 10));

let drag = null; // {a, b}: the drag's corners
const box = (a, b) => [Math.min(a[0], b[0]), Math.min(a[1], b[1]), Math.max(a[0], b[0]), Math.max(a[1], b[1])];
function drawRoi(r = drag ? box(drag.a, drag.b) : trap.roi) {
  const { width: W, height: H } = ov;
  ctx.clearRect(0, 0, W, H);
  const [x, y, w, h] = [r[0] * W, r[1] * H, (r[2] - r[0]) * W, (r[3] - r[1]) * H];
  const col = trap.armed ? "#ef4444" : "#f59e0b";
  if (performance.now() - trap.fired < 300) { ctx.fillStyle = "rgba(239, 68, 68, 0.3)"; ctx.fillRect(x, y, w, h); }
  ctx.strokeStyle = col;
  ctx.lineWidth = 2;
  ctx.setLineDash(trap.armed ? [] : [8, 6]);
  ctx.strokeRect(x, y, w, h);
  ctx.fillStyle = col;
  ctx.font = "600 14px sans-serif";
  ctx.fillText(trap.armed ? `ARMED ${trap.shots}/${maxShots()}` : "TRAP (disarmed)", x + 6, y > 22 ? y - 7 : y + 18);
}

function showShots() {
  $("#trap-shots").textContent = `${trap.shots} / ${maxShots()}`;
  const b = $("#trap-arm");
  b.setAttribute("aria-pressed", trap.armed);
  b.textContent = trap.armed ? "ARMED · click to disarm" : "ARM";
  drawRoi();
}
function showThr() { $("#trap-thr").textContent = `≥ ${trapThreshold(num("#trap-sens", 0, 100, 80)).toFixed(2)} %`; $("#trap-mark").style.left = `${100 - num("#trap-sens", 0, 100, 80)}%`; }
function showLat() {
  if (trap.lat == null) return;
  $("#trap-lat").textContent = `Host ${trap.lat.toFixed(1)} ms (frame in → shoot request)${trap.rt != null ? ` · shot round trip ${(trap.rt / 1000).toFixed(2)} s` : ""}`;
}

function setArmed(on, why = "") {
  if (on === trap.armed) return;
  trap.armed = on;
  if (on) {
    trap.shots = 0;
    trap.last = performance.now() - num("#trap-cool", 0.5, 600, 3) * 1000 + 1000; // the first shot no sooner than 1 s after arming
  }
  log(`trap ${on ? `armed (${lightning() ? "lightning" : "motion"}, max ${maxShots()})` : `disarmed${why ? `: ${why}` : ""}`}`);
  showShots();
}
function setOn(on) {
  trap.on = on;
  $("#t-trap").setAttribute("aria-pressed", on);
  $("#trap-card").hidden = ov.hidden = !on;
  trap.bg = null;
  if (!on) setArmed(false);
  showShots();
}
$("#t-trap").onclick = () => setOn(!trap.on);
$("#trap-arm").onclick = () => setArmed(!trap.armed);
$("#trap-sens").oninput = showThr;
$("#trap-max").onchange = showShots;
for (const r of document.querySelectorAll('input[name="trap-mode"]')) r.onchange = () => { trap.bg = null; };
showThr();

// Drag on the picture: the region, as fractions of the screen; roiToSource maps it through flip and loupe for the detector.
const at = (e) => { const r = ov.getBoundingClientRect(); return [Math.min(1, Math.max(0, (e.clientX - r.left) / r.width)), Math.min(1, Math.max(0, (e.clientY - r.top) / r.height))]; };
ov.onpointerdown = (e) => { drag = { a: at(e), b: at(e) }; ov.setPointerCapture(e.pointerId); };
ov.onpointermove = (e) => { if (drag) { drag.b = at(e); drawRoi(); } };
ov.onpointerup = (e) => {
  if (!drag) return;
  const r = box(drag.a, at(e));
  drag = null;
  if (r[2] - r[0] > 0.02 && r[3] - r[1] > 0.02) { trap.roi = r; trap.bg = null; }
  drawRoi();
};

function frame(f) {
  const now = performance.now();
  if (trap.pending && !shootBtn.disabled) { trap.rt = now - trap.pending; trap.pending = 0; showLat(); }
  if (!trap.on || !f.lv || f.guiMode !== 3) return; // live view only: outside it the frame is no picture to shoot
  const { w, h, y } = f.lv, sroi = roiToSource(trap.roi, S.view.flip, S.view.zoom, S.view.center), cur = roiGrid(y, w, h, sroi), key = `${w}x${h}${sroi}`; // a changed view restarts the background
  const gap = now - trap.lastT > 500; // a shot pauses the feed: compare against the scene after it, not before
  trap.lastT = now;
  if (!trap.bg || key !== trap.key || gap) { trap.bg = cur.g; trap.key = key; return; }
  const score = trapScore(motionScore(cur.g, trap.bg), lightning());
  bgAdapt(trap.bg, cur.g, 0.05);
  const thr = trapThreshold(num("#trap-sens", 0, 100, 80)), max = maxShots();
  $("#trap-bar").style.width = `${Math.min(100, 100 * Math.sqrt(score / 25))}%`;
  $("#trap-bar").classList.toggle("hit", score >= thr && score > 0);
  if (trapFire({ armed: trap.armed, busy: shootBtn.disabled, shots: trap.shots, max, last: trap.last, cooldown: num("#trap-cool", 0.5, 600, 3) * 1000, thr }, score, now)) {
    trap.shots++;
    trap.last = trap.fired = performance.now();
    trap.lat = trap.last - now;
    trap.pending = trap.last;
    trap.rt = null;
    shootBtn.click(); // the shutter button's own path: one /api/shoot, flash, filmstrip, errors
    log(`trap fired (${lightning() ? "lightning" : "motion"} ${score.toFixed(2)} % ≥ ${thr.toFixed(2)} %), shot ${trap.shots}/${max}`);
    showLat();
    if (trap.shots >= max) { setArmed(false, `${max} shots taken`); toast(`Trap: ${max} shots, disarmed`); }
  }
  if (trap.armed) showShots(); // disarmed: nothing changes per frame
}

// ---- Live average ("ND simulator"): the mean of the last N frames over the live view; a preview, nothing is shot ----
const avgOv = $("#avg-ov"), avgCtx = avgOv.getContext("2d");
const avg = { on: false, frozen: false, acc: {}, img: null, drawn: 0 };
function setAvg(on) {
  avg.on = on;
  avg.acc = {};
  $("#t-avg").setAttribute("aria-pressed", on);
  $("#avg-card").hidden = avgOv.hidden = $("#avg-badge").hidden = !on;
}
function avgFrame(f) {
  if (avg.on) avgOv.style.transform = viewTransform(S.view.flip, S.view.zoom, S.view.center); // follows loupe and mirror, also while frozen
  if (!avg.on || avg.frozen || !f.lv) return;
  const { w, h, y } = f.lv, n = Math.round(num("#avg-n", 2, 64, 16));
  const nv = new Uint8Array(y.buffer, y.byteOffset, (w * h * 3) / 2), lt = $("#avg-lighten").checked; // y and uv are one NV12 block
  const mean = lt ? lightenPush(avg.acc, nv, w, h) : avgPush(avg.acc, nv, n, $("#avg-ema").checked);
  const now = performance.now();
  if (now - avg.drawn < 30 && avg.img) return; // every frame is accumulated, but the picture is repainted at <= ~33 Hz
  avg.drawn = now;
  if (avgOv.width !== w || avgOv.height !== h || !avg.img) { Object.assign(avgOv, { width: w, height: h }); avg.img = avgCtx.createImageData(w, h); }
  nv12ToRgba(mean, w, h, avg.img.data);
  avgCtx.putImageData(avg.img, 0, 0);
  $("#avg-badge").textContent = lt ? `LIVE COMPOSITE (lighten) · ${avg.acc.count} frames · preview` : `LIVE AVERAGE · ${$("#avg-ema").checked ? `exp. ${n}` : `${avg.acc.count}/${n}`} frames · preview`;
}
$("#t-avg").onclick = () => setAvg(!avg.on);
$("#avg-n").oninput = (e) => { $("#avg-n-v").textContent = e.target.value; };
$("#avg-ema").onchange = $("#avg-lighten").onchange = $("#avg-reset").onclick = () => { avg.acc = {}; };
$("#avg-freeze").onclick = (e) => { avg.frozen = !avg.frozen; e.currentTarget.setAttribute("aria-pressed", avg.frozen); };
$("#avg-save").onclick = () => avgOv.toBlob((b) => {
  if (!avg.acc.count) b = null;
  if (!b) return toast("Live average: nothing to save yet", "err");
  const a = Object.assign(document.createElement("a"), { href: URL.createObjectURL(b), download: `kp-liveavg-${new Date().toISOString().replace(/[:.]/g, "-")}.png` });
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 1000);
});

renderers.push({ r: { frame: (f) => { frame(f); avgFrame(f); }, draw() {} }, tab: null, view: () => null });

// Screenshots and demos: #liveavg and #trap open the tools; in ?demo (no camera there) they also hold the LV lever,
// and #trap-armed arms the trap.
const h = location.hash;
if (h === "#liveavg") setAvg(true);
if (h.startsWith("#trap")) setOn(true);
setTimeout(() => {
  if (!S.demo || !/^#(liveavg|trap)/.test(h)) return;
  $("#t-lv").click();
  if (h === "#trap-armed") setArmed(true);
}, 0);
