//! The one thread that talks to the camera: commands first, then frame polling, a status tick
//! once a second, and reconnect (hot-plug) whenever the link drops.
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering::Relaxed};
use std::sync::{Arc, mpsc};
use std::time::{Duration, Instant};

use serde::Serialize;
use tokio::sync::{broadcast, oneshot, watch};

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
    pub gui_mode: Option<u32>,
    pub gui_mode_name: Option<String>,
    pub uptime_ms: Option<u32>,
    pub sd_total: Option<u64>,
    pub sd_free: Option<u64>,
    pub battery: Option<u32>,
    pub board: Option<u32>,
    pub log_seq: Option<u32>,
    pub error: Option<String>,
}

/// What the worker can do with a camera: the real one (ptp::Camera) or --demo.
pub trait Cam: Send {
    fn cmd(&mut self, lines: &[String]) -> Result<String>;
    fn ls(&mut self, path: &str) -> Result<Vec<Entry>>;
    fn read_file(&mut self, path: &str) -> Result<Vec<u8>>;
    fn setting_get(&mut self, id: u32) -> Result<u8>;
    /// Bounds checked, old value journaled; returns the old value.
    fn setting_set(&mut self, id: u32, val: u32) -> Result<u8>;
    fn status(&mut self) -> Result<Telemetry>;
    fn log(&mut self, since: u32) -> Result<(u32, String)>;
    fn frame(&mut self, flags: u32, cache: &mut OsdCache) -> Result<Frame>;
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
    /// KPHB_FRAME P1, set by /ws/feed clients.
    pub flags: AtomicU32,
    pub paused: AtomicBool,
}

impl Hub {
    pub fn new(demo: bool, usb: &'static str) -> (Arc<Hub>, mpsc::Receiver<Job>) {
        let (jobs, rx) = mpsc::channel();
        let hub = Hub {
            demo,
            usb,
            jobs,
            frames: watch::channel(None).0,
            state: watch::channel(State { demo, ..Default::default() }).0,
            logs: broadcast::channel(256).0,
            flags: AtomicU32::new(15),
            paused: AtomicBool::new(false),
        };
        (Arc::new(hub), rx)
    }

    /// Run `f` on the camera in the worker, ahead of the next frame poll.
    pub async fn run<T: Send + 'static>(&self, f: impl FnOnce(&mut dyn Cam) -> Result<T> + Send + 'static) -> Result<T> {
        let (tx, rx) = oneshot::channel();
        let job: Job = Box::new(move |cam| {
            let r = cam.and_then(f);
            let gone = matches!(r, Err(Error::Usb(_)));
            let _ = tx.send(r);
            gone
        });
        let stopped = || Error::NoCamera("camera worker stopped".into());
        self.jobs.send(job).map_err(|_| stopped())?;
        rx.await.map_err(|_| stopped())?
    }
}

pub fn mode_name(m: u32) -> String {
    match m {
        1 => "StatusScreen",
        2 => "ShootingGuide",
        3 => "LiveView",
        4 => "InstantReview",
        74 => "Menu",
        190 => "Playback",
        191 => "PlaybackZoom",
        _ => return format!("Mode_{m}"),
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

fn session(hub: &Hub, jobs: &mpsc::Receiver<Job>, cam: &mut dyn Cam) -> Result<()> {
    let lost = || Err(Error::Usb("link lost during a command".into()));
    let mut st = State {
        connected: true,
        demo: hub.demo,
        usb: Some(hub.usb.into()),
        ..Default::default()
    };
    let mut cache: OsdCache = [None, None];
    let (mut flags_seen, mut log_seq, mut frames, mut frame_err) = (u32::MAX, 0u32, 0u32, String::new());
    let (mut tick, mut next_tick) = (Instant::now(), Instant::now());
    loop {
        while let Ok(job) = jobs.try_recv() {
            if job(Ok(&mut *cam)) {
                return lost();
            }
        }
        let now = Instant::now();
        if now >= next_tick {
            match cam.status() {
                Ok(t) => {
                    if hub.logs.receiver_count() > 0 && t.log_seq != log_seq {
                        match cam.log(log_seq) {
                            Ok((seq, text)) => {
                                log_seq = seq;
                                if !text.is_empty() {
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
                }
                Err(e @ Error::Usb(_)) => return Err(e),
                Err(e) => {
                    st = State { connected: true, demo: st.demo, usb: st.usb.clone(), error: Some(e.to_string()), ..Default::default() };
                }
            }
            st.fps = Some((frames as f64 / now.duration_since(tick).as_secs_f64() * 10.0).round() / 10.0);
            (frames, tick, next_tick) = (0, now, now + Duration::from_secs(1));
            hub.state.send_replace(st.clone());
        }
        if hub.frames.receiver_count() > 0 && !hub.paused.load(Relaxed) {
            let flags = hub.flags.load(Relaxed);
            if flags != flags_seen {
                (cache, flags_seen) = ([None, None], flags);
            }
            let t0 = Instant::now();
            match cam.frame(flags, &mut cache) {
                Ok(f) => {
                    frames += 1;
                    st.frame_ms = Some(t0.elapsed().as_millis() as u32);
                    if st.gui_mode.is_some_and(|m| m != f.hdr[3]) {
                        (st.gui_mode, st.gui_mode_name) = (Some(f.hdr[3]), Some(mode_name(f.hdr[3])));
                        hub.state.send_replace(st.clone());
                    }
                    hub.frames.send_replace(Some(Arc::new(f)));
                    frame_err.clear();
                    continue;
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
        let wait = next_tick.saturating_duration_since(Instant::now()).min(Duration::from_millis(100));
        match jobs.recv_timeout(wait) {
            Ok(job) => {
                if job(Ok(&mut *cam)) {
                    return lost();
                }
            }
            Err(mpsc::RecvTimeoutError::Timeout) => {}
            Err(mpsc::RecvTimeoutError::Disconnected) => return Ok(()),
        }
    }
}
