#!/usr/bin/env python3
"""Trace a vtable slot in a game DLL before the mod calls it (AGENTS.md rule 3).

Finds the class's vtables through MSVC RTTI and disassembles the function in each
requested slot, with the strings it references, so a slot number taken from the
Source SDK order can be confirmed (or refuted) in the real binary. Works on Windows
and Linux (Python 3 + capstone: `pip install capstone`); no game run needed.

    python3 -I tools/offsets/vtable_slots.py <module> <class> <slot>[-<slot>] [--game "<Black Mesa dir>"]
    python3 -I tools/offsets/vtable_slots.py materialsystem CMatRenderContext 0x9C-0xA8
    python3 -I tools/offsets/vtable_slots.py shaderapidx9 CShaderAPIDx8 0x28C

<module>: client, server, engine, materialsystem, shaderapidx9 (paths as in
gen_offset_checks.DLL) or a path to a DLL. <class>: RTTI name without decoration
(matches '.?AV<class>@@'). Slots are byte offsets (0xA0) or indices (40).
A class with several bases has several vtables: each is listed with its
offset in the object ("off 0x0" = the primary one, the one `*(void***)this` reads
for a pointer to the full object).

Record the evidence in the offsets.h comment (function RVA, what it does, a string
it uses) and add the function's RVA as a constant so gen_offset_checks.py checks
it at startup; call through the slot only when it holds that function.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pe import PE, relocs  # noqa: E402
import gen_offset_checks as gen  # noqa: E402
import capstone  # noqa: E402


def u32(pe, rva):
    return struct.unpack_from('<I', pe.d, pe.rva2off(rva))[0]


def in_text(pe, rva):
    t = pe.text()
    return t[1] <= rva < t[1] + t[2]


def string_at(pe, rva):
    try:
        b = pe.at(rva, 120).split(b'\0')[0]
    except Exception:
        return None
    if len(b) >= 4 and all(32 <= c < 127 or c in (9, 10) for c in b):
        return b.decode()
    return None


def vtables(pe, cls):
    """[(offset in object, vtable rva, slot count)] for RTTI class cls"""
    rdata = [x for x in pe.secs if x[0] == '.rdata'][0]
    _, va, vs, _, _ = rdata
    rel = set(relocs(pe))
    want = '.?AV' + cls + '@@'
    out = []
    for r in sorted(x for x in rel if va <= x < va + vs):
        col = u32(pe, r) - pe.base
        if not (va <= col < va + vs):
            continue
        try:
            if u32(pe, col) != 0:
                continue
            td = u32(pe, col + 12) - pe.base
            name = pe.at(td + 8, 120).split(b'\0')[0].decode('latin-1')
        except Exception:
            continue
        if name != want:
            continue
        vt = r + 4
        n = 0
        while (vt + n * 4) in rel and in_text(pe, u32(pe, vt + n * 4) - pe.base):
            n += 1
        out.append((u32(pe, col + 4), vt, n))
    return out


def parse_slot(s):
    v = int(s, 0)
    return v // 4 if s.lower().startswith('0x') else v


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('module')
    ap.add_argument('cls')
    ap.add_argument('slots', help='0xA0, 40, or a range 0x9C-0xA8')
    ap.add_argument('--game', default=gen.DEFAULT_GAME)
    ap.add_argument('--max', type=int, default=24, help='instructions per function')
    a = ap.parse_args()
    path = a.module if os.path.isfile(a.module) else os.path.join(a.game, gen.DLL[a.module])
    pe = PE(path)
    lo, _, hi = a.slots.partition('-')
    first = parse_slot(lo)
    last = parse_slot(hi) if hi else first
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = False
    found = vtables(pe, a.cls)
    if not found:
        sys.exit(f'no RTTI vtable for {a.cls} in {path}')
    for off, vt, n in found:
        print(f'== {a.cls} off 0x{off:X}: vtable rva 0x{vt:X}, {n} slots')
        for slot in range(first, last + 1):
            if slot >= n:
                print(f'  slot {slot} (0x{slot * 4:X}): past the end')
                continue
            fn = u32(pe, vt + slot * 4) - pe.base
            print(f'  slot {slot} (0x{slot * 4:X}): fn rva 0x{fn:X}')
            for k, ins in enumerate(md.disasm(pe.at(fn, 400), fn + pe.base)):
                note = ''
                for tok in ins.op_str.replace('[', ' ').replace(']', ' ').replace(',', ' ').split():
                    if tok.startswith('0x'):
                        s = string_at(pe, int(tok, 16) - pe.base) if int(tok, 16) > pe.base else None
                        if s:
                            note = f'   ; "{s.strip()}"'
                print(f'    {ins.address - pe.base:06X}  {ins.mnemonic} {ins.op_str}{note}')
                if ins.mnemonic in ('ret', 'int3') or k + 1 >= a.max:
                    break
                if ins.mnemonic == 'jmp' and k < 8:
                    break


if __name__ == '__main__':
    main()
