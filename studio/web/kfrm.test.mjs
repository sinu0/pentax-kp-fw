// node --test studio/web/kfrm.test.mjs
import test from "node:test";
import assert from "node:assert/strict";
import { parseKfrm, decodeRle, encodeRle, buildKfrm, KFRM_MAGIC } from "./kfrm.js";

const rgba = (...px) => new Uint8Array(Uint32Array.from(px).buffer); // 0xAABBGGRR words

test("RLE decodes hand-written words per the spec", () => {
  const words = Uint32Array.from([0x80000002, 2, 0xff0000ff, 0x80112233, 0x80000001]);
  const out = new Uint32Array(decodeRle(new Uint8Array(words.buffer), 5).buffer);
  assert.deepEqual([...out], [0, 0, 0xff0000ff, 0x80112233, 0]);
});

test("RLE round trip, runs at both ends", () => {
  const src = rgba(0, 0, 0xff00ff00, 0x01020304, 0, 0xffffffff, 0, 0);
  assert.deepEqual(decodeRle(encodeRle(src), 8), src);
  const opaque = rgba(0xff000001, 0xff000002);
  assert.deepEqual(decodeRle(encodeRle(opaque), 2), opaque);
});

test("RLE refuses overflow, truncation and short layers", () => {
  const w = (...x) => new Uint8Array(Uint32Array.from(x).buffer);
  assert.throws(() => decodeRle(w(0x80000005), 4), /passes/);
  assert.throws(() => decodeRle(w(3, 1, 2), 3), /cut off/);
  assert.throws(() => decodeRle(w(0x80000002), 4), /2 of 4/);
});

test("KFRM parse: LV planes, raw OSD0, RLE OSD1 after an odd-length LV", () => {
  const nv12 = Uint8Array.from({ length: 6 }, (_, i) => i + 1); // 2x2: 4 Y + 2 UV, leaves OSD1 misaligned
  const osd0 = rgba(0xff0000ff, 0, 0, 0x80ffffff);
  const osd1 = rgba(0, 0, 0, 0xff00ff00);
  const buf = buildKfrm({
    ticks: 1234, guiMode: 3, lv: { w: 2, h: 2, nv12 },
    osd: [{ w: 2, h: 2, hash: 7, active: true, data: osd0 }, { w: 2, h: 2, hash: 9, active: true, data: encodeRle(osd1), rle: true }],
  });
  assert.equal(new DataView(buf).getUint32(0, true), KFRM_MAGIC);
  const f = parseKfrm(buf);
  assert.equal(f.flags, 0x01 | 0x02 | 0x04 | 0x10 | 0x20 | 0x40);
  assert.equal(f.ticks, 1234);
  assert.equal(f.guiMode, 3);
  assert.deepEqual([...f.lv.y], [1, 2, 3, 4]);
  assert.deepEqual([...f.lv.uv], [5, 6]);
  assert.deepEqual(f.osd[0].rgba, osd0);
  assert.deepEqual(f.osd[1].rgba, osd1);
  assert.deepEqual(f.osdHash, [7, 9]);
});

test("KFRM parse: half size LV (flags_out 0x80) and HW JPEG LV (flags_out 0x100)", () => {
  const nv12 = Uint8Array.from({ length: 360 * 240 * 1.5 }, (_, i) => i & 0xff);
  const f = parseKfrm(buildKfrm({ lv: { w: 360, h: 240, nv12, half: true } }));
  assert.equal(f.flags & 0x81, 0x81);
  assert.deepEqual([f.lv.w, f.lv.h, f.lv.half, f.lv.jpeg, f.lv.y.length, f.lv.uv.length], [360, 240, true, false, 86400, 43200]);
  const j = parseKfrm(buildKfrm({ lv: { w: 2, h: 2, nv12: new Uint8Array(6), jpeg: true } }));
  assert.equal(j.flags & 0x101, 0x101);
  assert.deepEqual([j.lv.half, j.lv.jpeg], [false, true]);
  assert.equal(parseKfrm(buildKfrm({ lv: { w: 2, h: 2, nv12: new Uint8Array(6) } })).lv.half, false);
});

test("KFRM parse: OSD cache hit sends no body but keeps the active bit", () => {
  const f = parseKfrm(buildKfrm({ osd: [{ w: 720, h: 480, hash: 5, active: true, data: null }, null] }));
  assert.equal(f.lv, null);
  assert.deepEqual(f.osd, [null, null]);
  assert.deepEqual(f.osdActive, [true, false]);
});

test("KFRM parse refuses bad input", () => {
  assert.throws(() => parseKfrm(new ArrayBuffer(10)), /shorter/);
  assert.throws(() => parseKfrm(new ArrayBuffer(48)), /magic/);
  const good = buildKfrm({ lv: { w: 2, h: 2, nv12: new Uint8Array(6) } });
  assert.throws(() => parseKfrm(good.slice(0, 50)), /past the end/);
  const bad = good.slice(0);
  new DataView(bad).setUint32(16, (4 << 16) | 2, true); // lv_wh 2x4 with 6 B of NV12
  assert.throws(() => parseKfrm(bad), /does not match/);
  assert.throws(() => parseKfrm(buildKfrm({ lv: { w: 2, h: 2, nv12: new Uint8Array(6) } }).transfer(60)), /left after/);
  assert.throws(() => parseKfrm(buildKfrm({ osd: [{ w: 2, h: 1, hash: 1, active: true, data: new Uint8Array(4) }] })), /raw RGBA/);
});
