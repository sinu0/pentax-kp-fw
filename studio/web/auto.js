// Automation tab: stack, pull, interval and hdr jobs (POST /api/jobs), live progress from `job` events, cancel.
import { $, $$, el, S, on, emit, api } from "./core.js";
import { focusCells, sweepPlan, SWEEP_MAX_STEPS, validateJob, jobSeconds, jobBytes, fmtDuration, fmtBytes, EASE, hdrOffsets } from "./logic.js";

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
  if (t === "hdr") return { type: t, ev: hdrOffsets(num("frames"), num("step")) };
  const ramp = form.elements.ramp.checked ? { ramp: { shutter_max_s: num("shutter_max_s"), iso_max: num("iso_max") } } : {};
  return { type: t, every_s: num("every_s"), frames: num("frames"), bulb_s: num("bulb_s"), ...ramp };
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
  form.oninput = () => {
    for (const x of $$("[data-ramp]", form)) x.disabled = !form.elements.ramp.checked;
    $(".form-err", form).textContent = estimate(form) || "";
  };
  form.onsubmit = async (e) => {
    e.preventDefault();
    const job = readJob(form, e.submitter?.value), err = validateJob(job);
    if (err) {
      $(".form-err", form).textContent = err;
      return;
    }
    const j = await api("/api/jobs", job);
    if (!j) return;
    if (j.id != null) setJob({ id: j.id, type: job.type, state: "running", done: 0, total: job.frames ?? job.ev?.length ?? 0, msg: "" });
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
  if (j) { jobs.clear(); for (const x of j.jobs) jobs.set(x.id, x); } // a restarted server knows none of the old ones
  render();
}
on("job", (e) => {
  const { type, job_type, ...rest } = e; // the event's own type is "job"; the job's type comes from GET /api/jobs
  const known = jobs.has(e.id);
  setJob({ ...rest, ...(job_type ? { type: job_type } : {}) });
  if (!known && !job_type) refresh();
});
on("tab", (e) => { if (e.tab === "auto") { refresh(); forms.forEach(estimate); } });
on("reconnected", refresh); // a job's `done` event sent while the socket was down would leave it "running" for good

// ---- focus sweep: drive focus through +-range, record the focus map per position, propose the stack ----
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const stackForm = $("#f-stack"), sweepMsg = $("#sweep-msg"), sweepBtn = $("#sweep-go"), sweepStop = $("#sweep-cancel");
let sweep = null; // {cancel, skip, got} while running
export function sweepFrame(lv) { // from app.js, every live-view frame; only reads while a sweep waits for one
  if (!sweep?.got || !lv.uv) return;
  if (sweep.skip-- > 0) return; // the first frame after the move may predate it
  sweep.got(focusCells(lv.y, lv.w, lv.h).cells); sweep.got = null;
}
const grab = () => new Promise((res, rej) => { sweep.skip = 2; sweep.got = res; setTimeout(() => rej(new Error("no live-view frames (switch live view on)")), 4000); });

function drawSweep(pos, curves, cells, plan) {
  const cv = $("#sweep-chart"), c = cv.getContext("2d"), { width: W, height: H } = cv;
  const lo = pos[0], hi = pos.at(-1), X = (p) => 6 + ((p - lo) / (hi - lo || 1)) * (W - 12);
  cv.hidden = false; c.clearRect(0, 0, W, H); c.lineWidth = 1.5;
  if (plan) { c.fillStyle = "rgba(245,158,11,0.18)"; c.fillRect(X(plan.start), 0, X(plan.end) - X(plan.start), H); }
  curves.forEach((v, k) => {
    const m = Math.max(...v, 1e-9);
    c.strokeStyle = cells?.[k].valid ? "#7dd3fc" : "rgba(160,160,160,0.3)"; c.beginPath();
    v.forEach((y, i) => (i ? c.lineTo(X(pos[i]), H - 4 - (y / m) * (H - 10)) : c.moveTo(X(pos[i]), H - 4 - (y / m) * (H - 10)))); c.stroke();
  });
  if (plan) { c.fillStyle = "#f59e0b"; for (let i = 0; i < plan.frames; i++) c.fillRect(X(plan.start + i * plan.step * Math.sign(plan.end - plan.start || 1)) - 1, H - 6, 2, 6); }
  c.fillStyle = "rgba(255,255,255,0.7)"; c.font = "11px sans-serif"; c.fillText(String(lo), 4, 11); c.fillText(String(hi), W - 34, 11);
}

sweepBtn.onclick = async () => {
  if (sweep) return;
  const f = stackForm.elements, R = Number(f.sw_r.value), d = Number(f.sw_d.value), settle = Math.max(100, Number(f.settle_ms.value) || 0);
  const n = Math.floor((2 * R) / d) + 1;
  if (!(R >= d && d >= 1) || n > SWEEP_MAX_STEPS) { sweepMsg.textContent = `Range and stride give ${n} positions; use 2..${SWEEP_MAX_STEPS}.`; return; }
  sweep = { cancel: false };
  S.demo?.setDepth(true); S.sweeping = true; emit({ type: "sweep" });
  sweepBtn.disabled = true; sweepStop.hidden = false;
  let at = 0; // focus relative to where the sweep began
  const move = async (to) => { if (to !== at) { if (!(await api("/api/focus", { steps: to - at }))) throw new Error("focus move failed"); at = to; } };
  const pos = [], curves = [];
  try {
    await move(-R);
    for (let i = 0; i < n && !sweep.cancel; i++) {
      await move(-R + i * d); await sleep(settle);
      const cells = await grab();
      if (!cells) break;
      pos.push(at); cells.forEach((v, k) => (curves[k] ||= []).push(v));
      sweepMsg.textContent = `Sweeping ${i + 1}/${n} (focus ${at >= 0 ? "+" : ""}${at})`;
    }
    if (sweep.cancel) { await move(0); sweepMsg.textContent = "Cancelled, focus returned."; }
    else {
      const { cells, plan } = sweepPlan(pos, curves);
      drawSweep(pos, curves, cells, plan);
      if (!plan) { await move(0); sweepMsg.textContent = "No subject stands out from its noise floor: nothing to propose. Focus returned."; }
      else {
        await move(plan.start);
        f.frames.value = plan.frames; f.step.value = plan.step;
        stackForm.oninput();
        sweepMsg.textContent = `Focus is at the stack start (${plan.start}, sweep origin 0); end ${plan.end}. ${plan.frames} frames of ${plan.step} steps are in the form: check them, then Run Focus Stack.`;
      }
    }
  } catch (e) {
    sweepMsg.textContent = `Sweep stopped: ${e.message}`;
    try { await move(0); } catch { /* the lens stays where it is */ }
  }
  sweep = null; S.demo?.setDepth(false); S.sweeping = false; emit({ type: "sweep" }); sweepBtn.disabled = false; sweepStop.hidden = true;
};
sweepStop.onclick = () => { if (sweep) { sweep.cancel = true; sweep.got?.(null); sweep.got = null; } };
