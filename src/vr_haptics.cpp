// One place for every controller buzz: the event table (vr_haptics.h), sending with the
// safety limits, the queue for second ticks, the shot / reload / last-shot patterns and
// the Debug tab HAPTIC TEST. Call sites only name events.
#include "vr.h"
#include "vr_haptics.h"
#include "game.h"
#include "bmvr_flags.h"
#include "openxr_helper_bridge.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace bmvr::haptics
{
    namespace
    {
        // amp, Hz, ms. Low frequency = punch (shots, hits, heavy parts), 110-200 Hz =
        // mechanical clicks, 200-250 Hz = light UI ticks and hovers. Strengths that must
        // feel different are kept >= 0.2 apart (the user could not tell 0.7 from 0.8).
        constexpr Spec kTable[] = {
            // Weapons. Shot strength from the shot sound (shotgun = 1.0), length ~ sound body / 4.
            { "shot shotgun", Cat::Weapons, 1.00f, 50.f, 90.f },
            { "shot 357", Cat::Weapons, 0.95f, 55.f, 75.f },
            { "shot rpg", Cat::Weapons, 1.00f, 40.f, 110.f },
            { "shot tau", Cat::Weapons, 0.70f, 70.f, 80.f },
            { "shot gluon", Cat::Weapons, 0.50f, 60.f, 60.f },
            { "shot hivehand", Cat::Weapons, 0.70f, 90.f, 45.f },
            { "shot mp5", Cat::Weapons, 0.60f, 70.f, 40.f },     // < 75 ms: full auto
            { "shot glock", Cat::Weapons, 0.55f, 80.f, 40.f },
            { "shot crossbow", Cat::Weapons, 0.55f, 90.f, 55.f },
            { "shot snark", Cat::Weapons, 0.20f, 160.f, 20.f },
            { "shot other", Cat::Weapons, 0.50f, 80.f, 45.f },
            { "dry fire", Cat::Weapons, 0.40f, 200.f, 20.f },
            { "crowbar hit", Cat::Weapons, 1.00f, 55.f, 100.f },
            { "crowbar ring", Cat::Weapons, 0.60f, 150.f, 20.f },     // callers decay it   // full strength, length by swing speed
            { "detonator", Cat::Weapons, 0.40f, 100.f, 40.f },
            // Reload
            { "seat push", Cat::Reload, 0.45f, 120.f, 35.f },
            { "seat gun", Cat::Reload, 0.30f, 120.f, 30.f },
            { "seat catch", Cat::Reload, 0.25f, 160.f, 20.f },
            { "chamber hand", Cat::Reload, 0.45f, 110.f, 35.f },
            { "chamber gun", Cat::Reload, 0.35f, 110.f, 30.f },
            { "pump back", Cat::Reload, 0.45f, 80.f, 60.f },
            { "pump forward hand", Cat::Reload, 0.55f, 70.f, 70.f },
            { "pump forward gun", Cat::Reload, 0.35f, 70.f, 45.f },
            { "slap hand", Cat::Reload, 0.60f, 80.f, 50.f },
            { "slap gun", Cat::Reload, 0.35f, 80.f, 40.f },
            { "shell in hand", Cat::Reload, 0.35f, 160.f, 25.f },
            { "shell in gun", Cat::Reload, 0.15f, 160.f, 20.f },
            { "pin taken", Cat::Reload, 0.30f, 160.f, 25.f },
            { "pin pulled hand", Cat::Reload, 0.45f, 120.f, 40.f },
            { "pin pulled gun", Cat::Reload, 0.15f, 120.f, 25.f },
            { "ammo from hip", Cat::Reload, 0.30f, 160.f, 25.f },
            { "out of ammo", Cat::Reload, 0.25f, 200.f, 20.f },
            { "mag at well", Cat::Reload, 0.25f, 180.f, 20.f },
            { "rail tick", Cat::Reload, 1.00f, 200.f, 15.f },    // callers scale (0.08-0.6)
            { "rocket engage", Cat::Reload, 0.30f, 120.f, 30.f },
            { "rocket tick", Cat::Reload, 0.15f, 200.f, 15.f },
            { "mag eject", Cat::Reload, 0.35f, 160.f, 30.f },
            { "mag unlatch", Cat::Reload, 0.30f, 160.f, 25.f },
            { "mag relatch", Cat::Reload, 0.30f, 160.f, 25.f },
            { "mag free", Cat::Reload, 0.20f, 200.f, 20.f },
            { "mag hold grab", Cat::Reload, 0.25f, 200.f, 20.f },
            { "bolt grab", Cat::Reload, 0.30f, 160.f, 25.f },
            { "mp5 handle back", Cat::Reload, 0.30f, 140.f, 30.f },
            { "mp5 notch", Cat::Reload, 0.35f, 140.f, 30.f },
            { "revolver open", Cat::Reload, 0.35f, 140.f, 30.f },
            { "revolver close", Cat::Reload, 0.45f, 100.f, 40.f },
            // World
            { "gun knock", Cat::World, 0.60f, 70.f, 45.f },      // callers scale by speed
            { "gun scrape", Cat::World, 0.18f, 200.f, 15.f },
            { "hand knock", Cat::World, 0.50f, 80.f, 40.f },     // callers scale by speed
            { "hand scrape", Cat::World, 0.15f, 200.f, 15.f },
            { "prop push", Cat::World, 0.50f, 90.f, 35.f },      // callers scale by speed
            { "pickup", Cat::World, 0.30f, 160.f, 30.f },
            { "pickup miss", Cat::World, 0.15f, 200.f, 15.f },
            { "ladder grab", Cat::World, 0.30f, 120.f, 30.f },
            { "item refused", Cat::World, 0.50f, 75.f, 50.f },   // twice; low, so nothing like the hover tick
            { "valve grab", Cat::World, 0.30f, 120.f, 30.f },
            { "valve locked", Cat::World, 0.50f, 70.f, 50.f },
            { "valve limit", Cat::World, 0.40f, 90.f, 40.f },
            { "valve tick", Cat::World, 0.15f, 200.f, 15.f },
            { "lever bump", Cat::World, 0.90f, 55.f, 80.f },      // callers scale by speed
            // A big rusty handle (user 2026-12-23: the wheel tick was far too subtle for it).
            { "tram lever rub", Cat::World, 0.20f, 65.f, 24.f },     // callers vary it: uneven, stronger when pulled fast
            { "tram lever notch", Cat::World, 1.00f, 60.f, 80.f },   // + a 0.4x echo
            { "tram lever stop", Cat::World, 1.00f, 50.f, 120.f },    // + the echo
            { "button press", Cat::World, 0.40f, 140.f, 30.f },
            { "button slam", Cat::World, 0.90f, 65.f, 80.f },     // a big button hit with the flat hand (user 2026-12-29: felt nothing)
            { "charger palm", Cat::World, 0.25f, 160.f, 25.f },
            { "charger tick", Cat::World, 0.25f, 200.f, 20.f },
            { "two-hand grab", Cat::World, 0.30f, 140.f, 25.f },
            { "cart shake", Cat::World, 1.00f, 45.f, 110.f },     // callers scale by the shake
            { "screen shake", Cat::World, 1.00f, 45.f, 110.f },   // scaled by g_ScreenShakeHaptics
            { "heart lub", Cat::World, 1.00f, 55.f, 60.f },      // in the background; scaled by g_HeartbeatStrength
            { "heart dub", Cat::World, 0.67f, 70.f, 45.f },
            // UI / input / zones
            { "panel open", Cat::Ui, 0.30f, 200.f, 25.f },
            { "panel hover", Cat::Ui, 0.15f, 250.f, 10.f },
            { "panel click", Cat::Ui, 0.30f, 200.f, 20.f },
            { "panel pick", Cat::Ui, 0.25f, 200.f, 20.f },
            { "panel repeat", Cat::Ui, 0.10f, 250.f, 10.f },
            { "panel hold", Cat::Ui, 0.35f, 200.f, 15.f },       // callers ramp 0.3 -> 1
            { "panel reset", Cat::Ui, 0.55f, 120.f, 40.f },
            { "wheel open", Cat::Ui, 0.30f, 200.f, 25.f },
            { "quick swap", Cat::Ui, 0.30f, 200.f, 25.f },
            { "wheel deny", Cat::Ui, 0.35f, 200.f, 20.f },
            { "use press", Cat::Ui, 0.25f, 180.f, 20.f },
            { "button tick", Cat::Ui, 0.20f, 200.f, 15.f },
            { "zone armed", Cat::Ui, 0.20f, 220.f, 15.f },
            { "zone hold", Cat::Ui, 0.40f, 200.f, 20.f },        // callers ramp 0.25 -> 1
            { "zone action", Cat::Ui, 0.35f, 140.f, 30.f },
            { "gesture drag start", Cat::Ui, 0.30f, 200.f, 20.f },
            { "gesture drag end", Cat::Ui, 0.20f, 200.f, 15.f },
            { "hover", Cat::Ui, 0.20f, 220.f, 15.f },
        };
        static_assert(sizeof(kTable) / sizeof(kTable[0]) == static_cast<size_t>(Ev::Count),
            "one row per haptics::Ev, in enum order");
    }

    const Spec& Get(Ev ev)
    {
        const size_t i = static_cast<size_t>(ev);
        return kTable[i < static_cast<size_t>(Ev::Count) ? i : 0];
    }

    float CatScale(Cat c)
    {
        const int i = static_cast<int>(c);
        return (i >= 0 && i < static_cast<int>(Cat::Count)) ? std::clamp(bmvr::g_HapticScale[i], 0.f, 2.f) : 1.f;
    }

    const char* CatName(Cat c)
    {
        static const char* kNames[] = { "weapons", "reload", "world", "ui" };
        const int i = static_cast<int>(c);
        return (i >= 0 && i < static_cast<int>(Cat::Count)) ? kNames[i] : "?";
    }
}

namespace
{
    using namespace bmvr::haptics;

    std::mutex g_HapticMutex;
    // Per hand: the last pulse (one request slot per hand in the bridge, so a second
    // pulse before the helper's next read replaces the first; keep the stronger).
    struct LastPulse { DWORD ms = 0; float amp = 0.f; DWORD until = 0; bool background = false; };
    LastPulse g_Last[2];
    constexpr DWORD kSameFrameMs = 12;
    constexpr DWORD kQuietMs = 200;   // this long after any other pulse no background one

    struct Queued { DWORD at; Ev ev; vr::ETrackedControllerRole hand; float ampScale, msScale; };
    std::array<Queued, 12> g_Queue{};
    bool g_QueueUsed[12]{};

    bool g_EvLogged[static_cast<size_t>(Ev::Count)]{};
    int g_Logs = 0;
}

void VR::SendHaptic(vr::ETrackedControllerRole hand, float amp, float hz, float ms, const char* what, bool background)
{
    if (!bmvr::g_Haptics || PauseUiActive() || !m_OpenXrHelperBridgeActive)
        return;
    if (hand != vr::TrackedControllerRole_LeftHand && hand != vr::TrackedControllerRole_RightHand)
        return;
    amp = std::clamp(amp, 0.f, 1.f);
    if (amp < 0.01f)
        return;
    hz = std::clamp(hz, kMinHz, kMaxHz);
    ms = std::clamp(ms, kMinMs, kMaxMs);
    const int h = hand == vr::TrackedControllerRole_LeftHand ? 0 : 1;
    {
        std::lock_guard<std::mutex> lock(g_HapticMutex);
        const DWORD now = GetTickCount();
        const bool overBackground = g_Last[h].background && !background;   // anything else goes before it, however weak
        if (background && !g_Last[h].background && g_Last[h].ms != 0 && static_cast<int>(g_Last[h].until + kQuietMs - now) > 0)
            return;
        if (!overBackground && g_Last[h].ms != 0 && now - g_Last[h].ms < kSameFrameMs && amp < g_Last[h].amp)
            return;
        // A new pulse replaces the one playing on the controller: a weaker one
        // (a wall scrape or knock right after a crowbar hit or shot) must not
        // cut a stronger one short (user 2026-12-15: crowbar hits felt weaker
        // than scraping; the log showed knock + scrape right after each hit).
        if (!overBackground && g_Last[h].ms != 0 && static_cast<int>(g_Last[h].until - now) > 0 && amp < 0.8f * g_Last[h].amp)
            return;
        g_Last[h] = { now ? now : 1, amp, (now ? now : 1) + static_cast<DWORD>(ms), background };
    }
    L4D2VR_PublishOpenXrHapticRequest(h == 0 ? L4D2VR_OPENXR_HAND_LEFT : L4D2VR_OPENXR_HAND_RIGHT,
        ms / 1000.f, hz, amp);
    (void)what;
}

void VR::Buzz(Ev ev, vr::ETrackedControllerRole hand, float ampScale, float msScale, float hzOverride)
{
    const Spec& s = Get(ev);
    const float hz = hzOverride > 0.f ? hzOverride : s.hz;
    const float amp = s.amp * std::max(ampScale, 0.f) * CatScale(s.cat);
    const float ms = s.ms * std::max(msScale, 0.1f);
    {
        std::lock_guard<std::mutex> lock(g_HapticMutex);
        const size_t i = static_cast<size_t>(ev);
        if (!g_EvLogged[i] || g_Logs < 30)
        {
            g_EvLogged[i] = true;
            ++g_Logs;
            Game::logMsg("Haptic: %s, %s hand, amp %.2f, %.0f Hz, %.0f ms", s.name,
                hand == vr::TrackedControllerRole_LeftHand ? "left" : "right", amp, hz, ms);
        }
    }
    SendHaptic(hand, amp, hz, ms, s.name, ev == Ev::HeartLub || ev == Ev::HeartDub || ev == Ev::ScreenShake);
}

void VR::BuzzLater(DWORD delayMs, Ev ev, vr::ETrackedControllerRole hand, float ampScale, float msScale)
{
    std::lock_guard<std::mutex> lock(g_HapticMutex);
    for (size_t i = 0; i < g_Queue.size(); ++i)
    {
        if (g_QueueUsed[i])
            continue;
        const DWORD at = GetTickCount() + delayMs;
        g_Queue[i] = { at ? at : 1, ev, hand, ampScale, msScale };
        g_QueueUsed[i] = true;
        return;
    }
}

void VR::PumpHaptics()
{
    Queued due[12];
    int n = 0;
    {
        std::lock_guard<std::mutex> lock(g_HapticMutex);
        const DWORD now = GetTickCount();
        for (size_t i = 0; i < g_Queue.size(); ++i)
        {
            if (g_QueueUsed[i] && static_cast<long>(now - g_Queue[i].at) >= 0)
            {
                due[n++] = g_Queue[i];
                g_QueueUsed[i] = false;
            }
        }
    }
    for (int i = 0; i < n; ++i)
        Buzz(due[i].ev, due[i].hand, due[i].ampScale, due[i].msScale);
}

Ev VR::ShotEvent() const
{
    const uint32_t f = m_VmClassFlags.load(std::memory_order_relaxed);
    if (f & kVmFlagShotgun) return Ev::ShotShotgun;
    if (f & kVmFlag357) return Ev::Shot357;
    if (f & kVmFlagRpg) return Ev::ShotRpg;
    if (f & kVmFlagTau) return Ev::ShotTau;
    if (f & kVmFlagGluon) return Ev::ShotGluon;
    if (f & kVmFlagHivehand) return Ev::ShotHivehand;
    if (f & kVmFlagMp5) return Ev::ShotMp5;
    if (f & kVmFlagGlock) return Ev::ShotGlock;
    if (f & kVmFlagCrossbow) return Ev::ShotCrossbow;
    if (f & kVmFlagSnark) return Ev::ShotSnark;
    return Ev::ShotOther;
}

void VR::BuzzShot(float ampScale)
{
    const Ev ev = ShotEvent();
    Buzz(ev, GunHandRole(), ampScale);
    // Support hand on the gun (user 2026-12-13): the shot through it too, weaker.
    if (const auto support = SupportHandRole(); support != vr::TrackedControllerRole_Invalid)
        Buzz(ev, support, ampScale * kSupportShare);
}

void VR::StartLastShotHaptic()
{
    const float strength = std::clamp(bmvr::g_LastShotHapticStrength, 0.05f, 1.f);
    const int mode = static_cast<int>(bmvr::g_LastShotHaptic + 0.5f);
    const Ev ev = ShotEvent();
    static int s_log;
    if (s_log < 20)
    {
        Game::logMsg("Last shot haptic mode=%d strength=%.2f (%s)", mode, strength, Get(ev).name);
        ++s_log;
    }
    if (mode == 2)
    {
        // One longer buzz: the shot's strength and frequency, 220 ms.
        const Spec& s = Get(ev);
        SendHaptic(GunHandRole(), s.amp * strength * CatScale(s.cat), s.hz, 220.f, "last shot long");
        return;
    }
    // Double: the shot, then a second, weaker one right after it (trigger hand only).
    BuzzShot(strength);
    BuzzLater(120, ev, GunHandRole(), strength * 0.6f, 0.6f);
}

void VR::StartDryFireHaptic()
{
    const float strength = std::clamp(bmvr::g_DryFireHapticStrength, 0.05f, 1.f);
    const int mode = static_cast<int>(bmvr::g_DryFireHaptic + 0.5f);
    static int s_log;
    if (s_log < 20 && mode != 0)
    {
        Game::logMsg("Dry fire haptic mode=%d strength=%.2f", mode, strength);
        ++s_log;
    }
    if (mode == 0)
        return;
    Buzz(Ev::DryFire, GunHandRole(), strength);
    // "Nope": the same click twice in quick succession.
    if (mode == 2)
        BuzzLater(85, Ev::DryFire, GunHandRole(), strength);
}

void VR::StartDenyHaptic()
{
    // Same "nope" as dry fire, always on, on the wheel hand.
    const auto hand = WeaponMenuHandRole();
    Buzz(Ev::WheelDeny, hand);
    BuzzLater(85, Ev::WheelDeny, hand);
}

void VR::RefuseHaptic(vr::ETrackedControllerRole hand)
{
    // Brought to its place and let go there right after: one "no".
    static std::atomic<DWORD> s_last[2]{};
    const DWORD now = GetTickCount();
    std::atomic<DWORD>& last = s_last[hand == vr::TrackedControllerRole_LeftHand ? 0 : 1];
    if (now - last.load(std::memory_order_relaxed) < 600)
        return;
    last.store(now, std::memory_order_relaxed);
    Buzz(Ev::ItemRefused, hand);
    BuzzLater(130, Ev::ItemRefused, hand);
}

void VR::ReloadHaptic(ReloadFeel feel)
{
    const auto L = OffHandRole();
    const auto R = GunHandRole();
    static const char* kFeel[] = { "seat", "shell in", "chamber", "pin taken", "pin pulled", "pump", "slap" };
    Game::logMsg("Reload haptic: %s", kFeel[static_cast<int>(feel)]);
    switch (feel)
    {
    case ReloadFeel::Seat:
        // Click-clack: the hand pushing it home, the gun taking it, then the catch.
        Buzz(Ev::SeatPush, L);
        Buzz(Ev::SeatGun, R);
        BuzzLater(70, Ev::SeatCatch, L);
        break;
    case ReloadFeel::ShellIn:
        Buzz(Ev::ShellInHand, L);
        Buzz(Ev::ShellInGun, R);
        break;
    case ReloadFeel::Chamber:
        Buzz(Ev::ChamberHand, L);
        Buzz(Ev::ChamberGun, R);
        break;
    case ReloadFeel::PinTaken:
        Buzz(Ev::PinTaken, L);
        break;
    case ReloadFeel::PinPulled:
        Buzz(Ev::PinPulledHand, L);
        Buzz(Ev::PinPulledGun, R);
        break;
    case ReloadFeel::Pump:
        // A pump is heavy (user 2026-12-14): a low, firm push, below the shot.
        Buzz(Ev::PumpForwardHand, L);
        Buzz(Ev::PumpForwardGun, R);
        break;
    case ReloadFeel::Slap:
        Buzz(Ev::SlapHand, L);
        Buzz(Ev::SlapGun, R);
        break;
    }
}

// --- Debug tab HAPTIC TEST (user 2026-12-14) ---------------------------------------

namespace
{
    struct HapticTestStep { float amp, hz, ms; };
    struct HapticTestRun
    {
        const char* name = nullptr;
        std::vector<HapticTestStep> steps;
        size_t next = 0;
        DWORD nextMs = 0;
        DWORD gapMs = 900;
        bool done = true;
        char status[96] = "idle";
    };
    HapticTestRun g_HapticTest;
}

const char* bmvr::HapticTestStatusText()
{
    return g_HapticTest.status;
}

void VR::StartHapticTest(int kind)
{
    const float amp = std::clamp(bmvr::g_HapticTestAmp, 0.05f, 1.f);
    const float hz = std::clamp(bmvr::g_HapticTestFreq, 0.f, 1000.f);
    const float ms = std::clamp(bmvr::g_HapticTestMs, 1.f, 500.f);
    HapticTestRun& t = g_HapticTest;
    t.steps.clear();
    t.next = 0;
    t.gapMs = 900;
    switch (kind)
    {
    case 0:
        t.name = "buzz";
        t.steps.push_back({ amp, hz, ms });
        break;
    case 1:
        // Yours, then what a shotgun shot sends now (the haptic table).
        t.name = "yours, then a shot";
        t.steps.push_back({ amp, hz, ms });
        {
            const Spec& s = Get(Ev::ShotShotgun);
            t.steps.push_back({ s.amp, s.hz, s.ms });
        }
        break;
    case 2:
        t.name = "strength steps";
        for (int i = 1; i <= 10; ++i)
            t.steps.push_back({ i * 0.1f, hz, ms });
        break;
    case 3:
        t.name = "length steps";
        for (float l : { 5.f, 10.f, 15.f, 20.f, 30.f, 45.f, 70.f, 100.f, 150.f, 200.f })
            t.steps.push_back({ amp, hz, l });
        break;
    case 4:
        t.name = "frequency steps";
        for (float f : { 0.f, 40.f, 80.f, 120.f, 160.f, 200.f, 250.f, 320.f, 500.f, 1000.f })
            t.steps.push_back({ amp, f, ms });
        break;
    default:
        return;
    }
    // After the panel's own click tick has played out.
    t.nextMs = GetTickCount() + 500;
    t.done = false;
    strcpy_s(t.status, "starting...");
    Game::logMsg("Haptic test: %s, %d step(s), hand %s, bridge=%d", t.name, static_cast<int>(t.steps.size()),
        bmvr::g_HapticTestHand >= 1.5f ? "both" : bmvr::g_HapticTestHand >= 0.5f ? "left" : "right",
        m_OpenXrHelperBridgeActive ? 1 : 0);
    m_SettingsDirty = true;
}

void VR::PumpHapticTest()
{
    HapticTestRun& t = g_HapticTest;
    if (t.done || static_cast<long>(GetTickCount() - t.nextMs) < 0)
        return;
    // One gap after the last step: the end is shown, so a step that is not felt
    // never looks like the end of the test.
    if (t.next >= t.steps.size())
    {
        t.done = true;
        _snprintf(t.status, sizeof(t.status) - 1, "DONE (%d of %d)",
            static_cast<int>(t.steps.size()), static_cast<int>(t.steps.size()));
        Game::logMsg("Haptic test: %s done", t.name);
        m_SettingsDirty = true;
        return;
    }
    const HapticTestStep s = t.steps[t.next++];
    t.nextMs = GetTickCount() + t.gapMs;
    const int hand = static_cast<int>(bmvr::g_HapticTestHand + 0.5f);
    // Straight to the helper: the test explores outside the gameplay limits.
    if (m_OpenXrHelperBridgeActive)
    {
        if (hand != 1)
            L4D2VR_PublishOpenXrHapticRequest(L4D2VR_OPENXR_HAND_RIGHT, s.ms / 1000.f, s.hz, s.amp);
        if (hand != 0)
            L4D2VR_PublishOpenXrHapticRequest(L4D2VR_OPENXR_HAND_LEFT, s.ms / 1000.f, s.hz, s.amp);
    }
    char hz[16];
    if (s.hz > 0.f)
        _snprintf(hz, sizeof(hz) - 1, "%.0f Hz", s.hz);
    else
        strcpy_s(hz, "default");
    // The row fits ~28 characters: no test name (the button says which one).
    _snprintf(t.status, sizeof(t.status) - 1, "%d/%d: %.2f, %s, %.0f ms%s", static_cast<int>(t.next),
        static_cast<int>(t.steps.size()), s.amp, hz, s.ms, m_OpenXrHelperBridgeActive ? "" : " (no helper)");
    Game::logMsg("Haptic test: %s step %d/%d amp=%.2f freq=%s len=%.0f ms", t.name, static_cast<int>(t.next),
        static_cast<int>(t.steps.size()), s.amp, hz, s.ms);
    m_SettingsDirty = true;
}
