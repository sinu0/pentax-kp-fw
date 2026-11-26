// `?demo`: a client-side stand-in for the server. It builds real KFRM messages (NV12 + OSD, hash cache, RLE)
// from a generated test pattern, so the UI runs the same parse/RLE/WebGL path without a server or camera.
import { buildKfrm, encodeRle } from "./kfrm.js";

const W = 720, H = 480;
const canvas2d = (w = W, h = H) => Object.assign(document.createElement("canvas"), { width: w, height: h }).getContext("2d", { willReadFrequently: true });

function drawPattern() {
  const c = canvas2d();
  const g = c.createLinearGradient(0, 0, 0, H);
  g.addColorStop(0, "#23262e"); g.addColorStop(1, "#0b0c10");
  c.fillStyle = g; c.fillRect(0, 0, W, H);
  ["#c0c0c0", "#c0c000", "#00c0c0", "#00c000", "#c000c0", "#c00000", "#0000c0"].forEach((col, i) => {
    c.fillStyle = col; c.fillRect(30 + i * 94, 60, 94, 70);
  });
  for (let i = 0; i < 36; i++) { // Siemens star: fine detail for focus peaking
    c.fillStyle = i % 2 ? "#f0f0f0" : "#101010";
    c.beginPath(); c.moveTo(230, 290);
    c.arc(230, 290, 120, (i * Math.PI) / 18, ((i + 1) * Math.PI) / 18); c.fill();
  }
  const ramp = c.createLinearGradient(30, 0, 690, 0); // grey ramp: the right end trips the zebra
  ramp.addColorStop(0, "#000"); ramp.addColorStop(1, "#fff");
  c.fillStyle = ramp; c.fillRect(30, 430, 660, 30);
  c.fillStyle = "#e6e8ee"; c.font = "600 34px sans-serif"; c.fillText("KP STUDIO", 400, 270);
  c.font = "18px sans-serif"; c.fillText("demo test pattern · NV12 via KFRM", 400, 302);
  return c.canvas;
}

function toNv12(rgba) { // full-range BT.601, the inverse of the shader
  const y = new Uint8Array(W * H * 1.5);
  for (let i = 0, p = 0; i < W * H; i++, p += 4) y[i] = 0.299 * rgba[p] + 0.587 * rgba[p + 1] + 0.114 * rgba[p + 2];
  for (let r = 0, o = W * H; r < H; r += 2) {
    for (let x = 0; x < W; x += 2, o += 2) {
      const p = (r * W + x) * 4, R = rgba[p], G = rgba[p + 1], B = rgba[p + 2];
      y[o] = 128 - 0.168736 * R - 0.331264 * G + 0.5 * B;
      y[o + 1] = 128 + 0.5 * R - 0.418688 * G - 0.081312 * B;
    }
  }
  return y;
}

function osd1Pixels(clock) {
  const c = canvas2d();
  c.fillStyle = "rgba(0,0,0,0.55)"; c.fillRect(0, H - 40, W, 40);
  c.fillStyle = "#fff"; c.font = "20px sans-serif";
  c.fillText(`Av   1/125   F2.8   ISO 400   ±0.0      DEMO ${clock}`, 16, H - 13);
  c.strokeStyle = "#fff"; c.lineWidth = 2; c.strokeRect(W / 2 - 40, H / 2 - 30, 80, 60); // AF frame
  return new Uint8Array(c.getImageData(0, 0, W, H).data.buffer);
}

function osd0Pixels() {
  const c = canvas2d();
  c.fillStyle = "rgba(20,23,31,0.7)"; c.fillRect(W - 190, 12, 170, 50);
  c.fillStyle = "#f59e0b"; c.font = "16px sans-serif"; c.fillText("OSD0 (sent raw)", W - 176, 43);
  return new Uint8Array(c.getImageData(0, 0, W, H).data.buffer);
}

export function createDemo({ onFrame, onEvent }) {
  const pattern = drawPattern();
  const lvCtx = canvas2d();
  let focus = 0, nv12 = null, flags = 15, paused = false, seq = 0, shots = 411;
  const sent = [0, 0], t0 = performance.now();
  const osd0 = { pixels: osd0Pixels(), hash: 0x0d0d0d0d };
  let osd1 = { pixels: null, hash: 0 };
  let frames = 0, buildMs = 0, fps = 0;

  const renderLv = () => { // defocus = blur, so AF and the focus buttons visibly move the peaking
    lvCtx.filter = `blur(${Math.min(12, Math.abs(focus) / 60)}px)`;
    lvCtx.drawImage(pattern, 0, 0);
    nv12 = toNv12(lvCtx.getImageData(0, 0, W, H).data);
  };
  renderLv();

  const osdBody = (pixels, rle) => {
    if (!rle) return { data: pixels, rle: false };
    const r = encodeRle(pixels);
    return r.byteLength < pixels.byteLength ? { data: r, rle: true } : { data: pixels, rle: false };
  };

  const tick = () => {
    if (paused) return;
    const t = performance.now(), sec = Math.floor((t - t0) / 1000);
    if (osd1.hash !== sec + 1) osd1 = { pixels: osd1Pixels(new Date().toLocaleTimeString()), hash: sec + 1 };
    let lv = null;
    if (flags & 1) { // moving square so frames visibly flow
      const y = nv12.slice(), x0 = Math.floor((t / 5) % (W - 24));
      for (let r = 150; r < 174; r++) y.fill(235, r * W + x0, r * W + x0 + 24);
      lv = { w: W, h: H, nv12: y };
    }
    const layer = (i, o) => {
      const want = flags & (2 << i) && o.hash !== sent[i]; // server-side hash cache: send only on change
      if (want) sent[i] = o.hash;
      return { w: W, h: H, hash: o.hash, active: true, ...(want ? osdBody(o.pixels, i === 1 && flags & 8) : { data: null }) };
    };
    const buf = buildKfrm({ ticks: t - t0, guiMode: 3, lv, osd: [layer(0, osd0), layer(1, osd1)] });
    buildMs = performance.now() - t;
    frames++;
    onFrame(buf);
  };
  setInterval(tick, 33);

  const state = () => ({
    connected: true, demo: true, usb: null, fps, frame_ms: Math.round(buildMs), gui_mode: 3, gui_mode_name: "LiveView",
    uptime_ms: Math.round(performance.now() - t0), sd_total: 64e9, sd_free: 24.8e9, board: 15, log_seq: seq,
  });
  setInterval(() => { fps = frames; frames = 0; onEvent({ type: "state", ...state() }); }, 1000);
  const log = (text) => onEvent({ type: "log", seq: ++seq, text: `demo: ${text}` });

  return {
    feed(msg) {
      if ("flags" in msg) { flags = msg.flags; sent[0] = sent[1] = 0; }
      if ("pause" in msg) paused = !!msg.pause;
    },
    async api(path, body = {}) {
      if (path === "/api/state") return state();
      if (path === "/api/focus") {
        if (Math.abs(focus + body.steps) > 1500) return { ok: false, error: "demo: focus end stop (±1500 steps)" };
        focus += body.steps; renderLv();
      } else if (path === "/api/af" && body.on) setTimeout(() => { focus = 0; renderLv(); log("AF locked"); }, 300);
      else if (path === "/api/shoot") {
        const p = `C:\\DCIM\\100_PENT\\IMGP${String(++shots).padStart(4, "0")}.JPG`;
        setTimeout(() => onEvent({ type: "file", path: p, size: 8123456 }), 400);
      }
      log(`${path} ${JSON.stringify(body)}`);
      return { ok: true };
    },
  };
}
