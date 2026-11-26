// Automation tab: stack, pull and interval jobs (POST /api/jobs), live progress from `job` events, cancel.
import { $, $$, el, S, on, api } from "./core.js";
import { validateJob, jobSeconds, jobBytes, fmtDuration, fmtBytes, EASE } from "./logic.js";

const jobs = new Map(); // id -> {id, type, state, done, total, msg}
const forms = [...$$("#view-auto form[data-type]")];

// Form -> job body exactly as docs/kp-studio-api.md shows it.
function readJob(form, dir) {
  const v = (n) => form.elements[n].value.trim();
  const num = (n) => (v(n) === "" ? null : Number(v(n)));
  const t = form.dataset.type;
  if (t === "stack") return { type: t, frames: num("frames"), step: num("step"), settle_ms: num("settle_ms"), return: form.elements.return.checked };
  if (t === "pull") {
    const [a, b] = [num("from"), num("to")];
    return { type: t, from: dir === "ba" ? b : a, to: dir === "ba" ? a : b, duration_s: num("duration_s"), ease: v("ease") };
  }
  return { type: t, every_s: num("every_s"), frames: num("frames"), bulb_s: num("bulb_s") };
}

function estimate(form) {
  const job = readJob(form), err = validateJob(job), est = $(".est", form);
  if (err) { est.textContent = ""; return err; }
  const bytes = jobBytes(job), free = S.state?.sd_free;
  est.replaceChildren(`≈ ${fmtDuration(jobSeconds(job))}`);
  if (bytes) {
    est.append(` · ${fmtBytes(bytes)} of ${fmtBytes(free)} free`);
    if (free != null && bytes > free) est.append(" · ", el("span", { className: "warn", textContent: "not enough space on the card" }));
  }
  if (job.type === "pull") drawCurve(job);
  return null;
}

function drawCurve({ from, to, ease }) {
  const f = EASE[ease] || EASE.linear, lo = Math.min(from, to), hi = Math.max(from, to);
  const y = (p) => 80 - ((p - lo) / (hi - lo || 1)) * 70;
  const pts = Array.from({ length: 41 }, (_, i) => `${(i / 40) * 290 + 5},${y(from + (to - from) * f(i / 40)).toFixed(1)}`);
  const svg = $("#pull-curve");
  $(".line", svg).setAttribute("d", `M${pts.join("L")}`);
  $(".area", svg).setAttribute("d", `M5,90L${pts.join("L")}L295,90Z`);
  for (const [c, x, p] of [[".pa", 5, from], [".pb", 295, to]]) { $(c, svg).setAttribute("cx", x); $(c, svg).setAttribute("cy", y(p)); }
}

for (const form of forms) {
  form.oninput = () => { $(".form-err", form).textContent = estimate(form) || ""; };
  form.onsubmit = async (e) => {
    e.preventDefault();
    const job = readJob(form, e.submitter?.value), err = validateJob(job);
    if (err) {
      $(".form-err", form).textContent = err;
      return;
    }
    const j = await api("/api/jobs", job);
    if (!j) return;
    if (j.id != null) setJob({ id: j.id, type: job.type, state: "running", done: 0, total: job.frames ?? 0, msg: "" });
    else refresh();
  };
  estimate(form);
}
on("state", () => { if (S.tab === "auto") forms.forEach(estimate); });

// Studio's Set A / Set B fill the pull form; the button copies them on demand too.
let studioAB = { a: null, b: null };
on("focusab", (e) => { studioAB = e; $("#pull-studio").disabled = e.a == null || e.b == null; });
$("#pull-studio").onclick = () => {
  const f = $("#f-pull");
  f.elements.from.value = studioAB.a;
  f.elements.to.value = studioAB.b;
  estimate(f);
};

// ---- job list ----
function setJob(j) {
  jobs.set(j.id, { ...jobs.get(j.id), ...j });
  render();
}
const pct = (j) => (j.total ? Math.round((100 * j.done) / j.total) : j.state === "done" ? 100 : 0);
function setBar(bar, p) {
  bar.firstChild.style.width = `${p}%`;
  bar.lastChild.textContent = `${p}%`;
  bar.setAttribute("aria-valuenow", p);
}
function render() {
  const list = [...jobs.values()].sort((a, b) => b.id - a.id);
  const running = list.find((j) => j.state === "running");
  $("#jobs").replaceChildren(...list.slice(0, 50).map((j) => {
    const bar = el("div", { className: "progress" }, el("div"), el("span"));
    bar.setAttribute("role", "progressbar");
    bar.setAttribute("aria-label", `Job ${j.id} progress`);
    setBar(bar, pct(j));
    const cancel = el("button", { className: "btn-sec", textContent: "Cancel", hidden: j.state !== "running" });
    cancel.onclick = async () => { cancel.disabled = true; if (!(await api(`/api/jobs/${j.id}`, undefined, { method: "DELETE" }))) cancel.disabled = false; };
    return el("li", {}, el("span", { className: "mono", textContent: `#${j.id}` }), el("span", { textContent: j.type ?? "job" }),
      el("span", { className: `st-${j.state}`, textContent: `${j.state} ${j.done}/${j.total}` }),
      el("span", { className: "msg", textContent: j.msg || "", title: j.msg || "" }), bar, cancel);
  }));
  $("#jobs-empty").hidden = list.length > 0;
  for (const form of forms) {
    const mine = list.find((j) => j.type === form.dataset.type);
    setBar($(".progress", form), mine && (mine.state === "running" || mine.state === "done") ? pct(mine) : 0);
    for (const b of form.querySelectorAll("button:not([type=button])")) b.disabled = !!running;
  }
  const st = S.state;
  $("#engine").dataset.state = running ? "off" : st?.connected ? "live" : "down";
  $("#engine").textContent = running ? `Engine: running #${running.id} ${running.type ?? ""}` : st?.connected ? `Engine: ready · ${st.demo ? "demo" : "KP linked"}` : "Engine: no camera";
}
on("state", render);

async function refresh() {
  const j = await api("/api/jobs", undefined, { quiet: true });
  if (j) for (const x of j.jobs) jobs.set(x.id, x);
  render();
}
on("job", (e) => {
  const { type, job_type, ...rest } = e; // the event's own type is "job"; the job's type comes from GET /api/jobs
  const known = jobs.has(e.id);
  setJob({ ...rest, ...(job_type ? { type: job_type } : {}) });
  if (!known && !job_type) refresh();
});
on("tab", (e) => { if (e.tab === "auto") { refresh(); forms.forEach(estimate); } });
