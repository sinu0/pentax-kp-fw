//! KFRM frames (KPHB_FRAME 0x9F0A, docs/kp-studio-plan.md section 4) and the per-client OSD splice
//! that lets /ws/feed drop stale frames without a client missing an OSD it has not seen yet.
use std::sync::Arc;

pub const MAGIC: u32 = 0x4D52464B; // "KFRM"
pub const HDR: usize = 48;

/// One OSD layer body as the camera (or the v1 builder) sent it.
pub struct Osd {
    pub hash: u32,
    pub rle: bool,
    pub data: Vec<u8>,
}

/// The last body of OSD0 and OSD1; the hashes go back to the camera as P2/P3.
pub type OsdCache = [Option<Arc<Osd>>; 2];

/// A frame as the worker holds it: header flags carry has_lv (bit 0) and osd*_active (bits 5, 6);
/// has_osd/rle bits and the lengths are set per client in `message`.
pub struct Frame {
    pub hdr: [u32; 12],
    pub lv: Vec<u8>,
    pub osd: OsdCache,
}

pub fn pack(hdr: &[u32; 12], lv: &[u8], osd0: &[u8], osd1: &[u8]) -> Vec<u8> {
    let mut h = *hdr;
    (h[5], h[8], h[11]) = (lv.len() as u32, osd0.len() as u32, osd1.len() as u32);
    let mut out = Vec::with_capacity(HDR + lv.len() + osd0.len() + osd1.len());
    h.iter().for_each(|w| out.extend(w.to_le_bytes()));
    out.extend([lv, osd0, osd1].concat());
    out
}

/// Header words and the LV, OSD0, OSD1 bodies.
pub fn parse(b: &[u8]) -> Result<([u32; 12], [&[u8]; 3]), String> {
    if b.len() < HDR {
        return Err(format!("short KPHB_FRAME ({} B)", b.len()));
    }
    let mut h = [0u32; 12];
    for (i, w) in b[..HDR].chunks_exact(4).enumerate() {
        h[i] = u32::from_le_bytes(w.try_into().unwrap());
    }
    if h[0] != MAGIC {
        return Err(format!("bad KPHB_FRAME magic 0x{:08x}", h[0]));
    }
    let (l, o0, o1) = (h[5] as usize, h[8] as usize, h[11] as usize);
    // longer is PTP padding, dropped here so a client never sees trailing bytes
    if HDR + l + o0 + o1 > b.len() {
        return Err(format!("KPHB_FRAME lengths do not fit in {} B", b.len()));
    }
    let body = &b[HDR..];
    Ok((h, [&body[..l], &body[l..l + o0], &body[l + o0..l + o0 + o1]]))
}

/// Transparent-run RLE of RGBA words (the agent's osd_rle): a run of transparent words (0, or the
/// firmware's cleared 0x01000000) is one tag `0x80000000 | n` and decodes as 0; anything else is
/// `n` and the `n` words. `None` when it would not be smaller.
pub fn rle_encode(raw: &[u8]) -> Option<Vec<u8>> {
    let w: Vec<u32> = raw.chunks_exact(4).map(|c| u32::from_le_bytes(c.try_into().unwrap())).collect();
    let mut out: Vec<u32> = Vec::new();
    let mut i = 0;
    while i < w.len() {
        let clear = |x: u32| x == 0 || x == 0x0100_0000;
        let zero = clear(w[i]);
        let j = i + w[i..].iter().take_while(|&&x| clear(x) == zero).count();
        if zero {
            out.push(0x8000_0000 | (j - i) as u32);
        } else {
            out.push((j - i) as u32);
            out.extend(&w[i..j]);
        }
        i = j;
    }
    (out.len() < w.len()).then(|| out.iter().flat_map(|x| x.to_le_bytes()).collect())
}

#[cfg(test)]
pub fn rle_decode(data: &[u8], npix: usize) -> Result<Vec<u8>, String> {
    let w: Vec<u32> = data.chunks_exact(4).map(|c| u32::from_le_bytes(c.try_into().unwrap())).collect();
    let (mut out, mut i) = (Vec::with_capacity(npix * 4), 0);
    while i < w.len() {
        let n = (w[i] & 0x7FFF_FFFF) as usize;
        if out.len() + 4 * n > npix * 4 {
            return Err("RLE run past the layer".into());
        }
        if w[i] & 0x8000_0000 != 0 {
            out.resize(out.len() + 4 * n, 0);
        } else {
            let lit = w.get(i + 1..i + 1 + n).ok_or("RLE literal past the end")?;
            lit.iter().for_each(|x| out.extend(x.to_le_bytes()));
            i += n;
        }
        i += 1;
    }
    if out.len() != npix * 4 {
        return Err(format!("RLE decodes to {} B, expected {}", out.len(), npix * 4));
    }
    Ok(out)
}

/// FNV-1a; never 0, since 0 asks the camera for a full send.
pub fn hash(b: &[u8]) -> u32 {
    b.iter().fold(0x811c_9dc5u32, |h, &x| (h ^ x as u32).wrapping_mul(0x0100_0193)).max(1)
}

/// `rows` rows of `row` bytes out of a buffer with `stride` bytes per row.
pub fn strip(raw: &[u8], stride: usize, row: usize, rows: usize) -> Vec<u8> {
    if stride == row {
        return raw[..row * rows].to_vec();
    }
    (0..rows).flat_map(|y| &raw[y * stride..y * stride + row]).copied().collect()
}

impl Frame {
    /// From a KPHB_FRAME answer; a sent OSD body replaces the cached one.
    pub fn from_kfrm(b: &[u8], cache: &mut OsdCache) -> Result<Frame, String> {
        let (hdr, [lv, o0, o1]) = parse(b)?;
        for (i, body) in [o0, o1].into_iter().enumerate() {
            if hdr[1] & (2 << i) != 0 && !body.is_empty() {
                let rle = hdr[1] & (8 << i) != 0;
                cache[i] = Some(Arc::new(Osd { hash: hdr[7 + 3 * i], rle, data: body.to_vec() }));
            }
        }
        Ok(Frame { hdr, lv: lv.to_vec(), osd: cache.clone() })
    }

    /// From raw layers (the v1 path and --demo): hash each OSD, RLE it when asked and smaller.
    pub fn build(mut hdr: [u32; 12], lv: Vec<u8>, osd: [Option<Vec<u8>>; 2], rle: bool, cache: &mut OsdCache) -> Frame {
        for (i, raw) in osd.into_iter().enumerate() {
            let Some(raw) = raw else { continue };
            let h = hash(&raw);
            hdr[7 + 3 * i] = h;
            if cache[i].as_ref().map(|o| o.hash) != Some(h) {
                let enc = if rle { rle_encode(&raw) } else { None };
                cache[i] = Some(Arc::new(Osd { hash: h, rle: enc.is_some(), data: enc.unwrap_or(raw) }));
            }
        }
        Frame { hdr, lv, osd: cache.clone() }
    }

    /// The KFRM message for one client: an active OSD body goes out when the client has not had
    /// this hash yet (`sent`), otherwise `osd*_len == 0` and the client keeps its last one.
    pub fn message(&self, sent: &mut [Option<u32>; 2]) -> Vec<u8> {
        let mut hdr = self.hdr;
        hdr[1] &= !0b11110;
        let mut body: [&[u8]; 2] = [&[], &[]];
        for i in 0..2 {
            let Some(o) = &self.osd[i] else { continue };
            if hdr[1] & (0x20 << i) != 0 && o.hash == hdr[7 + 3 * i] && sent[i] != Some(o.hash) {
                hdr[1] |= (2 << i) | if o.rle { 8 << i } else { 0 };
                body[i] = &o.data;
                sent[i] = Some(o.hash);
            }
        }
        pack(&hdr, &self.lv, body[0], body[1])
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn header_pack_parse() {
        let mut hdr = [0u32; 12];
        (hdr[0], hdr[1], hdr[4], hdr[9]) = (MAGIC, 0x41, (480 << 16) | 720, (480 << 16) | 720);
        let b = pack(&hdr, &[1, 2, 3], &[], &[9; 8]);
        assert_eq!(&b[..4], b"KFRM");
        let (h, [lv, o0, o1]) = parse(&b).unwrap();
        assert_eq!((h[5], h[8], h[11]), (3, 0, 8));
        assert_eq!((lv, o0, o1), (&[1u8, 2, 3][..], &[][..], &[9u8; 8][..]));
        assert!(parse(&b[..b.len() - 1]).is_err());
        let padded = [&b[..], &[0, 0]].concat();
        assert_eq!(pack(&parse(&padded).unwrap().0, lv, o0, o1), b);
        assert!(parse(&b[..40]).is_err());
        let mut bad = b.clone();
        bad[0] = 0;
        assert!(parse(&bad).is_err());
    }

    #[test]
    fn rle_round_trip() {
        let mut raw = vec![0u8; 4 * 1000];
        raw[400..412].copy_from_slice(&[1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 128]);
        raw[3996] = 1;
        let enc = rle_encode(&raw).unwrap();
        assert_eq!(enc.len(), 4 * 8); // run 100, lit 3 + 3 words, run 896, lit 1 + 1 word
        assert_eq!(rle_decode(&enc, 1000).unwrap(), raw);
        assert!(rle_encode(&[1; 16]).is_none()); // no transparency: not smaller
        assert!(rle_decode(&enc, 999).is_err());
        assert!(rle_decode(&[5, 0, 0, 0], 5).is_err());
    }

    /// Random and truncated KPHB_FRAME answers never panic, and whatever parses re-packs within bounds.
    #[test]
    fn fuzz_kfrm() {
        let mut x = 0x9E3779B9u32;
        let mut rnd = move || {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            x
        };
        let mut hdr = [0u32; 12];
        (hdr[0], hdr[1], hdr[7], hdr[10]) = (MAGIC, 0x7F, 5, 6);
        let good = pack(&hdr, &[1; 30], &[2; 8], &[3; 12]);
        for i in 0..20000 {
            let mut b = if i % 2 == 0 { good.clone() } else { (0..rnd() % 200).map(|_| rnd() as u8).collect() };
            if !b.is_empty() {
                for _ in 0..rnd() % 4 {
                    let at = rnd() as usize % b.len();
                    b[at] = rnd() as u8;
                }
                if i % 5 == 0 {
                    b.truncate(rnd() as usize % b.len());
                }
            }
            if i % 7 == 0 && b.len() >= 4 {
                b[..4].copy_from_slice(b"KFRM");
            }
            let mut cache: OsdCache = [None, None];
            if let Ok(f) = Frame::from_kfrm(&b, &mut cache) {
                let m = f.message(&mut [None, None]);
                assert!(parse(&m).is_ok() && m.len() <= b.len() + HDR);
            }
            let _ = rle_decode(&b, (rnd() % 64) as usize);
        }
    }

    #[test]
    fn osd_splice_per_client() {
        let mut cache: OsdCache = [None, None];
        let mut hdr = [0u32; 12];
        (hdr[0], hdr[1]) = (MAGIC, 0x40);
        let osd = vec![0u8; 4 * 64];
        let f = Frame::build(hdr, vec![], [None, Some(osd.clone())], true, &mut cache);
        let (mut a, mut b) = ([None, None], [None, None]);
        let (h, [_, _, o1]) = parse(&f.message(&mut a)).map(|(h, x)| (h, x.map(<[u8]>::to_vec))).unwrap();
        assert_eq!(h[1], 0x40 | 4 | 16); // has_osd1 + RLE
        assert_eq!(rle_decode(&o1, 64).unwrap(), osd);
        assert_eq!(parse(&f.message(&mut a)).unwrap().0[11], 0); // a already has it
        // the camera answered "unchanged" (no body): a late client still gets the cached body
        let mut kh = f.hdr;
        kh[1] = 0x40;
        let f2 = Frame::from_kfrm(&pack(&kh, &[], &[], &[]), &mut cache).unwrap();
        assert!(parse(&f2.message(&mut b)).unwrap().0[11] > 0);
        assert_eq!(parse(&f2.message(&mut b)).unwrap().0[11], 0);
    }
}
