#!/usr/bin/env python3
"""Desktop finger pose editor for the VR mod: VR/hand_poses.txt.

Shows a viewmodel (Black Mesa, Blue Shift or any Steam Workshop addon) posed at the frame the mod uses for each hand
pose (gun hand on the grip, support hand, magazine / bolt / grenade pin in the off hand), lets every finger joint be
turned, and writes the turns to <game>/VR/hand_poses.txt. Also the hand on door handles, levers, valves and buttons. The mod reads that file per model (src/vr_pose_edit.h) and
picks up every save while the game runs.

    python -I tools/hand_pose_editor/hand_pose_editor.py [--game "<...>/steamapps/common/Black Mesa"] [--port 8765]

or the packaged BMVR-HandPoseEditor.exe (tools/hand_pose_editor/build_exe.ps1). The game is found through Steam
(registry + every library in libraryfolders.vdf); if it is not there, a folder picker asks. The page opens in its own
window (Edge / Chrome app mode, else the default browser). The game does not need to run and nothing is injected:
the editor only reads the game's model files and writes VR/hand_poses.txt. Only the standard library; three.js comes
from vendor/ when bundled (offline), else from a CDN. The server listens on 127.0.0.1 only.
"""
import argparse
import glob
import json
import math
import os
import re
import struct
import sys
import threading
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

FROZEN = getattr(sys, "frozen", False)
# Packaged (PyInstaller): page, vendor/ and the pose headers sit in the unpacked bundle.
HERE = getattr(sys, "_MEIPASS", None) or os.path.dirname(os.path.abspath(__file__))
if not FROZEN:
    sys.path.insert(0, os.path.dirname(HERE))
import mdl_anim as M  # noqa: E402
import props  # noqa: E402

REPO = os.path.dirname(os.path.dirname(HERE))
# src/vr_clip_hand_poses*.h: from the repo, or bundled next to the page.
VENDOR = os.path.join(HERE, "vendor")
POSE_HEADER_DIRS = [os.path.join(HERE, "src"), os.path.join(REPO, "src")]
SLOTS = ["grip", "support", "mag", "bolt", "pin_hold", "pin_pulled", "hold", "point", "flat"]
PROP_SLOTS = ("hold", "point", "flat")
BM_APPID = "362890"


def steam_roots():
    roots = []
    if sys.platform == "win32":
        import winreg
        for hive, key, val in ((winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam", "SteamPath"),
                               (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath"),
                               (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Valve\Steam", "InstallPath")):
            try:
                with winreg.OpenKey(hive, key) as k:
                    roots.append(os.path.normpath(winreg.QueryValueEx(k, val)[0]))
            except OSError:
                pass
        roots += [r"C:\Program Files (x86)\Steam", r"C:\Program Files\Steam"]
    roots += [os.path.expanduser("~/.local/share/Steam"), os.path.expanduser("~/.steam/steam")]
    out = []
    for r in roots:
        if r and os.path.isdir(r) and os.path.normcase(r) not in map(os.path.normcase, out):
            out.append(r)
    return out


def find_game():
    """Black Mesa's folder in any Steam library (libraryfolders.vdf), or None."""
    libs = []
    for root in steam_roots():
        libs.append(root)
        try:
            vdf = open(os.path.join(root, "steamapps", "libraryfolders.vdf"), encoding="utf-8", errors="replace").read()
        except OSError:
            continue
        libs += [p.replace("\\\\", "\\") for p in re.findall(r'"path"\s*"([^"]+)"', vdf)]
    seen = set()
    for lib in libs:
        lib = os.path.normpath(lib)
        if os.path.normcase(lib) in seen:
            continue
        seen.add(os.path.normcase(lib))
        install = "Black Mesa"
        try:
            acf = open(os.path.join(lib, "steamapps", "appmanifest_%s.acf" % BM_APPID), encoding="utf-8",
                       errors="replace").read()
            m = re.search(r'"installdir"\s*"([^"]+)"', acf)
            if m:
                install = m.group(1)
        except OSError:
            pass
        game = os.path.join(lib, "steamapps", "common", install)
        if os.path.isdir(os.path.join(game, "bms")):
            return game
    return None


def ask_game_folder():
    """Folder picker (tkinter); None if cancelled or unavailable."""
    try:
        import tkinter
        from tkinter import filedialog, messagebox
    except ImportError:
        return None
    root = tkinter.Tk()
    root.withdraw()
    root.attributes("-topmost", True)
    messagebox.showinfo("BMVR Hand Pose Editor",
                        "Black Mesa was not found in your Steam libraries.\nPick its install folder (the one with bms.exe).")
    while True:
        d = filedialog.askdirectory(title="Black Mesa folder (with bms.exe)")
        if not d:
            root.destroy()
            return None
        if os.path.isdir(os.path.join(d, "bms")):
            root.destroy()
            return d
        if not messagebox.askretrycancel("BMVR Hand Pose Editor", "No bms folder in:\n%s" % d):
            root.destroy()
            return None


def open_window(url):
    """The page in its own window: Edge or Chrome app mode, else the default browser."""
    if sys.platform == "win32":
        import subprocess
        cands = []
        for base in (os.environ.get("ProgramFiles(x86)"), os.environ.get("ProgramFiles"), os.environ.get("LOCALAPPDATA")):
            if base:
                cands += [os.path.join(base, "Microsoft", "Edge", "Application", "msedge.exe"),
                          os.path.join(base, "Google", "Chrome", "Application", "chrome.exe")]
        for exe in cands:
            if os.path.isfile(exe):
                try:
                    subprocess.Popen([exe, "--app=" + url, "--window-size=1600,950"])
                    return
                except OSError:
                    pass
    webbrowser.open(url)


# ---------------------------------------------------------------- VPK (tree only, data read on demand)

class Vpk:
    def __init__(self, path):
        self.path = path
        with open(path, "rb") as f:
            head = f.read(28)
            sig, ver, tree = struct.unpack_from("<III", head, 0)
            if sig != 0x55AA1234:
                raise ValueError("not a VPK")
            hdr = 28 if ver == 2 else 12
            f.seek(hdr)
            d = f.read(tree)
        self.dirend = hdr + tree
        self.ents = {}
        p = 0

        def cs():
            nonlocal p
            e = d.index(b"\0", p)
            s = d[p:e].decode("latin1")
            p = e + 1
            return s

        while True:
            ext = cs()
            if not ext:
                break
            while True:
                pth = cs()
                if not pth:
                    break
                while True:
                    nm = cs()
                    if not nm:
                        break
                    _crc, pre, ai, off, ln, _t = struct.unpack_from("<IHHIIH", d, p)
                    p += 18
                    predata = d[p:p + pre]
                    p += pre
                    full = (pth + "/" if pth.strip() else "") + nm + "." + ext
                    self.ents[full.lower()] = (ai, off, ln, predata)

    def names(self):
        return self.ents.keys()

    def read(self, name):
        ai, off, ln, pre = self.ents[name.lower()]
        if ai == 0x7FFF:
            path, off = self.path, self.dirend + off
        else:
            path = re.sub(r"_dir\.vpk$", "_%03d.vpk" % ai, self.path, flags=re.I)
        with open(path, "rb") as f:
            f.seek(off)
            return pre + f.read(ln)



# ---------------------------------------------------------------- what the mod does with each weapon

# Weapons with hand interactions in the mod, and the interactions (slots of src/vr_pose_edit.h) it has for each:
# grip = gun hand on the handle; support = the gun's own off hand kept on the gun (SupportHandFromGunModel in
# src/hooks.cpp); mag / bolt / pin_* = the off hand's reload-clip poses (MagReload::WantedClipHandPose in src/vr.cpp).
WEAPONS = [
    ("v_glock", "Glock", [("grip", "Hand on the handle"), ("support", "Support hand"),
                          ("mag", "Magazine in hand"), ("bolt", "Racking the slide")]),
    ("v_mp5", "MP5", [("grip", "Hand on the handle"), ("support", "Support hand"),
                      ("mag", "Magazine in hand"), ("bolt", "Charging handle")]),
    ("v_357", ".357", [("grip", "Hand on the handle"), ("support", "Support hand"),
                       ("mag", "Speed loader in hand")]),
    ("v_shotgun", "Shotgun", [("grip", "Hand on the handle"), ("support", "Hand on the pump"),
                              ("mag", "Shell in hand")]),
    ("v_crossbow", "Crossbow", [("grip", "Hand on the handle"), ("support", "Support hand"),
                                ("mag", "Bolts / bolt magazine in hand")]),
    ("v_rpg", "RPG", [("grip", "Hand on the handle"), ("support", "Support hand")]),
    ("v_grenade", "Grenade", [("grip", "Grenade in hand"), ("pin_hold", "Fingers on the pin"),
                              ("pin_pulled", "Pulling the pin")]),
    ("v_crowbar", "Crowbar", [("grip", "Hand on the handle")]),
    ("v_gauss", "Tau cannon", [("grip", "Hand on the handle")]),
    ("v_egon", "Gluon gun", [("grip", "Hand on the handle")]),
    ("v_hgun", "Hivehand", [("grip", "Hand in the hive")]),
    ("v_satchel_radio", "Satchel detonator", [("grip", "Hand on the detonator")]),
    ("v_tripmine", "Tripmine", [("grip", "Tripmine in hand")]),
    ("v_squeak", "Snark", [("grip", "Snark in hand")]),
]
WEAPON_BY_MODEL = {w[0]: w for w in WEAPONS}


def weapon_for(name):
    """The WEAPONS entry for a viewmodel file name: its own, else the longest one it extends with "_<something>" (a
    weapon pack's own copy beside the stock model: Juniez's Classic Weapons Pack, Workshop 2332773947, ships
    v_shotgun_classic.mdl and so on; the mod treats it as that weapon, VR::ClassifyViewmodel matches by name)."""
    name = name.lower()
    if name in WEAPON_BY_MODEL:
        return WEAPON_BY_MODEL[name]
    best = None
    for m in WEAPON_BY_MODEL:
        if name.startswith(m + "_") and (best is None or len(m) > len(best)):
            best = m
    return WEAPON_BY_MODEL.get(best)


def weapon_key(name):
    """The stock model name whose tables (baked clip poses, magazine centres) a viewmodel uses."""
    w = weapon_for(name)
    return w[0] if w else name.lower()
# Off-hand slots whose preview shows the held part alone (the rest of the gun is not in that hand).
PART_ONLY = {"mag"}
# Bone the held part hangs on at the clip frame where it differs from the header's objectBone (Blue Shift's bake
# picks: tools/bake_clip_hand_poses_mdl.py, "bone in the clip").
PART_BONE = {("bshift", "v_mp5", "mag"): "Clip_New001", ("bshift", "v_glock", "mag"): "mag2_clip"}


# ---------------------------------------------------------------- sources

class Source:
    """One place files come from: VPKs and loose folders, first hit wins (as the engine's search path). base: the
    game sources behind it for files it does not ship (materials and textures of a workshop gun, say)."""

    def __init__(self, sid, label, game, vpks=(), folders=()):
        self.id, self.label, self.game = sid, label, game
        self.vpks, self.folders = [], list(folders)
        self.base = []
        for v in vpks:
            try:
                self.vpks.append(Vpk(v))
            except (OSError, ValueError, struct.error) as e:
                print("skip %s: %s" % (v, e))

    def models(self):
        out = set()
        for v in self.vpks:
            for n in v.names():
                m = re.match(r"models/weapons/(v_[^/]+)\.mdl$", n)
                if m:
                    out.add(m.group(1))
        for fo in self.folders:
            for p in glob.glob(os.path.join(fo, "models", "weapons", "v_*.mdl")):
                out.add(os.path.basename(p)[:-4].lower())
        return sorted(out)

    def read_own(self, rel):
        rel = rel.lower()
        for fo in self.folders:
            p = os.path.join(fo, *rel.split("/"))
            if os.path.isfile(p):
                return open(p, "rb").read()
        for v in self.vpks:
            if rel in v.ents:
                return v.read(rel)
        raise KeyError(rel)

    def read(self, rel):
        for s in [self] + self.base:
            try:
                return s.read_own(rel)
            except KeyError:
                pass
        raise KeyError(rel)


def _vpks(folder, recursive=False):
    pat = os.path.join(folder, "**", "*.vpk") if recursive else os.path.join(folder, "*_dir.vpk")
    return sorted(v for v in glob.glob(pat, recursive=recursive)
                  if not re.search(r"_\d{3}\.vpk$", v, re.I) and not re.search(r"_(maps|sound\w*)_dir\.vpk$", v, re.I))


def find_sources(game):
    srcs, bases = [], {}
    for sid, label in (("bms", "Black Mesa"), ("bshift", "Blue Shift")):
        folder = os.path.join(game, sid)
        vpks = _vpks(folder)
        if vpks:
            bases[sid] = Source(sid, label, sid, vpks, [folder])
            srcs.append(bases[sid])
    for sub in ("bms", "bshift"):
        for kind in ("custom", "addons"):
            for d in sorted(glob.glob(os.path.join(game, sub, kind, "*"))):
                name = "%s %s: %s" % ("Blue Shift" if sub == "bshift" else "Black Mesa", kind, os.path.basename(d))
                if os.path.isdir(d):
                    srcs.append(Source("%s/%s/%s" % (sub, kind, os.path.basename(d)), name, sub, _vpks(d, True), [d]))
                elif d.lower().endswith(".vpk") and not re.search(r"_\d{3}\.vpk$", d, re.I):
                    srcs.append(Source("%s/%s/%s" % (sub, kind, os.path.basename(d)), name, sub, [d]))
    ws = os.path.normpath(os.path.join(game, "..", "..", "workshop", "content", BM_APPID))
    for d in sorted(glob.glob(os.path.join(ws, "*"))):
        if not os.path.isdir(d):
            continue
        vpks = _vpks(d, True)
        folders = sorted({os.path.dirname(os.path.dirname(os.path.dirname(p)))
                          for p in glob.glob(os.path.join(d, "**", "models", "weapons", "v_*.mdl"), recursive=True)})
        names = sorted({os.path.splitext(os.path.basename(v))[0].replace("_dir", "") for v in vpks})
        sub = "bshift" if any(re.search(r"[\\/]bshift([\\/]|$)", x, re.I) for x in vpks + folders) else "bms"
        label = "Workshop %s%s" % (os.path.basename(d), (" (%s)" % names[0]) if names else "")
        srcs.append(Source("ws/" + os.path.basename(d), label, sub, vpks, folders))
    for s in srcs:
        s.base = [b for k, b in (("bshift", bases.get("bshift")), ("bms", bases.get("bms")))
                  if b is not None and b is not s and (k == "bms" or s.game == "bshift")]
    return [s for s in srcs if any(weapon_for(m) for m in s.models())]


# ---------------------------------------------------------------- mesh (MDL + VVD + VTX, LOD 0)

def load_mesh(mdl, vvd, vtx):
    """Per bodypart, per model: positions, normals, uvs, bone ids, weights, triangle indices and material groups
    (model space, bind pose). Group material = texture index through skin family 0."""
    I = mdl.I
    d = mdl.d
    nskinref, nfam, skini = I(220), I(224), I(228)
    skin0 = [struct.unpack_from("<h", d, skini + 2 * k)[0] for k in range(nskinref)] if nfam > 0 else []
    VI = lambda o: struct.unpack_from("<i", vvd, o)[0]
    nfix, fixs, vds = VI(48), VI(52), VI(56)
    order = None
    if nfix:
        order = []
        for k in range(nfix):
            lod, src, num = struct.unpack_from("<3i", vvd, fixs + k * 12)
            if lod >= 0:
                order.extend(range(src, src + num))
    XI = lambda o: struct.unpack_from("<i", vtx, o)[0]
    nbp_x, bpo_x = XI(28), XI(32)
    out = []
    for bpi, bp in enumerate(mdl.bodyparts):
        o = bp["ofs"]
        mi = I(o + 12)
        models = []
        for m in range(bp["nummodels"]):
            mo = o + mi + m * 148
            nmesh, meshidx, nverts, vidx = I(mo + 72), I(mo + 76), I(mo + 80), I(mo + 84)
            base = vidx // 48
            pos, nrm, uv, bid, wts, idx, groups = [], [], [], [], [], [], []
            vmap = {}
            if bpi < nbp_x and nverts > 0:
                bx = bpo_x + bpi * 8
                nmod_x, modo_x = XI(bx), XI(bx + 4)
                if m < nmod_x:
                    mx = bx + modo_x + m * 8
                    nlod, lodo = XI(mx), XI(mx + 4)
                    if nlod > 0:
                        lx = mx + lodo
                        nmesh_x, mesho = XI(lx), XI(lx + 4)
                        for me in range(min(nmesh, nmesh_x)):
                            mso = mo + meshidx + me * 116
                            mat, vofs = I(mso), I(mso + 12)
                            start = len(idx)
                            mx2 = lx + mesho + me * 9
                            nsg, sgo = XI(mx2), XI(mx2 + 4)
                            for g in range(nsg):
                                sg = mx2 + sgo + g * 25
                                nv, vo, ni, io = struct.unpack_from("<4i", vtx, sg)
                                for t in range(ni):
                                    vi = struct.unpack_from("<H", vtx, sg + io + 2 * t)[0]
                                    orig = struct.unpack_from("<H", vtx, sg + vo + vi * 9 + 4)[0]
                                    q = base + vofs + orig
                                    if q not in vmap:
                                        vmap[q] = len(pos) // 3
                                        vq = order[q] if order else q
                                        vv = vds + vq * 48
                                        w = struct.unpack_from("<3f", vvd, vv)
                                        b = struct.unpack_from("<3B", vvd, vv + 12)
                                        n = vvd[vv + 15]
                                        pos.extend(round(x, 4) for x in struct.unpack_from("<3f", vvd, vv + 16))
                                        nrm.extend(round(x, 3) for x in struct.unpack_from("<3f", vvd, vv + 28))
                                        uv.extend(round(x, 5) for x in struct.unpack_from("<2f", vvd, vv + 40))
                                        bid.extend(b[k] if k < n else 0 for k in range(3))
                                        wts.extend(round(w[k], 4) if k < n else 0.0 for k in range(3))
                                    idx.append(vmap[q])
                            if len(idx) > start:
                                tex = skin0[mat] if 0 <= mat < len(skin0) else mat
                                groups.append([start, len(idx) - start, tex])
            # Source winds clockwise: flip for three.js.
            for t in range(0, len(idx) - 2, 3):
                idx[t + 1], idx[t + 2] = idx[t + 2], idx[t + 1]
            models.append({"name": bp["models"][m], "pos": pos, "nrm": nrm, "uv": uv, "bones": bid,
                           "weights": wts, "idx": idx, "groups": groups})
        out.append({"name": bp["name"], "models": models})
    return out


# ---------------------------------------------------------------- materials and textures

def model_textures(mdl):
    """[(texture name, [cdmaterials dirs])] of a model."""
    d, I = mdl.d, mdl.I
    nt, ti, ncd, cdi = I(204), I(208), I(212), I(216)
    cds = [M._cstr(d, I(cdi + 4 * k)).replace("\\", "/").lower() for k in range(ncd)]
    return [(M._cstr(d, ti + k * 64 + I(ti + k * 64)).replace("\\", "/").lower(), cds) for k in range(nt)]


def find_material(src, name, cds):
    """(vmt text, path) for a model texture, following the engine's cdmaterials order; None if missing."""
    for cd in cds + [""]:
        path = "materials/%s%s.vmt" % (cd if not cd or cd.endswith("/") else cd + "/", name)
        try:
            return src.read(path).decode("latin1", "replace"), path
        except KeyError:
            continue
    return None, None


def vmt_info(src, text, depth=0):
    """($basetexture, alphatest, translucent) from a VMT, through 'patch' includes."""
    base = re.search(r'"?\$basetexture"?\s+"?([^"\s}]+)', text, re.I)
    at = bool(re.search(r'"?\$alphatest"?\s+"?1', text, re.I))
    tr = bool(re.search(r'"?\$translucent"?\s+"?1', text, re.I))
    if not base and depth < 3:
        inc = re.search(r'include\s+"([^"]+)"', text, re.I)
        if inc:
            try:
                b2, at2, tr2 = vmt_info(src, src.read(inc.group(1).replace("\\", "/")).decode("latin1", "replace"),
                                        depth + 1)
                return b2, at or at2, tr or tr2
            except KeyError:
                pass
    return (base.group(1).replace("\\", "/").lower() if base else None), at, tr


VTF_BPP = {0: 4, 1: 4, 2: 3, 3: 3, 4: 2, 5: 1, 6: 2, 8: 1, 11: 4, 12: 4, 16: 4, 17: 2, 18: 2, 19: 2, 21: 2, 24: 8, 25: 8}


def _vtf_size(fmt, w, h):
    w, h = max(1, w), max(1, h)
    if fmt == 13:
        return max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 8
    if fmt in (14, 15):
        return max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 16
    return w * h * VTF_BPP[fmt]


def vtf_image(data, maxdim=1024):
    """(kind, width, height, bytes) of a VTF's first frame at the largest mip no bigger than maxdim.
    kind: dxt1 / dxt3 / dxt5 (raw blocks) or rgba (8-bit RGBA). None for formats the page cannot show."""
    if data[:4] != b"VTF\0":
        return None
    _maj, minor = struct.unpack_from("<II", data, 4)
    hdr = struct.unpack_from("<I", data, 12)[0]
    w, h = struct.unpack_from("<HH", data, 16)
    flags = struct.unpack_from("<I", data, 20)[0]
    frames = max(1, struct.unpack_from("<H", data, 24)[0])
    fmt = struct.unpack_from("<i", data, 52)[0]
    mips = data[56]
    lowfmt = struct.unpack_from("<i", data, 57)[0]
    loww, lowh = data[61], data[62]
    depth = max(1, struct.unpack_from("<H", data, 63)[0]) if minor >= 2 else 1
    faces = 6 if flags & 0x4000 else 1
    if fmt not in VTF_BPP and fmt not in (13, 14, 15):
        return None
    hi = None
    if minor >= 3:
        nres = struct.unpack_from("<I", data, 68)[0]
        for r in range(nres):
            tag = data[80 + r * 8: 80 + r * 8 + 3]
            if tag == b"\x30\x00\x00":
                hi = struct.unpack_from("<I", data, 80 + r * 8 + 4)[0]
    if hi is None:
        low = _vtf_size(lowfmt, loww, lowh) if lowfmt not in (-1,) and loww and lowh else 0
        hi = hdr + low
    k = 0
    while k < mips - 1 and max(w >> k, h >> k) > maxdim:
        k += 1
    off = hi + sum(_vtf_size(fmt, w >> m, h >> m) * frames * faces * depth for m in range(k + 1, mips))
    mw, mh = max(1, w >> k), max(1, h >> k)
    raw = data[off: off + _vtf_size(fmt, mw, mh)]
    if fmt in (13, 14, 15):
        if mw % 4 or mh % 4:
            return None
        return {13: "dxt1", 14: "dxt3", 15: "dxt5"}[fmt], mw, mh, raw
    n = mw * mh
    out = bytearray(n * 4)
    if fmt == 0:      # RGBA8888
        out[:] = raw
    elif fmt in (2, 3):   # RGB888 / BGR888
        out[0::4], out[1::4], out[2::4] = (raw[0::3], raw[1::3], raw[2::3]) if fmt == 2 else (raw[2::3], raw[1::3], raw[0::3])
        out[3::4] = b"\xff" * n
    elif fmt in (12, 16):  # BGRA8888 / BGRX8888
        out[0::4], out[1::4], out[2::4] = raw[2::4], raw[1::4], raw[0::4]
        out[3::4] = raw[3::4] if fmt == 12 else b"\xff" * n
    elif fmt == 1:    # ABGR8888
        out[0::4], out[1::4], out[2::4], out[3::4] = raw[3::4], raw[2::4], raw[1::4], raw[0::4]
    elif fmt == 11:   # ARGB8888
        out[0::4], out[1::4], out[2::4], out[3::4] = raw[1::4], raw[2::4], raw[3::4], raw[0::4]
    else:
        return None
    return "rgba", mw, mh, bytes(out)


# ---------------------------------------------------------------- the mod's own off-hand poses
# The mod does not play a reload clip for these: the left glove takes a baked finger pose (src/vr_clip_hand_poses*.h,
# fingers relative to L_Wrist) and the held part goes to wrist * the baked wrist -> part pose (hooks.cpp,
# "Reload-clip hand pose"); a hand on the slide / handle / pin goes to that bone * inverse(wrist -> part)
# (SnapLeftHandToClipObject). The gun itself stays at its idle pose. This section repeats that maths.

def _mat_mul(a, b):
    """3x4 rows * 3x4 rows (affine)."""
    return [[a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c] + (a[r][3] if c == 3 else 0.0)
             for c in range(4)] for r in range(3)]


def _mat_inv(m):
    """Inverse of a general affine 3x4."""
    a, b, c = m[0][:3], m[1][:3], m[2][:3]
    det = a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[1] - b[1] * c[0])
    inv = [[(b[1] * c[2] - b[2] * c[1]) / det, (a[2] * c[1] - a[1] * c[2]) / det, (a[1] * b[2] - a[2] * b[1]) / det],
           [(b[2] * c[0] - b[0] * c[2]) / det, (a[0] * c[2] - a[2] * c[0]) / det, (a[2] * b[0] - a[0] * b[2]) / det],
           [(b[0] * c[1] - b[1] * c[0]) / det, (a[1] * c[0] - a[0] * c[1]) / det, (a[0] * b[1] - a[1] * b[0]) / det]]
    t = [m[0][3], m[1][3], m[2][3]]
    return [inv[r] + [-(inv[r][0] * t[0] + inv[r][1] * t[1] + inv[r][2] * t[2])] for r in range(3)]


def _rows(v12):
    return [list(v12[0:4]), list(v12[4:8]), list(v12[8:12])]


def _rot(axis, deg):
    """Right-handed rotation matrix (3x3) about a unit axis."""
    a = math.radians(deg)
    c, s, k = math.cos(a), math.sin(a), axis
    return [[(c if i == j else 0.0) + k[i] * k[j] * (1 - c) + s * ((0, -k[2], k[1]), (k[2], 0, -k[0]), (-k[1], k[0], 0))[i][j]
             for j in range(3)] for i in range(3)]


def _m3(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def _turn_rows(m, R, pivot):
    """Rows 3x4 m turned by R (3x3) about pivot."""
    out = []
    for r in range(3):
        row = [sum(R[r][k] * m[k][c] for k in range(3)) for c in range(3)]
        d = [m[0][3] - pivot[0], m[1][3] - pivot[1], m[2][3] - pivot[2]]
        out.append(row + [pivot[r] + sum(R[r][k] * d[k] for k in range(3))])
    return out


# ClipHandPose ids -> (weapon model, slot). kRpgRocket has no slot: the mod closes a fist round the rocket instead.
CLIP_IDS = {0: ("v_mp5", "mag"), 1: ("v_mp5", "bolt"), 2: ("v_glock", "mag"), 3: ("v_glock", "bolt"),
            4: ("v_crossbow", "mag"), 5: ("v_357", "mag"), 6: ("v_shotgun", "mag"),
            8: ("v_grenade", "pin_hold"), 9: ("v_grenade", "pin_pulled")}


def _parse_poses(text):
    out = {}
    starts = [m for m in re.finditer(r'\{\s*"([^"]+)",\s*"([^"]+)",\s*([0-9.]+)f,\s*"([^"]+)",', text)]
    for i, m in enumerate(starts):
        end = starts[i + 1].start() if i + 1 < len(starts) else len(text)
        nums = [float(v) for v in re.findall(r"-?\d+\.\d+(?=f)", text[m.end():end])]
        if len(nums) < 12 + 180:
            continue
        out[i] = {"name": m.group(1), "clip": m.group(2), "cycle": float(m.group(3)), "bone": m.group(4),
                  "object": nums[:12], "fingers": [nums[12 + 12 * j:24 + 12 * j] for j in range(15)]}
    return out


def _bshift_mp5_mag(bm):
    """ClipHandPose::Get(kMp5Mag) on Blue Shift (src/vr.cpp): Black Mesa's fingers and magazine pose times T (Blue
    Shift's Clip_New frame -> Black Mesa's), each finger chain turned towards the magazine centre (thumb -5 deg, the
    others 8)."""
    T = [[0.999797, -0.019670, -0.004456, 0.000576], [0.020163, 0.980119, 0.197384, -8.668118],
         [0.000485, -0.197434, 0.980316, -9.139543]]
    p = {k: v for k, v in bm.items()}
    o = _mat_mul(_rows(bm["object"]), T)
    p["object"] = [v for row in o for v in row]
    fing = [_rows(f) for f in bm["fingers"]]
    mc = (0.00, -0.39, 0.94)
    c = [o[r][0] * mc[0] + o[r][1] * mc[1] + o[r][2] * mc[2] + o[r][3] for r in range(3)]

    def turn_chain(first, deg):
        b = [fing[first][r][3] for r in range(3)]
        v = [fing[first + 2][r][3] - b[r] for r in range(3)]
        w = [c[r] - b[r] for r in range(3)]
        k = [v[1] * w[2] - v[2] * w[1], v[2] * w[0] - v[0] * w[2], v[0] * w[1] - v[1] * w[0]]
        kl = math.sqrt(sum(x * x for x in k))
        if kl < 1e-4:
            return
        R = _rot([x / kl for x in k], deg)
        for j in range(first, first + 3):
            fing[j] = _turn_rows(fing[j], R, b)

    turn_chain(0, -5.0)
    for first in range(3, 15, 3):
        turn_chain(first, 8.0)
    p["fingers"] = [[v for row in f for v in row] for f in fing]
    return p


def _curl_thumb(fing, base_deg, tip_deg):
    """CurlThumb (src/vr_hands.cpp): thumb joints about their own z, Thumb1 by base_deg, Thumb2/3 by tip_deg, the
    joints further out carried along."""
    fing = [_rows(f) for f in fing]
    for seg in range(3):
        deg = base_deg if seg == 0 else tip_deg
        if not deg:
            continue
        pj = fing[seg]
        ax = [pj[0][2], pj[1][2], pj[2][2]]
        ln = math.sqrt(sum(x * x for x in ax))
        R = _rot([x / ln for x in ax], deg)
        piv = [pj[0][3], pj[1][3], pj[2][3]]
        for j in range(seg, 3):
            fing[j] = _turn_rows(fing[j], R, piv)
    return [[v for row in f for v in row] for f in fing]


def clip_poses():
    """{(game, model): {slot: pose}} as the mod uses them (ClipHandPose::Get)."""
    out = {}
    for game, fn in (("bms", "vr_clip_hand_poses.h"), ("bshift", "vr_clip_hand_poses_bshift.h")):
        text = None
        for d in POSE_HEADER_DIRS:
            try:
                text = open(os.path.join(d, fn)).read()
                break
            except OSError:
                pass
        if text is None:
            continue
        poses = _parse_poses(text)
        if game == "bshift" and 0 in poses and ("bms", "v_mp5") in out:
            poses[0] = _bshift_mp5_mag(out[("bms", "v_mp5")]["mag"])
        for i, p in poses.items():
            if i in CLIP_IDS:
                model, slot = CLIP_IDS[i]
                out.setdefault((game, model), {})[slot] = p
    return out


CLIP_POSES = clip_poses()

# Magazine in the hand, per game: (mesh centre in the part bone's frame, cm the part moves towards its top),
# MagReload::WeaponDef magCenter / handRaiseCm in src/vr.cpp.
MAG_DEF = {
    ("bms", "v_mp5"): ((0.00, -8.93, -8.32), 0.0), ("bms", "v_glock"): ((3.90, -0.12, 0.04), 0.0),
    ("bms", "v_shotgun"): ((2.53, -0.02, 0.06), 0.0), ("bms", "v_crossbow"): ((0.01, -0.33, 0.20), 0.0),
    ("bms", "v_357"): ((0.00, -0.01, -0.15), 0.0),
    ("bshift", "v_mp5"): ((0.00, -0.39, 0.94), 0.0), ("bshift", "v_glock"): ((2.79, -0.08, 0.04), 3.0),
    ("bshift", "v_shotgun"): ((1.72, -0.03, 0.05), 0.0), ("bshift", "v_crossbow"): ((0.01, -1.52, 0.01), 0.0),
    ("bshift", "v_357"): ((0.01, -0.01, -0.07), 0.0),
}


def hand_frame(fing):
    """PoseEdit::HandFrame: rows fwd (wrist -> middle base), side (pinky base -> index base, square to fwd),
    out = fwd x side, in the wrist frame."""
    f = [fing[6][3], fing[6][7], fing[6][11]]
    sd = [fing[3][k * 4 + 3] - fing[12][k * 4 + 3] for k in range(3)]
    fl = math.sqrt(sum(x * x for x in f)) or 1.0
    f = [x / fl for x in f]
    d = sum(sd[i] * f[i] for i in range(3))
    sd = [sd[i] - f[i] * d for i in range(3)]
    sl = math.sqrt(sum(x * x for x in sd)) or 1.0
    sd = [x / sl for x in sd]
    o = [f[1] * sd[2] - f[2] * sd[1], f[2] * sd[0] - f[0] * sd[2], f[0] * sd[1] - f[1] * sd[0]]
    return [f, sd, o]

# Black Mesa glock magazine: the baked pose shows little of BM's hand, so the mod turns the magazine round the palm
# about the left controller's right / forward / up axes and moves it forward (hooks.cpp rotateMag, bmvr_flags.cpp
# defaults: g_GlockMagTurn 30, g_GlockMagRoll -55, g_GlockMagSpin -90, g_GlockMagFwdCm -2) and curls the thumb
# (g_GlockThumbBase 25, g_GlockThumbCurl 20). Those axes are the controller's, so the editor needs the glove's wrist
# in the controller frame: rows fwd / right / up, columns L_Wrist x y z (BuildControllerWorld with the glove's
# 0 180 0 turn and -90 deg left roll for Touch-style controllers, times the glove's source wrist bone from
# v_glock.mdl, vr_bm_hands.cpp). fwd / right / up is a left-handed frame (Source: right = -y), so a turn the game
# makes by +a about one of those axes is a turn by -a in these coordinates. Checked against an in-game bmvr_log.txt
# (2026-12-06, defaults): "glock magazine centre 2.2 fwd 0.3 right 2.7 up", "bone x in the controller frame 0.50 fwd
# -0.17 right 0.85 up", wrist "-2.7 fwd 0.3 right 0.0 up", unit 0.68; this gives centre 2.14 0.28 2.74, bone x
# 0.50 -0.17 0.85.
WRIST_IN_CTRL = [[0.985044, -0.090795, -0.146440], [-0.097082, 0.409689, -0.907045],
                 [-0.142350, -0.907695, -0.394747]]
GLOCK_TURN, GLOCK_ROLL, GLOCK_SPIN, GLOCK_FWD_CM = 30.0, -55.0, -90.0, -2.0
GLOCK_THUMB_BASE, GLOCK_THUMB_TIP = 25.0, 20.0
VM_UNIT = 0.68  # game units per model unit of the viewmodel and the glove (bmvr_log.txt "units per model unit")
UNITS_PER_CM = 0.3937


def _glock_tuned(obj, fing):
    """Black Mesa's glock magazine pose (wrist frame, model units) with the mod's tuning on top."""
    W = WRIST_IN_CTRL
    Wt = [[W[j][i] for j in range(3)] for i in range(3)]
    # rotateMag(hr, turn), then (hf, roll), then (hu, spin); signs flipped for the left-handed frame.
    Rc = _m3(_rot((0, 0, 1), -GLOCK_SPIN), _m3(_rot((1, 0, 0), -GLOCK_ROLL), _rot((0, 1, 0), -GLOCK_TURN)))
    Rw = _m3(Wt, _m3(Rc, W))
    # Round the grasp point: the wrist and the middle finger's three joints, / 4 (as the mod).
    grasp = [(fing[6][r * 4 + 3] + fing[7][r * 4 + 3] + fing[8][r * 4 + 3]) * 0.25 for r in range(3)]
    o = _turn_rows(_rows(obj), Rw, grasp)
    fwd = GLOCK_FWD_CM * UNITS_PER_CM / VM_UNIT
    for r in range(3):
        o[r][3] += Wt[r][0] * fwd
    return [v for row in o for v in row]


def idle_seq(mdl):
    for s in mdl.seqs:
        if s["activity"].upper() == "ACT_VM_IDLE":
            return s["label"]
    for s in mdl.seqs:
        if "idle" in s["label"].lower():
            return s["label"]
    return mdl.seqs[0]["label"] if mdl.seqs else None


def bone_sets(mdl):
    """Per bone: 'L' / 'R' (that hand: its wrist and everything under it), 'arm' (arms, sleeves: not drawn in VR)
    or 'gun'."""
    kind = []
    for b in mdl.bones:
        n = b["name"].lower()
        par = kind[b["parent"]] if b["parent"] >= 0 else None
        if n in ("l_wrist", "r_wrist") or "bip01_l_hand" in n or "bip01_r_hand" in n:
            k = "L" if ("l_wrist" in n or "_l_hand" in n) else "R"
        elif par in ("L", "R"):
            k = par
        elif par == "arm" or re.search(r"(^|_)(arm|forearm|upperarm|clavicle|shoulder)s?(_|$)|forearm|gman_arms|bip01_[lr]_",
                                       n):
            k = "arm"
        else:
            k = "gun"
        kind.append(k)
    return kind


def descendants(mdl, root):
    out = {root}
    for k, b in enumerate(mdl.bones):
        if b["parent"] in out:
            out.add(k)
    return out
def _left_glove_touch():
    """The left controller in the glove's wrist frame without a recorded VR/hand_frames.txt: WRIST_IN_CTRL and the
    logged wrist offset ("glock magazine wrist -2.7 fwd 0.3 right 0.0 up", Touch, default glove settings)."""
    W, wo = WRIST_IN_CTRL, (-2.7, 0.3, 0.0)
    A = [[W[0][c], -W[1][c], W[2][c]] for c in range(3)]  # rows: wrist axes in controller x fwd / y left / z up
    t = [wo[0], -wo[1], wo[2]]
    X = []
    for k in range(3):
        X += A[k] + [-sum(A[k][i] * t[i] for i in range(3)) / VM_UNIT]
    return {"X": X, "perMeter": 39.37 / VM_UNIT, "hand": "L"}


def read_frames(path):
    """VR/hand_frames.txt (src/vr_pose_edit.h): {"controllers": {hand: {pose, roll, dir}}, "frames": {(key, slot):
    {X, perMeter, hand}}}."""
    out = {"controllers": {}, "frames": {}}
    try:
        lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    except OSError:
        return out
    for ln in lines:
        if not ln.strip() or ln.startswith("#"):
            continue
        p = ln.split()
        if p[0] == "controller" and len(p) >= 5:
            try:
                roll = float(p[3])
            except ValueError:
                continue
            out["controllers"][p[1]] = {"pose": p[2], "roll": roll, "dir": ln.split(None, 4)[4].strip()}
            continue
        if len(p) != 16:
            continue
        try:
            nums = [float(x) for x in p[3:]]
        except ValueError:
            continue
        out["frames"][(p[0].lower(), p[1].lower())] = {"X": nums[:12], "perMeter": nums[12], "hand": p[2]}
    return out


def wmr_controllers():
    """Windows Mixed Reality's own controller models (Reverb G2 and the others): %LOCALAPPDATA%/Microsoft/Windows/
    OpenVR/controller_<ids>_<n>/controller.json. {folder: "left" | "right"} by their X / Y or A / B buttons."""
    out = {}
    base = os.path.join(os.environ.get("LOCALAPPDATA", ""), "Microsoft", "Windows", "OpenVR")
    for d in glob.glob(os.path.join(base, "controller_*")):
        try:
            comps = json.load(open(os.path.join(d, "controller.json"), encoding="utf-8", errors="replace"))["components"]
        except (OSError, ValueError, KeyError):
            continue
        left, right = "X" in comps or "Y" in comps, "A" in comps or "B" in comps
        if left != right:
            out[d] = "left" if left else "right"
    return out


def wmr_runtime_active():
    """The active OpenXR runtime is Windows Mixed Reality's."""
    try:
        import winreg
        for view in (winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY):
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Khronos\OpenXR\1", 0,
                                winreg.KEY_READ | view) as k:
                if "mixedreality" in str(winreg.QueryValueEx(k, "ActiveRuntime")[0]).lower():
                    return True
    except (OSError, ImportError):
        pass
    return False


def _euler_xyz(deg):
    """EulerXyz (src/vr_controller_models.cpp): Rz * Ry * Rx."""
    return _m3(_rot((0, 0, 1), deg[2]), _m3(_rot((0, 1, 0), deg[1]), _rot((1, 0, 0), deg[0])))


def controller_model(d):
    """A SteamVR render model folder as the mod reads it: visible components' OBJ meshes (device space, metres),
    one texture, and the openxr_grip / openxr_aim frames."""
    name = os.path.basename(os.path.normpath(d))
    jf = os.path.join(d, name + ".json")
    if not os.path.isfile(jf):
        jf = os.path.join(d, "controller.json")  # Windows Mixed Reality's own cache
    j = json.load(open(jf, encoding="utf-8", errors="replace"))
    pos, uv, idx, tex = [], [], [], None
    frames = {}
    for cname, c in j.get("components", {}).items():
        loc = c.get("component_local")
        if cname in ("openxr_grip", "openxr_aim") and loc:
            R = _euler_xyz(loc.get("rotate_xyz", [0, 0, 0]))
            o = loc.get("origin", [0, 0, 0])
            frames[cname] = [R[r] + [o[r]] for r in range(3)]
        fn = c.get("filename")
        vis = c.get("visibility", {})
        if not fn or vis.get("default") is False:
            continue
        try:
            text = open(os.path.join(d, fn), encoding="utf-8", errors="replace").read()
        except OSError:
            continue
        v, vt = [], []
        for ln in text.splitlines():
            if ln.startswith("v "):
                v.append([float(x) for x in ln.split()[1:4]])
            elif ln.startswith("vt "):
                vt.append([float(x) for x in ln.split()[1:3]])
            elif ln.startswith("mtllib") and tex is None:
                try:
                    for m in open(os.path.join(d, ln.split(None, 1)[1].strip()), encoding="utf-8",
                                  errors="replace").read().splitlines():
                        if m.strip().lower().startswith("map_kd"):
                            tex = os.path.join(d, m.split(None, 1)[1].strip())
                            break
                except OSError:
                    pass
            elif ln.startswith("f "):
                cs = []
                for tok in ln.split()[1:]:
                    a = tok.split("/")
                    vi = int(a[0]); vi = vi - 1 if vi > 0 else len(v) + vi
                    ti = int(a[1]) if len(a) > 1 and a[1] else 0
                    ti = ti - 1 if ti > 0 else (len(vt) + ti if ti < 0 else -1)
                    cs.append((vi, ti))
                for k in range(1, len(cs) - 1):
                    for vi, ti in (cs[0], cs[k], cs[k + 1]):
                        if 0 <= vi < len(v):
                            pos.extend(v[vi])
                            uv.extend(vt[ti] if 0 <= ti < len(vt) else [0.0, 0.0])
                            idx.append(len(idx))
    return {"name": name, "pos": pos, "uv": uv, "frames": frames,
            "texture": tex if tex and os.path.isfile(tex) else None}


def read_glove(path):
    """VR/hand_glove.txt (src/vr_hands.cpp DumpFlareGlove), or None."""
    try:
        lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    except OSError:
        return None
    g = {"fingers": [[0, 0, 0] for _ in range(5)], "joints": [], "pos": [], "uv": [], "bones": [], "weights": [], "idx": []}
    try:
        for ln in lines:
            p = ln.split()
            if not p or p[0].startswith("#"):
                continue
            if p[0] == "glove":
                g["valve"], g["right"], g["unitsPerMeter"] = p[2] == "1", p[4] == "1", float(p[6])
            elif p[0] == "world":
                g["world"] = [float(x) for x in p[1:17]]
            elif p[0] == "finger":
                g["fingers"][int(p[1])][int(p[2])] = int(p[3])
            elif p[0] == "joint":
                nums = [float(x) for x in p[4:36]]
                g["joints"].append({"parent": int(p[2]), "name": p[3], "bindLocal": nums[:16], "invBind": nums[16:32]})
            elif p[0] == "v":
                g["pos"] += [float(x) for x in p[1:4]]
                g["uv"] += [float(x) for x in p[4:6]]
                g["bones"] += [int(x) for x in p[6:10]]
                g["weights"] += [float(x) for x in p[10:14]]
            elif p[0] == "t":
                g["idx"] += [int(x) for x in p[1:4]]
    except (ValueError, IndexError):
        return None
    if "world" not in g or not g["joints"] or not g["idx"]:
        return None
    g["mtime"] = os.path.getmtime(path)
    return g



# ---------------------------------------------------------------- the mod's own glove (src/vr_bm_hands.cpp BmHands::Build)
# Built here the same way from Black Mesa's v_glock "arms" (HEV or scientist), so the flare page shows the glove the
# game draws without a play session first. VR/hand_glove.txt (written in play) wins when it is there.
KUNITS_PER_METER = 39.3700787
JOINT_ROLL_RIGHT_DEG = [104.8, 103.0, 98.8, 2.7, 2.9, 3.2, 17.5, 20.6, 24.6, 31.3, 36.8, 58.3, 47.2, 66.0, 82.3]
GLOVE_VARIANTS = {"hev": ("_hev_standardrig", ("v_hand", "v_hand_m")), "bare": ("_sci_standardrig", ("bare_hands_d",))}
BM_FINGERS = ["Thumb", "Index", "Middle", "Ring", "Pinky"]


def _m4(m34):
    return [list(m34[0]), list(m34[1]), list(m34[2]), [0.0, 0.0, 0.0, 1.0]]


def _m4mul(a, b):
    return [[sum(a[r][k] * b[k][c] for k in range(4)) for c in range(4)] for r in range(4)]


def _m4inv(m):
    R = [[m[c][r] for c in range(3)] for r in range(3)]   # rigid part transposed (columns may be scaled: general below)
    a, b, c = m[0][:3], m[1][:3], m[2][:3]
    det = a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[1] - b[1] * c[0])
    inv3 = [[(b[1] * c[2] - b[2] * c[1]) / det, (a[2] * c[1] - a[1] * c[2]) / det, (a[1] * b[2] - a[2] * b[1]) / det],
            [(b[2] * c[0] - b[0] * c[2]) / det, (a[0] * c[2] - a[2] * c[0]) / det, (a[2] * b[0] - a[0] * b[2]) / det],
            [(b[0] * c[1] - b[1] * c[0]) / det, (a[1] * c[0] - a[0] * c[1]) / det, (a[0] * b[1] - a[1] * b[0]) / det]]
    t = [m[0][3], m[1][3], m[2][3]]
    ti = [-sum(inv3[r][k] * t[k] for k in range(3)) for r in range(3)]
    del R
    return [inv3[0] + [ti[0]], inv3[1] + [ti[1]], inv3[2] + [ti[2]], [0.0, 0.0, 0.0, 1.0]]


def _xp(m, v):
    return [sum(m[r][k] * v[k] for k in range(3)) + m[r][3] for r in range(3)]


def _v_norm(v):
    ln = math.sqrt(sum(x * x for x in v))
    return [x / ln for x in v] if ln > 1e-8 else [0.0, 0.0, 1.0]


def _cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def _dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def read_vr_config(game):
    out = {}
    try:
        for ln in open(os.path.join(game, "VR", "config.txt"), encoding="utf-8", errors="replace"):
            k, eq, v = ln.strip().partition("=")
            if eq and not k.startswith("#"):
                out[k.strip()] = v.strip()
    except OSError:
        pass
    return out


def build_glove(src, mdl, variant, cfg, family):
    """The left glove as BmHands::Build makes it and DrawForEye places it on the left controller, in the read_glove
    format: world = glove model (metres) -> controller frame (x forward, y left, z up; game units)."""
    smd, skins = GLOVE_VARIANTS[variant]
    base = "models/weapons/v_glock"
    mesh = load_mesh(mdl, src.read(base + ".vvd"), src.read(base + ".dx90.vtx"))
    arms = next((bp for bp in mesh if bp["name"] == "arms"), None)
    sm = next((x for x in (arms or {"models": []})["models"] if smd in (x["name"] or "")), None)
    if not sm:
        raise KeyError("v_glock arms model %s not found" % smd)
    texs = [t for t, _ in model_textures(mdl)]
    skin_tex = {i for i, t in enumerate(texs) if t.lower() in skins}
    world_b = [_m4(m) for m in mdl.bind()]
    bi = mdl.bone_index
    names = ["wrist_l"] + ["finger_%s_%d_l" % (f, s) for f in ("thumb", "index", "middle", "ring", "pinky") for s in range(3)]
    parents = [-1] + [0 if s == 0 else 1 + f * 3 + s - 1 for f in range(5) for s in range(3)]
    src_names = ["L_Wrist"] + ["L_%s%d" % (BM_FINGERS[f], s + 1) for f in range(5) for s in range(3)]
    src_ids = [bi[n.lower()] for n in src_names]
    to_joint = {b: j for j, b in enumerate(src_ids)}
    for f in range(5):
        nub = ("l_%snub" % BM_FINGERS[f]).lower()
        if nub in bi:
            to_joint[bi[nub]] = 1 + f * 3 + 2
    pos = lambda j: [world_b[src_ids[j]][r][3] for r in range(3)]
    wrist = pos(0)
    finger = [a - b for a, b in zip(pos(3 * 2 + 1 + 2), wrist)]
    thumb = [a - b for a, b in zip(pos(0 * 3 + 1 + 2), wrist)]
    palm = _cross(finger, thumb)
    if math.sqrt(_dot(palm, palm)) < 1e-4:
        palm = [0, 0, 1]
    if palm[2] < 0:
        palm = [-x for x in palm]
    z = _v_norm(finger)
    x = _cross(palm, z)
    if math.sqrt(_dot(x, x)) < 1e-4:
        x = _cross([0, 1, 0], z)
    x = _v_norm(x)
    y = _cross(z, x)
    align = [[x[0], y[0], z[0], wrist[0]], [x[1], y[1], z[1], wrist[1]], [x[2], y[2], z[2], wrist[2]], [0, 0, 0, 1]]
    to_model = _m4inv(align)
    bind = []
    for j in range(len(src_ids)):
        m = _m4mul(to_model, world_b[src_ids[j]])
        for r in range(3):
            m[r][3] /= KUNITS_PER_METER
        bind.append(m)
    # Triangles of the skin materials whose corner hangs on a hand bone.
    P, B, W, idx_all = sm["pos"], sm["bones"], sm["weights"], sm["idx"]
    nv = len(P) // 3
    dom = []
    for v in range(nv):
        k = max(range(3), key=lambda q: W[v * 3 + q])
        dom.append(B[v * 3 + k])
    tri_tex = []
    for st_, cnt, tex in sm["groups"]:
        tri_tex += [(st_ + q, tex) for q in range(0, cnt, 3)]
    used, tris = {}, []
    for t0, tex in tri_tex:
        if tex not in skin_tex:
            continue
        t = idx_all[t0:t0 + 3]
        if not any(dom[v] in to_joint for v in t):
            continue
        tris.append((t, tex))
        for v in t:
            used.setdefault(v, len(used))
    out_pos, out_uv, out_b, out_w = [], [], [], []
    order = sorted(used, key=used.get)
    max_z = -1e9
    for v in order:
        p = _xp(to_model, P[v * 3:v * 3 + 3])
        p = [c / KUNITS_PER_METER for c in p]
        max_z = max(max_z, p[2])
        out_pos += p
        out_uv += sm["uv"][v * 2:v * 2 + 2]
        js, ws = [], []
        for k in range(3):
            j = to_joint.get(B[v * 3 + k])
            if j is not None and W[v * 3 + k] > 0:
                js.append(j)
                ws.append(W[v * 3 + k])
        if not js:
            js, ws = [0], [1.0]
        sw = sum(ws)
        ws = [w / sw for w in ws]
        out_b += (js + [0, 0, 0, 0])[:4]
        out_w += (ws + [0.0, 0.0, 0.0, 0.0])[:4]
    for k in range(2, len(out_pos), 3):
        out_pos[k] -= max_z
    for m in bind:
        m[2][3] -= max_z
    raw = [[list(r) for r in m] for m in bind]   # the source bones' own axes (sourceBoneBind): the edits turn about these
    # Finger joint frames (the HEV rig's: bone along x, hinge z), left hand mirrored.
    for j in range(1, len(bind)):
        d = _v_norm([bind[j][r][0] for r in range(3)])
        n = _v_norm([-d[1] * d[0], 1 - d[1] * d[1], -d[1] * d[2]])
        c = _cross(d, n)
        a = -JOINT_ROLL_RIGHT_DEG[j - 1] * math.pi / 180
        ca, sa = math.cos(a), math.sin(a)
        c1 = [n[k] * ca + c[k] * sa for k in range(3)]
        c2 = [-n[k] * sa + c[k] * ca for k in range(3)]
        for r in range(3):
            bind[j][r][0], bind[j][r][1], bind[j][r][2] = d[r], c1[r], c2[r]
    size = min(1.5, max(0.4, float(cfg.get("VrHandsBlackMesaScale", 0.8))))
    out_pos = [v * size for v in out_pos]
    for m in bind + raw:
        for r in range(3):
            m[r][3] *= size
    inv_bind = [_m4inv(m) for m in bind]
    joints = []
    for j, m in enumerate(bind):
        local = _m4mul(inv_bind[parents[j]], m) if parents[j] >= 0 else m
        joints.append({"parent": parents[j], "name": names[j], "bindLocal": [v for row in local for v in row],
                       "invBind": [v for row in inv_bind[j] for v in row], "source": [v for row in raw[j] for v in row]})
    # Groups per texture, for the page's v_glock textures.
    idx, groups = [], []
    for tex in sorted({t for _, t in tris}):
        start = len(idx)
        for t, tt in tris:
            if tt == tex:
                idx += [used[v] for v in t]
        groups.append([start, len(idx) - start, tex])
    world = glove_world(cfg, family)
    # valve: the mod's game gloves (sourcePath "bm:hev_glove_*" / "bm:bare_hand_*") take the ValveBiped curl sign
    # (src/vr_hands.cpp AssetUsesValveBipedCurl): the four fingers bend about -z.
    return {"valve": True, "right": False, "unitsPerMeter": KUNITS_PER_METER, "world": world,
            "fingers": [[1 + f * 3 + s for s in range(3)] for f in range(5)], "joints": joints, "pos": out_pos,
            "uv": out_uv, "bones": out_b, "weights": out_w, "idx": idx, "groups": groups, "textures": texs,
            "built": True, "variant": variant}


def _cfg3(cfg, key, default):
    try:
        v = [float(x) for x in cfg[key].split(",")]
        return v if len(v) == 3 else default
    except (KeyError, ValueError):
        return default


def glove_world(cfg, family):
    """src/vr_hands.cpp DrawForEye for the left glove at the controller (VrHandMath::BuildControllerWorld): the
    controller frame rolled by -VrHandsRollDeg (less VrHandsIndexRollDeg on Index controllers), then the hand pose
    rotation / offset, then the hand size. Rows of 4x4 as 16 numbers."""
    upm = KUNITS_PER_METER
    try:
        roll = float(cfg.get("VrHandsRollDeg", 90.0))
        if family == "knuckles":
            roll -= float(cfg.get("VrHandsIndexRollDeg", 90.0))
        model_scale = min(2.0, max(0.2, float(cfg.get("VrHandsModelScale", 0.85))))
    except ValueError:
        roll, model_scale = 90.0, 0.85
    r = -roll * math.pi / 180
    fwd = [1.0, 0.0, 0.0]
    right = [0.0, -math.cos(r), -math.sin(r)]
    up = [0.0, -math.sin(r), math.cos(r)]
    C = [[right[k], up[k], -fwd[k], 0.0] for k in range(3)] + [[0.0, 0.0, 0.0, 1.0]]
    rx, ry, rz = [d * math.pi / 180 for d in _cfg3(cfg, "VrHandsPoseRotationOffset", [0.0, 180.0, 0.0])]
    off = _cfg3(cfg, "VrHandsPoseOffsetMeters", [0.0, -0.008, -0.10])
    if family == "touch":
        off = [a + b for a, b in zip(off, _cfg3(cfg, "QuestHandsPoseOffsetMeters", [0.0, 0.0, 0.0]))]
    off = [a + b for a, b in zip(off, _cfg3(cfg, "VrHandsLeftPoseOffsetMeters", [0.0, 0.0, 0.0]))]
    cx, sx, cy, sy, cz, sz = math.cos(rx), math.sin(rx), math.cos(ry), math.sin(ry), math.cos(rz), math.sin(rz)
    L = [[cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx, off[0] * upm],
         [sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx, off[1] * upm],
         [-sy, cy * sx, cy * cx, off[2] * upm], [0.0, 0.0, 0.0, 1.0]]
    k = model_scale * upm
    S = [[k, 0, 0, 0], [0, k, 0, 0], [0, 0, k, 0], [0, 0, 0, 1]]
    W = _m4mul(_m4mul(C, L), S)
    return [v for row in W for v in row]


def controller_family(game):
    try:
        log = open(os.path.join(game, "bmvr_log.txt"), encoding="utf-8", errors="replace").read()
    except OSError:
        return ""
    m = re.findall(r"family=(\w+) aimPose", log)
    return m[-1] if m else ""


HEADER = (
    "# Finger pose edits for the VR mod, written by tools/hand_pose_editor (src/vr_pose_edit.h).\n"
    "# <model key> <slot> <bone> <rx> <ry> <rz>   degrees about the joint's own axes\n"
    "# key: v_<name> (any file of that name) or v_<name>@<checksum> (one exact model file)\n"
    "# slots: grip support mag bolt pin_hold pin_pulled\n"
    "# <prop> hold|point|flat <bone> <rx> <ry> <rz>   hand on a handle / finger at a button / flat hand, left hand's values\n"
    "# <prop> hold hand move <fwd> <side> <palm> / turn <tilt> <roll> <spin>  the hand's place on the handle, cm / degrees\n"
    "# <model key> scale <factor>               held grenade size, 0.5 .. 2\n"
    "# <model key> mag move <fwd> <side> <out>  held magazine moved, cm along the hand\n"
    "# <model key> mag turn <tilt> <roll> <spin>  held magazine turned round its centre, degrees\n"
    "# <model key> <slot> controller move <fwd> <left> <up> / turn <pitch> <yaw> <roll>  controller vs the hand\n"
    "# flare <scale|tilt|side_tilt|grip|forward|up|left|finger_curl|index_curl|thumb_curl|thumb_swing> <value>  carried flare in the fist\n"
)

# The carried flare in the fist (src/vr_carry.cpp FlareHandPose, the FLARE IN HAND rows bmvr::g_CarryFlare*):
# (file name, config.txt key, code default, min, max, step, label). Defaults as src/bmvr_flags.cpp.
FLARE_ROWS = [
    ("scale", "CarryFlareScale", 0.80, 0.30, 1.50, 0.01, "Size"),
    ("tilt", "CarryFlareTilt", 55.0, -30.0, 90.0, 0.5, "Tilt up from the hand's forward (deg)"),
    ("side_tilt", "CarryFlareSideTilt", 0.0, -90.0, 90.0, 0.5, "Tilt sideways (deg; + = top to the left)"),
    ("grip", "CarryFlareGrip", -3.0, -6.0, 6.0, 0.05, "Point held, along the flare (- = bottom)"),
    ("forward", "CarryFlareForward", 1.5, -6.0, 6.0, 0.05, "Forward (units)"),
    ("left", "CarryFlareLeft", -1.0, -6.0, 6.0, 0.05, "Left (units; mirrored in the right hand)"),
    ("up", "CarryFlareUp", 0.0, -6.0, 6.0, 0.05, "Up (units)"),
    ("finger_curl", "CarryFlareFingerCurl", 0.10, -0.5, 1.0, 0.01, "Middle, ring, pinky curl (- bends them back)"),
    ("index_curl", "CarryFlareIndexCurl", 0.10, -0.5, 1.0, 0.01, "Index finger curl (- bends it back)"),
    ("thumb_curl", "CarryFlareThumbCurl", 0.0, -0.5, 1.0, 0.01, "Thumb curl (- bends it back)"),
    ("thumb_swing", "CarryFlareThumbSwing", 5.0, -60.0, 60.0, 0.5, "Thumb in toward the palm (deg)"),
]
FLARE_MDL = "models/props_junk/flare"


def read_edits(path):
    out = {}
    try:
        lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    except OSError:
        return out
    for ln in lines:
        if not ln.strip() or ln.lstrip().startswith("#"):
            continue
        p = ln.split()
        if len(p) == 3 and p[0].lower() == "flare":
            try:
                out.setdefault("_flare", {})[p[1].lower()] = float(p[2])
            except ValueError:
                pass
            continue
        if len(p) == 3 and p[1].lower() == "scale":
            try:
                out.setdefault(p[0].lower(), {})["_scale"] = float(p[2])
            except ValueError:
                pass
            continue
        if len(p) == 7 and p[2].lower() == "controller" and p[3].lower() in ("move", "turn"):
            try:
                out.setdefault(p[0].lower(), {}).setdefault("_ctl", {}).setdefault(p[1].lower(), {})[p[3].lower()] = [
                    float(x) for x in p[4:7]]
            except ValueError:
                pass
            continue
        if len(p) == 7 and p[1].lower() == "hold" and p[2].lower() == "hand" and p[3].lower() in ("move", "turn"):
            try:
                out.setdefault(p[0].lower(), {}).setdefault("_hold", {})[p[3].lower()] = [float(x) for x in p[4:7]]
            except ValueError:
                pass
            continue
        if len(p) == 6 and p[1].lower() == "mag" and p[2].lower() in ("move", "turn"):
            try:
                out.setdefault(p[0].lower(), {}).setdefault("_mag", {})[p[2].lower()] = [float(x) for x in p[3:6]]
            except ValueError:
                pass
            continue
        if len(p) < 6:
            continue
        try:
            r = [float(x) for x in p[3:6]]
        except ValueError:
            continue
        out.setdefault(p[0].lower(), {}).setdefault(p[1].lower(), {})[p[2]] = r
    return out


def write_edits(path, edits):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(HEADER)
        names = [r[0] for r in FLARE_ROWS]
        for name, v in sorted(edits.get("_flare", {}).items(), key=lambda kv: names.index(kv[0]) if kv[0] in names else 99):
            f.write("flare %s %g\n" % (name, round(v, 3)))
        for key in sorted(k for k in edits if not k.startswith("_")):
            sc = edits[key].get("_scale")
            if sc and abs(sc - 1.0) > 1e-3:
                f.write("%s scale %g\n" % (key, round(sc, 3)))
            for slot in SLOTS:
                for word in ("move", "turn"):
                    v = edits[key].get("_ctl", {}).get(slot, {}).get(word)
                    if v and any(abs(x) > 1e-3 for x in v):
                        f.write("%s %s controller %s %g %g %g\n" % (key, slot, word, round(v[0], 2), round(v[1], 2),
                                                                     round(v[2], 2)))
            for word in ("move", "turn"):
                v = edits[key].get("_mag", {}).get(word)
                if v and any(abs(x) > 1e-3 for x in v):
                    f.write("%s mag %s %g %g %g\n" % (key, word, round(v[0], 2), round(v[1], 2), round(v[2], 2)))
            for word in ("move", "turn"):
                v = edits[key].get("_hold", {}).get(word)
                if v and any(abs(x) > 1e-3 for x in v):
                    f.write("%s hold hand %s %g %g %g\n" % (key, word, round(v[0], 2), round(v[1], 2), round(v[2], 2)))
            for slot in SLOTS:
                for bone, r in sorted(edits[key].get(slot, {}).items()):
                    if any(abs(v) > 1e-3 for v in r):
                        f.write("%s %s %s %g %g %g\n" % (key, slot, bone, round(r[0], 2), round(r[1], 2), round(r[2], 2)))
    os.replace(tmp, path)


# ---------------------------------------------------------------- server



# ---------------------------------------------------------------- server

class App:
    def __init__(self, game, poses=None):
        self.game = game
        self.poses_path = poses or os.path.join(game, "VR", "hand_poses.txt")
        self.sources = {s.id: s for s in find_sources(game)}
        self.cache = {}
        self.tex_cache = {}
        self.lock = threading.Lock()
        self.tables = props.Tables(POSE_HEADER_DIRS)
        # Handles and buttons come from any game folder: Black Mesa's own first, then Blue Shift, the engine's and add-ons.
        hl2 = Source("hl2", "Half-Life 2 base files", "bms", _vpks(os.path.join(game, "hl2")), [os.path.join(game, "hl2")])
        order = [self.sources[k] for k in ("bms", "bshift") if k in self.sources] + [hl2]
        order += [s for s in self.sources.values() if s not in order]
        self.prop_sources = {s.id: s for s in order}
        for s in order:
            if hl2 not in s.base and s is not hl2:
                s.base = s.base + [hl2]
        self.prop_paths = {}   # file name -> (source, path)
        for s in order:
            for v in s.vpks:
                for n in v.names():
                    if n.endswith(".mdl") and n.startswith("models/"):
                        self.prop_paths.setdefault(n.rsplit("/", 1)[1], (s, n))
        self.catalog = {}
        for pid, group, label, model in props.catalog(self.tables):
            hit = self.prop_source(model)
            if hit:
                self.catalog[pid] = {"id": pid, "group": group, "label": label, "src": hit[0].id, "path": hit[1]}

    def prop_source(self, model):
        if "/" not in model:
            return self.prop_paths.get(model.lower())
        for s in self.prop_sources.values():
            if any(model.lower() in v.ents for v in s.vpks):
                return s, model.lower()
        return None

    def props_json(self):
        groups = []
        for p in self.catalog.values():
            g = next((x for x in groups if x["label"] == p["group"]), None)
            if not g:
                g = {"label": p["group"], "items": []}
                groups.append(g)
            g["items"].append({"id": p["id"], "label": p["label"]})
        return {"groups": groups}

    def built_glove(self, variant):
        sid = "bms" if "bms" in self.sources else next(iter(self.sources))
        key = ("glove", sid, variant)
        if key not in self.cache:
            src, mdl = self.model(sid, "v_glock")
            g = build_glove(src, mdl, variant, read_vr_config(self.game), controller_family(self.game))
            g["src"] = sid
            self.cache[key] = g
        return self.cache[key]

    def prop_json(self, pid, variant):
        p = self.catalog[pid]
        name = "prop:" + p["path"]
        src, mdl = self.model(p["src"], name)
        base = p["path"][:-4]
        cfg = read_vr_config(self.game)
        values = self.tables.values(cfg)
        grips = self.tables.grips(os.path.join(self.game, "VR", "lever_grip.txt"))
        mesh, holds = props.holds(self.tables, pid, mdl, load_mesh(mdl, src.read(base + ".vvd"), src.read(base + ".dx90.vtx")),
                                  values, grips)
        try:
            size = min(2.0, max(0.2, float(cfg.get("VrHandsModelScale", 0.85))))
        except ValueError:
            size = 0.85
        return {"id": pid, "label": p["label"], "file": p["path"], "src": p["src"], "name": name, "mesh": mesh,
                "textures": [t for t, _ in model_textures(mdl)], "holds": holds, "values": values,
                "glove": self.built_glove(variant), "gloveScale": size * KUNITS_PER_METER}

    def model(self, sid, name):
        key = (sid, name.lower())
        with self.lock:
            if key not in self.cache:
                src = self.sources.get(sid) or self.prop_sources[sid]
                base = name.lower()[5:-4] if name.lower().startswith("prop:") else \
                    FLARE_MDL if name.lower() == "flare" else "models/weapons/%s" % name.lower()
                mdl = M.Model(base + ".mdl", src.read(base + ".mdl"))
                self.cache[key] = (src, mdl)
            return self.cache[key]

    def sources_json(self):
        out = []
        for s in self.sources.values():
            have = set(s.models())
            weapons = [{"model": m, "label": label if m == stock else "%s (%s)" % (label, m[len(stock) + 1:]),
                        "slots": [{"slot": a, "label": b} for a, b in slots]}
                       for stock, label, slots in WEAPONS for m in sorted(x for x in have if weapon_key(x) == stock)]
            out.append({"id": s.id, "label": s.label, "game": s.game, "weapons": weapons})
        return {"sources": out, "posesFile": self.poses_path}

    def clip(self, src, mdl, name, slot):
        """(baked pose, part bone or None) of an off-hand clip slot, None when the mod has none for this model."""
        if slot in ("grip", "support"):
            return None
        key = weapon_key(name)
        d = CLIP_POSES.get((src.game, key)) or CLIP_POSES.get(("bms", key)) or {}
        pose = d.get(slot)
        if not pose:
            return None
        bone = PART_BONE.get((src.game, key, slot), pose["bone"])
        if bone.lower() not in mdl.bone_index or "l_wrist" not in mdl.bone_index:
            return None
        return pose, bone

    def model_json(self, sid, name):
        src, mdl = self.model(sid, name)
        name = name.lower()
        base = "models/weapons/%s" % name
        try:
            mesh = load_mesh(mdl, src.read(base + ".vvd"), src.read(base + ".dx90.vtx"))
            err = None
        except (KeyError, struct.error, IndexError) as e:
            mesh, err = [], str(e)
        kind = bone_sets(mdl)
        slots = {}
        w = weapon_for(name)
        for slot, label in (w[2] if w else [("grip", "Hand on the handle")]):
            c = self.clip(src, mdl, name, slot)
            part = sorted(descendants(mdl, mdl.bone(c[1]))) if c and slot in PART_ONLY else None
            slots[slot] = {"label": label, "seq": idle_seq(mdl), "cycle": 0.0, "part": part,
                           "baked": bool(c), "side": "R" if slot == "grip" else "L"}
        checksum = struct.unpack_from("<I", mdl.d, 8)[0]
        return {
            "name": name, "label": w[1] if w else name, "checksum": "%08x" % checksum,
            "bones": [{"name": b["name"], "parent": b["parent"], "kind": kind[k],
                       "poseToBone": [v for row in b["poseToBone"] for v in row]} for k, b in enumerate(mdl.bones)],
            "slots": slots, "textures": [t for t, _ in model_textures(mdl)],
            "bodyparts": mesh, "meshError": err,
        }

    def pose_json(self, sid, name, slot):
        """Bone matrices as the mod shows a slot: the gun at its idle pose; for an off-hand clip slot the left hand's
        fingers in the mod's baked pose, and the held part placed in that hand (or the hand placed on the slide /
        handle / pin)."""
        src, mdl = self.model(sid, name)
        name = name.lower()
        P = [[list(r) for r in m] for m in mdl.pose(idle_seq(mdl), 0.0)]
        c = self.clip(src, mdl, name, slot)
        self.place = None
        if c:
            pose, bone = c
            self.apply_clip(src, mdl, name, slot, P, pose, bone)
        out = {"bones": [[v for row in m for v in row] for m in P], "place": self.place}
        out["ghost"] = self.ghost(src, mdl, name, slot)
        return out

    def ghost(self, src, mdl, name, slot):
        """Where the controller sits relative to this slot's wrist bone, from VR/hand_frames.txt (written by the mod
        in play), or None."""
        frames = read_frames(os.path.join(self.game, "VR", "hand_frames.txt"))
        right = slot == "grip"
        exact = "%s@%08x" % (name, struct.unpack_from("<I", mdl.d, 8)[0])
        f = frames["frames"].get((exact, slot))
        how = "this model"
        if not f:
            for (k, sl), v in frames["frames"].items():
                if sl == slot and k.split("@")[0] == name:
                    f, how = v, "another %s file" % name
                    break
        if not f and not right and slot != "support":
            f, how = frames["frames"].get(("left_glove@" + src.game, "mag")) or frames["frames"].get(
                ("left_glove@" + src.game, "bolt")), "the glove on other weapons"
        if not f and not right and slot != "support":
            f, how = _left_glove_touch(), "estimate (Touch glove; play once to record it)"
        bone = "R_Wrist" if right else "L_Wrist"
        if not f or bone.lower() not in mdl.bone_index:
            return None
        ctl = self.controllers_json()["reported"].get("right" if right else "left")
        return {"wrist": mdl.bone(bone), "X": f["X"], "perMeter": f["perMeter"], "from": how,
                "hand": "right" if right else "left", "controller": ctl}

    def apply_clip(self, src, mdl, name, slot, P, pose, bone):
        obj = list(pose["object"])
        fing = pose["fingers"]
        key = weapon_key(name)
        if src.game == "bms" and key == "v_glock" and slot == "mag":
            obj = _glock_tuned(obj, fing)
            fing = _curl_thumb(fing, GLOCK_THUMB_BASE, GLOCK_THUMB_TIP)
        wi, oi = mdl.bone("L_Wrist"), mdl.bone(bone)
        old = [m for m in P]
        if slot in PART_ONLY:
            # The part goes into the hand: part = wrist * (wrist -> part); its child bones ride along.
            wrist = old[wi]
            new_obj = _mat_mul(wrist, _rows(obj))
            centre, raise_cm = MAG_DEF.get((src.game, key), (None, 0.0))
            raise_m = [0.0, 0.0, 0.0]
            if raise_cm:
                # WeaponDef::handRaiseCm: towards the magazine's top (its axis that points up the gun when seated).
                seat = old[oi]
                j = max(range(3), key=lambda k: abs(seat[2][k]))
                sign = 1.0 if seat[2][j] >= 0 else -1.0
                ax = [new_obj[r][j] for r in range(3)]
                ln = math.sqrt(sum(x * x for x in ax)) or 1.0
                d = raise_cm * UNITS_PER_CM / VM_UNIT * sign / ln
                for r in range(3):
                    new_obj[r][3] += ax[r] * d
                    raise_m[r] = ax[r] * d
            if centre:
                # Data for the page's magazine move / turn (PoseEdit::MagPlace): centre and raise in the wrist frame.
                wi_inv = _mat_inv(wrist)
                cm = [sum(new_obj[r][k] * centre[k] for k in range(3)) + new_obj[r][3] for r in range(3)]
                self.place = {"wrist": wi, "frame": hand_frame(pose["fingers"]),
                              "centre": [sum(wi_inv[r][k] * cm[k] for k in range(3)) + wi_inv[r][3] for r in range(3)],
                              "raise": [sum(wi_inv[r][k] * raise_m[k] for k in range(3)) for r in range(3)],
                              "cmToUnits": UNITS_PER_CM / VM_UNIT}
            delta = _mat_mul(new_obj, _mat_inv(old[oi]))
            for k in descendants(mdl, oi):
                P[k] = _mat_mul(delta, old[k])
        else:
            # The hand goes onto the part: wrist = part * inverse(wrist -> part).
            wrist = _mat_mul(old[oi], _mat_inv(_rows(obj)))
            P[wi] = wrist
        names = ["L_Thumb", "L_Index", "L_Middle", "L_Ring", "L_Pinky"]
        olds = {}
        for f in range(5):
            for seg in range(3):
                n = "%s%d" % (names[f], seg + 1)
                if n.lower() in mdl.bone_index:
                    k = mdl.bone(n)
                    olds[k] = old[k]
                    P[k] = _mat_mul(P[wi], _rows(fing[f * 3 + seg]))
        # Other bones under the left hand (fingertip nubs, extra rig bones) follow their nearest moved parent.
        kind = bone_sets(mdl)
        for k, b in enumerate(mdl.bones):
            if kind[k] != "L" or k == wi or k in olds:
                continue
            q = b["parent"]
            while q >= 0 and q != wi and q not in olds:
                q = mdl.bones[q]["parent"]
            if q >= 0:
                P[k] = _mat_mul(_mat_mul(P[q], _mat_inv(old[q])), old[k])

    def controllers_json(self):
        """Render model folders the page can pick for the ghost: the ones the mod reported first, then the
        SteamVR ones found next to the game."""
        frames = read_frames(os.path.join(self.game, "VR", "hand_frames.txt"))
        found = []
        common = os.path.dirname(os.path.normpath(self.game))
        for root in (os.path.join(common, "SteamVR", "resources", "rendermodels"),
                     os.path.join(common, "SteamVR", "drivers")):
            for j in glob.glob(os.path.join(root, "**", "*.json"), recursive=True)[:4000]:
                d = os.path.dirname(j)
                if os.path.basename(j)[:-5] == os.path.basename(d) and "controller" in os.path.basename(d).lower():
                    found.append(d)
        rep = dict(frames["controllers"])
        wmr = wmr_controllers()
        found += list(wmr)
        if wmr and wmr_runtime_active():
            # Windows Mixed Reality: the headset's own controllers, whatever the mod's panel picked.
            for d, hand in wmr.items():
                old = rep.get(hand) or {"pose": "grip_aim" if hand == "left" else "aim", "roll": 0.0}
                rep[hand] = dict(old, dir=d)
        if not rep or len(rep) < 2:
            # No frames file yet: the models the mod loaded last time (bmvr_log.txt).
            try:
                log = open(os.path.join(self.game, "bmvr_log.txt"), encoding="utf-8", errors="replace").read()
            except OSError:
                log = ""
            aim = re.findall(r"family=(\w+) aimPose=(\d)", log)
            aim_pose = bool(aim) and aim[-1][1] == "1"
            for hand in ("left", "right"):
                m = re.findall(r"Controller model %s: (.+?), \d+ triangles" % hand, log)
                if m and os.path.isdir(m[-1]):
                    pose = ("grip_aim" if hand == "left" else "aim") if aim_pose else "grip"
                    rep[hand] = {"pose": pose, "roll": 0.0, "dir": m[-1]}
        found = sorted(set(found) | {c["dir"] for c in rep.values()})
        # Left / right pairs for the page's list.
        pairs = {}
        for d in found:
            b = os.path.basename(os.path.normpath(d))
            if d in wmr:
                key, hand, label = "wmr", wmr[d], "Windows Mixed Reality (Reverb G2 etc.)"
            else:
                m = re.match(r"(.*?)_?(left|right)$", b, re.I)
                key, hand = (m.group(1), m.group(2).lower()) if m else (b, None)
                label = key.replace("_", " ")
            pr = pairs.setdefault(key, {"label": label})
            for h in ([hand] if hand else ["left", "right"]):
                pr.setdefault(h, d)
        return {"reported": rep, "found": found, "pairs": [dict(v, key=k) for k, v in sorted(pairs.items())]}

    def controller(self, d):
        if d not in set(self.controllers_json()["found"]):
            raise ValueError("unknown controller folder")
        key = ("ctl", d)
        with self.lock:
            if key not in self.cache:
                self.cache[key] = controller_model(d)
            return self.cache[key]

    def flare_values(self):
        """The flare rows as the game uses them: hand_poses.txt, else the player's config.txt, else the code default."""
        vals = {r[0]: r[2] for r in FLARE_ROWS}
        try:
            for ln in open(os.path.join(self.game, "VR", "config.txt"), encoding="utf-8", errors="replace"):
                k, _, v = ln.strip().partition("=")
                for r in FLARE_ROWS:
                    if k.strip() == r[1]:
                        try:
                            vals[r[0]] = float(v)
                        except ValueError:
                            pass
        except OSError:
            pass
        cfg_index = "CarryFlareIndexCurl" in read_vr_config(self.game)
        if not cfg_index:
            vals["index_curl"] = vals["finger_curl"]
        f = read_edits(self.poses_path).get("_flare", {})
        vals.update(f)
        if "finger_curl" in f and "index_curl" not in f:
            vals["index_curl"] = f["finger_curl"]   # saved before the index had its own row, as the mod reads it
        return vals

    def flare_glove(self, variant):
        """The game's dump if it is there (exact), else the glove built here from v_glock."""
        dump = read_glove(os.path.join(self.game, "VR", "hand_glove.txt"))
        if dump:
            dump["built"] = False
            return dump
        g = dict(self.built_glove(variant))
        g["world"] = glove_world(read_vr_config(self.game), controller_family(self.game))
        return g

    def flare_json(self, sid, variant="hev"):
        """Flare page: the flare model (bind pose, model units), the left glove as the mod drew it holding a flare
        (VR/hand_glove.txt, written in play), the rows and their values."""
        src, mdl = self.model(sid, "flare")
        try:
            mesh = load_mesh(mdl, src.read(FLARE_MDL + ".vvd"), src.read(FLARE_MDL + ".dx90.vtx"))
            err = None
        except (KeyError, struct.error, IndexError) as e:
            mesh, err = [], str(e)
        return {"flare": {"bodyparts": mesh, "meshError": err, "textures": [t for t, _ in model_textures(mdl)]},
                "glove": self.flare_glove(variant),
                "gloveTex": os.path.isfile(os.path.join(self.game, "VR", "hand_glove.bmp")),
                "ghost": self.controllers_json()["reported"].get("left"),
                "rows": [{"name": r[0], "def": r[2], "min": r[3], "max": r[4], "step": r[5], "label": r[6]}
                         for r in FLARE_ROWS],
                "values": self.flare_values()}

    def texture(self, sid, name, i):
        """(headers, bytes) of a model texture's base map, or None."""
        key = (sid, name.lower(), i)
        if key in self.tex_cache:
            return self.tex_cache[key]
        src, mdl = self.model(sid, name)
        res = None
        texs = model_textures(mdl)
        if 0 <= i < len(texs):
            tname, cds = texs[i]
            text, _path = find_material(src, tname, cds)
            if text:
                basetex, alphatest, translucent = vmt_info(src, text)
                if basetex:
                    try:
                        img = vtf_image(src.read("materials/%s.vtf" % basetex))
                    except (KeyError, struct.error, IndexError):
                        img = None
                    if img:
                        kind, w, h, data = img
                        res = ({"X-Kind": kind, "X-Width": str(w), "X-Height": str(h),
                                "X-Alpha": "test" if alphatest else ("blend" if translucent else "none")}, data)
        with self.lock:
            self.tex_cache[key] = res
        return res


def make_handler(app):
    class H(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def send(self, code, body, ctype="application/json", headers=None):
            data = body if isinstance(body, bytes) else json.dumps(body).encode()
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            for k, v in (headers or {}).items():
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            u = urlparse(self.path)
            q = {k: v[0] for k, v in parse_qs(u.query).items()}
            try:
                if u.path in ("/", "/index.html"):
                    page = open(os.path.join(HERE, "index.html"), "rb").read()
                    if os.path.isfile(os.path.join(VENDOR, "three.module.js")):
                        page = page.replace(b"https://cdn.jsdelivr.net/npm/three@0.160.0/build/three.module.js",
                                            b"/vendor/three.module.js")
                        page = page.replace(b"https://cdn.jsdelivr.net/npm/three@0.160.0/examples/jsm/",
                                            b"/vendor/jsm/")
                    self.send(200, page, "text/html; charset=utf-8")
                elif u.path.startswith("/vendor/"):
                    rel = os.path.normpath(u.path[len("/vendor/"):]).replace("\\", "/")
                    full = os.path.join(VENDOR, rel)
                    if rel.startswith("..") or not rel.endswith(".js") or not os.path.isfile(full):
                        self.send(404, {"error": "not found"})
                    else:
                        self.send(200, open(full, "rb").read(), "text/javascript; charset=utf-8")
                elif u.path == "/api/sources":
                    self.send(200, app.sources_json())
                elif u.path == "/api/model":
                    self.send(200, app.model_json(q["src"], q["name"]))
                elif u.path == "/api/pose":
                    self.send(200, app.pose_json(q["src"], q["name"], q["slot"]))
                elif u.path == "/api/texture":
                    t = app.texture(q["src"], q["name"], int(q["i"]))
                    if t:
                        self.send(200, t[1], "application/octet-stream", t[0])
                    else:
                        self.send(404, {"error": "no texture"})
                elif u.path == "/api/controllers":
                    self.send(200, app.controllers_json())
                elif u.path == "/api/controller":
                    self.send(200, app.controller(q["dir"]))
                elif u.path == "/api/controller_tex":
                    m = app.controller(q["dir"])
                    if m.get("texture"):
                        self.send(200, open(m["texture"], "rb").read(), "image/png")
                    else:
                        self.send(404, {"error": "no texture"})
                elif u.path == "/prop_math.js":
                    self.send(200, open(os.path.join(HERE, "prop_math.js"), "rb").read(), "text/javascript; charset=utf-8")
                elif u.path == "/api/props":
                    self.send(200, app.props_json())
                elif u.path == "/api/prop":
                    self.send(200, app.prop_json(q["id"], q.get("glove", "hev")))
                elif u.path == "/api/flare":
                    self.send(200, app.flare_json(q["src"], q.get("glove", "hev")))
                elif u.path == "/api/glove_tex":
                    p = os.path.join(app.game, "VR", "hand_glove.bmp")
                    if os.path.isfile(p):
                        self.send(200, open(p, "rb").read(), "image/bmp")
                    else:
                        self.send(404, {"error": "no glove texture"})
                elif u.path == "/api/edits":
                    self.send(200, read_edits(app.poses_path))
                else:
                    self.send(404, {"error": "not found"})
            except Exception as e:  # noqa: BLE001 - report to the page
                self.send(500, {"error": "%s: %s" % (type(e).__name__, e)})

        def do_POST(self):
            u = urlparse(self.path)
            try:
                n = int(self.headers.get("Content-Length", 0))
                body = json.loads(self.rfile.read(n) or b"{}")
                if u.path == "/api/save_flare":
                    rows = {r[0]: r for r in FLARE_ROWS}
                    vals = {}
                    for k, v in body.get("values", {}).items():
                        r = rows.get(k)
                        if not r:
                            raise ValueError("bad flare row")
                        vals[k] = min(r[4], max(r[3], float(v)))
                    with app.lock:
                        edits = read_edits(app.poses_path)
                        edits["_flare"] = vals
                        write_edits(app.poses_path, edits)
                    self.send(200, {"ok": True, "file": app.poses_path})
                elif u.path == "/api/save":
                    key, slot = body["key"].lower(), body["slot"].lower()
                    if slot not in SLOTS or not re.match(r"^[\w.\-]+(@[0-9a-f]{8})?$", key):
                        raise ValueError("bad key or slot")
                    with app.lock:
                        edits = read_edits(app.poses_path)
                        joints = {b: [float(x) for x in r] for b, r in body.get("joints", {}).items()}
                        edits.setdefault(key, {})[slot] = joints
                        if body.get("ctl") is not None:
                            edits[key].setdefault("_ctl", {})[slot] = {w: [float(x) for x in body["ctl"].get(w, [0, 0, 0])]
                                                                      for w in ("move", "turn")}
                        if body.get("mag") is not None:
                            edits[key]["_mag"] = {w: [float(x) for x in body["mag"].get(w, [0, 0, 0])]
                                                  for w in ("move", "turn")}
                        if body.get("hold") is not None and slot == "hold":
                            edits[key]["_hold"] = {w: [float(x) for x in body["hold"].get(w, [0, 0, 0])]
                                                   for w in ("move", "turn")}
                        if body.get("scale") is not None:
                            # Grenade size: always for this exact file, so each game keeps its own.
                            skey = body.get("scaleKey", key).lower()
                            if not re.match(r"^[\w.\-]+@[0-9a-f]{8}$", skey):
                                raise ValueError("bad scale key")
                            edits.setdefault(skey, {})["_scale"] = min(2.0, max(0.5, float(body["scale"])))
                        write_edits(app.poses_path, edits)
                    self.send(200, {"ok": True, "file": app.poses_path})
                else:
                    self.send(404, {"error": "not found"})
            except Exception as e:  # noqa: BLE001
                self.send(500, {"error": "%s: %s" % (type(e).__name__, e)})

    return H


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", help="Black Mesa install folder (with bms.exe)")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--no-browser", action="store_true")
    ap.add_argument("--poses", help="edits file (default <game>/VR/hand_poses.txt)")
    a = ap.parse_args()
    game = a.game or find_game() or ask_game_folder()
    if not game or not os.path.isdir(os.path.join(game, "bms")):
        msg = "Black Mesa not found: pass --game \"<...>/steamapps/common/Black Mesa\""
        if FROZEN:
            input(msg + "\nPress Enter to close.")
        sys.exit(msg)
    print("BMVR Hand Pose Editor")
    print("Game: %s  (scanning models...)" % game)
    app = App(game, a.poses)
    for s in app.sources.values():
        print("  %-40s %d viewmodels" % (s.label, len(s.models())))
    print("Edits file: %s" % app.poses_path)
    srv = None
    for port in range(a.port, a.port + 20):
        try:
            srv = ThreadingHTTPServer(("127.0.0.1", port), make_handler(app))
            break
        except OSError:
            continue
    if not srv:
        sys.exit("No free port from %d" % a.port)
    url = "http://127.0.0.1:%d/" % srv.server_address[1]
    print("Editor: %s" % url)
    print("Keep this window open while you edit; close it to quit.")
    if not a.no_browser:
        threading.Timer(0.3, lambda: open_window(url)).start()
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()

