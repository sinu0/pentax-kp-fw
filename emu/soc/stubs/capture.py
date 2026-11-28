"""Fake photo: a full press of the shutter button ends in a developed frame taken from a host picture.

    soc run --cores 2 --keys "wait 1200; +sws; +swr; wait 300; -swr; -sws" --set photo=PICTURE

`photo` is any picture `magick` reads, RAW files (PEF, DNG) included: it is developed on the host and
stretched to the frame. Default: ImageMagick's built-in `logo:`; but while the live-view source is a camera or
a video (framesource.py) and `photo` is not set, the shot is that source's latest live-view frame. Nothing fills the sensor's bayer buffer
(6112x4060, 16 bits, at the develop config's +0xc): the two macros that would read it are not modelled.

What the release needs here, in the order the firmware gets there (mech.py moves the mirror):

- Release permission. Without a lens ReleaseCheckService forbids the release unless user-data item 0x61 is
  set (inferred: the custom setting "Using Aperture Ring"); it is set in the service's two info buffers.
- No AE sensor. AeSensorControl::Initialize clears "valid" (+0xc) for board version 0 only; here it is
  cleared for every board, and the control then skips the RGB metering sensor (its VSYNC never comes, and
  CaptureProcessService would never report ready).
- Sensor link. The SLVS-EC input reports "training complete" and "standby-in complete".
- Read-out. CaptureBayer waits for the sensor's VD; after the exposure it times the first one, and more
  than 1000 ms is "Cis Not Found": the firmware then raises the image-complete flags itself. That path is
  taken (the measured time is replaced), with the PPU's optical-black read marked done.
- Development (BackEndProcessService image pipe). Each macro's completion wait returns at once
  (WAITS_SKIPPED) and two status polls of the resizer are answered (dma.py moves the rectangles).
  When ColorProcessPipeService has programmed the bayer -> YCbCr pass, its enabled outputs are filled from
  the picture: the full frame and a 720x480 one, both 4:2:2 with chroma Cb Cr interleaved. The resizer's one
  job in a JPEG shot, the thumbnail (ResolutionConvertService::ConvertYCbCrResolution), is done by `magick`.
- JPEG: jpeg.py encodes the planes the firmware hands to the codec.
- Makernote. Its debug block prints the build date of the SR IC's program, 14 ASCII digits the IC reports
  (SricInformationService, bytes 8..21 of its 0x17-byte block). sric.py never reports it, and the zeros
  print as "-53328/65008/..." into a 20-byte stack buffer: the writer task then runs wild. A date is put
  there when the makernote asks.
"""
import struct
import zlib

from emu.soc import framesource
from emu.soc.stubs import jpeg

RELEASE_CHECK_UPDATE = 0x4045F5A4   # ReleaseCheckService: refresh of its state bytes (this)
USER_INFO_SERVICE, RING_ITEM = 0x6C, 0x61  # this+0x6c: UserDataInformationService, two 0xb7-byte buffers at [+4]+4, [+8]+4
AE_SENSOR_VALID_LOG = 0x40936778    # in AeSensorControl::Initialize, r4 = this
AE_WRITE_OUT = 0x409108F0           # FUN_409108f0: the AE program write-out, runs all the time
REGISTRY = 0x41049D84               # CameraInformationServiceFactory: +0x08 StateInformationService
AE_BV_READ = 0x40912184             # FUN_40911f48 (AE program inputs): r0 = AE id 0x2b, the photometry's Bv
PHOTOMETRY_DONE = 0x4104E6E7        # CaptureAssociatedDataHelper +0x3c3: photometry done in this power hold
TRAINING_COMPLETE, STANDBY_IN_COMPLETE = 0x403D6260, 0x403D6230  # SLVS-EC input driver: PPU status bits 1 and 0
WAIT_VD = 0x4092F118                # CaptureBayerService: wait for the sensor's VD (this, timeout ms)
FIRST_VD_TIMED = 0x40934CDC         # in CaptureBayer: r0 = ms the first VD took, r4 = this; +0x72: m_PpuObReadComp
RESIZER_STARTED, RESIZER_BUSY = 0x406C72E4, 0x406C5D90  # MultipleImageProcessService polls these for up to 5 s
# waits for the completion interrupt of an image macro that is not modelled: `bl EventFlag::Wait...` sites
WAITS_SKIPPED = {0x403B4198: "ProPipeService: PRO (pre-process) pass over the bayer frame",
                 0x403AFFFC: "ColorProcessPipeService: bayer -> YCbCr development",
                 0x403BD450: "ResolutionConvertService::ConvertYCbCrResolution: resizer, first pass",
                 0x403BD7B0: "ResolutionConvertService::ConvertYCbCrResolution: resizer, second pass"}
DEVELOPED = 0x403AFFFC              # the development wait: r4 = develop config
OUTPUTS = (0x30, 0xA4, 0x118)       # develop config: output channels; +0 enabled, +4 luma, +8 chroma, +0x3c pitch
# The picture size of an output is not in the develop config. The recipe around it holds a descriptor per
# picture: byte +0 sampling (1=4:2:2, 2=4:2:0), +4 luma, +8 chroma, halfwords +0x10 width, +0x12 height, +0x14 pitch.
DESCRIPTOR_SEARCH = 0x4000
DESCRIPTOR = struct.Struct("<B3x2I4x6H")  # sampling, luma, chroma, width, height, pitch, buffer rows, x, y
RESIZE = 0x403BCD04                 # ResolutionConvertService::ConvertYCbCrResolution(this, {source, destination descriptor}, ...)
SRIC_DATE_WANTED = 0x405EE970       # DebugService: format the SR IC's build date (this, &version, char *text)
SRIC_INFO, SRIC_DATE = 0x44, b"20170101000000"  # this+0x44: SricInformationService, block buffers at [+0x40]+4, [+0x44]+4


def install(machine):
    dc = machine.cpus[0]

    def allow_ring(cpu):
        service = machine.r32(cpu.arg(0) + USER_INFO_SERVICE)
        for buf in (machine.r32(service + 4), machine.r32(service + 8)):
            machine.write(buf + 4 + RING_ITEM, b"\x01")

    def cis_not_found(cpu):
        cpu.reg("r0", 1001)
        machine.write(cpu.reg("r4") + 0x72, b"\x01")

    def size_of(config, luma, chroma, pitch):
        near = machine.read(config - DESCRIPTOR_SEARCH, 2 * DESCRIPTOR_SEARCH)
        key, at = struct.pack("<2I", luma, chroma), -1
        while (at := near.find(key, at + 1)) >= 0:
            width, height, found = struct.unpack_from("<3H", near, at + 0xC)
            if found == pitch and 0 < width <= pitch and height and at % 4 == 0:
                return width, height
        return None

    def photo_source():
        """(magick input, data): `photo` if set; else the live-view frame of a camera or video; else the picture."""
        grab = None if "photo" in machine.board else framesource.current(machine.board)
        grab = grab and grab.live and grab.latest()
        if not grab:
            return [str(machine.board.get("photo", "logo:"))], None
        w, h, sampling, data = grab
        return ["-size", f"{w}x{h}", "-depth", "8", "-sampling-factor", sampling, "-interlace", "plane", "yuv:-"], data

    def develop(cpu):
        config = cpu.reg("r4")
        for out in OUTPUTS:
            enabled, luma, chroma = machine.read(config + out, 1)[0], machine.r32(config + out + 4), machine.r32(config + out + 8)
            pitch = int.from_bytes(machine.read(config + out + 0x3C, 2), "little")
            size = enabled and size_of(config, luma, chroma, pitch)
            if not enabled:
                continue
            source, data = photo_source()
            planes = size and jpeg.planes_from(source, *size, pitch, data=data)
            if not planes:
                machine.add_log(f"capture: output at 0x{luma:08x} not filled (size {size}; magick missing or failed)")
                continue
            machine.write(luma, planes[0])
            machine.write(chroma, planes[1])
            machine.add_log(f"capture: developed {size[0]}x{size[1]} at 0x{luma:08x}, chroma 0x{chroma:08x}, pitch {pitch}")

    resize_cache = {}

    def resize(cpu):
        src, dst = (DESCRIPTOR.unpack(machine.read(machine.r32(cpu.arg(1) + 4 * i), DESCRIPTOR.size)) for i in (0, 1))
        ssamp, sluma, schroma, sw, sh, spitch, _, sx, sy = src
        dsamp, dluma, dchroma, dw, dh, dpitch, _, dx, dy = dst
        s_fmt = jpeg.SAMPLINGS.get(ssamp, "4:2:2")
        d_fmt = jpeg.SAMPLINGS.get(dsamp, "4:2:2")
        s_rows, d_rows = jpeg.SAMPLING_ROWS[s_fmt], jpeg.SAMPLING_ROWS[d_fmt]
        y_bytes = machine.read(sluma + spitch * sy + sx, spitch * sh)
        uv_bytes = machine.read(schroma + spitch * (sy // s_rows) + sx, spitch * (sh // s_rows))
        key = (sw, sh, spitch, s_fmt, dw, dh, dpitch, d_fmt, zlib.crc32(y_bytes), zlib.crc32(uv_bytes))
        cached = key in resize_cache
        if cached:
            planes = resize_cache[key]
        else:
            source, data = jpeg.pack(y_bytes, uv_bytes, sw, sh, spitch, s_fmt)
            planes = jpeg.planes_from(source, dw, dh, dpitch, sampling=d_fmt, data=data)
            if planes:
                if len(resize_cache) >= 8:
                    resize_cache.clear()
                resize_cache[key] = planes
        if planes:
            machine.write(dluma + dpitch * dy + dx, planes[0])
            machine.write(dchroma + dpitch * (dy // d_rows) + dx, planes[1])
        if not cached:
            machine.add_log(f"capture: resized {sw}x{sh} ({s_fmt}) -> {dw}x{dh} ({d_fmt}) at 0x{dluma:08x}"
                            + ("" if planes else ": failed, left empty"))

    def sric_date(cpu):
        service = machine.r32(cpu.arg(0) + SRIC_INFO)
        for buf in (machine.r32(service + 0x40), machine.r32(service + 0x44)):
            if not any(machine.read(buf + 4 + 8, len(SRIC_DATE))):
                machine.write(buf + 4 + 8, SRIC_DATE)

    dc.tap(SRIC_DATE_WANTED, sric_date)
    dc.tap(RELEASE_CHECK_UPDATE, allow_ring)
    dc.tap(AE_SENSOR_VALID_LOG, lambda cpu: machine.write(cpu.reg("r4") + 0xC, b"\0"))

    def photometry_done(cpu):
        """shortcut: photometry done is faked at power hold (as kp-stub-capture.c), so the status screen shows Tv/Av in P;
        upgrade when the AE sensor is modelled (docs/qemu-plan.md Q8)."""
        state = machine.r32(REGISTRY + 8)
        if state:
            idx = machine.r32(state + 4 + 8)   # data buffers at +4/+8, index after them (bit 15: write on, read the other)
            buf = machine.r32(state + 4 + 4 * ((~idx & 1) if idx & 0x8000 else idx & 1))
            if machine.read(buf + 4, 1)[0] & 0x80:
                machine.write(PHOTOMETRY_DONE, b"\1")

    dc.tap(AE_WRITE_OUT, photometry_done)
    # shortcut: the viewfinder Bv is `--set scene_ev=EV` (EV at ISO 100, default 10), as QOM scene-ev in kp-stub-capture.c:
    # Bv = EV - 5 in 1/32 EV + 0x140; upgrade with the AE sensor (docs/qemu-plan.md Q8)
    scene_bv = max(1, 0x140 + 32 * (int(machine.board.get("scene_ev", 10)) - 5))
    dc.tap(AE_BV_READ, lambda cpu: cpu.reg("r0", scene_bv))
    dc.stub(TRAINING_COMPLETE, ret=1)
    dc.stub(STANDBY_IN_COMPLETE, ret=1)
    dc.stub(WAIT_VD, lambda cpu: None)
    dc.tap(FIRST_VD_TIMED, cis_not_found)
    for addr in WAITS_SKIPPED:
        machine.write(addr, struct.pack("<I", 0xE3A00001))  # mov r0, #1 in place of the `bl`
    dc.tap(DEVELOPED, develop)
    dc.tap(RESIZE, resize)
    dc.stub(RESIZER_STARTED, ret=1)
    dc.stub(RESIZER_BUSY, ret=0)
