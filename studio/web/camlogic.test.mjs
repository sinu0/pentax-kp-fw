// node --test studio/web/
import test from "node:test";
import assert from "node:assert/strict";
import { selectModel, changeBody, evLabel, validPresetName, createCameraMock } from "./camlogic.js";

const opts = { iso: ["AUTO", "100"], wb: ["AWB", "Color K1"], kelvin: [5000, 5100], ev: [-0.3, 0, 0.3] };

test("selectModel: known value, unknown value, Kelvin only with Color K1", () => {
  assert.deepEqual(selectModel({ iso: "100" }, opts, "iso"), { opts: [{ value: "AUTO", label: "AUTO" }, { value: "100", label: "100" }], value: "100", placeholder: "—", show: true, disabled: false });
  const u = selectModel({ iso: "6400" }, opts, "iso"); // set on the body, not in the list: shown, still switchable
  assert.equal(u.value, "");
  assert.equal(u.placeholder, "6400 (camera)");
  assert.ok(!u.disabled);
  assert.ok(selectModel({}, null, "drive").disabled);
  assert.equal(selectModel({ wb: "AWB" }, opts, "kelvin").show, false);
  assert.deepEqual(selectModel({ wb: "Color K1", kelvin: 5100 }, opts, "kelvin").opts[1], { value: "5100", label: "5100 K" });
  assert.equal(selectModel({ ev: 0 }, opts, "ev").value, "0");
  assert.deepEqual(selectModel({ ev: 0 }, opts, "ev").opts.map((o) => o.label), ["-0.3", "0.0", "+0.3"]);
});

test("changeBody keeps numbers numeric; labels and names", () => {
  assert.deepEqual(changeBody("ev", "-0.3"), { ev: -0.3 });
  assert.deepEqual(changeBody("kelvin", "5100"), { kelvin: 5100 });
  assert.deepEqual(changeBody("iso", "100"), { iso: "100" });
  assert.equal(evLabel(1), "+1.0");
  assert.ok(validPresetName("Studio flash 1") && !validPresetName("") && !validPresetName("../x") && !validPresetName(" x") && !validPresetName("x".repeat(41)));
});

test("demo mock: apply, refuse, presets and undo like the server", () => {
  const m = createCameraMock();
  assert.equal(m.api("/api/camera", {}).values.iso, "AUTO");
  assert.equal(m.api("/api/camera", { kelvin: 5200 }).ok, false); // not with AWB
  assert.equal(m.api("/api/camera", { iso: "123" }).ok, false);
  assert.equal(m.api("/api/camera", { shutter: "1/125" }).ok, false);
  const j = m.api("/api/camera", { wb: "Color K1", kelvin: 3200, drive: "Cont M" });
  assert.deepEqual([j.values.kelvin, j.values.drive, j.undo], [3200, "Cont M", 1]);
  assert.equal(m.api("/api/camera/presets/flash", {}).values.kelvin, 3200);
  assert.deepEqual(m.api("/api/camera/undo", {}).values, { iso: "AUTO", wb: "AWB", ev: 0, format: "JPEG", metering: "Multi", af: "AF.S", drive: "Single" });
  assert.equal(m.api("/api/camera/undo", {}).ok, false);
  assert.equal(m.api("/api/camera/presets/flash/load", {}).values.drive, "Cont M");
  assert.deepEqual(Object.keys(m.api("/api/camera/presets").presets), ["flash"]);
  assert.equal(m.api("/api/camera/presets/nope/load", {}).ok, false);
});
