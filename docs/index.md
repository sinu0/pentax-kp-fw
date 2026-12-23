# Docs index

One line per file in `docs/`. Each file's own header says what it covers and how current it is.

## Start here

- [index](index.md): This file: one line per doc in `docs/`.
- [handoff](handoff.md): Current state and all open tasks (`- [ ]`).
- User guides: [apps](apps.md) (apps and mods on the card), [studio](studio.md) (Prism Studio), [usb-tool](usb-tool.md) (every `./kp usb` command), [card](card.md) (files on the card, `APPS.INI`), [emulator](emulator.md).
- [findings](findings.md): Stable facts: file format, platform, limits, related projects, recovery background.
- [decisions](decisions.md): Decisions log from unattended runs, open for review.
- [ideas](ideas.md): New features to choose from, and where the processor still has room.
- [features](features.md): Sony-style feature ideas ranked by value, effort and risk.
- [go-no-go](go-no-go.md): Pre-flash checklist and verified mod bundles; nothing is flashed automatically.
- [kp-e2e](kp-e2e.md): Real-camera end-to-end checks run by `./kp e2e` at milestones.
- [fw-format](fw-format.md): Firmware update file format and what the updater checks.
- [code-map](code-map.md): Ghidra regeneration steps and how to find code by feature.

## Emulator (QEMU)

- [emulator](emulator.md): Using it: commands, options, keys, scene settings, what works and what does not, tests.
- [qemu-plan](qemu-plan.md): Level-2 QEMU emulator milestones, risks and agent plan.
- [qemu-plan-recon](qemu-plan-recon.md): Early reconnaissance behind the decision to move to QEMU.
- [qemu-raw](qemu-raw.md): RAW shots in QEMU: the bayer frame, the RAW codec's registers, how DNG and PEF are coded, how a QEMU file differs from a real one, and exposure and sensor noise (`sensor-seed`).
- [soc](soc.md): The retired Python level-2 emulator (decision #38): device models and boot notes, still the firmware reference.
- [soc-plan](soc-plan.md): Original Unicorn-based level-2 emulator plan (historical) and platform facts.
- [emu-plan](emu-plan.md): Level-1 function emulator plan, prototype results and work packages.
- [movie-qemu-plan](movie-qemu-plan.md): Plan and stage results for movie recording in QEMU.
- [mmio](mmio.md): Hardware memory map, boot trace and peripheral models for the emulator.
- [scenarios](scenarios.md): Function-entry traces (made with the retired Python emulator) showing which code runs for each screen or key.
- [survey](survey.md): Debug command survey of the DC image, with findings.
- [linux-m10v-compare](linux-m10v-compare.md): Our USIO, SD host and timer models checked against mainline Linux.
- [milbeaut-related](milbeaut-related.md): Related Milbeaut and camera projects reviewed for SD boot ideas.

## Firmware internals

- [af](af.md): Autofocus map for phase and contrast AF, with tunable parameters.
- [af-loop-model](af-loop-model.md): Design and results of the QEMU model for the phase-AF loop.
- [bitrate](bitrate.md): Movie bitrate tables, recording limits and the patch for them.
- [movie-progressive](movie-progressive.md): Why `movie_progressive` hangs 1080p50/60 (encoder load doubled, overflow abort wedges); retire it.
- [temperature](temperature.md): Temperature sensors, status levels and overheat shutdown logic.
- [icons](icons.md): UI icon resource format, palette and how to replace an icon.
- [gui-modes](gui-modes.md): GuiModeManager CreateMode table: mode ids, classes and groups.
- [menu-map](menu-map.md): camera MENU pages (modes 74..90), line names and key paths, seen in QEMU.
- [ptp-vendor-ops](ptp-vendor-ops.md): Pentax vendor PTP operations reverse engineered from the DC image.
- [developers-mode](developers-mode.md): How the camera enters Developers mode, with real-hardware checks; SAVE_NANDFS read-only verdict and the DANGEROUS items.
- [modeset-file](modeset-file.md): Mode set file name, when it is read, and how Developers mode is chosen.
- [debug-txt](debug-txt.md): The `C:\Debug.txt` dump-file slot: what it does and write safety.
- [nandfs-img](nandfs-img.md): The `C:\NANDFS.IMG` writer: image size, path and write safety.
- [sdptbl](sdptbl.md): The `C:\SDPTBL.bin` reader: file layout and safety notes.
- [sysparam](sysparam.md): The `C:\SYSPARAM.TXT` reader: when it runs and its text format; settings store, its 6 copies and FW_SETTING_SYNC; exposure compensation setting 0x2d; Camera Control setting IDs (ISO, WB, format, metering, AF, drive).
- [ftest-txt](ftest-txt.md): Built-in file-system self-test files: what they read and write.

## Mods and KPHB apps

- [mods](mods.md): Flash mods (written, built, checked) and how runtime mods work: safe mode, crash record, live switching.
- [apps](apps.md): For the photographer: the launcher's tabs, what each app does with its keys, files and settings, every runtime mod with its values, updating the card.
- [mjpeg-video](mjpeg-video.md): Hardware MJPEG AVI video recorder (`mjpeg.kphb`): 2K/2.5K/3K, true 1080p50/60, 100/150/200 fps slow-mo, HW benchmark; its 3K live-view source (`kphb_lv3k.h`) is shared with Live ND (`livend.kphb`).
- [launcher-menu-plan](launcher-menu-plan.md): Plan for the KPHB homebrew launcher menu, SD layout and roadmap.
- [stage4-stage6](stage4-stage6.md): Read-only dump mod and homebrew loader stages, with verified facts.
- [firmware-backport-analysis](firmware-backport-analysis.md): Newer Pentax firmware compared, and which features could be backported.

## Prism Studio (KP Studio) and USB

- [studio](studio.md): User guide: start options, Capture aids and keys, automations, library, export, client viewer, troubleshooting.
- [kp-studio-plan](kp-studio-plan.md): Prism Studio (KP Studio) engineering plan, safety contract and staged roadmap.
- [kp-studio-api](kp-studio-api.md): Server and web contract for Prism Studio (KP Studio): HTTP, WebSocket, controls.
- [usb-live](usb-live.md): Live USB PTP control of the running camera: implementation and tests.
- [kp-shots](kp-shots.md): Studio/agent shots, KP hangs (mode 259, reboot, PowerHold) and the `[DRAM]` pool line.
- [lv-jpeg](lv-jpeg.md): Live view JPEG from the hardware encoder: producer, agent op, FPS.

## Recovery and flashing research

- [recovery-plan](recovery-plan.md): Staged plan for recovering a camera that will not start; the real block 0 (PAR words, LUTs, no NAND loader, raw read artefacts).
- [sdwriter](sdwriter.md): SD Writer factory NAND writer: files, NAND layout and safety.
- [rx113-boot](rx113-boot.md): RX113 boot supervision and what selects the SD boot mode.

## Plans and logs

- [night-shift-prompt](night-shift-prompt.md): Prompt template for an autonomous overnight work session.
- [progress/](progress/): Closed tasks and run logs: `night-2026-11-27.md`, [done-2026-12-23.md](progress/done-2026-12-23.md) (moved out of the handoff).

## Historical (kept for reference; check against newer docs before relying on them)

- [qemu-plan-recon](qemu-plan-recon.md): Reconnaissance for decision #27, superseded by the `qemu-plan.md` milestones.
- [soc-plan](soc-plan.md): Unicorn-based plan; the level-2 emulator is QEMU now, the Python one was retired (decision #38).
- [emu-plan](emu-plan.md): Level-1 plan whose work packages appear built; looks finished, not checked.
- [recovery-plan](recovery-plan.md): Its Stage 1 list is corrected by `sdwriter.md`, which it points to.
- [kp-studio-plan](kp-studio-plan.md): Status snapshot from 2026-11-26; stage progress may have moved on since.
