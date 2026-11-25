"""Live view: sensor VSYNC, ColorProcess frame-done interrupts, and a host image in the ring buffers.

    soc run --cores 2 --keys "wait 1000; +live" --set liveview=PICTURE --png out.png

The image source is `--set liveview=SPEC` (falling back to `--set photo=PATH`, then ImageMagick's built-in
`logo:`): a picture, a video file, or a camera `/dev/videoN` (framesource.py; the viewer switches it at run time).
Flipping the live-view lever (`+live`, or `+movie` for the movie position) raises the mirror
(mech.py) and starts `LiveViewService`:

- Sensor VSYNC (0x2004002c enable / 0x20040030 status, GIC IRQ 65 -> ImageInterruptService factor
  0x80000001 -> LVS::fn_40671150 -> EventFlag bit 4) ticks every 33.3 ms (30 Hz) while live view
  runs (`FUN_40673a04` starts it, `FUN_40957754` stops it).
- ColorProcess frame complete (0x20061080 enable / 0x20061084 status, GIC IRQ 81 -> factor
  0x8000002b -> LVS::fn_40670fe0 -> EventFlag bit 0x20) follows 5 ms after each VSYNC.
- Two unmodelled hardware waits in the live-view task loop are skipped: `FUN_406773c8` (waiting
  for notification 0x05025001 / EventFlag bit 8) and `FUN_40671d60` (busy-polling ColorProcess
  hardware status at 0x20060004).
- When `LiveViewProcessRecipe::SetupImageDevelopmentProcessConfig` (0x409c7a68) configures the
  four ring buffers of Ch0 (e.g. 2000x800 4:2:0) and Ch1 (256x192 4:2:0), they are filled from
  the source, and again on every VSYNC while it is a camera or video (all four buffers). `capture.py`'s resizer then scales Ch0 into the 720x480 4:2:0 display buffer.
"""
import struct

from emu.soc import framesource
from emu.soc.device import Device, reg
from emu.soc.stubs import jpeg

SETUP_DEV = 0x409C7A68   # LiveViewProcessRecipe::SetupImageDevelopmentProcessConfig(recipe, ...)
LV_START = 0x40673A04    # LiveViewService: enable ColorProcess IRQ 0x8000002b and start streaming
LV_STOP = 0x40957754     # ColorProcessService: stop continuous live-view processing
LV_DISPLAY = 0x40671B58  # LiveViewService: display live-view frame (+0xaa4 = LiveViewServiceAeAfAwb, +0x6ac0 = AE ready)
WAIT_BIT8 = 0x406773C8   # LiveViewService: WaitForProcess(bit 8) in frame loop
POLL_HW = 0x40671D60     # LiveViewService: busy-poll ColorProcess hardware status (0x20060004)

IRQ_VSYNC, IRQ_CP = 65, 81
VSYNC_MS, CP_DELAY_MS = 1000 / 30, 5.0
VSYNC_MASK, CP_MASK, CP_DONE = 0x1111, 0xFEF1, 0x80


class _VsyncRegs(Device):
    name, base = "lv_vsync", 0x20040000

    def __init__(self, machine):
        super().__init__(machine)
        self.en = 0
        self.st = 0

    def r_en(self, off): return self.en
    def w_en(self, off, v): self.en = v
    def r_st(self, off): return self.st

    def w_st(self, off, v):
        self.st &= ~v
        if not (self.st & self.en & VSYNC_MASK):
            self.irq(IRQ_VSYNC, 0)

    def pulse(self):
        self.st |= 1
        if self.en & 1:
            self.irq(IRQ_VSYNC, 1)

    REGS = [*reg(0x2C, "VSYNC_EN", read=r_en, write=w_en),
            *reg(0x30, "VSYNC_ST", read=r_st, write=w_st)]


class _ColorProcessRegs(Device):
    name, base = "lv_cp", 0x20060000

    def __init__(self, machine):
        super().__init__(machine)
        self.en = 0
        self.st = 0

    def r_en(self, off): return self.en
    def w_en(self, off, v): self.en = v
    def r_st(self, off): return self.st

    def w_st(self, off, v):
        self.st &= ~v
        if not (self.st & self.en & CP_MASK):
            self.irq(IRQ_CP, 0)

    def done(self):
        self.st |= CP_DONE
        if self.en & CP_DONE:
            self.irq(IRQ_CP, 1)

    REGS = [*reg(0x1080, "CP_IEN", read=r_en, write=w_en),
            *reg(0x1084, "CP_IST", read=r_st, write=w_st)]


def install(machine):
    vsync = _VsyncRegs(machine)
    cp = _ColorProcessRegs(machine)
    machine.bus.add(vsync)
    machine.bus.add(cp)
    running = [False]
    recipes = []        # recipes whose ring buffers are being fed
    filled = {}         # (recipe, channel) -> the frame bytes last written
    reported = set()
    dc = machine.cpus[0]

    def fill_recipe(recipe):
        res = machine.r32(recipe + 0x46C)
        if not res:
            return
        w0, h0, p0 = struct.unpack_from("<3H", machine.read(res + 6, 6))
        samp_code = machine.read(res + 0x12, 1)[0]
        w1, h1, p1 = struct.unpack_from("<3H", machine.read(res + 0x14, 6))
        sampling = jpeg.SAMPLINGS.get(samp_code, "4:2:0")
        src = framesource.current(machine.board)
        for ch, (en_off, base_off, w, h, p) in enumerate(((0x114, 0x118, w0, h0, p0), (0x188, 0x18C, w1, h1, p1))):
            if not (machine.read(recipe + en_off, 1)[0] and w and h and p):
                continue
            data = src.frame(w, h, sampling)
            if src.error and src.error not in reported:
                reported.add(src.error)
                machine.add_log(f"liveview: {src.error}")
            if data is None or filled.get((recipe, ch)) is data:
                continue
            filled[recipe, ch] = data
            luma, chroma = framesource.to_planes(data, w, h, p, sampling)
            # shortcut: which of the four ring buffers the firmware processes next is not known; all four get the frame
            for i in range(4):
                y, uv = struct.unpack_from("<2I", machine.read(recipe + base_off + 12 * i, 8))
                if y and uv:
                    machine.write(y, luma)
                    machine.write(uv, chroma)
            if (recipe, ch, id(src)) not in reported:
                reported.add((recipe, ch, id(src)))
                machine.add_log(f"liveview: filled {w}x{h} ({sampling}) from {src.spec}")

    def on_setup_dev(cpu):
        recipe, lr = cpu.arg(0), cpu.reg("lr")

        def after(_cpu):
            dc.untap(lr, after)
            if recipe not in recipes:
                recipes.append(recipe)
            fill_recipe(recipe)

        dc.tap(lr, after)

    def tick():
        if not running[0]:
            return
        for recipe in recipes:  # a camera or video gives a new frame; a picture only after a source switch
            fill_recipe(recipe)
        vsync.pulse()
        machine.at(CP_DELAY_MS, lambda: running[0] and cp.done())
        machine.at(VSYNC_MS, tick)

    def on_start(_cpu):
        if not running[0]:
            running[0] = True
            machine.at(10, tick)

    def on_stop(_cpu):
        running[0] = False

    dc.tap(SETUP_DEV, on_setup_dev)
    dc.tap(LV_START, on_start)
    dc.tap(LV_STOP, on_stop)
    # Without PrePro AE statistics, LiveViewServiceAeAfAwb+0x6ac0 never sets, so LiveViewService never
    # sends 0x04010015 -> LiveViewUiState+0x889f ("LV running"), blocking LiveViewMode's highlight alarm.
    dc.tap(LV_DISPLAY, lambda cpu: machine.write(machine.r32(cpu.arg(0) + 0xAA4) + 0x6AC0, b"\x01"))
    dc.stub(WAIT_BIT8, lambda cpu: None)
    dc.stub(POLL_HW, lambda cpu: None)
