#!/usr/bin/env python3
# interactables_audit.py: offline audit of every ladder, valve, lever, dial
# knob, door, button, vent, charger and rail tram lever the VR hands can use, in every map of Black Mesa and the installed addons.
# Also every sun and moon (kept round by the mod), with a spot to see it from.
#
#   python3 -I tools/interactables_audit.py [--game-root DIR] [--workshop DIR]
#                                          [--json OUT.json] [--maps REGEX]
#
# It applies the mod's own rules to the BSP data (entity lump, static prop
# lump, brush model bounds), so a spot can be sorted without playing it:
#   ok    the common, tested pattern (static rungs all along a ladder, a
#         plain valve wheel, a known lever handle)
#   use   the hands leave it to the game's Use (no known model, lever kind
#         switched off): works, just not physical
#   ignore not something a player turns (scripted rigs using the valve class)
#   check unusual setups that broke before (moving / parented rungs, rung
#         gaps, no rungs, parented ladders, turned brush valves, unknown
#         wheel models, levers without a button ...): a person checks these
# The model tables are read from the C++ source (src/vr_ladder_rungs.cpp
# kModels, src/vr_valves.cpp kWheelModels / kLeverModels), so a model added
# there moves its spots to "ok" on the next run. Keep the rules here in step
# with AddMapEntities (rungs) and PhysicalValveServerTick / ReadLever
# (valves, levers, dials) when those change.
import argparse, glob, json, lzma, math, os, re, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, '..', 'src')

# ---------------------------------------------------------------- tables from the C++ source
def load_tables():
    lad = open(os.path.join(SRC, 'vr_ladder_rungs.cpp')).read()
    arrays = {a: [float(x.rstrip('f')) for x in re.findall(r'-?[\d.]+f?', b)]
              for a, b in re.findall(r'const float (k\w+)\[\] = \{([^}]*)\}', lad)}
    rungs = {}
    for m in re.findall(r'\{ "(props[^"]+\.mdl)", (true|false), ([-\d.f]+), ([-\d.f]+), ([-\d.f]+), ([-\d.f]+), (\d+), [\w:-]+, [\d.f]+(?:, (k\w+))?[^}]*\}', lad):
        lx = m[1] == 'true'
        dep, half, z0, st = [float(x.rstrip('f')) for x in m[2:6]]
        c = int(m[6])
        zs = arrays[m[7]] if m[7] in arrays else [z0 + st * i for i in range(c)]
        rungs['models/' + m[0]] = (lx, dep, half, zs)
    val = open(os.path.join(SRC, 'vr_valves.cpp')).read()
    wheels = re.findall(r'\{ "([\w.]+\.mdl)", [-\d.f]+, [-\d.f]+, [-\d.f]+, [-\d.f]+ \}', val)
    levers = {}
    for n, x, y, z, stick in re.findall(r'\{ "([\w.]+\.mdl)", ([-\d.f]+), ([-\d.f]+), ([-\d.f]+), (true|false), [^}]*\}', val):
        levers[n] = (float(x.rstrip('f')), float(y.rstrip('f')), float(z.rstrip('f')), stick == 'true')
    if not rungs or not wheels or not levers:
        sys.exit('could not read the model tables from src/ (format changed?)')
    return rungs, wheels, levers

def load_hand_tables():
    """Door, dial knob and drawn-button tables: (doors {(file, push bar hardware): row}, knobs, buttons)."""
    val = open(os.path.join(SRC, 'vr_valves.cpp')).read()
    doors = {}
    body = val[val.index('kDoorModels[] = {'):]
    body = re.sub(r'//[^\n]*', '', body[:body.index('\n    };')])
    for name, tune, rest in re.findall(r'\{ "([\w.]+\.mdl)", "[^"]+", "([\w.]+\.mdl)",([^}]*)\}', body):
        flags = re.findall(r'true|false', rest)
        doors.setdefault(name.lower(), {})['pull' if 'pull' in tune else 'bar' if flags[:1] == ['true'] else 'knob' if 'locked' in tune else 'lever'] = tune
    knobs = re.findall(r'\{ "([\w.]+\.mdl)", [-\d.f]+, [-\d.f]+, [-\d.f]+, [-\d.f]+, true', val)
    btn = re.sub(r'//[^\n]*', '', open(os.path.join(SRC, 'vr_button_models.h')).read())
    buttons = {}
    for name, mn, mx, rest in re.findall(r'\{ "([\w.]+\.mdl)", \{([^}]*)\}, \{([^}]*)\}([^}]*)\}', btn):
        f = lambda t: tuple(float(x.strip().rstrip('f')) for x in t.split(','))
        buttons[name.lower()] = (f(mn), f(mx), rest.strip(' ,').startswith('true'))
    if not doors or not knobs or not buttons:
        sys.exit('could not read the door / knob / button tables from src/ (format changed?)')
    global COVERED_DIAL
    m = re.search(r'kCoveredDialButtonHu = ([\d.]+)f', val)
    if not m:
        sys.exit('could not read kCoveredDialButtonHu from src/vr_valves.cpp (format changed?)')
    COVERED_DIAL = float(m.group(1))
    return doors, knobs, buttons
HAND = None   # load_hand_tables(), set in main

def load_handctl():
    """kHandCtlModels: {file: held points in the model's frame}."""
    val = open(os.path.join(SRC, 'vr_valves.cpp')).read()
    body = val[val.index('kHandCtlModels[] = {'):]
    out = {}
    for name, a, b in re.findall(r'\{ "([\w.]+\.mdl)", CtlKind::\w+, \{ \{([^}]*)\}, \{([^}]*)\} \}', body[:body.index('\n    };')]):
        out.setdefault(name.lower(), []).extend(tuple(float(x.strip().rstrip('f')) for x in t.split(',')) for t in (a, b))
    if not out:
        sys.exit('could not read kHandCtlModels from src/ (format changed?)')
    return out
HANDCTL = load_handctl()

# Valve-class entities that only drive scripted props (flying Xen creatures,
# the bm_c4a1c1 teleporter crystals the console buttons turn by script).
RIG = re.compile(r'harrier|manta|boid|teleporter_focus')

# Lever kinds the mod keeps on the game's Use for now (ReadLever).
LEVER_OFF = {}
def pulled_stick(d):
    return (d.get('targetname') or '').lower() == 'deeplake_checkpointladder_lever'
def xen_stick():
    """The long red levers (jumpplatform_lever), by hand by default since 2026-12-23, row LeversBy."""
    return ('long red lever: shove or grip', group('lever:xen-stick', 'Long red levers (Xen, Blue Shift gates)',
        'Shove it the way it goes with a hand or the gun: it knocks and goes over. Or grip the red part anywhere and move it. Calmly reaching for it should do nothing.', TUNE_LEVER))

# ---------------------------------------------------------------- VPK / BSP reading
def vpk_index(path):
    d = open(path, 'rb').read()
    sig, ver, tree = struct.unpack_from('<III', d, 0)
    assert sig == 0x55aa1234, path
    hdr = 12 if ver == 1 else 28
    p = hdr
    def s():
        nonlocal p
        e = d.index(b'\0', p); v = d[p:e].decode('latin1'); p = e + 1; return v
    out = {}
    while True:
        ext = s()
        if not ext: break
        while True:
            pth = s()
            if not pth: break
            while True:
                name = s()
                if not name: break
                crc, pre, arch, off, ln, term = struct.unpack_from('<IHHIIH', d, p); p += 18
                preload = d[p:p + pre]; p += pre
                full = (pth + '/' if pth.strip() else '') + name + '.' + ext
                out[full.lower()] = (path, hdr + tree, preload, arch, off, ln)
    return out

def vpk_read(e):
    path, dataofs, preload, arch, off, ln = e
    if arch == 0x7fff:
        with open(path, 'rb') as f:
            f.seek(dataofs + off); return preload + f.read(ln)
    with open(path.replace('_dir.vpk', '_%03d.vpk' % arch), 'rb') as f:
        f.seek(off); return preload + f.read(ln)

def unlzma(x):
    if x[:4] != b'LZMA':
        return x
    actual, lz = struct.unpack_from('<II', x, 4)
    return lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(x[12:17] + struct.pack('<Q', actual) + x[17:17 + lz])

def lump(b, i):
    ofs, ln = struct.unpack_from('<ii', b, 8 + i * 16)
    return unlzma(b[ofs:ofs + ln])

def entities(b):
    t = lump(b, 0).decode('latin1')
    for blk in re.findall(r'\{[^{}]*\}', t):
        e = {}
        for k, v in re.findall(r'"([^"]*)"\s+"([^"]*)"', blk):
            e.setdefault(k.lower(), v)   # first key wins (outputs repeat)
        # Outputs: (output, target, input); BM separates fields with ESC, old maps with commas.
        e['_outputs'] = []
        for o, v in re.findall(r'"(On\w+)"\s+"([^"]*)"', blk):
            f = re.split(r'[\x1b,]', v)
            e['_outputs'].append((o, f[0].lower(), f[1].lower() if len(f) > 1 else ''))
        yield e

def brush_models(b):
    d = lump(b, 14)
    return [(struct.unpack_from('<3f', d, i * 48), struct.unpack_from('<3f', d, i * 48 + 12)) for i in range(len(d) // 48)]

def staticprops(b):
    g = lump(b, 35)
    n = struct.unpack_from('<i', g, 0)[0]
    for i in range(n):
        gid, flags, ver, ofs, ln = struct.unpack_from('<iHHii', g, 4 + i * 16)
        if gid != 0x73707270:
            continue
        d = unlzma(b[ofs:]) if flags & 1 else b[ofs:ofs + ln]
        p = 0
        nd = struct.unpack_from('<i', d, p)[0]; p += 4
        names = [d[p + k * 128:p + k * 128 + 128].split(b'\0')[0].decode('latin1').lower().replace('\\', '/') for k in range(nd)]; p += nd * 128
        nl = struct.unpack_from('<i', d, p)[0]; p += 4 + nl * 2
        npr = struct.unpack_from('<i', d, p)[0]; p += 4
        if npr <= 0:
            return
        rec = (len(d) - p) // npr
        for k in range(npr):
            o = p + rec * k
            x, y, z, pi, ya, ro = struct.unpack_from('<6f', d, o)
            ty = struct.unpack_from('<H', d, o + 24)[0]
            yield names[ty], (x, y, z), (pi, ya, ro)

# ---------------------------------------------------------------- maths
def vec(s, default=(0.0, 0.0, 0.0)):
    try:
        v = tuple(float(x) for x in s.split())
        return v if len(v) == 3 else default
    except (AttributeError, ValueError):
        return default

def axes(a):
    """forward, left, up of Source angles (pitch, yaw, roll)."""
    p, y, r = [math.radians(v) for v in a]
    sp, cp, sy, cy, sr, cr = math.sin(p), math.cos(p), math.sin(y), math.cos(y), math.sin(r), math.cos(r)
    f = (cp * cy, cp * sy, -sp)
    rt = (-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp)
    u = (cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp)
    return f, tuple(-v for v in rt), u

def add(a, b, s=1.0): return tuple(a[i] + b[i] * s for i in range(3))
def sub(a, b): return tuple(a[i] - b[i] for i in range(3))
def dot(a, b): return sum(a[i] * b[i] for i in range(3))
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def length(a): return math.sqrt(dot(a, a))

def ent_angles(e):
    a = vec(e.get('angles'))
    if 'pitch' in e and not e.get('angles'):
        a = (float(e['pitch']), a[1], a[2])
    return a

def axis_aligned(a):
    return all(abs(((v + 45) % 90) - 45) < 1.0 for v in a)

# ---------------------------------------------------------------- maps
def find_maps(game_root, workshop, only):
    srcs = []   # (game, map, loader)
    def add_vpk(game, path):
        for k, v in vpk_index(path).items():
            if k.startswith('maps/') and k.endswith('.bsp') and '/' not in k[5:]:
                srcs.append((game, k[5:-4], lambda v=v: vpk_read(v)))
    for p in sorted(glob.glob(os.path.join(game_root, 'bms', '*_dir.vpk'))):
        if 'maps' in os.path.basename(p):
            add_vpk('bm', p)
    for p in sorted(glob.glob(os.path.join(game_root, 'bms', 'maps', '*.bsp'))):
        srcs.append(('bm', os.path.basename(p)[:-4].lower(), lambda p=p: open(p, 'rb').read()))
    if workshop and os.path.isdir(workshop):
        for p in sorted(glob.glob(os.path.join(workshop, '*', '**', '*maps_dir.vpk'), recursive=True)):
            game = os.path.basename(p)[:-len('_maps_dir.vpk')]
            add_vpk({'bshift': 'bs', 'hcourse': 'hc'}.get(game, game), p)
        for p in sorted(glob.glob(os.path.join(workshop, '*', '**', 'maps', '*.bsp'), recursive=True)):
            game = os.path.basename(os.path.dirname(os.path.dirname(p)))
            srcs.append((game, os.path.basename(p)[:-4].lower(), lambda p=p: open(p, 'rb').read()))
    seen, out = set(), []
    for g, m, f in srcs:
        if (g, m) in seen or (only and not re.search(only, m)):
            continue
        if m.startswith(('background', 'dm_', 'gm_')) or m.endswith('_menu'):   # menus, multiplayer
            continue
        seen.add((g, m)); out.append((g, m, f))
    return out

# ---------------------------------------------------------------- test groups
# A "check" reason either belongs to a test group (same code path: one
# headset test of a representative covers the rest, moderately) or is about
# that spot alone (geometry: gaps, distances, unknown shapes). Group keys
# are stable strings; labels say what one test shows.
GROUPS = {}
HOW = {}   # group key -> (what to try, which panel rows tune it)
def group(key, label, how='', tune=''):
    GROUPS.setdefault(key, label)
    if how or tune:
        HOW.setdefault(key, (how, tune))
    return key

BUTTON_NAME = {   # what the player sees, per vr_button_models.h model
    'soda_machine_button.mdl': 'Vending machine buttons', 'shutterswitch01.mdl': 'Shutter wall switch',
    'c1a4_powerconsole_button.mdl': 'Red emergency stop on a console', 'lift_button.mdl': 'Lift call post',
    'microwave01.mdl': 'Microwave controls', 'desk_console2_wgh.mdl': 'Big red button on a desk console',
    'wgh_firebutton.mdl': 'Fire box with a glass pane', 'hev_controlpanel.mdl': 'HEV suit cabinet knob',
    'desk_console3.mdl': 'Emergency stop on a desk console', 'bs_desk_console1.mdl': 'Blue Shift desk console button',
    'oar_launch_console.mdl': 'Rocket launch button', 'pu_gargkill_console_v2.mdl': 'Static discharge button (Gargantua)',
    'qe_auxconsole.mdl': 'Laser fire console button', 'qe_dissection_control.mdl': 'Surgery machine button',
    'qe_teslaconsole.mdl': 'Tesla discharge button', 'st_drain_bottomconsole.mdl': 'Hatch release button (storm drain)',
    'computer_keyboard01.mdl': 'Computer keyboard', 'open_laptop.mdl': 'Laptop on Xen', 'wallunit_display.mdl': 'Wall display at the tram stop',
    'army_radio.mdl': 'Army radio', 'console02a.mdl': 'Control room desk', 'console02b.mdl': 'Control room desk', 'console02c.mdl': 'Control room desk',
    'surgical_laser.mdl': 'Cabinet with the robot arm', 'dumpster.mdl': 'Dumpster to knock on',
    'bs_xen_survey_modbox_door_button.mdl': 'Xen survey box door button', 'fnahc_button.mdl': 'Hazard Course door button',
}
TUNE_LEVER = 'Hold it, then DEBUG > LEVER GRIP TUNING. Saved per handle model.'
TUNE_VALVE = 'Hold it, then DEBUG > VALVE GRIP TUNING. Shared by all wheels and knobs.'
LEVER_HOW = {
    'panel_leverhandle001a.mdl': 'Grab the crossbar and pull it all the way over. Then let go halfway: it should spring back.',
    'prison_throwswitchlever001.mdl': 'Grab the upper part of the stick and throw it. Then let go early once.',
    'c1a2c_fridgelever_lever.mdl': 'Grab the red bar near its end and swing it down.',
    'turntable_crank.mdl': 'Grab the knob on top and turn the crank a quarter turn.',
}

# Table entries measured offline but not tried in a headset yet: their spots
# stay "check" (one group per model). Drop a name here once it is tested.
UNTESTED_MODELS = {'bs_pipe_valvewheel_big.mdl', 'metal_pipe_001b_valve_handle.mdl', 'gasworks_64_ladder_top.mdl'} | set(LEVER_HOW)

# Preferred representatives (already being worked on / easy to reach).
PREFERRED = {
    'bm:bm_c3a2b:ladder:fireescape_ladder',
    'bm:bm_c1a2a:ladder:ceiling_hatch_ladder',
    'bm:bm_c1a2c:ladder:ladder_elevatorshaft',
    'bm:bm_c1a2c:valve:mrb_crank',
    'bm:bm_c4a1a1:knob:P1_button',
    'bm:bm_c1a4a:tram lever:c1a4a_tram_prop',
    'bm:bm_c1a2c:lever:lever_rotate',
    'bm:bm_c2a2c:sun or moon:moon', 'bm:bm_c1a3c:sun or moon:sun', 'bm:bm_c2a5a:sun or moon:sun',
    'bm:bm_c4a1c:sun or moon:sun', 'bm:bm_c4a2a:sun or moon:sun', 'bm:bm_c4a3a1:sun or moon:sun',
}

PARENT_KIND = {'func_door': 'slide', 'func_movelinear': 'slide', 'func_door_rotating': 'swing', 'func_rotating': 'swing',
               'func_physbox': 'physbox', 'func_physbox_multiplayer': 'physbox', 'func_tracktrain': 'train', 'func_train': 'train'}
PARENT_LABEL = {'slide': 'a part that slides (func_door / func_movelinear: drop-down fire escapes, sliding ladders)',
                'swing': 'a part that swings (hatches, trapdoors)', 'physbox': 'a physics brush (func_physbox)',
                'train': 'a train / lift (func_tracktrain / func_train)'}
NOT_TURNED = {'duty_telephone_cover.mdl', 'w_crowbar.mdl'}   # moved by a button, but nothing a hand turns
TURN_INPUTS = {'press', 'pressin', 'use', 'toggle', 'open', 'startforward', 'startbackward', 'start'}
FREE_INPUTS = {'enablemotion', 'wake', 'break', 'enabledamageforces'}

# ---------------------------------------------------------------- one map
class Map:
    def __init__(self, game, name, b, tables):
        self.game, self.name = game, name
        self.rung_tab, self.wheels, self.lever_tab = tables
        self.bsp = b
        self.ents = list(entities(b))
        self.props = list(staticprops(b))
        self.brushes = brush_models(b)
        self.by_name = {}
        for e in self.ents:
            if e.get('targetname'):
                self.by_name.setdefault(e['targetname'].lower(), []).append(e)
        self.children = {}
        for e in self.ents:
            pn = e.get('parentname', '').split(',')[0].lower()
            if pn:
                self.children.setdefault(pn, []).append(e)
        self.inputs = {}   # target name -> inputs any output sends it
        self.spawn_open = set()   # names a logic_auto opens at map start
        for e in self.ents:
            for o, t, i in e['_outputs']:
                self.inputs.setdefault(t, set()).add(i)
                if e.get('classname') == 'logic_auto' and o.lower() in ('onmapspawn', 'onnewgame') and i == 'open':
                    self.spawn_open.add(t)
        self.items = []

    def descendant_models(self, e, depth=3):
        """Model file names parented to e, down to depth levels."""
        out, level = [], [e]
        for _ in range(depth):
            nxt = []
            for x in level:
                nxt += self.children.get((x.get('targetname') or '#').lower(), [])
            out += [k.get('model', '').lower().split('/')[-1] for k in nxt if k.get('model', '').lower().endswith('.mdl')]
            level = nxt
        return out

    def spawn_pose(self, e, p):
        """p as the game has it once map start is done: a func_door_rotating
        parent that a logic_auto opens at spawn turns what hangs on it
        (bm_c1a4c turbine lever: 30 deg, ~50 u off the compiled spot).
        Yaw doors only; returns (point, note or None)."""
        notes, seen = [], set()
        x = e
        while x.get('parentname'):
            pn = x['parentname'].split(',')[0].lower()
            if pn in seen:
                break
            seen.add(pn)
            ps = self.by_name.get(pn, [])
            if not ps:
                break
            x = ps[0]
            if x.get('classname') != 'func_door_rotating' or (pn not in self.spawn_open and x.get('spawnpos') != '1'):
                continue
            sf = int(x.get('spawnflags', '0') or 0)
            dist = float(x.get('distance', '90') or 90) * (-1 if sf & 2 else 1)
            if sf & (64 | 128) or not axis_aligned(ent_angles(x)):
                notes.append('parent "%s" opens %g deg at map start about a tilted axis: position not corrected' % (pn, dist))
                continue
            o = vec(x.get('origin'))
            a = math.radians(dist)
            dx, dy = p[0] - o[0], p[1] - o[1]
            p = (o[0] + dx * math.cos(a) - dy * math.sin(a), o[1] + dx * math.sin(a) + dy * math.cos(a), p[2])
            notes.append('position after parent "%s" opens %g deg at map start' % (pn, dist))
        return p, '; '.join(notes) or None

    def brush(self, e):
        m = e.get('model', '')
        if m.startswith('*'):
            i = int(m[1:])
            if 0 <= i < len(self.brushes):
                return self.brushes[i]
        return None

    def centre(self, e):
        o = vec(e.get('origin'))
        bb = self.brush(e)
        return add(o, tuple((bb[0][i] + bb[1][i]) / 2 for i in range(3))) if bb else o

    def parent_class(self, e):
        pn = e.get('parentname', '').split(',')[0].lower()
        ps = self.by_name.get(pn, [])
        return ps[0].get('classname', '?') if ps else None

    def item(self, kind, e, pos, tier, reasons, info, gated=False, stand=None, title=None):
        """reasons: list of (text, group key or None)."""
        name = e.get('targetname', '') or ''
        # Ids keep the compiled position: tracker marks are keyed by id.
        key = name or ('%s@%d,%d,%d' % (e.get('classname'), round(pos[0]), round(pos[1]), round(pos[2])))
        pos, note = self.spawn_pose(e, pos)
        if note:
            info = info + [note]
        groups = sorted({g for _, g in reasons if g}) if tier == 'check' else []
        self.items.append({
            'id': '%s:%s:%s:%s' % (self.game, self.name, kind, key),
            'game': self.game, 'map': self.name, 'kind': kind, 'name': name or title or '(unnamed)',
            'hammerid': e.get('hammerid', ''), 'pos': [round(v) for v in pos],
            'setpos': 'setpos %d %d %d' % tuple(round(v) for v in (stand or pos)), 'gated': bool(gated),
            'tier': tier, 'reasons': [t for t, _ in reasons], 'info': info,
            'groups': groups, 'solo': tier == 'check' and any(g is None for _, g in reasons),
        })

    # ---- ladders (vr_ladder_rungs.cpp AddMapEntities + the 12-01 coverage audit)
    def ladders(self):
        rungs = []   # (centre, model, lateral axis, source)
        def place(model, o, a, source):
            lx, dep, half, zs = self.rung_tab[model]
            f, l, u = axes(a)
            lat = f if lx else l
            for z in zs:
                x, y = (0, dep) if lx else (dep, 0)
                c = add(add(add(o, f, x), l, y), u, z)
                rungs.append((c, model.split('/')[-1], lat, source))
        for n, o, a in self.props:
            if n in self.rung_tab:
                place(n, o, a, 'static')
        near_models = []   # ladder-looking models not in the table
        for n, o, a in self.props:
            if re.search(r'ladder|rung', n) and n not in self.rung_tab and 'bladder' not in n:
                near_models.append((n, o, 'static'))
        for e in self.ents:
            m = e.get('model', '').lower().replace('\\', '/')
            cls = e.get('classname', '')
            if not m.endswith('.mdl') or 'origin' not in e:
                continue
            if m not in self.rung_tab:
                if re.search(r'ladder|rung', m) and 'bladder' not in m:
                    near_models.append((m, vec(e['origin']), cls))
                continue
            if not (cls.startswith('prop_dynamic') or cls.startswith('prop_physics')):
                continue
            pn = e.get('parentname', '')
            pcls = self.parent_class(e)
            if pn and pcls:
                src = 'attachment' if ',' in pn else 'parent:' + PARENT_KIND.get(pcls, pcls)
            elif pn:
                src = 'dangling-parent'   # game leaves it unparented: fixed
            elif cls.startswith('prop_physics'):
                sf = int(e.get('spawnflags', '0') or 0)
                freed = self.inputs.get((e.get('targetname') or '#').lower(), set()) & FREE_INPUTS
                src = 'physics-freed' if freed else ('physics-frozen' if sf & 8 else 'physics-loose')
            else:
                src = 'entity'
            place(m, vec(e['origin']), ent_angles(e), src)
        moving_src = lambda s: s.startswith('parent:') or s in ('attachment', 'physics-freed', 'physics-loose')
        lines = [(e, vec(e.get('point0', e.get('origin'))), vec(e.get('point1')))
                 for e in self.ents if e.get('classname') == 'func_useableladder']
        for e, p0, p1 in lines:
            ax = sub(p1, p0)
            lo, hi = sorted((p0[2], p1[2]))
            def dxy(c):
                t = max(0, min(1, (c[2] - p0[2]) / ax[2])) if abs(ax[2]) > 1 else 0
                return math.hypot(c[0] - p0[0] - ax[0] * t, c[1] - p0[1] - ax[1] * t), t
            # Moving rungs sit at the map's start pose (a fire escape drawn up,
            # a hatch closed): match them by the line's xy over a wider height.
            near = [(c, n, lat, s) for c, n, lat, s in rungs if dxy(c)[0] < 40 and
                    ((lo - 300 < c[2] < hi + 300) if moving_src(s) else (lo - 20 < c[2] < hi + 60))]
            sources = sorted({s for *_, s in near})
            models = sorted({n for _, n, _, _ in near})
            moving = any(moving_src(s) for s in sources)
            reasons, info = [], []
            if not near:
                um = sorted({n.split('/')[-1] for n, o, c in near_models if dxy(o)[0] < 72 and lo - 250 < o[2] < hi + 100})
                if um:
                    reasons.append(('no rungs; ladder models here not in the rung table: ' + ', '.join(um), None))
                else:
                    reasons.append(('no rung props (rungs are brushes or part of another model): the hands grab the ladder line',
                                    group('ladder:no-rungs', 'Ladders without rung props: the hands fall back to grabbing the ladder line')))
            elif moving:
                info.append('rung spacing not checked: the rungs move, the map has them at their start pose')
            else:
                zs = sorted(c[2] for c, *_ in near)
                inside = [z for z in zs if lo < z < hi]
                # Between rungs, and at the ends (the line runs on past the last
                # rung to the floor above; a standing player reaches ~70 u up).
                gap = max([y - x for x, y in zip(inside, inside[1:])] or [0])
                end_gap = max(inside[0] - lo, hi - inside[-1]) if inside else hi - lo
                if gap > 40:
                    reasons.append(('rung gap %.0f u between rungs (nothing to grab there)' % gap, None))
                if end_gap > 80:
                    reasons.append(('%.0f u of ladder line past the end rungs (cage / missing model?)' % end_gap, None))
                dists = [dxy(c)[0] for c, *_ in near]
                if min(dists) < 8 or max(dists) > 36:
                    reasons.append(('rungs %.0f..%.0f u from the ladder line (seen working: 9..35)' % (min(dists), max(dists)), None))
                mis = 0
                for c, n, lat, s in near:
                    d, t = dxy(c)
                    v = (c[0] - p0[0] - ax[0] * t, c[1] - p0[1] - ax[1] * t)
                    L = math.hypot(*v) or 1
                    if abs(v[0] * lat[0] + v[1] * lat[1]) / L > 0.35:
                        mis += 1
                if mis:
                    reasons.append(('%d rungs run along the ladder instead of across it' % mis, None))
            for s in sources:
                if s.startswith('parent:'):
                    k = s[7:]
                    reasons.append(('rungs move with %s (pose read live from the server)' % PARENT_LABEL.get(k, 'a ' + k),
                                    group('ladder:rungs-' + k, 'Ladder rungs on ' + PARENT_LABEL.get(k, 'a moving ' + k))))
                elif s == 'attachment':
                    reasons.append(('rung prop parented to an attachment: its live pose is not read (no rungs)', None))
                elif s == 'physics-freed':
                    reasons.append(('rungs on a physics prop a script sets loose (pose read live)',
                                    group('ladder:physics-freed', 'Physics ladder props that a script sets loose (pose read live)')))
                elif s == 'physics-loose':
                    reasons.append(('rungs on a loose physics prop (pose read live)',
                                    group('ladder:physics-loose', 'Physics ladder props that are loose from the start')))
                elif s == 'physics-frozen':
                    info.append('rungs on a physics prop that never moves (motion disabled, no script frees it)')
                elif s == 'dangling-parent':
                    info.append('some rung props name a parent that does not exist (kept fixed)')
            if e.get('parentname'):
                reasons.append(('the ladder line itself moves with "%s": rungs may not follow' % e['parentname'],
                                group('ladder:line-parented', 'Ladder lines parented to a moving part')))
            if e.get('startdisabled', '0') not in ('0', ''):
                info.append('starts disabled (a map script enables it)')
            if 'disable' in self.inputs.get((e.get('targetname') or '#').lower(), set()):
                info.append('a script disables it at some point')
            tops = []
            for o2, q0, q1 in lines:
                if o2 is e:
                    continue
                lo2, hi2 = sorted((q0[2], q1[2]))
                bot2 = q0 if q0[2] <= q1[2] else q1
                if math.hypot(bot2[0] - p0[0], bot2[1] - p0[1]) < 64 and abs(lo2 - hi) < 48:
                    tops.append(o2.get('targetname') or '(unnamed)')
            if tops:
                info.append('another ladder continues above (%s): two-section climb' % ', '.join(tops))
            if hi - lo > 1000:
                info.append('long ladder (%.0f u)' % (hi - lo))
            dis = [vec(d.get('origin')) for d in self.ents if d.get('classname') == 'info_ladder_dismount']
            dis = [d for d in dis if math.hypot(d[0] - p0[0], d[1] - p0[1]) < 96 and lo - 64 < d[2] < hi + 64]
            if not dis:
                info.append('no dismount nodes near (the game picks its own exit)')
            for n in models:
                if n in UNTESTED_MODELS:
                    reasons.append(('rungs from %s: new table entry, not tried in a headset yet' % n,
                                    group('ladder:new-model:' + n, 'Ladders using %s (rung table entry measured offline, untested)' % n)))
            info.append('rungs %d from %s, %s, height %.0f..%.0f' % (len(near), '/'.join(models) or '-', '/'.join(sources) or '-', lo, hi))
            bottom = p0 if p0[2] <= p1[2] else p1
            self.item('ladder', e, bottom, 'check' if reasons else 'ok', reasons, info)
        for e in self.ents:
            if e.get('classname') == 'func_ladder':
                self.item('ladder', e, self.centre(e), 'check', [('func_ladder brush ladder (no func_useableladder): never tested', None)], [])

    # ---- valves (PhysicalValveServerTick + WheelFromModel)
    def valves(self):
        for e in self.ents:
            if e.get('classname') != 'momentary_rot_button':
                continue
            sf = int(e.get('spawnflags', '0') or 0)
            if not sf & 1024:
                continue   # not usable by the player: the mod never lists it
            if self.lever_kid(e):
                continue   # a lever to the player: levers()
            reasons, info = [], []
            pos = self.centre(e)
            kids = self.children.get((e.get('targetname') or '#').lower(), [])
            kid_models = [k.get('model', '').lower().split('/')[-1] for k in kids if k.get('model', '').lower().endswith('.mdl')]
            known = [m for m in kid_models if m in self.wheels]
            unknown = sorted(set(m for m in kid_models if m not in self.wheels))
            a = ent_angles(e)
            bb = self.brush(e)
            if RIG.search(' '.join([e.get('targetname', ''), e.get('parentname', '')] + unknown + self.descendant_models(e)).lower()):
                rig = sorted(set(unknown + self.descendant_models(e)))
                self.item('valve', e, pos, 'ignore', [('scripted rig carrying %s (moved by script: Xen creature, mover, teleporter crystal), not a hand valve' % (', '.join(rig) or 'nothing'), None)], [])
                continue
            if known:
                info.append('wheel model %s on it' % known[0])
                if known[0] in UNTESTED_MODELS:
                    reasons.append(('wheel %s: new table entry, not tried in a headset yet' % known[0],
                                    group('valve:new-model:' + known[0], 'Valves carrying %s (wheel table entry measured offline, untested)' % known[0])))
                for k in kids:
                    if k.get('model', '').lower().split('/')[-1] in known:
                        f, l, u = axes(ent_angles(k))
                        fe, le, ue = axes(a)
                        ax = {0: le, 2: fe}.get(0 if sf & 128 else 2 if sf & 64 else 1, ue)
                        if abs(dot(u, ax)) < 0.9:
                            reasons.append(('wheel model not turned about the valve axis: disc from brush bounds', None))
            elif unknown:
                m = unknown[0]
                reasons.append(('carries model %s (not a known wheel): disc from the brush bounds' % ', '.join(unknown),
                                group('valve:model:' + m, 'Valves carrying %s (not in kWheelModels): disc from the brush bounds' % m)))
            elif bb and not kid_models:
                size = max(bb[1][i] - bb[0][i] for i in range(3))
                secs = float(e.get('distance', 0) or 0) / max(float(e.get('speed', 0) or 0), 0.01)
                if 'charger' in (e.get('targetname') or '').lower():   # IsRetroCharger
                    self.item('charger', e, pos, 'check', [('retro health charger: a palm resting on it holds Use', group('charger:retro', 'Retro health chargers (Blue Shift)',
                        'Hurt yourself a little, then rest a flat palm on it: health goes up while the palm stays, and stops when it leaves.'))], [])
                elif size <= 32 and secs <= 2:   # IsScanner
                    self.item('finger button', e, pos, 'check', [('retina scanner that wants Use held: one finger press runs the whole scan',
                        group('button:scanner', 'Retina scanners (Blue Shift)', 'Press it once with your fingertip and take the hand away: the scan runs to the end and the door opens.'))],
                        ['starts locked'] if int(e.get('spawnflags', '0') or 0) & 2048 else [])
                else:
                    self.item('valve', e, pos, 'use', [('nothing drawn on it: a box that wants Use held for %.0f s (cargo lock, retro charger), no wheel' % secs, None)], [])
                continue
            elif bb:
                ext = sorted(bb[1][i] - bb[0][i] for i in range(3))
                info.append('brush wheel %.0fx%.0fx%.0f' % tuple(ext))
                if not axis_aligned(a):
                    reasons.append(('turned brush (angles %s): bounds overstate depth, hand may sit off the wheel' % e.get('angles'),
                                    group('valve:turned-brush', 'Brush valves turned off the world axes')))
                if ext[2] > 64 or ext[1] < 8:
                    size = '%.0fx%.0fx%.0f' % tuple(ext)
                    reasons.append(('brush %s does not look like a wheel' % size,
                                    group('valve:brush:' + size, 'Brush valves of %s u (not wheel-shaped; one puzzle type)' % size)))
            else:
                reasons.append(('no brush or model to size the wheel from', None))
            rs = float(e.get('returnspeed', '0') or 0)
            if rs > 0:
                info.append('springs back (returnspeed %g): re-gripping needs the other hand on it' % rs)
            if sf & 2048:
                info.append('starts locked (a script unlocks it)')
            if e.get('parentname'):
                pc = self.parent_class(e) or 'missing parent'
                reasons.append(('valve parented to "%s" (%s): it moves' % (e['parentname'], pc),
                                group('valve:moving:' + pc, 'Valves on a moving part (%s)' % pc)))
            dist = float(e.get('distance', '0') or 0)
            if dist >= 1080:
                info.append('long turn (%g deg)' % dist)
            self.item('valve', e, pos, 'check' if reasons else 'ok', reasons, info)

    def kids(self, e):
        return [k for k in self.children.get((e.get('targetname') or '#').lower(), []) if k.get('model', '').lower().endswith('.mdl')]

    def lever_kid(self, e):
        for k in self.kids(e):
            if k['model'].lower().split('/')[-1] in self.lever_tab:
                return k
        return None

    def new_lever(self, km, e):
        """Reasons for a handle model not tried in a headset yet."""
        if km not in UNTESTED_MODELS:
            return []
        key, label = 'lever:new-model:' + km, 'Levers with the %s handle' % km
        ps = self.by_name.get(e.get('parentname', '').lower(), [])
        if km.startswith('panel_') and ps and ps[0].get('spawnpos') == '1':
            side = -1 if int(ps[0].get('spawnflags', '0') or 0) & 2 else 1
            key += ':%d' % side
            label = 'Substation breakers on the wall turned %+d deg (the two walls are turned opposite ways: the hand must sit the same on both)' % (side * float(ps[0].get('distance', '0') or 0))
        return [('handle %s: new, not tried in a headset yet' % km, group(key, label, LEVER_HOW[km], TUNE_LEVER))]

    # Lever handles on a func_rot_button (RotWheel drive) or a momentary_rot_button (valve drive).
    def button_levers(self):
        for e in self.ents:
            c = e.get('classname')
            if c not in ('func_rot_button', 'momentary_rot_button'):
                continue
            k = self.lever_kid(e)
            if not k:
                continue
            km = k['model'].lower().split('/')[-1]
            sf = int(e.get('spawnflags', '0') or 0)
            x, y, z, stick = self.lever_tab[km]
            f, l, u = axes(ent_angles(k))
            grip = add(add(add(vec(k.get('origin')), f, x), l, y), u, z)
            info = ['handle %s on a %s, throw %g deg' % (km, c, float(e.get('distance', '90') or 90))]
            if not sf & 1024:
                self.item('lever', e, grip, 'ignore', [('decoration: the map gives the player no Use on it', None)], info)
                continue
            if km == 'jumpplatform_lever.mdl':
                self.item('lever', e, grip, 'check', [xen_stick()], info)
                continue
            if sf & 2048:
                info.append('starts locked (a script unlocks it)')
            reasons = self.new_lever(km, e)
            self.item('lever', e, grip, 'check' if reasons else 'ok', reasons, info, sf & 2048)

    # ---- dial knobs (kWheelModels knob on a func_rot_button)
    def knob_kid(self, e):
        return next((k for k in self.kids(e) if k['model'].lower().split('/')[-1] in HAND[1]), None)

    def covered_dials(self):
        """(dial, func_button over it or None): dials Use does not reach (kCoveredDialButtonHu)."""
        out = []
        for e in self.ents:
            if e.get('classname') != 'func_rot_button' or int(e.get('spawnflags', '0') or 0) & 1024 or not self.knob_kid(e):
                continue
            near = sorted(((length(sub(self.centre(b), vec(e.get('origin')))), i) for i, b in enumerate(self.ents)
                           if b.get('classname') == 'func_button' and int(b.get('spawnflags', '0') or 0) & 1024 and self.brush(b)))
            out.append((e, self.ents[near[0][1]] if near and near[0][0] < COVERED_DIAL else None))
        return out

    def knobs(self):
        for e in self.ents:
            c, sf = e.get('classname'), int(e.get('spawnflags', '0') or 0)
            if c not in ('func_rot_button', 'func_door_rotating') or not self.knob_kid(e) or abs(float(e.get('distance', '90') or 90)) < 30:
                continue
            info = ['turns %g deg' % float(e.get('distance', '90') or 90)] + (['starts locked (a script unlocks it)'] if sf & 2048 else [])
            if c == 'func_door_rotating':
                self.item('knob', e, vec(e.get('origin')), 'use', [('dial knob on a func_door_rotating: the hands turn dials on a func_rot_button only, Use only' if sf & 256
                    else 'dial knob on a func_door_rotating without Use: look at what works it', None)], info)
            elif sf & 1024:
                self.item('knob', e, vec(e.get('origin')), 'check', [('small round knob, turned by the wrist',
                    group('knob', 'Dial knobs that open doors (Xen camp airlocks, Blast Pit power / fuel / entry)',
                          'Grip the knob, thumb on one side and fingers on the other, and turn your wrist a quarter turn. The other way should do nothing.', TUNE_VALVE))],
                    info, sf & 2048)
        for e, b in self.covered_dials():
            info = ['turns %g deg' % float(e.get('distance', '90') or 90)]
            if not b:
                self.item('knob', e, vec(e.get('origin')), 'use', [('dial knob without Use and no usable button within %g u over it: the hands leave it alone' % COVERED_DIAL, None)], info)
                continue
            sf = int(b.get('spawnflags', '0') or 0)
            # The button is what the player uses: its name and hammer id.
            self.item('knob', b, vec(e.get('origin')), 'check', [('dial knob "%s" under an invisible button that presses it: the hand turns the dial, the button gets the Use' % e.get('targetname', ''),
                group('knob:covered', 'Dial knobs under an invisible button (Xen camp airlock, the last two doors)',
                      'Grip the knob and turn your wrist a quarter turn: the door opens at the end of the turn. A fingertip on it should do nothing; while locked it should refuse.', TUNE_VALVE))],
                info + (['starts locked (a script unlocks it)'] if sf & 2048 else []), sf & 2048)

    # ---- doors (DoorEligible)
    DOOR_KIND = {
        'lever': ('Doors with a lever handle', 'Grab the handle, press it down and swing the door. Try a slow pull, a quick push, both sides and letting go halfway.'),
        'bar': ('Fire exit doors with a push bar', 'Push the bar with a flat hand or the gun and keep pushing. On double doors try each half. The other side is bare: Use.'),
        'pull': ('Blue Shift doors with a push paddle and a pull handle', 'One side: push the paddle. Other side: grab the upright handle and pull.'),
        'knob': ('Locked metal doors with a flat knob', 'Grab the knob: a locked one should rattle once. Once the map unlocks it, it opens by the knob.'),
    }
    def doors(self):
        for e in self.ents:
            if e.get('classname') != 'prop_door_rotating':
                continue
            km = e.get('model', '').lower().split('/')[-1]
            hw, sf = e.get('hardware', '1'), int(e.get('spawnflags', '0') or 0)
            o = vec(e.get('origin'))
            rows = HAND[0].get(km)
            info = ['model %s, hardware %s' % (km, hw)]
            if not rows:
                self.item('door', e, o, 'use', [('door model %s not in kDoorModels: Use only' % km, None)], info)
                continue
            kind = 'pull' if hw == '2' and 'pull' in rows else next(k for k in ('lever', 'bar', 'knob', 'pull') if k in rows)
            f, l, u = axes(ent_angles(e))
            along = l if not km.startswith('oc_door') else tuple(-v for v in f) if '_l' in km else f
            out = f if not km.startswith('oc_door') else l
            mid = add(o, along, 24)
            floor = o[2] if km.startswith('oc_door') else o[2] - 52
            spot = add(mid, out, 44)
            stand = (spot[0], spot[1], floor + 2)
            if sf & 32768:
                self.item('door', e, mid, 'ignore', [('the map ignores Use on this door (opened by script)', None)], info, stand=stand)
                continue
            if kind == 'lever' and hw != '1':
                self.item('door', e, mid, 'use', [('hardware %s: no lever handle on it' % hw, None)], info, stand=stand)
                continue
            if sf & 2048:
                info.append('starts locked')
            if e.get('slavename'):
                info.append('double door with "%s"' % e['slavename'])
            label, how = self.DOOR_KIND[kind]
            tune = rows[kind]
            self.item('door', e, mid, 'check', [('door by hand: ' + label[0].lower() + label[1:],
                group('door:' + tune, '%s (tuned as %s)' % (label, tune), how, '' if kind == 'bar' else TUNE_LEVER))], info, sf & 2048, stand, 'Door')

    # ---- buttons (PhysicalButtonServerTick)
    def ctl_props(self):
        btn = {(e.get('targetname') or '#').lower() for e in self.ents if e.get('classname') == 'func_button'}
        return [(p['model'].lower().split('/')[-1], vec(p.get('origin')), ent_angles(p), p.get('parentname', '').split(',')[0].lower() if p.get('parentname', '').split(',')[0].lower() in btn else None) for p in self.ents
                if p.get('classname', '').startswith('prop_dynamic') and p.get('model', '').lower().split('/')[-1] in HANDCTL]

    def buttons(self):
        props = [(n.split('/')[-1], o, a) for n, o, a in self.props]
        props += [(e['model'].lower().replace('\\', '/').split('/')[-1], vec(e.get('origin')), ent_angles(e)) for e in self.ents
                  if e.get('classname', '').startswith(('prop_dynamic', 'prop_physics')) and e.get('model', '').lower().endswith('.mdl')]
        wheels = [o for n, o, a in props if n in self.wheels]
        drawn = [(n, o, a) for n, o, a in props if n in HAND[2]]
        usable = [e for e in self.ents if e.get('classname') in ('func_button', 'func_rot_button')
                  and int(e.get('spawnflags', '0') or 0) & 1024 and self.brush(e)]
        covering = {id(b) for _, b in self.covered_dials() if b}   # turned by hand: knobs()
        taken = {i for i, e in enumerate(usable) if id(e) in covering}   # and buttons that work a lever (LeverButtons)
        for d in self.ents:
            if d.get('classname') != 'func_door_rotating' or not any(k['model'].lower().split('/')[-1] in self.lever_tab for k in self.kids(d)):
                continue
            o = vec(d.get('origin'))
            near = sorted((length(sub(self.centre(b), o)), i) for i, b in enumerate(usable))
            if near and near[0][0] < 72:
                taken.add(near[0][1])
        # Static lever handles (DummyLever, kDummyLeverHu): held by the handle, never move, no finger press.
        for n, po, pa in [(n.split('/')[-1], o, a) for n, o, a in self.props]:
            if n not in self.lever_tab or n == 'jumpplatform_lever.mdl':
                continue
            x, y, z, stick = self.lever_tab[n]
            f, l, u = axes(pa)
            grip = add(add(add(po, f, x), l, y), u, z)
            near = sorted((length(sub(self.centre(b), grip)), i) for i, b in enumerate(usable)
                          if i not in taken and not any('lever' in k['model'].lower() for k in self.kids(b)))
            if near and near[0][0] < 14:
                taken.add(near[0][1])
                e = usable[near[0][1]]
                self.item('lever', e, grip, 'check', [('handle %s is only drawn (static prop): held, never moves, a pull gives the locked sound and a buzz' % n,
                    group('lever:dummy:' + n, 'Dummy levers (%s, only drawn)' % n,
                        'Grab the handle: the hand must sit as on the lever that works. Pull: it stays put, with a locked sound and a buzz.', TUNE_LEVER))],
                    ['starts locked'] if int(e.get('spawnflags', '0') or 0) & 2048 else [])
        def dist(bb, p):   # local frame box
            return math.sqrt(sum(max(bb[0][i] - p[i], p[i] - bb[1][i], 0) ** 2 for i in range(3)))
        for i, e in enumerate(usable):
            kid = [k['model'].lower().split('/')[-1] for k in self.kids(e)]
            if i in taken or any('lever' in k or k in HAND[1] for k in kid):
                continue
            bb, o, (f, l, u) = self.brush(e), vec(e.get('origin')), axes(ent_angles(e))
            loc = lambda p: (dot(sub(p, o), f), dot(sub(p, o), l), dot(sub(p, o), u))
            if any(dist(bb, loc(w)) < 16 for w in wheels):
                motor = next((r for r in self.ents if r.get('classname') == 'func_rotating' and any(k['model'].lower().split('/')[-1] in self.wheels
                              and length(sub(vec(k.get('origin')), self.centre(e))) < 14 for k in self.kids(r))), None)
                if motor or any(k in self.wheels for k in kid):
                    self.item('valve', e, self.centre(e), 'check', [('valve wheel that is a button to the game%s' % (', on a motor (func_rotating)' if motor else ''),
                        group('valve:motor' if motor else 'valve:button', 'Valve wheels on a motor' if motor else 'Valve wheels that are buttons to the game',
                              'Grip the rim and turn it until the map answers. Letting go early should leave it where it is.', TUNE_VALVE))], [])
                else:
                    self.item('valve', e, self.centre(e), 'use', [('button beside a valve wheel the hands do not turn: Use only', None)], [])
                continue
            sf = int(e.get('spawnflags', '0') or 0)
            big = max(bb[1][k] - bb[0][k] for k in range(3)) > 32
            if big and 'func_lobby_alarm' in (e.get('targetname') or '').lower():   # IsLobbyAlarm: the finger gets the red button only
                bb, big = ((-6.2, -7.0, -3.0), (1.8, 3.0, 7.0)), False
            info = ['starts locked'] if sf & 2048 else []
            hits = {}
            for n, po, pa in drawn:
                mn, mx, slam = HAND[2][n]
                if not big and not slam:
                    continue
                pf, pl, pu = axes(pa)
                c = add(add(add(po, pf, (mn[0] + mx[0]) / 2), pl, (mn[1] + mx[1]) / 2), pu, (mn[2] + mx[2]) / 2)
                if dist(bb, loc(po)) <= 4 or dist(bb, loc(c)) <= 4:
                    hits.setdefault(n, []).append(c)
            for n, cs in hits.items():
                if len(cs) > 1:
                    info.append('%d of them in this one Use box' % len(cs))
                if n == 'wgh_firebutton.mdl':
                    self.item('fire box', e, cs[0], 'check', [('fire box: glass, then the red button',
                        group('button:' + n, BUTTON_NAME.get(n, n), 'Smash the glass with your hand or gun, wait a second, then slam the red button. Try it once after loading a save.', 'Slam speed: the "Big button: slam speed" row.'))], info, sf & 2048, title=BUTTON_NAME.get(n))
                elif HAND[2][n][2]:
                    self.item('big button', e, cs[0], 'check', [('big button drawn as %s: slammed with a flat hand' % n,
                        group('button:' + n, BUTTON_NAME.get(n, n), 'Slam the button itself with a flat hand. A slow touch should do nothing.', 'Too hard or too easy: the "Big button: slam speed" row.'))], info, sf & 2048, title=BUTTON_NAME.get(n))
                else:
                    self.item('finger button', e, cs[0], 'check', [('drawn button %s in a large Use box: pressed with the finger' % n,
                        group('button:' + n, BUTTON_NAME.get(n, n), 'Point and press the drawn button with your fingertip.'))], info, sf & 2048, title=BUTTON_NAME.get(n))
            # Hand controls (HandCtl, vr_valves.cpp kHandCtlModels): the held point in or near the Use box.
            ctl = next((n for n, x in HANDCTL.items() for mdl, po, pa, own in self.ctl_props() if mdl == n and own in (None, (e.get('targetname') or '#').lower())
                        and min(dist(bb, loc(add(add(add(po, axes(pa)[0], g[0]), axes(pa)[1], g[1]), axes(pa)[2], g[2]))) for g in x) <= 6), None)
            if ctl:
                self.item('big button', e, self.centre(e), 'check', [('held and moved by hand: ' + ctl,
                    group('handctl:' + ctl, 'Hand control (%s)' % ctl, 'Grip the handle and push it down / turn the disc a quarter clockwise with your wrist.'))], info, sf & 2048)
                continue
            if not hits and big:
                self.item('finger button', e, self.centre(e), 'use', [('large Use box with no known drawn button in it: Use only', None)], info)
            elif not hits:
                self.item('finger button', e, self.centre(e), 'ok', [], info + ['small button, pressed with the fingertip (the kind was tried 2026-12-20, not this one)'], sf & 2048)

    def cross_checks(self):
        """What the rules above can not see: a drawn button two Use boxes share with different outputs and no nearer one
        (ZonesToNearestButton), and usable buttons no rule listed (they were dropped without a word before 2026-12-25)."""
        for e in self.ents:   # IsDoorScanner
            if e.get('classname') == 'func_door' and int(e.get('spawnflags', '0') or 0) & 256 and 'retinal' in (e.get('targetname') or '').lower() and self.brush(e):
                self.item('finger button', e, self.centre(e), 'check', [('retina scanner built as a sliding door',
                    group('button:scanner', 'Retina scanners (Blue Shift)', 'Press it once with your fingertip and take the hand away: the scan runs to the end and the door opens.'))],
                    ['starts locked'] if int(e.get('spawnflags', '0') or 0) & 2048 else [])
        listed = {i['hammerid'] for i in self.items}
        usable = [e for e in self.ents if e.get('classname') in ('func_button', 'func_rot_button')
                  and int(e.get('spawnflags', '0') or 0) & 1024 and self.brush(e)]
        lever_btn = set()
        for d in self.ents:
            if d.get('classname') == 'func_door_rotating' and any(k['model'].lower().split('/')[-1] in self.lever_tab for k in self.kids(d)):
                near = sorted((length(sub(self.centre(b), vec(d.get('origin')))), b['hammerid']) for b in usable if b.get('hammerid'))
                if near and near[0][0] < 72:
                    lever_btn.add(near[0][1])
        for e in usable:
            if e.get('hammerid') not in listed and e.get('hammerid') not in lever_btn:
                self.item('finger button', e, self.centre(e), 'use', [('no rule lists this button: look at it', None)], [])
        # A finger button whose output works something that turns right behind it, with a model on it: a dial, wheel or lever
        # to the player (bm_c4a1a1 a2b_button was one, listed "ok" until 2026-12-28). Any model: the tables may lack it.
        for it in self.items:
            if it['kind'] not in ('finger button', 'big button'):
                continue
            e = next((b for b in usable if b.get('hammerid') and b.get('hammerid') == it['hammerid']), None)
            for t in sorted({t for _, t, i in e['_outputs'] if i in TURN_INPUTS} if e else ()):
                for r in self.by_name.get(t.lower(), []):
                    if r is e or r.get('classname') not in ('func_rot_button', 'momentary_rot_button', 'func_rotating', 'func_door_rotating'):
                        continue
                    km = [k['model'].lower().split('/')[-1] for k in self.kids(r) if length(sub(vec(k.get('origin')), self.centre(e))) < 16]
                    km = [m for m in km if m not in NOT_TURNED]
                    if km:
                        it['tier'] = 'check'
                        it['groups'] = sorted(set(it['groups']) | {group('button:turns:' + km[0], 'Buttons that turn a %s behind them' % km[0],
                            'Look what moves when you press it. If it is a dial, wheel or lever you would rather grab, mark it broken with a note.')})
                        it['reasons'].append('it works "%s" (%s) right behind it, which turns %s: a dial or lever to the player?' % (r.get('targetname'), r['classname'], km[0]))
        props = [(e['model'].lower().replace('\\', '/').split('/')[-1], vec(e.get('origin')), ent_angles(e)) for e in self.ents
                 if e.get('classname', '').startswith('prop_dynamic') and e.get('model', '').lower().endswith('.mdl')]
        props += [(n.split('/')[-1], o, a) for n, o, a in self.props]
        for n, po, pa in props:
            if n not in HAND[2]:
                continue
            mn, mx, slam = HAND[2][n]
            pf, pl, pu = axes(pa)
            c = add(add(add(po, pf, (mn[0] + mx[0]) / 2), pl, (mn[1] + mx[1]) / 2), pu, (mn[2] + mx[2]) / 2)
            boxes = []
            for e in usable:
                bb = self.brush(e)
                if not slam and max(bb[1][k] - bb[0][k] for k in range(3)) <= 32:
                    continue
                f, l, u = axes(ent_angles(e))
                v = sub(c, vec(e.get('origin')))
                q = (dot(v, f), dot(v, l), dot(v, u))
                d = math.sqrt(sum(max(bb[0][i] - q[i], q[i] - bb[1][i], 0) ** 2 for i in range(3)))
                if d <= 4 or length(sub(po, self.centre(e))) <= 4:
                    boxes.append((d, e))
            boxes.sort(key=lambda b: b[0])
            if len(boxes) > 1 and boxes[1][0] - boxes[0][0] <= 2 and sorted(boxes[0][1]['_outputs']) != sorted(boxes[1][1]['_outputs']):
                for it in self.items:
                    if it['hammerid'] in (boxes[0][1].get('hammerid'), boxes[1][1].get('hammerid')):
                        it['tier'], it['solo'] = 'check', True
                        it['reasons'].append('its drawn button lies as near to another Use box that does something else')

    # ---- breakable vents (ReadVent; a prop's health comes from its model, not the map)
    def vents(self):
        for e in self.ents:
            c, m = e.get('classname', ''), e.get('model', '').lower().split('/')[-1]
            prop = c.startswith('prop_physics')
            if not prop and c != 'func_breakable':
                continue
            n = m if prop else e.get('targetname', '').lower()
            if not ('vent' in n or 'grate' in n) or re.search(r'_piece|chunk|gib', n):
                continue
            how = 'Punch it with a flat hand, or hit it with the gun you hold. A slow touch should do nothing.'
            if prop:
                g = group('vent:prop', 'Vent covers (models)', how)
            else:
                g = group('vent:brush', 'Vent grates built into the map', how)
            self.item('vent', e, self.centre(e), 'check', [('breakable vent, smashed by hand', g)], [m] if prop else [], title='Vent cover' if prop else 'Vent grate')

    # ---- wall chargers
    def chargers(self):
        for e in self.ents:
            c = e.get('classname')
            if c in ('item_healthcharger', 'item_suitcharger'):
                n = 'Health' if 'health' in c else 'HEV'
                self.item('charger', e, vec(e.get('origin')), 'check', [('wall charger, worked by the palm',
                    group('charger:' + n.lower(), n + ' wall chargers', 'Rest a flat hand on it: it charges with ticks in that hand, and stops when you take the hand off.'))], [], title=n + ' charger')

    # ---- the orange rail trams' speed lever (vr_tram.cpp)
    def trams(self):
        for e in self.ents:
            if e.get('classname') == 'prop_train_awesome':
                f, l, u = axes(ent_angles(e))
                grip = add(add(add(vec(e.get('origin')), f, 8.64), l, -69.87), u, 72.6)
                self.item('tram lever', e, grip, 'check', [('orange rail tram, speed lever by hand',
                    group('tram', 'Orange rail trams: the T bar that sets the speed',
                          'Grab the bar with either hand. Push for forward, pull for reverse, middle to stop. Let go: it keeps driving. Look at how the glove sits on the bar.', TUNE_LEVER))], [])

    # ---- levers (PhysicalValveServerTick + ReadLever)
    def levers(self):
        self.button_levers()
        buttons = [(e, self.centre(e)) for e in self.ents if e.get('classname') == 'func_button'
                   and int(e.get('spawnflags', '0') or 0) & 1024]
        for d in self.ents:
            if d.get('classname') != 'func_door_rotating':
                continue
            bb = self.brush(d)
            if not bb:
                continue
            kids = self.children.get((d.get('targetname') or '#').lower(), [])
            kids = [k for k in kids if k.get('model', '').lower().endswith('.mdl')]
            if not kids:
                continue
            # A whole door is bigger, unless it carries a known lever handle.
            if (max(max(abs(v) for v in bb[0]), max(abs(v) for v in bb[1])) >= 40
                    and not any(k['model'].lower().split('/')[-1] in self.lever_tab for k in kids)):
                continue
            o = vec(d.get('origin'))
            sf = int(d.get('spawnflags', '0') or 0)
            best, bd = None, 72.0
            for b, c in buttons:
                if length(sub(c, o)) < bd:
                    best, bd = b, length(sub(c, o))
            if not best and sf & 256:
                best = d
            if self.knob_kid(d):
                continue   # a dial: knobs()
            km = kids[0].get('model', '').lower().split('/')[-1]
            lever_like = km in self.lever_tab or re.search(r'lever|handle|switch|breaker|throw', km)
            if not lever_like:
                continue
            if not best:
                self.item('lever', d, o, 'use', [('pivot with handle %s but no usable button within 72 u and not Use-opens: the hands leave it alone' % km, None)], [])
                continue
            if km not in self.lever_tab:
                self.item('lever', d, o, 'use', [('handle model %s not in kLeverModels: Use only' % km, None)], [])
                continue
            x, y, z, stick = self.lever_tab[km]
            reasons, info = self.new_lever(km, d), []
            off = LEVER_OFF.get(km)
            if km == 'jumpplatform_lever.mdl':
                # Of several handles the nearest to the pivot, as LeverChildOf (bm_c4a1b: one is 1300 u off).
                kids.sort(key=lambda k: length(sub(vec(k.get('origin')), o)))
                if pulled_stick(d):
                    reasons.append(('it goes over toward the platform: grip and pull, a shove away does nothing', None))
                else:
                    reasons.append(xen_stick())
            dist = float(d.get('distance', '90') or 90)
            if abs(dist) < 3 or abs(dist) > 270:
                reasons.append(('throw of %g deg: outside 3..270, the hands skip it' % dist, None))
            kf, kl, ku = axes(ent_angles(kids[0]))
            grip = add(add(add(vec(kids[0].get('origin')), kf, x), kl, y), ku, z)
            fe, le, ue = axes(ent_angles(d))
            ax = le if sf & 128 else fe if sf & 64 else ue
            g = sub(grip, o)
            g = sub(g, tuple(ax[i] * dot(g, ax) for i in range(3)))
            r = length(g)
            info.append('handle %s, grip %.0f u from the pivot, throw %g deg' % (km, r, dist))
            if r < 3 or r > 64:
                reasons.append(('grip %.0f u from the pivot axis (3..64 expected): wrong pivot / handle pairing?' % r, None))
            if best is d:
                info.append('pivot is its own Use target (Use-opens)')
            else:
                info.append('button %s %.0f u away' % (best.get('targetname') or '(unnamed)', bd))
                if int(best.get('spawnflags', '0') or 0) & 2048:
                    info.append('button starts locked (a script unlocks it)')
                near = [b for b, c in buttons if b is not best and length(sub(c, o)) < 72]
                if near and km == 'panel_leverhandle001a.mdl':
                    info.append('%d more buttons near; the right one fired headless (2026-12-22)' % len(near))
                elif near:
                    reasons.append(('%d more buttons within 72 u: the nearest one is taken, may be the wrong one' % len(near), None))
            if d.get('parentname') and not km.startswith('panel_'):
                pc = self.parent_class(d) or 'missing parent'
                reasons.append(('pivot parented to "%s" (%s): it moves' % (d['parentname'], pc),
                                group('lever:moving:' + pc, 'Lever pivots on a moving part (%s)' % pc)))
            if sf & 2048:
                info.append('pivot starts locked')
            if off:
                # On the game's Use anyway: the hand checks do not apply yet.
                info += ['when turned on: ' + t for t, _ in reasons]
                self.item('lever', d, grip, 'use', [(off, None)], info)
            else:
                self.item('lever', d, grip, 'check' if reasons else 'ok', reasons, info)

    # ---- suns and moons (panel "Round suns and moons": vr_godrays.cpp, hooks.cpp)
    def suns(self):
        by = {}
        for e in self.ents:
            c = e.get('classname', '')
            if c == 'newLight_Dir' and e.get('enablegodrays') == '1':
                by.setdefault('light', e)
            elif c == 'env_lensflare' and e.get('flaretype') == '1':
                by.setdefault('flare', e)
            elif c == 'env_sun':
                by.setdefault('glow', e)
            elif c == 'info_particle_system' and e.get('effect_name', '').lower() == 'oar_nightsky_moon':
                by.setdefault('moon', e)
        light, flare, glow, moon = (by.get(k) for k in ('light', 'flare', 'glow', 'moon'))
        disc = light is not None and float(light.get('diskradius', '0') or 0) > 0
        if not (moon or flare or disc or glow):
            return
        # The way to the sun: against the light's / flare's own angles.
        src = flare or (light if light and (disc or moon) and any(ent_angles(light)) else None) or glow or light or moon
        a = ent_angles(src)
        pitch = float(glow.get('pitch') or a[0]) if src is glow else a[0]
        up = abs((pitch + 180) % 360 - 180)   # mappers mix signs; no sun shines from below
        yaw = math.radians((a[1] + 180) % 360)
        el = math.radians(up)
        d = (math.cos(el) * math.cos(yaw), math.cos(el) * math.sin(yaw), math.sin(el))
        name = 'moon' if moon else 'sun'
        parts = [t for t, on in (('moon sprite', moon), ('god ray disc, radius %s' % (light or {}).get('diskradius'), disc),
                                 ('sun flare layers', flare), ('glow sprite (env_sun)', glow)) if on]
        xen = flare is not None and re.match(r'(bm_c4|bm_c5|bs_c4|as_c6)', self.name)
        if moon:
            key, label = 'sky:moon', 'Moon at the rocket launch'
        elif xen and self.name.startswith('bm_c4a2'):
            key, label = 'sky:gonarch', 'Xen sun, Gonarch maps'
        elif xen and self.name.startswith(('bm_c4a3', 'bm_c5')):
            key, label = 'sky:interloper', 'Xen sun, Interloper maps'
        elif xen:
            key, label = 'sky:xen', 'Xen sun, first Xen maps'
        elif flare or not disc:
            key, label = 'sky:addon', 'Surface sun with a flare or a glow sprite, addons'
        elif up < 30:
            key, label = 'sky:low', 'Surface sun low over the horizon'
        else:
            key, label = 'sky:high', 'Surface sun high in the sky'
        spot, clear = SKY_SPOTS.get(self.name), True
        if not spot:
            spot, clear = SkyView(self).best(d)
        info = ['drawn as: ' + ', '.join(parts), 'look %.0f deg up' % up]
        if not clear:
            info.append('no spot with a clear view found: fly up with noclip')
        eye = add(spot, (0, 0, 64))
        self.item('sun or moon', dict(src, targetname=name), eye, 'check', [('%s, kept round by the mod' % name,
                  group(key, label, 'Look at it, then turn and tilt your head until it is near the edge of the view. It must stay round and level.',
                        'DEBUG > GOD RAYS (developer rows) > Round suns and moons. Off = as in the flat game, to compare.'))], info, stand=spot)
        self.items[-1]['look'] = [round(v) for v in add(eye, d, 20000.0)]

# Standing spots with the sun in view, seen in a headless run.
SKY_SPOTS = {'bm_c2a2c': (-370, -1582, 58), 'bm_c4a2a': (-296, 1830, 3163), 'bm_c4a3a1': (-7680, 0, -94)}

class SkyView:
    """Floor spots of a map (nodes, items, starts) from which a direction ends
    in the sky. World brushes and displacements only: props are not looked at."""
    def __init__(self, m):
        up = lambda i, f: list(struct.iter_unpack(f, lump(m.bsp, i)))
        self.ents = m.ents
        self.planes, self.nodes, self.leaves = up(1, '<4fi'), up(5, '<3i6h2H2h'), up(10, '<ihH6h4Hhh')
        self.leafbrushes = [x[0] for x in up(17, '<H')]
        self.brushes, self.sides = up(18, '<3i'), up(19, '<Hhhh')
        self.texflags = [x[0] for x in up(6, '<64xi4x')]
        verts, edges, surf = up(3, '<3f'), up(12, '<2H'), up(13, '<i')
        faces, dv = up(7, '<HBBihhhh40x'), up(33, '<5f')
        self.disps = []
        for x in up(26, '<3f6iH138x'):
            start, first, power, face = x[:3], x[3], x[5], faces[x[9]]
            c = [verts[edges[s][0] if s >= 0 else edges[-s][1]] for (s,) in surf[face[3]:face[3] + 4]]
            k = min(range(4), key=lambda i: length(sub(c[i], start)))
            c, n, g = c[k:] + c[:k], 2 ** power, []
            for i in range(n + 1):
                l, r = add(c[0], sub(c[1], c[0]), i / n), add(c[3], sub(c[2], c[3]), i / n)
                for j in range(n + 1):
                    v = dv[first + i * (n + 1) + j]
                    g.append(add(add(l, sub(r, l), j / n), v[:3], v[3]))
            mid = tuple((min(p[i] for p in g) + max(p[i] for p in g)) / 2 for i in range(3))
            self.disps.append((mid, max(length(sub(p, mid)) for p in g), n, g))

    def clip(self, brush, o, d):
        """Entry distance of a ray into a solid brush and the side it hits."""
        first, num, contents = self.brushes[brush]
        if not contents & 1:
            return None
        t0, t1, hit = 0.0, 1e9, None
        for s in self.sides[first:first + num]:
            p = self.planes[s[0]]
            dist, dn = dot(p, o) - p[3], dot(p, d)
            if abs(dn) < 1e-9:
                if dist > 0:
                    return None
            elif dn < 0:
                if -dist / dn > t0:
                    t0, hit = -dist / dn, s
            else:
                t1 = min(t1, -dist / dn)
            if t0 > t1:
                return None
        return t0, hit

    def sky(self, o, d):
        stack, tested, best = [(0, 0.0, 60000.0)], set(), (1e9, None)
        while stack:
            n, a, b = stack.pop()
            if a > best[0]:
                continue
            if n < 0:
                leaf = self.leaves[-1 - n]
                for x in self.leafbrushes[leaf[11]:leaf[11] + leaf[12]]:
                    if x not in tested:
                        tested.add(x)
                        h = self.clip(x, o, d)
                        if h and h[0] < best[0]:
                            best = h
                continue
            nd = self.nodes[n]
            p = self.planes[nd[0]]
            dist, dn = dot(p, o) - p[3], dot(p, d)
            da, db = dist + dn * a, dist + dn * b
            near, far = (nd[1], nd[2]) if da >= 0 else (nd[2], nd[1])
            if da * db < 0:
                t = -dist / dn
                stack += [(far, t, b), (near, a, t)]
            else:
                stack.append((near, a, b))
        side = best[1]
        if not side or side[1] < 0 or not self.texflags[side[1]] & 6:   # SURF_SKY | SURF_SKY2D
            return False
        for mid, rad, n, g in self.disps:
            m = sub(mid, o)
            t = dot(m, d)
            if t < -rad or dot(m, m) - t * t > rad * rad:
                continue
            for i in range(n):
                for j in range(n):
                    q = i * (n + 1) + j
                    for A, B, C in ((g[q], g[q + 1], g[q + n + 2]), (g[q], g[q + n + 2], g[q + n + 1])):
                        e1, e2, s = sub(B, A), sub(C, A), sub(o, A)
                        h = cross(d, e2)
                        det = dot(e1, h)
                        if abs(det) < 1e-9:
                            continue
                        u, w = dot(s, h) / det, cross(s, e1)
                        v = dot(d, w) / det
                        if u >= 0 and v >= 0 and u + v <= 1 and 0 < dot(e2, w) / det < best[0]:
                            return False
        return True

    def best(self, d):
        """(floor position, sun in view): the widest open sky around the sun wins."""
        at = lambda want: [vec(e.get('origin')) for e in self.ents if want(e.get('classname', ''))]
        spots = at(lambda c: c in ('info_player_start', 'info_node') or c.startswith(('item_', 'weapon_'))) \
            or at(lambda c: c in ('env_cubemap', 'info_landmark')) or [(0.0, 0.0, 0.0)]
        flat = math.hypot(d[0], d[1]) or 1.0
        l = (-d[1] / flat, d[0] / flat, 0.0)
        u = cross(d, l)
        rays = [d]
        for x, y in ((.05, 0), (-.05, 0), (0, .05), (0, -.05), (.25, 0), (-.25, 0), (0, .25), (.25, .25), (-.25, .25)):
            r = add(add(d, l, x), u, y)
            rays.append(tuple(v / length(r) for v in r))
        top = (0, spots[0])
        for p in spots[::max(1, len(spots) // 150)]:
            o, n = add(p, (0, 0, 64)), 0
            if self.sky(o, d):
                n = 1 + sum(self.sky(o, r) for r in rays[1:])
            if n > top[0]:
                top = (n, p)
            if n == len(rays):
                break
        return add(top[1], (0, 0, 2)), top[0] > 0

# ---------------------------------------------------------------- main
GAME_ORDER = ['bm', 'bs', 'hc']

def pick_reps(items):
    """One representative per group: a preferred spot, else one whose only
    check reason is this group, campaign maps first."""
    order = lambda it: (it['gated'] or '_c0a0' in it['map'], GAME_ORDER.index(it['game']) if it['game'] in GAME_ORDER else 9, it['map'], it['name'])
    out = {}
    for key, label in GROUPS.items():
        members = sorted([it for it in items if key in it['groups']], key=order)
        if not members:
            continue
        pure = [it for it in members if it['groups'] == [key] and not it['solo']]
        pref = [it for it in members if it['id'] in PREFERRED]
        rep = (pref or pure or members)[0]
        how, tune = HOW.get(key, ('', ''))
        out[key] = {'label': label, 'how': how, 'tune': tune, 'rep': rep['id'], 'members': [it['id'] for it in members]}
    return out

def main():
    ap = argparse.ArgumentParser()
    steam = os.path.expanduser('~/.local/share/Steam/steamapps')
    ap.add_argument('--game-root', default=os.path.join(steam, 'common', 'Black Mesa'))
    ap.add_argument('--workshop', default=os.path.join(steam, 'workshop', 'content', '362890'))
    ap.add_argument('--json', help='write all items here')
    ap.add_argument('--maps', help='only maps matching this regex')
    ap.add_argument('--all', action='store_true', help='print ok items too')
    a = ap.parse_args()
    global HAND
    tables = load_tables()
    HAND = load_hand_tables()
    maps = find_maps(a.game_root, a.workshop, a.maps)
    items, errors = [], []
    for game, name, load in maps:
        try:
            m = Map(game, name, load(), tables)
            m.ladders(); m.valves(); m.levers(); m.knobs(); m.doors(); m.buttons(); m.cross_checks(); m.vents(); m.chargers(); m.trams(); m.suns()
            items += m.items
        except Exception as ex:   # one broken map must not stop the audit
            errors.append('%s/%s: %s' % (game, name, ex))
    ids = {}
    for it in items:   # unique ids (duplicate targetnames)
        n = ids.get(it['id'], 0)
        ids[it['id']] = n + 1
        if n:
            it['id'] += '#%d' % (n + 1)
    groups = pick_reps(items)
    if a.json:
        with open(a.json, 'w') as f:
            json.dump({'maps': len(maps), 'tables': {'rung_models': len(tables[0]), 'wheels': tables[1],
                       'levers': sorted(tables[2])}, 'errors': errors, 'groups': groups, 'items': items}, f, indent=1)
    from collections import Counter
    c = Counter((it['kind'], it['tier']) for it in items)
    print('%d maps; ' % len(maps) + ', '.join('%s %s %d' % (k, t, n) for (k, t), n in sorted(c.items())))
    chk = [it for it in items if it['tier'] == 'check']
    solo = [it for it in chk if it['solo']]
    print('check: %d spots = %d test groups + %d spots with own geometry reasons (%d of them also in a group)'
          % (len(chk), len(groups), len(solo), sum(1 for it in solo if it['groups'])))
    for key, g in sorted(groups.items()):
        print('group %-34s %2d spots, test %s' % (key, len(g['members']), g['rep']))
    for it in items:
        if a.all or it['tier'] != 'ok':
            print('%-5s %-6s %-3s %-16s %-28s %s' % (it['tier'], it['kind'], it['game'], it['map'], it['name'][:28], it['setpos']))
            for r in it['reasons']:
                print('        ! ' + r)
    for e in errors:
        print('ERROR', e)

if __name__ == '__main__':
    main()
