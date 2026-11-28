// node --test studio/web/
import test from "node:test";
import assert from "node:assert/strict";
import { helpRows, mergePrefs, retryDelayMs, isRiskyCmd } from "./logic.js";

test("helpRows groups by scope, uppercases keys, drops duplicates", () => {
  const r = helpRows([{ scope: "Studio", keys: "p", desc: "Peak" }, { scope: "Studio", keys: ["a", "s"], desc: "AF" }, { scope: "Studio", keys: "p", desc: "Peak" }, { scope: "All", keys: "?", desc: "Help" }]);
  assert.deepEqual(r, [{ scope: "Studio", rows: [{ keys: "P", desc: "Peak" }, { keys: "A / S", desc: "AF" }] }, { scope: "All", rows: [{ keys: "?", desc: "Help" }] }]);
});
test("mergePrefs keeps valid saved values and falls back to defaults", () => {
  const d = { tab: "studio", tools: { peak: false, zebra: false }, n: 1 };
  assert.deepEqual(mergePrefs(d, { tab: "gallery", tools: { peak: true, zebra: "x", junk: 1 }, n: null, extra: 1 }), { tab: "gallery", tools: { peak: true, zebra: false }, n: 1 });
  assert.deepEqual(mergePrefs(d, null), d);
  assert.deepEqual(mergePrefs(d, "garbage"), d);
});
test("retryDelayMs backs off to 10 s; isRiskyCmd spots writes", () => {
  assert.deepEqual([0, 1, 2, 3, 9].map(retryDelayMs), [2000, 4000, 8000, 10000, 10000]);
  assert.ok(isRiskyCmd("rm C:\\A.TXT") && isRiskyCmd("shell dd if=x") && !isRiskyCmd("ls C:\\") && !isRiskyCmd("shell cat /proc/version"));
});
