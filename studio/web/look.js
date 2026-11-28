// Next-capture look and grey-card WB eyedropper for the Gallery single view (so Tether Review and the RAW view too).
// The picture shown in #g-b is re-drawn through a CPU pass (WB, EV, contrast, optional .cube LUT) and swapped for a blob URL;
// the original (preview URL or host-developed RAW) is kept, files are never changed. In the RAW view the WB is not applied in the
// browser but sent to the host (/api/raw.jpg?wb=r,g,b -> dcraw_emu -r), so it works on the raw data.
import { $, el, S, on, emit, toast, showError, loadImage } from "./core.js";
import { parseCube, lookTable, lookClean, lookIdentity, lutApply, wbFromPatch } from "./logic.js";

let st = lookClean({}), lut = null, lutName = "", srcOrig = "", ours = "", tok = 0, armed = false;
const img = $("#g-b"), wrap = $("#g-wrap");
const rawView = () => $("#g-raw").getAttribute("aria-pressed") === "true";
const curPath = () => $("#g-name").title; // set by gallery.js to the selected file's path

export const lookPrefs = () => ({ ...st });
export const previewSize = () => (st.quality === "fast" ? 720 : undefined); // the Pentax MakerNote preview is 720 px, ~55 KB
export const rawWbQuery = () => (st.rawWb ? `&wb=${st.rawWb.map((v) => +v.toFixed(4)).join(",")}` : "");

// ---- UI ----
const quality = el("select", { id: "g-quality" },
  ...[["fast", "Fast (55 KB preview)"], ["full", "Full embedded"], ["raw", "Host RAW"]].map(([v, t]) => el("option", { value: v, textContent: t })));
quality.setAttribute("aria-label", "Preview quality");
quality.title = "Which picture the single view loads: the small MakerNote preview, the largest embedded JPEG, or the RAW developed on this computer (PEF/DNG)";
$("#g-raw").before(el("label", { className: "inline" }, "Preview ", quality));
const onBox = el("input", { type: "checkbox", id: "g-look-on" });
const slide = (id, min, max, step) => Object.assign(el("input", { type: "range", id, min, max, step }), { oninput: () => { st = lookClean({ ...st, ev: +evS.value, contrast: +cS.value }); sync(); apply(); } });
const evS = slide("g-look-ev", -3, 3, 0.1), cS = slide("g-look-c", -0.8, 1, 0.05);
const evV = el("b"), cV = el("b"), wbV = el("span", { className: "dim small" });
const file = el("input", { type: "file", accept: ".cube", hidden: true });
const eye = el("button", { className: "chip", type: "button", textContent: "WB eyedropper", title: "Then click a neutral grey area of the picture" });
eye.setAttribute("aria-pressed", false);
const chip = (t, f) => el("button", { className: "chip", type: "button", textContent: t, onclick: f });
$(".side").append(el("div", { id: "g-look-card" },
  el("div", { className: "qc-label" }, "Preview look (files are never changed)"),
  el("label", { className: "switch" }, onBox, " Apply to every picture shown, new captures too"),
  el("div", { className: "qc-label" }, "EV ", evV), evS,
  el("div", { className: "qc-label" }, "Contrast ", cV), cS,
  el("div", { className: "qc-row" }, chip("LUT .cube…", () => file.click()), eye,
    chip("Reset look", () => { lut = null; lutName = ""; st = lookClean({ on: st.on, quality: st.quality }); sync(); apply(); emit({ type: "rawwb" }); })),
  wbV, file));
const badge = el("span", { className: "g-label g-rawbadge g-lookbadge", hidden: true });
wrap.append(badge);

function sync() {
  onBox.checked = st.on;
  evS.value = st.ev; cS.value = st.contrast; quality.value = st.quality;
  evV.textContent = (st.ev > 0 ? "+" : "") + st.ev.toFixed(1);
  cV.textContent = (st.contrast > 0 ? "+" : "") + st.contrast.toFixed(2);
  const w = rawView() ? st.rawWb : st.wb, id = !w || w.every((x) => x === 1);
  wbV.textContent = id ? (rawView() ? "WB: camera" : "WB: as shot") : `WB ${rawView() ? "(host RAW) " : ""}R ${w[0].toFixed(2)} B ${w[2].toFixed(2)}`;
}
export function setLookPrefs(p) { st = lookClean(p); sync(); apply(); }
onBox.onchange = () => { st.on = onBox.checked; apply(); };
quality.onchange = () => { st.quality = quality.value; emit({ type: "lookquality" }); };
file.onchange = async () => {
  const f = file.files[0];
  file.value = "";
  if (!f) return;
  try { lut = parseCube(await f.text()); lutName = lut.title || f.name; st.on = true; sync(); apply(); } catch (err) { showError(`LUT ${f.name}: ${err.message}`); }
};

// ---- the pass ----
img.addEventListener("load", () => { if (img.src !== ours) { srcOrig = img.src; apply(); } });
const eff = () => (rawView() ? { ...st, wb: [1, 1, 1] } : st);
async function apply() {
  const t = ++tok, l = eff(), active = st.on && !lookIdentity(l, lut);
  const sg = (v) => (v > 0 ? "+" : "") + v;
  const parts = [lutName && `LUT ${lutName}`, st.ev && `EV ${sg(st.ev.toFixed(1))}`, st.contrast && `contrast ${sg(st.contrast.toFixed(2))}`, !l.wb.every((x) => x === 1) && "WB", rawView() && st.rawWb && "WB host RAW"].filter(Boolean);
  badge.hidden = !st.on || !parts.length;
  badge.textContent = `Look preview: ${parts.join(" · ")}`;
  if (!active) {
    if (ours && img.src === ours) { const o = ours; ours = ""; img.src = srcOrig; URL.revokeObjectURL(o); }
    return;
  }
  const im = srcOrig && await loadImage(srcOrig);
  if (!im || t !== tok) return;
  const { naturalWidth: w, naturalHeight: h } = im, c = Object.assign(document.createElement("canvas"), { width: w, height: h }), g = c.getContext("2d", { willReadFrequently: true });
  g.drawImage(im, 0, 0);
  const d = g.getImageData(0, 0, w, h), px = d.data, tr = l.wb.map((m) => lookTable(l.ev, l.contrast, m)), o = [0, 0, 0];
  for (let i = 0; i < px.length; i += 4) {
    const r = tr[0][px[i]], gg = tr[1][px[i + 1]], b = tr[2][px[i + 2]];
    if (lut) { lutApply(lut, r, gg, b, o, 0); px[i] = o[0]; px[i + 1] = o[1]; px[i + 2] = o[2]; } else { px[i] = r; px[i + 1] = gg; px[i + 2] = b; }
  }
  g.putImageData(d, 0, 0);
  const blob = await new Promise((res) => c.toBlob(res, "image/jpeg", 0.92));
  if (!blob || t !== tok) return;
  const old = ours;
  ours = URL.createObjectURL(blob);
  img.src = ours;
  if (old) URL.revokeObjectURL(old);
}
on("rawwb", sync);
on("tab", sync);

// ---- eyedropper ----
const arm = (v) => { armed = v; eye.setAttribute("aria-pressed", v); wrap.style.cursor = v ? "crosshair" : ""; };
eye.onclick = () => (S.demo && rawView() ? toast("The RAW view is not available in demo mode") : arm(!armed));
wrap.addEventListener("click", async (e) => {
  if (!armed || e.target !== img) return;
  e.stopImmediatePropagation();
  e.preventDefault();
  const r = img.getBoundingClientRect(), nw = img.naturalWidth, nh = img.naturalHeight, s = Math.min(r.width / nw, r.height / nh);
  const fx = (e.clientX - r.left - (r.width - nw * s) / 2) / (nw * s), fy = (e.clientY - r.top - (r.height - nh * s) / 2) / (nh * s);
  if (!(fx >= 0 && fx <= 1 && fy >= 0 && fy <= 1)) return;
  arm(false);
  let im = null;
  if (rawView()) { // sample the unbalanced develop (-r 1 1 1 1), so the multipliers are absolute raw-channel ones
    const rr = await fetch(`/api/raw.jpg?path=${encodeURIComponent(curPath())}&wb=1,1,1`).catch(() => null);
    im = rr?.ok ? await loadImage(URL.createObjectURL(await rr.blob())) : null;
  } else im = await loadImage(srcOrig); // the picture before the look, so the click replaces the old WB
  if (!im) return showError("WB eyedropper: could not read the picture");
  const n = Math.max(3, Math.round(im.naturalWidth * 0.01));
  const sx = Math.min(im.naturalWidth - 2 * n, Math.max(0, Math.round(fx * im.naturalWidth) - n)), sy = Math.min(im.naturalHeight - 2 * n, Math.max(0, Math.round(fy * im.naturalHeight) - n));
  const c = Object.assign(document.createElement("canvas"), { width: 2 * n, height: 2 * n }).getContext("2d", { willReadFrequently: true });
  c.drawImage(im, sx, sy, 2 * n, 2 * n, 0, 0, 2 * n, 2 * n);
  const p = c.getImageData(0, 0, 2 * n, 2 * n).data, m = [0, 0, 0];
  for (let i = 0; i < p.length; i += 4) for (let k = 0; k < 3; k++) m[k] += p[i + k] / (p.length / 4);
  const wb = wbFromPatch(...m);
  st.on = true;
  if (rawView()) { st.rawWb = wb; sync(); emit({ type: "rawwb" }); } else { st.wb = wb; sync(); apply(); }
  toast(`WB from the grey patch: R ×${wb[0].toFixed(2)}, B ×${wb[2].toFixed(2)}`);
}, true);
sync();
