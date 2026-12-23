"""Handles, valves and buttons for the hand pose editor: what the mod can hold or press, where the hand goes on it, and
the model posed as the game draws it.

The tables are read out of the mod's own source (src/vr_valves.cpp, src/vr_button_models.h, src/bmvr_flags.cpp,
bundled into the exe), so the editor places the hand by the same numbers as the game. All points and directions are in
the prop entity's frame: x forward, y left, z up, game units.
"""
import math
import os
import re
import struct

# What the player calls it, and where someone stands to use it (direction from the handle to the player; the mod does
# not need it, it only picks a sensible first view and hand direction here).
LEVERS = {
    "faf_lever_handle": ("Power / lift switch", (1, 0, 0)),
    "jumpplatform_lever": ("Xen jump platform lever (developer row)", (1, 0, 0)),
    "panel_leverhandle001a": ("Breaker handle", (1, 0, 0)),
    "prison_throwswitchlever001": ("Throw switch", (1, 0, 0)),
    "c1a2c_fridgelever_lever": ("Freezer lever", (0, -1, 0)),
    "turntable_crank": ("Turntable crank", (1, 0, 0)),
}
DOORS = {
    "door01_left": "Office door handle",
    "rust_heavy_door_001a": "Rusty heavy door handle",
    "bs_metaldoor01": "Blue Shift metal door handle",
    "bs_metaldoor01_pull": "Blue Shift metal door, push bar and pull handle",
    "oc_door": "Fire exit door push bar",
    "door_locked_01": "Fixed door knob",
}
WHEELS = {
    "bms_valvewheel": "Valve wheel",
    "bs_pipe_valvewheel_big": "Big pipe valve (Blue Shift)",
    "metal_pipe_001b_valve_handle": "Gas pipe valve (Azure Sheep)",
    "blast_door_switch_button": "Dial knob",
}
BUTTONS = {
    "soda_machine_button": "Vending machine button", "shutterswitch01": "Shutter wall switch",
    "c1a4_powerconsole_button": "Red emergency stop", "lift_button": "Lift call post", "microwave01": "Microwave",
    "desk_console2_wgh": "Big red desk button", "wgh_firebutton": "Fire box button", "hev_controlpanel": "HEV cabinet knob",
    "desk_console3": "Desk console stop", "bs_desk_console1": "Blue Shift desk button",
    "oar_launch_console": "Rocket launch button", "pu_gargkill_console_v2": "Gargantua discharge button",
    "qe_auxconsole": "Laser fire button", "qe_dissection_control": "Surgery machine button",
    "qe_teslaconsole": "Tesla discharge button", "st_drain_bottomconsole": "Hatch release button",
    "bs_xen_survey_modbox_door_button": "Xen survey box button", "fnahc_button": "Hazard Course door button",
}
# Not in a table: (key, slot, label, model path, half size of the touched spot or None = the model's front middle)
OTHERS = [
    ("any_button", "point", "Every other small button", "models/props_blackmesa/shutterswitch01.mdl"),
    ("any_flat", "flat", "Every other big button", "models/props_blastpit/c1a4_powerconsole_button.mdl"),
    ("health_charger", "flat", "Health charger", "models/props_blackmesa/health_charger.mdl"),
    ("suit_charger", "flat", "HEV suit charger", "models/props_blackmesa/hev_charger.mdl"),
    ("vent", "flat", "Vent cover / glass to smash", "models/props_vents/hr_vents_grille01.mdl"),
]
GRIP_FIELDS = ["out", "toward", "along", "roll", "tilt", "curl", "thumb", "thumbSwing", "barOut", "barAcross", "barTilt", "barTurn"]
GRIP_DEFAULT = [0.0, 0.0, 0.0, 0.0, 0.0, -1.0, -1.0, 0.0, 0.0, 0.0, 0.0, 0.0]


def _strip(text):
    return re.sub(r"//[^\n]*", "", text)


def _num(tok):
    tok = tok.strip()
    if tok in ("true", "false"):
        return tok == "true"
    if tok.startswith('"'):
        return tok.strip('"')
    try:
        return float(tok.rstrip("f"))
    except ValueError:
        return tok


def _rows(text, name):
    """Rows of a C++ aggregate table, nested braces flattened."""
    m = re.search(r"\b%s\[\]\s*=\s*\{" % name, text)
    if not m:
        raise ValueError("table %s not found in the mod source" % name)
    rows, depth, start = [], 1, None
    for i in range(m.end(), len(text)):
        c = text[i]
        if c == "{":
            depth += 1
            if depth == 2:
                start = i + 1
        elif c == "}":
            if depth == 2:
                body = text[start:i].replace("{", " ").replace("}", " ")
                rows.append([_num(t) for t in re.findall(r'"[^"]*"|[^,\s][^,]*', body)])
            depth -= 1
            if depth == 0:
                break
    return rows


def _key(name):
    return name[:-4].lower() if name.lower().endswith(".mdl") else name.lower()


class Tables:
    def __init__(self, dirs):
        def src(name):
            for d in dirs:
                p = os.path.join(d, name)
                if os.path.isfile(p):
                    return open(p, encoding="utf-8", errors="replace").read()
            raise FileNotFoundError(name)
        valves = _strip(src("vr_valves.cpp"))
        self.levers = _rows(valves, "kLeverModels")
        self.doors = _rows(valves, "kDoorModels")
        self.wheels = _rows(valves, "kWheelModels")
        self.buttons = _rows(_strip(src("vr_button_models.h")), "kModels")
        self.stick_in = float(re.search(r"kStickGripIn\s*=\s*([\d.]+)f", valves).group(1))
        tram_h, tram = _strip(src("vr_tram.h")), _strip(src("vr_tram.cpp"))
        self.tram_pivot = [float(x.rstrip("f")) for x in re.search(r"kPivot\(([^)]*)\)", tram_h).group(1).replace(" ", "").split(",")]
        self.tram_arm = float(re.search(r"kArm\s*=\s*([\d.]+)f", tram).group(1))
        self.tram_rest = float(re.search(r"kRestDeg\s*=\s*([\d.]+)f", tram).group(1))
        gun = _strip(src("vr_mounted_gun.cpp"))
        row = re.search(r'"props_marines/50cal\.mdl"(.*?)\},', gun, re.S).group(1)
        self.gun = [[float(x.rstrip("f")) for x in v.replace(" ", "").split(",")] for v in re.findall(r"Vector\(([^)]*)\)", row)]
        # Built-in grip tunings (lever_tune::Builtin).
        self.builtin = {}
        body = valves[valves.index("Grip Builtin(const char* name)"):]
        for cond, vals in re.findall(r"if \(name([^\n]*)\)\s*return Grip\{([^}]*)\};", body):
            g = [float(x.strip().rstrip("f")) for x in vals.split(",")]
            names = re.findall(r'strcmp\(name, "([^"]+)"', cond)
            if "TramLever::kModel" in cond:
                names.append("oar_awesome_tram.mdl")
            for n in names:
                self.builtin[_key(n)] = g + GRIP_DEFAULT[len(g):]
        # Flags: g_<name> = <number>f, and the pointing finger's rows.
        flags = _strip(src("bmvr_flags.cpp"))
        self.flags = {}
        for n, v in re.findall(r"\bg_((?:ValveTune|Button|LadderGrip|XenLever)\w*)\s*=\s*(-?[\d.]+)f", flags):
            self.flags.setdefault(n, float(v))
        rot = re.search(r"g_ButtonFingerRot\[3\]\[3\]\s*=\s*\{(.*?)\};", flags, re.S).group(1)
        r = [float(x.rstrip("f")) for x in re.findall(r"-?[\d.]+f", rot)]
        self.finger_rot = [r[0:3], r[3:6], r[6:9]]

    def values(self, cfg):
        """Flag values with the player's config.txt on top."""
        out = dict(self.flags)
        for n in out:
            for k in (n, n[:-3] if n.endswith("Deg") else n):
                try:
                    out[n] = float(cfg[k])
                except (KeyError, ValueError):
                    pass
        rot = [list(r) for r in self.finger_rot]
        for s, seg in enumerate(("Base", "Mid", "Tip")):
            for a, ax in enumerate(("Bend", "Side", "Twist")):
                try:
                    rot[s][a] = float(cfg["ButtonFinger%s%s" % (seg, ax)])
                except (KeyError, ValueError):
                    pass
        out["ButtonFingerRot"] = rot
        return out

    def grips(self, path):
        """Grip tuning per handle: built in, VR/lever_grip.txt (the panel's rows) on top."""
        out = dict(self.builtin)
        try:
            text = open(path, encoding="utf-8", errors="replace").read()
        except OSError:
            return out
        if "hand frame" not in text:
            return out
        for ln in text.splitlines():
            p = ln.split()
            if len(p) < 9 or p[0].startswith("#"):
                continue
            try:
                v = [float(x) for x in p[1:13]]
            except ValueError:
                continue
            out[_key(p[0])] = v + GRIP_DEFAULT[len(v):]
        return out


def _grip(grips, key):
    return dict(zip(GRIP_FIELDS, grips.get(key, GRIP_DEFAULT)))


def _unit(v):
    ln = math.sqrt(sum(x * x for x in v))
    return [x / ln for x in v] if ln > 1e-9 else [0.0, 0.0, 1.0]


def catalog(t):
    """[(id, group, label, model file or path)]"""
    out = []
    seen = set()
    for r in t.doors:
        k = _key(r[2])
        if k not in seen:
            seen.add(k)
            out.append(("door:" + k, "Doors", DOORS.get(k, k), "models/" + (r[1] if r[1].startswith("props") else "props_blueshift/" + r[1])))
    for r in t.levers:
        k = _key(r[0])
        out.append(("lever:" + k, "Levers", LEVERS.get(k, (k,))[0], r[0]))
    out.append(("tram:oar_awesome_tram", "Levers", "Rail tram lever", "oar_awesome_tram.mdl"))
    out.append(("gun:50cal", "Levers", "Mounted 50 cal handles", "models/props_marines/50cal.mdl"))
    for r in t.wheels:
        k = _key(r[0])
        out.append(("wheel:" + k, "Valves and knobs", WHEELS.get(k, k), r[0]))
    for r in t.buttons:
        k = _key(r[0])
        slam = len(r) > 7 and r[7] is True
        out.append(("button:" + k, "Buttons, flat hand" if slam else "Buttons, finger", BUTTONS.get(k, k), r[0]))
    for k, slot, label, model in OTHERS:
        out.append(("other:" + k, "Buttons, flat hand" if slot == "flat" else "Buttons, finger", label, model))
    return out


# ---------------------------------------------------------------- the model as drawn

def baked_mesh(mdl, mesh, body, near=None):
    """One mesh of a load_mesh() result, posed as the game draws it at rest: its first sequence, or as built for a
    $staticprop. body: model picked in every body part that has more than one. near: (point, radius) keeps only the
    triangles round it. Returns (mesh, bones)."""
    static = bool(mdl.I(152) & 0x10)
    bones = mdl.bind() if static else mdl.pose(0, 0.0)
    skin = []
    for m, b in zip(bones, mdl.bones):
        p = b["poseToBone"]
        skin.append([[sum(m[r][k] * p[k][c] for k in range(3)) + (m[r][3] if c == 3 else 0.0) for c in range(4)] for r in range(3)])
    pos, uv, idx, groups = [], [], [], []
    for bp in mesh:
        models = bp["models"]
        pick = models[body] if len(models) > 1 and body < len(models) else models[0]
        if not pick["pos"]:
            pick = next((x for x in models if x["pos"]), None) if len(models) == 1 else None
        if not pick:
            continue
        base = len(pos) // 3
        P, B, W = pick["pos"], pick["bones"], pick["weights"]
        for v in range(len(P) // 3):
            x, y, z = P[v * 3:v * 3 + 3]
            o, ws = [0.0, 0.0, 0.0], 0.0
            for k in range(3):
                w = W[v * 3 + k]
                if w > 0:
                    s = skin[B[v * 3 + k]]
                    for r in range(3):
                        o[r] += w * (s[r][0] * x + s[r][1] * y + s[r][2] * z + s[r][3])
                    ws += w
            pos += [round(c / ws, 4) for c in o] if ws else [x, y, z]
        uv += pick["uv"]
        for start, count, tex in pick["groups"]:
            s0 = len(idx)
            for q in range(start, start + count, 3):
                t = [base + i for i in pick["idx"][q:q + 3]]
                if near and not any(math.dist(pos[i * 3:i * 3 + 3], near[0]) < near[1] for i in t):
                    continue
                idx += t
            if len(idx) > s0:
                groups.append([s0, len(idx) - s0, tex])
    return {"pos": pos, "uv": uv, "idx": idx, "groups": groups}, bones


def _facing(mesh, lo, hi):
    """Outward direction of the button in the box: area-weighted normals of its triangles (their back is open), snapped
    to the nearest axis unless it is clearly tilted."""
    n = [0.0, 0.0, 0.0]
    P, I = mesh["pos"], mesh["idx"]
    for q in range(0, len(I), 3):
        a, b, c = (P[i * 3:i * 3 + 3] for i in I[q:q + 3])
        if not all(lo[k] - 0.2 <= v[k] <= hi[k] + 0.2 for v in (a, b, c) for k in range(3)):
            continue
        u, w = [b[k] - a[k] for k in range(3)], [c[k] - a[k] for k in range(3)]
        n[0] += u[1] * w[2] - u[2] * w[1]
        n[1] += u[2] * w[0] - u[0] * w[2]
        n[2] += u[0] * w[1] - u[1] * w[0]
    size = math.sqrt(sum(x * x for x in n))
    return _unit(n) if size > 0.5 else None


def _surface(mesh, lo, hi, n):
    """Where the hand touches: the box's middle, out along n to the furthest vertex in the box."""
    c = [(lo[k] + hi[k]) / 2 for k in range(3)]
    P = mesh["pos"]
    best = None
    for i in range(0, len(P), 3):
        p = P[i:i + 3]
        if all(lo[k] - 0.05 <= p[k] <= hi[k] + 0.05 for k in range(3)):
            d = sum((p[k] - c[k]) * n[k] for k in range(3))
            best = d if best is None or d > best else best
    if best is None:
        best = sum(abs(n[k]) * (hi[k] - lo[k]) / 2 for k in range(3))
    return [c[k] + n[k] * best for k in range(3)]


def _press(pid, label, slot, key, mesh, lo, hi, n):
    n = _unit(n)
    # The player stands on the side a sloped top faces; the hand reaches away from there.
    flat = math.hypot(n[0], n[1])
    away = [-n[0] / flat, -n[1] / flat, 0.0] if flat > 0.2 else [-1.0, 0.0, 0.0]
    return {"away": away, "id": pid, "label": label, "kind": "press", "slot": slot, "key": key, "point": _surface(mesh, lo, hi, n), "normal": n}


def holds(t, pid, mdl, mesh_src, values, grips):
    """(mesh, [hold]) for a catalog id."""
    kind, key = pid.split(":", 1)
    if kind == "door":
        r = next(x for x in t.doors if _key(x[2]) == key)
        num = lambda i, d=0.0: r[i] if len(r) > i else d
        # Hardware body: 1 = lever handle, 2 = push bar + pull handle.
        mesh, _ = baked_mesh(mdl, mesh_src, 2 if key == "bs_metaldoor01_pull" else 1)
        a = math.radians(num(17))
        f = [math.cos(a), math.sin(a), 0.0]
        left = [-math.sin(a), math.cos(a), 0.0]
        out = []
        fixed = int(num(28))
        for side in (0, 1):
            o = [-x for x in f] if side == 0 else list(f)
            name = "Handle, one face" if side == 0 else "Handle, other face"
            if fixed >> side & 1:
                d = -num(30) if side == 0 else num(31)
                p = [left[k] * num(29) + f[k] * d for k in range(2)] + [num(32)]
                out.append({"id": "side%d" % side, "label": "Pull handle" if key.endswith("_pull") else name, "kind": "lever",
                            "grip": p, "line": [0, 0, 1], "bar": [0, 0, 1], "out": o, "side": side})
            elif not fixed and not num(20, False):
                y = num(6) if side == 0 else num(7)
                bar = [-x for x in left]
                p = [left[k] * (num(4) + num(10)) + f[k] * (num(9) - y) + bar[k] * num(8) for k in range(2)] + [num(5)]
                out.append({"id": "side%d" % side, "label": name, "kind": "lever", "grip": p, "line": bar, "bar": bar,
                            "out": o, "side": side})
        for h in out:
            h.update(slot="hold", key=key, door=True, stick=False, player=h["out"], tune=_grip(grips, key))
        if num(20, False):
            s = num(27, 1.0)
            n = [x * s for x in f]
            mid = (num(21) + num(22)) / 2 + 8.0   # nearer the latch than the hinge
            p = [left[k] * mid + n[k] * num(25) for k in range(2)] + [(num(23) + num(24)) / 2]
            out.append({"id": "bar", "label": "Push bar", "kind": "press", "slot": "flat", "key": key, "point": p, "normal": n})
        return mesh, out
    if kind == "lever":
        r = next(x for x in t.levers if _key(x[0]) == key)
        g, stick, bar, xen = [r[1], r[2], r[3]], r[4], [r[5], r[6], r[7]], r[8]
        mesh, _ = baked_mesh(mdl, mesh_src, 0)
        if xen:
            k = values["XenLeverLength"]
            ln = max(1.0, math.sqrt(sum(x * x for x in g)))
            g = [x * k - x * t.stick_in / ln for x in g]
            mesh["pos"] = [x * k for x in mesh["pos"]]
        # Pivot and axis: the maps' placements (tools/interactables_audit.py walk, all games).
        pivot, axis = {"faf_lever_handle": ((-2, -8, 30), (0, 1, 0)), "jumpplatform_lever": ((0, 3.5, 0), (0, 1, 0)),
                       "prison_throwswitchlever001": ((0, 0, -12), (0, 1, 0)), "c1a2c_fridgelever_lever": ((0, 0.8, 0), (0, 1, 0)),
                       "turntable_crank": ((0, 0, 5.25), (0, 0, 1))}.get(key, ((0, 0, 0), (0, 1, 0)))
        d = [g[k] - pivot[k] for k in range(3)]
        along = sum(d[k] * axis[k] for k in range(3))
        arm = _unit([d[k] - axis[k] * along for k in range(3)])
        # A stick's line runs along the arm; its bar is then the pivot axis, signed to the model's left.
        return mesh, [{"id": "hold", "label": "Hand on the handle", "kind": "lever", "slot": "hold", "key": key, "grip": g,
                       "line": bar, "bar": [0, 1, 0] if stick else bar, "out": arm, "stick": stick, "side": 0,
                       "player": list(LEVERS.get(key, ("", (1, 0, 0)))[1]), "tune": _grip(grips, key)}]
    if kind == "tram":
        a = math.radians(t.tram_rest)
        out = [0.0, math.sin(a), math.cos(a)]
        g = [t.tram_pivot[k] + out[k] * t.tram_arm for k in range(3)]
        mesh, _ = baked_mesh(mdl, mesh_src, 0, (g, 34.0))
        return mesh, [{"id": "hold", "label": "Hand on the lever", "kind": "lever", "slot": "hold", "key": key, "grip": g,
                       "line": [1, 0, 0], "bar": [1, 0, 0], "out": out, "oneWay": True, "perHand": True, "stick": False, "side": 0,
                       "player": [0, 1, 0], "tune": _grip(grips, key)}]
    if kind == "gun":
        mesh, B = baked_mesh(mdl, mesh_src, 0)
        turn = lambda m, v: [sum(m[r][k] * v[k] for k in range(3)) for r in range(3)]
        put = lambda m, v: [x + m[r][3] for r, x in enumerate(turn(m, v))]
        _pivot, barrel, up, left, right = t.gun
        back, upw = [-x for x in _unit(turn(B[2], barrel))], _unit(turn(B[2], up))
        return mesh, [{"id": hid, "label": lab, "kind": "lever", "slot": "hold", "key": key, "grip": p, "line": upw,
                       "bar": upw, "out": back, "oneWay": True, "stick": False, "side": 0, "player": back, "hand": hand,
                       "tune": _grip(grips, key)}
                      for hid, lab, p, hand in (("left", "Left handle", put(B[4], left), "left"),
                                                ("right", "Right handle", put(B[3], right), "right"))]
    if kind == "wheel":
        r = next(x for x in t.wheels if _key(x[0]) == key)
        mesh, _ = baked_mesh(mdl, mesh_src, 0)
        knob = len(r) > 5 and r[5] is True
        if knob:
            hub = [r[1], 0.0, r[6]]
            w = {"axis": [1, 0, 0], "hub": hub, "knob": True, "ridge": [0, 0, 1], "rim": 0.0, "half": 0.5 * r[4], "player": [1, 0, 0]}
        else:
            w = {"axis": [0, 0, 1], "hub": [0.0, 0.0, r[1]], "knob": False, "rim": r[3], "player": [0, 0, 1]}
        w.update(id="hold", label="Hand on the knob" if knob else "Hand on the rim", kind="wheel", slot="hold", key=key)
        return mesh, [w]
    if kind == "button":
        r = next(x for x in t.buttons if _key(x[0]) == key)
        mesh, _ = baked_mesh(mdl, mesh_src, 0)
        lo, hi = r[1:4], r[4:7]
        slam, recess = len(r) > 7 and r[7] is True, len(r) > 8 and r[8] is True
        n = [0, 1, 0] if recess or key == "wgh_firebutton" else [0, -1, 0] if key == "st_drain_bottomconsole" else \
            [1, 0, 0] if key in ("shutterswitch01", "microwave01", "bs_xen_survey_modbox_door_button") else _facing(mesh, lo, hi) or [0, 0, 1]
        return mesh, [_press("press", "Flat hand on the button" if slam else "Finger on the button", "flat" if slam else "point",
                             key, mesh, lo, hi, n)]
    slot = next(o[1] for o in OTHERS if o[0] == key)
    mesh, _ = baked_mesh(mdl, mesh_src, 0)
    P = mesh["pos"]
    lo = [min(P[k::3]) for k in range(3)]
    hi = [max(P[k::3]) for k in range(3)]
    if key == "any_button":
        r = next(x for x in t.buttons if _key(x[0]) == "shutterswitch01")
        lo, hi, n = r[1:4], r[4:7], [1, 0, 0]
    elif key == "any_flat":
        n = [0, 0, 1]
    elif key == "vent":
        thin = min(range(3), key=lambda k: hi[k] - lo[k])
        n = [1.0 if k == thin else 0.0 for k in range(3)]
    else:
        n = [0, 1, 0]
    return mesh, [_press("press", "Flat hand on it" if slot == "flat" else "Finger on the button", slot, key, mesh, lo, hi, n)]


def checksum(mdl):
    return "%08x" % struct.unpack_from("<I", mdl.d, 8)[0]
