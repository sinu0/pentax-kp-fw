"""System bring-up for the level-1 emulator (opt-in, after itron.install): `services.install(emu)`.

Debug commands reach their services through singletons and package structs that
the init task fills in; without it most of them call through NULL pointers. The
init task (0x40a4efc4, entry in the task table at 0x40da0608) does, for stage 0..4:
    RootFactory::BuildPackage(stage); RootFactory::Initialize(stage); RootFactory::Start(stage)
and then ext_tsk. `install` runs the same 15 steps one by one, so a step that
fails (a hardware poll we do not model, a NULL call) costs only itself. It also
registers the cmd_dc.txt commands with the shell, as the shell does from the
resource file, and models the status registers that bring-up polls.

It needs itron.install: the factories create tasks, flags and pools.
"""
from emu.core import ROOT, SYMBOL_LINE, EmuError

SHELL_PRINT = 0x41012088        # shell output function pointer; shell init (0x4043dfbc) sets it to printf
SHELL_REGISTER = 0x4073DC78     # Shell::RegisterCommand(fn, name); the shell loads cmd_dc.txt with it (0x4073e050)
CMD_FILE = ROOT / "unpacked/res/A/cmd_dc.txt"
ROOT_FACTORY = 0x40A4F03C       # RootFactory::GetInstance (function-local static)
STEPS = (("build", 0x08), ("initialize", 0x0C), ("start", 0x40A5094C))  # vtable slot offset, or a direct address
STAGES = range(5)               # 0 system, 1 basic drivers, 2 file driver+service, 3 CPU comm, 4 drivers+services+app
STEP_BUDGET = 30_000_000

# Status registers polled during bring-up, with the value that ends the poll.
MMIO = {
    0x3600002C: 1 << 1,   # SD host (SDHCI layout) clock control: internal clock stable
    0x36000024: 1 << 17,  # SD host present state: card state stable, no card inserted
    0x32800410: 1 << 13,  # flash/NAND-side controller status: done (bit 3 would be an error)
    0x20010024: 1 << 0,   # DMA-side status bit 0, polled at 0x40988f64
    0x2C090013: 1 << 2,   # serial controller status byte, bit 2 polled by CameraController init
    0xD0003000: 1 << 7,   # RTC block status: ready (SYS_grtcymd and init stage 4 poll it)
}
# Hardware semaphores: write the request bit, read it back to see whether the claim stuck (0x40466860).
SEMAPHORES = [0xFFF50100 + 0x80 * i for i in range(16)]
HANDSHAKE = 0x3F000000  # writes bit 0, then waits until bits 16 and 8 follow it (0x40332184; meaning unknown)
HANDSHAKE_ACK = 0x10100


def commands() -> list[tuple[str, int]]:
    """The DC debug commands (name, address) from cmd_dc.txt, first definition of a name wins."""
    seen, out = set(), []
    for m in map(SYMBOL_LINE.match, CMD_FILE.read_text(errors="replace").splitlines()):
        if m and m[1] not in seen:
            seen.add(m[1])
            out.append((m[1], int(m[2], 16)))
    return out


def install(emu) -> list[str]:
    """Run system bring-up; returns the steps that failed, e.g. 'initialize 2: budget exhausted at ...'."""
    emu.w32(SHELL_PRINT, emu.resolve("printf"))
    for addr, value in MMIO.items():
        emu.mmio(addr, read=lambda emu, value=value: value)
    for addr in SEMAPHORES:  # the claim always succeeds: a read returns the last write
        latch = [0]
        emu.mmio(addr, read=lambda emu, latch=latch: latch[0], write=lambda emu, value, latch=latch: latch.__setitem__(0, value))
    reg = [0]
    emu.mmio(HANDSHAKE, read=lambda emu: reg[0] | (HANDSHAKE_ACK if reg[0] & 1 else 0),
             write=lambda emu, value: reg.__setitem__(0, value & ~HANDSHAKE_ACK))
    failed = []
    for stage in STAGES:
        for name, fn in STEPS:
            root = emu.call(ROOT_FACTORY)
            target = emu.r32(emu.r32(root) + fn) if fn < 0x100 else fn
            try:
                emu.call(target, root, stage, budget=STEP_BUDGET, timeout_s=10)
            except EmuError as e:
                failed.append(f"{name} {stage}: {str(e).splitlines()[0]}")
    for name, addr in commands():  # commands call each other by name through the shell
        emu.call(SHELL_REGISTER, addr, name)
    emu.out.clear()  # bring-up chatter is not the caller's output
    emu.events.clear()
    return failed
