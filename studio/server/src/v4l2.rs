//! `--v4l2 /dev/videoN`: the composed live view (frame.rs `compose`) written as YUYV to a v4l2loopback device,
//! so OBS, browsers and video calls see the camera as a webcam. Needs `sudo modprobe v4l2loopback exclusive_caps=1`
//! (done by the owner, never by Studio); a plain webcam node refuses the format and the thread ends with a log line.
use std::path::Path;
use std::time::{Duration, Instant};
use std::{fs::OpenOptions, io::Write, os::fd::AsRawFd, sync::Arc};

use crate::worker::Hub;

/// RGB (3 bytes per pixel) to packed YUYV, BT.601 limited range; an odd width drops its last column.
pub fn rgb_to_yuyv(w: usize, h: usize, rgb: &[u8]) -> Vec<u8> {
    let w2 = w & !1;
    let mut out = Vec::with_capacity(w2 * h * 2);
    let yuv = |p: &[u8]| {
        let (r, g, b) = (p[0] as i32, p[1] as i32, p[2] as i32);
        (((66 * r + 129 * g + 25 * b + 128) >> 8) + 16, ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128, ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128)
    };
    for y in 0..h {
        for x in (0..w2).step_by(2) {
            let i = (y * w + x) * 3;
            let (y0, u0, v0) = yuv(&rgb[i..]);
            let (y1, u1, v1) = yuv(&rgb[i + 3..]);
            out.extend([y0 as u8, ((u0 + u1) / 2) as u8, y1 as u8, ((v0 + v1) / 2) as u8]);
        }
    }
    out
}

/// VIDIOC_S_FMT for an OUTPUT-type YUYV format (x86-64 layout of `struct v4l2_format`: 208 bytes).
fn set_format(fd: i32, w: u32, h: u32) -> std::io::Result<()> {
    let mut f = [0u8; 208];
    for (off, v) in [(0, 2u32), (8, w), (12, h), (16, 0x5659_5559), (20, 1), (24, w * 2), (28, w * h * 2), (32, 8)] {
        f[off..off + 4].copy_from_slice(&v.to_ne_bytes());
    }
    // SAFETY: fd is open and f is a live 208-byte buffer, the size VIDIOC_S_FMT (0xC0D05605) reads and writes.
    if unsafe { libc::ioctl(fd, 0xC0D0_5605u32 as libc::c_ulong as _, f.as_mut_ptr()) } < 0 { Err(std::io::Error::last_os_error()) } else { Ok(()) }
}

/// Another process has `dev` open (OBS, a browser, a call app): a /proc fd scan with ours left out.
/// shortcut: processes of other users are not visible (their fd dirs are unreadable); run the reader as the same user.
fn has_reader(dev: &Path) -> bool {
    let me = std::process::id().to_string();
    let Ok(procs) = std::fs::read_dir("/proc") else { return true }; // no /proc: keep the old always-on behaviour
    procs.flatten().filter(|p| p.file_name().to_str().is_some_and(|n| n != me && n.bytes().all(|b| b.is_ascii_digit()))).any(|p| {
        std::fs::read_dir(p.path().join("fd")).into_iter().flatten().flatten().any(|fd| std::fs::read_link(fd.path()).is_ok_and(|l| l == dev))
    })
}

/// LV only (flag 1) unless `osd` (`--v4l2-osd`: LV, OSD0, OSD1, RLE). The camera is polled for the webcam only
/// while another process has the device open, checked every 2 s, and once at the start: with
/// `exclusive_caps=1` readers see the device only after the first frame set its format.
pub fn start(hub: Arc<Hub>, path: String, osd: bool) {
    let rt = tokio::runtime::Handle::current();
    std::thread::spawn(move || {
        let mut dev = match OpenOptions::new().write(true).open(&path) {
            Ok(d) => d,
            Err(e) => return eprintln!("kp-studio: --v4l2 {path}: {e}"),
        };
        let canon = std::fs::canonicalize(&path).unwrap_or_else(|_| path.clone().into());
        let flags = if osd { 15 } else { 1 };
        let mut rx = hub.frames.subscribe();
        let (mut size, mut feed, mut checked) = (None, None, None::<Instant>);
        eprintln!("kp-studio: virtual webcam on {path}{}", if osd { " (with the camera OSD)" } else { "" });
        loop {
            if checked.is_none_or(|t| t.elapsed() >= Duration::from_secs(2)) {
                checked = Some(Instant::now());
                let want = size.is_none() || has_reader(&canon);
                if want != feed.is_some() {
                    feed = want.then(|| {
                        let c = hub.feed_join();
                        hub.feed_set(c.id, Some((flags, false)));
                        c
                    });
                }
            }
            match rt.block_on(tokio::time::timeout(Duration::from_secs(2), rx.changed())) {
                Err(_) => continue,
                Ok(Err(_)) => return,
                Ok(Ok(())) => {}
            }
            let Some(f) = rx.borrow_and_update().clone() else { continue };
            if feed.is_none() {
                continue; // frames for a browser while nobody watches the webcam
            }
            let Ok((w, h, rgb)) = crate::frame::compose(&f, osd) else { continue };
            let w = w & !1;
            if size.is_none() {
                if let Err(e) = set_format(dev.as_raw_fd(), w as u32, h as u32) {
                    return eprintln!("kp-studio: --v4l2 {path}: format refused ({e}); is it a v4l2loopback device?");
                }
                size = Some((w, h));
            }
            // shortcut: a frame of another size (LV half-size toggle) is skipped, not rescaled
            if size == Some((w, h)) && dev.write_all(&rgb_to_yuyv(w, h, &rgb)).is_err() {
                return eprintln!("kp-studio: --v4l2 {path}: write failed, stopping");
            }
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn yuyv_of_black_white_red() {
        assert_eq!(rgb_to_yuyv(2, 1, &[0, 0, 0, 0, 0, 0]), [16, 128, 16, 128]);
        assert_eq!(rgb_to_yuyv(2, 1, &[255, 255, 255, 255, 255, 255]), [235, 128, 235, 128]);
        assert_eq!(rgb_to_yuyv(2, 1, &[255, 0, 0, 255, 0, 0]), [82, 90, 82, 240]);
        assert_eq!(rgb_to_yuyv(3, 2, &[0; 18]).len(), 8); // odd width drops a column
    }

    #[test]
    fn reader_of_another_process() {
        let f = std::env::temp_dir().join(format!("kp-v4l2-reader-{}", std::process::id()));
        std::fs::write(&f, "x").unwrap();
        let _ours = std::fs::File::open(&f).unwrap(); // our own fd does not count
        assert!(!has_reader(&f));
        let mut child = std::process::Command::new("sleep").arg("30").stdin(std::fs::File::open(&f).unwrap()).spawn().unwrap();
        assert!(has_reader(&f));
        child.kill().unwrap();
        child.wait().unwrap();
        assert!(!has_reader(&f));
        std::fs::remove_file(f).unwrap();
    }
}
