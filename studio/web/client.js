// /client viewer (iPad/laptop on set, or the Studio's second-monitor window): downloaded shots live over
// /client/ws, A|B compare, 1:1 zoom, stars, pick/reject, colour labels and comments (docs/kp-studio-api.md).
// Only the /client API: no camera control from here. User text goes in with textContent only.
import { APP_NAME, COLORS, COLOR_HEX, EMPTY_ANN, filterShots, applyAnn, patchForKey, stepIndex, cleanComment, badge, wsUrl, retryMs } from "/client/client-logic.js";

const $ = (s) => document.querySelector(s);
document.title = `${APP_NAME} Client`;
for (const e of document.querySelectorAll("[data-app-name]")) e.textContent = APP_NAME;
const el = (tag, props = {}, ...kids) => { const e = Object.assign(document.createElement(tag), props); e.append(...kids); return e; };
const img = (local, size) => `/client/api/img?local=${encodeURIComponent(local)}${size ? `&size=${size}` : ""}`;
const base = (local) => local.split("/").pop(); // session/<session>/Captures/<Look>/<name>

let shots = [], cur = null, a = null, compare = false, zoom = false;
const shown = () => filterShots(shots, $("#filter").value);
const ann = (local) => ({ ...EMPTY_ANN, ...shots.find((s) => s.local === local)?.ann });

async function call(path, body) {
  const r = await fetch(path, body === undefined ? {} : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  if (r.status === 401) { login(); return null; }
  const j = await r.json().catch(() => ({ ok: false, error: r.statusText }));
  if (!j.ok) { console.warn(path, j.error); return null; }
  return j;
}

async function load() {
  const j = await call("/client/api/shots");
  if (!j) return false;
  const newest = j.shots[0]?.local;
  const fresh = newest && !shots.some((s) => s.local === newest);
  shots = j.shots;
  if (!cur || !shots.some((s) => s.local === cur) || (fresh && $("#follow").getAttribute("aria-pressed") === "true")) cur = shown()[0]?.local ?? null;
  render();
  return true;
}

// ---- view ----
function pane(local, label) {
  const p = el("div", { className: `pane${zoom ? " zoom" : ""}` });
  const i = el("img", { alt: base(local), src: img(local, zoom ? 0 : 2048), decoding: "async" });
  i.ondblclick = () => setZoom(!zoom);
  p.append(i, el("div", { className: "tag" }, el("b", { textContent: label }), ` ${base(local)}  ${badge(ann(local))}`));
  return p;
}
function renderView() {
  const v = $("#view");
  v.className = compare && a && cur ? "ab" : "";
  if (!cur) return v.replaceChildren(el("div", { className: "empty", textContent: shots.length ? "No shot matches the filter" : "Waiting for shots… (they appear once the Studio downloads them)" }));
  const panes = compare && a ? [pane(a, "A"), pane(cur, "B")] : [pane(cur, "")];
  v.replaceChildren(...panes);
  if (panes.length === 2) { // one scroll for both at 1:1
    const [p, q] = panes;
    p.onscroll = () => { q.scrollLeft = p.scrollLeft; q.scrollTop = p.scrollTop; };
    q.onscroll = () => { p.scrollLeft = q.scrollLeft; p.scrollTop = q.scrollTop; };
  }
}
function renderSide() {
  const r = ann(cur);
  $("#name").textContent = cur ? base(cur) : "No shot";
  $("#name").className = cur ? "" : "dim";
  $("#stars").replaceChildren(...[1, 2, 3, 4, 5].map((n) => {
    const b = el("button", { textContent: "★", title: `${n} star${n > 1 ? "s" : ""} (${n})`, disabled: !cur });
    b.setAttribute("aria-pressed", n <= r.rating);
    b.onclick = () => annotate(patchForKey(String(n), r));
    return b;
  }));
  $("#pick").setAttribute("aria-pressed", r.pick === true);
  $("#reject").setAttribute("aria-pressed", r.pick === false);
  $("#colors").replaceChildren(...COLORS.map((c, i) => {
    const b = el("button", { title: `${c} (${i + 6})`, ariaLabel: c, disabled: !cur });
    b.style.background = COLOR_HEX[c];
    b.setAttribute("aria-pressed", r.color === c);
    b.onclick = () => annotate({ color: r.color === c ? null : c });
    return b;
  }), Object.assign(el("button", { className: "none", textContent: "✕", ariaLabel: "No label", disabled: !cur }), { onclick: () => annotate({ color: null }) }));
  $("#comments").replaceChildren(...r.comments.map((c) => el("li", {}, el("small", { textContent: `${c.from} · ${c.at}` }), c.text)));
  for (const id of ["#pick", "#reject", "#c-text", "#setA"]) $(id).disabled = !cur;
}
function renderStrip() {
  const list = shown();
  $("#count").textContent = `${list.length} / ${shots.length}`;
  $("#strip").replaceChildren(...list.map((s) => {
    const r = { ...EMPTY_ANN, ...s.ann };
    const t = el("button", { className: `tile${s.local === a ? " a" : ""}${r.pick === false ? " rejected" : ""}`, title: `${s.name}\nClick: show · Shift+click: set A` },
      el("img", { src: img(s.local, 320), alt: s.name, loading: "lazy" }), el("span", { className: "b", textContent: badge(r) }));
    if (r.color) { const c = el("span", { className: "c" }); c.style.background = COLOR_HEX[r.color]; t.append(c); }
    if (r.comments.length) t.append(el("span", { className: "n", textContent: `💬${r.comments.length}` }));
    t.setAttribute("aria-current", s.local === cur);
    t.onclick = (e) => { if (e.shiftKey) setA(s.local); else select(s.local); };
    return t;
  }));
  $("#strip [aria-current=true]")?.scrollIntoView({ block: "nearest", inline: "nearest" });
}
function render() { renderView(); renderSide(); renderStrip(); }
const select = (local) => { cur = local; render(); };
const setA = (local) => { a = a === local ? null : local; if (a && !compare) compare = true; $("#compare").setAttribute("aria-pressed", compare); render(); };
const setZoom = (z) => { zoom = z; $("#zoom").setAttribute("aria-pressed", zoom); renderView(); };

async function annotate(patch) {
  if (!cur || !patch) return;
  const local = cur, j = await call("/client/api/annotate", { local, ...patch });
  if (j) { shots = applyAnn(shots, local, j.ann); render(); }
}

// ---- controls and keys ----
$("#filter").onchange = () => { if (!shown().some((s) => s.local === cur)) cur = shown()[0]?.local ?? null; render(); };
$("#follow").onclick = (e) => e.currentTarget.setAttribute("aria-pressed", e.currentTarget.getAttribute("aria-pressed") !== "true");
$("#setA").onclick = () => setA(cur);
$("#compare").onclick = () => { compare = !compare; if (compare && !a) a = shown()[1]?.local ?? null; $("#compare").setAttribute("aria-pressed", compare); render(); };
$("#zoom").onclick = () => setZoom(!zoom);
$("#pick").onclick = () => annotate(patchForKey("p", ann(cur)));
$("#reject").onclick = () => annotate(patchForKey("x", ann(cur)));
$("#c-form").onsubmit = async (e) => {
  e.preventDefault();
  const t = cleanComment($("#c-text").value);
  if (t) { await annotate({ comment: t }); $("#c-text").value = ""; }
};
document.addEventListener("keydown", (e) => {
  if (e.target.closest("input, select, textarea, dialog") || e.ctrlKey || e.metaKey || e.altKey) return;
  const list = shown(), i = list.findIndex((s) => s.local === cur);
  if (e.key === "ArrowLeft" || e.key === "ArrowRight") { e.preventDefault(); const j = stepIndex(i, e.key === "ArrowLeft" ? -1 : 1, list.length); if (j >= 0) select(list[j].local); return; }
  if (e.key.toLowerCase() === "c") return $("#compare").click();
  if (e.key.toLowerCase() === "z") return setZoom(!zoom);
  if (e.key.toLowerCase() === "a") return setA(cur);
  const p = patchForKey(e.key, ann(cur));
  if (p) { e.preventDefault(); annotate(p); }
});

// ---- PIN login (LAN only; loopback needs none) ----
function login() {
  const d = $("#login");
  if (!d.open) d.showModal();
}
$("#pin-form").onsubmit = async (e) => {
  e.preventDefault();
  const r = await fetch("/client/api/login", { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ pin: $("#pin").value }) });
  $("#pin").value = "";
  if (!r.ok) { $("#pin-err").textContent = (await r.json().catch(() => ({}))).error || "refused"; return; }
  $("#pin-err").textContent = "";
  $("#login").close();
  connect();
  load();
};

// ---- live: new downloads and annotation changes from anyone ----
let ws = null, fails = 0;
function connect() {
  if (ws && ws.readyState <= 1) return;
  ws = new WebSocket(wsUrl(location, "/client/ws"));
  ws.onopen = () => { fails = 0; $("#live").className = "on"; $("#live").ariaLabel = "Live"; load(); };
  ws.onmessage = (m) => {
    const e = JSON.parse(m.data);
    if (e.type === "shot") load();
    else if (e.type === "annotation") {
      if (!shots.some((s) => s.local === e.local)) return load();
      shots = applyAnn(shots, e.local, e.ann);
      render();
    }
  };
  ws.onclose = () => {
    $("#live").className = "";
    $("#live").ariaLabel = "Offline";
    if (!$("#login").open) setTimeout(connect, retryMs(fails++));
  };
}
load().then((j) => j && connect()); // not before the PIN login: /client/ws would answer 401
