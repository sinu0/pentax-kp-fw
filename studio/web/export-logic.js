// Pure logic of the Export card (export.js): request bodies for /api/export/* and the progress line.
export const COLORS = ["red", "yellow", "green", "blue", "purple"];
const int = (v, lo, hi, d) => { const n = Math.round(Number(v)); return Number.isFinite(n) && v !== "" && v != null ? Math.min(hi, Math.max(lo, n)) : d; };

// Form values -> the JSON body; `need` = a Pick/star/colour criterion is required (not for the contact sheet).
export function exportBody(f, need) {
  const body = { pick: !!f.pick, min_star: int(f.min_star, 0, 5, 0) };
  if (COLORS.includes(f.color)) body.color = f.color;
  if (need && !body.pick && !body.min_star && !body.color) return { error: "Choose Pick, a star limit or a colour" };
  if (f.kind === "proofs") {
    Object.assign(body, { long_edge: int(f.long_edge, 64, 12000, 2048), quality: int(f.quality, 1, 100, 85) });
    if (f.caption === "name" || f.caption === "exif") body.caption = f.caption;
    if (String(f.watermark || "").trim()) body.watermark = String(f.watermark).trim().slice(0, 100);
  }
  if (f.kind === "sheet") body.png = !!f.png;
  return { body };
}

// "Proofs 3/12 (1 error)" for a task of GET /api/export.
export function taskLine(t) {
  if (!t) return "";
  const name = { collect: "Selects", proofs: "Proofs", sheet: "Contact sheet" }[t.kind] || t.kind;
  const e = t.errors?.length ? ` (${t.errors.length} error${t.errors.length > 1 ? "s" : ""})` : "";
  const st = t.state === "running" ? `${t.done}/${t.total}` : t.state === "done" ? `done, ${t.outputs.length} written` : t.state;
  return `${name} ${st}${e}`;
}
