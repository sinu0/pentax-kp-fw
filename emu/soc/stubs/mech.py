"""Mirror and shutter mechanics: the position switches follow the firmware's drive sequences.

ReleaseDriveService starts three motor sequences (mirror up, mirror down, shutter charge) and
waits on external interrupts from the four CodeSwitch inputs on GPIO ports 3, 4 and 6 (active
low; gpio.py idles with mirror_down and charge_b closed). Tapping the sequence starts toggles
those pins and pulses their GIC lines in the expected order and timing.
"""
# start methods of the three drive sequences of ReleaseDriveService (objects at +0x64, +0x68, +0x6c)
MIRROR_UP, MIRROR_DOWN, CHARGE = 0x40352FDC, 0x40352A80, 0x4035360C
# CodeSwitch inputs: PDR offset, mask, GIC line of the external interrupt (the switch's id). Low = on.
SWITCHES = {"mirror_up": (0x10, 0x02, 173), "mirror_down": (0x0C, 0x80, 183),
            "charge_a": (0x18, 0x02, 184), "charge_b": (0x18, 0x04, 185)}
# what the mechanism does after a sequence starts: (ms, switch, on)
MOVES = {MIRROR_UP: [(15.5, "mirror_down", 0), (40.5, "mirror_up", 1), (70.5, "mirror_up", 0), (80.5, "mirror_up", 1)],
         MIRROR_DOWN: [(15.5, "mirror_up", 0), (40.5, "mirror_down", 1), (70.5, "mirror_down", 0), (80.5, "mirror_down", 1)],
         CHARGE: [(15.5, "charge_b", 0), (30.5, "charge_a", 1), (60.5, "charge_b", 1), (75.5, "charge_a", 0)]}


def install(machine):
    gpio = machine.dev["gpio"]

    def switch(name, on):
        off, mask, line = SWITCHES[name]
        gpio.levels[off] = gpio.levels[off] & ~mask | (0 if on else mask)
        machine.add_log(f"mech: {name} {'on' if on else 'off'}")
        machine.irq(line)
        machine.irq(line, 0)

    def start(moves):
        for ms, name, on in moves:
            machine.at(ms, lambda name=name, on=on: switch(name, on))

    for addr, moves in MOVES.items():
        machine.cpus[0].tap(addr, lambda cpu, moves=moves: start(moves))
