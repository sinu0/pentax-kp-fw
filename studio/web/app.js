/* KP Studio — Interactive Workbench & WebGL2 Live Monitor
 * Works standalone in mockup mode using real captured Pentax KP frames (/samples/*),
 * and is structured so Stage 2's Rust WebSocket backend plugs straight into the frame/command hooks.
 */
(() => {
  const $ = (s, root = document) => root.querySelector(s);
  const $$ = (s, root = document) => [...root.querySelectorAll(s)];

  // --- Real captured Pentax KP frames (from ext/kp_live_*.png) ---
  const SCENES = {
    focused: { url: "/samples/kp_live_focused.png", label: "LV · Ostry (F2.8)",    gui: "LiveView (3)",       fpos: 0,    av: "F2.8", tv: "1/13", iso: 400 },
    fnear:   { url: "/samples/kp_live_fnear.png",   label: "LV · Bliżej (-400)",   gui: "LiveView (3)",       fpos: -400, av: "F2.8", tv: "1/13", iso: 400 },
    ffar:    { url: "/samples/kp_live_ffar.png",    label: "LV · Dalej (+200)",    gui: "LiveView (3)",       fpos: 200,  av: "F2.8", tv: "1/13", iso: 400 },
    dial:    { url: "/samples/kp_live_dial.png",    label: "LV · Przysłona F3.5",  gui: "LiveView (3)",       fpos: 0,    av: "F3.5", tv: "1/8",  iso: 400 },
    lv:      { url: "/samples/kp_live_lv.png",      label: "Composition Adjust",   gui: "CompAdjust (12)",    fpos: 0,    av: "F2.8", tv: "1/13", iso: 400 },
    status:  { url: "/samples/kp_live_status.png",  label: "StatusScreen",         gui: "StatusScreen (1)",   fpos: 0,    av: "F2.8", tv: "1/13", iso: 400 },
  };

  const SHUTTER_STEPS = ["1/4000","1/2000","1/1000","1/500","1/250","1/125","1/60","1/30","1/13","1/8","1/4","0.5\"","1\"","2\"","4\""];
  const APERTURE_STEPS = ["F1.8","F2.0","F2.4","F2.8","F3.2","F3.5","F4.0","F4.5","F5.6","F8.0","F11","F16","F22"];
  const ISO_STEPS = [100, 200, 400, 800, 1600, 3200, 6400, 12800, 25600];
  const EV_STEPS = ["-3.0","-2.0","-1.7","-1.3","-1.0","-0.7","-0.3","0.0","+0.3","+0.7","+1.0","+1.3","+1.7","+2.0","+3.0"];

  const PEAK_COLORS = {
    green: [0.13, 0.90, 0.37],
    red:   [0.98, 0.25, 0.25],
    cyan:  [0.05, 0.85, 0.95],
    amber: [0.98, 0.68, 0.10],
  };

  // --- Shared Application State ---
  const state = {
    connected: true,
    v4l2: false,
    scene: "focused",
    layer: "composite", // composite | clean | osd
    peaking: true,
    peakColor: "green",
    peakThresh: 0.18,
    zebra: false,
    zebraThresh: 0.92,
    falseColor: false,
    grid: true,
    gridMode: "thirds",
    loupe: false,
    zoom: 1,
    panX: 0.5,
    panY: 0.5,
    onion: false,
    onionAlpha: 0.4,
    split: false,
    splitPos: 0.5,
    flip: false,
    scopeMode: "rgb",
    // Camera params
    tvIdx: 8,
    avIdx: 3,
    isoIdx: 2,
    evIdx: 7,
    timer2s: false,
    focusPos: 0,
    focusA: -250,
    focusB: 150,
    sharpHistory: [],
    sharpScore: 0,
    // Gallery
    shots: [
      { id: 412, name: "IMGP0412.DNG", scene: "focused", av: "F2.8", tv: "1/13", iso: 400, ev: "0.0", fpos: 0,    pick: true,  stack: false, size: "28.4 MB", time: "14:12:04" },
      { id: 413, name: "IMGP0413.DNG", scene: "dial",    av: "F3.5", tv: "1/8",  iso: 400, ev: "0.0", fpos: 0,    pick: true,  stack: false, size: "27.9 MB", time: "14:12:38" },
      { id: 414, name: "IMGP0414.DNG", scene: "fnear",   av: "F2.8", tv: "1/13", iso: 400, ev: "0.0", fpos: -400, pick: false, stack: true,  size: "28.1 MB", time: "14:13:02" },
      { id: 415, name: "IMGP0415.DNG", scene: "focused", av: "F2.8", tv: "1/13", iso: 400, ev: "0.0", fpos: 0,    pick: true,  stack: true,  size: "28.6 MB", time: "14:13:09" },
      { id: 416, name: "IMGP0416.DNG", scene: "ffar",    av: "F2.8", tv: "1/13", iso: 400, ev: "0.0", fpos: 200,  pick: false, stack: true,  size: "28.0 MB", time: "14:13:16" },
      { id: 417, name: "IMGP0417.DNG", scene: "lv",      av: "F2.8", tv: "1/13", iso: 400, ev: "0.0", fpos: 0,    pick: false, stack: false, size: "27.4 MB", time: "14:13:41" },
    ],
    selectedShotId: 412,
    refShotId: 412,
    galFilter: "all",
    logPaused: false,
  };

  // --- Image Cache (with graceful procedural fallback if opened without server) ---
  const imgCache = {};
  const offCanvas = document.createElement("canvas");
  offCanvas.width = 720; offCanvas.height = 480;
  const offCtx = offCanvas.getContext("2d", { willReadFrequently: true });

  function makeFallbackCanvas(title) {
    const c = document.createElement("canvas");
    c.width = 720; c.height = 480;
    const g = c.getContext("2d");
    const grad = g.createLinearGradient(0, 0, 720, 480);
    grad.addColorStop(0, "#152536"); grad.addColorStop(0.55, "#0d3a46"); grad.addColorStop(1, "#1e1b29");
    g.fillStyle = grad; g.fillRect(0, 0, 720, 480);
    g.strokeStyle = "#38bdf8"; g.lineWidth = 3;
    g.strokeRect(210, 120, 300, 220);
    g.fillStyle = "#e2e8f0"; g.font = "600 22px monospace"; g.textAlign = "center";
    g.fillText("PENTAX KP LIVE VIEW (DEMO)", 360, 225);
    g.font = "15px monospace"; g.fillStyle = "#94a3b8";
    g.fillText(title, 360, 255);
    return c;
  }

  function loadAllScenes() {
    for (const [key, info] of Object.entries(SCENES)) {
      const im = new Image();
      im.crossOrigin = "anonymous";
      im.onload = () => {
        imgCache[key] = im;
        if (key === state.scene) {
          uploadMainTex();
          analyzeCurrentFrame();
        }
        if (getRefShot().scene === key) uploadRefTex();
      };
      im.onerror = () => {
        imgCache[key] = makeFallbackCanvas(info.label);
        if (key === state.scene) { uploadMainTex(); analyzeCurrentFrame(); }
      };
      im.src = info.url;
    }
  }

  function getSceneSource(key) {
    return imgCache[key] || makeFallbackCanvas(SCENES[key]?.label || key);
  }
  function getRefShot() {
    return state.shots.find(s => s.id === state.refShotId) || state.shots[0];
  }

  // --- Toast Helper ---
  let toastTimer = null;
  function toast(msg) {
    const el = $("#toast");
    el.textContent = msg;
    el.hidden = false;
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { el.hidden = true; }, 2400);
  }

  // =========================================================================
  // WebGL2 Live View Engine (Peaking, Zebras, False Color, Onion, Split, Zoom)
  // =========================================================================
  const lvCanvas = $("#lv-canvas");
  const ovCanvas = $("#overlay-canvas");
  const ovCtx = ovCanvas.getContext("2d");
  const bodyLcd = $("#body-lcd-canvas");
  const bodyLcdCtx = bodyLcd.getContext("2d");

  const gl = lvCanvas.getContext("webgl2", { antialias: false, preserveDrawingBuffer: false });
  let glProg = null, glTexMain = null, glTexRef = null, glLoc = {};

  function initWebGL() {
    if (!gl) return;
    const vsSrc = `#version 300 es
      const vec2 pos[4] = vec2[](vec2(-1,-1), vec2(1,-1), vec2(-1,1), vec2(1,1));
      out vec2 v_uv;
      void main() {
        vec2 p = pos[gl_VertexID];
        v_uv = vec2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
        gl_Position = vec4(p, 0.0, 1.0);
      }`;

    const fsSrc = `#version 300 es
      precision highp float;
      in vec2 v_uv;
      out vec4 fragColor;

      uniform sampler2D u_main;
      uniform sampler2D u_ref;
      uniform vec2 u_texSize;
      uniform float u_time;
      uniform float u_zoom;
      uniform vec2 u_pan;
      uniform int u_flip;
      uniform int u_layer;       // 0=composite, 1=clean (subtle crop/clean), 2=osd
      uniform int u_peaking;
      uniform vec3 u_peakColor;
      uniform float u_peakThresh;
      uniform int u_zebra;
      uniform float u_zebraThresh;
      uniform int u_falseColor;
      uniform int u_onion;
      uniform float u_onionAlpha;
      uniform int u_split;
      uniform float u_splitPos;
      uniform int u_offline;

      float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

      vec3 falseColorMap(float y) {
        if (y < 0.05) return vec3(0.30, 0.11, 0.58);
        if (y < 0.15) return vec3(0.14, 0.39, 0.92);
        if (y < 0.28) return vec3(0.02, 0.71, 0.83);
        if (y < 0.44) return vec3(y * 0.85);
        if (y < 0.56) return vec3(0.13, 0.77, 0.37);
        if (y < 0.72) return vec3(y * 0.95);
        if (y < 0.84) return vec3(0.92, 0.70, 0.03);
        if (y < 0.94) return vec3(0.98, 0.45, 0.09);
        return vec3(0.94, 0.22, 0.22);
      }

      void main() {
        if (u_offline == 1) {
          float s = 0.06 + 0.02 * sin(v_uv.y * 120.0 + u_time * 4.0);
          fragColor = vec4(s, s * 1.05, s * 1.2, 1.0);
          return;
        }

        vec2 uv = v_uv;
        if (u_flip == 1) uv.x = 1.0 - uv.x;

        // Zoom + Pan
        vec2 span = vec2(1.0 / u_zoom);
        vec2 minUv = clamp(u_pan - span * 0.5, vec2(0.0), vec2(1.0) - span);
        uv = minUv + uv * span;

        // Clean LV simulation: zoom in slightly past top/bottom OSD bar in demo
        vec2 sampleUv = uv;
        if (u_layer == 1) {
          sampleUv = vec2(mix(0.03, 0.97, uv.x), mix(0.08, 0.86, uv.y));
        }

        vec3 col = texture(u_main, sampleUv).rgb;
        vec3 refCol = texture(u_ref, sampleUv).rgb;

        if (u_layer == 2) {
          // Simulate OSD-only isolation (high-contrast UI accents over black)
          float y = luma(col);
          float hi = smoothstep(0.68, 0.88, y);
          col = mix(vec3(0.02, 0.03, 0.04), col, hi);
        }

        // Split A|B compare
        bool isRefSide = (u_split == 1 && v_uv.x > u_splitPos);
        if (isRefSide) {
          col = refCol;
        } else if (u_onion == 1) {
          col = mix(col, refCol, u_onionAlpha);
        }

        // False Color exposure map
        if (u_falseColor == 1 && !isRefSide) {
          col = falseColorMap(luma(col));
        }

        // Sobel Focus Peaking on GPU
        if (u_peaking == 1 && !isRefSide && u_falseColor == 0) {
          vec2 px = 1.0 / u_texSize;
          float tl = luma(texture(u_main, sampleUv + vec2(-px.x, -px.y)).rgb);
          float t  = luma(texture(u_main, sampleUv + vec2( 0.0,  -px.y)).rgb);
          float tr = luma(texture(u_main, sampleUv + vec2( px.x, -px.y)).rgb);
          float l  = luma(texture(u_main, sampleUv + vec2(-px.x,  0.0 )).rgb);
          float r  = luma(texture(u_main, sampleUv + vec2( px.x,  0.0 )).rgb);
          float bl = luma(texture(u_main, sampleUv + vec2(-px.x,  px.y)).rgb);
          float b  = luma(texture(u_main, sampleUv + vec2( 0.0,   px.y)).rgb);
          float br = luma(texture(u_main, sampleUv + vec2( px.x,  px.y)).rgb);
          float gx = -tl - 2.0*l - bl + tr + 2.0*r + br;
          float gy = -tl - 2.0*t - tr + bl + 2.0*b + br;
          float mag = sqrt(gx*gx + gy*gy) * 0.35;
          float edge = smoothstep(u_peakThresh, u_peakThresh + 0.10, mag);
          col = mix(col, u_peakColor, edge * 0.92);
        }

        // Animated highlight zebras
        if (u_zebra == 1 && !isRefSide && u_falseColor == 0) {
          float y = luma(texture(u_main, sampleUv).rgb);
          if (y >= u_zebraThresh) {
            float stripe = step(0.5, fract((gl_FragCoord.x + gl_FragCoord.y) * 0.09 - u_time * 1.4));
            col = mix(col, vec3(stripe), 0.72);
          }
        }

        fragColor = vec4(col, 1.0);
      }`;

    const compile = (type, src) => {
      const sh = gl.createShader(type);
      gl.shaderSource(sh, src);
      gl.compileShader(sh);
      if (!gl.getShaderParameter(sh, gl.COMPILE_STATUS)) {
        console.error(gl.getShaderInfoLog(sh));
      }
      return sh;
    };
    glProg = gl.createProgram();
    gl.attachShader(glProg, compile(gl.VERTEX_SHADER, vsSrc));
    gl.attachShader(glProg, compile(gl.FRAGMENT_SHADER, fsSrc));
    gl.linkProgram(glProg);
    gl.useProgram(glProg);

    const makeTex = (unit) => {
      const t = gl.createTexture();
      gl.activeTexture(gl.TEXTURE0 + unit);
      gl.bindTexture(gl.TEXTURE_2D, t);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
      return t;
    };
    glTexMain = makeTex(0);
    glTexRef = makeTex(1);

    for (const u of [
      "u_main","u_ref","u_texSize","u_time","u_zoom","u_pan","u_flip","u_layer",
      "u_peaking","u_peakColor","u_peakThresh","u_zebra","u_zebraThresh",
      "u_falseColor","u_onion","u_onionAlpha","u_split","u_splitPos","u_offline"
    ]) {
      glLoc[u] = gl.getUniformLocation(glProg, u);
    }
    gl.uniform1i(glLoc.u_main, 0);
    gl.uniform1i(glLoc.u_ref, 1);
  }

  function uploadMainTex() {
    const src = getSceneSource(state.scene);
    if (gl && glTexMain) {
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, glTexMain);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, src);
    }
    bodyLcdCtx.drawImage(src, 0, 0, 720, 480);
  }

  function uploadRefTex() {
    const ref = getSceneSource(getRefShot().scene);
    if (gl && glTexRef) {
      gl.activeTexture(gl.TEXTURE1);
      gl.bindTexture(gl.TEXTURE_2D, glTexRef);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, ref);
    }
  }

  // --- 2D Overlay Guides (Rule of Thirds, Golden, Aspect Masks, AF Box) ---
  function drawGuides() {
    const w = ovCanvas.width, h = ovCanvas.height;
    ovCtx.clearRect(0, 0, w, h);
    if (!state.connected) {
      ovCtx.fillStyle = "rgba(255,255,255,0.65)";
      ovCtx.font = "600 18px monospace";
      ovCtx.textAlign = "center";
      ovCtx.fillText("OCZEKIWANIE NA PENTAX KP (USB PTP 25fb:017f)...", w / 2, h / 2);
      return;
    }
    if (!state.grid || state.gridMode === "off") return;

    ovCtx.save();
    ovCtx.strokeStyle = "rgba(255,255,255,0.34)";
    ovCtx.lineWidth = 1;

    if (state.gridMode === "thirds") {
      for (const f of [1/3, 2/3]) {
        ovCtx.beginPath(); ovCtx.moveTo(w * f, 0); ovCtx.lineTo(w * f, h); ovCtx.stroke();
        ovCtx.beginPath(); ovCtx.moveTo(0, h * f); ovCtx.lineTo(w, h * f); ovCtx.stroke();
      }
    } else if (state.gridMode === "golden") {
      for (const f of [0.382, 0.618]) {
        ovCtx.beginPath(); ovCtx.moveTo(w * f, 0); ovCtx.lineTo(w * f, h); ovCtx.stroke();
        ovCtx.beginPath(); ovCtx.moveTo(0, h * f); ovCtx.lineTo(w, h * f); ovCtx.stroke();
      }
    } else if (state.gridMode === "cross") {
      ovCtx.beginPath();
      ovCtx.moveTo(w/2 - 26, h/2); ovCtx.lineTo(w/2 + 26, h/2);
      ovCtx.moveTo(w/2, h/2 - 26); ovCtx.lineTo(w/2, h/2 + 26);
      ovCtx.stroke();
      ovCtx.strokeRect(w/2 - 55, h/2 - 38, 110, 76);
    } else {
      const ratios = { "16:9": 16/9, "2.39": 2.39, "1:1": 1.0, "4:5": 0.8 };
      const target = ratios[state.gridMode];
      if (target) {
        const cur = w / h;
        ovCtx.fillStyle = "rgba(0,0,0,0.58)";
        if (target > cur) {
          const nh = w / target, bar = (h - nh) / 2;
          ovCtx.fillRect(0, 0, w, bar); ovCtx.fillRect(0, h - bar, w, bar);
          ovCtx.strokeStyle = "rgba(245,158,11,0.65)";
          ovCtx.strokeRect(0.5, bar, w - 1, nh);
        } else {
          const nw = h * target, bar = (w - nw) / 2;
          ovCtx.fillRect(0, 0, bar, h); ovCtx.fillRect(w - bar, 0, bar, h);
          ovCtx.strokeStyle = "rgba(245,158,11,0.65)";
          ovCtx.strokeRect(bar, 0.5, nw, h - 1);
        }
      }
    }
    ovCtx.restore();
  }

  // --- Live RGB Histogram + Sharpness Meter ---
  const scopeCanvas = $("#scope-canvas");
  const scopeCtx = scopeCanvas.getContext("2d");
  let lastHist = { r: new Uint32Array(64), g: new Uint32Array(64), b: new Uint32Array(64), y: new Uint32Array(64) };

  function analyzeCurrentFrame() {
    const src = getSceneSource(state.scene);
    offCtx.drawImage(src, 0, 0, 720, 480);
    const data = offCtx.getImageData(0, 0, 720, 480).data;

    const rB = new Uint32Array(64), gB = new Uint32Array(64), bB = new Uint32Array(64), yB = new Uint32Array(64);
    let lo = 0, hi = 0, sumY = 0, total = 0;

    // Sample every 2nd pixel for instant performance
    for (let y = 24; y < 440; y += 2) {
      for (let x = 16; x < 704; x += 2) {
        const i = (y * 720 + x) * 4;
        const r = data[i], g = data[i+1], b = data[i+2];
        const lum = (r * 77 + g * 150 + b * 29) >> 8;
        rB[r >> 2]++; gB[g >> 2]++; bB[b >> 2]++; yB[lum >> 2]++;
        if (lum < 8) lo++;
        if (lum > 246) hi++;
        sumY += lum;
        total++;
      }
    }

    // Center-region Laplacian/gradient sharpness metric (real focus-assist score!)
    let gradSum = 0, gradN = 0;
    for (let y = 110; y < 370; y += 2) {
      for (let x = 180; x < 540; x += 2) {
        const i = (y * 720 + x) * 4;
        const c = data[i+1];
        const dx = Math.abs(c - data[i + 5]);
        const dy = Math.abs(c - data[i + 720 * 4 + 1]);
        gradSum += dx + dy;
        gradN++;
      }
    }
    const sharp = +(gradSum / gradN * 4.2).toFixed(1);
    state.sharpScore = sharp;
    state.sharpHistory.push(sharp);
    if (state.sharpHistory.length > 48) state.sharpHistory.shift();

    lastHist = { r: rB, g: gB, b: bB, y: yB };
    $("#clip-lo").textContent = (lo / total * 100).toFixed(1) + "%";
    $("#luma-avg").textContent = Math.round(sumY / total / 255 * 100) + "%";
    $("#clip-hi").textContent = (hi / total * 100).toFixed(1) + "%";
    $("#sharp-val").textContent = sharp.toFixed(1);
    drawScope();
  }

  function drawScope() {
    const w = scopeCanvas.width, h = scopeCanvas.height;
    scopeCtx.clearRect(0, 0, w, h);

    // Subtle grid
    scopeCtx.strokeStyle = "rgba(255,255,255,0.06)";
    scopeCtx.lineWidth = 1;
    for (let i = 1; i < 4; i++) {
      scopeCtx.beginPath(); scopeCtx.moveTo(w * i / 4, 0); scopeCtx.lineTo(w * i / 4, h); scopeCtx.stroke();
    }

    if (state.scopeMode === "sharp") {
      const pts = state.sharpHistory;
      if (!pts.length) return;
      const maxS = Math.max(40, ...pts) * 1.15;
      scopeCtx.strokeStyle = "#22c55e";
      scopeCtx.lineWidth = 2;
      scopeCtx.beginPath();
      pts.forEach((v, idx) => {
        const x = (idx / Math.max(1, pts.length - 1)) * (w - 8) + 4;
        const y = h - 6 - (v / maxS) * (h - 14);
        idx === 0 ? scopeCtx.moveTo(x, y) : scopeCtx.lineTo(x, y);
      });
      scopeCtx.stroke();
      scopeCtx.fillStyle = "rgba(34,197,94,0.85)";
      scopeCtx.font = "600 10px monospace";
      scopeCtx.fillText(`Ostrość centrum: ${state.sharpScore.toFixed(1)}`, 8, 14);
      return;
    }

    const drawChan = (bins, color, fill) => {
      let peak = 1;
      for (let i = 1; i < 63; i++) if (bins[i] > peak) peak = bins[i];
      scopeCtx.beginPath();
      scopeCtx.moveTo(0, h);
      for (let i = 0; i < 64; i++) {
        const x = (i / 63) * w;
        const y = h - Math.min(1, bins[i] / peak) * (h - 6);
        scopeCtx.lineTo(x, y);
      }
      scopeCtx.lineTo(w, h);
      scopeCtx.closePath();
      scopeCtx.fillStyle = fill;
      scopeCtx.fill();
      scopeCtx.strokeStyle = color;
      scopeCtx.lineWidth = 1.2;
      scopeCtx.stroke();
    };

    if (state.scopeMode === "luma") {
      drawChan(lastHist.y, "rgba(226,232,240,0.9)", "rgba(226,232,240,0.22)");
    } else {
      scopeCtx.globalCompositeOperation = "screen";
      drawChan(lastHist.r, "rgba(239,68,68,0.85)", "rgba(239,68,68,0.28)");
      drawChan(lastHist.g, "rgba(34,197,94,0.85)", "rgba(34,197,94,0.28)");
      drawChan(lastHist.b, "rgba(59,130,246,0.85)", "rgba(59,130,246,0.28)");
      scopeCtx.globalCompositeOperation = "source-over";
    }
  }

  // --- Animation Loop (60 FPS GPU shader render) ---
  function renderFrame(ts) {
    if (gl && glProg) {
      gl.viewport(0, 0, lvCanvas.width, lvCanvas.height);
      gl.useProgram(glProg);
      gl.uniform2f(glLoc.u_texSize, 720, 480);
      gl.uniform1f(glLoc.u_time, ts * 0.001);
      gl.uniform1f(glLoc.u_zoom, state.zoom);
      gl.uniform2f(glLoc.u_pan, state.panX, state.panY);
      gl.uniform1i(glLoc.u_flip, state.flip ? 1 : 0);
      gl.uniform1i(glLoc.u_layer, state.layer === "clean" ? 1 : state.layer === "osd" ? 2 : 0);
      gl.uniform1i(glLoc.u_peaking, state.peaking ? 1 : 0);
      const pc = PEAK_COLORS[state.peakColor];
      gl.uniform3f(glLoc.u_peakColor, pc[0], pc[1], pc[2]);
      gl.uniform1f(glLoc.u_peakThresh, state.peakThresh);
      gl.uniform1i(glLoc.u_zebra, state.zebra ? 1 : 0);
      gl.uniform1f(glLoc.u_zebraThresh, state.zebraThresh);
      gl.uniform1i(glLoc.u_falseColor, state.falseColor ? 1 : 0);
      gl.uniform1i(glLoc.u_onion, state.onion ? 1 : 0);
      gl.uniform1f(glLoc.u_onionAlpha, state.onionAlpha);
      gl.uniform1i(glLoc.u_split, state.split ? 1 : 0);
      gl.uniform1f(glLoc.u_splitPos, state.splitPos);
      gl.uniform1i(glLoc.u_offline, state.connected ? 0 : 1);
      gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    }
    requestAnimationFrame(renderFrame);
  }

  // --- Scene Switching & Focus Simulation ---
  function setScene(key, silent = false) {
    if (!SCENES[key]) return;
    state.scene = key;
    $("#demo-scene").value = key;
    $("#top-gui-mode").textContent = SCENES[key].gui;
    uploadMainTex();
    analyzeCurrentFrame();
    drawGuides();
    if (!silent) appendFwLog(`[KPHB_FRAME] scene=${key} gui=${SCENES[key].gui} sharp=${state.sharpScore}`);
  }

  function updateFocusUI() {
    $("#focus-pos-label").textContent = `Pos: ${state.focusPos > 0 ? "+" : ""}${state.focusPos}`;
    const pct = (v) => Math.max(4, Math.min(96, 50 + (v / 600) * 46));
    $("#focus-cursor").style.left = pct(state.focusPos) + "%";
    $("#mk-a").style.left = pct(state.focusA) + "%";
    $("#mk-b").style.left = pct(state.focusB) + "%";
    $("#fp-a").value = state.focusA;
    $("#fp-b").value = state.focusB;

    // Pick closest real KP focus sample so user sees live sharpness + peaking respond!
    if (state.focusPos <= -160) setScene("fnear", true);
    else if (state.focusPos >= 110) setScene("ffar", true);
    else setScene("focused", true);
  }

  function stepFocus(delta) {
    state.focusPos = Math.max(-550, Math.min(550, state.focusPos + delta));
    updateFocusUI();
    appendFwLog(`[KPHB_CMD] shell camctl_drivefocus ${delta} -> result: 1 drivefocus complete.`);
  }

  function triggerAF() {
    const t = $("#af-toast");
    t.textContent = "AF LOCK · OK";
    t.hidden = false;
    state.focusPos = 0;
    updateFocusUI();
    appendFwLog(`[KPHB_CMD] hold sws 350 -> AF locked (sharp=${state.sharpScore})`);
    setTimeout(() => { t.hidden = true; }, 900);
  }

  function triggerShoot(tag = null) {
    const doCapture = () => {
      const fl = $("#shutter-flash");
      fl.classList.add("go");
      requestAnimationFrame(() => requestAnimationFrame(() => fl.classList.remove("go")));

      const nextId = (state.shots[0]?.id || 417) + 1;
      const now = new Date();
      const ts = now.toTimeString().slice(0, 8);
      const shot = {
        id: nextId,
        name: `IMGP0${nextId}.DNG`,
        scene: state.scene,
        av: APERTURE_STEPS[state.avIdx],
        tv: SHUTTER_STEPS[state.tvIdx],
        iso: ISO_STEPS[state.isoIdx],
        ev: EV_STEPS[state.evIdx],
        fpos: state.focusPos,
        pick: false,
        stack: tag === "stack",
        size: (27.5 + Math.random() * 1.4).toFixed(1) + " MB",
        time: ts,
      };
      state.shots.unshift(shot);
      state.selectedShotId = shot.id;
      renderFilmstrip();
      renderGallery();
      const autoDl = $("#opt-tether").checked ? ` -> pobrano (${$("#opt-fmt").value})` : "";
      toast(`Zapisano ${shot.name}${autoDl}`);
      appendFwLog(`[TETHER] Capture OK: C:\\DCIM\\100PENTX\\${shot.name} (${shot.av} ${shot.tv} ISO ${shot.iso})`);
    };

    if (state.timer2s && !tag) {
      toast("Samowyzwalacz: 2 s...");
      setTimeout(doCapture, 900);
    } else {
      doCapture();
    }
  }

  // --- Filmstrip & Gallery Rendering ---
  function renderFilmstrip() {
    const el = $("#filmstrip-list");
    $("#gallery-count").textContent = String(state.shots.length);
    el.innerHTML = state.shots.map(s => `
      <div class="thumb-item ${s.id === state.selectedShotId ? "active" : ""}" data-id="${s.id}">
        <img src="${SCENES[s.scene].url}" alt="${s.name}">
        ${s.pick ? '<span class="thumb-star">★</span>' : ""}
        <div class="thumb-meta"><span>${s.name.replace(".DNG","")}</span><span>${s.av}</span></div>
      </div>`).join("");
    $$(".thumb-item", el).forEach(node => {
      node.onclick = () => {
        state.selectedShotId = Number(node.dataset.id);
        renderFilmstrip();
        renderGallery();
      };
    });
  }

  function renderGallery() {
    const list = state.shots.filter(s =>
      state.galFilter === "all" ? true : state.galFilter === "pick" ? s.pick : s.stack
    );
    const cur = list.find(s => s.id === state.selectedShotId) || list[0] || state.shots[0];
    if (cur) {
      state.selectedShotId = cur.id;
      $("#gal-main-img").src = SCENES[cur.scene].url;
      $("#gal-main-badge").textContent = `${cur.name} · ${cur.av} · ${cur.tv} · ISO ${cur.iso} · ${cur.size}`;
      $("#gal-meta-list").innerHTML = [
        ["Plik", cur.name], ["Rozmiar", cur.size],
        ["Przysłona", cur.av], ["Czas", cur.tv],
        ["ISO", cur.iso], ["EV", cur.ev],
        ["Pozycja ostrości", `${cur.fpos}`], ["Godzina", cur.time],
      ].map(([k, v]) => `<div class="meta-cell"><span>${k}</span><strong>${v}</strong></div>`).join("");
    }
    const grid = $("#gallery-grid");
    grid.innerHTML = list.map(s => `
      <div class="gal-card ${s.id === state.selectedShotId ? "active" : ""}" data-id="${s.id}">
        <img src="${SCENES[s.scene].url}" alt="${s.name}">
        <div class="gal-card-foot">
          <span>${s.name}</span>
          <span class="${s.pick ? "accent-amber" : "dim"}">${s.pick ? "★ " : ""}${s.av}</span>
        </div>
      </div>`).join("");
    $$(".gal-card", grid).forEach(c => {
      c.onclick = () => { state.selectedShotId = Number(c.dataset.id); renderGallery(); renderFilmstrip(); };
    });
  }

  // --- Interactive KP Rear Body (same coordinates as emu/soc/viewer.py) ---
  const HOTSPOTS = [
    [4.0, 19.5, 14.5, 10.5, "rect", "dial", "Mode Dial"],
    [55.2, 19.0, 14.0, 8.5, "rect", "sfd", "SFD"],
    [59.5, 26.2, 8.8, 5.2, "rect", "key", "Live View"],
    [71.5, 25.0, 6.4, 5.2, "round", "key", "Release"],
    [78.0, 24.0, 12.2, 6.4, "rect", "rotary", "3rd Dial"],
    [9.8, 31.2, 5.6, 7.4, "round", "key", "Fx2 / Erase"],
    [60.4, 33.8, 12.8, 6.4, "rect", "rotary", "Rear E-Dial"],
    [75.3, 31.2, 5.8, 7.4, "round", "key", "AF / AE-L"],
    [71.1, 43.2, 5.4, 7.0, "round", "key", "Green"],
    [72.7, 52.8, 5.6, 7.0, "round", "key", "Playback"],
    [75.6, 63.3, 6.4, 5.8, "round", "key", "Up / ISO"],
    [71.2, 68.7, 5.0, 7.8, "round", "key", "Left"],
    [76.1, 69.2, 5.4, 6.8, "round", "key", "OK"],
    [81.3, 68.7, 5.0, 7.8, "round", "key", "Right"],
    [75.6, 76.1, 6.4, 5.8, "round", "key", "Down / WB"],
    [71.8, 82.6, 5.6, 7.2, "round", "key", "INFO"],
    [79.9, 82.6, 5.6, 7.2, "round", "key", "MENU"],
  ];

  function initBodyHotspots() {
    const cam = $("#kp-camera");
    for (const [l, t, w, h, shape, kind, label] of HOTSPOTS) {
      const b = document.createElement("button");
      b.type = "button";
      b.className = "hs " + shape;
      b.style.cssText = `left:${l}%;top:${t}%;width:${w}%;height:${h}%`;
      b.title = label;
      b.innerHTML = `<span class="badge">${label}</span>`;
      b.onclick = () => {
        b.classList.add("on");
        setTimeout(() => b.classList.remove("on"), 180);
        $("#body-log").textContent = `[KPHB_CMD] ${kind}: ${label} -> wysłano przez PTP 0x9F03`;
        if (label === "Release") triggerShoot();
        else if (label === "AF / AE-L") triggerAF();
        else if (label === "INFO") setScene(state.scene === "status" ? "focused" : "status");
        else if (label === "Live View") setScene(state.scene === "status" ? "focused" : "lv");
        else if (label === "Rear E-Dial") adjustDial("av", 1);
      };
      b.onwheel = (e) => {
        if (kind === "rotary" || kind === "dial" || kind === "sfd") {
          e.preventDefault();
          const dir = e.deltaY > 0 ? 1 : -1;
          adjustDial("av", dir);
          $("#body-log").textContent = `[KPHB_CMD] dial ${label} ${dir > 0 ? "+1" : "-1"}`;
        }
      };
      cam.appendChild(b);
    }
    $("#body-show-hs").onchange = (e) => cam.classList.toggle("show-hs", e.target.checked);
  }

  // --- Exposure Dials ---
  function syncExposureUI() {
    $("#val-shutter").textContent = SHUTTER_STEPS[state.tvIdx];
    $("#val-aperture").textContent = APERTURE_STEPS[state.avIdx];
    $("#val-iso").textContent = String(ISO_STEPS[state.isoIdx]);
    $("#val-ev").textContent = EV_STEPS[state.evIdx];
  }

  function adjustDial(kind, dir) {
    if (kind === "tv") state.tvIdx = Math.max(0, Math.min(SHUTTER_STEPS.length - 1, state.tvIdx + dir));
    if (kind === "av") {
      state.avIdx = Math.max(0, Math.min(APERTURE_STEPS.length - 1, state.avIdx + dir));
      if (APERTURE_STEPS[state.avIdx] === "F3.5") setScene("dial", true);
      else if (APERTURE_STEPS[state.avIdx] === "F2.8") setScene("focused", true);
    }
    if (kind === "iso") state.isoIdx = Math.max(0, Math.min(ISO_STEPS.length - 1, state.isoIdx + dir));
    if (kind === "ev") state.evIdx = Math.max(0, Math.min(EV_STEPS.length - 1, state.evIdx + dir));
    syncExposureUI();
    appendFwLog(`[KPHB_CMD] dial ${kind} ${dir > 0 ? "+1" : "-1"} -> ${APERTURE_STEPS[state.avIdx]} ${SHUTTER_STEPS[state.tvIdx]} ISO ${ISO_STEPS[state.isoIdx]}`);
  }

  // --- Dev Workbench (Live Log, Shell w/ Safety Guard, File Browser) ---
  const BLOCKED_PRE = ["MED_NF","MED_MW","MED_MRW","MED_MINIT","MED_DEL","MED_FW","MED_FP","MED_RM","MED_COPY","MED_UTEST","MED_DMTEST","SYS_WRITE","SYS_VENDOR","SYS_CC","SYS_CRASH"];
  const BLOCKED_SUB = ["FORMAT","FWUP","NAND","EEPROM","FLASH"];

  function appendFwLog(line) {
    if (state.logPaused) return;
    const box = $("#dev-fwlog");
    const ts = Math.floor(performance.now());
    box.textContent += `[${ts}] ${line}\n`;
    box.scrollTop = box.scrollHeight;
  }

  const MOCK_FS = {
    "C:\\KPHB": [
      ["DIR", "—", "APPS\\"],
      ["FILE", "61.4 KB", "LOADER.BIN"],
      ["FILE", "16.6 KB", "AGENT.KPHB"],
      ["FILE", "21.2 KB", "MENU.KPHB"],
      ["FILE", "14.8 KB", "PATCHER.KPHB"],
      ["FILE", "225 B", "MODS.INI"],
      ["FILE", "1.4 KB", "PATCHER.LOG"],
      ["FILE", "412 B", "SOUND.LOG"],
    ],
    "C:\\DCIM": [
      ["DIR", "—", "100PENTX\\"],
      ["FILE", "28.4 MB", "100PENTX\\IMGP0412.DNG"],
      ["FILE", "27.9 MB", "100PENTX\\IMGP0413.DNG"],
      ["FILE", "28.1 MB", "100PENTX\\IMGP0414.DNG"],
    ],
    "A:\\": [
      ["FILE", "12.4 KB", "cmd_dc.txt (RO)"],
      ["FILE", "4.1 KB", "system_cfg.bin (RO)"],
    ],
    "E:\\": [
      ["DIR", "—", "FONT\\ (RO)"],
      ["DIR", "—", "ICON\\ (RO)"],
    ],
  };

  function renderFs(path) {
    const rows = MOCK_FS[path] || [];
    $("#dev-fs-list").innerHTML = rows.map(([kind, sz, name]) => `
      <div class="fs-row">
        <span><span class="${kind === "DIR" ? "accent-amber" : "dim"}">${kind.padEnd(4)}</span> ${name}</span>
        <span class="dim">${sz}</span>
      </div>`).join("");
  }

  function initDevShell() {
    const out = $("#dev-shell-out");
    out.textContent = "Pentax KP Debug Shell (0x9F03 KPHB_CMD, zero-patch UART ring capture)\nWpisz np.: USB_status | camctl_drivefocus 100 | help | MED_nfformat\n\n";
    $("#dev-shell-form").onsubmit = (e) => {
      e.preventDefault();
      const inp = $("#dev-shell-in");
      const cmd = inp.value.trim();
      if (!cmd) return;
      inp.value = "";
      out.textContent += `kp> ${cmd}\n`;
      const tok = cmd.split(/\s+/)[0].toUpperCase();
      if (BLOCKED_PRE.some(p => tok.startsWith(p)) || BLOCKED_SUB.some(s => tok.includes(s))) {
        out.textContent += `⛔ ZABLOKOWANO [ZERO-FLASH GUARD]: niebezpieczna komenda "${tok}" odrzucona po stronie PC i agent.c!\n\n`;
      } else if (tok === "USB_STATUS") {
        out.textContent += `---- [USBDet] 1  (PTP class=3, PID=0x017f, send_buf=8192 KB)\nshell rc 0\n\n`;
      } else if (tok === "CAMCTL_DRIVEFOCUS") {
        const d = parseInt(cmd.split(/\s+/)[1] || "0", 10) || 0;
        stepFocus(d);
        out.textContent += `result : 1 drivefocus complete. (pos=${state.focusPos})\nshell rc 0\n\n`;
      } else if (tok === "HELP") {
        out.textContent += `Dostępne (demo): USB_status, camctl_drivefocus <steps>, info, MED_nfformat (test blokady)\n\n`;
      } else {
        out.textContent += `[mockup] wykonano "${cmd}" -> shell rc 0\n\n`;
      }
      out.scrollTop = out.scrollHeight;
    };
  }

  // --- Wire Up All Controls ---
  function bindEvents() {
    // Top navigation tabs
    $$(".nav-tab").forEach(btn => {
      btn.onclick = () => {
        $$(".nav-tab").forEach(b => b.classList.remove("active"));
        $$(".view").forEach(v => v.classList.remove("active"));
        btn.classList.add("active");
        $("#view-" + btn.dataset.view).classList.add("active");
      };
    });

    // Connection pill (simulate disconnect/reconnect)
    $("#conn-pill").onclick = () => {
      state.connected = !state.connected;
      $("#conn-pill").classList.toggle("offline", !state.connected);
      $("#conn-text").textContent = state.connected ? "MOCKUP · USB PTP 25fb:017f" : "ROZŁĄCZONO · szukam 25fb:017f";
      $("#conn-stats").textContent = state.connected ? "38.4 FPS · 21 ms" : "0.0 FPS";
      drawGuides();
      toast(state.connected ? "Połączono z Pentax KP (PTP 0x017f)" : "Zasymulowano odpięcie kabla USB");
    };

    // Safety modal
    $("#safety-pill").onclick = () => { $("#safety-modal").hidden = false; };
    $("#safety-close").onclick = () => { $("#safety-modal").hidden = true; };
    $("#safety-modal").onclick = (e) => { if (e.target.id === "safety-modal") $("#safety-modal").hidden = true; };

    // OBS / v4l2 toggle
    $("#btn-v4l2").onclick = () => {
      state.v4l2 = !state.v4l2;
      $("#btn-v4l2").classList.toggle("on", state.v4l2);
      toast(state.v4l2 ? "Wirtualna kamera /dev/video9 AKTYWNA (Clean LV -> OBS/Zoom)" : "Zatrzymano strumień v4l2loopback");
    };

    // Fullscreen
    $("#btn-fullscreen").onclick = () => {
      if (!document.fullscreenElement) document.documentElement.requestFullscreen().catch(() => {});
      else document.exitFullscreen().catch(() => {});
    };

    // Layer switcher
    $$("[data-layer]").forEach(b => {
      b.onclick = () => {
        $$("[data-layer]").forEach(x => x.classList.remove("active"));
        b.classList.add("active");
        state.layer = b.dataset.layer;
        $("#tel-osd").textContent = state.layer === "clean" ? "Clean LV (0 B OSD)" : state.layer === "osd" ? "Tylko warstwa OSD" : "OSD cache HIT (0 B)";
      };
    });

    // GPU assist toggles
    const bindToggle = (id, key, extra) => {
      $(id).onclick = () => {
        state[key] = !state[key];
        $(id).classList.toggle("active", state[key]);
        if (extra) extra();
      };
    };
    bindToggle("#t-peaking", "peaking");
    bindToggle("#t-zebra", "zebra");
    bindToggle("#t-falsecolor", "falseColor", () => { $("#falsecolor-legend").hidden = !state.falseColor; });
    bindToggle("#t-grid", "grid", drawGuides);
    bindToggle("#t-flip", "flip");
    bindToggle("#t-onion", "onion", () => { $("#onion-ctrl").hidden = !state.onion; uploadRefTex(); });
    bindToggle("#t-split", "split", () => { $("#split-divider").hidden = !state.split; uploadRefTex(); });
    bindToggle("#t-loupe", "loupe", () => {
      setZoom(state.loupe ? 2 : 1);
    });

    // Peaking / Zebra / Grid / Onion sliders
    $$("#peak-colors .swatch").forEach(sw => {
      sw.onclick = () => {
        $$("#peak-colors .swatch").forEach(x => x.classList.remove("active"));
        sw.classList.add("active");
        state.peakColor = sw.dataset.color;
      };
    });
    $("#peak-thresh").oninput = (e) => { state.peakThresh = Number(e.target.value) / 100; };
    $("#zebra-thresh").oninput = (e) => {
      state.zebraThresh = Number(e.target.value) / 100;
      $("#zebra-val").textContent = e.target.value + "%";
    };
    $("#grid-mode").onchange = (e) => { state.gridMode = e.target.value; drawGuides(); };
    $("#onion-alpha").oninput = (e) => { state.onionAlpha = Number(e.target.value) / 100; };
    $("#demo-scene").onchange = (e) => setScene(e.target.value);

    // Zoom buttons + viewport click/drag pan & split divider drag
    function setZoom(z) {
      state.zoom = z;
      state.loupe = z > 1;
      $("#t-loupe").classList.toggle("active", state.loupe);
      $$("#zoom-btns button").forEach(b => b.classList.toggle("active", Number(b.dataset.zoom) === z));
    }
    $$("#zoom-btns button").forEach(b => { b.onclick = () => setZoom(Number(b.dataset.zoom)); });

    const frame = $("#viewport-frame");
    let dragMode = null;
    frame.onpointerdown = (e) => {
      const rect = frame.getBoundingClientRect();
      if (state.split && e.target.closest("#split-divider")) {
        dragMode = "split";
      } else if (state.zoom > 1) {
        dragMode = "pan";
        state.panX = Math.max(0, Math.min(1, (e.clientX - rect.left) / rect.width));
        state.panY = Math.max(0, Math.min(1, (e.clientY - rect.top) / rect.height));
      } else {
        // Quick click-to-loupe
        state.panX = (e.clientX - rect.left) / rect.width;
        state.panY = (e.clientY - rect.top) / rect.height;
        setZoom(2);
      }
      frame.setPointerCapture(e.pointerId);
    };
    frame.onpointermove = (e) => {
      if (!dragMode) return;
      const rect = frame.getBoundingClientRect();
      const nx = Math.max(0, Math.min(1, (e.clientX - rect.left) / rect.width));
      const ny = Math.max(0, Math.min(1, (e.clientY - rect.top) / rect.height));
      if (dragMode === "split") {
        state.splitPos = nx;
        $("#split-divider").style.left = (nx * 100) + "%";
      } else if (dragMode === "pan") {
        state.panX = nx; state.panY = ny;
      }
    };
    frame.onpointerup = frame.onpointercancel = () => { dragMode = null; };
    frame.ondblclick = () => setZoom(1);

    // Scope mode
    $$("#scope-mode button").forEach(b => {
      b.onclick = () => {
        $$("#scope-mode button").forEach(x => x.classList.remove("active"));
        b.classList.add("active");
        state.scopeMode = b.dataset.scope;
        drawScope();
      };
    });

    // Exposure buttons + scroll wheel
    $$("[data-dial]").forEach(b => {
      b.onclick = () => adjustDial(b.dataset.dial, Number(b.dataset.dir));
    });
    $$(".exp-cell").forEach(cell => {
      const map = { shutter: "tv", aperture: "av", iso: "iso", ev: "ev" };
      cell.onwheel = (e) => { e.preventDefault(); adjustDial(map[cell.dataset.param], e.deltaY > 0 ? 1 : -1); };
    });
    $$("[data-edial]").forEach(b => {
      b.onclick = () => {
        const d = b.dataset.edial, s = Number(b.dataset.s);
        adjustDial(d === "fd" ? "tv" : d === "rd" ? "av" : "iso", s);
      };
    });

    // Precision focus controls
    $$("[data-fstep]").forEach(b => { b.onclick = () => stepFocus(Number(b.dataset.fstep)); });
    $("#btn-af").onclick = triggerAF;
    $("#btn-half").onclick = triggerAF;
    $("#btn-shoot").onclick = () => triggerShoot();
    $("#btn-timer").onclick = () => {
      state.timer2s = !state.timer2s;
      $("#btn-timer").classList.toggle("on", state.timer2s);
    };
    $("#btn-set-a").onclick = () => { state.focusA = state.focusPos; updateFocusUI(); toast(`Zapisano punkt ostrości A = ${state.focusA}`); };
    $("#btn-set-b").onclick = () => { state.focusB = state.focusPos; updateFocusUI(); toast(`Zapisano punkt ostrości B = ${state.focusB}`); };
    $("#btn-pull-ab").onclick = () => runFocusPull(state.focusA, state.focusB, 1.8);

    // Quick hardware keys
    $$(".quick-keys button").forEach(b => {
      b.onclick = () => {
        const k = b.dataset.key;
        appendFwLog(`[KPHB_CMD] press ${k} 150 -> ok ${k}`);
        if (k === "live") setScene(state.scene === "status" ? "focused" : "status");
        else if (k === "info") setScene(state.scene === "lv" ? "focused" : "lv");
        else toast(`Wysłano przycisk: ${k.toUpperCase()}`);
      };
    });

    // Filmstrip & Gallery buttons
    $("#btn-use-ref").onclick = () => {
      state.refShotId = state.selectedShotId;
      uploadRefTex();
      if (!state.onion && !state.split) $("#t-onion").click();
      toast(`Ustawiono ${getRefShot().name} jako wzorzec`);
    };
    $("#btn-open-gallery").onclick = () => $('[data-view="gallery"]').click();
    $$("#gal-filter button").forEach(b => {
      b.onclick = () => {
        $$("#gal-filter button").forEach(x => x.classList.remove("active"));
        b.classList.add("active");
        state.galFilter = b.dataset.filter;
        renderGallery();
      };
    });
    $("#gal-btn-100").onclick = () => $(".gallery-preview-box").classList.toggle("zoomed");
    $("#gal-btn-send-ref").onclick = () => {
      state.refShotId = state.selectedShotId;
      uploadRefTex();
      $('[data-view="studio"]').click();
      if (!state.onion) $("#t-onion").click();
      toast(`Wysłano ${getRefShot().name} jako Onion-Skin do Studio`);
    };
    $("#gal-pick").onclick = () => {
      const s = state.shots.find(x => x.id === state.selectedShotId);
      if (s) { s.pick = !s.pick; renderGallery(); renderFilmstrip(); }
    };

    // Automation simulators
    function runFocusPull(from, to, sec) {
      const steps = 16;
      let i = 0;
      $("#auto-status").textContent = `FOCUS PULL: ${from} → ${to} (${sec}s)...`;
      const iv = setInterval(() => {
        i++;
        const t = i / steps;
        const ease = t < 0.5 ? 2*t*t : 1 - Math.pow(-2*t + 2, 2)/2;
        state.focusPos = Math.round(from + (to - from) * ease);
        updateFocusUI();
        $("#fp-prog").style.width = (t * 100) + "%";
        if (i >= steps) {
          clearInterval(iv);
          $("#auto-status").textContent = `GOTOWY · Focus Pull zakończony na pozycji ${to}`;
        }
      }, (sec * 1000) / steps);
    }

    $("#btn-run-stack").onclick = () => {
      const count = Math.min(20, Math.max(2, Number($("#fs-count").value) || 8));
      const step = Number($("#fs-step").value) || 35;
      let i = 0;
      state.focusPos = -300;
      updateFocusUI();
      $("#auto-status").textContent = `FOCUS STACK: klatka 0/${count}...`;
      const iv = setInterval(() => {
        i++;
        state.focusPos = Math.min(400, state.focusPos + step);
        updateFocusUI();
        if (i % 3 === 0 || i === count) triggerShoot("stack");
        $("#fs-prog").style.width = (i / count * 100) + "%";
        $("#auto-status").textContent = `FOCUS STACK: klatka ${i}/${count} (pos ${state.focusPos})`;
        if (i >= count) {
          clearInterval(iv);
          $("#auto-status").textContent = `GOTOWY · Focus Stack ukończony (${count} klatek -> stack_01/)`;
          toast(`Focus Stack ukończony (${count} klatek)`);
        }
      }, 260);
    };
    $("#btn-run-pull").onclick = () => runFocusPull(Number($("#fp-a").value), Number($("#fp-b").value), Number($("#fp-dur").value) || 2.5);
    $("#btn-run-pull-rev").onclick = () => runFocusPull(Number($("#fp-b").value), Number($("#fp-a").value), Number($("#fp-dur").value) || 2.5);
    $("#btn-run-tl").onclick = () => { $("#auto-status").textContent = "TIMELAPSE (demo): zaplanowano 120 klatek co 5s"; toast("Interwałometr gotowy do uruchomienia na KP"); };
    $("#btn-run-brk").onclick = () => { $("#auto-status").textContent = "HDR BRACKETING (demo): seria 5 klatek (-2..+2 EV)"; toast("Symulacja serii HDR 5× 1.0 EV"); };
    $$(".preset-chip").forEach(p => {
      p.onclick = () => {
        $$(".preset-chip").forEach(x => x.classList.remove("active"));
        p.classList.add("active");
        toast(`Załadowano profil: ${p.firstChild.textContent.trim()}`);
      };
    });

    // Dev workbench buttons
    $("#btn-log-pause").onclick = () => {
      state.logPaused = !state.logPaused;
      $("#btn-log-pause").textContent = state.logPaused ? "Wznów" : "Pauza";
    };
    $("#btn-log-clear").onclick = () => { $("#dev-fwlog").textContent = ""; };
    $$("#dev-drive-btns button").forEach(b => {
      b.onclick = () => {
        $$("#dev-drive-btns button").forEach(x => x.classList.remove("active"));
        b.classList.add("active");
        renderFs(b.dataset.path);
      };
    });
    $("#btn-dev-sync").onclick = () => { toast("PTP Sync: 8/8 plików KPHB zweryfikowanych (SHA/read-back OK)"); appendFwLog("[SYNC] 8/8 files up to date over KPHB_FS_WRITE"); };
    $("#btn-dev-logs").onclick = () => { appendFwLog("[LOGS] PATCHER.LOG: TOTAL ok=25 err=0 | SOUND.LOG: ok"); toast("Pobrano logi z C:\\KPHB\\*.LOG"); };
    $$("[data-spawn]").forEach(b => {
      b.onclick = () => { appendFwLog(`[KPHB_CMD] spawn C:\\KPHB\\APPS\\${b.dataset.spawn} -> rc 0`); toast(`Uruchomiono ${b.dataset.spawn} (RAM-only)`); };
    });

    // Global keyboard shortcuts (when not typing in inputs)
    addEventListener("keydown", (e) => {
      if (["INPUT", "SELECT", "TEXTAREA"].includes(e.target.tagName)) return;
      const k = e.key.toLowerCase();
      if (k === "p") $("#t-peaking").click();
      else if (k === "z") $("#t-zebra").click();
      else if (k === "c") $("#t-falsecolor").click();
      else if (k === "g") $("#t-grid").click();
      else if (k === " ") { e.preventDefault(); triggerAF(); }
      else if (k === "s") triggerShoot();
      else if (k === "f") $("#btn-fullscreen").click();
    });
  }

  // --- Simulated Live Telemetry Heartbeat ---
  function startTelemetry() {
    setInterval(() => {
      if (!state.connected) return;
      const fps = (37.6 + Math.random() * 1.8).toFixed(1);
      const lat = Math.round(19 + Math.random() * 5);
      const bw = (18.8 + Math.random() * 1.4).toFixed(1);
      $("#conn-stats").textContent = `${fps} FPS · ${lat} ms`;
      $("#tel-bw").textContent = `${bw} MB/s`;
    }, 900);
  }

  // --- Boot ---
  initWebGL();
  initBodyHotspots();
  initDevShell();
  bindEvents();
  syncExposureUI();
  renderFilmstrip();
  renderGallery();
  renderFs("C:\\KPHB");
  loadAllScenes();
  drawGuides();
  startTelemetry();
  appendFwLog("[AGENT] Pentax KP Live USB PTP active (order=0x19, PID=0x017f, board=0xf, send_buf=8192 KB)");
  appendFwLog("[AGENT] Registered 10 custom KPHB opcodes (0x9F00..0x9F09) + zero-flash guards active");
  requestAnimationFrame(renderFrame);
})();
