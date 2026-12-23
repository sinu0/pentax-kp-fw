//! KFRM frames (KPHB_FRAME 0x9F0A, docs/kp-studio-plan.md section 4) and the per-client OSD splice
//! that lets /ws/feed drop stale frames without a client missing an OSD it has not seen yet.
use std::sync::Arc;

pub const MAGIC: u32 = 0x4D52464B; // "KFRM"
pub const HDR: usize = 48;
/// KPHB_FRAME flags_out bit 8: LV body from the camera is a hardware-encoded baseline JPEG.
pub const LV_IS_JPEG: u32 = 0x100;
/// KPHB_FRAME flags_out bit 9: 28-byte exposure/level/HUD trailer follows OSD1 (stripped before WS broadcast).
pub const HAS_EXP: u32 = 0x200;

/// Decode a baseline JPEG (from KPHB_FRAME flags 0x40 / flags_out 0x100) directly into
/// packed NV12 (full-range YCbCr 4:2:0) so the WebGL2 renderer and GPU assist tools work unchanged.
pub fn decode_jpeg_nv12(jpeg: &[u8]) -> Result<(usize, usize, Vec<u8>), String> {
    use zune_jpeg::JpegDecoder;
    use zune_jpeg::zune_core::bytestream::ZCursor;
    use zune_jpeg::zune_core::colorspace::ColorSpace;
    use zune_jpeg::zune_core::options::DecoderOptions;

    let opts = DecoderOptions::default().jpeg_set_out_colorspace(ColorSpace::YCbCr);
    let mut dec = JpegDecoder::new_with_options(ZCursor::new(jpeg), opts);
    let ycbcr = dec.decode().map_err(|e| format!("KPHB_FRAME JPEG decode: {e:?}"))?;
    let info = dec.info().ok_or_else(|| "KPHB_FRAME JPEG: missing header info".to_string())?;
    let (src_w, src_h) = (info.width as usize, info.height as usize);
    let (w, h) = (src_w & !1, src_h & !1);
    if w == 0 || h == 0 || ycbcr.len() < src_w * src_h * 3 {
        return Err(format!("KPHB_FRAME JPEG: unsupported dimensions {src_w}x{src_h}"));
    }
    let ylen = w * h;
    let mut nv12 = vec![0u8; ylen + ylen / 2];
    let (y_plane, uv_plane) = nv12.split_at_mut(ylen);
    let row_stride = src_w * 3;
    for y in 0..h {
        let src_row = &ycbcr[y * row_stride..y * row_stride + w * 3];
        let dst_row = &mut y_plane[y * w..(y + 1) * w];
        for x in 0..w {
            dst_row[x] = src_row[x * 3];
        }
    }
    for y in (0..h).step_by(2) {
        let r0 = &ycbcr[y * row_stride..y * row_stride + w * 3];
        let r1 = &ycbcr[(y + 1) * row_stride..(y + 1) * row_stride + w * 3];
        let uv_row = &mut uv_plane[(y / 2) * w..(y / 2 + 1) * w];
        for x in (0..w).step_by(2) {
            let i0 = x * 3;
            let i1 = i0 + 3;
            let cb = (r0[i0 + 1] as u16 + r0[i1 + 1] as u16 + r1[i0 + 1] as u16 + r1[i1 + 1] as u16 + 2) >> 2;
            let cr = (r0[i0 + 2] as u16 + r0[i1 + 2] as u16 + r1[i0 + 2] as u16 + r1[i1 + 2] as u16 + 2) >> 2;
            uv_row[x] = cb as u8;
            uv_row[x + 1] = cr as u8;
        }
    }
    Ok((w, h, nv12))
}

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
    /// Wire bytes received from the camera for this frame (compressed JPEG + RLE OSD, before decode).
    pub wire_bytes: usize,
    /// Wire bytes of the LV payload from the camera (compressed JPEG size when LV_IS_JPEG is set).
    pub wire_lv_bytes: usize,
    pub osd: OsdCache,
    /// Optional exposure/level/HUD snapshot piggybacked by KPHB_FRAME (flags_out 0x200).
    pub exposure: Option<crate::exposure::Exposure>,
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

pub fn rle_decode(data: &[u8], npix: usize) -> Result<Vec<u8>, String> {
    let w: Vec<u32> = data.chunks_exact(4).map(|c| u32::from_le_bytes(c.try_into().unwrap())).collect();
    let (mut out, mut i) = (Vec::with_capacity((npix * 4).min(1 << 20)), 0); // the header decides npix: no huge up-front allocation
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
    /// If the camera sent HW-compressed JPEG LV (flags_out 0x100), decode to packed NV12 here
    /// while keeping bit 0x100 set in `hdr[1]` so State.lv and the UI report HW JPEG mode.
    pub fn from_kfrm(b: &[u8], cache: &mut OsdCache) -> Result<Frame, String> {
        let (mut hdr, [lv, o0, o1]) = parse(b)?;
        let trailer_off = HDR + lv.len() + o0.len() + o1.len();
        let exposure = if hdr[1] & HAS_EXP != 0 && trailer_off + crate::exposure::PACKED_LEN <= b.len() {
            hdr[1] &= !HAS_EXP; // keep browser KFRM header clean & backwards-compatible
            crate::exposure::decode_packed(&b[trailer_off..trailer_off + crate::exposure::PACKED_LEN])
        } else {
            None
        };
        let wire_lv_bytes = lv.len();
        let wire_bytes = trailer_off + if exposure.is_some() { crate::exposure::PACKED_LEN } else { 0 };
        let lv_buf = if hdr[1] & LV_IS_JPEG != 0 && !lv.is_empty() {
            let (w, h, nv12) = decode_jpeg_nv12(lv)?;
            hdr[4] = ((h as u32) << 16) | (w as u32);
            hdr[5] = nv12.len() as u32;
            nv12
        } else {
            lv.to_vec()
        };
        for (i, body) in [o0, o1].into_iter().enumerate() {
            if hdr[1] & (2 << i) != 0 && !body.is_empty() {
                let rle = hdr[1] & (8 << i) != 0;
                cache[i] = Some(Arc::new(Osd { hash: hdr[7 + 3 * i], rle, data: body.to_vec() }));
            }
        }
        Ok(Frame { hdr, lv: lv_buf, wire_bytes, wire_lv_bytes, osd: cache.clone(), exposure })
    }

    /// From raw layers (the v1 path and --demo): hash each OSD, RLE it when asked and smaller.
    pub fn build(mut hdr: [u32; 12], lv: Vec<u8>, osd: [Option<Vec<u8>>; 2], rle: bool, cache: &mut OsdCache) -> Frame {
        let mut wire_osd = 0usize;
        for (i, raw) in osd.into_iter().enumerate() {
            let Some(raw) = raw else { continue };
            let h = hash(&raw);
            hdr[7 + 3 * i] = h;
            if cache[i].as_ref().map(|o| o.hash) != Some(h) {
                let enc = if rle { rle_encode(&raw) } else { None };
                let is_rle = enc.is_some();
                let body = enc.unwrap_or(raw);
                wire_osd += body.len();
                cache[i] = Some(Arc::new(Osd { hash: h, rle: is_rle, data: body }));
            }
        }
        let wire_lv_bytes = lv.len();
        let wire_bytes = HDR + wire_lv_bytes + wire_osd;
        Frame { hdr, lv, wire_bytes, wire_lv_bytes, osd: cache.clone(), exposure: None }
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

/// The LCD as the camera shows it, as RGB: LV (nearest-scaled to the OSD size) under the active
/// OSD0 and OSD1, the same full-range BT.601 and alpha blend as the web shader (`gl.js`).
/// `osd` false: the clean LV alone (the webcam), whatever OSD another client asked for.
pub fn compose(f: &Frame, osd: bool) -> Result<(usize, usize, Vec<u8>), String> {
    let dims = |v: u32| ((v & 0xFFFF) as usize, (v >> 16) as usize);
    let mut layers = vec![];
    for i in 0..2 {
        let Some(o) = f.osd[i].as_ref().filter(|_| osd) else { continue };
        if f.hdr[1] & (0x20 << i) == 0 || o.hash != f.hdr[7 + 3 * i] {
            continue;
        }
        let (w, h) = dims(f.hdr[6 + 3 * i]);
        if w == 0 || h == 0 {
            continue; // an empty layer has nothing to blend (and would index an empty buffer)
        }
        if w * h > 1 << 22 {
            // an RLE run of 4 B could otherwise decode to GBs; 4 Mpx leaves room for an HDMI-sized layer (the LCD's is 0.35)
            return Err(format!("OSD{i} {w}x{h} is too big"));
        }
        let px = if o.rle { rle_decode(&o.data, w * h)? } else { o.data.clone() };
        if px.len() != w * h * 4 {
            return Err(format!("OSD{i} {w}x{h} does not match {} B", px.len()));
        }
        layers.push((w, h, px));
    }
    let lv = (f.hdr[1] & 1 != 0).then(|| dims(f.hdr[4])).filter(|&(w, h)| w > 0 && w % 2 == 0 && h % 2 == 0 && f.lv.len() == w * h * 3 / 2); // NV12: odd sizes would read past the chroma
    let (w, h) = layers.first().map(|l| (l.0, l.1)).or(lv).ok_or("the frame has no LV and no OSD")?;
    let mut rgb = vec![0u8; w * h * 3];
    if let Some((lw, lh)) = lv {
        for y in 0..h {
            let sy = y * lh / h;
            for x in 0..w {
                let sx = x * lw / w;
                let l = f.lv[sy * lw + sx] as f32;
                let c = lw * lh + (sy / 2) * lw + (sx & !1);
                let (cb, cr) = (f.lv[c] as f32 - 128.0, f.lv[c + 1] as f32 - 128.0);
                let px = [l + 1.402 * cr, l - 0.344 * cb - 0.714 * cr, l + 1.772 * cb];
                for k in 0..3 {
                    rgb[(y * w + x) * 3 + k] = px[k].clamp(0.0, 255.0) as u8;
                }
            }
        }
    }
    for (lw, lh, px) in &layers {
        for y in 0..h {
            for x in 0..w {
                let s = &px[((y * lh / h) * lw + x * lw / w) * 4..][..4];
                let a = s[3] as u32;
                for k in 0..3 {
                    let d = &mut rgb[(y * w + x) * 3 + k];
                    *d = ((*d as u32 * (255 - a) + s[k] as u32 * a) / 255) as u8;
                }
            }
        }
    }
    Ok((w, h, rgb))
}

/// `compose` as a PNG file.
pub fn screen_png(f: &Frame) -> Result<Vec<u8>, String> {
    let (w, h, rgb) = compose(f, true)?;
    let mut out = vec![];
    let mut enc = png::Encoder::new(&mut out, w as u32, h as u32);
    enc.set_color(png::ColorType::Rgb);
    enc.set_compression(png::Compression::Fast);
    enc.write_header().and_then(|mut wr| wr.write_image_data(&rgb)).map_err(|e| e.to_string())?;
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn compose_skips_odd_nv12_sizes() {
        let mut hdr = [0u32; 12];
        (hdr[1], hdr[4]) = (1, (3 << 16) | 3); // 3x3 LV, 13 B would be "3*3*3/2"
        let f = Frame { hdr, lv: vec![0; 13], wire_bytes: 0, wire_lv_bytes: 0, osd: [None, None], exposure: None };
        assert!(compose(&f, false).is_err()); // no panic, the LV is not composed
        let f = Frame { hdr: [0, 1, 0, 0, (2 << 16) | 2, 0, 0, 0, 0, 0, 0, 0], lv: vec![0; 6], ..f };
        assert_eq!(compose(&f, false).unwrap().0, 2);
    }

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

    #[test]
    fn exp_trailer_roundtrip() {
        let mut hdr = [0u32; 12];
        (hdr[0], hdr[1]) = (MAGIC, HAS_EXP);
        let mut raw = pack(&hdr, &[], &[], &[]);
        // mask = all 6 services (0x3f), Av 1/125 F8.0 ISO AUTO 200 EV 0.0, 66%, roll=-3 pitch=+2, SR ON, Auto/AWB/RAW DNG/Select/AF.S/Single/Multi
        let mut tr = [0u8; crate::exposure::PACKED_LEN];
        tr[0] = 0x3f;
        tr[1..6].copy_from_slice(&[124, 116, 40, 64, 0]);
        tr[6..13].copy_from_slice(&[5, 6, 0, 1, 0, 0, 0]);
        tr[13..15].copy_from_slice(&[0xf2, 0x41]);
        tr[15..18].copy_from_slice(&[1, 0xfd, 2]);
        tr[18] = 0x80;
        tr[19..27].copy_from_slice(&[0, 1, 4, 1, 0, 0, 1, 12]);
        raw.extend_from_slice(&tr);
        let mut cache: OsdCache = [None, None];
        let f = Frame::from_kfrm(&raw, &mut cache).unwrap();
        assert_eq!(f.hdr[1] & HAS_EXP, 0); // stripped before WS broadcast
        let e = f.exposure.expect("decoded exposure");
        assert_eq!((e.mode.as_deref(), e.shutter.as_deref(), e.aperture.as_deref(), e.iso.as_deref()), (Some("Av"), Some("1/125"), Some("F8.0"), Some("AUTO 200")));
        assert_eq!((e.orient, e.roll, e.pitch, e.sr), (Some(1), Some(-3), Some(2), Some(true)));
        assert_eq!((e.custom_image.as_deref(), e.wb.as_deref(), e.format.as_deref(), e.af_mode.as_deref(), e.af_area.as_deref(), e.drive.as_deref(), e.metering.as_deref()),
                   (Some("Auto"), Some("AWB"), Some("RAW DNG"), None, Some("Select"), Some("Single"), None)); // AF/metering: not in the trailer
    }

    #[test]
    fn jpeg_kfrm_decode() {
        // Minimal valid 16x16 baseline 4:2:0 JPEG (solid gray Y=128, Cb=128, Cr=128)
        let jpg = std::fs::read(std::path::Path::new(crate::ROOT).join("emu/kp/kp_rear.jpg"));
        if let Ok(jpg) = jpg {
            let mut hdr = [0u32; 12];
            (hdr[0], hdr[1], hdr[4]) = (MAGIC, 0x101, (480 << 16) | 720);
            let raw = pack(&hdr, &jpg, &[], &[]);
            let mut cache: OsdCache = [None, None];
            let f = Frame::from_kfrm(&raw, &mut cache).unwrap();
            let (w, h) = ((f.hdr[4] & 0xFFFF) as usize, (f.hdr[4] >> 16) as usize);
            assert!(w > 0 && h > 0 && w % 2 == 0 && h % 2 == 0);
            assert_eq!(f.hdr[1] & 0x101, 0x101);
            assert_eq!(f.lv.len(), w * h * 3 / 2);
            assert_eq!(f.hdr[5] as usize, f.lv.len());
            // Corrupted JPEG with LV_IS_JPEG must return Err rather than panicking
            let bad = pack(&hdr, &[0xFF, 0xD8, 0x00, 0x00], &[], &[]);
            assert!(Frame::from_kfrm(&bad, &mut cache).is_err());
        }
    }

    #[test]
    fn compose_blends_osd_over_lv() {
        let mut cache: OsdCache = [None, None];
        // 4x2 grey LV (Y 100, neutral chroma) under a 2x1 OSD0: opaque red, then transparent
        let lv = [vec![100u8; 8], vec![128u8; 4]].concat();
        let osd = [255, 0, 0, 255, 0, 0, 0, 0].to_vec();
        let mut hdr = [0u32; 12];
        (hdr[0], hdr[1], hdr[4], hdr[6]) = (MAGIC, 0x21, (2 << 16) | 4, (1 << 16) | 2);
        let f = Frame::build(hdr, lv, [Some(osd), None], false, &mut cache);
        let (w, h, rgb) = compose(&f, true).unwrap();
        assert_eq!((w, h), (2, 1));
        assert_eq!(&rgb, &[255, 0, 0, 100, 100, 100]);
        let (w, h, rgb) = compose(&f, false).unwrap(); // the webcam without --v4l2-osd: LV only, at LV size
        assert_eq!((w, h, rgb), (4, 2, vec![100; 24]));
        assert!(screen_png(&f).unwrap().starts_with(b"\x89PNG"));
    }
}
