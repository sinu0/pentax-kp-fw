# What is on the card

Everything of ours is in `C:\KPHB\` and `C:\script\`; `C:` is the SD card. Pictures in `DCIM` are only read. Delete both folders and the card is an ordinary card again.

Apps are called `.KPH` on the card and `.kphb` in the repository: the KP opens only names of 8.3 letters on a FAT32 card. `APPS.INI` may say either.

## Cards you can make

`./kp card SD --mode MODE`:

| Mode | At power-on |
|---|---|
| `launcher` | the launcher, the agent for USB and all apps; `--mods` also writes a first `MODS.INI` |
| `patcher` | only the runtime mods of `MODS.INI` |
| `doom`, `hello` | that one app |
| `dump` (the normal one if you leave out `--mode`) | copies the camera's NAND, low memory and board data to `C:\DUMP\`; reads only. `--dump-req "N"` = the number of blocks (normally 130), `"N rom"` also the boot ROM. Read [stage4-stage6](stage4-stage6.md) first |

`--enable-script-mode` instead makes the one-time card that lets the camera run scripts from a card ([README](../README.md), "On a real Pentax KP").

## Files that start things

| File | What it is |
|---|---|
| `script\startup.ttl`, `KPHB\CMD.TXT`, `KPHB\LOADER.BIN` | the start: the camera runs the script, which loads the loader |
| `KPHB\MENU.KPH`, `AGENT.KPH`, `PATCHER.KPH` | launcher, USB agent, runtime mods. Order: the patcher (only if there is a `MODS.INI`), the agent, the launcher |
| `KPHB\AUTOEXEC.BIN` | the one app of a `doom`, `hello` or `patcher` card; not used when there is a launcher |
| `KPHB\APPS\*.KPH` | the apps |
| `DUMP.REQ` | asks for the dump at power-on; delete it afterwards |

## Files you can edit

All optional; one `key=value` per line.

| File | For | Where the keys are |
|---|---|---|
| `KPHB\APPS.INI` | the list in the launcher | below |
| `KPHB\MODS.INI` | the mods to switch on at every start | [apps](apps.md), "Mods". Also `patch32=ADDR,OLD,NEW` for one word of your own; it is written only if OLD is there |
| `KPHB\MJPEG.INI`, `LIVEND.INI`, `TIMELAPS.INI`, `FOCSTACK.INI`, `MOTION.INI`, `FXHOLD.INI` | one app each | [apps](apps.md) |
| `script\*.TTL` | the Scripts tab | [launcher-menu-plan](launcher-menu-plan.md), "Scripts tab" |

## `APPS.INI`

```
[Time-lapse]
bin=C:\KPHB\APPS\TIMELAPS.KPHB
group=Shooting
bg=1
uses=screen,raw
auto=1
desc=A series that follows the light from day to night
```

| Key | Meaning |
|---|---|
| `[Name]` | starts an entry; at most 23 letters. The list has the order of the file, at most 32 entries |
| `bin` | the app |
| `group` | LEFT/RIGHT jump from group to group; keep the entries of a group together |
| `bg` | `1` = runs in the background after the launcher closes |
| `uses` | what a background app needs for itself: `screen` (the box in live view), `raw` (the RAW key), both or `none`. Two that need the same do not run together. Left out = both |
| `auto` | `1` = starts with the camera; background apps only. Not in safe mode, and not with GREEN held at power-on |
| `desc` | the text under the list, two lines of 84 letters |

The file may have 8 KB. `./kp card` writes it anew, so keep a copy of your own.

## What the apps and tools write

| File in `KPHB\` | From |
|---|---|
| `MJPEG\`, `LIVEND\`, `TRAILS\`, `GRADND\`, `ASTRO\` | pictures and clips of the apps |
| `USERBOX\BOX*`, `AFHV.BIN` | settings saved by USER Mode BOX; AF points of AF Point H/V |
| `FOCSTACK.LST` | the frames of the last focus stack, for Trails ND HDR Focus |
| `ASTRO3.CSV` | the measured drift of AstroTracer T3 |
| `PATCHER.LOG`, `MJPEG.LOG`, `LIVEND.LOG`, `SOUND.LOG`, `FW.LOG`, `SNAP.TXT` | logs: mods at start, MJPEG Video, Live ND, Doom's sound, Firmware log, State snapshot |
| `CRASH.TXT` | the last fault; the launcher's Crash tab shows and deletes it |
| `BOOTING` | there only while the camera starts with mods. Found at the next start, it means that start did not finish: safe mode |
| `AGENT.IN`, `AGENT.OUT` | lines for the agent and its answers ([usb-tool](usb-tool.md)) |

For a bug report send `CRASH.TXT` and the logs. Look at `SNAP.TXT` and `FW.LOG` before you publish them.
