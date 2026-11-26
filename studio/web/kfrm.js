// KFRM frames (KPHB_FRAME 0x9F0A) and the transparent-run OSD RLE: docs/kp-studio-plan.md section 4.
// shortcut: Uint32Array views assume a little-endian host (true for every browser platform).

export const KFRM_MAGIC = 0x4d52464b; // "KFRM"
export const KFRM_HDR = 48;

const dims = (wh) => [wh & 0xffff, wh >>> 16];

// Parse one /ws/feed message (ArrayBuffer). Returns
// {flags, ticks, guiMode, bytes, lv: {w, h, y, uv, half} | null, osd: [{w, h, rgba} | null x2], osdActive: [bool x2]}.
// osd[i] is null when the frame did not send that layer (osd*_len == 0): the caller keeps the last one.
export function parseKfrm(buf) {
  if (buf.byteLength < KFRM_HDR) throw new Error(`KFRM: ${buf.byteLength} B is shorter than the header`);
  const dv = new DataView(buf);
  const h = (i) => dv.getUint32(i * 4, true);
  if (h(0) !== KFRM_MAGIC) throw new Error(`KFRM: bad magic 0x${h(0).toString(16)}`);
  const flags = h(1);
  let off = KFRM_HDR;
  const take = (len, what) => {
    if (off + len > buf.byteLength) throw new Error(`KFRM: ${what} (${len} B) runs past the end of the message`);
    const u = new Uint8Array(buf, off, len);
    off += len;
    return u;
  };
  const f = {
    flags, ticks: h(2), guiMode: h(3), bytes: buf.byteLength, lv: null, osd: [null, null],
    osdActive: [!!(flags & 0x20), !!(flags & 0x40)], osdHash: [h(7), h(10)],
  };
  const lvLen = h(5);
  if (lvLen) {
    const [w, ht] = dims(h(4));
    if (w % 2 || ht % 2 || lvLen !== (w * ht * 3) / 2) throw new Error(`KFRM: LV ${w}x${ht} does not match ${lvLen} B of NV12`);
    const d = take(lvLen, "LV");
    f.lv = { w, h: ht, y: d.subarray(0, w * ht), uv: d.subarray(w * ht), half: !!(flags & 0x80), jpeg: !!(flags & 0x100) }; // 0x80: halved, 0x100: HW JPEG decoded on server
  }
  for (let i = 0; i < 2; i++) {
    const len = h(8 + 3 * i);
    if (!len) continue;
    const [w, ht] = dims(h(6 + 3 * i));
    const d = take(len, `OSD${i}`);
    if (flags & (0x08 << i)) f.osd[i] = { w, h: ht, rgba: decodeRle(d, w * ht) };
    else if (len !== w * ht * 4) throw new Error(`KFRM: OSD${i} ${w}x${ht} does not match ${len} B of raw RGBA`);
    else f.osd[i] = { w, h: ht, rgba: d };
  }
  if (off !== buf.byteLength) throw new Error(`KFRM: ${buf.byteLength - off} B left after the body`);
  return f;
}

// Words: tag with bit 31 set = that many transparent pixels; else tag = count of literal RGBA words that follow.
export function decodeRle(src, npix) {
  if (src.byteLength % 4) throw new Error("KFRM RLE: length is not a whole number of words");
  const words = src.byteOffset % 4 ? new Uint32Array(src.slice().buffer) : new Uint32Array(src.buffer, src.byteOffset, src.byteLength / 4);
  const out = new Uint32Array(npix); // zero = transparent
  let i = 0, o = 0;
  while (i < words.length) {
    const tag = words[i++];
    const n = tag & 0x7fffffff;
    if (o + n > npix) throw new Error(`KFRM RLE: run of ${n} passes the ${npix}-pixel layer at ${o}`);
    if (!(tag & 0x80000000)) {
      if (i + n > words.length) throw new Error("KFRM RLE: literal run is cut off");
      out.set(words.subarray(i, i + n), o);
      i += n;
    }
    o += n;
  }
  if (o !== npix) throw new Error(`KFRM RLE: ${o} of ${npix} pixels`);
  return new Uint8Array(out.buffer);
}

// Encoder (demo source and tests). Pixels with alpha 0 become transparent runs.
export function encodeRle(rgba) {
  const px = new Uint32Array(rgba.buffer, rgba.byteOffset, rgba.byteLength / 4);
  const out = [];
  for (let i = 0; i < px.length;) {
    const clear = !(px[i] >>> 24);
    let j = i;
    while (j < px.length && !(px[j] >>> 24) === clear) j++;
    if (clear) out.push((0x80000000 | (j - i)) >>> 0);
    else { out.push(j - i); for (let k = i; k < j; k++) out.push(px[k]); }
    i = j;
  }
  return new Uint8Array(Uint32Array.from(out).buffer);
}

// Build a KFRM message the way the agent does. lv: {w, h, nv12}; osd[i]: {w, h, hash, active, data, rle} (data null = cache hit).
export function buildKfrm({ ticks = 0, guiMode = 0, lv = null, osd = [] }) { // lv.half sets 0x80, lv.jpeg sets 0x100
  const hdr = new Uint32Array(12);
  const parts = [];
  let flags = 0;
  if (lv) { flags |= 0x01 | (lv.half ? 0x80 : 0) | (lv.jpeg ? 0x100 : 0); hdr[4] = ((lv.h << 16) | lv.w) >>> 0; hdr[5] = lv.nv12.byteLength; parts.push(lv.nv12); }
  osd.forEach((o, i) => {
    if (!o) return;
    if (o.active) flags |= 0x20 << i;
    hdr[6 + 3 * i] = ((o.h << 16) | o.w) >>> 0;
    hdr[7 + 3 * i] = o.hash >>> 0;
    if (!o.data) return;
    flags |= (0x02 << i) | (o.rle ? 0x08 << i : 0);
    hdr[8 + 3 * i] = o.data.byteLength;
    parts.push(o.data);
  });
  hdr[0] = KFRM_MAGIC; hdr[1] = flags; hdr[2] = ticks >>> 0; hdr[3] = guiMode;
  const out = new Uint8Array(KFRM_HDR + parts.reduce((s, p) => s + p.byteLength, 0));
  out.set(new Uint8Array(hdr.buffer));
  let off = KFRM_HDR;
  for (const p of parts) { out.set(p, off); off += p.byteLength; }
  return out.buffer;
}
