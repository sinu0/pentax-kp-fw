// AVI (RIFF) reader for the MJPEG recorder's clips (mods/assets/kphb/mjpeg.c): fps, size, where each `00dc` JPEG sits and the PCM sound (`01wb`).
export const isVideo = (name) => /\.(avi|mov)$/i.test(name);

// shortcut: frames come from scanning the `movi` list, idx1 is not read (it holds the same chunks; a clip
// cut off before its index, or with a zero movi size, still plays). Upgrade only for files with non-JPEG chunks.
export function parseAvi(buf) {
  const v = new DataView(buf), u8 = new Uint8Array(buf), len = buf.byteLength;
  const cc = (o) => String.fromCharCode(u8[o], u8[o + 1], u8[o + 2], u8[o + 3]);
  if (len < 12 || cc(0) !== "RIFF" || cc(8) !== "AVI ") throw new Error("not an AVI file");
  const a = { fps: 0, w: 0, h: 0, aspect: 0, frames: [], sound: null }; // aspect: display w/h from vprp, 0 = square pixels
  let usPerFrame = 0, stream = ""; // stream: the type of the strh just read
  const walk = (o, end) => {
    while (o + 8 <= end) {
      const id = cc(o), sz = v.getUint32(o + 4, true), d = o + 8;
      if (id === "LIST") walk(d + 4, cc(d) === "movi" ? len : Math.min(d + sz, end)); // a clip that was not finalised has movi size 0
      else if (id === "avih" && d + 40 <= len) { usPerFrame = v.getUint32(d, true); a.w = v.getUint32(d + 32, true); a.h = v.getUint32(d + 36, true); }
      else if (id === "strh" && d + 28 <= len && cc(d) === "vids" && v.getUint32(d + 20, true)) a.fps = v.getUint32(d + 24, true) / v.getUint32(d + 20, true);
      else if (id === "strf" && stream === "auds" && d + 16 <= len && v.getUint16(d, true) === 1) a.sound = { fmt: u8.slice(d, d + 16), chunks: [] }; // PCM only
      else if (id === "01wb") { if (a.sound && sz && d + sz <= len) a.sound.chunks.push({ o: d, n: sz }); }
      else if (id === "vprp" && d + 24 <= len && v.getUint16(d + 20, true) && v.getUint16(d + 22, true)) a.aspect = v.getUint16(d + 22, true) / v.getUint16(d + 20, true); // dwFrameAspectRatio x:y
      else if (id === "00dc" && !sz) { if (a.frames.length) a.frames.push(a.frames.at(-1)); } // empty: repeat the last frame
      else if (id === "00dc" && d + sz <= len) a.frames.push({ o: d, n: sz });
      if (id === "strh" && d + 4 <= len) stream = cc(d);
      o = d + sz + (sz & 1); // chunks are padded to even length
    }
  };
  walk(12, len);
  if (!a.fps && usPerFrame) a.fps = 1e6 / usPerFrame;
  if (!a.frames.length) throw new Error("no video frames in this AVI");
  if (!a.fps) a.fps = 30;
  return a;
}

// The clip's sound as the parts of a WAV file (for a Blob), null without any
export function wavParts(buf, a) {
  const n = a.sound ? a.sound.chunks.reduce((s, c) => s + c.n, 0) : 0;
  if (!n) return null;
  const h = new Uint8Array(44), v = new DataView(h.buffer);
  const put = (o, s) => [...s].forEach((c, i) => { h[o + i] = c.charCodeAt(0); });
  put(0, "RIFF"); v.setUint32(4, 36 + n, true); put(8, "WAVEfmt "); v.setUint32(16, 16, true);
  h.set(a.sound.fmt, 20);
  put(36, "data"); v.setUint32(40, n, true);
  return [h, ...a.sound.chunks.map((c) => new Uint8Array(buf, c.o, c.n))];
}
