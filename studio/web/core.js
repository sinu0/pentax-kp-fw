// Shared by all tabs: DOM helpers, API calls (docs/kp-studio-api.md), log + toast, an event bus, camera files and ratings.
import { parentPath } from "./logic.js";

export const $ = (s, root = document) => root.querySelector(s);
export const $$ = (s, root = document) => root.querySelectorAll(s);
export const el = (tag, props = {}, ...kids) => { const e = Object.assign(document.createElement(tag), props); e.append(...kids); return e; };

// S.demo: the demo.js stand-in or null; S.state: last State; S.tab: "studio" | "gallery" | "auto" | "body" | "dev".
export const S = { demo: null, state: null, tab: "studio" };

// Events: server events from /ws/events ({type: "state" | "log" | "file" | "job"}) plus UI ones ("tab", "files", "onion", "tether").
const bus = {};
export const on = (type, fn) => (bus[type] ||= []).push(fn);
export const emit = (e) => { for (const fn of bus[e.type] || []) fn(e); };

// Key help: every key handler registers its bindings here; the "?" overlay (app.js) is generated from this list.
export const keyHelp = [];
export const registerKeys = (scope, rows) => keyHelp.push(...rows.map(([keys, desc]) => ({ scope, keys, desc })));

// ---- log (Dev tab), filter and pause ----
const logEl = $("#log");
let logFilter = "", logPaused = false, logHeld = [];
const logMatch = (d) => !logFilter || d.textContent.toLowerCase().includes(logFilter);
function logAppend(d) {
  d.hidden = !logMatch(d);
  const atEnd = logEl.scrollTop + logEl.clientHeight >= logEl.scrollHeight - 4;
  logEl.append(d);
  while (logEl.childElementCount > 2000) logEl.firstChild.remove();
  if (atEnd) logEl.scrollTop = logEl.scrollHeight;
}
export function log(text, cls = "ui") {
  const d = el("div", { className: cls, textContent: `${new Date().toLocaleTimeString()}  ${text}` });
  if (!logPaused) return logAppend(d);
  logHeld.push(d);
  if (logHeld.length > 2000) logHeld.shift();
}
export function setLogFilter(f) {
  logFilter = f.trim().toLowerCase();
  for (const d of logEl.children) d.hidden = !logMatch(d);
}
export function setLogPaused(p) {
  logPaused = p;
  if (!p) { logHeld.forEach(logAppend); logHeld = []; }
  return logHeld.length;
}
export const clearLog = () => { logEl.replaceChildren(); logHeld = []; };

// Toasts: stacked, non-blocking; a toast with the same key replaces the old one (dial turns, repeated focus moves).
export function toast(msg, kind = "ok", key = "") {
  const box = $("#toasts");
  if (key) for (const o of box.children) if (o.dataset.key === key) o.remove();
  const t = el("div", { className: `toast ${kind}`, textContent: msg });
  t.dataset.key = key;
  box.append(t);
  while (box.childElementCount > 4) box.firstChild.remove();
  setTimeout(() => t.remove(), kind === "err" ? 6000 : 2500);
}
export function showError(msg) {
  log(msg, "err");
  toast(msg, "err");
}

// ---- HTTP API ----
// Success toasts for user actions, by route: (answer, body) => text, or "" for none.
const OK_TOAST = {
  "/api/shoot": (j) => (j.file ? `Shot saved: ${j.file.split("\\").pop()}` : ""),
  "/api/af": (_, b) => (b.on ? "AF on" : "AF released"),
  "/api/focus": (j, b) => (j.moved === false ? `Focus not moved: ${j.note}` : `Focus ${b.steps > 0 ? "+" : ""}${b.steps} (position ${j.pos ?? "?"})`),
  "/api/dial": (_, b) => `Dial ${b.dial} ${b.val}`,
  "/api/download": (j) => `Downloaded to ${j.local}`,
  "/api/rate": () => "Rating saved",
  "/api/sessions": (j) => `Session ${j.session.name} created`,
  "/api/session/select": (j) => `Session ${j.session.name}`,
  "/api/session": (j) => `Next: ${j.session.sub ? `${j.session.sub}, ` : ""}${j.session.template}`,
  "/api/tether": (_, b) => `Tether ${b.on ? "on" : "off"}${b.auto_download ? ", auto-download" : ""}`,
  "/api/jobs": () => "Job started",
  "/api/emu/knob": (_, b) => `${b.name} = ${b.value}`,
  "/api/sync": () => "KPHB synced",
};
// apiRaw never throws: the JSON answer, or {ok: false, error, status} for HTTP errors, refusals and network failures.
export async function apiRaw(path, body, method) {
  try {
    if (S.demo) return await S.demo.api(path, body, method);
    const init = method || body !== undefined ? { method: method || "POST" } : undefined;
    if (body !== undefined) Object.assign(init, { headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
    const r = await fetch(path, init);
    const j = await r.json().catch(() => ({}));
    return !r.ok || j.ok === false ? { ...j, ok: false, status: r.status, error: j.error || `HTTP ${r.status} ${r.statusText}` } : j;
  } catch (e) {
    return { ok: false, error: e.message };
  }
}
// The answer, or null after showing the error (quiet: no toast, for polling).
export async function api(path, body, { method, quiet } = {}) {
  const j = await apiRaw(path, body, method);
  if (j.ok !== false) {
    const msg = !quiet && !method && OK_TOAST[path.split("?")[0]]?.(j, body ?? {});
    if (msg) toast(msg, "ok", path);
    return j;
  }
  if (!quiet) showError(`${method || (body === undefined ? "GET" : "POST")} ${path.split("?")[0]}: ${j.error || "failed"}`);
  return null;
}
// One ordered queue for /api/key: an "up" never overtakes its "down", and arrow presses go one at a time.
let keyChain = Promise.resolve();
export const sendKey = (body) => (keyChain = keyChain.then(() => api("/api/key", body)));
const q = (path) => encodeURIComponent(path);
// `bytes` (the listed size) keys the caches: a new photo under an old camera path (card formatted) is another URL
export const thumbUrl = (path, size) => (S.demo ? S.demo.thumbUrl(path) : `/api/thumb?path=${q(path)}${size ? `&size=${size}` : ""}${files.get(path)?.size ? `&bytes=${files.get(path).size}` : ""}`);
export const camFileUrl = (path) => (S.demo ? S.demo.camFileUrl(path) : `/api/file?path=${q(path)}`);
export const localUrl = (local) => (S.demo ? S.demo.localUrl(local) : `/${local.split("/").map(q).join("/")}`);

// ---- camera files (gallery, filmstrip) and their ratings ----
export const files = new Map(); // path -> {path, name, size, local, folder}
export const ratings = new Map(); // path -> {rating: 0..5, pick: true | false | null, color, comments} (server annotations)
export function addFiles(list) {
  const added = [];
  for (const f of list) {
    const old = files.get(f.path);
    const name = f.name || f.path.split("\\").pop();
    files.set(f.path, { ...old, ...f, name, local: f.local ?? old?.local ?? null, folder: parentPath(f.path) });
    if (!old) added.push(f.path);
    if (f.rating != null) ratings.set(f.path, { rating: f.rating, pick: f.pick ?? null, color: f.color ?? null, note: f.note ?? "", comments: f.comments ?? [] }); // a sidecar exists
  }
  emit({ type: "files", added, paths: list.map((f) => f.path) });
}

on("file", (e) => addFiles([{ path: e.path, size: e.size, local: e.local }])); // first "file" listener: tabs find the file
// Annotations set anywhere (this UI, a /client viewer), by session file (a camera name repeats across folders).
on("annotation", (e) => {
  for (const f of files.values()) if (f.local === e.local) { ratings.set(f.path, e.ann); emit({ type: "rated", path: f.path }); }
});

export async function download(path) {
  const f = files.get(path);
  if (f?.local) return f.local;
  const j = await api("/api/download", { path });
  if (!j) return null;
  addFiles([{ path, local: j.local }]);
  return j.local;
}

// The sidecar lives next to the downloaded file, so rating downloads first. One call per photo at a time: `p` then `4`
// within one round trip built both bodies from the same old record, and the second sent pick:null over the pick.
const rateQueue = new Map();
export function rate(path, patch) {
  const done = (rateQueue.get(path) ?? Promise.resolve()).then(() => rateNow(path, patch));
  const tail = done.catch(() => false);
  rateQueue.set(path, tail);
  tail.then(() => { if (rateQueue.get(path) === tail) rateQueue.delete(path); });
  return done;
}
async function rateNow(path, patch) {
  const local = await download(path);
  if (!local) return false;
  const r = { rating: 0, pick: null, ...ratings.get(path), ...patch };
  const body = { local, rating: r.rating, pick: r.pick };
  for (const k of ["color", "note"]) if (k in patch) body[k] = patch[k]; // only what changed: the server keeps the rest
  if (!(await api("/api/rate", body))) return false;
  ratings.set(path, r);
  emit({ type: "rated", path });
  return true;
}
export const stars = (n) => "★".repeat(n) + "☆".repeat(5 - n);

// Load an image (thumbnail or session file) for canvas work; resolves to the <img> or null.
export const loadImage = (src) => new Promise((res) => {
  const img = new Image();
  img.onload = () => res(img);
  img.onerror = () => res(null);
  img.src = src;
});

// Pixels of an image scaled down to `w` wide, so sharpness scores compare across preview sizes.
export function imagePixels(img, w = Math.min(640, img.naturalWidth)) {
  const h = Math.max(1, Math.round((img.naturalHeight / img.naturalWidth) * w));
  const c = Object.assign(document.createElement("canvas"), { width: w, height: h }).getContext("2d", { willReadFrequently: true });
  c.drawImage(img, 0, 0, w, h);
  return { w, h, rgba: c.getImageData(0, 0, w, h).data };
}

// Releases keys/AF with a request that survives page unload.
export function beacon(path, body) {
  if (S.demo) return S.demo.api(path, body);
  fetch(path, { method: "POST", keepalive: true, headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) }).catch(() => {});
}

// Live-view renderers: {r: gl.js renderer, tab, view: () => draw options}. Every frame goes to all; the visible one draws.
export const renderers = [];

// RGB histogram (logic.js histNv12/histRgba) as three translucent areas.
export function drawHist(canvas, h) {
  const c = canvas.getContext("2d"), { width: W, height: H } = canvas;
  c.clearRect(0, 0, W, H);
  let max = 1;
  for (const k of "rgb") for (const v of h[k]) if (v > max) max = v;
  c.globalCompositeOperation = "lighter";
  for (const [k, col] of [["r", "rgba(220, 70, 70, 0.55)"], ["g", "rgba(70, 200, 100, 0.5)"], ["b", "rgba(80, 120, 245, 0.6)"]]) {
    c.fillStyle = col;
    c.beginPath();
    c.moveTo(0, H);
    h[k].forEach((v, i) => c.lineTo(((i + 0.5) * W) / 64, H - (v / max) * (H - 2)));
    c.lineTo(W, H);
    c.fill();
  }
  c.globalCompositeOperation = "source-over";
}
