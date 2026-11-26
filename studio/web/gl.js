// WebGL2 live view: NV12 (Y R8 + UV RG8) -> RGB, OSD0/OSD1 RGBA8 composited on top (black -> LV -> OSD0 -> OSD1, as `kp usb screen`).

const VS = `#version 300 es
out vec2 v;
void main() {
  vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
  v = vec2(p.x + 1.0, 1.0 - p.y) * 0.5; // texture row 0 = top of the screen
  gl_Position = vec4(p, 0.0, 1.0);
}`;

const FS = `#version 300 es
precision highp float;
in vec2 v;
out vec4 o;
uniform sampler2D uY, uUV, uO0, uO1;
uniform bool uLv, uO0on, uO1on, uPeak, uZebra;
uniform float uTime;
float luma(vec2 p) { return texture(uY, p).r; }
void main() {
  vec3 c = vec3(0.0);
  if (uLv) {
    float y = luma(v);
    vec2 uv = texture(uUV, v).rg - 0.5; // R = Cb, G = Cr; full-range BT.601 like kp_usb.py
    c = clamp(vec3(y + 1.402 * uv.y, y - 0.344 * uv.x - 0.714 * uv.y, y + 1.772 * uv.x), 0.0, 1.0);
    if (uZebra && y > 0.92 && mod(gl_FragCoord.x + gl_FragCoord.y + uTime * 24.0, 12.0) < 5.0) c = vec3(0.05);
    if (uPeak) {
      vec2 t = 1.0 / vec2(textureSize(uY, 0));
      float tl = luma(v + t * vec2(-1, -1)), tc = luma(v + t * vec2(0, -1)), tr = luma(v + t * vec2(1, -1));
      float ml = luma(v + t * vec2(-1, 0)), mr = luma(v + t * vec2(1, 0));
      float bl = luma(v + t * vec2(-1, 1)), bc = luma(v + t * vec2(0, 1)), br = luma(v + t * vec2(1, 1));
      float gx = tr + 2.0 * mr + br - tl - 2.0 * ml - bl, gy = bl + 2.0 * bc + br - tl - 2.0 * tc - tr;
      if (length(vec2(gx, gy)) > 0.45) c = vec3(0.133, 0.773, 0.369);
    }
  }
  if (uO0on) { vec4 s = texture(uO0, v); c = mix(c, s.rgb, s.a); }
  if (uO1on) { vec4 s = texture(uO1, v); c = mix(c, s.rgb, s.a); }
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

  const fmts = [[gl.R8, gl.RED], [gl.RG8, gl.RG], [gl.RGBA8, gl.RGBA], [gl.RGBA8, gl.RGBA]];
  const tex = fmts.map((fmt, unit) => {
    const t = gl.createTexture();
    gl.activeTexture(gl.TEXTURE0 + unit);
    gl.bindTexture(gl.TEXTURE_2D, t);
    for (const p of [gl.TEXTURE_WRAP_S, gl.TEXTURE_WRAP_T]) gl.texParameteri(gl.TEXTURE_2D, p, gl.CLAMP_TO_EDGE);
    for (const p of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.texParameteri(gl.TEXTURE_2D, p, gl.LINEAR);
    gl.uniform1i(U(["uY", "uUV", "uO0", "uO1"][unit]), unit);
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

  let hasLv = false;
  const haveOsd = [false, false], osdActive = [false, false];
  return {
    // Upload what the frame carries; an OSD the frame did not send (cache hit) keeps its last texture.
    frame(f) {
      hasLv = !!f.lv;
      if (f.lv) { upload(0, f.lv.w, f.lv.h, f.lv.y); upload(1, f.lv.w / 2, f.lv.h / 2, f.lv.uv); }
      f.osd.forEach((o, i) => { if (o) { upload(2 + i, o.w, o.h, o.rgba); haveOsd[i] = true; } });
      osdActive[0] = f.osdActive[0]; osdActive[1] = f.osdActive[1];
    },
    // layer: "lvosd" | "clean" | "osd"
    draw({ layer, peak, zebra }) {
      gl.viewport(0, 0, canvas.width, canvas.height);
      gl.uniform1i(U("uLv"), hasLv && layer !== "osd");
      gl.uniform1i(U("uO0on"), layer !== "clean" && haveOsd[0] && osdActive[0]);
      gl.uniform1i(U("uO1on"), layer !== "clean" && haveOsd[1] && osdActive[1]);
      gl.uniform1i(U("uPeak"), !!peak);
      gl.uniform1i(U("uZebra"), !!zebra);
      gl.uniform1f(U("uTime"), (performance.now() / 1000) % 1000);
      gl.drawArrays(gl.TRIANGLES, 0, 3);
    },
  };
}
