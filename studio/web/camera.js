// Camera Control card: value selectors read back from the camera, Camera Presets and undo (studio/server/src/camctl.rs).
import { $, el, on, api, toast } from "./core.js";
import { CAM_FIELDS, selectModel, changeBody, validPresetName } from "./camlogic.js";

const card = $("#cam-card");
let options = null, values = null, busy = false, loaded = false;

function render(undo) {
  for (const [field] of CAM_FIELDS) {
    const sel = $(`#cam-${field}`), m = selectModel(values, options, field);
    sel.replaceChildren(...(m.value ? [] : [el("option", { value: "", textContent: m.placeholder, disabled: true })]), ...m.opts.map((o) => el("option", { value: o.value, textContent: o.label })));
    sel.value = m.value;
    sel.disabled = busy || m.disabled;
    sel.closest("label").hidden = !m.show;
  }
  $("#ev-minus").disabled = $("#ev-plus").disabled = $("#cam-ev").disabled || !$("#cam-ev").value;
  if (undo !== undefined) $("#cam-undo").disabled = !undo;
  card.setAttribute("aria-busy", String(busy));
}

async function refresh() {
  const j = await api("/api/camera", undefined, { quiet: true });
  if (!j) return (loaded = false);
  ({ options, values } = j);
  render(j.undo);
  const p = await api("/api/camera/presets", undefined, { quiet: true });
  if (!p) return;
  const names = Object.keys(p.presets);
  $("#cam-presets").replaceChildren(...(names.length ? names.map((n) => el("option", { value: n, textContent: n })) : [el("option", { value: "", textContent: "No presets", disabled: true, selected: true })]));
  $("#cam-load").disabled = !names.length;
}

// One call that changes the camera; the selectors stay disabled until it answers (keys may take seconds).
async function change(path, body) {
  if (busy) return null; // Undo, Load and EV -/+ stay clickable: a double click must not apply twice
  busy = true;
  render();
  const j = await api(path, body);
  busy = false;
  if (j?.values) values = j.values;
  render(j?.undo);
  if (!j) await refresh(); // show what the camera has after a failure
  return j;
}

// Metering, AF and drive reach the CC only through the camera's control panel: say so before the LCD blinks (owner took it for a fault).
const PUSHED = ["metering", "af", "drive"];
for (const [field] of CAM_FIELDS) $(`#cam-${field}`).addEventListener("change", (e) => {
  if (!e.target.value) return;
  if (PUSHED.includes(field)) toast("The camera opens and closes INFO once to take this setting", "ok", "cam-push");
  change("/api/camera", changeBody(field, e.target.value));
});
$("#cam-refresh").addEventListener("click", refresh);
// Exposure card EV -/+: the next EV comp value of this card's selector, the same camera call as choosing it there.
for (const [id, d] of [["#ev-minus", -1], ["#ev-plus", 1]]) $(id).addEventListener("click", () => {
  const sel = $("#cam-ev"), o = sel.options[sel.selectedIndex + d];
  if (sel.disabled || !sel.value || !o || o.disabled) return;
  sel.value = o.value;
  sel.dispatchEvent(new Event("change"));
});
$("#cam-undo").addEventListener("click", () => change("/api/camera/undo", {}));
$("#cam-load").addEventListener("click", async () => {
  const n = $("#cam-presets").value;
  if (n && (await change(`/api/camera/presets/${encodeURIComponent(n)}/load`, {}))) toast(`Preset ${n} applied`);
});
$("#cam-save").addEventListener("click", async () => {
  const n = $("#cam-name").value.trim();
  if (!validPresetName(n)) return toast("Preset name: 1-40 letters, digits, space, _ or -", "err");
  if (await api(`/api/camera/presets/${encodeURIComponent(n)}`, {})) {
    toast(`Preset ${n} saved`);
    await refresh();
    $("#cam-presets").value = n;
  }
});
// read once the camera answers, again after a reconnect (battery swap) and when the camera comes back to the status
// screen from its own menu, control panel or live view (a change made there); not during our own change (busy)
let lastMode = null;
on("state", (s) => {
  if (!s.connected) loaded = false;
  const back = s.gui_mode === 1 && lastMode !== null && ![1, 0, 4, 7, 259].includes(lastMode); // not after a shot (capture, review, wait)
  lastMode = s.gui_mode ?? lastMode;
  if (s.connected && (!loaded || back) && !busy) {
    loaded = true; // refresh() clears it when the read fails, so the next state retries
    refresh();
  }
});
