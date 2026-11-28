//! Per-shot annotations of the session files: star rating, pick/reject, colour label and text comments.
//! Stored as `<file>.json` next to the session file (the format `/api/rate` always wrote, extended); every
//! write goes to SmartSave (`Sessions::changed`), which replaces the sidecar's copy in the backup target.
//! shortcut: JSON sidecars; the XMP sidecar work swaps the storage behind `get`/`set` and keeps this interface.
use std::path::PathBuf;
use std::sync::Mutex;

use serde_json::{Map, Value, json};

use crate::ptp::{Error, Result};
use crate::session::Sessions;

/// Colour labels (Lightroom's set, so they map onto `xmp:Label` later).
pub const COLORS: [&str; 5] = ["red", "yellow", "green", "blue", "purple"];
const MAX_COMMENT: usize = 500;
const MAX_COMMENTS: usize = 200;

/// One writer at a time: `set` is read-modify-write and the main UI and clients annotate at once.
static LOCK: Mutex<()> = Mutex::new(());

/// The sidecar of a downloaded session file (`session/<session>/Captures/.../X.DNG`, checked by
/// `Sessions::path`): its path, the session and its session-relative path (for SmartSave).
fn sidecar(sess: &Sessions, local: &str) -> Result<(PathBuf, String, String)> {
    let f = sess.path(local)?;
    if !f.is_file() {
        return Err(Error::Refused(format!("{local} is not downloaded")));
    }
    let (s, rel) = local.strip_prefix("session/").and_then(|l| l.split_once('/')).unwrap(); // path() checked the form
    Ok((f.with_file_name(format!("{}.json", f.file_name().unwrap().to_string_lossy())), s.into(), format!("{rel}.json")))
}

/// Every field present, with its default: `{"rating": 0..5, "pick": true|false|null, "color": "red"|..|null, "comments": [...]}`.
fn normalize(v: &Value) -> Value {
    let color = v["color"].as_str().filter(|c| COLORS.contains(c));
    json!({
        "rating": v["rating"].as_u64().filter(|r| *r <= 5).unwrap_or(0),
        "pick": v["pick"].as_bool(),
        "color": color,
        "comments": v["comments"].as_array().cloned().unwrap_or_default(),
    })
}

/// The annotations of a downloaded session file.
pub fn get(sess: &Sessions, local: &str) -> Result<Value> {
    let (side, ..) = sidecar(sess, local)?;
    let v = std::fs::read(side).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default();
    Ok(normalize(&v))
}

/// Applies `patch` (see `merge`) and returns the stored result.
pub fn set(sess: &Sessions, local: &str, patch: &Value, from: &str) -> Result<Value> {
    let (side, s, rel) = sidecar(sess, local)?;
    let _g = LOCK.lock().unwrap_or_else(|e| e.into_inner());
    let old = std::fs::read(&side).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default();
    let new = merge(&old, patch, from, &crate::ptp::local_time())?;
    let tmp = side.with_extension("json.tmp");
    let io = |e: std::io::Error| Error::Refused(format!("cannot write {}: {e}", side.display()));
    std::fs::write(&tmp, new.to_string()).map_err(io)?;
    std::fs::rename(&tmp, &side).map_err(io)?; // atomic: a reader never sees half a file
    sess.changed(&s, &rel);
    Ok(new)
}

/// `patch`: any of `rating` (0..5), `pick` (true, false or null), `color` (one of COLORS or null) and
/// `comment` (1..500 characters, appended with `from` and the time `at`); anything else is refused.
pub fn merge(old: &Value, patch: &Value, from: &str, at: &str) -> Result<Value> {
    let bad = |m: &str| Err(Error::Refused(format!("annotation: {m}")));
    let Some(p) = patch.as_object() else { return bad("an object is needed") };
    let mut v = normalize(old);
    for (k, x) in p {
        match k.as_str() {
            "rating" => match x.as_u64() {
                Some(r) if r <= 5 => v["rating"] = r.into(),
                _ => return bad("rating: 0..5"),
            },
            "pick" if x.is_null() || x.is_boolean() => v["pick"] = x.clone(),
            "color" if x.is_null() || x.as_str().is_some_and(|c| COLORS.contains(&c)) => v["color"] = x.clone(),
            "comment" => {
                let t = x.as_str().map(str::trim).unwrap_or("");
                if t.is_empty() || t.chars().count() > MAX_COMMENT {
                    return bad("comment: 1..500 characters");
                }
                let list = v["comments"].as_array_mut().unwrap();
                if list.len() >= MAX_COMMENTS {
                    return bad("too many comments");
                }
                let mut c = Map::new();
                c.insert("text".into(), t.into());
                c.insert("from".into(), from.into());
                c.insert("at".into(), at.into());
                list.push(c.into());
            }
            _ => return bad(&format!("bad field {k:?} = {x}")),
        }
    }
    Ok(v)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn merge_rules() {
        let old = json!({"rating": 3, "pick": true}); // a sidecar from before colours and comments
        let v = merge(&old, &json!({"color": "green", "comment": "  more light left  "}), "client", "t1").unwrap();
        assert_eq!(v, json!({"rating": 3, "pick": true, "color": "green", "comments": [{"text": "more light left", "from": "client", "at": "t1"}]}));
        let v = merge(&v, &json!({"rating": 0, "pick": null, "color": null, "comment": "ok"}), "studio", "t2").unwrap();
        assert_eq!((v["rating"].as_u64(), v["pick"].is_null(), v["color"].is_null()), (Some(0), true, true));
        assert_eq!(v["comments"].as_array().unwrap().len(), 2);
        for bad in [json!({"rating": 6}), json!({"rating": -1}), json!({"pick": 1}), json!({"color": "pink"}), json!({"comment": " "}),
                    json!({"comment": "x".repeat(501)}), json!({"path": "/etc"}), json!([1])] {
            assert!(merge(&v, &bad, "client", "t").is_err(), "{bad}");
        }
        assert_eq!(normalize(&json!("junk")), json!({"rating": 0, "pick": null, "color": null, "comments": []}));
    }
}
