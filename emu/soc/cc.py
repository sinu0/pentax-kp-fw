"""CC core support (package D): the CC image's log on CPU1.

Used by emu/soc/stubs/corecomm.py. See docs/soc.md, "CC core (package D)".
"""
CC_LOG = 0x4002A278  # cc_Log(level, category, fmt, ...): same signature as the DC's Log


def install(machine):
    """Tap the CC's log into `machine.log` (lines start with "cc_Log")."""
    cc = machine.cpus[1]
    cc.tap(CC_LOG, lambda cpu: machine._tap_log(cpu, "cc_Log", 2))
