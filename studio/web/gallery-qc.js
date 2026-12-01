// Gallery QC on the displayed preview (or the developed RAW): focus mask (F), clipping warning (E), 1:1 zoom (Space / double click),
// colour pins (C, click the picture) with RGB, L*a*b*, dE76 against a reference frame and a blow-out readout.
import { $, el, S, on, toast, thumbUrl, loadImage, registerKeys } from "./core.js";
import { selected } from "./gallery.js";
import { focusMask, clipMask, rgbaToGray, patchStats, deltaE76 } from "./logic.js";

const MAXW = 1600, MAXPINS = 4; // work resolution (screen-sized; a 6000x4000 preview is downsampled first)
const st = { thr: 80, pins: [], ref: "", focus: false, clip: false, pinMode: false };
const img = $("#g-b"), wrap = $("#g-wrap"), view = $("#g-view");

// ---- UI: three chips before the loupe, a card in the side column, an overlay box over the image ----
const chip = (id, label, key, title) => {
  const b = el("button", { className: "chip", id, title, type: "button" }, label, el("kbd", { textContent: key }));
  b.setAttribute("aria-pressed", false);
  b.setAttribute("aria-keyshortcuts", key);
  return b;
};
const bF = chip("g-focus", "Focus", "F", "Green = sharp edges (Sobel magnitude over the threshold)");
const bE = chip("g-clip", "Clipping", "E", "Red = a channel at 250 or more, blue = all channels at 5 or less");
const bP = chip("g-pins", "Pins", "C", "Then click the picture: up to 4 pins, kept across shots at the same place");
$("#g-loupe").before(bF, bE, bP);
const slider = el("input", { type: "range", min: 10, max: 400, step: 5, value: st.thr, id: "g-thr" });
slider.setAttribute("aria-label", "Focus mask threshold");
const thrVal = el("b", { textContent: st.thr });
const pinBody = el("div");
const refBtn = el("button", { className: "chip", type: "button", textContent: "Set reference = this shot" });
const refName = el("span", { className: "dim small" });
$("#g-qc-sec").append(el("div", { id: "g-qc-card" },
  el("div", { className: "qc-label" }, "Focus mask threshold ", thrVal), slider,
  el("div", { className: "qc-label" }, "Colour pins (dE76 vs reference)"),
  pinBody,
  el("div", { className: "qc-row" }, refBtn, el("button", { className: "chip", type: "button", textContent: "Clear pins", onclick: () => { st.pins = []; refresh(); } })),
  refName));
const box = el("div", { id: "g-qc-box" });
const cv = el("canvas", { id: "g-qc-ov" });
box.append(cv);
wrap.append(box);

export const qcPrefs = () => ({ thr: st.thr, pins: st.pins, ref: st.ref });
export function setQcPrefs(p) {
  st.thr = Math.min(400, Math.max(10, +p?.thr || 80));
  st.pins = (Array.isArray(p?.pins) ? p.pins : []).filter((q) => Array.isArray(q) && q.length === 2 && q.every((v) => v >= 0 && v <= 1)).slice(0, MAXPINS).map((q) => [+q[0], +q[1]]);
  st.ref = typeof p?.ref === "string" ? p.ref : "";
  slider.value = st.thr;
  thrVal.textContent = st.thr;
  refresh();
}

const toggle = (k, b) => { st[k] = !st[k]; b.setAttribute("aria-pressed", st[k]); refresh(); };
bF.onclick = () => toggle("focus", bF);
bE.onclick = () => toggle("clip", bE);
bP.onclick = () => toggle("pinMode", bP);
slider.oninput = () => { st.thr = +slider.value; thrVal.textContent = st.thr; if (st.focus) paint(); };
refBtn.onclick = () => { st.ref = selected() || ""; refresh(); };

// ---- geometry: box = where the picture really is (object-fit: contain, or natural size in the loupe) ----
function layout() {
  const nw = img.naturalWidth, nh = img.naturalHeight;
  if (!nw || wrap.hidden) return false;
  const one = view.classList.contains("one2one"), s = one ? 1 : Math.min(wrap.clientWidth / nw, wrap.clientHeight / nh);
  Object.assign(box.style, { left: `${(wrap.clientWidth - nw * s) / 2}px`, top: `${(wrap.clientHeight - nh * s) / 2}px`, width: `${nw * s}px`, height: `${nh * s}px` });
  return true;
}
let work = null, token = 0;
function grab(im) {
  const w = Math.min(im.naturalWidth, MAXW), h = Math.max(1, Math.round((im.naturalHeight / im.naturalWidth) * w));
  const c = Object.assign(document.createElement("canvas"), { width: w, height: h }).getContext("2d", { willReadFrequently: true });
  c.drawImage(im, 0, 0, w, h);
  return { w, h, rgba: c.getImageData(0, 0, w, h).data };
}
const refCache = { path: "", px: null };
async function refPixels() {
  if (!st.ref) return null;
  if (refCache.path !== st.ref) { refCache.path = st.ref; const im = await loadImage(thumbUrl(st.ref)); refCache.px = im && im.naturalWidth ? grab(im) : null; }
  return refCache.px;
}

// chunked, so a big preview never blocks the UI: 96 rows, then yield
async function paint() {
  const tok = ++token;
  cv.hidden = !(st.focus || st.clip) || !work;
  if (cv.hidden) return;
  const { w, h, rgba } = work, out = new ImageData(w, h), px = out.data;
  const g = st.focus ? rgbaToGray(rgba) : null, fm = g && new Uint8Array(w * h), cm = st.clip ? new Uint8Array(w * h) : null;
  for (let y0 = 0; y0 < h; y0 += 96) {
    const y1 = Math.min(h, y0 + 96);
    if (g) focusMask(g, w, h, st.thr, fm, y0, y1);
    if (cm) clipMask(rgba, w, h, cm, y0, y1);
    for (let i = y0 * w; i < y1 * w; i++) {
      const c = cm?.[i], f = fm?.[i];
      if (c) px.set(c === 1 ? [255, 40, 40, 210] : [40, 110, 255, 210], 4 * i);
      else if (f) px.set([40, 255, 90, 170], 4 * i);
    }
    await new Promise((r) => setTimeout(r));
    if (tok !== token) return;
  }
  cv.width = w; cv.height = h;
  cv.getContext("2d").putImageData(out, 0, 0);
}

const fmt = (a, d = 0) => a.map((v) => v.toFixed(d)).join(" ");
let pinTok = 0;
async function pins() {
  const t = ++pinTok, rp = work && st.pins.length ? await refPixels() : null;
  if (t !== pinTok) return; // a newer refresh owns the table
  box.querySelectorAll(".qc-pin").forEach((n) => n.remove());
  pinBody.replaceChildren();
  refName.textContent = st.ref ? `Reference: ${st.ref.split(/[\\/]/).pop()}` : "No reference yet";
  st.pins.forEach(([x, y], i) => {
    box.append(el("span", { className: "qc-pin", textContent: i + 1, style: `left:${x * 100}%;top:${y * 100}%` }));
    const s = work && patchStats(work.rgba, work.w, work.h, x, y, Math.max(2, Math.round(work.w * 0.004)));
    const rs = rp && patchStats(rp.rgba, rp.w, rp.h, x, y, Math.max(2, Math.round(rp.w * 0.004)));
    const del = el("button", { className: "chip", type: "button", textContent: "×", title: "Remove pin", onclick: () => { st.pins.splice(i, 1); refresh(); } });
    pinBody.append(el("div", { className: "pin-row" },
      el("b", { textContent: `${i + 1}  ` }), s ? `RGB ${fmt(s.rgb)}` : "—", " · ", s && rs ? `ΔE76 ${deltaE76(s.lab, rs.lab).toFixed(1)}` : "ΔE76 —", del, el("br"),
      s ? `L*a*b* ${fmt(s.lab, 1)}` : "", el("br"),
      el("span", { className: s && s.blown >= 50 ? "warn" : "", textContent: s ? `white ${s.white.toFixed(0)}/255 · ${s.blown.toFixed(0)}% clipped` : "", title: "weakest channel (255 = blown) · % of the patch with all channels >= 250" })));
  });
}
function refresh() {
  if (!layout()) { cv.hidden = true; return; }
  if (!work && (st.focus || st.clip || st.pins.length)) work = grab(img);
  paint();
  pins();
}
img.addEventListener("load", () => { work = null; refresh(); });
img.addEventListener("error", () => { work = null; cv.hidden = true; box.querySelectorAll(".qc-pin").forEach((n) => n.remove()); pinBody.replaceChildren(); });
new ResizeObserver(() => layout()).observe(wrap);
on("tab", () => refresh());

// ---- pins, 1:1 zoom ----
let last = [0.5, 0.5], center = null;
const norm = (e) => { const r = box.getBoundingClientRect(); return [(e.clientX - r.left) / r.width, (e.clientY - r.top) / r.height]; };
const inside = (n) => n.every((v) => v >= 0 && v <= 1);
wrap.addEventListener("pointermove", (e) => { const n = norm(e); if (inside(n)) last = n; });
wrap.addEventListener("click", (e) => {
  if (!st.pinMode || e.target.closest("#g-divider")) return;
  const n = norm(e);
  if (!inside(n)) return;
  if (st.pins.length >= MAXPINS) return toast(`${MAXPINS} pins at most: remove one with ×`, "err", "pins");
  st.pins.push(n);
  refresh();
});
function applyCenter() {
  if (center && view.classList.contains("one2one")) {
    view.scrollLeft = center[0] * img.clientWidth - view.clientWidth / 2;
    view.scrollTop = center[1] * img.clientHeight - view.clientHeight / 2;
  }
  center = null;
}
function zoom1(n) {
  center = n;
  const before = img.getAttribute("src");
  $("#g-loupe").click();
  if (img.getAttribute("src") === before) requestAnimationFrame(applyCenter); // same picture: no reload, centre now; else the load listener does it
}
img.addEventListener("load", () => setTimeout(applyCenter));
wrap.addEventListener("dblclick", (e) => { if (!st.pinMode && !e.target.closest("#g-divider")) zoom1(norm(e)); });
registerKeys("Gallery", [["F", "Focus mask (green); the slider sets the threshold"], ["E", "Clipping warning (red highlights, blue shadows)"], ["C", "Colour pins: click the picture, up to 4"], ["Space", "1:1 zoom on the pointer (double click does the same)"]]);
addEventListener("keydown", (e) => {
  if (S.tab !== "gallery" || e.ctrlKey || e.metaKey || e.altKey || e.repeat) return;
  if (e.target.closest?.("input, textarea, select, [contenteditable]") || document.querySelector("dialog[open]")) return;
  const k = e.key.toLowerCase();
  if (k === " ") { if (e.target.closest("button, a, [role=slider]") || wrap.hidden) return; e.preventDefault(); zoom1(last); return; }
  const b = { f: bF, e: bE, c: bP }[k];
  if (b) { e.preventDefault(); b.click(); }
});
