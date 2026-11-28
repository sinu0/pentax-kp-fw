import { test } from "node:test";
import assert from "node:assert/strict";
import { gridMeans, evGrid, evClass, fmtEv } from "./addons-logic.js";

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
