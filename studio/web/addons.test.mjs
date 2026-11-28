import { test } from "node:test";
import assert from "node:assert/strict";
import { gridMeans, evGrid, evClass, fmtEv, scanKey, SCAN_IDLE, skuFrom, timerStep } from "./addons-logic.js";

test("scanKey needs fast keys and Enter; a slow typist never yields a code", () => {
  const run = (keys, dt) => { let st = SCAN_IDLE, t = 1000, out = []; for (const k of keys) { const r = scanKey(st, k, (t += dt)); st = r.st; if (r.code) out.push(r.code); } return out; };
  assert.deepEqual(run([..."SKU-123", "Enter"], 10), ["SKU-123"]);
  assert.deepEqual(run([..."SKU-123", "Enter"], 300), []);
  assert.deepEqual(run(["a", "b", "Enter"], 10), [], "too short");
  assert.deepEqual(run([..."AB1", "Shift", ..."CD", "Enter"], 10), ["AB1CD"], "modifier keys are ignored");
});
test("skuFrom applies safeName", () => {
  assert.deepEqual(["  A-1_b.2 ", "a/b", "..", "raw", "", null].map(skuFrom), ["A-1_b.2", null, null, null, null, null]);
});

test("gridMeans averages each cell", () => {
  const y = new Uint8Array(16).map((_, i) => ((i % 4) < 2 ? 10 : 200)); // 4x4: left half 10, right half 200
  assert.deepEqual(gridMeans(y, 4, 4, 2, 2), [10, 200, 10, 200]);
});
test("evGrid is 0 for a flat field and -1 EV for half the linear light", () => {
  assert.deepEqual(evGrid([100, 100, 100, 100]).map((e) => Math.round(e * 100)), [0, 0, 0, 0]);
  const v = 255 * 0.5 ** (1 / 2.2);
  const e = evGrid([255, 255, 255, v, 255]);
  assert.ok(Math.abs(e[3] + 1) < 0.01 && e[0] === 0);
  assert.ok(Math.abs(evGrid([255, v], 1)[0] - 1) < 0.01, "reference cell");
});
test("evClass bands and fmtEv", () => {
  assert.deepEqual([0, 0.33, -0.5, 0.9, -1.2].map(evClass), [0, 0, 1, 2, 3]);
  assert.deepEqual([0, 0.34, -1.26].map(fmtEv), ["0", "+0.3", "−1.3"]);
});

test("timerStep counts down and fires at 0", () => {
  assert.deepEqual(timerStep(3), { left: 2, fire: false, cue: "tick" });
  assert.deepEqual(timerStep(1), { left: 0, fire: true, cue: null });
});
