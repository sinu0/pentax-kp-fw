// `?demo`: a client-side stand-in for the server (docs/kp-studio-api.md v1 + v2). It builds real KFRM messages
// (NV12 + OSD, hash cache, RLE) from a generated test pattern, so the UI runs the same parse/RLE/WebGL path without a
// server or camera, and answers every API call: exposure, shots, gallery with generated thumbnails, jobs, files, logs.
// The lever: `live`/`movie` held -> live view (mode 3), or composition adjustment (mode 12) first with `?demo&compose`
// (setting 0x98 on); arrows move the framing, OK confirms, MENU cancels; auto power-off after 60 s of LV (`&apo=S`).
import { buildKfrm, encodeRle } from "./kfrm.js";
import { EASE, joinPath, MD_MODES, FRAMING_STEP, fmtFraming, renderName, safeName } from "./logic.js";
import { createCameraMock } from "./camlogic.js";
import { APP_NAME } from "./client-logic.js";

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
  c.fillStyle = "#e6e8ee"; c.font = "600 34px sans-serif"; c.fillText(APP_NAME.toUpperCase(), 400, 270);
  c.font = "18px sans-serif"; c.fillText("demo test pattern · NV12 via KFRM", 400, 302);
  return c.canvas;
}

function drawStars() { // &stars: a dark sky with ~70 point stars (seeded), for the astro focus aid
  const c = canvas2d();
  c.fillStyle = "#07080c"; c.fillRect(0, 0, W, H);
  let seed = 7;
  const rnd = () => ((seed = (seed * 1664525 + 1013904223) >>> 0) / 2 ** 32);
  for (let i = 0; i < 70; i++) {
    const v = 120 + 135 * rnd() ** 2 | 0;
    c.fillStyle = `rgb(${v},${v},${v})`; c.beginPath(); c.arc(20 + rnd() * (W - 40), 20 + rnd() * (H - 40), 1.4 + rnd() * 0.5, 0, 7); c.fill();
  }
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

function osd1Pixels(exposure) {
  const c = canvas2d();
  c.fillStyle = "rgba(0,0,0,0.55)"; c.fillRect(0, H - 40, W, 40);
  c.fillStyle = "#fff"; c.font = "20px sans-serif";
  c.fillText(`${exposure}   ISO 400   ±0.0      DEMO ${new Date().toLocaleTimeString()}`, 16, H - 13);
  c.strokeStyle = "#fff"; c.lineWidth = 2; c.strokeRect(W / 2 - 40, H / 2 - 30, 80, 60); // AF frame
  return new Uint8Array(c.getImageData(0, 0, W, H).data.buffer);
}

function osd0Pixels() {
  const c = canvas2d();
  c.fillStyle = "rgba(20,23,31,0.7)"; c.fillRect(W - 190, 12, 170, 50);
  c.fillStyle = "#f59e0b"; c.font = "16px sans-serif"; c.fillText("OSD0 (sent raw)", W - 176, 43);
  return new Uint8Array(c.getImageData(0, 0, W, H).data.buffer);
}

const SHUTTERS = ["1/4000", "1/2000", "1/1000", "1/500", "1/250", "1/125", "1/60", "1/30", "1/15", "1/8", "1/4", "1/2", "1\"", "2\"", "4\""];
const APERTURES = ["F2.8", "F3.5", "F4.0", "F4.5", "F5.6", "F6.3", "F8.0", "F11", "F16", "F22"];
const MODES = Object.fromEntries(MD_MODES.map(([m, i]) => [i, m])); // SW_md index -> mode, as /api/dial md takes it
const GUI = { 0: "Mode_0", 1: "StatusScreen", 2: "ShootingGuide", 3: "LiveView", 12: "FramingAdjust" };
const params = new URLSearchParams(location.search);
const STARS = params.has("stars"); // &stars: star field whose blur follows the demo focus, for the astro focus aid (HFR has a minimum at focus 0)
const FLASH = params.has("flash"); // &flash: a lightning-like flash every 5 s, for the trap's lightning mode
const COMPOSE = params.has("compose"), APO_S = Number(params.get("apo")) || 60;
const DENY = /^(MED_(NF|MW|MRW|MINIT|DEL|FW|FP|RM|COPY|UTEST|DMTEST)|SYS_(WRITE|VENDOR|CC|CRASH))|^\S*(FORMAT|FWUP|NAND|EEPROM|FLASH)/i;
// the agent's `mod` answer: key|label|state|takes|want|min|max|step|t or n|choices|value (logic.js parseMods)
const MODS = ["zebra_high|Zebra high|on|live|1|200|255|5|n||235", "eye_af_side|Eye AF (LV face)|off|live|0|1|2|1|n|right,left|1",
  "afc_sensitivity|AF.C Sensitivity|off|unknown|0|1|5|1|n|1:sticky,2:calm,3:stock,4:fast,5:snappy|5", "debug_banner|DebugMode label|off|restart|0|0|1|1|t|.,none|."].map((r) => r.split("|"));
function demoMod(key, val) {
  for (const m of MODS) if (key === "off" || (m[0] === key && val)) {
    const on = key !== "off" && val !== "off";
    [m[2], m[4], m[10]] = [m[3] === "restart" ? (on ? "restart" : "off") : on ? "on" : "off", on ? "1" : "0", on ? val : m[10]];
  }
  return ["mod ok", ...MODS.map((m) => m.join("|"))].join("\r\n");
}
const LOGS = ["GuiApp: mode 3 LiveView", "AF: contrast scan done", "SettingDataService: sync", "ExtComApp: PTP op 0x9F0A", "lens: drive done", "FS: free clusters updated"];
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

export function createDemo({ onFrame, onEvent }) {
  const cam = createCameraMock(); // /api/camera* (camlogic.js)
  const pattern = STARS ? drawStars() : drawPattern();
  const lvCtx = canvas2d();
  let focus = 0, nv12 = null, flags = 15, paused = false, shooting = false, seq = 0, shots = 4424;
  const sent = [0, 0], t0 = performance.now();
  const osd0 = { pixels: osd0Pixels(), hash: 0x0d0d0d0d };
  let osd1 = { pixels: null, hash: 0 };
  let frames = 0, buildMs = 0, fps = 0, sdFree = 24.8e9;
  const exp = { md: 4, tv: 6, av: 0, iso: "400", ev: "0.0" };
  let mode = 1, lvSince = 0, fr = [0, 0], fr0 = [0, 0]; // GUI mode, LV start (auto power-off), framing offset in steps
  const held = new Set();

  let depth = params.has("depth"); // &depth (or a focus sweep): the left half peaks at focus -300, the right half at +200
  const renderLv = () => { // defocus = blur, so AF and the focus buttons visibly move the peaking
    if (depth) {
      lvCtx.clearRect(0, 0, W, H);
      [[0, -300], [W / 2, 200]].forEach(([x, f0]) => {
        lvCtx.save(); lvCtx.beginPath(); lvCtx.rect(x, 0, W / 2, H); lvCtx.clip();
        lvCtx.filter = `blur(${Math.min(12, Math.abs(focus - f0) / 60)}px)`;
        lvCtx.drawImage(pattern, fr[0] * 4, fr[1] * 4); lvCtx.restore();
      });
      nv12 = toNv12(lvCtx.getImageData(0, 0, W, H).data); return;
    }
    lvCtx.filter = `blur(${(STARS ? 0.8 : 0) + Math.min(12, Math.abs(focus) / 60)}px)`;
    lvCtx.clearRect(0, 0, W, H);
    lvCtx.drawImage(pattern, fr[0] * 4, fr[1] * 4); // the framing offset moves the picture
    nv12 = toNv12(lvCtx.getImageData(0, 0, W, H).data);
  };
  renderLv();

  const osdBody = (pixels, rle) => {
    if (!rle) return { data: pixels, rle: false };
    const r = encodeRle(pixels);
    return r.byteLength < pixels.byteLength ? { data: r, rle: true } : { data: pixels, rle: false };
  };

  const tick = () => {
    if (paused || shooting) return;
    const t = performance.now(), sec = Math.floor((t - t0) / 1000);
    const text = `${GUI[mode] ?? mode}${mode === 12 ? ` ${fmtFraming(fr[0], fr[1])}` : ""}  ${MODES[exp.md]} ${SHUTTERS[exp.tv]} ${APERTURES[exp.av]}`;
    if (osd1.sec !== sec || osd1.text !== text) osd1 = { pixels: osd1Pixels(text), hash: osd1.hash + 1, sec, text };
    let lv = null;
    if (flags & 1 && mode !== 0) { // asleep: no live view // moving square so frames visibly flow
      const y = nv12.slice(), x0 = Math.floor((t / 5) % (W - 24));
      if (!STARS) for (let r = 150; r < 174; r++) y.fill(235, r * W + x0, r * W + x0 + 24);
      if (FLASH && (t - t0) % 5000 > 4900) for (let i = 0; i < W * H; i++) y[i] = Math.min(255, y[i] + 90);
      lv = { w: W, h: H, nv12: y };
    }
    const layer = (i, o) => {
      const want = flags & (2 << i) && o.hash !== sent[i]; // server-side hash cache: send only on change
      if (want) sent[i] = o.hash;
      return { w: W, h: H, hash: o.hash, active: true, ...(want ? osdBody(o.pixels, i === 1 && flags & 8) : { data: null }) };
    };
    const buf = buildKfrm({ ticks: t - t0, guiMode: mode, lv, osd: [layer(0, osd0), layer(1, osd1)] });
    buildMs = performance.now() - t;
    frames++;
    onFrame(buf);
  };
  setInterval(tick, 33);

  // Thermistors as the server sends them (docs/kp-studio-api.md "temps"): start 42..50 °C, +0.25 °C/s, so Cis
  // warns after ~40 s and stops after ~60 s; back to the start every 90 s. AD from the inverted formulas A/B/C.
  const TEMP0 = [50, 45, 47, 42, 44, 46, 47], NAMES = ["Cis", "Ccd", "M100", "J300", "Wifi", "Sd1", "Sd2"];
  const LIMITS = { 0: [60, 65], 2: [60, 65], 4: [67, 67], 5: [68, 72] };
  const toAd = (id, c) => {
    const k = c + 273.15;
    if (id === 2 || id === 3) return 768 / (Math.exp(4034 / k - 13.53) + 0.06912 + 0.75);
    const [b, a, s] = id === 4 ? [4250, 14.254, 0.2] : [4100, 13.751, 0.44118];
    const r = Math.exp(b / k - a);
    return (1024 * r) / (s + r);
  };
  const temps = () => TEMP0.map((c0, id) => {
    const c = Math.round((c0 + (((performance.now() - t0) / 1000) % 90) * 0.25) * 10) / 10, l = LIMITS[id];
    return { id, name: NAMES[id], c, ad: Math.round(toAd(id, c)), level: l ? (c >= l[1] ? "stop" : c >= l[0] ? "warn" : "ok") : null };
  });
  const tempLevel = (t) => ["stop", "warn", "ok"].find((l) => t.some((x) => x.level === l)) ?? null;
  // ---- sessions as session.rs keeps them: per session the camera path -> local index, sequence, Look and template ----
  const today = new Date().toLocaleDateString("sv"), TEMPLATE = "{session}_{sub}_{seq:04}";
  const sessions = { [today]: { template: TEMPLATE, sub: "", seq: 0, files: {} } };
  let current = today;
  const sessInfo = () => {
    const s = sessions[current], subs = Object.values(s.files).map((l) => l.split("/")).filter((p) => p.length === 5).map((p) => p[3]);
    return { name: current, template: s.template, sub: s.sub, seq: s.seq, subs: [...new Set(subs)].sort(), backup: { target: s.backup ?? "", queued: 0, copied: Object.keys(s.files).length, last_error: null } };
  };
  function sessDownload(f) { // shortcut: no RAW+JPEG twin (the demo card has none)
    const s = sessions[current];
    if (s.files[f.path]) return s.files[f.path];
    const ext = f.name.split(".").pop(), dir = ["session", current, "Captures", s.sub].filter(Boolean).join("/");
    const stem = renderName(s.template, { session: current, sub: s.sub, date: today, seq: ++s.seq, orig: f.name.replace(/\.[^.]*$/, ""), iso: 400, lens: "35mm" });
    let local = `${dir}/${stem}.${ext}`;
    for (let i = 2; Object.values(s.files).includes(local); i++) local = `${dir}/${stem}-${i}.${ext}`;
    return (s.files[f.path] = local);
  }
  const state = (t = temps()) => ({
    connected: true, demo: true, usb: null, fps, frame_ms: Math.round(buildMs), gui_mode: mode, gui_mode_name: GUI[mode] ?? `Mode_${mode}`, held: [...held],
    uptime_ms: Math.round(performance.now() - t0), sd_total: 64e9, sd_free: sdFree, battery: null, board: 15, log_seq: seq, error: null, focus_pos: focus,
    temps: t, temp_level: tempLevel(t), session: sessInfo(), tether: { ...tether },
  });
  const setMode = (m) => {
    if (m === 3 && mode !== 3) lvSince = performance.now();
    if (m === 12) fr0 = [...fr];
    mode = m;
    onEvent({ type: "state", ...state() });
  };
  setInterval(() => {
    if (mode === 3 && performance.now() - lvSince > APO_S * 1000) { mode = 0; log("auto power-off (New Mode Id 0)"); }
    fps = frames; frames = 0; onEvent({ type: "state", ...state() });
  }, 1000);
  // /api/key as the camera takes it (docs/usb-live.md "Keys, levers and dials")
  function key({ key: k, action }) {
    if (action === "down") held.add(k);
    else if (action === "up") held.delete(k);
    if (mode === 0) { if (action !== "up") setMode(1); } // a press (standing in for a button on the camera) wakes it to the status screen, not LV; a lever release does not
    else if (k === "live" || k === "movie") setMode(action !== "down" ? 1 : k === "live" && COMPOSE ? 12 : 3); // press = a flick
    else if (mode === 12 && action !== "up") {
      if (FRAMING_STEP[k]) { fr = fr.map((v, i) => Math.max(-32, Math.min(32, v + FRAMING_STEP[k][i]))); renderLv(); }
      else if (k === "ok" || k === "menu") { if (k === "menu") { fr = fr0; renderLv(); } setMode(3); }
    }
  }
  const log = (text) => onEvent({ type: "log", seq: ++seq, text: `demo: ${text}` });
  setInterval(() => onEvent({ type: "log", seq: ++seq, text: LOGS[seq % LOGS.length] }), 2500);

  // ---- card: two DCIM folders, newest first; blur stands for how far off focus the shot was ----
  const folders = ["C:\\DCIM\\101_2611", "C:\\DCIM\\100_2511"];
  const gallery = { [folders[0]]: [], [folders[1]]: [] };
  const mkFile = (folder, n, ext, blur) => {
    const name = `IMGP${String(n).padStart(4, "0")}.${ext}`;
    return { path: joinPath(folder, name), name, size: ext === "DNG" ? 28.6e6 + n * 1e4 : 9.2e6, local: null, blur };
  };
  [7, 4, 1.5, 0, 0.8, 3, 6].forEach((b, i) => gallery[folders[0]].unshift(mkFile(folders[0], 4418 + i, "DNG", b)));
  [0, 2, 0.5].forEach((b, i) => gallery[folders[1]].unshift(mkFile(folders[1], 4301 + i, "JPG", b)));
  const findFile = (path) => Object.values(gallery).flat().find((f) => f.path === path);
  const thumbs = new Map();
  const thumbUrl = (path) => {
    if (!thumbs.has(path)) {
      const f = findFile(path), c = canvas2d(480, 320);
      c.filter = `blur(${(f?.blur ?? 0) * 0.66}px)`;
      c.drawImage(pattern, 0, 0, 480, 320);
      c.filter = "none";
      c.fillStyle = "rgba(0,0,0,0.6)"; c.fillRect(0, 290, 480, 30);
      c.fillStyle = "#e6e8ee"; c.font = "16px sans-serif"; c.fillText(`${f?.name ?? path} · demo preview`, 10, 311);
      thumbs.set(path, c.canvas.toDataURL("image/jpeg", 0.9));
    }
    return thumbs.get(path);
  };
  let tether = { on: true, auto_download: false };
  function newShot() {
    const folder = folders[0], f = mkFile(folder, ++shots, "DNG", Math.abs(focus) / 60);
    gallery[folder].unshift(f);
    sdFree -= f.size;
    if (tether.on) setTimeout(() => onEvent({ type: "file", path: f.path, size: f.size, local: tether.auto_download ? sessDownload(f) : null }), 300);
    return f;
  }

  // ---- jobs: one at a time, progress events ----
  const jobs = [], timers = new Map();
  let jobSeq = 0;
  function startJob(spec) {
    const job = { id: ++jobSeq, type: spec.type, state: "running", done: 0, total: spec.type === "pull" ? 20 : spec.frames, msg: "" };
    const start = focus;
    jobs.unshift(job);
    const ev = () => onEvent({ ...job, type: "job", job_type: job.type });
    const every = spec.type === "stack" ? 700 + spec.settle_ms : spec.type === "pull" ? (spec.duration_s * 1000) / 20 : Math.min(1000, spec.every_s * 1000);
    timers.set(job.id, setInterval(() => {
      job.done++;
      if (spec.type === "stack") { focus += spec.step; renderLv(); job.msg = `${newShot().name} at focus ${focus}`; }
      else if (spec.type === "pull") { focus = Math.round(spec.from + (spec.to - spec.from) * (EASE[spec.ease] || EASE.linear)(job.done / job.total)); renderLv(); job.msg = `focus ${focus}`; }
      else {
        const ev = Math.min(job.done / 3, 6);
        job.msg = `${newShot().name}${spec.every_s > 1 ? " (demo runs 1 frame/s)" : ""}`;
        if (spec.ramp) job.msg += ` · 1/${Math.round(125 / 2 ** ev)} ISO 100 · light ${(-ev).toFixed(1)} EV, ${ev < 6 ? "falling" : "steady"}`;
      }
      if (job.done >= job.total) {
        clearInterval(timers.get(job.id));
        job.state = "done";
        if (spec.type === "stack" && spec.return) { focus = start; renderLv(); job.msg += ", focus returned"; }
      }
      ev();
    }, every));
    ev();
    return job;
  }

  // ---- file systems for the Dev browser ----
  const FS = {
    "C:\\": [["DCIM", 1], ["KPHB", 1], ["MISC", 1]],
    "C:\\DCIM": folders.map((f) => [f.split("\\").pop(), 1]),
    "C:\\KPHB": [["APPS", 1], ["AGENT.KPH", 0, 16620], ["AGENT.LOG", 0, 4210]],
    "C:\\KPHB\\APPS": [["HELLO.KPH", 0, 2048], ["LVHIST.KPH", 0, 6144], ["DOOM.KPH", 0, 412000], ["USBCONN.KPH", 0, 3072]],
    "C:\\MISC": [],
    "A:\\": [["SYSTEM", 1], ["ERRLOG.TXT", 0, 1834]],
    "A:\\SYSTEM": [["SETTING.BIN", 0, 760]],
    "E:\\": [["FONT", 1], ["LANG.BIN", 0, 98304]],
    "E:\\FONT": [["JP16.FNT", 0, 524288]],
  };
  const ls = (path) => {
    if (gallery[path]) return gallery[path].map((f) => ({ name: f.name, dir: false, size: f.size }));
    const e = FS[path];
    return e && e.map(([name, dir, size = 0]) => ({ name, dir: !!dir, size }));
  };

  const ok = (x = {}) => ({ ok: true, ...x });
  const fail = (error, status = 400) => ({ ok: false, status, error: `demo: ${error}` });
  const depth0 = depth;
  return {
    setDepth(on) { depth = on || depth0; renderLv(); },
    feed(msg) {
      if ("flags" in msg) { flags = msg.flags; sent[0] = sent[1] = 0; }
      if ("pause" in msg) paused = !!msg.pause;
    },
    thumbUrl,
    localUrl: (local) => thumbUrl(Object.values(sessions).flatMap((s) => Object.entries(s.files)).find(([, l]) => l === local)?.[0] ?? local),
    camFileUrl: (path) => (findFile(path) ? thumbUrl(path) : URL.createObjectURL(new Blob([`demo contents of ${path}\n`]))),
    async api(path, body = {}, method) {
      const [route, qs] = path.split("?"), query = new URLSearchParams(qs);
      if (route !== "/api/exposure" && route !== "/api/gallery") log(`${method || ""} ${path} ${JSON.stringify(body ?? {})}`);
      switch (route) {
        case "/api/state": return state();
        case "/api/exposure": return ok({ mode: MODES[exp.md] ?? null, shutter: SHUTTERS[exp.tv], aperture: APERTURES[exp.av], iso: exp.iso, ev: exp.ev, battery: 72,
          af_mode: "AF-S", af_area: "Auto", wb: "AWB", drive: "Single", metering: "Multi", custom_image: "Bright", format: "RAW", sr: true });
        case "/api/focus":
          if (Math.abs(focus + body.steps) > 1500) return fail("focus end stop (±1500 steps)");
          focus += body.steps; renderLv(); return ok({ pos: focus });
        case "/api/af":
          if (body.on) setTimeout(() => { focus = 0; renderLv(); log("AF locked"); }, 300);
          return ok();
        case "/api/dial":
          if (body.dial === "fd") exp.tv = Math.max(0, Math.min(SHUTTERS.length - 1, exp.tv + body.val));
          else if (body.dial === "rd") exp.av = Math.max(0, Math.min(APERTURES.length - 1, exp.av + body.val));
          else if (body.dial === "md") { if (!MODES[body.val]) return fail(`no mode dial position ${body.val}`); exp.md = body.val; }
          else if (body.dial !== "sfd") return fail("dial: fd, rd, md or sfd");
          return ok();
        case "/api/key":
          if (!body.key) return fail("key: a key name");
          key(body);
          return ok();
        case "/api/shoot": {
          shooting = true; // the server pauses frame polling around the shot
          await sleep(900);
          shooting = false;
          return ok({ file: newShot().path });
        }
        case "/api/gallery": {
          const folder = query.get("folder") || folders[0];
          if (!gallery[folder]) return fail(`no folder ${folder}`, 404);
          return ok({ folders, files: gallery[folder].map(({ blur, ...f }) => ({ ...f, local: sessions[current].files[f.path] ?? null })) });
        }
        case "/api/download": {
          const f = findFile(body.path);
          if (!f) return fail(`no file ${body.path}`, 404);
          await sleep(400);
          return ok({ local: sessDownload(f) });
        }
        case "/api/sessions":
          if (!("name" in body)) return ok({ current, sessions: Object.keys(sessions).sort() });
          if (!safeName(body.name)) return fail(`bad session name ${JSON.stringify(body.name)}`);
          if (sessions[body.name]) return fail(`session ${body.name} exists`, 409);
          sessions[body.name] = { template: TEMPLATE, sub: "", seq: 0, files: {} };
          current = body.name;
          return ok({ session: sessInfo() });
        case "/api/session/select":
          if (!sessions[body.name]) return fail(`no session ${body.name}`);
          current = body.name;
          return ok({ session: sessInfo() });
        case "/api/session": {
          if (body.template !== undefined && renderName(body.template, { session: "s", sub: "", date: "", seq: 1, orig: "o" }) === null) return fail(`bad naming template ${JSON.stringify(body.template)}`);
          if (body.backup && !body.backup.startsWith("/")) return fail(`backup target ${JSON.stringify(body.backup)}: must be an absolute path`);
          if (body.sub && !safeName(body.sub)) return fail(`bad Look ${JSON.stringify(body.sub)}`);
          Object.assign(sessions[current], body.template !== undefined && { template: body.template }, body.sub !== undefined && { sub: body.sub }, body.backup !== undefined && { backup: body.backup });
          return ok({ session: sessInfo() });
        }
        case "/api/exif": return findFile(query.get("path")) ? ok({ exif: { shutter: "1/125", aperture: "F5.6", iso: 400, focal_mm: 35, focus_mode: "AF-S", af_point: "auto", af_defocus: 199, camera_temp_c: 24 } }) : fail("no file", 404);
        case "/api/rate": return body.local ? ok() : fail("rate: local is required");
        case "/api/tether": tether = { on: !!body.on, auto_download: !!body.auto_download }; return ok();
        case "/api/jobs":
          if (method !== "POST" && !body?.type) return ok({ jobs: jobs.map((j) => ({ ...j })) });
          if (jobs.some((j) => j.state === "running")) return fail("a job is already running", 409);
          if (!["stack", "pull", "interval"].includes(body.type)) return fail(`job type ${body.type}`);
          return ok({ id: startJob(body).id });
        case "/api/ls": {
          const e = ls(query.get("path"));
          return e ? ok({ entries: e }) : fail(`no such folder ${query.get("path")}`, 404);
        }
        case "/api/sync": await sleep(600); return ok({ files: ["C:\\KPHB\\AGENT.KPH", "C:\\KPHB\\APPS\\LVHIST.KPH"] });
        case "/api/cmd": {
          const out = [];
          for (const line of body.lines || []) {
            const [cmd, ...rest] = line.trim().split(/\s+/), arg = rest.join(" ");
            if (cmd === "shell" && DENY.test(arg)) return fail(`shell refused: "${arg}" is on the denylist`, 403);
            out.push(cmd === "mod" ? demoMod(...rest) : cmd === "shell" ? `[demo shell] ${arg}: ok` : cmd === "spawn" || cmd === "run" ? "rc 0" : `ok ${line}`);
          }
          return ok({ out: out.join("\n") });
        }
      }
      if (route.startsWith("/api/camera")) return cam.api(route, body, method);
      const jm = route.match(/^\/api\/jobs\/(\d+)$/);
      if (jm && method === "DELETE") {
        const j = jobs.find((x) => x.id === Number(jm[1]));
        if (!j) return fail("no such job", 404);
        if (j.state === "running") { clearInterval(timers.get(j.id)); Object.assign(j, { state: "cancelled", msg: "cancelled, keys released" }); onEvent({ ...j, type: "job", job_type: j.type }); }
        return ok();
      }
      return fail(`${route} is not in the demo`, 404);
    },
  };
}
