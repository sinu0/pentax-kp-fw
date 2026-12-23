// Studio web client (shown as APP_NAME): docs/kp-studio-api.md (v1 + v2). `?demo` swaps the server for demo.js.
// This file: boot, top bar, WebSockets, frames, and the Studio tab. The other tabs live in their own modules.
import { parseKfrm, KFRM_HDR } from "./kfrm.js";
import { createRenderer } from "./gl.js";
import { createDemo } from "./demo.js";
import { $, $$, el, S, on, emit, log, showError, api, sendKey, thumbUrl, files, addFiles, ratings, stars, loadImage, beacon, renderers, drawHist, keyHelp, registerKeys } from "./core.js";
import { ettr, sharpness, histNv12, waveNv12, validateJob, FALSE_COLOR, framingKeys, fmtFraming, FRAMING_STEP, statusScreen, tempChip, tempShown, helpRows, mergePrefs, retryDelayMs, LOOK_DEFAULTS, sideFolded, sideToggled, popPlace, frameStaleMs, frameIntervals } from "./logic.js";
import { APP_NAME } from "./client-logic.js";
import { scopesFrame } from "./scopes.js";
import { initFraming, GUIDE_DEFAULTS } from "./framing.js";
import "./gallery.js";
import "./review.js";
import { lookPrefs, setLookPrefs } from "./look.js";
import { qcPrefs, setQcPrefs } from "./gallery-qc.js";
import { sweepFrame } from "./auto.js";
import "./body.js";
import "./dev.js";
import "./mods.js";
import "./trigger.js";
import "./astro.js";
import "./addons.js";
import "./export.js";
import "./overlay.js";
import "./share.js";
import "./camera.js";

const FEED_FLAGS = { hud: 1, lvosd: 15, clean: 1, osd: 14 }; // KPHB_FRAME P1: LV 1, OSD0 2, OSD1 4, RLE 8
const LV_HALF = 0x20; // KPHB_FRAME P1: LV at half size (lv_wh says the size; agents before it send it whole)
const LV_JPEG = 0x40; // KPHB_FRAME P1: LV hardware JPEG compressed on camera (server decodes to 720x480 NV12)
const FEED_TABS = ["studio", "body"]; // tabs that show the live view; the feed pauses elsewhere
// Studio live view: default to Studio HUD + HW JPEG (60 FPS clean LV in Mode 3, native OSD auto-enabled in Menu/Playback).
const view = S.view = { layer: "hud", half: false, jpeg: true, level: true, peak: false, peakThr: 0.45, peakColor: [0.133, 0.773, 0.369], onion: 0.5, zebra: false, falseColor: false, wave: false, flip: false, refMode: 0, split: 0.5, zoom: 1, center: [0.5, 0.5] };
let feed = null, renderer = null, lastHudInLv = null, lvNow = false, lvPic = false;
// Live view or movie on the LCD: from GUI 3 / 12 until the status screen (1), a menu (74..90) or playback (190, 191), so
// popups in LV and the instant review after a shot (4) keep the picture.
const trackLv = (m) => (lvPic = m === 3 || m === 12 ? true : m === 1 || (m >= 74 && m <= 90) || m === 190 || m === 191 ? false : lvPic); // playback: OSD alone, however entered
// HUD is live view only: outside LV (status screen, menu, playback) Studio shows the camera OSD and goes back to HUD in LV.
const shown = () => (view.layer === "hud" && !lvNow ? { ...view, layer: "osd" } : view);
// Outside LV the camera's own screen shows by default; HUD (1) pressed there toggles Studio's status panel over it.
const panelOn = () => view.layer === "hud" && view.statusPanel && S.state?.gui_mode === 1 && S.tab === "studio";
function markLayer() {
  const eff = panelOn() ? "hud" : shown().layer;
  for (const x of $$("[data-layer]")) x.setAttribute("aria-pressed", x.dataset.layer === eff);
  $('[data-layer="hud"]').classList.toggle("armed", eff !== view.layer);
  updateStatusScreen();
}

// ---- top bar ----
const fmt = (x, digits, unit) => (x == null ? "—" : `${x.toFixed(digits)}${unit}`);
let filmFilled = false, filmAsking = false;
function fillFilm() { // the newest folder fills the filmstrip; retried on state events until it worked, one call at a time
  if (filmAsking) return;
  filmAsking = true;
  api("/api/gallery", undefined, { quiet: true }).then((g) => {
    filmAsking = false;
    if (!g || filmFilled) return;
    filmFilled = true;
    const recent = g.files.slice(0, 30).reverse();
    addFiles(recent);
    for (const f of recent) filmAdd(f.path);
    strip.scrollTop = strip.scrollHeight; // the newest row in view
  });
}
function setState(s) {
  S.state = s;
  if (s?.connected && !filmFilled) fillFilm();
  const pill = $("#conn");
  if (!s) {
    pill.dataset.state = "down";
    $("#conn-text").textContent = "Server offline";
    $("#link-text").textContent = "—";
    setBattery();
    return;
  }
  pill.dataset.state = s.connected ? "live" : "off";
  $("#conn-text").textContent = s.connected ? "PENTAX KP" : "No camera";
  $("#link-text").textContent = !s.connected ? "—" : s.demo ? "DEMO" : s.usb === "emu" ? "QEMU" : "USB";
  $("#link").title = s.connected
    ? `${s.demo ? "Demo feed" : s.usb === "emu" ? "QEMU emulator" : "USB PTP"}${s.usb && s.usb !== "emu" ? ` ${s.usb}` : ""} · ${fmt(s.fps, 1, " FPS")} · ${fmt(s.frame_ms, 0, " ms")}`
    : "Camera link: none";
  pill.title = [s.error, `GUI mode ${s.gui_mode ?? "—"} ${s.gui_mode_name ?? ""} · board ${s.board ?? "—"} · uptime ${fmt(s.uptime_ms && s.uptime_ms / 1000, 0, " s")}`].filter(Boolean).join("\n");
  $("#emu-card").hidden = s.usb !== "emu"; // QEMU knobs exist only behind --emu (docs/kp-studio-api.md)
  $("#sd").textContent = s.sd_free == null ? "—" : `${(s.sd_free / 1e9).toFixed(1)} GB`;
  setBattery();
  setTemps();
  updateHud();
  markLayer(); // also the status panel
  const k = 2 * (s.gui_mode === 3 || s.gui_mode === 12) + trackLv(s.gui_mode); // feed flags depend on both
  if (k !== lastHudInLv) {
    lastHudInLv = k;
    sendFeedCtl();
  }
}
function setBattery() {
  const b = S.state?.battery ?? S.exposure?.battery;
  if (b != null) $("#battery").textContent = typeof b === "number" ? `${b}%` : b; // keep the last value through a missing read
  const stale = !S.state?.connected;
  $("#battery").parentElement.classList.toggle("stale", stale);
  $("#battery").parentElement.title = stale ? "Battery: last known value (camera not connected)" : "Battery charge or DC power";
}
// Top-bar chip coloured by level, popover with all 7 (docs/kp-studio-api.md "temps")
function setTemps() {
  const t = tempChip(S.state?.temps);
  const shown = tempShown(S.state?.temps); // the reading nearest its limit: the chip shows and colours by it
  $("#temp-v").textContent = shown?.text ?? (t.text === "—" ? "—" : "n/a");
  $("#temp").dataset.level = shown?.level ?? "";
  $("#temp").title = `Camera temperatures${shown ? `, nearest its limit: ${shown.name} ${shown.c.toFixed(1)} °C (${shown.level})` : ""}. Sensor, body, SD: ${t.text}`;
  $("#temp-rows").replaceChildren(...t.rows.map((r) => el("tr", { className: r.level }, ...[r.name, r.c, r.ad, r.level || "—"].map((x) => el("td", { textContent: x })))));
}

on("state", setState);
on("log", (e) => log(e.text, "cam"));
on("file", (e) => {
  log(`new file ${e.path} (${((e.size || 0) / 1e6).toFixed(1)} MB)${e.local ? ` -> ${e.local}` : ""}`, "cam");
  filmAdd(e.path, true);
});
on("job", (e) => log(`job ${e.id} ${e.state} ${e.done}/${e.total}${e.msg ? ` ${e.msg}` : ""}`, "cam"));

// ---- WebSockets (reconnect with backoff 2, 4, 8, 10 s) and the connection banner ----
const wsUrl = (p) => `${location.protocol === "https:" ? "wss" : "ws"}://${location.host}${p}`;
const retryAt = {}; // socket name -> when it retries (ms); present = down
function banner() {
  const b = $("#conn-banner"), at = Object.values(retryAt);
  const camDown = S.state && S.state.connected === false;
  b.hidden = !at.length && !camDown;
  if (b.hidden) return;
  const s = Math.max(0, Math.ceil((Math.min(...at) - Date.now()) / 1000));
  b.textContent = at.length ? `Server connection lost: ${Object.keys(retryAt).join(", ")} — reconnecting${s ? ` in ${s} s` : "…"}` : `Camera disconnected${S.state?.error ? `: ${S.state.error}` : ""} — reconnecting…`; // the server says why (e.g. no emulator link)
}
setInterval(banner, 500);
on("state", banner);
function reconnecting(name, connect, n) {
  const d = retryDelayMs(n);
  retryAt[name] = Date.now() + d;
  banner();
  setTimeout(connect, d);
}
let evTries = 0, feedTries = 0;
function connectEvents() {
  const ws = new WebSocket(wsUrl("/ws/events"));
  ws.onopen = () => { evTries = 0; delete retryAt.events; banner(); emit({ type: "reconnected" }); }; // events missed while down: views re-read
  ws.onmessage = (m) => {
    try { emit(JSON.parse(m.data)); } catch (err) { showError(`/ws/events: ${err.message}`); }
  };
  ws.onclose = () => { setState(null); reconnecting("events", connectEvents, evTries++); };
}
function connectFeed() {
  feed = new WebSocket(wsUrl("/ws/feed"));
  feed.binaryType = "arraybuffer";
  feed.onopen = () => { feedTries = 0; delete retryAt.feed; banner(); sendFeedCtl(); };
  feed.onmessage = (m) => { if (m.data instanceof ArrayBuffer) onFrame(m.data); };
  feed.onclose = () => { feed = null; reconnecting("feed", connectFeed, feedTries++); };
}
function feedSend(msg) {
  if (S.demo) S.demo.feed(msg);
  else if (feed?.readyState === WebSocket.OPEN) feed.send(JSON.stringify(msg));
}
let lastFrame = { mode: null, t: -1e9 }; // the newest frame's GUI mode: /ws/events can lag /ws/feed (a paused feed's is stale)
function sendFeedCtl(mode = performance.now() - lastFrame.t < 1000 ? lastFrame.mode : S.state?.gui_mode) { // onFrame passes its frame's mode: the state socket can lag it
  const lvOpt = view.jpeg ? LV_JPEG : view.half ? LV_HALF : 0;
  const inLv = mode === 3 || mode === 12; // the OSD choice; the picture follows lvPic (setState, onFrame)
  const base = S.tab === "body" ? FEED_FLAGS.lvosd
    : view.layer === "hud" ? (inLv ? FEED_FLAGS.clean : FEED_FLAGS.lvosd)
    : FEED_FLAGS[view.layer];
  feedSend({ flags: lvPic ? base | lvOpt : base & ~1 }); // the picture only in live view and movie; elsewhere the OSD alone
  feedSend({ pause: !(FEED_TABS.includes(S.tab) || S.sweeping) || document.hidden }); // no USB frame polling while nobody looks
}
document.addEventListener("visibilitychange", () => sendFeedCtl());
on("sweep", () => sendFeedCtl()); // the focus sweep reads live-view frames on the Automation tab

// ---- frames ----
const tel = { frames: 0, bytes: 0, hits: 0, t0: performance.now(), lastErr: "", n: 0, sharp: null };
function onFrame(buf) {
  let f;
  try { f = parseKfrm(buf); } catch (e) {
    if (e.message !== tel.lastErr) showError((tel.lastErr = e.message)); // one toast per distinct error, not 30/s
    return;
  }
  tel.lastErr = "";
  for (const r of renderers) { r.r.frame(f); if (r.tab === S.tab) r.r.draw(r.view()); }
  if (f.lv && S.tab === "studio" && ++tel.n % 4 === 0) {
    const { w, h, y, uv } = f.lv;
    tel.sharp = sharpness(y, w, h, [w / 3 | 0, h / 3 | 0, (2 * w) / 3 | 0, (2 * h) / 3 | 0]); // centre third
    const hist = histNv12(y, uv, w, h);
    drawHist($("#hist"), hist);
    const pct = (x) => `${((100 * x) / hist.n).toFixed(0)}%`;
    $("#h-lo").textContent = pct(hist.lo);
    $("#h-mid").textContent = pct(hist.mid);
    $("#h-hi").textContent = pct(hist.hi);
    const et = ettr(y);
    $("#ettr-ev").textContent = et.ev > 0.05 ? `+${et.ev.toFixed(1)} EV to clip` : "at clip level";
    $("#ettr-ev").className = et.ev > 0.05 ? "" : "warn";
    $("#ettr-clip").textContent = `${(100 * et.clipped).toFixed(et.clipped && et.clipped < 0.1 ? 1 : 0)}% clipped`;
    if (view.wave) drawWave($("#wave"), waveNv12(y, w, h));
  }
  if (f.lv) sweepFrame(f.lv);
  if (f.lv && S.tab === "studio") scopesFrame(f.lv, view); // own ~10 Hz throttle
  lastFrame = { mode: f.guiMode, t: performance.now() };
  const inLv = f.guiMode === 3 || f.guiMode === 12;
  if (inLv !== lvNow) { lvNow = inLv; markLayer(); }
  const k = 2 * inLv + trackLv(f.guiMode);
  if (k !== lastHudInLv) {
    lastHudInLv = k;
    sendFeedCtl(f.guiMode);
  }
  updateHud(!!f.lv && f.guiMode === 3);
  if (f.lv) aids.frame();
  tel.frames++;
  tel.bytes += f.bytes;
  const now0 = performance.now();
  const fdt = now0 - (tel.last ?? now0);
  if (tel.last) ({ recent: tel.ivs, intervalMs: tel.gap } = frameIntervals(tel.ivs ?? [], fdt)); // median of recent intervals
  tel.last = now0;
  if (!f.osd[0] && !f.osd[1] && (f.osdActive[0] || f.osdActive[1])) tel.hits++;
  const now = performance.now(), dt = (now - tel.t0) / 1000;
  if (dt >= 1) {
    const osdBytes = f.bytes - KFRM_HDR - (f.lv ? (f.lv.w * f.lv.h * 3) / 2 : 0);
    const usbMbps = S.state?.usb_mbps;
    const lvKb = S.state?.lv_usb_kb;
    $("#telemetry").dataset.lv = f.lv ? "on" : "off";
    $("#telemetry").replaceChildren(...[
      ["t-lv", f.lv ? `${f.lv.w}x${f.lv.h} ${f.lv.jpeg ? `HW-JPEG${lvKb ? ` ${lvKb} KB` : ""}` : `NV12${f.lv.half ? " (half)" : ""}`}` : "no LV"],
      ["t-osd", osdBytes ? `OSD ${(osdBytes / 1024).toFixed(0)} KB` : (view.layer === "clean" || (view.layer === "hud" && f.lv && inLv)) ? (view.layer === "hud" ? "Studio HUD" : "OSD not polled") : `OSD cache HIT ${Math.round((100 * tel.hits) / tel.frames)}%`],
      ["t-sharp", tel.sharp == null ? null : `Sharpness ${tel.sharp.toFixed(1)}`],
      ["t-fps", `${(tel.frames / dt).toFixed(1)} fps`],
      ["t-usb", usbMbps != null ? `USB ${usbMbps.toFixed(1)} MB/s` : `${(tel.bytes / dt / 1e6).toFixed(1)} MB/s`],
    ].filter(([, t]) => t).map(([c, t]) => el("span", { className: c, textContent: t })));
    Object.assign(tel, { frames: 0, bytes: 0, hits: 0, t0: now });
  }
}
const draw = () => { if (S.tab === "studio") renderer?.draw(shown()); };
setInterval(() => { // the Live view dot goes out when frames stop (paused feed, lost camera)
  if (performance.now() - (tel.last ?? 0) > frameStaleMs(tel.gap) && $("#telemetry").dataset.lv === "on") $("#telemetry").dataset.lv = "off";
}, 500);

// ---- Studio: layer and GPU tools ----
for (const b of $$("[data-layer]")) b.onclick = () => {
  view.statusPanel = b.dataset.layer === "hud" && !lvNow ? !(view.layer === "hud" && view.statusPanel) : false;
  view.layer = b.dataset.layer;
  markLayer();
  lastHudInLv = null;
  updateHud();
  sendFeedCtl();
  draw();
};
markLayer();
let restored = false; // saved prefs replayed: from then on a tool turned on opens its card
const toggle = (id, fn) => {
  const b = $(id);
  b.onclick = () => {
    const on = b.getAttribute("aria-pressed") !== "true";
    if (fn(on) === false) return;
    b.setAttribute("aria-pressed", on);
    if (on && restored) { const d = b.closest("details"); if (d) d.open = true; } // its card opens, so the pressed state shows
  };
};
toggle("#t-half", (on) => {
  view.half = on;
  if (on && view.jpeg) { view.jpeg = false; $("#t-jpeg").setAttribute("aria-pressed", false); }
  sendFeedCtl();
});
toggle("#t-jpeg", (on) => {
  view.jpeg = on;
  if (on && view.half) { view.half = false; $("#t-half").setAttribute("aria-pressed", false); }
  sendFeedCtl();
});
toggle("#t-peak", (on) => { view.peak = on; draw(); });
const PEAK_COLORS = { green: [0.133, 0.773, 0.369], red: [0.94, 0.2, 0.2], yellow: [0.98, 0.85, 0.1], blue: [0.25, 0.55, 1], white: [1, 1, 1] };
$("#peak-color").onchange = (e) => { view.peakColor = PEAK_COLORS[e.target.value]; draw(); };
// the slider is sensitivity: right = more edges = a lower Sobel level
$("#peak-thr").oninput = (e) => { view.peakThr = 1.05 - Number(e.target.value); draw(); };
$("#onion-alpha").oninput = (e) => { view.onion = Number(e.target.value); draw(); };
toggle("#t-zebra", (on) => { view.zebra = on; draw(); });
toggle("#t-false", (on) => { view.falseColor = on; $("#ire-legend").hidden = !on; draw(); });
toggle("#t-wave", (on) => { view.wave = on; $("#wave-card").hidden = !on; });
// counts are 256 cols x 256 luma rows (row 0 = black); the canvas is 128 high, so two luma levels share a pixel row
function drawWave(canvas, counts) {
  const c = canvas.getContext("2d"), { width: W, height: H } = canvas, img = c.createImageData(W, H);
  let max = 1;
  for (const v of counts) if (v > max) max = v;
  for (let l = 0; l < 256; l++) for (let x = 0; x < W; x++) {
    const v = Math.sqrt(counts[l * W + x] / max), o = ((H - 1 - (l >> 1)) * W + x) * 4; // sqrt: sparse traces stay visible
    img.data[o + 1] = Math.min(255, img.data[o + 1] + v * 400);
    img.data[o] = img.data[o + 2] = img.data[o + 1] * 0.6;
    img.data[o + 3] = 255;
  }
  c.putImageData(img, 0, 0);
}
const aids = initFraming({ view, getRenderer: () => renderer, redraw: draw });
toggle("#t-grid", (on) => aids.setGrid(on));
toggle("#t-spot", (on) => aids.setSpot(on));
toggle("#t-look", (on) => aids.setLook(on));
toggle("#t-level", (on) => { view.level = on; updateHud(); });
toggle("#t-flip", (on) => { view.flip = on; draw(); });
$("#ire-legend").append(...FALSE_COLOR.filter((b) => b[1]).map(([, c, label]) =>
  el("li", {}, el("i", { style: `background: rgb(${c.map((x) => Math.round(x * 255))})` }), label)));

// Loupe: 1x -> 2x -> 4x -> 1x; clicking the picture centres the loupe there (or moves the A|B divider at 1x).
const loupeBtn = $("#t-loupe");
loupeBtn.onclick = () => {
  view.zoom = view.zoom >= 4 ? 1 : view.zoom * 2;
  if (view.zoom === 1) view.center = [0.5, 0.5];
  else view.center = view.center.map((c) => Math.min(1 - 0.5 / view.zoom, Math.max(0.5 / view.zoom, c)));
  loupeBtn.setAttribute("aria-pressed", view.zoom > 1);
  $("#loupe-x").textContent = view.zoom > 1 ? `${view.zoom}×` : "";
  $("#screen").classList.toggle("zoomed", view.zoom > 1);
  draw();
};
$("#lv").onclick = (e) => {
  const r = e.currentTarget.getBoundingClientRect(), x = (e.clientX - r.left) / r.width, y = (e.clientY - r.top) / r.height;
  if (view.zoom > 1) {
    const lim = (c) => Math.min(1 - 0.5 / view.zoom, Math.max(0.5 / view.zoom, c));
    view.center = [lim(view.center[0] + ((view.flip ? 1 - x : x) - 0.5) / view.zoom), lim(view.center[1] + (y - 0.5) / view.zoom)];
  } else if (view.refMode === 2) view.split = x;
  draw();
};

// Reference image for onion skin and split A|B: a filmstrip item, or "Send as onion-skin" in Gallery.
let refPath = null;
async function setRef(path, mode) {
  const img = await loadImage(thumbUrl(path));
  if (!img) return showError(`Reference image ${path} did not load`);
  refPath = path;
  renderer?.setRef(img);
  $("#ref-name").textContent = files.get(path)?.name || path;
  for (const [p, it] of filmItems) it.b.setAttribute("aria-pressed", p === path);
  if (mode) setRefMode(mode);
  else draw();
}
function setRefMode(mode) {
  view.refMode = mode;
  $("#t-onion").setAttribute("aria-pressed", mode === 1);
  $("#t-split").setAttribute("aria-pressed", mode === 2);
  $("#screen").classList.toggle("split", mode === 2);
  $("#ref-badge").hidden = !mode;
  draw();
}
for (const [id, mode] of [["#t-onion", 1], ["#t-split", 2]]) $(id).onclick = () => {
  if (view.refMode === mode) return setRefMode(0);
  if (refPath) return setRefMode(mode);
  const last = [...filmItems.keys()].pop();
  if (!last) return showError("No reference image yet: take a shot, or pick one in Library");
  setRef(last, mode);
};
on("onion", (e) => setRef(e.path, 1));

// ---- Studio: filmstrip ----
const strip = $("#filmstrip"), filmItems = new Map(); // path -> {li, b, st}
const filmCount = () => ($("#film-n").textContent = strip.querySelectorAll("li.cap").length);
function filmAdd(path, scroll) {
  if (filmItems.has(path)) {
    if (scroll) { filmItems.get(path).li.classList.add("cap"); filmCount(); }
    return;
  }
  const f = files.get(path) || { name: path.split("\\").pop() };
  const img = el("img", { loading: "lazy", alt: "", src: thumbUrl(path, 320) });
  img.onerror = () => { img.hidden = true; };
  const st = el("span", { className: "stars" });
  const b = el("button", { type: "button", className: "film-item", title: `${path}\nClick: use as onion-skin / A|B reference` },
    el("div", { className: "thumb" }, el("span", { className: "ext", textContent: f.name.split(".").pop() }), img, st),
    el("span", { className: "name", textContent: f.name }));
  b.setAttribute("aria-pressed", path === refPath);
  b.onclick = () => setRef(path);
  const li = el("li", {}, b);
  if (scroll) li.classList.add("cap"); // a shot or download now, not one of the folder's newest at start (Captures tab)
  strip.append(li);
  filmItems.set(path, { li, b, st });
  showStars(path);
  while (filmItems.size > 200) { const [p, it] = filmItems.entries().next().value; it.li.remove(); filmItems.delete(p); }
  filmCount();
  if (scroll) li.scrollIntoView({ inline: "end", block: "nearest" });
}
function showStars(path) {
  const it = filmItems.get(path), r = ratings.get(path);
  if (!it) return;
  it.st.textContent = r ? `${r.pick === true ? "✓ " : r.pick === false ? "✕ " : ""}${stars(r.rating)}` : "";
  it.st.setAttribute("aria-label", r ? `${r.rating} stars` : "");
  it.li.classList.toggle("fav", !!r && (r.pick === true || r.rating >= 4)); // Favorites tab
}
// Filmstrip tabs (Captures, Recent, Favorites), thumbnails or list, thumbnail size; saved with the UI prefs.
const film = { show: "all", list: false, size: 100, open: true };
let fitLv = () => {}; // set below, once the Capture layout is known
function filmView(p) {
  Object.assign(film, p);
  if (!["cap", "all", "fav"].includes(film.show)) film.show = "all";
  film.size = Math.min(180, Math.max(80, film.size));
  $("#film-body").hidden = !film.open;
  $("#film-fold").setAttribute("aria-expanded", film.open);
  $("#film-fold").title = $("#film-fold").ariaLabel = film.open ? "Fold the filmstrip" : "Show the filmstrip";
  strip.dataset.show = film.show;
  for (const b of $$(".ft")) b.setAttribute("aria-pressed", b.dataset.show === film.show);
  strip.classList.toggle("as-list", film.list);
  $("#film-v-grid").setAttribute("aria-pressed", !film.list);
  $("#film-v-list").setAttribute("aria-pressed", film.list);
  $("#film-size").value = film.size;
  $("#film-body").style.setProperty("--film-w", `${film.size}px`);
  fitLv(); // row height or fold changed
}
for (const b of $$(".ft")) b.onclick = () => filmView({ show: b.dataset.show });
$("#film-v-grid").onclick = () => filmView({ list: false });
$("#film-v-list").onclick = () => filmView({ list: true });
$("#film-size").oninput = (e) => filmView({ size: +e.target.value });
$("#film-fold").onclick = () => filmView({ open: !film.open });
// The live view as large as fits in 3:2 right under the bar, the filmstrip card directly below it, as tall as its
// rows (three at most, then it scrolls); what is left stays plain background under them. Sizes come from the
// filmstrip's fixed parts (border, padding, header, one row), never from its current height.
{
  const studio = $("#view-studio"), stage = $(".stage"), bar = $(".cap-bar"), filmEl = $(".film"), head = $(".film-head");
  const px = (v) => parseFloat(v) || 0;
  let last = "";
  fitLv = () => {
    if (!studio.offsetHeight) return; // hidden tab
    const cs = getComputedStyle(studio), fs = getComputedStyle(filmEl), ss = getComputedStyle(strip);
    const li = [...strip.children].find((l) => l.offsetHeight)?.getBoundingClientRect().height ?? Math.round(((film.size - 6) * 2) / 3) + 8;
    const step = li + px(ss.rowGap); // one more row of thumbnails (or list lines)
    const chrome = px(fs.borderTopWidth) + px(fs.borderBottomWidth) + px(fs.paddingTop) + px(fs.paddingBottom) + head.offsetHeight;
    const filmMin = film.open ? chrome + px(fs.rowGap) + li : chrome;
    const avail = studio.clientHeight - px(cs.paddingTop) - px(cs.paddingBottom) - bar.offsetHeight - 2 * px(cs.rowGap);
    const lvH = Math.max(100, Math.min(Math.floor(avail - filmMin), Math.ceil(stage.clientWidth / 1.5)));
    // whole rows only: as many as fit under the picture, never a cut row; more files than rows scroll
    const rows = film.open ? 1 + Math.max(0, Math.floor((avail - lvH - filmMin) / step)) : 0;
    const filmMax = Math.ceil(filmMin + Math.max(0, rows - 1) * step);
    if (`${lvH} ${filmMax}` !== last) {
      last = `${lvH} ${filmMax}`;
      studio.style.setProperty("--lv-h", `${lvH}px`);
      studio.style.setProperty("--film-max", `${filmMax}px`);
    }
    // what the filmstrip does not use goes half above the picture, half below the filmstrip
    const top = Math.max(0, Math.floor((avail - lvH - filmEl.offsetHeight) / 2));
    if (`${top}px` !== studio.style.getPropertyValue("--lv-top")) studio.style.setProperty("--lv-top", `${top}px`);
  };
  const ro = new ResizeObserver(() => fitLv());
  for (const x of [studio, stage, filmEl]) ro.observe(x); // the filmstrip's own height: files added or removed
  new MutationObserver(() => fitLv()).observe(strip, { childList: true }); // the first thumbnail gives the row height
}
$("#film-shoot").onclick = () => $("#shoot").click();
{ // the filmstrip shutter tile follows the shutter: disabled, busy, self-timer countdown (a click cancels it)
  const tile = $("#film-shoot"), shoot = $("#shoot"), n = tile.querySelector(".film-add-n");
  const sync = () => {
    const timing = shoot.classList.contains("timing"), left = timing ? $("#shoot-label").textContent.replace(/\D+/g, "") : "";
    tile.disabled = shoot.disabled;
    tile.toggleAttribute("aria-busy", shoot.hasAttribute("aria-busy"));
    tile.classList.toggle("timing", timing);
    n.textContent = left;
    tile.ariaLabel = tile.title = timing ? `Cancel the self-timer (${left} s)` : "Shutter (S)";
  };
  new MutationObserver(sync).observe(shoot, { attributes: true, attributeFilter: ["disabled", "aria-busy", "class"], subtree: true, childList: true, characterData: true });
}
on("rated", (e) => showStars(e.path));

// ---- Studio: exposure & vector HUD overlay (pushed live from /ws/events + 1 s fallback) ----
const dash = (x) => x ?? "—";
let hudLvActive = false;
function updateHud(lvActive) {
  if (lvActive !== undefined) hudLvActive = lvActive;
  const hud = $("#studio-hud");
  const show = view.layer === "hud" && hudLvActive && S.tab === "studio";
  hud.hidden = !show;
  if (!show) return;
  const e = S.exposure || {};
  $("#hud-mode").textContent = dash(e.mode);
  $("#hud-shutter").textContent = dash(e.shutter);
  $("#hud-aperture").textContent = dash(e.aperture);
  $("#hud-iso").textContent = `ISO ${dash(e.iso)}`;
  $("#hud-ev").textContent = `EV ${dash(e.ev)}`;
  const b = S.state?.battery ?? e.battery;
  $("#hud-batt").textContent = b == null ? "—" : typeof b === "number" ? `${b}%` : b;
  const lvl = $("#hud-level");
  const validDeg = (v) => v != null && Math.abs(v) <= 90;
  if (view.level && (validDeg(e.roll) || validDeg(e.pitch))) {
    const roll = validDeg(e.roll) ? e.roll : 0, pitch = validDeg(e.pitch) ? e.pitch : 0;
    lvl.hidden = false;
    lvl.classList.toggle("ok", Math.abs(roll) <= 1 && Math.abs(pitch) <= 1);
    $("#hud-roll").setAttribute("transform", `rotate(${Math.max(-45, Math.min(45, roll))})`);
    $("#hud-pitch").setAttribute("transform", `translate(0, ${Math.max(-38, Math.min(38, pitch * 2.5))})`);
    $("#hud-deg").textContent = `R ${validDeg(e.roll) ? `${roll > 0 ? "+" : ""}${roll}°` : "—"} · P ${validDeg(e.pitch) ? `${pitch > 0 ? "+" : ""}${pitch}°` : "—"}`;
  } else {
    lvl.hidden = true;
  }
  const chip = (id, val) => { const el = $(id); el.hidden = !val; if (val) el.textContent = val; };
  chip("#hud-ci", e.custom_image);
  chip("#hud-wb", e.wb);
  chip("#hud-fmt", e.format);
  chip("#hud-afmode", [e.af_mode, e.af_area].filter(Boolean).join(" · "));
  chip("#hud-drive", e.drive);
  chip("#hud-meter", e.metering);
  const oTag = { 1: "H", 2: "180°", 3: "V-R", 4: "V-L", 5: "UP", 6: "DN" }[e.orient] || "";
  chip("#hud-aspect", oTag);
  const srEl = $("#hud-sr");
  srEl.hidden = e.sr == null;
  if (e.sr != null) { srEl.textContent = e.sr ? "SR ON" : "SR OFF"; srEl.classList.toggle("on", !!e.sr); }
}
// Studio's own status screen replaces the camera OSD on the status screen (GUI mode 1); menus and playback keep the OSD.
function updateStatusScreen() {
  const el = $("#status-screen");
  el.hidden = !panelOn();
  if (el.hidden) return;
  const r = statusScreen(S.exposure, S.state);
  for (const [k, v] of Object.entries(r)) {
    const f = $(`#ss-${k}`);
    f.textContent = v;
    f.classList.toggle("unk", v === "—");
  }
}
function setExposure(e, fromEvent = false) {
  if (!e) return;
  S.exposure = e;
  $("#exp-mode").textContent = dash(e?.mode);
  $("#exp-shutter").textContent = dash(e?.shutter);
  $("#exp-aperture").textContent = dash(e?.aperture);
  $("#exp-iso").textContent = dash(e?.iso);
  $("#exp-iso").classList.toggle("long", String(e?.iso ?? "").length > 8); // "AUTO 819200" fits at a smaller size
  $("#exp-ev").textContent = dash(e?.ev);
  setBattery();
  updateHud();
  updateStatusScreen();
  if (!fromEvent) emit({ type: "exposure", ...e, _local: true });
}
on("exposure", (e) => { if (!e._local) setExposure(e, true); });
async function pollExposure() {
  // no camera: no poll (it answered 503 every second while the camera was off or the emulator stopped)
  if (!document.hidden && FEED_TABS.includes(S.tab) && S.state?.connected) setExposure(await api("/api/exposure", undefined, { quiet: true }));
  setTimeout(pollExposure, 1000);
}

// ---- Studio: keys, dials, focus engine, shutter ----
for (const b of $$("#view-studio [data-key]")) b.onclick = () => api("/api/key", { key: b.dataset.key, ms: 120 });
for (const b of $$("#view-studio [data-dial]")) b.onclick = () => api("/api/dial", { dial: b.dataset.dial, val: Number(b.dataset.val) });

// ---- Studio: the still / live view / movie lever ----
// Agent keys `live` and `movie` are lever positions (levels): held = the lever stands there, released = the physical
// lever counts again (docs/usb-live.md "Keys, levers and dials"). So LV and Movie are toggles that hold the key.
const LEVER = { live: $("#t-lv"), movie: $("#t-movie") };
let lever = null, leverT = 0, leverLv = false, leverBusy = 0; // leverLv: GUI mode 3 seen since the lever went on
let leverOffSince = 0; // since when the GUI sits in 0/1 after live view (a lever switch passes through 0 for seconds on the KP)
function leverNote(text) {
  $("#lever-note").textContent = text;
  $("#lever-note").hidden = !text;
  if (text) log(text);
}
function showLever(k) {
  if (k !== lever) [lever, leverT, leverLv, leverOffSince] = [k, performance.now(), false, 0];
  for (const [key, b] of Object.entries(LEVER)) b.setAttribute("aria-pressed", lever === key);
}
function setLever(k) {
  const old = lever;
  if (k === old) return;
  showLever(k);
  leverBusy++;
  let done = old && sendKey({ key: old, action: "up" }); // one lever: switching releases the other position first
  if (k) done = sendKey({ key: k, action: "down" });
  done.then((j) => {
    leverBusy--;
    if (!j && k && lever === k) showLever(null); // the hold failed: the toggle must not claim it
  });
}
for (const [k, b] of Object.entries(LEVER)) b.onclick = () => { leverNote(""); setLever(lever === k ? null : k); };
// Auto power-off cuts the camera's supply: only a button on the camera wakes it (agent keys cannot; the agent is off
// too). The emulator does the same: a key in its QEMU view wakes it. Mode 0 for 3 s (a short 0 is QEMU's mode 12 quirk).
const offNote = (s) => `Camera is off (auto power-off): press a button on the camera to wake it${s.usb === "emu" ? " (emulator: INFO in the QEMU view, http://127.0.0.1:8765/)" : ""}`;
let offSince = 0;
on("state", (s) => {
  if (!s.connected) return;
  if (s.gui_mode !== 0) { if (offSince && $("#lever-note").textContent.startsWith("Camera is off")) leverNote(""); offSince = 0; }
  else if (!offSince) offSince = performance.now();
  else if (performance.now() - offSince > 3000 && $("#lever-note").hidden) leverNote(offNote(s));
});
on("state", (s) => {
  if (!s.connected) return;
  if (!leverBusy && Array.isArray(s.held)) showLever(s.held.includes("live") ? "live" : s.held.includes("movie") ? "movie" : null);
  const m = s.gui_mode, name = lever === "movie" ? "Movie" : "LV";
  if (!lever || m == null) return;
  if (m === 3 || m === 12) { leverLv = true; leverOffSince = 0; }
  // Auto power-off ends a held live view; a key then wakes the camera to mode 1, and only a new lever edge brings LV
  // back. Not defeated on purpose: the toggle goes off and says so, once the GUI has stayed in 0/1 for 8 s (switching
  // LV <-> movie on the KP passes through mode 0 for several seconds).
  else if (leverLv && (m === 0 || m === 1)) {
    if (!leverOffSince) leverOffSince = performance.now();
    else if (performance.now() - leverOffSince > 8000) { setLever(null); leverNote(m === 0 ? offNote(s) : `Camera went to sleep (auto power-off); turn ${name} on again`); }
  }
  else if (!leverLv && m === 1 && performance.now() - leverT > 8000) { setLever(null); leverNote(`${name} did not start (camera on the status screen); turn ${name} on again`); }
});

// ---- Studio: composition adjustment (GUI mode 12, setting 0x98): arrows move the framing, OK confirms, MENU cancels ----
// No automatic confirm: the overlay stays until the user picks OK or MENU (or the camera leaves mode 12).
const framing = { on: false, x: 0, y: 0, hideUntil: 0 };
const showFraming = () => { $("#framing-sent").textContent = fmtFraming(framing.x, framing.y); };
function framingPress(keys) {
  for (const k of keys) {
    framing.x += FRAMING_STEP[k][0];
    framing.y += FRAMING_STEP[k][1];
    sendKey({ key: k, ms: 120 });
  }
  showFraming();
}
function framingEnd(key) {
  sendKey({ key, ms: 120 });
  if (key === "menu") Object.assign(framing, { x: 0, y: 0 });
  framing.hideUntil = performance.now() + 2000; // the next state may still say 12 before the camera took the key
  $("#framing").hidden = true;
}
on("state", (s) => {
  const on12 = s.connected && s.gui_mode === 12;
  if (on12 && !framing.on) Object.assign(framing, { x: 0, y: 0 });
  framing.on = on12;
  $("#framing").hidden = !on12 || performance.now() < framing.hideUntil;
  showFraming();
});
for (const b of $$("[data-framing]")) b.onclick = () => framingPress([b.dataset.framing]);
$("#framing-ok").onclick = () => framingEnd("ok");
$("#framing-cancel").onclick = () => framingEnd("menu");
const pad = $("#framing-pad");
let padFrom = null;
pad.onpointerdown = (e) => {
  if (e.button !== 0) return;
  pad.setPointerCapture(e.pointerId);
  padFrom = [e.clientX, e.clientY];
};
pad.onpointercancel = () => { padFrom = null; };
pad.onpointerup = (e) => { // a drag moves by its length, a click by its offset from the picture centre
  if (!padFrom) return;
  const r = pad.getBoundingClientRect(), k = $("#lv").width / r.width / view.zoom; // CSS px -> live-view px
  let dx = e.clientX - padFrom[0], dy = e.clientY - padFrom[1];
  if (Math.hypot(dx, dy) < 5) [dx, dy] = [e.clientX - r.left - r.width / 2, e.clientY - r.top - r.height / 2];
  padFrom = null;
  framingPress(framingKeys((view.flip ? -dx : dx) * k, dy * k));
};
addEventListener("keydown", (e) => {
  if ($("#framing").hidden || S.tab !== "studio" || e.ctrlKey || e.metaKey || e.altKey || e.repeat) return;
  if (e.target.closest?.("input, textarea, select, [contenteditable], [role=tab]")) return;
  const k = { ArrowUp: "up", ArrowDown: "down", ArrowLeft: "left", ArrowRight: "right" }[e.key];
  if (k) framingPress([k]);
  else if (e.key === "Enter") framingEnd("ok");
  else if (e.key === "Escape") framingEnd("menu");
  else return;
  e.preventDefault(); // also keeps Enter from clicking the focused button
});

// Focus position: the server's `focus_pos` (camctl_drivefocus steps since the server started; jobs move it too).
let focusPos = 0, focusA = null, focusB = null, pullJob = null;
const railPct = (p) => `${50 + Math.max(-50, Math.min(50, p / 40))}%`; // rail spans ±2000 steps
function showFocus() {
  $("#focus-pos").textContent = focusPos > 0 ? `+${focusPos}` : focusPos;
  $("#focus-cursor").style.left = railPct(focusPos);
  for (const [id, p] of [["#mark-a", focusA], ["#mark-b", focusB]]) {
    $(id).hidden = p == null;
    $(id).style.left = railPct(p ?? 0);
    $(id).title = p == null ? "" : `${id.at(-1).toUpperCase()} = ${p}`;
  }
  const lo = Math.min(focusA ?? 0, focusB ?? 0), hi = Math.max(focusA ?? 0, focusB ?? 0);
  $("#focus-span").hidden = focusA == null || focusB == null;
  $("#focus-span").style.left = railPct(lo);
  $("#focus-span").style.width = `calc(${railPct(hi)} - ${railPct(lo)})`;
  $("#pull").disabled = focusA == null || focusB == null || focusA === focusB || !!pullJob;
  emit({ type: "focusab", a: focusA, b: focusB });
}
for (const b of $$("[data-focus]")) b.onclick = async () => {
  const steps = Number(b.dataset.focus);
  const r = await api("/api/focus", { steps });
  if (!r) return;
  focusPos = Number.isInteger(r.pos) ? r.pos : focusPos + steps;
  showFocus();
};
on("state", (s) => { if (Number.isInteger(s.focus_pos) && s.focus_pos !== focusPos) { focusPos = s.focus_pos; showFocus(); } });
$("#set-a").onclick = () => { focusA = focusPos; showFocus(); };
$("#set-b").onclick = () => { focusB = focusPos; showFocus(); };
$("#pull").onclick = async () => {
  const job = { type: "pull", from: focusA, to: focusB, duration_s: Number($("#pull-duration")?.value) || 5, ease: $("#pull-ease")?.value || "inout" };
  const err = validateJob(job);
  if (err) return showError(`Pull A→B: ${err}`);
  const j = await api("/api/jobs", job);
  if (!j) return;
  pullJob = { id: j.id ?? null, to: focusB };
  showFocus();
};
on("job", (e) => {
  if (!pullJob || (pullJob.id != null && e.id !== pullJob.id) || e.state === "running") return;
  if (e.state === "done") focusPos = pullJob.to;
  pullJob = null;
  showFocus();
});

let afOn = false, afBusy = false;
const setAf = (v) => { afOn = v; $("#hud-af").hidden = !v; for (const x of $$("[data-af]")) x.setAttribute("aria-pressed", v); };
for (const b of $$("[data-af]")) b.onclick = async () => { // one call at a time: a double click sent on:true twice
  if (afBusy) return;
  afBusy = true;
  const v = !afOn;
  if (await api("/api/af", { on: v })) setAf(v);
  afBusy = false;
};
// the server's held keys are the truth (a reconnect, a release by the last client's goodbye or a shot)
on("state", (s) => { if (s.connected && !afBusy && Array.isArray(s.held) && s.held.includes("sws") !== afOn) setAf(!afOn); });

const shootBtn = $("#shoot");
shootBtn.onclick = async () => {
  if (shootBtn.disabled) return;
  shootBtn.disabled = true;
  shootBtn.setAttribute("aria-busy", "true");
  $("#shoot-label").textContent = "SHOOTING…";
  $("#screen").classList.add("shooting");
  const t0 = performance.now();
  const j = await api("/api/shoot", {}); // the server pauses the feed until the camera is back
  shootBtn.disabled = false;
  shootBtn.removeAttribute("aria-busy");
  $("#shoot-label").textContent = "SHUTTER";
  $("#screen").classList.remove("shooting");
  if (!j) return emit({ type: "shoterror" });
  setAf(false); // the server releases sws with swr
  const fl = $("#flash");
  fl.classList.add("on");
  requestAnimationFrame(() => requestAnimationFrame(() => fl.classList.remove("on")));
  const s = ((performance.now() - t0) / 1000).toFixed(1);
  if (!j.file) { emit({ type: "shoterror" }); return showError(`Shot done in ${s} s, but no new file appeared (AF did not lock, card full, ...)`); }
  log(`shot ${j.file} in ${s} s`);
  addFiles([{ path: j.file }]);
  filmAdd(j.file, true);
  emit({ type: "shot", path: j.file });
};

// ---- Studio: keyboard shortcuts (shown as <kbd> on the controls; the "?" overlay lists this table) ----
const KEYS = [ // [key, selector of the control it clicks, description]
  ["1", '[data-layer="hud"]', "Layer: Studio HUD"], ["2", '[data-layer="lvosd"]', "Layer: camera OSD over live view"], ["3", '[data-layer="clean"]', "Layer: clean live view"], ["4", '[data-layer="osd"]', "Layer: camera OSD only"],
  ["5", "#t-half", "Half-size live view"], ["6", "#t-jpeg", "Hardware JPEG live view"],
  ["p", "#t-peak", "Focus peaking"], ["z", "#t-zebra", "Zebra"], ["f", "#t-false", "False colour (IRE)"], ["w", "#t-wave", "Waveform"], ["v", "#t-vec", "Vectorscope"], ["r", "#t-parade", "RGB parade"], ["m", "#t-fmap", "Focus map (sharpness per cell)"], ["g", "#t-grid", "Framing guides and aspect masks"], ["u", "#t-spot", "Spot meter (IRE, EV, RGB; 2 spots = contrast)"], ["k", "#t-look", "Look preview (mono, warm, filmic, .cube LUT)"], ["e", "#t-level", "Electronic level"],
  ["l", "#t-loupe", "Loupe 1x / 2x / 4x"], ["o", "#t-onion", "Onion skin"], ["b", "#t-split", "Split A|B"], ["h", "#t-flip", "Mirror"],
  ["t", "#t-trap", "Motion / lightning trap (arm it on its card)"], ["n", "#t-avg", "Live average (ND preview)"], ["i", "#t-astro", "Astro focus aid (stars: HFR, FWHM)"], ["j", "#t-even", "Backdrop evenness grid (EV per cell)"], ["q", "#t-sku", "Scan SKU (QR / barcode sets the session's Look)"], ["d", "#t-ad", "Art-Director layout overlay (live view and Library)"],
  ["a", "#af-main", "Autofocus (half-press)"], ["s", "#shoot", "Shutter"], [",", '[data-focus="-25"]', "Focus -25 steps"], [".", '[data-focus="25"]', "Focus +25 steps"], ["[", '[data-focus="-100"]', "Focus -100 steps"], ["]", '[data-focus="100"]', "Focus +100 steps"],
];
// Popovers next to the control that opened them (pop.anchorEl), measured once shown: below, or above when there is
// no room, inside the window, never over the anchor; a tall one scrolls. They close when their column scrolls.
function placePop(pop) {
  Object.assign(pop.style, { maxHeight: "", maxWidth: "" });
  const a = (pop.anchorEl ?? document.body).getBoundingClientRect();
  const p = popPlace(a, pop.offsetWidth, pop.offsetHeight, innerWidth, innerHeight, pop.anchorAlign ?? pop.align);
  Object.assign(pop.style, { left: `${p.x}px`, top: `${p.y}px`, maxHeight: p.maxH ? `${p.maxH}px` : "", maxWidth: `${p.maxW}px`, visibility: "" });
}
function anchorPop(pop, align = "left") {
  pop.align = align;
  pop.addEventListener("beforetoggle", (e) => { if (e.newState === "open") pop.style.visibility = "hidden"; });
  pop.addEventListener("toggle", (e) => { if (e.newState === "open") placePop(pop); });
}
// Open popovers follow their anchor on any scroll (wheel, scrollbar, keys, focus) and resize; a scroll inside the
// popover itself leaves it alone. An anchor scrolled out of its column closes its popover.
const followPops = (e) => {
  for (const p of $$("[popover]:popover-open")) {
    if (!p.anchorEl || (e && p.contains(e.target))) continue;
    const a = p.anchorEl.getBoundingClientRect(), col = (p.anchorEl.closest(".inspector, .side, .view") ?? document.body).getBoundingClientRect();
    if (!a.width || a.bottom < col.top || a.top > col.bottom) p.hidePopover();
    else placePop(p);
  }
};
document.addEventListener("scroll", followPops, { capture: true, passive: true });
addEventListener("resize", () => followPops());
// Tool options: the small chevron opens them, so does a right click on the tool.
for (const o of $$(".opt")) {
  const pop = $("#" + o.getAttribute("popovertarget")), row = o.parentElement;
  if (!pop.anchored) { anchorPop(pop); pop.anchored = true; }
  o.addEventListener("click", () => Object.assign(pop, { anchorEl: row, anchorAlign: "left" }));
  row.addEventListener("contextmenu", (e) => { e.preventDefault(); Object.assign(pop, { anchorEl: row, anchorAlign: "left" }); pop.togglePopover(); });
}
for (const b of $$(".info-i[popovertarget]")) { // (i) notes on cards
  const pop = $("#" + b.getAttribute("popovertarget"));
  anchorPop(pop, "right");
  b.addEventListener("click", () => (pop.anchorEl = b));
}
const keyBtn = new Map(KEYS.map(([k, sel]) => [k, sel]));
registerKeys("Studio", KEYS.map(([k, , d]) => [k, d]));
registerKeys("Studio, framing pad open", [[["Arrows"], "Move the framing"], ["Enter", "Framing: OK"], ["Esc", "Framing: back to menu"]]);
addEventListener("keydown", (e) => {
  if (S.tab !== "studio" || e.ctrlKey || e.metaKey || e.altKey || e.repeat) return;
  if (e.target.closest?.("input, textarea, select, [contenteditable]")) return;
  const b = keyBtn.has(e.key.toLowerCase()) && $(keyBtn.get(e.key.toLowerCase()));
  if (!b || b.disabled) return;
  e.preventDefault();
  b.click();
  const d = b.closest("details");
  if (d && !(b.classList.contains("tool") && b.getAttribute("aria-pressed") === "false")) d.open = true; // the key acted on this card's control (not a tool it turned off)
});

// ---- "?" key help, generated from keyHelp ----
registerKeys("Everywhere", [["?", "This help"], ["Esc", "Close it"], [["Left", "Right", "Up", "Down"], "Switch tabs (focus on a tab; Up / Down in the Tools sidebar too)"]]);
const helpDlg = $("#help");
function showHelp() {
  const tabName = { Studio: "Capture", "Studio, framing pad open": "Capture, framing pad open", Gallery: "Library" }; // scopes keep their code names
  helpDlg.replaceChildren(el("h2", { textContent: `${APP_NAME} · Keyboard shortcuts` }), ...helpRows(keyHelp).flatMap(({ scope, rows }) => [
    el("h3", { textContent: tabName[scope] ?? scope }),
    el("dl", {}, ...rows.flatMap((r) => [el("dt", {}, el("kbd", { textContent: r.keys })), el("dd", { textContent: r.desc })])),
  ]), el("button", { className: "chip", textContent: "Close", onclick: () => helpDlg.close() }));
  helpDlg.showModal(); // Esc closes it
  helpDlg.scrollTop = 0;
}
addEventListener("keydown", (e) => {
  if (e.key !== "?" || e.ctrlKey || e.metaKey || e.altKey || helpDlg.open) return;
  if (e.target.closest?.("input, textarea, select, [contenteditable]")) return;
  e.preventDefault();
  showHelp();
});

// ---- tabs ----
// Top bar: Capture (studio), Library (gallery), Automations (auto), Tools; Tools opens KP Body or Developer, whose tabs sit in the sidebar.
const toolsTab = $("#tab-tools"), tabs = [...$$("[role=tab]")].filter((t) => t !== toolsTab);
let lastTool = $("#tab-body");
function showTab(t) {
  for (const x of tabs) {
    x.setAttribute("aria-selected", x === t);
    x.tabIndex = x === t ? 0 : -1;
    document.getElementById(x.getAttribute("aria-controls")).hidden = x !== t;
  }
  S.tab = t.id.slice(4);
  if (S.tab === "body" || S.tab === "dev") lastTool = t;
  toolsTab.setAttribute("aria-selected", t === lastTool);
  toolsTab.tabIndex = t === lastTool ? 0 : -1;
  document.body.dataset.tab = S.tab; // the sidebar shows this tab's pane (style.css)
  sendFeedCtl();
  emit({ type: "tab", tab: S.tab });
}
toolsTab.onclick = () => showTab(lastTool);
for (const t of [...tabs, toolsTab]) {
  if (t !== toolsTab) t.onclick = () => showTab(t);
  t.onkeydown = (e) => { // arrow keys move between the tabs of one tab list (ARIA tabs pattern)
    const d = { ArrowRight: 1, ArrowLeft: -1, ArrowDown: 1, ArrowUp: -1 }[e.key];
    if (!d) return;
    e.preventDefault();
    const list = [...t.parentElement.querySelectorAll("[role=tab]")], n = list[(list.indexOf(t) + d + list.length) % list.length];
    n.focus();
    n.click();
  };
}
$("#settings-btn").onclick = () => showTab($("#tab-dev"));
$("#help-btn").onclick = showHelp;
on("showtab", (e) => showTab($(`#tab-${e.tab}`)));
addEventListener("pagehide", () => { // no half-pressed shutter or held lever after the tab closes
  if (afOn) beacon("/api/af", { on: false });
  if (lever) beacon("/api/key", { key: lever, action: "up" });
});
$("#fullscreen").onclick = () => (document.fullscreenElement ? document.exitFullscreen() : document.documentElement.requestFullscreen());

{ // Library Info: rows without a value hide; the histogram shows once the shot is measured
  const kv = $("#g-kv"), sync = () => {
    for (const row of kv.children) row.hidden = ["", "—", "…"].includes(row.lastElementChild.textContent.trim());
    $("#g-kv-empty").hidden = [...kv.children].some((r) => !r.hidden);
    $("#g-hist").hidden = $("#g-sharp").textContent.trim() === "—";
  };
  new MutationObserver(sync).observe(kv, { subtree: true, childList: true, characterData: true });
  sync();
}
{ // Library "more" menu: under its button, right-aligned
  const b = $("#g-more-btn"), pop = $("#g-more");
  anchorPop(pop, "right");
  b.addEventListener("click", () => (pop.anchorEl = b));
  for (const i of pop.querySelectorAll("button")) i.addEventListener("click", () => pop.hidePopover());
}
{ // Camera presets menu (preset, load, save as; the card keeps undo and refresh)
  const b = $("#cam-more-btn"), pop = $("#cam-more");
  anchorPop(pop, "right");
  b.addEventListener("click", () => (pop.anchorEl = b));
}

// ---- Capture page header: view buttons that click a rail tool (or a top-bar button) and show its state ----
for (const b of $$("[data-proxy]")) {
  const t = $(b.dataset.proxy);
  const sync = () => {
    if (t.hasAttribute("aria-pressed")) b.setAttribute("aria-pressed", t.getAttribute("aria-pressed"));
    if (b.id === "ph-zoom") b.firstChild.textContent = $("#loupe-x").textContent || "Fit";
  };
  b.onclick = () => t.click();
  new MutationObserver(sync).observe(t, { attributes: true, attributeFilter: ["aria-pressed"], childList: true, subtree: true, characterData: true });
  sync();
}
{ // the aspect button opens the guides popover (the Grid tool's chevron) under itself and names the mask
  const b = $("#ph-aspect"), pop = $("#grid-opts"), sync = () => (b.firstChild.textContent = $("#grid-aspect").value || "Guides");
  b.addEventListener("click", () => Object.assign(pop, { anchorEl: b, anchorAlign: "right" }));
  pop.addEventListener("toggle", sync);
  pop.addEventListener("change", sync);
  on("tab", sync); // after the saved guides are restored
}

// ---- Capture shell: sidebar sections, sidebar and panel toggles, cards that open with their tool ----
const reduceMotion = matchMedia("(prefers-reduced-motion: reduce)");
function openCard(key) {
  const d = $(`details[data-card="${key}"]`);
  if (!d) return;
  if (S.tab !== "studio") showTab($("#tab-studio"));
  if (shell.insp === false) shellView({ insp: true });
  d.open = true;
  d.scrollIntoView({ block: "nearest", behavior: reduceMotion.matches ? "auto" : "smooth" });
  d.querySelector("summary").focus({ preventScroll: true });
}
for (const b of $$(".nav-i[data-go]")) b.onclick = () => {
  const go = b.dataset.go;
  if (go.startsWith("tab:")) return showTab($(`#tab-${go.slice(4)}`));
  for (const x of $$(".nav-i[data-go]")) x.setAttribute("aria-current", x === b);
  openCard(go);
};
{ // Automations sidebar: scroll to a card without touching the URL; the card at the top is marked current
  const links = [...$$(".side-link[data-target]")], root = $("#view-auto");
  let clicked = 0; // a short card at the bottom cannot scroll to the top: the clicked link stays current
  const set = (cur) => { for (const b of links) b.setAttribute("aria-current", b === cur); };
  for (const b of links) b.onclick = () => {
    clicked = performance.now();
    set(b);
    $(`#${b.dataset.target}`).scrollIntoView({ block: "start", behavior: reduceMotion.matches ? "auto" : "smooth" });
  };
  const mark = () => {
    if (performance.now() - clicked < 1200) return;
    const top = root.getBoundingClientRect().top;
    const cur = links.findLast((b) => $(`#${b.dataset.target}`).getBoundingClientRect().top - top < 80) ?? links[0];
    set(cur);
  };
  root.addEventListener("scroll", mark, { passive: true });
  on("tab", mark);
}
const shell = { side: "auto", insp: true };
const narrow = matchMedia("(max-width: 1440px)"); // the width below which "auto" folds the sidebar (style.css) // side: auto = folded to icons below 1440 px (style.css), or "open" / "closed"
function shellView(p) {
  Object.assign(shell, p);
  if (!["auto", "open", "closed"].includes(shell.side)) shell.side = "auto";
  document.body.dataset.side = shell.side;
  const folded = sideFolded(shell.side, narrow.matches);
  Object.assign($("#side-toggle"), { title: folded ? "Expand the sidebar" : "Collapse the sidebar" });
  $("#side-toggle").setAttribute("aria-expanded", !folded);
  $("#side-toggle span").textContent = folded ? "Expand" : "Collapse";
  document.body.classList.toggle("insp-off", !shell.insp);
  $("#insp-toggle").setAttribute("aria-expanded", shell.insp);
  $("#insp-toggle").ariaLabel = shell.insp ? "Hide the panels" : "Show the panels";
}
$("#side-toggle").onclick = () => shellView({ side: sideToggled(shell.side, narrow.matches) });
$("#insp-toggle").onclick = () => shellView({ insp: !shell.insp });
narrow.addEventListener("change", () => shellView({}));
for (const d of $$("details[data-card][hidden]")) { // a tool card shows (W, V, R, N, T, I, J...): open it
  new MutationObserver(() => { if (!d.hidden) d.open = true; }).observe(d, { attributes: true, attributeFilter: ["hidden"] });
}

// ---- saved UI preferences (localStorage; the Dev tab resets them) ----
const PREF_KEY = "kpstudio.ui";
const PREF_TOOLS = ["half", "jpeg", "peak", "zebra", "false", "wave", "vec", "parade", "fmap", "grid", "spot", "look", "level", "flip"]; // #t-<name> buttons
const PREF_DEFAULTS = { tab: "studio", layer: "hud", tools: { half: false, jpeg: true, peak: false, zebra: false, false: false, wave: false, vec: false, parade: false, fmap: false, grid: false, spot: false, look: false, level: true, flip: false }, showHs: false, review: false, sound: false, guides: GUIDE_DEFAULTS, look: "Mono", gfilter: "all", qc: { thr: 80, pins: [], ref: "" }, glook: LOOK_DEFAULTS };
const cards = [...$$("details[data-card]")]; // inspector cards: open or folded, defaults from index.html
PREF_DEFAULTS.cards = Object.fromEntries(cards.map((d) => [d.dataset.card, d.open]));
PREF_DEFAULTS.film = { ...film };
PREF_DEFAULTS.shell = { ...shell };
const PREF_V = 3;
PREF_DEFAULTS.v = PREF_V;
const loadPrefs = () => {
  try {
    const raw = JSON.parse(localStorage.getItem(PREF_KEY));
    if (raw && raw.v !== PREF_V && raw.cards) Object.assign(raw.cards, { exp: true, cam: true, hist: true }); // older layouts could hide the shutter
    return mergePrefs(PREF_DEFAULTS, raw);
  } catch { return mergePrefs(PREF_DEFAULTS, null); }
};
function savePrefs() {
  try {
    localStorage.setItem(PREF_KEY, JSON.stringify({ tab: S.tab, layer: view.layer, showHs: $("#show-hs").checked, review: $("#g-review").checked, sound: $("#g-sound").checked, guides: aids.getGuides(), look: aids.getLook(), gfilter: $("#g-filter").value, qc: qcPrefs(), glook: lookPrefs(), cards: Object.fromEntries(cards.map((d) => [d.dataset.card, d.open])), film: { ...film }, shell: { ...shell }, v: PREF_V, tools: Object.fromEntries(PREF_TOOLS.map((n) => [n, $(`#t-${n}`).getAttribute("aria-pressed") === "true"])) }));
  } catch { /* private mode or blocked storage: preferences just do not persist */ }
}
function restorePrefs() {
  const p = loadPrefs();
  aids.setGuides(p.guides);
  aids.setLookName(p.look);
  setQcPrefs(p.qc);
  setLookPrefs(p.glook);
  for (const d of cards) d.open = p.cards[d.dataset.card];
  filmView(p.film);
  shellView(p.shell);
  for (const n of PREF_TOOLS) if (($(`#t-${n}`).getAttribute("aria-pressed") === "true") !== p.tools[n]) $(`#t-${n}`).click(); // runs the toggle's own handler
  const layerBtn = [...$$("[data-layer]")].find((b) => b.dataset.layer === p.layer); // allowlist from the DOM: corrupt prefs cannot break a selector
  if (layerBtn && p.layer !== view.layer) layerBtn.click();
  for (const [id, v] of [["#g-review", p.review], ["#g-sound", p.sound]]) $(id).checked = v;
  if ($("#show-hs").checked !== p.showHs) { $("#show-hs").checked = p.showHs; $("#show-hs").dispatchEvent(new Event("change")); }
  if ($("#g-filter").value !== p.gfilter && [...$("#g-filter").options].some((o) => o.value === p.gfilter)) { $("#g-filter").value = p.gfilter; $("#g-filter").dispatchEvent(new Event("change")); }
  const t = tabs.find((x) => x.id === `tab-${p.tab}`);
  if (t) showTab(t);
  restored = true; // from now on a tool turned on opens its card
}
document.addEventListener("click", () => setTimeout(savePrefs, 0)); // after the control's own handler ran
document.addEventListener("change", () => setTimeout(savePrefs, 0));
on("tab", savePrefs);
$("#ui-reset").onclick = () => { try { localStorage.removeItem(PREF_KEY); } catch { /* nothing stored */ } location.reload(); };

document.title = APP_NAME;
for (const e of $$("[data-app-name]")) e.textContent = APP_NAME;

// ---- start ----
try {
  renderer = createRenderer($("#lv"));
  renderers.push({ r: renderer, tab: "studio", view: shown });
} catch (e) { showError(`Live view: ${e.message}`); }
if (new URLSearchParams(location.search).has("demo")) {
  S.demo = createDemo({ onFrame, onEvent: emit });
  log("demo mode: frames and API answers come from demo.js, no server or camera");
  sendFeedCtl();
} else {
  api("/api/state", undefined, { quiet: true }).then(setState);
  connectEvents();
  connectFeed();
}
restorePrefs();
emit({ type: "tab", tab: S.tab });
if (location.hash === "#help") showHelp(); // link / screenshot straight to the overlay
if (location.hash === "#temps") $("#temp-pop").showPopover();
showFocus();
pollExposure();
fillFilm();

// Emulator card: one /api/emu/knob call per slider release; the label follows while dragging.
for (const r of $$("#emu-card input[data-knob]")) {
  r.addEventListener("input", () => ($("#" + r.id + "-v").textContent = r.value));
  r.addEventListener("change", () => api("/api/emu/knob", { name: r.dataset.knob, value: +r.value }));
}
