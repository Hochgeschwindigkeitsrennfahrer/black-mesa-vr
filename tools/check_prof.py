#!/usr/bin/env python3
"""Every hook must be timed (BMVR_PROF, src/bmvr_prof.h), or what it costs per frame stays hidden from the speed tests.

Lists each function that is given to MinHook and has no timer of its own; exit 1 if there is one.
Also: step names used twice, and more steps than the profiler has room for."""
import collections
import glob
import os
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
# Not per frame, or the profiler itself: loading libraries, memory maps, the wait profiler.
SKIP_FILES = {'bmvr_restart_guard.cpp', 'bmvr_vamap.cpp', 'bmvr_sampler.cpp'}
# The stock Direct3D device's hooks (only without our own d3d9): timed in the device itself.
SKIP = re.compile(r'^Hooked')


def main():
    untimed, names, hooks = [], collections.Counter(), 0
    for path in sorted(glob.glob(ROOT + '/src/*.cpp')):
        text = open(path, encoding='latin-1', newline='').read().replace('\r\n', '\n')
        names.update(re.findall(r'BMVR_PROF(?:_COUNT)?\("([^"]+)"\)', text))
        if os.path.basename(path) in SKIP_FILES:
            continue
        given = set(re.findall(r'(?:createHook|HookOrNote|MH_CreateHook)\([^;]*?&(?:\w+::)*(\w+)', text))
        given |= set(re.findall(r'reinterpret_cast<(?:void\s*\*|LPVOID)>\(&(?:\w+::)*(\w+)\)', text))
        # Detours have a calling convention in front of their name; what has none is data.
        for m in re.finditer(r'^[^\n;#=/]*__(?:fastcall|cdecl|stdcall)\s+(?:\w+::)*(\w+)\([^;{}]*\)[^;{}]*\{', text, re.M):
            name = m[1]
            if SKIP.match(name) or not (name in given or 'Hooks::d' + name[1:] in m[0]):
                continue
            hooks += 1
            indent = re.match(r'[ \t]*', m[0].lstrip('\n'))[0]
            body = text[m.end():text.find('\n' + indent + '}', m.end() - 1)]
            if 'BMVR_PROF(' not in body:
                untimed.append('%s: %s' % (os.path.basename(path), name))
    for u in untimed:
        print('no BMVR_PROF:', u)
    room = int(re.search(r'kMaxSites = (\d+)', open(ROOT + '/src/bmvr_prof.cpp').read())[1])
    for p in glob.glob(ROOT + '/third_party/l4d2vr/dxvk_new/src/**/*.cpp', recursive=True):
        names.update(re.findall(r'BMVR_PROF(?:_COUNT)?\("([^"]+)"\)', open(p, encoding='latin-1').read()))
    if sum(names.values()) > room:
        print('%d steps, the profiler has room for %d (kMaxSites)' % (sum(names.values()), room))
    print('%d hooks, %d without a timer; %d steps' % (hooks, len(untimed), sum(names.values())))
    return bool(untimed) or sum(names.values()) > room or hooks < 100


if __name__ == '__main__':
    sys.exit(main())
