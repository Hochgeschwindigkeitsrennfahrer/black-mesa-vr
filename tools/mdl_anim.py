#!/usr/bin/env python3
"""Offline Source MDL (v48, Black Mesa / Blue Shift) skeleton + animation evaluator.

Decodes a viewmodel's bones, sequences, events and bodyparts from the .mdl alone (animation data inline, no .ani)
and poses the skeleton at any sequence/cycle the way the engine does (CalcPoseSingle, no blends, autolayers or
procedural bones). Used to bake reload-clip hand poses and to measure mesh centres without running the game.

    python3 -I tools/mdl_anim.py MODEL.mdl info
    python3 -I tools/mdl_anim.py MODEL.mdl rel SEQ CYCLE BONE_A BONE_B    # inv(A) * B, model units
    python3 -I tools/mdl_anim.py MODEL.mdl track SEQ BONE [STEPS]          # bone origin over the clip
    python3 -I tools/mdl_anim.py MODEL.mdl centre BONE                      # rigid-vertex centre/extent in the bone's frame
"""
import math
import struct
import sys

STUDIO_ANIM_RAWPOS = 0x01
STUDIO_ANIM_RAWROT = 0x02
STUDIO_ANIM_ANIMPOS = 0x04
STUDIO_ANIM_ANIMROT = 0x08
STUDIO_ANIM_DELTA = 0x10
STUDIO_ANIM_RAWROT2 = 0x20


def _cstr(d, o):
    e = d.index(b'\0', o)
    return d[o:e].decode('latin1')


def _f16(h):
    return struct.unpack('<e', struct.pack('<H', h))[0]


def angle_quat(x, y, z):
    sy, cy = math.sin(z * 0.5), math.cos(z * 0.5)
    sp, cp = math.sin(y * 0.5), math.cos(y * 0.5)
    sr, cr = math.sin(x * 0.5), math.cos(x * 0.5)
    srcp, crsp = sr * cp, cr * sp
    crcp, srsp = cr * cp, sr * sp
    return (srcp * cy - crsp * sy, crsp * cy + srcp * sy, crcp * sy - srsp * cy, crcp * cy + srsp * sy)


def quat_blend(p, q, t):
    # QuaternionAlign + QuaternionBlendNoAlign
    a = sum((p[i] - q[i]) ** 2 for i in range(4))
    b = sum((p[i] + q[i]) ** 2 for i in range(4))
    if a > b:
        q = tuple(-v for v in q)
    s = 1.0 - t
    r = [p[i] * s + q[i] * t for i in range(4)]
    n = math.sqrt(sum(v * v for v in r))
    return tuple(v / n for v in r) if n > 0 else (0, 0, 0, 1)


def quat_matrix(q, pos):
    x, y, z, w = q
    return [
        [1.0 - 2.0 * y * y - 2.0 * z * z, 2.0 * x * y - 2.0 * w * z, 2.0 * x * z + 2.0 * w * y, pos[0]],
        [2.0 * x * y + 2.0 * w * z, 1.0 - 2.0 * x * x - 2.0 * z * z, 2.0 * y * z - 2.0 * w * x, pos[1]],
        [2.0 * x * z - 2.0 * w * y, 2.0 * y * z + 2.0 * w * x, 1.0 - 2.0 * x * x - 2.0 * y * y, pos[2]],
    ]


def mul(a, b):
    return [[a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + (a[i][3] if j == 3 else 0.0)
             for j in range(4)] for i in range(3)]


def inv(m):
    # General affine inverse (3x3 part may carry scale).
    a, b, c = m[0][:3]
    d, e, f = m[1][:3]
    g, h, i = m[2][:3]
    A, B, C = e * i - f * h, -(d * i - f * g), d * h - e * g
    det = a * A + b * B + c * C
    k = 1.0 / det
    o = [[A * k, -(b * i - c * h) * k, (b * f - c * e) * k, 0.0],
         [B * k, (a * i - c * g) * k, -(a * f - c * d) * k, 0.0],
         [C * k, -(a * h - b * g) * k, (a * e - b * d) * k, 0.0]]
    for r in range(3):
        o[r][3] = -(o[r][0] * m[0][3] + o[r][1] * m[1][3] + o[r][2] * m[2][3])
    return o


def xform(m, p):
    return [m[r][0] * p[0] + m[r][1] * p[1] + m[r][2] * p[2] + m[r][3] for r in range(3)]


class Model:
    def __init__(self, path, data=None):
        self.path = path
        d = self.d = data if data is not None else open(path, 'rb').read()
        I = self.I = lambda o: struct.unpack_from('<i', d, o)[0]
        self.version = I(4)
        nb, bi = I(156), I(160)
        self.bones = []
        for k in range(nb):
            o = bi + k * 216
            f = struct.unpack_from('<3f4f3f3f3f12f', d, o + 32)
            self.bones.append({
                'name': _cstr(d, o + I(o)), 'parent': I(o + 4),
                'pos': f[0:3], 'quat': f[3:7], 'rot': f[7:10], 'posscale': f[10:13], 'rotscale': f[13:16],
                'poseToBone': [list(f[16:20]), list(f[20:24]), list(f[24:28])],
                'flags': I(o + 160), 'proctype': I(o + 164),
            })
        self.bone_index = {b['name'].lower(): k for k, b in enumerate(self.bones)}
        na, ai = I(180), I(184)
        self.anims = []
        for k in range(na):
            o = ai + k * 100
            self.anims.append({
                'ofs': o, 'name': _cstr(d, o + I(o + 4)), 'fps': struct.unpack_from('<f', d, o + 8)[0],
                'flags': I(o + 12), 'numframes': I(o + 16), 'animblock': I(o + 52), 'animindex': I(o + 56),
                'sectionindex': I(o + 80), 'sectionframes': I(o + 84),
            })
        ns, si = I(188), I(192)
        self.seqs = []
        for k in range(ns):
            o = si + k * 212
            nev, evi = I(o + 24), I(o + 28)
            events = []
            for e in range(nev):
                eo = o + evi + e * 80
                cyc = struct.unpack_from('<f', d, eo)[0]
                events.append((cyc, I(eo + 4), I(eo + 8), _cstr(d, eo + 12)[:64],
                               _cstr(d, eo + I(eo + 76)) if I(eo + 76) else ''))
            g0, g1 = I(o + 68), I(o + 72)
            animidx = [struct.unpack_from('<h', d, o + I(o + 60) + 2 * j)[0] for j in range(g0 * g1)]
            nal, ali = I(o + 148), I(o + 152)
            layers = []
            for j in range(nal):
                lo = o + ali + j * 28
                layers.append(struct.unpack_from('<hhi4f', d, lo))
            self.seqs.append({
                'label': _cstr(d, o + I(o + 4)), 'activity': _cstr(d, o + I(o + 8)), 'flags': I(o + 12),
                'events': events, 'anims': animidx, 'groupsize': (g0, g1), 'layers': layers,
                'weightlist': o + I(o + 156),
            })
        self.seq_index = {s['label'].lower(): k for k, s in enumerate(self.seqs)}
        nbp, bpi = I(232), I(236)
        self.bodyparts = []
        for p in range(nbp):
            o = bpi + p * 16
            nm, base, mi = I(o + 4), I(o + 8), I(o + 12)
            self.bodyparts.append({'name': _cstr(d, o + I(o)), 'nummodels': nm, 'base': base,
                                   'models': [_cstr(d, o + mi + m * 148)[:64] for m in range(nm)],
                                   'ofs': o})

    # ---- animation ----
    def _anim_ptr(self, a, frame):
        block, index = a['animblock'], a['animindex']
        if a['sectionframes']:
            sf = a['sectionframes']
            if a['numframes'] > sf and frame == a['numframes'] - 1:
                frame = 0
                section = a['numframes'] // sf + 1
            else:
                section = frame // sf
                frame -= section * sf
            so = a['ofs'] + a['sectionindex'] + section * 8
            block, index = struct.unpack_from('<ii', self.d, so)
        if block != 0:
            raise ValueError('animation %s lives in an animblock (.ani), not supported' % a['name'])
        return a['ofs'] + index, frame

    def _value(self, vo, frame, scale):
        """ExtractAnimValue: returns (v1, v2) at frame / frame+1. vo = offset of the mstudioanimvalue_t run."""
        d = self.d
        if vo is None:
            return 0.0, 0.0
        k = frame
        while True:
            valid, total = d[vo], d[vo + 1]
            if total > k:
                break
            k -= total
            vo += 2 * (valid + 1)
            if d[vo + 1] == 0:
                return 0.0, 0.0
        val = lambda n: struct.unpack_from('<h', d, vo + 2 * n)[0] * scale
        valid, total = d[vo], d[vo + 1]
        if valid > k:
            v1 = val(k + 1)
            if valid > k + 1:
                v2 = val(k + 2)
            elif total > k + 1:
                v2 = v1
            else:
                v2 = val(valid + 2)
        else:
            v1 = val(valid)
            v2 = v1 if total > k + 1 else val(valid + 2)
        return v1, v2

    def _bone_anims(self, a, frame):
        po, lf = self._anim_ptr(a, frame)
        out = {}
        d = self.d
        while True:
            bone, flags, nxt = d[po], d[po + 1], struct.unpack_from('<h', d, po + 2)[0]
            out[bone] = (po, flags)
            if nxt == 0:
                break
            po += nxt
        return out, lf

    def local_pose(self, anim_index, cycle):
        a = self.anims[anim_index]
        nf = a['numframes']
        ff = cycle * (nf - 1) if nf > 1 else 0.0
        fr = int(ff)
        s = ff - fr
        if fr >= nf - 1 and nf > 1:
            fr, s = nf - 2, 1.0
        entries, lf = self._bone_anims(a, fr)
        delta = bool(a['flags'] & 0x04)  # STUDIO_DELTA
        pos, quat = [], []
        for k, b in enumerate(self.bones):
            if k not in entries:
                pos.append((0.0, 0.0, 0.0) if delta else tuple(b['pos']))
                quat.append((0.0, 0.0, 0.0, 1.0) if delta else tuple(b['quat']))
                continue
            po, fl = entries[k]
            d = self.d
            o = po + 4
            # rotation
            if fl & STUDIO_ANIM_RAWROT:
                x, y, zw = struct.unpack_from('<HHH', d, o)
                qx = (x - 32768) / 32768.0
                qy = (y - 32768) / 32768.0
                qz = ((zw & 0x7fff) - 16384) / 16384.0
                qw = math.sqrt(max(0.0, 1.0 - qx * qx - qy * qy - qz * qz))
                if zw & 0x8000:
                    qw = -qw
                q = (qx, qy, qz, qw)
                o += 6
            elif fl & STUDIO_ANIM_RAWROT2:
                v = struct.unpack_from('<Q', d, o)[0]
                qx = ((v & 0x1fffff) - 1048576) / 1048576.5
                qy = (((v >> 21) & 0x1fffff) - 1048576) / 1048576.5
                qz = (((v >> 42) & 0x1fffff) - 1048576) / 1048576.5
                qw = math.sqrt(max(0.0, 1.0 - qx * qx - qy * qy - qz * qz))
                if v >> 63:
                    qw = -qw
                q = (qx, qy, qz, qw)
                o += 8
            elif fl & STUDIO_ANIM_ANIMROT:
                offs = struct.unpack_from('<3h', d, o)
                e1, e2 = [0.0] * 3, [0.0] * 3
                for j in range(3):
                    e1[j], e2[j] = self._value(o + offs[j] if offs[j] > 0 else None, lf, b['rotscale'][j])
                    if not (fl & STUDIO_ANIM_DELTA):
                        e1[j] += b['rot'][j]
                        e2[j] += b['rot'][j]
                q1, q2 = angle_quat(*e1), angle_quat(*e2)
                q = quat_blend(q1, q2, s) if s > 0.001 else q1
                o += 6
            else:
                q = (0.0, 0.0, 0.0, 1.0) if fl & STUDIO_ANIM_DELTA else tuple(b['quat'])
            # position
            if fl & STUDIO_ANIM_RAWPOS:
                p = tuple(_f16(h) for h in struct.unpack_from('<3H', d, o))
            elif fl & STUDIO_ANIM_ANIMPOS:
                offs = struct.unpack_from('<3h', d, o)
                p = []
                for j in range(3):
                    v1, v2 = self._value(o + offs[j] if offs[j] > 0 else None, lf, b['posscale'][j])
                    v = v1 * (1.0 - s) + v2 * s
                    if not (fl & STUDIO_ANIM_DELTA):
                        v += b['pos'][j]
                    p.append(v)
                p = tuple(p)
            else:
                p = (0.0, 0.0, 0.0) if fl & STUDIO_ANIM_DELTA else tuple(b['pos'])
            pos.append(p)
            quat.append(q)
        return pos, quat

    def pose(self, seq, cycle):
        """Model-space bone matrices (3x4) at sequence label/index and cycle."""
        si = seq if isinstance(seq, int) else self.seq_index[seq.lower()]
        s = self.seqs[si]
        pos, quat = self.local_pose(s['anims'][0], cycle)
        out = []
        for k, b in enumerate(self.bones):
            m = quat_matrix(quat[k], pos[k])
            out.append(mul(out[b['parent']], m) if b['parent'] >= 0 else m)
        return out

    def bind(self):
        """Model-space bind pose (inverse of poseToBone)."""
        return [inv(b['poseToBone']) for b in self.bones]

    def bone(self, name):
        return self.bone_index[name.lower()]

    # ---- mesh ----
    def rigid_vertices(self, vvd_path=None):
        """{bone index: [model-space bind positions of vertices weighted only to it]} (LOD 0, all bodyparts)."""
        vvd = open(vvd_path or self.path[:-4] + '.vvd', 'rb').read()
        VI = lambda o: struct.unpack_from('<i', vvd, o)[0]
        nfix, fixs, vds = VI(48), VI(52), VI(56)
        order = None
        if nfix:
            order = []
            for k in range(nfix):
                lod, src, num = struct.unpack_from('<3i', vvd, fixs + k * 12)
                if lod >= 0:
                    order.extend(range(src, src + num))
        d, I = self.d, self.I
        res = {}
        for bp in self.bodyparts:
            o = bp['ofs']
            mi = I(o + 12)
            for m in range(bp['nummodels']):
                mo = o + mi + m * 148
                nverts, vidx = I(mo + 80), I(mo + 84)
                for q in range(vidx // 48, vidx // 48 + nverts):
                    vq = order[q] if order else q
                    vo = vds + vq * 48
                    w = struct.unpack_from('<3f', vvd, vo)
                    bb = struct.unpack_from('<3B', vvd, vo + 12)
                    n = vvd[vo + 15]
                    used = {bb[k] for k in range(n) if w[k] > 0}
                    if len(used) == 1:
                        res.setdefault(used.pop(), []).append(struct.unpack_from('<3f', vvd, vo + 16))
        return res

    def bone_centre(self, name, verts=None):
        """Bounding-box centre and extent of a bone's rigid vertices in the bone's own frame."""
        k = self.bone(name)
        verts = verts or self.rigid_vertices()
        p2b = self.bones[k]['poseToBone']
        pts = [xform(p2b, v) for v in verts.get(k, [])]
        if not pts:
            return None, None
        lo = [min(p[i] for p in pts) for i in range(3)]
        hi = [max(p[i] for p in pts) for i in range(3)]
        return [(lo[i] + hi[i]) * 0.5 for i in range(3)], [hi[i] - lo[i] for i in range(3)]


def fmt12(m):
    return ' | '.join(' '.join('%8.4f' % m[r][c] for c in range(3)) + ' %8.3f' % m[r][3] for r in range(3))


def main(argv):
    m = Model(argv[1])
    cmd = argv[2] if len(argv) > 2 else 'info'
    if cmd == 'info':
        print('version', m.version, 'bones', len(m.bones))
        for k, b in enumerate(m.bones):
            print('  bone %3d %-28s parent %3d proc %d' % (k, b['name'], b['parent'], b['proctype']))
        for bp in m.bodyparts:
            print('  bodypart %-24s base %d models %s' % (bp['name'], bp['base'], bp['models']))
        for k, s in enumerate(m.seqs):
            a = m.anims[s['anims'][0]]
            print('  seq %3d %-24s frames %4d fps %5.1f flags %#x blends %s layers %d' % (
                k, s['label'], a['numframes'], a['fps'], a['flags'], s['groupsize'], len(s['layers'])))
            for e in s['events']:
                print('        event cycle %.3f id %d type %d opts %r name %r' % e)
    elif cmd == 'rel':
        P = m.pose(argv[3], float(argv[4]))
        A, B = m.bone(argv[5]), m.bone(argv[6])
        print(fmt12(mul(inv(P[A]), P[B])))
    elif cmd == 'track':
        steps = int(argv[5]) if len(argv) > 5 else 20
        k = m.bone(argv[4])
        for i in range(steps + 1):
            c = i / steps
            P = m.pose(argv[3], c)
            print('%.3f  %8.3f %8.3f %8.3f' % (c, P[k][0][3], P[k][1][3], P[k][2][3]))
    elif cmd == 'centre':
        c, e = m.bone_centre(argv[3])
        print('centre', c, 'extent', e)


if __name__ == '__main__':
    main(sys.argv)
