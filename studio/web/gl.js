// WebGL2 live view: NV12 (Y R8 + UV RG8) -> RGB, OSD0/OSD1 RGBA8 composited on top (black -> LV -> OSD0 -> OSD1, as `kp usb screen`).
// Tools: false colour, zebra, peaking, onion skin / split A|B against a reference image, loupe (zoom + centre), flip.
import { FALSE_COLOR } from "./logic.js";

const f1 = (x) => x.toFixed(3);
const FALSE_GLSL = FALSE_COLOR.map(([top, c], i) => {
  const ret = c ? `vec3(${c.map(f1)})` : "vec3(y)";
  return i === FALSE_COLOR.length - 1 ? `  return ${ret};` : `  if (ire < ${f1(top)}) return ${ret};`;
}).join("\n");

const VS = `#version 300 es
out vec2 vs;
void main() {
  vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
  vs = vec2(p.x + 1.0, 1.0 - p.y) * 0.5; // texture row 0 = top of the screen
  gl_Position = vec4(p, 0.0, 1.0);
}`;

const FS = `#version 300 es
precision highp float;
in vec2 vs; // screen position, 0..1 from the top left
out vec4 o;
uniform sampler2D uY, uUV, uO0, uO1, uRef;
uniform bool uLv, uO0on, uO1on, uPeak, uZebra, uFalse, uFlip;
uniform int uRefMode; // 0 off, 1 onion skin, 2 split (reference right of uSplit)
uniform float uTime, uZoom, uSplit, uW, uPeakThr, uOnion;
uniform vec3 uPeakColor;
uniform vec2 uCenter;
float luma(vec2 p) { return texture(uY, p).r; }
vec3 falseColor(float y) {
  float ire = y * 100.0;
${FALSE_GLSL}
}
void main() {
  vec2 v = vec2(uFlip ? 1.0 - vs.x : vs.x, vs.y);
  v = uCenter + (v - 0.5) / uZoom;
  vec3 c = vec3(0.0);
  bool ref = uRefMode == 2 && vs.x >= uSplit;
  if (ref) c = texture(uRef, v).rgb;
  else if (uLv) {
    float y = luma(v);
    vec2 uv = texture(uUV, v).rg - 0.5; // R = Cb, G = Cr; full-range BT.601 like kp_usb.py
    c = clamp(vec3(y + 1.402 * uv.y, y - 0.344 * uv.x - 0.714 * uv.y, y + 1.772 * uv.x), 0.0, 1.0);
    if (uFalse) c = falseColor(y);
    if (uZebra && y > 0.92 && mod(gl_FragCoord.x + gl_FragCoord.y + uTime * 24.0, 12.0) < 5.0) c = vec3(0.05);
    if (uPeak) {
      vec2 t = 1.0 / vec2(textureSize(uY, 0));
      float tl = luma(v + t * vec2(-1, -1)), tc = luma(v + t * vec2(0, -1)), tr = luma(v + t * vec2(1, -1));
      float ml = luma(v + t * vec2(-1, 0)), mr = luma(v + t * vec2(1, 0));
      float bl = luma(v + t * vec2(-1, 1)), bc = luma(v + t * vec2(0, 1)), br = luma(v + t * vec2(1, 1));
      float gx = tr + 2.0 * mr + br - tl - 2.0 * ml - bl, gy = bl + 2.0 * bc + br - tl - 2.0 * tc - tr;
      if (length(vec2(gx, gy)) > uPeakThr) c = uPeakColor;
    }
    if (uRefMode == 1) c = mix(c, texture(uRef, v).rgb, uOnion);
  }
  if (!ref && uO0on) { vec4 s = texture(uO0, v); c = mix(c, s.rgb, s.a); }
  if (!ref && uO1on) { vec4 s = texture(uO1, v); c = mix(c, s.rgb, s.a); }
  if (uRefMode == 2 && abs(vs.x - uSplit) * uW < 1.5) c = vec3(0.961, 0.620, 0.043); // amber divider
  o = vec4(c, 1.0);
}`;

export function createRenderer(canvas) {
  const gl = canvas.getContext("webgl2", { antialias: false });
  if (!gl) throw new Error("WebGL2 is not available in this browser");
  const sh = (type, src) => {
    const s = gl.createShader(type);
    gl.shaderSource(s, src);
    gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s));
    return s;
  };
  const prog = gl.createProgram();
  gl.attachShader(prog, sh(gl.VERTEX_SHADER, VS));
  gl.attachShader(prog, sh(gl.FRAGMENT_SHADER, FS));
  gl.linkProgram(prog);
  if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(prog));
  gl.useProgram(prog);
  gl.bindVertexArray(gl.createVertexArray());
  gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
  const U = (n) => gl.getUniformLocation(prog, n);

  const fmts = [[gl.R8, gl.RED], [gl.RG8, gl.RG], [gl.RGBA8, gl.RGBA], [gl.RGBA8, gl.RGBA], [gl.RGBA8, gl.RGBA]];
  const tex = fmts.map((fmt, unit) => {
    const t = gl.createTexture();
    gl.activeTexture(gl.TEXTURE0 + unit);
    gl.bindTexture(gl.TEXTURE_2D, t);
    for (const p of [gl.TEXTURE_WRAP_S, gl.TEXTURE_WRAP_T]) gl.texParameteri(gl.TEXTURE_2D, p, gl.CLAMP_TO_EDGE);
    for (const p of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.texParameteri(gl.TEXTURE_2D, p, gl.LINEAR);
    gl.uniform1i(U(["uY", "uUV", "uO0", "uO1", "uRef"][unit]), unit);
    return { t, fmt, w: 0, h: 0 };
  });
  const upload = (unit, w, h, data) => {
    const x = tex[unit];
    gl.activeTexture(gl.TEXTURE0 + unit);
    if (x.w !== w || x.h !== h) {
      gl.texImage2D(gl.TEXTURE_2D, 0, x.fmt[0], w, h, 0, x.fmt[1], gl.UNSIGNED_BYTE, data);
      x.w = w; x.h = h;
    } else gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, w, h, x.fmt[1], gl.UNSIGNED_BYTE, data);
  };

  let hasLv = false, hasRef = false, inLv = false;
  const haveOsd = [false, false], osdActive = [false, false];
  return {
    // Upload what the frame carries; an OSD the frame did not send (cache hit) keeps its last texture.
    frame(f) {
      hasLv = !!f.lv;
      inLv = f.guiMode === 3 || f.guiMode === 12; // the LCD keeps the LV layer on after LV/movie ends: GUI mode says where we are
      if (f.lv) { upload(0, f.lv.w, f.lv.h, f.lv.y); upload(1, f.lv.w / 2, f.lv.h / 2, f.lv.uv); }
      f.osd.forEach((o, i) => { if (o) { upload(2 + i, o.w, o.h, o.rgba); haveOsd[i] = true; } });
      osdActive[0] = f.osdActive[0]; osdActive[1] = f.osdActive[1];
    },
    // Reference image for onion skin / split (an <img> that has loaded), or null.
    setRef(img) {
      hasRef = !!img;
      if (!img) return;
      gl.activeTexture(gl.TEXTURE4);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, gl.RGBA, gl.UNSIGNED_BYTE, img);
    },
    // layer: "hud" | "lvosd" | "clean" | "osd"; refMode 0/1/2 (off, onion, split); zoom 1/2/4 around center [x, y] (0..1);
    // peakThr: Sobel edge level 0..1 (lower = more edges), peakColor [r, g, b] 0..1; onion: reference opacity 0..1.
    draw({ layer, peak, zebra, falseColor = false, flip = false, refMode = 0, split = 0.5, zoom = 1, center = [0.5, 0.5],
           peakThr = 0.45, peakColor = [0.133, 0.773, 0.369], onion = 0.5 }) {
      const showCamOsd = layer === "lvosd" || layer === "osd" || (layer === "hud" && !(hasLv && inLv));
      gl.viewport(0, 0, canvas.width, canvas.height);
      gl.uniform1i(U("uLv"), hasLv && layer !== "osd");
      gl.uniform1i(U("uO0on"), showCamOsd && haveOsd[0] && osdActive[0]);
      gl.uniform1i(U("uO1on"), showCamOsd && haveOsd[1] && osdActive[1]);
      gl.uniform1i(U("uPeak"), !!peak);
      gl.uniform1f(U("uPeakThr"), peakThr);
      gl.uniform3f(U("uPeakColor"), ...peakColor);
      gl.uniform1f(U("uOnion"), onion);
      gl.uniform1i(U("uZebra"), !!zebra);
      gl.uniform1f(U("uTime"), (performance.now() / 1000) % 1000);
      gl.uniform1i(U("uFalse"), falseColor);
      gl.uniform1i(U("uFlip"), flip);
      gl.uniform1i(U("uRefMode"), hasRef ? refMode : 0);
      gl.uniform1f(U("uSplit"), split);
      gl.uniform1f(U("uW"), canvas.width);
      gl.uniform1f(U("uZoom"), zoom);
      gl.uniform2f(U("uCenter"), center[0], center[1]);
      gl.drawArrays(gl.TRIANGLES, 0, 3);
    },
  };
}
