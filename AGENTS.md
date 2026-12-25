# Black Mesa VR — agent notes

VR mod for the Steam version of Black Mesa (and Blue Shift): a 32-bit `d3d9.dll` (DXVK fork + mod code) plus a 64-bit
OpenXR helper process. Two developers (Linux and Windows), each with their own agents, share this repo.
Read when relevant: **`docs/DEVELOPING.md`** (build on Linux/Windows, install a build, headless tests (Linux), porting
to a game update), **`docs/RELEASING.md`** (checking pass, release notes, zip, publish), `docs/RETIRED.md` (failed
approaches, read before reviving one), `README.md` (player docs).

## Layout

| Path | What |
|---|---|
| `src/` | Mod code: `dllmain`, `game` (interfaces), `hooks`, `vr*` (stereo, input, hands, wheel, panel), `sdk/`. `offsets.h` = every RVA/field offset, for the newest supported game build; older builds are remapped at startup (`docs/DEVELOPING.md` §4) |
| `OpenXRHelper64/` | x64 helper (OpenXR session). Protocol `src/openxr_bridge_protocol.h` is shared with the DLL: change both together |
| `third_party/l4d2vr/dxvk_new` | DXVK fork; only files in `tools/dxvk_sources.txt` are built. Upgrades: `docs/DXVK-UPGRADE.md` |
| `L4D2VR/` | Include shims only, no new code |
| `VR/` | Shipped into the game's `VR\`: `config.example.txt` (documents file-only settings, never read), `bmvr.cfg`, panel/wheel textures. No hand models: gloves are built from the game's own models at runtime (`src/vr_bm_hands.cpp`), hands drawn by the game where it can (`src/vr_engine_offhand.h`) |
| `packaging/` | Zip-only files: `BMVR_README.txt`, `dxvk.conf`, `openxr_loader.dll`. Zip: `tools/make_release_zip.py` |
| `launcher/` | Optional player launcher `BMVR-Launcher.exe` (.NET 4.8 WPF, code only): setup checks, session perf, bug report, update notices (never downloads or installs), the few VR settings the panel lacks. `docs/DEVELOPING.md` §6 |
| `tools/offsets/` | Port `offsets.h` to a new game build; `vtable_slots.py` traces a vtable slot |
| `tools/headless/` | Headless test runner (Linux/Proton, fake VR runtime) |

## Branches

`next-patch` = new work (default). `release-<version>` = only release work; fixes go there first, then the release
branch is merged into `next-patch`; never the other way. `main` = last release, fast-forward only. Shared branches:
fetch before push, fast-forward only, never force-push. Details and the release steps: `docs/RELEASING.md`.

## Done means

It builds; it was run (headless on Linux, a game start on Windows) with the expected result in both eyes and a clean
`bmvr_log.txt`; feel or comfort goes to someone with a headset. **Commit messages say what was tested:** compiled only /
runs headless / verified in the headset. "Untested" in a subject is fine but must be tested before a release. Never
claim "fixed" beyond what was tested: headless cannot judge comfort, aim feel or reprojection.
Docs (READMEs, config example, screenshots) need not follow every change; they get a full pass before each release.

## Rules

1. **Install the DLL in all three places:** next to `bms.exe`, `bin\`, `bin\thirdparty\dxvk-windows-x86\`. Close the
   game first; never copy over a DLL a running program has loaded.
2. **Guarded memory reads use `BMVR_TRY`** (`src/bmvr_seh.h`), never a bare `__try` (on 32-bit clang-cl a caught fault
   wipes the caller's EBX/ESI/EDI; the build fails on a bare `__try`).
3. **Never ship a guessed address, vtable slot or field offset.** Source SDK order, L4D2/HL2VR or neighbouring slots
   are leads, not results: trace it in the game binary (`tools/offsets/vtable_slots.py`, Ghidra/IDA) and write the
   evidence in the `offsets.h` comment. Every called or hooked function gets an `offsets.h` RVA constant (in
   `gen_offset_checks.MODULES`) so the boot check (`Offset checks <dll>: N/N ok`) covers it. A vtable slot
   goes into `gen_offset_checks.SLOTS` (class + slot, checked by its function's bytes); an object whose class may
   override the slot also needs the function's RVA compared at the call (pattern: `SetViewmodelCullMode`, `src/hooks.cpp`).
4. **Fail soft:** a missing hook, failed offset check or unexpected game state logs once and turns that feature off.
   The boot check only reports: code that reads a global, field or slot without a check of its own asks
   `BMVR_OFFSET_OK(kName)` first. A hook that did not go in is counted with `Game::noteMissingOffset` (headset toast).
   The desktop game must still start when VR init fails. Log once or on change, never per frame.
5. **Keep player config minimal.** Defaults live in code; the zip ships no `VR/config.txt` and no dev tuning files; the
   player's `config.txt` holds only their changes and is never overwritten. A new tunable = code default, a panel row
   if players need it, a `config.example.txt` entry if file-only. Never set video-menu ARCHIVE cvars from code or
   `bmvr.cfg` (they reset the video preset).
6. **New behaviour respects existing settings for the same thing** (a new way to drop a round follows "Ejected rounds
   are lost"). Unsure whether players want it: put it behind a row, default to the old behaviour, ask testers.
7. **A switch turned off "for now"** gets a `TODO` naming what turns it back on, and a line in the commit message.
8. **Change behaviour in one place.** Before fixing a code path, find its copies (`python3 -I tools/find_duplicates.py`,
   `--mode ident` for renamed copies) and merge them into one helper. The build warns about new copies. Existing helpers, use instead of re-deciding:

   | Decision | Helper |
   |---|---|
   | Clip count; rounds lost when a magazine leaves the gun | `writeClip`, `discardMagRounds`, `ejectChamberedRound` (`VR::UpdateMagReload`) |
   | Which gun is in hand | `VR::ViewmodelIsGlock()` / `Is357()` / ... (`VR::ClassifyViewmodel`), not a model-name `strstr` |
   | Active weapon, client or server | `Game::ActiveWeaponHandle`, `ServerActiveWeapon`, `ClientIndexFromHandle` |
   | Body origin / the real head | `VR::BodyOrigin()`; eye = `GetViewOrigin(...)`, never `m_SetupOrigin` |
   | Gameplay map or menu map | `bmvr::MapNameIsGameplay` |
   | Window-sized rect -> eye rect | `VR::MapRectToEye` |
   | World -> eye pixels for anything drawn over the eyes (fov, aspect, off-centre remap) | `VR::MakeEyeProjection` |
   | Animation time in eye overlays (same in both eyes) | `VR::OverlaySeconds()` |
   | Save / restore device state + render target around an extra pass | `SavedTargetState` (`vr.cpp`) |
   | Glove held on a magazine on the gun | `publishGloveRail`, `publishGloveShift` (`ApplyMagReloadBonesInner`) |
   | Local player entity | `Game::GetLocalPlayerEntity()` |
   | `config.txt` before the settings load | `bmvr::ReadVrConfigValues()` |
   | One shot per press | `SemiAutoPress` (`hooks.cpp`) |
   | Hooking a game function | `InstallCheckedHook` (address + bytes), `HookOrNote` (already checked) (`hooks.cpp`), not a bare `MH_CreateHook` |
9. **Deferred renderer:** world render targets (FullFrame, G-buffer) must match the size of the view drawn into them.
   Read `docs/RETIRED.md` before changing eye sizes or the stereo path.
10. **Render bugs: localise, then instrument every pass in one build** (headless `trace`/`audit`, or the panel's
    Capture debug frame) before guessing or A/B toggling. Racy bugs: repeat over several starts, report the hit rate.
11. **A fix for one scene costs nothing elsewhere:** one-time state (a material flag at load) over a per-draw hook.
12. **Rare fallback render paths** (old video settings, odd hardware) get a log warning asking for a report, not full
    support.
13. **The launcher reads mod output** (`docs/DEVELOPING.md` §6) from `bmvr_session.jsonl` only, never the log's wording:
    a field renamed, removed or changed in meaning bumps the format in `src/bmvr_session_log.cpp` and
    `launcher/src/Core/Sessions.cs` together. The launcher never downloads, installs or runs anything from GitHub (only release-note pictures, in memory, under
    the checks in `launcher/src/Core/NoteImages.cs`), and
    its Settings page never gets a setting the in-VR panel has.
