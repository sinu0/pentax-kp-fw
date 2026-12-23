// Pure helpers shared by the tabs and the node tests (logic.test.mjs): no DOM here.

// False colour bands, IRE = full-range luma * 100 / 255. color null = show the luma in grey.
export const FALSE_COLOR = [
  [3, [0.55, 0.2, 0.75], "< 3 black clip"],
  [10, [0.15, 0.35, 0.95], "3–10"],
  [40, null, ""],
  [48, [0.2, 0.75, 0.3], "40–48 mid grey"],
  [55, null, ""],
  [65, [0.95, 0.55, 0.7], "55–65 skin"],
  [90, null, ""],
  [97, [0.95, 0.85, 0.2], "90–97"],
  [Infinity, [0.95, 0.15, 0.1], "> 97 clip"],
];

// RMS of the 4-neighbour Laplacian over gray (Uint8 w*h), inside roi [x0, y0, x1, y1]. Higher = sharper.
export function sharpness(gray, w, h, roi = [0, 0, w, h]) {
  const [x0, y0, x1, y1] = [Math.max(1, roi[0]), Math.max(1, roi[1]), Math.min(w - 1, roi[2]), Math.min(h - 1, roi[3])];
  let sum = 0, n = 0;
  for (let y = y0; y < y1; y++) {
    for (let x = x0, i = y * w + x0; x < x1; x++, i++) {
      const l = 4 * gray[i] - gray[i - 1] - gray[i + 1] - gray[i - w] - gray[i + w];
      sum += l * l;
      n++;
    }
  }
  return n ? Math.sqrt(sum / n) : 0;
}

export function rgbaToGray(rgba) {
  const g = new Uint8Array(rgba.length / 4);
  for (let i = 0, p = 0; i < g.length; i++, p += 4) g[i] = 0.299 * rgba[p] + 0.587 * rgba[p + 1] + 0.114 * rgba[p + 2];
  return g;
}

// 64-bin R, G, B histograms and the luma share in shadows (< 64), midtones, highlights (>= 192).
function histAcc() {
  const h = { r: new Uint32Array(64), g: new Uint32Array(64), b: new Uint32Array(64), lo: 0, mid: 0, hi: 0, n: 0 };
  h.add = (R, G, B) => {
    R = R < 0 ? 0 : R > 255 ? 255 : R; G = G < 0 ? 0 : G > 255 ? 255 : G; B = B < 0 ? 0 : B > 255 ? 255 : B;
    h.r[R >> 2]++; h.g[G >> 2]++; h.b[B >> 2]++;
    const y = 0.299 * R + 0.587 * G + 0.114 * B;
    if (y < 64) h.lo++; else if (y >= 192) h.hi++; else h.mid++;
    h.n++;
  };
  return h;
}

// NV12 planes (full-range BT.601, as the shader), every `step` pixels in x and y.
export function histNv12(y, uv, w, h, step = 4) {
  const acc = histAcc();
  for (let r = 0; r < h; r += step) {
    for (let x = 0; x < w; x += step) {
      const Y = y[r * w + x], c = (r >> 1) * w + (x & ~1), cb = uv[c] - 128, cr = uv[c + 1] - 128;
      acc.add(Y + 1.402 * cr | 0, Y - 0.344 * cb - 0.714 * cr | 0, Y + 1.772 * cb | 0);
    }
  }
  return acc;
}

// Luma waveform: counts[y * cols + c] = samples of luma y in image column band c (every `step`th row).
export function waveNv12(y, w, h, cols = 256, step = 4) {
  const counts = new Uint32Array(cols * 256);
  for (let r = 0; r < h; r += step) for (let x = 0; x < w; x++) counts[y[r * w + x] * cols + (x * cols / w | 0)]++;
  return counts;
}

export function histRgba(rgba, step = 1) {
  const acc = histAcc();
  for (let p = 0; p < rgba.length; p += 4 * step) acc.add(rgba[p], rgba[p + 1], rgba[p + 2]);
  return acc;
}

// Automation jobs (docs/kp-studio-api.md "Automation"). shortcut: SHOT_S and BYTES_PER_SHOT are guesses
// (shutter + feed resume, a KP DNG); measure them on the camera and update.
export const SHOT_S = 1.5;
export const BYTES_PER_SHOT = 28e6;
// Exposure ramping: what a frame needs besides the exposure (GAP_S in studio/server/src/ramp.rs).
export const RAMP_GAP_S = 4;

// Error text for an invalid job, or null.
export function validateJob(j) {
  const int = (v, lo, hi) => Number.isInteger(v) && v >= lo && v <= hi;
  if (j.type === "stack") {
    if (!int(j.frames, 2, 500)) return "Frames: 2 to 500";
    if (!int(j.step, -2000, 2000) || j.step === 0) return "Focus step: -2000 to 2000, not 0";
    if (!int(j.settle_ms, 0, 10000)) return "Settle: 0 to 10000 ms";
  } else if (j.type === "pull") {
    if (!int(j.from, -5000, 5000) || !int(j.to, -5000, 5000)) return "A and B: -5000 to 5000 steps";
    if (j.from === j.to) return "A and B are the same position";
    if (!(j.duration_s >= 0.5 && j.duration_s <= 120)) return "Duration: 0.5 to 120 s";
  } else if (j.type === "interval") {
    if (!int(j.frames, 1, 9999)) return "Frames: 1 to 9999";
    if (!(j.every_s >= 1 && j.every_s <= 86400)) return "Interval: 1 s to 24 h";
    if (j.bulb_s != null) {
      if (!(j.bulb_s >= 1 && j.bulb_s <= 3600)) return "Bulb: 1 to 3600 s";
      if (j.bulb_s + SHOT_S > j.every_s) return `Interval must be at least bulb + ${SHOT_S} s`;
    }
    if (j.ramp) {
      const { shutter_max_s: s, iso_max: iso } = j.ramp;
      if (j.bulb_s != null) return "Follow the light works in M, without a bulb time";
      if (j.every_s < RAMP_GAP_S + 1) return `Follow the light: interval of at least ${RAMP_GAP_S + 1} s`;
      if (s != null && !(s > 0 && s <= 30 && s + RAMP_GAP_S <= j.every_s)) return `Longest shutter: at most 30 s, and ${RAMP_GAP_S} s shorter than the interval`;
      if (!int(iso, 100, 819200)) return "Highest ISO: 100 to 819200";
    }
  } else if (j.type === "hdr") {
    if (!Array.isArray(j.ev) || j.ev.length < 1 || j.ev.length > 9) return "Frames: 1 to 9";
    if (j.ev.some((e) => !(Math.abs(e) <= 5))) return "Offsets: -5 to +5 EV";
  } else return `Unknown job type ${j.type}`;
  return null;
}

// Estimated run time in seconds.
export function jobSeconds(j) {
  if (j.type === "stack") return j.frames * (SHOT_S + j.settle_ms / 1000);
  if (j.type === "pull") return j.duration_s;
  if (j.type === "interval") return (j.frames - 1) * j.every_s + (j.bulb_s ?? SHOT_S);
  if (j.type === "hdr") return j.ev.length * (SHOT_S + 1.5); // + EV button and dial clicks, read back
  return 0;
}

export const jobBytes = (j) => (j.type === "pull" ? 0 : (j.frames ?? j.ev.length) * BYTES_PER_SHOT);

// HDR offsets centred on 0: 5 frames of 1 EV -> [-2, -1, 0, 1, 2] (thirds kept exact for the server's step check).
export const hdrOffsets = (frames, step) => Array.from({ length: frames }, (_, i) => (i - (frames - 1) / 2) * step);

export function fmtDuration(s) {
  s = Math.round(s);
  const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), r = String(s % 60).padStart(2, "0");
  return h ? `${h}h ${String(m).padStart(2, "0")}m` : m ? `${m}m ${r}s` : `${s % 60}s`;
}

export const fmtBytes = (b) => (b == null ? "—" : b >= 1e9 ? `${(b / 1e9).toFixed(1)} GB` : b >= 1e6 ? `${(b / 1e6).toFixed(b >= 1e7 ? 0 : 1)} MB`
  : b >= 1e3 ? `${(b / 1e3).toFixed(1)} KB` : `${b} B`);

// Focus pull easing, t in 0..1 -> 0..1, as studio/server/src/jobs.rs ease() (the contract names only "inout").
export const EASE = {
  linear: (t) => t,
  in: (t) => t * t,
  out: (t) => t * (2 - t),
  inout: (t) => t * t * (3 - 2 * t),
};

// Parent folder of a camera path: "C:\\DCIM\\101\\A.JPG" -> "C:\\DCIM\\101", "C:\\DCIM" -> "C:\\".
export function parentPath(p) {
  const i = p.replace(/\\+$/, "").lastIndexOf("\\");
  return i <= 2 ? p.slice(0, 3) : p.slice(0, i);
}
export const joinPath = (dir, name) => (dir.endsWith("\\") ? dir + name : `${dir}\\${name}`);

// ---- sessions (server: session.rs; keep the two in step) ----
// A session or Look name the server takes: A-Z a-z 0-9 . _ -, no leading dot, at most 64, not a cache folder.
export const safeName = (n) => /^[A-Za-z0-9_-][A-Za-z0-9._-]{0,63}$/.test(n) && !/^(thumbs|raw)$/i.test(n);
// The naming template as a file stem (no extension); null for a bad template.
export function renderName(template, v) {
  if (!template || template.length > 128) return null;
  let bad = false;
  const val = { session: v.session, sub: v.sub, date: v.date, seq: String(v.seq), orig: v.orig, iso: v.iso ?? "", lens: v.lens ?? "" };
  const out = template.replace(/\{([a-z]+)(?::(\d+))?\}|[{}]/g, (_, tok, w) => {
    if (!tok || !(tok in val) || (w !== undefined && (tok !== "seq" || Number(w) > 9))) { bad = true; return ""; }
    return w === undefined ? String(val[tok]) : val.seq.padStart(Number(w), "0");
  });
  if (bad) return null;
  const stem = out.replace(/[^A-Za-z0-9._-]/g, "-").split("_").filter(Boolean).join("_").replace(/^[.-]+/, "").slice(0, 48);
  return stem || v.orig;
}

// Mode dial for /api/dial md: label as /api/exposure names the mode, SW_md index (docs/usb-live.md "Keys, levers
// and dials"; not the 4-bit dial code). Body order. AUTO = 0 ("Green"): QEMU turns index 0 into dial code 9, not 3.
export const MD_MODES = [["P", 1], ["Sv", 2], ["Tv", 3], ["Av", 4], ["TAv", 5], ["M", 6], ["B", 7], ["AUTO", 0],
  ["U1", 9], ["U2", 10], ["U3", 11], ["U4", 12], ["U5", 13]];
// Position in MD_MODES of an /api/exposure mode string, or -1.
export const mdPosition = (mode) => MD_MODES.findIndex(([m]) => m === mode);

// Composition adjustment (GUI mode 12): one arrow press per step. shortcut: the step size per press and the range are
// not measured, and which way an arrow moves the picture is not checked; calibrate on the KP (its OSD shows "↑1 ←16").
export const FRAMING_STEPS_PER_PX = 1 / 20; // presses per live-view pixel (720 px wide frame)
export const FRAMING_MAX_STEPS = 32; // per axis and gesture, so one wild drag cannot queue hundreds of presses
// An offset in live-view pixels (x right, y down) -> the arrow keys to press, x first.
export function framingKeys(dx, dy) {
  const n = (d) => Math.min(FRAMING_MAX_STEPS, Math.round(Math.abs(d) * FRAMING_STEPS_PER_PX));
  return [...Array(n(dx)).fill(dx < 0 ? "left" : "right"), ...Array(n(dy)).fill(dy < 0 ? "up" : "down")];
}
// Net offset in steps (x right, y down) as the camera's OSD writes it: "↑1 ←16", "0" when centred.
export const fmtFraming = (x, y) => [y && `${y < 0 ? "↑" : "↓"}${Math.abs(y)}`, x && `${x < 0 ? "←" : "→"}${Math.abs(x)}`].filter(Boolean).join(" ") || "0";
export const FRAMING_STEP = { left: [-1, 0], right: [1, 0], up: [0, -1], down: [0, 1] };

// Top-bar temperature chip from State.temps (docs/kp-studio-api.md): the monitored value at the worst level, hottest first.
const TEMP_RANK = { ok: 0, warn: 1, stop: 2 };
export function tempChip(temps) {
  if (!temps) return { text: "—", values: "—", level: null, rows: [] };
  const top = temps.filter((t) => t.c != null && t.level).sort((a, b) => TEMP_RANK[b.level] - TEMP_RANK[a.level] || b.c - a.c)[0];
  const rows = temps.map((t) => ({ name: t.name, c: t.c == null ? "n/a" : t.c.toFixed(1), ad: String(t.ad), level: t.level ?? "" }));
  // the three the firmware watches for its warning/stop: sensor (id 0), body (id 2), SD card (id 5); docs/temperature.md
  const v = (id) => { const x = temps.find((t) => t.id === id); return x?.c == null ? "n/a" : `${Math.round(x.c)}°`; };
  const any = temps.some((t) => t.c != null);
  const text = any ? `S ${v(0)} B ${v(2)} SD ${v(5)}` : "n/a";
  const values = any ? `${v(0)} ${v(2)} ${v(5)}` : "n/a"; // the status panel labels them "Temp S / B / SD"
  return { text, values, level: top?.level ?? null, name: top?.name ?? null, rows };
}

// Studio's own status screen (outside LV): display strings from /api/exposure and State, "—" when unknown.
export function statusScreen(e = {}, s = {}) {
  const d = (x) => (x == null || x === "" ? "—" : String(x));
  const b = s.battery ?? e.battery;
  return {
    mode: d(e.mode), shutter: d(e.shutter), aperture: d(e.aperture), iso: d(e.iso),
    ev: e.ev == null ? "—" : `${e.ev > 0 && !String(e.ev).startsWith("+") ? "+" : ""}${e.ev}`,
    batt: b == null ? "—" : typeof b === "number" ? `${b}%` : b,
    shots: s.sd_free == null ? "—" : `≈${Math.floor(s.sd_free / BYTES_PER_SHOT)}`, // same per-shot guess as the job estimates
    af: d([e.af_mode, e.af_area].filter(Boolean).join(" · ") || null), wb: d(e.wb), ci: d(e.custom_image), drive: d(e.drive), meter: d(e.metering),
    temp: tempChip(s.temps).values,
    gui: s.gui_mode == null ? "—" : `${s.gui_mode_name ?? "Mode"} (${s.gui_mode})`,
  };
}

// ---- UX helpers: key help, saved UI preferences, reconnect delay, risky commands ----
// Key table rows {scope, keys, desc} -> [{scope, rows: [{keys, desc}]}] in first-seen scope order; same keys+desc listed once.
export function helpRows(entries) {
  const groups = new Map();
  for (const { scope, keys, desc } of entries) {
    const g = groups.get(scope) || groups.set(scope, []).get(scope);
    const k = [].concat(keys).map((x) => (x === " " ? "Space" : x.length === 1 ? x.toUpperCase() : x)).join(" / ");
    if (!g.some((r) => r.keys === k && r.desc === desc)) g.push({ keys: k, desc });
  }
  return [...groups].map(([scope, rows]) => ({ scope, rows }));
}
// Saved prefs over defaults: only keys that exist in the defaults with the same type survive; objects merge recursively.
export function mergePrefs(defaults, saved) {
  const out = {};
  for (const [k, d] of Object.entries(defaults)) {
    const v = saved && typeof saved === "object" ? saved[k] : undefined;
    out[k] = d && typeof d === "object" && !Array.isArray(d) ? mergePrefs(d, v) : typeof v === typeof d && v !== null ? v : d;
  }
  return out;
}
// ---- Art-Director overlay (overlay.js) ----
export const AD_DEFAULTS = { on: false, src: "sample", name: "", opacity: 0.5, scale: 1, x: 0, y: 0, rot: 0, mask: true };
const adNum = (v, lo, hi, d) => (Number.isFinite(v) ? Math.min(hi, Math.max(lo, v)) : d);
// Any saved/foreign object -> valid overlay settings (plain JSON, so a session can store them).
export const adClean = (o) => ({
  on: o?.on === true, src: o?.src === "file" ? "file" : "sample", name: typeof o?.name === "string" ? o.name.slice(0, 80) : "", mask: o?.mask !== false,
  opacity: adNum(o?.opacity, 0, 1, AD_DEFAULTS.opacity), scale: adNum(o?.scale, 0.1, 5, 1), x: adNum(o?.x, -100, 100, 0), y: adNum(o?.y, -100, 100, 0), rot: adNum(o?.rot, -180, 180, 0),
});
// Guide image transform; x/y are percent of the box the guide is fitted into.
export const adTransform = (o) => `translate(${o.x}%,${o.y}%) rotate(${o.rot}deg) scale(${o.scale})`;
// Largest centred box of aspect iw:ih inside cw x ch (object-fit: contain), as [x, y, w, h] px.
export function containRect(cw, ch, iw, ih) {
  if (!(iw > 0 && ih > 0)) return [0, 0, cw, ch];
  const s = Math.min(cw / iw, ch / ih);
  return [(cw - iw * s) / 2, (ch - ih * s) / 2, iw * s, ih * s];
}
// Drag by (dx, dy) px inside a box of w x h px; wheel (alt+wheel) multiplies the scale.
export const adDrag = (o, dx, dy, w, h) => ({ ...o, x: adNum(o.x + (dx / w) * 100, -100, 100, 0), y: adNum(o.y + (dy / h) * 100, -100, 100, 0) });
export const adWheel = (o, deltaY) => ({ ...o, scale: adNum(o.scale * Math.exp(-deltaY * 0.002), 0.1, 5, 1) });
export const retryDelayMs =(attempt) => Math.min(10000, 2000 * 2 ** Math.min(attempt, 3)); // 2, 4, 8, 10, 10 ... s
// Agent lines that write or delete on the camera/card: confirm first.
export const isRiskyCmd = (line) => /\b(rm|del|delete|write|wr|format|mkfs|dd|mkdir|mv|flash)\b/i.test(line);

// ---- scopes (scopes.js) ----
// Vectorscope: density[(size-1-cr') * size + cb'] over the NV12 chroma plane (every `step`th 2x2 block).
export function vectorscopeNv12(uv, w, h, size = 128, step = 2) {
  const d = new Uint32Array(size * size), k = size / 256;
  for (let r = 0; r < h >> 1; r += step) for (let c = 0; c < w; c += 2 * step) {
    const i = r * w + c;
    d[(size - 1 - (uv[i + 1] * k | 0)) * size + (uv[i] * k | 0)]++;
  }
  return d;
}
// Where a chroma colour (Cb, Cr offsets from 128, full-range BT.601) lands on the scope, 0..1 from the left / top.
export const vecPos = (cb, cr) => [(128 + cb) / 256, 1 - (128 + cr) / 256];
// RGB parade: three waveforms (cols columns each, 256 levels): p.r[v * cols + c].
export function paradeNv12(y, uv, w, h, cols = 96, step = 4) {
  const p = { r: new Uint32Array(cols * 256), g: new Uint32Array(cols * 256), b: new Uint32Array(cols * 256) };
  const cl = (v) => (v < 0 ? 0 : v > 255 ? 255 : v | 0);
  for (let r = 0; r < h; r += step) for (let x = 0; x < w; x += 2) {
    const Y = y[r * w + x], c = (r >> 1) * w + (x & ~1), cb = uv[c] - 128, cr = uv[c + 1] - 128, col = x * cols / w | 0;
    p.r[cl(Y + 1.402 * cr) * cols + col]++; p.g[cl(Y - 0.344 * cb - 0.714 * cr) * cols + col]++; p.b[cl(Y + 1.772 * cb) * cols + col]++;
  }
  return p;
}
// Sharpness per cell of a cols x rows grid (row-major), the sharpest cell's index and the global score (RMS over the cells).
export function focusCells(y, w, h, cols = 6, rows = 4) {
  const s = [];
  for (let j = 0; j < rows; j++) for (let i = 0; i < cols; i++) s.push(sharpness(y, w, h, [i * w / cols | 0, j * h / rows | 0, (i + 1) * w / cols | 0, (j + 1) * h / rows | 0]));
  let best = 0;
  s.forEach((v, i) => { if (v > s[best]) best = i; });
  return { cells: s, best, global: Math.sqrt(s.reduce((a, v) => a + v * v, 0) / s.length) };
}
// Append (t, v) and drop samples older than spanMs; returns the same array.
export function pushHist(hist, t, v, spanMs = 8000) {
  hist.push([t, v]);
  while (hist.length && hist[0][0] < t - spanMs) hist.shift();
  return hist;
}
// ---- framing helpers: spot meter, aspect masks, .cube LUTs ----
// Assumption: the camera's live view is sRGB-like (display-referred), so linear = sRGB EOTF of the 0..1 luma and
// "middle grey" is 18% linear (about 46% / 46 IRE after the sRGB curve). EV offsets are therefore approximate.
export const srgbToLin = (v) => (v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4);
export const evFromGrey = (luma) => Math.log2(Math.max(srgbToLin(luma), 1e-4) / 0.18);
// Screen fraction (0..1, top left) -> source image fraction under flip and loupe, same maths as the shader.
export function screenToSource(x, y, flip, zoom, center) {
  const vx = flip ? 1 - x : x;
  return [center[0] + (vx - 0.5) / zoom, center[1] + (y - 0.5) / zoom];
}
// A screen-space box [x0, y0, x1, y1] as the source-image box under flip and loupe (clamped to the picture).
export function roiToSource(roi, flip, zoom, center) {
  const a = screenToSource(roi[0], roi[1], flip, zoom, center), b = screenToSource(roi[2], roi[3], flip, zoom, center), c = (v) => Math.min(1, Math.max(0, v));
  return [c(Math.min(a[0], b[0])), c(Math.min(a[1], b[1])), c(Math.max(a[0], b[0])), c(Math.max(a[1], b[1]))];
}
// CSS transform that lays a full-frame overlay over the screen the way the shader shows the source (same maths as screenToSource).
export const viewTransform = (flip, zoom, center) =>
  `${flip ? "translate(100%,0) scale(-1,1) " : ""}translate(${(0.5 - center[0] * zoom) * 100}%,${(0.5 - center[1] * zoom) * 100}%) scale(${zoom})`;
// Mean colour of a (2r+1)^2 box around source fraction (u, v) of a full-range BT.601 NV12 frame (uv is half size, interleaved Cb Cr).
export function spotSample(y, uv, w, h, u, v, r = 2) {
  const cx = Math.min(w - 1, Math.max(0, Math.round(u * (w - 1)))), cy = Math.min(h - 1, Math.max(0, Math.round(v * (h - 1))));
  let sy = 0, sb = 0, sr = 0, n = 0;
  for (let j = Math.max(0, cy - r); j <= Math.min(h - 1, cy + r); j++) for (let i = Math.max(0, cx - r); i <= Math.min(w - 1, cx + r); i++) {
    const o = ((j >> 1) * (w >> 1) + (i >> 1)) * 2;
    sy += y[j * w + i]; sb += uv[o]; sr += uv[o + 1]; n++;
  }
  const Y = sy / n, cb = sb / n - 128, cr = sr / n - 128, c = (x) => Math.min(255, Math.max(0, Math.round(x)));
  return { luma: Y / 255, r: c(Y + 1.402 * cr), g: c(Y - 0.344 * cb - 0.714 * cr), b: c(Y + 1.772 * cb) };
}
export const ASPECTS = { "1:1": 1, "4:5": 0.8, "16:9": 16 / 9, "2.39:1": 2.39, "65:24": 65 / 24 };
// Kept area of an aspect mask inside a screen of aspect `screenAr`, as [x, y, w, h] fractions; null for no mask.
export function aspectRect(name, screenAr = 1.5) {
  const ar = ASPECTS[name];
  if (!ar) return null;
  return ar < screenAr ? [(1 - ar / screenAr) / 2, 0, ar / screenAr, 1] : [0, (1 - screenAr / ar) / 2, 1, screenAr / ar];
}
// Adobe/Resolve .cube 3D LUT -> { size, title, data: Float32Array(size^3 * 3) } with red varying fastest, inputs normalised to 0..1.
export function parseCube(text) {
  let size = 0, title = "", lo = [0, 0, 0], hi = [1, 1, 1];
  const rows = [];
  for (const raw of text.split(/\r?\n/)) {
    const line = raw.replace(/#.*/, "").trim();
    if (!line) continue;
    const p = line.split(/\s+/), k = p[0];
    if (k === "TITLE") title = line.slice(5).trim().replace(/^"|"$/g, "");
    else if (k === "LUT_3D_SIZE") size = Number(p[1]);
    else if (k === "LUT_1D_SIZE") throw new Error("1D LUTs are not supported (need LUT_3D_SIZE)");
    else if (k === "DOMAIN_MIN") lo = p.slice(1, 4).map(Number);
    else if (k === "DOMAIN_MAX") hi = p.slice(1, 4).map(Number);
    else if (/^[-+\d.]/.test(k)) {
      const t = p.slice(0, 3).map(Number);
      if (t.length < 3 || t.some((x) => !Number.isFinite(x))) throw new Error(`Bad LUT row: ${line}`);
      rows.push(t);
    }
  }
  if (!Number.isInteger(size) || size < 2 || size > 129) throw new Error("Missing or invalid LUT_3D_SIZE");
  if (rows.length !== size ** 3) throw new Error(`LUT has ${rows.length} rows, expected ${size ** 3} for size ${size}`);
  const data = new Float32Array(rows.length * 3);
  rows.forEach((t, i) => t.forEach((x, c) => { data[i * 3 + c] = Math.min(1, Math.max(0, (x - lo[c]) / (hi[c] - lo[c] || 1))); }));
  return { size, title, data };
}
// ---- Motion trap (trigger.js) ----
// The ROI (fractions [x0, y0, x1, y1] of the frame) of a Y plane as block means, at most `cells` blocks per side.
export function roiGrid(y, w, h, roi, cells = 48) {
  const X0 = Math.floor(roi[0] * w), Y0 = Math.floor(roi[1] * h);
  const rw = Math.max(1, Math.floor(roi[2] * w) - X0), rh = Math.max(1, Math.floor(roi[3] * h) - Y0);
  const b = Math.max(1, Math.ceil(Math.max(rw, rh) / cells)), gw = Math.max(1, Math.floor(rw / b)), gh = Math.max(1, Math.floor(rh / b));
  const g = new Float32Array(gw * gh);
  for (let j = 0; j < gh; j++) {
    for (let i = 0; i < gw; i++) {
      let s = 0;
      for (let r = 0; r < b; r++) for (let x = 0, p = (Y0 + j * b + r) * w + X0 + i * b; x < b; x++) s += y[p + x];
      g[j * gw + i] = s / (b * b);
    }
  }
  return { g, gw, gh };
}
// cur vs bg (same-size grids): mean absolute difference, share of cells that moved more than `noise` levels, and the
// brightness jump (mean of cur - mean of bg, levels).
export function motionScore(cur, bg, noise = 10) {
  let ad = 0, moved = 0, dm = 0;
  for (let i = 0; i < cur.length; i++) {
    const d = cur[i] - bg[i];
    ad += Math.abs(d);
    dm += d;
    if (Math.abs(d) > noise) moved++;
  }
  const n = cur.length || 1;
  return { mad: ad / n, frac: moved / n, jump: dm / n };
}
// The slowly adapting background, in place: bg += k * (cur - bg).
export function bgAdapt(bg, cur, k = 0.05) {
  for (let i = 0; i < bg.length; i++) bg[i] += k * (cur[i] - bg[i]);
  return bg;
}
// Score 0..100: motion = % of the ROI that changed, lightning = brightness jump in % of full scale.
export const trapScore = (m, lightning) => (lightning ? Math.max(0, (100 * m.jump) / 255) : 100 * m.frac);
// Sensitivity 0..100 (right = more sensitive) -> threshold on trapScore: 25 % at 0, 1 % at 80, 0 at 100.
export const trapThreshold = (sens) => 25 * (1 - sens / 100) ** 2;
// Fire now? t: {armed, busy (a shot in flight), shots, max, last (ms of the last shot), cooldown (ms), thr}.
export const trapFire = (t, score, now) => t.armed && !t.busy && t.shots < t.max && score >= t.thr && score > 0 && now - t.last >= t.cooldown;

// ---- Live average, the ND simulator (trigger.js) ----
// Mean of the last n frames (any planar bytes, e.g. NV12): a ring of copies and a running sum. ema: an exponential mean
// with the weight of an n-frame window (2 / (n + 1)) instead. A change of size or mode starts over.
export function avgPush(a, px, n, ema = false) {
  if (!a.sum || a.sum.length !== px.length || a.ema !== ema) Object.assign(a, { sum: ema ? new Float32Array(px.length) : new Uint32Array(px.length), ring: [], ema, out: new Uint8Array(px.length), count: 0 });
  const { sum, ring, out } = a;
  if (ema) {
    const k = a.count++ ? 2 / (n + 1) : 1;
    for (let i = 0; i < px.length; i++) out[i] = Math.round((sum[i] += k * (px[i] - sum[i])));
    return out;
  }
  let buf = null; // the oldest frame's buffer is recycled for the new copy (no 518 KB allocation per frame)
  while (ring.length >= n) { const old = ring.shift(); for (let i = 0; i < px.length; i++) sum[i] -= old[i]; buf = old; }
  ring.push(buf ? (buf.set(px), buf) : px.slice());
  const m = ring.length, r = m >> 1;
  for (let i = 0; i < px.length; i++) out[i] = ((sum[i] += px[i]) + r) / m;
  a.count = ring.length;
  return out;
}
// Gallery rating filter: all | picked | rejected | hide (not rejected) | s1..s5 (at least N stars). r: {rating, pick} or undefined.
export function ratingFilter(mode, r) {
  const n = /^s[1-5]$/.test(mode) ? +mode[1] : 0;
  return mode === "picked" ? r?.pick === true : mode === "rejected" ? r?.pick === false : mode === "hide" ? r?.pick !== false : n ? (r?.rating ?? 0) >= n : true;
}
// Gallery filters combined (all must hold): rating mode (ratingFilter), colour ("" any, "none", or a colour name) and a
// case-insensitive text over the file name, note and comments.
export function galleryFilter({ mode = "all", color = "", text = "" }, r, name = "") {
  const t = text.trim().toLowerCase();
  const hay = [name, r?.note, ...(r?.comments ?? []).map((c) => c.text)].join("\n").toLowerCase();
  return ratingFilter(mode, r) && (!color || (color === "none" ? !r?.color : r?.color === color)) && (!t || hay.includes(t));
}
// Synchronised zoom/pan of two panes: v {z, x, y} is a CSS transform (translate(x, y) scale(z), origin top-left). Zoom by k keeping
// the pane point (px, py) fixed; z stays within 1..16 and the picture never leaves the pane (w, h = pane size).
export function zoomPan(v, k, px, py, w, h) {
  const z = Math.min(16, Math.max(1, v.z * k)), f = z / v.z;
  return panClamp({ z, x: px - (px - v.x) * f, y: py - (py - v.y) * f }, w, h);
}
export const panClamp = (v, w, h) => ({ z: v.z, x: Math.min(0, Math.max(w - w * v.z, v.x)), y: Math.min(0, Math.max(h - h * v.z, v.y)) });
// Lighten (live composite): per-pixel max of the luma over all frames since the reset; a 2x2 block takes the chroma of the
// frame that last brightened any of its pixels. Starts over on a size change. px is NV12 (w*h luma, then interleaved UV).
export function lightenPush(a, px, w, h) {
  if (!a.out || a.out.length !== px.length || a.w !== w) Object.assign(a, { out: px.slice(), w, count: 0 });
  const { out } = a;
  if (a.count++) {
    for (let r = 0; r < h; r += 2) for (let x = 0; x < w; x += 2) {
      let up = false;
      for (const i of [r * w + x, r * w + x + 1, (r + 1) * w + x, (r + 1) * w + x + 1]) if (px[i] > out[i]) { out[i] = px[i]; up = true; }
      if (up) { const c = w * h + (r >> 1) * w + x; out[c] = px[c]; out[c + 1] = px[c + 1]; }
    }
  }
  return out;
}
// NV12 (full-range BT.601, as gl.js) -> RGBA bytes.
export function nv12ToRgba(nv, w, h, out = new Uint8ClampedArray(w * h * 4)) {
  for (let r = 0; r < h; r++) {
    for (let x = 0; x < w; x++) {
      const Y = nv[r * w + x], c = w * h + (r >> 1) * w + (x & ~1), u = nv[c] - 128, v = nv[c + 1] - 128, o = (r * w + x) * 4;
      out[o] = Y + 1.402 * v; out[o + 1] = Y - 0.344 * u - 0.714 * v; out[o + 2] = Y + 1.772 * u; out[o + 3] = 255;
    }
  }
  return out;
}
// ---- astro focus aid and ETTR advisor ----
// q-th quantile (0..1) of a histogram of counts; returns the bin index.
export function histPercentile(bins, q) {
  let n = 0;
  for (const v of bins) n += v;
  let acc = 0;
  for (let i = 0; i < bins.length; i++) if ((acc += bins[i]) >= q * n) return i;
  return bins.length - 1;
}
export const median = (a) => { const s = [...a].sort((x, y) => x - y), m = s.length >> 1; return s.length ? (s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2) : NaN; };
// ETTR guide from the luma plane: EV left before the 99.5th percentile reaches the clip level, and the % of clipped samples.
// Assumption: the live view is a JPEG-like sRGB rendering, so EV = log2 of the linear ratio; RAW headroom differs, so it is a guide only.
export const CLIP_LUMA = 250;
export function ettr(y, step = 2, clip = CLIP_LUMA) {
  const bins = new Uint32Array(256);
  let n = 0, c = 0;
  for (let i = 0; i < y.length; i += step) { bins[y[i]]++; n++; if (y[i] >= clip) c++; }
  const p = histPercentile(bins, 0.995), lin = (v) => srgbToLin(v / 255);
  return { p995: p, clipped: n ? c / n : 0, ev: Math.log2(lin(clip) / Math.max(lin(p), 1e-4)) };
}
// Stars in a luma plane: local maxima above background + k*noise (median, MAD from a sparse sample), then flux-weighted
// centroid, HFR (flux-weighted mean radius) and FWHM (2.355 sigma from the second moment) in a (2R+1)^2 window.
// Window moments are biased for stars wider than ~R/3 px and by close neighbours; fine for a focus trend.
export function detectStars(y, w, h, { k = 6, max = 30, R = 8, minPeak = 12 } = {}) {
  const smp = new Uint8Array(Math.ceil(y.length / 37)); // typed sort: no boxed numbers or comparator
  for (let i = 0, j = 0; i < y.length; i += 37) smp[j++] = y[i];
  const medT = (a) => { a.sort(); const m = a.length >> 1; return a.length ? (a.length % 2 ? a[m] : (a[m - 1] + a[m]) / 2) : NaN; };
  const bg = medT(smp), noise = 1.4826 * medT(Float32Array.from(smp, (v) => Math.abs(v - bg))) || 1;

  const thr = bg + Math.max(k * noise, minPeak), cand = [];
  for (let r = 1; r < h - 1; r++) for (let x = 1; x < w - 1; x++) {
    const i = r * w + x, v = y[i];
    if (v < thr) continue;
    if (v < y[i - 1] || v <= y[i + 1] || v < y[i - w - 1] || v < y[i - w] || v < y[i - w + 1] || v <= y[i + w - 1] || v <= y[i + w] || v <= y[i + w + 1]) continue;
    cand.push([v, x, r]);
  }
  cand.sort((a, b) => b[0] - a[0]);
  const out = [];
  for (const [peak, x0, r0] of cand) {
    if (out.length >= max) break;
    if (x0 < R || r0 < R || x0 >= w - R || r0 >= h - R) continue;
    let s = 0, sx = 0, sy = 0;
    for (let r = r0 - R; r <= r0 + R; r++) for (let x = x0 - R; x <= x0 + R; x++) {
      const f = y[r * w + x] - bg;
      if (f > noise) { s += f; sx += f * x; sy += f * r; }
    }
    if (!(s > 0)) continue;
    const cx = sx / s, cy = sy / s;
    let sr = 0, sr2 = 0;
    for (let r = r0 - R; r <= r0 + R; r++) for (let x = x0 - R; x <= x0 + R; x++) {
      const f = y[r * w + x] - bg;
      if (f > noise) { const d2 = (x - cx) ** 2 + (r - cy) ** 2; sr += f * Math.sqrt(d2); sr2 += f * d2; }
    }
    if ((peak - bg) / s > 0.85) continue; // one hot pixel, not a star
    out.push({ x: cx, y: cy, peak, flux: s, hfr: sr / s, fwhm: 2.355 * Math.sqrt(sr2 / s / 2) });
  }
  return out;
}
// ---- focus sweep: per-cell sharpness curves over focus positions -> stack range ----
// pos: positions (ascending); curves[c][i]: sharpness of cell c at pos[i]. A cell is a subject when its peak is
// clearly above its own noise floor (the curve median). Width = FWHM of the peak above that floor (interpolated).
export const SWEEP_MAX_STEPS = 60;
export function sweepCell(pos, v) {
  const n = v.length, med = [...v].sort((a, b) => a - b)[n >> 1];
  let k = 0;
  v.forEach((x, i) => { if (x > v[k]) k = i; });
  const peak = v[k], half = med + (peak - med) / 2;
  let p = pos[k]; // parabolic refinement of the peak position
  if (k > 0 && k < n - 1) {
    const [a, b, c] = [v[k - 1], v[k], v[k + 1]], d = a - 2 * b + c;
    if (d < 0) p += (0.5 * (a - c) / d) * (pos[k + 1] - pos[k - 1]) / 2;
  }
  const cross = (dir) => { // position where the curve falls to `half` going up (+1) or down (-1) from the peak
    for (let i = k; i + dir >= 0 && i + dir < n; i += dir) {
      if (v[i + dir] <= half) return pos[i] + (pos[i + dir] - pos[i]) * (v[i] - half) / (v[i] - v[i + dir]);
    }
    return pos[dir > 0 ? n - 1 : 0]; // never falls: clamp to the sweep end
  };
  return { peak, floor: med, pos: p, width: cross(1) - cross(-1), valid: peak > 1.8 * med && peak > 0 };
}
// Proposal: start at the lowest subject peak, step 0.6 x the median curve width (frames overlap), frames cover the span.
export function sweepPlan(pos, curves, maxFrames = 500) {
  const cells = curves.map((v) => sweepCell(pos, v)), ok = cells.filter((c) => c.valid);
  if (!ok.length) return { cells, plan: null };
  const lo = Math.min(...ok.map((c) => c.pos)), hi = Math.max(...ok.map((c) => c.pos));
  const w = ok.map((c) => c.width).sort((a, b) => a - b)[ok.length >> 1];
  const step = Math.max(1, Math.round(0.6 * w)), frames = Math.min(maxFrames, Math.max(2, Math.ceil((hi - lo) / step) + 1));
  return { cells, plan: { start: Math.round(lo), end: Math.round(hi), step, frames } };
}

// ---- tether review + audio cues (review.js) ----
// Synthesized beeps: [frequency Hz, seconds] per note, played one after another.
export const CUES = { tick: [[1000, 0.04]], shot: [[1200, 0.05]], error: [[330, 0.12], [220, 0.2]], warn: [[880, 0.1], [880, 0.1]], stop: [[880, 0.12], [660, 0.12], [440, 0.25]], done: [[660, 0.09], [990, 0.15]] };
// The cue for a temp_level change: only a rise to warn / stop beeps, falling or staying is silent.
export const tempCue = (prev, next) => (TEMP_RANK[next] > 0 && TEMP_RANK[next] > (TEMP_RANK[prev] ?? 0) ? next : null);
// Cue for a job event: "done" or "error" when it ends; null while running or cancelled.
export const jobCue = (state) => ({ done: "done", failed: "error" })[state] ?? null;
// True once per path: a new shot arrives as /api/shoot's answer and as a tether "file" event.
export const isNewShot = (seen, path) => !!path && !seen.has(path) && !!seen.add(path);
// ---- gallery QC (gallery-qc.js): focus mask, clipping mask, colour pins ----
// Sobel magnitude >= thr marks "sharp" pixels; writes 0/1 into out for rows y0..y1 (border pixels stay 0). gray: w*h luma.
export function focusMask(g, w, h, thr, out, y0 = 0, y1 = h) {
  for (let y = Math.max(1, y0); y < Math.min(h - 1, y1); y++) for (let x = 1; x < w - 1; x++) {
    const i = y * w + x;
    const gx = g[i - w + 1] + 2 * g[i + 1] + g[i + w + 1] - g[i - w - 1] - 2 * g[i - 1] - g[i + w - 1];
    const gy = g[i + w - 1] + 2 * g[i + w] + g[i + w + 1] - g[i - w - 1] - 2 * g[i - w] - g[i - w + 1];
    out[i] = Math.hypot(gx, gy) >= thr ? 1 : 0;
  }
}
// 1 = highlight (any channel >= hi), 2 = shadow (all channels <= lo), else 0; rows y0..y1 of an RGBA buffer.
export function clipMask(rgba, w, h, out, y0 = 0, y1 = h, hi = 250, lo = 5) {
  for (let i = y0 * w; i < y1 * w; i++) {
    const r = rgba[4 * i], g = rgba[4 * i + 1], b = rgba[4 * i + 2];
    out[i] = r >= hi || g >= hi || b >= hi ? 1 : r <= lo && g <= lo && b <= lo ? 2 : 0;
  }
}
// sRGB (0-255, D65) -> CIE L*a*b* (D65 white).
export function srgbToLab([r, g, b]) {
  const lin = (v) => { v /= 255; return v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4; };
  const [R, G, B] = [lin(r), lin(g), lin(b)];
  const X = (0.4124564 * R + 0.3575761 * G + 0.1804375 * B) / 0.95047, Y = 0.2126729 * R + 0.7151522 * G + 0.072175 * B, Z = (0.0193339 * R + 0.119192 * G + 0.9503041 * B) / 1.08883;
  const f = (t) => (t > 216 / 24389 ? Math.cbrt(t) : (24389 / 27 * t + 16) / 116);
  const [fx, fy, fz] = [f(X), f(Y), f(Z)];
  return [116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz)];
}
export const deltaE76 = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); // CIE76 (plain Lab distance)
// Mean colour of the (2r+1)^2 patch around normalised (nx, ny): rgb, lab, blown = % pixels with all channels >= 250, white = mean of the weakest channel (255 = fully blown).
export function patchStats(rgba, w, h, nx, ny, r) {
  const cx = Math.round(nx * (w - 1)), cy = Math.round(ny * (h - 1));
  const s = [0, 0, 0]; let n = 0, blown = 0, minSum = 0;
  for (let y = Math.max(0, cy - r); y <= Math.min(h - 1, cy + r); y++) for (let x = Math.max(0, cx - r); x <= Math.min(w - 1, cx + r); x++) {
    const i = 4 * (y * w + x), mn = Math.min(rgba[i], rgba[i + 1], rgba[i + 2]);
    s[0] += rgba[i]; s[1] += rgba[i + 1]; s[2] += rgba[i + 2]; minSum += mn; blown += mn >= 250; n++;
  }
  const rgb = s.map((v) => v / n);
  return { rgb, lab: srgbToLab(rgb), blown: (100 * blown) / n, white: minSum / n };
}
// ---- next-capture look and WB eyedropper (look.js) ----
const lin = (v) => (v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4);
const gam = (v) => (v <= 0.0031308 ? v * 12.92 : 1.055 * v ** (1 / 2.4) - 0.055);
const lk = (v, lo, hi, d) => (Number.isFinite(v) ? Math.min(hi, Math.max(lo, v)) : d);
// White-balance multipliers [r, 1, b] (in linear light, green = 1) that make a grey patch of mean sRGB 0..255 neutral.
export const wbFromPatch = (r, g, b) => {
  const [lr, lg, lb] = [r, g, b].map((v) => Math.max(lin(v / 255), 1e-4));
  return [lk(lg / lr, 0.1, 10, 1), 1, lk(lg / lb, 0.1, 10, 1)];
};
// 256-entry sRGB -> sRGB table of one channel: WB multiplier and EV stops in linear light, then contrast (-0.8..1) around mid-grey.
export function lookTable(ev = 0, contrast = 0, mult = 1) {
  const t = new Uint8Array(256), g = 2 ** ev * mult, k = 1 + contrast;
  for (let i = 0; i < 256; i++) t[i] = Math.round(255 * Math.min(1, Math.max(0, (gam(Math.min(1, lin(i / 255) * g)) - 0.5) * k + 0.5)));
  return t;
}
export const LOOK_DEFAULTS = { on: false, ev: 0, contrast: 0, wb: [1, 1, 1], rawWb: null, quality: "full" };
const wb3 = (w, d) => (Array.isArray(w) && w.length === 3 && w.every((x) => Number.isFinite(x) && x >= 0.05 && x <= 32) ? w.map(Number) : d);
// Any saved/foreign object -> valid look settings (the LUT is not saved: it is a local file).
export const lookClean = (o) => ({
  on: o?.on === true, ev: lk(o?.ev, -3, 3, 0), contrast: lk(o?.contrast, -0.8, 1, 0), wb: wb3(o?.wb, [1, 1, 1]), rawWb: wb3(o?.rawWb, null),
  quality: ["fast", "full", "raw"].includes(o?.quality) ? o.quality : "full",
});
export const lookIdentity = (l, lut) => !lut && !l.ev && !l.contrast && l.wb.every((x) => x === 1);
// Trilinear lookup in a parseCube() LUT; rgb 0..255 in, 0..255 out (written to out[o..o+2]).
export function lutApply(lut, r, g, b, out, o) {
  const n = lut.size, m = n - 1, d = lut.data, p = [r, g, b].map((v) => (v / 255) * m), i0 = p.map((v) => Math.min(m - 1, Math.floor(v))), f = p.map((v, c) => v - i0[c]);
  for (let c = 0; c < 3; c++) {
    let s = 0;
    for (let k = 0; k < 8; k++) {
      const dr = k & 1, dg = (k >> 1) & 1, db = k >> 2;
      s += d[3 * ((i0[0] + dr) + n * ((i0[1] + dg) + n * (i0[2] + db))) + c] * (dr ? f[0] : 1 - f[0]) * (dg ? f[1] : 1 - f[1]) * (db ? f[2] : 1 - f[2]);
    }
    out[o + c] = Math.round(255 * s);
  }
}

/** SmartSave status chip (`State.session.backup`): null = no target; green = all copied, amber = queued, red = last copy failed. */
export function backupChip(b) {
  if (!b?.target) return null;
  if (b.last_error) return { level: "red", text: `backup: ${b.queued} waiting`, title: b.last_error };
  if (b.queued) return { level: "amber", text: `backup: ${b.queued} queued`, title: b.target };
  return { level: "green", text: "backup: in sync", title: b.target };
}

// ---- KP Body photo: its white studio backdrop to transparent (body.js) ----
// Flood fill from the border over light pixels (min channel >= lo), so white lettering on the body stays; each
// filled pixel is un-matted against white for a dark foreground (fg): alpha from its distance to white, colour
// with the white removed, so the anti-aliased edge leaves no light halo. Changes rgba (w*h*4) in place.
export function backdropToAlpha(rgba, w, h, lo = 170, fg = 45) {
  const seen = new Uint8Array(w * h), stack = [];
  const low = (i) => Math.min(rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2]);
  for (let x = 0; x < w; x++) stack.push(x, (h - 1) * w + x);
  for (let y = 0; y < h; y++) stack.push(y * w, y * w + w - 1);
  while (stack.length) {
    const i = stack.pop();
    if (seen[i] || low(i) < lo) continue;
    seen[i] = 1;
    const a = Math.min(1, (255 - low(i)) / (255 - fg));
    for (let c = 0; c < 3; c++) rgba[i * 4 + c] = a > 0 ? 255 - (255 - rgba[i * 4 + c]) / a : 0;
    rgba[i * 4 + 3] = Math.round(a * 255);
    const x = i % w;
    if (x > 0) stack.push(i - 1);
    if (x < w - 1) stack.push(i + 1);
    if (i >= w) stack.push(i - w);
    if (i < w * (h - 1)) stack.push(i + w);
  }
  return rgba;
}

// ---- Studio shell (app.js) ----
// Capture sidebar: folded to icons when the user closed it, or on "auto" below 1440 px; the toggle flips what is seen.
export const sideFolded = (side, narrow) => side === "closed" || (side === "auto" && narrow);
export const sideToggled = (side, narrow) => (sideFolded(side, narrow) ? "open" : "closed");

// A popover of w x h next to its anchor rect: below it, else above, else on the roomier side with a max height;
// x starts at the anchor's left (or ends at its right) and stays 8 px inside the window. Never covers the anchor.
export function popPlace(a, w, h, vw, vh, align = "left", gap = 4, m = 8) {
  w = Math.min(w, vw - 2 * m);
  if (!(a.bottom > 0 && a.top < vh && a.right > 0 && a.left < vw)) a = { left: (vw - w) / 2, right: (vw + w) / 2, top: m, bottom: m }; // hidden or off-screen anchor
  const x = Math.max(m, Math.min(align === "right" ? a.right - w : a.left, vw - w - m));
  const below = vh - a.bottom - gap - m, above = a.top - gap - m;
  if (h <= below) return { x, y: a.bottom + gap, maxH: 0, maxW: w };
  if (h <= above) return { x, y: a.top - gap - h, maxH: 0, maxW: w };
  return below >= above ? { x, y: a.bottom + gap, maxH: Math.max(60, below), maxW: w } : { x, y: m, maxH: Math.max(60, above), maxW: w };
}

// Top-bar temperature: of the three the firmware watches (sensor, body, SD; docs/temperature.md), the one nearest
// its warning limit: worst level first, then the smallest margin to the limit. Short label.
const TEMP_SHORT = { 0: "S", 2: "B", 5: "SD" }, TEMP_WARN = { 0: 60, 2: 60, 5: 68 };
export function tempShown(temps) {
  const rank = (t) => TEMP_RANK[t.level] ?? 0;
  const top = (temps ?? []).filter((t) => t.c != null && t.id in TEMP_WARN).sort((a, b) => rank(b) - rank(a) || (TEMP_WARN[a.id] - a.c) - (TEMP_WARN[b.id] - b.c))[0];
  if (!top) return null;
  return { text: `${TEMP_SHORT[top.id]} ${Math.round(top.c)}°`, name: top.name, c: top.c, level: top.level ?? "ok" };
}

// Live-view dot: frames are late after 3 recent frame intervals, at least 1.5 s.
export const frameStaleMs = (intervalMs) => Math.max(1500, 3 * (intervalMs || 0));
// The frame interval the dot judges by: the median of the last 9 intervals, so a single long stall does not
// stretch it while a lasting slower rate (0.5 fps) takes over after five slow frames.
export function frameIntervals(recent, dtMs, n = 9) {
  const next = [...recent, dtMs].slice(-n);
  const sorted = [...next].sort((a, b) => a - b);
  return { recent: next, intervalMs: sorted[(sorted.length - 1) >> 1] };
}

// ---- runtime mods (mods.js) ----
// The agent's `mod` answer: "mod ok|err ...", then per mod key|label|state|takes|want|min|max|step|t or n|choices|value.
export function parseMods(out) {
  const [head = "", ...rows] = out.trim().split(/\r?\n/);
  const mods = rows.map((r) => r.trim().split("|")).filter((f) => f.length >= 11).map(([key, label, state, takes, want, min, max, step, kind, choices, ...val]) => {
    const names = choices ? choices.split(",") : [];
    return { key, label, state, takes, want: want === "1", min: +min, max: +max, step: +step, value: val.join("|"),
      options: names.map((text, i) => ({ text, value: kind === "t" ? text : String(+min + i) })) };
  });
  return { ok: head.startsWith("mod ok"), msg: head.replace(/^mod (ok|err) ?/, ""), mods };
}
// What the state column says; "unknown" mods change in RAM, but nobody has seen whether the camera follows at once.
export const modStateText = (m) => m.state === "restart" ? "needs restart" : m.state === "on" && m.takes === "unknown" ? "on, effect not known" : m.state;
