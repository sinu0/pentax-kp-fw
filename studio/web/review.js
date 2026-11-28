// Tether review ("flash-first") and audio cues. A new shot, from Studio's shutter or the camera's own button
// (tether "file" event), opens in the Gallery single view; beeps are synthesized with Web Audio, no audio files.
import { $, on, emit } from "./core.js";
import { CUES, tempCue, jobCue, isNewShot } from "./logic.js";

let ac = null, t = 0;
export function cue(kind) {
  if (!kind || !$("#g-sound").checked) return;
  try {
    ac ||= new AudioContext();
    if (ac.state === "suspended") ac.resume(); // created without a gesture (e.g. a physical shutter): may start suspended
    t = Math.max(ac.currentTime, t);
    for (const [f, d] of CUES[kind]) {
      const o = ac.createOscillator(), g = ac.createGain();
      o.frequency.value = f;
      g.gain.setValueAtTime(0.15, t);
      g.gain.exponentialRampToValueAtTime(0.001, t + d);
      o.connect(g).connect(ac.destination);
      o.start(t);
      o.stop(t + d);
      t += d + 0.03;
    }
  } catch { /* no audio device or autoplay blocked: silent */ }
}
for (const ev of ["pointerdown", "keydown"]) addEventListener(ev, () => { if (ac?.state === "suspended") ac.resume(); }, true);
const seen = new Set();
on("shot", (e) => {
  if (!isNewShot(seen, e.path)) return;
  cue("shot");
  if ($("#g-review").checked) emit({ type: "review", path: e.path }); // gallery.js shows it
});
on("file", (e) => emit({ type: "shot", path: e.path }));
on("shoterror", () => cue("error"));
on("job", (e) => cue(jobCue(e.state)));
let level = null, err = null;
on("state", (s) => {
  const next = s.temp_level ?? null;
  cue(tempCue(level, next));
  level = next;
  if (s.error && s.error !== err) cue("error"); // state is pushed every second: beep when the error changes
  err = s.error ?? null;
});
