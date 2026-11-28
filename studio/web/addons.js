// Pro add-ons (host side, nothing is sent to the camera except Studio's own shoot): backdrop evenness grid,
// QR / barcode SKU naming, capture self-timer. Pure parts live in addons-logic.js.
import { $, el, S, on, renderers } from "./core.js";
import { containRect } from "./logic.js";
import { gridMeans, evGrid, evClass, EV_COLORS, fmtEv } from "./addons-logic.js";

// ---- backdrop evenness: mean luma per grid cell in EV against the median (or centre) cell ----
const evBtn = $("#t-even"), evOv = $("#even-ov"), evCard = $("#even-card"), gwrap = $("#g-wrap"), gimg = $("#g-b");
const gOv = Object.assign(el("canvas", { className: "even-g", hidden: true, width: 720, height: 480 }), { ariaLabel: "Backdrop evenness grid in EV" });
gwrap.append(gOv);
let evOn = false, lastLive = 0;
const gridOpt = () => $("#even-grid").value.split("x").map(Number); // [cols, rows]

function paint(cv, y, w, h, f) {
  const [cols, rows] = gridOpt(), means = gridMeans(y, w, h, cols, rows);
  const evs = evGrid(means, $("#even-ref").value === "center" ? (rows >> 1) * cols + (cols >> 1) : null);
  const ctx = cv.getContext("2d"), cw = cv.width, ch = cv.height;
  ctx.clearRect(0, 0, cw, ch);
  ctx.font = `${Math.round(ch / 22)}px ui-monospace, monospace`; ctx.textAlign = "center"; ctx.textBaseline = "middle";
  evs.forEach((ev, i) => {
    const x = (i % cols) * (cw / cols), yy = Math.floor(i / cols) * (ch / rows);
    ctx.fillStyle = EV_COLORS[evClass(ev)]; ctx.fillRect(x + 1, yy + 1, cw / cols - 2, ch / rows - 2);
    ctx.fillStyle = "#fff"; ctx.fillText(fmtEv(ev), x + cw / cols / 2, yy + ch / rows / 2);
  });
  return `${(Math.max(...evs) - Math.min(...evs)).toFixed(1)} EV spread`;
}
evBtn.onclick = () => {
  evOn = evBtn.getAttribute("aria-pressed") !== "true";
  evBtn.setAttribute("aria-pressed", evOn);
  evCard.hidden = evOv.hidden = !evOn;
  if (!evOn) { evOv.getContext("2d").clearRect(0, 0, evOv.width, evOv.height); gOv.hidden = true; } else paintGallery();
};
function paintGallery() {
  gOv.hidden = !evOn || gwrap.hidden || !gimg.naturalWidth;
  if (gOv.hidden) return;
  const [x, y, w, h] = containRect(gwrap.clientWidth, gwrap.clientHeight, gimg.naturalWidth, gimg.naturalHeight);
  Object.assign(gOv.style, { left: `${x}px`, top: `${y}px`, width: `${w}px`, height: `${h}px` });
  const sw = 192, sh = Math.max(2, Math.round((192 * gimg.naturalHeight) / gimg.naturalWidth)), c = new OffscreenCanvas(sw, sh).getContext("2d", { willReadFrequently: true });
  c.drawImage(gimg, 0, 0, sw, sh);
  const px = c.getImageData(0, 0, sw, sh).data, luma = new Uint8Array(sw * sh);
  for (let i = 0; i < luma.length; i++) luma[i] = (px[i * 4] * 77 + px[i * 4 + 1] * 150 + px[i * 4 + 2] * 29) >> 8;
  $("#even-spread").textContent = paint(gOv, luma, sw, sh);
}
gimg.addEventListener("load", paintGallery);
new ResizeObserver(paintGallery).observe(gwrap);
$("#even-grid").onchange = $("#even-ref").onchange = () => { paintGallery(); lastLive = 0; };
function evFrame(f) {
  const now = performance.now();
  if (!evOn || !f.lv || now - lastLive < 150 || document.hidden) return;
  lastLive = now;
  evOv.style.transform = $("#t-flip").getAttribute("aria-pressed") === "true" ? "scaleX(-1)" : ""; // shares the live view's mirror
  if ($("#loupe-x").textContent !== "") return evOv.getContext("2d").clearRect(0, 0, evOv.width, evOv.height); // zoomed: the grid would not match
  $("#even-spread").textContent = paint(evOv, f.lv.y, f.lv.w, f.lv.h);
}
renderers.push({ r: { frame: evFrame, draw() {} }, tab: null, view: () => null });
