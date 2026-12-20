// Dev tab: log filter/pause, shell and raw agent lines over /api/cmd (refusals shown), C:\ A:\ E:\ browser
// (/api/ls + /api/file), KPHB sync (/api/sync) and spawn of the apps in C:\KPHB\APPS.
import { $, el, on, apiRaw, camFileUrl, clearLog, setLogFilter, setLogPaused } from "./core.js";
import { parentPath, joinPath, fmtBytes, isRiskyCmd } from "./logic.js";

// ---- log ----
$("#log-clear").onclick = clearLog;
$("#log-filter").oninput = (e) => setLogFilter(e.target.value);
let paused = false;
$("#log-pause").onclick = () => {
  paused = !paused;
  setLogPaused(paused);
  $("#log-pause").setAttribute("aria-pressed", paused);
  $("#log-pause").textContent = paused ? "Paused" : "Pause";
};

// ---- shell / agent lines; output and refusals in one pane ----
const out = $("#sh-out");
function print(text, cls) {
  out.append(el("div", { className: cls || "", textContent: text }));
  out.scrollTop = out.scrollHeight;
}
async function run(lines) {
  const risky = lines.find(isRiskyCmd); // writes or deletes on the card/camera: ask first
  if (risky && !confirm(`This command can change or delete files on the camera:\n\n${risky}\n\nRun it?`)) return print(`cancelled: ${risky}`, "dim");
  print(`> ${lines.join(" ; ")}`, "dim");
  const j = await apiRaw("/api/cmd", { lines });
  if (j.ok === false) print(`refused / failed${j.status ? ` (${j.status})` : ""}: ${j.error}`, "err");
  else print(j.out?.trimEnd() || "(no output)");
  return j;
}
$("#sh-form").onsubmit = (e) => {
  e.preventDefault();
  const cmd = $("#sh-in").value.trim();
  if (cmd) run([`shell ${cmd}`]);
};
$("#cmd-form").onsubmit = (e) => {
  e.preventDefault();
  const lines = $("#cmd-in").value.split("\n").map((l) => l.trim()).filter(Boolean);
  if (lines.length) run(lines);
};
$("#cmd-in").onkeydown = (e) => { if (e.key === "Enter" && (e.ctrlKey || e.metaKey)) $("#cmd-form").requestSubmit(); };

// ---- file browser ----
let cwd = "C:\\";
async function ls(path) {
  const j = await apiRaw(`/api/ls?path=${encodeURIComponent(path)}`);
  if (j.ok === false) { print(`ls ${path}: ${j.error}`, "err"); return false; }
  cwd = path;
  $("#fs-path").textContent = path;
  $("#fs-path").title = path;
  $("#fs-drive").value = path.slice(0, 3);
  const entries = [...j.entries].sort((a, b) => b.dir - a.dir || a.name.localeCompare(b.name));
  $("#fs-list").replaceChildren(...entries.map((x) => {
    const p = joinPath(path, x.name);
    const link = x.dir
      ? el("button", { type: "button", textContent: `${x.name}\\`, onclick: () => ls(p) })
      : el("a", { href: camFileUrl(p), download: x.name, textContent: x.name, title: `Download ${p}` });
    return el("li", {}, link, el("span", { className: "dim", textContent: x.dir ? "" : fmtBytes(x.size) }));
  }));
  if (!entries.length) $("#fs-list").append(el("li", { className: "dim", textContent: "(empty)" }));
  return true;
}
$("#fs-drive").onchange = (e) => ls(e.target.value);
$("#fs-up").onclick = () => ls(parentPath(cwd));

// ---- KPHB: sync and apps ----
const APPS = "C:\\KPHB\\APPS";
async function loadApps() {
  const j = await apiRaw(`/api/ls?path=${encodeURIComponent(APPS)}`);
  const apps = j.ok === false ? [] : j.entries.filter((x) => !x.dir && /\.kphb?$/i.test(x.name));   // X.KPH (8.3, as the tools write it) or X.KPHB
  $("#apps").replaceChildren(...apps.map((x) => el("button", { className: "chip", textContent: `spawn ${x.name.replace(/\.kphb?$/i, "")}`,
    title: `spawn ${joinPath(APPS, x.name)} (starts or toggles the app)`, onclick: () => run([`spawn ${joinPath(APPS, x.name)}`]) })));
  if (!apps.length) $("#apps").append(el("span", { className: "dim small", textContent: j.ok === false ? `No app list: ${j.error}` : `No .KPH files in ${APPS}` }));
}
$("#apps-reload").onclick = loadApps;
$("#sync").onclick = async () => {
  if (!confirm("Copy the built KPHB files to the camera's card, overwriting the ones there?")) return;
  const b = $("#sync");
  b.disabled = true;
  print("> sync", "dim");
  const j = await apiRaw("/api/sync", {});
  b.disabled = false;
  if (j.ok === false) return print(`sync failed: ${j.error}`, "err");
  const list = j.files ?? j.updated; // the contract says "the list of updated files" without a field name
  print(Array.isArray(list) ? (list.length ? `updated:\n  ${list.join("\n  ")}` : "nothing to update") : JSON.stringify(j));
  loadApps();
};

let opened = false;
on("tab", (e) => {
  if (e.tab !== "dev" || opened) return;
  opened = true;
  ls(cwd).then((ok) => { if (!ok) opened = false; });
  loadApps();
});
