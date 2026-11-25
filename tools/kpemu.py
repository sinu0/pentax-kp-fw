#!/usr/bin/env python3
"""Pentax KP level-1 function emulator CLI (design: docs/emu-plan.md).

  kpemu.py call <name|addr> [args...] [--argv] [--trace] [--budget N]
  kpemu.py selftest [MAIN_BIN]   core smoke test; MAIN_BIN = another main.bin of the same version
  kpemu.py <target> [args...]    runs main(argv) of emu/targets/<target>.py

Run it as `.venv/bin/python -I tools/kpemu.py ...`.
"""
import argparse
import importlib
import struct
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))  # -I keeps the repo root off sys.path

from emu.core import DEFAULT_BUDGET, Emu, EmuError  # noqa: E402

BX_LR = 0xE12FFF1E


def number_or_text(s: str):
    try:
        return int(s, 0)
    except ValueError:
        return s


def call(argv):
    ap = argparse.ArgumentParser(prog="kpemu.py call", description="Call one firmware function and print r0.")
    ap.add_argument("target", help="symbol name or address (bit 0 set for Thumb code)")
    ap.add_argument("args", nargs="*", help="integers; anything else is passed as a C string")
    ap.add_argument("--argv", action="store_true", help="debug command: f(argc, argv) with argv = target + args")
    ap.add_argument("--trace", action="store_true", help="print every known function entered (stderr)")
    ap.add_argument("--budget", type=lambda s: int(s, 0), default=DEFAULT_BUDGET, help="instruction budget")
    opts = ap.parse_args(argv)
    emu = Emu(trace=opts.trace)
    try:
        if opts.argv:
            r0 = emu.argv_call(opts.target, opts.target, *opts.args, budget=opts.budget)
        else:
            r0 = emu.call(opts.target, *map(number_or_text, opts.args), budget=opts.budget)
    finally:
        sys.stdout.write("".join(emu.out))
    print(f"r0 = 0x{r0:x} ({r0})")
    kinds = Counter(kind for kind, *_ in emu.events)
    print("events:", ", ".join(f"{n} {kind}" for kind, n in kinds.items()) or "none")


def selftest(argv):
    emu = Emu(main_bin=Path(argv[0])) if argv else Emu()

    def code(*words):  # ARM machine code on the guest heap
        return emu.alloc(4 * len(words), struct.pack(f"<{len(words)}I", *words))

    def fails(what, *args, **limits):
        try:
            emu.call(*args, **limits)
        except EmuError as e:
            return what in str(e)
        return False

    lo, hi = struct.unpack("<II", struct.pack("<d", 3.14))  # a double vararg is two stack words
    emu.call("printf", "hello KP: %d 0x%X %c %5.2f|\n", 1234, 0xDEADBEEF, ord("Z"), lo, hi)
    assert emu.out == ["hello KP: 1234 0xDEADBEEF Z  3.14|\n"], emu.out
    print("ok  printf through the firmware's vsprintf and the UART stub")

    emu.out.clear()
    emu.call("assert", 0, "x != 0", "Test.cpp", 123, "TestFunc")
    text = "".join(emu.out)
    assert "Assertion failed : ' x != 0 ' on DspCore" in text and "at Test.cpp:123:TestFunc()" in text, text
    print("ok  assert text through the Log stub (nested call)")

    assert emu.call(0x40748D6C, 1000, 7) == 142
    print("ok  udiv(1000, 7) == 142")

    emu.out.clear()
    emu.argv_call("SYS_rtc", "SYS_rtc")
    assert "SYS_rtc get" in "".join(emu.out), emu.out
    print("ok  debug command by name prints its usage")

    assert fails("budget", 0x40000348, budget=10_000)  # a `b .` loop in the SD Writer image
    print("ok  endless loop raises a budget EmuError")

    emu.patch(0x40000348, struct.pack("<I", BX_LR))
    assert emu.call(0x40000348, 7) == 7
    print("ok  patch replaces code that was already translated")

    peek = code(0xE5900000, BX_LR)  # ldr r0, [r0]; bx lr
    assert emu.call(peek, 0x90000000) == 0 and emu.events[-1][::2] == ("unmapped", 0x90000000)
    print("ok  unmapped read is logged and execution continues")

    assert emu.call(peek, 0xD0002000) == 0 and emu.events[-1][::2] == ("mmio_r", 0xD0002000)
    emu.mmio(0xD0002000, read=lambda emu: 0x1234)
    assert emu.call(peek, 0xD0002000) == 0x1234
    print("ok  MMIO reads 0 by default and honours an override")

    svc = code(0xE3A00005, 0xEF000007, 0xEF000042, BX_LR)  # mov r0, #5; svc 7; svc 0x42; bx lr
    assert emu.call(svc) == 0 and emu.events[-1][::2] == ("svc", 0x42)
    print("ok  svc 7 returns 0, unknown svc is logged")

    emu.call(peek, 0)  # maps a zero page at NULL, so the jump below is not an unmapped fetch
    assert fails("low memory", 0)
    print("ok  jump to NULL raises a fault EmuError")


BUILTIN = {"call": call, "selftest": selftest}


def main(argv):
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__.strip())
        return 0 if argv else 2
    name = argv[0]
    try:
        run = BUILTIN.get(name) or importlib.import_module(f"emu.targets.{name}").main
    except ModuleNotFoundError as e:
        if e.name != f"emu.targets.{name}":
            raise
        print(f"unknown target {name!r}: no emu/targets/{name}.py", file=sys.stderr)
        return 2
    try:
        return run(argv[1:])
    except EmuError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
