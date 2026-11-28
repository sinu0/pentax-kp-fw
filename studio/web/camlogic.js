// Camera Control panel: pure logic (no DOM) for camera.js, the demo and camlogic.test.mjs.
// Server side: studio/server/src/camctl.rs (GET/POST /api/camera, /api/camera/undo, /api/camera/presets).

export const CAM_FIELDS = [
  ["iso", "ISO"], ["wb", "White balance"], ["kelvin", "Kelvin"], ["ev", "EV comp"],
  ["format", "File format"], ["metering", "Metering"], ["af", "AF mode"], ["drive", "Drive"],
];

export const evLabel = (v) => (v > 0 ? "+" : "") + Number(v).toFixed(1);

// One <select>: its options, the selected value ("" = unknown, shown as "—") and whether it can be used.
export function selectModel(values, options, field) {
  const list = options?.[field] ?? [];
  const show = field !== "kelvin" || values?.wb === "Color K1"; // the Kelvin value belongs to WB "Color K1"
  const cur = values?.[field];
  const opts = list.map((v) => ({ value: String(v), label: field === "ev" ? evLabel(v) : field === "kelvin" ? `${v} K` : String(v) }));
  const known = cur !== undefined && cur !== null && list.some((v) => String(v) === String(cur));
  // A value set on the body that is not in the list (Interval drive, a mired Kelvin step, ISO off the 0x174 step)
  // shows as itself and the select stays usable, so Studio can switch back to a known value.
  const placeholder = known || cur === undefined || cur === null || cur === "" ? "—" : `${cur} (camera)`;
  return { opts, value: known ? String(cur) : "", placeholder, show, disabled: !list.length };
}

// The request body for one changed select: numbers stay numbers.
export function changeBody(field, value) {
  return { [field]: field === "ev" || field === "kelvin" ? Number(value) : value };
}

export const validPresetName = (n) => /^[A-Za-z0-9_-][A-Za-z0-9 _-]{0,39}$/.test(n);

// --demo in the browser: the same answers as the server, from memory.
export function createCameraMock() {
  const options = {
    iso: ["AUTO", "100", "200", "400", "800", "1600", "3200", "6400", "12800", "25600", "51200", "102400", "204800", "409600", "819200"],
    wb: ["AWB", "Multi-AWB", "Daylight", "Shade", "Cloudy", "Fl D", "Fl N", "Fl W", "Fl L", "Tungsten", "CTE", "Manual 1", "Color K1"],
    kelvin: Array.from({ length: 76 }, (_, i) => 2500 + i * 100),
    ev: Array.from({ length: 31 }, (_, i) => Math.round(((i - 15) / 3) * 10) / 10),
    format: ["JPEG", "PEF", "DNG", "PEF+JPEG", "DNG+JPEG"],
    metering: ["Multi", "Center", "Spot"],
    af: ["AF.S", "AF.C", "AF.A"],
    drive: ["Single", "Cont H", "Cont M", "Cont L", "Timer 12s", "Timer 2s"],
  };
  let values = { iso: "AUTO", wb: "AWB", ev: 0, format: "JPEG", metering: "Multi", af: "AF.S", drive: "Single" };
  let kelvin = 5000;
  const undo = [], presets = {};
  const shown = () => ({ ...values, ...(values.wb === "Color K1" ? { kelvin } : {}) });
  const fail = (error) => ({ ok: false, error });
  function apply(want) {
    for (const [k, v] of Object.entries(want)) {
      if (!(k in options)) return fail(`camera: bad values: unknown field ${k}`);
      if (!options[k].some((o) => String(o) === String(v))) return fail(`camera: ${k}: not ${JSON.stringify(v)}`);
    }
    if ("kelvin" in want && (want.wb ?? values.wb) !== "Color K1") return fail('camera: kelvin: only with wb "Color K1"');
    const { kelvin: k, ...rest } = want;
    values = { ...values, ...rest };
    if (k !== undefined) kelvin = Number(k);
    return null;
  }
  return {
    api(route, body, method) {
      if (route === "/api/camera" && !method && (body === undefined || !Object.keys(body ?? {}).length)) {
        return { ok: true, values: shown(), options, undo: undo.length, readonly: { lv_exposure_sim: "fw 1.31 has no exposure-simulation setting" } };
      }
      if (route === "/api/camera") {
        const before = shown(), e = apply(body);
        if (e) return e;
        undo.push(before);
        return { ok: true, values: shown(), undo: undo.length };
      }
      if (route === "/api/camera/undo") {
        if (!undo.length) return fail("camera: nothing to undo");
        apply(undo.pop());
        return { ok: true, values: shown(), undo: undo.length };
      }
      if (route === "/api/camera/presets") return { ok: true, presets };
      const m = route.match(/^\/api\/camera\/presets\/([^/]+)(\/load)?$/);
      if (m) {
        const name = decodeURIComponent(m[1]);
        if (!validPresetName(name)) return fail("preset name: 1..40 of A-Z a-z 0-9 space _ -");
        if (!m[2]) return { ok: true, name, values: (presets[name] = Object.keys(body ?? {}).length ? body : shown()) };
        if (!presets[name]) return fail(`preset: no "${name}"`);
        const before = shown(), e = apply(presets[name]);
        if (e) return e;
        undo.push(before);
        return { ok: true, values: shown(), undo: undo.length };
      }
      return fail(`${route} is not in the demo`);
    },
  };
}
