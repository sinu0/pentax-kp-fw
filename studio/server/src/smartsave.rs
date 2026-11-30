//! SmartSave (docs/kp-studio-api.md "Sessions"): a session may name a second directory (backup drive,
//! Lightroom/Darktable watch folder); every file that changes under the session is copied there in the
//! background (temp name, fsync, rename), keeping the session-relative layout. Never deletes in the target.
use std::collections::{HashMap, HashSet, VecDeque};
use std::fs::File;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use serde_json::{Value, json};

use crate::ptp::{Error, Result};

const SYSTEM: [&str; 12] = ["etc", "usr", "bin", "sbin", "lib", "lib64", "boot", "proc", "sys", "dev", "var", "root"];

/// A target the user may pick: absolute, no `..`, not a system dir, creatable and writable, not inside
/// the sessions dir. Returns it canonical. `""` is not handled here (it clears the target).
pub fn validate(target: &str, sessions_dir: &Path) -> Result<PathBuf> {
    let bad = |m: &str| Error::Refused(format!("backup target {target:?}: {m}"));
    let p = Path::new(target);
    if !p.is_absolute() || p.components().any(|c| matches!(c, std::path::Component::ParentDir)) {
        return Err(bad("must be an absolute path without .."));
    }
    if p.components().count() < 2 || SYSTEM.iter().any(|s| p.starts_with(Path::new("/").join(s))) {
        return Err(bad("system directory"));
    }
    std::fs::create_dir_all(p).map_err(|e| bad(&format!("cannot create it: {e}")))?;
    let c = p.canonicalize().map_err(|e| bad(&e.to_string()))?;
    if c.components().count() < 2 || SYSTEM.iter().any(|s| c.starts_with(Path::new("/").join(s))) {
        return Err(bad("system directory"));
    }
    if sessions_dir.canonicalize().is_ok_and(|d| c.starts_with(d)) {
        return Err(bad("inside the sessions folder"));
    }
    let probe = c.join(format!(".smartsave-probe-{}", std::process::id()));
    std::fs::write(&probe, b"").map_err(|e| bad(&format!("not writable: {e}")))?;
    let _ = std::fs::remove_file(probe);
    Ok(c)
}

/// Sidecars (ratings, labels, comments; `.xmp` later) are rewritten in place by the session, so their copy is
/// an update of the same path. A capture is written once: other content at its path is another file.
const SIDECARS: [&str; 2] = [".json", ".xmp"];

/// `root/rel` written atomically; the same content already there is a done job. Other content there is
/// replaced for a sidecar, else kept and the copy gets `-2`, `-3`, ... before the extension. The root
/// itself must exist (an unplugged drive is an error, not a reason to create mount point directories).
pub fn copy_atomic(src: &Path, root: &Path, rel: &str) -> std::io::Result<PathBuf> {
    let update = SIDECARS.iter().any(|x| rel.ends_with(x));
    if !root.is_dir() {
        return Err(std::io::Error::new(std::io::ErrorKind::NotFound, format!("{} is not available", root.display())));
    }
    let dst = root.join(rel);
    let dir = dst.parent().unwrap();
    std::fs::create_dir_all(dir)?;
    let name = dst.file_name().unwrap().to_string_lossy().to_string();
    let (stem, ext) = name.rsplit_once('.').map_or((name.as_str(), String::new()), |(s, e)| (s, format!(".{e}")));
    let mut out = dst.clone();
    for n in 2.. {
        match same_content(src, &out) {
            Ok(true) => return Ok(out),
            Ok(false) if update => break, // the rename below replaces it atomically
            Ok(false) => out = dir.join(format!("{stem}-{n}{ext}")),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => break,
            Err(e) => return Err(e),
        }
    }
    let part = dir.join(format!(".{name}.smartsave.part"));
    let mut f = File::create(&part)?;
    std::io::copy(&mut File::open(src)?, &mut f)?; // streamed: a 66 MB DNG is not held in RAM
    f.sync_all()?;
    std::fs::rename(&part, &out)?;
    Ok(out)
}

/// Same bytes: sizes from metadata first, then both files compared in 64 KiB chunks.
pub(crate) fn same_content(a: &Path, b: &Path) -> std::io::Result<bool> {
    let mut left = std::fs::metadata(a)?.len();
    if std::fs::metadata(b)?.len() != left {
        return Ok(false);
    }
    let (mut fa, mut fb) = (File::open(a)?, File::open(b)?);
    let (mut x, mut y) = (vec![0u8; 1 << 16], vec![0u8; 1 << 16]);
    while left > 0 {
        let n = left.min(1 << 16) as usize;
        fa.read_exact(&mut x[..n])?;
        fb.read_exact(&mut y[..n])?;
        if x[..n] != y[..n] {
            return Ok(false);
        }
        left -= n as u64;
    }
    Ok(true)
}

struct Item {
    src: PathBuf,
    rel: String,
    root: PathBuf,
    /// changed again while queued (maybe mid-copy): copy once more after the current copy
    again: bool,
}

#[derive(Default)]
struct State {
    queue: VecDeque<Item>,
    last_error: Option<String>,
    copied: u64,
    /// Queued files gone from the session before their copy (nothing to copy).
    missing: u64,
    /// A target whose copy failed: (backoff, next try). Other targets go on meanwhile.
    backoff: HashMap<PathBuf, (Duration, Instant)>,
}

#[derive(Clone, Default)]
pub struct SmartSave(Arc<Mutex<State>>);

impl SmartSave {
    /// Starts the background worker (a pass every 0.5 s; failures back off 1 s .. 60 s).
    pub fn start() -> SmartSave {
        let s = SmartSave::default();
        let w = s.clone();
        std::thread::spawn(move || {
            loop {
                w.tick();
                std::thread::sleep(Duration::from_millis(500));
            }
        });
        s
    }

    /// A file under a session changed: queue its copy to `root` (already validated) unless queued.
    pub fn changed(&self, src: PathBuf, rel: &str, root: &Path) {
        let mut s = self.0.lock().unwrap();
        match s.queue.iter_mut().find(|i| i.src == src && i.root == root) {
            Some(i) => i.again = true,
            None => s.queue.push_back(Item { src, rel: rel.into(), root: root.into(), again: false }),
        }
    }

    /// One pass over the queue, in order per target: a target whose copy fails waits out its backoff
    /// (its later items wait behind it), while the items of other targets go on.
    pub fn tick(&self) {
        let now = Instant::now();
        let mut skip: HashSet<PathBuf> = self.0.lock().unwrap().backoff.iter().filter(|b| now < b.1.1).map(|b| b.0.clone()).collect();
        loop {
            let mut s = self.0.lock().unwrap();
            let Some(i) = s.queue.iter().find(|i| !skip.contains(&i.root)) else { return };
            let (src, root, rel) = (i.src.clone(), i.root.clone(), i.rel.clone());
            s.queue.iter_mut().find(|i| i.src == src && i.root == root).unwrap().again = false;
            drop(s); // the copy of a 25 MB RAW must not block status
            let r = if src.is_file() { copy_atomic(&src, &root, &rel).map(|_| true) } else { Ok(false) }; // a file deleted since is nothing to copy
            let mut s = self.0.lock().unwrap();
            match r {
                Ok(copied) => {
                    if let Some(p) = s.queue.iter().position(|i| i.src == src && i.root == root && !i.again) {
                        s.queue.remove(p);
                    }
                    *(if copied { &mut s.copied } else { &mut s.missing }) += 1;
                    s.backoff.remove(&root);
                    if s.backoff.is_empty() {
                        s.last_error = None;
                    }
                }
                Err(e) => {
                    s.last_error = Some(format!("{rel}: {e}"));
                    let wait = (s.backoff.get(&root).map_or(Duration::ZERO, |b| b.0) * 2).clamp(Duration::from_secs(1), Duration::from_secs(60));
                    s.backoff.insert(root.clone(), (wait, Instant::now() + wait));
                    skip.insert(root);
                }
            }
        }
    }

    /// For `/api/state`: `{"target", "queued", "copied", "missing", "last_error"}`.
    pub fn status(&self, target: &str) -> Value {
        let s = self.0.lock().unwrap();
        json!({"target": target, "queued": s.queue.len(), "copied": s.copied, "missing": s.missing, "last_error": s.last_error})
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("kp-smartsave-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn validation() {
        let t = tmp("val");
        let sess = t.join("sessions");
        std::fs::create_dir_all(&sess).unwrap();
        let ok = validate(t.join("backup/new").to_str().unwrap(), &sess).unwrap();
        assert!(ok.is_dir());
        for bad in ["relative/dir", "/", "/etc", "/etc/kp", "/usr/local", "/tmp/../etc"] {
            assert!(validate(bad, &sess).is_err(), "{bad}");
        }
        assert!(validate(sess.join("A/Captures").to_str().unwrap(), &sess).is_err());
        let file = t.join("a_file");
        std::fs::write(&file, "x").unwrap();
        assert!(validate(file.to_str().unwrap(), &sess).is_err());
        std::fs::remove_dir_all(t).unwrap();
    }

    #[test]
    fn atomic_copy_and_collision() {
        let t = tmp("copy");
        let (src, root) = (t.join("a.dng"), t.join("drive"));
        std::fs::create_dir_all(&root).unwrap();
        std::fs::write(&src, "one").unwrap();
        let p = copy_atomic(&src, &root, "Captures/L/a.dng").unwrap();
        assert_eq!(p, root.join("Captures/L/a.dng"));
        assert_eq!(copy_atomic(&src, &root, "Captures/L/a.dng").unwrap(), p); // same content: no new file
        std::fs::write(&src, "two").unwrap();
        assert_eq!(copy_atomic(&src, &root, "Captures/L/a.dng").unwrap(), root.join("Captures/L/a-2.dng"));
        std::fs::write(&src, "three").unwrap();
        assert_eq!(copy_atomic(&src, &root, "Captures/L/a.dng").unwrap(), root.join("Captures/L/a-3.dng"));
        assert_eq!(std::fs::read_to_string(&p).unwrap(), "one"); // never overwritten
        let names: Vec<_> = std::fs::read_dir(root.join("Captures/L")).unwrap().map(|e| e.unwrap().file_name()).collect();
        assert_eq!(names.len(), 3, "no .part left: {names:?}");
        // a sidecar update replaces its copy, no `-2`
        let side = t.join("a.dng.json");
        std::fs::write(&side, r#"{"rating":1}"#).unwrap();
        let sp = copy_atomic(&side, &root, "Captures/L/a.dng.json").unwrap();
        std::fs::write(&side, r#"{"rating":4}"#).unwrap();
        assert_eq!(copy_atomic(&side, &root, "Captures/L/a.dng.json").unwrap(), sp);
        assert_eq!(std::fs::read_to_string(&sp).unwrap(), r#"{"rating":4}"#);
        let names: Vec<_> = std::fs::read_dir(root.join("Captures/L")).unwrap().map(|e| e.unwrap().file_name()).collect();
        assert_eq!(names.len(), 4, "{names:?}");
        assert!(copy_atomic(&src, &t.join("unplugged"), "a.dng").is_err());
        assert!(!t.join("unplugged").exists());
        std::fs::remove_dir_all(t).unwrap();
    }

    #[test]
    fn retry_queue() {
        let t = tmp("retry");
        let (src, root) = (t.join("a.dng"), t.join("drive"));
        std::fs::write(&src, "x").unwrap();
        let s = SmartSave::default();
        s.changed(src.clone(), "Captures/a.dng", &root);
        s.changed(src.clone(), "Captures/a.dng", &root); // queued once, marked changed again
        assert!(s.0.lock().unwrap().queue.iter().all(|i| i.again));
        s.tick();
        let st = s.status("t");
        assert_eq!(st["queued"], 1);
        assert!(st["last_error"].as_str().unwrap().contains("not available"));
        s.tick(); // inside the backoff: nothing happens
        std::fs::create_dir_all(&root).unwrap();
        s.0.lock().unwrap().backoff.values_mut().for_each(|b| b.1 = Instant::now()); // the drive is back and the wait is over
        s.tick();
        let st = s.status("t");
        assert_eq!((st["queued"].as_u64(), st["copied"].as_u64(), st["last_error"].is_null()), (Some(0), Some(1), true));
        assert!(root.join("Captures/a.dng").is_file());
        std::fs::remove_dir_all(t).unwrap();
    }

    #[test]
    fn stuck_target_does_not_block_others_and_missing_is_not_copied() {
        let t = tmp("targets");
        let (a, b, gone, old, new) = (t.join("a.dng"), t.join("b.dng"), t.join("gone.dng"), t.join("unplugged"), t.join("drive"));
        std::fs::write(&a, "a").unwrap();
        std::fs::write(&b, "b").unwrap();
        std::fs::create_dir_all(&new).unwrap();
        let s = SmartSave::default();
        s.changed(a.clone(), "Captures/a.dng", &old); // an old session's target, drive unplugged
        s.changed(b.clone(), "Captures/b.dng", &old);
        s.changed(b.clone(), "Captures/b.dng", &new);
        s.changed(gone.clone(), "Captures/gone.dng", &new);
        s.tick();
        let st = s.status("t");
        assert_eq!((st["queued"].as_u64(), st["copied"].as_u64(), st["missing"].as_u64()), (Some(2), Some(1), Some(1)), "{st}");
        assert!(new.join("Captures/b.dng").is_file() && !new.join("Captures/gone.dng").exists());
        assert!(st["last_error"].as_str().unwrap().contains("not available"));
        let q: Vec<_> = s.0.lock().unwrap().queue.iter().map(|i| i.src.clone()).collect();
        assert_eq!(q, [a, b], "the stuck target keeps its order");
        std::fs::remove_dir_all(t).unwrap();
    }

    #[test]
    fn same_content_streams_and_compares_sizes() {
        let t = tmp("same");
        let (x, y) = (t.join("x"), t.join("y"));
        let big: Vec<u8> = (0..200_000u32).map(|i| i as u8).collect();
        std::fs::write(&x, &big).unwrap();
        std::fs::write(&y, &big).unwrap();
        assert!(same_content(&x, &y).unwrap());
        let mut other = big.clone();
        other[150_000] ^= 1; // differs in the third chunk
        std::fs::write(&y, &other).unwrap();
        assert!(!same_content(&x, &y).unwrap());
        std::fs::write(&y, &big[..1000]).unwrap();
        assert!(!same_content(&x, &y).unwrap());
        assert_eq!(same_content(&x, &t.join("none")).unwrap_err().kind(), std::io::ErrorKind::NotFound);
        std::fs::remove_dir_all(t).unwrap();
    }
}
