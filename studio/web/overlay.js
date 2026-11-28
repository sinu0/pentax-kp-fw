// Art-Director overlay: a local PNG/SVG/JPG layout guide over the live view and over the photo in the Gallery (single view, Tether Review).
// Settings are one plain JSON object (getAdSettings / setAdSettings) so a session can store them; the guide image itself is a data URL.
// shortcut: guide kept as a data URL in localStorage (about 5 MB limit), a bigger file lasts only until reload; upgrade to IndexedDB if that bites.
import { $, el, on, S, showError } from "./core.js";
import { adClean, adTransform, containRect, adDrag, adWheel, aspectRect, viewTransform } from "./logic.js";

const KEY = "kpstudio.ad", IMG_KEY = "kpstudio.ad.img";
// Built-in sample (3:2): crop frame with centre marks and text-safe boxes.
const SAMPLE = "data:image/svg+xml;utf8," + encodeURIComponent(`<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 300 200"><g fill="none" stroke="#ff3da0" stroke-width="1.5"><rect x="15" y="10" width="270" height="180"/><path d="M150 4v12M150 184v12M9 100h12M279 100h12"/></g><g fill="rgba(255,61,160,.12)" stroke="#ffd23d" stroke-width="1.2" stroke-dasharray="5 3"><rect x="30" y="22" width="130" height="44"/><rect x="190" y="140" width="80" height="38"/></g><g fill="#ffd23d" font-family="sans-serif" font-size="9"><text x="35" y="36">HEADLINE SAFE</text><text x="195" y="154">LOGO</text></g></svg>`);
let s = adClean(null), fileUrl = null;
try { s = adClean(JSON.parse(localStorage.getItem(KEY))); fileUrl = localStorage.getItem(IMG_KEY); } catch { /* storage blocked: defaults */ }
if (s.src === "file" && !fileUrl) s.src = "sample";

const url = () => (s.src === "file" && fileUrl) || SAMPLE;
const save = () => { try { localStorage.setItem(KEY, JSON.stringify(s)); } catch { /* not persisted */ } };
export const getAdSettings = () => ({ ...s });
export function setAdSettings(o) { s = adClean(o); if (s.src === "file" && !fileUrl) s.src = "sample"; lastKey = ""; syncUi(); render(); }

// h.area() = the picture area as a px box [x, y, w, h] inside h.box; the guide is fitted there, then transformed.
function place(h) {
  const [x, y, w, hh] = h.area();
  Object.assign(h.img.style, { left: `${x}px`, top: `${y}px`, width: `${w}px`, height: `${hh}px`, transform: adTransform(s), opacity: s.opacity });
  if (h.img.getAttribute("src") !== url()) h.img.src = url();
  h.box.hidden = !s.on;
}
const hosts = [];
function render() { for (const h of hosts) place(h); $("#t-ad").setAttribute("aria-pressed", s.on); kick(); }
function mk(parent, cls) {
  const h = { box: el("div", { className: `ad-host ${cls}`, hidden: true }), img: el("img", { className: "ad-img", alt: "", draggable: false }) };
  h.box.append(h.img);
  parent.append(h.box);
  hosts.push(h);
  return h;
}

// Live view: the host follows flip and loupe like the shader; the aspect mask limits the picture area.
const screen = $("#screen"), lv = mk(screen, "ad-lv"), aspect = () => $("#grid-aspect")?.value;
lv.area = () => { const r = (s.mask && aspectRect(aspect())) || [0, 0, 1, 1], w = screen.clientWidth, h = screen.clientHeight; return [r[0] * w, r[1] * h, r[2] * w, r[3] * h]; };
let lastKey = "";
let looping = false; // runs only while the guide is on and the page is visible; render() and visibilitychange restart it
function loop() { // cheap: re-places only when view, mask or size changed
  const v = S.view ?? { flip: false, zoom: 1, center: [0.5, 0.5] }, k = [v.flip, v.zoom, v.center, aspect(), screen.clientWidth, s.mask, s.on].join();
  if (k !== lastKey) { lastKey = k; lv.box.style.transform = viewTransform(v.flip, v.zoom, v.center); place(lv); }
  if (s.on && !document.hidden) requestAnimationFrame(loop); else looping = false;
}
const kick = () => { if (!looping) { looping = true; requestAnimationFrame(loop); } };
document.addEventListener("visibilitychange", kick);

// Gallery single view: the guide lies on the photo (object-fit: contain inside #g-wrap), also in 1:1 loupe.
const gw = $("#g-wrap"), gl = mk(gw, "ad-g"), gimg = $("#g-b");
gl.area = () => containRect(gw.clientWidth, gw.clientHeight, gimg.naturalWidth, gimg.naturalHeight);
new ResizeObserver(() => place(gl)).observe(gw);
gimg.addEventListener("load", () => place(gl));

// Edit mode: drag moves the guide, Alt + wheel scales it.
let edit = false;
for (const h of [lv, gl]) {
  let drag = false;
  h.box.addEventListener("pointerdown", (e) => { if (edit) { try { h.box.setPointerCapture(e.pointerId); } catch { /* synthetic */ } drag = true; } });
  h.box.addEventListener("pointerup", () => { if (drag) save(); drag = false; });
  h.box.addEventListener("pointermove", (e) => {
    if (!drag) return;
    const z = h === lv ? S.view?.zoom ?? 1 : 1, [, , w, hh] = h.area();
    s = adDrag(s, e.movementX / z, e.movementY / z, w, hh);
    syncUi(); render();
  });
  h.box.addEventListener("wheel", (e) => { if (edit && e.altKey) { e.preventDefault(); s = adWheel(s, e.deltaY); syncUi(); render(); save(); } }, { passive: false });
}

// ---- popover ----
const SL = [["opacity", "Opacity", 0, 1, 0.01], ["scale", "Scale", 0.1, 5, 0.01], ["x", "X offset %", -100, 100, 0.5], ["y", "Y offset %", -100, 100, 0.5], ["rot", "Rotation °", -180, 180, 0.5]];
const sliders = SL.map(([k, label, min, max, step]) => el("label", {}, label, el("input", { type: "range", min, max, step, "data-k": k, oninput: (e) => { s = adClean({ ...s, [k]: +e.target.value }); render(); }, onchange: save })));
const src = el("select", { id: "ad-src", "aria-label": "Guide", onchange: (e) => { s.src = e.target.value; render(); save(); } }, el("option", { value: "sample", textContent: "Sample layout" }), el("option", { value: "file", textContent: "My file" }));
const maskChk = el("input", { type: "checkbox", onchange: (e) => { s.mask = e.target.checked; lastKey = ""; render(); save(); } });
const editChk = el("input", { type: "checkbox", id: "ad-edit", onchange: (e) => { edit = e.target.checked; for (const h of [lv, gl]) h.box.style.pointerEvents = edit ? "auto" : ""; } });
const file = el("input", { type: "file", id: "ad-file", accept: "image/png,image/svg+xml,image/jpeg", onchange: (e) => {
  const f = e.target.files[0];
  if (!f) return;
  const r = new FileReader();
  r.onload = () => {
    fileUrl = r.result;
    s = { ...s, src: "file", name: f.name };
    try { localStorage.setItem(IMG_KEY, fileUrl); } catch { showError("Guide too large to keep after reload (kept for this session only)"); }
    syncUi(); render(); save();
  };
  r.onerror = () => showError("Could not read the guide file");
  r.readAsDataURL(f);
} });
$("#ad-opts").append(src, el("label", { className: "file" }, "Load PNG / SVG / JPG ", file), ...sliders,
  el("label", { className: "chk" }, maskChk, "Fit inside aspect mask"), el("label", { className: "chk" }, editChk, "Edit: drag, Alt+wheel scales"),
  el("button", { className: "chip", textContent: "Reset position", onclick: () => { s = { ...s, scale: 1, x: 0, y: 0, rot: 0 }; syncUi(); render(); save(); } }));
function syncUi() {
  for (const l of sliders) l.lastChild.value = s[l.lastChild.dataset.k];
  src.value = s.src;
  maskChk.checked = s.mask;
  src.options[1].textContent = s.name ? `My file (${s.name})` : "My file";
  src.options[1].disabled = !fileUrl;
}
$("#t-ad").onclick = () => { s.on = !s.on; lastKey = ""; render(); save(); };
on("shot", () => place(gl));
syncUi();
render();
