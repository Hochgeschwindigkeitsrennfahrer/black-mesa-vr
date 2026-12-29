#pragma once
#include <cmath>

// A gun turned away from the controller (two-hand aim, gun weight) turns about the gun hand's grip. The gun is placed from
// the controller's aim point, 8 to 12 cm ahead of the fist: turned about that point the drawn trigger hand swung away from
// the real one, and the aim line of two hands was that much too short (tester 2026-12-29: "twitchy", shotgun; MP5 worst).
//
// Everything here in one frame (world axes). grip = the hand's grip point from the aim point; from / to = the gun's
// forward / right / up as the controller alone gives them / as drawn.
namespace bmvr::gunpivot
{
    // How far the gun's origin (the aim point) moves so that its grip stays in the hand. Zero without a turn.
    template <class V>
    V Shift(const V& grip, const V from[3], const V to[3])
    {
        return grip - (to[0] * grip.Dot(from[0]) + to[1] * grip.Dot(from[1]) + to[2] * grip.Dot(from[2]));
    }

    template <class V>
    V Cross(const V& a, const V& b)
    {
        return V(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
    }

    template <class V>
    bool Unit(V& v)
    {
        const float len = std::sqrt(v.Dot(v));
        if (!(len > 0.01f))
            return false;
        v = v * (1.f / len);
        return true;
    }

    // The gun's forward that puts its support point under the support hand. hand = the support hand from the grip;
    // right / up = the support point from the grip along the gun's own axes; upHint = the gun hand's up. False = no answer.
    template <class V>
    bool Aim(const V& hand, float right, float up, const V& upHint, V& forward)
    {
        V f = hand;
        if (!Unit(f))
            return false;
        for (int i = 0; i < 4; ++i)
        {
            V r = Cross(f, upHint);
            if (!Unit(r))
                return false;
            const V u = Cross(r, f);
            V next = hand - r * right - u * up;
            if (!Unit(next) || next.Dot(hand) <= 0.f)
                return false;
            f = next;
        }
        forward = f;
        return true;
    }
}
