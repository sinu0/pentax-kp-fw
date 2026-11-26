# USB on the running KP: state of the work (2026-11-26)

Goal: the PC reaches the camera over the USB cable while the camera keeps working (live view, shots, menu), to
test our apps and mods without moving the SD card. Everything here is RAM-only (zero-flash), gone at power-off.

## What works

- `./kp usb` (tools/kp_usb.py, pyusb, stock PTP only, opcode whitelist): `info`, `ls`, `get`, `put`, `logs`,
  `sync`, `do`, `remote on|off`, `selftest`. Writes and deletes only under `KPHB/` and `SCRIPT/`.
  - PTP works without root. gvfsd-gphoto2 grabs the camera: `gio mount -u gphoto2://...` frees it.
  - The camera's PTP shows only `DCIM/` (no `KPHB/`), and advertises the standard ops + 0x9001 only.
- MSC (Setup menu, USB connection = MSC, cable in at power-on): the whole card as a disk; the camera is blocked
  then, so writing is safe. Used for every deploy today: copy with `cmp` check, `udisksctl unmount` + `power-off`.
- The test agent `AGENT.KPHB` (resident, started by the RAM loader): polls `KPHB/AGENT.IN`, writes
  `KPHB/AGENT.OUT`. Commands: `press/hold/release KEY`, `sleep`, `run`/`spawn`, `peek`, `ping`, `usbstart`.
  Keys go through the firmware key emulation 0x40a57538 (QEMU: emulated MENU opens mode 74). Not `CMD.TXT`:
  that is the boot shell-command file.
- `usbstart` (menu: Apps -> USB connect, which writes `usbstart` to `AGENT.IN`) starts USB on the **running**
  camera and the camera keeps working (owner checked live view/menu, 2026-11-26). But it comes up as **MSC**.
- Doom sound works on the KP (owner, 2026-11-26).

## How the firmware does USB (traced on QEMU with gdb on `StartupMode : USB`)

- The cable is the CC switch `sw_usb` (id 0x1a). The scheduler reads it once at power-on: `FUN_404e14f0` picks
  StartupMode 0 Normal / 1 HighSpeed / 2 USB / 3 DspOnly (`FUN_404aa170`). Only Normal runs `FUN_404e1770`
  (scripts), so with a cable at power-on our loader never runs. A cable plugged into the running camera does
  nothing (no enumeration); the scheduler handles 0x1a only in idle states (`FUN_404e1b24`, `FUN_404e1db4`).
- AUTO_TEST_MODE is set on this KP (CameraModeData +0x14), so the scheduler takes `BuildSubOrderAutoTest`
  (order 0x1a, "PC DEBUG" screen, `FUN_404e26d4`) instead of `BuildSubOrderExternal`. Patcher `usb_normal=1`
  makes the scheduler's check 0x404e66e8 return 0 (stock path); applied, not yet seen to change anything.
- USB runs as an application, **ExtComApp** (vtable 0x40e2bbd4, name at +0x38 = 0x40559d00, task prio 0x10,
  flag "ExtComAppFlg" at +0x80). The AppSwitcher switches GuiApp off for it: that is why the camera is blocked.
  - Session loop 0x40559fb4 (vt[14]): start 0x40559e68, then events (`FUN_40559d1c` / `FUN_40559c48`) while
    +0x95. The agent finds the object by vtable + name (its address differs between boots) and calls the loop
    on its own task: GuiApp keeps running.
  - +0xc = order: setting 0x2c3 read by `FUN_404e0fe8` (1 -> 0x17, 2 -> 0x18, `FUN_404e102c`); 0x19 printer,
    0x1a auto test. In 0x40559e68: +0x93 = 1 at start (2 for 0x19, which also makes the PTP extend buffer),
    `+0x88 vt+8(+0x93)`, `+0x84 vt+0x20(+0x92, 0x18 ? 1 : 2)`, then +0x93 = +0x92.
  - Class setter 0x4055a148 (app, class): +0x92 = class, raises the +0x74 event; the loop then stops and
    restarts the function with +0x93 = class. Called after the start from 0x409df27c (`FUN_409df12c`,
    external-transfer task) with the menu class.
- USB device start `FUN_409e40a8` (vtable 0x40e0b1a8 slot 5, called from 0x40a254f0 = USB task event 0x40000000,
  raised in 0x40559e68 at 0x40559f9c): class code 1 if byte +0x30 == 1 else 3 (`FUN_40a126ec`), then
  `mwusb_initialize` (`FUN_40a10e1c`, fails on QEMU: no USB model).
- Product info block at 0x402fff6e: VID 0x25fb, PID 0x017e (MSC) and 0x017f (PTP), table of pointers 0x400ea32c.

## Cases tried on the KP (2026-11-26)

| # | Camera state when the cable / USB started | Menu USB | What we did | Result |
|---|---|---|---|---|
| 1 | power-on with cable | PTP | nothing | PTP 017f, "PC DEBUG", camera blocked, only DCIM over PTP, scripts don't run |
| 2 | power-on with cable | MSC | nothing | MSC 017e, card as a disk, camera blocked (safe deploy path) |
| 3 | running, cable plugged | PTP | nothing | no enumeration at all |
| 4 | running | PTP | USB connect = `sw_usb` key emulation (+ usb_normal) | nothing (QEMU: the scheduler ignores it too) |
| 5 | running, cable in | PTP | usbstart, order 0x18 | MSC 017e, camera keeps working |
| 6 | running, cable in | MSC | usbstart, order 0x17 | MSC 017e |
| 7 | running, cable in | MSC | usbstart 0x17 + +0x92 = 2 before start | MSC 017e (AGENT.OUT: was 92=0 93=0) |
| 8 | (session from 7 still running) | PTP | usbstart again | `err 1` (already running): no new session, test void |
| 9 | running, cable in | ? | usbstart 0x17, then setter(2) after 1.5 s | MSC first, then the disk stops answering (I/O timeouts); replug: 017e again, no disk |
| 10 | running, no cable | ? | usbstart + setter(2), cable plugged 5 s later | 017e descriptors, no disk |

QEMU gdb (case "runtime" = 9): setter(1) at start, device start r1=2, +0x30 = 1 -> class code 1, mwusb class 1;
then our setter(2) twice. Forcing the setting read to 2 on a QEMU cold boot also gave class code 1 (QEMU never
reaches a PTP class, so it cannot show what picks 017f).

## What is left open

- What makes the device class (descriptor PID 017f) PTP. Facts: the descriptor is built at `mwusb_initialize`
  from the class code set by `FUN_40a126ec` (1 or 3 from device byte +0x30). On the KP the only PTP seen is
  case 1 (order 0x1a + menu PTP). Next: break on `FUN_40a126ec` / the writer of device +0x30 and on the class
  setter's restart path; try order 0x1a in usbstart (with the menu on PTP); or set device +0x30 / call
  `FUN_40a126ec(3)` before the device start.
- `usbstart` when a session already runs returns `err 1`; the session does not end on unplug: let it re-run the
  class setter instead, or stop the old session.
- Once PTP comes up: `./kp usb remote on`, then an own PTP opcode in the agent (op table 0x40a08058, holder
  +0x190 list, +0x322 count, op +0x18 opcode, params op+0x1c.., response `PtpOperation::SetResponse` 0x4069f3e4,
  data out via TranslateBuffer at op+0x10, run method 0x40a2aa38) for `KPHB/` files, logs and agent commands.

## Rules kept

- Never MSC while the camera runs: the camera and the PC would write the card at once. The desktop automounts
  the disk: unmount at once; read only with `udisksctl mount -o ro`. Deploy only in case 2 (camera blocked).
- Power cycle (or battery out) undoes everything; nothing here writes NAND.
