// Host test for OpenXRHelper64/frame_smoother.h (no game, no headset):
//   g++ -std=c++17 -O1 -g -IOpenXRHelper64 tools/tests/frame_smoother_test.cpp -o /tmp/fst && /tmp/fst
// Simulates runtime + helper loop + a game that draws one pair per head pose (CPU, then a GPU queue).
// Shows the pacing only: whether a real runtime then generates frames needs a headset.
#include "frame_smoother.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <vector>

struct Load { double cpu, gpu; };
struct Result { double submits, fresh, even; int div, changes; double maxGap; };

// throttle: 1 = the runtime runs us at full rate, 2 = it halves us itself once we miss refreshes,
// 0 = not lined up with refreshes: at least one period per frame, else at once (OpenXR Simulator).
// g_Hz: headset rate; g_Jitter: xrWaitFrame returns up to this many ms late; g_Phase: where in the
// refresh it returns (0-1). Changed by the matrix at the end only.
static double g_Hz = 90.0, g_Jitter = 0.0, g_Phase = 0.0;
static Result Run(int mode, std::function<Load(double)> load, double seconds, int throttle = 1, double from = 0.6)
{
    const double P = 1000.0 / g_Hz, dt = 0.05;
    // The helper's own read wait (HelperReadWaitMs), cut short of the refresh (PickupPhase::LimitWait).
    const double readWait = std::max(0.0, std::min(4.0, (1.0 - g_Phase) * P - g_Jitter - 1.0));
    FrameSmoother s;
    unsigned seed = 12345;
    auto late = [&] { seed = seed * 1103515245u + 12345u; return g_Jitter * ((seed >> 16) & 0x7fff) / 32767.0; };
    s.SetMode(mode);
    int64_t pose = 0, latched = 0;                    // display times
    int64_t work = 0;                                 // pose the game's CPU works on
    double cpuDone = 0;
    std::deque<int64_t> gpu; double gpuDone = 0;
    int64_t pair = 0, shown = 0;
    enum { Wait, Read } st = Wait;
    double readAt = 0, tickAt = P, lastEnd = 0, lastFresh = 0, maxGap = 0;
    int submits = 0, fresh = 0, odd = 0, changes = 0, lastDiv = 1, slowRuns = 0;
    std::vector<double> steps;
    const double T = seconds * 1000.0, t0 = T * from;
    for (double t = 1; t < T; t += dt)
    {
        const Load l = load(t / 1000.0);
        if (!work && pose != latched && gpu.size() < 2) { work = latched = pose; cpuDone = t + l.cpu; }
        if (work && t >= cpuDone) { if (gpu.empty()) gpuDone = t + l.gpu; gpu.push_back(work); work = 0; }
        if (!gpu.empty() && t >= gpuDone)
        {
            pair = gpu.front(); gpu.pop_front(); s.NotePair(pair, t);
            if (!gpu.empty()) gpuDone = t + l.gpu;
        }
        if (st == Wait && t >= tickAt)
        {
            s.TickStart(t, P);
            pose = static_cast<int64_t>(t * 1000); s.NotePose(pose, t);
            st = Read;
            readAt = t;
        }
        if (st == Read)
        {
            const bool isNew = pair != 0 && pair != shown;
            if (s.Divisor() > 1 && t < s.CapUntil() && !(isNew && t >= s.HoldUntil()))
                continue;
            if (s.Divisor() == 1 && !isNew && t < readAt + readWait)
                continue;
            s.TickEnd(t, isNew);
            if (t > t0)
            {
                ++submits;
                if (isNew) { ++fresh; steps.push_back(std::round((t - lastFresh) / P)); maxGap = std::max(maxGap, t - lastFresh); }
                if (s.Divisor() != lastDiv) ++changes;
            }
            lastDiv = s.Divisor();
            if (isNew) { shown = pair; lastFresh = t; }
            slowRuns = t - lastEnd > 1.5 * P ? std::min(slowRuns + 1, 20) : 0;
            lastEnd = t;
            tickAt = throttle ? (std::floor(t / P) + 1 + g_Phase) * P + 0.3 + late() : std::max(tickAt + P, t + 1.0 + late());
            if (throttle == 2 && slowRuns >= 10) { const int64_t k = (int64_t)std::floor(t / P) + 1; tickAt = (k + (k & 1) + g_Phase) * P + 0.3 + late(); }
            st = Wait;
        }
    }
    for (size_t i = 1; i < steps.size(); ++i) if (steps[i] != steps[i - 1]) ++odd;
    const double sec = (T - t0) / 1000.0;
    return { submits / sec, fresh / sec, steps.size() > 1 ? 1.0 - (double)odd / (steps.size() - 1) : 0, s.Divisor(), changes, maxGap };
}

static int g_Fail;
static void Check(bool ok, const char* what, const Result& r)
{
    std::printf("%s %-46s submits %5.1f/s new %5.1f/s even %3.0f%% every %d, changes %d, longest gap %.1f ms\n",
        ok ? "ok  " : "FAIL", what, r.submits, r.fresh, r.even * 100, r.div, r.changes, r.maxGap);
    if (!ok) ++g_Fail;
}

int main()
{
    auto fixed = [](double c, double g) { return [=](double) { return Load{ c, g }; }; };
    Result r;
    r = Run(0, fixed(6, 15), 20);
    Check(std::fabs(r.submits - 90) < 1 && r.div == 1, "off, slow game: still every refresh", r);
    r = Run(1, fixed(5, 8), 20);
    Check(r.div == 1 && r.fresh > 88 && r.changes == 0, "when slow, fast game: untouched", r);
    r = Run(1, fixed(6, 13), 60);
    Check(r.div == 2 && std::fabs(r.fresh - 45) < 2 && r.changes <= 2 && r.even > .9, "when slow, 77 fps game: steady 45, rare tries", r);
    r = Run(1, fixed(6, 13), 60, 2);
    Check(r.div == 2 && std::fabs(r.fresh - 45) < 2 && r.even > .9, "same, runtime also halves us", r);
    r = Run(1, fixed(6, 13), 60, 0);
    Check(r.div == 2 && std::fabs(r.fresh - 45) < 2.5 && std::fabs(r.submits - 45) < 2.5, "same, runtime not lined up with refreshes", r);
    r = Run(2, fixed(5, 5), 20, 0);
    Check(r.div == 2 && std::fabs(r.fresh - 45) < 1.5, "always, runtime not lined up", r);
    r = Run(1, fixed(5, 8), 20, 0);
    Check(r.div == 1 && r.fresh > 88 && r.changes == 0, "fast game, runtime not lined up: untouched", r);
    r = Run(1, fixed(8, 28), 60, 0);
    Check(r.div == 3 && std::fabs(r.fresh - 30) < 2, "36 fps, runtime not lined up", r);
    r = Run(1, fixed(10, 20), 20);
    Check(r.div == 2 && std::fabs(r.fresh - 45) < 1 && r.even > .97, "50 fps, pose to picture over a tick: still 45", r);
    r = Run(1, fixed(8, 28), 60);
    Check(r.div == 3 && std::fabs(r.fresh - 30) < 2 && r.even > .9, "36 fps game: steady 30", r);
    r = Run(2, fixed(5, 5), 20);
    Check(r.div == 2 && std::fabs(r.fresh - 45) < 1 && r.even > .97, "always, fast game: steady 45", r);
    r = Run(1, [](double s) { return s < 10 ? Load{ 6, 14 } : Load{ 5, 6 }; }, 40, 1, .8);
    Check(r.div == 1 && r.fresh > 88, "gets fast again: back to 90", r);
    r = Run(1, [](double s) { return s < 5 ? Load{ 5, 6 } : s < 6.5 ? Load{ 900, 6 } : Load{ 5, 6 }; }, 14, 1, .7);
    Check(r.div == 1 && r.fresh > 88, "after a load: 90", r);
    r = Run(1, fixed(5, 60), 20);
    Check(r.submits > 25 && r.maxGap < 130, "16 fps: never blocks the headset", r);
    r = Run(1, [](double s) { return Load{ 5, 9.5 + 2.5 * std::sin(s * 40) }; }, 60, 1, .2);
    Check(r.changes <= 12, "borderline load: few switches in 48 s", r);

    // Other headsets, uneven wake-ups, other wake-up points. Loads are in refreshes, so every
    // headset gets the same task: a game at 1.3 refreshes a frame belongs at half rate.
    for (double hz : { 72.0, 80.0, 90.0, 120.0, 144.0 })
        for (double jitter : { 0.0, 1.5 })
            for (double phase : { 0.0, 0.35, 0.7, 0.9 })
                for (int throttle : { 0, 1, 2 })
                {
                    g_Hz = hz; g_Jitter = jitter; g_Phase = phase;
                    const double P = 1000.0 / hz;
                    // No lined-up refreshes: no phase. Wakes later than the refresh itself: nothing can keep a rate there.
                    if (throttle ? (1.0 - phase) * P < jitter + 0.5 : phase > 0.0)
                        continue;
                    char what[96];
                    std::snprintf(what, sizeof(what), "slow  %3.0f Hz jitter %.1f phase %.2f runtime %d", hz, jitter, phase, throttle);
                    r = Run(1, fixed(0.5 * P, 1.3 * P), 40, throttle);
                    Check(r.div == 2 && std::fabs(r.fresh - hz / 2) < hz * 0.04 && r.submits < hz * 0.55, what, r);
                    what[0] = 'A';
                    r = Run(2, fixed(0.4 * P, 0.5 * P), 15, throttle);
                    Check(r.div == 2 && std::fabs(r.fresh - hz / 2) < hz * 0.04 && r.submits < hz * 0.55, what, r);
                    what[0] = 'F';
                    r = Run(1, fixed(0.4 * P, 0.6 * P), 15, throttle);
                    // Left alone if it is a full rate game with the option off.
                    const Result off = Run(0, fixed(0.4 * P, 0.6 * P), 15, throttle);
                    if (off.fresh > hz * 0.95)
                        Check(r.div == 1 && r.fresh > hz * 0.95, what, r);
                    else
                        std::printf("n/a  %s: %.1f new/s of %.0f with the option off\n", what, off.fresh, hz);
                }
    std::printf(g_Fail ? "%d FAILED\n" : "all ok\n", g_Fail);
    return g_Fail != 0;
}
