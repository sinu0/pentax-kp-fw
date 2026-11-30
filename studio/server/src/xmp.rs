//! XMP sidecars (`IMGP0001.xmp` for `IMGP0001.PEF`/`.JPG`: Lightroom and Capture One name them by basename, so a
//! RAW+JPEG pair shares one) written beside every annotated session file. Studio owns `xmp:Rating` (reject = -1),
//! `xmp:Label`, `xmpDM:good` (pick) and `dc:description` (note + comments); all other content of an existing
//! sidecar is kept. shortcut: properties are matched by the usual prefixes (xmp, xmpDM, dc), other prefixes for the
//! same namespace are not recognised; a file without `<rdf:Description` is left alone.
use std::path::{Path, PathBuf};

use serde_json::{Value, json};

const NS: [(&str, &str); 3] = [
    ("xmp", "http://ns.adobe.com/xap/1.0/"),
    ("dc", "http://purl.org/dc/elements/1.1/"),
    ("xmpDM", "http://ns.adobe.com/xmp/1.0/DynamicMedia/"),
];
const OWNED: [&str; 4] = ["xmp:Rating", "xmp:Label", "xmpDM:good", "dc:description"];
const EMPTY: &str = "<?xpacket begin=\"\u{feff}\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\"></rdf:Description></rdf:RDF></x:xmpmeta>\n<?xpacket end=\"w\"?>\n";

/// `dir/IMGP0001.PEF` -> `dir/IMGP0001.xmp`.
pub fn path_for(p: &Path) -> PathBuf {
    p.with_extension("xmp")
}

/// Session-relative form of `path_for`.
pub fn rel_for(rel: &str) -> String {
    Path::new(rel).with_extension("xmp").to_string_lossy().into()
}

fn esc(s: &str) -> String {
    let mut o = String::new();
    for c in s.chars().filter(|c| !c.is_control() || matches!(c, '\n' | '\t')) {
        match c {
            '&' => o.push_str("&amp;"),
            '<' => o.push_str("&lt;"),
            '>' => o.push_str("&gt;"),
            '"' => o.push_str("&quot;"),
            '\'' => o.push_str("&apos;"),
            c => o.push(c),
        }
    }
    o
}

fn unesc(s: &str) -> String {
    s.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&apos;", "'").replace("&amp;", "&")
}

/// The first value of property `name`, written as attribute or element.
fn prop(t: &str, name: &str) -> Option<String> {
    for q in ['"', '\''] {
        let k = format!(" {name}={q}");
        if let Some(i) = t.find(&k) {
            let r = &t[i + k.len()..];
            return Some(unesc(&r[..r.find(q)?]));
        }
    }
    let open = format!("<{name}");
    let i = t.match_indices(&open).map(|m| m.0).find(|&i| t[i + open.len()..].starts_with(['>', ' ', '/', '\n', '\t', '\r']))?;
    let r = &t[i..];
    let body = &r[r.find('>')? + 1..];
    let body = &body[..body.find(&format!("</{name}>"))?];
    // dc:description is an rdf:Alt of rdf:li; other properties hold plain text
    let body = match body.find("<rdf:li") {
        Some(l) => {
            let s = body[l..].find('>')? + l + 1;
            &body[s..s + body[s..].find("</rdf:li>")?]
        }
        None => body,
    };
    Some(unesc(body.trim()))
}

/// Removes every attribute and element form of `name`.
fn remove(t: &mut String, name: &str) {
    for q in ['"', '\''] {
        let k = format!("{name}={q}");
        while let Some(i) = t.find(&k) {
            let Some(e) = t[i + k.len()..].find(q) else { break };
            let start = t[..i].trim_end().len();
            t.replace_range(start..i + k.len() + e + 1, "");
        }
    }
    let open = format!("<{name}");
    let mut from = 0;
    while let Some(i) = t[from..].find(&open).map(|i| i + from) {
        let rest = &t[i + open.len()..];
        if !rest.starts_with(['>', ' ', '/', '\n']) {
            from = i + 1;
            continue;
        }
        let Some(gt) = rest.find('>') else { break };
        let end = if rest[..gt].ends_with('/') {
            i + open.len() + gt + 1
        } else {
            let close = format!("</{name}>");
            match t[i..].find(&close) {
                Some(c) => i + c + close.len(),
                None => break,
            }
        };
        t.replace_range(i..end, "");
    }
}

/// The description text: the note, then one `from: text` line per comment.
pub fn description(ann: &Value) -> String {
    let mut lines: Vec<String> = ann["note"].as_str().filter(|n| !n.is_empty()).map(String::from).into_iter().collect();
    for c in ann["comments"].as_array().into_iter().flatten() {
        lines.push(format!("{}: {}", c["from"].as_str().unwrap_or(""), c["text"].as_str().unwrap_or("")));
    }
    lines.join("\n")
}

/// `old` (an existing sidecar) with Studio's properties replaced; `None` when `old` is not XMP we can merge into.
pub fn render(old: Option<&str>, ann: &Value) -> Option<String> {
    let mut t = old.unwrap_or(EMPTY).to_string();
    let d = t.find("<rdf:Description")?;
    for p in OWNED {
        remove(&mut t, p);
    }
    let d = t.find("<rdf:Description").unwrap_or(d);
    for (p, uri) in NS {
        if !t.contains(&format!("xmlns:{p}=")) {
            t.insert_str(d + "<rdf:Description".len(), &format!(" xmlns:{p}=\"{uri}\""));
        }
    }
    let rating = if ann["pick"] == false { -1 } else { ann["rating"].as_i64().unwrap_or(0) };
    let mut f = format!("<xmp:Rating>{rating}</xmp:Rating>");
    if let Some(c) = ann["color"].as_str().filter(|c| !c.is_empty()) {
        let mut c = c.to_string();
        c[..1].make_ascii_uppercase();
        f += &format!("<xmp:Label>{c}</xmp:Label>");
    }
    if ann["pick"] == true {
        f += "<xmpDM:good>True</xmpDM:good>";
    }
    let desc = description(ann);
    if !desc.is_empty() {
        f += &format!("<dc:description><rdf:Alt><rdf:li xml:lang=\"x-default\">{}</rdf:li></rdf:Alt></dc:description>", esc(&desc));
    }
    // end of the opening tag, skipping '>' inside attribute values
    let (mut q, mut gt) = (None, None);
    for (i, c) in t[d..].char_indices() {
        match (q, c) {
            (None, '"' | '\'') => q = Some(c),
            (Some(x), c) if x == c => q = None,
            (None, '>') => {
                gt = Some(d + i);
                break;
            }
            _ => {}
        }
    }
    let gt = gt?;
    if t[..gt].ends_with('/') {
        t.replace_range(gt - 1..=gt, &format!(">{f}</rdf:Description>"));
    } else {
        t.insert_str(gt + 1, &f);
    }
    Some(t)
}

/// What a sidecar says: `{rating?: 0..5, pick?: bool, color?, description}` (a missing field is absent).
pub fn parse(t: &str) -> Value {
    let mut v = json!({});
    if let Some(r) = prop(t, "xmp:Rating").and_then(|r| r.trim().parse::<i64>().ok()) {
        if r < 0 {
            v["pick"] = false.into()
        } else {
            v["rating"] = r.min(5).into()
        }
    }
    if prop(t, "xmpDM:good").is_some_and(|g| g.eq_ignore_ascii_case("true")) && v["pick"].is_null() {
        v["pick"] = true.into();
    }
    if let Some(l) = prop(t, "xmp:Label") {
        v["color"] = l.trim().to_lowercase().into();
    }
    v["description"] = prop(t, "dc:description").unwrap_or_default().into();
    v
}

/// Writes (merging into an existing file) atomically; an unmergeable existing file is left as it is.
pub fn write(path: &Path, ann: &Value) -> std::io::Result<()> {
    let old = std::fs::read_to_string(path).ok();
    let Some(t) = render(old.as_deref(), ann) else {
        return Err(std::io::Error::new(std::io::ErrorKind::InvalidData, "existing .xmp has no rdf:Description"));
    };
    let tmp = path.with_extension("xmp.tmp");
    std::fs::write(&tmp, t)?;
    std::fs::rename(&tmp, path)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ann() -> Value {
        json!({"rating": 4, "pick": true, "color": "purple", "note": "a < b & \"c\"", "comments": [{"text": "more light", "from": "client", "at": "t"}]})
    }

    #[test]
    fn write_and_read_back() {
        let t = render(None, &ann()).unwrap();
        assert!(t.contains("<xmp:Rating>4</xmp:Rating>") && t.contains("<xmp:Label>Purple</xmp:Label>") && t.contains("a &lt; b &amp; &quot;c&quot;"));
        let p = parse(&t);
        assert_eq!((p["rating"].as_i64(), p["pick"].as_bool(), p["color"].as_str()), (Some(4), Some(true), Some("purple")));
        assert_eq!(p["description"], "a < b & \"c\"\nclient: more light");
        // reject is -1 and not a pick
        let r = render(None, &json!({"rating": 3, "pick": false, "color": null})).unwrap();
        assert!(r.contains(">-1<") && !r.contains("Label") && !r.contains("good"));
        assert_eq!(parse(&r)["pick"], false);
    }

    #[test]
    fn merge_keeps_foreign_content() {
        // Lightroom style: properties as attributes of a self-closing description, plus content we do not own
        let old = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"><rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\" xmp:Rating=\"2\" xmp:Label=\"Red\" crs:Exposure2012=\"+0.5\"/></rdf:RDF></x:xmpmeta>";
        assert_eq!(parse(old)["rating"], 2);
        let a = json!({"rating": 5, "pick": null, "color": "blue"});
        let t = render(Some(old), &a).unwrap();
        assert!(t.contains("crs:Exposure2012=\"+0.5\"") && t.contains("xmlns:crs=") && t.contains("</rdf:Description>"));
        assert!(!t.contains("Red") && !t.contains("Rating=\"2\"") && t.matches("xmlns:xmp=").count() == 1);
        let p = parse(&t);
        assert_eq!((p["rating"].as_i64(), p["color"].as_str()), (Some(5), Some("blue")));
        // idempotent: writing the same again changes nothing
        assert_eq!(render(Some(&t), &a).unwrap(), t);
        assert!(render(Some("<junk/>"), &ann()).is_none());
        // a longer tag with the same prefix is another property
        let t = "<rdf:Description><xmp:RatingPercent>80</xmp:RatingPercent><xmp:Rating>3</xmp:Rating></rdf:Description>";
        assert_eq!(parse(t)["rating"], 3);
        assert!(parse("<rdf:Description><xmp:LabelX>Red</xmp:LabelX></rdf:Description>")["color"].is_null());
    }

    #[test]
    fn foreign_li_order_does_not_panic() {
        // a close tag before the open one (another program's sidecar) gave a slice start past its end
        let t = "<dc:description></rdf:li><rdf:li xml:lang=\"x-default\">note</rdf:li></dc:description>";
        assert_eq!(prop(t, "dc:description").as_deref(), Some("note"));
    }

    #[test]
    fn names() {
        assert_eq!(path_for(Path::new("/s/IMGP0001.PEF")), Path::new("/s/IMGP0001.xmp"));
        assert_eq!(rel_for("Captures/L/A.DNG"), "Captures/L/A.xmp");
    }
}
