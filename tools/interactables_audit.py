#!/usr/bin/env python3
# interactables_audit.py: offline audit of every ladder, valve and lever the
# VR hands can grab, in every map of Black Mesa and the installed addons.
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
# (valves, levers) when those change.
import argparse, glob, json, lzma, math, os, re, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, '..', 'src')

# ---------------------------------------------------------------- tables from the C++ source
def load_tables():
    lad = open(os.path.join(SRC, 'vr_ladder_rungs.cpp')).read()
    arrays = {a: [float(x.rstrip('f')) for x in re.findall(r'-?[\d.]+f?', b)]
              for a, b in re.findall(r'const float (k\w+)\[\] = \{([^}]*)\}', lad)}
    rungs = {}
    for m in re.findall(r'\{ "(props[^"]+\.mdl)", (true|false), ([-\d.f]+), ([-\d.f]+), ([-\d.f]+), ([-\d.f]+), (\d+)(?:, (k\w+))? \}', lad):
        lx = m[1] == 'true'
        dep, half, z0, st = [float(x.rstrip('f')) for x in m[2:6]]
        c = int(m[6])
        zs = arrays[m[7]] if m[7] else [z0 + st * i for i in range(c)]
        rungs['models/' + m[0]] = (lx, dep, half, zs)
    val = open(os.path.join(SRC, 'vr_valves.cpp')).read()
    wheels = re.findall(r'\{ "([\w.]+\.mdl)", [-\d.f]+, [-\d.f]+, [-\d.f]+, [-\d.f]+ \}', val)
    levers = {}
    for n, x, y, z, stick in re.findall(r'\{ "([\w.]+\.mdl)", ([-\d.f]+), ([-\d.f]+), ([-\d.f]+), (true|false) \}', val):
        levers[n] = (float(x.rstrip('f')), float(y.rstrip('f')), float(z.rstrip('f')), stick == 'true')
    if not rungs or not wheels or not levers:
        sys.exit('could not read the model tables from src/ (format changed?)')
    return rungs, wheels, levers

# Valve-class entities that only drive scripted props (flying Xen creatures,
# the bm_c4a1c1 teleporter crystals the console buttons turn by script).
RIG = re.compile(r'harrier|manta|boid|teleporter_focus')

# Lever kinds the mod keeps on the game's Use for now (ReadLever).
LEVER_OFF = {'panel_leverhandle001a.mdl': 'substation breaker: on Use until the mirrored bar line is fixed'}
LEVER_DEV = {True: 'Xen stick lever: physical only with the developer row PhysicalXenLevers'}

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
def group(key, label):
    GROUPS.setdefault(key, label)
    return key

# Table entries measured offline but not tried in a headset yet: their spots
# stay "check" (one group per model). Drop a name here once it is tested.
UNTESTED_MODELS = {'bs_pipe_valvewheel_big.mdl', 'metal_pipe_001b_valve_handle.mdl', 'gasworks_64_ladder_top.mdl'}

# Preferred representatives (already being worked on / easy to reach).
PREFERRED = {
    'bm:bm_c3a2b:ladder:fireescape_ladder',
    'bm:bm_c1a2a:ladder:ceiling_hatch_ladder',
    'bm:bm_c1a2c:ladder:ladder_elevatorshaft',
    'bm:bm_c1a2c:valve:mrb_crank',
}

PARENT_KIND = {'func_door': 'slide', 'func_movelinear': 'slide', 'func_door_rotating': 'swing', 'func_rotating': 'swing',
               'func_physbox': 'physbox', 'func_physbox_multiplayer': 'physbox', 'func_tracktrain': 'train', 'func_train': 'train'}
PARENT_LABEL = {'slide': 'a part that slides (func_door / func_movelinear: drop-down fire escapes, sliding ladders)',
                'swing': 'a part that swings (hatches, trapdoors)', 'physbox': 'a physics brush (func_physbox)',
                'train': 'a train / lift (func_tracktrain / func_train)'}
FREE_INPUTS = {'enablemotion', 'wake', 'break', 'enabledamageforces'}

# ---------------------------------------------------------------- one map
class Map:
    def __init__(self, game, name, b, tables):
        self.game, self.name = game, name
        self.rung_tab, self.wheels, self.lever_tab = tables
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
            if x.get('classname') != 'func_door_rotating' or pn not in self.spawn_open:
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

    def item(self, kind, e, pos, tier, reasons, info):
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
            'game': self.game, 'map': self.name, 'kind': kind, 'name': name or '(unnamed)',
            'hammerid': e.get('hammerid', ''), 'pos': [round(v) for v in pos],
            'setpos': 'setpos %d %d %d' % (round(pos[0]), round(pos[1]), round(pos[2])),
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

    # ---- levers (PhysicalValveServerTick + ReadLever)
    def levers(self):
        buttons = [(e, self.centre(e)) for e in self.ents if e.get('classname') == 'func_button'
                   and int(e.get('spawnflags', '0') or 0) & 1024]
        for d in self.ents:
            if d.get('classname') != 'func_door_rotating':
                continue
            bb = self.brush(d)
            if not bb or max(max(abs(v) for v in bb[0]), max(abs(v) for v in bb[1])) >= 40:
                continue
            kids = self.children.get((d.get('targetname') or '#').lower(), [])
            kids = [k for k in kids if k.get('model', '').lower().endswith('.mdl')]
            if not kids:
                continue
            o = vec(d.get('origin'))
            sf = int(d.get('spawnflags', '0') or 0)
            best, bd = None, 72.0
            for b, c in buttons:
                if length(sub(c, o)) < bd:
                    best, bd = b, length(sub(c, o))
            if not best and sf & 256:
                best = d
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
            reasons, info = [], []
            off = LEVER_OFF.get(km) or (LEVER_DEV[True] if stick else None)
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
                if near:
                    reasons.append(('%d more buttons within 72 u: the nearest one is taken, may be the wrong one' % len(near), None))
            if d.get('parentname'):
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

# ---------------------------------------------------------------- main
GAME_ORDER = ['bm', 'bs', 'hc']

def pick_reps(items):
    """One representative per group: a preferred spot, else one whose only
    check reason is this group, campaign maps first."""
    order = lambda it: (GAME_ORDER.index(it['game']) if it['game'] in GAME_ORDER else 9, it['map'], it['name'])
    out = {}
    for key, label in GROUPS.items():
        members = sorted([it for it in items if key in it['groups']], key=order)
        if not members:
            continue
        pure = [it for it in members if it['groups'] == [key] and not it['solo']]
        pref = [it for it in members if it['id'] in PREFERRED]
        rep = (pref or pure or members)[0]
        out[key] = {'label': label, 'rep': rep['id'], 'members': [it['id'] for it in members]}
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
    tables = load_tables()
    maps = find_maps(a.game_root, a.workshop, a.maps)
    items, errors = [], []
    for game, name, load in maps:
        try:
            m = Map(game, name, load(), tables)
            m.ladders(); m.valves(); m.levers()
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
