#pragma once

// Headset smoothing (game option HeadsetSmoothing, off by default).
//
// The helper normally calls xrEndFrame on every headset refresh and repeats
// the last picture when the game has no new one. The runtime then sees a full
// rate app and never starts its own frame generation (SteamVR Motion
// Smoothing, Windows Mixed Reality motion reprojection, Virtual Desktop SSW,
// Meta ASW). With the option on and the game too slow, the helper submits only
// on every 2nd (or 3rd) refresh, each time with a new picture: what a slow
// native VR game looks like to the runtime.
//
// Off (mode 0) = Divisor() is 1 and nothing here changes the frame loop.
//
// The game renders one pair per head pose we publish, one pose per tick. So a
// tick never waits for a certain pair, only for any new one, and never past
// the cap: a pair that takes longer than a tick lands early in the next one
// and the game keeps working on two frames at a time.
//
// Times in ms, any steady clock. No Windows / OpenXR here: host test
// tools/tests/frame_smoother_test.cpp.

#include <cstdint>

class FrameSmoother
{
public:
    enum Mode { kOff = 0, kWhenSlow = 1, kAlways = 2 };
    enum class Event { None, On, Slower, Faster, FullRate, TryFailed, Stopped };

    int Divisor() const { return m_Div; }
    int CurrentMode() const { return m_Mode; }
    double PeriodMs() const { return m_Period; }
    double WindowTickMs() const { return m_LastTickMs; }
    double WindowHits() const { return m_LastHits; }
    double LatencyMs() const { return m_Latency; }
    double ShiftMs() const { return m_Shift; }

    // What the game needs (bridge helperSmoothing): 0 = off; else bits 0-3 =
    // divisor, bits 8-27 = expected time between two poses in us.
    uint32_t StatusWord() const
    {
        if (m_Mode == kOff || m_Period <= 0.0)
            return 0;
        double tickMs = m_Period * m_Div;
        if (m_LastTickMs > tickMs)
            tickMs = m_LastTickMs;
        uint32_t us = static_cast<uint32_t>(tickMs * 1000.0);
        if (us > 100000u)
            us = 100000u;
        return static_cast<uint32_t>(m_Div) | (us << 8);
    }

    Event SetMode(int mode)
    {
        if (mode < kOff || mode > kAlways)
            mode = kOff;
        if (mode == m_Mode)
            return Event::None;
        const bool was = m_Div > 1;
        m_Mode = mode;
        Restart();
        return was ? Event::Stopped : Event::None;
    }

    // xrWaitFrame returned.
    void TickStart(double now, double reportedPeriodMs)
    {
        NotePeriod(reportedPeriodMs);
        if (m_TickStart > 0.0 && now - m_TickStart < 250.0)
        {
            const double len = now - m_TickStart;
            m_SumTick += len;
            ++m_SumTicks;
            AdjustHold(len);
        }
        m_TickStart = now;
    }

    // Divisor() > 1 only: submit no earlier than HoldUntil (past the refresh
    // we want to skip) and no later than CapUntil, new picture or not.
    double HoldUntil() const { return m_TickStart + (m_Div - 0.8) * m_Period + m_Shift; }
    double CapUntil() const { return m_TickStart + (m_Div - 0.45) * m_Period + m_Shift; }

    // Head pose handed to the game / a pair drawn with that pose arrived.
    void NotePose(int64_t displayTime, double now)
    {
        m_Poses[m_PoseNext++ % kPoses] = { displayTime, now };
    }
    void NotePair(int64_t displayTime, double now)
    {
        for (const Pose& p : m_Poses)
            if (p.displayTime == displayTime && p.ms > 0.0 && now >= p.ms && now - p.ms < 250.0)
            {
                const double l = now - p.ms;
                m_Latency = m_Latency > 0.0 ? m_Latency + (l - m_Latency) * 0.1 : l;
                return;
            }
    }

    // This tick's picture is chosen: newPair = the game had a new one.
    Event TickEnd(double now, bool newPair)
    {
        if (m_Mode == kOff || m_Period <= 0.0)
            return Event::None;
        if (newPair)
        {
            const bool gap = m_LastNew <= 0.0 || now - m_LastNew > kIdleMs;
            m_LastNew = now;
            if (gap)
            {
                ClearWindow(now);
                if (m_Mode == kAlways && m_Div == 1)
                    return Change(2, now, Event::On);
                return Event::None;
            }
        }
        else if (m_LastNew <= 0.0 || now - m_LastNew > kIdleMs)
        {
            // Load, pause, no 3D picture: normal submits until pairs come again.
            const bool was = m_Div > 1;
            Restart();
            return was ? Event::Stopped : Event::None;
        }
        if (now < m_SettleUntil)
        {
            ClearWindow(now);
            return Event::None;
        }
        ++m_Ticks;
        if (newPair)
            ++m_Hits;
        if (now - m_WindowStart < 500.0 || m_Ticks < 10)
            return Event::None;

        const double hits = static_cast<double>(m_Hits) / m_Ticks;
        const double tick = m_SumTicks ? m_SumTick / m_SumTicks : m_Period * m_Div;
        m_LastHits = hits;
        m_LastTickMs = tick;
        ClearWindow(now);

        if (m_Trying)
        {
            m_Trying = false;
            if (hits >= 0.95)
            {
                m_FasterAt = now;
                m_NextTry = now + m_TryDelay;
                return m_Div == 1 ? Event::FullRate : Event::Faster;
            }
            BackOff();
            return Change(m_Div + 1, now, Event::TryFailed);
        }

        // Too slow for this step, twice in a row. At full rate only when the
        // runtime runs us at full rate: one that already slows us down itself
        // needs nothing from here.
        const bool slow = m_Div == 1 ? hits < 0.88 && tick < m_Period * 1.4 : hits < 0.85;
        m_SlowWindows = slow ? m_SlowWindows + 1 : 0;
        if (m_SlowWindows >= 2 && m_Div < kMaxDiv)
        {
            // Fell back soon after a try that looked good: wait longer.
            if (m_FasterAt > 0.0 && now - m_FasterAt < 10000.0)
                BackOff();
            else
                m_TryDelay = kFirstTryMs;
            return Change(m_Div + 1, now, m_Div == 1 ? Event::On : Event::Slower);
        }

        // One step faster for half a second, when pose -> picture is short
        // enough that it can work.
        const int slowest = m_Mode == kAlways ? 2 : 1;
        if (m_Div > slowest && now >= m_NextTry && hits >= 0.95 && m_Latency > 0.0
            && m_Latency < 1.8 * (m_Div - 1) * m_Period)
        {
            Change(m_Div - 1, now, Event::None);
            m_Trying = true;
        }
        return Event::None;
    }

private:
    static constexpr int kMaxDiv = 3;
    static constexpr unsigned kPoses = 16;
    static constexpr double kIdleMs = 250.0, kFirstTryMs = 5000.0, kMaxTryMs = 60000.0;
    struct Pose { int64_t displayTime = 0; double ms = 0.0; };

    void NotePeriod(double p)
    {
        if (!(p > 4.0 && p < 40.0))
            return;
        // A runtime that slows us down may report the longer period. Shorter
        // counts at once, longer only at full rate and when it lasts.
        if (m_Period <= 0.0 || p < m_Period * 0.97)
        {
            m_Period = p;
            m_LongerPeriods = 0;
        }
        else if (p > m_Period * 1.03 && m_Div == 1)
        {
            if (++m_LongerPeriods >= 90)
            {
                m_Period = p;
                m_LongerPeriods = 0;
            }
        }
        else
            m_LongerPeriods = 0;
    }

    // Where in the refresh xrWaitFrame returns, and how long after that a submit
    // still counts for it, differs per runtime, and some do not line it up with
    // refreshes at all. So the hold moves until a tick is as long as wanted:
    // later when ticks come out short, earlier when we slip a refresh.
    void AdjustHold(double len)
    {
        if (m_Div <= 1 || m_SkipLen)
        {
            m_SkipLen = false;
            return;
        }
        const double off = m_Div * m_Period - len;
        m_Shift *= 0.995;
        // Small errors count both ways, or uneven wake-ups would push it later and later.
        if (off > -0.5 * m_Period)
            m_Shift += off * 0.2;
        else
            m_Shift -= 0.1 * m_Period;
        const double lo = -(m_Div - 0.8) * m_Period, hi = 0.8 * m_Period;
        m_Shift = m_Shift < lo ? lo : m_Shift > hi ? hi : m_Shift;
    }

    void BackOff() { m_TryDelay = m_TryDelay * 2.0 < kMaxTryMs ? m_TryDelay * 2.0 : kMaxTryMs; }

    Event Change(int div, double now, Event e)
    {
        m_Div = div;
        m_SlowWindows = 0;
        m_SkipLen = true;   // m_Shift stays: it is about the runtime, not the step
        m_LastTickMs = 0.0;
        m_SettleUntil = now + 200.0;
        m_NextTry = now + m_TryDelay;
        ClearWindow(now);
        return e;
    }

    void ClearWindow(double now)
    {
        m_WindowStart = now;
        m_Ticks = m_Hits = m_SumTicks = 0;
        m_SumTick = 0.0;
    }

    void Restart()
    {
        m_Div = 1;
        m_Trying = false;
        m_Shift = 0.0;
        m_SkipLen = true;
        m_SlowWindows = 0;
        m_LastNew = m_SettleUntil = m_NextTry = m_FasterAt = m_Latency = m_LastTickMs = m_LastHits = 0.0;
        m_TryDelay = kFirstTryMs;
        ClearWindow(0.0);
    }

    int m_Mode = kOff, m_Div = 1, m_SlowWindows = 0, m_LongerPeriods = 0;
    bool m_Trying = false, m_SkipLen = true;
    uint32_t m_Ticks = 0, m_Hits = 0, m_SumTicks = 0, m_PoseNext = 0;
    double m_Period = 0.0, m_TickStart = 0.0, m_LastNew = 0.0, m_WindowStart = 0.0, m_SumTick = 0.0, m_SettleUntil = 0.0,
        m_NextTry = 0.0, m_TryDelay = kFirstTryMs, m_FasterAt = 0.0, m_Latency = 0.0, m_LastTickMs = 0.0, m_LastHits = 0.0,
        m_Shift = 0.0;
    Pose m_Poses[kPoses];
};
