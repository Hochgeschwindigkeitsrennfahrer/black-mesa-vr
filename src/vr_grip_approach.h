#pragma once
#include "vr_mag_palm.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

// The off hand goes onto a gun part as it comes near, and off it again (user 2026-12-26: as in Half-Life: Alyx).
//  - Every part the hand can take (support grip, slide, bolt, crossbow lever, seated magazine, grenade pin) has its grip
//    pose. The part a squeeze would take now is the one the hand goes to; how far, is set by how near it is to that
//    part's grab zone. Alyx does the same: its pistol's lower grip has the hand fully on at 4.0 inches, starts at 4.5 and
//    lets go at 5.0. The zones here are bigger and tuned per gun, so the way in is longer and in shares of the zone.
//  - A squeeze puts the hand fully on it and it stays there until the grip opens, wherever the controller goes (the holds
//    themselves: VR::ApplyTwoHandWeaponAim, VR::UpdateMagReload). Then it goes back to what the distance gives.
// Only the drawn hand moves: zones, strokes and touch keep measuring the controller.
// Maths and state only (no game types): the gun draw (hooks.cpp) finds the part and its pose; tools/tests/grip_approach_test.cpp.
namespace GripApproach
{
    // How deep the hand is in a part's grab zone (0 its middle, 1 its edge): fully on up to kFull, free from kStart.
    inline constexpr float kFull = 0.6f, kStart = 1.5f;
    // The drawn hand is not pulled further than this from where it is held (cm: whole until, none from). The RPG's grip is
    // drawn 23 cm behind the middle of its zone.
    inline constexpr float kPullFull = 26.f, kPullNone = 36.f;
    // Nor turned round by more than this (degrees).
    inline constexpr float kTurnFull = 100.f, kTurnNone = 150.f;
    // The quickest it goes on / off, and the change from one pose to another (seconds).
    inline constexpr float kOnTime = 0.14f, kOffTime = 0.22f, kFadeTime = 0.12f;
    // A fist (grip value) closed this long before anything was taken is not there to take a part.
    inline constexpr float kFist = 0.6f, kFistTime = 0.15f;

    enum Part { kNone = 0, kSupport, kBolt, kLever, kMag, kPin };

    // The off hand's grip value (VR::ApplyTwoHandWeaponAim -> gun draw).
    inline std::atomic<float> g_Grip{ 0.f };

    // A left hand: its wrist (rotation + place), game units per model unit, and its finger joints in the wrist's frame
    // (model units, as ClipHandPose::Pose::fingers).
    struct Hand
    {
        MagPalm::Xf wrist;
        float unit = 1.f;
        float fingers[15][12]{};
    };

    // bones: L_Wrist, then the 15 finger joints (3x4 rows, scaled).
    inline bool FromBones(const float (*const bones[16])[4], Hand& out)
    {
        const float* w = &bones[0][0][0];
        out.unit = std::sqrt(w[0] * w[0] + w[4] * w[4] + w[8] * w[8]);
        if (!(out.unit > 1e-4f) || !MagPalm::FromRows(w, out.wrist))
            return false;
        const MagPalm::Xf inv = MagPalm::Inverse(out.wrist);
        for (int j = 0; j < 15; ++j)
        {
            MagPalm::Xf f;
            if (!MagPalm::FromRows(&bones[j + 1][0][0], f))
                return false;
            MagPalm::Xf rel = MagPalm::Mul(inv, f);
            for (float& v : rel.t)
                v /= out.unit;
            MagPalm::ToRows(rel, out.fingers[j]);
        }
        return true;
    }

    inline void ToBones(const Hand& h, float (*const bones[16])[4])
    {
        auto put = [&](const MagPalm::Xf& x, float (*b)[4]) {
            for (int i = 0; i < 3; ++i)
            {
                for (int c = 0; c < 3; ++c)
                    b[i][c] = x.r[i][c] * h.unit;
                b[i][3] = x.t[i];
            }
        };
        put(h.wrist, bones[0]);
        for (int j = 0; j < 15; ++j)
        {
            MagPalm::Xf rel;
            if (!MagPalm::FromRows(h.fingers[j], rel))
                continue;
            for (float& v : rel.t)
                v *= h.unit;
            put(MagPalm::Mul(h.wrist, rel), bones[j + 1]);
        }
    }

    inline Hand Mix(const Hand& a, const Hand& b, float k)
    {
        if (k <= 0.f)
            return a;
        if (k >= 1.f)
            return b;
        Hand o = a;
        o.unit = a.unit + (b.unit - a.unit) * k;
        const float palm[3] = { MagPalm::kPalm[0] * o.unit, MagPalm::kPalm[1] * o.unit, MagPalm::kPalm[2] * o.unit };
        o.wrist = MagPalm::Mix(a.wrist, b.wrist, k, palm);
        MagPalm::OpenFingers(o.fingers, b.fingers, k);
        return o;
    }

    // The same hand as seen from the frame `in`, and back.
    inline Hand Into(const MagPalm::Xf& in, Hand h)
    {
        h.wrist = MagPalm::Mul(MagPalm::Inverse(in), h.wrist);
        return h;
    }
    inline Hand OutOf(const MagPalm::Xf& in, Hand h)
    {
        h.wrist = MagPalm::Mul(in, h.wrist);
        return h;
    }

    // A pose on an object: the hand for the object's frame (rotation, scaled bone's origin) and the pose's object in L_Wrist.
    inline bool OnObject(const float* objectBone, const float object[12], const float fingers[15][12], Hand& out)
    {
        MagPalm::Xf bone, rel;
        if (!MagPalm::FromRows(objectBone, bone) || !MagPalm::FromRows(object, rel))
            return false;
        out.unit = std::sqrt(objectBone[0] * objectBone[0] + objectBone[4] * objectBone[4] + objectBone[8] * objectBone[8]);
        rel = MagPalm::Inverse(rel);
        for (float& v : rel.t)
            v *= out.unit;
        out.wrist = MagPalm::Mul(bone, rel);
        std::memcpy(out.fingers, fingers, sizeof(out.fingers));
        return true;
    }

    // 1 up to `full`, 0 from `none`.
    inline float Fade(float v, float full, float none) { return MagPalm::Smooth((none - v) / (none - full)); }

    inline float TurnDeg(const MagPalm::Xf& a, const MagPalm::Xf& b)
    {
        float tr = 0.f;
        for (int i = 0; i < 3; ++i)
            for (int c = 0; c < 3; ++c)
                tr += a.r[i][c] * b.r[i][c];
        return std::acos((std::min)((std::max)((tr - 1.f) * 0.5f, -1.f), 1.f)) * 57.29578f;
    }

    // How far the free hand should be on the part, from its zone, the way it is pulled and the turn.
    inline float Share(float score, const Hand& free, const Hand& part, float unitsPerCm)
    {
        const float palm[3] = { MagPalm::kPalm[0] * free.unit, MagPalm::kPalm[1] * free.unit, MagPalm::kPalm[2] * free.unit };
        float a[3], b[3], d = 0.f;
        MagPalm::Apply(free.wrist, palm, a);
        MagPalm::Apply(part.wrist, palm, b);
        for (int i = 0; i < 3; ++i)
            d += (a[i] - b[i]) * (a[i] - b[i]);
        return Fade(score, kFull, kStart) * Fade(std::sqrt(d) / (unitsPerCm > 0.01f ? unitsPerCm : 0.39f), kPullFull, kPullNone)
            * Fade(TurnDeg(free.wrist, part.wrist), kTurnFull, kTurnNone);
    }

    // Which part a squeeze would take now; scores: 0 the zone's middle, 1 its edge, 9 = not there. The rules are the
    // grabs' own (MagReload::BoltWins / RackWins / MagWins, VR::ApplyTwoHandWeaponAim), carried on outside the zones.
    struct Scores
    {
        float support = 9.f, bolt = 9.f, mag = 9.f, pin = 9.f;
        bool boltNeeded = false;   // the gun waits for its slide / bolt / lever
        bool lever = false;        // the bolt is the crossbow's lever
    };
    inline Part Pick(const Scores& s, float& score)
    {
        score = 9.f;
        if (s.pin < kStart)
        {
            score = s.pin;
            return kPin;
        }
        // Not needed, a bolt takes the hand only well inside its zone.
        const float bolt = s.boltNeeded ? s.bolt : s.bolt / 0.7f;
        const bool boltFirst = s.boltNeeded ? (s.lever ? bolt < 1.8f : bolt < s.support)
            : (s.support >= 1.f ? bolt < s.support : s.bolt < 0.5f * s.support);
        if (s.mag < kStart && s.mag < s.bolt && (s.mag < 1.f || s.mag < s.support))
        {
            score = s.mag;
            return kMag;
        }
        if (bolt < kStart && boltFirst)
        {
            score = bolt;
            return s.lever ? kLever : kBolt;
        }
        if (s.support < kStart)
        {
            score = s.support;
            return kSupport;
        }
        return kNone;
    }

    // The drawn hand from frame to frame. Both eyes call it with the same time (VR::OverlaySeconds) and get the same hand.
    struct State
    {
        float t = -1.f;
        float share = 0.f;       // how far on the part the hand is drawn
        Part part = kNone;       // that part (kept while the hand still comes off it)
        int grip = 0;            // which of its poses
        bool held = false;
        bool away = true;        // toggle grip: let go, not yet gone from the part
        float fist = 0.f;        // seconds the free hand has been a fist
        Hand last, from;         // drawn last; what the current change started from (controller's frame)
        float lastT = -1.f, fadeT = -1.f;
        const void* gun = nullptr;

        // True once per frame.
        bool Begin(float now, float& dt)
        {
            if (now == t)
            {
                dt = 0.f;
                return false;
            }
            dt = t < 0.f || now < t ? 0.f : (std::min)(now - t, 0.1f);
            t = now;
            return true;
        }
        // The hand jumps from here on (another part, pose or gun): faded over from what was drawn last.
        void Change()
        {
            fadeT = -1.f;
            if (lastT >= 0.f && t >= lastT && t - lastT < 0.1f)
            {
                from = last;
                fadeT = t;
            }
        }
        void Go(float want, float dt)
        {
            share = want > share ? (std::min)(want, share + dt / kOnTime) : (std::max)(want, share - dt / kOffTime);
        }
        // hand (controller's frame) -> the one to draw.
        Hand Draw(const Hand& hand)
        {
            Hand o = hand;
            if (fadeT >= 0.f)
            {
                const float k = (t - fadeT) / kFadeTime;
                if (k >= 1.f || k < 0.f)
                    fadeT = -1.f;
                else
                    o = Mix(from, hand, MagPalm::Smooth(k));
            }
            last = o;
            lastT = t;
            return o;
        }
        bool Fading() const { return fadeT >= 0.f && t - fadeT < kFadeTime; }
    };

    // Left-handed mode (the mod's glove is the off hand, not the gun's own): the part's pose for the glove pass, in the
    // controller's frame as the gun draw has it (unreflected), and how far the hand is on it.
    struct ForGlove
    {
        std::mutex mu;
        Hand hand;
        float share = 0.f;
        unsigned ms = 0;
        MagPalm::Xf freeWrist;   // the glove without this, from its own pass (controller's frame)
        float freeUnit = 1.f;
        unsigned freeMs = 0;
    };
    inline ForGlove& Glove()
    {
        static ForGlove s;
        return s;
    }
    inline void PublishGlove(const Hand& hand, float share, unsigned nowMs)
    {
        ForGlove& g = Glove();
        std::lock_guard<std::mutex> lock(g.mu);
        g.hand = hand;
        g.share = share;
        g.ms = nowMs ? nowMs : 1;
    }
    inline void PublishFreeGlove(const MagPalm::Xf& wrist, float unit, unsigned nowMs)
    {
        ForGlove& g = Glove();
        std::lock_guard<std::mutex> lock(g.mu);
        g.freeWrist = wrist;
        g.freeUnit = unit;
        g.freeMs = nowMs ? nowMs : 1;
    }
    // The last one measured: while the gun's own hand holds a part no glove is drawn, and none is needed then.
    inline bool ReadFreeGlove(MagPalm::Xf& wrist, float& unit)
    {
        ForGlove& g = Glove();
        std::lock_guard<std::mutex> lock(g.mu);
        wrist = g.freeWrist;
        unit = g.freeUnit;
        return g.freeMs != 0;
    }
    inline bool ReadGlove(Hand& hand, float& share, unsigned nowMs)
    {
        ForGlove& g = Glove();
        std::lock_guard<std::mutex> lock(g.mu);
        if (!g.ms || nowMs - g.ms > 100 || g.share <= 0.f)
            return false;
        hand = g.hand;
        share = g.share;
        return true;
    }
}
