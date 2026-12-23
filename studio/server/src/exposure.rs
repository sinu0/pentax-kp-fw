//! Exposure and battery as the camera shows them, read from the firmware's information services
//! with KPHB_PEEK (fw 1.31; addresses and encodings in docs/usb-live.md, "Exposure and battery").
use serde::Serialize;
use serde_json::Value;

use crate::ptp::Result;

/// CameraInformationServiceFactory, a static object: +0x10 ModeInformationService,
/// +0x14 AeInformationService, +0x1c BatteryCheckInformationService, +0x20 AutoHorizontalInformationService,
/// +0x48 ShakeReductionInformationService.
const REGISTRY: u32 = 0x4104_9d84;
const REGISTRY_VT: u32 = 0x40e2_af58;
/// UserDataServiceFactory: *(+4) is 0 until the settings services are built.
const SETTING_FACTORY: u32 = 0x4105_c808;
/// The user mode in use (0..6; menu slot = [0,0,2,3,4,5,6][um], um > 6 reads slot 0, see read()).
const USER_MODE: u32 = 0x4100_fe9c;
/// The settings store all 6 UserDataService instances share; their own copies (svc + 0x18) lag it (docs/sysparam.md).
/// + slot * 0x70e + 0x97a + id = u8 user setting (0..0x1ad).
const SETTING_STORE: u32 = 0x4108_44ac;
const SETTING_UM_STRIDE: u32 = 0x70e;
const SETTING_TABLE_OFF: u32 = 0x97a;
const SETTING_PEEK_LEN: usize = 0x1ae; // all user settings 0..0x1ad in one 430-byte KPHB_PEEK
/// (offset in the registry, vtable, offset of the two buffer pointers in the service, data bytes)
const STATE: (u32, u32, usize, usize) = (0x08, 0x40e2_00fc, 4, 6);
const MODE: (u32, u32, usize, usize) = (0x10, 0x40e1_cbd0, 0xc, 0x28);
const AE: (u32, u32, usize, usize) = (0x14, 0x40e1_67b4, 0xc, 0x40);
const BATT: (u32, u32, usize, usize) = (0x1c, 0x40e2_a464, 4, 2);
const HORIZ: (u32, u32, usize, usize) = (0x20, 0x40e2_ba0c, 8, 0x12);
const SR: (u32, u32, usize, usize) = (0x48, 0x40e2_c224, 8, 0x20);
/// ReleaseServiceFactory (`FUN_403676f4`): *(+4) = ReleaseService* (vt `0x40e0_7d40`),
/// bytes +0x38..+0x3d checked by `FUN_40355a88` (release permission gate).
const REL_FACTORY: u32 = 0x4105_43ac;
const REL_VT: u32 = 0x40e0_7d40;
/// ContrastAfServiceFactory package (`FUN_405728ac`): *(+4) = ContrastAfService* (vt `0x40e0_e970`);
/// +0x154 = the last live-view contrast-AF result (`FUN_405c7c60`): 0 while a search runs, 1 in focus, 2 not.
const CAF_PKG: u32 = 0x4104_b548;
const CAF_VT: u32 = 0x40e0_e970;
const CAF_RESULT: u32 = 0x154;
/// The per-user-mode setting that turns ISO AUTO on in P, Tv, Av, AUTO (`FUN_4070d728`).
pub const ISO_AUTO_SETTING: u32 = 0x69;

/// Firmware shutter-readiness state read directly from `StateInformationService` and `ReleaseService`
/// via `KPHB_PEEK` (fw 1.31). Mirrors the release gate in `ReleaseCheckService` (`FUN_4045eb5c`)
/// and `ReleaseService` (`FUN_40355a88`).
#[derive(Clone, Copy, Default, PartialEq, Eq, Debug)]
pub struct ShotReadiness {
    /// `StateInformationService` id 0x04 (`byte[0] & 0x80`): CC PowerHold ON (`cc_ctrl+0x173 != 0`).
    pub ph_on: bool,
    /// `StateInformationService` id 0x02 (`byte[0] & 0x20`): AF/focus-lock active.
    pub af_ok: bool,
    /// `StateInformationService` id 0x11 (`byte[2] & 0x40`): CC IPC busy flag waited to clear by `FUN_40460724`.
    pub busy_11: bool,
    /// `StateInformationService` id 0x21 (`byte[4] & 0x80`): CC release-inhibit (1 while PH off, post-wake
    /// init `cc_ctrl+0x1a7 == 1`, AF focus-priority not locked `AfService+0xfd == 0`, or SR/lens busy).
    pub cc_inhibit: bool,
    /// `StateInformationService` id 0x26 (`byte[5] & 0x40`): LV / DC AF access mode (`SendAfAccessReq`).
    pub lv_af: bool,
    /// `ReleaseService` +0x38: active release sequence (0 = idle).
    pub rel_busy: u8,
    /// `ReleaseService` +0x39/+0x3a/+0x3b: CaptureProcess / readout / command ready flags.
    pub rel_ready: [bool; 3],
    /// `ReleaseService` +0x3c: re-entry permit.
    pub rel_reenter: bool,
    /// `ContrastAfService` +0x154: 0 = search running (reset on the half press), 1 = in focus, 2 = out of focus;
    /// keeps the last result between half presses. None when the service is not found.
    pub caf_result: Option<u8>,
}

impl ShotReadiness {
    /// Mirrors `FUN_40355a88(ReleaseService, 0)`: all three ready flags set and not mid-sequence.
    pub fn rel_ok(&self) -> bool {
        self.rel_ready[0] && self.rel_ready[1] && self.rel_ready[2] && (self.rel_busy == 0 || self.rel_reenter)
    }

    /// True when the firmware's wake, CC release-inhibit (in OVF), and `ReleaseService` gates all allow release.
    pub fn is_ready(&self) -> bool {
        self.ph_on && !self.busy_11 && (self.lv_af || !self.cc_inhibit) && self.rel_ok()
    }
}

/// Read `StateInformationService` and `ReleaseService` readiness flags.
/// Returns `Ok(None)` when the pointers or vtables do not match fw 1.31.
pub fn read_readiness(mut peek: impl FnMut(u32, usize) -> Result<Vec<u8>>) -> Result<Option<ShotReadiness>> {
    let reg = peek(REGISTRY, 0x0c)?;
    if word(&reg, 0) != REGISTRY_VT {
        return Ok(None);
    }
    let (slot, vt, bufs, len) = STATE;
    let svc = word(&reg, slot as usize);
    if !ram(svc) {
        return Ok(None);
    }
    let h = peek(svc, bufs + 12)?;
    let idx = word(&h, bufs + 8);
    let buf = word(&h, bufs + 4 * (if idx & 0x8000 != 0 { !idx & 1 } else { idx & 1 }) as usize);
    if word(&h, 0) != vt || !ram(buf) {
        return Ok(None);
    }
    let st = peek(buf + 4, len)?;
    if st.len() < len {
        return Ok(None);
    }

    let rf = peek(REL_FACTORY + 4, 4)?;
    let rel_svc = word(&rf, 0);
    if !ram(rel_svc) {
        return Ok(None);
    }
    let rel_hdr = peek(rel_svc, 4)?;
    if word(&rel_hdr, 0) != REL_VT {
        return Ok(None);
    }
    let rel = peek(rel_svc + 0x38, 5)?;
    if rel.len() < 5 {
        return Ok(None);
    }

    let caf = word(&peek(CAF_PKG + 4, 4)?, 0);
    let caf_result = if ram(caf) && word(&peek(caf, 4)?, 0) == CAF_VT { peek(caf + CAF_RESULT, 1)?.first().copied() } else { None };

    Ok(Some(ShotReadiness {
        ph_on: st[0] & 0x80 != 0,
        af_ok: st[0] & 0x20 != 0,
        busy_11: st[2] & 0x40 != 0,
        cc_inhibit: st[4] & 0x80 != 0,
        lv_af: st[5] & 0x40 != 0,
        rel_busy: rel[0],
        rel_ready: [rel[1] != 0, rel[2] != 0, rel[3] != 0],
        rel_reenter: rel[4] != 0,
        caf_result,
    }))
}

// HttpRequestSpec's tables (1/2 and 1/3 EV steps merged; the codes never clash), shutter strings as the LCD shows them.
const TV: &[(u8, &str)] = &[(28, "30\""), (31, "25\""), (32, "20\""), (33, "20\""), (36, "15\""), (39, "13\""), (40, "10\""), (41, "10\""), (44, "8\""), (47, "6\""), (48, "6\""), (49, "5\""), (52, "4\""), (55, "3\""), (56, "3\""), (57, "2.5\""), (60, "2\""), (63, "1.6\""), (64, "1.5\""), (65, "1.3\""), (68, "1\""), (71, "0.8\""), (72, "0.7\""), (73, "0.6\""), (76, "0.5\""), (79, "0.4\""), (80, "0.3\""), (81, "0.3\""), (84, "1/4"), (87, "1/5"), (88, "1/6"), (89, "1/6"), (92, "1/8"), (95, "1/10"), (96, "1/10"), (97, "1/13"), (100, "1/15"), (103, "1/20"), (104, "1/20"), (105, "1/25"), (108, "1/30"), (111, "1/40"), (112, "1/45"), (113, "1/50"), (116, "1/60"), (119, "1/80"), (120, "1/90"), (121, "1/100"), (124, "1/125"), (127, "1/160"), (128, "1/180"), (129, "1/200"), (132, "1/250"), (135, "1/320"), (136, "1/350"), (137, "1/400"), (140, "1/500"), (143, "1/640"), (144, "1/750"), (145, "1/800"), (148, "1/1000"), (151, "1/1250"), (152, "1/1500"), (153, "1/1600"), (156, "1/2000"), (159, "1/2500"), (160, "1/3000"), (161, "1/3200"), (164, "1/4000"), (167, "1/5000"), (168, "1/6000"), (169, "1/6400"), (172, "1/8000"), (175, "1/10000"), (176, "1/12000"), (177, "1/12800"), (180, "1/16000"), (184, "1/24000")];
const AV: &[(u8, &str)] = &[(68, "1.0"), (71, "1.1"), (72, "1.2"), (73, "1.3"), (76, "1.4"), (79, "1.6"), (80, "1.7"), (81, "1.8"), (84, "2.0"), (87, "2.2"), (88, "2.4"), (89, "2.5"), (92, "2.8"), (95, "3.2"), (96, "3.5"), (97, "3.5"), (100, "4.0"), (103, "4.5"), (104, "4.5"), (105, "5.0"), (108, "5.6"), (111, "6.3"), (112, "6.7"), (113, "7.1"), (116, "8.0"), (119, "9.0"), (120, "9.5"), (121, "10"), (124, "11"), (127, "13"), (128, "13"), (129, "14"), (132, "16"), (135, "18"), (136, "19"), (137, "20"), (140, "22"), (143, "25"), (144, "27"), (145, "29"), (148, "32"), (151, "36"), (152, "38"), (153, "40"), (156, "45"), (159, "51"), (160, "54"), (161, "57"), (164, "64"), (167, "72"), (168, "76"), (169, "81"), (172, "90")];
const SV: &[(u8, &str)] = &[(32, "100"), (35, "125"), (36, "140"), (37, "160"), (40, "200"), (43, "250"), (44, "280"), (45, "320"), (48, "400"), (51, "500"), (52, "560"), (53, "640"), (56, "800"), (59, "1000"), (60, "1100"), (61, "1250"), (64, "1600"), (67, "2000"), (68, "2200"), (69, "2500"), (72, "3200"), (75, "4000"), (76, "4500"), (77, "5000"), (80, "6400"), (83, "8000"), (84, "9000"), (85, "10000"), (88, "12800"), (91, "16000"), (92, "18000"), (93, "20000"), (96, "25600"), (99, "32000"), (100, "36000"), (101, "40000"), (104, "51200"), (107, "64000"), (108, "72000"), (109, "80000"), (112, "102400"), (115, "128000"), (116, "144000"), (117, "160000"), (120, "204800"), (123, "256000"), (124, "288000"), (125, "320000"), (128, "409600"), (131, "512000"), (132, "576000"), (133, "640000"), (136, "819200")];

#[derive(Serialize, Clone, Default, PartialEq, Debug)]
pub struct Exposure {
    pub mode: Option<String>,
    pub shutter: Option<String>,
    pub aperture: Option<String>,
    pub iso: Option<String>,
    pub ev: Option<String>,
    /// Percent (Pentax's own Wi-Fi mapping of the icon level), "DC" on the AC adapter, null when unknown.
    pub battery: Option<Value>,
    /// Orientation from AutoHorizontalInformationService id 1 (1=landscape, 2=upside-down, 3=CW, 4=CCW).
    pub orient: Option<u8>,
    /// Electronic level roll and pitch (signed degrees from AutoHorizontalInformationService ids 3 & 4).
    pub roll: Option<i8>,
    pub pitch: Option<i8>,
    /// Camera HUD settings read directly from Mode/SR/SettingData services (zero KPHB_CMD sleep).
    pub custom_image: Option<String>,
    pub wb: Option<String>,
    pub metering: Option<String>,
    pub drive: Option<String>,
    pub format: Option<String>,
    pub af_mode: Option<String>,
    pub af_area: Option<String>,
    pub sr: Option<bool>,
}

/// The current data of each service, None when its pointer or vtable is not the expected one.
#[derive(Default, Debug)]
pub struct Raw {
    pub ae: Option<Vec<u8>>,
    pub mode: Option<Vec<u8>>,
    pub batt: Option<Vec<u8>>,
    pub horiz: Option<Vec<u8>>,
    pub sr: Option<Vec<u8>>,
    /// Slice from the settings store: the active user-mode block starting at +0x97a (user settings 0..0x1ad).
    pub settings: Option<Vec<u8>>,
}

fn ram(a: u32) -> bool {
    (0x4000_0000..0x8000_0000).contains(&a)
}

fn word(b: &[u8], o: usize) -> u32 {
    b.get(o..o + 4).map_or(0, |w| u32::from_le_bytes(w.try_into().unwrap()))
}

/// Read the camera information services. Each keeps two buffers and an index word after the two pointers;
/// bit 15 of the index means a write is on, and readers then take the other buffer (`FUN_4071ccac`).
pub fn read(mut peek: impl FnMut(u32, usize) -> Result<Vec<u8>>) -> Result<Raw> {
    let reg = peek(REGISTRY, 0x4c)?;
    if word(&reg, 0) != REGISTRY_VT {
        return Ok(Raw::default());
    }
    let mut service = |(slot, vt, bufs, len): (u32, u32, usize, usize)| -> Result<Option<Vec<u8>>> {
        let svc = word(&reg, slot as usize);
        if !ram(svc) {
            return Ok(None);
        }
        let h = peek(svc, bufs + 12)?;
        let idx = word(&h, bufs + 8);
        let buf = word(&h, bufs + 4 * (if idx & 0x8000 != 0 { !idx & 1 } else { idx & 1 }) as usize);
        if word(&h, 0) != vt || !ram(buf) {
            return Ok(None);
        }
        Ok(Some(peek(buf + 4, len)?).filter(|d| d.len() == len))
    };
    let (ae, mode, batt, horiz, sr) = (service(AE)?, service(MODE)?, service(BATT)?, service(HORIZ)?, service(SR)?);
    // Also read active user-mode SettingDataService table in one fast 430-byte KPHB_PEEK (eliminates 100 ms KPHB_CMD for ISO AUTO!)
    let settings = (|| -> Result<Option<Vec<u8>>> {
        let sf = match peek(SETTING_FACTORY + 4, 4) {
            Ok(b) => b,
            Err(_) => return Ok(None),
        };
        if !ram(word(&sf, 0)) {
            return Ok(None);
        }
        let um_b = match peek(USER_MODE, 1) {
            Ok(b) if !b.is_empty() => b[0] as u32,
            _ => return Ok(None),
        };
        // UserModeInformation::GetUserModeMenuIndex (0x4031a2f0, table 0x40d9a15e):
        // um 0..6 map to slots [0, 0, 2, 3, 4, 5, 6] (um=1 uses slot 0; um=6 is U5).
        let um = if um_b == 1 || um_b > 6 { 0 } else { um_b };
        let addr = SETTING_STORE + um * SETTING_UM_STRIDE + SETTING_TABLE_OFF;
        Ok(peek(addr, SETTING_PEEK_LEN).ok().filter(|d| d.len() == SETTING_PEEK_LEN))
    })()?;
    Ok(Raw { ae, mode, batt, horiz, sr, settings })
}

/// Compact 28-byte exposure/level/HUD trailer piggybacked on KPHB_FRAME (flags 0x80 -> flags_out 0x200).
pub const PACKED_LEN: usize = 28;

/// Decode the 28-byte KPHB_FRAME trailer written by agent.c's `frame_pack_exp()` into `Exposure`.
pub fn decode_packed(b: &[u8]) -> Option<Exposure> {
    if b.len() < PACKED_LEN {
        return None;
    }
    let mask = b[0];
    if mask == 0 {
        return None;
    }
    let ae = (mask & 1 != 0).then(|| {
        let mut v = vec![0u8; 0x15];
        v[0x10..0x15].copy_from_slice(&b[1..6]);
        v
    });
    let mode = (mask & 2 != 0).then(|| {
        let mut v = vec![0u8; 0x15];
        v[0x00] = b[6];
        v[0x12] = b[7];
        v[0x02] = b[8];
        v[0x04] = b[9];
        v[0x0c] = b[10];
        v[0x13] = b[11];
        v[0x14] = b[12];
        v
    });
    let batt = (mask & 4 != 0).then(|| b[13..15].to_vec());
    let horiz = (mask & 8 != 0).then(|| b[15..18].to_vec());
    let sr = (mask & 16 != 0).then(|| {
        let mut v = vec![0u8; 6];
        v[5] = b[18];
        v
    });
    let settings = (mask & 32 != 0).then(|| {
        let mut v = vec![0u8; SETTING_PEEK_LEN];
        v[0x32] = b[19];
        v[0x69] = b[20];
        v[0x8f] = b[21];
        v[0xd2] = b[22];
        v[0xd3] = b[23];
        v[0xd6] = b[24];
        v[0xd7] = b[25];
        v[0xe6] = b[26];
        v
    });
    let mut e = Raw { ae, mode, batt, horiz, sr, settings }.decode(None);
    (e.af_mode, e.metering) = (None, None); // settings 0xa0 / 0xda are not in the trailer: the worker keeps the last full read's
    Some(e)
}

/// The exposure set in M and what the viewfinder meter says about it, as exposure codes (8 per EV).
#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Meter {
    pub tv: u8,
    pub av: u8,
    pub sv: u8,
    /// AeInformationService id 8: the exposure against the meter as an Xv code, 64 = as metered, higher = darker
    /// (QEMU, M: 64 + 8 x (EV set - scene EV), up to 126).
    pub dev: u8,
    /// Id 0x23: metering is on (power hold); without it `dev` is the last one.
    pub awake: bool,
}

impl Meter {
    /// The light metered: EV at ISO 100, x 8.
    pub fn light(&self) -> f64 {
        self.tv as f64 + self.av as f64 - self.sv as f64 - 104.0 - (self.dev as f64 - 64.0)
    }

    /// `1/60 ISO 100`
    pub fn label(&self) -> String {
        format!("{} ISO {}", shutter(self.tv).unwrap_or("?"), iso(self.sv, false).unwrap_or_default())
    }
}

impl Raw {
    /// The meter in M with the lens on A (exposure program 8); None in every other mode.
    pub fn meter(&self) -> Option<Meter> {
        let a = self.ae.as_ref().filter(|_| self.prog() == Some(8))?;
        Some(Meter { tv: a[0x10], av: a[0x11], sv: a[0x12], dev: a[0x16], awake: a[0x23] & 0x10 != 0 })
    }

    /// Whether ISO AUTO depends on setting 0x69 AND we could not peek it from SettingDataService directly.
    pub fn needs_iso_setting(&self) -> bool {
        self.settings.is_none() && self.ae.is_some() && self.prog().is_some_and(|p| iso_auto(p, None).is_none())
    }

    /// ModeInformationService id 0: the exposure program the camera runs.
    fn prog(&self) -> Option<u8> {
        self.mode.as_ref().map(|m| m[0])
    }

    fn setting(&self, id: usize) -> Option<u8> {
        self.settings.as_ref().and_then(|s| s.get(id).copied())
    }

    pub fn decode(&self, iso_setting: Option<u8>) -> Exposure {
        let mut e = Exposure { battery: self.batt.as_deref().and_then(battery), ..Default::default() };
        if let Some(h) = &self.horiz {
            if h.len() >= 3 {
                e.orient = Some(h[0] & 7);
                e.roll = Some(h[1] as i8);
                e.pitch = Some(h[2] as i8);
            }
        }
        // ShakeReductionInformationService (`FUN_4071b320`): ids 0x18 (sr[5]&0x80) or 0x16 (sr[5]&0x20) => SR ON
        if let Some(sr) = &self.sr {
            if sr.len() >= 6 {
                e.sr = Some((sr[5] & 0xa0) != 0);
            }
        }
        if self.settings.is_some() {
            e.custom_image = self.setting(0xe6).and_then(custom_image).map(Into::into);
            e.wb = self.setting(0x32).and_then(white_balance).map(Into::into);
            e.af_area = self.setting(0x8f).and_then(lv_af_area).map(Into::into);
            // the settings, not ModeInformation bytes 2/4: those read AF.A for AF.C and Center for Spot against the
            // shots' Exif in QEMU (docs/sysparam.md); Studio pushes every change, so the settings are what the CC uses
            e.af_mode = self.setting(0xa0).and_then(af_mode).map(Into::into);
            e.metering = self.setting(0xda).and_then(metering).map(Into::into);
            if let (Some(fmt), Some(raw_fmt), Some(sz), Some(q)) =
                (self.setting(0xd2), self.setting(0xd7), self.setting(0xd3), self.setting(0xd6))
            {
                e.format = file_format(fmt, raw_fmt, sz, q);
            }
        }
        if let Some(m) = &self.mode {
            if m.len() >= 0x15 {
                let sub41 = (m[0x14] & 0x30) >> 4;
                let sub3b = (m[0x13] & 0x30) >> 4;
                let sub3c = (m[0x13] & 0xc0) >> 6;
                e.drive = drive_mode(m[0x0c], sub41, sub3b, sub3c).map(Into::into);
            }
        }
        let iso_s = iso_setting.or_else(|| self.setting(ISO_AUTO_SETTING as usize));
        let (Some(a), Some(m)) = (&self.ae, &self.mode) else { return e };
        let prog = m[0];
        // AeInformationService ids 2..6: bytes 0x10 Tv, 0x11 Av, 0x12 Sv, 0x13 + 0x14 Xv
        e.mode = mode(prog, m[0x12]).map(Into::into);
        e.shutter = if matches!(prog, 9 | 12) { Some("Bulb".into()) } else { shutter(a[0x10]).map(Into::into) };
        // 10, 11, 12: Av, M, B without an A-position lens (the LCD shows "F--")
        e.aperture = if matches!(prog, 10..=12) { None } else { nearest(AV, a[0x11]).map(|f| format!("F{f}")) };
        e.iso = iso_auto(prog, iso_s).and_then(|auto| iso(a[0x12], auto));
        e.ev = ev(a[0x13].wrapping_add(a[0x14]));
        e
    }
}

/// Custom Image from SettingData[0xe6] (`FUN_4061b698` -> `0x40d9c700` -> `0x410117d8`).
pub fn custom_image(v: u8) -> Option<&'static str> {
    Some(match v {
        0 => "Natural",
        1 => "Bright",
        2 => "Portrait",
        3 => "Landscape",
        4 => "Vibrant",
        5 => "Muted",
        6 => "Reversal",
        7 => "Bleach",
        8 => "Radiant",
        9 => "Cross",
        10 => "Flat",
        11 => "Mono",
        12 => "Auto",
        _ => return None,
    })
}

/// White Balance from SettingData[0x32] (`HttpRequestCameraStatus::GetWhiteBalance` -> `0x41010f00`).
pub fn white_balance(v: u8) -> Option<&'static str> {
    Some(match v {
        0 => "AWB",
        1 => "Daylight",
        2 => "Shade",
        3 => "Cloudy",
        4 => "Fl D",
        5 => "Fl N",
        6 => "Fl W",
        7 => "Tungsten",
        9 => "Manual 1",
        10 => "Manual 2",
        11 => "Manual 3",
        12 => "Color K1",
        13 => "Color K2",
        14 => "Color K3",
        15 => "Fl L",
        16 => "CTE",
        17 => "Multi-AWB",
        _ => return None,
    })
}

/// AE metering from setting 0xda (Still 1 menu; docs/sysparam.md "Camera Control settings", Exif-checked).
pub fn metering(v: u8) -> Option<&'static str> {
    Some(match v {
        0 => "Multi",
        1 => "Center",
        2 => "Spot",
        _ => return None,
    })
}

/// Viewfinder AF mode from setting 0xa0 (control panel; Exif FocusMode follows after the push).
pub fn af_mode(v: u8) -> Option<&'static str> {
    Some(match v {
        1 => "AF.S",
        2 => "AF.C",
        3 => "AF.A",
        _ => return None,
    })
}

/// Live View AF Area from SettingData[0x8f] (`FUN_4061b654` -> `0x40d9c7e8` -> `0x41011844`).
pub fn lv_af_area(v: u8) -> Option<&'static str> {
    Some(match v {
        2 => "Face",
        3 => "Track",
        4 => "Select",
        5 => "Spot",
        6 => "Multi",
        _ => return None,
    })
}

/// Drive Mode from ModeInformationService ids 0x30 (`m[0x0c]`), 0x41, 0x3b, 0x3c (`FUN_406188fc` -> `0x410118f4`).
pub fn drive_mode(d30: u8, sub41: u8, sub3b: u8, _sub3c: u8) -> Option<&'static str> {
    Some(match d30 {
        0 => "Single",
        1 => match sub41 {
            1 => "Cont H",
            2 => "Cont M",
            3 => "Cont L",
            _ => "Cont",
        },
        2 => if sub41 == 0 { "Timer 12s" } else { "Timer Cont" },
        3 => "Timer 2s",
        4 => "Remote",
        5 => "Rem 3s",
        6 => "Rem Cont",
        8 => "MLU",
        0xb => "Bracket",
        0xc => "Brk Timer",
        0xd => "Brk Rem",
        0xe => "Interval",
        0xf | 0x10 | 0x11 | 0x13 => "Multi-Exp",
        0x12 => "Int Comp",
        0x14 => "Star Stream",
        0x15 => "Int Movie",
        0x16 => if sub3b == 0 { "DOF Brk" } else { "DOF Brk T" },
        0x17 => if sub3b == 0 { "Motion Brk" } else { "Motion Brk T" },
        0x18 => "Ext Brk",
        _ => return None,
    })
}

pub fn file_format(fmt: u8, raw_fmt: u8, sz: u8, q: u8) -> Option<String> {
    let raw = if raw_fmt == 1 { "DNG" } else { "PEF" };
    let size = match sz { 0 => "L", 1 => "M", 2 => "S", 3 => "XS", _ => "" };
    let stars = match q { 0 => "★★★", 1 => "★★", 2 => "★", _ => "" };
    Some(match fmt {
        0 => format!("JPEG {size}{stars}"),
        1 => format!("RAW {raw}"),
        2 => format!("RAW+ {raw}"),
        _ => return None,
    })
}

/// The table entry within 2/8 EV of `code` (the program line gives any 1/8 step; the LCD shows the nominal one).
/// The shutter as the camera names it, for a Tv code.
pub fn shutter(code: u8) -> Option<&'static str> {
    nearest(TV, code)
}

/// Seconds of a shutter name (`1/60`, `0.3"`, `15"`); None for "Bulb".
pub fn shutter_secs(name: &str) -> Option<f64> {
    match name.strip_prefix("1/") {
        Some(n) => n.parse::<f64>().ok().map(|n| 1.0 / n),
        None => name.strip_suffix('"')?.parse().ok(),
    }
}

fn nearest(t: &[(u8, &'static str)], code: u8) -> Option<&'static str> {
    t.iter().min_by_key(|(k, _)| k.abs_diff(code)).filter(|(k, _)| k.abs_diff(code) <= 2).map(|(_, s)| *s)
}

/// Mode dial position for the user modes (ModeInformationService id 0x36), else the program (id 0).
pub fn mode(prog: u8, dial: u8) -> Option<&'static str> {
    Some(match (dial, prog) {
        (2, _) => "U1",
        (10, _) => "U2",
        (11, _) => "U3",
        (9, _) => "U4",
        (8, _) => "U5",
        (_, 0 | 2 | 3) => "P",
        (_, 1) => "AUTO",
        (_, 4 | 6) => "Tv",
        (_, 5 | 7 | 10) => "Av",
        (_, 8 | 11) => "M",
        (_, 9 | 12) => "B",
        (_, 13 | 14) => "TAv",
        (_, 15) => "Sv",
        _ => return None,
    })
}

/// ISO AUTO per the status screen (`FUN_4070adac` + `FUN_4070d674`): TAv always, Sv/M/B never,
/// P/Tv/Av/AUTO when setting 0x69 is on; None when that setting is needed and unknown.
pub fn iso_auto(prog: u8, setting: Option<u8>) -> Option<bool> {
    match prog {
        3 | 13 | 14 => Some(true),
        0 | 1 | 2 | 4 | 5 | 6 | 7 | 10 => setting.map(|s| s != 0),
        _ => Some(false),
    }
}

/// Sv code (32 = ISO 100, 8 per EV); in AUTO the value the camera picked follows.
pub fn iso(code: u8, auto: bool) -> Option<String> {
    match (nearest(SV, code), auto) {
        (Some(n), true) => Some(format!("AUTO {n}")),
        (Some(n), false) => Some(n.into()),
        (None, true) => Some("AUTO".into()),
        (None, false) => None,
    }
}

/// Xv code: 64 = 0.0, 8 per EV, lower is brighter; 1/3 steps shown as .3/.7 as the camera does.
pub fn ev(code: u8) -> Option<String> {
    if code > 128 {
        return None;
    }
    let v = 64 - code as i32;
    let a = v.unsigned_abs();
    let sign = if v > 0 { "+" } else if v < 0 { "-" } else { "" };
    Some(format!("{sign}{}.{}", a / 8, [0, 1, 3, 3, 5, 7, 8, 9][a as usize % 8]))
}

/// BatteryCheckInformationService bytes 0, 1: id 0 (low nibble) the source (2 body, 3 grip, 4 AC),
/// id 3 (byte 1 high nibble) the body level, id 2 (low nibble) the grip level. The icon table
/// (0x40a79564) shows 5 full, 4 and 6 two thirds, 3 one third, 2 empty (red), 0 and 1 crossed out.
pub fn battery(b: &[u8]) -> Option<Value> {
    let kind = b[0] & 0xf;
    if kind == 4 {
        return Some("DC".into());
    }
    let level = if kind == 3 { b[1] & 0xf } else { b[1] >> 4 };
    Some(match level {
        5 => 100,
        4 => 66,
        6 => 50,
        3 => 33,
        2 => 0,
        _ => return None,
    }
    .into())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ptp::Error;

    #[test]
    fn decoders_match_the_lcd() {
        // (code, what QEMU's status screen / live view showed)
        for (c, s) in [(124, "1/125"), (127, "1/160"), (128, "1/180"), (121, "1/100"), (68, "1\""), (64, "1.5\""), (95, "1/10"), (184, "1/24000")] {
            assert_eq!(nearest(TV, c), Some(s), "tv {c}");
        }
        for (c, s) in [(116, "8.0"), (113, "7.1"), (111, "6.3"), (108, "5.6"), (92, "2.8"), (86, "2.2")] {
            assert_eq!(nearest(AV, c), Some(s), "av {c}");
        }
        assert_eq!((nearest(TV, 0), nearest(AV, 0), nearest(SV, 200)), (None, None, None));
        assert_eq!(iso(56, false).as_deref(), Some("800"));
        assert_eq!(iso(48, true).as_deref(), Some("AUTO 400"));
        assert_eq!(iso(0, true).as_deref(), Some("AUTO"));
        for (c, s) in [(64, "0.0"), (59, "+0.7"), (61, "+0.3"), (60, "+0.5"), (67, "-0.3"), (109, "-5.7"), (0, "+8.0"), (128, "-8.0")] {
            assert_eq!(ev(c).as_deref(), Some(s), "ev {c}");
        }
        assert_eq!(ev(129), None);
        for (p, d, m) in [(2, 1, "P"), (15, 5, "Sv"), (4, 7, "Tv"), (6, 1, "Tv"), (5, 6, "Av"), (10, 6, "Av"), (13, 14, "TAv"), (8, 15, "M"), (9, 12, "B"), (1, 3, "AUTO"), (2, 2, "U1"), (8, 8, "U5")] {
            assert_eq!(mode(p, d), Some(m), "prog {p} dial {d}");
        }
        assert_eq!(mode(0x30, 1), None);
        assert_eq!((iso_auto(13, None), iso_auto(8, Some(1)), iso_auto(2, None), iso_auto(2, Some(1))), (Some(true), Some(false), None, Some(true)));
        assert_eq!(battery(&[0xf4, 0x11]), Some("DC".into()));
        assert_eq!(battery(&[0xf2, 0x51]), Some(100.into()));
        assert_eq!(battery(&[0x03, 0x16]), Some(50.into()));
        assert_eq!(battery(&[0xf2, 0x11]), None);
        assert_eq!(custom_image(1), Some("Bright"));
        assert_eq!(custom_image(6), Some("Reversal"));
        assert_eq!(custom_image(10), Some("Flat"));
        assert_eq!(custom_image(11), Some("Mono"));
        assert_eq!(custom_image(12), Some("Auto"));
        assert_eq!(white_balance(0), Some("AWB"));
        assert_eq!(white_balance(7), Some("Tungsten"));
        assert_eq!(white_balance(15), Some("Fl L"));
        assert_eq!(white_balance(16), Some("CTE"));
        assert_eq!(white_balance(17), Some("Multi-AWB"));
        assert_eq!((metering(0), metering(1), metering(2), metering(3)), (Some("Multi"), Some("Center"), Some("Spot"), None));
        assert_eq!((af_mode(0), af_mode(1), af_mode(2), af_mode(3)), (None, Some("AF.S"), Some("AF.C"), Some("AF.A")));
        assert_eq!(lv_af_area(4), Some("Select"));
        assert_eq!(lv_af_area(6), Some("Multi"));
        assert_eq!(drive_mode(0, 0, 0, 0), Some("Single"));
        assert_eq!(drive_mode(1, 1, 0, 0), Some("Cont H"));
        assert_eq!(drive_mode(1, 3, 0, 0), Some("Cont L"));
        assert_eq!(drive_mode(8, 0, 0, 0), Some("MLU"));
        assert_eq!(file_format(2, 1, 0, 0).as_deref(), Some("RAW+ DNG"));
        assert_eq!(file_format(0, 0, 0, 0).as_deref(), Some("JPEG L★★★"));
    }

    /// RAM of a fake camera: the registry, the services and their buffers, as QEMU had them.
    fn fake(prog: u8, idx: u32) -> impl FnMut(u32, usize) -> Result<Vec<u8>> {
        let mut mem = std::collections::HashMap::<u32, u8>::new();
        let mut put = |a: u32, b: &[u8]| b.iter().enumerate().for_each(|(i, v)| _ = mem.insert(a + i as u32, *v));
        let w = |v: u32| v.to_le_bytes();
        put(REGISTRY, &[0; 0x4c]);
        put(REGISTRY, &w(REGISTRY_VT));
        for (slot, svc) in [
            (0x10, 0x4305_b528u32),
            (0x14, 0x4305_b460),
            (0x1c, 0x4305_a344),
            (0x20, 0x4305_a2cc),
            (0x48, 0x4305_a200),
        ] {
            put(REGISTRY + slot, &w(svc));
        }
        put(0x4305_b528, &[w(MODE.1), w(0), w(0), w(0x4305_b4d8), w(0x4305_b49c), w(idx)].concat());
        put(0x4305_b460, &[w(AE.1), w(0), w(0), w(0x4305_b3fc), w(0x4305_b3ac), w(idx)].concat());
        put(0x4305_a344, &[w(BATT.1), w(0x4305_a31c), w(0x4305_a2f4), w(idx)].concat());
        put(0x4305_a2cc, &[w(HORIZ.1), w(0), w(0x4305_a2a4), w(0x4305_a27c), w(idx)].concat());
        put(0x4305_a200, &[w(SR.1), w(0), w(0x4305_a1b0), w(0x4305_a180), w(idx)].concat());
        let mut ae = [0u8; 0x40];
        ae[0x10..0x15].copy_from_slice(&[124, 116, 32, 64, 0]);
        (ae[0x16], ae[0x23]) = (88, 0x31);
        let mut md = [0u8; 0x28];
        (md[0], md[2], md[4], md[0x0c], md[0x12]) = (prog, 0, 1, 0, 15);
        let mut hz = [0u8; 0x12];
        hz[0..3].copy_from_slice(&[1, 2, 0xfe]); // orient=1, roll=+2, pitch=-2
        let mut sr = [0u8; 0x20];
        sr[5] = 0x80; // SR ON (IsInformation(0x18))
        // buffer 1 holds the current data when idx says 1 (or 0 with a write on); buffer 0 stale zeros
        let cur = (idx & 1 == 1) != (idx & 0x8000 != 0);
        put(if cur { 0x4305_b3ac + 4 } else { 0x4305_b3fc + 4 }, &ae);
        put(if cur { 0x4305_b49c + 4 } else { 0x4305_b4d8 + 4 }, &md);
        put(if cur { 0x4305_a2f4 + 4 } else { 0x4305_a31c + 4 }, &[0xf2, 0x41]);
        put(if cur { 0x4305_a27c + 4 } else { 0x4305_a2a4 + 4 }, &hz);
        put(if cur { 0x4305_a180 + 4 } else { 0x4305_a1b0 + 4 }, &sr);
        move |a, n| (0..n as u32).map(|i| mem.get(&(a + i)).copied().ok_or(Error::Ptp(format!("unmapped {:#x}", a + i)))).collect()
    }

    #[test]
    fn meter_in_m() {
        // QEMU, M, 1/125 F8 ISO 100, scene-ev 10: 3 EV under
        let m = read(fake(8, 0)).unwrap().meter().unwrap();
        assert_eq!(m, Meter { tv: 124, av: 116, sv: 32, dev: 88, awake: true });
        assert_eq!((m.light(), m.label().as_str()), (80.0, "1/125 ISO 100"));
        assert_eq!(read(fake(5, 0)).unwrap().meter(), None); // Av
        assert_eq!((shutter_secs("1/60"), shutter_secs("15\""), shutter_secs("0.3\""), shutter_secs("Bulb")), (Some(1.0 / 60.0), Some(15.0), Some(0.3), None));
    }

    #[test]
    fn pointer_chain() {
        for idx in [0, 1, 0x8000, 0x8001] {
            let raw = read(fake(8, idx)).unwrap();
            assert!(!raw.needs_iso_setting());
            let e = raw.decode(None);
            assert_eq!(e.mode.as_deref(), Some("M"), "idx {idx:#x}");
            assert_eq!((e.shutter.as_deref(), e.aperture.as_deref(), e.iso.as_deref(), e.ev.as_deref()), (Some("1/125"), Some("F8.0"), Some("100"), Some("0.0")));
            assert_eq!(e.battery, Some(66.into()));
            assert_eq!((e.orient, e.roll, e.pitch), (Some(1), Some(2), Some(-2)));
            assert_eq!((e.af_mode.as_deref(), e.metering.as_deref(), e.drive.as_deref(), e.sr), (None, None, Some("Single"), Some(true))); // no settings slice in the fake
        }
        let raw = read(fake(2, 0)).unwrap();
        assert!(raw.needs_iso_setting());
        assert_eq!(raw.decode(Some(1)).iso.as_deref(), Some("AUTO 100"));
        assert_eq!(raw.decode(None).iso, None);
        assert_eq!(read(fake(11, 0)).unwrap().decode(None).aperture, None); // M without an A lens
        // another firmware: the registry's vtable differs, so nothing is read past it
        let mut calls = 0;
        let raw = read(|_, n| {
            calls += 1;
            Ok(vec![0; n])
        })
        .unwrap();
        assert_eq!((raw.decode(Some(1)), calls), (Exposure::default(), 1));
    }

    #[test]
    fn user_mode_setting_slots() {
        // GetUserModeMenuIndex (0x40d9a15e): um 0..6 map to slots [0, 0, 2, 3, 4, 5, 6]
        let svc: u32 = 0x4306_0000;
        let run = |um_val: u8, slot_expected: u32| {
            let mut mem = std::collections::HashMap::<u32, u8>::new();
            let mut put = |a: u32, b: &[u8]| b.iter().enumerate().for_each(|(i, v)| _ = mem.insert(a + i as u32, *v));
            put(REGISTRY, &[0; 0x4c]);
            put(REGISTRY, &REGISTRY_VT.to_le_bytes());
            put(SETTING_FACTORY + 4, &svc.to_le_bytes());
            put(USER_MODE, &[um_val]);
            let base = SETTING_STORE + slot_expected * SETTING_UM_STRIDE + SETTING_TABLE_OFF;
            let mut block = vec![0u8; SETTING_PEEK_LEN];
            block[0xe6] = 11; // Mono
            put(base, &block);
            read(|a, n| Ok((0..n as u32).map(|i| mem.get(&(a + i)).copied().unwrap_or(0)).collect())).unwrap()
        };
        assert_eq!(run(0, 0).decode(None).custom_image.as_deref(), Some("Mono"));
        assert_eq!(run(1, 0).decode(None).custom_image.as_deref(), Some("Mono"));
        assert_eq!(run(6, 6).decode(None).custom_image.as_deref(), Some("Mono"));
    }

    #[test]
    fn shot_readiness_chain_and_predicate() {
        let w = |v: u32| v.to_le_bytes();
        let make_caf = |idx: u32, st: [u8; 6], rel: [u8; 5], caf: Option<(u32, u8)>| {
            let mut mem = std::collections::HashMap::<u32, u8>::new();
            let mut put = |a: u32, b: &[u8]| b.iter().enumerate().for_each(|(i, v)| _ = mem.insert(a + i as u32, *v));
            put(REGISTRY, &[0; 0x10]);
            put(REGISTRY, &w(REGISTRY_VT));
            put(REGISTRY + STATE.0, &w(0x4305_0000));
            put(0x4305_0000, &[w(STATE.1), w(0x4305_0100), w(0x4305_0200), w(idx)].concat());
            let cur = (idx & 1 == 1) != (idx & 0x8000 != 0);
            put(if cur { 0x4305_0200 + 4 } else { 0x4305_0100 + 4 }, &st);
            put(REL_FACTORY + 4, &w(0x42ff_a174));
            put(0x42ff_a174, &w(REL_VT));
            put(0x42ff_a174 + 0x38, &rel);
            // (vtable, +0x154); none -> a null service pointer
            put(CAF_PKG + 4, &w(if caf.is_some() { 0x4306_0000 } else { 0 }));
            if let Some((vt, res)) = caf {
                put(0x4306_0000, &w(vt));
                put(0x4306_0000 + CAF_RESULT, &[res]);
            }
            read_readiness(move |a, n| {
                (0..n as u32)
                    .map(|i| mem.get(&(a + i)).copied().ok_or(Error::Ptp(format!("unmapped {:#x}", a + i))))
                    .collect()
            })
            .unwrap()
            .unwrap()
        };
        let make = |idx, st, rel| make_caf(idx, st, rel, None);

        // Double-buffer selection across all 4 index states: awake + sws ready in OVF
        for idx in [0, 1, 0x8000, 0x8001] {
            let r = make(idx, [0xa0, 0, 0, 0, 0x01, 0], [0, 1, 1, 1, 0]);
            assert!(r.ph_on && r.af_ok && !r.busy_11 && !r.cc_inhibit && !r.lv_af && r.rel_ok());
            assert!(r.is_ready(), "idx {idx:#x}");
        }
        // Asleep (PH off) -> not ready
        assert!(!make(0, [0x00, 0, 0, 0, 0x81, 0], [0, 1, 1, 1, 0]).is_ready());
        // Awake OVF without AF/wake-init cleared (cc_inhibit=1) -> not ready
        assert!(!make(0, [0x80, 0, 0, 0, 0x81, 0], [0, 1, 1, 1, 0]).is_ready());
        // Busy bit 0x11 set -> not ready
        assert!(!make(0, [0xa0, 0, 0x40, 0, 0x01, 0], [0, 1, 1, 1, 0]).is_ready());
        // Live View (id 0x26 = 0x40) bypasses cc_inhibit
        assert!(make(0, [0x80, 0, 0, 0, 0x81, 0x40], [0, 1, 1, 1, 0]).is_ready());
        // ReleaseService busy without re-entry -> not ready; with re-entry -> ready; missing +0x39 -> not ready
        assert!(!make(0, [0xa0, 0, 0, 0, 0x01, 0], [1, 1, 1, 1, 0]).is_ready());
        assert!(make(0, [0xa0, 0, 0, 0, 0x01, 0], [1, 1, 1, 1, 1]).is_ready());
        assert!(!make(0, [0xa0, 0, 0, 0, 0x01, 0], [0, 0, 1, 1, 0]).is_ready());
        // ContrastAfService result only behind its vtable
        let lv = [0x80, 0, 0, 0, 0x81, 0x40];
        assert_eq!(make(0, lv, [0, 1, 1, 1, 0]).caf_result, None);
        assert_eq!(make_caf(0, lv, [0, 1, 1, 1, 0], Some((CAF_VT, 2))).caf_result, Some(2));
        assert_eq!(make_caf(0, lv, [0, 1, 1, 1, 0], Some((REL_VT, 2))).caf_result, None);
        // Wrong vtable -> Ok(None)
        assert_eq!(read_readiness(|_, n| Ok(vec![0; n])).unwrap(), None);
    }
}
