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

test("every Studio key is unique, has a <kbd> on its control, and is listed in the ? help", async () => {
  const { readFileSync } = await import("node:fs");
  const src = readFileSync(new URL("./app.js", import.meta.url), "utf8"), html = readFileSync(new URL("./index.html", import.meta.url), "utf8");
  const rows = [...src.slice(src.indexOf("const KEYS = [")).split("const keyBtn")[0].matchAll(/\["(.)", ("[^"]*"|'[^']*'), "([^"]*)"\]/g)].map((m) => [m[1], m[2].slice(1, -1), m[3]]);
  assert.ok(rows.length > 25);
  const keys = rows.map((r) => r[0]);
  assert.deepEqual(keys.filter((k, i) => keys.indexOf(k) !== i), [], "duplicate key");
  assert.ok(src.includes('registerKeys("Studio", KEYS.map('), "help is built from KEYS");
  for (const [k, sel, desc] of rows) {
    assert.ok(desc.length > 3, `${k} has a help text`);
    const id = sel.match(/^#([\w-]+)$/)?.[1];
    if (id) assert.match(html, new RegExp(`id="${id}"[^>]*aria-keyshortcuts="${k}"`, "i"), `${sel} shows key ${k}`);
  }
});

test("rail toggles: an aids setter never returns a value that vetoes the toggle (Grid stuck off, review #13)", async () => {
  const { readFileSync } = await import("node:fs");
  const app = readFileSync(new URL("./app.js", import.meta.url), "utf8"), fr = readFileSync(new URL("./framing.js", import.meta.url), "utf8");
  const used = [...app.matchAll(/toggle\("#t-\w+", \(on\) => aids\.(set\w+)\(on\)\)/g)].map((m) => m[1]);
  assert.ok(used.includes("setGrid"));
  for (const name of used) assert.match(fr, new RegExp(`${name}: \\(on\\) => \\{`), `${name} is block-bodied: toggle() reads a false return as "do not press"`);
});
