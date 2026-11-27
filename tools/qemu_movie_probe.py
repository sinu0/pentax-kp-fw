"""Stage-0 probe for movie recording (docs/movie-qemu-plan.md, "S0 results"): boot the QEMU `kp` machine to the movie
lever (icount), attach gdb with logging breakpoints (r0-r2, lr at each hit), press the keys, print the gdb log.
Emulator only; probe tool, not a test. Run with `.venv/bin/python -I tools/qemu_movie_probe.py OUT KEY ...`.

    KEY            a key name (`swr`), `A+B` (together), `A>B` (A, wait for the contrast-AF line, then B)
    OUT            prefix of OUT.gdb.txt (breakpoint hits) and OUT.log.txt (the whole UART/stub log)
    env BPS        extra breakpoints `0xADDR:name,...`
    env SKIP       `0xADDR:0xTARGET,...`: at ADDR set pc = TARGET (jump over a wait; the guest then runs where it never would)
    env LEVER      `movie` (default) or `live`; EARLY=1 attaches gdb before the lever moves; PRE=ms waits before the keys
    env HOLD       ms the keys stay down (default 500)"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from emu.targets.qemu import Session
out = sys.argv[1]; seq = sys.argv[2:]
BPS = {0x406cc894: "OnActionRequest", 0x406cd8c4: "StartContrastAfMovieRec", 0x40526414: "FUN_40526414(kind=r1)",
       0x405275cc: "FUN_405275cc", 0x4052663c: "FUN_4052663c", 0x406729f0: "SetupMovieConfig",
       0x406703b8: "LV::SetMovieMode", 0x408ea30c: "MovieService::Perform", 0x408e772c: "SetupMovieMain",
       0x408e6420: "BootH264Codec", 0x408e3c8c: "StartH264Encode", 0x408ea01c: "fn_408ea01c", 0x403b5444: "ConvertH264FormatResolution",
       0x408e5e84: "MovieService::OnMessage", 0x406cdd94: "RequestRelease", 0x4067c164: "StartLiveView", 0x403a293c: "SetRequestInterrupt",
       0x408e985c: "UpdateStream", 0x4054db6c: "AllocateMovieBuffer"}
SKIP = {int(kv.split(":")[0], 16): int(kv.split(":")[1], 16) for kv in os.environ.get("SKIP", "").split(",") if kv}
for kv in os.environ.get("BPS", "").split(","):
    if kv:
        a, n = kv.split(":", 1); BPS[int(a, 16)] = n
HOLD = int(os.environ.get("HOLD", 500))
with tempfile.TemporaryDirectory() as td:
    sd = Path(td) / "sd"; sd.mkdir()
    gsock = Path(td) / "gdb"
    with Session(sdcard=sd, lens="kaf", mode="icount", args=["-d", "unimp", "-gdb", f"unix:{gsock},server=on,wait=off"]) as q:
        assert q.wait(r"New Mode Id 1$", 10_000)
        q.run(1700, turbo=True)
        if not os.environ.get("EARLY"):
            q.hold(os.environ.get("LEVER", "movie"))
            print(q.wait(r"New Mode Id 3$", 20_000))
            q.run(2000)
        cmds = ["set architecture arm", "set pagination off", "set confirm off", f"target remote {gsock}"]
        for a in SKIP: BPS.setdefault(a, f"SKIP{a:x}")
        for a, n in BPS.items():
            cmds += [f"hbreak *{a:#x}", "commands", "silent", f'printf "BP {n} r0=%x r1=%x r2=%x lr=%x\\n", $r0, $r1, $r2, $lr', *([f"set $pc = {SKIP[a]:#x}"] if a in SKIP else []), "continue", "end"]
        cmds += ["continue"]
        gf = open(f"{out}.gdb.txt", "w")
        (Path(td) / "g.cmd").write_text("\n".join(cmds) + "\n")
        g = subprocess.Popen(["gdb", "-batch", "-nx", "-x", str(Path(td) / "g.cmd")], stdout=gf, stderr=subprocess.STDOUT)
        q.run(500)
        if os.environ.get("EARLY"):
            gf.write("=== lever\n"); gf.flush()
            q.hold(os.environ.get("LEVER", "movie"))
            print(q.wait(r"New Mode Id 3$", 20_000))
            q.run(2000)
        q.run(int(os.environ.get("PRE", 0)))
        for s in seq:
            print("--- press", s, "guest ms", q.guest_ms(), flush=True)
            gf.write(f"=== press {s} at guest {q.guest_ms()}\n"); gf.flush()
            keys = s.replace(">", "+").split("+")
            for i, k in enumerate(keys):
                q.hold(k)
                if ">" in s and i < len(keys) - 1:
                    at0, t0 = len(q.log), q.guest_ms()
                    while not any("liveview: contrast AF" in l for _, l in q.log[at0:]) and q.guest_ms() - t0 < 8000: q.run(50)
                    print("AF wait", q.guest_ms() - t0, [l for _, l in q.log[at0:] if "contrast AF" in l], flush=True)
            q.run(HOLD)
            for k in keys: q.hold(k, False)
            q.run(4000)
        q.run(3000)
        g.kill()
        with open(f"{out}.log.txt", "w") as f:
            for t, l in q.log:
                f.write(f"{int(t)} {l}\n")
print(open(f"{out}.gdb.txt").read()[-6000:])
