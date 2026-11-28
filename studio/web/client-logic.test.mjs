// node --test studio/web/*.test.mjs
import { test } from "node:test";
import assert from "node:assert/strict";
import { filterShots, applyAnn, patchForKey, stepIndex, cleanComment, badge, wsUrl, retryMs } from "./client-logic.js";

const shots = [
  { local: "session/A.JPG", ann: { rating: 4, pick: true, color: "red", comments: [] } },
  { local: "session/B.JPG", ann: { rating: 1, pick: false, color: null, comments: [] } },
  { local: "session/C.JPG" },
];

test("filterShots", () => {
  const names = (f) => filterShots(shots, f).map((s) => s.local.slice(8, 9)).join("");
  assert.deepEqual(["all", "noreject", "pick", "3", "color", "bogus"].map(names), ["ABC", "AC", "A", "A", "A", "ABC"]);
});

test("applyAnn replaces one shot's annotations", () => {
  const out = applyAnn(shots, "session/C.JPG", { rating: 2 });
  assert.deepEqual(out[2].ann, { rating: 2, pick: null, color: null, comments: [] });
  assert.equal(out[0], shots[0]);
  assert.deepEqual(applyAnn(shots, "session/Z.JPG", { rating: 2 }), shots);
});

test("patchForKey toggles like Studio", () => {
  const a = { rating: 3, pick: true, color: "green" };
  assert.deepEqual(patchForKey("3", a), { rating: 0 });
  assert.deepEqual(patchForKey("5", a), { rating: 5 });
  assert.deepEqual(patchForKey("0", a), { rating: 0 });
  assert.deepEqual(patchForKey("P", a), { pick: null });
  assert.deepEqual(patchForKey("x", a), { pick: false });
  assert.deepEqual(patchForKey("x", { pick: false }), { pick: null });
  assert.deepEqual(patchForKey("6", a), { color: "red" });
  assert.deepEqual(patchForKey("8", a), { color: null });
  assert.equal(patchForKey("a", a), null);
  assert.deepEqual(patchForKey("1", undefined), { rating: 1 });
});

test("helpers", () => {
  assert.deepEqual([stepIndex(0, -1, 3), stepIndex(2, 1, 3), stepIndex(-1, 1, 3), stepIndex(0, 1, 0)], [0, 2, 0, -1]);
  assert.equal(cleanComment("  hi "), "hi");
  assert.equal(cleanComment("   "), null);
  assert.equal(cleanComment("x".repeat(501)), null);
  assert.equal(badge({ rating: 2, pick: true }), "★★ ✓");
  assert.equal(badge({ pick: false }), "✕");
  assert.equal(badge(undefined), "");
  assert.equal(wsUrl({ protocol: "http:", host: "10.0.0.2:8732" }, "/client/ws"), "ws://10.0.0.2:8732/client/ws");
  assert.deepEqual([0, 1, 3, 9].map(retryMs), [1000, 2000, 8000, 10000]);
});
