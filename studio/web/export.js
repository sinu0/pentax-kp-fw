// Export card (Automation tab): Collect Selects, Proof JPEGs and Contact Sheet of the current session (server: export.rs).
import { $, el, S, on, api, toast } from "./core.js";
import { exportBody, taskLine, COLORS } from "./export-logic.js";

const card = $("#export-card");
if (card) {
  $("#ex-color").append(...COLORS.map((c) => el("option", { value: c, textContent: c })));
  const line = $("#ex-line"), bar = $("#ex-bar"), cancel = $("#ex-cancel"), outs = $("#ex-outs");
  const buttons = [...card.querySelectorAll("button[data-kind]")];
  let timer = 0;
  const values = (kind) => ({ kind, pick: $("#ex-pick").checked, min_star: $("#ex-star").value, color: $("#ex-color").value, long_edge: $("#ex-edge").value, quality: $("#ex-q").value, caption: $("#ex-cap").value, watermark: $("#ex-wm").value, png: $("#ex-png").checked });
  const link = (o) => (/\.(html|png|jpg)$/i.test(o) && S.state?.session?.name ? el("a", { href: `/session/${S.state.session.name}/${o}`, target: "_blank", textContent: o }) : o);

  async function poll() {
    const res = await api("/api/export", undefined, { quiet: true });
    if (!res) { timer = setTimeout(poll, 2000); return; } // server blip: keep the progress shown and ask again
    const t = res.task;
    const run = t?.state === "running";
    line.textContent = taskLine(t);
    const pct = t?.total ? Math.round((100 * t.done) / t.total) : 0;
    bar.firstElementChild.style.width = `${pct}%`;
    bar.setAttribute("aria-valuenow", pct);
    cancel.hidden = !run;
    for (const b of buttons) b.disabled = run;
    outs.replaceChildren(...(run ? [] : (t?.outputs || []).slice(-6).map((o) => el("li", {}, link(o)))), ...(t?.errors || []).slice(0, 3).map((e) => el("li", { className: "warn", textContent: e })));
    timer = run ? setTimeout(poll, 500) : 0;
  }
  on("reconnected", () => { if (!timer) poll(); }); // an export may have run on, or ended, meanwhile
  for (const b of buttons) {
    b.onclick = async () => {
      const r = exportBody(values(b.dataset.kind), b.dataset.kind !== "sheet");
      if (r.error) return toast(r.error, "warn");
      if (await api(`/api/export/${b.dataset.kind}`, r.body)) { clearTimeout(timer); poll(); }
    };
  }
  cancel.onclick = () => api("/api/export", undefined, { method: "DELETE" });
  poll();
}
