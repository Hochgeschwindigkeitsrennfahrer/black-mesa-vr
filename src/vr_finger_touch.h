#pragma once
// Fingers that give way to what the hand touches: each one bends to where it lies on the surface instead of going into it,
// and one just above a surface comes down on it.
//
// The way Half-Life: Alyx goes about it (names and defaults of its vr_hand_conform_* settings, 2026-12-26): one look round
// the hand first, and only with something there a few traces along each finger's own way from open to closed. Here the
// traces only find the surfaces (planes); how far a finger bends is worked out from a table of where its joints are at every
// curl, made once a glove. All it remembers is on which side of a surface a finger is, so a hand held still has still fingers.
//
// No game types here: tools/tests/finger_touch_test.cpp runs this file by itself. The game's side: vr_finger_touch_game.cpp.
#include "vr_prop_grip.h"

#include <algorithm>
#include <cmath>

namespace FingerTouch
{
    using FingerFit::Dot;
    using FingerFit::Len;
    using FingerFit::M34;
    using FingerFit::Mul;
    using FingerFit::V3;

    // Curl as the controllers give it: 0 = open, 1 = fist. Below 0 a little straighter than open (its rest pose is bent).
    constexpr float kOpen = -0.3f, kFist = 1.f, kStep = 0.05f;
    constexpr int kSteps = 27;
    constexpr float kFoldMost = 0.8f;    // a surface folds a finger back this far, then it stops the hand
    constexpr float kThumbMost = 0.6f;   // ... the thumb, which would end up under the palm
    constexpr float kDrape = 0.3f;       // a surface this much more curl away draws the finger down on it
    constexpr float kSkin = 0.02f;       // units a finger may be in a plane

    // Where a glove's finger joints are at every curl, relative to its controller (forward, left, up; units).
    struct Reach
    {
        bool ok = false;
        V3 p[5][kSteps][4];              // knuckle, middle joint, last joint, tip
        float half[5]{};                 // the box round a finger's bones (half its thickness)
        V3 lo, hi;                       // all of it
        V3 wrist;

        void Build(const PropGrip::Hand& h, bool mirrored)
        {
            ok = false;
            if (!h.ok)
                return;
            lo = { 1e9f, 1e9f, 1e9f };
            hi = { -1e9f, -1e9f, -1e9f };
            wrist = h.world.Point(h.base.bind[static_cast<size_t>(h.base.parent0[2])].Origin());
            for (int f = 0; f < 5; ++f)
                for (int s = 0; s < kSteps; ++s)
                {
                    const float c = kOpen + kStep * s;
                    M34 m = Mul(h.world, h.base.bind[static_cast<size_t>(h.base.parent0[f])]);
                    V3 last;
                    for (int g = 0; g < 3; ++g)   // as BuildSummaryCurlPalette (vr_hands.cpp) on the game's gloves
                    {
                        m = Mul(m, Mul(h.base.local[f][g], FingerFit::RotZ((f ? -1.f : 1.f) * c * FingerFit::kMaxCurl[f][g])));
                        p[f][s][g] = m.Origin();
                        last = h.base.local[f][2].Origin();
                    }
                    p[f][s][3] = m.Point(last * 0.75f);   // the last part, about three quarters of the one before it
                    for (V3& q : p[f][s])
                    {
                        if (mirrored)
                            q.y = -q.y;
                        lo = { std::min(lo.x, q.x), std::min(lo.y, q.y), std::min(lo.z, q.z) };
                        hi = { std::max(hi.x, q.x), std::max(hi.y, q.y), std::max(hi.z, q.z) };
                    }
                }
            const float len = Len(h.world.Point(h.base.bind[static_cast<size_t>(h.base.joint[2][0])].Origin()) - wrist);
            for (int f = 0; f < 5; ++f)
                half[f] = (f ? 0.085f : 0.1f) * len;   // the glove's skin is 0.10 of the hand round the bones
            if (mirrored)
                wrist.y = -wrist.y;
            ok = len > 1.f && len < 12.f;
        }
        V3 At(int f, int k, float curl) const
        {
            const float x = std::clamp((curl - kOpen) / kStep, 0.f, kSteps - 1.001f);
            const int s = static_cast<int>(x);
            return p[f][s][k] * (1.f - (x - s)) + p[f][s + 1][k] * (x - s);
        }
    };

    struct Hit
    {
        V3 at, n;                // where the box's middle stopped; out of the surface
        bool inside = false;     // started in something
        float fold = kFoldMost;  // how far this thing folds a finger: light props give way first
    };

    struct Pose
    {
        float curl[5]{};         // where each finger ends up
        float side[5]{};         // ... before it comes down on something: `last` of the next time
        unsigned touch = 0;      // fingers on something (bit 0 = thumb)
        V3 push;                 // what the fingers cannot give way to moves the hand (world)
        int traces = 0;
    };

    // want: the player's own curls. last: Pose::side of the time before (want, if none): a finger stays on its side of a
    // surface, so one that closes stops on it and a fist does not open. skip: fingers left alone (bits). toWorld: the controller's frame.
    // sweep(a, b, half, hit): a box of that half size from a to b meets something; meets(lo, hi): anything in that box.
    template <class Sweep, class Meets>
    Pose Settle(const Reach& r, const float want[5], const float last[5], unsigned skip, const M34& toWorld, Sweep&& sweep, Meets&& meets)
    {
        Pose o;
        float deepest = 0.f;
        for (int f = 0; f < 5; ++f)
        {
            const float w = o.curl[f] = o.side[f] = std::clamp(want[f], kOpen, kFist);
            const float was = std::clamp(last[f], kOpen, kFist);
            if (skip >> f & 1u)
                continue;
            const float half = r.half[f], down = std::max(was, std::min(w + kDrape, kFist));
            auto at = [&](int k, float c) { return toWorld.Point(r.At(f, k, c)); };
            // Anything where the finger goes between these curls?
            auto near_ = [&](float c0, float c1) {
                V3 lo{ 1e9f, 1e9f, 1e9f }, hi{ -1e9f, -1e9f, -1e9f };
                for (int k = 0; k < 4; ++k)
                    for (const float c : { c0, (c0 + c1) * 0.5f, c1 })
                    {
                        const V3 p = at(k, c);
                        lo = { std::min(lo.x, p.x - half), std::min(lo.y, p.y - half), std::min(lo.z, p.z - half) };
                        hi = { std::max(hi.x, p.x + half), std::max(hi.y, p.y + half), std::max(hi.z, p.z + half) };
                    }
                ++o.traces;
                return meets(lo, hi);
            };
            if (!near_(std::min(w, was), down))
                continue;
            struct Plane { V3 n; float d; } planes[8];
            int count = 0;
            float fold = kFoldMost;
            // How far the finger is clear of the planes so far (below 0 = in one).
            auto clear = [&](float c, int* which = nullptr) {
                float least = 1e9f;
                for (int i = 0; i < count; ++i)
                    for (int k = 1; k < 4; ++k)
                        if (const float d = Dot(planes[i].n, at(k, c)) - planes[i].d; d < least)
                        {
                            least = d;
                            if (which)
                                *which = i;
                        }
                return least;
            };
            // Along the finger from its knuckle, which the hand's own check keeps out of things.
            auto blocked = [&](float c, Hit& h) {
                V3 a = at(0, c);
                for (int k = 1; k < 4; ++k)
                {
                    const V3 b = at(k, c);
                    h = Hit{};
                    ++o.traces;
                    if (sweep(a, b, half, h))
                        return !h.inside;
                    a = b;
                }
                return false;
            };
            auto add = [&](const Hit& h) {
                o.touch |= 1u << f;
                fold = std::min(fold, h.fold);
                if (count < 8)
                    planes[count++] = { h.n, Dot(h.n, h.at) };
            };
            // The curl nearest to the player's own that is clear of the planes, on the finger's side of them; false: no room.
            auto fit = [&](float& c) {
                constexpr float kFine = kStep * 0.5f, kOver = 0.25f;   // no further than that to another side
                const float most = std::max({ w, was, std::min(f ? kFoldMost : kThumbMost, w + fold) });
                auto free = [&](float x) { return clear(x) >= -kSkin; };
                float from = was;
                bool found = free(from);
                // A hand that is not closed goes flat, also when that finger's lowest point is on the way there.
                if (!found && w < 0.6f && was < 0.6f)
                    for (float x = was; !found && x > kOpen;)
                    {
                        x = std::max(x - kFine, kOpen);
                        if ((found = free(x)))
                            from = x;
                    }
                if (!found)
                {
                    float d = kFine;
                    for (;; d += kFine)
                    {
                        const float a = std::max(was - d, kOpen), b = std::min(was + d, most);
                        const bool fa = free(a), fb = free(b);
                        if (fa || fb)
                        {
                            from = fa && (!fb || std::fabs(a - w) <= std::fabs(b - w)) ? a : b;
                            break;
                        }
                        if (d > kOver)
                            break;
                    }
                    if (d > kOver)
                    {
                        // Held where it is least in, near where it was.
                        float least = -1e9f;
                        for (float x = std::max(was - kOver, kOpen); x <= std::min(was + kOver, most) + 1e-4f; x += kFine)
                            if (const float v = clear(x); v > least + 1e-4f)
                            {
                                least = v;
                                c = x;
                            }
                        return false;
                    }
                }
                // From there toward the player's own, as far as it goes.
                const float way = w > from ? kFine : -kFine;
                float x = from;
                while (std::fabs(w - x) > 1e-5f)
                {
                    const float next = std::fabs(w - x) <= kFine ? w : x + way;
                    if (!free(next))
                    {
                        float in = next;
                        for (int i = 0; i < 6; ++i)
                        {
                            const float mid = (x + in) * 0.5f;
                            (free(mid) ? x : in) = mid;
                        }
                        break;
                    }
                    x = next;
                }
                c = x;
                return true;
            };
            // Bends the finger off everything on its way; false: no room.
            auto settle = [&](float& c) {
                // What its tip meets between where it was and where the player has it.
                for (float x = was; std::fabs(w - x) > 0.02f;)
                {
                    const float next = std::fabs(w - x) < 0.25f ? w : x + (w > x ? 0.2f : -0.2f);
                    Hit h;
                    ++o.traces;
                    if (sweep(at(3, x), at(3, next), half, h))
                    {
                        if (!h.inside)
                        {
                            add(h);
                            if (!fit(c))
                                return false;
                        }
                        break;
                    }
                    x = next;
                }
                for (int round = 0; round < 4; ++round)
                {
                    Hit h;
                    if (!blocked(c, h))
                        return true;
                    add(h);
                    if (!fit(c))
                        return false;
                }
                return true;
            };
            float c = w;
            const bool touching = std::fabs(was - w) > 0.02f || near_(w, w);
            if (touching && !settle(c))
            {
                int i = 0;
                const float in = -clear(c, &i);
                if (in > deepest)
                {
                    deepest = in;
                    o.push = planes[i].n * in;
                }
            }
            o.side[f] = c;
            if (!(o.touch >> f & 1u) && down > w + 0.01f)
            {
                // Nothing in its way: down on what is just below it, the further the less, so that it never jumps.
                V3 a = at(3, w);
                float from = w;
                for (const float to : { (w + down) * 0.5f, down })
                {
                    const V3 b = at(3, to);
                    Hit h;
                    ++o.traces;
                    if (sweep(a, b, half, h))
                    {
                        if (h.inside)
                            break;
                        const float l = Len(b - a), gap = from + (to - from) * (l > 1e-4f ? Len(h.at - a) / l : 0.f) - w;
                        const float t = std::clamp((gap / kDrape - 0.35f) / 0.65f, 0.f, 1.f), pull = 1.f - t * t * (3.f - 2.f * t);
                        c = w + gap * pull;
                        if (gap < 0.35f * kDrape)
                            o.touch |= 1u << f;
                        Hit other;   // another part of it may come down first
                        if (blocked(c, other))
                            c = w;
                        break;
                    }
                    a = b;
                    from = to;
                }
            }
            o.curl[f] = c;
        }
        return o;
    }

    // What the glove shows: quickly out of a surface, gently back. Once a frame, the same in both eyes.
    struct Ease
    {
        float off[5]{}, seconds = -1.f;
        void Step(const float want[5], const float* to, float now)   // to: Pose::curl, nullptr = the player's own
        {
            const float dt = seconds < 0.f ? 0.f : now - seconds;
            if (now == seconds)
                return;
            seconds = now;
            for (int f = 0; f < 5; ++f)
            {
                const float goal = to ? to[f] - want[f] : 0.f;
                if (dt < 0.f || dt > 0.5f)
                    off[f] = goal;
                else
                    off[f] += (goal - off[f]) * (1.f - std::exp(-dt / (std::fabs(goal) > std::fabs(off[f]) ? 0.025f : 0.06f)));
                if (std::fabs(off[f]) < 1e-3f && goal == 0.f)
                    off[f] = 0.f;
            }
        }
    };
}
