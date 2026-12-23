//! The one thread that talks to the camera: commands first, then frame polling, a status tick
//! once a second, and reconnect (hot-plug) whenever the link drops.
use std::collections::{BTreeMap, BTreeSet};
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, AtomicU64, AtomicUsize, Ordering::Relaxed};
use std::sync::{Arc, Mutex, mpsc};
use std::time::{Duration, Instant};

use serde::Serialize;
use tokio::sync::{broadcast, oneshot, watch};

use crate::exposure::Exposure;
use crate::frame::{Frame, OsdCache};
use crate::ptp::{Error, Result};

#[derive(Serialize, Debug)]
pub struct Entry {
    pub name: String,
    pub dir: bool,
    pub size: u64,
}

pub struct Telemetry {
    pub gui_mode: u32,
    pub uptime_ms: u32,
    pub log_seq: u32,
    pub board: u32,
    pub sd_total: Option<u64>,
    pub sd_free: Option<u64>,
}

/// `State` of docs/kp-studio-api.md; `error` says why there is no camera (or no agent).
#[derive(Serialize, Clone, Default, PartialEq, Debug)]
pub struct State {
    pub connected: bool,
    pub demo: bool,
    pub usb: Option<String>,
    pub fps: Option<f64>,
    pub frame_ms: Option<u32>,
    /// Actual USB wire throughput (MB/s, compressed JPEG + RLE OSD before server-side decode).
    pub usb_mbps: Option<f64>,
    /// Last LV payload wire size from camera in KB (e.g. ~30 KB for HW JPEG vs 506 KB raw NV12).
    pub lv_usb_kb: Option<u32>,
    /// LV as the last frame carried it: "720x480", "360x240 half", or "720x480 jpeg"; null without LV.
    pub lv: Option<String>,
    pub gui_mode: Option<u32>,
    pub gui_mode_name: Option<String>,
    pub uptime_ms: Option<u32>,
    pub sd_total: Option<u64>,
    pub sd_free: Option<u64>,
    /// Percent or "DC" (crate::exposure::battery).
    pub battery: Option<serde_json::Value>,
    pub board: Option<u32>,
    pub log_seq: Option<u32>,
    /// Thermistors (crate::temp), read every ~2 s; null until read or when the read failed.
    pub temps: Option<Vec<crate::temp::Temp>>,
    /// Worst `temps[].level`: "ok", "warn" or "stop"; null when no monitored value is known.
    pub temp_level: Option<&'static str>,
    pub error: Option<String>,
}

/// What the worker can do with a camera: the real one (ptp::Camera) or --demo.
pub trait Cam: Send {
    fn cmd(&mut self, lines: &[String]) -> Result<String>;
    /// KPHB_CMD with the async flag: the PTP op returns at once, the agent task runs the lines.
    fn cmd_async(&mut self, lines: &[String]) -> Result<()>;
    /// The output of the last async command once it is done.
    fn cmd_poll(&mut self) -> Result<Option<String>>;
    fn ls(&mut self, path: &str) -> Result<Vec<Entry>>;
    /// Up to `len` (<= 1 MB) bytes at `off`, and the file's total size.
    fn read_range(&mut self, path: &str, off: u64, len: usize) -> Result<(Vec<u8>, u64)>;
    /// C:\ only, never FWDC* (the guard runs inside).
    fn write_file(&mut self, path: &str, data: &[u8]) -> Result<()>;
    fn mkdir(&mut self, path: &str) -> Result<()>;
    /// Size if the file exists.
    fn stat(&mut self, path: &str) -> Result<Option<u64>>;
    fn setting_get(&mut self, id: u32) -> Result<u8>;
    /// Bounds checked, old value journaled; returns the old value.
    fn setting_set(&mut self, id: u32, val: u32) -> Result<u8>;
    fn status(&mut self) -> Result<Telemetry>;
    /// The agent's `ping` (GUI mode only: no LCD registers, no storage ops), for use while the
    /// camera captures.
    fn gui_mode(&mut self) -> Result<u32>;
    fn log(&mut self, since: u32) -> Result<(u32, String)>;
    fn frame(&mut self, flags: u32, cache: &mut OsdCache) -> Result<Frame>;
    /// Exposure and battery as the camera shows them (all null where the source is not known).
    fn exposure(&mut self) -> Result<Exposure> {
        Ok(Exposure::default())
    }
    /// The exposure and the viewfinder meter in M; None in other modes or where unavailable.
    fn meter(&mut self) -> Result<Option<crate::exposure::Meter>> {
        Ok(None)
    }
    /// Firmware shutter-readiness flags (StateInformationService + ReleaseService), None where unavailable.
    fn shot_readiness(&mut self) -> Result<Option<crate::exposure::ShotReadiness>> {
        Ok(None)
    }
    /// The 14 bytes of thermistor AD codes at crate::temp::AD_ADDR.
    fn temp_ad(&mut self) -> Result<Vec<u8>>;
}

/// A command for the worker; returns true when the link broke while running it.
pub type Job = Box<dyn FnOnce(Result<&mut dyn Cam>) -> bool + Send>;

pub struct Hub {
    pub demo: bool,
    /// `State.usb`: "25fb:017f", "emu" or "demo".
    pub usb: &'static str,
    jobs: mpsc::Sender<Job>,
    pub frames: watch::Sender<Option<Arc<Frame>>>,
    pub state: watch::Sender<State>,
    pub logs: broadcast::Sender<(u32, String)>,
    /// JSON events for /ws/events besides state and log (`file`, `job`).
    pub events: broadcast::Sender<serde_json::Value>,
    /// KPHB_FRAME P1, set by /ws/feed clients.
    pub flags: AtomicU32,
    pub paused: AtomicBool,
    /// Per /ws/feed client (id -> flags, paused); `flags`/`paused` above are their combination.
    feeds: Mutex<BTreeMap<u64, (u32, bool)>>,
    next_feed: AtomicU64,
    /// A shot is on: no frame polling and no status tick (no LCD reads, no storage ops) until it ends.
    pub shooting: AtomicBool,
    /// The camera's PowerHold is off (meter asleep), from the last `PH ON->OFF.` / `PH OFF->ON.` of its log.
    pub asleep: AtomicBool,
    /// ms since `t0` when the worker entered the camera call it is in, 0 when idle.
    busy_since: AtomicU64,
    t0: Instant,
    /// Keys the server holds down (`hold`), released on the last client's disconnect, job end, shutdown.
    pub held: Mutex<BTreeSet<String>>,
    /// /ws/feed and /ws/events connections.
    pub clients: AtomicUsize,
    /// Focus position relative to the server start, summed from `camctl_drivefocus` steps.
    pub focus_pos: AtomicI32,
    /// /api/exposure, refreshed with the status tick.
    pub exposure: Mutex<Exposure>,
}

/// A queued call older than this is answered 503 without touching the camera.
pub const CALL_TIMEOUT: Duration = Duration::from_secs(25);
/// The camera is "not answering" when one call has run this long.
const STUCK: Duration = Duration::from_secs(6);

/// Union of the flags of the unpaused clients; `None` when all are paused (or none are connected).
pub fn combine_feeds(clients: impl IntoIterator<Item = (u32, bool)>) -> Option<u32> {
    clients.into_iter().filter(|c| !c.1).map(|c| c.0).reduce(|a, b| a | b)
}

/// One feed client's slot in `Hub::feeds`; dropping it leaves (also when an HTTP request is cancelled mid-await).
pub struct FeedClient<'a> {
    hub: &'a Hub,
    pub id: u64,
}

impl Drop for FeedClient<'_> {
    fn drop(&mut self) {
        self.hub.feed_set(self.id, None);
    }
}

impl Hub {
    pub fn feed_join(&self) -> FeedClient<'_> {
        let id = self.next_feed.fetch_add(1, Relaxed);
        self.feed_set(id, Some((self.flags.load(Relaxed), false)));
        FeedClient { hub: self, id }
    }

    /// Set (or with `None` drop) one feed client's wants and republish the combination.
    pub fn feed_set(&self, id: u64, v: Option<(u32, bool)>) {
        let mut m = self.feeds.lock().unwrap();
        match v {
            Some(v) => m.insert(id, v),
            None => m.remove(&id),
        };
        match combine_feeds(m.values().copied()) {
            Some(f) => {
                self.flags.store(f, Relaxed);
                self.paused.store(false, Relaxed);
            }
            None => self.paused.store(true, Relaxed),
        }
    }

    pub fn new(demo: bool, usb: &'static str) -> (Arc<Hub>, mpsc::Receiver<Job>) {
        let (jobs, rx) = mpsc::channel();
        let hub = Hub {
            demo,
            usb,
            jobs,
            frames: watch::channel(None).0,
            state: watch::channel(State { demo, ..Default::default() }).0,
            logs: broadcast::channel(256).0,
            events: broadcast::channel(256).0,
            flags: AtomicU32::new(15),
            paused: AtomicBool::new(false),
            feeds: Mutex::new(BTreeMap::new()),
            next_feed: AtomicU64::new(0),
            shooting: AtomicBool::new(false),
            asleep: AtomicBool::new(false),
            busy_since: AtomicU64::new(0),
            t0: Instant::now(),
            held: Mutex::new(BTreeSet::new()),
            clients: AtomicUsize::new(0),
            focus_pos: AtomicI32::new(0),
            exposure: Mutex::new(Exposure::default()),
        };
        (Arc::new(hub), rx)
    }

    /// Run `f` on the camera in the worker, ahead of the next frame poll. Answers 503 at once when
    /// the camera is stuck in a call, and after CALL_TIMEOUT when the call does not come back; a
    /// call that waited past its deadline in the queue is dropped, never run late.
    pub async fn run<T: Send + 'static>(&self, f: impl FnOnce(&mut dyn Cam) -> Result<T> + Send + 'static) -> Result<T> {
        if let Some(d) = self.stuck() {
            return Err(Error::NoCamera(format!("camera not answering ({} s in one call)", d.as_secs())));
        }
        let (tx, rx) = oneshot::channel();
        let deadline = Instant::now() + CALL_TIMEOUT;
        // 0 queued, 1 running, 2 given up: a call given up while queued behind a stuck one never runs
        let phase = Arc::new(std::sync::atomic::AtomicU8::new(0));
        let p = phase.clone();
        let job: Job = Box::new(move |cam| {
            if p.compare_exchange(0, 1, Relaxed, Relaxed).is_err() {
                return false;
            }
            if Instant::now() > deadline {
                let _ = tx.send(Err(Error::NoCamera("camera call timed out in the queue".into())));
                return false;
            }
            let r = cam.and_then(f);
            let gone = matches!(r, Err(Error::Usb(_)));
            let _ = tx.send(r);
            gone
        });
        let stopped = || Error::NoCamera("camera worker stopped".into());
        self.jobs.send(job).map_err(|_| stopped())?;
        let wait = async {
            let mut rx = rx;
            let mut tick = tokio::time::interval(Duration::from_millis(500));
            loop {
                tokio::select! {
                    r = &mut rx => return r.map_err(|_| stopped())?,
                    _ = tick.tick() => {
                        // still queued behind a call stuck past STUCK: answer now (as a new call would) instead of
                        // after CALL_TIMEOUT; a call of our own that runs long is waited for
                        if let Some(d) = self.stuck() {
                            if phase.compare_exchange(0, 2, Relaxed, Relaxed).is_ok() {
                                return Err(Error::NoCamera(format!("camera not answering ({} s in one call)", d.as_secs())));
                            }
                        }
                    }
                }
            }
        };
        match tokio::time::timeout(CALL_TIMEOUT, wait).await {
            Ok(r) => r,
            Err(_) => Err(Error::NoCamera(format!("camera did not answer in {} s", CALL_TIMEOUT.as_secs()))),
        }
    }

    fn enter(&self) {
        self.busy_since.store(self.t0.elapsed().as_millis() as u64 + 1, Relaxed);
    }

    fn leave(&self) {
        self.busy_since.store(0, Relaxed);
    }

    /// How long the camera has been in one call, once that is past STUCK (calls are refused then).
    pub fn stuck(&self) -> Option<Duration> {
        self.busy_for().filter(|d| *d > STUCK)
    }

    fn busy_for(&self) -> Option<Duration> {
        match self.busy_since.load(Relaxed) {
            0 => None,
            t => Some(self.t0.elapsed().saturating_sub(Duration::from_millis(t - 1))),
        }
    }

    /// Hold (`down`) or release a key and keep `held` in step.
    pub async fn key(&self, key: &str, down: bool) -> Result<String> {
        let line = format!("{} {key}", if down { "hold" } else { "release" });
        // a press is recorded before it is sent: the worker runs it even when this request is dropped (tab reload),
        // and a key missing from `held` would never be released by the last client's goodbye
        if let Some(d) = self.stuck() {
            // refused before anything is sent: a press recorded now would show AF held once the camera answers again
            return Err(Error::NoCamera(format!("camera not answering ({} s in one call)", d.as_secs())));
        }
        let fresh = down && self.held.lock().unwrap().insert(key.into());
        if fresh {
            self.state.send_modify(|_| ());
        }
        let out = match self.run(move |c| c.cmd(&[line])).await {
            Ok(out) => out,
            Err(e) => {
                // "not answering" = refused or given up before it was sent: the key is not pressed
                // (only a key this press added: an earlier press may still hold it)
                if fresh && matches!(&e, Error::NoCamera(m) if m.starts_with("camera not answering")) {
                    self.held.lock().unwrap().remove(key);
                    self.state.send_modify(|_| ());
                }
                return Err(e);
            }
        };
        if !down {
            self.held.lock().unwrap().remove(key);
        }
        self.state.send_modify(|_| ()); // State.held changed: tell /ws/events now, not at the next tick
        Ok(out)
    }

    /// Release every key the server holds (and `extra`, e.g. the shutter keys of a job).
    pub async fn release_all(&self, extra: &[&str]) -> Result<()> {
        let mut keys: BTreeSet<String> = std::mem::take(&mut *self.held.lock().unwrap());
        self.state.send_modify(|_| ());
        keys.extend(extra.iter().map(|k| k.to_string()));
        if keys.is_empty() {
            return Ok(());
        }
        // swr before sws, as a finger lifts
        let lines: Vec<String> = keys.iter().filter(|k| *k == "swr").chain(keys.iter().filter(|k| *k != "swr")).map(|k| format!("release {k}")).collect();
        let r = self.run(move |c| c.cmd(&lines)).await.map(|_| ());
        if r.is_err() {
            // not released (camera busy or gone): keep them, so the next goodbye or release tries again
            self.held.lock().unwrap().extend(keys);
            self.state.send_modify(|_| ());
        }
        r
    }
}

/// `State.lv` from a KFRM header: the LV size it carries and whether the agent halved or JPEG-compressed it.
pub fn lv_name(hdr: &[u32; 12]) -> Option<String> {
    (hdr[5] != 0).then(|| {
        let tag = if hdr[1] & 0x100 != 0 {
            " jpeg"
        } else if hdr[1] & 0x80 != 0 {
            " half"
        } else {
            ""
        };
        format!("{}x{}{tag}", hdr[4] & 0xFFFF, hdr[4] >> 16)
    })
}

/// The PowerHold state the last `PH` line of a log chunk leaves: Some(true) asleep, Some(false) awake.
pub fn sleep_state(text: &str) -> Option<bool> {
    match (text.rfind("PH ON->OFF."), text.rfind("PH OFF->ON.")) {
        (Some(a), Some(b)) => Some(a > b),
        (a, b) => a.map(|_| true).or(b.map(|_| false)),
    }
}

/// Append camera log text to ext/studio-session/<date>/camera.log (errors ignored: the log is a debugging aid).
/// QEMU writes emu-camera.log and the demo nothing, so a KP session's log never mixes with them (2026-11-29).
fn keep_log(usb: &str, text: &str) {
    let name = match usb {
        "demo" => return,
        "emu" => "emu-camera.log",
        _ => "camera.log",
    };
    use std::io::Write;
    let dir = crate::files::session_dir(std::path::Path::new(crate::ROOT));
    let _ = std::fs::create_dir_all(&dir);
    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(dir.join(name)) {
        let _ = f.write_all(text.as_bytes());
    }
}

pub fn mode_name(m: u32) -> String {
    match m {
        1 => "StatusScreen",
        2 => "ShootingGuide",
        3 => "LiveView",
        4 => "InstantReview",
        12 => "FramingAdjust",
        74 => "Menu",
        190 => "Playback",
        191 => "PlaybackZoom",
        _ => return crate::mode_names::MODE_NAMES.iter().find(|e| e.0 == m).map_or_else(|| format!("Mode_{m}"), |e| e.1.to_string()),
    }
    .into()
}

/// Worker thread body: connect, serve, and on any link error drop the camera and connect again.
pub fn run(hub: Arc<Hub>, jobs: mpsc::Receiver<Job>, mut connect: impl FnMut() -> Result<Box<dyn Cam>>) {
    let mut err = String::new();
    loop {
        match connect() {
            Ok(mut cam) => {
                eprintln!("kp-studio: camera connected");
                if hub.usb == "emu" {
                    // QEMU only: auto power-off 30 min (setting 0x2c6 = 4) instead of 1 min, taken at the next wake
                    // (docs/usb-live.md); the half press is that wake. Never done to a real camera.
                    let r = cam.setting_set(0x2c6, 4).and_then(|_| cam.cmd(&["press sws".into()]));
                    eprintln!("kp-studio: emulator auto power-off 30 min: {}", r.map_or_else(|e| e.to_string(), |_| "set".into()));
                }
                match session(&hub, &jobs, cam.as_mut()) {
                    Ok(()) => return,
                    Err(e) => err = format!("camera lost: {e}"),
                }
                eprintln!("kp-studio: {err}");
            }
            Err(e) if e.to_string() != err => {
                err = e.to_string();
                eprintln!("kp-studio: {err}");
            }
            Err(_) => {}
        }
        hub.frames.send_replace(None);
        hub.state.send_replace(State { demo: hub.demo, error: Some(err.clone()), ..Default::default() });
        // answer commands with 503 for a second, then look for the camera again
        let until = Instant::now() + Duration::from_secs(1);
        while let Some(left) = until.checked_duration_since(Instant::now()) {
            match jobs.recv_timeout(left) {
                Ok(job) => {
                    job(Err(Error::NoCamera(format!("no camera: {err}"))));
                }
                Err(mpsc::RecvTimeoutError::Timeout) => break,
                Err(mpsc::RecvTimeoutError::Disconnected) => return,
            }
        }
    }
}

/// Leaves the busy state when dropped.
struct Busy<'a>(&'a Hub);

impl Drop for Busy<'_> {
    fn drop(&mut self) {
        self.0.leave();
    }
}

/// The shortest time between two LV frames the feed asks for (125 fps, above any KP LV rate).
const MIN_LV_FRAME: Duration = Duration::from_millis(8);

fn session(hub: &Hub, jobs: &mpsc::Receiver<Job>, cam: &mut dyn Cam) -> Result<()> {
    let lost = || Err(Error::Usb("link lost during a command".into()));
    let mut st = State {
        connected: true,
        demo: hub.demo,
        usb: Some(hub.usb.into()),
        ..Default::default()
    };
    let mut cache: OsdCache = [None, None];
    // Outside live view the LV body is raw NV12 (~506 KB; the agent JPEG-encodes in GUI 3 and 12 only): fetch it once
    // a second and reuse it in between, so a status screen or menu no longer moves ~10 MB/s over USB.
    let mut last_lv: Option<(Instant, [u32; 12], Vec<u8>)> = None;
    let mut in_lv = false;
    let (mut flags_seen, mut log_seq, mut frames, mut wire_bytes, mut frame_err) = (u32::MAX, 0u32, 0u32, 0u64, String::new());
    let (mut tick, mut next_tick, mut next_exp) = (Instant::now(), Instant::now(), Instant::now());
    let mut last_exp = Exposure::default();
    let mut last_exp_push = Instant::now() - Duration::from_secs(1);
    let mut last_frame_exp = Instant::now() - Duration::from_secs(10);
    let mut no_lv = false;
    let mut lv_wait: Option<Duration> = None;
    let mut next_temp = Instant::now();
    loop {
        while let Ok(job) = jobs.try_recv() {
            hub.enter();
            let gone = job(Ok(&mut *cam));
            hub.leave();
            if gone {
                return lost();
            }
        }
        let now = Instant::now();
        let shooting = hub.shooting.load(Relaxed);
        let streaming_exp = now.duration_since(last_frame_exp) < Duration::from_secs(1);
        if now >= next_tick && !shooting {
            // the whole tick is busy (status, log, exposure, temperatures, settings), so a hang in any of them is
            // seen as stuck; the guard also clears it on an early return
            hub.enter();
            let _busy = Busy(hub);
            let r = cam.status();
            match r {
                Ok(t) => {
                    if t.log_seq != log_seq {
                        match cam.log(log_seq) {
                            Ok((seq, text)) => {
                                log_seq = seq;
                                if !text.is_empty() {
                                    if let Some(off) = sleep_state(&text) {
                                        hub.asleep.store(off, Relaxed);
                                    }
                                    keep_log(hub.usb, &text); // on disk as it comes: after a camera hang this is all that is left
                                    let _ = hub.logs.send((seq, text));
                                }
                            }
                            Err(e @ Error::Usb(_)) => return Err(e),
                            Err(_) => {}
                        }
                    }
                    st.gui_mode_name = Some(mode_name(t.gui_mode));
                    (st.gui_mode, st.uptime_ms, st.log_seq, st.board) = (Some(t.gui_mode), Some(t.uptime_ms), Some(t.log_seq), Some(t.board));
                    (st.sd_total, st.sd_free, st.error) = (t.sd_total, t.sd_free, None);
                    // Skip the 14-peek cam.exposure() whenever KPHB_FRAME is already piggybacking it at 60 Hz!
                    if !streaming_exp {
                        let e = match cam.exposure() {
                            Ok(e) => e,
                            Err(e @ Error::Usb(_)) => return Err(e),
                            Err(_) => Exposure::default(),
                        };
                        st.battery = e.battery.clone();
                        if e != last_exp {
                            last_exp = e.clone();
                            let mut ev = serde_json::to_value(&e).unwrap();
                            ev["type"] = "exposure".into();
                            let _ = hub.events.send(ev);
                        }
                        *hub.exposure.lock().unwrap() = e;
                    }
                    next_exp = now + Duration::from_millis(250);
                    // one 14-byte KPHB_PEEK every 2 s, inside the 1 s tick that already runs between frames
                    if now >= next_temp {
                        next_temp = now + Duration::from_secs(2);
                        st.temps = match cam.temp_ad() {
                            Ok(raw) => Some(crate::temp::decode(&raw)),
                            Err(e @ Error::Usb(_)) => return Err(e),
                            Err(_) => None,
                        };
                        st.temp_level = st.temps.as_deref().and_then(crate::temp::overall);
                        // the LV trailer has no AF mode / metering (decode_packed): read the two settings here
                        if streaming_exp {
                            let (a, m) = (cam.setting_get(0xa0), cam.setting_get(0xda));
                            for r in [&a, &m] {
                                if let Err(e @ Error::Usb(_)) = r {
                                    return Err(e.clone());
                                }
                            }
                            if let (Ok(a), Ok(m)) = (a, m) {
                                let mut x = hub.exposure.lock().unwrap();
                                (x.af_mode, x.metering) = (crate::exposure::af_mode(a).map(Into::into), crate::exposure::metering(m).map(Into::into));
                            }
                        }
                    }
                }
                Err(e @ Error::Usb(_)) => return Err(e),
                Err(e) => {
                    st = State { connected: true, demo: st.demo, usb: st.usb.clone(), error: Some(e.to_string()), ..Default::default() };
                }
            }
            let dt = now.duration_since(tick).as_secs_f64();
            st.fps = Some((frames as f64 / dt * 10.0).round() / 10.0);
            st.usb_mbps = Some((wire_bytes as f64 / dt / 1e5).round() / 10.0);
            (frames, wire_bytes, tick, next_tick) = (0, 0, now, now + Duration::from_secs(1));
            hub.state.send_replace(st.clone());
        }
        // Fallback exposure poll only when KPHB_FRAME is NOT piggybacking the 28-byte trailer (older agents / idle)
        if !streaming_exp && now >= next_exp && !shooting && hub.events.receiver_count() > 0 && st.gui_mode == Some(3) {
            hub.enter();
            let r = cam.exposure();
            hub.leave();
            match r {
                Ok(e) => {
                    if e != last_exp {
                        last_exp = e.clone();
                        *hub.exposure.lock().unwrap() = e.clone();
                        let mut ev = serde_json::to_value(&e).unwrap();
                        ev["type"] = "exposure".into();
                        let _ = hub.events.send(ev);
                    }
                }
                Err(e @ Error::Usb(_)) => return Err(e),
                Err(_) => {}
            }
            next_exp = now + Duration::from_millis(250);
        }
        if hub.frames.receiver_count() > 0 && !hub.paused.load(Relaxed) && !shooting {
            let flags = hub.flags.load(Relaxed);
            if flags != flags_seen {
                (cache, flags_seen, last_lv) = ([None, None], flags, None);
            }
            // live view or movie: from GUI 3 / 12 until the status screen (1) or a menu (74..90); popups in LV stay in
            in_lv = match st.gui_mode { Some(3 | 12) => true, Some(1 | 74..=90 | 190 | 191) => false, _ => in_lv }; // playback: OSD alone, however it was entered
            let reuse = !in_lv && flags & 1 != 0 && last_lv.as_ref().is_some_and(|l| l.0.elapsed() < Duration::from_secs(1));
            let t0 = Instant::now();
            hub.enter();
            let r = cam.frame(if reuse { flags & !1 } else { flags }, &mut cache);
            hub.leave();
            match r {
                Ok(mut f) => {
                    frames += 1;
                    wire_bytes += f.wire_bytes as u64;
                    st.frame_ms = Some(t0.elapsed().as_millis() as u32);
                    let has_lv = f.hdr[1] & 1 != 0; // what the camera sent, before a reused LV is put in
                    if !reuse {
                        st.lv_usb_kb = (f.wire_lv_bytes > 0).then(|| ((f.wire_lv_bytes + 512) / 1024) as u32);
                        last_lv = (has_lv && !in_lv).then(|| (Instant::now(), f.hdr, f.lv.clone()));
                    } else if let Some((_, h, lv)) = &last_lv {
                        (f.hdr[4], f.hdr[5], f.lv) = (h[4], h[5], lv.clone());
                        f.hdr[1] |= h[1] & 0x181; // has_lv, half, jpeg as the camera sent them
                    }
                    if let Some(e) = f.exposure.as_mut() {
                        let prev = hub.exposure.lock().unwrap(); // the LV trailer has no AF mode / metering: keep the last full read's
                        (e.af_mode, e.metering) = (prev.af_mode.clone(), prev.metering.clone());
                    }
                    if let Some(e) = &f.exposure {
                        last_frame_exp = Instant::now();
                        st.battery = e.battery.clone();
                        if *e != last_exp {
                            *hub.exposure.lock().unwrap() = e.clone();
                            // Push silky-smooth level/HUD updates up to ~25 Hz without flooding WS
                            if last_frame_exp.duration_since(last_exp_push) >= Duration::from_millis(40) {
                                last_exp = e.clone();
                                last_exp_push = last_frame_exp;
                                let mut ev = serde_json::to_value(e).unwrap();
                                ev["type"] = "exposure".into();
                                let _ = hub.events.send(ev);
                            }
                        }
                    }
                    let lv = lv_name(&f.hdr);
                    if st.gui_mode.is_some_and(|m| m != f.hdr[3]) || st.lv != lv {
                        (st.gui_mode, st.gui_mode_name, st.lv) = (Some(f.hdr[3]), Some(mode_name(f.hdr[3])), lv);
                        hub.state.send_replace(st.clone());
                    }
                    hub.frames.send_replace(Some(Arc::new(f)));
                    frame_err.clear();
                    if has_lv {
                        // the agent waits for the next LV buffer only for HW JPEG (0x40); raw LV (flags 15, the default)
                        // comes back as fast as it is copied, ~340 fps on QEMU, mostly repeats: at most one per MIN_LV_FRAME
                        let left = MIN_LV_FRAME.saturating_sub(t0.elapsed());
                        if left.is_zero() {
                            continue;
                        }
                        lv_wait = Some(left);
                    }
                    // No LV (status screen, menus, a shot being saved): back-to-back polls (~300/s) kept a
                    // LV shot in mode 259 for 15+ s on the KP; pace them at ~25/s instead.
                    no_lv = true;
                }
                Err(e @ Error::Usb(_)) => return Err(e),
                Err(e) if e.to_string() != frame_err => {
                    frame_err = e.to_string();
                    eprintln!("kp-studio: frame: {frame_err}");
                }
                Err(_) => {}
            }
        }
        // idle (or a frame error): wait for a command, the status tick, or a feed client (100 ms)
        let wait = if shooting { Duration::from_millis(100) } else { next_tick.saturating_duration_since(Instant::now()) };
        let wait = wait.min(Duration::from_millis(if std::mem::take(&mut no_lv) { 40 } else { 100 }));
        let wait = lv_wait.take().map_or(wait, |w| wait.min(w));
        match jobs.recv_timeout(wait) {
            Ok(job) => {
                hub.enter();
                let gone = job(Ok(&mut *cam));
                hub.leave();
                if gone {
                    return lost();
                }
            }
            Err(mpsc::RecvTimeoutError::Timeout) => {}
            Err(mpsc::RecvTimeoutError::Disconnected) => return Ok(()),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sleep_state_from_log() {
        assert_eq!(sleep_state("[1] New Mode Id 1\n"), None);
        assert_eq!(sleep_state("[1] PH ON->OFF.\n"), Some(true));
        assert_eq!(sleep_state("[1] PH ON->OFF.\n[2] PH OFF->ON.\n"), Some(false));
        assert_eq!(sleep_state("[2] PH OFF->ON.\n[1] New Mode Id 1\n[1] PH ON->OFF.\n"), Some(true)); // log order wins
    }

    #[test]
    fn feed_client_leaves_on_drop() {
        let (hub, _jobs) = Hub::new(true, "demo");
        let c = hub.feed_join();
        assert_eq!(hub.feeds.lock().unwrap().len(), 1);
        drop(c);
        assert!(hub.feeds.lock().unwrap().is_empty());
    }

    #[test]
    fn mode_names_from_the_doc() {
        assert_eq!(mode_name(1), "StatusScreen");
        assert!(mode_name(36).contains("Highlight"), "{}", mode_name(36));
        assert_eq!(mode_name(9999), "Mode_9999");
    }

    #[tokio::test]
    async fn key_down_is_held_even_when_the_request_is_dropped() {
        let (hub, _jobs) = Hub::new(true, "demo"); // no worker: the call never answers
        let h = hub.clone();
        let t = tokio::spawn(async move { h.key("sws", true).await });
        tokio::time::sleep(Duration::from_millis(50)).await;
        t.abort(); // the tab reloaded
        assert!(hub.held.lock().unwrap().contains("sws"));
    }

    #[tokio::test]
    async fn release_all_keeps_keys_when_the_release_fails() {
        let (hub, jobs) = Hub::new(true, "demo");
        drop(jobs); // worker gone: run() fails
        hub.held.lock().unwrap().insert("sws".into());
        assert!(hub.release_all(&[]).await.is_err());
        assert!(hub.held.lock().unwrap().contains("sws"));
    }

    #[test]
    fn combine_feeds_unions_unpaused() {
        assert_eq!(combine_feeds([(1, false), (4, true)]), Some(1));
        assert_eq!(combine_feeds([(1, false), (4, false), (8, true)]), Some(5));
        assert_eq!(combine_feeds([(1, true)]), None);
        assert_eq!(combine_feeds([]), None);
    }
}
