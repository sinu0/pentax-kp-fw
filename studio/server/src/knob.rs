//! `--emu` only: the emulated scene, set through QEMU's QMP `qom-set` (docs/kp-studio-api.md `POST /api/emu/knob`).
use std::path::PathBuf;
use std::sync::OnceLock;
use std::time::Duration;

use serde_json::{Value, json};
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};

use crate::ptp::{Error, Result};

/// The QMP socket `./kp emu-link` opens next to the hostlink socket; set at start with `--emu`.
pub static QMP: OnceLock<PathBuf> = OnceLock::new();
const AF_ORIGIN: i64 = 100_000; // kp-stub-afmotor.c ORIGIN; the end stops are +-4000

/// Allowlist and range check: (QOM path, property, QMP value) for a knob name and value.
pub fn qom_args(name: &str, v: &Value) -> Result<(&'static str, &'static str, Value)> {
    let Some(n) = v.as_f64().filter(|n| n.is_finite()) else { return Err(Error::Refused(format!("knob {name}: value must be a number"))) };
    let ranged = |lo: f64, hi: f64| if (lo..=hi).contains(&n) { Ok(n) } else { Err(Error::Refused(format!("knob {name}: {lo}..{hi}"))) };
    match name {
        "scene-ev" => Ok(("/machine", "scene-ev", json!(ranged(-5.0, 25.0)?.round() as i64))),
        // thermistor temperature in °C, docs/temperature.md
        "temp-c" => Ok(("/machine", "temp-c", json!(ranged(-10.0, 70.0)?))),
        // camera roll in degrees (Z = 0), docs/soc.md "Accelerometer: model"
        "roll" => {
            let t = ranged(-45.0, 45.0)?.to_radians();
            let (s, c) = t.sin_cos();
            let (x, y) = (707.0 * (s - c), -707.0 * (s + c));
            Ok(("/machine", "level", json!(format!("{},{},0", x.round(), y.round()))))
        }
        // lens-target offset from the subject in AF steps
        "subject" => Ok(("/machine/kp-af", "target", json!(AF_ORIGIN + ranged(-4000.0, 4000.0)?.round() as i64))),
        _ => Err(Error::Refused(format!("unknown knob {name}: scene-ev, temp-c, roll, subject"))),
    }
}

/// One QMP command on a fresh connection (greeting, capabilities, qom-set); QEMU takes one QMP client at a time.
pub async fn set(name: &str, v: &Value) -> Result<()> {
    let (path, prop, value) = qom_args(name, v)?;
    let sock = QMP.get().ok_or_else(|| Error::Refused("not in --emu mode".into()))?;
    static ONE: tokio::sync::Mutex<()> = tokio::sync::Mutex::const_new(());
    let _one = ONE.lock().await; // QEMU serves one QMP client per socket: two knobs at once must queue
    let work = async {
        let s = tokio::net::UnixStream::connect(sock).await?;
        let (r, mut w) = s.into_split();
        let mut r = BufReader::new(r).lines();
        r.next_line().await?; // greeting
        let cmds = [json!({"execute": "qmp_capabilities"}), json!({"execute": "qom-set", "arguments": {"path": path, "property": prop, "value": value}})];
        let mut last = Value::Null;
        for c in cmds {
            w.write_all(format!("{c}\n").as_bytes()).await?;
            loop {
                let line = r.next_line().await?.ok_or_else(|| std::io::Error::other("closed"))?;
                let m: Value = serde_json::from_str(&line).unwrap_or(Value::Null);
                if m.get("event").is_none() {
                    last = m;
                    break;
                }
            }
        }
        std::io::Result::Ok(last)
    };
    let reply = tokio::time::timeout(Duration::from_secs(5), work)
        .await
        .map_err(|_| Error::Usb("QMP: no answer".into()))?
        .map_err(|e| Error::Usb(format!("QMP {}: {e}", sock.display())))?;
    match reply.get("error") {
        Some(e) => Err(Error::Refused(format!("QEMU: {}", e["desc"].as_str().unwrap_or("error")))),
        None => Ok(()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn allowlist_and_ranges() {
        assert_eq!(qom_args("scene-ev", &json!(15)).unwrap().2, json!(15));
        assert_eq!(qom_args("roll", &json!(0)).unwrap().2, json!("-707,-707,0"));
        assert_eq!(qom_args("subject", &json!(-250)).unwrap().2, json!(99_750));
        assert_eq!(qom_args("temp-c", &json!(40.5)).unwrap().2, json!(40.5));
        assert_eq!(qom_args("roll", &json!(3)).unwrap().2, json!("-669,-743,0")); // docs/soc.md: 3 degrees
        for (n, v) in [("scene-ev", json!(99)), ("temp-c", json!(71)), ("roll", json!("x")), ("subject", json!(1e9)), ("kp-keys", json!(1)), ("level", json!("1,2,3"))] {
            assert!(matches!(qom_args(n, &v), Err(Error::Refused(_))), "{n}");
        }
    }
}
