// KP Body tab: the rear body photo with the 17 hotspots of emu/kp/viewer.py, press-and-hold keys over
// POST /api/key {"action": "down"|"up"}, dials by wheel/drag/click/arrows, and a live LCD on the same WebGL renderer.
import { $, el, S, on, api, sendKey, beacon, renderers, showError } from "./core.js";
import { MD_MODES, mdPosition, backdropToAlpha } from "./logic.js";
import { createRenderer } from "./gl.js";

// emu/kp/viewer.py HOTSPOTS on kp_rear.jpg (905x695), in %: left, top, width, height, shape, kind, target, title.
const HOTSPOTS = [
  [4.0, 19.5, 14.5, 10.5, "rect", "dial", "md", "Mode dial"],
  [55.2, 19.0, 14.0, 8.5, "rect", "sfd", "sfd", "Smart Function Dial"],
  [59.5, 26.2, 8.8, 5.2, "rect", "key", "Live view", "Live View"],
  [71.5, 25.0, 6.4, 5.2, "round", "key", "Release", "Shutter release (Shift = half press only)"],
  [78.0, 24.0, 12.2, 6.4, "rect", "rotary", "sd", "3rd setting dial (its key ID is not decoded yet)"],
  [9.8, 31.2, 5.6, 7.4, "round", "key", "Erase", "Fx2 / Erase"],
  [60.4, 33.8, 12.8, 6.4, "rect", "rotary", "rd", "Rear e-dial"],
  [75.3, 31.2, 5.8, 7.4, "round", "key", "AF/AE-L", "AF / AE-L"],
  [71.1, 43.2, 5.4, 7.0, "round", "key", "Green", "Green button"],
  [72.7, 52.8, 5.6, 7.0, "round", "key", "Playback", "Playback"],
  [75.6, 63.3, 6.4, 5.8, "round", "key", "Up", "Up / ISO"],
  [71.2, 68.7, 5.0, 7.8, "round", "key", "Left", "Left / Flash"],
  [76.1, 69.2, 5.4, 6.8, "round", "key", "OK", "OK"],
  [81.3, 68.7, 5.0, 7.8, "round", "key", "Right", "Right / Drive"],
  [75.6, 76.1, 6.4, 5.8, "round", "key", "Down", "Down / WB"],
  [71.8, 82.6, 5.6, 7.2, "round", "key", "INFO", "INFO / Control panel"],
  [79.9, 82.6, 5.6, 7.2, "round", "key", "MENU", "MENU"],
];
// Hotspot -> agent key names (mods/assets/kphb/agent.c keys[]), pressed in order, released in reverse.
const KEYS = {
  "Live view": ["live"], Release: ["sws", "swr"], Erase: ["erase"], "AF/AE-L": ["afstart"], Green: ["green"], Playback: ["disp"],
  Up: ["up"], Left: ["left"], OK: ["ok"], Right: ["right"], Down: ["down"], INFO: ["info"], MENU: ["menu"],
};
// Smart Function Dial: /api/dial sfd takes the function number (SW_sfd), not a dial position.
const SFD = ["Nop", "Wi-Fi", "Crop", "SR", "Grid", "HDR", "Bracket", "Continuous", "ISO", "Xv"];

// ---- keys: core.js sendKey keeps them in order ----
const held = new Map(); // hotspot label -> {keys, b}
const send = (key, action) => sendKey({ key, action });
const showHeld = () => { $("#held").textContent = held.size ? [...held.keys()].join(", ") : "none"; };
function press(label, b, keys) {
  if (held.has(label)) return;
  held.set(label, { keys, b });
  b.setAttribute("aria-pressed", "true");
  let sent;
  for (const k of keys) sent = send(k, "down");
  showHeld();
  return sent;
}
function release(label) {
  const h = held.get(label);
  if (!h) return;
  held.delete(label);
  h.b.setAttribute("aria-pressed", "false");
  for (const k of [...h.keys].reverse()) send(k, "up");
  showHeld();
}
const releaseAll = () => { for (const label of [...held.keys()]) release(label); };
addEventListener("blur", releaseAll);
document.addEventListener("visibilitychange", () => { if (document.hidden) releaseAll(); });
on("tab", (e) => { if (e.tab !== "body") releaseAll(); });
addEventListener("pagehide", () => { // queued fetches die with the page: send every release as keepalive
  for (const [, h] of held) for (const k of [...h.keys].reverse()) beacon("/api/key", { key: k, action: "up" });
  held.clear();
});

$("#open-launcher").onclick = async () => { // the launcher's hotkey needs two buttons at once, a mouse has one
  await press("Launcher", $("#open-launcher"), ["green", "info"]);
  setTimeout(() => release("Launcher"), 900); // from when the camera has both down; the launcher wants 0.3 s
};

function keyHotspot(b, label) {
  const keysFor = (shift) => (label === "Release" && shift ? ["sws"] : KEYS[label]);
  b.setAttribute("aria-pressed", "false");
  b.onpointerdown = (e) => {
    if (e.button !== 0) return;
    e.preventDefault(); // no focus steal or text selection while holding
    b.setPointerCapture(e.pointerId); // a drag off the button still ends in pointerup here
    press(label, b, keysFor(e.shiftKey));
  };
  b.onpointerup = b.onpointercancel = b.onlostpointercapture = () => release(label);
  b.onkeydown = (e) => { if ((e.key === " " || e.key === "Enter") && !e.repeat) { e.preventDefault(); press(label, b, keysFor(e.shiftKey)); } };
  b.onkeyup = (e) => { if (e.key === " " || e.key === "Enter") release(label); };
  b.onblur = () => release(label);
}

// ---- dials: wheel, drag (24 px per detent), click on the left/right half, arrow keys ----
const dialState = { md: null, sfd: null };
function showDials() {
  $("#md-val").textContent = dialState.md == null ? "—" : MD_MODES[dialState.md][0];
  $("#sfd-val").textContent = dialState.sfd == null ? "—" : SFD[dialState.sfd];
  for (const [k, badge] of Object.entries(dialBadges)) badge.textContent = k === "md" ? $("#md-val").textContent : `SFD ${$("#sfd-val").textContent}`;
}
const dialBadges = {};
function turn(target, d) {
  if (target === "rd") return api("/api/dial", { dial: "rd", val: d });
  if (target === "md") {
    const i = ((dialState.md ?? 0) + d + MD_MODES.length) % MD_MODES.length;
    dialState.md = i;
    showDials();
    return api("/api/dial", { dial: "md", val: MD_MODES[i][1] });
  }
  dialState.sfd = ((dialState.sfd ?? 0) + d + SFD.length) % SFD.length;
  showDials();
  return api("/api/dial", { dial: "sfd", val: dialState.sfd });
}
function dialHotspot(b, target) {
  b.classList.add("dialhs");
  let x0 = null, moved = false;
  b.addEventListener("wheel", (e) => { e.preventDefault(); turn(target, e.deltaY > 0 ? 1 : -1); }, { passive: false });
  b.onpointerdown = (e) => { if (e.button === 0) { b.setPointerCapture(e.pointerId); x0 = e.clientX; moved = false; } };
  b.onpointermove = (e) => {
    if (x0 == null) return;
    const n = Math.trunc((e.clientX - x0) / 24);
    if (n) { x0 += n * 24; moved = true; for (let i = 0; i < Math.abs(n); i++) turn(target, Math.sign(n)); }
  };
  b.onpointerup = (e) => {
    if (x0 != null && !moved) { const r = b.getBoundingClientRect(); turn(target, e.clientX - r.left < r.width / 2 ? -1 : 1); }
    x0 = null;
  };
  b.onpointercancel = () => { x0 = null; };
  b.onkeydown = (e) => {
    const d = { ArrowLeft: -1, ArrowDown: -1, ArrowRight: 1, ArrowUp: 1 }[e.key];
    if (d) { e.preventDefault(); turn(target, d); }
  };
}
on("exposure", (e) => { // seed the mode dial from the camera's exposure mode
  const i = mdPosition(e.mode);
  if (i >= 0 && i !== dialState.md) { dialState.md = i; showDials(); }
});

const body = $("#kp-body");
for (const [l, t, w, h, shape, kind, target, title] of HOTSPOTS) {
  const b = el("button", { type: "button", className: `hs ${shape}`, title });
  b.style.cssText = `left:${l}%;top:${t}%;width:${w}%;height:${h}%`;
  b.setAttribute("aria-label", title);
  const badge = el("span", { className: "badge", textContent: kind === "key" ? target : kind === "rotary" ? target.toUpperCase() : "—" });
  b.append(badge);
  if (kind === "key") keyHotspot(b, target);
  else if (target === "sd") b.disabled = true;
  else {
    dialHotspot(b, target);
    if (kind !== "rotary") dialBadges[target] = badge;
  }
  body.append(b);
}
showDials();
$("#show-hs").onchange = (e) => body.classList.toggle("show-hs", e.target.checked);

try {
  renderers.push({ r: createRenderer($("#lcd")), tab: "body", view: () => ({ layer: "lvosd" }) });
} catch (e) { showError(`KP Body LCD: ${e.message}`); }

// The body photo has a white studio backdrop: make it transparent once, the first time the tab shows (same size,
// so the hotspots stay aligned). Any failure (no canvas, tainted image) keeps the original photo.
const bodyImg = $(".body-img");
let cleaned = false;
async function darkBackdrop() {
  if (cleaned || S.tab !== "body" || !bodyImg.complete || !bodyImg.naturalWidth) return;
  cleaned = true;
  try {
    const c = el("canvas", { width: bodyImg.naturalWidth, height: bodyImg.naturalHeight }), g = c.getContext("2d", { willReadFrequently: true });
    g.drawImage(bodyImg, 0, 0);
    const d = g.getImageData(0, 0, c.width, c.height);
    backdropToAlpha(d.data, c.width, c.height);
    g.putImageData(d, 0, 0);
    const blob = await new Promise((r) => c.toBlob(r, "image/png"));
    if (!blob) return;
    const url = URL.createObjectURL(blob);
    bodyImg.addEventListener("load", () => URL.revokeObjectURL(url), { once: true }); // decoded: the blob can go
    bodyImg.src = url;
  } catch { /* the original photo stays */ }
}
on("tab", darkBackdrop);
bodyImg.addEventListener("load", darkBackdrop, { once: true });
