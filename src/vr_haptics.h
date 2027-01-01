#pragma once
// Every controller buzz of the mod, in one table (user 2026-12-14: haptics had grown
// unbalanced, e.g. the shotgun pump felt stronger than the shot). Call sites name an
// event; strength, frequency and length live here. Values: game sounds measured
// (loudness + low-end share; low end -> low frequency) and the user's headset test
// (Debug tab > HAPTIC TEST): 40-80 Hz punch, 500 Hz and up barely felt, 5 ms felt,
// strength keeps rising to 1.0 but ~0.1 apart is hard to tell. Inventory and reasons:
// docs/plans/bmvr-haptics-inventory.md in the dev workspace.
//
// Controllers that ignore the frequency (OpenXR makes it a hint) still get the right
// ranking from strength and length alone.

namespace bmvr::haptics
{
    // Debug-tab scale rows, one per category.
    enum class Cat { Weapons, Reload, World, Ui, Count };

    enum class Ev
    {
        // Weapons: shots per gun (support hand on the gun: kSupportShare of it), melee.
        ShotShotgun, Shot357, ShotRpg, ShotTau, ShotGluon, ShotHivehand, ShotMp5, ShotGlock,
        ShotCrossbow, ShotSnark, ShotOther,
        DryFire,            // trigger on an empty gun (x DryFireHapticStrength)
        CrowbarHit,         // scaled by swing speed
        CrowbarRing,        // the bar ringing after a hit (CrowbarRing row), decaying ticks
        Detonator,          // satchel detonator press (doubles as the blast's feedback)
        // Reload (manual): patterns in VR::ReloadHaptic use these.
        SeatPush, SeatGun, SeatCatch,       // magazine / rocket / speed loader home
        ChamberHand, ChamberGun,            // slide / handle / crossbow home
        PumpBack, PumpForwardHand, PumpForwardGun,   // shotgun pump: heavy, low
        SlapHand, SlapGun,                  // MP5 handle slapped out of the notch
        ShellInHand, ShellInGun,
        PinTaken, PinPulledHand, PinPulledGun,
        AmmoFromHip,        // magazine / shell / rocket / speed loader taken
        OutOfAmmo,          // grip at the hip, nothing left (double)
        MagAtWell, RailTick, RocketEngage, RocketTick,
        MagEject,           // eject button: magazine drops
        MagUnlatch, MagRelatch, MagFree, MagHoldGrab, BoltGrab,
        Mp5HandleBack, Mp5Notch, RevolverOpen, RevolverClose,
        // World
        GunKnock, GunScrape, HandKnock, HandScrape, PropPush,
        Pickup, PickupMiss, LadderGrab,
        ItemRefused,        // no room for the item (double, VR::RefuseHaptic)
        ValveGrab, ValveLocked, ValveLimit, ValveTick,
        LeverBump,          // a Xen stick lever knocked over
        TramRub, TramNotch, TramStop,   // rail trams' speed lever: moving it, on a speed step, on stop
        ButtonPress, ButtonSlam, ChargerPalm, ChargerTick, TwoHandGrab,
        CartShake,          // the sample cart's bars while the room shakes, over and over
        ScreenShake,        // anywhere else the view shakes: in the background
        HeartLub, HeartDub,         // health in red (vr_heartbeat.h)
        // UI / input / body zones (hovers: "you are here")
        PanelOpen, PanelHover, PanelClick, PanelPick, PanelRepeat, PanelHold, PanelReset,
        WheelOpen, QuickSwap, WheelDeny,
        UsePress, ButtonTick,       // alt fire / reload / next-prev buttons
        ZoneArmed, ZoneHold, ZoneAction,
        GestureDragStart, GestureDragEnd,
        Hover,                      // bolt in reach, pin in reach, two-hand spot
        Count
    };

    struct Spec
    {
        const char* name;
        Cat cat;
        float amp;      // 0..1 (call sites may scale)
        float hz;       // 40..250 used (above ~300 barely felt on the PSVR2)
        float ms;
    };
    const Spec& Get(Ev ev);
    // Category scale (Debug tab rows, 0..2).
    float CatScale(Cat c);
    const char* CatName(Cat c);
    constexpr float kSupportShare = 0.7f;   // support hand on the gun: this much of a shot

    // Hard limits for every pulse (safety + feel): amplitude 0..1, 40..320 Hz,
    // 5..250 ms. Longer is only the last-shot "long" pattern.
    constexpr float kMinHz = 40.f, kMaxHz = 320.f, kMinMs = 5.f, kMaxMs = 250.f;
}
