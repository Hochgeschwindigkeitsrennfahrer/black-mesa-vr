# Developing Black Mesa VR

How to build the mod, run your build in the game, test it without a headset, and port it to a new Black Mesa
update. Rules for changing the code are in `AGENTS.md` at the top of the repo. AI coding agents read that file
first; `CLAUDE.md` loads it for Claude Code.

The day-to-day setup is Linux with the game running under Proton. Everything below except the headless test
harness also works on Windows, but only the Linux build is tested regularly.

## 1. Build

**You need:** CMake 3.20 or newer, Ninja, LLVM/Clang (`clang-cl`, `lld-link`, `llvm-lib`, `llvm-rc`, `llvm-mt`),
and the MSVC CRT + Windows SDK headers and libraries, which [xwin](https://github.com/Jake-Shadle/xwin) downloads:

```sh
cargo install xwin --locked
xwin --accept-license --arch x86,x86_64 splat --output ~/xwin   # gives ~/xwin/crt and ~/xwin/sdk
export XWIN=~/xwin
```

**Configure once, then build:**

```sh
cmake -S . -B build-beta -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/clang-cl-xwin-x86.cmake
cmake -S OpenXRHelper64 -B build-beta-helper -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/clang-cl-xwin-x64.cmake

ninja -C build-beta d3d9      # build-beta/d3d9.dll (32-bit: the mod + DXVK)
ninja -C build-beta-helper    # build-beta-helper/OpenXRHelper64.exe (64-bit OpenXR helper)
```

A full DLL build compiles all of DXVK and takes a few minutes; after that ninja rebuilds only what changed. The build
fails on a bare `__try` (use `BMVR_TRY`, see `AGENTS.md`) and when a constant in `offsets.h` changed without
regenerating `offsets_checks.inc` (§4; for a local experiment configure with `-DBMVR_ALLOW_STALE_OFFSETS=ON`, never for a
build you share). It warns about new copy-pasted code: merge it, or accept a copy that should stay with
`python3 -I tools/find_duplicates.py --update-baseline` (the check is skipped without Python 3). If you move or rename a build directory, configure it
again with `cmake --fresh`: CMake keeps absolute paths.

**Windows:** Visual Studio 2022 with CMake:

```powershell
cmake -S . -B build -A Win32
cmake -S OpenXRHelper64 -B build-helper -A x64
cmake --build build --config Release --target d3d9      # build\Release\d3d9.dll
cmake --build build-helper --config Release            # build-helper\Release\OpenXRHelper64.exe
```

## 2. Run your build in the game

1. Install a release zip once (README → Install), so the game has the `VR\` folder, the helper, and the configs.
2. **Close the game.** Copy `build-beta/d3d9.dll` to all three places: next to `bms.exe`, `bin\`, and
   `bin\thirdparty\dxvk-windows-x86\`. Never copy over a DLL a running game has loaded: write a new file, then
   rename it over the old one.
3. If you changed `OpenXRHelper64/` or `src/openxr_bridge_protocol.h`, also copy `OpenXRHelper64.exe` to
   `VR\openxr_helper64\`. The DLL and the helper must come from the same commit when the protocol changes.

**Where to look:**
- `bmvr_log.txt` next to `bms.exe`: the mod's log. The header names the commit; `Offset checks <dll>: N/N ok` shows
  the game build matched.
- `VR\config.txt`: player settings, read at startup. The in-headset settings panel writes only the values you change.
- Console cvars `bmvr_*` (type `find bmvr_` in the console): most switches, also for A/B tests.
- VR settings panel → Debug → **Capture debug frame**: saves the game and dumps both eyes plus the render state, so a
  bug can be reproduced at the exact spot (see 3).

## 3. Test without a headset (Linux, Proton)

`tools/headless/` runs the real game under Proton with a fake VR runtime (`VRRuntimeBackend=fake`,
`src/vr_fake_helper.cpp`): scripted head and controller poses and buttons, both eye images dumped as BMP. Nothing is
written to your game folder: the run uses an overlay, and the scripts check afterwards that the folder and the Steam
Cloud config are unchanged.

**You need:** Steam running with Black Mesa installed (Proton Experimental), SteamVR **not** running, Xvfb,
unprivileged user namespaces (`unshare`), ImageMagick, Python 3. Make a copy of the game's Proton prefix once:

```sh
H=~/bmvr-harness; mkdir -p $H
cp -a ~/.local/share/Steam/steamapps/compatdata/362890 $H/compatdata
```

**A run:**

```sh
cat > $H/look.txt <<'EOF'
cmd god
fake hmd 0 0 1.70 0 0 0
wait 5
dump look 1
wait 2
log
EOF
BMVR_SETTINGS=live BMVR_XVFB_GPU=1 BMVR_PREFIX=$H/compatdata BMVR_DLL=$PWD/build-beta/d3d9.dll \
  timeout -k 20 200 tools/headless/bm-scenario $H/look.txt $H/out-1 -condebug +sv_cheats 1 +map bm_c1a0a
ls $H/out-1/VR/look-*.bmp; less $H/out-1/bmvr_log.txt
```

The scenario starts once the mod has drawn its first stereo pair in a map, and the game is closed when the last
line is done, so end with a `wait` after a `dump`. Use a fresh output directory per run.

| Scenario line | Effect |
|---|---|
| `cmd X` | console command |
| `fake K ...` / `unfake K` | set or remove one line of the fake runtime (below) |
| `wait S` | sleep S seconds |
| `dump name [step]` | both eyes + HUD as `VR/<name>-left/right/hud.bmp`; step 1 = full size, default 4 = quarter |
| `shot name` | screenshot of the game window |
| `log` | copy `bmvr_log.txt` now |
| `waitlog <regex> [s]` | wait for a log line (fails the run on timeout) |
| `trace N` / `audit N` | log every render pass / render-target use for N frames |
| `click x y` | left click at game-window coordinates, like the laser's menu click |
| `paneltab N` | switch the open VR settings panel to tab N (0 General ... 5 Debug); with `BMVR_TEST_PANEL_DUMP=1` each tab's latest paint is saved as `VR/panel-tab<N>-<controller>.bmp` |
| `panelclick <label>` | click that row of the VR settings panel; `=value` until it shows it, `\|plus` / `\|minus` one step, `\|tap` / `\|cancel` / `\|hold` trigger down on the label for 0.1 / 0.6 / 1.3 s (hold = reset to default) |

Fake runtime keys (metres, x forward, y left, z up; pitch yaw roll in degrees): `hmd`, `left`, `right`, `size w h`,
`fov out in up down`, `ipd`, `move x y`, `turn x y`, `buttons ...` (attack attack2 reload jump duck use recenter pause
flashlight select back next prev weaponmenu sprint gripleft; held until the next `buttons` line).

**Environment:** `BMVR_DLL` (your build; default the installed one), `BMVR_CONFIG_SET="Key=Value ..."` (config
overrides), `BMVR_GAME_LOWER=<dir>` (run another copy of the game, e.g. an older build), `BMVR_EYE_SIZE="w h"` (default PS VR2's 2884×2940), `BMVR_FAKE_FOV`, `BMVR_W`/`BMVR_H` (window,
default 1920×1080), `BMVR_KEEP_UPPER=1` (keep what the game wrote), `BMVR_PUT="src:game/relative/dst"` (extra files;
no spaces in paths). `BMVR_SETTINGS=live` uses your current game settings; the other profiles (`vr`, `flat`) come from a
settings-switching launcher that is not part of this repo. `tools/headless/bm-restore <capture>-state.txt <outdir>`
puts a run at the exact spot and view of a panel capture.

**Know the limits:** `setang` does nothing in VR (aim with `fake hmd`); saves from an older game build silently stay in
the menu; comfort, aim feel and reprojection can only be judged in a headset. Say which settings a test used.

## 4. After a Black Mesa update

Game updates move code and data, so the addresses in `src/offsets.h` must be ported. Before Steam installs the update,
copy the old build's DLLs (or fetch them later with DepotDownloader, Windows depot 362894) into a folder with the game
layout: `bin/engine.dll`, `bin/materialsystem.dll`, `bin/shaderapidx9.dll`, `bms/bin/client.dll`,
`bms/bin/server.dll`. Then (needs `pip install capstone`):

```sh
python3 -I tools/offsets/port_offsets.py --old <old dll folder>           # dry run: read PROBLEMS and layout gates
python3 -I tools/offsets/port_offsets.py --old <old dll folder> --write
python3 -I tools/offsets/gen_offset_checks.py --alt <buildid>=<dll folder>  # regenerate src/offsets_checks.inc
ninja -C build-beta d3d9
```

Boot the game (or a headless run with `+map`) and check `Offset checks <dll>: N/N ok` for every module. Anything listed
as ambiguous or not found must be fixed before release. Every new address belongs in `src/offsets.h`; run
`gen_offset_checks.py` after adding or changing any constant (the build stops until you do).

**One DLL, several game builds.** `offsets.h` holds the addresses of the newest supported build (now public beta
27526170). `offsets_checks.inc` also holds, for each older build given with `--alt` (now stable 26768221), its
fingerprints, checks and the addresses that differ. At startup `bmvr::SelectGameBuild` recognises each game DLL and
switches the `static inline` constants and the `Offset{}` defaults to that build (`Game build ...` in the log; an unknown
DLL gets the nearest build and the usual out-of-date message). So:
- A new address goes into `offsets.h` as `static inline`, on one line, with its value in the **newest** build; the
  generator finds it in the older ones and stops when it cannot. You need the DLLs of every supported build (above) to
  regenerate. An address traced in the older build: port it first.
- Never copy such a constant into a `constexpr` or an early static. Field offsets and vtable slots stay `constexpr`: they
  must be equal in all supported builds (the generator checks the registered fields and the slots in `SLOTS`, `port_offsets.py` the vtable lengths).
- Drop a build with `--drop-alt` once nobody runs it.
- Test on each build: `BMVR_GAME_LOWER=<copy of the older game>` runs the headless harness on it.

**New addresses and vtable slots are traced, never guessed** (AGENTS.md rule 3). For a slot:

```sh
python3 -I tools/offsets/vtable_slots.py materialsystem CMatRenderContext 0xA0 [--game "<Black Mesa dir>"]
```

lists the class's vtables (RTTI) and disassembles that slot with the strings it uses (e.g. slot 0xA0 forwards to the
shader API function that prints "CullMode: invalid cullMode"). Put the evidence in the `offsets.h` comment, add the
slot constant to `gen_offset_checks.SLOTS`, regenerate, and guard the call with `BMVR_OFFSET_OK(kThatSlot)`. The boot check
finds the class by its RTTI name and compares the bytes of the slot's function. If the object's class may override the
slot, also add the function's RVA (+ `gen_offset_checks.MODULES`) and call only when the slot holds it.
**Test the failure path:** `BMVR_TEST_BAD_OFFSETS="kName kOther"` makes those boot checks fail; the feature must go off
cleanly, and `bmvr_log.txt` names it (`Missing hook: ...`).
Without the headless harness (Windows), the minimum check is a normal game start: `Offset checks <dll>: N/N ok` in
`bmvr_log.txt`, and the feature's own log line showing the checked path was taken.

## 5. Other tools

| Tool | Use |
|---|---|
| `tools/vpk.py` | list (`<x_dir.vpk> <regex>`) or extract (`<x_dir.vpk> <a,b,c> <outdir>`) files from the game's VPKs |
| `tools/vpk_entities.py` | print a map's entity lump from `bms_maps_dir.vpk` |
| `tools/mdl_bones.py`, `dump_v_mdl.py`, `dump_mdl_attachments.py` | inspect models (bones, meshes, attachments) |
| `tools/dump_pcf.py` | inspect particle files |
| `tools/check_rva.py` | check the bytes at an address in a game DLL before hooking it |
| `tools/bake_clip_hand_poses.py` | regenerate `src/vr_clip_hand_poses.h` from the game's reload animations |
| `tools/mdl_anim.py` | pose a viewmodel at any clip/cycle offline (bones, clip events, bodygroups, mesh centres in a bone's frame); matches the in-game pose dumps to 0.0005 units |
| `tools/bake_clip_hand_poses_mdl.py` | regenerate `src/vr_clip_hand_poses_bshift.h` (Blue Shift's reload-clip hand poses) straight from `bshift_models_dir.vpk`, no game run |
| `tools/bake_gluon_grip.py` | regenerate `src/vr_gluon_grip.h` (the gluon's right hand on its top handle, from its fire clip) |
| `tools/bake_xbow_cock.py` | regenerate `src/vr_xbow_cock_bshift.h` / `src/vr_xbow_cock_bm.h` (crossbow string / limbs / stock, loose vs drawn) from each game's `v_crossbow.mdl` |
| `tools/headless/panel_aim.py` | controller angles to click a settings-panel row in a headless run |

Run Python tools with `python3 -I`, and keep extracted game files in their own folder.

## 6. The launcher

`launcher/` builds `BMVR-Launcher.exe`, the optional player launcher (README → Optional: the launcher). It is
.NET Framework 4.8 (built into Windows 10 and 11) and WPF written in code only, so any .NET SDK builds it, on Linux too:

```sh
BMVR_RELEASE=stable-26768221.7 dotnet build launcher -c Release   # launcher/bin/Release/BMVR-Launcher.exe
```

`BMVR_RELEASE` is the release name it reports (`dev build` without it).
The theme (`src/UI/Theme.xaml`) and the icon (the VR tag on orange, drawn by `tools/make_launcher_icon.py` from Noto Sans
Bold, OFL) are embedded: the exe is the only file. It ships no Black Mesa artwork.

**Look:** it copies the game's menu (`ui/themes/default/*.qml` in `bms_misc_dir.vpk`): main-menu entries, option
rows, footer bar and dialogs in `src/UI/GameControls.cs`, with the QML's 1080p sizes times `G.Scale`. It ships no game
assets: Noto Sans, `logo.svg`, `logo-mark.svg`, the two menu sounds and the menu still of the chapter played last are
read from the player's game (`src/UI/GameUi.cs`, `src/Core/Vpk.cs`) into `%LOCALAPPDATA%\BlackMesaVR\gameui`, copied
again when the game's packs change. The chapter comes from the newest map in the session archive through the
game's `scripts/chapter_manifest.txt` and `chapterbackgrounds.txt` (`materials/console/backgroundNN_widescreen.vtf`;
Blue Shift: `ui/bs_campaign/bg/bg0N.jpg`, `bg0N_1.jpg` in older copies); before any session it is the Xen still `background15`. After a Blue Shift session the accent is Blue Shift's own blue (`#1884e5`, from its `ui/themes/default.json`) and fades with the picture: WPF freezes resource brushes, so `Ui.Accent` swaps the styles' `Orange*` brushes (`DynamicResource`) for new frozen ones each frame of the fade, and animates the brushes code holds (`Ui.Orange`, the logo's accent, the gradients that follow `Ui.AccentChanged`). Picture and accent change only when the launcher comes back to the front (`Activated`): a launch picks that game's last chapter and waits for the player to return, and while the game runs the Play page reads the live map from `bmvr_session.jsonl` (only while the launcher is in front, and only once the file is newer than the game start). Without the game it
falls back to Segoe UI, a plain-text title (never a drawn copy of the logo), no sounds and a plain backdrop.

**Updates: it only tells.** The launcher reads the release list from the GitHub API and says when a newer release is
out, with a button to the release page (built from the fixed repository name and the tag, never a link from the feed).
It downloads, installs and runs nothing, and opens no links from the release notes: if a maintainer's GitHub account
were ever compromised, the launcher must not become a way to put files on players' machines. One exception, for
pictures in release notes, shown only when the player opens a release's notes (`launcher/src/Core/NoteImages.cs`): only
from GitHub uploads (`github.com/user-attachments/assets/`) or this repo on `raw.githubusercontent.com`, each redirect
checked against GitHub's file hosts, at most 8 MB, PNG or JPEG by their first bytes, at most 8000 px a side, kept in
memory only. Anything else (WebP, GIF, other hosts) stays on GitHub. Upload release pictures as PNG or JPEG. Players install a
release by hand (BMVR_README.txt). The release script puts `BMVR-Launcher.exe` in the zip root, next to `d3d9.dll`.

**Settings:** only VR settings the in-VR panel does not have (they size the eye images, so the game reads them at start):
`RenderScale`, `RenderScale.bshift`, `OpenXRHelperDownsample`, `ReflectionRtScale`, `DesktopEye`. They are written to
`VR\config.txt` the way the panel writes it (`src/Core/UserConfig.cs` mirrors `WriteConfigValues`: a value back at its
default loses its line, other lines are kept), and only while the game is closed. Never add a setting the panel has.

**Session record (`bmvr_session.jsonl`):** the PERFORMANCE page and the live view read only this file, never the wording
of `bmvr_log.txt`. The mod writes it next to the log, replaced at each start (`src/bmvr_session_log.h` lists the line
types and fields): one JSON object per line, the first `{"type":"start","format":1,...}`. New fields and line types keep
the format number, and the launcher skips what it does not know. Renaming or removing a field, or changing its meaning
or unit, bumps `kFormat` in `src/bmvr_session_log.cpp` and `SessionSummary.Format` in `launcher/src/Core/Sessions.cs`
in the same commit; a launcher shown a newer format says so instead of misreading it.

**What it relies on**, so keep these in step when you change them:

| Mod side | Launcher side |
|---|---|
| `bmvr_session.jsonl` (`src/bmvr_session_log.h`, format number) | `launcher/src/Core/Sessions.cs` (`SessionSummary.Parse`) |
| The release name compiled into `d3d9.dll` and the `Black Mesa VR %s` format string | `ModInstall.ReleaseOfDll` (how it knows what is installed) |
| `VR\config.txt` format and the five keys above (`src/bmvr_flags.cpp`, `src/vr_settings_panel.cpp`) | `src/Core/UserConfig.cs`, `src/UI/Pages/SettingsPage.cs` |

**Trying it out:** `BMVR_LAUNCHER_DATA=<dir>` moves its data (normally `%LOCALAPPDATA%\BlackMesaVR`: settings,
release cache, session archive, its log). Point `game_dir` in that folder's `launcher.json` at a copy of the game
folder (an empty `bms.exe` is enough) to try the Settings page without touching the real game's `config.txt`.
`BMVR-Launcher.exe --snap <dir>` renders every page to PNGs and quits, for screenshots without a desktop.
`--showcase <dir>` records the README animation's frames instead (the pages, a newer chapter's picture, the switch to
Blue Shift and back), and `python -I tools/make_showcase.py <dir>` turns them into `docs/images/launcher.webp`
(needs Pillow). Both ignore a running game and the real session record, and run beside an open launcher.
