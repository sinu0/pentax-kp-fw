//! PTP to the running Pentax KP (25fb:017f) with the KPHB agent ops, and the host-side safety
//! guards of tools/kp_usb.py (docs/kp-studio-plan.md section 2). PTP only: never MSC, never flash.
use std::fmt;
use std::io::Write;
use std::path::PathBuf;
use std::time::{Duration, Instant};

use nusb::MaybeFuture;
use nusb::transfer::{Buffer, Bulk, In, Out, TransferError};

use crate::frame::{self, Frame, OsdCache};
use crate::worker::{Cam, Entry, Telemetry};

#[derive(Debug, Clone)]
pub enum Error {
    /// Refused by a guard or a bad request (HTTP 400).
    Refused(String),
    /// No camera connected, or it does not answer in time (HTTP 503).
    NoCamera(String),
    /// Something else runs (a job): HTTP 409.
    Conflict(String),
    /// The camera answered with an error (HTTP 502).
    Ptp(String),
    /// The link is gone or out of step; the worker reconnects (HTTP 502).
    Usb(String),
    /// A host tool is missing (HTTP 501).
    Unsupported(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        match self {
            Error::Refused(m) | Error::NoCamera(m) | Error::Conflict(m) | Error::Ptp(m) | Error::Usb(m) | Error::Unsupported(m) => f.write_str(m),
        }
    }
}

pub type Result<T> = std::result::Result<T, Error>;

pub const CMD: u16 = 1;
pub const DATA: u16 = 2;
pub const RESP: u16 = 3;
const OK: u16 = 0x2001;

pub const OPEN_SESSION: u16 = 0x1002;
pub const GET_STORAGE_IDS: u16 = 0x1004;
pub const GET_STORAGE_INFO: u16 = 0x1005;
pub const KPHB_INFO: u16 = 0x9F00;
pub const KPHB_PEEK: u16 = 0x9F01;
pub const KPHB_CMD: u16 = 0x9F03;
pub const KPHB_CMD_RES: u16 = 0x9F04;
pub const KPHB_FS_LS: u16 = 0x9F05;
pub const KPHB_FS_PATH: u16 = 0x9F06;
pub const KPHB_FS_READ: u16 = 0x9F07;
pub const KPHB_FS_WRITE: u16 = 0x9F08;
pub const KPHB_LOG: u16 = 0x9F09;
pub const KPHB_FRAME: u16 = 0x9F0A;

/// The only ops the server sends: a subset of kp_usb.py's whitelist. Never FormatStore,
/// SetDevicePropValue, PentaxShutdown, InvokeCameraTask, PtpGeneralCommand or other Pentax vendor
/// ops, no POKE; FS_WRITE only for /api/sync, behind the C:\ + FWDC* guard.
pub const ALLOWED: [u16; 13] = [
    OPEN_SESSION, GET_STORAGE_IDS, GET_STORAGE_INFO, KPHB_INFO, KPHB_PEEK, KPHB_CMD, KPHB_CMD_RES,
    KPHB_FS_LS, KPHB_FS_PATH, KPHB_FS_READ, KPHB_FS_WRITE, KPHB_LOG, KPHB_FRAME,
];

pub fn container(kind: u16, code: u16, tid: u32, payload: &[u8]) -> Vec<u8> {
    let mut c = Vec::with_capacity(12 + payload.len());
    c.extend(((12 + payload.len()) as u32).to_le_bytes());
    c.extend(kind.to_le_bytes());
    c.extend(code.to_le_bytes());
    c.extend(tid.to_le_bytes());
    c.extend(payload);
    c
}

/// (kind, code, tid, payload) of one whole container.
pub fn parse_container(c: &[u8]) -> Result<(u16, u16, u32, &[u8])> {
    let len = c.get(..4).map_or(0, |b| u32::from_le_bytes(b.try_into().unwrap()) as usize);
    if c.len() < 12 || len != c.len() {
        return Err(Error::Usb(format!("bad PTP container ({} B, header says {len})", c.len())));
    }
    let u16_at = |o: usize| u16::from_le_bytes([c[o], c[o + 1]]);
    Ok((u16_at(4), u16_at(6), u32::from_le_bytes(c[8..12].try_into().unwrap()), &c[12..]))
}

/// The agent's send buffer is 8 MB; anything past 16 MB is a link out of step, not data.
pub const MAX_CONTAINER: usize = 16 << 20;

pub fn words(b: &[u8]) -> Vec<u32> {
    b.chunks_exact(4).map(|w| u32::from_le_bytes(w.try_into().unwrap())).collect()
}

/// Carries the PTP container stream: what goes over bulk OUT, and whole containers from bulk IN.
/// USB, or the QEMU hostlink socket (`--emu`).
pub trait Transport: Send {
    fn send(&mut self, bytes: &[u8], timeout: Duration) -> Result<()>;
    /// One whole container (12-byte header + payload).
    fn recv(&mut self, timeout: Duration) -> Result<Vec<u8>>;
}

/// diag (KP_FRAME_TIMING): when the first bulk-in chunk of the latest container arrived.
pub static FIRST_CHUNK: std::sync::Mutex<Option<Instant>> = std::sync::Mutex::new(None);

/// KP_FRAME_TIMING=1 is read once; off, the per-packet FIRST_CHUNK lock is skipped.
pub fn frame_timing() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("KP_FRAME_TIMING").is_some())
}

pub struct UsbTransport {
    out: nusb::Endpoint<Bulk, Out>,
    inp: nusb::Endpoint<Bulk, In>,
    extra: Vec<u8>,
}

fn usb_err(e: TransferError) -> Error {
    Error::Usb(format!("USB transfer failed: {e:?}"))
}

/// Find the KP, claim its PTP interface (bulk in/out; the interrupt endpoint is not used).
/// If gvfs holds it (it grabs the camera at every plug-in), ask gvfs to let go once and retry.
pub fn open_usb() -> Result<UsbTransport> {
    match open_usb_once() {
        Err(Error::NoCamera(m)) if m.starts_with("camera busy") => {
            release_gvfs();
            open_usb_once()
        }
        r => r,
    }
}

/// `gio mount -u` for the KP's gvfs gphoto2 mount (the user's own desktop service; nothing else is touched).
fn release_gvfs() {
    let serial = nusb::list_devices()
        .wait()
        .ok()
        .and_then(|mut l| l.find(|d| d.vendor_id() == 0x25fb && d.product_id() == 0x017f))
        .and_then(|d| d.serial_number().map(str::to_string));
    if let Some(serial) = serial {
        let uri = format!("gphoto2://RICOH_IMAGING_COMPANY__LTD._PENTAX_KP_{serial}/");
        let ok = std::process::Command::new("gio").args(["mount", "-u", &uri]).status().is_ok_and(|s| s.success());
        eprintln!("kp-studio: camera was held by gvfs; {} {uri}", if ok { "released" } else { "could not release" });
        std::thread::sleep(Duration::from_millis(500));
    }
}

/// USB port reset of the KP: it enumerates again and the agent opens a fresh PTP session
/// (used when the camera is on USB but no longer answers PTP).
pub fn reset_usb() {
    if let Some(di) = nusb::list_devices()
        .wait()
        .ok()
        .and_then(|mut l| l.find(|d| d.vendor_id() == 0x25fb && d.product_id() == 0x017f))
    {
        let r = di.open().wait().map(|d| d.reset().wait());
        eprintln!("kp-studio: camera on USB but not answering PTP: USB reset {}", if matches!(r, Ok(Ok(()))) { "done" } else { "failed" });
    }
}

fn open_usb_once() -> Result<UsbTransport> {
    let gone = |m: String| Error::NoCamera(m);
    let di = nusb::list_devices()
        .wait()
        .map_err(|e| gone(format!("USB enumeration failed: {e}")))?
        .find(|d| d.vendor_id() == 0x25fb && d.product_id() == 0x017f)
        .ok_or_else(|| {
            gone("no Pentax KP in PTP mode (25fb:017f) on USB: start the camera with the launcher card \
                  (AGENT.KPHB) and plug in the cable"
                .into())
        })?;
    let open_err = |e: nusb::Error| match e.kind() {
        nusb::ErrorKind::Busy => gone(format!(
            "camera busy, probably held by gvfsd-gphoto2: run `gio mount -u \
             gphoto2://RICOH_IMAGING_COMPANY__LTD._PENTAX_KP_{}/` (`gio mount -l` lists it)",
            di.serial_number().unwrap_or("<serial>")
        )),
        nusb::ErrorKind::PermissionDenied => {
            gone("no access to the camera's /dev/bus/usb node: add a udev rule for 25fb:017f".into())
        }
        _ => gone(format!("cannot open the camera: {e}")),
    };
    let dev = di.open().wait().map_err(open_err)?;
    let cfg = dev.active_configuration().map_err(|e| gone(format!("camera not configured: {e}")))?;
    let (num, ep_in, ep_out) = cfg
        .interface_alt_settings()
        .filter(|i| i.class() == 6)
        .find_map(|i| {
            let ep = |dir| {
                i.endpoints()
                    .find(|e| e.transfer_type() == nusb::descriptors::TransferType::Bulk && e.direction() == dir)
                    .map(|e| e.address())
            };
            Some((i.interface_number(), ep(nusb::transfer::Direction::In)?, ep(nusb::transfer::Direction::Out)?))
        })
        .ok_or_else(|| gone("the camera has no PTP interface".into()))?;
    // A plain claim: if gvfs holds the interface we report it instead of taking it away.
    let intf = dev.claim_interface(num).wait().map_err(open_err)?;
    let ep = |e: nusb::Error| gone(format!("PTP endpoint: {e}"));
    Ok(UsbTransport {
        out: intf.endpoint::<Bulk, Out>(ep_out).map_err(ep)?,
        inp: intf.endpoint::<Bulk, In>(ep_in).map_err(ep)?,
        extra: Vec::new(),
    })
}

impl Transport for UsbTransport {
    fn send(&mut self, bytes: &[u8], timeout: Duration) -> Result<()> {
        self.out.transfer_blocking(bytes.to_vec().into(), timeout).status.map_err(usb_err)?;
        if bytes.len() % self.out.max_packet_size() == 0 {
            self.out.transfer_blocking(Buffer::new(0), timeout).status.map_err(usb_err)?;
        }
        Ok(())
    }

    fn recv(&mut self, timeout: Duration) -> Result<Vec<u8>> {
        let deadline = Instant::now() + timeout;
        let mut buf = std::mem::take(&mut self.extra);
        loop {
            let need = match buf.get(..4) {
                Some(b) => u32::from_le_bytes(b.try_into().unwrap()) as usize,
                None => 12,
            };
            if !(12..=MAX_CONTAINER).contains(&need) {
                return Err(Error::Usb(format!("bad PTP container length {need}")));
            }
            if buf.len() >= need {
                self.extra = buf.split_off(need);
                return Ok(buf);
            }
            let left = deadline.saturating_duration_since(Instant::now());
            if left.is_zero() {
                return Err(Error::Usb("USB read timed out".into()));
            }
            let mps = self.inp.max_packet_size();
            let want = (need - buf.len()).div_ceil(mps).clamp(0x4000 / mps, 0x800000 / mps) * mps;
            // A zero-length packet (data length a multiple of the packet size) reads as 0 bytes.
            let c = self.inp.transfer_blocking(Buffer::new(want), left);
            c.status.map_err(usb_err)?;
            if buf.is_empty() && frame_timing() {
                FIRST_CHUNK.lock().unwrap().get_or_insert_with(Instant::now); // first container of the call only
            }
            buf.extend_from_slice(&c.buffer[..c.actual_len]);
        }
    }
}

/// The QEMU emulator link (qemu/hw/misc/kp-hostlink.c, `./kp emu-link`): the same container bytes as
/// USB bulk over a unix socket; the first u32 of each container is its length.
pub struct UnixTransport(std::os::unix::net::UnixStream);

pub fn open_unix(path: &std::path::Path) -> Result<UnixTransport> {
    std::os::unix::net::UnixStream::connect(path).map(UnixTransport).map_err(|e| {
        Error::NoCamera(format!("no emulator link at {} ({e}): start one with ./kp emu-link", path.display()))
    })
}

fn sock_err(e: std::io::Error) -> Error {
    match e.kind() {
        std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut => Error::Usb("emulator link: the camera did not answer in time".into()),
        _ => Error::Usb(format!("emulator link: {e}")),
    }
}

impl Transport for UnixTransport {
    fn send(&mut self, bytes: &[u8], timeout: Duration) -> Result<()> {
        use std::io::Write;
        self.0.set_write_timeout(Some(timeout)).map_err(sock_err)?;
        self.0.write_all(bytes).map_err(sock_err)
    }

    fn recv(&mut self, timeout: Duration) -> Result<Vec<u8>> {
        use std::io::Read;
        // shortcut: the timeout is per read, not per container; a guest that trickles bytes could take longer
        self.0.set_read_timeout(Some(timeout)).map_err(sock_err)?;
        let mut buf = vec![0u8; 4];
        self.0.read_exact(&mut buf).map_err(sock_err)?;
        let need = u32::from_le_bytes(buf[..4].try_into().unwrap()) as usize;
        if !(12..=MAX_CONTAINER).contains(&need) {
            return Err(Error::Usb(format!("emulator link: bad container length {need}")));
        }
        buf.resize(need, 0);
        self.0.read_exact(&mut buf[4..]).map_err(sock_err)?;
        Ok(buf)
    }
}

/// KPHB_INFO (0x9F00): the fields the server uses.
#[derive(Debug, Clone, Copy)]
pub struct Info {
    pub proto_ver: u32,
    pub ticks_ms: u32,
    pub gui_mode: u32,
    pub log_seq: u32,
    pub osd1: (u32, u32, u32, u32), // sa, w, h, pitch
    pub osd0: (u32, u32, u32, u32), // sa, aren, isize, pitch
    pub main: (u32, u32, u32, u32, u32, u32), // ysa, trg, idt, isize, yhga, csa
    pub board_ver: u32,
}

pub fn parse_info(b: &[u8]) -> Result<Info> {
    let w = words(b);
    if w.len() < 24 || w[0] != 0x4248504B {
        return Err(Error::Ptp(format!("bad KPHB_INFO ({} B)", b.len())));
    }
    Ok(Info {
        proto_ver: w[1],
        ticks_ms: w[3],
        gui_mode: w[4],
        log_seq: w[7],
        osd1: (w[8], w[9], w[10], w[11]),
        osd0: (w[12], w[13], w[14], w[15]),
        main: (w[16], w[17], w[18], w[19], w[20], w[21]),
        board_ver: w[22],
    })
}

pub struct Camera {
    t: Box<dyn Transport>,
    tid: u32,
    proto: u32,
    journal: PathBuf,
    sd: (Option<u64>, Option<u64>, Option<Instant>),
}

/// Per transfer: a camera that stops answering is dropped after this and the worker reconnects.
const T: Duration = Duration::from_secs(5);
/// KPHB_CMD waits on the camera side up to 15 s for the agent task (cmd_rx_first).
const T_CMD: Duration = Duration::from_secs(20);
const T_LONG: Duration = Duration::from_secs(20);

impl Camera {
    /// Open the PTP session (an already open one is fine) and read the agent's protocol version.
    pub fn open(t: Box<dyn Transport>, journal: PathBuf) -> Result<Camera> {
        let mut c = Camera { t, tid: 0, proto: 0, journal, sd: (None, None, None) };
        match c.call(OPEN_SESSION, &[1], None, T) {
            Err(Error::Ptp(m)) if m.ends_with("0x201e") => {}
            r => {
                r?;
            }
        }
        c.proto = match c.info() {
            Ok(i) => i.proto_ver,
            Err(Error::Ptp(_)) => 0,
            Err(e) => return Err(e),
        };
        Ok(c)
    }

    /// One PTP transaction: (response params, data in).
    pub fn call(&mut self, code: u16, params: &[u32], send: Option<&[u8]>, timeout: Duration) -> Result<(Vec<u32>, Vec<u8>)> {
        if !ALLOWED.contains(&code) {
            return Err(Error::Refused(format!("PTP op 0x{code:04x} is not allowed")));
        }
        self.tid = if code == OPEN_SESSION { 0 } else { self.tid.wrapping_add(1) };
        let p: Vec<u8> = params.iter().flat_map(|w| w.to_le_bytes()).collect();
        self.t.send(&container(CMD, code, self.tid, &p), timeout)?;
        if let Some(d) = send {
            self.t.send(&container(DATA, code, self.tid, d), timeout)?;
        }
        let (mut data, mut stale) = (Vec::new(), 0);
        loop {
            let c = self.t.recv(timeout)?;
            let (kind, rc, tid, body) = parse_container(&c)?;
            // a leftover answer to an earlier (interrupted) transaction: drop it and keep reading, so one
            // aborted op does not shift every later answer by one
            if tid != self.tid && matches!(kind, DATA | RESP) {
                stale += 1;
                if stale > 16 {
                    return Err(Error::Usb(format!("op 0x{code:04x}: PTP answers out of step (tid {tid}, want {})", self.tid)));
                }
                continue;
            }
            match kind {
                DATA if data.len() + body.len() > MAX_CONTAINER => {
                    return Err(Error::Usb(format!("op 0x{code:04x}: more than {MAX_CONTAINER} B of data")));
                }
                DATA => data.extend_from_slice(body),
                RESP if rc == OK => return Ok((words(body), data)),
                RESP => return Err(Error::Ptp(format!("op 0x{code:04x}: response 0x{rc:04x}"))),
                _ => {}
            }
        }
    }

    pub fn info(&mut self) -> Result<Info> {
        parse_info(&self.call(KPHB_INFO, &[], None, T)?.1)
    }

    pub fn peek(&mut self, addr: u32, len: usize) -> Result<Vec<u8>> {
        let mut out = Vec::with_capacity(len);
        while out.len() < len {
            let n = (len - out.len()).min(0x80000) as u32;
            let (_, d) = self.call(KPHB_PEEK, &[addr + out.len() as u32, n], None, Duration::from_secs(30))?;
            if d.is_empty() {
                return Err(Error::Ptp(format!("KPHB_PEEK returned nothing at 0x{:08x}", addr + out.len() as u32)));
            }
            out.extend(d);
        }
        out.truncate(len);
        Ok(out)
    }

    /// KPHB_CMD + KPHB_CMD_RES without the line guard (callers check first).
    fn cmd_raw(&mut self, lines: &[String]) -> Result<String> {
        let payload = latin1(&(lines.join("\r\n") + "\r\n"))?;
        let (rp, _) = self.call(KPHB_CMD, &[0], Some(&payload), T_CMD)?;
        if rp.first() == Some(&0xFFFF_FFFF) {
            // still running after the agent's 15 s: poll until it is done
            let end = Instant::now() + Duration::from_secs(30);
            while Instant::now() < end {
                std::thread::sleep(Duration::from_millis(100));
                let (rp, _) = self.call(KPHB_CMD_RES, &[0, 0], None, T)?;
                if matches!(rp.get(1), Some(0 | 3)) {
                    break;
                }
            }
        }
        self.cmd_output()
    }

    fn cmd_output(&mut self) -> Result<String> {
        let mut out = Vec::new();
        loop {
            let (rp, chunk) = self.call(KPHB_CMD_RES, &[out.len() as u32, 0x8000], None, T)?;
            out.extend_from_slice(&chunk);
            if chunk.is_empty() || out.len() >= rp.first().copied().unwrap_or(0) as usize {
                break;
            }
        }
        Ok(out.iter().map(|&b| b as char).collect())
    }

    /// KPHB_FS_PATH: 0 = set, 1 = delete, 2 = mkdir, 3 = stat. Delete and mkdir pass the write guard.
    fn fs_path(&mut self, path: &str, action: u32) -> Result<Vec<u32>> {
        let cp = if matches!(action, 1 | 2) { check_write_path(path)? } else { norm_cam_path(path) };
        Ok(self.call(KPHB_FS_PATH, &[action], Some(&latin1(&cp)?), T)?.0)
    }

    /// Bytes of the SD card (total, free), refreshed every 10 s; `None` when the camera does not say.
    fn sd(&mut self) -> Result<(Option<u64>, Option<u64>)> {
        if self.sd.2.is_none_or(|t| t.elapsed() > Duration::from_secs(10)) {
            self.sd = (None, None, Some(Instant::now()));
            let ids = match self.call(GET_STORAGE_IDS, &[], None, T) {
                Ok((_, d)) => words(&d),
                Err(Error::Ptp(_)) => vec![],
                Err(e) => return Err(e),
            };
            if let Some(&id) = ids.get(1) {
                match self.call(GET_STORAGE_INFO, &[id], None, T) {
                    Ok((_, s)) if s.len() >= 22 => {
                        let q = |o: usize| u64::from_le_bytes(s[o..o + 8].try_into().unwrap());
                        self.sd = (Some(q(6)), Some(q(14)), self.sd.2);
                    }
                    Ok(_) | Err(Error::Ptp(_)) => {}
                    Err(e) => return Err(e),
                }
            }
        }
        Ok((self.sd.0, self.sd.1))
    }

    /// The KFRM frame built from KPHB_INFO + KPHB_PEEK for agents before KPHB_FRAME (raw, no RLE).
    fn frame_v1(&mut self, flags: u32, cache: &mut OsdCache) -> Result<Frame> {
        let i = self.info()?;
        let mut hdr = [0u32; 12];
        hdr[0] = frame::MAGIC;
        hdr[2] = i.ticks_ms;
        hdr[3] = i.gui_mode;
        let (ysa, trg, idt, isize, yhga, csa) = i.main;
        let (w, h) = ((isize & 0xFFFF) as usize, (isize >> 16) as usize);
        let mut lv = Vec::new();
        if trg & 3 == 3 && idt == 4 && ysa != 0 && w > 0 && h > 0 && w <= 1024 && h <= 768 && yhga as usize >= w {
            hdr[4] = isize;
            if flags & 1 != 0 {
                lv = frame::strip(&self.peek(ysa, yhga as usize * h)?, yhga as usize, w, h);
                if csa != 0 {
                    lv.extend(frame::strip(&self.peek(csa, yhga as usize * (h / 2))?, yhga as usize, w, h / 2));
                } else {
                    lv.resize(w * h + w * (h / 2), 128);
                }
                hdr[1] |= 1;
            }
        }
        let (o0_sa, o0_aren, o0_isize, o0_pitch) = i.osd0;
        let (o1_sa, o1_w, o1_h, o1_pitch) = i.osd1;
        let layers = [(o0_sa, o0_isize, o0_pitch, o0_aren & 1 != 0), (o1_sa, (o1_h << 16) | o1_w, o1_pitch, true)];
        let mut osd = [None, None];
        for (n, (sa, isize, pitch, active)) in layers.into_iter().enumerate() {
            let (w, h) = (isize & 0xFFFF, isize >> 16);
            if !active || sa == 0 || w == 0 || h == 0 || w > 1024 || h > 768 || pitch < w * 4 {
                continue;
            }
            hdr[1] |= 1 << (5 + n);
            hdr[6 + 3 * n] = isize;
            if flags & (2 << n) != 0 {
                let raw = self.peek(sa, (pitch * h) as usize)?;
                osd[n] = Some(frame::strip(&raw, pitch as usize, w as usize * 4, h as usize));
            }
        }
        Ok(Frame::build(hdr, lv, osd, false, cache))
    }
}

impl Cam for Camera {
    fn cmd(&mut self, lines: &[String]) -> Result<String> {
        for l in lines {
            check_cmd_line(l)?;
        }
        self.cmd_raw(lines)
    }

    fn cmd_async(&mut self, lines: &[String]) -> Result<()> {
        for l in lines {
            check_cmd_line(l)?;
        }
        let payload = latin1(&(lines.join("\r\n") + "\r\n"))?;
        match self.call(KPHB_CMD, &[1], Some(&payload), T) {
            Err(Error::Ptp(m)) if m.ends_with("0x2019") => Err(Error::Conflict("the agent still runs a command".into())),
            r => r.map(|_| ()),
        }
    }

    fn cmd_poll(&mut self) -> Result<Option<String>> {
        // P2 is the agent's g_rpc_state after the check: 1 pending, 2 running, 0 (or 3) done
        let (rp, _) = self.call(KPHB_CMD_RES, &[0, 0], None, T)?;
        if matches!(rp.get(1), Some(1 | 2)) {
            return Ok(None);
        }
        self.cmd_output().map(Some)
    }

    fn ls(&mut self, path: &str) -> Result<Vec<Entry>> {
        self.fs_path(path, 0)?;
        let (_, d) = self.call(KPHB_FS_LS, &[], None, T_LONG)?;
        Ok(parse_ls(&d))
    }

    fn read_range(&mut self, path: &str, off: u64, len: usize) -> Result<(Vec<u8>, u64)> {
        self.fs_path(path, 0)?;
        let off = u32::try_from(off).map_err(|_| Error::Refused("offset past 4 GB".into()))?;
        // the agent answers 0x2002 to a read only when it cannot open the file (agent.c fsread_check)
        let (rp, chunk) = self.call(KPHB_FS_READ, &[off, len.min(1 << 20) as u32], None, T_LONG).map_err(|e| match e {
            Error::Ptp(m) if m.ends_with("response 0x2002") => Error::Ptp(format!("{path}: cannot open it on the card (no such file?)")),
            e => e,
        })?;
        Ok((chunk, rp.first().copied().unwrap_or(0) as u64))
    }

    fn write_file(&mut self, path: &str, data: &[u8]) -> Result<()> {
        let cp = check_write_path(path)?;
        self.fs_path(&cp, 0)?;
        if data.is_empty() {
            self.call(KPHB_FS_WRITE, &[0, 0], Some(&[]), T_LONG)?;
        }
        // 60 KB: the agent's receive buffer is 64 KB
        for (i, c) in data.chunks(60_000).enumerate() {
            self.call(KPHB_FS_WRITE, &[(i > 0) as u32, (i * 60_000) as u32], Some(c), T_LONG)?;
        }
        Ok(())
    }

    fn mkdir(&mut self, path: &str) -> Result<()> {
        self.fs_path(path, 2).map(|_| ())
    }

    fn stat(&mut self, path: &str) -> Result<Option<u64>> {
        let rp = self.fs_path(path, 3)?;
        Ok((rp.first().is_some_and(|&e| e != 0)).then(|| rp.get(1).copied().unwrap_or(0) as u64))
    }

    fn setting_get(&mut self, id: u32) -> Result<u8> {
        check_setting(id, None)?;
        parse_setting_get(&self.cmd_raw(&[format!("setting get {id:#x}")])?)
    }

    fn setting_set(&mut self, id: u32, val: u32) -> Result<u8> {
        check_setting(id, Some(val))?;
        let old = self.setting_get(id)?;
        if old as u32 == val {
            return Ok(old);
        }
        // the old value goes to the journal before the camera changes (settings persist; `./kp usb setting undo`)
        journal(&self.journal, id, old, val)
            .map_err(|e| Error::Refused(format!("cannot write {}: {e}", self.journal.display())))?;
        let out = self.cmd_raw(&[format!("setting set {id:#x} {val}")])?;
        if out.contains("err") || self.setting_get(id)? as u32 != val {
            return Err(Error::Ptp(format!("setting set {id:#x} {val} failed: {}", out.trim())));
        }
        Ok(old)
    }

    fn status(&mut self) -> Result<Telemetry> {
        let i = self.info()?;
        self.proto = i.proto_ver;
        let (sd_total, sd_free) = self.sd()?;
        Ok(Telemetry { gui_mode: i.gui_mode, uptime_ms: i.ticks_ms, log_seq: i.log_seq, board: i.board_ver, sd_total, sd_free })
    }

    /// KPHB_PEEK of the firmware's information services, plus `setting get 0x69` when ISO AUTO depends on it.
    fn exposure(&mut self) -> Result<crate::exposure::Exposure> {
        let raw = crate::exposure::read(|a, n| self.peek(a, n))?;
        let iso = if raw.needs_iso_setting() { Some(self.setting_get(crate::exposure::ISO_AUTO_SETTING)?) } else { None };
        Ok(raw.decode(iso))
    }

    fn meter(&mut self) -> Result<Option<crate::exposure::Meter>> {
        Ok(crate::exposure::read(|a, n| self.peek(a, n))?.meter())
    }

    fn shot_readiness(&mut self) -> Result<Option<crate::exposure::ShotReadiness>> {
        crate::exposure::read_readiness(|a, n| self.peek(a, n))
    }

    fn temp_ad(&mut self) -> Result<Vec<u8>> {
        self.peek(crate::temp::AD_ADDR, crate::temp::AD_LEN)
    }

    fn gui_mode(&mut self) -> Result<u32> {
        parse_ping_mode(&self.cmd_raw(&["ping".into()])?)
    }

    fn log(&mut self, since: u32) -> Result<(u32, String)> {
        let (rp, d) = self.call(KPHB_LOG, &[since, 32768], None, T)?;
        Ok((rp.first().copied().unwrap_or(since), d.iter().map(|&b| b as char).collect()))
    }

    fn frame(&mut self, flags: u32, cache: &mut OsdCache) -> Result<Frame> {
        match self.proto {
            0 => Err(Error::Ptp("no KPHB agent on the camera (KPHB_INFO failed)".into())),
            1 => self.frame_v1(flags, cache),
            _ => {
                let h = |i: usize| cache[i].as_ref().map_or(0, |o| o.hash);
                // Request bit 0x80 asks newer agents to piggyback the 28-byte exposure/level/HUD trailer (zero extra USB RTT).
                if frame_timing() {
                    *FIRST_CHUNK.lock().unwrap() = None;
                }
                let t0 = Instant::now();
                let (_, d) = self.call(KPHB_FRAME, &[flags | 0x80, h(0), h(1)], None, T)?;
                let t1 = Instant::now();
                let f = Frame::from_kfrm(&d, cache).map_err(Error::Ptp);
                // diag (KP_FRAME_TIMING=1): split slow frames into USB transaction vs parse/JPEG decode
                if frame_timing() && t0.elapsed() > Duration::from_millis(20) {
                    let first = FIRST_CHUNK.lock().unwrap().map_or(0, |f| f.saturating_duration_since(t0).as_millis());
                    eprintln!("[T] usb {} first {} decode {} bytes {}", (t1 - t0).as_millis(), first, t1.elapsed().as_millis(), d.len());
                }
                f
            }
        }
    }
}

fn latin1(s: &str) -> Result<Vec<u8>> {
    s.chars()
        .map(|c| u8::try_from(c).map_err(|_| Error::Refused(format!("character {c:?} cannot be sent to the camera"))))
        .collect()
}

/// KPHB_FS_LS lines: `D|F <tab> size <tab> name`.
pub fn parse_ls(d: &[u8]) -> Vec<Entry> {
    let text: String = d.iter().map(|&b| b as char).collect();
    text.lines()
        .filter_map(|l| {
            let mut p = l.splitn(3, '\t');
            let (kind, size, name) = (p.next()?, p.next()?.parse().ok()?, p.next()?);
            Some(Entry { name: name.into(), dir: kind == "D", size })
        })
        .collect()
}

/// 'KPHB/SOUND.LOG' or 'c:\KPHB\SOUND.LOG' -> 'C:\KPHB\SOUND.LOG' (kp_usb.py norm_cam_path).
pub fn norm_cam_path(p: &str) -> String {
    let p = p.trim().replace('/', "\\");
    if p.as_bytes().get(1) == Some(&b':') {
        let drive = p[..1].to_ascii_uppercase();
        return if p.len() == 2 { drive + ":\\" } else { drive + &p[1..] };
    }
    format!("C:\\{}", p.trim_start_matches('\\'))
}

/// Writes and deletes: only on the SD card (C:\), never a path component starting FWDC.
pub fn check_write_path(p: &str) -> Result<String> {
    let cp = norm_cam_path(p);
    let up = cp.to_uppercase();
    if !up.starts_with("C:\\") {
        return Err(Error::Refused(format!("refusing to modify non-SD path {cp}")));
    }
    if up.split('\\').any(|c| c.starts_with("FWDC")) {
        return Err(Error::Refused(format!("refusing to touch firmware file {cp}")));
    }
    Ok(cp)
}

pub const BLOCKED_SHELL_PREFIXES: [&str; 25] = [
    "MED_NF", "MED_MW", "MED_MRW", "MED_MINIT", "MED_DEL", "MED_FW", "MED_FP",
    "MED_RM", "MED_COPY", "MED_UTEST", "MED_DMTEST",
    "SYS_WRITE", "SYS_VENDOR", "SYS_CC", "SYS_CRASH",
    "SYS_RCF", "SYS_SCRIPT", "SYS_REG", "SYS_DMACOPY", "SYS_DMAFILL", "SYS_GPIO", "SYS_CHIPSEL",
    "SYS_COPYINFO", "MED_MKDIR", "MED_FOPEN",
];
pub const BLOCKED_SHELL_SUBSTRS: [&str; 5] = ["FORMAT", "FWUP", "NAND", "EEPROM", "FLASH"];

pub fn check_shell_cmd(cmdline: &str) -> Result<()> {
    let tok = cmdline.split_whitespace().next().ok_or_else(|| Error::Refused("empty shell command".into()))?;
    let tok = tok.to_uppercase();
    // The firmware's shell unquotes a word: "MED_mwrite" with the quotes would pass as a name below
    if tok.starts_with(['"', '\'']) || BLOCKED_SHELL_PREFIXES.iter().any(|p| tok.starts_with(p)) || BLOCKED_SHELL_SUBSTRS.iter().any(|k| tok.contains(k)) {
        return Err(Error::Refused(format!("refusing potentially persistent/destructive shell command: {tok}")));
    }
    Ok(())
}

/// One agent command line (KPHB_CMD): no control characters (they would split it into more lines),
/// the shell denylist, and no raw `setting set` (it would skip the bounds and the journal).
pub fn check_cmd_line(line: &str) -> Result<()> {
    if line.chars().any(|c| c.is_control() && c != '\t') {
        return Err(Error::Refused("control characters in a command line".into()));
    }
    let line = line.trim_start_matches([' ', '\t']);
    let mut w = line.split([' ', '\t']).filter(|s| !s.is_empty());
    match w.next() {
        Some(c) if c.eq_ignore_ascii_case("shell") => check_shell_cmd(&line[5..]),
        Some(c) if c.eq_ignore_ascii_case("setting") && w.next().is_some_and(|s| s.eq_ignore_ascii_case("set")) => {
            Err(Error::Refused("use POST /api/setting: it checks the bounds and journals the old value".into()))
        }
        _ => Ok(()),
    }
}

/// The firmware has 0x2F8 one-byte settings and does not range-check the ID (docs/usb-live.md, "Settings").
pub const SETTING_COUNT: u32 = 0x2F8;

pub fn check_setting(id: u32, val: Option<u32>) -> Result<()> {
    if id >= SETTING_COUNT {
        return Err(Error::Refused(format!("setting ID {id:#x} out of range (0..{:#x})", SETTING_COUNT - 1)));
    }
    if val.is_some_and(|v| v > 0xFF) {
        return Err(Error::Refused(format!("setting value {} out of range (one byte, 0..255)", val.unwrap())));
    }
    Ok(())
}

/// `ping` answers `ping ok <ticks> mode=<id> usb=1 ptp=1`.
pub fn parse_ping_mode(out: &str) -> Result<u32> {
    out.split("mode=").nth(1).and_then(|s| s.split(|c: char| !c.is_ascii_digit()).next()?.parse().ok())
        .ok_or_else(|| Error::Ptp(format!("ping failed: {}", out.trim())))
}

/// `setting get` answers `setting ok 0x00000001 (1)`.
pub fn parse_setting_get(out: &str) -> Result<u8> {
    out.split("ok 0x")
        .nth(1)
        .and_then(|s| s.get(..8))
        .and_then(|h| u32::from_str_radix(h, 16).ok())
        .filter(|&v| v != 0xFFFF_FFFF)
        .map(|v| v as u8)
        .ok_or_else(|| Error::Ptp(format!("setting get failed: {}", out.trim())))
}

/// Same line as kp_usb.py: `local time <tab> 0xID <tab> old <tab> new`.
pub fn journal_line(time: &str, id: u32, old: u8, val: u32) -> String {
    format!("{time}\t{id:#x}\t{old}\t{val}\n")
}

fn journal(path: &std::path::Path, id: u32, old: u8, val: u32) -> std::io::Result<()> {
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir)?;
    }
    let mut f = std::fs::OpenOptions::new().create(true).append(true).open(path)?;
    f.write_all(journal_line(&local_time(), id, old, val).as_bytes())
}

pub fn local_time() -> String {
    // SAFETY: libc time/localtime_r/strftime on stack buffers of the sizes passed.
    unsafe {
        let t = libc::time(std::ptr::null_mut());
        let mut tm: libc::tm = std::mem::zeroed();
        libc::localtime_r(&t, &mut tm);
        let mut buf = [0u8; 32];
        let n = libc::strftime(buf.as_mut_ptr().cast(), buf.len(), c"%Y-%m-%d %H:%M:%S".as_ptr(), &tm);
        String::from_utf8_lossy(&buf[..n]).into()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn container_framing() {
        let c = container(CMD, 0x1002, 0, &1u32.to_le_bytes());
        assert_eq!(c, [0x10, 0, 0, 0, 1, 0, 0x02, 0x10, 0, 0, 0, 0, 1, 0, 0, 0]);
        let (kind, code, tid, body) = parse_container(&c).unwrap();
        assert_eq!((kind, code, tid, words(body)), (CMD, 0x1002, 0, vec![1]));
        assert!(parse_container(&c[..15]).is_err());
        assert!(parse_container(&[0; 8]).is_err());
    }

    #[test]
    fn only_whitelisted_ops() {
        // FormatStore, PentaxShutdown?, InvokeCameraTask?, PtpGeneralCommand?, SetDevicePropValue (as kp_usb selftest)
        for bad in [0x100F, 0x9002, 0x900A, 0x900F, 0x97FF, 0x1016, 0x9F02] {
            assert!(!ALLOWED.contains(&bad), "{bad:#x}");
        }
    }

    #[test]
    fn write_path_guard() {
        assert_eq!(norm_cam_path("KPHB/AGENT.KPHB"), "C:\\KPHB\\AGENT.KPHB");
        assert_eq!(norm_cam_path("a:/cmd_dc.txt"), "A:\\cmd_dc.txt");
        assert_eq!(norm_cam_path("c:"), "C:\\");
        assert_eq!(check_write_path("DCIM/100_PENT/IMGP0001.JPG").unwrap(), "C:\\DCIM\\100_PENT\\IMGP0001.JPG");
        for bad in ["FWDC232B.BIN", "C:\\KPHB\\FWDC232B.BIN", "C:\\FWDC232B.BIN\\", "C:/fwdc232b.bin/", "A:\\TEST.BIN", "E:\\x"] {
            assert!(check_write_path(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn shell_and_cmd_guard() {
        for bad in ["MED_nfformat", "med_nfdriveformat", "SYS_WriteHwDefectMem", "SYS_vendor 0", "foo_fwup", "  ", "\"MED_mwrite\" 0", "SYS_rcftb x", "SYS_reg get 0"] {
            assert!(check_shell_cmd(bad).is_err(), "{bad}");
        }
        check_shell_cmd("USB_status").unwrap();
        for bad in ["shell MED_NFformat", "  SHELL\tsys_crash", "setting set 0x2c3 1", "press menu\r\nshell MED_RM x", "id \u{0}"] {
            assert!(check_cmd_line(bad).is_err(), "{bad:?}");
        }
        for good in ["press menu 120", "shell camctl_drivefocus 200", "setting get 0x2c3", "dial fd -1", "shellx"] {
            check_cmd_line(good).unwrap();
        }
    }

    #[test]
    fn setting_bounds_and_journal() {
        for (id, val) in [(SETTING_COUNT, None), (0x2C3, Some(256)), (u32::MAX, Some(0))] {
            assert!(check_setting(id, val).is_err());
        }
        check_setting(0x2F7, Some(255)).unwrap();
        assert_eq!(parse_setting_get("setting ok 0x00000001 (1)\r\n").unwrap(), 1);
        assert!(parse_setting_get("setting ok 0xffffffff (4294967295)").is_err());
        assert!(parse_setting_get("setting err").is_err());
        assert_eq!(parse_ping_mode("ping ok 81548 mode=259 usb=1 ptp=1\r\n").unwrap(), 259);
        assert!(parse_ping_mode("ping err").is_err());
        assert_eq!(journal_line("2026-11-26 15:37:47", 0x2c3, 0, 1), "2026-11-26 15:37:47\t0x2c3\t0\t1\n");
        assert_eq!(local_time().len(), 19);
    }

    /// Random camera answers never panic the parsers.
    #[test]
    fn fuzz_parsers() {
        let mut x = 0x1234_5678u32;
        let mut rnd = move || {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            x
        };
        let alphabet = b"DF\t\n0123456789 .\xff\0";
        for i in 0..20000 {
            let n = (rnd() % 300) as usize;
            let b: Vec<u8> = (0..n).map(|_| if i % 2 == 0 { alphabet[rnd() as usize % alphabet.len()] } else { rnd() as u8 }).collect();
            let _ = parse_ls(&b);
            let _ = parse_info(&b);
            let _ = parse_container(&b);
            let _ = parse_setting_get(&String::from_utf8_lossy(&b));
            let _ = parse_ping_mode(&String::from_utf8_lossy(&b));
            let _ = norm_cam_path(&String::from_utf8_lossy(&b));
            let _ = check_cmd_line(&String::from_utf8_lossy(&b));
        }
    }

    #[test]
    fn info_and_ls() {
        let mut w = [0u32; 24];
        w[0] = 0x4248504B;
        (w[1], w[3], w[4], w[22]) = (2, 1234, 74, 15);
        let b: Vec<u8> = w.iter().flat_map(|x| x.to_le_bytes()).collect();
        let i = parse_info(&b).unwrap();
        assert_eq!((i.proto_ver, i.ticks_ms, i.gui_mode, i.board_ver), (2, 1234, 74, 15));
        assert!(parse_info(&b[..90]).is_err());
        let e = parse_ls(b"D\t0\tDCIM\nF\t123\tAGENT.KPHB\nbad\n");
        assert_eq!(e.len(), 2);
        assert!(e[0].dir && e[0].name == "DCIM" && !e[1].dir && e[1].size == 123);
    }
}
