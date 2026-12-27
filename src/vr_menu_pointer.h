// The menu pointer on the headset's clock. The menu is drawn on one thread while hand poses arrive on another: a frame can
// find the pose of the frame before, and the next one two new ones, and the cursor stood and jumped by turns (user
// 2026-12-27, the main menu in its map). Every pose says when it is shown; the pointer is played back along those times,
// a frame and a half behind the newest.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

class MenuPointerClock
{
public:
    // x, y: where the newest pose (shown at `shownNs`) points; dt: seconds since the last call; hz: the headset's.
    // Out: where the cursor goes; the return value is the time it moved on by (s), for smoothing.
    float Step(int64_t shownNs, float& x, float& y, float dt, float hz)
    {
        const double period = 1.0 / hz, t = shownNs * 1e-9;
        // Frames are shown a whole number of headset frames apart, however unevenly this is called: by the average.
        m_dt = m_dt > 0.0 && dt < 0.079f ? m_dt + (dt - m_dt) * 0.03 : (m_dt > 0.0 ? m_dt : period);
        const double frames = std::floor(m_dt / period + 0.5);
        const bool whole = frames >= 1.0 && std::fabs(m_dt / period - frames) < 0.2;
        const double even = whole ? frames * period : m_dt, behind = 1.5 * std::max(period, even);
        if (m_n == 0 || t < m_at[Last()].t || t - m_at[Last()].t > 0.1)
        {
            m_n = 0;
            m_play = t - behind;
        }
        if (m_n == 0 || t > m_at[Last()].t)
            m_at[m_n++ % kKept] = { t, x, y };
        const double off = t - behind - (m_play + even);
        const double step = std::fabs(off) > 5.0 * period ? std::max(0.0, even + off) : std::max(0.0, even + off * 0.05);
        m_play = std::min(m_play + step, t);
        const int n = std::min(m_n, kKept);
        for (int i = 0; i < n; ++i)   // newest first
        {
            const Sample& a = m_at[(m_n - 1 - i) % kKept];
            if (a.t > m_play && i + 1 < n)
                continue;
            x = a.x;
            y = a.y;
            if (i > 0 && a.t <= m_play)
            {
                const Sample& b = m_at[(m_n - i) % kKept];
                const float k = static_cast<float>((m_play - a.t) / (b.t - a.t));
                x += (b.x - a.x) * k;
                y += (b.y - a.y) * k;
            }
            break;
        }
        return static_cast<float>(step);
    }
    void Reset() { m_n = 0; }

private:
    static constexpr int kKept = 16;
    struct Sample { double t; float x, y; };
    int Last() const { return (m_n - 1) % kKept; }
    Sample m_at[kKept]{};
    int m_n = 0;
    double m_play = 0.0, m_dt = 0.0;
};
