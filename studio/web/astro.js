// Astro focus aid (host side, nothing is sent to the camera): stars in the live view -> median HFR / FWHM, history
// with best-so-far, circles on an overlay. ~10 Hz, top 30 stars. Frames arrive as a renderer entry that never draws.
import { $, renderers } from "./core.js";
import { detectStars, median, pushHist } from "./logic.js";

const btn = $("#t-astro"), ov = $("#astro-ov"), ctx = ov.getContext("2d"), hist = [];
let on = false, last = 0;
btn.onclick = () => { // same contract as scopes.js: restorePrefs clicks the button, the state lives in aria-pressed
  on = btn.getAttribute("aria-pressed") !== "true";
  btn.setAttribute("aria-pressed", on); $("#astro-card").hidden = ov.hidden = !on;
  hist.length = 0; ctx.clearRect(0, 0, ov.width, ov.height);
};

function spark() {
  const cv = $("#astro-spark"), c = cv.getContext("2d"), { width: W, height: H } = cv, span = 30000;
  c.clearRect(0, 0, W, H);
  if (!hist.length) return;
  const t1 = hist.at(-1)[0], max = Math.max(...hist.map((p) => p[1])), best = hist.reduce((a, p) => (p[1] < a[1] ? p : a));
  const X = (t) => W - ((t1 - t) / span) * W, Y = (v) => 4 + (v / max) * (H - 10); // lower HFR = better = lower line
  c.strokeStyle = "#7dd3fc"; c.lineWidth = 1.5; c.beginPath();
  hist.forEach((p, i) => (i ? c.lineTo(X(p[0]), Y(p[1])) : c.moveTo(X(p[0]), Y(p[1])))); c.stroke();
  c.fillStyle = "#22c55e"; c.beginPath(); c.arc(X(best[0]), Y(best[1]), 3.5, 0, 7); c.fill();
  $("#astro-best").textContent = `best ${best[1].toFixed(2)}`;
}

function frame(f) {
  const now = performance.now();
  if (!on || !f.lv || now - last < 100 || document.hidden) return;
  last = now;
  const { w, h, y } = f.lv, st = detectStars(y, w, h, { max: 30 }), zoomed = $("#loupe-x").textContent !== "";
  ov.style.transform = $("#t-flip").getAttribute("aria-pressed") === "true" ? "scaleX(-1)" : ""; // the overlay shares the live view's mirror
  ctx.clearRect(0, 0, ov.width, ov.height);
  $("#astro-n").textContent = `${st.length} star${st.length === 1 ? "" : "s"}`;
  if (!st.length) { $("#astro-hfr").textContent = "HFR —"; $("#astro-fwhm").textContent = "FWHM —"; return spark(); }
  const hfr = median(st.map((s) => s.hfr)), fwhm = median(st.map((s) => s.fwhm));
  $("#astro-hfr").textContent = `HFR ${hfr.toFixed(2)} px`; $("#astro-fwhm").textContent = `FWHM ${fwhm.toFixed(2)} px`;
  pushHist(hist, now, hfr, 30000);
  spark();
  if (zoomed) return; // the loupe moves the picture, the circles would no longer match
  const sx = ov.width / w, sy = ov.height / h;
  ctx.strokeStyle = "#22c55e"; ctx.lineWidth = 1.5;
  for (const s of st) { ctx.beginPath(); ctx.arc(s.x * sx, s.y * sy, Math.max(6, 2.5 * s.hfr) * sx, 0, 7); ctx.stroke(); }
}
renderers.push({ r: { frame, draw() {} }, tab: null, view: () => null });
