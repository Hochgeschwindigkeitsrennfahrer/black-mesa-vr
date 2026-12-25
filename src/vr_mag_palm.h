#pragma once
#include "vr_glock_mag_pose.h"

#include <algorithm>
#include <cmath>
#include <cstring>

// The Glock magazine pushed home with the palm (user 2026-12-24: with a magazine held in the fist the two controllers
// met before it was in, so it had to click in at a quarter of the way).
//  - It is held by its base (thumb, index and middle finger), so it stands well clear of the controller.
//  - On the way in it runs a little ahead of the hand: home when the hand has done two thirds of the travel.
//  - The fingers open on the way and the flat palm pushes the base plate, as pistol reloads are taught.
// Only maths here (no game types): used by hooks.cpp (where the hand goes) and vr_hands.cpp (its fingers), and by
// tools/tests/mag_palm_test.cpp. Frames are whatever the caller uses; every transform is rotation columns + origin.
namespace MagPalm
{
    struct Xf
    {
        float r[3][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        float t[3]{};
    };

    inline float Clamp01(float v) { return (std::min)((std::max)(v, 0.f), 1.f); }
    inline float Smooth(float v)
    {
        v = Clamp01(v);
        return v * v * (3.f - 2.f * v);
    }

    // 3x4 rows, columns normalised (game bones carry the viewmodel's scale).
    inline bool FromRows(const float* m, Xf& out)
    {
        for (int c = 0; c < 3; ++c)
        {
            const float len = std::sqrt(m[c] * m[c] + m[4 + c] * m[4 + c] + m[8 + c] * m[8 + c]);
            if (!(len > 1e-6f))
                return false;
            for (int i = 0; i < 3; ++i)
                out.r[i][c] = m[i * 4 + c] / len;
        }
        for (int i = 0; i < 3; ++i)
            out.t[i] = m[i * 4 + 3];
        return true;
    }
    inline void ToRows(const Xf& x, float* m)
    {
        for (int i = 0; i < 3; ++i)
        {
            for (int c = 0; c < 3; ++c)
                m[i * 4 + c] = x.r[i][c];
            m[i * 4 + 3] = x.t[i];
        }
    }
    inline void Apply(const Xf& a, const float p[3], float out[3])
    {
        for (int i = 0; i < 3; ++i)
            out[i] = a.r[i][0] * p[0] + a.r[i][1] * p[1] + a.r[i][2] * p[2] + a.t[i];
    }
    inline Xf Mul(const Xf& a, const Xf& b)
    {
        Xf o;
        for (int i = 0; i < 3; ++i)
            for (int c = 0; c < 3; ++c)
                o.r[i][c] = a.r[i][0] * b.r[0][c] + a.r[i][1] * b.r[1][c] + a.r[i][2] * b.r[2][c];
        Apply(a, b.t, o.t);
        return o;
    }
    inline Xf Inverse(const Xf& a)
    {
        Xf o;
        for (int i = 0; i < 3; ++i)
            for (int c = 0; c < 3; ++c)
                o.r[i][c] = a.r[c][i];
        for (int i = 0; i < 3; ++i)
            o.t[i] = -(o.r[i][0] * a.t[0] + o.r[i][1] * a.t[1] + o.r[i][2] * a.t[2]);
        return o;
    }

    // Turn by rad about the unit axis k (columns turned).
    inline void Turn(const float k[3], float rad, float r[3][3])
    {
        const float c = std::cos(rad), s = std::sin(rad), t = 1.f - c;
        const float R[3][3] = { { c + k[0] * k[0] * t, k[0] * k[1] * t - k[2] * s, k[0] * k[2] * t + k[1] * s },
            { k[1] * k[0] * t + k[2] * s, c + k[1] * k[1] * t, k[1] * k[2] * t - k[0] * s },
            { k[2] * k[0] * t - k[1] * s, k[2] * k[1] * t + k[0] * s, c + k[2] * k[2] * t } };
        float o[3][3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                o[i][j] = R[i][0] * r[0][j] + R[i][1] * r[1][j] + R[i][2] * r[2][j];
        std::memcpy(r, o, sizeof(o));
    }

    // Share k of the turn from a to b (shortest way), both proper rotations.
    inline void MixTurn(const float a[3][3], const float b[3][3], float k, float out[3][3])
    {
        float d[3][3]; // b * a^T
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                d[i][j] = b[i][0] * a[j][0] + b[i][1] * a[j][1] + b[i][2] * a[j][2];
        float ax[3] = { d[2][1] - d[1][2], d[0][2] - d[2][0], d[1][0] - d[0][1] };
        const float sn = 0.5f * std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
        const float cs = 0.5f * (d[0][0] + d[1][1] + d[2][2] - 1.f);
        std::memcpy(out, a, sizeof(float) * 9);
        if (sn < 1e-5f)
        {
            if (cs > 0.f)
                return;
            // Half a turn: about the column of d + 1 that is longest.
            int m = 0;
            for (int i = 1; i < 3; ++i)
                if (d[i][i] > d[m][m])
                    m = i;
            for (int i = 0; i < 3; ++i)
                ax[i] = d[i][m] + (i == m ? 1.f : 0.f);
        }
        const float len = std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
        for (float& v : ax)
            v /= len;
        Turn(ax, std::atan2(sn, cs) * k, out);
    }

    // Share k of the way from a to b; the point pivot (in a's and b's own frame) moves in a straight line.
    inline Xf Mix(const Xf& a, const Xf& b, float k, const float pivot[3])
    {
        Xf o;
        MixTurn(a.r, b.r, k, o.r);
        float pa[3], pb[3];
        Apply(a, pivot, pa);
        Apply(b, pivot, pb);
        for (int i = 0; i < 3; ++i)
            o.t[i] = pa[i] + (pb[i] - pa[i]) * k
                - (o.r[i][0] * pivot[0] + o.r[i][1] * pivot[1] + o.r[i][2] * pivot[2]);
        return o;
    }

    // How far in the magazine is (0..1) for a hand that has pushed `hand` of its travel (0..1) since it caught the well.
    // It starts with the hand and gets ahead of it, so that the controllers need not meet. It meets the catch at
    // kCatchIn and gives a little until the hand has pushed on to kHandHome (~7.5 cm), where it clicks home. Home after
    // 4.5 cm was far too quick in the headset (user 2026-12-24).
    inline constexpr float kHandCatch = 0.60f, kHandHome = 0.68f, kCatchIn = 0.92f, kCatchGive = 0.02f;
    inline constexpr float kStartGain = 1.f;
    inline float DrawnIn(float hand)
    {
        hand = Clamp01(hand);
        if (hand >= kHandCatch)
            return kCatchIn + kCatchGive * Clamp01((hand - kHandCatch) / (kHandHome - kHandCatch));
        return kStartGain * hand + (kCatchIn - kStartGain * kHandCatch) * (hand * hand) / (kHandCatch * kHandCatch);
    }

    // How far the hand has opened (0 = pinch, 1 = flat palm) for a magazine this far in. The fingers are off its sides
    // before the grip reaches them (they reach 2.4 model units up the magazine, 37 % of its travel).
    inline float OpenFor(float in) { return Clamp01((in - 0.30f) / 0.58f); }
    // Of that opening: the fingers go first, the wrist turns under the base after them.
    inline float FingerShare(float open) { return Smooth(open * 1.5f); }
    inline float WristShare(float open) { return Smooth((open - 0.12f) / 0.88f); }

    // It catches with its top this far from the seat (shares of the travel; -1 = at the mouth): 1.5 cm short of the mouth.
    // Was 3.4 cm, as for a magazine held in the fist, but held by its base it reaches up to 2.4 cm further from the
    // controller, so the well took it that much sooner (user 2026-12-24: far too eager).
    inline constexpr float kCatchFrom = -1.13f;
    inline constexpr float kSideCm = 6.f;         // off the well's line: out of the gun
    inline constexpr float kPalmTurnDeg = 66.f;   // the magazine's tilt between the pinch and the flat palm (vr_glock_mag_pose.h)

    // The hand's push on the magazine, from where the controller moves along the well (shares of the travel). Not from
    // the magazine it holds: turning the wrist flat to push swings that 10 cm away and tilts it, and it was taken for
    // pulled out (user 2026-12-24, log: off at 45 deg or 6 cm to the side, half way in).
    struct Push
    {
        float start = 0.f;   // the magazine along the well when it caught: -1 = at the mouth, 0 = home
        float first = 0.f;   // how far in it was then
        float caught = 0.f;  // the controller along the well then
        float hand0 = 0.f;   // where the push counts from: there, or lower if the hand backed off first
        float in = 0.f;      // pushed so far
        float side = 0.f;    // the hand off the well's line (cm), the least since it caught
        void Catch(float along, float hand, float sideCm)
        {
            side = sideCm;
            start = along;
            first = in = Clamp01(1.f + along);
            caught = hand0 = hand;
        }
        // slack: this much of a pull back does not move it yet (less of it near the mouth).
        void Move(float hand, float slack, float sideCm)
        {
            side = (std::min)(side, sideCm);
            const float at = first + hand - hand0;
            in = Clamp01((std::min)((std::max)(in, at), at + (std::min)(slack, (std::max)(at, 0.f))));
            if (in <= 0.f)
                hand0 = (std::min)(hand0, hand + first);
        }
        bool Home() const { return in >= (std::max)(kHandHome, first + 0.15f); }
        // Out: pulled well below the mouth, taken off to the side or turned away, at any depth.
        // sideCm: how far the hand is off the well's line. kSideCm, or a little further than it was held
        // when it caught (it catches up to 5 cm off and tilted). Was 20 cm of the controller once a quarter in: the
        // magazine stayed in the gun with the hand long gone (user 2026-12-24: far too eager).
        // tiltDeg: the magazine as it is held against the well, tiltMax = what the well allows a magazine; the wrist
        // turning flat under the base tilts it too and is not a turn away.
        bool Out(float hand, float sideCm, float tiltDeg, float tiltMax) const
        {
            return (in <= 0.f && start + hand - caught < -1.45f) || sideCm > (std::max)(kSideCm, side + 2.f)
                || tiltDeg > tiltMax + kPalmTurnDeg * WristShare(OpenFor(DrawnIn(in)));
        }
    };

    // The palm's middle in the wrist's frame (model units): what moves in a straight line while the wrist turns.
    inline constexpr float kPalm[3] = { 4.2f, -0.5f, -1.0f };

    // Fingers between the pinch and the flat palm: each joint turned on its own parent, so no bone changes length.
    // rel: joints relative to the wrist (3x4 rows; thumb, index, middle, ring, pinky; 3 each).
    inline void OpenFingers(float rel[15][12], const float flat[15][12], float share)
    {
        if (share <= 0.f)
            return;
        for (int f = 0; f < 5; ++f)
        {
            Xf pa, pb, po;
            for (int g = 0; g < 3; ++g)
            {
                Xf a, b;
                if (!FromRows(rel[f * 3 + g], a) || !FromRows(flat[f * 3 + g], b))
                    return;
                const Xf la = Mul(Inverse(pa), a), lb = Mul(Inverse(pb), b);
                static constexpr float kOrigin[3] = {};
                po = Mul(po, Mix(la, lb, share, kOrigin));
                ToRows(po, rel[f * 3 + g]);
                pa = a;
                pb = b;
            }
        }
    }
}
