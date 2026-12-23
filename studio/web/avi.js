// AVI (RIFF) reader for the MJPEG recorder's clips (mods/assets/kphb/mjpeg.c): fps, size and where each `00dc` JPEG sits.
export const isVideo = (name) => /\.(avi|mov)$/i.test(name);

// shortcut: frames come from scanning the `movi` list, idx1 is not read (it holds the same chunks; a clip
// cut off before its index, or with a zero movi size, still plays). Upgrade only for files with non-JPEG chunks.
export function parseAvi(buf) {
  const v = new DataView(buf), u8 = new Uint8Array(buf), len = buf.byteLength;
  const cc = (o) => String.fromCharCode(u8[o], u8[o + 1], u8[o + 2], u8[o + 3]);
  if (len < 12 || cc(0) !== "RIFF" || cc(8) !== "AVI ") throw new Error("not an AVI file");
  const a = { fps: 0, w: 0, h: 0, aspect: 0, frames: [] }; // aspect: display w/h from vprp, 0 = square pixels
  let usPerFrame = 0;
  const walk = (o, end) => {
    while (o + 8 <= end) {
      const id = cc(o), sz = v.getUint32(o + 4, true), d = o + 8;
      if (id === "LIST") walk(d + 4, cc(d) === "movi" ? len : Math.min(d + sz, end)); // a clip that was not finalised has movi size 0
      else if (id === "avih" && d + 40 <= len) { usPerFrame = v.getUint32(d, true); a.w = v.getUint32(d + 32, true); a.h = v.getUint32(d + 36, true); }
      else if (id === "strh" && d + 28 <= len && cc(d) === "vids" && v.getUint32(d + 20, true)) a.fps = v.getUint32(d + 24, true) / v.getUint32(d + 20, true);
      else if (id === "vprp" && d + 24 <= len && v.getUint16(d + 20, true) && v.getUint16(d + 22, true)) a.aspect = v.getUint16(d + 22, true) / v.getUint16(d + 20, true); // dwFrameAspectRatio x:y
      else if (id === "00dc" && !sz) { if (a.frames.length) a.frames.push(a.frames.at(-1)); } // empty: repeat the last frame
      else if (id === "00dc" && d + sz <= len) a.frames.push({ o: d, n: sz });
      o = d + sz + (sz & 1); // chunks are padded to even length
    }
  };
  walk(12, len);
  if (!a.fps && usPerFrame) a.fps = 1e6 / usPerFrame;
  if (!a.frames.length) throw new Error("no video frames in this AVI");
  if (!a.fps) a.fps = 30;
  return a;
}
