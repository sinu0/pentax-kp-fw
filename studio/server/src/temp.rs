//! Camera thermistors (docs/temperature.md): the CC writes 7 AD codes (u16 big-endian) into shared
//! RAM, the DC turns them into °C with formula A, B or C per id. Studio reads the same 14 bytes.
use serde::Serialize;

/// Shared-RAM regions 0x38..0x3e (ids 0..6), one u16 each, big-endian.
pub const AD_ADDR: u32 = 0x4130_1288;
pub const AD_LEN: usize = 14;

/// Names by id: the CSV header order (Cis, Sd1, M100, J300, Wifi, Sd2, Ccd) is a permutation of the ids, see docs/temperature.md.
pub const NAMES: [&str; 7] = ["Cis", "Ccd", "M100", "J300", "Wifi", "Sd1", "Sd2"];

#[derive(Serialize, Clone, PartialEq, Debug)]
pub struct Temp {
    pub id: u8,
    /// [G] guess, see `NAMES`.
    pub name: &'static str,
    /// °C (0.1 steps); null when the AD code is 0 (QEMU today) or out of range.
    pub c: Option<f64>,
    pub ad: u16,
    /// "ok" / "warn" / "stop" against the firmware's limits; null for ids nothing monitors (1, 3, 6).
    pub level: Option<&'static str>,
}

/// °C from an AD code with the DC's formula for `id` (10-bit codes [G]); None for x = 0 ("AD%d Data Error"
/// in the firmware), x >= 1024, or a result outside -40..125 °C.
pub fn ad_to_c(id: u8, ad: u16) -> Option<f64> {
    let x = ad as f64;
    if ad == 0 || ad >= 1024 {
        return None;
    }
    let k = match id {
        2 | 3 => 4034.0 / ((0.75 * (1024.0 - x) / x - 0.06912).ln() + 13.53), // B, rises with x
        4 => 4250.0 / ((0.2 * x / (1024.0 - x)).ln() + 14.254),             // C
        _ => 4100.0 / ((0.44118 * x / (1024.0 - x)).ln() + 13.751),         // A
    };
    let c = k - 273.15;
    (c.is_finite() && (-40.0..=125.0).contains(&c)).then(|| (c * 10.0).round() / 10.0)
}

/// (warning, stop) in °C, from the DC's monitors: sensor and body 60 / 65 (FUN_4063057c; the sensor
/// does not stop a movie), SD 68 / 72 (CardTemperatureMonitor; 57 / 60 on a Wi-Fi card is ignored here),
/// Wi-Fi stop at 67 (no warning in the firmware).
fn limits(id: u8) -> Option<(f64, f64)> {
    match id {
        0 | 2 => Some((60.0, 65.0)),
        5 => Some((68.0, 72.0)),
        4 => Some((67.0, 67.0)),
        _ => None,
    }
}

pub fn decode(raw: &[u8]) -> Vec<Temp> {
    (0..7u8)
        .filter_map(|id| {
            let b = raw.get(2 * id as usize..2 * id as usize + 2)?;
            let ad = u16::from_be_bytes([b[0], b[1]]);
            let c = ad_to_c(id, ad);
            let level = limits(id).zip(c).map(|((w, s), c)| if c >= s { "stop" } else if c >= w { "warn" } else { "ok" });
            Some(Temp { id, name: NAMES[id as usize], c, ad, level })
        })
        .collect()
}

/// The worst `level` of all; None when no monitored value is known.
pub fn overall(t: &[Temp]) -> Option<&'static str> {
    ["stop", "warn", "ok"].into_iter().find(|l| t.iter().any(|t| t.level == Some(l)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn formulas_match_the_doc() {
        // values computed from the doc's formulas (python, math.log)
        assert_eq!(ad_to_c(0, 357), Some(60.0)); // A 59.976
        assert_eq!(ad_to_c(5, 316), Some(65.0)); // A 64.967
        assert_eq!(ad_to_c(1, 512), Some(43.9)); // A 43.876
        assert_eq!(ad_to_c(6, 900), Some(1.7)); // A 1.745
        assert_eq!(ad_to_c(2, 724), Some(60.0)); // B 59.970
        assert_eq!(ad_to_c(3, 752), Some(65.0)); // B 64.953
        assert_eq!(ad_to_c(2, 512), Some(33.7)); // B 33.720
        assert_eq!(ad_to_c(4, 474), Some(67.0)); // C 66.963
        assert_eq!(ad_to_c(4, 900), Some(17.4)); // C 17.415
        for id in 0..7 {
            assert_eq!(ad_to_c(id, 0), None, "id {id}: x = 0 is the firmware's data error");
            assert_eq!(ad_to_c(id, 1024), None);
        }
        assert_eq!(ad_to_c(2, 1000), None); // B: log of a negative number
        assert_eq!(ad_to_c(0, 100), Some(109.7)); // A 109.700
        assert_eq!(ad_to_c(0, 2), None); // A: ~370 °C, not a real reading
    }

    #[test]
    fn decode_and_levels() {
        let raw: Vec<u8> = [600u16, 600, 580, 560, 700, 293, 580].iter().flat_map(|v| v.to_be_bytes()).collect();
        let t = decode(&raw);
        assert_eq!(t.len(), 7);
        assert_eq!((t[0].name, t[0].c, t[0].level), ("Cis", Some(35.6), Some("ok")));
        assert_eq!((t[5].c, t[5].level), (Some(68.0), Some("warn"))); // SD at 68
        assert_eq!(t[1].level, None);
        assert_eq!(overall(&t), Some("warn"));
        assert_eq!(overall(&decode(&[0; 14])), None); // QEMU: all AD codes 0
        assert!(decode(&[0; 14]).iter().all(|t| t.c.is_none() && t.ad == 0));
        let hot: Vec<u8> = [316u16, 0, 0, 0, 0, 0, 0].iter().flat_map(|v| v.to_be_bytes()).collect();
        assert_eq!(overall(&decode(&hot)), Some("stop"));
    }
}
