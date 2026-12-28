// Reload guides: which part glows, and the hand-off from the viewmodel bone
// code to the glove draw (see vr_reload_ghost.h).

#include "vr_reload_ghost.h"

#include "bmvr_flags.h"
#include "vr_mag_reload.h"

#include <Windows.h>

#include <algorithm>

std::atomic<int> ReloadGhost::g_Part{ ReloadGhost::kNone };
std::atomic<float> ReloadGhost::g_Bones[ReloadGhost::kMaxBones][12]{};
std::atomic<float> ReloadGhost::g_Near{ 0.f };
std::atomic<unsigned> ReloadGhost::g_Ms{ 0 };
std::atomic<bool> ReloadGhost::g_PackGun{ false };
std::atomic<unsigned> ReloadGhost::g_SinceMs{ 0 };
std::atomic<int> ReloadGhost::g_ArmedWeapon{ -1 };
std::atomic<bool> ReloadGhost::g_PinArmed{ false };
std::atomic<bool> ReloadGhost::g_ArmedReload{ false };
std::atomic<bool> ReloadGhost::g_PumpQuiet{ false };
std::atomic<unsigned> ReloadGhost::g_FadeOutMs{ 0 };

const ReloadGhost::PartDef& ReloadGhost::Def(int part) // a mesh (MeshOf)
{
    // Bone names as in vr.cpp MagReload::Def / hooks.cpp ApplyGrenadePinBones.
    static const PartDef kDefs[kCount] = {
        { "glock_mag", "models/weapons/v_glock.mdl", { "bone_clip", nullptr, nullptr }, true },
        { "glock_slide", "models/weapons/v_glock.mdl", { "Bone01", nullptr, nullptr }, false },
        { "mp5_mag", "models/weapons/v_mp5.mdl", { "Clip_New", nullptr, nullptr }, true },
        { "mp5_bolt", "models/weapons/v_mp5.mdl", { "Bolt_New", nullptr, nullptr }, false },
        { "shotgun_shell", "models/weapons/v_shotgun.mdl", { "bone_shell", nullptr, nullptr }, false },
        { "shotgun_pump", "models/weapons/v_shotgun.mdl", { "bone_pump", nullptr, nullptr }, false },
        { "crossbow_mag", "models/weapons/v_crossbow.mdl", { "clip_export_bone", nullptr, nullptr }, true },
        { "grenade_pin", "models/weapons/v_grenade.mdl", { "Grenade_Pin2", "Grenade_Pin1", "Grenad_Pin1" }, false },
        { "357_loader", "models/weapons/v_357.mdl", { "speed_loader", nullptr, nullptr }, false },
        { "crossbow_handle", "models/weapons/v_crossbow.mdl", { "handle", nullptr, nullptr }, false },
        { "glock_round", "models/weapons/v_mp5.mdl", { "Shell_New", nullptr, nullptr }, false },
        { "rpg_rocket", "models/weapons/v_rpg.mdl", { "RPG_Projectile", nullptr, nullptr }, false },
    };
    // Black Mesa: Blue Shift's own viewmodels (bshift_models_dir.vpk), same
    // bone names (each magazine carries its top round as a child) except the
    // single-shot crossbow, whose "magazine" is its one bolt.
    static const PartDef kBlueShift[kCount] = {
        { "glock_mag", "models/weapons/v_glock.mdl", { "bone_clip", nullptr, nullptr }, true },
        { "glock_slide", "models/weapons/v_glock.mdl", { "Bone01", nullptr, nullptr }, false },
        { "mp5_mag", "models/weapons/v_mp5.mdl", { "Clip_New", nullptr, nullptr }, true },
        { "mp5_bolt", "models/weapons/v_mp5.mdl", { "Bolt_New", nullptr, nullptr }, false },
        { "shotgun_shell", "models/weapons/v_shotgun.mdl", { "bone_shell", nullptr, nullptr }, false },
        { "shotgun_pump", "models/weapons/v_shotgun.mdl", { "bone_pump", nullptr, nullptr }, false },
        { "crossbow_bolt", "models/weapons/v_crossbow.mdl", { "Bolt01_bone", nullptr, nullptr }, false },
        { "grenade_pin", "models/weapons/v_grenade.mdl", { "Grenade_Pin2", "Grenade_Pin1", "Grenad_Pin1" }, false },
        { "357_loader", "models/weapons/v_357.mdl", { "speed_loader", nullptr, nullptr }, false },
        // The crossbow's handle: the slider its knob is part of.
        { "crossbow_handle", "models/weapons/v_crossbow.mdl", { "slider_export_bone", nullptr, nullptr }, false },
        { "none", nullptr, { nullptr, nullptr, nullptr }, false },
        { "none", nullptr, { nullptr, nullptr, nullptr }, false },
    };
    static const PartDef kNoneDef{ "none", nullptr, { nullptr, nullptr, nullptr }, false };
    // Juniez's Classic Weapons Pack (its vpk, BmHands::GhostPart).
    static const PartDef kPack[kCount] = {
        { "pack_glock_mag", "models/weapons/v_glock_classic.mdl", { "bone_clip", nullptr, nullptr }, true },
        { "pack_glock_slide", "models/weapons/v_glock_classic.mdl", { "Bone01", nullptr, nullptr }, false },
        { "pack_mp5_mag", "models/weapons/v_mp5_classic.mdl", { "Clip_New", nullptr, nullptr }, true },
        { "none", nullptr, { nullptr, nullptr, nullptr }, false },  // no charging handle
        { "pack_shotgun_shell", "models/weapons/v_shotgun_classic.mdl", { "bone_shell", nullptr, nullptr }, false },
        { "pack_shotgun_pump", "models/weapons/v_shotgun_classic.mdl", { "bone_pump", nullptr, nullptr }, false },
        { "pack_crossbow_mag", "models/weapons/v_crossbow_classic.mdl", { "clip_export_bone", nullptr, nullptr }, true },
        { "pack_grenade_pin", "models/weapons/v_grenade_classic.mdl", { "ld_pin", "ld_ring", nullptr }, false },
        { "pack_357_loader", "models/weapons/v_357_classic.mdl", { "speed_loader", nullptr, nullptr }, false },
        // Its knob is part of the slider: carriage x -2.25..2.53, knob up to 4.14.
        { "pack_crossbow_handle", "models/weapons/v_crossbow_classic.mdl", { "slider_export_bone", nullptr, nullptr }, false, 2.4f },
        { "none", nullptr, { nullptr, nullptr, nullptr }, false },
        { "none", nullptr, { nullptr, nullptr, nullptr }, false },
    };
    if (part < 0 || part >= kMeshCount)
        return kNoneDef;
    if (part >= kCount)
        return bmvr::IsBlueShift() ? kNoneDef : kPack[part - kCount];
    return bmvr::IsBlueShift() ? kBlueShift[part] : kDefs[part];
}

namespace
{
    bool GuidesOn()
    {
        return bmvr::g_VrReloadGuides && bmvr::PhysicalWeapon(bmvr::g_VrMagReload);
    }
}

int ReloadGhost::WantedGunPart()
{
    using namespace MagReload;
    if (!GuidesOn())
        return kNone;
    const int weapon = g_Weapon.load(std::memory_order_relaxed);
    if (weapon == kWeaponNone)
        return kNone;
    const int st = g_State.load(std::memory_order_relaxed);
    // A magazine / shell in the hand always shows where it goes (user
    // 2026-11-30: also without a click on the empty gun first). The .357's
    // speed loader stays with its hints.
    // Blue Shift's single-shot crossbow: only after a click on the empty
    // crossbow (user 2026-12-02); the guide then rides the bolt on the string.
    const bool xbowClickOnly = weapon == kWeaponCrossbow && MagReload::Def(kWeaponCrossbow).singleShot;
    // A magazine / shell already going in (locked onto its rail, a shell at
    // the port): the guide switches off (user 2026-12-02). Blue Shift's bolt
    // keeps its guide riding it.
    // The shotgun's port guide stays on through a reload (user 2026-12-02:
    // it went off and on between shells).
    if (st == kInHand && !xbowClickOnly && weapon != kWeaponShotgun && g_MagSlide.load(std::memory_order_relaxed) >= 0.f)
        return kNone;
    if (weapon == kWeaponShotgun && st != kInHand && !g_BoltGrab.load(std::memory_order_relaxed))
    {
        const unsigned inMs = g_ShellInMs.load(std::memory_order_relaxed);
        const int shells = g_DisplayClip.load(std::memory_order_relaxed);
        if (inMs && GetTickCount() - inMs < 4000 && shells >= 0 && shells < MagReload::Def(kWeaponShotgun).maxClip)
            return kShotgunShell;
    }
    if (st == kInHand && !xbowClickOnly)
    {
        switch (weapon)
        {
        case kWeaponGlock: return kGlockMag;
        case kWeaponMp5: return kMp5Mag;
        case kWeaponCrossbow: return kXbowMag;
        case kWeaponShotgun: return kShotgunShell;
        default: break;
        }
    }
    if (g_ArmedWeapon.load(std::memory_order_relaxed) != weapon)
        return kNone;
    const bool grabbed = g_BoltGrab.load(std::memory_order_relaxed);
    const bool needRack = g_NeedRack.load(std::memory_order_relaxed);
    switch (weapon)
    {
    case kWeaponGlock:
    case kWeaponMp5:
    case kWeaponCrossbow:
    {
        // 0. Fired dry, the trigger pulled again (user 2026-12-02): the
        //    magazine glows, it has to come out.
        if (st == kDry && weapon == kWeaponGlock && g_DryClicks.load(std::memory_order_relaxed) >= 2)
            return kGlockMag;
        // 1. Magazine out (on the floor or in the hand): where it goes in.
        if (st == kEmpty || st == kInHand)
            return weapon == kWeaponGlock ? kGlockMag : weapon == kWeaponMp5 ? kMp5Mag : kXbowMag;
        // 2. Magazine in, chamber empty: the slide / charging handle, until
        //    the hand has it (crossbow: its cocking handle after a shot; Blue
        //    Shift's slider knob once the bolt is on the string).
        if (st == kLoaded && needRack && !grabbed && weapon == kWeaponCrossbow)
            return MagReload::StringDrawn(MagReload::Def(kWeaponCrossbow)) ? kXbowHandle : kNone;
        if (st == kLoaded && needRack && !grabbed)
            return weapon == kWeaponGlock ? kGlockSlide : kMp5Bolt;
        return kNone;
    }
    case kWeaponShotgun:
    {
        // A shell in the hand: the port. Fired dry (pull on an empty tube):
        // the port until the tube is full, then the pump (user 2026-11-30:
        // not the pump after every shell). A pull with shells in that were
        // not pumped: the pump.
        if (st == kInHand)
            return kShotgunShell;
        const int shells = g_DisplayClip.load(std::memory_order_relaxed);
        // The pump stays lit while the hand works it, until the whole
        // stroke (back and forward) is done (user 2026-11-30: both motions
        // are needed); it moves with the pump.
        if (grabbed)
            return (needRack && shells > 0) ? kShotgunPump : kNone;
        const int maxShells = MagReload::Def(kWeaponShotgun).maxClip;
        if (ReloadGhost::g_ArmedReload.load(std::memory_order_relaxed) && shells < maxShells)
            return kShotgunShell;
        if (needRack && shells > 0 && !(ReloadGhost::g_PumpQuiet.load(std::memory_order_relaxed) && shells < maxShells))
            return kShotgunPump;
        if (shells == 0)
            return kShotgunShell;
        return kNone;
    }
    case kWeapon357:
        // Armed only by the .357's own hints (vr.cpp): the cylinder is open
        // and waits for a speed loader (in the hand or not yet taken).
        return (st == kEmpty || st == kInHand) ? kRevolverLoader : kNone;
    default:
        return kNone;
    }
}

int ReloadGhost::PinPart()
{
    using namespace MagReload;
    if (!GuidesOn() || !bmvr::g_VrGrenadePin || !g_PinWeapon.load(std::memory_order_relaxed)
        || !ReloadGhost::g_PinArmed.load(std::memory_order_relaxed))
        return kNone;
    return g_PinState.load(std::memory_order_relaxed) == kPinIn ? kPin : kNone;
}

float ReloadGhost::Nearness(int part)
{
    using namespace MagReload;
    switch (part)
    {
    case kGlockMag:
    case kMp5Mag:
    case kXbowMag:
    case kShotgunShell:
    case kRevolverLoader:
    {
        // Magazine / shell in the hand: brightens over the last 20 cm to the
        // seat (g_SeatDistCm is updated while one is in the hand).
        if (g_State.load(std::memory_order_relaxed) != kInHand)
            return 0.f;
        const float d = g_SeatDistCm.load(std::memory_order_relaxed) - bmvr::g_VmTuneSeatCm;
        return std::clamp(1.f - d / 20.f, 0.f, 1.f);
    }
    case kGlockSlide:
    case kMp5Bolt:
    case kShotgunPump:
    case kXbowHandle:
        return g_NearBolt.load(std::memory_order_relaxed) ? 1.f : 0.f;
    case kPin:
        return g_PinNear.load(std::memory_order_relaxed) ? 1.f : 0.f;
    default:
        return 0.f;
    }
}

void ReloadGhost::Publish(int part, const float* const* bones, float nearness)
{
    static const float kIdentity[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    static int s_last = kNone;
    const DWORD now = GetTickCount();
    for (int b = 0; b < kMaxBones; ++b)
    {
        const float* m = (bones && bones[b]) ? bones[b] : kIdentity;
        for (int k = 0; k < 12; ++k)
            g_Bones[b][k].store(m[k], std::memory_order_relaxed);
    }
    g_Near.store(nearness, std::memory_order_relaxed);
    // A guide that was not shown for a moment fades in again.
    const unsigned lastMs = g_Ms.load(std::memory_order_relaxed);
    if (part != s_last || lastMs == 0 || now - lastMs > 300)
        g_SinceMs.store(now ? now : 1, std::memory_order_relaxed);
    s_last = part;
    g_Part.store(part, std::memory_order_relaxed);
    g_Ms.store(now ? now : 1, std::memory_order_release);
}

void ReloadGhost::PublishNone()
{
    Publish(kNone, nullptr, 0.f);
}

bool ReloadGhost::ReadLatest(GhostFrame& out)
{
    const unsigned ms = g_Ms.load(std::memory_order_acquire);
    out = GhostFrame{};
    if (ms == 0 || GetTickCount() - ms > 150)
        return false;
    out.part = g_Part.load(std::memory_order_relaxed);
    if (out.part < 0 || out.part >= kCount)
    {
        out.part = kNone;
        return false;
    }
    out.mesh = MeshOf(out.part, g_PackGun.load(std::memory_order_relaxed));
    for (int b = 0; b < kMaxBones; ++b)
        for (int k = 0; k < 12; ++k)
            out.bones[b][k] = g_Bones[b][k].load(std::memory_order_relaxed);
    out.nearness = g_Near.load(std::memory_order_relaxed);
    out.sinceMs = g_SinceMs.load(std::memory_order_relaxed);
    return true;
}
