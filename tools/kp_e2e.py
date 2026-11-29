"""End-to-end checks on the REAL Pentax KP, run together with the owner at milestones (`./kp e2e`).

Talks only to a running KP Studio (`./kp studio --allow-shoot`, http://127.0.0.1:8732/), so the camera stays visible in
the browser the whole time. Each case says what the owner does, waits for Enter, checks what a program can check
(GUI modes, files, the agent's RAM, logs) and asks y/n for what only eyes can check. Nothing here writes settings,
NAND or flash; the shots write files to the card. Results go to ext/e2e/<date>-<time>.md.

    ./kp e2e                  every group in order but levers (lever switching only when named: ./kp e2e levers)
    ./kp e2e smoke shoot      only these groups
    ./kp e2e --list           the groups and their cases

Live view is entered once for all the cases that need it (feed, shoot): each entry works the mirror and shutter.
Groups (milestones): smoke (after every deploy), levers (only when named), feed, shoot, launcher, catcher (last: it
parks a test task), mods (one runtime mod at a time, turned on live in RAM through the agent: no MODS.INI, no power
cycle; each word is checked to hold stock first and put back after; the effect is measured from a file the owner makes,
or checked by eye; the patch table is tools/mods_patches.json, made in QEMU by tests/test_qemu_mods_each.py --save):
    ./kp e2e mods                     every mod
    ./kp e2e mods:zebra_high          one mod
A bug found here is first made to show in QEMU (fix the emulator if it hides it), then fixed in the mod, with a QEMU
test keeping it fixed (docs/kp-e2e.md).
"""
import json
import re
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools import mods_ini  # noqa: E402
sys.path.insert(0, str(ROOT / "mods/assets/kphb"))
import build  # noqa: E402  (relocate: modules are moved into pool blocks)
STUDIO = "http://127.0.0.1:8732"
LV_MODES = (3, 12)   # live view (and movie standby) 3; 12 is composition adjustment before live view (setting on)


class Fail(Exception):
    pass


class Skip(Exception):
    pass


# --- Studio API ---

def api(path, body=None, timeout=30, raw=False):
    req = urllib.request.Request(STUDIO + path, data=None if body is None else json.dumps(body).encode(),
                                 headers={"content-type": "application/json"}, method="GET" if body is None else "POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            data = r.read()
    except urllib.error.HTTPError as e:
        raise Fail(f"{path}: HTTP {e.code} {e.read()[:200].decode(errors='replace')}")
    except OSError as e:
        raise Fail(f"{path}: {e} (is `./kp studio --allow-shoot` running?)")
    return data if raw else json.loads(data)


def state():
    return api("/api/state")


def cmd(*lines):
    return api("/api/cmd", {"lines": list(lines)})["out"]


def lever(key, down):
    api("/api/key", {"key": key, "action": "down" if down else "up"})


def wait_mode(modes, secs=15):
    end, m = time.monotonic() + secs, None
    while time.monotonic() < end:
        m = state().get("gui_mode")
        if m in modes:
            return m
        time.sleep(0.3)
    raise Fail(f"GUI mode {m}, expected one of {modes} within {secs} s")


def wait_change(old, secs=20):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        if state().get("gui_mode") != old:
            return
        time.sleep(0.2)
    raise Fail(f"GUI mode stayed {old} for {secs} s")


def enter(key):
    """Hold the lever at `key` (live, movie) and wait for live view or movie standby (mode 3); on the composition
    adjustment screen (12) press OK, as the owner does."""
    old = state().get("gui_mode")
    lever(key, True)
    if old in LV_MODES:
        wait_change(old)
    if wait_mode(LV_MODES, 25) == 12:
        api("/api/key", {"key": "ok"})
        wait_mode((3,), 10)
    return 3


def leave(key):
    lever(key, False)
    wait_mode((1,), 20)


# Each LV entry flips the mirror and works the shutter, so the cases share one LV block: lv_on() keeps live view on
# from case to case, lv_off() ends it (before a case that needs the status screen, and at the end of the run).
_lv = False


def lv_on():
    global _lv
    if not (_lv and state().get("gui_mode") == 3):
        enter("live")
        _lv = True


def lv_off():
    global _lv
    if _lv:
        leave("live")
        _lv = False


def peek(addr, n):
    out = bytearray()
    for a in range(addr, addr + n, 256):
        text = cmd(f"peek {a:#x} {min(256, addr + n - a)}")
        for line in text.splitlines():
            m = re.match(r"\s*[0-9a-f]{8}:((?: [0-9a-f]{2})+)", line)
            if m:
                out += bytes(int(x, 16) for x in m.group(1).split())
    return bytes(out[:n])


def card_file(path):
    return api("/api/file?" + urllib.parse.urlencode({"path": path}), timeout=120, raw=True)


def files(folder):
    return {e["name"]: e["size"] for e in api("/api/ls?" + urllib.parse.urlencode({"path": folder}))["entries"]}


def dcim_files():
    out = {}
    for d in [e["name"] for e in api("/api/ls?path=C:%5CDCIM")["entries"] if e["dir"]]:
        for n, s in files(f"C:\\DCIM\\{d}").items():
            out[f"{d}/{n}"] = s
    return out


def ask(q, can_skip=False):
    while True:
        a = input(f"    {q} [y/n{'/s = cannot check now' if can_skip else ''}] ").strip().lower()
        if a in ("y", "t", "n") or (can_skip and a == "s"):
            return None if a == "s" else a != "n"


def need(cond, msg):
    if not cond:
        raise Fail(msg)


def kphb_where():
    """The agent's `kphb` line: (address of the loader's shared words, {MODULE: (base, image + bss bytes)})."""
    out = cmd("kphb")
    m = re.search(r"shared=0x([0-9a-f]+)", out)
    need(m, f"kphb: {out.strip()} (an old loader or agent on the card)")
    mods = {k: (int(b, 16), int(n)) for k, b, n in re.findall(r" ([A-Z0-9_]+)=0x([0-9a-f]+)\+(\d+)", out)}
    return int(m.group(1), 16), mods


def module_intact(name, card_name):
    """The module's code in RAM equals its file on the card moved to where the loader put it (first 2 KB)."""
    blob = card_file(f"C:\\KPHB\\{card_name}")
    link, size, flags = (int.from_bytes(blob[o:o + 4], "little") for o in (8, 12, 24))
    img = bytearray(blob[32:32 + size])
    load = link
    if flags & build.KPHB_FLAG_RELOC:
        n = int.from_bytes(blob[32 + size:36 + size], "little")
        load = kphb_where()[1].get(name, (None, 0))[0]
        need(load is not None, f"{name} is not in the loader's module table")
        build.relocate(img, list(memoryview(blob[36 + size:36 + size + 4 * n]).cast("I")), load - link)
    n = min(2048, size)
    return peek(load, n) == bytes(img[:n]), f"{name} {load:#x}"


# --- cases: (group, title, what the owner does, function) ---

def c_alive():
    s = state()
    need(s.get("connected"), f"not connected: {s.get('error')}")
    up = s["uptime_ms"] / 1000
    return f"mode {s['gui_mode']} {s['gui_mode_name']}, uptime {up:.0f} s, battery {s['battery']}, board {s['board']}"


def c_catcher():
    shared, mods = kphb_where()
    base, size = mods.get("AGENT", (0, 0))
    ptr = int.from_bytes(peek(0x41011B80, 4), "little")
    need(base <= ptr < base + size, f"fault handler pointer {ptr:#x} is not the agent's (catcher off)")
    mark = peek(shared, 4)
    need(mark == b"KCRS", f"crash mark {mark!r} (menu cannot show the blue screen)")
    return f"handler {ptr:#x}"


def c_modules():
    notes = []
    for name, f in (("AGENT", "AGENT.KPHB"), ("MENU", "MENU.KPHB")):
        ok, where = module_intact(name, f)
        need(ok, f"{where}: code in RAM differs from the card file (old build loaded, or overwritten)")
        notes.append(where)
    return "code = card files: " + ", ".join(notes)


def c_patcher_log():
    log = card_file("C:\\KPHB\\PATCHER.LOG").decode(errors="replace")
    totals = re.findall(r"TOTAL ok=(\d+) err=(\d+)", log)
    need(len(totals) == 1, f"{len(totals)} TOTAL lines (an old tail?)")
    need(totals[0][1] == "0", f"patcher errors: {totals[0]}")
    return f"TOTAL ok={totals[0][0]} err=0"


def c_log_disk():
    logs = sorted((ROOT / "ext/studio-session").glob("*/camera.log"))
    need(logs, "no ext/studio-session/*/camera.log")
    n0 = logs[-1].stat().st_size
    cmd("ping")
    time.sleep(3)
    return f"{logs[-1].relative_to(ROOT)}: {logs[-1].stat().st_size} B (was {n0})"


def c_exposure():
    e = api("/api/exposure")
    print(f"    Studio reads: mode {e.get('mode')}, {e.get('shutter')}, {e.get('aperture')}, ISO {e.get('iso')}, "
          f"EV {e.get('ev')}, battery {e.get('battery')}")
    need(ask("Does this match the camera's status screen?"), "exposure read-out differs from the camera")
    return f"{e.get('mode')} {e.get('shutter')} {e.get('aperture')} ISO {e.get('iso')}"


def c_lv_lever():
    old = state()["gui_mode"]
    lever("live", True)
    m = wait_mode(LV_MODES, 25)
    if m == 12:
        api("/api/key", {"key": "ok"})
        wait_mode((3,), 10)
    leave("live")
    return f"{'composition adjustment (12), OK, ' if m == 12 else ''}live view (3), back to 1 (from {old})"


def c_movie_lever():
    enter("movie")
    leave("movie")
    return "movie standby (3), back to 1"


def c_lv_movie_cycles():
    enter("live")
    lever("live", False); enter("movie"); time.sleep(1)   # the switch passes through mode 0 for seconds on the KP
    lever("movie", False); enter("live"); time.sleep(1)
    m = state()["gui_mode"]
    leave("live")
    for name, f in (("AGENT", "AGENT.KPHB"), ("MENU", "MENU.KPHB")):
        ok, where = module_intact(name, f)
        need(ok, f"{where} changed in RAM after an LV/movie cycle")
    return f"LV -> movie -> LV, live view in {m}, modules intact"


def c_physical_after():
    lv_off()
    need(state()["gui_mode"] == 1, "not on the status screen")
    print("    Now: flip the lever to LV, then back to still; press MENU, then MENU again.")
    input("    Enter when done ")
    need(ask("Did the lever switch live view on and off, and MENU open and close the camera menu?"),
         "the camera's own controls misbehave after agent holds")
    return "lever and MENU work"


def c_feed():
    lv_on()
    time.sleep(4)
    s = state()
    fps, kb = s.get("fps") or 0, s.get("lv_usb_kb")
    need(fps >= 30, f"{fps} FPS in live view (expected >= 30; is the Studio tab open on Studio?)")
    need(kb is not None and kb < 200, f"{kb} KB per LV frame: not HW JPEG")
    return f"{fps:.0f} FPS, {kb} KB/frame"


def c_hud():
    lv_on()
    print("    In Studio: HUD layer (key 1); live view is on.")
    need(ask("Clean picture with Studio's HUD?"), "HUD in live view")
    lv_off()
    need(ask("Live view is off now: the camera's full status screen in Studio, OSD lit, HUD dashed?"), "HUD/OSD switch")
    return "HUD in LV, camera OSD outside"


def shoot_once():
    before = dcim_files()
    t0 = time.monotonic()
    r = api("/api/shoot", {}, timeout=60)
    after = dcim_files()
    new = sorted(set(after) - set(before))
    need(r.get("file") or new, "no new file after the shot")
    return new, time.monotonic() - t0


def c_shot_status():
    lv_off()
    need(state()["gui_mode"] == 1, "not on the status screen")
    new, dt = shoot_once()
    wait_mode((1,))
    return f"{', '.join(new)} in {dt:.1f} s"


def c_shot_lv():
    lv_on()
    out = []
    for _ in range(3):
        new, dt = shoot_once()
        wait_mode(LV_MODES, 20)
        out.append(f"{','.join(new)} {dt:.1f}s")
    return "; ".join(out)


def c_shot_lv_af():
    lv_on()
    print("    Set AF (not MF) on the lens/body, aim at something with contrast.")
    input("    Enter when ready ")
    try:
        new, dt = shoot_once()
    except Fail as e:
        raise Fail(f"{e} (known: Studio holds the full press 150 ms; contrast AF may need longer)")
    return f"{','.join(new)} in {dt:.1f} s"


def c_menu():
    lv_off()
    need(state()["gui_mode"] == 1, "not on the status screen")
    print("    Hold GREEN+INFO: the KPHB menu opens. INFO walks Apps, Mods, Info, Crash; MENU closes it.")
    input("    Enter when done ")
    need(ask("Menu opened, the Info tab did not flicker, the Crash tab showed the last crash or 'no crash caught'?"),
         "launcher menu")
    return "menu ok"


def c_crash():
    before = card_file("C:\\KPHB\\CRASH.TXT") if "CRASH.TXT" in files("C:\\KPHB") else b""
    out = cmd("crashtest")
    tid = re.search(r"ok task (\d+)", out)
    need(tid, f"crashtest: {out.strip()}")
    time.sleep(2)
    need(state().get("connected") and "ping ok" in cmd("ping"), "the agent stopped answering after the fault")
    after = card_file("C:\\KPHB\\CRASH.TXT")
    need(after != before and f"task {tid.group(1)} parked".encode() in after, "CRASH.TXT not written")
    need(ask("A blue screen ':( KPHB caught an error' on the camera? Close it with MENU (twice if the camera menu opens)."),
         "no blue screen")
    return f"task {tid.group(1)} parked, CRASH.TXT written, blue screen"


# --- mods: one at a time, over USB (Studio stopped) ---

# Not turned on live: the USB mode would cut Studio's link (tests/test_qemu_mods_each.py checks it at boot).
BOOT_ONLY = {"usb_normal": "changes what the camera offers on USB: live it would cut Studio's link; boot-tested in QEMU",
             "debug_banner": "the status screen keeps the label it built at boot: turned off live on the KP, the "
                             "'DebugMode' box did not come back after an INFO panel and a MENU round trip (2026-11-27)"}
# Mods that harm the camera when tried: never turned on by this tool (docs/handoff.md, owner A/B on the KP).
UNSAFE = {"movie_progressive": "hangs 1080 recording on the KP (Index Of Bank ERROR, FAIL STOP, battery pull; 2026-11-29)"}
MOD_LOOK = {
    "bitrate_factor_pct": "Record 10 s of movie: the MOV should be about 1.5x the stock size for the same scene.",
    "no_25min_limit": "Not checkable quickly (a recording past 25 min); patches only.",
    "zebra_high": "Turn Highlight Alert on, live view on a bright scene: the zebra starts at 235 (earlier than stock).",
    "zebra_low": "Highlight Alert on, live view: dark areas below 16 blink too.",
    "movie_af_speed": "Movie standby, AF.C: focus follows a moving subject faster than stock.",
    "movie_af_wobble_pct": "Movie standby, AF.C: the focus wobble (hunting) is smaller than stock.",
    "lv_af_speed": "Live view, AF on a screw-drive lens: the focus drive moves faster.",
    "focus_limit_pulses": "AF from near to far: the lens stops searching after a shorter travel.",
    "eye_af_side": "Live view, AF area face detection, a face: the frame sits on the right eye.",
    "afc_sensitivity": "Viewfinder AF.C, an object crossing in front: the AF jumps to it at once (5: snappy).",
    "astrotracer_speed_pct": "Needs the O-GPS1 unit; patches only.",
    "custom_image_radiant": "Custom Image Radiant: the look is KF's Satobi (warmer, softer than stock Radiant).",
    "custom_image_mono": "Custom Image Muted: pictures come out monochrome (Hard).",
    "crop_43_mode": "Crop menu: the 4:3 entry gives a 1.7x crop.",
    "movie_progressive": "Movie 1080 60: the file is 1080p60 (progressive), not 1080i.",
    "debug_banner": "Status screen: the red 'DebugMode' box is gone, a '.' sits in the bottom-right corner.",
}
def media(path, *entries):
    """ffprobe's first video stream fields (width, height, field_order, ...) and the format's bit_rate, duration."""
    r = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                        f"stream={','.join(entries)}:format=bit_rate,duration", "-of", "json", str(path)],
                       capture_output=True, text=True)
    j = json.loads(r.stdout or "{}")
    return {**(j.get("streams") or [{}])[0], **j.get("format", {})}


def saturation(path):
    """Mean saturation of the picture (ffmpeg signalstats SATAVG; 0 for a grey picture)."""
    r = subprocess.run(["ffmpeg", "-v", "error", "-i", str(path), "-vf", "scale=800:-1,signalstats,metadata=print:file=-",
                        "-f", "null", "-"], capture_output=True, text=True)
    m = re.search(r"SATAVG=([\d.]+)", r.stdout + r.stderr)
    return float(m.group(1)) if m else None


def colour(path):
    """(mean saturation, mean U, mean V) of the picture, rounded (ffmpeg signalstats)."""
    r = subprocess.run(["ffmpeg", "-v", "error", "-i", str(path), "-vf", "scale=800:-1,signalstats,metadata=print:file=-",
                        "-f", "null", "-"], capture_output=True, text=True)
    v = [re.search(rf"{k}=([\d.]+)", r.stdout) for k in ("SATAVG", "UAVG", "VAVG")]
    return tuple(round(float(m.group(1)), 2) for m in v) if all(v) else None


def look_differs(on, off):
    """Two pictures of the same still scene look different: mean saturation or chroma apart by more than shot noise."""
    return on is not None and off is not None and max(abs(a - b) for a, b in zip(on, off)) > 1.0


def jpg_size(f):
    m = media(f, "width", "height")
    return m.get("width"), m.get("height")


# Mods checked fully by the tool: Studio takes a picture with the mod on and one with it off (live, no power cycle)
# and the two JPEGs are measured. The camera settings they need are set once by the owner (MODS_SETUP): the tool does
# not change settings. (what it needs, measure, expected with the mod on, expected off)
MOD_SHOT = {
    "custom_image_mono": ("Custom Image Blady (Muted)", saturation,
                          lambda on, off: on is not None and off is not None and on < 1.5 <= off),
    "crop_43_mode": ("aspect 4:3, size L", jpg_size, lambda on, off: on == (3520, 2352) and off == (5312, 3984)),
    "custom_image_radiant": ("Custom Image Promienny (Radiant)", colour, look_differs),
}
MODS_SETUP = ("Custom Image Blady (Muted), aspect ratio 4:3, JPEG size L (JPEG or RAW+JPEG), MF, a still colourful "
              "scene, status screen")


def shot_jpg(key, tag):
    """A picture through Studio; its JPG, or with RAW only the DNG's embedded preview (720x480, Custom Image applied)."""
    wait_mode((1,))
    before = dcim_files()
    new, _ = shoot_once()
    end = time.monotonic() + 8   # with RAW+JPEG the JPG lands after the DNG Studio reports
    while not (jpg := [f for f in new if f.upper().endswith(".JPG")]) and time.monotonic() < end:
        time.sleep(1)
        new = sorted(set(dcim_files()) - set(before))
    pick = (jpg or [f for f in new if f.upper().endswith(".DNG")] or [None])[-1]
    need(pick, f"no JPG or DNG among {new}")
    dst = ROOT / "ext/e2e/mods" / f"{key}-{tag}-{pick.replace('/', '-')}"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(card_file("C:\\DCIM\\" + pick.replace("/", "\\")))
    if dst.suffix.upper() == ".DNG":
        prev = dst.with_suffix(".preview.jpg")
        prev.write_bytes(subprocess.run(["exiftool", "-b", "-PreviewImage", str(dst)], capture_output=True).stdout)
        need(prev.stat().st_size, f"{dst.name}: no embedded preview")
        return prev
    return dst


def mod_shots(key, patches):
    needs, measure, ok = MOD_SHOT[key]
    mod_set(patches, True)
    on = measure(shot_jpg(key, "on"))
    mod_set(patches, False)
    off = measure(shot_jpg(key, "off"))
    print(f"    mod on: {on}; mod off: {off} (pictures in ext/e2e/mods/)")
    need(ok(on, off), f"mod on {on}, off {off}: not the expected difference (is the camera set to {needs}?)")
    return f"on {on}, off {off}"


def c_mods_setup():
    print(f"    Set once on the camera: {MODS_SETUP}.")
    input("    Enter when set ")
    need(state()["gui_mode"] == 1, "not on the status screen")
    return MODS_SETUP


def p_progressive(f):
    m = media(f, "width", "height", "field_order", "r_frame_rate")
    need(m.get("field_order") == "progressive", f"field order {m.get('field_order')} ({m.get('r_frame_rate')})")
    return f"{m.get('width')}x{m.get('height')} {m.get('r_frame_rate')} progressive"


def p_bitrate(f):
    m = media(f, "width", "height", "r_frame_rate")
    mbit = int(m.get("bit_rate") or 0) / 1e6
    need(mbit > 22, f"{mbit:.1f} Mbit/s over {float(m.get('duration') or 0):.0f} s: within stock (top tier 21)")
    return f"{mbit:.1f} Mbit/s ({m.get('width')}x{m.get('height')} {m.get('r_frame_rate')}; stock top tier 21)"


# Mods whose effect a program measures from a movie the owner records: (what to do, file extension, check).
MOD_PROBE = {
    "movie_progressive": ("Movie 1920x1080 60i/50i setting; record about 10 s (lever to movie by hand, then back).",
                          ".MOV", p_progressive),
    "bitrate_factor_pct": ("Movie 1080 at the best quality (3 stars), a detailed scene; record about 10 s "
                           "(lever to movie by hand, then back).", ".MOV", p_bitrate),
}


def poke(va, size, val):
    if size == 2:   # poke32 is word-wide: merge the half-word into its word
        a, sh = va & ~3, (va & 2) * 8
        w = int.from_bytes(peek(a, 4), "little")
        va, val = a, (w & ~(0xFFFF << sh)) | (val << sh)
    out = cmd(f"poke32 {va:#x} {val:#x}")
    need(" ok 0x" in f" {out}", f"poke32 {va:#x}: {out.strip()}")


def mod_state(patches):
    """'on' when every patched word holds the mod's value, 'off' when every one holds stock, else Fail."""
    got = [int.from_bytes(peek(va, size), "little") for _, va, size, _, _ in patches]
    if all(g == new for g, (*_, new) in zip(got, patches)):
        return "on"
    if all(g == old for g, (*_, old, _) in zip(got, patches)):
        return "off"
    raise Fail("RAM holds neither stock nor the mod: " + "; ".join(
        f"{t} @{va:#x}={g:#x} (stock {o:#x}, mod {n:#x})" for g, (t, va, _, o, n) in zip(got, patches) if g not in (o, n)))


def mod_set(patches, on):
    """Turn a mod on or off in RAM, live (the patcher's own words, checked before and read back after)."""
    if mod_state(patches) == ("on" if on else "off"):
        return
    for tag, va, size, old, new in patches:
        poke(va, size, new if on else old)
    need(mod_state(patches) == ("on" if on else "off"), "the words did not all take")


def mod_probe(key):
    todo, ext, check = MOD_PROBE[key]
    before = dcim_files()
    print(f"    Now: {todo}")
    input("    Enter when done ")
    new = sorted(f for f in set(dcim_files()) - set(before) if f.upper().endswith(ext))
    need(new, f"no new {ext} on the card")
    dst = ROOT / "ext/e2e/mods" / f"{key}-{new[-1].replace('/', '-')}"
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(card_file("C:\\DCIM\\" + new[-1].replace("/", "\\")))
    print(f"    {dst.relative_to(ROOT)}")
    return check(dst)


def mod_case(key, line, patches):
    def run():
        if key in UNSAFE:
            raise Skip("unsafe: " + UNSAFE[key])
        if key in BOOT_ONLY:
            raise Skip(BOOT_ONLY[key])
        was = mod_state(patches)
        boot = "on from boot (MODS.INI): no off -> on contrast in this case; " if was == "on" else ""
        mod_set(patches, True)
        try:
            print(f"    {line}: {len(patches)} words on in RAM, live" + (" (already on from boot)" if was == "on" else ""))
            if key in MOD_SHOT:
                return f"{boot}{len(patches)} words; {mod_shots(key, patches)}"
            if key in MOD_PROBE:
                return f"{boot}{len(patches)} words; {mod_probe(key)}"
            print(f"    Look: {MOD_LOOK.get(key, 'no visible check known')}")
            seen = ask("Is the effect there?", can_skip=True)
            need(seen is not False, "the words are on in RAM, but the effect is not there")
            return f"{boot}{len(patches)} words" + ("" if seen else ", effect not checked")
        finally:
            mod_set(patches, was == "on")
    return run


CASES = [
    ("smoke", "Camera connected, agent running", "Camera on, status screen, cable in, Studio open.", c_alive),
    ("smoke", "Exception catcher installed", "Nothing.", c_catcher),
    ("smoke", "AGENT and MENU in RAM equal the card files", "Nothing.", c_modules),
    ("smoke", "PATCHER.LOG: one TOTAL, no errors", "Nothing.", c_patcher_log),
    ("smoke", "Camera log kept on disk", "Nothing.", c_log_disk),
    ("smoke", "Exposure read-out", "Look at the camera's status screen.", c_exposure),
    ("levers", "LV through the agent", "Hands off; lever on still.", c_lv_lever),
    ("levers", "Movie through the agent", "Hands off.", c_movie_lever),
    ("levers", "LV -> movie -> LV, modules intact", "Hands off (about 15 s).", c_lv_movie_cycles),
    ("levers", "Physical lever and MENU after agent holds", "You use the camera's own controls.", c_physical_after),
    ("shoot", "Shot from the status screen", "MF or a focused scene; hands off.", c_shot_status),
    ("feed", "LV feed: HW JPEG, >= 30 FPS", "Studio tab open in the browser, hands off.", c_feed),
    ("shoot", "3 shots from live view", "MF; hands off.", c_shot_lv),
    ("shoot", "Shot from live view with AF", "AF on, a contrasty target.", c_shot_lv_af),
    ("feed", "HUD in LV, camera OSD outside (ends live view)", "Watch Studio.", c_hud),
    ("launcher", "KPHB menu (GREEN+INFO)", "You open and close the menu.", c_menu),
    ("catcher", "crashtest: blue screen, camera runs on", "Watch the camera's LCD.", c_crash),
] + [("mods", "Camera set for the mods group", "Set the camera as asked, once.", c_mods_setup)] + [
    ("mods", f"mod {key} ({label}) on, live", "Watch the camera; you make the file or look.", mod_case(key, line, patches))
     for key, label, line, patches in mods_ini.live()]
GROUPS = list(dict.fromkeys(g for g, *_ in CASES))
ON_REQUEST = ("levers",)   # lever switching wears the camera (mirror, shutter): only when named


def main(argv):
    if "--list" in argv:
        for g in GROUPS:
            print(g)
            for gg, title, todo, _ in CASES:
                if gg == g:
                    print(f"  - {title}  ({todo})")
        return 0
    want = [a for a in argv if not a.startswith("-")] or [g for g in GROUPS if g not in ON_REQUEST]
    one = {a.split(":", 1)[1] for a in want if a.startswith("mods:")}
    want = [a.split(":", 1)[0] for a in want]
    bad = [g for g in want if g not in GROUPS] + sorted(one - {k for k, *_ in mods_ini.defaults()})
    if bad:
        raise SystemExit(f"unknown {bad}; groups: {' '.join(GROUPS)}; mods: {' '.join(k for k, *_ in mods_ini.defaults())}")
    run = [c for c in CASES if c[0] in want]
    if one:   # mods:KEY: only those mods
        run = [c for c in run if c[0] != "mods" or c[3] is c_mods_setup or any(f"mod {k} (" in c[1] for k in one)]
    stamp = time.strftime("%Y-%m-%d-%H%M")
    report = ROOT / "ext/e2e" / f"{stamp}.md"
    report.parent.mkdir(parents=True, exist_ok=True)
    rows = []
    print(f"KP e2e: {len(run)} cases ({' '.join(want)}); report {report.relative_to(ROOT)}")
    for i, (g, title, todo, fn) in enumerate(run, 1):
        print(f"\n[{i}/{len(run)}] {g}: {title}\n    You: {todo}")
        a = input("    Enter = start, s = skip, q = quit ").strip().lower()
        if a == "q":
            break
        if a == "s":
            rows.append((g, title, "SKIP", ""))
            continue
        try:
            note, res = fn() or "", "PASS"
        except Skip as e:
            note, res = str(e), "SKIP"
        except Fail as e:
            note, res = str(e), "FAIL"
        except KeyboardInterrupt:
            note, res = "interrupted", "SKIP"
        print(f"    {res}: {note}")
        rows.append((g, title, res, note))
        report.write_text(f"# KP e2e {stamp}\n\n| group | case | result | note |\n|---|---|---|---|\n" +
                          "".join(f"| {g} | {t} | {r} | {n.replace('|', '/')} |\n" for g, t, r, n in rows))
    try:
        lv_off()
    except Fail as e:
        print(f"    live view did not end: {e}")
    counts = {r: sum(1 for *_, rr, _ in rows if rr == r) for r in ("PASS", "FAIL", "SKIP")}
    print(f"\n{counts['PASS']} pass, {counts['FAIL']} fail, {counts['SKIP']} skip; report {report.relative_to(ROOT)}")
    return 1 if counts["FAIL"] else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
