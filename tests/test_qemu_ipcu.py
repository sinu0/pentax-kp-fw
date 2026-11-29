"""IPCU SEND wait on `-M kp` (MTTCG): a sender whose receiver is itself blocked in a SEND does not wait. A small guest
program instead of the firmware: the DC sends to the CC (mailbox 0) and waits; the CC then sends to the DC (mailbox 1)
and, back from its SEND, takes the DC's message. With both waiting, each would wait out the cap (no vCPU takes an
interrupt inside a SEND). Skips without a QEMU build."""
import struct
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import AUDIO, QEMU, Qmp, spawn  # noqa: E402

# At the reset PC 0x40300000 (both cores; IPCU at 0xFFF50000, flag at 0x40310000):
#     mrc p15,0,r0,c0,c0,5; ands r0,r0,#3; ldr r1,=0xFFF50000; ldr r4,=0x40310000; bne cc
#     DC: mb0 SRC=1, DSET=4, MCLR=4; flag=1; SEND=1 (waits); b halt
#     cc: spin until flag; 200000-loop delay; mb1 SRC=4, DSET=1, MCLR=1, SEND=1; mb0 DCLR=4, ACKSET=4
#     halt: wfi; b halt
PROGRAM = [
    0xee100fb0, 0xe2100003, 0xe59f106c, 0xe59f406c, 0x1a000008, 0xe3a03001, 0xe5813100, 0xe3a03004,
    0xe5813110, 0xe5813124, 0xe3a03001, 0xe5843000, 0xe5813108, 0xea00000e, 0xe5943000, 0xe3530000,
    0x0afffffc, 0xe59f5038, 0xe2555001, 0x1afffffd, 0xe3a03004, 0xe5813180, 0xe3a03001, 0xe5813190,
    0xe58131a4, 0xe5813188, 0xe3a03004, 0xe5813114, 0xe5813130, 0xe320f003, 0xeafffffd, 0xfff50000,
    0x40310000, 0x00030d40,
]
P = "/machine/kp-ipcu"


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory() as tmp:
        image, sock = Path(tmp) / "main.bin", Path(tmp) / "qmp"
        image.write_bytes(bytes(0x300000) + struct.pack(f"<{len(PROGRAM)}I", *PROGRAM))
        proc = spawn([str(QEMU), "-M", "kp", "-kernel", str(image), "-display", "none", "-monitor", "none", *AUDIO,
                      "-serial", "null", "-S", "-qmp", f"unix:{sock},server=on,wait=off", "-accel", "tcg,thread=multi"])
        try:
            qmp = Qmp(sock)
            qmp.call("cont")
            end = time.monotonic() + 10
            while qmp.call("qom-get", path=P, property="sends") < 2 and time.monotonic() < end:
                time.sleep(0.05)
            time.sleep(0.5)   # past the 50 ms cap
            c = {k: qmp.call("qom-get", path=P, property=k) for k in ("sends", "mutual", "timeouts", "wait-us")}
        finally:
            proc.kill()
            proc.wait()
    assert c["sends"] == 2 and c["mutual"] == 1, c
    assert c["timeouts"] == 0 and c["wait-us"] < 25_000, c   # the DC's wait ended at the CC's acknowledge
    print(f"ok: mutual SEND broken, the DC waited {c['wait-us'] / 1000:.1f} ms")


if __name__ == "__main__":
    main()
