"""CC core support (package D): the CC image's log on CPU1.

Used by emu/soc/stubs/corecomm.py. See docs/soc.md, "CC core (package D)".
"""
CC_LOG = 0x4002A278  # cc_Log(level, category, fmt, ...): same signature as the DC's Log
# The DC's Log task polls the log ring both cores write without the inter-core lock, and the CC moves the write
# index before it stores each byte: a CC slice ending inside an entry let the DC parse it half-written
# (strcmp(NULL, "OVF") at 0x4074867c). As in qemu/hw/arm/kp.c (docs/qemu-plan.md), while the CC holds the lock
# (IPCU mailbox 2 SRC = 0x8000) the Log task takes its empty-ring path: a 10 ms sleep and a new poll.
DC_LOG_POLL, DC_LOG_SLEEP = 0x40743524, 0x40743514
CC_LOCKED = 0x8000


def install(machine):
    """Tap the CC's log into `machine.log` (lines start with "cc_Log")."""
    cc = machine.cpus[1]
    cc.tap(CC_LOG, lambda cpu: machine._tap_log(cpu, "cc_Log", 2))
    ipcu = machine.dev["ipcu"]

    def log_poll(cpu):
        if ipcu.src(2) == CC_LOCKED:
            cpu.reg("pc", DC_LOG_SLEEP)
            cpu.uc.emu_stop()  # as after a stub: the next slice starts at the new pc

    machine.cpus[0].tap(DC_LOG_POLL, log_poll)
