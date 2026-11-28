// Pure logic of the pro add-ons (addons.js): backdrop evenness grid, barcode-scanner keystrokes, self-timer.

// Mean luma (0..255) of each cell of a cols x rows grid over a w*h luma plane, row-major.
export function gridMeans(y, w, h, cols, rows) {
  const sum = new Float64Array(cols * rows), n = new Uint32Array(cols * rows);
  for (let j = 0; j < h; j++) {
    const r = Math.min(rows - 1, Math.floor((j * rows) / h)) * cols;
    for (let i = 0; i < w; i++) { const c = r + Math.min(cols - 1, Math.floor((i * cols) / w)); sum[c] += y[j * w + i]; n[c]++; }
  }
  return Array.from(sum, (s, c) => (n[c] ? s / n[c] : 0));
}
// Luma is gamma coded; ~2.2 turns it into linear light so a log2 ratio is real EV.
const lin = (v) => (Math.max(v, 0.5) / 255) ** 2.2;
// EV of every cell against the median cell, or against cell `ref` (an index) when given.
export function evGrid(means, ref = null) {
  const l = means.map(lin), s = [...l].sort((a, b) => a - b), mid = s.length >> 1;
  const base = ref != null && l[ref] != null ? l[ref] : s.length % 2 ? s[mid] : (s[mid - 1] + s[mid]) / 2;
  return l.map((v) => Math.log2(v / base));
}
// 0 = within 1/3 EV, 1 = within 2/3, 2 = within 1, 3 = beyond 1 EV.
export const evClass = (ev) => { const a = Math.abs(ev); return a <= 1 / 3 ? 0 : a <= 2 / 3 ? 1 : a <= 1 ? 2 : 3; };
export const EV_COLORS = ["rgba(34,197,94,.45)", "rgba(250,204,21,.5)", "rgba(249,115,22,.55)", "rgba(239,68,68,.6)"];
export const fmtEv = (ev) => (Math.abs(ev) < 0.05 ? "0" : `${ev > 0 ? "+" : "−"}${Math.abs(ev).toFixed(1)}`);
