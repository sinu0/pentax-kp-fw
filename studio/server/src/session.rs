//! Studio sessions (docs/kp-studio-api.md "Sessions"): project folders under `--sessions-dir`
//! (`<name>/Captures/<sub>/`, `Selects/`, `Output/`, `Trash/`), the capture naming template, and the
//! download index keyed by the camera path (`<name>/session.json`), so IMGP0001.PEF from two DCIM
//! folders are two files.
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use serde::{Deserialize, Serialize};
use serde_json::{Value, json};

use crate::files::safe_name;
use crate::ptp::{Error, Result, norm_cam_path};

pub const DEFAULT_TEMPLATE: &str = "{session}_{sub}_{seq:04}";
const FOLDERS: [&str; 4] = ["Captures", "Selects", "Output", "Trash"];
/// The thumb and RAW caches share the default sessions dir.
const RESERVED: [&str; 2] = ["thumbs", "raw"];
/// A rendered stem leaves room for a collision suffix and the extension within safe_name's 64.
const MAX_STEM: usize = 48;

#[derive(Serialize, Deserialize, Clone, Debug, PartialEq)]
#[serde(default)]
pub struct Meta {
    pub template: String,
    pub sub: String,
    /// The last sequence number given out.
    pub seq: u32,
    /// Normalized camera path -> the file under the session folder (`Captures/Look1/X_0001.DNG`).
    pub files: BTreeMap<String, String>,
    /// SmartSave target directory (smartsave.rs), `""` = none.
    pub backup: String,
}

impl Default for Meta {
    fn default() -> Self {
        Meta { template: DEFAULT_TEMPLATE.into(), sub: String::new(), seq: 0, files: BTreeMap::new(), backup: String::new() }
    }
}

pub struct Sessions {
    pub dir: PathBuf,
    cur: Mutex<(String, Meta)>,
    /// One download at a time, so a name is picked and written before the next one picks.
    pub dl: tokio::sync::Mutex<()>,
    pub smart: crate::smartsave::SmartSave,
}

/// What the template tokens stand for.
pub struct Vars<'a> {
    pub session: &'a str,
    pub sub: &'a str,
    pub date: &'a str,
    pub seq: u32,
    pub orig: &'a str,
    pub iso: Option<u64>,
    pub lens: Option<String>,
}

/// The template with its tokens filled in, as a file stem (no extension): characters outside
/// `A-Za-z0-9._-` become `-`, empty tokens leave no doubled or trailing `_`.
pub fn render(template: &str, v: &Vars) -> Result<String> {
    let bad = || Error::Refused(format!("bad naming template {template:?}: tokens {{session}} {{sub}} {{date}} {{seq}} {{seq:04}} {{orig}} {{iso}} {{lens}}"));
    if template.is_empty() || template.len() > 128 {
        return Err(bad());
    }
    let mut out = String::new();
    let mut rest = template;
    while let Some(i) = rest.find(['{', '}']) {
        out.push_str(&rest[..i]);
        let end = rest[i..].find('}').filter(|_| rest.as_bytes()[i] == b'{').ok_or_else(bad)? + i;
        let tok = &rest[i + 1..end];
        match tok.split_once(':') {
            Some(("seq", w)) => {
                let w: usize = w.parse().ok().filter(|&w| w <= 9).ok_or_else(bad)?;
                out.push_str(&format!("{:0w$}", v.seq));
            }
            Some(_) => return Err(bad()),
            None => match tok {
                "session" => out.push_str(v.session),
                "sub" => out.push_str(v.sub),
                "date" => out.push_str(v.date),
                "seq" => out.push_str(&v.seq.to_string()),
                "orig" => out.push_str(v.orig),
                "iso" => out.push_str(&v.iso.map(|i| i.to_string()).unwrap_or_default()),
                "lens" => out.push_str(v.lens.as_deref().unwrap_or("")),
                _ => return Err(bad()),
            },
        }
        rest = &rest[end + 1..];
    }
    out.push_str(rest);
    let clean: String = out.chars().map(|c| if c.is_ascii_alphanumeric() || "._-".contains(c) { c } else { '-' }).collect();
    let mut stem = clean.split('_').filter(|s| !s.is_empty()).collect::<Vec<_>>().join("_");
    stem = stem.trim_start_matches(['.', '-']).to_string();
    stem.truncate(MAX_STEM);
    Ok(if stem.is_empty() { v.orig.to_string() } else { stem })
}

/// A session or Look/SKU name: a safe file name that is not a cache folder.
pub fn session_name(n: &str) -> Result<&str> {
    let n = safe_name(n)?;
    if RESERVED.contains(&n.to_ascii_lowercase().as_str()) {
        return Err(Error::Refused(format!("{n:?} is reserved")));
    }
    Ok(n)
}

/// The first of `stem.ext`, `stem-2.ext`, ... that is neither on disk nor claimed in `taken`.
fn free_name(dir: &Path, rel_dir: &str, stem: &str, ext: &str, taken: &BTreeMap<String, String>) -> String {
    (1..)
        .map(|i| if i == 1 { format!("{stem}{ext}") } else { format!("{stem}-{i}{ext}") })
        .find(|n| {
            let rel = format!("{rel_dir}/{n}");
            !dir.join(&rel).exists() && !dir.join(format!("{rel}.part")).exists() && !taken.values().any(|v| *v == rel)
        })
        .unwrap()
}

impl Sessions {
    /// The session last selected (`<dir>/current`), else one named by today's date. Writes nothing.
    pub fn open(dir: PathBuf) -> Sessions {
        let name = std::fs::read_to_string(dir.join("current"))
            .ok()
            .map(|s| s.trim().to_string())
            .filter(|n| session_name(n).is_ok() && dir.join(n).join("session.json").is_file())
            .unwrap_or_else(|| crate::ptp::local_time()[..10].to_string());
        let meta = Self::load(&dir, &name);
        let s = Sessions { dir, cur: Mutex::new((name, meta)), dl: tokio::sync::Mutex::new(()), smart: crate::smartsave::SmartSave::start() };
        s.requeue(); // the queue lives in memory: after a restart the files still missing on the target are found again
        s
    }

    /// Queue every file of the current session (and its sidecars) for its SmartSave target, if it has one; files
    /// already there with the same content are done jobs (`copy_atomic`).
    fn requeue(&self) {
        let (name, files, root) = {
            let cur = self.cur.lock().unwrap();
            (cur.0.clone(), cur.1.files.clone(), PathBuf::from(&cur.1.backup))
        };
        if root.as_os_str().is_empty() {
            return; // SmartSave off: nothing to copy
        }
        let size = |p: &Path| std::fs::metadata(p).map(|m| m.len()).ok();
        for rel in files.values() {
            // shortcut: an image of the same size on the target counts as copied (a byte compare of a whole session on
            // every start is GBs); a same-size different file there would be missed, names are session-unique
            if size(&root.join(rel)).is_none_or(|n| Some(n) != size(&self.dir.join(&name).join(rel))) {
                self.changed(&name, rel);
            }
            self.changed(&name, &format!("{rel}.json")); // its annotations sidecars; SmartSave skips a missing one
            self.changed(&name, &crate::xmp::rel_for(rel));
        }
    }

    fn load(dir: &Path, name: &str) -> Meta {
        std::fs::read(dir.join(name).join("session.json")).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default()
    }

    /// The session's folders and `session.json` (written to a temp file, then renamed).
    fn save(&self, name: &str, meta: &Meta) -> Result<()> {
        let d = self.dir.join(name);
        let io = |e: std::io::Error| Error::Refused(format!("cannot write {}: {e}", d.display()));
        for f in FOLDERS {
            std::fs::create_dir_all(d.join(f)).map_err(io)?;
        }
        let tmp = d.join("session.json.part");
        std::fs::write(&tmp, serde_json::to_vec_pretty(meta).unwrap()).map_err(io)?;
        std::fs::rename(&tmp, d.join("session.json")).map_err(io)?;
        std::fs::write(self.dir.join("current"), name).map_err(io)
    }

    /// Session names (folders with a `session.json`), sorted.
    pub fn list(&self) -> Vec<String> {
        let mut v: Vec<String> = std::fs::read_dir(&self.dir)
            .into_iter()
            .flatten()
            .flatten()
            .filter(|e| e.path().join("session.json").is_file())
            .filter_map(|e| e.file_name().into_string().ok())
            .collect();
        v.sort();
        v
    }

    /// `POST /api/sessions`: a new session, which becomes the current one.
    pub fn create(&self, name: &str) -> Result<Value> {
        let name = session_name(name)?;
        if self.dir.join(name).join("session.json").exists() {
            return Err(Error::Conflict(format!("session {name} exists")));
        }
        let meta = Meta::default();
        self.save(name, &meta)?;
        *self.cur.lock().unwrap() = (name.into(), meta);
        Ok(self.info())
    }

    /// `POST /api/session/select`: an existing session becomes the current one.
    pub fn select(&self, name: &str) -> Result<Value> {
        let name = session_name(name)?;
        if !self.dir.join(name).join("session.json").is_file() {
            return Err(Error::Refused(format!("no session {name}")));
        }
        let meta = Self::load(&self.dir, name);
        self.save(name, &meta)?;
        *self.cur.lock().unwrap() = (name.into(), meta);
        self.requeue();
        Ok(self.info())
    }

    /// `POST /api/session`: the current session's naming template and/or Look/SKU (`""` = none).
    pub fn set(&self, template: Option<&str>, sub: Option<&str>) -> Result<Value> {
        let mut cur = self.cur.lock().unwrap();
        let mut meta = cur.1.clone();
        if let Some(t) = template {
            render(t, &Vars { session: "s", sub: "", date: "", seq: 1, orig: "o", iso: None, lens: None })?;
            meta.template = t.into();
        }
        if let Some(s) = sub {
            if !s.is_empty() {
                session_name(s)?;
            }
            meta.sub = s.into();
        }
        self.save(&cur.0, &meta)?;
        cur.1 = meta;
        drop(cur);
        Ok(self.info())
    }

    /// `POST /api/session {"backup": ...}`: the SmartSave target (`""` = off). The files the session has
    /// so far are queued too (a drive plugged in later still gets them).
    pub fn set_backup(&self, target: &str) -> Result<Value> {
        let t = if target.is_empty() { String::new() } else { crate::smartsave::validate(target, &self.dir)?.to_string_lossy().into() };
        let mut cur = self.cur.lock().unwrap();
        let mut meta = cur.1.clone();
        meta.backup = t;
        self.save(&cur.0, &meta)?;
        cur.1 = meta;
        drop(cur);
        self.requeue(); // the files so far too (a drive plugged in later still gets them)
        Ok(self.info())
    }

    /// A file under a session (`Captures/Look/X.DNG`, a sidecar, ...) changed: SmartSave copies it
    /// when that session has a backup target.
    pub fn changed(&self, session: &str, rel: &str) {
        let (name, m) = &*self.cur.lock().unwrap();
        if name == session && !m.backup.is_empty() {
            self.smart.changed(self.dir.join(name).join(rel), rel, Path::new(&m.backup));
        }
    }

    /// The current session for `/api/state`: name, template, sub, seq and the Look/SKU folders so far.
    pub fn info(&self) -> Value {
        let (name, m) = &*self.cur.lock().unwrap();
        let mut subs: Vec<String> = std::fs::read_dir(self.dir.join(name).join("Captures"))
            .into_iter()
            .flatten()
            .flatten()
            .filter(|e| e.path().is_dir())
            .filter_map(|e| e.file_name().into_string().ok())
            .collect();
        subs.sort();
        json!({"name": name, "template": m.template, "sub": m.sub, "seq": m.seq, "subs": subs, "backup": self.smart.status(&m.backup)})
    }

    /// `session/<session>/<folder>/.../<file>` -> the file under the sessions dir (it need not exist):
    /// every part a safe name, so nothing leaves the sessions dir.
    pub fn path(&self, local: &str) -> Result<PathBuf> {
        let bad = || Error::Refused(format!("not a session file: {local:?}"));
        let parts: Vec<&str> = local.strip_prefix("session/").ok_or_else(bad)?.split('/').collect();
        if parts.len() < 2 || parts.iter().any(|p| safe_name(p).is_err()) {
            return Err(bad());
        }
        Ok(parts.iter().fold(self.dir.clone(), |d, p| d.join(p)))
    }

    /// The current session's downloaded files (`session/<name>/<rel>`, on disk) from its index: what a
    /// /client viewer may see, never another session's files or the camera.
    pub fn current_files(&self) -> Vec<(String, PathBuf)> {
        let (name, m) = &*self.cur.lock().unwrap();
        let d = self.dir.join(name);
        let ok = |r: &&String| r.split('/').all(|p| safe_name(p).is_ok()) && d.join(r).is_file();
        m.files.values().filter(ok).map(|r| (format!("session/{name}/{r}"), d.join(r))).collect()
    }

    /// `local` when it is one of `current_files`.
    pub fn current_file(&self, local: &str) -> Result<PathBuf> {
        let f = {
            let (name, m) = &*self.cur.lock().unwrap();
            local
                .strip_prefix(&format!("session/{name}/"))
                .filter(|r| r.split('/').all(|p| safe_name(p).is_ok()) && m.files.values().any(|x| x == r))
                .map(|r| self.dir.join(name).join(r))
        };
        f.filter(|p| p.is_file()).ok_or_else(|| Error::Refused(format!("not a file of the current session: {local:?}")))
    }

    /// The current session's copy of a camera file, when it is downloaded.
    pub fn local_of(&self, cam: &str) -> Option<String> {
        let (name, m) = &*self.cur.lock().unwrap();
        let rel = m.files.get(&norm_cam_path(cam))?;
        self.dir.join(name).join(rel).is_file().then(|| format!("session/{name}/{rel}"))
    }

    /// `cam` now names another photo: its old local file stays in the index under `cam#old-N` (the client list and
    /// annotations keep it), and a new download of `cam` takes a new name.
    pub fn forget(&self, cam: &str) {
        let key = norm_cam_path(cam);
        let files = &mut self.cur.lock().unwrap().1.files;
        // the whole old shot: its RAW+JPEG twin too, else the new photo would pair with the old one's stem
        let stem = key.rsplit_once('.').map_or(key.clone(), |k| format!("{}.", k.0));
        let old: Vec<String> = files.keys().filter(|k| **k == key || (k.starts_with(&stem) && !k[stem.len()..].contains(['\\', '#']))).cloned().collect();
        for k in old {
            let rel = files.remove(&k).unwrap();
            let n = (1..).find(|n| !files.contains_key(&format!("{k}#old-{n}"))).unwrap();
            files.insert(format!("{k}#old-{n}"), rel);
        }
    }

    /// Where a new download of `cam` goes: the name it got before (a failed write), the same stem
    /// as its RAW+JPEG twin, or the template with the next sequence number; a taken name gets a
    /// `-2`, `-3` suffix. Recorded in the index at once: (local, file).
    pub fn target(&self, cam: &str, exif: Option<&Value>) -> Result<(String, PathBuf)> {
        let key = norm_cam_path(cam);
        let base = key.rsplit('\\').next().unwrap_or("");
        safe_name(base)?;
        let (orig, ext) = base.rsplit_once('.').map(|(s, e)| (s, format!(".{e}"))).unwrap_or((base, String::new()));
        // before the lock: the first call reads exiftool's lens table (~0.4 s), which must not hold up the session;
        // only for a new stem (no entry, no twin) of a template that asks for {lens}
        let need_lens = {
            let cur = self.cur.lock().unwrap();
            let (t, files) = (&cur.1.template, &cur.1.files);
            let twin = key.rsplit_once('.').map(|k| format!("{}.", k.0));
            t.contains("{lens}") && !files.contains_key(&key) && !files.keys().any(|k| twin.as_ref().is_some_and(|t| k.starts_with(t.as_str()) && !k[t.len()..].contains(['\\', '#'])))
        };
        let lens_named = exif.and_then(|e| e["lens_type"].as_str()).filter(|_| need_lens).and_then(crate::files::lens_name);
        let mut cur = self.cur.lock().unwrap();
        let name = cur.0.clone();
        let mut m = cur.1.clone();
        let sdir = self.dir.join(&name);
        let rel = if let Some(r) = m.files.get(&key) {
            r.clone()
        } else {
            let twin = key.rsplit_once('.').map(|k| format!("{}.", k.0));
            let twin = m.files.iter().find(|(k, _)| twin.as_ref().is_some_and(|t| k.starts_with(t.as_str()) && !k[t.len()..].contains(['\\', '#'])));
            let (rel_dir, stem) = match twin {
                Some((_, r)) => {
                    let (d, f) = r.rsplit_once('/').unwrap_or(("Captures", r));
                    (d.to_string(), f.rsplit_once('.').map_or(f, |x| x.0).to_string())
                }
                None => {
                    m.seq += 1;
                    // the lens by name (exiftool's table, only when the template asks), else the focal length
                    let lens = lens_named.clone().or_else(|| exif.and_then(|e| e["focal_mm"].as_u64()).map(|f| format!("{f}mm")));
                    let date = &crate::ptp::local_time()[..10];
                    let v = Vars { session: &name, sub: &m.sub, date, seq: m.seq, orig, iso: exif.and_then(|e| e["iso"].as_u64()), lens };
                    let stem = render(&m.template, &v)?;
                    (if m.sub.is_empty() { "Captures".to_string() } else { format!("Captures/{}", m.sub) }, stem)
                }
            };
            format!("{rel_dir}/{}", free_name(&sdir, &rel_dir, &stem, &ext, &m.files))
        };
        m.files.insert(key, rel.clone());
        self.save(&name, &m)?;
        cur.1 = m;
        Ok((format!("session/{name}/{rel}"), sdir.join(&rel)))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn vars<'a>(sub: &'a str, seq: u32) -> Vars<'a> {
        Vars { session: "Shoot1", sub, date: "2026-11-28", seq, orig: "IMGP0001", iso: Some(400), lens: Some("35mm".into()) }
    }

    #[test]
    fn templates() {
        assert_eq!(render(DEFAULT_TEMPLATE, &vars("LookA", 7)).unwrap(), "Shoot1_LookA_0007");
        assert_eq!(render(DEFAULT_TEMPLATE, &vars("", 7)).unwrap(), "Shoot1_0007"); // no "__"
        assert_eq!(render("{date}_{orig}_ISO{iso}_{lens}_{seq}", &vars("", 12)).unwrap(), "2026-11-28_IMGP0001_ISO400_35mm_12");
        assert_eq!(render("a b/c\\d {seq:2}", &vars("", 3)).unwrap(), "a-b-c-d-03");
        assert_eq!(render("{sub}", &vars("", 1)).unwrap(), "IMGP0001"); // empty -> the card's name
        assert_eq!(render("..{session}", &vars("", 1)).unwrap(), "Shoot1");
        assert_eq!(render(&"x".repeat(100), &vars("", 1)).unwrap().len(), MAX_STEM);
        for bad in ["", "{nope}", "{seq:x}", "{seq:99}", "{iso:2}", "a{b", "a}b", "{"] {
            assert!(render(bad, &vars("", 1)).is_err(), "{bad}");
        }
    }

    #[test]
    fn names() {
        assert!(session_name("Client_2026-11-28").is_ok());
        for bad in ["", "..", ".x", "a/b", "a\\b", "x y", "thumbs", "RAW", &"x".repeat(65)] {
            assert!(session_name(bad).is_err(), "{bad}");
        }
    }

    fn tmp(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("kp-sess-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        d
    }

    #[test]
    fn paths_stay_inside() {
        let s = Sessions::open(PathBuf::from("/s"));
        assert_eq!(s.path("session/A/Captures/L/x.DNG").unwrap(), PathBuf::from("/s/A/Captures/L/x.DNG"));
        for bad in ["session/A", "session/../x", "session/A/../../x", "session/A//x", "session/A/.x", "x/A/b", "session//etc/passwd", "session/A/b\\..\\c"] {
            assert!(s.path(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn smartsave_queue_found_again_after_a_restart() {
        let (d, t) = (tmp("ss-src"), tmp("ss-dst"));
        let s = Sessions::open(d.clone());
        s.create("Shoot1").unwrap();
        let (_, f) = s.target("C:\\DCIM\\100PENTX\\IMGP0001.PEF", None).unwrap();
        std::fs::create_dir_all(f.parent().unwrap()).unwrap();
        std::fs::write(&f, b"raw").unwrap();
        // the target was set while its drive was away: nothing copied, then Studio stops
        let gone = t.join("drive");
        s.set_backup(gone.to_str().unwrap()).unwrap();
        std::fs::remove_dir_all(&gone).unwrap();
        drop(s);
        std::fs::create_dir_all(&gone).unwrap(); // the drive is back before the next start
        let s2 = Sessions::open(d.clone());
        let want = gone.join(f.strip_prefix(d.join("Shoot1")).unwrap());
        for _ in 0..100 {
            if want.is_file() {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(50));
        }
        assert_eq!(std::fs::read(&want).unwrap(), b"raw", "{}", s2.info());
        let _ = (std::fs::remove_dir_all(&d), std::fs::remove_dir_all(&t)); // /tmp is RAM here
    }

    #[test]
    fn downloads_keyed_by_camera_path_and_never_overwrite() {
        let d = tmp("dl");
        let s = Sessions::open(d.clone());
        s.create("Shoot1").unwrap();
        s.set(None, Some("LookA")).unwrap();
        let (l1, f1) = s.target("C:\\DCIM\\100PENTX\\IMGP0001.PEF", Some(&json!({"iso": 100}))).unwrap();
        assert_eq!(l1, "session/Shoot1/Captures/LookA/Shoot1_LookA_0001.PEF");
        std::fs::create_dir_all(f1.parent().unwrap()).unwrap(); // files::download makes it
        std::fs::write(&f1, b"a").unwrap();
        // the same name in another DCIM folder is another file
        let (l2, _) = s.target("C:\\DCIM\\101PENTX\\IMGP0001.PEF", None).unwrap();
        assert_eq!(l2, "session/Shoot1/Captures/LookA/Shoot1_LookA_0002.PEF");
        // its JPEG twin keeps the stem
        let (l3, _) = s.target("C:\\DCIM\\100PENTX\\IMGP0001.JPG", None).unwrap();
        assert_eq!(l3, "session/Shoot1/Captures/LookA/Shoot1_LookA_0001.JPG");
        assert_eq!(s.local_of("C:\\DCIM\\100PENTX\\IMGP0001.PEF").as_deref(), Some(l1.as_str()));
        assert_eq!(s.local_of("C:\\DCIM\\101PENTX\\IMGP0001.PEF"), None); // not written yet
        // a file already there (e.g. after a seq reset) is never overwritten
        s.set(Some("{session}_{sub}_{seq:04}"), Some("")).unwrap();
        std::fs::write(d.join("Shoot1/Captures/Shoot1_0003.PEF"), b"x").unwrap();
        let (l4, _) = s.target("C:\\DCIM\\100PENTX\\IMGP0002.PEF", None).unwrap();
        assert_eq!(l4, "session/Shoot1/Captures/Shoot1_0003-2.PEF");
        // the counter and the index survive a restart
        let s2 = Sessions::open(d.clone());
        assert_eq!(s2.info()["seq"], 3);
        assert_eq!(s2.info()["subs"], json!(["LookA"]));
        assert_eq!(s2.local_of("C:\\DCIM\\100PENTX\\IMGP0001.PEF").as_deref(), Some(l1.as_str()));
        assert!(d.join("Shoot1/Selects").is_dir() && d.join("Shoot1/Trash").is_dir());
        // sessions: create twice is a conflict, select needs an existing one
        assert!(matches!(s2.create("Shoot1"), Err(Error::Conflict(_))));
        assert!(s2.select("Nope").is_err() && s2.select("../x").is_err() && s2.set(None, Some("a/b")).is_err());
        s2.create("Shoot2").unwrap();
        assert_eq!(s2.list(), ["Shoot1", "Shoot2"]);
        assert_eq!(s2.local_of("C:\\DCIM\\100PENTX\\IMGP0001.PEF"), None);
        s2.select("Shoot1").unwrap();
        assert_eq!(s2.info()["name"], "Shoot1");
        // a new photo on the same camera path (card formatted): forgotten, it gets a new name, the old file stays
        s2.forget("C:\\DCIM\\100PENTX\\IMGP0001.PEF");
        assert_eq!(s2.local_of("C:\\DCIM\\100PENTX\\IMGP0001.PEF"), None);
        assert!(s2.current_files().iter().any(|f| f.0 == l1), "the old photo stays in the session");
        let (l5, _) = s2.target("C:\\DCIM\\100PENTX\\IMGP0001.PEF", None).unwrap();
        assert_ne!(l5, l1);
        // a fresh name, not the old shot's stem (neither its own #old entry nor its old JPEG twin)
        assert!(!l5.contains("Shoot1_LookA_0001"), "{l5}");
        std::fs::remove_dir_all(&d).unwrap();
    }
}
