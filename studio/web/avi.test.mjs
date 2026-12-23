// node --test studio/web/*.test.mjs
import { test } from "node:test";
import assert from "node:assert/strict";
import { parseAvi, isVideo, wavParts } from "./avi.js";

const le = (n) => [n & 255, (n >> 8) & 255, (n >> 16) & 255, (n >>> 24) & 255];
const tag = (s) => [...s].map((c) => c.charCodeAt(0));
const chunk = (id, data) => [...tag(id), ...le(data.length), ...data, ...(data.length & 1 ? [0] : [])];
const list = (type, data, size = 4 + data.length) => [...tag("LIST"), ...le(size), ...tag(type), ...data];

const FMT = [1, 0, 2, 0, ...le(48000), ...le(192000), 4, 0, 16, 0];
// the recorder's layout: hdrl (avih, strl/strh), JUNK, movi with odd-sized frames, idx1
function avi({ frames, rate = 60000, scale = 1000, moviSize, idx = true, vprp, sound }) {
  const avih = new Array(56).fill(0);
  avih.splice(0, 4, ...le(Math.round(1e9 / rate)));
  avih.splice(32, 8, ...le(640), ...le(368));
  const strh = new Array(56).fill(0);
  strh.splice(0, 4, ...tag("vids"));
  strh.splice(20, 8, ...le(scale), ...le(rate));
  const props = vprp ? chunk("vprp", [...new Array(20).fill(0), vprp[1] & 255, vprp[1] >> 8, vprp[0] & 255, vprp[0] >> 8, ...new Array(44).fill(0)]) : [];
  const hdrl = list("hdrl", [...chunk("avih", avih), ...list("strl", [...chunk("strh", strh), ...props]), ...(sound ? list("strl", [...chunk("strh", [...tag("auds"), ...new Array(52).fill(0)]), ...chunk("strf", FMT)]) : [])]);
  const movi = list("movi", frames.flatMap((f, i) => [...(sound?.[i] ? chunk("01wb", sound[i]) : []), ...chunk("00dc", f)]), moviSize);
  const body = [...tag("AVI "), ...hdrl, ...chunk("JUNK", new Array(30).fill(0)), ...movi, ...(idx ? chunk("idx1", new Array(16 * frames.length).fill(0)) : [])];
  return new Uint8Array([...tag("RIFF"), ...le(body.length), ...body]).buffer;
}
const F = [[0xff, 0xd8, 1, 0xff, 0xd9], [0xff, 0xd8, 0xff, 0xd9], [0xff, 0xd8, 2, 3, 0xff, 0xd9]]; // 5, 4 and 6 bytes

test("parseAvi: fps, size and frame chunks (odd lengths padded)", () => {
  const b = avi({ frames: F });
  const a = parseAvi(b);
  assert.equal(a.fps, 60);
  assert.deepEqual([a.w, a.h, a.frames.length], [640, 368, 3]);
  const u8 = new Uint8Array(b);
  assert.deepEqual(a.frames.map((f) => [...u8.subarray(f.o, f.o + f.n)]), F);
});

test("parseAvi: no idx1 and movi size 0 (a clip cut short) still gives the frames; fractional fps", () => {
  const a = parseAvi(avi({ frames: F, moviSize: 0, idx: false, rate: 29970 }));
  assert.equal(a.frames.length, 3);
  assert.ok(Math.abs(a.fps - 29.97) < 1e-9);
});

test("parseAvi: refuses other files and files without frames; a half chunk is dropped", () => {
  assert.throws(() => parseAvi(new Uint8Array(40).buffer), /not an AVI/);
  assert.throws(() => parseAvi(avi({ frames: [] })), /no video frames/);
  const b = avi({ frames: F, idx: false });
  assert.equal(parseAvi(b.slice(0, b.byteLength - 3)).frames.length, 2);
});

test("parseAvi: an empty chunk (a sensor frame the recorder missed) repeats the frame before it", () => {
  const f = parseAvi(avi({ frames: [F[0], [], F[1]] })).frames;
  assert.equal(f.length, 3);
  assert.deepEqual(f[1], f[0]);
});

test("parseAvi: display aspect from vprp (x in the high word), none without it", () => {
  assert.equal(parseAvi(avi({ frames: F, vprp: [3, 2] })).aspect, 1.5);
  assert.equal(parseAvi(avi({ frames: F })).aspect, 0);
});

test("wavParts: the PCM chunks between the frames become one WAV; none without a sound stream", async () => {
  const b = avi({ frames: F, sound: [null, [1, 2, 3, 4], [5, 6, 7, 8, 9, 10, 11, 12]] }), a = parseAvi(b);
  assert.equal(a.frames.length, 3);
  assert.equal(a.fps, 60); // the sound stream's rate is not the picture's
  const w = new Uint8Array(await new Blob(wavParts(b, a)).arrayBuffer());
  assert.deepEqual([...w], [...tag("RIFF"), ...le(48), ...tag("WAVEfmt "), ...le(16), ...FMT, ...tag("data"), ...le(12), 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]);
  const m = avi({ frames: F });
  assert.equal(wavParts(m, parseAvi(m)), null);
});

test("isVideo", () => {
  assert.deepEqual(["MJP_0001.AVI", "a.mov", "IMGP1.JPG", "a.avi.jpg"].map(isVideo), [true, true, false, false]);
});
