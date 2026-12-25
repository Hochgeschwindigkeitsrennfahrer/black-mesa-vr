#!/usr/bin/env python3
"""Build the Black Mesa VR release zip from the current commit (Windows and Linux).

    python tools/make_release_zip.py <version> [--experimental] [--build DIR] [--helper-build DIR]
                                     [--launcher-build DIR | --no-launcher] [--out DIR] [--compare OLD.zip]

<version> is the Black Mesa buildid [.N], e.g. 26768221.6. The tag and zip are named
stable-<version> (or experimental-beta-<version>), e.g. Black-Mesa-VR-stable-26768221.6.zip.
The optional launcher ships as its own zip next to it, BMVR-Launcher-stable-26768221.6.zip (a second
release asset, not in the mod zip). Its name must not contain "Black-Mesa-VR": the launcher's update
check takes the asset with that name as the mod zip (launcher/src/Core/ReleaseFeed.cs).

Build the DLL and the launcher with BMVR_RELEASE=<tag> set first, so they name the release (docs/RELEASING.md).
The script refuses a DLL that does not carry that tag and the HEAD commit, and refuses uncommitted changes.
Repo files are taken from the HEAD commit (not the working tree), text files with CRLF line endings.
Every file in the zip is listed in FILES below: a new file that should ship needs a line there.
Standard library only.
"""
import argparse
import hashlib
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOP = "drop-into-Black-Mesa-folder"
TEXT = (".txt", ".cfg", ".conf")

# Launcher zip: own release asset (user 2026-12-08: not in the mod zip).
LAUNCHER_FILES = [
    ("BMVR-Launcher.exe", "launcher:BMVR-Launcher.exe"),
]

# (path in the zip, source). Source "build:x" = file x in the DLL build dir, "helper:x" = in the helper
# build dir, "launcher:x" = in the launcher build dir, anything else = a path in the repo at HEAD. A path ending in "/" ships every file in that folder.
FILES = [
    ("d3d9.dll", "build:d3d9.dll"),
    ("bin/d3d9.dll", "build:d3d9.dll"),
    ("bin/thirdparty/dxvk-windows-x86/d3d9.dll", "build:d3d9.dll"),
    ("bin/thirdparty/dxvk-windows-x86/dxvk.conf", "packaging/dxvk.conf"),
    ("VR/openxr_helper64/OpenXRHelper64.exe", "helper:OpenXRHelper64.exe"),
    ("VR/openxr_helper64/openxr_loader.dll", "packaging/openxr_helper64/openxr_loader.dll"),
    ("VR/config.example.txt", "VR/config.example.txt"),
    ("VR/panel/", "VR/panel/"),
    ("bms/cfg/bmvr.cfg", "VR/bmvr.cfg"),
    ("BMVR_README.txt", "packaging/BMVR_README.txt"),
    ("THIRD_PARTY_NOTICES.txt", "THIRD_PARTY_NOTICES.txt"),
]


def die(msg):
    sys.exit(f"error: {msg}")


def git(*args, binary=False):
    r = subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True)
    if r.returncode:
        die(f"git {' '.join(args)}: {r.stderr.decode().strip()} (not committed?)")
    return r.stdout if binary else r.stdout.decode().strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("version")
    ap.add_argument("--experimental", action="store_true", help="pre-release: experimental-beta-<version> (the launcher offers only tags with \"beta\" as pre-releases)")
    ap.add_argument("--build", default="build-beta", help="DLL build dir (default build-beta)")
    ap.add_argument("--helper-build", default="build-beta-helper", help="helper build dir (default build-beta-helper)")
    ap.add_argument("--launcher-build", default="launcher/bin/Release",
                    help="launcher build dir (default launcher/bin/Release)")
    ap.add_argument("--no-launcher", action="store_true", help="skip the launcher zip")
    ap.add_argument("--out", default="dist", help="output dir (default dist/, gitignored)")
    ap.add_argument("--compare", metavar="OLD_ZIP", help="list files that differ from a previous release zip")
    a = ap.parse_args()

    ver = a.version
    if not all(p.isdigit() for p in ver.split(".")) or ver.count(".") > 1:
        die(f"version must be a Black Mesa buildid [.N], got '{ver}'")
    tag = ("experimental-beta-" if a.experimental else "stable-") + ver
    if git("status", "--porcelain", "--untracked-files=no"):
        die("uncommitted changes: the zip must match a commit")
    head = git("rev-parse", "--short=7", "HEAD")

    def build_file(spec):
        kind, name = spec.split(":", 1)
        d = Path({"build": a.build, "helper": a.helper_build, "launcher": a.launcher_build}[kind])
        p = (d if d.is_absolute() else ROOT / d) / name
        if not p.is_file():
            die(f"{p} not found: build it first (docs/RELEASING.md)")
        return p.read_bytes()

    dll = build_file("build:d3d9.dll")
    if tag.encode() not in dll:
        die(f"d3d9.dll is not stamped '{tag}': rebuild with BMVR_RELEASE={tag} set")
    if head.encode() not in dll or (head + "-dirty").encode() in dll:
        die(f"d3d9.dll was not built from HEAD {head} (clean): rebuild")
    if not a.no_launcher and tag.encode() not in build_file("launcher:BMVR-Launcher.exe"):
        die(f"BMVR-Launcher.exe is not stamped '{tag}': rebuild with BMVR_RELEASE={tag} set "
            "(or --no-launcher)")

    def collect(files):
        entries = []  # (zip path, bytes)
        for dst, src in files:
            if src.startswith(("build:", "helper:", "launcher:")):
                entries.append((dst, build_file(src)))
                continue
            paths = git("ls-tree", "--name-only", "HEAD", src).splitlines() if src.endswith("/") else [src]
            if not paths:
                die(f"{src} has no files at HEAD")
            for path in paths:
                data = git("show", f"HEAD:{path}", binary=True)
                if path.endswith(TEXT):
                    data = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
                entries.append((dst + path.rsplit("/", 1)[-1] if dst.endswith("/") else dst, data))
        return entries

    def write_zip(zpath, entries):
        with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED) as z:
            for dst, data in sorted(entries):
                z.writestr(f"{TOP}/{dst}", data)

    out = Path(a.out) if Path(a.out).is_absolute() else ROOT / a.out
    out.mkdir(parents=True, exist_ok=True)
    entries = collect(FILES)
    zpath = out / f"Black-Mesa-VR-{tag}.zip"
    write_zip(zpath, entries)

    print(f"commit: {git('log', '--oneline', '-1')}")
    print(f"zip:    {zpath} ({len(entries)} files)")
    if not a.no_launcher:
        lpath = out / f"BMVR-Launcher-{tag}.zip"
        assert "Black-Mesa-VR" not in lpath.name
        write_zip(lpath, collect(LAUNCHER_FILES))
        print(f"zip:    {lpath} (launcher, separate release asset)")
    print(f"d3d9:   sha256 {hashlib.sha256(dll).hexdigest()[:16]}")
    if a.compare:
        new = {f"{TOP}/{d}": hashlib.sha256(b).digest() for d, b in entries}
        with zipfile.ZipFile(a.compare) as z:
            old = {i.filename: hashlib.sha256(z.read(i)).digest() for i in z.infolist() if not i.is_dir()}
        print(f"vs {Path(a.compare).name}:")
        for n in sorted(new.keys() | old.keys()):
            state = "new" if n not in old else "removed" if n not in new else "changed" if old[n] != new[n] else None
            if state:
                print(f"  {state:8} {n[len(TOP) + 1:]}")


if __name__ == "__main__":
    main()
