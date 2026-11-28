// Pro add-ons (host side, nothing is sent to the camera except Studio's own shoot): backdrop evenness grid,
// QR / barcode SKU naming, capture self-timer. Pure parts live in addons-logic.js.
import { cue } from "./review.js";
import { $, el, S, renderers, api, toast, showError } from "./core.js";
import { containRect } from "./logic.js";
import { gridMeans, evGrid, evClass, EV_COLORS, fmtEv, scanKey, SCAN_IDLE, skuFrom, timerStep } from "./addons-logic.js";

// ---- backdrop evenness: mean luma per grid cell in EV against the median (or centre) cell ----
const evBtn = $("#t-even"), evOv = $("#even-ov"), evCard = $("#even-card"), gwrap = $("#g-wrap"), gimg = $("#g-b");
const gOv = Object.assign(el("canvas", { className: "even-g", hidden: true, width: 720, height: 480 }), { ariaLabel: "Backdrop evenness grid in EV" });
gwrap.append(gOv);
let evOn = false, lastLive = 0;
const gridOpt = () => $("#even-grid").value.split("x").map(Number); // [cols, rows]

function paint(cv, y, w, h, flip) {
  const [cols, rows] = gridOpt(), means = gridMeans(y, w, h, cols, rows);
  const evs = evGrid(means, $("#even-ref").value === "center" ? (rows >> 1) * cols + (cols >> 1) : null);
  const ctx = cv.getContext("2d"), cw = cv.width, ch = cv.height;
  ctx.clearRect(0, 0, cw, ch);
  ctx.font = `${Math.round(ch / 22)}px ui-monospace, monospace`; ctx.textAlign = "center"; ctx.textBaseline = "middle";
  evs.forEach((ev, i) => {
    const x = (flip ? cols - 1 - (i % cols) : i % cols) * (cw / cols), yy = Math.floor(i / cols) * (ch / rows);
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
  const flip = $("#t-flip").getAttribute("aria-pressed") === "true"; // mirror the cells like the live view, never the numbers
  if ((S.view?.zoom ?? 1) > 1) return evOv.getContext("2d").clearRect(0, 0, evOv.width, evOv.height); // zoomed: the grid would not match
  $("#even-spread").textContent = paint(evOv, f.lv.y, f.lv.w, f.lv.h, flip);
}
renderers.push({ r: { frame: evFrame, draw() {} }, tab: null, view: () => null });

// ---- Scan SKU: USB scanner keystrokes or a QR / barcode in the live view set the session's Look ({sub}) ----
const skuBtn = $("#t-sku"), skuBadge = $("#sku-badge");
let scanning = false, st = SCAN_IDLE, detector = null, busy = false, lastScan = 0;
async function setSku(raw) {
  const sku = skuFrom(raw);
  if (!sku) return showError(`Scanned ${JSON.stringify(String(raw).slice(0, 40))} is not a valid Look/SKU (letters, digits, . _ - only)`);
  arm(false);
  if (await api("/api/session", { sub: sku })) toast(`Look/SKU set to ${sku}`, "ok", "sku");
}
function arm(on_) {
  scanning = on_; st = SCAN_IDLE;
  skuBtn.setAttribute("aria-pressed", on_); skuBadge.hidden = !on_;
  if (on_ && !("BarcodeDetector" in window)) toast("QR from the live view is not supported in this browser; a USB barcode scanner still works", "warn", "sku");
  if (on_ && "BarcodeDetector" in window) detector ||= new BarcodeDetector();
}
skuBtn.onclick = () => arm(!scanning);
addEventListener("keydown", (e) => {
  if (!scanning) return;
  if (e.key === "Escape") return arm(false);
  if (e.ctrlKey || e.metaKey || e.altKey) return;
  const r = scanKey(st, e.key, e.timeStamp);
  st = r.st;
  e.preventDefault(); e.stopImmediatePropagation(); // scanner keys must not trigger shortcuts or type into fields
  if (r.code) setSku(r.code);
}, true);
function skuFrame(f) {
  const now = performance.now();
  if (!scanning || !detector || busy || !f.lv || now - lastScan < 400 || document.hidden) return;
  lastScan = now; busy = true;
  const { w, h, y } = f.lv, img = new ImageData(w, h);
  for (let i = 0, d = img.data; i < w * h; i++) { const o = i * 4; d[o] = d[o + 1] = d[o + 2] = y[i]; d[o + 3] = 255; }
  detector.detect(img).then((r) => { if (scanning && r[0]?.rawValue) setSku(r[0].rawValue); }, () => {}).finally(() => { busy = false; });
}
renderers.push({ r: { frame: skuFrame, draw() {} }, tab: null, view: () => null });

// ---- self-timer: the shutter button counts down first; a second click or Esc cancels ----
const shootBtn = $("#shoot"), big = $("#timer-big"), label = $("#shoot-label");
let left = 0, tick = null, release = false;
function stopTimer() { clearInterval(tick); tick = null; big.hidden = true; label.textContent = "SHUTTER"; shootBtn.classList.remove("timing"); }
const show = () => { big.textContent = left; big.hidden = false; label.textContent = `CANCEL ${left}`; };
shootBtn.addEventListener("click", (e) => {
  if (release) return; // our own click after the countdown goes through to app.js
  if (tick) { e.stopImmediatePropagation(); return stopTimer(); }
  left = +$("#timer-s").value;
  if (!left) return;
  e.stopImmediatePropagation();
  shootBtn.classList.add("timing"); show(); cue("tick");
  tick = setInterval(() => {
    const s = timerStep(left);
    left = s.left; cue(s.cue);
    if (!s.fire) return show();
    stopTimer(); release = true; shootBtn.click(); release = false;
  }, 1000);
}, true);
addEventListener("keydown", (e) => { if (e.key === "Escape" && tick) stopTimer(); });
