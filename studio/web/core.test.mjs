// node --test studio/web/*.test.mjs
import { test } from "node:test";
import assert from "node:assert/strict";

// core.js touches the DOM at load (log panel, toast): a stub that answers everything is enough here.
const dom = () => new Proxy(function () {}, { get: (_, k) => (k === Symbol.toPrimitive ? () => "" : dom()), apply: () => dom() });
globalThis.document = dom();
globalThis.localStorage = { getItem: () => null, setItem() {} };
const { rate, S } = await import("./core.js");

test("rate(): calls for one photo run one at a time, each builds its body after the previous one", async () => {
  const calls = [];
  let open = 0, maxOpen = 0;
  S.demo = {
    api: async (path, body) => {
      if (path === "/api/download") return { ok: true, local: "s/A.JPG" };
      open++;
      maxOpen = Math.max(maxOpen, open);
      calls.push(body);
      await new Promise((r) => setTimeout(r, 10));
      open--;
      return { ok: true };
    },
  };
  const [a, b] = await Promise.all([rate("C:\\A.JPG", { pick: true }), rate("C:\\A.JPG", { rating: 4 })]);
  assert.deepEqual([a, b, maxOpen], [true, true, 1]);
  assert.deepEqual([calls[1].pick, calls[1].rating], [true, 4]); // the pick of the first call is not sent over as null
});
