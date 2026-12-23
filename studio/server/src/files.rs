//! Card files for Gallery & Tether (docs/kp-studio-api.md, v2): the gallery listing, previews of
//! DNG/PEF from their TIFF IFDs, downloads into the session folder in chunks between frames,
//! ratings, and /api/sync of the built KPHB files.
use std::path::{Path, PathBuf};
use std::sync::Arc;

use serde_json::{Value, json};

use crate::ptp::{Error, Result, norm_cam_path};
use crate::session::Sessions;
use crate::worker::{Entry, Hub};

/// One read per worker call, so the feed never stops for more than one chunk.
const CHUNK: usize = 1 << 20;
/// No card file the server reads is bigger (a KP DNG is ~33 MB).
const MAX_FILE: u64 = 256 << 20;
/// The IFDs of a KP DNG/PEF sit in the first 160 KB.
const HEAD: usize = 256 << 10;

/// `ext/studio-session/<date>/` (outside git): the camera log's day folder; downloads go to the session (session.rs).
pub fn session_dir(root: &Path) -> PathBuf {
    root.join("ext/studio-session").join(&crate::ptp::local_time()[..10])
}

/// A plain file name from the card or a client (no separators, no leading dot).
pub fn safe_name(n: &str) -> Result<&str> {
    let ok = !n.is_empty() && n.len() <= 64 && !n.starts_with('.') && n.chars().all(|c| c.is_ascii_alphanumeric() || "._-".contains(c));
    ok.then_some(n).ok_or_else(|| Error::Refused(format!("bad file name {n:?}")))
}

/// `C:\DCIM\101_2611\IMGP4425.DNG` -> `IMGP4425.DNG`
fn base_name(path: &str) -> Result<String> {
    let p = norm_cam_path(path);
    safe_name(p.rsplit('\\').next().unwrap_or("")).map(String::from)
}

/// `bytes` at `off` of a card file, read in CHUNK calls; and the file's total size.
pub async fn read(hub: &Hub, path: &str, off: u64, len: u64) -> Result<(Vec<u8>, u64)> {
    let mut out = Vec::new();
    let mut total = u64::MAX;
    while (out.len() as u64) < len && off + (out.len() as u64) < total {
        let (p, at, n) = (path.to_string(), off + out.len() as u64, (len - out.len() as u64).min(CHUNK as u64) as usize);
        let (chunk, t) = hub.run(move |c| c.read_range(&p, at, n)).await?;
        total = t;
        if chunk.is_empty() {
            break;
        }
        out.extend(chunk);
    }
    out.truncate(len.min(out.len() as u64) as usize);
    Ok((out, total))
}

/// The whole file, refused over MAX_FILE (it is held in memory); `read` serves ranges of any file (a clip's Range).
pub async fn read_all(hub: &Hub, path: &str) -> Result<Vec<u8>> {
    let (mut data, total) = read(hub, path, 0, CHUNK as u64).await?;
    if total > MAX_FILE {
        return Err(Error::Refused(format!("{path}: {total} B is more than the server reads at once")));
    }
    if total > data.len() as u64 {
        data.extend(read(hub, path, data.len() as u64, total - data.len() as u64).await?.0);
    }
    Ok(data)
}

/// The largest JPEG preview in a TIFF (DNG, PEF) whose IFDs lie in `head`: (offset, length).
/// JPEGInterchangeFormat pairs anywhere, and single-strip JPEG (compression 6/7) IFDs marked as a
/// reduced-resolution image (NewSubFileType 1); the DNG raw is lossless JPEG too, with type 0.
pub fn tiff_preview(head: &[u8]) -> Option<(u64, u64)> {
    tiff_previews(head).into_iter().max_by_key(|p| p.1).map(|p| (p.0, p.1))
}

/// The smallest preview of at least `size` px on the long side; the largest when none is known to be that big.
pub fn tiff_preview_min(head: &[u8], size: u64) -> Option<(u64, u64)> {
    let all = tiff_previews(head);
    let fit = all.iter().filter(|p| p.2.is_some_and(|px| px >= size)).min_by_key(|p| p.2);
    fit.or_else(|| all.iter().max_by_key(|p| p.1)).map(|p| (p.0, p.1))
}

/// Every JPEG preview of a TIFF as (offset, length, long side in px when known): the pixel size is
/// ImageWidth/Length of its IFD, else the JPEG's SOF when that lies in `head`.
fn tiff_previews(head: &[u8]) -> Vec<(u64, u64, Option<u64>)> {
    let le = match head.get(..4).unwrap_or(&[]) {
        b"II*\0" => true,
        b"MM\0*" => false,
        _ => return vec![],
    };
    let u16_at = |o: usize| head.get(o..o + 2).map(|b| if le { u16::from_le_bytes([b[0], b[1]]) } else { u16::from_be_bytes([b[0], b[1]]) });
    let u32_at = |o: usize| head.get(o..o + 4).map(|b| {
        let a = [b[0], b[1], b[2], b[3]];
        if le { u32::from_le_bytes(a) } else { u32::from_be_bytes(a) }
    });
    let Some(first) = u32_at(4) else { return vec![] };
    let mut todo = vec![first as usize];
    let (mut seen, mut out, mut makers) = (Vec::new(), Vec::new(), Vec::new());
    while let Some(off) = todo.pop() {
        if off == 0 || seen.contains(&off) || seen.len() > 32 {
            continue;
        }
        seen.push(off);
        let Some(n) = u16_at(off) else { continue };
        let (mut tag, mut jpeg) = (std::collections::HashMap::new(), (None, None));
        for i in 0..n.min(512) as usize {
            let e = off + 2 + 12 * i;
            let (Some(t), Some(ty), Some(cnt)) = (u16_at(e), u16_at(e + 2), u32_at(e + 4)) else { break };
            let v = if ty == 3 && cnt == 1 { u16_at(e + 8).map(u32::from) } else { u32_at(e + 8) };
            let Some(v) = v else { break };
            match t {
                0x201 => jpeg.0 = Some(v),
                0x202 => jpeg.1 = Some(v),
                0x8769 => todo.push(v as usize),
                0x927C | 0xC634 => makers.push(v as usize),
                0x14A if cnt == 1 => todo.push(v as usize),
                0x14A => (0..cnt.min(16) as usize).filter_map(|k| u32_at(v as usize + 4 * k)).for_each(|s| todo.push(s as usize)),
                _ => {}
            }
            tag.insert(t, (cnt, v));
        }
        let strip = match (tag.get(&0x103), tag.get(&0xFE), tag.get(&0x111), tag.get(&0x117)) {
            (Some((_, 6 | 7)), Some((_, 1)), Some((1, o)), Some((1, l))) => Some((*o, *l)),
            _ => None,
        };
        let dim = tag.get(&0x100).zip(tag.get(&0x101)).map(|(w, h)| w.1.max(h.1) as u64);
        for (o, l) in [jpeg.0.zip(jpeg.1), strip].into_iter().flatten() {
            if l > 0 {
                out.push((o as u64, l as u64, dim.or_else(|| head.get(o as usize..).and_then(jpeg_long_side))));
            }
        }
        if let Some(next) = u32_at(off + 2 + 12 * n as usize) {
            todo.push(next as usize);
        }
    }
    // Pentax MakerNote preview (720x480): tag 2 = size (2 shorts), 3 = length, 4 = start from the MakerNote's start
    for m in makers.into_iter().filter(|&m| head.get(m..m + 8) == Some(b"PENTAX \0")) {
        let n = u16_at(m + 10).unwrap_or(0).min(512) as usize;
        let tag = |t: u16| (0..n).find(|&i| u16_at(m + 12 + 12 * i) == Some(t)).and_then(|i| u32_at(m + 20 + 12 * i));
        if let (Some(sz), Some(len), Some(start)) = (tag(2), tag(3), tag(4)) {
            let px = (sz & 0xFFFF).max(sz >> 16) as u64;
            if len > 0 {
                out.push(((m as u64) + start as u64, len as u64, Some(px).filter(|&p| p > 0)));
            }
        }
    }
    out
}

/// Long side in px from the first SOF marker of a JPEG (None when it is not in `b`).
fn jpeg_long_side(b: &[u8]) -> Option<u64> {
    let mut o = 2;
    if !b.starts_with(&[0xFF, 0xD8]) {
        return None;
    }
    loop {
        let s = b.get(o..o + 9)?;
        if s[0] != 0xFF || s[1] == 0xDA {
            return None;
        }
        if matches!(s[1], 0xC0..=0xC3 | 0xC5..=0xC7 | 0xC9..=0xCB | 0xCD..=0xCF) {
            return Some(u16::from_be_bytes([s[5], s[6]]).max(u16::from_be_bytes([s[7], s[8]])) as u64);
        }
        o += 2 + u16::from_be_bytes([s[2], s[3]]) as usize;
    }
}

/// The smallest embedded preview (Exif thumbnail, Pentax MakerNote preview) of at least `size` px of a JPEG whose start is in `head`: (offset in the file, length, long side).
pub fn jpeg_thumb(head: &[u8], size: u64) -> Option<(u64, u64, Option<u64>)> {
    let mut o = 2;
    loop {
        let seg = head.get(o..o + 4)?;
        if seg[0] != 0xFF || seg[1] == 0xDA {
            return None;
        }
        if seg[1] == 0xE1 && head.get(o + 4..o + 10)? == b"Exif\0\0" {
            let t = o + 10; // TIFF offsets count from here
            return tiff_previews(head.get(t..)?).into_iter().filter(|p| p.2.is_some_and(|px| px >= size)).min_by_key(|p| p.2).map(|p| (p.0 + t as u64, p.1, p.2));
        }
        o += 2 + u16::from_be_bytes([seg[2], seg[3]]) as usize;
    }
}

/// Shot settings from the Exif of a JPEG, DNG or PEF whose start is in `head`:
/// `{"shutter": "1/125", "aperture": "F2.8", "iso": 400, "focal_mm": 35}` plus Pentax `focus_mode` ("AF-S"), `af_point` ("auto"/"manual") and `af_defocus` (AFInfo byte 6), fields the file lacks left out.
pub fn exif_summary(head: &[u8]) -> Option<Value> {
    let t = if head.starts_with(&[0xFF, 0xD8]) {
        let mut o = 2;
        loop {
            let seg = head.get(o..o + 4)?;
            if seg[0] != 0xFF || seg[1] == 0xDA {
                return None;
            }
            if seg[1] == 0xE1 && head.get(o + 4..o + 10)? == b"Exif\0\0" {
                break head.get(o + 10..)?;
            }
            o += 2 + u16::from_be_bytes([seg[2], seg[3]]) as usize;
        }
    } else {
        head
    };
    let le = match t.get(..4)? {
        b"II*\0" => true,
        b"MM\0*" => false,
        _ => return None,
    };
    let u16_at = |o: usize| t.get(o..o + 2).map(|b| if le { u16::from_le_bytes([b[0], b[1]]) } else { u16::from_be_bytes([b[0], b[1]]) });
    let u32_at = |o: usize| t.get(o..o + 4).map(|b| {
        let a = [b[0], b[1], b[2], b[3]];
        if le { u32::from_le_bytes(a) } else { u32::from_be_bytes(a) }
    });
    // (tag, offset of the entry's value field) of one IFD
    let entries = |off: usize| (0..u16_at(off).unwrap_or(0).min(512) as usize).filter_map(move |i| Some((u16_at(off + 2 + 12 * i)?, off + 10 + 12 * i)));
    let ifd0 = u32_at(4)? as usize;
    let exif = entries(ifd0).find(|e| e.0 == 0x8769).and_then(|e| u32_at(e.1))? as usize;
    let ratio = |e: usize| {
        let p = u32_at(e)? as usize;
        let (n, d) = (u32_at(p)?, u32_at(p + 4)?);
        (n > 0 && d > 0).then(|| n as f64 / d as f64)
    };
    // Pentax MakerNote ("PENTAX \0" + byte order + IFD) at the offset in the value field `e`; its own offsets count from its start in JPEG, DNG and PEF alike
    // shortcut: read in the TIFF's byte order (the KP writes both little-endian)
    let maker = |e: usize, v: &mut Value| {
        let Some(m) = u32_at(e).map(|x| x as usize).filter(|&m| t.get(m..m + 8) == Some(b"PENTAX \0")) else { return };
        for (tag, e) in entries(m + 10) {
            match (tag, u16_at(e)) {
                (0x000D, Some(x)) => if let Some(l) = [(3, "MF"), (16, "AF-S"), (17, "AF-C"), (18, "AF-A")].iter().find(|l| l.0 == x) { v["focus_mode"] = l.1.into() },
                (0x000E, Some(x)) => v["af_point"] = if x == 0xFFFF { "auto" } else { "manual" }.into(),
                (0x003F, _) => if let (Some(&a), Some(&b)) = (t.get(e), t.get(e + 1)) { v["lens_type"] = format!("{a} {b}").into() }, // LensType (series, id)
                (0x0047, _) => if let Some(&c) = t.get(e) { v["camera_temp_c"] = (c as i8).into() }, // CameraTemperature, int8s deg C
                (0x021F, _) => if let Some(d) = u32_at(e).and_then(|o| t.get(m + o as usize + 6)) { v["af_defocus"] = (*d).into() }, // AFInfo byte 6
                _ => {}
            }
        }
    };
    let mut v = json!({});
    // a DNG keeps the maker note in IFD0's DNGPrivateData, JPEG and PEF in the Exif IFD
    if let Some(e) = entries(ifd0).find(|e| e.0 == 0xC634) { maker(e.1, &mut v) }
    for (tag, e) in entries(exif) {
        match tag {
            0x829A => if let Some(x) = ratio(e) {
                v["shutter"] = if x >= 0.3 { format!("{}s", (x * 10.0).round() / 10.0) } else { format!("1/{}", (1.0 / x).round()) }.into();
            },
            0x829D => if let Some(x) = ratio(e) { v["aperture"] = format!("F{:.1}", x).into() },
            0x8827 => if let Some(x) = u16_at(e) { v["iso"] = x.into() },
            0x920A => if let Some(x) = ratio(e) { v["focal_mm"] = (x.round() as u32).into() },
            0x927C => maker(e, &mut v),
            _ => {}
        }
    }
    Some(v)
}

/// `GET /api/exif`: `exif_summary` of a file on the card (reads its first 256 KB).
pub async fn exif(hub: &Hub, path: &str) -> Result<Value> {
    base_name(path)?;
    let (head, _) = read(hub, path, 0, HEAD as u64).await?;
    Ok(json!({"ok": true, "exif": exif_summary(&head).unwrap_or_else(|| json!({}))})) // {} when the file has no Exif
}

/// The first `00dc` chunk of an AVI that holds a whole JPEG (SOI first) inside `head`.
pub(crate) fn avi_first_frame(head: &[u8]) -> Option<&[u8]> {
    let mut i = 0;
    while let Some(k) = head.get(i..).and_then(|h| h.windows(4).position(|w| w == b"00dc")) {
        let at = i + k;
        let n = u32::from_le_bytes(head.get(at + 4..at + 8)?.try_into().ok()?) as usize;
        if let Some(f) = head.get(at + 8..at + 8 + n).filter(|f| f.starts_with(&[0xFF, 0xD8])) {
            return Some(f);
        }
        i = at + 1;
    }
    None
}

/// A JPEG's APP1 Exif (with the IFD1 thumbnail) sits in its first bytes.
const JPEG_HEAD: u64 = 64 << 10;

/// `GET /api/thumb`: the embedded JPEG of a DNG/PEF, a JPEG or PNG as it is; cached on disk.
/// `size` = the long side in px the client needs: the smallest embedded preview (a JPEG's Exif
/// thumbnail) that is that big; none = the largest, the whole JPEG.
/// `bytes`: the file's size from the listing, when the client knows it: part of the cache key, so a new photo under
/// an old camera path (card formatted, numbering reset) does not get the old one's thumbnail.
pub async fn thumb(hub: &Hub, root: &Path, path: &str, size: Option<u64>, bytes: Option<u64>) -> Result<Vec<u8>> {
    let name = base_name(path)?;
    let id = match bytes {
        Some(b) => format!("{}|{size:?}|{b}", norm_cam_path(path)),
        None => format!("{}|{size:?}", norm_cam_path(path)),
    };
    let key = format!("{:08x}", crate::frame::hash(id.as_bytes()));
    let cache = root.join("ext/studio-session/thumbs").join(format!("{key}.img"));
    if let Ok(b) = tokio::fs::read(&cache).await {
        return Ok(b);
    }
    let up = name.to_uppercase();
    let jpg = up.ends_with(".JPG") || up.ends_with(".JPEG");
    // a JPEG: its Exif thumbnail when a size is asked and it is big enough, else the whole file
    let small = match size {
        Some(sz) if jpg => {
            let (head, _) = read(hub, path, 0, JPEG_HEAD).await?;
            jpeg_thumb(&head, sz).map(|t| (t.0, t.1))
        }
        _ => None,
    };
    let jpeg = if let Some((off, len)) = small {
        read(hub, path, off, len).await?.0
    } else if up.ends_with(".AVI") {
        // an MJPEG clip: its first frame, a whole JPEG near the start of the movi list
        let (head, _) = read(hub, path, 0, 4 << 20).await?;
        avi_first_frame(&head).ok_or_else(|| Error::Ptp(format!("{name}: no MJPEG frame in its first 4 MB")))?.to_vec()
    } else if jpg || up.ends_with(".PNG") {
        read_all(hub, path).await?
    } else {
        let (head, _) = read(hub, path, 0, HEAD as u64).await?;
        let found = match size {
            Some(sz) => tiff_preview_min(&head, sz),
            None => tiff_preview(&head),
        };
        let (off, len) = found.ok_or_else(|| Error::Ptp(format!("{name}: no embedded JPEG preview")))?;
        if len > 32 << 20 {
            return Err(Error::Ptp(format!("{name}: preview of {len} B is too big")));
        }
        read(hub, path, off, len).await?.0
    };
    if !jpeg.starts_with(&[0xFF, 0xD8]) && !jpeg.starts_with(b"\x89PNG") {
        return Err(Error::Ptp(format!("{name}: the preview is not a JPEG")));
    }
    // only a whole image is kept: a JPEG still being written by the camera, or a short read, would be served for good
    let body = &jpeg[..jpeg.iter().rposition(|&b| b != 0).map_or(0, |i| i + 1)];
    if jpeg.starts_with(b"\x89PNG") || body.ends_with(&[0xFF, 0xD9]) {
        if let Some(d) = cache.parent() {
            let _ = std::fs::create_dir_all(d);
            trim(d, THUMB_CACHE_MAX.saturating_sub(jpeg.len() as u64));
        }
        static N: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
        let tmp = cache.with_extension(format!("{}.part", N.fetch_add(1, std::sync::atomic::Ordering::Relaxed)));
        if std::fs::write(&tmp, &jpeg).and_then(|()| std::fs::rename(&tmp, &cache)).is_err() {
            let _ = std::fs::remove_file(&tmp); // a reader never sees half a file
        }
    }
    Ok(jpeg)
}

/// `GET /api/raw.jpg`: a PEF/DNG developed on the host with LibRaw's `dcraw_emu` (half size, camera
/// white balance, sRGB) and encoded by ImageMagick; the original stays in the session folder (a later
/// download is free), the JPEG in `ext/studio-session/raw/`.
pub async fn raw_jpg(hub: &Hub, root: &Path, sess: &Sessions, path: &str, wb: Option<&str>) -> Result<Vec<u8>> {
    let name = base_name(path)?;
    let up = name.to_uppercase();
    if !(up.ends_with(".PEF") || up.ends_with(".DNG")) {
        return Err(Error::Refused(format!("{name}: not a PEF or DNG")));
    }
    let wb = wb.map(parse_wb).transpose()?;
    let out = raw_cache_path(root, path, wb);
    if let Ok(b) = tokio::fs::read(&out).await {
        return Ok(b);
    }
    let src = sess.path(&download(hub, sess, path).await?)?; // an original the session has is not read again
    let io = |e: std::io::Error| Error::Refused(format!("raw: {e}"));
    std::fs::create_dir_all(out.parent().unwrap()).map_err(io)?;
    let ppm = unique_tmp(&out, "ppm");
    let tmp = unique_tmp(&out, "jpg");
    let run = |bin: &'static str, args: Vec<std::ffi::OsString>| {
        std::process::Command::new(bin).args(args).output().map_err(|e| match e.kind() {
            std::io::ErrorKind::NotFound => Error::Unsupported(format!("{bin} is not installed (LibRaw dcraw_emu and ImageMagick are needed for the RAW view)")),
            _ => Error::Refused(format!("{bin}: {e}")),
        })
    };
    let (s, o, p) = (src.clone(), tmp.clone(), ppm.clone());
    let res = tokio::task::spawn_blocking(move || {
        let r = run("dcraw_emu", dcraw_args(&s, &p, wb, true))?;
        if !r.status.success() {
            return Err(Error::Refused(format!("dcraw_emu failed: {}", String::from_utf8_lossy(&r.stderr).trim())));
        }
        let r = run("magick", vec![p.clone().into(), "-quality".into(), "90".into(), o.into()])?;
        let _ = std::fs::remove_file(&p);
        if r.status.success() { Ok(()) } else { Err(Error::Refused(format!("magick failed: {}", String::from_utf8_lossy(&r.stderr).trim()))) }
    })
    .await
    .map_err(|e| Error::Refused(format!("raw: {e}")))?;
    let _ = std::fs::remove_file(&ppm);
    if let Err(e) = res.and_then(|()| std::fs::rename(&tmp, &out).map_err(io)) {
        let _ = std::fs::remove_file(&tmp);
        return Err(e);
    }
    trim(out.parent().unwrap(), RAW_CACHE_MAX);
    tokio::fs::read(&out).await.map_err(io)
}

/// A per-request sibling of `out` (`<name>.<pid>-<n>.<ext>`), so concurrent requests never share a file.
fn unique_tmp(out: &Path, ext: &str) -> PathBuf {
    static N: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
    let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    out.with_extension(format!("{}-{n}.{ext}", std::process::id()))
}

/// A short file-name form of the lens with Pentax LensType `code` ("8 200" -> `DA16-85mm`), from exiftool's lens table
/// (read once, ~0.4 s); None without exiftool or for a code it does not know.
pub fn lens_name(code: &str) -> Option<String> {
    static TABLE: std::sync::OnceLock<std::collections::HashMap<String, String>> = std::sync::OnceLock::new();
    let t = TABLE.get_or_init(|| {
        let out = std::process::Command::new("exiftool").args(["-listx", "-Pentax:LensType"]).output();
        let xml = out.map(|o| String::from_utf8_lossy(&o.stdout).into_owned()).unwrap_or_default();
        let mut m = std::collections::HashMap::new();
        for part in xml.split("<key id='").skip(1) {
            let (Some((id, rest)), true) = (part.split_once('\''), part.contains("<val lang='en'>")) else { continue };
            let name = rest.split("<val lang='en'>").nth(1).and_then(|x| x.split('<').next()).unwrap_or("");
            m.entry(id.to_string()).or_insert_with(|| name.replace("&amp;", "&"));
        }
        m
    });
    t.get(code).map(|n| short_lens(n)).filter(|s| !s.is_empty())
}

/// "HD PENTAX-DA 16-85mm F3.5-5.6 ED DC WR" -> "DA16-85mm": no maker prefix, up to the focal length, file-name safe.
fn short_lens(name: &str) -> String {
    let n = name.trim_start_matches("smc ").trim_start_matches("HD ").replace("PENTAX-", "").replace("PENTAX ", "");
    let mut words = Vec::new();
    for w in n.split_whitespace() {
        words.push(w);
        if w.contains("mm") {
            break;
        }
    }
    words.concat().chars().filter(|c| c.is_ascii_alphanumeric() || *c == '-' || *c == '.').collect()
}

/// The developed-RAW cache: a half-size JPEG is ~1-2 MB.
const RAW_CACHE_MAX: u64 = 256 << 20;

/// dcraw_emu arguments: half size (-h) when `half`, camera white balance (-w) or custom multipliers (-r r g b g), sRGB (-o 1), PPM into `ppm` (-Z).
pub(crate) fn dcraw_args(src: &Path, ppm: &Path, wb: Option<[f32; 3]>, half: bool) -> Vec<std::ffi::OsString> {
    let mut a: Vec<std::ffi::OsString> = if half { vec!["-h".into()] } else { vec![] };
    match wb {
        Some([r, g, b]) => a.extend(["-r".into(), r.to_string().into(), g.to_string().into(), b.to_string().into(), g.to_string().into()]),
        None => a.push("-w".into()),
    }
    a.extend(["-o", "1", "-Z"].map(Into::into));
    a.extend([ppm.into(), src.into()]);
    a
}

/// The `wb` query: "r,g,b" raw-channel multipliers, each 0.05..32 (a grey card needs ~1..4).
fn parse_wb(s: &str) -> Result<[f32; 3]> {
    let bad = || Error::Refused(format!("wb: expected r,g,b multipliers between 0.05 and 32, got {s:?}"));
    let v: Vec<f32> = s.split(',').map(|x| x.trim().parse::<f32>().map_err(|_| bad())).collect::<Result<_>>()?;
    match v[..] {
        [r, g, b] if [r, g, b].iter().all(|x| (0.05..=32.0).contains(x)) => Ok([r, g, b]),
        _ => Err(bad()),
    }
}

fn raw_cache_path(root: &Path, path: &str, wb: Option<[f32; 3]>) -> PathBuf {
    let key = format!("{}{}", norm_cam_path(path), wb.map(|[r, g, b]| format!("|wb={r:.3},{g:.3},{b:.3}")).unwrap_or_default());
    root.join("ext/studio-session/raw").join(format!("{:08x}.jpg", crate::frame::hash(key.as_bytes())))
}

/// The thumb cache on disk: a KP PEF preview is ~3 MB, so ~170 of them.
const THUMB_CACHE_MAX: u64 = 512 << 20;

/// Delete the oldest files of `dir` until it holds at most `max` bytes.
/// shortcut: oldest by write time, not by last use (a hit does not touch the file); fine for a cache this size.
fn trim(dir: &Path, max: u64) {
    let Ok(rd) = std::fs::read_dir(dir) else { return };
    let mut files: Vec<_> = rd
        .flatten()
        .filter_map(|e| {
            let m = e.metadata().ok().filter(|m| m.is_file())?;
            Some((m.modified().ok()?, m.len(), e.path()))
        })
        .collect();
    let mut total: u64 = files.iter().map(|f| f.1).sum();
    files.sort();
    for (_, len, p) in files {
        if total <= max {
            break;
        }
        if std::fs::remove_file(&p).is_ok() {
            total -= len;
        }
    }
}

/// `POST /api/download`: the file into the current session, named by its template (session.rs);
/// `session/<session>/Captures/...`. A file the session already has is not read again.
pub async fn download(hub: &Hub, sess: &Sessions, path: &str) -> Result<String> {
    base_name(path)?;
    let _one = sess.dl.lock().await;
    if let Some(l) = sess.local_of(path) {
        // the same camera path can be a new photo (card formatted, numbering reset, another card): a size that differs
        // from the local copy's gets a new local name instead of the old file; a camera that refuses the read keeps it
        let local_len = sess.path(&l).ok().and_then(|f| std::fs::metadata(f).ok()).map(|m| m.len());
        match read(hub, path, 0, 1).await {
            Ok((_, total)) if Some(total) != local_len => sess.forget(path),
            _ => return Ok(l),
        }
    }
    // streamed in 16 MB pieces, so a clip of any size downloads without being held in memory
    let (head, total) = read(hub, path, 0, HEAD.max(CHUNK) as u64).await?;
    // exiftool's lens table may load here (blocking): keep it off the async worker
    let (local, file) = tokio::task::block_in_place(|| sess.target(path, exif_summary(&head[..head.len().min(HEAD)]).as_ref()))?;
    let io = |e: std::io::Error| Error::Refused(format!("cannot write {}: {e}", file.display()));
    std::fs::create_dir_all(file.parent().unwrap()).map_err(io)?;
    let part = file.with_file_name(format!("{}.part", file.file_name().unwrap().to_string_lossy()));
    // a dropped request (browser gone) drops this future: the guard removes the .part then too
    struct Part<'a>(&'a Path, bool);
    impl Drop for Part<'_> {
        fn drop(&mut self) {
            if !self.1 {
                let _ = std::fs::remove_file(self.0);
            }
        }
    }
    let mut guard = Part(&part, false);
    let copy = async {
        use std::io::Write;
        let mut out = std::fs::File::create(&part).map_err(io)?;
        out.write_all(&head).map_err(io)?;
        let mut at = head.len() as u64;
        while at < total {
            let (piece, _) = read(hub, path, at, (total - at).min(16 << 20)).await?;
            if piece.is_empty() {
                return Err(Error::Ptp(format!("{path}: short read at {at} of {total}")));
            }
            out.write_all(&piece).map_err(io)?;
            at += piece.len() as u64;
        }
        // still being written (a clip the recorder has open)? The size again; a camera that refuses a read at the end
        // (not seen in QEMU's PTP) skips this check rather than failing every download.
        if let Ok((_, now)) = read(hub, path, total, 1).await {
            if now != total {
                return Err(Error::Refused(format!("{path}: grew from {total} to {now} B while downloading, try again")));
            }
        }
        Ok(())
    };
    copy.await?; // on an error the guard removes the .part
    std::fs::rename(&part, &file).map_err(io)?;
    guard.1 = true;
    if let Some((s, rel)) = local.strip_prefix("session/").and_then(|l| l.split_once('/')) {
        sess.changed(s, rel);
    }
    Ok(local)
}

/// DCIM folders, newest (highest number) first; none on a card without DCIM yet.
pub async fn folders(hub: &Hub) -> Result<Vec<String>> {
    let ls = match hub.run(|c| c.ls("C:\\DCIM")).await {
        Err(Error::Ptp(_)) => Vec::new(),
        r => r?,
    };
    let mut f: Vec<String> = ls.into_iter().filter(|e| e.dir && !e.name.starts_with('.')).map(|e| e.name).collect();
    f.sort_by(|a, b| b.cmp(a));
    Ok(f)
}

/// The gallery's extra folder: the MJPEG recorder's clips, `C:\KPHB\MJPEG\MJP_NNNN.AVI`.
pub const MJPEG_FOLDER: &str = "MJPEG";

/// A gallery folder name on the card: `MJPEG` or a DCIM folder (checked like any file name).
fn folder_dir(folder: &str) -> Result<String> {
    let f = safe_name(folder)?;
    Ok(if f == MJPEG_FOLDER { "C:\\KPHB\\MJPEG".into() } else { format!("C:\\DCIM\\{f}") })
}

/// Picture files of a folder, newest first (shortcut: by name, the camera numbers them in order).
pub async fn files(hub: &Hub, folder: &str) -> Result<Vec<Entry>> {
    let p = folder_dir(folder)?;
    let mut f: Vec<Entry> = hub.run(move |c| c.ls(&p)).await?.into_iter().filter(|e| !e.dir).collect();
    f.sort_by(|a, b| b.name.cmp(&a.name));
    Ok(f)
}

pub async fn gallery(hub: &Hub, sess: &Sessions, folder: Option<String>) -> Result<Value> {
    let mut folders = folders(hub).await?; // not for jobs.rs (tether): clips are no shots, so MJPEG is added here only
    if matches!(hub.run(|c| c.ls("C:\\KPHB\\MJPEG")).await, Ok(e) if !e.is_empty()) {
        folders.push(MJPEG_FOLDER.into());
    }
    let Some(folder) = folder.or_else(|| folders.first().cloned()) else {
        return Ok(json!({"ok": true, "folders": [], "files": []}));
    };
    let folder = folder.rsplit('\\').next().unwrap_or("").to_string();
    let files: Vec<Value> = files(hub, &folder)
        .await?
        .into_iter()
        .map(|e| {
            let path = format!("{}\\{}", folder_dir(&folder).unwrap_or_default(), e.name);
            let local = sess.local_of(&path);
            let side: Value = local.as_deref().and_then(|l| crate::annotations::stored(sess, l).ok().flatten()).unwrap_or_default(); // json and xmp
            json!({"path": path, "name": e.name, "size": e.size, "local": local, "rating": side["rating"], "pick": side["pick"],
                   "color": side["color"], "note": side["note"], "comments": side["comments"]})
        })
        .collect();
    Ok(json!({"ok": true, "folder": folder, "folders": folders, "files": files}))
}

/// What `./kp usb sync` copies (tools/kp_usb.py SYNC).
pub const SYNC: [(&str, &str); 17] = [
    ("loader_ram.bin", "C:\\KPHB\\LOADER.BIN"),
    ("menu.kphb", "C:\\KPHB\\MENU.KPH"),
    ("agent.kphb", "C:\\KPHB\\AGENT.KPH"),
    ("patcher.kphb", "C:\\KPHB\\PATCHER.KPH"),
    ("hello.kphb", "C:\\KPHB\\APPS\\HELLO.KPH"),
    ("lvhist.kphb", "C:\\KPHB\\APPS\\LVHIST.KPH"),
    ("doom.kphb", "C:\\KPHB\\APPS\\DOOM.KPH"),
    ("usbconn.kphb", "C:\\KPHB\\APPS\\USBCONN.KPH"),
    ("mjpeg.kphb", "C:\\KPHB\\APPS\\MJPEG.KPH"),
    ("livend.kphb", "C:\\KPHB\\APPS\\LIVEND.KPH"),
    ("focstack.kphb", "C:\\KPHB\\APPS\\FOCSTACK.KPH"),
    ("staraf.kphb", "C:\\KPHB\\APPS\\STARAF.KPH"),
    ("fwlog.kphb", "C:\\KPHB\\APPS\\FWLOG.KPH"),
    ("snap.kphb", "C:\\KPHB\\APPS\\SNAP.KPH"),
    ("motion.kphb", "C:\\KPHB\\APPS\\MOTION.KPH"),
    ("timelaps.kphb", "C:\\KPHB\\APPS\\TIMELAPS.KPH"),
    ("startrail.kphb", "C:\\KPHB\\APPS\\STARTRL.KPH"),
];

/// `POST /api/sync`: each built file that differs on the card is written and read back;
/// (updated, same).
pub async fn sync(hub: &Arc<Hub>, root: &Path) -> Result<(Vec<String>, Vec<String>)> {
    for d in ["C:\\KPHB", "C:\\KPHB\\APPS"] {
        let _ = hub.run(move |c| c.mkdir(d)).await; // exists already: an error, fine
    }
    let (mut updated, mut same) = (Vec::new(), Vec::new());
    for (src, dst) in SYNC {
        let Ok(data) = std::fs::read(root.join("mods/assets/kphb").join(src)) else { continue };
        let size = hub.run(move |c| c.stat(dst)).await?;
        if size == Some(data.len() as u64) && read_all(hub, dst).await? == data {
            same.push(dst.to_string());
            continue;
        }
        let d = data.clone();
        hub.run(move |c| c.write_file(dst, &d)).await?;
        if read_all(hub, dst).await? != data {
            return Err(Error::Ptp(format!("{dst}: read-back differs")));
        }
        updated.push(dst.to_string());
    }
    Ok((updated, same))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn avi_frames() {
        let mut avi = b"RIFF\0\0\0\0AVI LIST\x04\0\0\0hdrl00dc\x02\0\0\0xx".to_vec(); // a non-JPEG 00dc first
        avi.extend(b"00dc\x06\0\0\0\xFF\xD8\x01\x02\xFF\xD9");
        assert_eq!(avi_first_frame(&avi), Some(&b"\xFF\xD8\x01\x02\xFF\xD9"[..]));
        assert_eq!(avi_first_frame(&avi[..avi.len() - 1]), None); // cut off inside the frame
        assert_eq!(avi_first_frame(b"RIFF"), None);
    }

    #[test]
    fn folder_dirs() {
        assert_eq!(folder_dir("MJPEG").unwrap(), "C:\\KPHB\\MJPEG");
        assert_eq!(folder_dir("100_0101").unwrap(), "C:\\DCIM\\100_0101");
        for bad in ["..", "a\\b", "../KPHB", ""] {
            assert!(folder_dir(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn lens_names() {
        assert_eq!(short_lens("HD PENTAX-DA 16-85mm F3.5-5.6 ED DC WR"), "DA16-85mm");
        assert_eq!(short_lens("smc PENTAX-FA 50mm F1.4"), "FA50mm");
        assert_eq!(short_lens("Sigma 17-70mm F2.8-4 DC Macro"), "Sigma17-70mm");
        assert_eq!(short_lens("A Series Lens"), "ASeriesLens"); // no focal length: the whole name
        if std::process::Command::new("exiftool").arg("-ver").output().is_ok() {
            assert_eq!(lens_name("8 200").as_deref(), Some("DA16-85mm"));
            assert_eq!(lens_name("255 255"), None);
        }
    }

    fn tiff(entries: &[(u16, u16, u32, u32)], next: u32) -> Vec<u8> {
        let mut b = b"II*\0\x08\0\0\0".to_vec();
        b.extend((entries.len() as u16).to_le_bytes());
        for &(t, ty, c, v) in entries {
            b.extend(t.to_le_bytes());
            b.extend(ty.to_le_bytes());
            b.extend(c.to_le_bytes());
            b.extend(v.to_le_bytes());
        }
        b.extend(next.to_le_bytes());
        b
    }

    #[test]
    fn preview_from_ifds() {
        // PEF style: JPEGInterchangeFormat pairs, the biggest wins
        let mut b = tiff(&[(0x201, 4, 1, 1000), (0x202, 4, 1, 50)], 26 + 12);
        b.truncate(26 + 12);
        b.extend(2u16.to_le_bytes());
        for (t, v) in [(0x201u16, 5000u32), (0x202, 300)] {
            b.extend(t.to_le_bytes());
            b.extend(4u16.to_le_bytes());
            b.extend(1u32.to_le_bytes());
            b.extend(v.to_le_bytes());
        }
        b.extend(0u32.to_le_bytes());
        assert_eq!(tiff_preview(&b), Some((5000, 300)));
        // DNG style: lossless-JPEG raw (type 0) is skipped, the type-1 strip is the preview
        let raw = tiff(&[(0xFE, 4, 1, 0), (0x103, 3, 1, 7), (0x111, 4, 1, 9000), (0x117, 4, 1, 90000)], 0);
        assert_eq!(tiff_preview(&raw), None);
        let prev = tiff(&[(0xFE, 4, 1, 1), (0x103, 3, 1, 7), (0x111, 4, 1, 9000), (0x117, 4, 1, 900)], 0);
        assert_eq!(tiff_preview(&prev), Some((9000, 900)));
        assert_eq!(tiff_preview(b"\xff\xd8\xff\xe1"), None);
    }

    /// Three chained IFDs: 1620 px (tags), 4000 px (tags), and one without size tags whose JPEG says 160 px (SOF).
    fn multi() -> Vec<u8> {
        let mut b = b"II*\0\x08\0\0\0".to_vec();
        let ifds = [
            vec![(0x100u16, 1000u32), (0x101, 1620), (0x201, 7000), (0x202, 300)],
            vec![(0x100, 4000), (0x101, 3000), (0x201, 8000), (0x202, 900)],
            vec![(0x201, 9000), (0x202, 100)],
        ];
        for (i, e) in ifds.iter().enumerate() {
            b.extend((e.len() as u16).to_le_bytes());
            for &(t, v) in e {
                for x in [t.to_le_bytes().to_vec(), 4u16.to_le_bytes().to_vec(), 1u32.to_le_bytes().to_vec(), v.to_le_bytes().to_vec()] {
                    b.extend(x);
                }
            }
            let next = if i + 1 < ifds.len() { b.len() as u32 + 4 } else { 0 };
            b.extend(next.to_le_bytes());
        }
        b.resize(9100, 0);
        b[9000..9016].copy_from_slice(&[0xFF, 0xD8, 0xFF, 0xC0, 0, 17, 8, 0, 120, 0, 160, 3, 1, 0x22, 0, 0]);
        b
    }

    #[test]
    fn preview_by_size() {
        let b = multi();
        assert_eq!(tiff_preview(&b), Some((8000, 900))); // largest by bytes, as before
        assert_eq!(tiff_preview_min(&b, 100), Some((9000, 100))); // SOF 160
        assert_eq!(tiff_preview_min(&b, 320), Some((7000, 300))); // 1620 px
        assert_eq!(tiff_preview_min(&b, 2000), Some((8000, 900)));
        assert_eq!(tiff_preview_min(&b, 9999), Some((8000, 900))); // none big enough: the largest
    }

    #[test]
    fn jpeg_exif_thumb() {
        let t = multi();
        let mut j = vec![0xFF, 0xD8, 0xFF, 0xE1];
        j.extend((t.len() as u16 + 8).to_be_bytes());
        j.extend(b"Exif\0\0");
        j.extend(&t);
        assert_eq!(jpeg_thumb(&j, 100), Some((9000 + 12, 100, Some(160))));
        assert_eq!(jpeg_thumb(&j, 320).map(|t| t.0), Some(7000 + 12)); // the 1620 px one
        assert_eq!(&j[9012..9014], &[0xFF, 0xD8]);
        assert_eq!(jpeg_thumb(&[0xFF, 0xD8, 0xFF, 0xDA, 0, 2, 0, 0], 1), None); // no Exif
    }

    #[test]
    fn raw_args_and_cache_path() {
        let strs = |a: Vec<std::ffi::OsString>| a.iter().map(|x| x.to_str().unwrap().to_string()).collect::<Vec<_>>();
        let a = dcraw_args(Path::new("/s/a.PEF"), Path::new("/c/x.ppm"), None, true);
        assert_eq!(strs(a), ["-h", "-w", "-o", "1", "-Z", "/c/x.ppm", "/s/a.PEF"]);
        let a = dcraw_args(Path::new("/s/a.PEF"), Path::new("/c/x.ppm"), Some([2.0, 1.0, 1.5]), true);
        assert_eq!(strs(a), ["-h", "-r", "2", "1", "1.5", "1", "-o", "1", "-Z", "/c/x.ppm", "/s/a.PEF"]);
        let a = dcraw_args(Path::new("/s/a.PEF"), Path::new("/c/x.ppm"), None, false); // full size for big proofs
        assert_eq!(strs(a), ["-w", "-o", "1", "-Z", "/c/x.ppm", "/s/a.PEF"]);
        let r = Path::new("/r");
        assert_eq!(raw_cache_path(r, "C:\\DCIM\\100_0101\\A.PEF", None), raw_cache_path(r, "c:/DCIM/100_0101/A.PEF", None));
        assert_ne!(raw_cache_path(r, "C:\\DCIM\\A.PEF", None), raw_cache_path(r, "C:\\DCIM\\B.PEF", None));
        assert_ne!(raw_cache_path(r, "A.PEF", None), raw_cache_path(r, "A.PEF", Some([2.0, 1.0, 1.5])));
        assert!(raw_cache_path(r, "x", None).starts_with("/r/ext/studio-session/raw"));
        assert_eq!(parse_wb("2, 1,1.5").unwrap(), [2.0, 1.0, 1.5]);
        for bad in ["", "1,1", "1,1,1,1", "0,1,1", "1,1,99", "a,b,c", "1,nan,1", "-r,1,1"] {
            assert!(parse_wb(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn pentax_maker_preview() {
        let mut b = tiff(&[(0xC634, 1, 40, 26)], 0);
        b.extend(b"PENTAX \0II");
        b.extend(3u16.to_le_bytes());
        for (tag, ty, cnt, v) in [(2u16, 3u16, 2u32, 0x01E0_02D0u32), (3, 4, 1, 500), (4, 4, 1, 100)] {
            b.extend(tag.to_le_bytes());
            b.extend(ty.to_le_bytes());
            b.extend(cnt.to_le_bytes());
            b.extend(v.to_le_bytes());
        }
        assert_eq!(tiff_preview_min(&b, 320), Some((126, 500)));
        assert_eq!(tiff_previews(&b), vec![(126, 500, Some(720))]);
    }

    #[test]
    fn preview_parser_survives_garbage() {
        let mut x = 0x2545F491u32;
        let mut rnd = || {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            x
        };
        for i in 0..3000 {
            let n = (rnd() % 600) as usize;
            let mut b: Vec<u8> = (0..n).map(|_| (rnd() % if i % 2 == 0 { 256 } else { 16 }) as u8).collect();
            if b.len() >= 8 {
                b[..4].copy_from_slice(if i % 3 == 0 { b"MM\0*" } else { b"II*\0" });
                b[4..8].copy_from_slice(&((rnd() % 64) as u32).to_le_bytes());
            }
            let _ = tiff_preview(&b);
        }
    }

    #[test]
    fn trim_drops_oldest_first() {
        let d = std::env::temp_dir().join(format!("kp-thumb-trim-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        let t0 = std::time::SystemTime::UNIX_EPOCH + std::time::Duration::from_secs(1_000_000);
        for i in 0..5u64 {
            let p = d.join(format!("{i}.img"));
            std::fs::write(&p, vec![0u8; 100]).unwrap();
            std::fs::File::options().write(true).open(&p).unwrap().set_modified(t0 + std::time::Duration::from_secs(i)).unwrap();
        }
        trim(&d, 250);
        let mut left: Vec<_> = std::fs::read_dir(&d).unwrap().flatten().map(|e| e.file_name().into_string().unwrap()).collect();
        left.sort();
        assert_eq!(left, ["3.img", "4.img"]);
        trim(&d.join("missing"), 0);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn unique_tmp_names_differ_and_stay_beside_out() {
        let out = Path::new("/c/raw/ab12.jpg");
        let (a, b) = (unique_tmp(out, "ppm"), unique_tmp(out, "ppm"));
        assert_ne!(a, b);
        assert_eq!(a.parent(), out.parent());
        assert_ne!(a, out);
        assert!(a.to_str().unwrap().ends_with(".ppm"));
    }

    #[test]
    fn empty_pentax_preview_is_skipped() {
        // little-endian TIFF, IFD0 with one MakerNote tag (0x927C) -> "PENTAX \0" note with tags 2, 3, 4
        let mut b = vec![0u8; 160];
        b[..8].copy_from_slice(b"II*\0\x08\0\0\0");
        b[8..10].copy_from_slice(&1u16.to_le_bytes());
        b[10..12].copy_from_slice(&0x927Cu16.to_le_bytes());
        b[12..14].copy_from_slice(&7u16.to_le_bytes());
        b[14..18].copy_from_slice(&3u32.to_le_bytes());
        b[18..22].copy_from_slice(&64u32.to_le_bytes());
        b[64..72].copy_from_slice(b"PENTAX \0");
        b[74..76].copy_from_slice(&3u16.to_le_bytes());
        for (i, (t, v)) in [(2u16, 720u32 | 480 << 16), (3, 0), (4, 100)].into_iter().enumerate() {
            b[76 + 12 * i..78 + 12 * i].copy_from_slice(&t.to_le_bytes());
            b[84 + 12 * i..88 + 12 * i].copy_from_slice(&v.to_le_bytes());
        }
        assert!(tiff_previews(&b).is_empty());
        b[96..100].copy_from_slice(&5u32.to_le_bytes()); // length 5
        assert_eq!(tiff_previews(&b), vec![(164, 5, Some(720))]);
    }

    /// The real KP samples when they are there (ext/samples, outside git).
    #[test]
    fn preview_of_kp_samples() {
        for (f, want) in [("IMGP0237.PEF", (29276768, 3027951)), ("IMGP0236.DNG", (29683168, 2972279))] {
            let p = PathBuf::from(crate::ROOT).join("ext/samples").join(f);
            let Ok(b) = std::fs::read(&p) else { continue };
            let got = tiff_preview(&b[..HEAD]).unwrap();
            assert_eq!(got, want, "{f}");
            assert_eq!(&b[got.0 as usize..][..2], &[0xFF, 0xD8]);
            let small = tiff_preview_min(&b[..HEAD], 320).unwrap();
            assert_eq!(small.1 / 1000, 55, "{f}: {small:?}"); // the 720x480 MakerNote preview
            assert_eq!(&b[small.0 as usize..][..2], &[0xFF, 0xD8]);
            assert_eq!(jpeg_long_side(&b[small.0 as usize..]), Some(720));
            eprintln!("{f}: 320 px preview {} B, largest {} B", small.1, want.1);
            let e = exif_summary(&b[..HEAD]).unwrap();
            assert!(e["shutter"].is_string() && e["aperture"].is_string() && e["iso"].is_u64(), "{f}: {e}");
            assert_eq!((&e["focus_mode"], &e["af_point"], &e["af_defocus"]), (&json!("AF-S"), &json!("auto"), &json!(199)), "{f}: {e}");
            assert_eq!(e["camera_temp_c"], json!(24), "{f}: exiftool -CameraTemperature says 24 C");
            assert_eq!(e["lens_type"], json!("8 200"), "{f}: exiftool -LensType -b says 8 200");
        }
    }

    #[test]
    fn names_and_local_paths() {
        assert_eq!(base_name("C:\\DCIM\\101_2611\\IMGP4425.DNG").unwrap(), "IMGP4425.DNG");
        for bad in ["..", ".x", "a/b", "a\\b", "", "x y"] {
            assert!(safe_name(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn exif_summary_of_a_built_tiff_and_jpeg() {
        // little-endian TIFF: IFD0 at 8 with one entry (ExifIFD -> 26), Exif IFD with 4 entries, rationals after it
        let mut t = b"II*\0\x08\0\0\0".to_vec();
        let ent = |t: &mut Vec<u8>, tag: u16, ty: u16, v: u32| {
            t.extend(tag.to_le_bytes());
            t.extend(ty.to_le_bytes());
            t.extend(1u32.to_le_bytes());
            t.extend(v.to_le_bytes());
        };
        t.extend(1u16.to_le_bytes());
        ent(&mut t, 0x8769, 4, 26);
        t.extend(0u32.to_le_bytes());
        let rat = 26 + 2 + 4 * 12 + 4;
        t.extend(4u16.to_le_bytes());
        ent(&mut t, 0x829A, 5, rat as u32);
        ent(&mut t, 0x829D, 5, rat as u32 + 8);
        ent(&mut t, 0x8827, 3, 400);
        ent(&mut t, 0x920A, 5, rat as u32 + 16);
        t.extend(0u32.to_le_bytes());
        for (n, d) in [(1u32, 125u32), (28, 10), (35, 1)] {
            t.extend(n.to_le_bytes());
            t.extend(d.to_le_bytes());
        }
        let want = json!({"shutter": "1/125", "aperture": "F2.8", "iso": 400, "focal_mm": 35});
        assert_eq!(exif_summary(&t), Some(want.clone()));
        let jpeg = [&[0xFF, 0xD8, 0xFF, 0xE0, 0, 4, 0, 0, 0xFF, 0xE1, 0, 0][..], b"Exif\0\0", &t].concat();
        assert_eq!(exif_summary(&jpeg), Some(want));
        assert_eq!(exif_summary(b"garbage"), None);
        assert_eq!(exif_summary(&t[..20]), None);
    }
}
