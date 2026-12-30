# Releasing Black Mesa VR

Branch model (short version in `AGENTS.md`): features land on `next-patch`. When a release scope is agreed,
`release-<version>` is cut from `next-patch` and only gets release work (fixes, default flips, tuning, notes, docs).
Fixes go to the release branch first, then the release branch is merged into `next-patch` (after each fix, at least
daily). Never merge `next-patch` into a release branch: a feature it needs is a cherry-pick both developers agree on.
`main` is exactly the last release and is only ever fast-forwarded. On shared branches: fetch before you push,
fast-forward only, never force-push.

**Version** = the Black Mesa Steam buildid the release targets, plus `.N` for further releases on the same game build
(`26768221`, `26768221.1`, ...). Tag and zip: `stable-<version>`, `Black-Mesa-VR-stable-<version>.zip`
(`experimental-beta-<version>` for a pre-release: the launcher only offers pre-releases with "beta" in the tag).

## 1. Checking pass (on the release branch)

During development, docs do not have to follow every change: features get dropped or reworked. Before a release,
everything is checked once against what actually ships:

- **Switches turned off "for now"**: `git grep -n TODO` and the commit messages since the last tag; each one is either
  turned back on or a deliberate, noted decision.
- **New player choices** (a setting players will really differ on, not every new row): on a setup wizard page
  (`kWizRows`, `src/vr_settings_panel.cpp`) with an `ask` id, so existing players are offered it once too.
- **Offsets** match the current game build: `Offset checks <dll>: N/N ok` for every module in `bmvr_log.txt`.
- **`README.md`**: every feature, default, control, panel tab/section/row name and known issue matches the release.
  Remove what was dropped, add what is new.
- **`packaging/BMVR_README.txt`** (the readme in the zip, a player guide only): says the same as `README.md` for
  install, controls, settings, troubleshooting and the log's first line.
- **`VR/config.example.txt`** lists every file-only setting the code reads, with its current default.
- **Panel screenshots** (`docs/images/panel-*`) retaken if panel rows changed (headless harness, Linux only: ask the
  Linux developer).
- **`THIRD_PARTY_NOTICES.txt`** covers any new third-party code or binary.

## 2. Release notes

The GitHub draft release holds the final text; both developers read it before it is published.

- **Complete, not a selection.** Go through `git log --no-merges <last tag>..<release tip>` one commit at a time,
  every author's, and mark each as: in the notes / bug that only existed during this cycle / not player-visible.
  Writing from memory loses changes: the .6 notes missed about a dozen.
- **Only what a player of the last published release would notice.** A fix for a bug introduced after the last tag
  never reached players and is left out (`git merge-base --is-ancestor <commit that introduced it> <last tag>` tells
  you). No developer or debug rows, cvars or internal names.
- **Every default change is spelled out**: what the new default is, what it was, and where to switch back, with the
  panel path exactly as the panel shows it (`Hands & Weapons > Aiming > Aim marker`). Same for settings that were
  removed, merged or renamed: say what happens to a player's old choice.
- **Describe problems as players hit them**, not as the code saw them ("stepping off your spot made grabs miss later",
  not "view origin drifted from body origin").
- Mark betas as betas, and say whether they are on by default.
- **Known issues**: remove what this release fixes, add what testers found and is not fixed.
- Layout: a bold lead paragraph (the two or three headline changes), then `## New`, `## Key improvements`,
  `## Other improvements`, `## Install` (only when installing or upgrading changed), `## Feedback wanted`,
  `## Known issues`. Previous notes: `gh release view <tag> -R Hochgeschwindigkeitsrennfahrer/black-mesa-vr`.

## 3. Build the zip

The zip is built from the release commit, with the DLL stamped with the tag (the stamp shows in the first line of
`bmvr_log.txt`). The working tree must be clean.

Linux (clang-cl + xwin, `docs/DEVELOPING.md` §1):

```sh
BMVR_RELEASE=stable-<version> ninja -C build-beta d3d9 && ninja -C build-beta-helper
BMVR_RELEASE=stable-<version> dotnet build launcher -c Release
python3 -I tools/make_release_zip.py <version> --compare <previous release zip>
```

Windows (Visual Studio 2022, PowerShell):

```powershell
$env:BMVR_RELEASE = "stable-<version>"
cmake --build build --config Release --target d3d9
cmake --build build-helper --config Release
dotnet build launcher -c Release
Remove-Item Env:BMVR_RELEASE
python tools\make_release_zip.py <version> --build build\Release --helper-build build-helper\Release --compare <previous release zip>
```

The zip lands in `dist/`, with the optional launcher in its own zip next to it (`BMVR-Launcher-<tag>.zip`, a second
release asset; not in the mod zip; `--no-launcher` skips it). `make_release_zip.py` refuses a DLL without the tag stamp or from another commit, and a launcher without it. It takes
the repo files from the commit, not the working tree. Every shipped file is listed in its `FILES` table: a new file
that should ship needs a line there. Files not built from source: `packaging/openxr_helper64/openxr_loader.dll` (Khronos
OpenXR loader 1.1.60, x64) and `packaging/dxvk.conf`. `--compare` lists the files that differ from the previous
zip: the DLLs, and only the other files you expect to have changed.

**Reproducible (Linux build):** the same commit, `BMVR_RELEASE` and tool versions (LLVM, xwin's SDK, .NET SDK, Python's
zlib) give the same DLL, helper, launcher and zips, byte for byte, in any folder. So test the stamped DLL itself and pass it as
`--tested <that d3d9.dll>`: the script stops if the DLL for the zip is a different one. It prints the SHA-256 of every
file. The log's first line ends in `build <8 digits>`, a hash of the DLL. Keep it that way: no `__DATE__` / `__TIME__`
and no absolute paths in the code. A Visual Studio build works the same but gives different bytes each time.

Before publishing, install the zip over a game copy and start it once: log header names the tag, offset checks pass,
VR starts.

## 4. Publish

1. Fast-forward `main` to the release branch tip; push `main` to every remote you use (the shared repo is
   `Hochgeschwindigkeitsrennfahrer/black-mesa-vr`). If `main` has commits the release branch lacks (README edits made on
   GitHub), merge `main` into the release branch first and rebuild the zip.
2. Tag that commit (`git tag -a stable-<version> -m "Black Mesa VR stable-<version>"`) and push the tag.
3. Draft the GitHub release on that tag with both zips and the notes
   (`gh release create stable-<version> <zip> <launcher zip> --draft --target <sha> --title "<title>" --notes-file <notes>`). Both
   developers read the draft; publish with "Set as the latest release".
4. Merge the release branch into `next-patch`, push, and delete the release branch on every remote. Skipping this
   leaves `next-patch` behind `main`.
