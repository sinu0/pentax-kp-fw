// node --test studio/web/
import test from "node:test";
import assert from "node:assert/strict";
import { exportBody, taskLine } from "./export-logic.js";

test("exportBody needs a criterion, clamps numbers and keeps options per kind", () => {
  assert.deepEqual(exportBody({ kind: "collect" }, true), { error: "Choose Pick, a star limit or a colour" });
  assert.deepEqual(exportBody({ kind: "collect", min_star: "3", color: "red" }, true), { body: { pick: false, min_star: 3, color: "red" } });
  assert.deepEqual(exportBody({ kind: "sheet", png: true }, false), { body: { pick: false, min_star: 0, png: true } });
  const p = exportBody({ kind: "proofs", pick: true, long_edge: "99999", quality: "", caption: "exif", watermark: "  (c) me " }, true).body;
  assert.deepEqual(p, { pick: true, min_star: 0, long_edge: 12000, quality: 85, caption: "exif", watermark: "(c) me" });
  assert.equal(exportBody({ kind: "collect", pick: true, color: "pink" }, true).body.color, undefined);
});

test("taskLine", () => {
  assert.equal(taskLine(null), "");
  assert.equal(taskLine({ kind: "proofs", state: "running", done: 3, total: 12, errors: [], outputs: [] }), "Proofs 3/12");
  assert.equal(taskLine({ kind: "sheet", state: "done", done: 5, total: 5, errors: ["x"], outputs: ["a", "b"] }), "Contact sheet done, 2 written (1 error)");
  assert.equal(taskLine({ kind: "collect", state: "cancelled", done: 1, total: 4, errors: [], outputs: [] }), "Selects cancelled");
});
