// Host-side scopes and focus tools computed from the NV12 live view (nothing is sent to the camera):
// vectorscope, RGB parade, focus map (per-cell sharpness), focus peak-hold sparkline. Fed by app.js onFrame, ~10 Hz.
import { $ } from "./core.js";
import { vectorscopeNv12, vecPos, paradeNv12, focusCells, pushHist } from "./logic.js";

const on = { vec: false, parade: false, fmap: false };
let last = 0;

// Same contract as app.js `toggle`: restorePrefs clicks the button, so the state lives in aria-pressed.
function tool(id, card, key) {
  const b = $(id);
  b.onclick = () => {
    const v = b.getAttribute("aria-pressed") !== "true";
    on[key] = v; $(card).hidden = !v; b.setAttribute("aria-pressed", v);
  };
}
tool("#t-vec", "#vec-card", "vec");
tool("#t-parade", "#parade-card", "parade");
tool("#t-fmap", "#fmap", "fmap");

// ---- focus map and peak-hold ----
const COLS = 6, ROWS = 4, hist = [];
const fmap = $("#fmap");
for (let i = 0; i < COLS * ROWS; i++) fmap.append(document.createElement("span"));
function drawFmap(f, flip) {
  const max = Math.max(...f.cells, 1e-9), cells = flip ? f.cells.map((_, i) => f.cells[(i / COLS | 0) * COLS + COLS - 1 - i % COLS]) : f.cells;
  const best = flip ? (f.best / COLS | 0) * COLS + COLS - 1 - f.best % COLS : f.best;
  [...fmap.children].forEach((s, i) => {
    s.textContent = cells[i].toFixed(0); s.style.setProperty("--a", (0.45 * cells[i] / max).toFixed(2)); s.classList.toggle("best", i === best);
  });
}
function drawSpark() {
  const cv = $("#focus-spark"), c = cv.getContext("2d"), { width: W, height: H } = cv, t1 = hist.at(-1)[0], span = 8000;
  const max = Math.max(...hist.map((p) => p[1]), 1e-9), pk = hist.reduce((a, p) => (p[1] > a[1] ? p : a));
  const X = (t) => W - ((t1 - t) / span) * W, Y = (v) => H - 4 - (v / max) * (H - 10);
  c.clearRect(0, 0, W, H);
  c.strokeStyle = "#7dd3fc"; c.lineWidth = 1.5; c.beginPath();
  hist.forEach((p, i) => (i ? c.lineTo(X(p[0]), Y(p[1])) : c.moveTo(X(p[0]), Y(p[1])))); c.stroke();
  c.fillStyle = "#f59e0b"; c.beginPath(); c.arc(X(pk[0]), Y(pk[1]), 3.5, 0, 7); c.fill();
  const now = hist.at(-1)[1];
  c.fillStyle = now >= 0.95 * max ? "#22c55e" : "#7dd3fc"; c.beginPath(); c.arc(W - 2, Y(now), 3, 0, 7); c.fill();
  $("#spark-peak").textContent = `peak ${pk[1].toFixed(1)}`;
  $("#spark-now").textContent = `now ${now.toFixed(1)} (${(100 * now / max).toFixed(0)}% of peak)`;
}

const SZ = 192, DS = 64, vecBuf = new OffscreenCanvas(DS, DS); // density grid DS, shown at SZ
const rgbCbCr = (r, g, b) => [-0.169 * r - 0.331 * g + 0.5 * b, 0.5 * r - 0.419 * g - 0.081 * b];
const TARGETS = [["R", 1, 0, 0], ["Yl", 1, 1, 0], ["G", 0, 1, 0], ["Cy", 0, 1, 1], ["B", 0, 0, 1], ["Mg", 1, 0, 1]];
function drawVec(d) {
  const c = $("#vec").getContext("2d"), img = new ImageData(DS, DS);
  let max = 1;
  for (const v of d) if (v > max) max = v;
  for (let i = 0; i < d.length; i++) {
    const v = d[i] ? 110 + 145 * Math.log1p(d[i]) / Math.log1p(max) : 0, o = i * 4; // log: grey fills the centre, colours must stay visible
    img.data[o] = v * 0.7; img.data[o + 1] = v; img.data[o + 2] = v * 0.8; img.data[o + 3] = 255;
  }
  vecBuf.getContext("2d").putImageData(img, 0, 0);
  c.imageSmoothingEnabled = false;
  c.drawImage(vecBuf, 0, 0, SZ, SZ); // 3x3 px dots so thin colour traces show
  c.strokeStyle = "rgba(255,255,255,0.25)"; c.fillStyle = "rgba(255,255,255,0.8)"; c.font = "10px sans-serif"; c.lineWidth = 1;
  c.beginPath(); c.arc(SZ / 2, SZ / 2, SZ * 0.4, 0, 7); c.stroke();
  const skin = 123 * Math.PI / 180; // "I line": where skin tones sit
  c.strokeStyle = "rgba(255,190,120,0.7)";
  c.beginPath(); c.moveTo(SZ / 2, SZ / 2); c.lineTo(SZ / 2 + Math.cos(skin) * SZ * 0.46, SZ / 2 - Math.sin(skin) * SZ * 0.46); c.stroke();
  c.strokeStyle = "rgba(255,255,255,0.8)";
  for (const [n, r, g, b] of TARGETS) { // 75% colour bars
    const [cb, cr] = rgbCbCr(r * 191, g * 191, b * 191), [px, py] = vecPos(cb, cr);
    c.strokeRect(px * SZ - 4, py * SZ - 4, 8, 8);
    c.fillText(n, px * SZ + 6, py * SZ + 3);
  }
}
const PW = 96;
let paradeImg = null;
function drawParade(p) {
  const cv = $("#parade"), c = cv.getContext("2d"), { width: W, height: H } = cv;
  if (!paradeImg || paradeImg.width !== W || paradeImg.height !== H) paradeImg = c.createImageData(W, H);
  const img = paradeImg; new Uint32Array(img.data.buffer).fill(0xff000000); // opaque black (little endian); reused: no 100 KB allocation per draw
  let max = 1;
  for (const k of "rgb") for (const v of p[k]) if (v > max) max = v;
  "rgb".split("").forEach((k, ch) => {
    for (let l = 0; l < 256; l++) for (let x = 0; x < PW; x++) {
      const n = p[k][l * PW + x];
      if (!n) continue; // most of the 3 x 256 x 96 bins are empty
      const v = Math.min(255, Math.sqrt(n / max) * 420), o = ((H - 1 - (l >> 1)) * W + ch * PW + x) * 4;
      img.data[o + ch] = Math.max(img.data[o + ch], v); img.data[o + 3] = 255;
      for (let q = 0; q < 3; q++) if (q !== ch) img.data[o + q] = Math.max(img.data[o + q], v * 0.25);
    }
  });
  c.putImageData(img, 0, 0);
}

export function scopesFrame(lv, view) { // lv: { w, h, y, uv } of an NV12 frame
  const now = performance.now();
  if (now - last < 100 || document.hidden || !lv.uv) return;
  last = now;
  const { w, h, y, uv } = lv;
  const f = focusCells(y, w, h, COLS, ROWS); // also feeds the sparkline, so it always runs (~2 ms)
  pushHist(hist, now, f.global);
  drawSpark();
  if (on.fmap) { fmap.hidden = view.zoom > 1; drawFmap(f, view.flip); } // the loupe zoom would no longer match the cells
  if (on.vec) drawVec(vectorscopeNv12(uv, w, h, DS, 2));
  if (on.parade) drawParade(paradeNv12(y, uv, w, h, PW, 4));
}
