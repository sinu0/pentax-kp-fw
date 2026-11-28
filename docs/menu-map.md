# Camera MENU map (QEMU, fw 1.31, still mode, no card, `kaf` lens)

Walked with `tools/menu_walk.py` (stock firmware); screenshots are 720x480 LCD dumps. Reproduce: `TMPDIR=$PWD/ext/tmp .venv/bin/python tools/menu_walk.py OUTDIR [30] [sub] [movie]` (one QEMU; plain = pages only, `sub` also opens the sub-screens, `movie` holds the movie lever; a few minutes each with turbo).

## Navigation rules

- The status screen is GUI mode 1. Press `menu` (after about 1.8 s of guest time, when the CC starts scanning keys): page 1 of the still tab opens (mode 74) with the focus on the **tab header** (no highlighted line).
- Header focus: `right` / `left` step through the 17 pages in order, tab by tab; after page 17 comes page 1 again. Each page is its own mode id 74..90 (`New Mode Id` in the log). The hidden TestMenu (91) is not on this path.
- `down` from the header enters line 1 and walks the lines; greyed lines are skipped; one more `down` after the last line returns to the header. `down` changes no mode id.
- Key path to line K of page N: `menu`, `right` x(N-1), `down` x K (K counts selectable lines only).
- A highlighted line shows its full name (the list shows short names) and arrows at the right: `>` alone (x 688..703) = OK opens a sub-screen (own mode id, tables below); `<` and `>` or `<` alone = an inline value (`left`/`right` change it, OK does nothing, a following MENU leaves the whole menu). Control-panel popups 32..73 and dialogs 92..189 are in `docs/gui-modes.md`.
- Sub-screens: OK on a `>` line sets the mode id in the table (one `New Mode Id`); MENU goes back (mode = the page's id 74..90) with the focus still on the same line, so the walk continues with `down`. A sub-screen opens with its first line highlighted; its own `>` lines open a value popup (not entered).
- Allow about 700 ms of guest time after each key before a screenshot.
- Greyed in this state: Lens Correction and Input Focal Length (no lens data), Custom Image and Digital Filter on the movie tabs, Slideshow / Protect All / Delete All (no images).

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

## Sub-screens (still lever; mode id in brackets)

Each row is a `>` line of the page; title and lines are as read from the screenshots (long lists scroll; a description box sits at the bottom). Screenshots of the walk: `pNN_dK_sub.png` (NN = page - 1, K = selectable line).

| Page / line | Sub-screen title [mode] | Lines / content |
|---|---|---|
| 1 Custom Image | "Bright" [23] | grid of 13 image-finish icons + colour hexagon (title = current preset) |
| 1 AF with Viewfinder | AF with Viewfinder [93] | AF Mode; AF Active Area; AF.S Setting; 1st Frame Action in AF.C; Action in AF.C Cont.; Hold AF Status |
| 1 AF with Live View | AF with Live View [95] | AF Active Area; Focus Peaking; AF.S Setting |
| 1 ISO AUTO Setting | ISO AUTO Setting [126] | ISO Range (Maximum); ISO Range (Minimum); ISO Sensitivity Options; Minimum Shutter Speed |
| 2 Shutter Mode Selection | Shutter Mode Selection [100] | Shutter Mode Selection (+ description box) |
| 2 Image Capture Settings | Image Capture Settings [92] | File Format; JPEG Recorded Pixels; JPEG Quality; RAW File Format; Color Space |
| 2 D-Range Settings | D-Range Settings [101] | Highlight Correction; Shadow Correction |
| 2 Noise Reduction | Noise Reduction [102] | Slow Shutter Speed NR; High-ISO NR |
| 3 Digital Filter | "No Filter" [25] | icon grid of 10 filters |
| 3 HDR Capture | HDR Capture [98] | HDR Capture; Bracket Value; Auto Align (checkbox) |
| 3 Pixel Shift Resolution | Pixel Shift Resolution [104] | Pixel Shift Resolution; Motion Correction |
| 3 ASTROTRACER | ASTROTRACER [105] | ASTROTRACER; Precise Calibration (grey) |
| 5 Viewfinder Overlay | Viewfinder Overlay [106] | Electronic Level; Superimpose AF Area |
| 5 Live View | Live View [107] | Grid Display; Electronic Level; Histogram Display; Highlight Alert; Flicker Reduction |
| 5 Instant Review | Instant Review [109] | Display Time; Zoom Review; Save RAW Data; Delete; Histogram Display; Highlight Alert |
| 5 Other Display Settings | Other Display Settings [129] | Guide Display (inline); Display Color (colour strip) |
| 5 Button Customization | Button Customization [110] | Fx1; Fx2; Fx3; AF/AE-L Button; ... (several sub-pages, tab dots) |
| 5 Memory | Memory [118] | checkboxes: Sensitivity; EV Compensation; Flash Mode; Flash Exposure Comp.; Drive Mode; White Balance; ... |
| 5 Save USER Mode | Save USER Mode [121] | Save Settings; Rename USER Mode; Check Saved Settings; Reset USER Mode |
| 6 AF with Live View | AF with Live View [130] | AF Mode; AF Active Area; Focus Peaking |
| 6 Movie Capture Settings | Image Capture Settings [131] | Recorded Pixels; Framerate |
| 6 Recording Sound Level | Recording Sound Level [132] | Recording Sound Level |
| 7 D-Range Settings | D-Range Settings [133] | Highlight Correction; Shadow Correction |
| 7 Live View | Live View [134] | Grid Display; Electronic Level; Histogram Display; Highlight Alert; Flicker Reduction |
| 7 Button Customization | Button Customization [136] | AF/AE-L Button; E-Dial Programming |
| 8 LCD Display | LCD Display [145] | Auto Image Rotation; Grid Display; Highlight Alert |
| 9 Language/language | Language [148] | 3-column list of 18 languages (English, Francais, Deutsch ... Japanese) |
| 9 Date Adjustment | Date Adjustment [149] | Date Format; Date; Time |
| 9 World Time | World Time [150] | Time Setting; Destination; Hometown |
| 9 Sound Effects | Sound Effects [152] | Volume; In-focus; AE-L; Self-timer; Mirror Up; ... (2 sub-pages) |
| 10 LCD Display Settings | LCD Display Settings [155] | Brightness Level (grey ramp, RGB bars, slider) |
| 10 Indicator Lamps | Indicator Lamps [154] | Self-timer; GPS LED Indicators |
| 11 Wi-Fi | Wi-Fi [176] | Action Mode; Communication Info; Reset Settings |
| 11 GPS/E-Compass | GPS/E-Compass [161] | GPS Time Sync; Calibration (grey) |
| 11 External Input Devices | External Input Devices [181] | External Input Devices (+ description) |
| 12 Folder Name | Folder Name [170] | Date / Custom, folder-name preview |
| 12 File Name | File Name [171] | sRGB `IMGP`; AdobeRGB `_IMG`; movie `IMGP` (file-name prefixes) |
| 12 File No. | File No. [173] | Sequential Numbering; Reset File Number |
| 12 Copyright Information | Copyright Information [158] | Embed Copyright Data; Photographer; Copyright Holder |
| 13 Select Battery | Select Battery [172] | Auto Select (battery picture) |
| 13 Certification Marks | Certification Marks [169] | static regulatory-mark screen |
| 14 lines 1..7 | 1 EV Steps; 2 Sensitivity Steps; 3 Meter Operating Time; 4 Auto EV Compensation; 5 Link AE and AF Point; 6 AE-L with AF Locked; 7 Bulb (B) Mode Options [186] | numbered choice list (`1 .. n`), current one highlighted, description box below |
| 15 lines 1..7 | 8 Release While Charging; 9 Bracketing Order; 10 One-Push Bracketing; 11 Interval Shooting Options; 12 AF in Interval Shooting; 13 WB Adjustable Range; 14 AWB in Tungsten Light [186] | same |
| 16 lines 1, 3..7 | 15 WB When Using Flash; 17 Enable/Disable Control; 18 4-way Controller Settings; 19 Auto SR Off; 20 Save Rotation Info; 21 Save Menu Location [186] | same (line 2 = 16 Color Temperature Step, inline) |
| 17 lines 1, 3 | 22 Catch-in Focus; 24 Using Aperture Ring [186] | same |
| 17 line 2 | 23 AF Fine Adjustment [187] | `1 Off` with a `>` (deeper popup, not entered) |

Inline only (arrows `<`/`<>`, no sub-screen): 1 AF Assist Light, AE Metering, Program Line; 3 Clarity, Skin Tone; 4 all four lines; 6 AF Assist Light, AE Metering; 7 Movie SR; 8 Quick Zoom, Playback Sound Volume; 9 Text Size; 10 Outdoor View, Night Vision; 11 USB Connection, Video Out Resolution, Auto Power Off; 16 Color Temperature Step.

Not opened on purpose (they format, reset, run a mechanism or may confirm): 12 Create New Folder and Format; 13 Pixel Mapping, Dust Removal, Sensor Cleaning, Firmware Info/Options, Reset; 17 Reset All Custom Functions (`NO_OK` in the script). An earlier walk with a wrong skip list entered them once (QEMU, nothing confirmed, left with MENU): Create New Folder [157], Format [166], Dust Removal [164], Sensor Cleaning [165], Reset [160], Reset All Custom Functions [189]: dialogs, ids only. Development / Debug menus (TestMenu 91, `LENS CPU FWUP`, `docs/handoff.md`) are not on this path and were never touched.

## Custom function table (`0x41023914`, 25 x 0x20)

RAM in the ZI area that overlaps the scatter-load source (0x41012ab0..), filled at boot by the static initialiser at `0x40a357c4` (no direct caller found; `FUN_40a357d0` in the export starts mid-function): 25 `memcpy`s from the ROM templates `0x40a8e2d0 + i*0x20`. Entry: `+0x00` u8 1 = choice list (0 = Reset), `+0x04` property id (`FUN_4070a2e4(ctx, id, value)` in `FUN_40839af0`), `+0x08` / `+0x0c` short / long text (per-language `{len, ptr}`, chars minus 0x1e), `+0x10` page (Custom 1..4 = 0..3, menu page id - 0xe in `FUN_407c231c`), `+0x11` line, `+0x12` option count, `+0x14` u8 value per option, `+0x18` / `+0x1c` option label / description text pointers.

OK on a line opens GUI **186** (`CustomSubMenuMode`) with argument = entry index i (= CF number - 1) and 200; i 22 (`+0x04` = 0x18b) opens **187** (AF Fine Adjustment), i 24 opens **189** (Reset). Inside 186/187 left/right step i over 0..23 with wrap (`FUN_408390b8`, `FUN_40839a40`, `FUN_4083c920`), so Reset is not reachable by scrolling. Writing 0x173/0x174 also calls `FUN_40713fe4`; writing 0x185 also sets 0x193 = 0.

| i | page.line | prop | short name | n | values |
|---|---|---|---|---|---|
| 0 | 0.0 | 0x173 | EV Steps | 2 | 1, 0 |
| 1 | 0.1 | 0x174 | Sensitivity Steps | 2 | 0, 1 |
| 2 | 0.2 | 0x175 | Meter Operating Time | 4 | 0..3 (10 s, 3 s, 30 s, until off) |
| 3 | 0.3 | 0x176 | Auto EV Compensation | 2 | 0, 1 |
| 4 | 0.4 | 0x177 | Link AE and AF Point | 2 | 0, 1 |
| 5 | 0.5 | 0x17a | AE-L with AF Locked | 2 | 0, 1 |
| 6 | 0.6 | 0x178 | Bulb (B) Mode Options | 2 | 0, 1 |
| 7 | 1.0 | 0x18e | Release While Charging | 2 | 0, 1 |
| 8 | 1.1 | 0x17d | Bracketing Order | 4 | 0..3 |
| 9 | 1.2 | 0x17e | One-Push Bracketing | 2 | 0, 1 |
| 10 | 1.3 | 0x17f | Interval Shooting Options | 2 | 0, 1 |
| 11 | 1.4 | 0x180 | AF in Interval Shooting | 2 | 0, 1 |
| 12 | 1.5 | 0x181 | WB Adjustable Range | 2 | 1, 0 |
| 13 | 1.6 | 0x182 | AWB in Tungsten Light | 2 | 0, 1 |
| 14 | 2.0 | 0x183 | WB When Using Flash | 3 | 2, 3, 0 |
| 15 | 2.1 | 0x184 | Color Temperature Steps | 2 | 0, 1 |
| 16 | 2.2 | 0x185 | Enable/Disable Control | 2 | 0, 1 |
| 17 | 2.3 | 0x186 | 4-way Controller Settings | 2 | 0, 1 |
| 18 | 2.4 | 0x187 | Auto SR Off | 2 | 0, 1 |
| 19 | 2.5 | 0x188 | Save Rotation Info | 2 | 0, 1 |
| 20 | 2.6 | 0x189 | Save Menu Location | 2 | 0, 1 |
| 21 | 3.0 | 0x18a | Catch-in Focus | 2 | 0, 1 |
| 22 | 3.1 | 0x18b | AF Fine Adjustment [187] | 3 | 0, 1, 2 (Off, Apply All, Apply One) |
| 23 | 3.2 | 0x18c | Using Aperture Ring | 2 | 0, 1 |
| 24 | 3.3 | - | Reset Custom Functions [189] | 0 | - |

Values are in option order (first option = first label). Decoded statically from `main.bin`; the table matches the QEMU walk above (page and line of every name).

## Movie lever (`movie` flag: lever held after boot, GUI mode 3 = movie standby)

- MENU opens **page 6 (Movie 1, mode 79)** with the focus on the header (not page 1); `right` goes 79..90, 74..78, 79: the same 17 pages and ids, only the start differs.
- Differences on the shooting tabs: **Movie 1**: Custom Image enabled (6 lines); **Movie 2**: Digital Filter enabled (5 lines); **Still 1**: Custom Image grey (6 selectable lines); **Still 3**: Digital Filter grey (5 lines); **Still 5**: Save USER Mode grey (6 lines). The other pages have the same lines and arrows; pages 10 and 14..17 differ in a few pixels on single lines (not examined). Sub-screens were walked on the still lever only.

## Screenshots

Not in the repo: `ext/screenshots/menu-{still1,still4,still5,movie1,playback,setup3,setup5,custom1}.png` (pages), `menu-sub-{customimage,imagecapture,saveuser,language,certmarks,customfn}.png` (sub-screens 23, 92, 121, 148, 169, 186).
