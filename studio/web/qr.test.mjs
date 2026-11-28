// node --test studio/web/*.test.mjs
import { test } from "node:test";
import assert from "node:assert/strict";
import { qrMatrix, qrSvg } from "./qr.js";

// `qrencode -l M -8 -m 0 -t ASCII <text>` (libqrencode 4), rows as hex, MSB = left module. libqrencode scores
// masks differently from the reference penalty, so the vectors are compared with its mask forced.
const VECTORS = [
  ["http://192.168.1.20:8732/client", 6, ["feb74bf8", "82d77208", "bad60ae8", "ba7362e8", "bab55ae8", "82662208", "feaaabf8", "004a3800", "9fbfecb8", "91427cb0", "532a08a0", "a5335188", "96b60608", "f9d82ed8", "52837468", "a8b68b28", "76790500", "f88831f0", "fb76d908", "ec15aae0", "e6fcdff0", "0084f8c0", "febd7ac0", "82d44890", "ba951f80", "baebb170", "ba498898", "824503a8", "fea80940"]],
  // version 7: two EC blocks of each length and the version information blocks
  ["http://[fe80::1234:5678:9abc:def0]:8732/client?x=" + "y".repeat(60), 6, ["febc8c2f4bf8", "82878c8d5208", "ba8afa24d2e8", "ba697419dae8", "bae68fc3bae8", "82346880c208", "feaaaaaaabf8", "0020e8b84000", "9f942f9e54b8", "c402e8a7fa70", "9f5fc85869d8", "fd85df3cd360", "c2afb03a9690", "b13f0136cf00", "c7ef0bbc4360", "1d337b930978", "f35eb9629600", "48bc085eedd8", "369dc2910128", "d581edfe25e8", "bfd8ef8a3fd8", "a8ce48bbf8e0", "daa78ae82af8", "f89358d5f8b0", "7fbc9fdaaf88", "ed5da2668a30", "562e752d9120", "34305e883478", "569761ebb4b0", "c52f45437ed8", "67f5f48147a8", "b5fc5cda3c68", "77d27b892058", "4d94d4fafd90", "0bebc258b238", "797640f19630", "9bb3efd8bf90", "00d30886d8f0", "fe8f4ad59aa0", "82af38f118e8", "babf0fd3cf98", "baf374932308", "ba5157190aa8", "825131417b38", "febe239e6340"]],
];

const hexRows = (m) => m.map((r) => {
  const bits = r.map((d) => (d ? "1" : "0")).join("");
  const pad = bits + "0".repeat((4 - (bits.length % 4)) % 4);
  return BigInt("0b" + pad).toString(16).padStart(pad.length / 4, "0");
});

test("qrMatrix matches libqrencode", () => {
  for (const [text, mask, rows] of VECTORS) assert.deepEqual(hexRows(qrMatrix(text, mask)), rows, text);
});

test("qrMatrix picks a mask, sizes by length, refuses too long", () => {
  const m = qrMatrix("http://192.168.1.20:8732/client");
  assert.equal(m.length, 29); // version 3
  assert.ok([...Array(8).keys()].some((k) => JSON.stringify(qrMatrix("http://192.168.1.20:8732/client", k)) === JSON.stringify(m)));
  assert.equal(qrMatrix("a").length, 21);
  assert.equal(qrMatrix("k".repeat(213)).length, 57); // version 10
  assert.throws(() => qrMatrix("k".repeat(214)));
  assert.match(qrSvg("a"), /^<svg [^>]*viewBox="0 0 29 29"/);
});
