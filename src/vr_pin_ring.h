#pragma once
#include "vr_mag_palm.h"

// The grenade's pin in the off hand (user 2026-12-26: it wiggled with the hand in every direction, and once out the ring did
// not sit on the finger). As Black Mesa's own pinpullthrow has it: the rod only slides out along itself, the ring swings up on
// the rod's end round the index finger, and out of the grenade ring and rod stay on that finger.
//  - Taken, the hand is on the ring and both only move along the rod, by what the controller moved along it.
//  - The pin may lie any way round in its hole: it is turned to where the hand is nearest to how the player holds it, once, at
//    the grab (the hand is clear of the grenade at every turn: at most 0.3 units in it, measured on both games' models).
// Black Mesa's and Blue Shift's grenade (bones Grenade_Pin2 = the rod, along its y; Grenad_Pin1 = the ring, in x/z). The
// weapon pack's has other bones, not measured: its pin keeps to the hand as before.
// Maths only (no game types); used by hooks.cpp and vr_grip_approach_draw.h. Lengths in model units.
namespace PinRing
{
    using MagPalm::Xf;

    // The rod's way until it is out: its inner end leaves the grenade at 0.65 (measured on both games' models). Then the hand has
    // it, no longer the rod's line (user 2026-12-26: at 2.5 it was still held on the line in the air).
    inline constexpr float kOut = 0.7f;
    // It is stiff: it comes this much of the hand's way, so that the squeeze alone does not pull it (2.4 cm of hand).
    inline constexpr float kGive = 0.5f;
    // A hand that pulls across the rod gets it out too, after this much more.
    inline constexpr float kAcross = 2.5f;
    inline constexpr float kSwingTime = 0.12f;

    struct Fit
    {
        float onRod[12];    // the ring in the rod's frame, swung up (the clip's, where the hand starts to pull)
        float inHand[12];   // the ring in L_Wrist: the clip's, moved up to 0.45 units so that the wire goes round the finger
    };
    inline constexpr Fit kBlackMesa{
        { 0.9953f, 0.0460f, 0.0849f, -0.0056f, -0.0929f, 0.2153f, 0.9721f, -0.2708f, 0.0265f, -0.9755f, 0.2186f, -0.0037f },
        { -0.3012f, 0.3193f, 0.8985f, 8.6908f, -0.9130f, 0.1753f, -0.3684f, -2.1676f, -0.2752f, -0.9313f, 0.2387f, -1.1372f } };
    inline constexpr Fit kBlueShift{
        { 0.9705f, 0.2075f, -0.1231f, -0.0056f, 0.1545f, -0.1428f, 0.9776f, -0.2708f, 0.1853f, -0.9678f, -0.1706f, -0.0037f },
        { -0.3922f, 0.2817f, 0.8757f, 7.1122f, -0.9105f, 0.0164f, -0.4131f, -2.2643f, -0.1308f, -0.9593f, 0.2501f, -0.2973f } };

    inline Xf Scaled(const float m[12], float unit)
    {
        Xf x;
        MagPalm::FromRows(m, x);
        for (float& v : x.t)
            v *= unit;
        return x;
    }

    // The hand (rod's frame) against where it was at the grab: how far the rod is out, and the pull (1: it is out).
    inline float Slide(const float now[3], const float grab[3])
    {
        return (std::min)((std::max)((grab[1] - now[1]) * kGive, 0.f), kOut);
    }
    inline float Pull(const float now[3], const float grab[3])
    {
        float d = 0.f;
        for (int i = 0; i < 3; ++i)
            d += (now[i] - grab[i]) * (now[i] - grab[i]);
        return (std::max)(Slide(now, grab), (std::sqrt(d) - kAcross) * kGive) / kOut;
    }

    // The rod slid out.
    inline Xf Slid(const Xf& rod, float slide, float unit)
    {
        Xf o = rod;
        for (int i = 0; i < 3; ++i)
            o.t[i] -= rod.r[i][1] * slide * unit;
        return o;
    }
    // The swung-up ring on the rod, turned by roll about it.
    inline Xf OnRod(const Xf& rod, const Fit& fit, float roll, float unit)
    {
        Xf turn;
        const float y[3] = { 0.f, 1.f, 0.f };
        MagPalm::Turn(y, roll, turn.r);
        return MagPalm::Mul(rod, MagPalm::Mul(turn, Scaled(fit.onRod, unit)));
    }
    // The hand whose finger that ring is on.
    inline Xf HandOn(const Xf& ring, const Fit& fit, float unit) { return MagPalm::Mul(ring, MagPalm::Inverse(Scaled(fit.inHand, unit))); }
    inline Xf InHand(const Xf& wrist, const Fit& fit, float unit) { return MagPalm::Mul(wrist, Scaled(fit.inHand, unit)); }
    // The rod on a swung-up ring that is out.
    inline Xf RodOf(const Xf& ring, const Fit& fit, float unit) { return MagPalm::Mul(ring, MagPalm::Inverse(Scaled(fit.onRod, unit))); }

    // The roll that brings the hand's turn nearest to the one it is held at.
    inline float RollFor(const Xf& rod, const Fit& fit, const Xf& wrist)
    {
        const Xf a = MagPalm::Mul(MagPalm::Inverse(rod), wrist);                                   // wanted, rod's frame
        const Xf b = MagPalm::Mul(Scaled(fit.onRod, 1.f), MagPalm::Inverse(Scaled(fit.inHand, 1.f)));   // at roll 0
        float m[3][3];   // b * a^T; trace(turn * m) is largest at the nearest
        for (int i = 0; i < 3; ++i)
            for (int c = 0; c < 3; ++c)
                m[i][c] = b.r[i][0] * a.r[c][0] + b.r[i][1] * a.r[c][1] + b.r[i][2] * a.r[c][2];
        const float s = m[2][0] - m[0][2], c = m[0][0] + m[2][2];
        return std::fabs(s) + std::fabs(c) > 1e-5f ? std::atan2(s, c) : 0.f;
    }

    struct State
    {
        float roll = 0.f, slide = 0.f;
        float swing = 0.f;   // 0 the ring hangs as in the model, 1 up on the finger
        float t = -1.f;
        // Once per frame, the same for both eyes (VR::OverlaySeconds).
        void Go(bool up, float now)
        {
            if (now == t)
                return;
            const float dt = t < 0.f || now < t ? 0.f : (std::min)(now - t, 0.1f);
            t = now;
            swing = MagPalm::Clamp01(swing + (up ? dt : -dt) / kSwingTime);
        }
    };
}
