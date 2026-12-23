//! Camera Control panel and Camera Presets (docs/sysparam.md "Camera Control settings", docs/kp-studio-api.md).
//! ISO, WB, Kelvin and file format: the setter (it sticks and the camera uses it at once). Metering, AF mode and
//! drive: the setter, then the camera's own push of the user data to the CC (control panel open and close), since
//! the CC keeps its own copy until then. EV compensation: EV button + rear dial (`Ctl::ev_to`), as the HDR job.
//! Only the ids in `WRITABLE` are ever written; each write goes through the journaled setter.
use std::collections::BTreeMap;
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

use axum::extract::{Path, State};
use axum::routing::{get, post};
use axum::{Json, Router, body::Bytes};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};

use crate::exposure::white_balance;
use crate::jobs::{Ctl, EV_COMP, EV_STEPS, ev_clicks, ev_code};
use crate::ptp::{Error, Result};

const DRIVE: u32 = 0x0;
const DRIVE_CONT: u32 = 0x1; // last continuous speed (1..3)
const DRIVE_TIMER: u32 = 0x2; // last self-timer (4, 5, 21)
const DRIVE_LAST: u32 = 0x13a; // follows 0x0 on every popup change
const WB: u32 = 0x32;
const KELVIN_K1: u32 = 0x55;
const ISO_AUTO: u32 = 0x69;
pub const ISO: u32 = 0x6a;
const ISO_SV: u32 = 0x2e; // Sv mode's own ISO, same Sv code (KP 2026-11-29: ISO 3200 -> 1000 in Sv changed only 0x2e, 72 -> 59)
const SV_MODE: u32 = 0x1_0000; // not a setting: read_raw puts 1 here when the camera is in Sv
const AF: u32 = 0xa0;
const FORMAT: u32 = 0xd2;
const RAW_FORMAT: u32 = 0xd7;
const METERING: u32 = 0xda;
pub const ISO_STEPS: u32 = 0x174; // Custom 1 "Sensitivity Steps": 0 = 1 EV, 1 = as EV steps (0x173)
/// The only settings this module writes (checked in QEMU, docs/sysparam.md).
pub const WRITABLE: [u32; 13] = [DRIVE, DRIVE_CONT, DRIVE_TIMER, DRIVE_LAST, WB, KELVIN_K1, ISO_AUTO, ISO, ISO_SV, AF, FORMAT, RAW_FORMAT, METERING];
const READ: [u32; 16] = [DRIVE, DRIVE_CONT, DRIVE_TIMER, DRIVE_LAST, WB, KELVIN_K1, ISO_AUTO, ISO, ISO_SV, AF, FORMAT, RAW_FORMAT, METERING, EV_COMP, EV_STEPS, ISO_STEPS];
/// Settings the CC keeps its own copy of: they need the push.
const PUSHED: [u32; 6] = [DRIVE, DRIVE_CONT, DRIVE_TIMER, DRIVE_LAST, AF, METERING];

/// Colour temperature per 0x55 code (main.bin 0x40da01a2, 89 u16): 100 K and mired steps merged.
const KELVIN: [u16; 89] = [
    2500, 2600, 2630, 2700, 2780, 2800, 2900, 2940, 3000, 3100, 3130, 3200, 3300, 3330, 3400, 3500, 3570, 3600, 3700, 3800, 3850,
    3900, 4000, 4100, 4170, 4200, 4300, 4400, 4500, 4550, 4600, 4700, 4800, 4900, 5000, 5100, 5200, 5300, 5400, 5500, 5560, 5600,
    5700, 5800, 5900, 6000, 6100, 6200, 6250, 6300, 6400, 6500, 6600, 6700, 6800, 6900, 7000, 7100, 7140, 7200, 7300, 7400, 7500,
    7600, 7700, 7800, 7900, 8000, 8100, 8200, 8300, 8330, 8400, 8500, 8600, 8700, 8800, 8900, 9000, 9100, 9200, 9300, 9400, 9500,
    9600, 9700, 9800, 9900, 10000,
];
/// WB codes of the camera's WB popup (labels from exposure::white_balance); 12 = Color Temperature K1.
const WB_CODES: [u8; 13] = [0, 17, 1, 2, 3, 4, 5, 6, 15, 7, 16, 9, 12];
const WB_KELVIN: u8 = 12;
const FORMATS: [(&str, u8, Option<u8>); 5] =
    [("JPEG", 0, None), ("PEF", 1, Some(0)), ("DNG", 1, Some(1)), ("PEF+JPEG", 2, Some(0)), ("DNG+JPEG", 2, Some(1))];
const METERINGS: [(&str, u8); 3] = [("Multi", 0), ("Center", 1), ("Spot", 2)];
const AFS: [(&str, u8); 3] = [("AF.S", 1), ("AF.C", 2), ("AF.A", 3)];
/// Drive codes of the drive popup; labels as exposure::drive_mode shows the CC's value.
const DRIVES: [(&str, u8); 6] = [("Single", 0), ("Cont H", 1), ("Cont M", 2), ("Cont L", 3), ("Timer 12s", 4), ("Timer 2s", 5)];

/// One camera state for the panel and for presets; None = unknown (read) or unchanged (write).
#[derive(Serialize, Deserialize, Default, Clone, PartialEq, Debug)]
#[serde(deny_unknown_fields)]
pub struct Values {
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub iso: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub wb: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub kelvin: Option<u16>,
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub ev: Option<f64>,
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub format: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub metering: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub af: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none", default)]
    pub drive: Option<String>,
}

type Raw = BTreeMap<u32, u8>;

fn label<T: Copy + PartialEq>(t: &[(&'static str, T)], v: T) -> Option<String> {
    t.iter().find(|e| e.1 == v).map(|e| e.0.to_string())
}

fn code<'a, T: Copy>(t: &[(&str, T)], what: &str, s: &str) -> std::result::Result<T, String> {
    t.iter().find(|e| e.0 == s).map(|e| e.1).ok_or_else(|| format!("{what}: one of {}, not {s:?}", t.iter().map(|e| e.0).collect::<Vec<_>>().join(", ")))
}

fn per_ev(raw: &Raw) -> i32 {
    if raw.get(&EV_STEPS) == Some(&1) { 3 } else { 2 }
}

/// ISO choices on the camera's current step (Sv code 32 = ISO 100, 8 per EV, up to ISO 819200 = 136).
pub fn iso_options(raw: &Raw) -> Vec<(String, u8)> {
    let per = if raw.get(&ISO_STEPS) == Some(&0) { 1 } else { per_ev(raw) };
    (0..=13 * per)
        .filter_map(|n| {
            let c = (32 + (n as f64 * 8.0 / per as f64).round() as i32) as u8;
            crate::exposure::iso(c, false).map(|s| (s, c))
        })
        .collect()
}

pub fn wb_options() -> Vec<(String, u8)> {
    WB_CODES.iter().map(|&c| (white_balance(c).unwrap_or("?").to_string(), c)).collect()
}

pub fn kelvin_options() -> Vec<u16> {
    KELVIN.iter().copied().filter(|k| k % 100 == 0).collect()
}

/// The panel's values from the settings (what the camera stores; the push makes the CC follow).
pub fn decode(raw: &Raw) -> Values {
    let g = |id| raw.get(&id).copied();
    let wb = g(WB).and_then(white_balance);
    Values {
        iso: match (g(ISO_AUTO), g(ISO)) {
            _ if g(SV_MODE) == Some(1) => g(ISO_SV).and_then(|c| crate::exposure::iso(c, false)),
            (Some(1), _) => Some("AUTO".into()),
            (Some(0), Some(c)) => crate::exposure::iso(c, false),
            _ => None,
        },
        wb: wb.map(Into::into),
        kelvin: g(KELVIN_K1).filter(|_| g(WB) == Some(WB_KELVIN)).and_then(|c| KELVIN.get(c as usize).copied()),
        ev: g(EV_COMP).and_then(|c| ev_clicks(c, per_ev(raw))).map(|n| (n as f64 / per_ev(raw) as f64 * 10.0).round() / 10.0),
        format: match (g(FORMAT), g(RAW_FORMAT)) {
            (Some(0), _) => Some("JPEG".into()),
            (Some(f), Some(r)) => FORMATS.iter().find(|e| e.1 == f && e.2 == Some(r)).map(|e| e.0.into()),
            _ => None,
        },
        metering: g(METERING).and_then(|v| label(&METERINGS, v)),
        af: g(AF).and_then(|v| label(&AFS, v)),
        drive: g(DRIVE).and_then(|v| label(&DRIVES, v)),
    }
}

/// What applying `want` to a camera in state `raw` does.
#[derive(Debug, PartialEq, Default)]
pub struct Plan {
    /// Setter writes, in order; every id is in WRITABLE.
    pub writes: Vec<(u32, u8)>,
    /// EV steps from 0 to dial to (EV button + rear dial), and the step size (1/3 or 1/2 EV).
    pub ev: Option<(i32, i32)>,
    /// The control-panel push is needed (a PUSHED setting changes).
    pub push: bool,
}

pub fn plan(raw: &Raw, want: &Values) -> std::result::Result<Plan, String> {
    let mut w: Vec<(u32, u8)> = Vec::new();
    if let Some(iso) = &want.iso {
        let sv = raw.get(&SV_MODE) == Some(&1);
        if iso == "AUTO" && sv {
            // Sv has no ISO AUTO: an undo snapshot or preset from P/Av leaves Sv's ISO as it is instead of failing
            // (a failed undo is pushed back and would stay stuck); the panel does not offer AUTO in Sv
        } else if iso == "AUTO" {
            w.push((ISO_AUTO, 1));
        } else {
            let opts = iso_options(raw);
            let c = code(&opts.iter().map(|(s, c)| (s.as_str(), *c)).collect::<Vec<_>>(), "iso (AUTO or on the camera's ISO step)", iso)?;
            w.extend(if sv { vec![(ISO_SV, c)] } else { vec![(ISO_AUTO, 0), (ISO, c)] });
        }
    }
    if let Some(wb) = &want.wb {
        let opts = wb_options();
        w.push((WB, code(&opts.iter().map(|(s, c)| (s.as_str(), *c)).collect::<Vec<_>>(), "wb", wb)?));
    }
    if let Some(k) = want.kelvin {
        if !kelvin_options().contains(&k) {
            return Err(format!("kelvin: 2500..10000 in 100 K steps, not {k}"));
        }
        let wb = w.iter().rev().find(|e| e.0 == WB).map(|e| e.1).or(raw.get(&WB).copied());
        if wb != Some(WB_KELVIN) {
            return Err("kelvin: only with wb \"Color K1\"".into());
        }
        w.push((KELVIN_K1, KELVIN.iter().position(|&x| x == k).unwrap() as u8));
    }
    if let Some(f) = &want.format {
        let (_, fmt, rawf) = FORMATS.iter().find(|e| e.0 == f).ok_or_else(|| format!("format: one of JPEG, PEF, DNG, PEF+JPEG, DNG+JPEG, not {f:?}"))?;
        w.push((FORMAT, *fmt));
        if let Some(r) = rawf {
            w.push((RAW_FORMAT, *r));
        }
    }
    if let Some(m) = &want.metering {
        w.push((METERING, code(&METERINGS, "metering", m)?));
    }
    if let Some(a) = &want.af {
        w.push((AF, code(&AFS, "af", a)?));
    }
    if let Some(d) = &want.drive {
        let c = code(&DRIVES, "drive", d)?;
        w.extend([(DRIVE, c), (DRIVE_LAST, c)]);
        match c {
            1..=3 => w.push((DRIVE_CONT, c)),
            4 | 5 => w.push((DRIVE_TIMER, c)),
            _ => {}
        }
    }
    let ev = match want.ev {
        None => None,
        Some(e) => {
            let per = per_ev(raw);
            let n = e * per as f64;
            if (n - n.round()).abs() > 0.15 || n.round().abs() > 5.0 * per as f64 { // 0.15: 1/3 steps shown as .3 and .7
                return Err(format!("ev: a multiple of the camera's 1/{per} EV step within +-5 EV, not {e}"));
            }
            let t = n.round() as i32;
            (raw.get(&EV_COMP).copied() != Some(ev_code(t, per))).then_some((t, per))
        }
    };
    w.retain(|(id, v)| raw.get(id) != Some(v));
    debug_assert!(w.iter().all(|(id, _)| WRITABLE.contains(id)));
    let push = w.iter().any(|(id, _)| PUSHED.contains(id));
    Ok(Plan { writes: w, ev, push })
}

/// Snapshots taken before each apply (most recent last), for undo.
static UNDO: Mutex<Vec<Values>> = Mutex::new(Vec::new());

async fn read_raw(ctl: &Ctl) -> Result<Raw> {
    let mut raw = ctl.hub.run(|c| READ.iter().map(|&id| c.setting_get(id).map(|v| (id, v))).collect::<Result<Raw>>()).await?;
    if !ctl.hub.demo {
        let sv = ctl.hub.run(|c| c.exposure()).await?.mode.as_deref() == Some("Sv");
        raw.insert(SV_MODE, sv as u8);
    }
    Ok(raw)
}

/// The camera's push of the user data to the CC: open and close the control panel (INFO on the status screen,
/// GUI 1 -> 28 -> 1). A key can be lost while the camera wakes, so each step is checked and retried.
async fn push(ctl: &Ctl) -> Result<()> {
    for want in [28, 1] {
        let mut mode = 0;
        for _ in 0..3 {
            ctl.hub.run(|c| c.cmd(&["press info 300".into(), "sleep 1700".into()])).await?;
            mode = ctl.hub.run(|c| c.gui_mode()).await?;
            if mode == want {
                break;
            }
        }
        if mode != want {
            return Err(Error::Ptp(format!("camera: the control panel push stopped at GUI mode {mode} (wanted {want}); press INFO twice on the camera")));
        }
    }
    Ok(())
}

async fn apply(ctl: &Arc<Ctl>, want: &Values, snapshot: bool) -> Result<Values> {
    let _one = ctl.shot.lock().await; // the panel's keys and a shot must not interleave
    apply_locked(ctl, want, snapshot).await
}

/// `apply` with `ctl.shot` already held.
async fn apply_locked(ctl: &Arc<Ctl>, want: &Values, snapshot: bool) -> Result<Values> {
    if ctl.list().iter().any(|j| j.state == "running") {
        return Err(Error::Conflict("camera: a job is running".into()));
    }
    let raw = read_raw(ctl).await?;
    let p = plan(&raw, want).map_err(|e| Error::Refused(format!("camera: {e}")))?;
    let real = !ctl.hub.demo;
    if p.push && real && ctl.hub.run(|c| c.gui_mode()).await? != 1 {
        return Err(Error::Refused("camera: metering, AF mode and drive change on the status screen only (leave live view and menus)".into()));
    }
    if p.ev.is_some() && matches!(ctl.hub.run(|c| c.exposure()).await?.mode.as_deref(), Some("M" | "B")) {
        return Err(Error::Refused("camera: EV compensation in P, Sv, Tv, Av and TAv, not M or B (the EV button sets the aperture there)".into()));
    }
    if p.writes.is_empty() && p.ev.is_none() {
        return Ok(decode(&raw));
    }
    if snapshot {
        let mut u = UNDO.lock().unwrap();
        u.push(decode(&raw));
        let n = u.len();
        u.drain(..n.saturating_sub(20));
    }
    for &(id, v) in &p.writes {
        ctl.hub.run(move |c| c.setting_set(id, v as u32)).await?;
    }
    if let Some((t, per)) = p.ev {
        ctl.ev_to(t, per).await?;
    }
    if p.push && real {
        push(ctl).await?;
        // the CC's drive (ModeInformationService) must now match; its metering and AF bytes as exposure.rs decodes
        // them did not follow the shots' Exif in QEMU, so those two are checked by Exif only (docs/sysparam.md)
        let (cc, store) = (ctl.hub.run(|c| c.exposure()).await?.drive, decode(&read_raw(ctl).await?).drive);
        if cc.is_some() && store.is_some() && cc != store {
            return Err(Error::Ptp(format!("camera: drive is {store:?} in the settings but {cc:?} in the camera after the push")));
        }
    }
    let now = read_raw(ctl).await?;
    if let Some((id, v)) = p.writes.iter().find(|(id, v)| now.get(id) != Some(v)) {
        return Err(Error::Ptp(format!("camera: setting {id:#x} reads {:?} after writing {v}", now.get(id))));
    }
    Ok(decode(&now))
}

fn presets_dir(ctl: &Ctl) -> PathBuf {
    ctl.root.join("ext/camera-presets")
}

fn preset_name(n: &str) -> Result<&str> {
    let ok = !n.is_empty() && n.len() <= 40 && n.chars().all(|c| c.is_ascii_alphanumeric() || " _-".contains(c)) && !n.starts_with(' ');
    ok.then_some(n).ok_or_else(|| Error::Refused("preset name: 1..40 of A-Z a-z 0-9 space _ -".into()))
}

fn presets(ctl: &Ctl) -> BTreeMap<String, Values> {
    let mut m = BTreeMap::new();
    for e in std::fs::read_dir(presets_dir(ctl)).into_iter().flatten().flatten() {
        let p = e.path();
        if let (Some("json"), Some(n)) = (p.extension().and_then(|x| x.to_str()), p.file_stem().and_then(|x| x.to_str())) {
            if let Some(v) = std::fs::read(&p).ok().and_then(|b| serde_json::from_slice(&b).ok()) {
                m.insert(n.to_string(), v);
            }
        }
    }
    m
}

fn options(raw: &Raw) -> Value {
    let names = |t: &[(&'static str, u8)]| t.iter().map(|e| e.0).collect::<Vec<&str>>();
    let per = per_ev(raw);
    json!({
        "iso": std::iter::once("AUTO".to_string()).filter(|_| raw.get(&SV_MODE) != Some(&1)).chain(iso_options(raw).into_iter().map(|e| e.0)).collect::<Vec<_>>(),
        "wb": wb_options().into_iter().map(|e| e.0).collect::<Vec<_>>(),
        "kelvin": kelvin_options(),
        "ev": (-5 * per..=5 * per).map(|n| (n as f64 / per as f64 * 10.0).round() / 10.0).collect::<Vec<_>>(),
        "format": FORMATS.iter().map(|e| e.0).collect::<Vec<_>>(),
        "metering": names(&METERINGS),
        "af": names(&AFS),
        "drive": names(&DRIVES),
    })
}

async fn get_camera(State(ctl): State<Arc<Ctl>>) -> Result<Json<Value>> {
    let raw = read_raw(&ctl).await?;
    let undo = UNDO.lock().unwrap().len();
    Ok(Json(json!({"ok": true, "values": decode(&raw), "options": options(&raw), "undo": undo,
        "readonly": {"lv_exposure_sim": "fw 1.31 has no exposure-simulation setting (Live View menu: grid, level, histogram, highlight alert, flicker)"}})))
}

fn values(b: &[u8]) -> Result<Values> {
    serde_json::from_slice(b).map_err(|e| Error::Refused(format!("camera: bad values: {e}")))
}

/// Runs `f` as its own task, as `/api/shoot` does: a page reload mid-push would otherwise stop the control-panel push
/// after the first INFO press (the camera left on the panel) or lose the undo snapshot already popped.
async fn own_task<T: Send + 'static>(f: impl std::future::Future<Output = Result<T>> + Send + 'static) -> Result<T> {
    tokio::spawn(f).await.map_err(|e| Error::Ptp(format!("camera task: {e}")))?
}

async fn post_camera(State(ctl): State<Arc<Ctl>>, b: Bytes) -> Result<Json<Value>> {
    let want = values(&b)?;
    let v = own_task(async move { apply(&ctl, &want, true).await }).await?;
    Ok(Json(json!({"ok": true, "values": v, "undo": UNDO.lock().unwrap().len()})))
}

async fn undo(State(ctl): State<Arc<Ctl>>) -> Result<Json<Value>> {
    own_task(undo_task(ctl)).await
}

async fn undo_task(ctl: Arc<Ctl>) -> Result<Json<Value>> {
    let _one = ctl.shot.lock().await; // before the pop: two undos never take the same snapshot
    let Some(prev) = UNDO.lock().unwrap().pop() else {
        return Err(Error::Refused("camera: nothing to undo".into()));
    };
    match apply_locked(&ctl, &prev, false).await {
        Ok(v) => Ok(Json(json!({"ok": true, "values": v, "undo": UNDO.lock().unwrap().len()}))),
        Err(e) => {
            UNDO.lock().unwrap().push(prev); // still the newest: every snapshot push holds ctl.shot
            Err(e)
        }
    }
}

async fn get_presets(State(ctl): State<Arc<Ctl>>) -> Json<Value> {
    Json(json!({"ok": true, "presets": presets(&ctl)}))
}

/// Save `values`, or the camera's current values when the body is empty or `{}`.
async fn save_preset(State(ctl): State<Arc<Ctl>>, Path(name): Path<String>, b: Bytes) -> Result<Json<Value>> {
    let name = preset_name(&name)?;
    let v = if b.iter().all(|c| c.is_ascii_whitespace()) { Values::default() } else { values(&b)? };
    let v = if v == Values::default() { decode(&read_raw(&ctl).await?) } else { v };
    let dir = presets_dir(&ctl);
    let (file, tmp) = (dir.join(format!("{name}.json")), dir.join(format!("{name}.json.tmp")));
    // temp + rename: a crash or a full disk never leaves half a preset (presets() skips the .tmp)
    std::fs::create_dir_all(&dir)
        .and_then(|_| std::fs::write(&tmp, serde_json::to_vec_pretty(&v).unwrap()))
        .and_then(|_| std::fs::rename(&tmp, &file))
        .inspect_err(|_| {
            let _ = std::fs::remove_file(&tmp);
        })
        .map_err(|e| Error::Refused(format!("preset: cannot write {}: {e}", dir.display())))?;
    Ok(Json(json!({"ok": true, "name": name, "values": v})))
}

async fn load_preset(State(ctl): State<Arc<Ctl>>, Path(name): Path<String>) -> Result<Json<Value>> {
    let want = presets(&ctl).remove(preset_name(&name)?).ok_or_else(|| Error::Refused(format!("preset: no {name:?}")))?;
    let v = own_task(async move { apply(&ctl, &want, true).await }).await?;
    Ok(Json(json!({"ok": true, "values": v, "undo": UNDO.lock().unwrap().len()})))
}

pub fn router(ctl: Arc<Ctl>) -> Router {
    Router::new()
        .route("/api/camera", get(get_camera).post(post_camera))
        .route("/api/camera/undo", post(undo))
        .route("/api/camera/presets", get(get_presets))
        .route("/api/camera/presets/{name}", post(save_preset))
        .route("/api/camera/presets/{name}/load", post(load_preset))
        .with_state(ctl)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cam() -> Raw {
        // a fresh QEMU camera: ISO AUTO, AWB, 5000 K, 0 EV on 1/3 steps, 1 EV ISO steps, JPEG/PEF, Multi, AF.S, Single
        [(DRIVE, 0), (DRIVE_CONT, 1), (DRIVE_TIMER, 4), (DRIVE_LAST, 0), (WB, 0), (KELVIN_K1, 34), (ISO_AUTO, 1), (ISO, 32), (AF, 1),
         (FORMAT, 0), (RAW_FORMAT, 0), (METERING, 0), (EV_COMP, 64), (EV_STEPS, 1), (ISO_STEPS, 0)]
            .into_iter()
            .collect()
    }

    #[test]
    fn encodings() {
        let r = cam();
        let v = decode(&r);
        assert_eq!(v.iso.as_deref(), Some("AUTO"));
        assert_eq!((v.wb.as_deref(), v.kelvin, v.ev), (Some("AWB"), None, Some(0.0))); // Kelvin only with Color K1
        assert_eq!((v.format.as_deref(), v.metering.as_deref(), v.af.as_deref(), v.drive.as_deref()), (Some("JPEG"), Some("Multi"), Some("AF.S"), Some("Single")));
        // seen in QEMU: ISO 800 = 56, 5200 K = 36, 9600 K = 84, Cont M = 2, AF.A = 3, Center = 1, DNG = (1, 1)
        let mut r2 = r.clone();
        r2.extend([(ISO_AUTO, 0), (ISO, 56), (WB, 12), (KELVIN_K1, 84), (DRIVE, 2), (AF, 3), (METERING, 1), (FORMAT, 1), (RAW_FORMAT, 1), (EV_COMP, 56)]);
        let v = decode(&r2);
        assert_eq!((v.iso.as_deref(), v.kelvin, v.ev), (Some("800"), Some(9600), Some(1.0)));
        assert_eq!((v.format.as_deref(), v.metering.as_deref(), v.af.as_deref(), v.drive.as_deref()), (Some("DNG"), Some("Center"), Some("AF.A"), Some("Cont M")));
        r2.insert(DRIVE, 19); // interval: not a panel choice, shown as unknown
        assert_eq!(decode(&r2).drive, None);
        // ISO steps: 1 EV (0x174 = 0) = 14 values 100..819200; 1/3 EV = 40
        assert_eq!(iso_options(&r).iter().map(|e| e.1).take(4).collect::<Vec<_>>(), [32, 40, 48, 56]);
        assert_eq!(iso_options(&r).last().unwrap().0, "819200");
        r2.insert(ISO_STEPS, 1);
        assert_eq!(iso_options(&r2).len(), 40);
        assert_eq!(KELVIN[34], 5000);
        assert_eq!(kelvin_options().len(), 76);
    }

    #[test]
    fn plans() {
        let r = cam();
        let v = |s: &str| serde_json::from_str::<Values>(s).unwrap();
        // ISO and WB: setter only, no push
        assert_eq!(plan(&r, &v(r#"{"iso":"400","wb":"Cloudy"}"#)).unwrap(), Plan { writes: vec![(ISO_AUTO, 0), (ISO, 48), (WB, 3)], ev: None, push: false });
        // unchanged values write nothing
        assert_eq!(plan(&r, &decode(&r)).unwrap(), Plan::default());
        // Kelvin only with Color K1, set in the same request or already
        assert!(plan(&r, &v(r#"{"kelvin":5200}"#)).is_err());
        assert_eq!(plan(&r, &v(r#"{"wb":"Color K1","kelvin":5200}"#)).unwrap().writes, vec![(WB, 12), (KELVIN_K1, 36)]);
        assert!(plan(&r, &v(r#"{"wb":"Color K1","kelvin":2630}"#)).is_err()); // a mired step
        // format: JPEG keeps the RAW type
        assert_eq!(plan(&r, &v(r#"{"format":"DNG+JPEG"}"#)).unwrap().writes, vec![(FORMAT, 2), (RAW_FORMAT, 1)]);
        // metering, AF, drive: pushed; drive writes 0x0, 0x13a and the remembered speed
        let p = plan(&r, &v(r#"{"metering":"Spot","af":"AF.C","drive":"Cont L"}"#)).unwrap();
        assert_eq!(p.writes, vec![(METERING, 2), (AF, 2), (DRIVE, 3), (DRIVE_LAST, 3), (DRIVE_CONT, 3)]);
        assert!(p.push);
        assert_eq!(plan(&r, &v(r#"{"drive":"Timer 2s"}"#)).unwrap().writes, vec![(DRIVE, 5), (DRIVE_LAST, 5), (DRIVE_TIMER, 5)]);
        // EV: whole steps within +-5 EV, by the dial
        assert_eq!(plan(&r, &v(r#"{"ev":-0.7}"#)).unwrap(), Plan { writes: vec![], ev: Some((-2, 3)), push: false });
        assert!(plan(&r, &v(r#"{"ev":0.5}"#)).is_err());
        assert!(plan(&r, &v(r#"{"ev":5.3}"#)).is_err());
        assert!(plan(&r, &v(r#"{"drive":"Interval"}"#)).is_err());
        let mut sv = r.clone();
        sv.extend([(SV_MODE, 1), (ISO_SV, 72)]);
        assert_eq!(decode(&sv).iso.as_deref(), Some("3200"));
        assert_eq!(plan(&sv, &v(r#"{"iso":"400"}"#)).unwrap().writes, vec![(ISO_SV, 48)]);
        assert_eq!(plan(&sv, &v(r#"{"iso":"AUTO","wb":"Cloudy"}"#)).unwrap().writes, vec![(WB, 3)]); // AUTO skipped in Sv
        assert!(serde_json::from_str::<Values>(r#"{"shutter":"1/125"}"#).is_err());
        // every write is in the verified list
        let all = plan(&r, &v(r#"{"iso":"100","wb":"Color K1","kelvin":3000,"format":"PEF","metering":"Center","af":"AF.A","drive":"Timer 12s"}"#)).unwrap();
        assert!(all.writes.iter().all(|(id, _)| WRITABLE.contains(id)));
    }

    #[test]
    fn undo_restores() {
        // applying the snapshot taken before a change plans exactly the old values back
        let before = cam();
        let mut after = before.clone();
        for (id, v) in plan(&before, &serde_json::from_str(r#"{"iso":"1600","drive":"Cont H","format":"PEF+JPEG"}"#).unwrap()).unwrap().writes {
            after.insert(id, v);
        }
        let back = plan(&after, &decode(&before)).unwrap();
        for (id, v) in &back.writes {
            after.insert(*id, *v);
        }
        assert!(back.push);
        assert_eq!(decode(&after), decode(&before));
        assert_eq!(after.get(&ISO), Some(&64)); // the manual ISO code stays; AUTO is back on
    }

    #[tokio::test(flavor = "multi_thread")]
    async fn concurrent_undos_take_one_snapshot_each() {
        let root = PathBuf::from(crate::ROOT);
        let (hub, jobs) = crate::worker::Hub::new(true, "demo");
        let ctl = Ctl::new(hub.clone(), root.clone(), crate::session::Sessions::open(PathBuf::from("/nonexistent")));
        std::thread::spawn(move || {
            crate::worker::run(hub, jobs, move || Ok(Box::new(crate::demo::Demo::new(&root)) as Box<dyn crate::worker::Cam>))
        });
        tokio::time::sleep(std::time::Duration::from_millis(500)).await;
        UNDO.lock().unwrap().clear(); // the only test that touches the undo stack
        let iso = |s: &str| serde_json::from_str::<Values>(&format!(r#"{{"iso":"{s}"}}"#)).unwrap();
        let first = decode(&read_raw(&ctl).await.unwrap()).iso;
        apply(&ctl, &iso("400"), true).await.unwrap();
        apply(&ctl, &iso("1600"), true).await.unwrap();
        assert_eq!(UNDO.lock().unwrap().len(), 2);
        let (a, b) = tokio::join!(undo(State(ctl.clone())), undo(State(ctl.clone())));
        assert!(a.is_ok() && b.is_ok());
        assert_eq!(decode(&read_raw(&ctl).await.unwrap()).iso, first, "both snapshots applied, newest first");
        assert!(UNDO.lock().unwrap().is_empty());
        assert!(undo(State(ctl.clone())).await.is_err(), "nothing to undo");
    }

    #[test]
    fn names() {
        assert!(preset_name("Studio flash 1").is_ok());
        for bad in ["", "../x", "a/b", " x", &"x".repeat(41)] {
            assert!(preset_name(bad).is_err(), "{bad}");
        }
    }
}
