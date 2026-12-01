#!/usr/bin/env python3
"""Audit a mod's gun models against Black Mesa's: what the automatic gun pose (src/vm_autopose.cpp) will do.

    python3 -I tools/vm_autopose_audit.py MOD_FOLDER [MOD_FOLDER...] [--bms BLACK_MESA/bms] [--scale S]

MOD_FOLDER is an addon's game folder (e.g. .../workshop/content/362890/2424633574/bshift). Gun models are taken
the way the engine finds them, roughly: loose models/weapons/, then custom/*/, then the folder's *_dir.vpk files;
a gun the mod does not ship comes from Black Mesa (nothing to do). The reference is measured from Black Mesa's own
bms_models_dir.vpk, and compared with the table compiled into vm_autopose.cpp: a mismatch means a game update
changed a gun model -> regenerate the table (tools/vm_autopose_ref.py --cpp).

Per gun: the barrel turn (ax/ay, degrees) and the fist move (ox/oy/oz, pose-table units = model units) the game
applies, the move in cm at the default gun scale (--scale, ViewmodelScale 0.68; shotgun 0.64, .357 x1.15) and
the verdict as in the game log (applied / out of range / below the minimum / hand-tuned for this game).
"""
import glob
import math
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vpk  # noqa: E402
from vm_autopose_ref import WEAPONS, measure  # noqa: E402

# Mirrors vm_autopose.h / vr.cpp.
MAX_ANGLE, MAX_MOVE = 8.0, 8.0
MIN_ANGLE, MIN_MOVE = 0.25, 0.5
# Game folder -> weapon keys with hand tuning in VR::ClassifyViewmodel (kept unless GunAutoPose = All mod guns).
HAND_TUNED = {'bshift': {'mp5', 'shotgun', 'crossbow', '357'}}

DEFAULT_BMS = os.path.expanduser('~/.local/share/Steam/steamapps/common/Black Mesa/bms')
SRC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'src', 'vm_autopose.cpp')


def compiled_reference():
    """kReference rows from vm_autopose.cpp: key -> checksum."""
    out = {}
    try:
        text = open(SRC).read()
    except OSError:
        return out
    for m in re.finditer(r'\{\s*"(\w+)",\s*(-?\d+),\s*"', text):
        out[m.group(1)] = int(m.group(2))
    return out


def find_models(folder, wanted):
    """{file name: (source label, bytes)} for wanted v_*.mdl names, first hit wins."""
    found = {}

    def take(name, label, read):
        if name not in found:
            try:
                found[name] = (label, read())
            except (OSError, KeyError):
                pass

    for name in wanted:
        p = os.path.join(folder, 'models', 'weapons', name)
        if os.path.isfile(p):
            take(name, 'loose', lambda p=p: open(p, 'rb').read())
    for cdir in sorted(glob.glob(os.path.join(folder, 'custom', '*'))):
        for name in wanted:
            p = os.path.join(cdir, 'models', 'weapons', name)
            if os.path.isfile(p):
                take(name, 'custom/' + os.path.basename(cdir), lambda p=p: open(p, 'rb').read())
    for vpath in sorted(glob.glob(os.path.join(folder, '*_dir.vpk'))):
        try:
            ents, dirend, d = vpk.read_dir(vpath)
        except (OSError, AssertionError, ValueError):
            continue
        for name in wanted:
            key = 'models/weapons/' + name
            if key in ents:
                take(name, os.path.basename(vpath),
                     lambda vpath=vpath, ents=ents, dirend=dirend, d=d, key=key: vpk.get(vpath, ents, dirend, d, key))
    return found


def correction(ref, mod):
    """Mirror of vm_autopose::Correction: (angle ok?, dax, day, position ok?, dox, doy, doz, notes)."""
    notes = []
    angle = pos = False
    dax = day = dox = doy = doz = 0.0
    yaw = pitch = 0.0
    if ref['att'] and mod['att'] and ref['att'][0] == mod['att'][0]:
        yaw, pitch = ref['att'][1] - mod['att'][1], ref['att'][2] - mod['att'][2]
        day, dax = yaw, pitch
        if abs(yaw) <= MAX_ANGLE and abs(pitch) <= MAX_ANGLE:
            angle = max(abs(yaw), abs(pitch)) >= MIN_ANGLE
            if not angle:
                notes.append('turn below minimum')
        else:
            notes.append('turn OUT OF RANGE')
    else:
        notes.append('no common barrel attachment')
    if ref['fist'] and mod['fist']:
        f = list(mod['fist'])
        if angle or (ref['att'] and mod['att'] and abs(yaw) <= MAX_ANGLE and abs(pitch) <= MAX_ANGLE):
            cy, sy = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
            f[0], f[1] = f[0] * cy - f[1] * sy, f[0] * sy + f[1] * cy
            cp, sp = math.cos(math.radians(pitch)), math.sin(math.radians(pitch))
            f[0], f[2] = f[0] * cp - f[2] * sp, f[0] * sp + f[2] * cp
        mx, my, mz = (ref['fist'][i] - f[i] for i in range(3))
        dox, doy, doz = -mx, my, -mz
        if max(abs(mx), abs(my), abs(mz)) <= MAX_MOVE:
            pos = math.sqrt(mx * mx + my * my + mz * mz) >= MIN_MOVE
            if not pos:
                notes.append('move below minimum')
        else:
            notes.append('move OUT OF RANGE')
    else:
        notes.append('no fist bones')
    return angle, dax, day, pos, dox, doy, doz, notes


def gun_scale(key, base):
    s = 0.64 if key == 'shotgun' else base
    if key == '357':
        s *= 1.15
    return min(max(s, 0.2), 1.5)


def main(argv):
    bms = DEFAULT_BMS
    base_scale = 0.68
    folders = []
    i = 1
    while i < len(argv):
        if argv[i] == '--bms':
            bms = argv[i + 1]
            i += 2
        elif argv[i] == '--scale':
            base_scale = float(argv[i + 1])
            i += 2
        else:
            folders.append(argv[i])
            i += 1
    if not folders:
        print(__doc__)
        return 2
    names = [base + '.mdl' for _, base in WEAPONS]
    bm_models = find_models(bms, names)
    compiled = compiled_reference()
    ref = {}
    stale = []
    for key, base in WEAPONS:
        hit = bm_models.get(base + '.mdl')
        if not hit:
            continue
        ref[key] = measure(base + '.mdl', hit[1])
        if ref[key] and compiled.get(key) not in (None, ref[key]['checksum']):
            stale.append('%s (vpk %d, compiled %d)' % (key, ref[key]['checksum'], compiled[key]))
    if stale:
        print('WARNING: Black Mesa gun models differ from the compiled reference table: %s.' % ', '.join(stale))
        print('         Regenerate: python3 -I tools/vm_autopose_ref.py <extracted bms models> --cpp\n')

    for folder in folders:
        folder = folder.rstrip('/')
        game = os.path.basename(folder).lower()
        tuned = HAND_TUNED.get(game, set())
        mod_models = find_models(folder, names)
        print('== %s (%s): %d of %d guns ship their own model' % (game, folder, len(mod_models), len(names)))
        for key, base in WEAPONS:
            hit = mod_models.get(base + '.mdl')
            if not hit:
                continue
            r, m = ref.get(key), measure(base + '.mdl', hit[1])
            label = '%-8s %-24s' % (key, hit[0])
            if m is None:
                print('  %s no idle sequence: no auto pose' % label)
                continue
            if r is None:
                print('  %s no Black Mesa reference' % label)
                continue
            if m['checksum'] == r['checksum']:
                print('  %s same model as Black Mesa: nothing to do' % label)
                continue
            angle, dax, day, pos, dox, doy, doz, notes = correction(r, m)
            s = gun_scale(key, base_scale)
            cm = math.sqrt(dox * dox + doy * doy + doz * doz) * s * 2.54
            if key in tuned:
                verdict = 'hand-tuned for this game (applied only with "All mod guns")'
            elif angle or pos:
                verdict = 'applied'
            else:
                verdict = 'nothing to apply'
            print('  %s turn ax %+5.2f ay %+5.2f deg | move ox %+5.2f oy %+5.2f oz %+5.2f (%.1f cm) | %s%s' % (
                label, dax, day, dox, doy, doz, cm, verdict, ('; ' + ', '.join(notes)) if notes else ''))
        print()
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
