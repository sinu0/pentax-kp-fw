// Gallery & Tether tab: folders and files from /api/gallery, lazy thumbnails, split compare A|B with a browser-side
// sharpness score, 1:1 loupe, pick/reject/stars, download, tether, "Send as onion-skin" to Studio.
import { $, $$, el, S, on, emit, api, showError, files, addFiles, ratings, rate, download, stars, thumbUrl, localUrl, loadImage, imagePixels, drawHist, registerKeys } from "./core.js";
import { previewSize, rawWbQuery, lookPrefs } from "./look.js";
import { backupChip, sharpness, rgbaToGray, histRgba, fmtBytes, galleryFilter, zoomPan, panClamp, renderName, safeName } from "./logic.js";
import { COLORS, COLOR_HEX } from "./client-logic.js";
import { isVideo, parseAvi, wavParts } from "./avi.js";

export const selected = () => selB;
let folder = null, list = [], side = false, selA = null, selB = null, compare = false, loaded = false, loadTok = 0;
const scores = new Map(); // path -> {sharp, hist} from the preview

async function load(f) {
  const t = ++loadTok;
  const g = await api(`/api/gallery${f ? `?folder=${encodeURIComponent(f)}` : ""}`);
  if (!g || t !== loadTok) return; // a quicker second folder change: its answer wins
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
on("review", async (e) => { // "Auto-show newest shot": the newest folder, the new picture in the single view
  emit({ type: "showtab", tab: "gallery" });
  await load();
  if (list.includes(e.path)) select(e.path);
});

// ---- session: switcher, Look/SKU folder and naming template (server: session.rs) ----
let sess = null;
function showSession(s) {
  if (!s) return;
  const switched = sess && sess.name !== s.name;
  sess = s;
  Object.assign($("#session-pill"), { hidden: false, textContent: s.name });
  if (!$("#g-session").contains(document.activeElement)) listSessions();
  for (const [id, v] of [["#g-sub", s.sub], ["#g-template", s.template]]) if (document.activeElement !== $(id)) $(id).value = v;
  if (document.activeElement !== $("#g-backup")) $("#g-backup").value = s.backup?.target ?? "";
  const chip = backupChip(s.backup);
  Object.assign($("#g-backup-chip"), { hidden: !chip, textContent: chip?.text ?? "", title: chip?.title ?? "" });
  $("#g-backup-chip").dataset.level = chip?.level ?? "";
  $("#g-subs").replaceChildren(...s.subs.map((x) => el("option", { value: x })));
  const next = renderName(s.template, { session: s.name, sub: s.sub, date: new Date().toLocaleDateString("sv"), seq: s.seq + 1, orig: "IMGP0001", iso: 100, lens: "35mm" });
  $("#g-next").textContent = next ? `next: ${next}` : "bad template";
  if (switched) { // "downloaded" is per session
    for (const f of files.values()) f.local = null;
    ratings.clear();
    if (loaded) load(folder).then(() => { if (selB) showLocal(files.get(selB)); });
  }
}
let listed = "";
async function listSessions() {
  const j = await api("/api/sessions", undefined, { quiet: true });
  if (!j) return;
  const names = j.sessions.includes(j.current) ? j.sessions : [...j.sessions, j.current]; // today's default exists once something is saved
  if (names.join("/") + j.current === listed) return;
  listed = names.join("/") + j.current;
  $("#g-session").replaceChildren(...names.map((n) => el("option", { value: n, textContent: n, selected: n === j.current })));
}
async function sessionCall(path, body) {
  const j = await api(path, body);
  if (j) return showSession(j.session);
  listed = ""; // refused: show the session as it is
  listSessions();
  if (sess) { $("#g-sub").value = sess.sub; $("#g-template").value = sess.template; $("#g-backup").value = sess.backup?.target ?? ""; }
}
on("state", (s) => { if (s.session && JSON.stringify(s.session) !== JSON.stringify(sess)) showSession(s.session); });
on("tab", (e) => { if (e.tab === "gallery") listSessions(); }); // sessions made by another client or a script
$("#g-session").onchange = (e) => sessionCall("/api/session/select", { name: e.target.value });
$("#g-session-new").onclick = () => {
  const name = prompt("New session name (letters, digits, . _ -)", `${new Date().toLocaleDateString("sv")}_client`)?.trim();
  if (name == null || name === "") return;
  if (!safeName(name)) return showError(`Session name ${JSON.stringify(name)}: letters, digits, . _ - only (no leading dot)`);
  sessionCall("/api/sessions", { name });
};
$("#g-sub").onchange = (e) => {
  const sub = e.target.value.trim();
  if (sub && !safeName(sub)) return showError(`Look ${JSON.stringify(sub)}: letters, digits, . _ - only`);
  sessionCall("/api/session", { sub });
};
$("#g-backup").onchange = (e) => sessionCall("/api/session", { backup: e.target.value.trim() });
$("#g-template").onchange = (e) => sessionCall("/api/session", { template: e.target.value.trim() || "{session}_{sub}_{seq:04}" });

// ---- strip ----
const shown = (p) => galleryFilter({ mode: $("#g-filter").value, color: $("#g-color").value, text: $("#g-text").value }, ratings.get(p), files.get(p)?.name);
function renderStrip() {
  $("#g-strip").replaceChildren(...list.filter(shown).map((p) => {
    const f = files.get(p), r = ratings.get(p);
    const img = isVideo(f.name) && !/\.avi$/i.test(f.name) ? el("span", { className: "vid", textContent: "▶" }) // a MOV: no preview; an AVI: its first frame
      : el("img", { loading: "lazy", alt: "", src: thumbUrl(p, devicePixelRatio > 1.5 ? 640 : 320) });
    img.onerror = () => { img.hidden = true; };
    const notes = (r?.comments || []).map((c) => `\n💬 ${c.from}: ${c.text}`).join("");
    const b = el("button", { type: "button", className: `film-item${r?.pick === false ? " rejected" : ""}`, title: `${p}${notes}\nClick: B · Shift+click: A` },
      el("div", { className: "thumb" }, el("span", { className: "ext", textContent: f.name.split(".").pop() }), img,
        el("span", { className: "stars", textContent: r ? `${r.pick ? "✓ " : ""}${stars(r.rating)}` : "" })),
      el("span", { className: "name", textContent: f.name }));
    const tag = p === selB ? "B" : compare && p === selA ? "A" : "";
    if (tag) b.prepend(el("span", { className: "ab", textContent: compare ? tag : "", hidden: !compare }));
    b.setAttribute("aria-pressed", !!tag);
    if (r?.color) b.style.borderLeft = `4px solid ${COLOR_HEX[r.color]}`; // colour label from Studio or a client
    b.onclick = (e) => (e.shiftKey ? setA(p) : select(p));
    return el("li", {}, b);
  }));
}
$("#g-filter").onchange = $("#g-color").onchange = $("#g-text").oninput = renderStrip; // app.js saves it with the other UI prefs

// ---- side by side: two panes, one zoom/pan (wheel = zoom at the pointer, drag = pan) ----
let sv = { z: 1, x: 0, y: 0 };
const paneApply = () => { for (const id of ["#g-sa", "#g-sb"]) $(id).style.transform = `translate(${sv.x}px, ${sv.y}px) scale(${sv.z})`; };
for (const pane of $$(".g-side .pane")) {
  const pt = (e) => { const r = pane.getBoundingClientRect(); return [e.clientX - r.left, e.clientY - r.top, r.width, r.height]; };
  pane.addEventListener("wheel", (e) => { e.preventDefault(); const [x, y, w, h] = pt(e); sv = zoomPan(sv, Math.exp(-e.deltaY * 0.002), x, y, w, h); paneApply(); }, { passive: false });
  pane.onpointerdown = (e) => { pane.setPointerCapture(e.pointerId); pane.style.cursor = "grabbing"; };
  pane.onpointerup = () => { pane.style.cursor = ""; };
  pane.onpointermove = (e) => {
    if (!pane.hasPointerCapture(e.pointerId)) return;
    sv = panClamp({ ...sv, x: sv.x + e.movementX, y: sv.y + e.movementY }, pane.clientWidth, pane.clientHeight);
    paneApply();
  };
  pane.ondblclick = () => { sv = { z: 1, x: 0, y: 0 }; paneApply(); };
}

// ---- viewer ----
const srcFor = (p) => {
  const f = files.get(p);
  return $("#g-view").classList.contains("one2one") && f?.local && /\.jpe?g$/i.test(f.name) ? localUrl(f.local) : thumbUrl(p, previewSize());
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
  const f = selB && files.get(selB), vid = f && isVideo(f.name);
  const cmp = compare && selA && selA !== selB && !isVideo(files.get(selA)?.name || ""); // a clip has no still to compare
  stopVideo();
  $("#g-vid").hidden = !vid;
  $("#g-wrap").hidden = !f;
  $("#g-empty").hidden = !!f;
  for (const id of ["#g-onion", "#g-download", "#g-pick", "#g-reject"]) $(id).disabled = !f;
  $$("#g-colors button").forEach((b) => (b.disabled = !f));
  for (const b of $$("#g-stars button")) b.disabled = !f;
  renderStrip();
  if (!f) return;
  if (vid) { // a clip: its own player, no preview, sharpness, Exif or compare
    for (const id of ["#g-wrap", "#g-side-wrap", "#g-label-a", "#g-label-b", "#g-raw"]) $(id).hidden = true;
    for (const id of ["#g-sharp", "#g-exif"]) $(id).textContent = "—";
    $("#g-onion").disabled = true;
    $("#g-name").textContent = f.name;
    $("#g-name").title = f.path;
    $("#g-size").textContent = fmtBytes(f.size);
    showLocal(f);
    showRating();
    return showVideo(f);
  }
  $("#g-b").src = srcFor(selB);
  rawReset(f);
  if (lookPrefs().quality === "raw" && !$("#g-raw").hidden) $("#g-raw").click(); // preview quality "Host RAW"
  $("#g-b").alt = f.name;
  const sbs = side && cmp; // the large preview only, never the original
  $("#g-wrap").hidden = !f || sbs;
  $("#g-side-wrap").hidden = !sbs;
  $("#g-side").setAttribute("aria-pressed", side);
  if (sbs) { $("#g-sa").src = thumbUrl(selA); $("#g-sb").src = thumbUrl(selB); $("#g-sa").alt = files.get(selA).name; $("#g-sb").alt = f.name; paneApply(); }
  $("#g-a").hidden = $("#g-divider").hidden = !cmp || side;
  $("#g-label-a").hidden = !cmp;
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
  else { const h = $("#g-hist"); h.getContext("2d").clearRect(0, 0, h.width, h.height); }
  const label = (id, tag, p, s, other) => {
    const sharper = s && other && s.sharp > other.sharp;
    $(id).hidden = false;
    $(id).replaceChildren(`${tag ? `${tag} · ` : ""}${files.get(p).name} · Sharpness ${s ? s.sharp.toFixed(1) : "—"}`,
      ...(sharper ? [" · ", el("span", { className: "sharp", textContent: "SHARPER" })] : []));
  };
  label("#g-label-b", cmp ? "B" : "", selB, sb, cmp && sa);
  if (cmp) label("#g-label-a", "A", selA, sa, sb);
}
// ---- video: .MOV in a <video> (Range from /api/file), .AVI (MJPEG) fetched and drawn frame by frame on a canvas ----
let vplay = null; // the AVI being shown; a new object per file, so a late fetch or frame can tell it is stale
function stopVideo() {
  if (vplay?.snd) { vplay.snd.pause(); URL.revokeObjectURL(vplay.snd.src); }
  vplay = null;
  $("#g-mov").pause();
  $("#g-mov").removeAttribute("src");
  $("#g-mov").load(); // drops the download
}
// The whole clip in 8 MB Range pieces (the server holds at most 256 MB of one read; a clip may be bigger), with progress.
async function fetchRanges(url, size, alive, progress) {
  const out = new Uint8Array(size), step = 8 << 20;
  for (let at = 0; at < size;) {
    const r = await fetch(url, { headers: { Range: `bytes=${at}-${Math.min(size, at + step) - 1}` } });
    if (!r.ok) throw new Error((await r.json().catch(() => ({}))).error || `HTTP ${r.status} ${r.statusText}`);
    const part = new Uint8Array(await r.arrayBuffer());
    if (!alive()) return null;
    if (!part.length) break;
    out.set(part.subarray(0, size - at), at);
    at += part.length;
    progress(at);
  }
  return out.buffer;
}
async function showVideo(f) {
  const avi = /\.avi$/i.test(f.name), url = `/api/file?path=${encodeURIComponent(f.path)}`;
  $("#g-mov").hidden = avi;
  $("#g-avi").hidden = $("#g-vbar").hidden = !avi;
  if (!avi) { $("#g-mov").src = url; return; }
  const me = (vplay = {}), cv = $("#g-avi"), btn = $("#g-play"), label = $("#g-frame");
  btn.disabled = true;
  btn.textContent = "Play";
  label.textContent = "loading…";
  const poster = new Image(); // the first frame (thumb) while the clip downloads
  poster.onload = () => { if (vplay === me && !me.drawn) { cv.width = poster.naturalWidth; cv.height = poster.naturalHeight; cv.getContext("2d").drawImage(poster, 0, 0); } };
  poster.src = thumbUrl(f.path, previewSize());
  const fail = (m) => { label.textContent = ""; showError(`${f.name}: ${m}`); };
  let buf;
  try { buf = await fetchRanges(url, f.size, () => vplay === me, (n) => { label.textContent = `loading ${Math.round((100 * n) / f.size)}%`; }); }
  catch (e) { return vplay === me && fail(e.message); }
  if (vplay !== me || !buf) return;
  let a;
  try { a = parseAvi(buf); } catch (e) { return fail(e.message); }
  const wav = wavParts(buf, a);
  const snd = (me.snd = wav && new Audio(URL.createObjectURL(new Blob(wav, { type: "audio/wav" }))));
  const last = a.frames.length - 1;
  let i = 0, t0 = 0, busy = false;
  const draw = async (k) => { // frame k, dropped when a newer clip was opened meanwhile
    const { o, n } = a.frames[k];
    const bmp = await createImageBitmap(new Blob([new Uint8Array(buf, o, n)], { type: "image/jpeg" })).catch(() => null);
    if (vplay !== me || !bmp) return;
    me.drawn = true;
    cv.width = bmp.width; // a squeezed source (still-LV 2000x800 is 3:2 on screen) is stretched back to its display aspect
    cv.height = a.aspect ? Math.round(bmp.width / a.aspect) : bmp.height;
    cv.getContext("2d").drawImage(bmp, 0, 0, cv.width, cv.height);
    bmp.close();
    label.textContent = `${k + 1} / ${a.frames.length} · ${+a.fps.toFixed(2)} fps`;
  };
  const tick = (t) => {
    if (vplay !== me || !me.playing) return;
    if (snd && !snd.paused && !snd.ended) t0 = t - snd.currentTime * 1000; // the picture follows the sound
    const want = Math.min(last, Math.max(0, Math.floor(((t - t0) * a.fps) / 1000))); // frames the decoder cannot keep up with are skipped
    if (want !== i && !busy) { busy = true; i = want; draw(i).finally(() => { busy = false; }); }
    if (i === last && !busy) { me.playing = false; btn.textContent = "Play"; return; } // the sound of the last frame plays on
    requestAnimationFrame(tick);
  };
  btn.onclick = () => {
    me.playing = !me.playing;
    btn.textContent = me.playing ? "Pause" : "Play";
    if (!me.playing) return snd?.pause();
    if (i >= last) { i = 0; draw(0); }
    t0 = performance.now() - (i * 1000) / a.fps;
    if (snd) { snd.currentTime = i / a.fps; snd.play().catch(() => {}); } // refused: the picture plays alone
    requestAnimationFrame(tick);
  };
  btn.disabled = false;
  draw(0);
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
  $$("#g-colors button").forEach((b) => b.setAttribute("aria-pressed", r.color === b.dataset.color));
  const n = $("#g-note");
  n.disabled = !selB;
  if (document.activeElement !== n) n.value = r.note ?? "";
}

function setCompare(v) {
  compare = v;
  if (v && !selA) selA = list[list.indexOf(selB) + 1] ?? null; // the shot before
  $("#g-compare").setAttribute("aria-pressed", v);
  show();
}
$("#g-compare").onclick = () => { side = false; setCompare(!compare); };
$("#g-side").onclick = () => { side = !side; if (side && !compare) setCompare(true); else { if (!side) setCompare(false); else show(); } };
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
  const r = await fetch(`/api/raw.jpg?path=${encodeURIComponent(p)}${rawWbQuery()}`).catch((e) => ({ ok: false, status: 0, statusText: e.message, json: async () => ({}) }));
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
on("lookquality", () => selB && show());
on("rawwb", () => { if ($("#g-raw").getAttribute("aria-pressed") === "true") { $("#g-raw").setAttribute("aria-pressed", false); $("#g-raw").click(); } }); // new host WB: develop again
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
// colour labels (keys 6-9 red..blue, - purple; the same again clears) and the note (saved when you leave the box)
$("#g-colors").append(...COLORS.map((c, i) => {
  const b = el("button", { type: "button", disabled: true, title: `${c} (key ${i < 4 ? i + 6 : "-"})` });
  b.dataset.color = c;
  b.setAttribute("aria-label", c);
  b.style.background = COLOR_HEX[c];
  b.onclick = () => doRate({ color: ratings.get(selB)?.color === c ? null : c });
  return b;
}));
$("#g-note").onchange = () => selB && doRate({ note: $("#g-note").value });
on("rated", (e) => { renderStrip(); if (e.path === selB) showRating(); }); // also a client viewer's change
registerKeys("Gallery", [["S", "Side by side (A and B, one zoom and pan)"], ["← →", "Previous / next picture (Shift: A)"], ["1-5", "Rate 1-5 stars (same number again clears)"], ["0", "Clear the rating"], ["6-9", "Colour label red, yellow, green, blue (same again clears)"], ["-", "Colour label purple"], ["p", "Pick"], ["x", "Reject"]]);
// keys as in Studio: 1-5 stars (the same number again clears), 0 clears, P pick, X reject
addEventListener("keydown", (e) => {
  if (S.tab !== "gallery" || e.ctrlKey || e.metaKey || e.altKey || e.repeat) return;
  if (e.target.closest?.("input, textarea, select, [contenteditable]") || document.querySelector("dialog[open]")) return;
  const k = e.key.toLowerCase();
  if (e.target.id !== "g-divider" && (k === "arrowleft" || k === "arrowright")) {
    const vis = list.filter(shown), cur = e.shiftKey ? selA : selB, i = vis.indexOf(cur), n = vis[Math.max(0, Math.min(vis.length - 1, (i < 0 ? 0 : i + (k === "arrowright" ? 1 : -1))))];
    if (n) { e.preventDefault(); if (e.shiftKey) setA(n); else select(n); }
    return;
  }
  if (k === "s" && !e.shiftKey) { e.preventDefault(); $("#g-side").click(); return; }
  if (k === "0" && selB && ratings.get(selB)?.rating) { e.preventDefault(); doRate({ rating: 0 }); return; }
  if (/^[6-9-]$/.test(k)) { const b = $$("#g-colors button")[k === "-" ? 4 : k - 6]; if (!b.disabled) { e.preventDefault(); b.click(); } return; }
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
api("/api/state", undefined, { quiet: true }).then((s) => { // the server's tether (on by default), not a guess
  if (s?.tether) { Object.assign(tether, { on: s.tether.on, auto: s.tether.auto_download }); showTether(); }
});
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
