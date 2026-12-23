// Dev tab, Mods card: the runtime mods as PATCHER.KPHB holds them on the camera, over the agent's `mod` command.
// A switch or a new value takes at once in RAM; "Save" writes MODS.INI, which only counts at the next start.
import { $, el, on, apiRaw } from "./core.js";
import { parseMods, modStateText } from "./logic.js";

let busy = false, last = [];
async function mod(args = "") {
  if (busy) return;
  busy = $("#mods").inert = true;
  $("#mods").setAttribute("aria-busy", "true");
  const j = await apiRaw("/api/cmd", { lines: [`mod ${args}`.trim()] });
  busy = $("#mods").inert = false;
  $("#mods").removeAttribute("aria-busy");
  const r = j.ok === false ? { ok: false, msg: j.error, mods: [] } : parseMods(j.out ?? "");
  $("#mods-msg").textContent = r.msg || (r.mods.some((m) => m.state === "restart") ? "Save, then switch the camera off and on for the ones that need a restart." : "");
  $("#mods-msg").classList.toggle("err", !r.ok);
  if (r.mods.length) last = r.mods;
  render(last); // no answer: back to what the camera said last, not what was clicked
  return r;
}

function render(mods) {
  $("#mods").replaceChildren(...mods.map((m) => {
    const lines = m.key === "patch32"; // hand-written patch32= lines: off only
    const value = m.options.length
      ? el("select", { ariaLabel: `${m.label} value` }, ...m.options.map((o) => el("option", { value: o.value, textContent: o.text })))
      : el("input", { type: "number", min: m.min, max: m.max, step: m.step, ariaLabel: `${m.label} value`, hidden: m.min === m.max });
    if (m.options.length && !m.options.some((o) => o.value === m.value)) value.append(el("option", { value: m.value, textContent: m.value }));
    value.value = m.value;
    const box = el("input", { type: "checkbox", checked: m.want, disabled: lines && !m.want });
    const send = () => mod(`${m.key} ${box.checked ? value.value : "off"}`);
    box.onchange = send;
    value.onchange = () => { if (box.checked) send(); };
    return el("li", { className: `mod-${m.state}`, title: m.key }, el("label", {}, box, ` ${m.label}`), value, el("span", { className: "small", textContent: modStateText(m) }));
  }));
}

$("#mods-reload").onclick = () => mod();
$("#mods-off").onclick = () => mod("off");
$("#mods-save").onclick = async () => { if ((await mod("save"))?.ok) $("#mods-msg").textContent = "Saved for the next start."; };
let opened = false;
on("tab", async (e) => {
  if (e.tab !== "dev" || opened) return;
  opened = true;
  opened = !!(await mod())?.ok;
});
