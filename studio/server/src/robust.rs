//! Robustness: the file and wire parsers must never panic on truncated, flipped or random input
//! (a half-written card file, a file from another program). Results are ignored; only a panic fails.
use crate::{exposure, files, frame, http, temp, xmp};
use serde_json::json;

struct Lcg(u64);
impl Lcg {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        self.0 >> 33
    }
    fn bytes(&mut self, n: usize) -> Vec<u8> {
        (0..n).map(|_| self.next() as u8).collect()
    }
}

/// Every truncation, byte flips (small samples) and 3000 random or randomly damaged inputs.
fn fuzz(sample: &[u8], f: impl Fn(&[u8])) {
    (0..=sample.len()).for_each(|n| f(&sample[..n]));
    if sample.len() <= 4096 {
        for i in 0..sample.len() {
            for x in [0x01, 0x80, 0xFF] {
                let mut b = sample.to_vec();
                b[i] ^= x;
                f(&b);
            }
            let mut b = sample.to_vec();
            b[i] = 0xFF;
            b.truncate(i + 4);
            f(&b);
        }
    }
    let mut r = Lcg(7);
    for k in 0..3000 {
        let n = (r.next() % 600) as usize;
        let mut b = r.bytes(n);
        if k % 3 == 0 {
            let p = (r.next() as usize % (sample.len() + 1)).min(n);
            b[..p].copy_from_slice(&sample[..p]);
        } else if k % 3 == 1 && !sample.is_empty() {
            b = sample.to_vec(); // the sample with a few random bytes replaced
            for _ in 0..4 {
                let i = r.next() as usize % b.len();
                b[i] = r.next() as u8;
            }
        }
        f(&b);
    }
}

/// A little-endian TIFF: IFD0 with ExifIFD, a JPEGInterchangeFormat pair, a self-referencing SubIFD, and a Pentax MakerNote.
fn tiff() -> Vec<u8> {
    let mut t = b"II*\0\x08\0\0\0".to_vec();
    let ent = |t: &mut Vec<u8>, tag: u16, ty: u16, cnt: u32, v: u32| {
        t.extend(tag.to_le_bytes());
        t.extend(ty.to_le_bytes());
        t.extend(cnt.to_le_bytes());
        t.extend(v.to_le_bytes());
    };
    t.extend(5u16.to_le_bytes()); // IFD0 at 8, ends at 74
    ent(&mut t, 0x8769, 4, 1, 74);
    ent(&mut t, 0x201, 4, 1, 300);
    ent(&mut t, 0x202, 4, 1, 40);
    ent(&mut t, 0x14A, 4, 1, 74);
    ent(&mut t, 0xC634, 4, 1, 200);
    t.extend(0u32.to_le_bytes());
    t.extend(4u16.to_le_bytes()); // Exif IFD at 74, ends at 128
    ent(&mut t, 0x829A, 5, 1, 128);
    ent(&mut t, 0x829D, 5, 1, 136);
    ent(&mut t, 0x8827, 3, 1, 400);
    ent(&mut t, 0x927C, 7, 100, 200);
    t.extend(0u32.to_le_bytes());
    for (n, d) in [(1u32, 125u32), (28, 10)] {
        t.extend(n.to_le_bytes());
        t.extend(d.to_le_bytes());
    }
    t.resize(200, 0);
    t.extend(b"PENTAX \0II");
    t.extend(2u16.to_le_bytes());
    ent(&mut t, 0x000D, 3, 1, 16);
    ent(&mut t, 0x021F, 4, 1, 0);
    t.extend(0u32.to_le_bytes());
    t.resize(300, 0);
    t.extend([0xFF, 0xD8, 0xFF, 0xC0, 0, 11, 8, 0, 20, 0, 30, 1, 0, 0, 0xFF, 0xD9]);
    t
}

fn jpeg_with_exif(t: &[u8]) -> Vec<u8> {
    let mut j = vec![0xFF, 0xD8, 0xFF, 0xE0, 0, 4, 0, 0, 0xFF, 0xE1];
    j.extend((t.len() as u16 + 8).to_be_bytes());
    j.extend(b"Exif\0\0");
    j.extend(t);
    j
}

#[test]
fn tiff_and_jpeg_parsers() {
    let t = tiff();
    assert!(files::tiff_preview(&t).is_some(), "the sample has a preview");
    assert!(files::exif_summary(&t).is_some());
    let mut be = t.clone();
    be[..4].copy_from_slice(b"MM\0*");
    for s in [t.clone(), jpeg_with_exif(&t), be] {
        fuzz(&s, |b| {
            let _ = files::tiff_preview(b);
            let _ = files::tiff_preview_min(b, 1000);
            let _ = files::jpeg_thumb(b, 0);
            let _ = files::jpeg_thumb(b, 1 << 40);
            let _ = files::exif_summary(b);
        });
    }
}

#[test]
fn avi_first_frame_parser() {
    let mut a = b"RIFF\0\0\0\0AVI LIST\0\0\0\0movi00dc".to_vec();
    a.extend(6u32.to_le_bytes());
    a.extend([0xFF, 0xD8, 1, 2, 0xFF, 0xD9]);
    assert!(files::avi_first_frame(&a).is_some());
    fuzz(&a, |b| {
        let _ = files::avi_first_frame(b);
    });
    let mut huge = a.clone();
    huge[29..33].copy_from_slice(&u32::MAX.to_le_bytes()); // the chunk length
    let _ = files::avi_first_frame(&huge);
}

#[test]
fn byte_range_header() {
    for total in [0, 1, 100, u64::MAX, 100 << 20] {
        for h in ["bytes=", "bytes=-", "bytes=--", "bytes=-0", "bytes=0-0", "bytes=5-2", "bytes=18446744073709551615-", "bytes=0-18446744073709551615", "bytes=-18446744073709551615", "bytes=a-b", "bytes=+1-2", "bytes=1-2,3-4", "", "bytes", "\u{1F600}=1-"] {
            if let Some((s, e)) = http::byte_range(h, total) {
                assert!(s <= e && e < total, "{h} {total}");
            }
        }
    }
    let mut r = Lcg(3);
    for _ in 0..3000 {
        let num = |r: &mut Lcg| if r.next() % 4 == 0 { String::new() } else { (r.next() << (r.next() % 40)).to_string() };
        let h = format!("bytes={}-{}", num(&mut r), num(&mut r));
        let total = r.next() << (r.next() % 40);
        if let Some((s, e)) = http::byte_range(&h, total) {
            assert!(s <= e && e < total, "{h} {total}");
        }
    }
}

#[test]
fn sidecar_parsers() {
    for p in ["", "/", ".json", "a/.json", "x.json", "/x", "...json", "dir/IMG.DNG.json", "\u{e9}.json"] {
        let _ = crate::annotations::twins(std::path::Path::new(p));
    }
    let ann = json!({"rating": 3, "pick": true, "color": "red", "note": "a <b> & \"q\" 'x'", "comments": [{"from": "me", "text": "hi"}]});
    let good = xmp::render(None, &ann).unwrap();
    assert_eq!(xmp::parse(&good)["rating"], 3);
    let weird = ["", "<", "<rdf:Description", "<rdf:Description>", "<xmp:Rating", "<xmp:Rating>", "<xmp:Rating>3", " xmp:Rating=\"", " xmp:Rating='3", "</rdf:li><rdf:li>", "<dc:description><rdf:Alt><rdf:li>", "<dc:description></dc:description><rdf:Description>", "\u{e9}<rdf:Description \u{e9}\u{e9}", "<xmp:Label>\u{1F600}</xmp:Label>"];
    for w in weird {
        let _ = xmp::parse(w);
        let _ = xmp::render(Some(w), &ann);
        let _ = xmp::render(Some(&format!("{good}{w}")), &ann);
        let _ = xmp::render(Some(&format!("{w}{good}")), &ann);
    }
    for (i, _) in good.char_indices() {
        let _ = xmp::parse(&good[..i]);
        let _ = xmp::render(Some(&good[..i]), &ann);
    }
    let mut r = Lcg(11);
    let chars: Vec<char> = good.chars().collect();
    for _ in 0..1500 {
        let mut c = chars.clone();
        for _ in 0..3 {
            let i = r.next() as usize % c.len();
            c[i] = ['<', '>', '"', '\'', '&', '\u{e9}', '/', ' ', '=', ':'][r.next() as usize % 10];
        }
        let s: String = c.into_iter().collect();
        let _ = xmp::parse(&s);
        let _ = xmp::render(Some(&s), &ann);
    }
    for _ in 0..1500 {
        let n = (r.next() % 300) as usize;
        let s = String::from_utf8_lossy(&r.bytes(n)).into_owned();
        let _ = xmp::parse(&s);
        let _ = xmp::render(Some(&s), &ann);
    }
}

#[test]
fn kfrm_and_layers() {
    let mut hdr = [0u32; 12];
    hdr[0] = frame::MAGIC;
    hdr[1] = 1 | 2 | 8 | 0x20 | 0x200; // LV, OSD0 sent + RLE + active, exposure trailer
    hdr[4] = (4 << 16) | 4; // 4x4 LV
    hdr[6] = (2 << 16) | 2; // 2x2 OSD0
    let lv = vec![128u8; 4 * 4 * 3 / 2];
    let osd = frame::rle_encode(&[0u8; 16]).unwrap_or_else(|| vec![0; 16]);
    let mut b = frame::pack(&hdr, &lv, &osd, &[]);
    b.extend([0x3F; exposure::PACKED_LEN]);
    let mut cache = [None, None];
    let f = frame::Frame::from_kfrm(&b, &mut cache).unwrap();
    let _ = frame::compose(&f, true);
    fuzz(&b, |b| {
        let mut cache = [None, None];
        if let Ok(f) = frame::Frame::from_kfrm(b, &mut cache) {
            let _ = frame::compose(&f, true);
            let _ = frame::compose(&f, false);
            let _ = f.message(&mut [None, None]);
        }
    });
    // random header words over random bodies: odd sizes, hash mismatches, huge dimensions
    let mut r = Lcg(5);
    for _ in 0..1000 {
        let mut h = hdr;
        for w in [1, 2, 3, 4, 6, 7, 9, 10] {
            if r.next() % 3 == 0 {
                h[w] = if r.next() % 2 == 0 { r.next() as u32 } else { (r.next() as u32) & 0x0007_0007 };
            }
        }
        let (a, b, c) = (r.next() as usize % 80, r.next() as usize % 40, r.next() as usize % 40);
        let msg = frame::pack(&h, &r.bytes(a), &r.bytes(b), &r.bytes(c));
        let mut cache = [None, None];
        if let Ok(f) = frame::Frame::from_kfrm(&msg, &mut cache) {
            let _ = frame::compose(&f, true);
            let _ = f.message(&mut [None, None]);
        }
    }
    // RLE: random words with run lengths of all sizes
    for _ in 0..3000 {
        let n = r.next() % 12;
        let words: Vec<u8> = (0..n).flat_map(|_| (if r.next() % 2 == 0 { r.next() as u32 } else { (r.next() as u32 % 6) | ((r.next() as u32 & 1) << 31) }).to_le_bytes()).collect();
        let _ = frame::rle_decode(&words, r.next() as usize % 20);
    }
    let _ = frame::rle_decode(&[0xFF; 8], 1 << 20);
    fuzz(&osd, |b| {
        let _ = frame::rle_decode(b, 4);
    });
}

#[test]
fn camera_trailers() {
    let trailer = [0x3Fu8; exposure::PACKED_LEN];
    assert!(exposure::decode_packed(&trailer).is_some());
    fuzz(&trailer, |b| {
        let _ = exposure::decode_packed(b);
        let _ = temp::decode(b);
    });
    for m in 0..=255u8 {
        for fill in [0u8, 1, 0x7F, 0xFF] {
            let mut t = [fill; exposure::PACKED_LEN];
            t[0] = m;
            let _ = exposure::decode_packed(&t);
        }
    }
    for id in 0..=255u8 {
        for ad in [0u16, 1, 0x7FFF, 0xFFFF] {
            let _ = temp::ad_to_c(id, ad);
        }
    }
}
