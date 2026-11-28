# Camera MENU map (QEMU, fw 1.31, still mode, no card, `kaf` lens)

Walked with `tools/menu_walk.py` (stock firmware, OK never pressed); screenshots are 720x480 LCD dumps. Reproduce: `TMPDIR=$PWD/ext/tmp .venv/bin/python tools/menu_walk.py OUTDIR` (about 25 min, one QEMU).

## Navigation rules

- The status screen is GUI mode 1. Press `menu` (after about 1.8 s of guest time, when the CC starts scanning keys): page 1 of the still tab opens (mode 74) with the focus on the **tab header** (no highlighted line).
- Header focus: `right` / `left` step through the 17 pages in order, tab by tab; after page 17 comes page 1 again. Each page is its own mode id 74..90 (`New Mode Id` in the log). The hidden TestMenu (91) is not on this path.
- `down` from the header enters line 1 and walks the lines; greyed lines are skipped; one more `down` after the last line returns to the header. `down` changes no mode id.
- Key path to line K of page N: `menu`, `right` x(N-1), `down` x K (K counts selectable lines only).
- A highlighted line shows its full name (the list shows short names) and a `>` arrow at the right: OK (or `right`) opens a popup or sub-screen. Sub-screens were not entered here, so no ids for them; control-panel popups 32..73 and dialogs 92..189 are in `docs/gui-modes.md`.
- Allow about 700 ms of guest time after each key before a screenshot.
- Greyed in this state: Lens Correction and Input Focal Length (no lens data), Custom Image and Digital Filter on the movie tab (still lever), Slideshow / Protect All / Delete All (no images).

## Pages

| Page | Tab | Mode | `right` x | Lines (list name; full name when different) |
|---|---|---|---|---|
| 1 | Still 1 | 74 | 0 | Custom Image; AF with Viewfinder ("Autofocus when shooting with viewfinder"); AF with Live View; AF Assist Light; AE Metering; ISO AUTO Setting; Program Line |
| 2 | Still 2 | 75 | 1 | Shutter Mode Selection; Image Capture Settings; D-Range Settings ("Dynamic Range Settings"); Noise Reduction |
| 3 | Still 3 | 76 | 2 | Clarity; Skin Tone; Digital Filter; HDR Capture ("High Dynamic Range Image"); Pixel Shift Resolution; ASTROTRACER |
| 4 | Still 4 | 77 | 3 | AA Filter Simulator ("Anti-Aliasing Filter Simulator"); Shake Reduction; Horizon Correction ("Automatic Horizon Correction"); Composition Adjust.; Lens Correction (grey); Input Focal Length (grey) |
| 5 | Still 5 | 78 | 4 | Viewfinder Overlay ("Transparent Viewfinder Overlay"); Live View; Instant Review; Other Display Settings; Button Customization; Memory; Save USER Mode |
| 6 | Movie 1 | 79 | 5 | Custom Image (grey); AF with Live View; AF Assist Light; AE Metering; Movie Capture Settings; Recording Sound Level |
| 7 | Movie 2 | 80 | 6 | D-Range Settings; Digital Filter (grey); Movie SR; Live View; Button Customization |
| 8 | Playback | 81 | 7 | Slideshow (grey); Protect All Images (grey); Delete All Images (grey); Quick Zoom; Playback Sound Volume; LCD Display |
| 9 | Setup 1 | 82 | 8 | Language/language; Date Adjustment; World Time; Text Size; Sound Effects |
| 10 | Setup 2 | 83 | 9 | LCD Display Settings; Outdoor View Setting; Night Vision LCD Display ("Night Vision Red Light LCD Display"); Indicator Lamps |
| 11 | Setup 3 | 84 | 10 | Wi-Fi; GPS/E-Compass ("GPS/Electronic Compass"); USB Connection; Video Out Resolution; External Input Devices; Auto Power Off |
| 12 | Setup 4 | 85 | 11 | Create New Folder; Folder Name; File Name; File No.; Copyright Information; Format (never press OK) |
| 13 | Setup 5 | 86 | 12 | Pixel Mapping; Dust Removal; Sensor Cleaning; Select Battery; Certification Marks; Firmware Info/Options; Reset (never press OK) |
| 14 | Custom 1 | 87 | 13 | 1 EV Steps; 2 Sensitivity Steps; 3 Meter Operating Time; 4 Auto EV Compensation; 5 Link Exposure and Focus; 6 AE-L with AF Locked; 7 Bulb (B) Mode Options |
| 15 | Custom 2 | 88 | 14 | 8 Shutter Release While Charging; 9 Bracketing Order; 10 One-Push Bracketing; 11 Interval Shooting Options; 12 Autofocus Operation in Continuous Shooting; 13 White Balance Adjustment...; 14 Auto White Balance under Tungsten (names cut on the LCD) |
| 16 | Custom 3 | 89 | 15 | 15 White Balance When Using Flash; 16 Color Temperature Step; 17 Enable or Disable Operations; 18 Four-way Controller Operation; 19 Automatically turns Shake Reduction...; 20 Save Rotation Info; 21 Save Menu Location |
| 17 | Custom 4 | 90 | 16 | 22 Catch-in Focus; 23 AF Fine Adjustment; 24 Using Aperture Ring; Reset All Custom Functions (never press OK) |

Not walked: the sub-screens behind OK, the movie-lever variants of the tabs (lines may differ with the lever on movie), the Development / Debug menus (TestMenu 91, `docs/handoff.md` warns about `LENS CPU FWUP`).

## Screenshots

Not in the repo: `ext/screenshots/menu-{still1,still4,still5,movie1,playback,setup3,setup5,custom1}.png`.
