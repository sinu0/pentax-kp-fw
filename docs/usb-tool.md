# `./kp usb`: every command

The running camera from the command line, over the USB cable. How it works inside: [usb-live](usb-live.md). With pictures and buttons instead: [studio](studio.md).

## Connect

1. The card needs the launcher set (`./kp card SD --mode launcher`): its agent (`AGENT.KPH`) answers the computer.
2. Switch the camera on, wait for the status screen, then plug the cable in. The agent starts USB by itself; if not, start *USB connect* in the launcher.
3. `./kp usb info` prints the camera and the agent. *Device busy* or *no access*: the desktop has taken the camera; `gio mount -u gphoto2://...`, then again.

Without the agent only `info`, `ls`, `get`, `put`, `logs`, `condition` and `remote` have a way through the camera's stock USB, and only for the card.

One command at a time, and not while Studio is connected: only one program can have the camera. Any command also works on the emulator: `./kp emu-link`, then `./kp usb --emu SOCKET COMMAND`.

## Files

A path without a drive is on the card: `KPHB/FW.LOG` is `C:\KPHB\FW.LOG`. Quote backslashes in the shell. Writing is allowed on the card only, and never to a `FWDC*` file.

| Command | What it does |
|---|---|
| `ls [PATH]` | list a folder, normally `C:\KPHB` |
| `get REMOTE [LOCAL]` | copy to the computer; `-` prints it |
| `put LOCAL REMOTE` | copy to the card, then read it back and compare |
| `rm REMOTE`, `mkdir REMOTE` | delete a file, make a folder |
| `sync` | update the loader, launcher, agent, patcher and 13 of the apps ([apps](apps.md), "Updating the card"); then restart the camera |
| `logs` | print every `C:\KPHB\*.LOG` |
| `msc-sync [DIR]`, `msc-logs [DIR]` | the same two for a card in a card reader; without `DIR` it looks under `/run/media`, `/media` and `/mnt` |

## Buttons, dials, apps

| Command | What it does |
|---|---|
| `key NAME [MS]` | press and let go, 150 ms unless you say (at most 10000) |
| `hold NAME`, `release NAME` | keep it down, let it go. While held, the real button does nothing |
| `dial fd\|rd N` | turn the front or rear dial by N clicks, -3..3 |
| `dial md\|sfd N` | put the mode dial or smart function dial at a position, until the real dial moves; 255 gives it back at once. Numbers: [usb-live](usb-live.md), "Keys, levers and dials" |
| `run PATH`, `spawn PATH` | start an app; `spawn` is for background apps, a second time stops it |
| `do "LINE" "LINE" ...` | several lines for the agent in one go (below) |

Names: `ok left right up down info menu disp` (playback) `erase green raw afmode afstart sws` (half press) `swr` (shutter) `live movie light lock iso xvavset preview flpop afareasel afmdsel self gps door usb main`. `live` and `movie` are positions of a lever: live view lasts as long as you `hold live`.

## Shooting

| Command | What it does |
|---|---|
| `exposure` | mode, shutter, aperture, ISO, EV and battery; only reads |
| `shoot --force` | half press, then shutter. Refused without `--force` on a real KP, because an early agent left the shutter pressed: watch the camera; if it hangs, take the battery out |
| `remote on`, `remote off` | Pentax's own tether mode; `focus` and `shoot --tether` need it |
| `shoot --tether --force` | a shot in tether mode |
| `focus STEPS` | move the focus in tether mode: positive = farther, negative = nearer |
| `condition [-o FILE]` | the block of data that Pentax's tether software reads |

## Screen, log, settings

| Command | What it does |
|---|---|
| `screen OUT.png` | the camera's screen as a PNG. `--layer composite` (normal), `osd1` (menus), `osd0` (overlays) or `lv` (live view only); `--half` live view at half size; `--jpeg` live view compressed by the camera |
| `bench-feed [--seconds N] [--flags F] [--half] [--jpeg]` | speed of the live picture. Flags add up: 1 live view, 2 OSD0, 4 OSD1, 8 compress the overlays, 0x20 half size, 0x40 JPEG; normally 0xf |
| `fwlog [--follow]` | the firmware's own log from memory; `--follow` goes on until Ctrl+C |
| `setting get ID` | one setting of the camera, ID 0..0x2F7 |
| `setting set ID VALUE` | change it (0..255). **The camera keeps it after power-off.** The old value goes into `ext/settings-journal.tsv` |
| `setting undo` | put the last changed one back; for an ID below 0x1AE the mode dial must be where it was |
| `setting dump [FILE]` | save all of them, normally in `ext/` |

## Memory and the debug shell

For people who work on the firmware. A wrong `poke` can hang the camera; it is gone after power-off.

| Command | What it does |
|---|---|
| `peek ADDR LEN [-o FILE]` | read memory or registers, as a hex dump or into a file |
| `poke ADDR HEX` | write bytes to RAM; `@FILE` takes them from a file, `--u32` takes one number, `--lcd` also allows the LCD registers at `0x200C0000` |
| `shell CMD ...` | a command of the firmware's debug shell, with what it prints. Commands that could write to flash, NAND, EEPROM, registers or calibration are refused by the tool and by the agent |
| `selftest` | checks the tool itself, without a camera |

## Lines for the agent

`do` sends these. The agent also takes them from a file, without a computer: write them to `C:\KPHB\AGENT.IN` (at most 2 KB, one per line, `#` for a comment). It runs the file, deletes it and writes the answers to `AGENT.OUT`. Each line gets an answer, `ok ...` or `err ...`.

| Line | What it does |
|---|---|
| `press KEY [MS]`, `hold KEY`, `release KEY`, `dial NAME N` | as above |
| `sleep MS` | wait, at most 60000 |
| `run PATH`, `spawn PATH`, `shell CMD` | as above |
| `setting get ID`, `setting set ID VALUE` | as above, but **without** the journal: no `undo` |
| `mod`, `mod KEY VALUE`, `mod KEY off`, `mod off`, `mod save` | list the runtime mods, switch one, all off, write `MODS.INI`. Keys and values: [apps](apps.md), "Mods" |
| `peek ADDR [LEN]`, `poke32 ADDR VALUE` | at most 256 bytes; one word |
| `ping` | time since start, screen mode, USB state |
| `pause 1`, `pause 0` | stop and resume the camera's own screens and keys |
| `usbstart`, `usbstop`, `usbauto 0\|1` | USB session on, off; start by itself when a cable is in |
| `kphb`, `osdstat`, `framebench`, `jpegbench [KB]`, `ptptest`, `pri`, `crashtest [fw]` | diagnosis: where modules are loaded, what redraws the screen, speed of memory and JPEG, a test of the USB commands, task priority, a fault on purpose for the crash catcher |

```sh
./kp usb do "press menu" "sleep 300" "press menu"
./kp usb do "mod zebra_high 235"
```
