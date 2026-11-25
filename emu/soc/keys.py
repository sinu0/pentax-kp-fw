"""Press the camera's keys in a running level-2 machine (`--cores 2`: the CC must scan them).

    from emu.soc import keys
    keys.press(m, "menu")                 # down now, up 100 ms later
    keys.hold(m, "sws"); ...; keys.hold(m, "sws", False)
    keys.run(m, "wait 500; menu; wait 300; down; ok")

CLI: `--set keys="wait 1000; menu"`; the script's clock starts with the machine.
Script commands, separated by `;`:
    wait MS      let MS of guest time pass
    NAME [MS]    press for MS (default 100), then leave a gap of 100 ms before the next command
    +NAME -NAME  press and keep down / release (levers, half press, the main switch)
    dial POS     turn the mode dial (P, Sv, Tv, Av, TAv, M, B, AUTO, U1..U5, or code)
    sfd N        set the smart function dial (0..7)
    fd N / rd N / sd N   turn the front, rear or 3rd (setting) dial by signed clicks N (e.g. fd +3, rd -1)
The CC scans its keys every 42 ms once it is up (from about 1500 ms of guest time: a press at 1450 ms is lost, one at 1500 ms works;
three scans before that), so a press shorter than that can be lost, and afstart and sws are released one
scan late (the CC debounces them). `main` is down from the start: the camera is on, and
`-main` switches it off. `live` and `movie` are the positions of one lever.
`python -I emu/soc/keys.py` runs a self-check of the script reader.

Names are the DC shell's `SW_*` commands without the prefix (`SW_menu` is accepted too). Where
a key comes from: `devices/cc_keys.py` (KEYS) for what the CC reads, `stubs/rx113.py`
(SWITCH_BUTTONS) for the three buttons of the body microcontroller.

The switch block (17 bytes, CC -> DC at 0x41300020) and the DC's switch ids. The table at
0x40AA74E0 (the CC has the same one at 0x40106994) gives byte and mask per id; a single-bit
switch is pressed while its bit is 0. Names from the `SW_*` commands (each calls 0x40a57538
with its id); `*` = can be pressed here; others: (source), or not traced.

    id byte/mask name       id byte/mask name        id byte/mask name
    00 0/01  ok *           0e 2/0f  md (dial code)  22 5/40  menu *
    01 0/02  left *         0f 2/10  aemode          23 5/80  main *
    02 0/04  right *        10 2/80  flpop *         24 6/40  (SWMRUP, mirror up)
    03 0/08  up *           13 3/04  iso             25 6/80  (SWMRDN, mirror down)
    04 0/10  down *         14 3/08  xvavset *       28 7/08  close
    05 0/20  info *         16 3/40  (lens contact)  29 7/10  turn
    06 0/80  live *         17 3/80  preview         2a 7/20  rise
    07 1/01  afareasel      1a 4/10  usb *           2c 8/ff  fd (front dial count)
    08 1/04  afmode *       1d 4/80  green *         2d 9/ff  rd (rear dial count)
    09 1/08  erase *        1e 5/01  afstart * (= aelock)
    0a 1/10  raw *          1f 5/02  swr * (full press)
    0b 1/20  afmdsel *      20 5/08  self            2f 11/f0 sfd (smart function dial)
    0c 1/40  lock           21 5/10  sws * (half press)
    0d 1/80  movie *
    RX113 switch bytes 0..3 = block bytes 12..15: 31 12/04 disp * (playback), 32 12/20 light *,
    33 12/40 gps *, 34 12/80 door (1 = closed).
Dials (`dial`, `sfd`, `fd`, `rd`, `sd`) can be changed at run time via `cc_keys.py` and in scripts.
"""
import sys
from pathlib import Path

if __name__ == "__main__":  # the self-check: -I keeps the repo root off sys.path
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from emu.soc.devices.cc_keys import KEYS as CC_KEYS, parse_dial  # noqa: E402
from emu.soc.stubs.rx113 import SWITCH_BUTTONS as RX113_KEYS  # noqa: E402

PRESS_MS = 100
GAP_MS = 100
NAMES = sorted({*CC_KEYS, *RX113_KEYS})
ROTARY = ("fd", "rd", "sd")


def hold(machine, name, pressed=True):
    """Press (or release) a key and leave it so."""
    name = _name(name)
    if name in CC_KEYS:
        machine.dev["cc_keys"].set(name, pressed)
    elif hasattr(machine, "rx113"):
        machine.rx113.button(name, pressed)
    else:
        raise SystemExit(f"keys: {name} is a button of the RX113; it needs the rx113 stub")


def press(machine, name, ms=PRESS_MS):
    """Press a key now and release it after `ms` of guest time."""
    hold(machine, name)
    machine.at(ms, lambda: hold(machine, name, False))


def dial(machine, pos):
    """Turn the mode dial to a named position (P, Av, M, ...) or valid 4-bit code."""
    machine.dev["cc_keys"].set_dial(pos)


def sfd(machine, pos: int):
    """Set the Smart Function Dial position (0..7)."""
    machine.dev["cc_keys"].set_sfd(int(pos))


def turn(machine, name: str, steps: int = 1):
    """Turn a rotary dial ('fd', 'rd' or 'sd') by signed clicks."""
    machine.dev["cc_keys"].turn(name, int(steps))


def _signed_int(s: str, command: str) -> int:
    try:
        return int(s, 10)
    except ValueError:
        raise SystemExit(f"keys: expected integer in {command!r}")


def run(machine, script):
    """Schedule a key script (see the module text); its times count from now. Returns its length in ms."""
    t = 0
    for command in filter(None, (c.strip() for c in script.split(";"))):
        word, *args = command.split()
        if word == "wait":
            if len(args) > 1 or args and not args[0].isdigit():
                raise SystemExit(f"keys: cannot read {command!r}; use: wait MS")
            t += int(args[0]) if args else 0
        elif word == "dial":
            if len(args) != 1:
                raise SystemExit(f"keys: cannot read {command!r}; use: dial POS")
            code = parse_dial(args[0])
            machine.at(t, lambda c=code: dial(machine, c))
        elif word == "sfd":
            if len(args) != 1 or not args[0].isdigit() or not (0 <= int(args[0]) <= 7):
                raise SystemExit(f"keys: cannot read {command!r}; use: sfd 0..7")
            pos = int(args[0])
            machine.at(t, lambda p=pos: sfd(machine, p))
        elif word in ROTARY:
            if len(args) > 1:
                raise SystemExit(f"keys: cannot read {command!r}; use: {word} [STEPS]")
            steps = _signed_int(args[0], command) if args else 1
            machine.at(t, lambda w=word, n=steps: turn(machine, w, n))
        elif word[0] in "+-":
            if args:
                raise SystemExit(f"keys: cannot read {command!r}; commands are: wait MS, NAME [MS], +NAME, -NAME")
            machine.at(t, lambda n=_name(word[1:]), down=word[0] == "+": hold(machine, n, down))
        else:
            if len(args) > 1 or args and not args[0].isdigit():
                raise SystemExit(f"keys: cannot read {command!r}; commands are: wait MS, NAME [MS], +NAME, -NAME")
            ms = int(args[0]) if args else PRESS_MS
            machine.at(t, lambda n=_name(word), ms=ms: press(machine, n, ms))
            t += ms + GAP_MS
    return t


def _name(name):
    name = name.removeprefix("SW_")
    if name not in NAMES:
        raise SystemExit(f"keys: no key {name!r}; keys are: {', '.join(NAMES)}")
    return name


def _selftest():
    """The script reader on a fake machine: what is pressed, released and turned when."""
    class Fake:
        now, events, dev = 0, [], {}

        def at(self, ms, fn):
            self.events.append((self.now + ms, len(self.events), fn))

    class Keys:
        log = []

        def set(self, name, pressed):
            self.log.append((m.now, name, pressed))

        def set_dial(self, pos):
            self.log.append((m.now, "dial", pos))

        def set_sfd(self, pos):
            self.log.append((m.now, "sfd", pos))

        def turn(self, name, steps):
            self.log.append((m.now, name, steps))

    m = Fake()
    m.dev["cc_keys"] = Keys()
    assert run(m, "wait 500; menu; wait 300; SW_down 40; +sws ; -sws; dial Av; fd +3; rd -2; sd 1; sfd 2") == 500 + 200 + 300 + 140
    while m.events:  # the events in time order; a press schedules its release
        m.events.sort()
        m.now, _, fn = m.events.pop(0)
        fn()
    assert Keys.log == [(500, "menu", True), (600, "menu", False), (1000, "down", True), (1040, "down", False),
                        (1140, "sws", True), (1140, "sws", False), (1140, "dial", 6), (1140, "fd", 3),
                        (1140, "rd", -2), (1140, "sd", 1), (1140, "sfd", 2)], Keys.log
    for bad in ("menu 1 2", "wait soon", "nokey", "dial bad", "sfd 9", "fd abc"):
        try:
            run(m, bad)
        except SystemExit:
            continue
        raise AssertionError(bad)
    print("keys selftest passed")


if __name__ == "__main__":
    _selftest()
