// Gallery & Tether tab: folders and files from /api/gallery, lazy thumbnails, split compare A|B with a browser-side
// sharpness score, 1:1 loupe, pick/reject/stars, download, tether, "Send as onion-skin" to Studio.
import { $, $$, el, S, on, emit, api, showError, files, addFiles, ratings, rate, download, stars, thumbUrl, localUrl, loadImage, imagePixels, drawHist, registerKeys } from "./core.js";
import { sharpness, rgbaToGray, histRgba, fmtBytes } from "./logic.js";

let folder = null, list = [], filter = "all", selA = null, selB = null, compare = false, loaded = false;
const scores = new Map(); // path -> {sharp, hist} from the preview

async function load(f) {
  const g = await api(`/api/gallery${f ? `?folder=${encodeURIComponent(f)}` : ""}`);
  if (!g) return;
  loaded = true;
  folder = f || g.folders[0] || null;
  addFiles(g.files);
  list = g.files.map((x) => x.path);
  $("#g-folder").replaceChildren(...g.folders.map((x) => el("option", { value: x, textContent: x, selected: x === folder })));
  renderStrip();
  if (!list.includes(selB)) select(list[0] ?? null);
}
$("#g-folder").onchange = (e) => load(e.target.value);
$("#g-reload").onclick = () => load(folder);
on("tab", (e) => { if (e.tab === "gallery" && !loaded) load(); });

// ---- strip ----
const shown = (p) => {
  const r = ratings.get(p);
  return filter === "all" || (filter === "picked" ? r?.pick === true : r?.pick === false);
};
function renderStrip() {
  $("#g-strip").replaceChildren(...list.filter(shown).map((p) => {
    const f = files.get(p), r = ratings.get(p);
    const img = el("img", { loading: "lazy", alt: "", src: thumbUrl(p, devicePixelRatio > 1.5 ? 640 : 320) });
    img.onerror = () => { img.hidden = true; };
    const b = el("button", { type: "button", className: `film-item${r?.pick === false ? " rejected" : ""}`, title: `${p}\nClick: B · Shift+click: A` },
      el("div", { className: "thumb" }, el("span", { className: "ext", textContent: f.name.split(".").pop() }), img,
        el("span", { className: "stars", textContent: r ? `${r.pick ? "✓ " : ""}${stars(r.rating)}` : "" })),
      el("span", { className: "name", textContent: f.name }));
    const tag = p === selB ? "B" : compare && p === selA ? "A" : "";
    if (tag) b.prepend(el("span", { className: "ab", textContent: compare ? tag : "", hidden: !compare }));
    b.setAttribute("aria-pressed", !!tag);
    b.onclick = (e) => (e.shiftKey ? setA(p) : select(p));
    return el("li", {}, b);
  }));
}
for (const b of $$("[data-filter]")) b.onclick = () => {
  filter = b.dataset.filter;
  for (const x of $$("[data-filter]")) x.setAttribute("aria-pressed", x === b);
  renderStrip();
};

// ---- viewer ----
const srcFor = (p) => {
  const f = files.get(p);
  return $("#g-view").classList.contains("one2one") && f?.local && /\.jpe?g$/i.test(f.name) ? localUrl(f.local) : thumbUrl(p);
};
async function score(p) {
  if (!scores.has(p)) {
    const img = await loadImage(thumbUrl(p));
    if (!img) return null;
    const { w, h, rgba } = imagePixels(img);
    scores.set(p, { sharp: sharpness(rgbaToGray(rgba), w, h, [w / 4 | 0, h / 4 | 0, (3 * w) / 4 | 0, (3 * h) / 4 | 0]), hist: histRgba(rgba, 4) }); // centre half
  }
  return scores.get(p);
}
function select(p) {
  if (compare && selB && p !== selB) selA = selB;
  selB = p;
  show();
}
const exifs = new Map(); // path -> the line, or a promise of it; Exif is read once per file (256 KB over USB)
async function showExif(f) {
  $("#g-exif").textContent = "…";
  if (!exifs.has(f.path)) exifs.set(f.path, api(`/api/exif?path=${encodeURIComponent(f.path)}`, undefined, { quiet: true }).then((j) => {
    if (!j) { exifs.delete(f.path); return "—"; } // no camera now: read again next time
    const e = j.exif || {};
    return [e.shutter, e.aperture, e.iso && `ISO ${e.iso}`, e.focal_mm && `${e.focal_mm} mm`, e.focus_mode, e.af_point && `${e.af_point} pt`, e.af_defocus != null && `defocus ${e.af_defocus}`, e.camera_temp_c != null && `${e.camera_temp_c} °C`].filter(Boolean).join(" · ") || "no Exif";
  }));
  const line = await exifs.get(f.path);
  if (f === files.get(selB)) $("#g-exif").textContent = line;
}
function setA(p) { selA = p; if (!compare) setCompare(true); else show(); }

async function show() {
  const f = selB && files.get(selB), cmp = compare && selA && selA !== selB;
  $("#g-wrap").hidden = !f;
  $("#g-empty").hidden = !!f;
  for (const id of ["#g-onion", "#g-download", "#g-pick", "#g-reject"]) $(id).disabled = !f;
  for (const b of $$("#g-stars button")) b.disabled = !f;
  renderStrip();
  if (!f) return;
  $("#g-b").src = srcFor(selB);
  rawReset(f);
  $("#g-b").alt = f.name;
  $("#g-a").hidden = $("#g-divider").hidden = $("#g-label-a").hidden = !cmp;
  if (cmp) { $("#g-a").src = srcFor(selA); $("#g-a").alt = files.get(selA).name; }
  $("#g-name").textContent = f.name;
  $("#g-name").title = f.path;
  $("#g-size").textContent = fmtBytes(f.size);
  showLocal(f);
  showRating();
  showExif(f);
  const [sb, sa] = await Promise.all([score(selB), cmp ? score(selA) : null]);
  if (f !== files.get(selB)) return; // selection moved on while scoring
  $("#g-sharp").textContent = sb ? sb.sharp.toFixed(1) : "—";
  if (sb) drawHist($("#g-hist"), sb.hist);
  const label = (id, tag, p, s, other) => {
    const sharper = s && other && s.sharp > other.sharp;
    $(id).hidden = false;
    $(id).replaceChildren(`${tag ? `${tag} · ` : ""}${files.get(p).name} · Sharpness ${s ? s.sharp.toFixed(1) : "—"}`,
      ...(sharper ? [" · ", el("span", { className: "sharp", textContent: "SHARPER" })] : []));
  };
  label("#g-label-b", cmp ? "B" : "", selB, sb, cmp && sa);
  if (cmp) label("#g-label-a", "A", selA, sa, sb);
}
function showLocal(f) {
  $("#g-where").textContent = f.local ? "downloaded" : "on the card";
  $("#g-where").title = f.local || f.path;
  $("#g-save").hidden = !f.local;
  if (f.local) { $("#g-save").href = localUrl(f.local); $("#g-save").download = f.name; }
}
function showRating() {
  const r = ratings.get(selB) || { rating: 0, pick: null };
  $("#g-pick").setAttribute("aria-pressed", r.pick === true);
  $("#g-reject").setAttribute("aria-pressed", r.pick === false);
  $$("#g-stars button").forEach((b, i) => b.setAttribute("aria-pressed", i < r.rating));
}

function setCompare(v) {
  compare = v;
  if (v && !selA) selA = list[list.indexOf(selB) + 1] ?? null; // the shot before
  $("#g-compare").setAttribute("aria-pressed", v);
  show();
}
$("#g-compare").onclick = () => setCompare(!compare);
$("#g-loupe").onclick = () => {
  const on1 = !$("#g-view").classList.contains("one2one");
  $("#g-view").classList.toggle("one2one", on1);
  $("#g-loupe").setAttribute("aria-pressed", on1);
  show();
};
// RAW view: /api/raw.jpg develops the original on the host (fetched as a blob so a 501 can toast).
let rawUrl = null;
function rawReset(f) {
  $("#g-raw").hidden = S.demo || !/\.(pef|dng)$/i.test(f.name);
  $("#g-raw").setAttribute("aria-pressed", false);
  $("#g-raw").textContent = "RAW";
  $("#g-rawbadge").hidden = true;
  if (rawUrl) URL.revokeObjectURL(rawUrl);
  rawUrl = null;
}
$("#g-raw").onclick = async () => {
  const b = $("#g-raw"), p = selB;
  if (b.getAttribute("aria-pressed") === "true") return show(); // back to the embedded preview
  b.disabled = true;
  b.textContent = "Developing…";
  const r = await fetch(`/api/raw.jpg?path=${encodeURIComponent(p)}`).catch((e) => ({ ok: false, status: 0, statusText: e.message, json: async () => ({}) }));
  const blob = r.ok ? await r.blob() : null;
  const err = blob ? "" : (await r.json().catch(() => ({}))).error || `HTTP ${r.status} ${r.statusText}`;
  b.disabled = false;
  b.textContent = "RAW";
  if (p !== selB) return;
  if (!blob) return showError(`RAW view: ${err}`);
  rawUrl = URL.createObjectURL(blob);
  $("#g-b").src = rawUrl;
  b.setAttribute("aria-pressed", true);
  $("#g-rawbadge").hidden = false;
};
$("#g-onion").onclick = () => { emit({ type: "onion", path: selB }); emit({ type: "showtab", tab: "studio" }); };

// Divider: drag (pointer capture) or arrow keys.
const wrap = $("#g-wrap"), div = $("#g-divider");
const setSplit = (pct) => {
  pct = Math.max(0, Math.min(100, pct));
  wrap.style.setProperty("--split", `${pct}%`);
  div.setAttribute("aria-valuenow", Math.round(pct));
};
div.onpointerdown = (e) => { div.setPointerCapture(e.pointerId); };
div.onpointermove = (e) => {
  if (!div.hasPointerCapture(e.pointerId)) return;
  const r = wrap.getBoundingClientRect();
  setSplit(((e.clientX - r.left) / r.width) * 100);
};
div.onkeydown = (e) => {
  const d = { ArrowLeft: -2, ArrowRight: 2 }[e.key];
  if (d) { e.preventDefault(); setSplit(Number(div.getAttribute("aria-valuenow")) + d); }
};

// ---- rating, download ----
const doRate = async (patch) => { if (await rate(selB, patch)) { showRating(); showLocal(files.get(selB)); } };
$("#g-pick").onclick = () => doRate({ pick: ratings.get(selB)?.pick === true ? null : true });
$("#g-reject").onclick = () => doRate({ pick: ratings.get(selB)?.pick === false ? null : false });
$("#g-stars").append(...[1, 2, 3, 4, 5].map((n) => {
  const b = el("button", { type: "button", textContent: "★", disabled: true });
  b.setAttribute("aria-label", `${n} star${n > 1 ? "s" : ""}`);
  b.setAttribute("aria-keyshortcuts", String(n));
  b.title = `${n} (key ${n}; 0 clears)`;
  b.onclick = () => doRate({ rating: ratings.get(selB)?.rating === n ? 0 : n });
  return b;
}));
on("rated", renderStrip);
registerKeys("Gallery", [["1-5", "Rate 1-5 stars (same number again clears)"], ["0", "Clear the rating"], ["p", "Pick"], ["x", "Reject"]]);
// keys as in Studio: 1-5 stars (the same number again clears), 0 clears, P pick, X reject
addEventListener("keydown", (e) => {
  if (S.tab !== "gallery" || e.ctrlKey || e.metaKey || e.altKey || e.repeat) return;
  if (e.target.closest?.("input, textarea, select, [contenteditable]")) return;
  const k = e.key.toLowerCase();
  if (k === "0" && selB && ratings.get(selB)?.rating) { e.preventDefault(); doRate({ rating: 0 }); return; }
  const b = k === "p" ? $("#g-pick") : k === "x" ? $("#g-reject") : /^[1-5]$/.test(k) ? $$("#g-stars button")[k - 1] : null;
  if (!b || b.disabled) return;
  e.preventDefault();
  b.click();
});
$("#g-download").onclick = async () => {
  const b = $("#g-download"), p = selB;
  b.disabled = true;
  b.textContent = "Downloading…";
  await download(p);
  b.disabled = false;
  b.textContent = "Download full file";
  if (p === selB) showLocal(files.get(p));
};

// ---- tether: Gallery's two switches and Studio's auto-download switch share one state ----
const tether = { on: false, auto: false };
const showTether = () => {
  $("#g-tether").checked = tether.on;
  for (const c of $$(".tether-auto")) c.checked = tether.on && tether.auto;
};
async function setTether(onv, auto) {
  if (await api("/api/tether", { on: onv, auto_download: auto })) Object.assign(tether, { on: onv, auto });
  showTether();
}
$("#g-tether").onchange = (e) => setTether(e.target.checked, tether.auto);
for (const c of $$(".tether-auto")) c.onchange = (e) => setTether(e.target.checked || tether.on, e.target.checked);

// New files: into the folder list, and shown at once while the tab is open (B moves to A when comparing).
on("file", (e) => {
  const f = files.get(e.path);
  if (!loaded || f.folder !== folder || list.includes(e.path)) return;
  list.unshift(e.path);
  if (S.tab === "gallery") select(e.path);
  else renderStrip();
});
