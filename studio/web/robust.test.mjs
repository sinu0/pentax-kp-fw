// node --test studio/web/robust.test.mjs
// Parsers that document "throws Error on bad input" must throw only that (never a TypeError from bad indexing) and fast;
// parsers that return objects must not throw. Truncations, byte flips and seeded random input.
import test from "node:test";
import assert from "node:assert/strict";
import { parseKfrm, decodeRle, encodeRle, buildKfrm } from "./kfrm.js";
import { parseAvi } from "./avi.js";
import { parseCube } from "./logic.js";
import { exportBody } from "./export-logic.js";

let seed = 12345;
const rnd = () => (seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 2 ** 32;
const rbytes = (n) => Uint8Array.from({ length: n }, () => (rnd() * 256) | 0);

// Calls f on truncations, flips, and random/damaged inputs; a plain Error is fine, a TypeError/RangeError from our own indexing is not.
function fuzz(sample, f) {
  const call = (u8) => {
    try { f(u8.buffer.slice(u8.byteOffset, u8.byteOffset + u8.byteLength)); }
    catch (e) { assert.ok(e instanceof Error && e.constructor === Error, `${e?.constructor?.name}: ${e?.message} (len ${u8.length})`); }
  };
  for (let n = 0; n <= sample.length; n++) call(sample.subarray(0, n));
  if (sample.length <= 4096) for (let i = 0; i < sample.length; i++) for (const x of [1, 0x80, 0xff]) { const b = sample.slice(); b[i] ^= x; call(b); }
  for (let k = 0; k < 3000; k++) {
    let b;
    if (k % 3 === 0) { b = rbytes((rnd() * 400) | 0); b.set(sample.subarray(0, Math.min(b.length, (rnd() * sample.length) | 0))); }
    else if (k % 3 === 1) { b = sample.slice(); for (let j = 0; j < 4; j++) b[(rnd() * b.length) | 0] = (rnd() * 256) | 0; }
    else b = rbytes((rnd() * 400) | 0);
    call(b);
  }
}

test("parseKfrm and decodeRle never fail but with an Error", () => {
  const rgba = new Uint8Array(Uint32Array.from([0, 0, 0xff0000ff, 0]).buffer);
  const rle = encodeRle(rgba);
  const sample = new Uint8Array(buildKfrm({
    lv: { w: 4, h: 4, nv12: new Uint8Array(24) },
    osd: [{ w: 2, h: 2, hash: 1, active: true, data: rle, rle: true }, { w: 2, h: 2, hash: 2, active: true, data: rgba }],
  }));
  assert.ok(parseKfrm(sample.buffer.slice(0)).osd[0]);
  fuzz(sample, (b) => parseKfrm(b));
  fuzz(rle, (b) => decodeRle(new Uint8Array(b), 4));
  // header words that claim huge layers must fail fast (not allocate a few GB and hang)
  const t = Date.now();
  for (const [w, h] of [[65535, 65535], [65534, 65534], [0, 5], [1, 0]]) {
    const dv = new DataView(sample.slice().buffer);
    dv.setUint32(6 * 4, ((h << 16) | w) >>> 0, true);
    try { parseKfrm(dv.buffer); } catch (e) { assert.ok(e instanceof Error); }
  }
  assert.ok(Date.now() - t < 1000, "a huge declared OSD must not stall");
});

test("parseAvi never fails but with an Error", () => {
  const le = (n) => [n & 255, (n >> 8) & 255, (n >> 16) & 255, (n >>> 24) & 255];
  const tag = (s) => [...s].map((c) => c.charCodeAt(0));
  const chunk = (id, d) => [...tag(id), ...le(d.length), ...d, ...(d.length & 1 ? [0] : [])];
  const list = (ty, d) => [...tag("LIST"), ...le(4 + d.length), ...tag(ty), ...d];
  const avih = new Array(56).fill(0); avih.splice(0, 4, ...le(33333)); avih.splice(32, 8, ...le(640), ...le(480));
  const strh = new Array(56).fill(0); strh.splice(0, 4, ...tag("vids")); strh.splice(20, 8, ...le(1000), ...le(30000));
  const body = [...tag("AVI "), ...list("hdrl", [...chunk("avih", avih), ...list("strl", chunk("strh", strh))]), ...list("movi", [...chunk("00dc", [0xff, 0xd8, 1, 0xff, 0xd9]), ...chunk("00dc", [0xff, 0xd8, 0xff, 0xd9])])];
  const sample = new Uint8Array([...tag("RIFF"), ...le(body.length), ...body]);
  assert.equal(parseAvi(sample.buffer.slice(0)).frames.length, 2);
  fuzz(sample, (b) => parseAvi(b));
  // a LIST chain nested as deep as the file allows
  const deep = new Uint8Array([...tag("RIFF"), ...le(4), ...tag("AVI "), ...Array.from({ length: 300 }, () => [...tag("LIST"), ...le(0xffffffff), ...tag("xxxx")]).flat()]);
  try { parseAvi(deep.buffer); } catch (e) { assert.ok(e instanceof Error); }
});

test("parseCube throws only Error", () => {
  const sample = ["TITLE \"t\"", "LUT_3D_SIZE 2", ...Array.from({ length: 8 }, (_, i) => `${i & 1} ${(i >> 1) & 1} ${i >> 2}`)].join("\n");
  assert.equal(parseCube(sample).size, 2);
  const enc = new TextEncoder(), dec = new TextDecoder();
  fuzz(enc.encode(sample), (b) => parseCube(dec.decode(b)));
  for (const s of ["LUT_3D_SIZE 1e9", "LUT_3D_SIZE 129", "LUT_3D_SIZE", "DOMAIN_MIN", "1 2", "TITLE", "-", "LUT_3D_SIZE 2\nDOMAIN_MAX 0 0 0"]) {
    try { parseCube(s); } catch (e) { assert.ok(e instanceof Error); }
  }
});

test("exportBody takes any form values without throwing", () => {
  const vals = [undefined, null, "", "x", "red", NaN, Infinity, -1, 1e99, 3.5, "7", [], {}, true, 0];
  for (const kind of ["proofs", "sheet", "collect", undefined, 5])
    for (const a of vals) for (const b of vals) for (const need of [true, false]) {
      const r = exportBody({ kind, pick: a, min_star: b, color: a, long_edge: b, quality: a, caption: b, watermark: a, png: b }, need);
      assert.ok(r.error || r.body);
    }
});
