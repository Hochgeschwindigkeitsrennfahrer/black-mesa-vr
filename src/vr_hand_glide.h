// How a free hand is drawn while it touches things. The hand that collides (HandProxy) may take a step the player's own
// movement does not explain: a crease between two body parts, a prop that gives way and comes back, a way round something
// that just opened. Such a step is eased; everything the controller did itself shows at once.
#pragma once
#include "vector.h"
#include <algorithm>
#include <cmath>

struct HandGlide
{
    static constexpr float kEaseS = 0.06f;       // time constant
    static constexpr float kMostMps = 2.5f;      // a long jump goes no faster than this (plus the controller's own way)
    static constexpr float kSnapM = 1.2f;        // further than this: a teleport

    bool valid = false;
    Vector at{}, ctrl{};   // drawn / the controller, last time

    // hand: where the collision has it, now: the controller (world); dt seconds; scale: units a metre.
    Vector Step(const Vector& hand, const Vector& now, float dt, float scale)
    {
        const Vector move = now - ctrl;
        Vector out = hand;
        if (valid && dt < 0.25f)
        {
            // A controller's move, held or slid along any surface, ends in the ball that has this move as its diameter.
            const Vector mid = at + move * 0.5f;
            const float own = move.Length() * 0.5f;
            const Vector way = hand - mid;
            const float len = way.Length(), rest = len - own;
            if (rest > 0.002f && (hand - at - move).Length() < kSnapM * scale)
            {
                const float step = std::min(rest * (1.f - std::exp(-dt / kEaseS)), kMostMps * scale * dt);
                out = mid + way * ((own + step) / len);
            }
        }
        valid = true;
        at = out;
        ctrl = now;
        return out;
    }
};
