"""Level-2 full-system emulator for the Pentax KP firmware (fw 1.31). How to use it: docs/soc.md.

    machine.py   Machine: RAM, clock, events, core scheduling, log tap
    cpu.py       Cpu: one Unicorn instance, exception entry, wfi/wfe, stubs and taps
    device.py    Device, reg, the MMIO bus and its poll detector
    devices/     one file per device, loaded automatically
    stubs/       one file per service-level fake, chosen per run
"""
