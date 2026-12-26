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

    // Curl as the controllers give it: kRest = a hand that does nothing, 1 = fist, kOpen = straight and a little back, as a surface
    // under the palm presses it.
    constexpr float kOpen = -0.4f, kFist = 1.f, kStep = 0.05f, kRest = 0.1f;
    constexpr int kSteps = 29;
    constexpr float kFoldMost = 0.8f;    // a surface folds a finger back this far, then it stops the hand
    constexpr float kThumbMost = 0.6f;   // ... the thumb, which would end up under the palm
    constexpr float kDrape = 0.3f;       // a surface this much more curl away draws the finger down on it
    constexpr float kSkin = 0.02f;       // units a finger may be in a plane

    // The hand at rest: loose, the fingers close together (middle and ring touch) and
    // bent more toward the little one, the thumb beside the index
    // finger. (SteamVR's open hand, as in Half-Life: Alyx, straight and fanned 36 deg, looked ready for kung fu: user
    // 2026-12-26.) Each part of each finger, thumb first, in degrees: toward the thumb's side of the hand's length (wrist ->
    // middle knuckle), and down to the palm.
    constexpr float kRestDeg[5][3][2] = {
        { { 40.f, 22.f }, { 26.f, 24.f }, { 14.f, 26.f } },
        { { -4.f, 15.f }, { -4.f, 39.f }, { -4.f, 53.f } },
        { { -12.f, 18.f }, { -12.f, 46.f }, { -12.f, 62.f } },
        { { -9.f, 19.f }, { -9.f, 48.f }, { -9.f, 65.f } },
        { { -19.f, 21.f }, { -19.f, 52.f }, { -19.f, 71.f } },
    };
    // ... as a direction: along the hand, toward the thumb's side, out of the palm.
    inline V3 RestDir(int f, int g)
    {
        const float a = kRestDeg[f][g][0] / 57.29578f, b = kRestDeg[f][g][1] / 57.29578f;
        return { std::cos(a) * std::cos(b), std::sin(a) * std::cos(b), std::sin(b) };
    }
    // How a glove's joints turn for that, on top of their own curl: all of it up to kRest, none in a fist.
    struct Rest
    {
        V3 axis[5][3];           // unit, in the joint
        float angle[5][3]{};
        V3 flat[5][3];           // ... after that turn: across the finger, in the palm's plane; + bends to the palm

        static float Share(float curl) { return std::clamp((kFist - curl) / (kFist - kRest), 0.f, 1.f); }
        // Bent back past rest (a surface pushes): about `flat`, or the fingers spread as they go (the gloves' joints lie askew).
        static float Back(float curl) { return std::min(curl - kRest, 0.f); }
        static M34 Turn(const V3& a, float rad)
        {
            const float c = std::cos(rad), s = std::sin(rad), t = 1.f - c;
            M34 m;
            const float r[3][3] = { { t * a.x * a.x + c, t * a.x * a.y - s * a.z, t * a.x * a.z + s * a.y },
                { t * a.x * a.y + s * a.z, t * a.y * a.y + c, t * a.y * a.z - s * a.x },
                { t * a.x * a.z - s * a.y, t * a.y * a.z + s * a.x, t * a.z * a.z + c } };
            for (int i = 0; i < 3; ++i)
                for (int k = 0; k < 4; ++k)
                    m.m[i][k] = k < 3 ? r[i][k] : 0.f;
            return m;
        }
        // A joint against the one before it at this curl, as BuildSummaryCurlPalette (vr_hands.cpp) on the game's gloves.
        M34 Joint(const FingerFit::Hand& h, int f, int g, float curl) const
        {
            const float full = (f ? -1.f : 1.f) * FingerFit::kMaxCurl[f][g], back = Back(curl);
            return Mul(Mul(Mul(h.local[f][g], FingerFit::RotZ((curl - back) * full)), Turn(axis[f][g], angle[f][g] * Share(curl))),
                Turn(flat[f][g], back * FingerFit::kMaxCurl[f][g]));
        }
        void Build(const FingerFit::Hand& h)
        {
            const auto unit = [](const V3& v) { const float l = Len(v); return l > 1e-6f ? v * (1.f / l) : V3{ 1.f, 0.f, 0.f }; };
            const auto at = [&](int j) { return h.bind[static_cast<size_t>(j)].Origin(); };
            const V3 along = unit(at(h.joint[2][0]) - at(h.parent0[2]));
            const V3 row = at(h.joint[1][0]) - at(h.joint[4][0]), side = unit(row - along * Dot(row, along));
            V3 out = FingerFit::Cross(along, side);
            if (Dot(out, h.out) < 0.f)
                out = out * -1.f;
            for (int f = 0; f < 5; ++f)
            {
                M34 m = h.bind[static_cast<size_t>(h.parent0[f])];
                for (int g = 0; g < 3; ++g)
                {
                    axis[f][g] = { 0.f, 0.f, 1.f };
                    angle[f][g] = 0.f;
                    m = Mul(m, Joint(h, f, g, kRest));
                    const V3 d = RestDir(f, g), want = along * d.x + side * d.y + out * d.z;
                    const V3 bone = unit(h.local[f][g < 2 ? g + 1 : 2].Origin());   // toward the next joint; the last part goes on as the one before
                    const V3 to = unit({ m.m[0][0] * want.x + m.m[1][0] * want.y + m.m[2][0] * want.z,
                        m.m[0][1] * want.x + m.m[1][1] * want.y + m.m[2][1] * want.z,
                        m.m[0][2] * want.x + m.m[1][2] * want.y + m.m[2][2] * want.z });
                    const V3 about = FingerFit::Cross(bone, to);
                    if (const float s = Len(about); s > 1e-4f)
                    {
                        axis[f][g] = about * (1.f / s);
                        angle[f][g] = std::atan2(s, Dot(bone, to));
                    }
                    m = Mul(m, Turn(axis[f][g], angle[f][g]));
                    const V3 over = unit(FingerFit::Cross(want, out));
                    flat[f][g] = { m.m[0][0] * over.x + m.m[1][0] * over.y + m.m[2][0] * over.z,
                        m.m[0][1] * over.x + m.m[1][1] * over.y + m.m[2][1] * over.z,
                        m.m[0][2] * over.x + m.m[1][2] * over.y + m.m[2][2] * over.z };
                }
            }
        }
    };

    // Where a glove's finger joints are at every curl, relative to its controller (forward, left, up; units).
    struct Reach
    {
        bool ok = false;
        V3 p[5][kSteps][4];              // knuckle, middle joint, last joint, tip
        float half[5]{};                 // the box round a finger's bones (half its thickness)
        V3 lo, hi;                       // all of it
        V3 wrist;
        V3 palm;                 // out of it, unit
        Rest rest;

        void Build(const PropGrip::Hand& h, bool mirrored)
        {
            ok = false;
            if (!h.ok)
                return;
            lo = { 1e9f, 1e9f, 1e9f };
            hi = { -1e9f, -1e9f, -1e9f };
            wrist = h.world.Point(h.base.bind[static_cast<size_t>(h.base.parent0[2])].Origin());
            palm = h.n;
            rest.Build(h.base);
            for (int f = 0; f < 5; ++f)
                for (int s = 0; s < kSteps; ++s)
                {
                    const float c = kOpen + kStep * s;
                    M34 m = Mul(h.world, h.base.bind[static_cast<size_t>(h.base.parent0[f])]);
                    V3 last;
                    for (int g = 0; g < 3; ++g)
                    {
                        m = Mul(m, rest.Joint(h.base, f, g, c));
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
            {
                wrist.y = -wrist.y;
                palm.y = -palm.y;
            }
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
            const V3 palm = toWorld.Dir(r.palm);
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
                // Bent back only by something under the palm: fingertips against a wall all fold in, none the other way.
                float open = f ? std::max(kOpen, std::min(w, was)) : kOpen;
                for (int i = 0; i < count; ++i)
                    if (Dot(planes[i].n, palm) < -0.5f)
                        open = kOpen;
                auto free = [&](float x) { return clear(x) >= -kSkin; };
                float from = was;
                bool found = free(from);
                // A hand that is not closed goes flat, also when that finger's lowest point is on the way there.
                if (!found && w < 0.6f && was < 0.6f)
                    for (float x = was; !found && x > open;)
                    {
                        x = std::max(x - kFine, open);
                        if ((found = free(x)))
                            from = x;
                    }
                if (!found)
                {
                    float d = kFine;
                    for (;; d += kFine)
                    {
                        const float a = std::max(was - d, open), b = std::min(was + d, most);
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
                        for (float x = std::max(was - kOver, open); x <= std::min(was + kOver, most) + 1e-4f; x += kFine)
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
            // At a bar the first edge met can leave no room for a finger that lies on it well: it stays as it was, one already
            // held straight a little straighter as the hand comes down.
            auto stay = [&](float& c) {
                const float least = was < w - 0.02f ? std::max(was - 3.f * kStep, kOpen) : was;
                Hit h;
                for (float x = was; x >= least - 1e-4f; x -= kStep * 0.5f)
                    if (!blocked(x, h) && !h.inside)
                    {
                        c = x;
                        return true;
                    }
                return false;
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
                                return stay(c);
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
                        return stay(c);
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
