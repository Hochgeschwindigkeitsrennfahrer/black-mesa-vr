#!/usr/bin/env python3
# button_audit.py: offline audit of every usable func_button (spawnflag 1024)
# in every map of Black Mesa and the installed addons, as the finger press
# sorts them (vr_valves.cpp PhysicalButtonServerTick):
#   small  Use box at most 32 u a side: pressed by finger at the box
#   big / huge  larger: left to Use, unless known drawn buttons sit in it
#          (src/vr_button_models.h, origin within 4 u of the box): then
#          one finger zone per drawn button ("zones" below)
# Lever and valve-wheel buttons are left out, as in the mod.
#
# Slam models (palm-sized buttons) make a box of any size a flat-hand button
# when their drawn button is in it (box centre or the prop's
# origin within 4 u of it); "slam" in the json lists them.
#
#   python3 -I tools/button_audit.py [MAP_REGEX] [--json OUT.json]
#
# Per map: zones / big buttons with zones; compare with the game's
# "Physical buttons: ... zone(s) at drawn buttons in N Use box(es)"
# log line. The json lists every button with its Use box size and every
# model drawn in it (cands), for finding new button models.
import glob, math, os, re, struct, sys, json
from collections import Counter, defaultdict
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import interactables_audit as A
_src = open(os.path.join(HERE, '..', 'src', 'vr_button_models.h')).read()
BUTTON_MODELS = re.findall(r'\{ "([\w.]+\.mdl)",', _src)
# Palm-sized ones (slam = true): name -> box centre in the model's frame.
# Fields after the slam flag (recess, top, ...) may follow.
SLAM = {}
for n, a, b in re.findall(r'\{ "([\w.]+\.mdl)", \{([^}]*)\}, \{([^}]*)\}, true\b', _src):
    v = [[float(x.strip().rstrip('f')) for x in t.split(',')] for t in (a, b)]
    SLAM[n] = [(v[0][i] + v[1][i]) / 2 for i in range(3)]
if not SLAM:
    sys.exit('no slam models read from src/vr_button_models.h: its layout changed, fix the pattern above')

BIG, MAXB = 32.0, 64.0
steam = os.path.expanduser('~/.local/share/Steam/steamapps')
ROOT = os.path.join(steam, 'common', 'Black Mesa')
WS = os.path.join(steam, 'workshop', 'content', '362890')

# ---- model index (every non-map VPK + loose files)
MDL = {}
for p in sorted(glob.glob(os.path.join(ROOT, 'bms', '*_dir.vpk'))) + \
         sorted(glob.glob(os.path.join(WS, '*', '**', '*_dir.vpk'), recursive=True)):
    if 'maps' in os.path.basename(p):
        continue
    for k, v in A.vpk_index(p).items():
        if k.endswith('.mdl'):
            MDL.setdefault(k, v)
_mcache = {}
def mdl_box(name):
    name = name.lower().replace('\\', '/')
    if name in _mcache:
        return _mcache[name]
    d = None
    if name in MDL:
        d = A.vpk_read(MDL[name])
    else:
        for base in [os.path.join(ROOT, 'bms')]:
            f = os.path.join(base, name)
            if os.path.exists(f):
                d = open(f, 'rb').read()
    r = None
    if d and d[:4] == b'IDST':
        hmn, hmx, vmn, vmx = [struct.unpack_from('<3f', d, o) for o in (104, 116, 128, 140)]
        r = (vmn, vmx) if any(vmx[i] - vmn[i] > 0 for i in range(3)) else (hmn, hmx)
    _mcache[name] = r
    return r

def rot_size(box, ang):
    """World axis-aligned size of a local box turned by angles."""
    f, r, u = A.axes(ang)
    pts = []
    for x in (box[0][0], box[1][0]):
        for y in (box[0][1], box[1][1]):
            for z in (box[0][2], box[1][2]):
                pts.append(tuple(f[i] * x - r[i] * y + u[i] * z for i in range(3)))
    mn = [min(p[i] for p in pts) for i in range(3)]
    mx = [max(p[i] for p in pts) for i in range(3)]
    return mn, mx

# ---- brush faces -> visible vertex box
def bsp_geom(b):
    L = lambda i: A.lump(b, i)
    verts = L(3); edges = L(12); surf = L(13); faces = L(7); texinfo = L(6); texdata = L(2)
    strtab = L(44); strdat = L(43); models = L(14)
    def texname(ti):
        td = struct.unpack_from('<i', texinfo, ti * 72 + 68)[0]
        sid = struct.unpack_from('<i', texdata, td * 32 + 12)[0]
        off = struct.unpack_from('<i', strtab, sid * 4)[0]
        return strdat[off:strdat.index(b'\0', off)].decode('latin1').lower()
    def visible_box(mi):
        ff, nf = struct.unpack_from('<ii', models, mi * 48 + 40)
        pts, texs = [], set()
        for fi in range(ff, ff + nf):
            o = fi * 56
            fe, ne, ti = struct.unpack_from('<ihh', faces, o + 4)
            if ti < 0:
                continue
            t = texname(ti)
            texs.add(t)
            if t.startswith('tools/') or 'nodraw' in t or 'invisible' in t or 'trigger' in t or 'clip' in t:
                continue
            for k in range(fe, fe + ne):
                se = struct.unpack_from('<i', surf, k * 4)[0]
                v = struct.unpack_from('<HH', edges, abs(se) * 4)[0 if se >= 0 else 1]
                pts.append(struct.unpack_from('<3f', verts, v * 12))
        if not pts:
            return None, texs
        return ([min(p[i] for p in pts) for i in range(3)], [max(p[i] for p in pts) for i in range(3)]), texs
    return visible_box

def size(box):
    return [round(box[1][i] - box[0][i], 1) for i in range(3)]

def main():
    args = sys.argv[1:]
    out = None
    if '--json' in args:
        out = args[args.index('--json') + 1]
        del args[args.index('--json'):args.index('--json') + 2]
    only = args[0] if args else None
    tables = A.load_tables()
    wheel_models = set(m.lower() for m in tables[1])
    rows, errors = [], []
    for game, name, load in A.find_maps(ROOT, WS, only):
        try:
            b = load()
            m = A.Map(game, name, b, tables)
            vis = bsp_geom(b)
        except Exception as ex:
            errors.append('%s/%s: %s' % (game, name, ex)); continue
        # lever pivots (LeverButtons): small func_door_rotating with a child model
        pivots = []
        for d in m.ents:
            if d.get('classname') != 'func_door_rotating':
                continue
            bb = m.brush(d)
            if not bb or max(max(abs(v) for v in bb[0]), max(abs(v) for v in bb[1])) >= 40:
                continue
            if any(k.get('model', '').lower().endswith('.mdl') for k in m.children.get((d.get('targetname') or '#').lower(), [])):
                pivots.append(A.vec(d.get('origin')))
        wheels = [A.vec(e.get('origin')) for e in m.ents if e.get('classname', '').startswith('prop_dynamic')
                  and e.get('model', '').lower().split('/')[-1] in wheel_models]
        # every drawn model with a world position
        models = []
        for e in m.ents:
            mdl = e.get('model', '').lower()
            if mdl.endswith('.mdl') and e.get('classname', '').startswith(('prop_', 'func_', 'item_')) :
                models.append((mdl, A.vec(e.get('origin')), A.ent_angles(e), e))
        for mdl, o, a in m.props:
            models.append((mdl, o, a, None))
        buttons = [e for e in m.ents if e.get('classname') in ('func_button', 'func_rot_button')
                   and int(e.get('spawnflags', '0') or 0) & 1024]
        lever_btn = set()
        for p in pivots:
            best, bd = None, 72.0
            for e in buttons:
                c = m.centre(e)
                if c and A.length(A.sub(c, p)) < bd:
                    best, bd = id(e), A.length(A.sub(c, p))
            if best:
                lever_btn.add(best)
        for e in buttons:
            bb = m.brush(e)
            if not bb:
                continue
            o = A.vec(e.get('origin'))
            usz = size(bb)
            mi = int(e['model'][1:]) if e.get('model', '').startswith('*') else None
            # world box of the Use box (brush lump bounds are world space for origin-less brushes)
            c = m.centre(e)
            kids = m.descendant_models(e)
            why = None
            if id(e) in lever_btn:
                why = 'lever'
            elif any(A.length(A.sub(w, c)) < max(usz) / 2 + 16 for w in wheels) or any(k in wheel_models for k in kids):
                why = 'wheel'
            elif any('lever' in k for k in kids):
                why = 'lever-child'
            cur = 'small' if max(usz) <= BIG else ('big' if max(usz) <= MAXB else 'huge')
            # what is drawn: own visible faces, parented models, models whose box centre is in the Use box
            vb, texs = vis(mi) if mi is not None else (None, set())
            if e.get('rendermode') == '10':
                vb = None
            cands = []
            if vb:
                cands.append(('brush', size(vb), ''))
            slam = []
            half = [usz[i] / 2 + 4 for i in range(3)]
            for mdl, mo, ma, me in models:
                if (short := mdl.replace('\\', '/').split('/')[-1]) in SLAM:
                    l = SLAM[short]
                    f, left, u = A.axes(ma)   # y = left
                    zc = [mo[i] + f[i] * l[0] + left[i] * l[1] + u[i] * l[2] for i in range(3)]
                    gap = lambda q: A.length([max(0, abs(q[i] - c[i]) - usz[i] / 2) for i in range(3)])
                    if gap(mo) <= 4 or gap(zc) <= 4:
                        slam.append((short, [round(x) for x in zc]))
                mb = mdl_box(mdl)
                if not mb:
                    continue
                pn = (me.get('parentname', '') if me else '').split(',')[0].lower()
                parented = pn and pn == (e.get('targetname') or '#').lower()
                mn, mx = rot_size(mb, ma)
                inside = all(abs(mo[i] - c[i]) <= half[i] for i in range(3))
                if parented or inside:
                    cands.append(('child' if parented else ('static' if me is None else me.get('classname')),
                                  [round(mx[i] - mn[i], 1) for i in range(3)], mdl))
            # the drawn button = the smallest candidate (a panel behind it is bigger)
            drawn = max(cands, key=lambda x: max(x[1])) if cands else None
            new = None
            if drawn:
                new = 'small' if max(drawn[1]) <= BIG else ('big' if max(drawn[1]) <= MAXB else 'huge')
            rows.append(dict(game=game, map=name, name=e.get('targetname', ''), cls=e['classname'], hammer=e.get('hammerid', ''),
                             centre=[round(x) for x in c], use=usz, now=cur, skip=why, drawn=drawn, new=new,
                             cands=cands, slam=slam, texs=sorted(texs)[:4], locked=bool(int(e.get('spawnflags', '0') or 0) & 2048)))
    if out:
        json.dump(dict(rows=rows, errors=errors), open(out, 'w'), indent=1)
    live = [r for r in rows if not r['skip']]
    print('%d buttons (%d lever/wheel left out); Use box: %s' % (len(rows), len(rows) - len(live),
          ', '.join('%s %d' % kv for kv in sorted(Counter(r['now'] for r in live).items()))))
    per = defaultdict(lambda: [0, 0])
    for r in live:
        if r['now'] == 'small' and not r['slam']:
            continue
        z = r['slam'] if r['now'] == 'small' else [c for c in r['cands'] if c[2].split('/')[-1] in BUTTON_MODELS] or r['slam']
        if z:
            per[(r['game'], r['map'])][0] += len(z)
            per[(r['game'], r['map'])][1] += 1
    for (g, m), (z, b) in sorted(per.items()):
        print('%-14s %-16s %3d zone(s) in %d Use box(es)' % (g, m, z, b))
    for x in errors:
        print('ERROR', x)

if __name__ == '__main__':
    main()
