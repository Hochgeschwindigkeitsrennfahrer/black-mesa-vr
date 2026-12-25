#!/usr/bin/env python3
"""Idle pose of viewmodels for the automatic per-mod gun pose fallback (src/vm_autopose.cpp).

Poses each v_<weapon>.mdl at its idle sequence, cycle 0 (tools/mdl_anim.py, same as the in-game
decoder), and prints the barrel attachment direction (yaw/pitch, degrees; model space: x forward,
y left, z up) and the fist centre (R_Wrist + R_Middle1-3 average, model units).

    python3 -I tools/vm_autopose_ref.py DIR [--cpp]     # DIR holds models/weapons/v_*.mdl

Black Mesa's own models are the reference: --cpp prints the kReference table for vm_autopose.cpp.
Run it on a mod's extracted models to see what the fallback will do there (compare by hand).
"""
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mdl_anim import Model, mul, _cstr  # noqa: E402

# Weapon key (VR::ClassifyViewmodel numpadKey) -> model file. The guns, and the crowbar (its fist
# only, it has no barrel attachment: Juniez's Classic Weapons Pack holds it 3 units lower and 1.7
# further forward). The grenade, snark, satchel and tripmine have their own hold code.
WEAPONS = [('glock', 'v_glock'), ('357', 'v_357'), ('mp5', 'v_mp5'), ('shotgun', 'v_shotgun'),
           ('crossbow', 'v_crossbow'), ('rpg', 'v_rpg'), ('gauss', 'v_gauss'), ('gluon', 'v_egon'),
           ('hgun', 'v_hgun'), ('crowbar', 'v_crowbar')]
ATTACHMENTS = ('muzzle', 'bolt_spawn', 'fire01')
FIST = ('r_wrist', 'r_middle1', 'r_middle2', 'r_middle3')


def attachments(m):
    d, I = m.d, m.I
    n, idx = I(240), I(244)
    out = {}
    for k in range(n):
        o = idx + k * 92
        f = struct.unpack_from('<12f', d, o + 12)
        out[_cstr(d, o + I(o)).lower()] = (I(o + 8), [list(f[0:4]), list(f[4:8]), list(f[8:12])])
    return out


def idle_seq(m):
    if 'idle1' in m.seq_index:
        return 'idle1'
    for s in m.seqs:
        if s['label'].lower().startswith('idle'):
            return s['label']
    return None


def measure(path, data=None):
    m = Model(path, data)
    seq = idle_seq(m)
    if seq is None:
        return None
    P = m.pose(seq, 0.0)
    r = {'checksum': m.I(8), 'seq': seq, 'att': None, 'fist': None}
    att = attachments(m)
    for name in ATTACHMENTS:
        if name in att:
            b, L = att[name]
            A = mul(P[b], L)
            f = (A[0][0], A[1][0], A[2][0])
            r['att'] = (name, math.degrees(math.atan2(f[1], f[0])),
                        math.degrees(math.atan2(f[2], math.hypot(f[0], f[1]))))
            break
    if all(n in m.bone_index for n in FIST):
        c = [0.0, 0.0, 0.0]
        for n in FIST:
            M = P[m.bone_index[n]]
            for i in range(3):
                c[i] += M[i][3] * 0.25
        r['fist'] = tuple(c)
    return r


def main(argv):
    root = argv[1]
    cpp = '--cpp' in argv
    for key, base in WEAPONS:
        path = os.path.join(root, 'models', 'weapons', base + '.mdl')
        if not os.path.exists(path):
            continue
        r = measure(path)
        if r is None:
            print('// %s: no idle sequence' % key if cpp else '%-8s no idle sequence' % key)
            continue
        att = r['att'] or ('', 0.0, 0.0)
        fist = r['fist'] or (0.0, 0.0, 0.0)
        if cpp:
            print('    { "%s", %d, "%s", %.3ff, %.3ff, %s, { %.3ff, %.3ff, %.3ff } },' % (
                key, r['checksum'], att[0], att[1], att[2], 'true' if r['fist'] else 'false', *fist))
        else:
            print('%-8s checksum %11d seq %-6s att %-10s yaw %+6.2f pitch %+6.2f fist %s' % (
                key, r['checksum'], r['seq'], att[0] or '-', att[1], att[2],
                '(%.2f %.2f %.2f)' % fist if r['fist'] else '-'))


if __name__ == '__main__':
    main(sys.argv)
