// Host-side scopes and focus tools computed from the NV12 live view (nothing is sent to the camera):
// vectorscope, RGB parade, focus map (per-cell sharpness), focus peak-hold sparkline. Fed by app.js onFrame, ~10 Hz.
import { $ } from "./core.js";
import { vectorscopeNv12, vecPos, paradeNv12 } from "./logic.js";

const on = { vec: false, parade: false };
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
function drawParade(p) {
  const cv = $("#parade"), c = cv.getContext("2d"), { width: W, height: H } = cv, img = c.createImageData(W, H);
  let max = 1;
  for (const k of "rgb") for (const v of p[k]) if (v > max) max = v;
  "rgb".split("").forEach((k, ch) => {
    for (let l = 0; l < 256; l++) for (let x = 0; x < PW; x++) {
      const v = Math.min(255, Math.sqrt(p[k][l * PW + x] / max) * 420), o = ((H - 1 - (l >> 1)) * W + ch * PW + x) * 4;
      img.data[o + ch] = Math.max(img.data[o + ch], v); img.data[o + 3] = 255;
      for (let q = 0; q < 3; q++) if (q !== ch) img.data[o + q] = Math.max(img.data[o + q], v * 0.25);
    }
  });
  c.putImageData(img, 0, 0);
}

export function scopesFrame(lv) { // lv: { w, h, y, uv } of an NV12 frame
  const now = performance.now();
  if (now - last < 100 || document.hidden || !lv.uv || !(on.vec || on.parade)) return;
  last = now;
  const { w, h, y, uv } = lv;
  if (on.vec) drawVec(vectorscopeNv12(uv, w, h, DS, 2));
  if (on.parade) drawParade(paradeNv12(y, uv, w, h, PW, 4));
}
