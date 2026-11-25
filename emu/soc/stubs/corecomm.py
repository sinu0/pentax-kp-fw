"""Core communication between the DC (CPU0) and the CC (CPU1). See docs/soc.md, "CC core (package D)"."""
from emu.soc import cc


def install(machine):
    if len(machine.cpus) > 1:
        cc.install(machine)
