// Which way a hand moves a wheel or lever that drives something back and forth (cranes, winches).
#pragma once
#include <algorithm>

namespace bmvr
{
    // Fed with the hand's turn (degrees, also past the handle's own stops), says which way the load goes: 1, -1, or 0.
    class HandWay
    {
    public:
        // keeps: goes on while the hand is still (a lever); else only while it turns (a wheel).
        explicit HandWay(bool keeps = false) : m_Keeps(keeps) {}

        int Step(float turnDeg, double now)
        {
            m_At += turnDeg;
            m_Lo = (std::min)(m_Lo, m_At);
            m_Hi = (std::max)(m_Hi, m_At);
            const float need = m_Way ? kTurnBack : kStart;
            if (m_Way != 1 && m_At - m_Lo >= need)
                Go(1, now);
            else if (m_Way != -1 && m_Hi - m_At >= need)
                Go(-1, now);
            else if (m_Way && (m_At - m_Mark) * m_Way >= kGoesOn)
            {
                m_Mark = m_At;
                m_MovedAt = now;
            }
            if (m_Way && !m_Keeps && now - m_MovedAt > kStillS)
            {
                m_Way = 0;
                m_Lo = m_Hi = m_At;
            }
            return m_Way;
        }

    private:
        static constexpr float kStart = 3.f;      // out of rest
        static constexpr float kTurnBack = 6.f;   // the other way, from the furthest point: a shaky hand does not reverse it
        static constexpr float kGoesOn = 1.5f;    // still turning: this much ...
        static constexpr double kStillS = 0.3;    // ... at least every so often

        void Go(int way, double now)
        {
            m_Way = way;
            m_Mark = m_Lo = m_Hi = m_At;
            m_MovedAt = now;
        }

        bool m_Keeps;
        int m_Way = 0;
        float m_At = 0.f, m_Lo = 0.f, m_Hi = 0.f, m_Mark = 0.f;
        double m_MovedAt = 0.0;
    };
}
