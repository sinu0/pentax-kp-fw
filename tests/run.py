"""The test runner behind `./kp test`: runs tests/test_*NAME*.py (or the `quick` set), JOBS at a time, each in its own
process with its log in ext/<test>.log, then prints a table (test, result, seconds) and writes it to ext/test-report.txt.

    run.py [NAME|quick] [-j JOBS] [--turbo K | --no-turbo]

Tests are independent (each QEMU has its own temporary directory, QMP socket and card), so they can run side by side.
The slowest tests of earlier runs (ext/test-times.json) start first; the real-time ones (ALONE) run after the rest, one at a time.
A test that prints a line starting with `skip` counts as skipped.
`quick` is boot, launcher, agent, hostlink, patcher and mods, with one MTTCG run where a test repeats its boot.
Turbo (default): the tests in TURBO get KP_TURBO=K, so their waits marked `turbo=True` (firmware timeouts, the settle
after a boot) run guest time K times faster (emu/targets/qemu.py Session); --no-turbo runs everything in real time, which
a periodic run must do so that turbo does not hide a timing bug."""
import argparse
import contextlib
import json
import os
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EXT = ROOT / "ext"
REPORT = EXT / "test-report.txt"
TIMES = EXT / "test-times.json"
QUICK = ["test_qemu_boot", "test_qemu_launcher", "test_qemu_agent", "test_qemu_hostlink", "test_qemu_patcher",
         "test_qemu_mods"]
QUICK_ENV = {"QEMU_BOOT_RUNS": "1"}
# real-time checks (no live-view frame drops in MTTCG, frames per host second in the viewer): alone, after the others
ALONE = {"test_qemu_liveview", "test_qemu_wake_liveview", "test_qemu_viewer_kp"}
# K per test (each run 3 times with turbo and once without). The auto power-off waits use 8 (wake_liveview's live view
# runs after them at K=1): at 10 the DC's 1 ms tick loses about 10% of its interrupts (the 60 s timer took 70 guest s,
# once over the 80 s limit under load). The others only turbo the settle after a boot (sdwriter: the hang check after the error) (the CC scans keys from ~1.5 s).
# Live-view tests (frame drops) and tests that check the screen right after the settle (mods) stay real time.
TURBO = {"test_qemu_wake": 8, "test_qemu_af_wake": 8, "test_qemu_wake_liveview": 8,
         **{f"test_qemu_{n}": 10 for n in ("af", "afhv", "agent", "cc_tick", "astroproc", "capture", "finefocus", "fxhold", "gradnd",
                                           "homebrew", "launcher", "playback", "playback_zoom", "sdwriter", "shutter", "userbox")}}
TIMEOUT_S = 900   # a hung test fails instead of stopping the run (the slowest, test_qemu_wake at --no-turbo, takes ~130 s)


def last_seconds():
    """Seconds per test from earlier runs (ext/test-times.json), to start the slow ones first."""
    try:
        return json.loads(TIMES.read_text())
    except (OSError, ValueError):
        return {}


def run_one(name, env, turbo=None):
    t0 = time.monotonic()
    k = TURBO.get(name, 1) if turbo is None else turbo if name in TURBO else 1
    log = EXT / f"{name}.log"
    # its own TMPDIR, removed after it: a test stopped by the timeout (or killed) leaves its temp dirs in there,
    # not in /tmp (RAM here; ~400 MB of kp-* dirs had piled up). Short name: QEMU unix sockets allow ~107 chars.
    # the real path (a worktree's ext/ is a link to the main checkout's: much shorter); a parent still too long for
    # the tests' own sockets below it gets no subdir
    parent = os.path.realpath(env.get("TMPDIR") or tempfile.gettempdir())
    with (tempfile.TemporaryDirectory(prefix="t-", dir=parent) if len(parent) < 60 else contextlib.nullcontext(parent)) as tmp, \
            log.open("w") as out:
        env = {**env, "KP_TURBO": str(k), "TMPDIR": tmp}
        try:
            rc = subprocess.run([sys.executable, "-I", str(ROOT / "tests" / f"{name}.py")], stdout=out,
                                stderr=subprocess.STDOUT, env=env, cwd=ROOT, timeout=TIMEOUT_S).returncode
        except subprocess.TimeoutExpired:   # the test's QEMUs die with it (PR_SET_PDEATHSIG)
            print(f"\nrun.py: stopped after {TIMEOUT_S} s", file=out)
            rc = 1
    skipped = rc == 0 and any(line.startswith("skip") for line in log.read_text(errors="replace").splitlines()[-3:])
    return name, "skip" if skipped else "ok" if rc == 0 else "FAIL", time.monotonic() - t0


def main(argv):
    ap = argparse.ArgumentParser(prog="./kp test", description=__doc__.split("\n\n")[0])
    ap.add_argument("name", nargs="?", default="", help="substring of the test name, or `quick`")
    ap.add_argument("-j", "--jobs", type=int, default=max(1, (os.cpu_count() or 4) // 6),
                    help="tests at a time (default: CPUs / 6; each MTTCG QEMU keeps 2-3 host threads busy)")
    ap.add_argument("--turbo", type=int, metavar="K", help="K for every test in TURBO (default: its own)")
    ap.add_argument("--no-turbo", dest="turbo", action="store_const", const=1, help="real time for every test")
    opts = ap.parse_args(argv)
    names = sorted(p.stem for p in (ROOT / "tests").glob("test_*.py"))
    env = dict(os.environ)
    if opts.name == "quick":
        names = [n for n in QUICK if n in names]
        env.update(QUICK_ENV)
    else:
        names = [n for n in names if opts.name in n]
    if not names:
        raise SystemExit(f"no tests/test_*{opts.name}*.py")
    EXT.mkdir(exist_ok=True)
    before = last_seconds()
    names.sort(key=lambda n: -before.get(n, 1e9))   # unknown ones first: they may be slow
    t0, rows = time.monotonic(), []

    def done(name, result, secs):
        rows.append((name, result, secs))
        print(f"{result:5} {name:30} {secs:6.1f} s{'  (log: ext/' + name + '.log)' if result == 'FAIL' else ''}", flush=True)

    with ThreadPoolExecutor(opts.jobs) as pool:
        for job in as_completed([pool.submit(run_one, n, env, opts.turbo) for n in names if n not in ALONE or opts.jobs == 1]):
            done(*job.result())
    for name in names:
        if name in ALONE and opts.jobs > 1:
            done(*run_one(name, env, opts.turbo))
    # a failure under -j N is often host load (timing-heavy tests under icount): run it once more alone, as
    # docs/handoff.md asks; `ok*` = failed in parallel, passed alone (its first log kept as ext/NAME.load.log)
    if opts.jobs > 1 and len(rows) > 1:
        for name in [n for n, r, _ in rows if r == "FAIL" and n not in ALONE]:  # ALONE ones already ran alone
            if (EXT / f"{name}.log").exists():
                (EXT / f"{name}.log").replace(EXT / f"{name}.load.log")
            print(f"rerun {name} alone", flush=True)
            _, result, secs = run_one(name, env, opts.turbo)
            rows = [(n, ("ok*" if result == "ok" else result) if n == name else r, secs if n == name else t) for n, r, t in rows]
            print(f"{result:5} {name:30} {secs:6.1f} s (alone)", flush=True)
    rows.sort()
    wall = time.monotonic() - t0
    failed = [n for n, r, _ in rows if r == "FAIL"]
    table = [f"{'test':30} {'result':6} {'seconds':>7}", "-" * 45]
    table += [f"{n:30} {r:6} {s:7.1f}" for n, r, s in rows]
    table += ["-" * 45, f"{len(rows)} tests, {sum(r in ('ok', 'ok*') for _, r, _ in rows)} ok, "
              f"{sum(r == 'skip' for _, r, _ in rows)} skipped, {len(failed)} failed; {wall:.0f} s wall, "
              f"{sum(s for *_, s in rows):.0f} s in tests, -j {opts.jobs}, "
              f"{'no turbo' if opts.turbo == 1 else 'turbo'}" + (f"; failed: {' '.join(failed)}" if failed else "")
              + "".join(f"; passed only alone: {n}" for n, r, _ in rows if r == "ok*")]
    print("\n" + "\n".join(table))
    REPORT.write_text("\n".join(table) + "\n")
    TIMES.write_text(json.dumps({**before, **{n: round(sec, 1) for n, _, sec in rows}}, indent=0, sort_keys=True))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
