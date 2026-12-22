#!/usr/bin/env python3
"""Generate src/offsets_checks.inc: one runtime check per hard-coded game offset.

Every plain RVA / field constant in src/offsets.h gets a check that the mod runs
once per module at startup (src/offset_checks.cpp). A failed check lands in the
"VR MOD OUT OF DATE" toast with the constant's name, so a Black Mesa update that
moves something shows up at launch instead of in a specific scene.

Check kinds (all O(1) at runtime, no image scans):
  CODE   masked bytes at the address (function start: [rva, rva+32);
         mid-function / return address: [rva-16, rva+16)). Relocated dwords and
         branch targets are wildcards.
  DATA   a game instruction that references the global (relocated dword at
         site+ref == module base + constant) plus masked bytes around it.
  FIELD  the game's own registration of the field the constant's comment names:
         `push <offset>; push "m_name"` (datamap) in .text, or a RecvProp
         {char* name; int offset} pair in .data.
Field constants whose comment names no registered field, vtable slots and
other small numbers are listed as unchecked (printed, not emitted).
A vtable slot the mod calls through needs the slot's function RVA as its own
constant (traced with vtable_slots.py), which is checked here; the call site
compares the slot with it (AGENTS.md rule 3).

The module of each RVA constant is in MODULES below: a new RVA constant must be
added there (the script stops otherwise). Run against the installed game:

    python3 -I tools/offsets/gen_offset_checks.py [--game "<Black Mesa dir>"] --alt <buildid>=<dir> ...

One mod DLL supports several game builds: offsets.h holds the addresses of the newest one
(--game), and each --alt names an older build and a folder with its DLLs (game layout). For an
older build the table gets its own fingerprints and checks plus a remap row per address that
moved (offsets.h value -> that build's value), found by matching the code of both builds; the
mod picks the build per DLL at startup (src/offset_checks.cpp). Field offsets and vtable slots
are not remapped: the script stops when a registered field differs. Dropping a build = leaving
out its --alt, which has to be said with --drop-alt.

Regenerate after every port (tools/offsets/port_offsets.py) and whenever an
offset constant is added or changed; the runtime check of a constant whose
value was edited without regenerating fails, which is the point.
"""
import argparse
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pe import PE, relocs, masked, search  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_GAME = os.path.expanduser('~/.local/share/Steam/steamapps/common/Black Mesa')
DLL = {'client': 'bms/bin/client.dll', 'server': 'bms/bin/server.dll', 'engine': 'bin/engine.dll',
       'materialsystem': 'bin/materialsystem.dll', 'shaderapidx9': 'bin/shaderapidx9.dll',
       'vphysics': 'bin/vphysics.dll', 'datacache': 'bin/datacache.dll',
       'studiorender': 'bin/studiorender.dll'}

# Module of every RVA constant in offsets.h (value >= 0x10000, or any value listed here).
MODULES = {
    'client': '''kClientSetPoseParameterStoreRva kClientTramPoseRva kClientGetAbsOriginRva kClientGetAbsAnglesRva kClientModeGlobalRva kCBaseEntity_SetAbsOrigin kCBaseEntity_SetAbsAngles kCBaseEntity_EmitSound
        kCBasePlayer_Weapon_ShootPosition kC_BlackMesaPlayer_GetShootAngles kCBaseAnimating_GetAttachmentVec
        kCBaseAnimating_GetAttachmentMatrix kFormatViewModelAttachment kCTauBeam_ViewMuzzle kCTauBeam_WorldBeam
        kCTauBeam_FireTrace kBmBulletFire_Client kWeaponDataLookup_Client kBmWeaponSound_Client kCWeaponGluon_ImpactTrace kCWeaponGluon_BeamUpdate kCGluonBeamFx_SetBeam
        kCGluonBeamFx_Draw kParticleSetControlPoint kParticleMgr_AddEffect kParticleSystemMgr
        kParticleSystemMgr_Find kClientGpGlobalsPtr kClientUserMessagesPtr kCUserMessages_HookMessage kCWeaponRpg_UpdateLaser kCHudCrosshair_Paint
        kCSpriteRenderer_DrawSprite kCSpriteRenderable_Draw kCEnvLaserDot_Draw kSpriteQuad kGetSpriteAxes
        kCurrentViewOriginGlobal kCViewRenderBeams_DrawBeam kClientCurrentViewIdRva kPixelVisQueryAgeCmpRva
        kPixelVisSetAgeCmpRva kPixelVisQueryFractionRva kSaveShotWriterRva kSaveShotNowRva
        kPixelVisGetFractionRva kPixelVisQueryForViewRva kClientFrameStartRva kClientSetupBonesRva kC_PropFlare_ClientThink
        kClientBuildTransformationsRva kClientParticleCollectionSimulateRva kClientParticleRenderStartRva kClientDrawTranslucentARva kClientDrawTranslucentBRva kClientDrawTranslucentRenderableRva kClientRefractiveGlassViewVtableRva kClientRefractiveGlassViewDrawRva kClientRenderLightShadowRva
        kClientPrecipRenderRva kClientPcfCameraFacingRva kClientParticleMgrSimulateRva
        kLensflareWorldToScreenRva kClientFrameFrustumRva kGeneratePerspectiveFrustumRva
        kLensflareFractionRva kLensflareDrawQuadRva kLensflareElementRva kClientMaterialsPtrRva
        kUpdateFlashlightState kBmFlashlightUpdate kEyeVectors kFogColorEyeVectorsCall
        kSkyFogColorEyeVectorsCall kParticleQueryEyeVectors kPixelVisViewIdCallRvas kClientViewRenderSetCurrentlyDrawingEntityRva''',
    'server': '''kCBasePlayer_Weapon_ShootPosition_Server kCBasePlayer_GrabHoldOrigin_Server
        kBlackMesaPlayer_ShootSource_Server kCGrabController_SetTargetPosition kGrabUpdateObjectSetTargetReturnRva kCBasePlayer_PlayerUse_Server
        kCBlackMesaPlayer_PlayerUse_Server
        kCBasePickup_PickupTouch_Server kCItem_HealthKitRagdoll_Touch_Server
        kCBaseButton_ObjectCaps_Server kCMomentaryRotButton_ObjectCaps_Server kCBasePropDoor_ObjectCaps_Server
        kCBaseEntity_EmitSound_Server kCBaseEntity_StopSound_Server
        kBlackMesaPlayer_GetShootAngles_Server kGrenadeCreate_Server kGrenadeThrowPosition_Server
        kProjectileCreate_Server kBmBulletFire_Server kWeaponDataLookup_Server kCBasePlayer_ImpulseCommands kServerWeaponFireOriginReturnRvas
        kSnarkThrow_Server kSnarkPlace_Server kSetAbsVelocity_Server
        kBmWeaponSound_Server kSpRules_FShouldSwitchWeapon_Server kReloadOrSwitchNoAutoSwitchInsn_Server
        kBmWeaponEquipSwitchJeInsn_Server kCBlackMesaPlayer_Weapon_CanSwitchTo_Server
        kCanSwitchToAmmoJneInsn_Server kDefaultDeployAmmoJneInsn_Server kShotgunEmptyHevPushInsn_Server kShotgunEmptySwitchReturn_Server kCBaseEntity_SetLocalAngles_Server kCBaseEntity_UpdatePhysicsShadow_Server kServerTrackTrainOwnerStoreRva kServerSetLocalOriginRva
        kCBaseEntity_SetCollisionGroup_Server kCBaseEntity_TakeDamage_Server kCBaseEntity_GetRefEHandle_Server
        kCBasePlayer_SwitchToNextBestWeapon_Server kExhaustibleEmptySwitchReturn_Server
        kCBasePlayer_SetSuitUpdate_Server kCWeapon_RPG_ItemPostFrame_Server kServerGpGlobalsPtr_Server kCWeapon_RPG_Vtable_Server''',
    'engine': '''kEngineSetAudioStateRva kAreaPortalComputeViewReturnRva kEngineWorldBatchRva kEngineWorldStaticMeshesRva
        kMixPlayInsnRva kModelInfoFindOrLoadModelRva kModelInfoRegisterDynamicModelRva
        kRenderViewSetBlendRva kRenderViewGetBlendRva kRenderViewSetColorModulationRva kRenderViewGetColorModulationRva
        kModelRenderForcedMaterialOverrideRva''',
    'materialsystem': '''kCreateNamedRTExRva kCMatRenderContext_CullModeRva kCMatQueuedRenderContext_CullModeRva kCMaterialVarSetFloatValueRva
        kMaterialSystemFindMaterialRva kMaterialSystemFindTextureRva kCMaterialVarGetTextureValueRva
        kCMaterialVarSetMatrixValueRva kCMaterialVarGetMatrixValueRva kCMaterialIsPrecachedRva kCMaterialPrecacheRva
        kCMaterialArtificialAddRefRva kCMaterialGetRealTimeVersionRva kCMaterialQueueFriendlyGetRealTimeVersionRva
        kMatQueuedVertexStackMaxPushInsnRva''',
    'vphysics': 'kCPhysicsObject_SetVelocity_VPhysics kCPhysicsObject_GetVelocity_VPhysics'
        ' kCPhysicsObject_IsMoveable_VPhysics kCPhysicsObject_GetMass_VPhysics kCPhysicsObject_ApplyForceOffset_VPhysics',
    'datacache': 'kMdlCacheGetStudioHdrRva kMdlCacheGetHardwareDataRva kStudioCacheVertexDataRva',
    'studiorender': 'kStudioRenderLoadModelRva',
}
MODULE_OF = {n: m for m, names in MODULES.items() for n in names.split()}
# Constants that only feed debug features (PerfLog stats and profiling, BMVR_*_STATS / flare
# logs): a failed check goes to the VR panel's Debug tab instead of the "VR MOD OUT OF DATE"
# toast, since players lose nothing. Anything a player sees or feels stays out of this list.
DEBUG_ONLY = set('''kEngineWorldBatchRva kEngineWorldStaticMeshesRva kPixelVisGetFractionRva
    kPixelVisQueryForViewRva kClientFrameStartRva kClientBuildTransformationsRva
    kClientParticleCollectionSimulateRva kClientParticleMgrSimulateRva kLensflareFractionRva'''.split())
# Bytes the mod itself rewrites at run time (offset from the constant): wildcarded, so the check
# passes before and after the patch (test al,4 <-> or al,4; je <-> jmp).
MOD_PATCHED = {'kReloadOrSwitchNoAutoSwitchInsn_Server': (0,), 'kBmWeaponEquipSwitchJeInsn_Server': (0,),
               'kShotgunEmptyHevPushInsn_Server': (0, 1),
               'kCanSwitchToAmmoJneInsn_Server': (0,), 'kDefaultDeployAmmoJneInsn_Server': (0,),
               'kMatQueuedVertexStackMaxPushInsnRva': (1, 2, 3, 4)}
# Constants in offsets.h that are game values, not offsets (flags, limits >= 0x10000): skipped.
NOT_OFFSETS = {'kBoneUsedByAnything'}
# Mid-function addresses (an instruction or a return address, not a function start).
MID = re.compile(r'(Return|Insn|Cmp|Call)')


def constants(text):
    """[(name, index or None, value, comment block)] for hex constants in offsets.h."""
    out = []
    lines = text.splitlines()
    comment = []
    for i, line in enumerate(lines):
        s = line.strip()
        if s.startswith('//'):
            comment.append(s)
            continue
        m = re.match(r'static (?:constexpr|inline) \w+ (k\w+)(\[\d*\])? = (\{[^}]*\}|0x[0-9A-Fa-f]+|\d+);(.*)', s)
        if not m:
            if s and not s.startswith('Offset ') and not s.startswith('"'):
                comment = []
            continue
        name, arr, val, tail = m.groups()
        if arr is not None:
            j = i
            body = line
            while '}' not in body:
                j += 1
                body += lines[j]
            vals = re.findall(r'0x[0-9A-Fa-f]+', body.split('{', 1)[1].split('}', 1)[0])
            for k, v in enumerate(vals):
                out.append((name, k, int(v, 16), ' '.join(comment) + tail))
        else:
            out.append((name, None, int(val, 0), ' '.join(comment) + tail))
        comment = []
    return out


def signatures(text):
    """[(name, module key, default rva, signature, sigOffset)] of the Offset{} entries in offsets.h."""
    out = []
    code = re.sub(r'//[^\n]*', '', text)
    for m in re.finditer(r'Offset\s+(\w+)\{\s*"([\w.]+)",\s*(0x[0-9A-Fa-f]+),\s*((?:"[^"]*"\s*)+)(?:,\s*(\d+))?', code):
        name, dll, off, sig, so = m.groups()
        out.append((name, dll.lower().replace('.dll', ''), int(off, 16), ' '.join(re.findall(r'"([^"]*)"', sig)),
                    int(so) if so else 0))
    return out


def sig_hits(pe, sig, sig_offset):
    rx = b''.join(b'.' if t in ('?', '??') else re.escape(bytes([int(t, 16)])) for t in sig.split())
    t = pe.text()
    return [m.start() + t[1] + sig_offset for m in re.finditer(rx, pe.d[t[3]:t[3] + t[4]], re.S)]


def hexpat(raw, mask):
    return ' '.join('%02X' % b if m else '??' for b, m in zip(raw, mask))


def u32(pe, rva):
    return struct.unpack_from('<I', pe.d, pe.rva2off(rva))[0]


def code_check(pe, rva, mid):
    """Smallest window (32..96 bytes) whose masked bytes occur once in .text. Identical
    thunks never get unique: then the 96-byte window is used and the count returned."""
    start = -16 if mid else 0
    for n in (32, 48, 64, 96):
        raw, mask = masked(pe, rva + start, n)
        hits = search(pe, raw, mask)
        if len(hits) == 1:
            break
    return start, raw, mask, len(hits)


def data_check(pe, rva):
    """A .text reloc site referencing base+rva whose masked window is unique."""
    t = pe.text()
    for r in relocs(pe):
        if not (t[1] <= r < t[1] + t[2]) or u32(pe, r) != pe.base + rva:
            continue
        raw, mask = masked(pe, r - 8, 24)
        if len(search(pe, raw, mask)) == 1:
            return r - 8, 8, raw, mask
    return None


def field_sites(pe, name):
    """[(kind, site, value)] registrations of field `name`: datamap pushes and RecvProp pairs."""
    out = []
    key = name.encode() + b'\0'
    rd = [x for x in pe.secs if x[0] in ('.rdata', '.data')]
    addrs = []
    for sec in rd:
        n, va, vs, ra, rs = sec
        blob = pe.d[ra:ra + rs]
        for m in re.finditer(re.escape(key), blob):
            if m.start() == 0 or blob[m.start() - 1] == 0:
                addrs.append(va + m.start())
    for a in addrs:
        needle = struct.pack('<I', pe.base + a)
        n, va, vs, ra, rs = pe.text()
        blob = pe.d[ra:ra + rs]
        for m in re.finditer(re.escape(b'\x68' + needle), blob):
            p = m.start()
            if p >= 5 and blob[p - 5] == 0x68:
                out.append(('PUSH', va + p - 5, struct.unpack_from('<I', blob, p - 4)[0], a))
        for sec in [x for x in pe.secs if x[0] == '.data']:
            n, va, vs, ra, rs = sec
            blob = pe.d[ra:ra + rs]
            for m in re.finditer(re.escape(needle), blob):
                if m.start() % 4 == 0 and m.start() + 8 <= len(blob):
                    out.append(('RECV', va + m.start(), struct.unpack_from('<I', blob, m.start() + 4)[0], a))
    return out


def fingerprint(pe):
    e = struct.unpack_from('<I', pe.d, 0x3C)[0]
    ts = struct.unpack_from('<I', pe.d, e + 8)[0]
    size = struct.unpack_from('<I', pe.d, e + 24 + 56)[0]
    return ts, size


def build_id(game):
    acf = os.path.join(game, '..', '..', 'appmanifest_362890.acf')
    try:
        m = re.search(r'"buildid"\s+"(\d+)"', open(acf).read())
        return m.group(1) if m else '?'
    except OSError:
        return '?'


def collect(pes, consts, refs):
    """Checks of one build. consts: (name, idx, value in this build, comment); refs: C++ text per constant."""
    entries, unchecked, errors, warnings = [], [], [], []
    for (name, idx, val, comment), ref in zip(consts, refs):
        if name in NOT_OFFSETS:
            continue
        dbg = ', true' if name in DEBUG_ONLY else ''
        label = name + (f'[{idx}]' if idx is not None else '')
        # Small DLLs (datacache) have functions below 0x10000: listed in MODULES = an RVA.
        if val >= 0x10000 or name in MODULE_OF:
            mod = MODULE_OF.get(name)
            if not mod:
                errors.append(f'{name}: no module in MODULES')
                continue
            pe = pes[mod]
            t = pe.text()
            if t[1] <= val < t[1] + t[2]:
                start, raw, mask, hits = code_check(pe, val, bool(MID.search(name)) or idx is not None)
                if name in MOD_PATCHED:
                    mask = list(mask)
                    for k in MOD_PATCHED[name]:
                        mask[k - start] = False
                if hits == 0:
                    errors.append(f'{label}: code window does not match in {mod}')
                    continue
                if hits > 1:
                    warnings.append(f'{label}: {hits} identical copies in {mod} (bytes checked, location not unique)')
                entries.append(f'    {{ "{mod}.dll", "{label}", OffsetCheckKind::Code, {ref}, {start}, 0, '
                               f'"{hexpat(raw, mask)}", nullptr{dbg} }},')
            else:
                d = data_check(pe, val)
                if not d:
                    errors.append(f'{label}: no unique code reference to the global in {mod}')
                    continue
                start_rva, refoff, raw, mask = d
                entries.append(f'    {{ "{mod}.dll", "{label}", OffsetCheckKind::Data, {ref}, {start_rva:#x}, {refoff}, '
                               f'"{hexpat(raw, mask)}", nullptr{dbg} }},')
            continue
        fields = sorted(set(re.findall(r'\b(m_[A-Za-z0-9_]+)', comment)))
        done = False
        for f in fields:
            for mod in ('client', 'server'):
                if mod == 'client' and name.endswith('_Server'):
                    continue
                if mod == 'server' and not name.endswith('_Server'):
                    continue
                sites = [s for s in field_sites(pes[mod], f) if s[2] == val]
                if not sites:
                    continue
                kind, site, _, _ = sites[0]
                k = 'FieldPush' if kind == 'PUSH' else 'FieldRecv'
                entries.append(f'    {{ "{mod}.dll", "{label}", OffsetCheckKind::{k}, {ref}, {site:#x}, 0, nullptr, "{f}"{dbg} }},')
                done = True
                break
            if done:
                break
        if not done:
            unchecked.append(f'{label} = {val:#x}' + (f' (comment names {", ".join(fields)}, none registered at that offset)' if fields else ''))
    return entries, unchecked, errors, warnings


def map_alt(pes, alt, consts, sigs):
    """Addresses of an older build, by matching code: (its consts, remap rows, errors)."""
    from port_offsets import in_text, map_code, map_data, map_rva   # it imports this module
    out, rows, errors = [], [], []
    for name, idx, val, comment in consts:
        mod = MODULE_OF.get(name)
        if not mod:
            out.append((name, idx, val, comment))
            continue
        label = name + (f'[{idx}]' if idx is not None else '')
        if in_text(pes[mod], val):
            r, why = map_rva(pes[mod], alt[mod], val, bool(MID.search(name)) or idx is not None)
            bad = r is None or 'CHECK' in why
        else:
            votes, sites = map_data(pes[mod], alt[mod], val)
            top = votes.most_common(2)
            r, why = (top[0][0], f'{top[0][1]}/{sites} sites') if top else (None, f'no mappable reference ({sites} sites)')
            bad = r is None or (len(top) > 1 and top[1][1] * 3 > top[0][1])
        if bad:
            errors.append(f'{label}: {why}')
            continue
        out.append((name, idx, r, comment))
        if r != val:
            rows.append(f'    {{ "{mod}.dll", "{label}", &Offsets::{label}, {val:#x}, {r:#x} }},')
    for name, mod, off, sig, so in sigs:
        hits = sig_hits(alt[mod], sig, so)
        r, why = map_code(pes[mod], alt[mod], off, before=24)
        if len(hits) == 1:
            r = hits[0]
        if r not in hits or off not in sig_hits(pes[mod], sig, so):
            errors.append(f'Offset {name}: signature matches {len(hits)}, map {why}')
        elif r != off:
            rows.append(f'    {{ "{mod}.dll", "{name}", nullptr, {off:#x}, {r:#x} }},')
    return out, rows, errors


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--game', default=DEFAULT_GAME)
    ap.add_argument('--build', help='buildid of --game (default: from its Steam manifest)')
    ap.add_argument('--alt', action='append', default=[], metavar='BUILDID=DIR')
    ap.add_argument('--drop-alt', action='store_true', help='write a table without the older builds it has now')
    ap.add_argument('--out', default=os.path.join(REPO, 'src', 'offsets_checks.inc'))
    args = ap.parse_args()
    bid = args.build or build_id(args.game)
    alts = [a.split('=', 1) for a in args.alt]
    if os.path.exists(args.out) and not args.drop_alt:
        have = re.findall(r'^// older build (\d+)', open(args.out).read(), re.M)
        lost = [b for b in have if b not in [a[0] for a in alts]]
        if lost:
            sys.exit(f'the table also supports build {", ".join(lost)}: pass --alt <buildid>=<dir with its DLLs> '
                     '(DepotDownloader, Windows depot 362894) or --drop-alt')
    if bid in [a[0] for a in alts]:
        sys.exit(f'--game is build {bid}, which is also an --alt: offsets.h holds the newest build, point --game at that one')
    text = open(os.path.join(REPO, 'src', 'offsets.h')).read()
    consts = constants(text)
    pes = {m: PE(os.path.join(args.game, p)) for m, p in DLL.items()}
    refs = [f'(uint32_t)Offsets::{n}' + (f'[{i}]' if i is not None else '') for n, i, _, _ in consts]
    errors = [f'{n}: in DEBUG_ONLY but not in offsets.h' for n in sorted(DEBUG_ONLY - {c[0] for c in consts})]
    errors += [f'{n}: in MODULES but not found in offsets.h (a constant must fit on one line)'
               for n in sorted(set(MODULE_OF) - {c[0] for c in consts})]
    errors += [f'{n}: remapped per build, so it must be `static inline`, not constexpr, in offsets.h'
               for n in sorted({c[0] for c in consts} & set(MODULE_OF)) if re.search(rf'static constexpr \w+ {n}\b', text)]
    entries, unchecked, errs, warnings = collect(pes, consts, refs)
    errors += errs
    builds = [(bid, pes, entries, [])]
    for abid, folder in alts:
        ape = {m: PE(os.path.join(folder, p)) for m, p in DLL.items()}
        aconsts, rows, errs = map_alt(pes, ape, consts, signatures(text))
        errors += [f'build {abid}: {e}' for e in errs]
        if errs:
            continue
        aentries, aunchecked, errs, awarn = collect(ape, aconsts, [f'{c[2]:#x}' for c in aconsts])
        errors += [f'build {abid}: {e}' for e in errs]
        warnings += [f'build {abid}: {w}' for w in awarn]
        # A field registered at our offset in the newest build but not in this one = it moved.
        errors += [f'build {abid}: field differs from build {bid}: {u}' for u in aunchecked if u not in unchecked]
        builds.append((abid, ape, aentries, rows))
    if errors:
        print('ERRORS (nothing written):', *errors, sep='\n  ')
        sys.exit(1)
    with open(args.out, 'w', newline='\n') as f:
        f.write('// Generated by tools/offsets/gen_offset_checks.py - do not edit by hand.\n')
        f.write(f'// Black Mesa buildid {bid} (offsets.h). {len(entries)} checks; regenerate after a port or an offsets.h change.\n')
        for abid, _, aentries, rows in builds[1:]:
            f.write(f'// older build {abid}: {len(aentries)} checks, {len(rows)} moved addresses.\n')
        for b, pe, ents, rows in builds:
            f.write(f'\nstatic const OffsetModuleFingerprint kOffsetFingerprints_{b}[] = {{\n')
            for m in DLL:
                ts, size = fingerprint(pe[m])
                f.write(f'    {{ "{m}.dll", {ts:#010x}, {size:#x} }},\n')
            f.write('};\n')
            f.write(f'static const OffsetCheck kOffsetChecks_{b}[] = {{\n' + '\n'.join(ents) + '\n};\n')
            if rows:
                f.write(f'static const OffsetRemap kOffsetRemaps_{b}[] = {{\n' + '\n'.join(rows) + '\n};\n')
        f.write('\n// Newest first: [0] = offsets.h.\nstatic const OffsetBuild kOffsetBuilds[] = {\n')
        for b, _, ents, rows in builds:
            r = f'kOffsetRemaps_{b}, {len(rows)}' if rows else 'nullptr, 0'
            f.write(f'    {{ "{b}", kOffsetFingerprints_{b}, kOffsetChecks_{b}, {len(ents)}, {r} }},\n')
        f.write('};\n')
        f.write(f'static constexpr size_t kOffsetModuleCount = {len(DLL)};\n')
    print(f'wrote {args.out}: ' + ', '.join(f'build {b}: {len(e)} checks, {len(r)} remaps' for b, _, e, r in builds))
    print(f'warnings ({len(warnings)}):', *warnings, sep='\n  ')
    print(f'unchecked ({len(unchecked)}):', *unchecked, sep='\n  ')


if __name__ == '__main__':
    main()
