//! Per-shot annotations of the session files: star rating, pick/reject, colour label and text comments.
//! Stored as `<file>.json` next to the session file (the full record) and mirrored into `<stem>.xmp` (see `xmp.rs`:
//! what Lightroom, Capture One and darktable read). An `.xmp` newer than the `.json` (edited elsewhere) wins on read.
//! Every write goes to SmartSave (`Sessions::changed`), which replaces the sidecars' copies in the backup target.
use std::path::PathBuf;
use std::sync::Mutex;

use serde_json::{Map, Value, json};

use crate::ptp::{Error, Result};
use crate::session::Sessions;

/// Colour labels (Lightroom's set, so they map onto `xmp:Label` later).
pub const COLORS: [&str; 5] = ["red", "yellow", "green", "blue", "purple"];
const MAX_COMMENT: usize = 500;
const MAX_NOTE: usize = 2000;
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

/// Every field present, with its default: `{"rating": 0..5, "pick": true|false|null, "color": "red"|..|null, "note": "", "comments": [...]}`.
fn normalize(v: &Value) -> Value {
    let color = v["color"].as_str().filter(|c| COLORS.contains(c));
    json!({
        "rating": v["rating"].as_u64().filter(|r| *r <= 5).unwrap_or(0),
        "pick": v["pick"].as_bool(),
        "color": color,
        "note": v["note"].as_str().unwrap_or(""),
        "comments": v["comments"].as_array().cloned().unwrap_or_default(),
    })
}

/// `v` with what an `.xmp` edited elsewhere says (`xmp::parse`) laid over it.
pub fn overlay(v: &Value, x: &Value) -> Value {
    let mut v = normalize(v);
    if let Some(r) = x["rating"].as_u64() {
        v["rating"] = r.into();
    }
    v["pick"] = x["pick"].clone();
    match x["color"].as_str() {
        Some(c) if COLORS.contains(&c) => v["color"] = c.into(),
        Some(_) => {} // a label Studio does not know (Orange, ...) is kept as it was
        None => v["color"] = Value::Null,
    }
    let ours = crate::xmp::description(&v);
    let ours: Vec<&str> = ours.lines().collect();
    let note: Vec<&str> = x["description"].as_str().unwrap_or("").lines().filter(|l| !ours.contains(l) || l.is_empty()).collect();
    v["note"] = note.join("\n").trim().into();
    v
}

/// The annotations of a downloaded session file, `None` when it has neither sidecar.
pub fn stored(sess: &Sessions, local: &str) -> Result<Option<Value>> {
    let (side, ..) = sidecar(sess, local)?;
    let xmp = crate::xmp::path_for(&side.with_extension("")); // side is `X.DNG.json`
    let json = std::fs::read(&side).ok().and_then(|b| serde_json::from_slice::<Value>(&b).ok());
    let mtime = |p: &PathBuf| std::fs::metadata(p).and_then(|m| m.modified()).ok();
    let x = std::fs::read_to_string(&xmp).ok().filter(|_| json.is_none() || mtime(&xmp) >= mtime(&side));
    Ok(match (json, x) {
        (j, Some(x)) => Some(overlay(&j.unwrap_or_default(), &crate::xmp::parse(&x))),
        (Some(j), None) => Some(normalize(&j)),
        _ => None,
    })
}

/// The annotations of a downloaded session file (defaults when it has no sidecar).
pub fn get(sess: &Sessions, local: &str) -> Result<Value> {
    Ok(stored(sess, local)?.unwrap_or_else(|| normalize(&Value::Null)))
}

/// Applies `patch` (see `merge`) and returns the stored result.
pub fn set(sess: &Sessions, local: &str, patch: &Value, from: &str) -> Result<Value> {
    let (side, s, rel) = sidecar(sess, local)?;
    let _g = LOCK.lock().unwrap_or_else(|e| e.into_inner());
    let old = stored(sess, local)?.unwrap_or_default();
    let new = merge(&old, patch, from, &crate::ptp::local_time())?;
    let tmp = side.with_extension("json.tmp");
    let io = |e: std::io::Error| Error::Refused(format!("cannot write {}: {e}", side.display()));
    std::fs::write(&tmp, new.to_string()).map_err(io)?;
    std::fs::rename(&tmp, &side).map_err(io)?; // atomic: a reader never sees half a file
    sess.changed(&s, &rel);
    let xmp = crate::xmp::path_for(&side.with_extension("")); // side is `X.DNG.json`
    match crate::xmp::write(&xmp, &new) {
        Ok(()) => sess.changed(&s, &crate::xmp::rel_for(rel.trim_end_matches(".json"))),
        Err(e) => eprintln!("annotations: {}: {e}", xmp.display()), // the .json holds the record anyway
    }
    Ok(new)
}

/// `patch`: any of `rating` (0..5), `pick` (true, false or null), `color` (one of COLORS or null), `note`
/// (text up to 2000 characters, "" clears; the one note of the shot) and `comment` (1..500 characters, appended with `from` and the time `at`); anything else is refused.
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
            "note" => match x.as_str() {
                Some(n) if n.chars().count() <= MAX_NOTE => v["note"] = n.trim().into(),
                _ => return bad("note: up to 2000 characters"),
            },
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
        assert_eq!(v, json!({"rating": 3, "pick": true, "color": "green", "note": "", "comments": [{"text": "more light left", "from": "client", "at": "t1"}]}));
        let v = merge(&v, &json!({"rating": 0, "pick": null, "color": null, "comment": "ok"}), "studio", "t2").unwrap();
        assert_eq!((v["rating"].as_u64(), v["pick"].is_null(), v["color"].is_null()), (Some(0), true, true));
        assert_eq!(v["comments"].as_array().unwrap().len(), 2);
        for bad in [json!({"rating": 6}), json!({"rating": -1}), json!({"pick": 1}), json!({"color": "pink"}), json!({"comment": " "}),
                    json!({"comment": "x".repeat(501)}), json!({"path": "/etc"}), json!([1])] {
            assert!(merge(&v, &bad, "client", "t").is_err(), "{bad}");
        }
        assert_eq!(merge(&v, &json!({"note": " hi "}), "studio", "t").unwrap()["note"], "hi");
        assert!(merge(&v, &json!({"note": "x".repeat(2001)}), "studio", "t").is_err());
        assert_eq!(normalize(&json!("junk")), json!({"rating": 0, "pick": null, "color": null, "note": "", "comments": []}));
    }

    #[test]
    fn xmp_edited_elsewhere_wins() {
        let ours = json!({"rating": 2, "pick": true, "color": "red", "note": "n", "comments": [{"text": "t", "from": "client", "at": "x"}]});
        let x = crate::xmp::parse(&crate::xmp::render(None, &json!({"rating": 4, "pick": false, "color": "blue", "note": "n2", "comments": ours["comments"]})).unwrap());
        let v = overlay(&ours, &x);
        assert_eq!((v["rating"].as_u64(), v["pick"].as_bool(), v["color"].as_str(), v["note"].as_str()), (Some(2), Some(false), Some("blue"), Some("n2")));
        assert_eq!(v["comments"], ours["comments"]);
        // a label Studio does not know keeps the old colour
        assert_eq!(overlay(&ours, &json!({"color": "orange", "description": ""}))["color"], "red");
    }
}
