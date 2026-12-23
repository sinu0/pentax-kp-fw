//! Time-lapse exposure ramping (day to night and back) for the interval job: the control rule alone, no camera.
//! All values are the camera's own exposure codes, 8 per EV (Tv 68 = 1 s, higher = faster; Sv 32 = ISO 100).
//! The first frame sets how bright the pictures are (the owner's exposure against the meter); from then on the
//! exposure keeps that distance to the light, through a low-pass filter, a dead band and one step per frame.
use serde::Deserialize;

use crate::exposure::{iso, shutter, shutter_secs};

/// What one frame needs besides the exposure, in seconds: half press, writing, looking for the file, the dial.
/// shortcut: a guess (QEMU: ~7 s on a busy host); measure on the KP. Too small only makes frames late, none is lost.
pub const GAP_S: f64 = 4.0;
/// Time constant of the light filter: a cloud of a few seconds is not followed, a sunset (at most ~1 EV in 4
/// minutes) is followed 1/4 EV behind.
const TAU_S: f64 = 60.0;
/// The fastest shutter used: 1/6000, the KP's mechanical limit.
const TV_FASTEST: u8 = 168;
const ISO_100: u8 = 32;

/// The owner's limits, `ramp` of the interval job. The aperture is never changed.
#[derive(Deserialize, Debug, Clone, Copy, PartialEq)]
#[serde(deny_unknown_fields)]
pub struct Limits {
    /// The longest shutter; None = what the interval leaves (at most 30 s).
    #[serde(default)]
    pub shutter_max_s: Option<f64>,
    pub iso_max: u32,
}

impl Limits {
    pub fn check(&self, every_s: f64) -> std::result::Result<(), String> {
        if every_s < GAP_S + 1.0 {
            return Err(format!("ramp: the interval must be at least {} s", GAP_S + 1.0));
        }
        if self.shutter_max_s.is_some_and(|s| !(s > 0.0 && s <= 30.0 && s + GAP_S <= every_s)) {
            return Err(format!("ramp: the longest shutter must be at most 30 s and {GAP_S} s shorter than the interval"));
        }
        if !(100..=819_200).contains(&self.iso_max) {
            return Err("ramp: iso_max 100..819200".into());
        }
        Ok(())
    }
}

/// What to change before the next frame: one step of the camera, or nothing.
#[derive(Debug, PartialEq, Clone, Copy)]
pub enum Step {
    Hold,
    /// The light asks for a step, but the owner's limits (or the camera's range) are reached.
    Limit,
    /// One click of the shutter: -1 slower, 1 faster.
    Shutter(i32),
    /// The new ISO as an Sv code.
    Iso(u8),
}

pub struct Ramp {
    shutter_max_s: f64,
    iso_max: u32,
    /// The camera's EV steps: 3 or 2 per EV.
    per_ev: i32,
    alpha: f64,
    /// Exposure minus light of the first frame, and that light.
    first: Option<(f64, f64)>,
    light: f64,
    /// The same filter four times slower: the difference is the trend.
    slow: f64,
}

/// The neighbour of `code` on the camera's 1/`per_ev` EV list that goes through `base` (as `jobs::ev_code` rounds it).
pub fn neighbour(base: i32, code: u8, dir: i32, per_ev: i32) -> u8 {
    let at = |n: i32| base + (n as f64 * 8.0 / per_ev as f64).round() as i32;
    let mut n = ((code as i32 - base) as f64 * per_ev as f64 / 8.0).round() as i32;
    while (at(n) - code as i32) * dir <= 0 {
        n += dir;
    }
    at(n).clamp(0, 255) as u8
}

impl Ramp {
    pub fn new(lim: Limits, every_s: f64, per_ev: i32) -> Ramp {
        Ramp {
            shutter_max_s: lim.shutter_max_s.unwrap_or((every_s - GAP_S).min(30.0)),
            iso_max: lim.iso_max,
            per_ev,
            alpha: 1.0 - (-every_s / TAU_S).exp(),
            first: None,
            light: 0.0,
            slow: 0.0,
        }
    }

    /// After a frame: the exposure it had and the light metered just after it (`Meter::light`).
    pub fn next(&mut self, tv: u8, sv: u8, light: f64) -> Step {
        let exposure = tv as f64 - sv as f64; // higher = darker, as the light's scale
        let Some((keep, _)) = self.first else {
            (self.first, self.light, self.slow) = (Some((exposure - light, light)), light, light);
            return Step::Hold;
        };
        self.light += self.alpha * (light - self.light);
        self.slow += self.alpha / 4.0 * (light - self.slow);
        let dark = exposure - keep - self.light; // > 0: the next picture would be darker than the first
        // 3/4 of a step: after a step the light must come back a whole step before the exposure does
        if dark.abs() <= 0.75 * 8.0 / self.per_ev as f64 {
            return Step::Hold;
        }
        // shutter first when it gets dark, ISO first when it gets light: the lowest ISO that the limits allow
        if dark > 0.0 {
            let (t, s) = (neighbour(68, tv, -1, self.per_ev), neighbour(ISO_100 as i32, sv, 1, self.per_ev));
            if shutter(t).and_then(shutter_secs).is_some_and(|x| x <= self.shutter_max_s + 1e-6) {
                Step::Shutter(-1)
            } else if iso(s, false).and_then(|x| x.parse().ok()).is_some_and(|x: u32| x <= self.iso_max) {
                Step::Iso(s)
            } else {
                Step::Limit
            }
        } else if sv > ISO_100 {
            Step::Iso(neighbour(ISO_100 as i32, sv, -1, self.per_ev).max(ISO_100))
        } else if neighbour(68, tv, 1, self.per_ev) <= TV_FASTEST {
            Step::Shutter(1)
        } else {
            Step::Limit
        }
    }

    /// `light -2.0 EV, falling`: the filtered light against the first frame, and where it goes.
    pub fn trend(&self) -> String {
        let ev = (self.light - self.first.map_or(self.light, |f| f.1)) / 8.0;
        let d = self.light - self.slow;
        format!("light {:+.1} EV, {}", ev + 0.0, if d > 1.0 { "rising" } else if d < -1.0 { "falling" } else { "steady" })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const LIM: Limits = Limits { shutter_max_s: Some(4.0), iso_max: 3200 };

    /// A camera at 1/500 ISO 100 every 10 s under `light(i)` (EV from the start); the exposure of each frame.
    fn run(lim: Limits, start: (u8, u8), frames: usize, light: impl Fn(usize) -> f64) -> (Vec<(u8, u8)>, Vec<Step>, Ramp) {
        let mut r = Ramp::new(lim, 10.0, 3);
        let (mut tv, mut sv) = start;
        let (mut seen, mut steps) = (vec![], vec![]);
        for i in 0..frames {
            seen.push((tv, sv));
            let s = r.next(tv, sv, 100.0 + (light(i) * 8.0).round()); // the meter counts in 1/8 EV
            match s {
                Step::Shutter(d) => tv = neighbour(68, tv, d, 3),
                Step::Iso(c) => sv = c,
                Step::Hold | Step::Limit => {}
            }
            steps.push(s);
        }
        (seen, steps, r)
    }

    fn exposures(seen: &[(u8, u8)]) -> Vec<i32> {
        seen.iter().map(|&(t, s)| t as i32 - s as i32).collect()
    }

    #[test]
    fn camera_lists() {
        let walk = |base, from, dir, per| (0..4).scan(from, |c, _| { *c = neighbour(base, *c, dir, per); Some(*c) }).collect::<Vec<_>>();
        assert_eq!(walk(68, 124, -1, 3), [121, 119, 116, 113]); // as the front dial in QEMU
        assert_eq!(walk(68, 124, -1, 2), [120, 116, 112, 108]);
        assert_eq!(walk(32, 32, 1, 3), [35, 37, 40, 43]);
        assert_eq!((neighbour(68, 128, 1, 3), neighbour(68, 128, -1, 3)), (129, 127)); // 1/180 is off the 1/3 list
    }

    #[test]
    fn sunset_and_sunrise() {
        // 10 EV in 50 minutes, one frame every 10 s
        let fall = |i: usize| -(i.min(300) as f64) / 30.0;
        let (seen, _, r) = run(LIM, (140, 32), 340, fall);
        let e = exposures(&seen);
        assert!(e.windows(2).all(|w| (0..=3).contains(&(w[0] - w[1]))), "one direction, at most 1/3 EV a frame: {e:?}");
        for (i, x) in e.iter().enumerate() {
            let off = (x - 108) as f64 / 8.0 - fall(i);
            assert!((-0.3..=0.7).contains(&off), "frame {i}: {off:+.2} EV from the first picture's brightness");
        }
        // 1/500 to 4 s is 11 EV: no ISO needed. With 1/4 s at most, the shutter goes first and ISO does the rest
        assert_eq!(seen.last().unwrap().1, 32);
        assert!(r.trend().starts_with("light -10.0 EV"), "{}", r.trend());
        let (seen, ..) = run(Limits { shutter_max_s: Some(0.25), ..LIM }, (140, 32), 340, fall);
        let turn = seen.iter().position(|s| s.1 > 32).unwrap();
        assert!(seen[..turn].iter().all(|s| s.1 == 32) && seen[turn..].iter().all(|s| s.0 == 84), "{seen:?}");
        // and back in the morning: ISO down first, then the shutter
        let night = *seen.last().unwrap();
        let (seen, ..) = run(Limits { shutter_max_s: Some(0.25), ..LIM }, night, 340, |i| -fall(i));
        assert!(exposures(&seen).windows(2).all(|w| (0..=3).contains(&(w[1] - w[0]))), "{seen:?}");
        let turn = seen.iter().position(|s| s.0 > 84).unwrap();
        assert!(seen[turn].1 == 32 && seen.last().unwrap().0 >= 137, "{seen:?}");
    }

    #[test]
    fn passing_clouds() {
        // 0.7 EV for 20 s: nothing changes
        let (_, steps, _) = run(LIM, (140, 32), 60, |i| if (10..12).contains(&i) { -0.7 } else { 0.0 });
        assert!(steps.iter().all(|s| *s == Step::Hold), "{steps:?}");
        // 2 EV for 5 minutes: down once, back once, and the first exposure again (to a step)
        let (seen, ..) = run(LIM, (140, 32), 120, |i| if (10..40).contains(&i) { -2.0 } else { 0.0 });
        let e = exposures(&seen);
        let mut dirs: Vec<i32> = e.windows(2).map(|w| (w[1] - w[0]).signum()).filter(|d| *d != 0).collect();
        dirs.dedup();
        assert_eq!(dirs, [-1, 1], "{e:?}");
        assert!((e[0] - e[119]).abs() <= 3 && e.iter().all(|x| e[0] - x <= 18), "{e:?}");
    }

    #[test]
    fn a_light_switched_on() {
        let (seen, ..) = run(LIM, (52, 56), 60, |i| if i >= 5 { 5.0 } else { 0.0 });
        let e = exposures(&seen);
        assert!(e.windows(2).all(|w| (0..=3).contains(&(w[1] - w[0]))), "no jump, no overshoot: {e:?}");
        assert!((e[59] - e[0] - 40).abs() <= 2, "{e:?}");
    }

    #[test]
    fn steady_light_changes_nothing() {
        // +-1/8 EV of noise on every reading, also on the first one, which sets the brightness
        for first in [-0.125, 0.0, 0.125] {
            let mut x = 7u32;
            let noise: Vec<f64> = (0..1000).map(|_| { x = x.wrapping_mul(1_664_525).wrapping_add(1_013_904_223); ((x >> 16) % 3) as f64 / 8.0 - 0.125 }).collect();
            let (_, steps, r) = run(LIM, (124, 40), 1000, |i| if i == 0 { first } else { noise[i] });
            assert!(steps.iter().all(|s| *s == Step::Hold), "{first}");
            assert!(r.trend().ends_with("steady"));
        }
    }

    #[test]
    fn limits() {
        let lim = Limits { shutter_max_s: Some(1.0), iso_max: 400 };
        let (seen, steps, _) = run(lim, (76, 32), 230, |i| if i < 100 { -(i as f64) / 10.0 } else { (-10.0 + (i - 100) as f64 / 10.0).min(0.0) });
        assert_eq!((seen[99], steps[99]), ((68, 48), Step::Limit)); // 1 s ISO 400
        assert_eq!(seen.iter().map(|s| s.0).min(), Some(68));
        assert_eq!(seen.iter().map(|s| s.1).max(), Some(48));
        // the light comes back: nothing changes until it is above what the limits could expose for, then all the way
        assert!(seen[100..165].iter().all(|s| *s == (68, 48)), "{seen:?}");
        assert!(seen[229].1 == 32 && seen[229].0 >= 73, "{:?}", seen[229]);
        // the fast end: 1/5000 is the last 1/3 step below 1/6000
        let (seen, steps, _) = run(LIM, (159, 32), 60, |i| i as f64 / 5.0);
        assert_eq!((seen[59], steps[59]), ((167, 32), Step::Limit));
        // the owner's shutter names are the camera's: 15" and 30" are 16 s and 32 s long
        let (seen, ..) = run(Limits { shutter_max_s: Some(15.0), iso_max: 100 }, (52, 32), 100, |i| -(i as f64) / 5.0);
        assert_eq!(seen[99], (36, 32));
    }

    #[test]
    fn job_limits() {
        let ok = |s, iso_max, every| Limits { shutter_max_s: s, iso_max }.check(every).is_ok();
        assert!(ok(None, 3200, 5.0) && ok(Some(6.0), 100, 10.0) && ok(Some(30.0), 3200, 34.0));
        assert!(!ok(None, 3200, 4.0) && !ok(Some(7.0), 100, 10.0) && !ok(Some(31.0), 100, 60.0) && !ok(Some(0.0), 100, 60.0) && !ok(None, 50, 10.0));
        // no limit given: the interval's
        assert_eq!((Ramp::new(Limits { shutter_max_s: None, iso_max: 100 }, 10.0, 3).shutter_max_s), 6.0);
    }
}
