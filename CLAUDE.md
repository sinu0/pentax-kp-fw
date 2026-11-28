# Pentax KP firmware (fw 1.31): rules for agents

RAM-only mods, the QEMU emulator and KP Studio. Start at `docs/handoff.md` (state and open tasks), `docs/index.md` (every doc in one line) and `docs/decisions.md`.

## Safety (no exceptions)
- Never risk bricking the camera: no NAND writes, no firmware flashing. A hang is OK, damage is not.
- QEMU first. Nothing goes to the camera unless the owner is present: no USB, `./kp usb`, `./kp e2e`, and no actions on a running Studio (127.0.0.1:8732). No new firmware mods without the owner (decision #23).
- Live KP tests only with the owner: describe the test, wait for their "start". Levers and live view only on request (camera wear). Never stop a running `./kp studio --allow-shoot`.
- Small local commits with explicit paths (`git commit <paths>`, never `-a`); no push, no history rewrite. Do not delete other people's files or `camera-backup/`. Downloads only with the owner's OK.
- Camera-specific data (`camera-backup/`, serial number, Wi-Fi) never goes into the repo.
- Every commit ends with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.

## Working
- Talk to the owner in Polish; code, commits and docs in English.
- Tasks are `- [ ]` lines in `docs/handoff.md`; tick them, do not delete them. Add what is left unfinished as open tasks.
- Decide on your own when the owner is away. A decision that was hard or really needs the owner's choice goes into `docs/decisions.md` marked **needs owner confirmation**: what you chose, the options and why.
- Tests: `./kp test quick` (~20 s) before a card goes to the camera, `./kp test qemu` for the QEMU suite; one heavy QEMU run at a time.

## Context and agents
- Context is precious: grep and line ranges, not whole files. Keep docs split by topic and short; move closed items out of the way.
- Up to 2-3 agents at once. Pick the model and thinking level per task (Haiku for mechanical work, Sonnet for normal coding, Opus for hard reverse engineering and debugging). Agents that change code work in a worktree; review and merge their work yourself.
- Pace the work to the session and 5-hour limits so it never stops; switch to cheap work (docs, review) near a limit.
- The machine is short of RAM, swap and disk: `/tmp` is a RAM tmpfs. Check `free -m` and `df -h /tmp ~` before heavy QEMU runs; stop the QEMU, servers and temp dirs you started; put big test temp files in `ext/tmp` (`TMPDIR`; from a deep worktree path use a shorter dir, QEMU unix sockets allow ~107 chars).
