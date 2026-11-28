// Pure logic of the /client viewer (client.js); no DOM, tested by client-logic.test.mjs.
// Product name shown in the UI (top bar, titles, help, /client, demo picture). Internal names (kp-studio, ids, API) stay.
export const APP_NAME = "Prism Studio";
export const COLORS = ["red", "yellow", "green", "blue", "purple"];
export const COLOR_HEX = { red: "#ef4444", yellow: "#eab308", green: "#22c55e", blue: "#3b82f6", purple: "#a855f7" };
export const EMPTY_ANN = { rating: 0, pick: null, color: null, comments: [] };

/** Filters: all, no rejects, picks only, 3+ stars, with a colour label. */
export function filterShots(shots, f) {
  const ok = {
    all: () => true,
    noreject: (a) => a.pick !== false,
    pick: (a) => a.pick === true,
    "3": (a) => a.rating >= 3,
    color: (a) => !!a.color,
  }[f] || (() => true);
  return shots.filter((s) => ok({ ...EMPTY_ANN, ...s.ann }));
}

/** The list after an annotation event: the shot's `ann` replaced; unknown shots are left for a reload. */
export const applyAnn = (shots, local, ann) => shots.map((s) => (s.local === local ? { ...s, ann: { ...EMPTY_ANN, ...ann } } : s));

/**
 * The annotation patch for a key, Lightroom/Studio style: 1-5 stars (the same again clears), 0 clears,
 * P pick and X reject (again: neither), 6-9 colour labels red..blue (again: none). null = not ours.
 */
export function patchForKey(key, ann) {
  const a = { ...EMPTY_ANN, ...ann }, k = key.toLowerCase();
  if (/^[1-5]$/.test(k)) return { rating: a.rating === +k ? 0 : +k };
  if (k === "0") return { rating: 0 };
  if (k === "p") return { pick: a.pick === true ? null : true };
  if (k === "x") return { pick: a.pick === false ? null : false };
  if (/^[6-9]$/.test(k)) { const c = COLORS[+k - 6]; return { color: a.color === c ? null : c }; }
  return null;
}

/** The next index of a list of `n` after a step of `d`, clamped; -1 for an empty list. */
export const stepIndex = (i, d, n) => (n ? Math.max(0, Math.min(n - 1, (i < 0 ? 0 : i + d))) : -1);

/** A comment as the server stores it, or null when it is empty or too long (the server refuses those too). */
export const cleanComment = (t) => { const s = String(t ?? "").trim(); return s && [...s].length <= 500 ? s : null; };

/** `★★★☆☆ ✓` style summary of an annotation for a tile. */
export const badge = (ann) => {
  const a = { ...EMPTY_ANN, ...ann };
  return `${a.rating ? "★".repeat(a.rating) : ""}${a.pick === true ? " ✓" : a.pick === false ? " ✕" : ""}`.trim();
};

/** The ws:// or wss:// URL of a path on the page's own host. */
export const wsUrl = (loc, path) => `${loc.protocol === "https:" ? "wss" : "ws"}://${loc.host}${path}`;

/** Reconnect delay in ms after `n` failures: 1, 2, 4, 8, then 10 s. */
export const retryMs = (n) => Math.min(10000, 1000 * 2 ** n);
