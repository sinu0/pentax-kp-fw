// KP Studio web client: docs/kp-studio-api.md (v1). `?demo` swaps the server for demo.js.
import { parseKfrm, KFRM_HDR } from "./kfrm.js";
import { createRenderer } from "./gl.js";
import { createDemo } from "./demo.js";

const $ = (s) => document.querySelector(s);
const $$ = (s) => document.querySelectorAll(s);
const FEED_FLAGS = { lvosd: 15, clean: 1, osd: 14 }; // KPHB_FRAME P1: LV 1, OSD0 2, OSD1 4, RLE 8
const view = { layer: "lvosd", peak: false, zebra: false, tab: "studio" };
let demo = null, feed = null, renderer = null;

// ---- log, errors ----
const logEl = $("#log");
function log(text, cls = "ui") {
  const d = document.createElement("div");
  d.className = cls;
  d.textContent = `${new Date().toLocaleTimeString()}  ${text}`;
  const atEnd = logEl.scrollTop + logEl.clientHeight >= logEl.scrollHeight - 4;
  logEl.append(d);
  while (logEl.childElementCount > 1000) logEl.firstChild.remove();
  if (atEnd) logEl.scrollTop = logEl.scrollHeight;
}
let toastTimer = 0;
function showError(msg) {
  log(msg, "err");
  const t = $("#toast");
  t.textContent = msg;
  t.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { t.hidden = true; }, 6000);
}
$("#log-clear").onclick = () => logEl.replaceChildren();

// ---- HTTP API: returns the JSON answer, or null after showing the error ----
async function api(path, body) {
  try {
    let j;
    if (demo) j = await demo.api(path, body);
    else {
      const r = await fetch(path, body === undefined ? undefined
        : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
      j = await r.json().catch(() => ({}));
      if (!r.ok || j.ok === false) j = { ok: false, error: j.error || `HTTP ${r.status} ${r.statusText}` };
    }
    if (j.ok === false) throw new Error(j.error || "failed");
    return j;
  } catch (e) {
    showError(`${path}: ${e.message}`);
    return null;
  }
}

// ---- top bar ----
const fmt = (x, digits, unit) => (x == null ? "—" : `${x.toFixed(digits)}${unit}`);
function setState(s) {
  const pill = $("#conn");
  if (!s) {
    pill.dataset.state = "down";
    $("#conn-text").textContent = "Server offline";
    return;
  }
  pill.dataset.state = s.connected ? "live" : "off";
  $("#conn-text").textContent = s.connected
    ? `${s.demo ? "DEMO" : "USB PTP"}${s.usb ? ` ${s.usb}` : ""} · ${fmt(s.fps, 1, " FPS")} · ${fmt(s.frame_ms, 0, " ms")}`
    : "No camera";
  pill.title = `GUI mode ${s.gui_mode ?? "—"} ${s.gui_mode_name ?? ""} · board ${s.board ?? "—"} · uptime ${fmt(s.uptime_ms && s.uptime_ms / 1000, 0, " s")}`;
  $("#sd").textContent = s.sd_free == null ? "—" : `${(s.sd_free / 1e9).toFixed(1)} GB`;
}

function onEvent(e) {
  if (e.type === "state") setState(e);
  else if (e.type === "log") log(e.text, "cam");
  else if (e.type === "file") addFile(e);
}

function addFile(e) {
  log(`new file ${e.path} (${(e.size / 1e6).toFixed(1)} MB)`, "cam");
  const li = document.createElement("li");
  const name = e.path.split("\\").pop();
  li.innerHTML = `<div class="thumb"></div><span></span>`;
  li.firstChild.textContent = name.split(".").pop();
  li.lastChild.textContent = name;
  li.title = e.path;
  $("#filmstrip").append(li);
  li.scrollIntoView({ inline: "end", block: "nearest" });
}

// ---- WebSockets (reconnect every 2 s) ----
const wsUrl = (p) => `${location.protocol === "https:" ? "wss" : "ws"}://${location.host}${p}`;
function connectEvents() {
  const ws = new WebSocket(wsUrl("/ws/events"));
  ws.onmessage = (m) => {
    try { onEvent(JSON.parse(m.data)); } catch (err) { showError(`/ws/events: ${err.message}`); }
  };
  ws.onclose = () => { setState(null); setTimeout(connectEvents, 2000); };
}
function connectFeed() {
  feed = new WebSocket(wsUrl("/ws/feed"));
  feed.binaryType = "arraybuffer";
  feed.onopen = sendFeedCtl;
  feed.onmessage = (m) => { if (m.data instanceof ArrayBuffer) onFrame(m.data); };
  feed.onclose = () => { feed = null; setTimeout(connectFeed, 2000); };
}
function feedSend(msg) {
  if (demo) demo.feed(msg);
  else if (feed?.readyState === WebSocket.OPEN) feed.send(JSON.stringify(msg));
}
function sendFeedCtl() {
  feedSend({ flags: FEED_FLAGS[view.layer] });
  feedSend({ pause: view.tab !== "studio" || document.hidden }); // no USB frame polling while nobody looks
}
document.addEventListener("visibilitychange", sendFeedCtl);

// ---- frames ----
const tel = { frames: 0, bytes: 0, hits: 0, t0: performance.now(), lastErr: "", n: 0 };
function onFrame(buf) {
  let f;
  try { f = parseKfrm(buf); } catch (e) {
    if (e.message !== tel.lastErr) showError((tel.lastErr = e.message)); // one toast per distinct error, not 30/s
    return;
  }
  tel.lastErr = "";
  renderer?.frame(f);
  draw();
  if (f.lv && ++tel.n % 4 === 0) drawHist(f.lv.y);
  tel.frames++;
  tel.bytes += f.bytes;
  if (!f.osd[0] && !f.osd[1] && (f.osdActive[0] || f.osdActive[1])) tel.hits++;
  const now = performance.now(), dt = (now - tel.t0) / 1000;
  if (dt >= 1) {
    const osdBytes = f.bytes - KFRM_HDR - (f.lv ? (f.lv.w * f.lv.h * 3) / 2 : 0);
    $("#telemetry").textContent = [
      f.lv ? `${f.lv.w}x${f.lv.h} NV12` : "no LV",
      osdBytes ? `OSD ${(osdBytes / 1024).toFixed(0)} KB` : view.layer === "clean" ? "OSD not polled" : `OSD cache HIT ${Math.round((100 * tel.hits) / tel.frames)}%`,
      `${(tel.frames / dt).toFixed(1)} fps`,
      `${(tel.bytes / dt / 1e6).toFixed(1)} MB/s`,
    ].join(" · ");
    Object.assign(tel, { frames: 0, bytes: 0, hits: 0, t0: now });
  }
}
function draw() { renderer?.draw(view); }

const histCtx = $("#hist").getContext("2d");
function drawHist(y) {
  const bins = new Uint32Array(64);
  let n = 0, lo = 0, hi = 0;
  for (let i = 0; i < y.length; i += 7, n++) {
    const v = y[i];
    bins[v >> 2]++;
    if (v < 64) lo++; else if (v >= 192) hi++;
  }
  const { width: W, height: H } = histCtx.canvas, max = Math.max(...bins);
  histCtx.clearRect(0, 0, W, H);
  histCtx.fillStyle = "rgba(205, 212, 226, 0.55)";
  bins.forEach((b, i) => { const h = (b / max) * (H - 2); histCtx.fillRect(i * 4, H - h, 4, h); });
  const pct = (x) => `${((100 * x) / n).toFixed(0)}%`;
  $("#h-lo").textContent = pct(lo);
  $("#h-mid").textContent = pct(n - lo - hi);
  $("#h-hi").textContent = pct(hi);
}

// ---- controls ----
for (const b of $$("[data-layer]")) b.onclick = () => {
  view.layer = b.dataset.layer;
  for (const x of $$("[data-layer]")) x.setAttribute("aria-pressed", x === b);
  sendFeedCtl();
  draw();
};
const toggle = (id, fn) => {
  const b = $(id);
  b.onclick = () => { const on = b.getAttribute("aria-pressed") !== "true"; b.setAttribute("aria-pressed", on); fn(on); };
};
toggle("#t-peak", (on) => { view.peak = on; draw(); });
toggle("#t-zebra", (on) => { view.zebra = on; draw(); });
toggle("#t-grid", (on) => $("#screen").classList.toggle("grid", on));

for (const b of $$("[data-key]")) b.onclick = () => api("/api/key", { key: b.dataset.key, ms: 120 });
for (const b of $$("[data-dial]")) b.onclick = () => api("/api/dial", { dial: b.dataset.dial, val: Number(b.dataset.val) });

let focusPos = 0; // relative steps sent since the page loaded
for (const b of $$("[data-focus]")) b.onclick = async () => {
  const steps = Number(b.dataset.focus);
  if (!(await api("/api/focus", { steps }))) return;
  focusPos += steps;
  $("#focus-pos").textContent = focusPos > 0 ? `+${focusPos}` : focusPos;
  $("#focus-cursor").style.left = `${50 + Math.max(-50, Math.min(50, focusPos / 40))}%`; // rail spans ±2000 steps
};
let afOn = false;
for (const b of $$("[data-af]")) b.onclick = async () => {
  if (!(await api("/api/af", { on: !afOn }))) return;
  afOn = !afOn;
  for (const x of $$("[data-af]")) x.setAttribute("aria-pressed", afOn);
};
$("#shoot").onclick = async () => {
  if (!(await api("/api/shoot", {}))) return;
  afOn = false; // the server releases sws with swr
  for (const x of $$("[data-af]")) x.setAttribute("aria-pressed", false);
  const fl = $("#flash");
  fl.classList.add("on");
  requestAnimationFrame(() => requestAnimationFrame(() => fl.classList.remove("on")));
};

for (const t of $$("[role=tab]")) t.onclick = () => {
  for (const x of $$("[role=tab]")) {
    x.setAttribute("aria-selected", x === t);
    document.getElementById(x.getAttribute("aria-controls")).hidden = x !== t;
  }
  view.tab = t.id.slice(4);
  sendFeedCtl();
};
addEventListener("pagehide", () => { // do not leave the shutter half-pressed when the tab closes
  if (afOn && !demo) fetch("/api/af", { method: "POST", keepalive: true, headers: { "Content-Type": "application/json" }, body: '{"on":false}' });
});
$("#fullscreen").onclick = () => (document.fullscreenElement ? document.exitFullscreen() : document.documentElement.requestFullscreen());

// ---- start ----
try { renderer = createRenderer($("#lv")); } catch (e) { showError(`Live view: ${e.message}`); }
if (new URLSearchParams(location.search).has("demo")) {
  demo = createDemo({ onFrame, onEvent });
  log("demo mode: frames and API answers come from demo.js, no server or camera");
  sendFeedCtl();
} else {
  fetch("/api/state").then((r) => r.json()).then(setState, () => setState(null));
  connectEvents();
  connectFeed();
}
