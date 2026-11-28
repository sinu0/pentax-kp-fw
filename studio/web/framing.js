// Host-side framing aids on the live view: framing guides + aspect masks, spot meter, looks (GPU preview, camera file unchanged).
import { $, el, showError } from "./core.js";
import { screenToSource, spotSample, evFromGrey, aspectRect, ASPECTS, parseCube } from "./logic.js";

const LOOKS = [["Mono", 1], ["Hi-con mono", 2], ["Warm", 3], ["Cool", 4], ["Filmic S-curve", 5]];
const GUIDES = [["thirds", "Thirds"], ["golden", "Golden ratio"], ["cross", "Centre cross"], ["diag", "Diagonals"], ["safe", "Safe areas (action 93%, title 90%)"]];
export const GUIDE_DEFAULTS = { thirds: true, golden: false, cross: false, diag: false, safe: false, aspect: "" };

// view: the shared tool state (view.look is read by gl.js); getRenderer(): the GL renderer or null; redraw(): draw one frame.
export function initFraming({ view, getRenderer, redraw }) {
  // ---- guides: one SVG over the picture (300x200 units = 3:2), lines laid out inside the aspect mask ----
  const g = { ...GUIDE_DEFAULTS }, svg = $("#guides"), W = 300, H = 200;
  function drawGuides() {
    const [rx, ry, rw, rh] = (aspectRect(g.aspect) || [0, 0, 1, 1]).map((v, i) => v * (i % 2 ? H : W));
    const x = (f) => +(rx + rw * f).toFixed(2), y = (f) => +(ry + rh * f).toFixed(2), ln = (a, b, c, d, cls = "") => `<path class="${cls}" d="M${a} ${b}L${c} ${d}"/>`;
    let s = "";
    if (g.aspect) s += `<path class="mask" fill-rule="evenodd" d="M0 0H${W}V${H}H0ZM${rx} ${ry}h${rw}v${rh}h${-rw}Z"/><rect class="edge" x="${rx}" y="${ry}" width="${rw}" height="${rh}"/>`;
    if (g.thirds) for (const f of [1 / 3, 2 / 3]) s += ln(x(f), y(0), x(f), y(1)) + ln(x(0), y(f), x(1), y(f));
    if (g.golden) for (const f of [0.382, 0.618]) s += ln(x(f), y(0), x(f), y(1), "gold") + ln(x(0), y(f), x(1), y(f), "gold");
    if (g.diag) s += ln(x(0), y(0), x(1), y(1)) + ln(x(1), y(0), x(0), y(1));
    if (g.cross) s += ln(x(0.5) - 8, y(0.5), x(0.5) + 8, y(0.5), "cross") + ln(x(0.5), y(0.5) - 8, x(0.5), y(0.5) + 8, "cross");
    if (g.safe) for (const f of [0.93, 0.9]) s += `<rect class="safe" x="${x((1 - f) / 2)}" y="${y((1 - f) / 2)}" width="${(rw * f).toFixed(2)}" height="${(rh * f).toFixed(2)}"/>`;
    svg.innerHTML = s;
  }
  const opts = $("#grid-opts");
  const boxes = GUIDES.map(([k, label]) => el("label", { className: "chk" }, el("input", { type: "checkbox", name: k, onchange: (e) => { g[k] = e.target.checked; drawGuides(); } }), label));
  const aspSel = el("select", { id: "grid-aspect", "aria-label": "Aspect mask", onchange: (e) => { g.aspect = e.target.value; drawGuides(); } },
    el("option", { value: "", textContent: "No mask" }), ...Object.keys(ASPECTS).map((k) => el("option", { value: k, textContent: k })));
  opts.append(...boxes, aspSel);
  const syncUi = () => { for (const b of boxes) b.firstChild.checked = g[b.firstChild.name]; aspSel.value = g.aspect; drawGuides(); };
  syncUi();

  // ---- spot meter ----
  const layer = $("#spot-layer"), readout = el("div", { className: "spot-readout", role: "status" }), spots = [];
  layer.append(readout);
  const names = ["A", "B"];
  const measure = (s) => {
    const lv = getRenderer()?.lastLv();
    if (!lv) return null;
    const [u, v] = screenToSource(s.x, s.y, view.flip, view.zoom, view.center);
    const m = spotSample(lv.y, lv.uv, lv.w, lv.h, u, v);
    return { ...m, ire: m.luma * 100, ev: evFromGrey(m.luma) };
  };
  const sgn = (v) => (v >= 0 ? "+" : "−") + Math.abs(v).toFixed(1);
  function update() {
    for (const s of spots) { s.el.style.left = `${s.x * 100}%`; s.el.style.top = `${s.y * 100}%`; }
    const m = spots.map(measure);
    readout.replaceChildren(
      ...(spots.length ? [] : [el("div", { className: "dim", textContent: "Click the picture to place a spot (2 spots: scene contrast)" })]),
      ...spots.map((s, i) => !m[i] ? el("div", { textContent: `${names[i]}: no live view` }) : el("div", {},
        el("b", { textContent: names[i] }), ` ${m[i].ire.toFixed(0)} IRE · ${sgn(m[i].ev)} EV · `,
        el("span", { className: "rgb", textContent: `R${m[i].r} G${m[i].g} B${m[i].b}` }))),
      ...(m.length === 2 && m[0] && m[1] ? [el("div", { className: "diff", textContent: `A−B ${sgn(m[0].ev - m[1].ev)} EV · ${Math.pow(2, Math.abs(m[0].ev - m[1].ev)).toFixed(1)}:1` })] : []),
      ...(spots.length ? [el("button", { className: "chip", textContent: "Clear", onclick: clear })] : []),
      el("div", { className: "dim small", textContent: "EV vs 18% grey, sRGB-like LV assumed" }));
  }
  function clear() { for (const s of spots.splice(0)) s.el.remove(); update(); }
  const pos = (e) => { const r = layer.getBoundingClientRect(); return [Math.min(1, Math.max(0, (e.clientX - r.left) / r.width)), Math.min(1, Math.max(0, (e.clientY - r.top) / r.height))]; };
  let drag = null;
  layer.addEventListener("pointerdown", (e) => {
    if (e.target.closest(".spot-readout")) return;
    const [x, y] = pos(e);
    let s = spots.find((p) => p.el === e.target.closest(".spot"));
    if (!s && spots.length < 2) {
      s = { x, y, el: el("div", { className: "spot", textContent: names[spots.length] }) };
      layer.append(s.el);
      spots.push(s);
    } else if (!s) s = spots.reduce((a, b) => (Math.hypot(a.x - x, a.y - y) < Math.hypot(b.x - x, b.y - y) ? a : b)); // both placed: move the nearest
    drag = s;
    try { layer.setPointerCapture(e.pointerId); } catch { /* synthetic event */ }
    Object.assign(s, { x, y });
    update();
  });
  layer.addEventListener("pointermove", (e) => { if (drag) { [drag.x, drag.y] = pos(e); update(); } });
  layer.addEventListener("pointerup", () => (drag = null));

  // ---- looks ----
  const sel = $("#look-sel"), badge = $("#look-badge"), lookBtn = $("#t-look");
  sel.append(...LOOKS.map(([n, v]) => el("option", { value: v, textContent: n })));
  const applyLook = () => { view.look = lookBtn.getAttribute("aria-pressed") === "true" ? Number(sel.value) : 0; badge.hidden = !view.look; redraw(); };
  sel.onchange = applyLook;
  $("#look-file").onchange = async (e) => {
    const f = e.target.files[0];
    if (!f) return;
    try {
      const lut = parseCube(await f.text());
      const rn = getRenderer();
      if (!rn) throw new Error("no WebGL renderer");
      rn.setLut(lut);
      sel.querySelector("[value='6']")?.remove();
      sel.append(el("option", { value: 6, textContent: `LUT: ${lut.title || f.name} (${lut.size}³)` }));
      sel.value = 6;
      if (lookBtn.getAttribute("aria-pressed") !== "true") lookBtn.click(); else applyLook();
    } catch (err) { showError(`LUT ${f.name}: ${err.message}`); }
    e.target.value = "";
  };

  return {
    setGrid: (on) => { svg.toggleAttribute("hidden", !on); }, // SVG elements have no .hidden property; return nothing: false would veto the toggle
    getGuides: () => ({ ...g }),
    setGuides: (p) => { Object.assign(g, p); syncUi(); },
    setSpot: (on) => { layer.classList.toggle("on", on); if (!on) clear(); else update(); },
    setLook: (on) => { view.look = on ? Number(sel.value) : 0; badge.hidden = !on; redraw(); },
    getLook: () => LOOKS.find(([, v]) => v === Number(sel.value))?.[0] ?? "Mono",
    setLookName: (n) => { const l = LOOKS.find(([k]) => k === n); if (l) sel.value = l[1]; },
    frame: () => { if (spots.length) update(); },
  };
}
