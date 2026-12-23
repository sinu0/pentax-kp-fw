//! The shot (v2 "Shooting" rule), automation jobs (stack, pull, interval, hdr; one at a time,
//! cancellable, keys always released) and tether (new card files found and downloaded).
use std::collections::HashSet;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering::Relaxed};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use serde::{Deserialize, Serialize};
use serde_json::json;

use crate::camctl::{ISO, ISO_STEPS};
use crate::exposure::{self, Meter};
use crate::files;
use crate::ptp::{Error, Result};
use crate::ramp::{Limits, Ramp, Step};
use crate::session::Sessions;
use crate::worker::Hub;

/// GUI modes the camera rests in; anything else (0, 4 review, 7 wait, 259 capture) is mid-shot.
const KNOWN_MODES: [u32; 6] = [1, 2, 3, 74, 190, 191];

/// Half press, full press, release: what a finger does (400 ms for AF, 150 ms full press).
const SHOT: [&str; 6] = ["hold sws", "sleep 400", "hold swr", "sleep 150", "release swr", "release sws"];
/// Full press and release when `sws` is already held down and readiness has cleared.
const SHOT_RELEASE: [&str; 4] = ["hold swr", "sleep 150", "release swr", "release sws"];
/// Readiness poll interval and timeouts (ms) when polling StateInformationService + ReleaseService.
const READY_POLL: Duration = Duration::from_millis(50);
const READY_TIMEOUT_ASLEEP: Duration = Duration::from_millis(3500);
const READY_TIMEOUT_AWAKE: Duration = Duration::from_millis(2000);
/// The longest wait for the live-view contrast-AF result (QEMU: 1.5-6 s in focus, 7.6 s to give up on a flat picture).
const LV_AF_TIMEOUT: Duration = Duration::from_millis(8000);
/// The half press resets the result to 0 within ~220 ms (QEMU); no 0 by then means no search to wait for.
const LV_AF_NO_SEARCH: Duration = Duration::from_millis(600);
/// The same wait when the result read before the half press was already 0 (no AF since live view started).
const LV_AF_FRESH: Duration = Duration::from_millis(3000);
/// The shortest half press before the full press, as in `SHOT` (AF and metering start on it).
const HALF_PRESS_MIN: Duration = Duration::from_millis(400);

/// What one poll of ContrastAfService+0x154 means while a half press waits for the LV contrast-AF result.
#[derive(Debug, PartialEq)]
enum AfPoll {
    Wait,
    /// 1 in focus, 2 not in focus
    Done(u8),
    /// no search seen in time
    NoSearch,
}

/// `fresh`: the result read before the half press was 0 (no AF ran since live view started), so a 0 now is not
/// proof of a search; `searching` is set only by a 0 that is evidence of one.
fn af_poll(caf: Option<u8>, fresh: bool, searching: &mut bool, el: Duration) -> AfPoll {
    match caf {
        Some(0) if !fresh => *searching = true,
        Some(v) if v != 0 && (*searching || fresh) && el >= HALF_PRESS_MIN => return AfPoll::Done(v),
        _ => {}
    }
    // a fresh 0 stays ambiguous: allow a search a few seconds before giving up (MF-like back-button AF)
    let limit = if fresh { LV_AF_FRESH } else { LV_AF_NO_SEARCH };
    if !*searching && el >= limit { AfPoll::NoSearch } else { AfPoll::Wait }
}

/// With `sws` held in live view: wait for the contrast-AF result. `before` is the result read before the half press
/// (None: unknown, a 0 then counts as a search). A USB error ends the shot.
async fn lv_af_wait(hub: &Hub, before: Option<Option<u8>>) -> Result<()> {
    // +0x154 keeps the last result until the half press resets it to 0: wait for the 0, then the result
    let fresh = before == Some(Some(0));
    let (t, mut searching, mut result) = (Instant::now(), false, None);
    while t.elapsed() < LV_AF_TIMEOUT {
        let caf = match hub.run(|c| c.shot_readiness()).await {
            Ok(r) => r.and_then(|c| c.caf_result),
            Err(e @ Error::Usb(_)) => return Err(e),
            Err(_) => None, // a failed peek counts as "nothing seen": the no-search cutoff still applies
        };
        match af_poll(caf, fresh, &mut searching, t.elapsed()) {
            AfPoll::Done(v) => {
                result = Some(v);
                break;
            }
            AfPoll::NoSearch => break,
            AfPoll::Wait => {}
        }
        tokio::time::sleep(READY_POLL).await;
    }
    eprintln!(
        "kp-studio: shot: live-view AF {} after {} ms",
        match result {
            Some(1) => "in focus",
            Some(_) => "out of focus (focus priority may drop the shot)",
            None if searching => "timeout",
            None => "no search seen",
        },
        t.elapsed().as_millis(),
    );
    Ok(())
}

/// Card files seen so far (path), so a shot or tether reports each new file once.
#[derive(Default)]
pub struct Seen {
    files: Mutex<Option<HashSet<String>>>,
}

pub struct Ctl {
    pub hub: Arc<Hub>,
    pub root: PathBuf,
    /// Where downloads go (`--sessions-dir`).
    pub sessions: Sessions,
    seen: Seen,
    pub tether: AtomicBool,
    pub auto_download: AtomicBool,
    jobs: Mutex<Vec<JobInfo>>,
    cancel: Mutex<Option<Arc<AtomicBool>>>,
    next_id: AtomicU32,
    /// One shot at a time (a job and a click must not interleave key sequences).
    pub(crate) shot: tokio::sync::Mutex<()>,
    /// `--allow-shoot`: shots on a real USB camera (QEMU and --demo always shoot).
    pub allow_shoot: AtomicBool,
}

#[derive(Serialize, Clone, Debug)]
pub struct JobInfo {
    pub id: u32,
    #[serde(rename = "type")]
    pub kind: String,
    pub state: &'static str,
    pub done: u32,
    pub total: u32,
    pub msg: String,
}

#[derive(Deserialize, Debug, Clone)]
#[serde(tag = "type", rename_all = "lowercase")]
pub enum Spec {
    Stack {
        frames: u32,
        step: i32,
        #[serde(default = "settle")]
        settle_ms: u32,
        #[serde(default, rename = "return")]
        ret: bool,
    },
    Pull {
        from: i32,
        to: i32,
        duration_s: f64,
        #[serde(default)]
        ease: Option<String>,
    },
    Interval {
        every_s: f64,
        frames: u32,
        #[serde(default)]
        bulb_s: Option<f64>,
        /// Exposure ramping in M: shutter, then ISO, follow the light (crate::ramp).
        #[serde(default)]
        ramp: Option<Limits>,
    },
    /// EV offsets from the current exposure compensation, one frame each.
    Hdr {
        ev: Vec<f64>,
    },
}

/// Exposure compensation (docs/sysparam.md "Exposure compensation"): setting 0x2d is an Xv code, 64 = 0 EV,
/// 8 per EV, lower = brighter; setting 0x173 (EV Steps) 1 = 1/3 EV, else 1/2 EV.
pub const EV_COMP: u32 = 0x2d;
pub const EV_STEPS: u32 = 0x173;

/// Result of one focus drive: `TooSmall` is the firmware's `result : 1` (under ~6 lens pulses, kaf: ~17 steps).
#[derive(Debug, PartialEq, Clone, Copy)]
pub enum Drive {
    Moved,
    NoLv,
    TooSmall,
}

pub const TOO_SMALL: &str = "step too small for this lens";

/// Whether the agent's `shell camctl_drivefocus` answer carries the firmware's `result : 1` (refused as too small).
fn too_small(out: &str) -> bool {
    out.contains("result : 1")
}

/// The 0x2d code of `clicks` EV steps (1/`per_ev` EV each) from 0, as the camera rounds it (1/3: 64, 61, 59, 56).
pub fn ev_code(clicks: i32, per_ev: i32) -> u8 {
    (64 - (clicks as f64 * 8.0 / per_ev as f64).round() as i32) as u8
}

/// Steps from 0 EV of a 0x2d code; None when it is not on a step.
pub fn ev_clicks(code: u8, per_ev: i32) -> Option<i32> {
    let n = ((64 - code as i32) as f64 * per_ev as f64 / 8.0).round() as i32;
    (ev_code(n, per_ev) == code).then_some(n)
}

/// The steps from 0 EV of each HDR frame: the current code plus each offset, which must be a whole number
/// of steps and stay inside +-5 EV.
pub fn hdr_plan(code: u8, per_ev: i32, offsets: &[f64]) -> std::result::Result<Vec<i32>, String> {
    let cur = ev_clicks(code, per_ev).ok_or(format!("hdr: EV compensation code {code} is not on a 1/{per_ev} EV step"))?;
    offsets
        .iter()
        .map(|&o| {
            let n = o * per_ev as f64;
            let t = cur + n.round() as i32;
            if (n - n.round()).abs() > 0.02 {
                Err(format!("hdr: {o} EV is not a multiple of the camera's 1/{per_ev} EV step"))
            } else if t.abs() > 5 * per_ev {
                Err(format!("hdr: {o} EV from the current {:+.1} EV leaves +-5 EV", cur as f64 / per_ev as f64))
            } else {
                Ok(t)
            }
        })
        .collect()
}

fn settle() -> u32 {
    300
}

impl Spec {
    fn check(&self) -> Result<(String, u32)> {
        let bad = |m: &str| Err(Error::Refused(m.into()));
        match *self {
            Spec::Stack { frames, step, settle_ms, .. } => {
                if !(1..=500).contains(&frames) || step.unsigned_abs() > 5000 || settle_ms > 60_000 {
                    return bad("stack: frames 1..500, |step| <= 5000, settle_ms <= 60000");
                }
                Ok(("stack".into(), frames))
            }
            Spec::Pull { from, to, duration_s, ref ease } => {
                if from.abs() > 100_000 || to.abs() > 100_000 || !(0.0..=600.0).contains(&duration_s) {
                    return bad("pull: |from|, |to| <= 100000, duration_s 0..600");
                }
                if !matches!(ease.as_deref(), None | Some("linear" | "in" | "out" | "inout")) {
                    return bad("pull: ease linear, in, out or inout");
                }
                Ok(("pull".into(), 1))
            }
            Spec::Interval { every_s, frames, bulb_s, ramp } => {
                let b = bulb_s.unwrap_or(0.0);
                if !(1..=100_000).contains(&frames) || !(0.5..=86_400.0).contains(&every_s) || !(0.0..=3600.0).contains(&b) {
                    return bad("interval: frames 1..100000, every_s 0.5..86400, bulb_s 0..3600");
                }
                if let Some(l) = ramp {
                    if b > 0.0 {
                        return bad("ramp: not with a bulb time (it sets the shutter itself, in M)");
                    }
                    l.check(every_s).map_err(Error::Refused)?;
                }
                Ok(("interval".into(), frames))
            }
            Spec::Hdr { ref ev } => {
                if !(1..=9).contains(&ev.len()) || ev.iter().any(|e| !(-5.0..=5.0).contains(e)) {
                    return bad("hdr: 1..9 frames, each EV offset -5..5");
                }
                Ok(("hdr".into(), ev.len() as u32))
            }
        }
    }
}

/// Focus pull easing over t in 0..1.
pub fn ease(kind: Option<&str>, t: f64) -> f64 {
    let t = t.clamp(0.0, 1.0);
    match kind {
        Some("inout") => t * t * (3.0 - 2.0 * t),
        Some("in") => t * t,
        Some("out") => t * (2.0 - t),
        _ => t,
    }
}

impl Ctl {
    pub fn new(hub: Arc<Hub>, root: PathBuf, sessions: Sessions) -> Arc<Ctl> {
        Arc::new(Ctl {
            hub,
            root,
            sessions,
            seen: Seen::default(),
            tether: AtomicBool::new(true), // the camera's own shots reach Recent; auto-download stays off
            auto_download: AtomicBool::new(false),
            jobs: Mutex::new(Vec::new()),
            cancel: Mutex::new(None),
            next_id: AtomicU32::new(1),
            shot: tokio::sync::Mutex::new(()),
            allow_shoot: AtomicBool::new(false),
        })
    }

    /// Shots on the real KP need `--allow-shoot` until the agent's key fix is checked there: the old
    /// agent left swr pressed and the GUI stuck on mode 259 (docs/kp-shots.md, "Shutter over PTP").
    pub fn shoot_allowed(&self) -> Result<()> {
        if matches!(self.hub.usb, "demo" | "emu") || self.allow_shoot.load(Relaxed) {
            return Ok(());
        }
        Err(Error::Refused("shooting on the real KP is off until the agent's key fix is checked there; start the server with --allow-shoot".into()))
    }

    /// Card files of the newest folder (and that folder's name), as paths.
    async fn card_files(&self) -> Result<Vec<(String, u64)>> {
        let mut out = Vec::new();
        // the newest two folders: a shot can open a new one
        for f in files::folders(&self.hub).await?.into_iter().take(2) {
            for e in files::files(&self.hub, &f).await? {
                out.push((format!("C:\\DCIM\\{f}\\{}", e.name), e.size));
            }
        }
        Ok(out)
    }

    /// New files since the last look; the first look only records what is there.
    async fn new_files(&self) -> Result<Vec<(String, u64)>> {
        let now = self.card_files().await?;
        let mut seen = self.seen.files.lock().unwrap();
        let first = seen.is_none();
        let s = seen.get_or_insert_with(HashSet::new);
        let new: Vec<_> = now.into_iter().filter(|(p, _)| s.insert(p.clone())).collect();
        Ok(if first { Vec::new() } else { new })
    }

    /// The size once the camera stops writing: the same non-zero size twice, 400 ms apart (or 8 s).
    async fn settled(&self, path: &str) -> Result<u64> {
        let (end, mut last) = (Instant::now() + Duration::from_secs(8), None);
        loop {
            let p = path.to_string();
            let size = self.hub.run(move |c| c.stat(&p)).await?.unwrap_or(0);
            if size > 0 && last == Some(size) || Instant::now() > end {
                return Ok(size);
            }
            last = Some(size);
            tokio::time::sleep(Duration::from_millis(400)).await;
        }
    }

    /// A `file` event (once the file is written), and the download when tether auto-download is on.
    async fn report(self: &Arc<Self>, path: &str, size: u64) {
        let size = self.settled(path).await.unwrap_or(size);
        let _ = self.hub.events.send(json!({"type": "file", "path": path, "size": size, "local": null}));
        if self.tether.load(Relaxed) && self.auto_download.load(Relaxed) {
            let (me, p) = (self.clone(), path.to_string());
            tokio::spawn(async move {
                match files::download(&me.hub, &me.sessions, &p).await {
                    Ok(local) => {
                        let _ = me.hub.events.send(json!({"type": "file", "path": p, "size": size, "local": local}));
                    }
                    Err(e) => eprintln!("kp-studio: tether download {p}: {e}"),
                }
            });
        }
    }

    /// The shot: frame polling and the status tick stop before the shutter; the key sequence goes
    /// as an async KPHB_CMD, so no PTP op stays open during the capture; polling resumes once the
    /// camera is back on a known GUI mode (or after 5 s). The newest new file, or None.
    pub async fn shoot(self: &Arc<Self>, bulb: Option<(f64, &AtomicBool)>) -> Result<Option<String>> {
        self.shoot_allowed()?;
        let one = self.shot.lock().await;
        self.shoot_held(bulb, one).await
    }

    /// `shoot`, but a shot already in flight is refused at once (409) instead of queueing behind it;
    /// the check and the shot hold the same lock, so two bounced triggers cannot both pass.
    pub async fn try_shoot(self: &Arc<Self>) -> Result<Option<String>> {
        self.shoot_allowed()?;
        let one = self.shot.try_lock().map_err(|_| Error::Conflict("a shot is in flight".into()))?;
        self.shoot_held(None, one).await
    }

    async fn shoot_held(self: &Arc<Self>, bulb: Option<(f64, &AtomicBool)>, _one: tokio::sync::MutexGuard<'_, ()>) -> Result<Option<String>> {
        let hub = &self.hub;
        if self.seen.files.lock().unwrap().is_none() {
            self.new_files().await?; // what is on the card before the first shot
        } else {
            let _ = self.new_files().await?; // files from the camera's own button go to tether
        }
        // Poll the firmware's own release gate (`StateInformationService` + `ReleaseService`, fw 1.31)
        // via KPHB_PEEK instead of guessing a delay after the CC's `PH OFF->ON.` log line (which fires
        // at the start of wake, before `IsPowerHoldOn` [id 0x04] and CC release-inhibit [id 0x21] clear).
        let initial = hub.run(|c| c.shot_readiness()).await.ok().flatten();
        let mut asleep = initial.map_or_else(|| hub.asleep.load(Relaxed), |r| !r.ph_on);
        let mut sws_held = false;
        let r = if let Some(r0) = initial {
            hub.asleep.store(!r0.ph_on, Relaxed);
            hub.shooting.store(true, Relaxed);
            async {
                if r0.lv_af && r0.is_ready() {
                    // Live view: ReleaseCheckService ignores cc_inhibit (`id 0x26`), but focus priority drops a full
                    // press before the contrast-AF search ends. cc_inhibit is 1 in LV only with an AF lens (QEMU: 0 with
                    // a KA lens or none), so MF or an unknown ContrastAfService keeps the plain 400 ms half press.
                    if !r0.cc_inhibit || r0.caf_result.is_none() {
                        return self.shot_keys(bulb, false).await;
                    }
                    hub.run(|c| c.cmd(&["hold sws".into()])).await?;
                    sws_held = true;
                    lv_af_wait(hub, Some(r0.caf_result)).await?;
                    return self.shot_keys(bulb, true).await;
                }
                // OVF/status screen (awake or asleep), or meter asleep / ReleaseService busy:
                // hold `sws` (wakes PowerHold if asleep, triggers metering/AF) and wait for `is_ready()`.
                hub.run(|c| c.cmd(&["hold sws".into()])).await?;
                sws_held = true;
                let timeout = if asleep { READY_TIMEOUT_ASLEEP } else { READY_TIMEOUT_AWAKE };
                let t = Instant::now();
                let mut last = r0;
                while t.elapsed() < timeout {
                    if let Ok(Some(cur)) = hub.run(|c| c.shot_readiness()).await {
                        last = cur;
                        hub.asleep.store(!cur.ph_on, Relaxed);
                        // the half press at least as long as SHOT's: a peek just after `hold sws` can still show the
                        // rest state, which is "ready" with AF.C, MF or release priority (no AF window then)
                        if cur.is_ready() && t.elapsed() >= HALF_PRESS_MIN {
                            break;
                        }
                    }
                    tokio::time::sleep(READY_POLL).await;
                }
                let ms = t.elapsed().as_millis();
                if asleep || !last.is_ready() {
                    eprintln!(
                        "kp-studio: shot: {} after {} ms (was_asleep={}, ph={}, inh={}, lv={}, rel={})",
                        if last.is_ready() { "ready" } else { "readiness timeout" },
                        ms,
                        asleep,
                        last.ph_on as u8,
                        last.cc_inhibit as u8,
                        last.lv_af as u8,
                        last.rel_ok() as u8,
                    );
                }
                // the meter was asleep or ReleaseService busy in LV: the half press has started the search, wait for it too
                if last.lv_af && last.cc_inhibit && last.caf_result.is_some() {
                    lv_af_wait(hub, Some(r0.caf_result)).await?;
                }
                self.shot_keys(bulb, true).await
            }
            .await
        } else {
            // Fallback when readiness peek is unavailable (--demo or unrecognized firmware vtables).
            if bulb.is_none() && asleep {
                hub.run(|c| c.cmd(&["hold sws".into()])).await?;
                sws_held = true;
                let t = Instant::now();
                while hub.asleep.load(Relaxed) && t.elapsed() < Duration::from_secs(3) {
                    tokio::time::sleep(Duration::from_millis(100)).await;
                }
                eprintln!(
                    "kp-studio: shot: meter asleep (log fallback), {} after {} ms",
                    if hub.asleep.load(Relaxed) { "no PH ON" } else { "PH ON" },
                    t.elapsed().as_millis(),
                );
                tokio::time::sleep(Duration::from_millis(1500)).await;
            }
            asleep = asleep || hub.asleep.load(Relaxed);
            hub.shooting.store(true, Relaxed);
            self.shot_keys(bulb, sws_held).await
        };
        // release whatever happened (the agent's sequence releases too; this covers a failed send or wake error)
        if r.is_err() {
            let _ = hub.run(|c| c.cmd(&["release swr".into(), "release sws".into()])).await;
        }
        hub.shooting.store(false, Relaxed);
        // every shot sequence ends with swr and sws up, also a half press /api/af held: State.held must say so
        hub.held.lock().unwrap().retain(|k| k != "sws" && k != "swr");
        hub.state.send_modify(|_| ());
        r?;
        // the file shows up once it is written; look for up to 8 s (3 s missed it once in QEMU on a busy host)
        let mut found = Vec::new();
        for _ in 0..16 {
            found = self.new_files().await?;
            let cancelled = self.cancel.lock().unwrap().as_ref().is_some_and(|f| f.load(Relaxed));
            if !found.is_empty() || cancelled {
                break;
            }
            tokio::time::sleep(Duration::from_millis(500)).await;
        }
        if found.is_empty() {
            eprintln!("kp-studio: shot: no new file (meter was {})", if asleep { "asleep" } else { "awake" });
        }
        for (p, size) in &found {
            self.report(p, *size).await;
        }
        Ok(found.iter().map(|f| f.0.clone()).max())
    }

    async fn shot_keys(&self, bulb: Option<(f64, &AtomicBool)>, sws_held: bool) -> Result<()> {
        let hub = &self.hub;
        let lines: Vec<String> = match (bulb, sws_held) {
            (None, false) => SHOT.map(String::from).to_vec(),
            (None, true) => SHOT_RELEASE.map(String::from).to_vec(),
            (Some(_), false) => ["hold sws", "sleep 400", "hold swr"].map(String::from).to_vec(),
            (Some(_), true) => vec!["hold swr".into()],
        };
        hub.run(move |c| c.cmd_async(&lines)).await?;
        let wait_done = || async {
            let end = Instant::now() + Duration::from_secs(5);
            while Instant::now() < end {
                if hub.run(|c| c.cmd_poll()).await?.is_some() {
                    return Ok(());
                }
                tokio::time::sleep(Duration::from_millis(100)).await;
            }
            Err(Error::Ptp("the shutter keys did not finish in 5 s".into()))
        };
        wait_done().await?;
        if let Some((secs, cancel)) = bulb {
            let end = Instant::now() + Duration::from_secs_f64(secs);
            while Instant::now() < end && !cancel.load(Relaxed) {
                tokio::time::sleep(Duration::from_millis(100).min(end.saturating_duration_since(Instant::now()))).await;
            }
            hub.run(|c| c.cmd_async(&["release swr".into(), "release sws".into()])).await?;
            wait_done().await?;
        }
        // back on a known GUI mode, twice in a row 200 ms apart, or 5 s after the exposure (and the dark frame of
        // Slow Shutter NR, as long again)
        let secs = hub.exposure.lock().unwrap().shutter.as_deref().and_then(exposure::shutter_secs).unwrap_or(0.0);
        let (end, mut ok) = (Instant::now() + Duration::from_secs_f64(5.0 + 2.2 * secs), 0);
        tokio::time::sleep(Duration::from_millis(300)).await;
        while Instant::now() < end && ok < 2 {
            let m = hub.run(|c| c.gui_mode()).await;
            ok = if m.as_ref().is_ok_and(|m| KNOWN_MODES.contains(m)) { ok + 1 } else { 0 };
            tokio::time::sleep(Duration::from_millis(200)).await;
        }
        Ok(())
    }

    /// `camctl_drivefocus`; false when the camera surely did not move: the firmware drives only in live view
    /// (GuiApp `FUN_404989fc`, docs/af-loop-model.md 4.1), elsewhere it answers at once without a drive.
    pub async fn focus(&self, steps: i32) -> Result<Drive> {
        if steps == 0 {
            return Ok(Drive::Moved);
        }
        let (out, mode) = self.hub.run(move |c| Ok((c.cmd(&[format!("shell camctl_drivefocus {steps}")])?, c.gui_mode().ok()))).await?;
        if out.contains(" err") {
            return Err(Error::Ptp(format!("camera: {}", out.trim())));
        }
        // the mode read right after the drive (the status tick can be a second old); unknown counts as moved
        let moved = mode.is_none_or(|m| matches!(m, 3 | 12)) || self.hub.demo;
        if !moved {
            return Ok(Drive::NoLv);
        }
        if too_small(&out) {
            return Ok(Drive::TooSmall); // focus_pos stays, so a pull's next tick carries this step on
        }
        self.hub.focus_pos.fetch_add(steps, Relaxed);
        Ok(Drive::Moved)
    }

    fn lv_needed() -> Error {
        Error::Refused("focus stack/pull needs live view: the camera drives focus only there".into())
    }

    /// Moves focus for a job; fails the job when the camera did not move (live view left).
    async fn drive(&self, steps: i32) -> Result<()> {
        match self.focus(steps).await? {
            Drive::Moved => Ok(()),
            Drive::NoLv => Err(Self::lv_needed()),
            Drive::TooSmall => Err(Error::Refused(TOO_SMALL.into())),
        }
    }

    pub fn list(&self) -> Vec<JobInfo> {
        self.jobs.lock().unwrap().clone()
    }

    fn update(&self, id: u32, f: impl FnOnce(&mut JobInfo)) {
        let mut jobs = self.jobs.lock().unwrap();
        if let Some(j) = jobs.iter_mut().find(|j| j.id == id) {
            f(j);
            let _ = self.hub.events.send(json!({"type": "job", "job_type": j.kind, "id": j.id, "state": j.state, "done": j.done, "total": j.total, "msg": j.msg}));
        }
    }

    pub fn start(self: &Arc<Self>, spec: Spec) -> Result<u32> {
        let (kind, total) = spec.check()?;
        if matches!(spec, Spec::Stack { .. } | Spec::Interval { .. } | Spec::Hdr { .. }) {
            self.shoot_allowed()?;
        }
        if matches!(spec, Spec::Stack { .. } | Spec::Pull { .. })
            && !self.hub.demo
            && self.hub.state.borrow().gui_mode.is_some_and(|m| !matches!(m, 3 | 12))
        {
            return Err(Self::lv_needed());
        }
        let mut cancel = self.cancel.lock().unwrap();
        if cancel.is_some() {
            return Err(Error::Conflict("a job is running".into()));
        }
        let id = self.next_id.fetch_add(1, Relaxed);
        let flag = Arc::new(AtomicBool::new(false));
        *cancel = Some(flag.clone());
        {
            let mut jobs = self.jobs.lock().unwrap();
            jobs.push(JobInfo { id, kind, state: "running", done: 0, total, msg: String::new() });
            let n = jobs.len();
            jobs.drain(..n.saturating_sub(20)); // keep the last 20
        }
        let me = self.clone();
        tokio::spawn(async move {
            let mut note = String::new();
            let r = me.run_job(id, &spec, &flag, &mut note).await;
            // keys are always released, whatever the job did
            let rel = me.hub.release_all(if matches!(spec, Spec::Hdr { .. }) { &["swr", "sws", "xvavset"] } else { &["swr", "sws"] }).await;
            let (state, msg) = match (r, rel) {
                (Ok(()), _) if flag.load(Relaxed) => ("cancelled", note),
                (Ok(()), Ok(())) => ("done", note),
                (Ok(()), Err(e)) => ("failed", format!("releasing keys: {e}")),
                (Err(e), _) if note.is_empty() => ("failed", e.to_string()),
                (Err(e), _) => ("failed", format!("{e}; {note}")),
            };
            me.update(id, |j| (j.state, j.msg) = (state, msg));
            *me.cancel.lock().unwrap() = None;
        });
        Ok(id)
    }

    pub fn cancel(&self, id: u32) -> Result<()> {
        let running = self.jobs.lock().unwrap().iter().any(|j| j.id == id && j.state == "running");
        if !running {
            return Err(Error::Refused(format!("job {id} is not running")));
        }
        if let Some(f) = &*self.cancel.lock().unwrap() {
            f.store(true, Relaxed);
        }
        Ok(())
    }

    async fn sleep(&self, d: Duration, cancel: &AtomicBool) {
        let end = Instant::now() + d;
        while !cancel.load(Relaxed) && Instant::now() < end {
            tokio::time::sleep(Duration::from_millis(50).min(end.saturating_duration_since(Instant::now()))).await;
        }
    }

    /// `note`: what the owner should know when the job ends, however it ends.
    async fn run_job(self: &Arc<Self>, id: u32, spec: &Spec, cancel: &AtomicBool, note: &mut String) -> Result<()> {
        let done = |n: u32, msg: String| self.update(id, |j| (j.done, j.msg) = (n, msg));
        match spec.clone() {
            Spec::Stack { frames, step, settle_ms, ret } => {
                let mut moved = 0;
                for i in 0..frames {
                    if cancel.load(Relaxed) {
                        break;
                    }
                    let f = self.shoot(None).await?;
                    done(i + 1, f.unwrap_or_else(|| "no new file".into()));
                    if i + 1 < frames && !cancel.load(Relaxed) {
                        self.drive(step).await?;
                        moved += step;
                        self.sleep(Duration::from_millis(settle_ms as u64), cancel).await;
                    }
                }
                if ret {
                    let _ = self.focus(-moved).await; // best effort: a refusal here must not fail a finished stack
                }
            }
            Spec::Pull { from, to, duration_s, ease: kind } => {
                let pos = self.hub.focus_pos.load(Relaxed);
                self.drive(from - pos).await?;
                let n = ((duration_s * 10.0) as i32).max(1);
                let t0 = Instant::now();
                for k in 1..=n {
                    if cancel.load(Relaxed) {
                        break;
                    }
                    let target = from + ((to - from) as f64 * ease(kind.as_deref(), k as f64 / n as f64)).round() as i32;
                    // a step the lens refuses as too small is no error: focus_pos stays and the next tick sends more
                    if self.focus(target - self.hub.focus_pos.load(Relaxed)).await? == Drive::NoLv {
                        return Err(Self::lv_needed());
                    }
                    let due = t0 + Duration::from_secs_f64(duration_s * k as f64 / n as f64);
                    self.sleep(due.saturating_duration_since(Instant::now()), cancel).await;
                }
                done(1, format!("at {}", self.hub.focus_pos.load(Relaxed)));
            }
            Spec::Interval { every_s, frames, bulb_s, ramp } => {
                let mut ramp = match ramp {
                    Some(lim) => Some(self.ramp_start(lim, every_s).await?),
                    None => None,
                };
                for i in 0..frames {
                    if cancel.load(Relaxed) {
                        break;
                    }
                    let t0 = Instant::now();
                    let f = self.shoot(bulb_s.filter(|b| *b > 0.0).map(|b| (b, cancel))).await?;
                    let f = f.unwrap_or_else(|| "no new file".into());
                    done(i + 1, f.clone());
                    if let Some((r, first, dial)) = ramp.as_mut().filter(|_| i + 1 < frames && !cancel.load(Relaxed)) {
                        // a failed step costs no frame: the exposure stays and the next frame tries again
                        match self.ramp_step(r, dial).await {
                            Ok((now, at_limit)) => {
                                if now.label() != *first {
                                    // left there, not put back: a series started again goes on from this light
                                    *note = format!("camera left at {} (started at {first})", now.label());
                                }
                                let limit = if at_limit { ", at the limit" } else { "" };
                                done(i + 1, format!("{f} · {}{limit} · {}", now.label(), r.trend()));
                            }
                            Err(e) => {
                                eprintln!("kp-studio: ramp: {e}");
                                done(i + 1, format!("{f} · exposure not changed: {e}"));
                            }
                        }
                    }
                    if i + 1 < frames {
                        self.sleep((t0 + Duration::from_secs_f64(every_s)).saturating_duration_since(Instant::now()), cancel).await;
                    }
                }
            }
            Spec::Hdr { ev } => {
                let mode = self.hub.run(|c| c.exposure()).await?.mode;
                if matches!(mode.as_deref(), Some("M" | "B")) {
                    return Err(Error::Refused("hdr: EV compensation brackets in P, Sv, Tv, Av and TAv, not M or B".into()));
                }
                let per_ev = if self.hub.run(|c| c.setting_get(EV_STEPS)).await? == 1 { 3 } else { 2 };
                let orig = self.hub.run(|c| c.setting_get(EV_COMP)).await?;
                let plan = hdr_plan(orig, per_ev, &ev).map_err(Error::Refused)?;
                let r = async {
                    for (i, &t) in plan.iter().enumerate() {
                        if cancel.load(Relaxed) {
                            break;
                        }
                        {
                            let _one = self.shot.lock().await; // the dial clicks must not land on a preset push's control panel
                            self.ev_to(t, per_ev).await?;
                        }
                        let f = self.shoot(None).await?;
                        done(i as u32 + 1, format!("{:+} EV: {}", ev[i], f.unwrap_or_else(|| "no new file".into())));
                    }
                    Ok(())
                }
                .await;
                // the original compensation comes back whatever happened (hdr_plan checked it is on a step)
                let back = {
                    let _one = self.shot.lock().await;
                    self.ev_to(ev_clicks(orig, per_ev).unwrap_or(0), per_ev).await
                };
                r.and(back)?;
            }
        }
        Ok(())
    }

    /// The exposure and the meter in M, awake (a half press wakes it, no shutter action); `dev` is the mean of 5
    /// readings, so a flickering lamp counts with its average.
    async fn meter(&self) -> Result<(Meter, f64)> {
        let read = || async {
            let m = self.hub.run(|c| c.meter()).await?;
            m.ok_or_else(|| Error::Refused("ramp: set the mode dial to M, with the lens on A (the job turns the shutter, then ISO)".into()))
        };
        let mut m = read().await?;
        for _ in 0..3 {
            if m.awake {
                break;
            }
            self.hub.run(|c| c.cmd(&["press sws 300".into(), "sleep 300".into()])).await?;
            m = read().await?;
        }
        if !m.awake {
            return Err(Error::Ptp("ramp: the meter does not wake up".into()));
        }
        let mut light = m.light();
        for _ in 0..4 {
            tokio::time::sleep(Duration::from_millis(60)).await;
            m = read().await?;
            light += m.light();
        }
        Ok((m, light / 5.0))
    }

    /// One click of the shutter in M (`dir` -1 slower, 1 faster) by the front dial, read back. `dial` is the turn
    /// that makes it faster, learnt here (the camera's Rotation Direction can be reversed). None: the camera has no
    /// further step there. Single clicks: QEMU took `dial fd 3` in M as one step.
    async fn shutter_click(&self, m: Meter, dir: i32, dial: &mut i32) -> Result<Option<Meter>> {
        let (mut now, mut idle) = (m, 0);
        for _ in 0..6 {
            let turn = dir * *dial;
            self.hub.run(move |c| c.cmd(&[format!("dial fd {turn}")])).await?;
            let (t, was) = (Instant::now(), now);
            while (now.tv, now.av) == (was.tv, was.av) && t.elapsed() < Duration::from_millis(1200) {
                tokio::time::sleep(Duration::from_millis(100)).await;
                now = self.hub.run(|c| c.meter()).await?.ok_or_else(|| Error::Refused("ramp: the camera left M".into()))?;
            }
            if now.av != was.av {
                self.hub.run(move |c| c.cmd(&[format!("dial fd {}", -turn)])).await?;
                return Err(Error::Refused("ramp: the front dial sets the aperture in M; it must set the shutter (E-Dial Programming)".into()));
            }
            if now.tv == was.tv {
                idle += 1; // a dropped click, or the end of the range
                if idle == 2 {
                    return Ok(None);
                }
            } else if (now.tv > was.tv) != (dir > 0) {
                *dial = -*dial;
            } else if (now.tv as i32 - m.tv as i32) * dir > 0 {
                return Ok(Some(now));
            }
        }
        Err(Error::Ptp("ramp: the front dial does not move the shutter as expected".into()))
    }

    /// Before the first frame: the camera must be in M on the status screen and the front dial must turn the shutter
    /// (one click there and back), so a wrong setup fails now and not at dusk. The rule, the exposure, the dial's sign.
    async fn ramp_start(&self, lim: Limits, every_s: f64) -> Result<(Ramp, String, i32)> {
        let _one = self.shot.lock().await;
        self.ramp_ready().await?;
        let per_ev = if self.hub.run(|c| c.setting_get(EV_STEPS)).await? == 1 { 3 } else { 2 };
        let ((m, _), mut dial) = (self.meter().await?, 1);
        // on whole EV steps the camera shows the 1/3 ISO written, but the picture is taken at the nearest whole one
        // (QEMU, Exif: 125 -> 100, 160 -> 200): a jump of 1 EV
        if (lim.iso_max > 100 || m.sv > 32) && self.hub.run(|c| c.setting_get(ISO_STEPS)).await? == 0 {
            return Err(Error::Refused("ramp: set Sensitivity Steps (Custom 1 menu) to As EV Steps, or ISO 100 on the camera and as the highest ISO".into()));
        }
        let dir = if m.tv > 68 { -1 } else { 1 }; // away from the end of the range
        if let Some(there) = self.shutter_click(m, dir, &mut dial).await? {
            let back = self.shutter_click(there, -dir, &mut dial).await?;
            if back.map(|b| b.tv) != Some(m.tv) {
                return Err(Error::Ptp(format!("ramp: the front dial did not bring the shutter back to {}", m.label())));
            }
        }
        Ok((Ramp::new(lim, every_s, per_ev), m.label(), dial))
    }

    /// The dial and the viewfinder meter work on the status screen only.
    async fn ramp_ready(&self) -> Result<()> {
        if !self.hub.demo && self.hub.run(|c| c.gui_mode()).await? != 1 {
            return Err(Error::Refused("ramp: the camera must show the status screen (leave live view and menus)".into()));
        }
        Ok(())
    }

    /// After a frame: meters the light and changes the exposure by at most one step. The exposure now, and whether
    /// a limit kept it.
    async fn ramp_step(&self, r: &mut Ramp, dial: &mut i32) -> Result<(Meter, bool)> {
        let _one = self.shot.lock().await;
        self.ramp_ready().await?;
        let (m, light) = self.meter().await?;
        match r.next(m.tv, m.sv, light) {
            Step::Hold => Ok((m, false)),
            Step::Limit => Ok((m, true)),
            Step::Shutter(dir) => Ok(self.shutter_click(m, dir, dial).await?.map_or((m, true), |now| (now, false))),
            Step::Iso(code) => {
                self.hub.run(move |c| c.setting_set(ISO, code as u32)).await?;
                let t = Instant::now();
                while t.elapsed() < Duration::from_millis(1500) {
                    if let Some(now) = self.hub.run(|c| c.meter()).await?.filter(|n| n.sv == code) {
                        return Ok((now, false));
                    }
                    tokio::time::sleep(Duration::from_millis(100)).await;
                }
                Err(Error::Ptp(format!("ramp: the camera did not take ISO {}", exposure::iso(code, false).unwrap_or_default())))
            }
        }
    }

    /// Exposure compensation to `clicks` steps through the camera's own path (EV button held, rear dial), then
    /// read back. Writing setting 0x2d does not reach the AE: the GUI writes it back from the CC's value.
    pub(crate) async fn ev_to(&self, clicks: i32, per_ev: i32) -> Result<()> {
        // the KP drops dial clicks now and then (a large change stopped 2 clicks short), so read back and turn again
        for _ in 0..3 {
            let code = self.hub.run(|c| c.setting_get(EV_COMP)).await?;
            let cur = ev_clicks(code, per_ev).ok_or_else(|| Error::Ptp(format!("EV compensation: code {code} is not on a step")))?;
            if cur == clicks {
                return Ok(());
            }
            let mut lines = vec!["hold xvavset".to_string(), "sleep 300".into()];
            let mut d = clicks - cur;
            while d != 0 {
                let k = d.clamp(-3, 3); // the agent's dial takes -3..3 clicks
                lines.extend([format!("dial rd {k}"), "sleep 150".into()]);
                d -= k;
            }
            lines.extend(["sleep 350".into(), "release xvavset".into()]);
            self.hub.run(move |c| c.cmd(&lines)).await?;
        }
        let (now, want) = (self.hub.run(|c| c.setting_get(EV_COMP)).await?, ev_code(clicks, per_ev));
        if now != want {
            return Err(Error::Ptp(format!("EV compensation: code {now}, wanted {want} (the EV button + rear dial did not take)")));
        }
        Ok(())
    }

    /// Tether: every 2 s, while no shot runs and the camera rests on a known GUI mode, look for new
    /// card files (the camera's own button) and report them.
    pub async fn tether_loop(self: Arc<Self>) {
        loop {
            tokio::time::sleep(Duration::from_secs(2)).await;
            let st = self.hub.state.borrow().clone();
            let resting = st.connected && st.gui_mode.is_some_and(|m| KNOWN_MODES.contains(&m));
            if !self.tether.load(Relaxed) || self.hub.shooting.load(Relaxed) || !resting {
                continue;
            }
            let Ok(_no_shot) = self.shot.try_lock() else { continue };
            match self.new_files().await {
                Ok(new) => {
                    for (p, size) in new {
                        self.report(&p, size).await;
                    }
                }
                Err(e) => eprintln!("kp-studio: tether: {e}"),
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn too_small_parse() {
        // the agent's real answer (QEMU, live view): the firmware's printf output follows `rc`
        assert!(too_small("shell rc 0\r\nregist controller\r\nunregist controller\r\nresult : 1drivefocus complete.\n"));
        assert!(!too_small("shell rc 0\r\nregist controller\r\nresult : 0drivefocus complete.\n"));
        assert!(!too_small("shell rc 0\r\n"));
    }

    #[test]
    fn job_specs() {
        let s: Spec = serde_json::from_str(r#"{"type": "stack", "frames": 10, "step": 40, "settle_ms": 300, "return": true}"#).unwrap();
        assert!(matches!(s, Spec::Stack { frames: 10, step: 40, settle_ms: 300, ret: true }));
        assert_eq!(s.check().unwrap(), ("stack".into(), 10));
        let p: Spec = serde_json::from_str(r#"{"type": "pull", "from": 0, "to": 800, "duration_s": 5, "ease": "inout"}"#).unwrap();
        assert!(p.check().is_ok());
        let i: Spec = serde_json::from_str(r#"{"type": "interval", "every_s": 10, "frames": 100, "bulb_s": null}"#).unwrap();
        assert!(i.check().is_ok());
        let r: Spec = serde_json::from_str(r#"{"type": "interval", "every_s": 10, "frames": 100, "bulb_s": null, "ramp": {"shutter_max_s": 6, "iso_max": 3200}}"#).unwrap();
        assert!(r.check().is_ok());
        for bad in [
            r#"{"type": "stack", "frames": 0, "step": 40}"#,
            r#"{"type": "interval", "every_s": 0.1, "frames": 3}"#,
            r#"{"type": "pull", "from": 0, "to": 1, "duration_s": -1}"#,
            r#"{"type": "pull", "from": 0, "to": 1, "duration_s": 1, "ease": "bounce"}"#,
            r#"{"type": "interval", "every_s": 10, "frames": 3, "ramp": {"shutter_max_s": 8, "iso_max": 3200}}"#,
            r#"{"type": "interval", "every_s": 40, "frames": 3, "bulb_s": 20, "ramp": {"iso_max": 3200}}"#,
        ] {
            assert!(serde_json::from_str::<Spec>(bad).unwrap().check().is_err(), "{bad}");
        }
        assert!(serde_json::from_str::<Spec>(r#"{"type": "hdr"}"#).is_err());
        let h: Spec = serde_json::from_str(r#"{"type": "hdr", "ev": [-2, 0, 2]}"#).unwrap();
        assert_eq!(h.check().unwrap(), ("hdr".into(), 3));
        for bad in [r#"{"type": "hdr", "ev": []}"#, r#"{"type": "hdr", "ev": [0, 6]}"#] {
            assert!(serde_json::from_str::<Spec>(bad).unwrap().check().is_err(), "{bad}");
        }
    }

    #[test]
    fn ev_encoding() {
        // QEMU, rear dial with the EV button, 1/3 steps: 64 -> 61 -> 59 -> 56 (+1.0), six clicks back -> 72 (-1.0)
        assert_eq!((0..=3).map(|n| ev_code(n, 3)).collect::<Vec<_>>(), [64, 61, 59, 56]);
        assert_eq!((ev_code(-3, 3), ev_code(15, 3), ev_code(-15, 3)), (72, 24, 104));
        assert_eq!((ev_code(1, 2), ev_code(-10, 2)), (60, 104));
        for per_ev in [2, 3] {
            for n in -5 * per_ev..=5 * per_ev {
                assert_eq!(ev_clicks(ev_code(n, per_ev), per_ev), Some(n));
            }
        }
        assert_eq!((ev_clicks(62, 3), ev_clicks(61, 2)), (None, None));
    }

    #[test]
    fn hdr_plans() {
        assert_eq!(hdr_plan(64, 3, &[-2.0, 0.0, 2.0]).unwrap(), [-6, 0, 6]);
        assert_eq!(hdr_plan(61, 3, &[-1.0 / 3.0, 0.0, 1.0 / 3.0]).unwrap(), [0, 1, 2]); // +0.3 now
        assert_eq!(hdr_plan(64, 2, &[-1.5, 0.5]).unwrap(), [-3, 1]);
        assert!(hdr_plan(64, 2, &[1.0 / 3.0]).is_err()); // not a 1/2 step
        assert!(hdr_plan(48, 3, &[0.0, 4.0]).is_err()); // +2 now, +6 is out of range
        assert!(hdr_plan(62, 3, &[0.0]).is_err()); // not on a step
        assert_eq!(hdr_plan(48, 3, &[3.0]).unwrap(), [15]); // +5 is the end
    }

    #[test]
    fn shoot_gate() {
        let ctl = |usb| Ctl::new(Hub::new(false, usb).0, PathBuf::new(), Sessions::open(PathBuf::from("/nonexistent")));
        let usb = ctl("25fb:017f");
        assert!(usb.shoot_allowed().is_err());
        let interval: Spec = serde_json::from_str(r#"{"type": "interval", "every_s": 5, "frames": 3}"#).unwrap();
        assert!(matches!(usb.start(interval), Err(Error::Refused(_))));
        // focus jobs need live view when the mode is known
        let pull: Spec = serde_json::from_str(r#"{"type": "pull", "from": 0, "to": 9, "duration_s": 1}"#).unwrap();
        usb.hub.state.send_modify(|s| s.gui_mode = Some(1));
        assert!(matches!(usb.start(pull), Err(Error::Refused(m)) if m.contains("live view")));
        usb.allow_shoot.store(true, Relaxed);
        assert!(usb.shoot_allowed().is_ok());
        assert!(ctl("emu").shoot_allowed().is_ok() && ctl("demo").shoot_allowed().is_ok());
    }

    #[tokio::test]
    async fn ramp_on_the_demo_camera() {
        for faster in [1, -1] { // the dial's direction is learnt
            let (hub, rx) = Hub::new(true, "demo");
            std::thread::spawn(move || {
                let mut cam = crate::demo::Demo::new(std::path::Path::new("/nonexistent"));
                cam.fd_faster = faster;
                while let Ok(job) = rx.recv() {
                    let _ = job(Ok(&mut cam));
                }
            });
            let ctl = Ctl::new(hub, PathBuf::new(), Sessions::open(PathBuf::from("/nonexistent")));
            let (_, label, mut dial) = ctl.ramp_start(Limits { shutter_max_s: None, iso_max: 800 }, 5.0).await.unwrap();
            let (m, _) = ctl.meter().await.unwrap();
            assert_eq!((label.as_str(), m.tv, dial), ("1/125 ISO 100", 124, faster)); // the check left the exposure as it was
            let slower = ctl.shutter_click(m, -1, &mut dial).await.unwrap().unwrap();
            assert_eq!(slower.tv, 121);
            assert_eq!(ctl.shutter_click(slower, 1, &mut dial).await.unwrap().unwrap().tv, 124);
            // a light far below the first frame's: one step, and the ISO when the shutter is at its limit
            let mut r = Ramp::new(Limits { shutter_max_s: Some(1.0 / 125.0), iso_max: 800 }, 5.0, 3);
            assert_eq!(r.next(124, 32, 400.0), Step::Hold);
            let (now, at_limit) = ctl.ramp_step(&mut r, &mut dial).await.unwrap();
            assert_eq!((now.tv, now.sv, at_limit), (124, 35, false));
        }
    }

    #[test]
    fn af_poll_decisions() {
        let (ms, mut s) = (Duration::from_millis, false);
        // stale result, then the reset 0, then the new result
        assert_eq!(af_poll(Some(1), false, &mut s, ms(100)), AfPoll::Wait);
        assert_eq!(af_poll(Some(0), false, &mut s, ms(200)), AfPoll::Wait);
        assert_eq!(af_poll(Some(2), false, &mut s, ms(300)), AfPoll::Wait); // before the minimum half press
        assert_eq!(af_poll(Some(2), false, &mut s, ms(500)), AfPoll::Done(2));
        // never a 0 (AF.C): gives up after LV_AF_NO_SEARCH
        let mut s = false;
        assert_eq!(af_poll(Some(1), false, &mut s, ms(500)), AfPoll::Wait);
        assert_eq!(af_poll(Some(1), false, &mut s, ms(600)), AfPoll::NoSearch);
        // fresh 0 (no AF since LV start): 0 is no proof, the 600 ms guard does not cut a search, 3 s does
        let mut s = false;
        assert_eq!(af_poll(Some(0), true, &mut s, ms(700)), AfPoll::Wait);
        assert!(!s);
        assert_eq!(af_poll(Some(1), true, &mut s, ms(900)), AfPoll::Done(1));
        assert_eq!(af_poll(Some(0), true, &mut s, ms(3000)), AfPoll::NoSearch);
    }

    #[test]
    fn easing() {
        for k in [None, Some("inout"), Some("in"), Some("out")] {
            assert_eq!((ease(k, 0.0), ease(k, 1.0)), (0.0, 1.0));
        }
        assert_eq!(ease(Some("inout"), 0.5), 0.5);
        assert!(ease(Some("inout"), 0.1) < 0.1);
    }

    #[tokio::test]
    async fn shoot_polls_readiness_from_sleep_and_lv() {
        use crate::exposure::ShotReadiness;
        use crate::frame::{Frame, OsdCache};
        use crate::worker::{Cam, Entry, Telemetry};

        struct FakeCam {
            states: std::collections::VecDeque<ShotReadiness>,
            cmds: Arc<Mutex<Vec<Vec<String>>>>,
            files: Vec<String>,
        }
        impl Cam for FakeCam {
            fn cmd(&mut self, lines: &[String]) -> Result<String> {
                self.cmds.lock().unwrap().push(lines.to_vec());
                Ok("ok\r\n".into())
            }
            fn cmd_async(&mut self, lines: &[String]) -> Result<()> {
                self.cmds.lock().unwrap().push(lines.to_vec());
                if lines.iter().any(|l| l == "hold swr") {
                    self.files.push(format!("IMGP{:04}.DNG", self.files.len() + 1));
                }
                Ok(())
            }
            fn cmd_poll(&mut self) -> Result<Option<String>> {
                Ok(Some("ok\r\n".into()))
            }
            fn ls(&mut self, path: &str) -> Result<Vec<Entry>> {
                Ok(match path {
                    "C:\\DCIM" => vec![Entry { name: "100_0101".into(), dir: true, size: 0 }],
                    _ => self.files.iter().map(|n| Entry { name: n.clone(), dir: false, size: 1000 }).collect(),
                })
            }
            fn read_range(&mut self, _: &str, _: u64, _: usize) -> Result<(Vec<u8>, u64)> { Ok((vec![], 0)) }
            fn write_file(&mut self, _: &str, _: &[u8]) -> Result<()> { Ok(()) }
            fn mkdir(&mut self, _: &str) -> Result<()> { Ok(()) }
            fn stat(&mut self, _: &str) -> Result<Option<u64>> { Ok(None) }
            fn setting_get(&mut self, _: u32) -> Result<u8> { Ok(0) }
            fn setting_set(&mut self, _: u32, _: u32) -> Result<u8> { Ok(0) }
            fn status(&mut self) -> Result<Telemetry> {
                Ok(Telemetry { gui_mode: 1, uptime_ms: 1, log_seq: 0, board: 15, sd_total: None, sd_free: None })
            }
            fn gui_mode(&mut self) -> Result<u32> { Ok(1) }
            fn log(&mut self, s: u32) -> Result<(u32, String)> { Ok((s, String::new())) }
            fn frame(&mut self, _: u32, _: &mut OsdCache) -> Result<Frame> { Err(Error::Ptp("unused".into())) }
            fn temp_ad(&mut self) -> Result<Vec<u8>> { Ok(vec![0; 14]) }
            fn shot_readiness(&mut self) -> Result<Option<ShotReadiness>> {
                Ok(Some(if self.states.len() > 1 {
                    self.states.pop_front().unwrap()
                } else {
                    *self.states.front().unwrap()
                }))
            }
        }

        let run_case = |states: Vec<ShotReadiness>| async move {
            let (hub, rx) = Hub::new(false, "emu");
            let cmds = Arc::new(Mutex::new(Vec::new()));
            let mut cam = FakeCam { states: states.into(), cmds: cmds.clone(), files: vec![] };
            let worker = std::thread::spawn(move || {
                while let Ok(job) = rx.recv() {
                    let _ = job(Ok(&mut cam));
                }
            });
            let ctl = Arc::new(Ctl::new(hub.clone(), PathBuf::new(), Sessions::open(PathBuf::from("/nonexistent"))));
            let f = ctl.shoot(None).await.unwrap();
            drop(ctl);
            drop(hub);
            let _ = worker.join();
            (f, cmds.lock().unwrap().clone())
        };

        let asleep = ShotReadiness { ph_on: false, cc_inhibit: true, rel_ready: [true; 3], ..Default::default() };
        let waking = ShotReadiness { ph_on: true, cc_inhibit: true, rel_ready: [true; 3], ..Default::default() };
        let ready = ShotReadiness { ph_on: true, af_ok: true, cc_inhibit: false, rel_ready: [true; 3], ..Default::default() };
        let (file, cmds) = run_case(vec![asleep, asleep, waking, ready]).await;
        assert_eq!(file.as_deref(), Some("C:\\DCIM\\100_0101\\IMGP0001.DNG"));
        // Holds sws once, waits for ph_on && !cc_inhibit, then sends release-only sequence (no duplicate hold sws / sleep 400).
        assert_eq!(cmds, vec![vec!["hold sws".to_string()], SHOT_RELEASE.map(String::from).to_vec()]);

        // Viewfinder, ready at rest (AF.C, MF): the half press still lasts HALF_PRESS_MIN before the full press
        let t0 = Instant::now();
        let (_, cmds_r) = run_case(vec![ready]).await;
        assert_eq!(cmds_r, vec![vec!["hold sws".to_string()], SHOT_RELEASE.map(String::from).to_vec()]);
        assert!(t0.elapsed() >= HALF_PRESS_MIN, "{:?}", t0.elapsed());

        // Live view, MF (no CC release inhibit) or no ContrastAfService: the plain SHOT sequence (400 ms half press).
        let lv = ShotReadiness { ph_on: true, cc_inhibit: true, lv_af: true, rel_ready: [true; 3], ..Default::default() };
        let lv_mf = ShotReadiness { cc_inhibit: false, caf_result: Some(1), ..lv };
        for st in [lv, lv_mf] {
            let (file2, cmds2) = run_case(vec![st]).await;
            assert_eq!(file2.as_deref(), Some("C:\\DCIM\\100_0101\\IMGP0001.DNG"));
            assert_eq!(cmds2, vec![SHOT.map(String::from).to_vec()]);
        }

        // Live view with an AF lens: hold sws, skip the stale result (1 from the last half press), wait through the
        // search (0) for the new result, then the release-only sequence.
        let af = |r| ShotReadiness { caf_result: Some(r), ..lv };
        let t0 = Instant::now();
        let (file3, cmds3) = run_case(vec![af(1), af(1), af(0), af(0), af(0), af(0), af(0), af(0), af(0), af(0), af(1)]).await;
        assert_eq!(file3.as_deref(), Some("C:\\DCIM\\100_0101\\IMGP0001.DNG"));
        assert_eq!(cmds3, vec![vec!["hold sws".to_string()], SHOT_RELEASE.map(String::from).to_vec()]);
        assert!(t0.elapsed() >= Duration::from_millis(450), "{:?}", t0.elapsed());

        // Live view with an AF lens but no search seen (the result never goes to 0, e.g. AF.C): fire after
        // LV_AF_NO_SEARCH, not after LV_AF_TIMEOUT
        let tb = Instant::now();
        let _ = run_case(vec![lv_mf]).await; // the fake's own fixed cost per shot (file settling), no AF wait
        let base = tb.elapsed();
        let t1 = Instant::now();
        let (file4, cmds4) = run_case(vec![af(1)]).await;
        assert_eq!(file4.as_deref(), Some("C:\\DCIM\\100_0101\\IMGP0001.DNG"));
        assert_eq!(cmds4, vec![vec!["hold sws".to_string()], SHOT_RELEASE.map(String::from).to_vec()]);
        assert!(t1.elapsed() < base + Duration::from_secs(2), "{:?} vs base {base:?}", t1.elapsed());
    }
}
