// See vr_satchel_release.h.
#include "vr_satchel_release.h"
#include "vr.h"
#include "game.h"
#include "offsets.h"
#include "server_datamap.h"

#include <atomic>
#include <chrono>

namespace
{
    constexpr int kClips = 64;
    std::atomic<float> g_EventAt[kClips]{};   // 0 = the clip has none

    // The throw's speed is read from the hand up to 30 ms after the release (VR::TryGetThrowVelocity).
    constexpr double kSpeedKnownSec = 0.035;

    struct Fields
    {
        const void* playerMap = nullptr;
        const void* viewMap = nullptr;
        int viewModel = -1, sequence = -1, cycle = -1;
    };
}

void SatchelRelease::Forget()
{
    for (auto& c : g_EventAt)
        c.store(0.f, std::memory_order_relaxed);
}

void SatchelRelease::NoteClip(int seq, float cycle)
{
    if (seq >= 0 && seq < kClips && cycle > 0.f && cycle < 1.f)
        g_EventAt[seq].store(cycle, std::memory_order_relaxed);
}

void VR::SatchelReleaseServerTick(void* player)
{
    using namespace ServerDataMap;
    // Set by the release, cleared when the satchel is made (Hooks::dGrenadeCreate).
    const unsigned until = m_SnarkHandThrowUntil.load(std::memory_order_relaxed);
    if (until == 0 || GetTickCount() >= until || !player || !m_Game || !SatchelHandsActive())
        return;
    double released = 0.0;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        released = m_ThrowReleaseT;
    }
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (now - released < kSpeedKnownSec)
        return;
    static Fields f;
    const void* map = DataMapOf(player);
    if (map != f.playerMap)
    {
        f = Fields{};
        f.playerMap = map;
        f.viewModel = map ? FindField(map, "m_hViewModel", kFieldEHandle) : -1;
        if (f.viewModel < 0)
            Game::logMsg("Satchel throw: no view model field in the player, the charge comes with the game's clip");
    }
    unsigned handle = 0;
    if (!ReadAt(player, f.viewModel, handle) || handle == 0 || handle == ~0u)
        return;
    void* view = m_Game->ServerEntityByIndex(static_cast<int>(handle & Offsets::kEHandleEntryMask));
    const void* viewMap = view ? DataMapOf(view) : nullptr;
    if (!viewMap)
        return;
    if (viewMap != f.viewMap)
    {
        f.viewMap = viewMap;
        f.sequence = FindField(viewMap, "m_nSequence", kFieldInteger);
        f.cycle = FindField(viewMap, "m_flCycle", kFieldFloat);
        if (f.sequence < 0 || f.cycle < 0)
            Game::logMsg("Satchel throw: view model fields not found (%d %d), the charge comes with the game's clip", f.sequence, f.cycle);
    }
    int seq = -1;
    float cycle = 0.f;
    if (!ReadAt(view, f.sequence, seq) || !ReadAt(view, f.cycle, cycle) || seq < 0 || seq >= kClips)
        return;
    const float at = g_EventAt[seq].load(std::memory_order_relaxed);
    if (at <= 0.f || !(cycle >= 0.f) || cycle >= at)
        return;   // the clip has not started yet, or is past it
    if (WriteAt(view, f.cycle, at))
        Game::logMsg("Satchel throw: clip moved on from %.2f to its release at %.2f, %.0f ms after the hand let go", cycle, at,
            (now - released) * 1000.0);
}
