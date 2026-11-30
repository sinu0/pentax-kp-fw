//! Selects collection, Proof JPEG export and Contact Sheet of the current session (docs/kp-studio-api.md "Export").
//! One background task at a time (polled with `GET /api/export`, cancelled with `DELETE`). Everything is read from
//! `Captures/` and written to `Selects/` or `Output/` of the same session; a name that is taken gets a `-2`, `-3`
//! suffix, an existing file is never overwritten, and Captures/ is never changed.
use std::ffi::OsString;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};

use serde::{Deserialize, Serialize};
use serde_json::{Value, json};

use crate::annotations;
use crate::files::{dcraw_args, exif_summary, safe_name};
use crate::jobs::Ctl;
use crate::ptp::{Error, Result};

#[derive(Deserialize)]
#[serde(default)]
struct Req {
    /// Selection: Pick, or at least `min_star` stars (0 = off), narrowed to one colour label.
    pick: bool,
    min_star: u8,
    color: Option<String>,
    long_edge: u32,
    quality: u8,
    /// `"name"` or `"exif"`: a caption bar bottom left.
    caption: Option<String>,
    /// Text watermark bottom right.
    watermark: String,
    /// Contact sheet: also a PNG.
    png: bool,
}

impl Default for Req {
    fn default() -> Self {
        Req { pick: false, min_star: 0, color: None, long_edge: 2048, quality: 85, caption: None, watermark: String::new(), png: false }
    }
}

#[derive(Serialize, Clone)]
pub struct Task {
    id: u32,
    kind: String,
    /// running | done | cancelled | failed
    state: &'static str,
    done: u32,
    total: u32,
    msg: String,
    /// Session-relative paths written.
    outputs: Vec<String>,
    errors: Vec<String>,
}

static TASK: Mutex<Option<(Task, Arc<AtomicBool>)>> = Mutex::new(None);
static NEXT: AtomicU32 = AtomicU32::new(1);

pub fn status() -> Value {
    json!(TASK.lock().unwrap().as_ref().map(|t| &t.0))
}

pub fn cancel() {
    if let Some((_, c)) = &*TASK.lock().unwrap() {
        c.store(true, Ordering::Relaxed);
    }
}

fn upd(f: impl FnOnce(&mut Task)) {
    if let Some((t, _)) = TASK.lock().unwrap().as_mut() {
        f(t)
    }
}

struct Shot {
    /// `Captures/Look1/X.DNG`
    rel: String,
    ann: Value,
}

impl Shot {
    fn name(&self) -> &str {
        self.rel.rsplit('/').next().unwrap()
    }
    fn stem(&self) -> &str {
        let n = self.name();
        n.rsplit_once('.').map_or(n, |x| x.0)
    }
    fn is_raw(&self) -> bool {
        matches!(ext(self.name()).as_str(), "pef" | "dng")
    }
}

fn ext(n: &str) -> String {
    n.rsplit_once('.').map_or(String::new(), |x| x.1.to_ascii_lowercase())
}

/// The images under `dir`: safe names only, no symlinks, at most Captures/<sub>/<sub>/.
fn walk(dir: &Path, rel: &str, depth: u8, out: &mut Vec<String>) {
    let Ok(rd) = std::fs::read_dir(dir) else { return };
    let mut v: Vec<_> = rd.flatten().collect();
    v.sort_by_key(|e| e.file_name());
    for e in v {
        let Ok(n) = e.file_name().into_string() else { continue };
        let Ok(t) = e.file_type() else { continue };
        if safe_name(&n).is_err() || t.is_symlink() {
            continue;
        }
        let r = format!("{rel}/{n}");
        if t.is_dir() {
            if depth > 0 {
                walk(&e.path(), &r, depth - 1, out);
            }
        } else if matches!(ext(&n).as_str(), "jpg" | "jpeg" | "pef" | "dng") {
            out.push(r);
        }
    }
}

/// Does the selection rule take this shot? A reject never; with no Pick/stars criterion a colour alone selects.
fn wanted(r: &Req, ann: &Value) -> bool {
    if ann["pick"] == json!(false) || r.color.as_deref().is_some_and(|c| ann["color"].as_str() != Some(c)) {
        return false;
    }
    let by_pick = r.pick && ann["pick"] == json!(true);
    let by_star = r.min_star > 0 && ann["rating"].as_u64().unwrap_or(0) >= r.min_star as u64;
    by_pick || by_star || (!r.pick && r.min_star == 0 && r.color.is_some())
}

/// Proofs and Selects need a criterion; the contact sheet without one takes every shot.
fn choose(r: &Req, shots: Vec<Shot>, need: bool) -> Result<Vec<Shot>> {
    let bad = |m: &str| Err(Error::Refused(format!("export: {m}")));
    if r.min_star > 5 {
        return bad("min_star: 0..5");
    }
    if r.color.as_deref().is_some_and(|c| !annotations::COLORS.contains(&c)) {
        return bad("unknown colour");
    }
    let none = !r.pick && r.min_star == 0 && r.color.is_none();
    if none && need {
        return bad("choose Pick, a star limit or a colour");
    }
    let v: Vec<Shot> = shots.into_iter().filter(|s| none || wanted(r, &s.ann)).collect();
    if v.is_empty() { bad("no shot matches") } else { Ok(v) }
}

/// A RAW and its JPEG twin (same folder and stem) are one proof: the RAW is developed, the JPEG skipped.
fn dedupe_twins(shots: Vec<Shot>) -> Vec<Shot> {
    let key = |s: &Shot| format!("{}/{}", s.rel.rsplit_once('/').unwrap().0, s.stem());
    let raws: Vec<String> = shots.iter().filter(|s| s.is_raw()).map(key).collect();
    shots.into_iter().filter(|s| s.is_raw() || !raws.contains(&key(s))).collect()
}

/// `X.jpg` -> `X-2.jpg` for n = 2.
fn numbered(name: &str, n: u32) -> String {
    match (n, name.rsplit_once('.')) {
        (1, _) => name.into(),
        (_, Some((s, e))) => format!("{s}-{n}.{e}"),
        (_, None) => format!("{name}-{n}"),
    }
}

/// The same file (hard link) or the same bytes.
fn same(a: &Path, b: &Path) -> bool {
    use std::os::unix::fs::MetadataExt;
    let id = |p: &Path| std::fs::metadata(p).map(|m| (m.dev(), m.ino())).ok();
    id(a).is_some() && id(a) == id(b) || crate::smartsave::same_content(a, b).unwrap_or(false)
}

/// Puts `src` into `dir/name` (a hard link, else a copy); a taken name gets a suffix, unless it holds the same
/// file or the same bytes (collected before: `None`). With `suffix` off (sidecars stay next to their image's name)
/// a taken name is left alone, unless `replace`: then other bytes there are replaced atomically (a rating changed
/// after an earlier Collect reaches `Selects/`).
fn place(src: &Path, dir: &Path, name: &str, suffix: bool, replace: bool) -> Result<Option<PathBuf>> {
    let io = |e: std::io::Error| Error::Refused(format!("{}: {e}", dir.join(name).display()));
    for n in 1..1000 {
        let dst = dir.join(numbered(name, n));
        let taken = match std::fs::hard_link(src, &dst) {
            Ok(()) => return Ok(Some(dst)),
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => true,
            Err(_) => match std::fs::OpenOptions::new().write(true).create_new(true).open(&dst) {
                Ok(mut f) => {
                    if let Err(e) = std::fs::File::open(src).and_then(|mut s| std::io::copy(&mut s, &mut f)) {
                        let _ = std::fs::remove_file(&dst);
                        return Err(io(e));
                    }
                    return Ok(Some(dst));
                }
                Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => true,
                Err(e) => return Err(io(e)),
            },
        };
        if taken && (same(src, &dst) || !suffix && !replace) {
            return Ok(None);
        }
        if taken && !suffix {
            let part = dir.join(format!(".{name}.part"));
            let _ = std::fs::remove_file(&part);
            std::fs::hard_link(src, &part).or_else(|_| std::fs::copy(src, &part).map(|_| ())).map_err(io)?;
            std::fs::rename(&part, &dst).map_err(io)?;
            return Ok(Some(dst));
        }
    }
    Err(Error::Refused(format!("too many files named {name}")))
}

/// A new empty file `dir/name` (suffixed when taken), made atomically so nothing existing is replaced.
fn reserve(dir: &Path, name: &str) -> Result<PathBuf> {
    for n in 1..1000 {
        let p = dir.join(numbered(name, n));
        match std::fs::OpenOptions::new().write(true).create_new(true).open(&p) {
            Ok(_) => return Ok(p),
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
            Err(e) => return Err(Error::Refused(format!("{}: {e}", p.display()))),
        }
    }
    Err(Error::Refused(format!("too many files named {name}")))
}

/// Sidecars of a capture: `X.DNG.json`, `X.DNG.xmp`, `X.xmp`.
fn sidecars(file: &Path) -> Vec<String> {
    let (Some(name), Some(dir)) = (file.file_name().and_then(|n| n.to_str()), file.parent()) else { return vec![] };
    let stem = name.rsplit_once('.').map_or(name, |x| x.0);
    let mut v: Vec<String> = std::fs::read_dir(dir)
        .into_iter()
        .flatten()
        .flatten()
        .filter_map(|e| e.file_name().into_string().ok())
        .filter(|n| safe_name(n).is_ok() && (n.starts_with(&format!("{name}.")) || n.eq_ignore_ascii_case(&format!("{stem}.xmp"))))
        .filter(|n| matches!(ext(n).as_str(), "json" | "xmp") && std::fs::symlink_metadata(dir.join(n)).is_ok_and(|m| m.is_file()))
        .collect();
    v.sort();
    v
}

/// Text for magick (-annotate, -label): no control characters or backslashes, `%` escaped, a leading `@` (a file read) defused.
fn clean_text(t: &str) -> String {
    let s: String = t.chars().filter(|c| !c.is_control() && *c != '\\').take(100).collect::<String>().replace('%', "%%");
    if s.starts_with('@') { format!(" {s}") } else { s }
}

/// magick arguments: orient, shrink to `long_edge` (never enlarge), caption bottom left, watermark bottom right.
fn magick_args(src: &Path, out: &Path, long_edge: u32, quality: u8, caption: &str, watermark: &str) -> Vec<OsString> {
    let mut a: Vec<OsString> = vec![src.into(), "-auto-orient".into(), "-resize".into(), format!("{long_edge}x{long_edge}>").into()];
    for (g, t) in [("SouthWest", caption), ("SouthEast", watermark)].into_iter().filter(|x| !x.1.is_empty()) {
        let ps = (long_edge / 50).max(12).to_string();
        a.extend(["-gravity", g, "-pointsize", &ps, "-undercolor", "#00000099", "-fill", "white", "-annotate", "+8+8", &clean_text(t)].map(OsString::from));
    }
    let mut o = OsString::from("jpeg:");
    o.push(out);
    a.extend(["-quality".into(), quality.to_string().into(), o]);
    a
}

fn run(bin: &str, args: Vec<OsString>) -> Result<()> {
    let r = Command::new(bin).args(args).output().map_err(|e| match e.kind() {
        std::io::ErrorKind::NotFound => Error::Unsupported(format!("{bin} is not installed (ImageMagick and LibRaw dcraw_emu are needed)")),
        _ => Error::Refused(format!("{bin}: {e}")),
    })?;
    if r.status.success() { Ok(()) } else { Err(Error::Refused(format!("{bin} failed: {}", String::from_utf8_lossy(&r.stderr).trim()))) }
}

/// A JPEG of `src` written to `out`; a RAW goes through dcraw_emu, at half size (as /api/raw.jpg, ~3000 px on the KP)
/// when that covers `long_edge`, else full size (slower, ~6000 px).
/// The long edge a half-size develop of a KP RAW surely reaches: 6016 / 2 = 3008, a cropped RAW gives less (~3000),
/// so a request above this takes the full-size develop.
const HALF_EDGE: u32 = 3000;

fn render(src: &Path, out: &Path, long_edge: u32, quality: u8, caption: &str, watermark: &str) -> Result<()> {
    static N: AtomicU32 = AtomicU32::new(0);
    let raw = matches!(ext(&src.to_string_lossy()).as_str(), "pef" | "dng");
    let ppm = std::env::temp_dir().join(format!("kp-export-{}-{}.ppm", std::process::id(), N.fetch_add(1, Ordering::Relaxed)));
    let input = if raw {
        if let Err(e) = run("dcraw_emu", dcraw_args(src, &ppm, None, long_edge <= HALF_EDGE)) {
            let _ = std::fs::remove_file(&ppm); // a failed develop can leave a partial PPM (/tmp may be RAM)
            return Err(e);
        }
        ppm.as_path()
    } else {
        src
    };
    let r = run("magick", magick_args(input, out, long_edge, quality, caption, watermark));
    let _ = std::fs::remove_file(&ppm);
    r
}

fn exif_caption(src: &Path, name: &str) -> String {
    let mut head = Vec::new();
    let _ = std::fs::File::open(src).and_then(|f| std::io::Read::read_to_end(&mut std::io::Read::take(f, 1 << 20), &mut head));
    let e = exif_summary(&head).unwrap_or_default();
    let s = |k: &str| e[k].as_str().map(String::from).or_else(|| e[k].as_u64().map(|n| n.to_string()));
    let mut v = vec![name.to_string()];
    v.extend(s("shutter"));
    v.extend(s("aperture"));
    v.extend(s("iso").map(|i| format!("ISO {i}")));
    v.extend(s("focal_mm").map(|f| format!("{f} mm")));
    v.join("  ")
}

const B64: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
fn base64(b: &[u8]) -> String {
    b.chunks(3)
        .flat_map(|c| {
            let n = (c[0] as u32) << 16 | (*c.get(1).unwrap_or(&0) as u32) << 8 | *c.get(2).unwrap_or(&0) as u32;
            (0..4).map(move |i| if i <= c.len() { B64[(n >> (18 - 6 * i) & 63) as usize] as char } else { '=' })
        })
        .collect()
}

fn esc(s: &str) -> String {
    s.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;").replace('"', "&quot;")
}

fn color_css(c: &str) -> &str {
    match c {
        "red" => "#e5484d",
        "yellow" => "#f5c542",
        "green" => "#30a46c",
        "blue" => "#3e63dd",
        _ => "#8e4ec6",
    }
}

/// One cell of the printable sheet.
fn figure(s: &Shot, thumb_b64: &str) -> String {
    let stars = s.ann["rating"].as_u64().unwrap_or(0).min(5) as usize;
    let color = s.ann["color"].as_str().map(|c| format!(r#"<i class="dot" style="background:{}" title="{c}"></i>"#, color_css(c))).unwrap_or_default();
    let pick = match s.ann["pick"] {
        Value::Bool(true) => " <b>PICK</b>",
        Value::Bool(false) => " <b>REJECT</b>",
        _ => "",
    };
    let note = s.ann["note"].as_str().filter(|n| !n.is_empty());
    let comments = s.ann["comments"].as_array().into_iter().flatten().filter_map(|c| c["text"].as_str());
    let notes: String = note.into_iter().chain(comments).map(|t| format!("<li>{}</li>", esc(t))).collect();
    format!(
        r#"<figure><img src="data:image/jpeg;base64,{thumb_b64}" alt=""><figcaption><span class="n">{}</span><span class="r">{}{}{color}{pick}</span>{}</figcaption></figure>"#,
        esc(s.name()),
        "★".repeat(stars),
        "☆".repeat(5 - stars),
        if notes.is_empty() { String::new() } else { format!("<ul>{notes}</ul>") }
    )
}

fn sheet_html(session: &str, when: &str, figs: &[String]) -> String {
    format!(
        r#"<!doctype html><html lang="en"><head><meta charset="utf-8"><title>Contact sheet {s}</title><style>
body{{font:13px system-ui,sans-serif;margin:16px;color:#111}}h1{{font-size:18px;margin:0 0 4px}}.d{{color:#666;margin-bottom:12px}}
.g{{display:grid;grid-template-columns:repeat(auto-fill,minmax(200px,1fr));gap:12px}}
figure{{margin:0;break-inside:avoid;border:1px solid #ddd;padding:6px;border-radius:4px}}img{{width:100%;display:block}}
figcaption{{display:flex;flex-wrap:wrap;gap:2px 8px;margin-top:4px}}.n{{font-weight:600;word-break:break-all}}.r{{color:#b8860b}}
.dot{{display:inline-block;width:10px;height:10px;border-radius:50%;margin-left:6px}}b{{font-size:11px;color:#333}}ul{{margin:2px 0 0;padding-left:16px;width:100%;color:#444}}
@media print{{body{{margin:0}}.g{{grid-template-columns:repeat(4,1fr)}}}}</style></head><body><h1>{s}</h1><div class="d">{when} · {n} shots</div><div class="g">{f}</div></body></html>"#,
        s = esc(session),
        n = figs.len(),
        f = figs.concat()
    )
}

/// Validates the request, plans the shots of the current session and starts the background task.
pub fn start(ctl: &Arc<Ctl>, kind: &'static str, body: &[u8]) -> Result<u32> {
    let req: Req = if body.is_empty() { Req::default() } else { serde_json::from_slice(body).map_err(|e| Error::Refused(format!("bad request body: {e}")))? };
    if !(64..=12000).contains(&req.long_edge) || !(1..=100).contains(&req.quality) || !matches!(req.caption.as_deref(), None | Some("name" | "exif")) {
        return Err(Error::Refused("export: long_edge 64..12000, quality 1..100, caption name|exif".into()));
    }
    let session = ctl.sessions.info()["name"].as_str().unwrap_or_default().to_string();
    let base = ctl.sessions.dir.join(&session);
    let mut rels = Vec::new();
    walk(&base.join("Captures"), "Captures", 3, &mut rels);
    let shots = rels.into_iter().map(|rel| Shot { ann: annotations::get(&ctl.sessions, &format!("session/{session}/{rel}")).unwrap_or_default(), rel }).collect();
    let mut shots = choose(&req, shots, kind != "sheet")?;
    if kind == "proofs" {
        shots = dedupe_twins(shots);
    }
    let mut g = TASK.lock().unwrap();
    if g.as_ref().is_some_and(|t| t.0.state == "running") {
        return Err(Error::Conflict("an export is already running".into()));
    }
    let id = NEXT.fetch_add(1, Ordering::Relaxed);
    let stop = Arc::new(AtomicBool::new(false));
    let total = shots.len() as u32 + (kind == "sheet" && req.png) as u32;
    *g = Some((Task { id, kind: kind.into(), state: "running", done: 0, total, msg: String::new(), outputs: vec![], errors: vec![] }, stop.clone()));
    drop(g);
    let ctl = ctl.clone();
    std::thread::spawn(move || {
        let res = work(&ctl, kind, &req, &session, &base, &shots, &stop);
        upd(|t| {
            t.state = match (&res, stop.load(Ordering::Relaxed)) {
                (Err(e), _) => {
                    t.errors.push(e.to_string());
                    "failed"
                }
                (_, true) => "cancelled",
                _ => "done",
            };
            t.msg = format!("{} written, {} errors", t.outputs.len(), t.errors.len());
        });
    });
    Ok(id)
}

fn work(ctl: &Ctl, kind: &str, req: &Req, session: &str, base: &Path, shots: &[Shot], stop: &AtomicBool) -> Result<()> {
    let done = |out: Option<String>, err: Option<String>| {
        upd(|t| {
            t.done += 1;
            t.outputs.extend(out);
            t.errors.extend(err);
        })
    };
    let mkdir = |d: &Path| std::fs::create_dir_all(d).map_err(|e| Error::Refused(format!("{}: {e}", d.display())));
    let rel_of = |p: &Path| p.strip_prefix(base).unwrap().to_string_lossy().into_owned();
    match kind {
        "collect" => {
            for s in shots.iter().take_while(|_| !stop.load(Ordering::Relaxed)) {
                let sub = s.rel.strip_prefix("Captures/").unwrap();
                let (subdir, name) = sub.rsplit_once('/').unwrap_or(("", sub));
                let dst = base.join("Selects").join(subdir);
                mkdir(&dst)?;
                let src = base.join(&s.rel);
                let mut files = vec![(name.to_string(), true)];
                files.extend(sidecars(&src).into_iter().map(|n| (n, false)));
                let (mut out, mut err) = (None, None);
                let mut own = false; // our image holds its own name in Selects (not `x-2`): its sidecars are ours
                for (n, suffix) in files {
                    // only Studio's .json is refreshed: an .xmp there may carry another app's edits (Lightroom develop)
                    let r = place(&src.with_file_name(&n), &dst, &n, suffix, own && n.ends_with(".json"));
                    if suffix {
                        own = same(&src, &dst.join(&n));
                    }
                    match r {
                        Ok(Some(p)) => {
                            let rel = rel_of(&p);
                            ctl.sessions.changed(session, &rel);
                            out = out.or(Some(rel));
                        }
                        Ok(None) => {}
                        Err(e) => err = Some(e.to_string()),
                    }
                }
                done(out, err);
            }
        }
        "proofs" => {
            let dir = base.join("Output");
            mkdir(&dir)?;
            for s in shots.iter().take_while(|_| !stop.load(Ordering::Relaxed)) {
                let src = base.join(&s.rel);
                let cap = match req.caption.as_deref() {
                    Some("name") => s.name().to_string(),
                    Some(_) => exif_caption(&src, s.name()),
                    None => String::new(),
                };
                let r = reserve(&dir, &format!("{}.jpg", s.stem())).and_then(|out| {
                    render(&src, &out, req.long_edge, req.quality, &cap, &req.watermark).inspect_err(|_| {
                        let _ = std::fs::remove_file(&out);
                    })?;
                    Ok(out)
                });
                match r {
                    Ok(out) => {
                        let rel = rel_of(&out);
                        ctl.sessions.changed(session, &rel);
                        done(Some(rel), None)
                    }
                    Err(e) => done(None, Some(format!("{}: {e}", s.name()))),
                }
            }
        }
        _ => {
            let dir = base.join("Output");
            mkdir(&dir)?;
            let tmp = std::env::temp_dir().join(format!("kp-sheet-{}-{}", std::process::id(), NEXT.fetch_add(1, Ordering::Relaxed)));
            mkdir(&tmp)?;
            struct Rm(PathBuf);
            impl Drop for Rm {
                fn drop(&mut self) {
                    let _ = std::fs::remove_dir_all(&self.0);
                }
            }
            let _rm = Rm(tmp.clone()); // every return below, `?` included, removes the thumbnails
            let (mut figs, mut thumbs) = (Vec::new(), Vec::new());
            for (i, s) in shots.iter().take_while(|_| !stop.load(Ordering::Relaxed)).enumerate() {
                let t = tmp.join(format!("{i}.jpg"));
                match render(&base.join(&s.rel), &t, 240, 75, "", "").and_then(|()| std::fs::read(&t).map_err(|e| Error::Refused(e.to_string()))) {
                    Ok(b) => {
                        figs.push(figure(s, &base64(&b)));
                        let info = format!("{}/5 {} {}", s.ann["rating"].as_u64().unwrap_or(0), s.ann["color"].as_str().unwrap_or(""), if s.ann["pick"] == json!(true) { "PICK" } else { "" });
                        thumbs.push((t, format!("{}\n{}", clean_text(s.name()), clean_text(info.trim()))));
                        done(None, None)
                    }
                    Err(e) => done(None, Some(format!("{}: {e}", s.name()))),
                }
            }
            if !stop.load(Ordering::Relaxed) {
                let out = reserve(&dir, "ContactSheet.html")?;
                if let Err(e) = std::fs::File::create(&out).and_then(|mut f| f.write_all(sheet_html(session, &crate::ptp::local_time(), &figs).as_bytes())) {
                    let _ = std::fs::remove_file(&out);
                    return Err(Error::Refused(format!("{}: {e}", out.display())));
                }
                let rel = rel_of(&out);
                ctl.sessions.changed(session, &rel);
                upd(|t| t.outputs.push(rel));
                if req.png && thumbs.is_empty() {
                    done(None, Some("ContactSheet.png: skipped, no thumbnail could be made".into()));
                } else if req.png {
                    let out = reserve(&dir, "ContactSheet.png")?;
                    let mut a: Vec<OsString> = vec!["montage".into()];
                    for (p, l) in &thumbs {
                        a.extend(["-label".into(), l.into(), p.into()]);
                    }
                    a.extend(["-tile", "5x", "-geometry", "240x240+8+8", "-background", "white", "-pointsize", "12"].map(OsString::from));
                    let mut o = OsString::from("png:");
                    o.push(&out);
                    a.push(o);
                    match run("magick", a) {
                        Ok(()) => {
                            let rel = rel_of(&out);
                            ctl.sessions.changed(session, &rel);
                            done(Some(rel), None)
                        }
                        Err(e) => {
                            let _ = std::fs::remove_file(&out);
                            done(None, Some(e.to_string()))
                        }
                    }
                }
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn shot(rel: &str, ann: Value) -> Shot {
        Shot { rel: rel.into(), ann }
    }
    fn tmp(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("kp-export-test-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn selection_rules() {
        let a = |r: u64, p: Value, c: Value| json!({"rating": r, "pick": p, "color": c});
        let req = |pick, min_star, color: Option<&str>| Req { pick, min_star, color: color.map(Into::into), ..Req::default() };
        assert!(wanted(&req(true, 0, None), &a(0, json!(true), Value::Null)));
        assert!(!wanted(&req(true, 0, None), &a(5, Value::Null, Value::Null)));
        assert!(wanted(&req(false, 3, None), &a(3, Value::Null, Value::Null)));
        assert!(!wanted(&req(false, 3, None), &a(2, Value::Null, Value::Null)));
        assert!(!wanted(&req(false, 1, None), &a(5, json!(false), Value::Null)), "a reject never");
        assert!(wanted(&req(true, 4, None), &a(4, Value::Null, Value::Null)), "pick or stars");
        assert!(!wanted(&req(false, 3, Some("red")), &a(5, Value::Null, json!("green"))));
        assert!(wanted(&req(false, 3, Some("red")), &a(5, Value::Null, json!("red"))));
        assert!(wanted(&req(false, 0, Some("red")), &a(0, Value::Null, json!("red"))), "colour alone");
        let s = || vec![shot("Captures/A/x.jpg", a(0, Value::Null, Value::Null))];
        assert!(choose(&req(false, 0, None), s(), true).is_err(), "criterion needed");
        assert_eq!(choose(&req(false, 0, None), s(), false).unwrap().len(), 1, "sheet takes all");
        assert!(choose(&req(false, 9, None), s(), false).is_err());
    }

    #[test]
    fn plan_twins_and_names() {
        let v = vec![shot("Captures/A/X.DNG", json!({})), shot("Captures/A/X.JPG", json!({})), shot("Captures/B/X.JPG", json!({}))];
        let k: Vec<String> = dedupe_twins(v).into_iter().map(|s| s.rel).collect();
        assert_eq!(k, ["Captures/A/X.DNG", "Captures/B/X.JPG"]);
        assert_eq!((numbered("X.jpg", 1), numbered("X.jpg", 3), numbered("X", 2)), ("X.jpg".into(), "X-3.jpg".into(), "X-2".into()));
    }

    #[test]
    fn contained_and_never_overwritten() {
        let d = tmp("place");
        let (src, dst) = (d.join("Captures"), d.join("Selects"));
        std::fs::create_dir_all(src.join("A/.hid")).unwrap();
        std::fs::create_dir_all(&dst).unwrap();
        std::fs::write(src.join("A/x.jpg"), b"one").unwrap();
        std::fs::write(src.join("A/x.jpg.json"), b"{}").unwrap();
        std::fs::write(src.join("A/.hid/y.jpg"), b"h").unwrap();
        std::fs::write(src.join("A/bad name.jpg"), b"h").unwrap();
        std::os::unix::fs::symlink("/etc/passwd", src.join("A/l.jpg")).unwrap();
        let mut v = vec![];
        walk(&src, "Captures", 3, &mut v);
        assert_eq!(v, ["Captures/A/x.jpg"], "hidden, unsafe and symlinked files are skipped");
        assert_eq!(sidecars(&src.join("A/x.jpg")), ["x.jpg.json"]);
        let f = src.join("A/x.jpg");
        assert_eq!(place(&f, &dst, "x.jpg", true, false).unwrap(), Some(dst.join("x.jpg")));
        assert_eq!(place(&f, &dst, "x.jpg", true, false).unwrap(), None, "same file again: skipped");
        std::fs::write(dst.join("y.jpg"), b"other").unwrap();
        std::fs::write(src.join("y.jpg"), b"mine").unwrap();
        assert_eq!(place(&src.join("y.jpg"), &dst, "y.jpg", true, false).unwrap(), Some(dst.join("y-2.jpg")));
        assert_eq!(std::fs::read(dst.join("y.jpg")).unwrap(), b"other");
        // same name and size, other bytes: another file; a copy with the same bytes: collected before
        std::fs::write(dst.join("z.jpg"), b"abcd").unwrap();
        std::fs::write(src.join("z.jpg"), b"wxyz").unwrap();
        assert_eq!(place(&src.join("z.jpg"), &dst, "z.jpg", true, false).unwrap(), Some(dst.join("z-2.jpg")));
        std::fs::write(dst.join("w.jpg"), b"same").unwrap();
        std::fs::write(src.join("w.jpg"), b"same").unwrap();
        assert_eq!(place(&src.join("w.jpg"), &dst, "w.jpg", true, false).unwrap(), None);
        assert_eq!(std::fs::read(src.join("A/x.jpg")).unwrap(), b"one", "Captures untouched");
        // a sidecar keeps its name: the same bytes are skipped, newer bytes replace it (annotations rewrite by rename)
        let j = src.join("A/x.jpg.json");
        assert_eq!(place(&j, &dst, "x.jpg.json", false, true).unwrap(), Some(dst.join("x.jpg.json")));
        assert_eq!(place(&j, &dst, "x.jpg.json", false, true).unwrap(), None);
        std::fs::write(src.join("A/.t"), br#"{"rating":4}"#).unwrap();
        std::fs::rename(src.join("A/.t"), &j).unwrap();
        assert_eq!(place(&j, &dst, "x.jpg.json", false, false).unwrap(), None, "not ours (or an .xmp): left alone");
        assert_eq!(std::fs::read(dst.join("x.jpg.json")).unwrap(), b"{}");
        assert_eq!(place(&j, &dst, "x.jpg.json", false, true).unwrap(), Some(dst.join("x.jpg.json")));
        assert_eq!(std::fs::read(dst.join("x.jpg.json")).unwrap(), br#"{"rating":4}"#);
        assert!(!dst.join(".x.jpg.json.part").exists());
        assert_eq!(reserve(&dst, "y.jpg").unwrap(), dst.join("y-3.jpg"));
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn magick_text_and_args() {
        assert_eq!(clean_text("@/etc/passwd 50%\n\\x"), " @/etc/passwd 50%%x");
        let a: Vec<String> = magick_args(Path::new("/s/x.jpg"), Path::new("/o/x.jpg"), 1600, 80, "x.jpg", "(c) me").iter().map(|o| o.to_string_lossy().into()).collect();
        assert_eq!(&a[..4], ["/s/x.jpg", "-auto-orient", "-resize", "1600x1600>"]);
        assert!(a.contains(&"SouthWest".into()) && a.contains(&"SouthEast".into()) && a.contains(&"(c) me".into()));
        assert_eq!(&a[a.len() - 3..], ["-quality", "80", "jpeg:/o/x.jpg"]);
        assert_eq!(magick_args(Path::new("/a"), Path::new("/b"), 100, 9, "", "").len(), 7, "no overlay without text");
    }

    #[test]
    fn base64_and_sheet() {
        assert_eq!((base64(b""), base64(b"f"), base64(b"fo"), base64(b"foo")), ("".into(), "Zg==".into(), "Zm8=".into(), "Zm9v".into()));
        let f = figure(&shot("Captures/A/x<1>.jpg", json!({"rating": 3, "pick": true, "color": "red", "note": "the note", "comments": [{"text": "<b>hi</b>"}]})), "AAAA");
        assert!(f.contains("<li>the note</li><li>&lt;b&gt;hi") && f.contains("★★★☆☆") && f.contains("PICK") && f.contains("&lt;b&gt;hi") && f.contains("x&lt;1&gt;.jpg") && !f.contains("<b>hi"));
    }
}
