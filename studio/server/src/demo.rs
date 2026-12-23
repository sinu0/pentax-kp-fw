//! `--demo`: a simulated camera so the web UI works without a KP. Live view comes from
//! ext/kp_live_{fnear,focused,ffar}.png picked by the simulated focus position, the status screen
//! from ext/kp_live_status.png (gray gradients when the files are missing); OSD1 draws the AF box,
//! focus rail and dial positions. `live`/`menu` switch the GUI mode, `sws` is AF.
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use crate::frame::{self, Frame, OsdCache};
use crate::ptp::{Error, Result, check_cmd_line, check_setting, norm_cam_path};
use crate::worker::{Cam, Entry, Telemetry};

const W: usize = 720;
const H: usize = 480;
const WH: u32 = ((H as u32) << 16) | W as u32;
const DIR: &str = "C:\\DCIM\\100PENTX";

pub struct Demo {
    lv: [Vec<u8>; 3],
    status: Vec<u8>,
    files: Vec<(String, PathBuf)>,
    focus: i32,
    dials: [i32; 4], // fd, rd, md, sfd
    /// The shutter in M (Tv code), and the front dial's click that makes it faster (-1: Rotation Direction reversed).
    tv: u8,
    pub fd_faster: i32,
    af: bool,
    /// The EV button: the rear dial then moves exposure compensation (setting 0x2d), as on the camera.
    xv: bool,
    mode: u32,
    settings: Vec<u8>,
    log: Vec<String>,
    async_out: Option<String>,
    /// What /api/sync wrote (kept in memory: there is no card).
    written: std::collections::HashMap<String, Vec<u8>>,
    t0: Instant,
    last: Instant,
}

/// A 720x480 PNG as RGBA.
fn load_png(path: &Path) -> Option<Vec<u8>> {
    let mut dec = png::Decoder::new(std::io::BufReader::new(std::fs::File::open(path).ok()?));
    dec.set_transformations(png::Transformations::normalize_to_color8() | png::Transformations::ALPHA);
    let mut r = dec.read_info().ok()?;
    let mut buf = vec![0; r.output_buffer_size()?];
    let info = r.next_frame(&mut buf).ok()?;
    if (info.width as usize, info.height as usize) != (W, H) {
        return None;
    }
    buf.truncate(info.buffer_size());
    match info.color_type {
        png::ColorType::Rgba => Some(buf),
        png::ColorType::GrayscaleAlpha => Some(buf.chunks_exact(2).flat_map(|p| [p[0], p[0], p[0], p[1]]).collect()),
        _ => None,
    }
}

fn gradient(seed: u8) -> Vec<u8> {
    (0..W * H).flat_map(|i| [((i % W) / 3) as u8, ((i / W) / 2) as u8, seed, 255]).collect()
}

/// RGBA -> NV12 (full-range BT.601 as the KP's LV plane; UV averaged over 2x2).
pub fn rgba_to_nv12(rgba: &[u8], w: usize, h: usize) -> Vec<u8> {
    let px = |x: usize, y: usize| {
        let p = &rgba[(y * w + x) * 4..][..3];
        (p[0] as f32, p[1] as f32, p[2] as f32)
    };
    let mut out: Vec<u8> = (0..w * h).map(|i| {
        let (r, g, b) = px(i % w, i / w);
        (0.299 * r + 0.587 * g + 0.114 * b).round() as u8
    }).collect();
    for y in (0..h).step_by(2) {
        for x in (0..w).step_by(2) {
            let (mut u, mut v) = (0.0, 0.0);
            for (dx, dy) in [(0, 0), (1, 0), (0, 1), (1, 1)] {
                let (r, g, b) = px((x + dx).min(w - 1), (y + dy).min(h - 1));
                u += -0.1687 * r - 0.3313 * g + 0.5 * b;
                v += 0.5 * r - 0.4187 * g - 0.0813 * b;
            }
            out.push((128.0 + u / 4.0).round().clamp(0.0, 255.0) as u8);
            out.push((128.0 + v / 4.0).round().clamp(0.0, 255.0) as u8);
        }
    }
    out
}

fn fill(buf: &mut [u8], x0: i32, y0: i32, x1: i32, y1: i32, c: [u8; 4]) {
    for y in y0.max(0)..y1.min(H as i32) {
        for x in x0.max(0)..x1.min(W as i32) {
            buf[(y as usize * W + x as usize) * 4..][..4].copy_from_slice(&c);
        }
    }
}

impl Demo {
    pub fn new(root: &Path) -> Demo {
        let ext = root.join("ext");
        let img = |n: &str, seed: u8| load_png(&ext.join(format!("kp_live_{n}.png"))).unwrap_or_else(|| gradient(seed));
        let mut files: Vec<(String, PathBuf)> = std::fs::read_dir(&ext)
            .into_iter()
            .flatten()
            .flatten()
            .map(|e| e.path())
            .filter(|p| p.file_name().and_then(|n| n.to_str()).is_some_and(|n| n.starts_with("kp_live_") && n.ends_with(".png")))
            .map(|p| (p.file_name().unwrap().to_string_lossy().to_uppercase(), p))
            .collect();
        files.sort();
        Demo {
            lv: [("fnear", 60), ("focused", 120), ("ffar", 180)].map(|(n, s)| rgba_to_nv12(&img(n, s), W, H)),
            status: img("status", 30),
            files,
            focus: 0,
            dials: [0; 4],
            tv: 124,
            fd_faster: 1,
            af: false,
            mode: 3,
            // EV compensation 0 EV in 1/3 EV steps
            settings: (0..crate::ptp::SETTING_COUNT).map(|i| [(0x2d, 64), (0x173, 1), (0x174, 1), (0x69, 1), (0x6a, 32), (0x55, 34), (0xa0, 1)].iter().find(|s| s.0 == i).map_or(0, |s| s.1)).collect(),
            xv: false,
            log: Vec::new(),
            async_out: None,
            written: Default::default(),
            t0: Instant::now(),
            last: Instant::now(),
        }
    }

    fn overlay(&self) -> Vec<u8> {
        let mut o = vec![0u8; W * H * 4];
        let (white, amber, green) = ([255, 255, 255, 230], [0xf5, 0x9e, 0x0b, 255], [0x22, 0xc5, 0x5e, 255]);
        let af = if self.af { green } else { white };
        for (x0, y0, x1, y1) in [(336, 216, 384, 219), (336, 261, 384, 264), (336, 216, 339, 264), (381, 216, 384, 264)] {
            fill(&mut o, x0, y0, x1, y1, af);
        }
        fill(&mut o, 160, 452, 560, 455, [255, 255, 255, 140]); // focus rail -1000..1000
        let fx = 360 + self.focus / 5;
        fill(&mut o, fx - 3, 444, fx + 3, 464, amber);
        for (i, y) in [(0, 14), (1, 26)] {
            // front / rear dial clicks
            fill(&mut o, 300, y + 2, 420, y + 3, [255, 255, 255, 140]);
            let dx = 360 + (self.dials[i] * 4).clamp(-60, 60);
            fill(&mut o, dx - 2, y, dx + 2, y + 6, amber);
        }
        o
    }

    fn line(&mut self, l: &str) -> String {
        let w: Vec<&str> = l.split_whitespace().collect();
        let num = |s: &str| if let Some(h) = s.strip_prefix("0x") { i64::from_str_radix(h, 16).ok() } else { s.parse().ok() };
        match w.as_slice() {
            [] => String::new(),
            [verb @ ("press" | "hold" | "release"), key, rest @ ..] => {
                let down = *verb != "release";
                match *key {
                    "sws" => self.af = down,
                    // a full press "writes" a picture: the shot's new-file wait (8 s, then "no new file") ends at once
                    "swr" if *verb == "hold" && !self.files.is_empty() => {
                        let src = self.files.iter().find(|f| f.0.contains("FOCUSED")).unwrap_or(&self.files[0]).1.clone();
                        let n = self.files.iter().filter(|f| f.0.starts_with("IMGP")).count() + 1;
                        self.files.push((format!("IMGP{n:04}.PNG"), src));
                    }
                    "xvavset" => self.xv = *verb == "hold",
                    // lever positions: held = live view (movie standby is mode 3 too), released or flicked = status screen
                    "live" | "movie" => self.mode = if *verb == "hold" { 3 } else { 1 },
                    "menu" if down => self.mode = if self.mode == 74 { 1 } else { 74 },
                    _ => {}
                }
                if *verb == "press" {
                    std::thread::sleep(Duration::from_millis(rest.first().and_then(|s| num(s)).unwrap_or(150).clamp(0, 10000) as u64));
                }
                format!("{verb} ok {key}")
            }
            ["dial", d, v] => match (["fd", "rd", "md", "sfd"].iter().position(|x| x == d), num(v)) {
                (Some(i), Some(v)) => {
                    self.dials[i] = if i < 2 { self.dials[i] + v as i32 } else { v as i32 };
                    if i == 0 && v != 0 {
                        self.tv = crate::ramp::neighbour(68, self.tv, v.signum() as i32 * self.fd_faster, 3).clamp(28, 168);
                    }
                    let ev = crate::jobs::ev_clicks(self.settings[0x2d], 3);
                    if let (true, 1, Some(n)) = (self.xv, i, ev) {
                        self.settings[0x2d] = crate::jobs::ev_code((n + v as i32).clamp(-15, 15), 3);
                    }
                    format!("dial ok {d} {v}")
                }
                _ => "dial err bad dial".into(),
            },
            ["shell", "camctl_drivefocus", n] => {
                self.focus = (self.focus + num(n).unwrap_or(0) as i32).clamp(-1000, 1000);
                "shell rc 0".into()
            }
            ["shell", ..] => "shell rc 0".into(),
            ["sleep", ms] => {
                std::thread::sleep(Duration::from_millis(num(ms).unwrap_or(0).clamp(0, 60000) as u64));
                "sleep ok".into()
            }
            ["setting", "get", id] => match num(id).filter(|&i| (0..self.settings.len() as i64).contains(&i)) {
                Some(i) => format!("setting ok 0x{:08x} ({})", self.settings[i as usize], self.settings[i as usize]),
                None => "setting ok 0xffffffff (4294967295)".into(),
            },
            [cmd, ..] => format!("{cmd} err unknown or bad arguments"),
        }
    }
}

impl Cam for Demo {
    fn cmd(&mut self, lines: &[String]) -> Result<String> {
        for l in lines {
            check_cmd_line(l)?;
        }
        let mut out = String::new();
        for l in lines {
            let r = self.line(l);
            if !r.is_empty() {
                self.log.push(format!("[DEMO] {l} -> {r}"));
                out += &(r + "\r\n");
            }
        }
        Ok(out)
    }

    fn ls(&mut self, path: &str) -> Result<Vec<Entry>> {
        let dir = |n: &str| Entry { name: n.into(), dir: true, size: 0 };
        match norm_cam_path(path).to_uppercase().trim_end_matches('\\') {
            "C:" => Ok(vec![dir("DCIM"), dir("KPHB")]),
            "C:\\DCIM" => Ok(vec![dir("100PENTX")]),
            "C:\\KPHB" => Ok(vec![]),
            DIR => Ok(self.files.iter().map(|(n, p)| Entry { name: n.clone(), dir: false, size: p.metadata().map_or(0, |m| m.len()) }).collect()),
            p => Err(Error::Ptp(format!("demo: no directory {p}"))),
        }
    }

    fn cmd_async(&mut self, lines: &[String]) -> Result<()> {
        self.async_out = Some(self.cmd(lines)?);
        Ok(())
    }

    fn cmd_poll(&mut self) -> Result<Option<String>> {
        Ok(Some(self.async_out.take().unwrap_or_default()))
    }

    fn read_range(&mut self, path: &str, off: u64, len: usize) -> Result<(Vec<u8>, u64)> {
        let p = norm_cam_path(path).to_uppercase();
        let f = self.files.iter().find(|(n, _)| p == format!("{DIR}\\{n}"));
        let b = match self.written.get(&p) {
            Some(b) => b.clone(),
            None => f.and_then(|(_, f)| std::fs::read(f).ok()).ok_or_else(|| Error::Ptp(format!("demo: no file {p}")))?,
        };
        let at = (off as usize).min(b.len());
        Ok((b[at..(at + len.min(1 << 20)).min(b.len())].to_vec(), b.len() as u64))
    }

    /// Guarded like the camera; kept in memory, since there is no card.
    fn write_file(&mut self, path: &str, data: &[u8]) -> Result<()> {
        let p = crate::ptp::check_write_path(path)?.to_uppercase();
        self.written.insert(p, data.to_vec());
        Ok(())
    }

    fn mkdir(&mut self, path: &str) -> Result<()> {
        crate::ptp::check_write_path(path).map(|_| ())
    }

    fn stat(&mut self, path: &str) -> Result<Option<u64>> {
        let p = norm_cam_path(path).to_uppercase();
        if let Some(b) = self.written.get(&p) {
            return Ok(Some(b.len() as u64));
        }
        Ok(self.files.iter().find(|(n, _)| p == format!("{DIR}\\{n}")).and_then(|(_, f)| f.metadata().ok()).map(|m| m.len()))
    }

    fn setting_get(&mut self, id: u32) -> Result<u8> {
        check_setting(id, None)?;
        Ok(self.settings[id as usize])
    }

    /// Bounds checked like the camera; not journaled, since nothing on a camera changes.
    fn setting_set(&mut self, id: u32, val: u32) -> Result<u8> {
        check_setting(id, Some(val))?;
        Ok(std::mem::replace(&mut self.settings[id as usize], val as u8))
    }

    fn status(&mut self) -> Result<Telemetry> {
        Ok(Telemetry {
            gui_mode: self.mode,
            uptime_ms: self.t0.elapsed().as_millis() as u32,
            log_seq: self.log.len() as u32,
            board: 15,
            sd_total: Some(67_860_000_000),
            sd_free: Some(66_790_000_000),
        })
    }

    /// Fixed codes: about 36 (A), 41 (B) and 44 (C) °C.
    fn temp_ad(&mut self) -> Result<Vec<u8>> {
        Ok([600u16, 600, 580, 580, 700, 600, 580].iter().flat_map(|v| v.to_be_bytes()).collect())
    }

    /// M at F8 under a light that falls 8 EV and comes back, 1 EV in 20 s: a sunset to watch the ramping on.
    fn meter(&mut self) -> Result<Option<crate::exposure::Meter>> {
        let ev = (self.t0.elapsed().as_secs_f64() / 20.0) % 16.0;
        let light = 104.0 - 8.0 * if ev < 8.0 { ev } else { 16.0 - ev };
        let (tv, av, sv) = (self.tv, 116, self.settings[crate::camctl::ISO as usize]);
        let dev = 64.0 + (tv as f64 + av as f64 - sv as f64 - 104.0) - light;
        Ok(Some(crate::exposure::Meter { tv, av, sv, dev: dev.round().clamp(2.0, 126.0) as u8, awake: true }))
    }

    fn gui_mode(&mut self) -> Result<u32> {
        Ok(self.mode)
    }

    fn log(&mut self, since: u32) -> Result<(u32, String)> {
        let new = self.log.get(since as usize..).unwrap_or_default();
        Ok((self.log.len() as u32, new.iter().map(|l| format!("{l}\n")).collect()))
    }

    fn frame(&mut self, flags: u32, cache: &mut OsdCache) -> Result<Frame> {
        // ~30 fps, like the real feed
        std::thread::sleep((self.last + Duration::from_millis(33)).saturating_duration_since(Instant::now()));
        self.last = Instant::now();
        let mut hdr = [0u32; 12];
        (hdr[0], hdr[1], hdr[2], hdr[3], hdr[9]) = (frame::MAGIC, 0x40, self.t0.elapsed().as_millis() as u32, self.mode, WH);
        let mut lv = Vec::new();
        if self.mode == 3 {
            hdr[4] = WH;
            if flags & 1 != 0 {
                lv = self.lv[if self.focus < -300 { 0 } else if self.focus > 300 { 2 } else { 1 }].clone();
                hdr[1] |= 1;
            }
        }
        let osd1 = (flags & 4 != 0).then(|| if self.mode == 3 { self.overlay() } else { self.status.clone() });
        Ok(Frame::build(hdr, lv, [None, osd1], flags & 8 != 0, cache))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nv12_and_demo_frame() {
        let white = vec![255u8; 4 * 4 * 2];
        assert_eq!(rgba_to_nv12(&white, 4, 2), [255, 255, 255, 255, 255, 255, 255, 255, 128, 128, 128, 128]);
        let mut d = Demo::new(Path::new("/nonexistent"));
        let mut cache = [None, None];
        let f = d.frame(15, &mut cache).unwrap();
        assert_eq!((f.hdr[1] & 1, f.lv.len()), (1, W * H * 3 / 2));
        assert!(f.osd[1].as_ref().unwrap().rle);
        d.cmd(&["shell camctl_drivefocus 600".into(), "press live 0".into()]).unwrap();
        assert_eq!((d.focus, d.mode), (600, 1));
        assert_eq!(d.frame(15, &mut cache).unwrap().hdr[1] & 1, 0);
        assert!(d.cmd(&["shell MED_NFformat".into()]).is_err());
    }
}
