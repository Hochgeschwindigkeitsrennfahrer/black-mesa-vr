#pragma once
// The glove closed round what it holds (levers, valve wheels, dial knobs): the palm slid onto the handle's
// surface, then every finger joint bent until its part of the finger touches it, the thumb last and clear of
// the index and middle finger. One fixed curl per handle could not do it: the hand may come round a handle
// from any side, and only a round bar is the same from all of them (measured 2026-12-23 with the glove's mesh
// against the handle meshes: fingers and palm 10..27 mm inside at the fixed curls, 0..5 mm this way).
//
// A handle is one cross-section (a closed outline) drawn along a straight line, or round a wheel's hub. The
// outlines are cut from the game's own meshes at the grip. No game types here: tools/tests/finger_fit_test.cpp
// runs this file by itself.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <vector>

#include "vr_latch_grips.h"

namespace FingerFit
{
    struct V3 { float x = 0.f, y = 0.f, z = 0.f; };
    inline V3 operator+(const V3& a, const V3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
    inline V3 operator-(const V3& a, const V3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    inline V3 operator*(const V3& a, float s) { return { a.x * s, a.y * s, a.z * s }; }
    inline float Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    inline V3 Cross(const V3& a, const V3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
    inline float Len(const V3& a) { return std::sqrt(Dot(a, a)); }
    inline V3 Unit(const V3& a) { const float l = Len(a); return l > 1e-9f ? a * (1.f / l) : V3{}; }

    struct M34   // rows, column vectors
    {
        float m[3][4]{ { 1.f, 0.f, 0.f, 0.f }, { 0.f, 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f, 0.f } };
        V3 Point(const V3& p) const
        {
            return { m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3], m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3],
                m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3] };
        }
        V3 Dir(const V3& p) const { return Point(p) - Origin(); }
        V3 Origin() const { return { m[0][3], m[1][3], m[2][3] }; }
        void Move(const V3& d) { m[0][3] += d.x; m[1][3] += d.y; m[2][3] += d.z; }
    };
    inline M34 Mul(const M34& a, const M34& b)
    {
        M34 o;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                o.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] + a.m[r][2] * b.m[2][c] + (c == 3 ? a.m[r][3] : 0.f);
        return o;
    }
    inline M34 RotZ(float a) { M34 o; const float c = std::cos(a), s = std::sin(a); o.m[0][0] = c; o.m[0][1] = -s; o.m[1][0] = s; o.m[1][1] = c; return o; }
    inline M34 RotY(float a) { M34 o; const float c = std::cos(a), s = std::sin(a); o.m[0][0] = c; o.m[0][2] = s; o.m[2][0] = -s; o.m[2][2] = c; return o; }

    // ---- handles ----
    // Section outlines, units, in the handle's (ex, ey) about the outline's middle; lo..hi along ez.
    struct Outline { int n; float p[12][2]; float lo, hi; };
    enum Section { kPowerBar, kXenStick, kBreakerPlate, kThrowPaddle, kFreezerBar, kCrankBall, kTramBar, kWheelRim, kDial,
        kYellowTramBar, kPlungerBar, kDoorLever, kTwistBar,
        kThrottleGrip, kSmallKnob, kPanelBar, kLockerHandle, kRoundLever,
        kFridgeBar, kLockerLatch, kLockerPlate, kLockerDial, kFlatKnob, kDoorEdge, kDoorEdgeFar,
        kRungRound, kRungFlat, kRungStep, kRungChannel, kRungTread, kSectionCount };
    inline const Outline& OutlineOf(int s)
    {
        static const Outline k[kSectionCount] = {
            // faf_lever_handle: octagonal bar, 2 u thick.
            { 8, { { -1.02f, 0.f }, { -0.72f, -0.72f }, { 0.f, -1.02f }, { 0.72f, -0.72f }, { 1.02f, 0.f }, { 0.72f, 0.72f }, { 0.f, 1.02f }, { -0.72f, 0.72f } }, -5.3f, 5.3f },
            // jumpplatform_lever: the serrated grip at a tooth's top, 3.8 x 2.1.
            { 10, { { -1.89f, 0.f }, { -1.61f, -0.79f }, { -0.87f, -1.05f }, { 1.12f, -1.05f }, { 1.69f, -0.79f }, { 1.89f, 0.f }, { 1.69f, 0.79f }, { 1.12f, 1.05f }, { -0.87f, 1.05f }, { -1.61f, 0.79f } }, -9.f, 4.6f },
            // panel_leverhandle001a: a slanted plate.
            { 7, { { -1.545f, 0.435f }, { -0.935f, -0.035f }, { 0.685f, -0.765f }, { 1.485f, -0.825f }, { 1.545f, -0.345f }, { 1.405f, -0.165f }, { -1.175f, 0.825f } }, -4.1f, 4.1f },
            // prison_throwswitchlever001: a flat paddle, 2.7 x 0.77, above its collar.
            { 8, { { -1.35f, -0.225f }, { -1.2f, -0.385f }, { 1.2f, -0.385f }, { 1.35f, -0.225f }, { 1.35f, 0.235f }, { 1.2f, 0.385f }, { -1.2f, 0.385f }, { -1.35f, 0.235f } }, -4.f, 4.5f },
            // c1a2c_fridgelever_lever: flat bar 2 x 1, its back flat on the wall's panel, a slot through it (AddStand).
            { 4, { { -1.f, -0.5f }, { 1.f, -0.5f }, { 1.f, 0.5f }, { -1.f, 0.5f } }, -4.f, 7.f },
            // turntable_crank: the ball knob, r 1.5.
            { 8, { { -1.5f, 0.f }, { -1.1f, -1.1f }, { 0.f, -1.5f }, { 1.1f, -1.1f }, { 1.5f, 0.f }, { 1.1f, 1.1f }, { 0.f, 1.5f }, { -1.1f, 1.1f } }, -1.5f, 1.2f },
            // oar_awesome_tram: the crossbar with the clamps under it (ex = away from the lever's pivot).
            { 10, { { -1.3f, 0.45f }, { -1.3f, -0.45f }, { -0.9f, -0.74f }, { -0.455f, -0.94f }, { 0.735f, -0.91f }, { 1.115f, -0.51f }, { 1.085f, 0.56f }, { 0.685f, 0.94f }, { -0.505f, 0.91f }, { -0.885f, 0.71f } }, -3.9f, 3.9f },
            // bms_valvewheel's rim (ex = out from the hub), about the tube's centre line, half way up its knurls.
            { 8, { { -1.09f, 0.f }, { -0.8f, -0.71f }, { -0.04f, -1.f }, { 1.1f, -0.72f }, { 1.42f, 0.f }, { 1.1f, 0.72f }, { -0.04f, 1.f }, { -0.8f, 0.71f } }, -9.f, 9.f },
            // blast_door_switch_button: the ridge on the dial, the box behind it (ex = out of the face).
            { 8, { { -6.f, -4.5f }, { 0.f, -4.5f }, { 0.f, -0.6f }, { 0.38f, -0.43f }, { 0.38f, 0.43f }, { 0.f, 0.6f }, { 0.f, 4.5f }, { -6.f, 4.5f } }, -5.f, 5.f },
            // oar_tram: a round bar (ex = away from the lever's pivot).
            { 8, { { -1.16f, 0.f }, { -0.82f, -0.82f }, { 0.f, -1.16f }, { 0.82f, -0.82f }, { 1.16f, 0.f }, { 0.82f, 0.82f }, { 0.f, 1.16f }, { -0.82f, 0.82f } }, -5.1f, 5.1f },
            // blastingkit01_blastingmachine_handle: a tapered grip, cut 3 u from its middle, where the hand is (ey = up).
            { 8, { { -1.14f, 0.f }, { -0.81f, -0.9f }, { 0.f, -1.28f }, { 0.81f, -0.9f }, { 1.14f, 0.f }, { 0.81f, 0.9f }, { 0.f, 1.28f }, { -0.81f, 0.9f } }, -7.9f, 7.9f },
            // cinderblock_part2's door handle: a flat lever (ex = out of the door, ey = up).
            { 5, { { -0.31f, -0.63f }, { 0.21f, -0.63f }, { 0.31f, 0.f }, { 0.21f, 0.63f }, { -0.31f, 0.63f } }, -3.9f, 3.9f },
            // c3a2e_containment_console: the round bail handle in front of the dome (ex = out of the
            // console), 3.6 u and more behind it: closed fingers stay clear of that.
            { 8, { { -0.61f, 0.f }, { -0.43f, -0.43f }, { 0.f, -0.61f }, { 0.43f, -0.43f }, { 0.61f, 0.f }, { 0.43f, 0.43f }, { 0.f, 0.61f }, { -0.43f, 0.43f } }, -3.6f, 3.6f },
            // Add-ons. train_engine_interior_handle (Blue Shift): a round grip, 0.6 u thick, 0.77 at its head (top at 0.45).
            { 8, { { -0.7f, 0.f }, { -0.5f, -0.5f }, { 0.f, -0.7f }, { 0.5f, -0.5f }, { 0.7f, 0.f }, { 0.5f, 0.5f }, { 0.f, 0.7f }, { -0.5f, 0.5f } }, -6.6f, 0.45f },
            // bs_forklift_body_(mirror_)useable: the ball on the lever, r 0.8 (its 0.3 u rod goes between the fingers).
            { 8, { { -0.8f, 0.f }, { -0.57f, -0.57f }, { 0.f, -0.8f }, { 0.57f, -0.57f }, { 0.8f, 0.f }, { 0.57f, 0.57f }, { 0.f, 0.8f }, { -0.57f, 0.57f } }, -0.75f, 0.75f },
            // bs_xen_survey_mountconsole: the lever's bar, close above the panel (AddStand).
            { 8, { { -0.48f, 0.f }, { -0.34f, -0.34f }, { 0.f, -0.48f }, { 0.34f, -0.34f }, { 0.48f, 0.f }, { 0.34f, 0.34f }, { 0.f, 0.48f }, { -0.34f, 0.34f } }, -2.9f, 2.9f },
            // insecurity_lockers_001_door (Blue Shift): the handle beside its lock's dial, a blade 0.84 wide that stands 0.9 out of its plate (ex 0 = its front).
            { 10, { { -3.f, -5.f }, { -0.74f, -5.f }, { -0.74f, -1.24f }, { -0.88f, -0.56f }, { 0.f, -0.42f }, { 0.f, 0.42f }, { -0.88f, 0.56f }, { -0.74f, 1.24f }, { -0.74f, 5.f }, { -3.f, 5.f } }, -3.8f, 2.9f },
            // props_office/door_handle: a round lever, its leg to the door at one end (ex = out of the door).
            { 8, { { -0.43f, 0.f }, { -0.3f, -0.3f }, { 0.f, -0.44f }, { 0.3f, -0.3f }, { 0.43f, 0.f }, { 0.3f, 0.3f }, { 0.f, 0.44f }, { -0.3f, 0.3f } }, -3.f, 4.5f },
            // Hinged leaves of On A Rail and Gordon's locker (ex = out of the door, ez = up), from their meshes.
            // frig_door1 / 2: the bow's straight part, 1.1 x 0.63, 2 u off the door (AddStand).
            { 4, { { -0.32f, -0.55f }, { 0.32f, -0.55f }, { 0.32f, 0.55f }, { -0.32f, 0.55f } }, -3.6f, 3.6f },
            // lockerdoorright / single: the latch, 0.66 wide, in its recess (ex 0 = the latch's top).
            { 12, { { -3.f, -5.f }, { 0.22f, -5.f }, { 0.22f, -2.f }, { -0.65f, -1.33f }, { -0.65f, -0.34f }, { 0.f, -0.34f }, { 0.f, 0.34f }, { -0.65f, 0.34f }, { -0.65f, 1.33f }, { 0.22f, 2.f }, { 0.22f, 5.f }, { -3.f, 5.f } }, -5.f, 3.f },
            // lockerdoorleft: a raised plate on the door, narrower at its front.
            { 8, { { -3.f, -5.f }, { -0.64f, -5.f }, { -0.64f, -0.95f }, { 0.f, -0.6f }, { 0.f, 0.6f }, { -0.64f, 0.95f }, { -0.64f, 5.f }, { -3.f, 5.f } }, -4.f, 4.f },
            // locker_door: the lock's dial in its recess (ex 0 = the dial's face).
            { 12, { { -3.f, -5.f }, { 0.25f, -5.f }, { 0.25f, -2.5f }, { -1.25f, -2.f }, { -1.25f, -1.5f }, { 0.f, -0.77f }, { 0.f, 0.77f }, { -1.25f, 1.5f }, { -1.25f, 2.f }, { 0.25f, 2.5f }, { 0.25f, 5.f }, { -3.f, 5.f } }, -1.5f, 1.5f },
            // door_locked_01: a flat round knob, wider toward the door, cut through its middle (ex 0 = its face).
            { 8, { { -3.f, -5.f }, { -1.22f, -5.f }, { -1.22f, -2.68f }, { 0.f, -2.17f }, { 0.f, 2.17f }, { -1.22f, 2.68f }, { -1.22f, 5.f }, { -3.f, 5.f } }, -2.17f, 2.17f },
            // oc_door's free edge, 2 u thick, for the left hand (kDoorEdge, kDoorEdgeFar; ex 0 = the bare face, ey 0 = the edge).
            { 4, { { -2.1f, -9.f }, { 0.f, -9.f }, { 0.f, 0.f }, { -2.1f, 0.f } }, -9.f, 9.f },
            { 4, { { -2.1f, 0.f }, { 0.f, 0.f }, { 0.f, 9.f }, { -2.1f, 9.f } }, -9.f, 9.f },
            // Ladder rungs (vr_ladder_rungs.cpp; ex = out of the ladder, ey = up), cut from their meshes.
            // A round bar 1 u thick, sized to each ladder's (1..2.1).
            { 8, { { -0.5f, 0.f }, { -0.36f, -0.36f }, { 0.f, -0.5f }, { 0.36f, -0.36f }, { 0.5f, 0.f }, { 0.36f, 0.36f }, { 0.f, 0.5f }, { -0.36f, 0.36f } }, -9.f, 9.f },
            // metalladder001: 2.9 x 1.7, flat on top and a little tipped.
            { 10, { { -1.46f, 0.71f }, { -1.42f, 0.27f }, { -1.18f, -0.25f }, { -0.74f, -0.65f }, { -0.18f, -0.83f }, { 0.68f, -0.67f }, { 1.12f, -0.31f }, { 1.46f, 0.33f }, { 1.36f, 0.47f }, { -1.32f, 0.83f } }, -9.f, 9.f },
            // pool_ladder_* (Lambda Core): a step 4.4 deep and 1 thick on a tube.
            { 12, { { -2.2f, 0.05f }, { -1.04f, 0.05f }, { -0.96f, -0.49f }, { -0.56f, -0.91f }, { 0.f, -1.05f }, { 0.56f, -0.91f }, { 0.96f, -0.49f }, { 1.04f, 0.05f }, { 2.2f, 0.05f }, { 2.2f, 0.85f }, { 1.94f, 1.05f }, { -2.2f, 1.05f } }, -9.f, 9.f },
            // gasworks_*_ladder: 3 x 2.2.
            { 10, { { -1.52f, -0.37f }, { -1.16f, -0.63f }, { -0.38f, -1.09f }, { 0.38f, -1.09f }, { 1.16f, -0.63f }, { 1.52f, -0.37f }, { 1.52f, 0.85f }, { 1.16f, 1.09f }, { -1.16f, 1.09f }, { -1.52f, 0.85f } }, -9.f, 9.f },
            // bs_xen_survey_emergencyladder_frame*: a step 4.2 deep on a square beam.
            { 10, { { -2.08f, 0.57f }, { -1.3f, 0.57f }, { -1.3f, -1.17f }, { -0.7f, -1.83f }, { 0.7f, -1.83f }, { 1.3f, -1.17f }, { 1.3f, 0.57f }, { 2.08f, 0.57f }, { 2.08f, 1.83f }, { -2.08f, 1.83f } }, -9.f, 9.f },
        };
        return k[s];
    }

    struct Handle
    {
        int section = -1;
        V3 o, ex, ey, ez;       // the outline's middle at the grip and its unit axes (world)
        float sx = 1.f, sy = 1.f;   // outline size
        float ring = 0.f;       // > 0: bent round a hub this far down -ex
        // What it stands on (AddStand), all from o in the handle's own axes:
        float along = 0.f;      // o is this far along ez from the outline's middle
        float post = 0.f, postX = 0.f, postY = 0.f, postAt = 0.f;   // > 0: a round post this thick from ez = postAt, along (postX, postY)
        float wall = 0.f, wallX = 0.f, wallY = 0.f;     // > 0: solid from this far behind, (wallX, wallY) = out of it
        // to > from: the palm stays on the front, its back this far round the bar from ex (radians, + = toward the wrist).
        float faceFrom = 0.f, faceTo = 0.f;
        float edge = 0.f;       // held this far out along ex from its middle: a step by its front edge
        // A slot through it along ey, ex from, to (from == to: none). The thumb lies over it, not in it: from below its tip
        // came out inside the handle (user 2026-12-25: "clips into the handle"), so Distance has the bar solid.
        float slot[2]{};
        bool HasSlot() const { return slot[1] > slot[0]; }
        // How far w is from the slot's line across the bar.
        float FromSlot(const V3& w) const { return std::fabs(Dot(w - o, ex) - (slot[0] + slot[1]) * 0.5f); }

        // + outside, - inside.
        float Distance(const V3& w) const
        {
            const Outline& s = OutlineOf(section);
            const V3 d = w - o;
            float x = Dot(d, ex);
            const float y = Dot(d, ey), across = Dot(d, ez), z = across + along;
            float stand = 1e9f;
            if (post > 0.f)
            {
                const float k = std::max(0.f, x * postX + y * postY), px = x - postX * k, py = y - postY * k, pz = across - postAt;
                stand = std::sqrt(px * px + py * py + pz * pz) - post;
            }
            if (wall > 0.f)
                stand = std::min(stand, x * wallX + y * wallY + wall);
            if (ring > 0.f)
                x = std::sqrt((x + ring) * (x + ring) + z * z) - ring;
            float best = 1e18f;
            bool in = false;
            for (int i = 0, j = s.n - 1; i < s.n; j = i++)
            {
                const float ax = s.p[i][0] * sx, ay = s.p[i][1] * sy, bx = s.p[j][0] * sx, by = s.p[j][1] * sy;
                const float ux = bx - ax, uy = by - ay, wx = x - ax, wy = y - ay;
                const float k = std::clamp((wx * ux + wy * uy) / (ux * ux + uy * uy), 0.f, 1.f);
                const float qx = wx - ux * k, qy = wy - uy * k;
                best = std::min(best, qx * qx + qy * qy);
                if ((ay > y) != (by > y) && x < ux * (y - ay) / uy + ax)
                    in = !in;
            }
            const float a = in ? -std::sqrt(best) : std::sqrt(best);
            if (ring > 0.f)
                return a;
            const float e = std::max(s.lo - z, z - s.hi);
            return std::min(stand, a > 0.f && e > 0.f ? std::sqrt(a * a + e * e) : std::max(a, e));
        }
    };

    // Handles with room for two hands: how far along the bar each goes from the middle when both hold it
    // (one alone holds the middle). 0 = one hand only, or the hand picks its own place (wheel, Xen stick).
    inline float PairOffset(int section)
    {
        switch (section)
        {
        case kTramBar: return 2.65f;
        case kYellowTramBar: return 2.8f;
        case kPlungerBar: return 3.f;
        case kPowerBar: return 2.5f;
        case kBreakerPlate: case kThrowPaddle: case kFreezerBar: return 2.1f;
        default: return 0.f;
        }
    }

    // The post a handle stands on, from its mesh; h.o, the axes and the section are set. On a T bar the hand
    // goes beside the post: side = which way along ez (+-1; 0 = on the middle, over the post, which then stops no
    // finger; in between while the hand moves there). kDoorLever: which way its leg into the door is.
    inline void AddStand(Handle& h, float side)
    {
        auto tee = [&h, side](float post, float x, float y) {
            h.along = side * PairOffset(h.section);
            h.o = h.o + h.ez * h.along;
            h.post = std::fabs(side) > 0.5f ? post : 0.f;
            h.postX = x;
            h.postY = y;
            h.postAt = -h.along;
        };
        switch (h.section)
        {
        case kTramBar: tee(0.62f, -1.f, 0.f); break;
        case kYellowTramBar: tee(0.68f, -1.f, 0.f); break;
        case kPlungerBar: tee(0.78f, 0.f, -1.f); h.sx *= 1.f + 0.12f * (1.f - std::min(1.f, std::fabs(side))); break;   // thicker in the middle
        case kFreezerBar:
            h.wall = 1.2f;   // the panel, 0.2 behind its back (static props in bm_c1a2c, bm_c2a5b)
            h.wallX = 1.f;
            // The thumb reaches the middle of the bar from -0.1 to 0.42 (tried every 6 degrees with the left glove, both ways round).
            h.faceFrom = -0.1f;
            h.faceTo = 0.42f;
            h.slot[0] = -0.25f;
            h.slot[1] = 0.75f;
            [[fallthrough]];
        case kPowerBar: case kBreakerPlate: case kThrowPaddle:
            h.along = side * PairOffset(h.section);
            h.o = h.o + h.ez * h.along;
            break;
        case kDoorLever: h.post = 0.65f; h.postX = -1.f; h.postAt = side * 3.3f; break;
        case kRoundLever: h.post = 0.43f; h.postX = -1.f; h.postAt = 4.5f; break;
        case kPanelBar:
        {
            // Out of the sloping panel, not straight up; the wall is over the panel's small parts.
            const V3 o = h.ex;
            h.ex = Unit(o * 0.9f + h.ey * 0.43f);
            h.ey = Cross(h.ez, h.ex);
            h.wall = 1.2f;
            h.wallX = 1.f;
            break;
        }
        case kFridgeBar:
            h.wall = 1.9f;
            h.wallX = 1.f;
            break;
        // Over the top or from the front, never from behind or below: the hands hang on a ladder.
        case kRungRound: case kRungFlat: case kRungStep: case kRungChannel: case kRungTread:
            h.faceFrom = -1.8f;
            h.faceTo = 0.35f;
            if (h.section >= kRungStep)
                h.faceFrom = -1.6f;   // further over the top the little finger goes into the plate
            h.edge = h.section == kRungStep || h.section == kRungTread ? 1.2f : h.section == kRungChannel ? 0.5f : 0.f;
            break;
        // Held below its head, above the bracket at -4.2.
        case kThrottleGrip: h.along = -1.5f; h.o = h.o + h.ez * h.along; break;
        default: break;
        }
    }

    // ---- the hand ----
    constexpr float kMaxCurl[5][3] = { { 0.75f, 0.90f, 0.65f }, { 1.15f, 1.25f, 0.90f }, { 1.15f, 1.25f, 0.90f }, { 1.15f, 1.25f, 0.90f }, { 1.15f, 1.25f, 0.90f } };
    struct Joints { float curl[5][3]{}; float swing = 0.f; };   // shares of kMaxCurl; thumb swing in degrees (+ = toward the palm)

    struct Hand   // one glove, in its own space
    {
        bool ok = false, right = false;
        int joint[5][3]{}, parent0[5]{};
        std::vector<M34> bind;               // joint -> glove
        M34 local[5][3];                     // joint -> its parent at rest
        std::vector<V3> skin[5][3];          // points of the glove's surface, in their joint
        std::vector<V3> thumb[3];            // more of the thumb's, for over a slot: on a flat side a bump between points shows
        std::vector<V3> palm;                // the same on the palm and wrist, glove space
        std::vector<V3> root;                // ... and on the finger roots
        V3 pad;                              // the thumb's last part, its middle (in its joint)
        V3 knuckles, fingers, out, mid;      // knuckle line toward the index, finger direction, out of the palm, middle of the knuckles

        // vert(i, position, joint) for each of n vertices: its strongest joint.
        template <class Vert> void Build(bool rightHand, const int fj[5][3], const std::vector<int>& parents, const std::vector<M34>& bindM, int n, Vert vert)
        {
            ok = false;
            right = rightHand;
            bind = bindM;
            std::vector<V3> all[5][3], rest;
            std::vector<int> part(bind.size(), -1);
            for (int f = 0; f < 5; ++f)
            {
                parent0[f] = parents[fj[f][0]];
                if (parent0[f] < 0)
                    return;
                for (int g = 0; g < 3; ++g)
                {
                    joint[f][g] = fj[f][g];
                    part[fj[f][g]] = f * 3 + g;
                    local[f][g] = Mul(Inverse(bind[parents[fj[f][g]]]), bind[fj[f][g]]);
                }
            }
            for (int i = 0; i < n; ++i)
            {
                V3 p;
                int j = -1;
                vert(i, p, j);
                if (j < 0 || j >= static_cast<int>(part.size()))
                    continue;
                if (part[j] < 0) rest.push_back(p);
                else all[part[j] / 3][part[j] % 3].push_back(p);
            }
            palm = Spread(rest, 44);
            root.clear();
            for (int f = 0; f < 5; ++f)
                for (int g = 0; g < 3; ++g)
                {
                    const M34 to = Inverse(bind[joint[f][g]]);
                    skin[f][g] = Spread(all[f][g], 11);
                    if (skin[f][g].empty())
                        return;
                    if (f > 0 && g == 0)
                        root.insert(root.end(), skin[f][g].begin(), skin[f][g].end());
                    for (V3& p : skin[f][g])
                        p = to.Point(p);
                    if (f == 0)
                    {
                        thumb[g] = Spread(all[f][g], 32);
                        for (V3& p : thumb[g])
                            p = to.Point(p);
                    }
                }
            pad = V3{};
            for (const V3& p : thumb[2])
                pad = pad + p * (1.f / thumb[2].size());
            V3 tip{};
            mid = V3{};
            for (int f = 1; f < 5; ++f)
            {
                mid = mid + bind[joint[f][0]].Origin() * 0.25f;
                tip = tip + bind[joint[f][2]].Origin() * 0.25f;
            }
            knuckles = Unit(bind[joint[1][0]].Origin() - bind[joint[4][0]].Origin());
            const V3 d = mid - bind[parent0[2]].Origin();
            fingers = Unit(d - knuckles * Dot(d, knuckles));
            out = Cross(knuckles, fingers);
            if (Dot(tip - mid, out) < 0.f)
                out = out * -1.f;
            ok = !palm.empty() && Len(fingers) > 0.5f;
        }
        static M34 Inverse(const M34& a)   // rotation + move
        {
            M34 o;
            const V3 t = a.Origin();
            for (int r = 0; r < 3; ++r)
            {
                for (int c = 0; c < 3; ++c)
                    o.m[r][c] = a.m[c][r];
                o.m[r][3] = -(a.m[0][r] * t.x + a.m[1][r] * t.y + a.m[2][r] * t.z);
            }
            return o;
        }
        static std::vector<V3> Spread(const std::vector<V3>& v, size_t n)   // n points far from each other
        {
            std::vector<V3> o;
            if (v.empty())
                return o;
            std::vector<float> d(v.size(), 1e18f);
            size_t at = 0;
            while (o.size() < std::min(n, v.size()))
            {
                o.push_back(v[at]);
                size_t next = 0;
                for (size_t i = 0; i < v.size(); ++i)
                {
                    const V3 q = v[i] - v[at];
                    d[i] = std::min(d[i], Dot(q, q));
                    if (d[i] > d[next])
                        next = i;
                }
                at = next;
            }
            return o;
        }
        void Pose(int f, const M34& base, const float a[3], float swing, M34 o[3]) const
        {
            const float s = f ? -1.f : 1.f;
            M34 m = base;
            for (int g = 0; g < 3; ++g)
            {
                m = Mul(m, local[f][g]);
                if (f == 0 && g == 0 && swing != 0.f)
                    m = Mul(m, RotY((right ? -1.f : 1.f) * swing * 0.0174533f));
                m = Mul(m, RotZ(s * a[g] * kMaxCurl[f][g]));
                o[g] = m;
            }
        }
    };

    constexpr float kPalmIn = 0.03f;    // units the palm presses in
    constexpr float kFingerIn = 0.05f;  // ... and the fingers (soft skin; the rest is the outline against the mesh)

    // Slides the hand (world: glove -> world, turned as it should be) onto the handle along its palm.
    inline void Place(const Hand& h, const Handle& hd, M34& world)
    {
        if (hd.faceTo > hd.faceFrom)
        {
            const V3 back = world.Dir(h.out) * -1.f;
            const float wrist = Dot(Cross(hd.ez, back), world.Dir(h.fingers)) > 0.f ? -1.f : 1.f;
            const float a = std::atan2(Dot(back, hd.ey), Dot(back, hd.ex));
            const float middle = 0.5f * (hd.faceFrom + hd.faceTo), at = middle + std::remainder(a * wrist - middle, 6.2831853f);
            const float turn = std::clamp(at, hd.faceFrom, hd.faceTo) * wrist - a;
            const float c = std::cos(turn), s = std::sin(turn);
            for (int k = 0; k < 3; ++k)
            {
                const V3 v{ world.m[0][k], world.m[1][k], world.m[2][k] };
                const V3 t = v * c + Cross(hd.ez, v) * s + hd.ez * (Dot(hd.ez, v) * (1.f - c));
                world.m[0][k] = t.x;
                world.m[1][k] = t.y;
                world.m[2][k] = t.z;
            }
        }
        const V3 n = Unit(world.Dir(h.out));
        world.Move(hd.o + hd.ex * hd.edge - world.Point(h.mid) - n * 6.f);
        std::vector<V3> p;
        p.reserve(h.palm.size() + h.root.size());
        for (const std::vector<V3>* s : { &h.palm, &h.root })
            for (const V3& q : *s)
                p.push_back(world.Point(q));
        float t = 0.f;
        for (int i = 0; i < 60 && t < 12.f; ++i)
        {
            float d = 1e9f;
            for (const V3& q : p)
                d = std::min(d, hd.Distance(q + n * t));
            if (d < 0.01f)
                break;
            t += std::max(d, 0.01f);
        }
        world.Move(n * (t + kPalmIn));
    }

    // How much better (units) another place for the thumb has to be than the one it is in. Without it two places about
    // as good took turns while the hand turned: 50-60 times straight back in one turn round a breaker, a jittery thumb.
    constexpr float kThumbStay = 0.25f;
    constexpr float kThumbStayIn = 0.08f;   // and this much deeper it may be where it is

    // Bends every joint until its part of the finger touches. was: the grip so far on the same hold, nullptr = a new one.
    inline Joints Close(const Hand& h, const Handle& hd, const M34& world, const Joints* was = nullptr)
    {
        Joints out;
        struct Bone { V3 a, b; } bones[6];
        int nBones = 0;
        constexpr float kFingerR = 0.36f;
        const int order[5] = { 1, 2, 3, 4, 0 };
        for (const int f : order)
        {
            const M34 base = Mul(world, h.bind[h.parent0[f]]);
            // Closest of the finger's joints from `from` on; the thumb also to the fingers it lies over.
            auto dist = [&](const float a[3], int from, float swing) {
                M34 m[3];
                h.Pose(f, base, a, swing, m);
                float d = 1e9f;
                for (int g = from; g < 3; ++g)
                    for (const V3& s : f || !hd.HasSlot() ? h.skin[f][g] : h.thumb[g])
                    {
                        const V3 p = m[g].Point(s);
                        d = std::min(d, hd.Distance(p));
                        if (f == 0 && g > 0)
                            for (int b = 0; b < nBones; ++b)
                            {
                                const V3 e = bones[b].b - bones[b].a, q = p - bones[b].a;
                                d = std::min(d, Len(q - e * std::clamp(Dot(q, e) / Dot(e, e), 0.f, 1.f)) - kFingerR);
                            }
                    }
                return d;
            };
            const float soft = !f && hd.HasSlot() ? 0.f : kFingerIn;   // a thumb on a flat side shows every bit it is in
            auto run = [&](float swing, float a[3]) {   // returns how far it is still inside
                a[0] = a[1] = a[2] = 0.f;
                const float lim = f ? 1.15f : 0.8f, open = f || hd.HasSlot() ? -0.3f : -0.15f;   // over a slot back a little, not splayed out
                float d = dist(a, 0, swing);
                while (d < -soft && a[0] > open)
                {
                    for (int g = 0; g < 3; ++g)
                        a[g] -= 0.05f;
                    d = dist(a, 0, swing);
                }
                const float bad = std::max(0.f, -soft - d);
                for (int g = 0; g < 3; ++g)
                {
                    float lo[3], hi[3], b[3];
                    // A fingertip cannot bend far by itself.
                    const float to = g == 0 ? lim : std::min(lim, a[g - 1] + 0.55f);
                    for (int k = 0; k < 3; ++k)
                    {
                        lo[k] = a[k];
                        hi[k] = k >= g ? to : a[k];
                    }
                    auto at = [&](float k) {
                        for (int q = 0; q < 3; ++q)
                            b[q] = lo[q] + (hi[q] - lo[q]) * k;
                        return dist(b, g, swing) < -soft;
                    };
                    float k0 = 0.f, k1 = 1.f;
                    bool hit = false;
                    constexpr int kSteps = 10;
                    for (int i = 1; i <= kSteps && !hit; ++i)
                    {
                        if (at(i / static_cast<float>(kSteps)))
                        {
                            hit = true;
                            k1 = i / static_cast<float>(kSteps);
                        }
                        else
                            k0 = i / static_cast<float>(kSteps);
                    }
                    for (int i = 0; i < 4 && hit; ++i)
                    {
                        const float k = (k0 + k1) * 0.5f;
                        (at(k) ? k1 : k0) = k;
                    }
                    for (int k = 0; k < 3; ++k)
                        a[k] = lo[k] + (hi[k] - lo[k]) * k0;
                    if (!hit)
                        break;
                }
                return bad;
            };
            if (f)
                run(0.f, out.curl[f]);
            else
            {
                // The thumb lies where its tip comes to rest on the handle.
                float best = 1e9f;
                for (const float swing : { 35.f, 25.f, 15.f, 5.f, -5.f, -15.f, -25.f })
                {
                    float a[3];
                    const float bad = run(swing, a);
                    M34 m[3];
                    h.Pose(0, base, a, swing, m);
                    float gap = 1e9f;
                    for (const V3& s : hd.HasSlot() ? h.thumb[2] : h.skin[0][2])
                        gap = std::min(gap, hd.Distance(m[2].Point(s)));
                    if (hd.HasSlot())   // it rests over the slot
                        gap = std::fabs(gap) + hd.FromSlot(m[2].Point(h.pad)) * 0.5f;
                    const bool stay = was && std::fabs(was->swing - swing) <= 1.f;
                    const float cost = std::max(0.f, bad - (stay ? kThumbStayIn : 0.f)) * 20.f + std::fabs(gap) + std::fabs(swing - 15.f) * (hd.HasSlot() ? 0.012f : 0.004f) + std::max(0.f, -a[0])
                        + (was && !stay ? kThumbStay : 0.f);
                    if (cost < best)
                    {
                        best = cost;
                        std::memcpy(out.curl[0], a, sizeof(a));
                        out.swing = swing;
                    }
                }
            }
            if (f == 1 || f == 2)
            {
                M34 m[3];
                h.Pose(f, base, out.curl[f], 0.f, m);
                const V3 a = m[0].Origin(), b = m[1].Origin(), c = m[2].Origin();
                bones[nBones++] = { a, b };
                bones[nBones++] = { b, c };
                bones[nBones++] = { c, c + (c - b) * 0.8f };
            }
        }
        return out;
    }

    // Too close to what is behind it for a fist: thumb and fingertips either side (Dial).
    inline bool Pinched(int section) { return section == kDial || section == kPanelBar; }

    // A dial knob: thumb and fingertips either side of its ridge, on the dial. One pose (found offline
    // 2026-12-23 for the left glove, at most 2 mm into the knob), in the dial's axes; sign: which way along
    // the ridge the index finger lies. The right hand is its mirror image across the ridge.
    inline Joints Dial(const Hand& h, const Handle& hd, float sign, M34& world)
    {
        static const Joints kPose = { { { 0.404f, 0.193f, 0.193f }, { -0.057f, 0.047f, 0.023f }, { -0.186f, 0.002f, 0.023f },
            { -0.067f, 0.069f, 0.023f }, { -0.039f, 0.011f, 0.023f } }, -0.6f };
        const float my = h.right ? -1.f : 1.f;
        const V3 ex = hd.ex, ey = hd.ey * sign, ez = hd.ez * sign;
        auto in = [&](float x, float y, float z) { return ex * x + ey * (y * my) + ez * z; };
        const V3 to[3] = { in(0.f, 0.3384f, 0.941f), in(-0.2141f, -0.9192f, 0.3306f), in(-0.9768f, 0.2015f, -0.0724f) };
        const V3 from[3] = { h.knuckles, h.fingers, h.out };
        const float s = Len(world.Dir({ 1.f, 0.f, 0.f }));
        const float size = s / 33.4645f;   // the pose was found at this glove size
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
            {
                float v = 0.f;
                for (int k = 0; k < 3; ++k)
                    v += (r == 0 ? to[k].x : r == 1 ? to[k].y : to[k].z) * (c == 0 ? from[k].x : c == 1 ? from[k].y : from[k].z);
                world.m[r][c] = v * s;
            }
        world.Move(hd.o + in(2.2688f, 0.4636f, -0.1159f) * size - world.Point(h.mid));
        Joints out = kPose;
        // Other knobs are a little wider than the one the pose was found on: the fingers open to theirs.
        for (int f = 0; f < 5 && hd.section != kDial; ++f)
            for (int i = 0; i < 20; ++i)
            {
                M34 m[3];
                h.Pose(f, Mul(world, h.bind[h.parent0[f]]), out.curl[f], f ? 0.f : out.swing, m);
                float d = 1e9f;
                for (int g = 0; g < 3; ++g)
                    for (const V3& p : h.skin[f][g])
                        d = std::min(d, hd.Distance(m[g].Point(p)));
                if (d >= -kFingerIn)
                    break;
                out.curl[f][0] -= 0.02f;
            }
        return out;
    }

    // Handles of a hinged leaf that is pulled round the player: the hand turns about them (vr_latch_grips.h).
    struct TurnGrips { const TurnGrip* row = nullptr; int n = 0; };
    inline TurnGrips TurnGripsOf(int section)
    {
        switch (section)
        {
        case kFridgeBar: return { kFridgeGrips, static_cast<int>(std::size(kFridgeGrips)) };
        case kLockerLatch: return { kLatchGrips, static_cast<int>(std::size(kLatchGrips)) };
        case kLockerPlate: return { kPlateGrips, static_cast<int>(std::size(kPlateGrips)) };
        case kLockerDial: return { kDialGrips, static_cast<int>(std::size(kDialGrips)) };
        case kLockerHandle: return { kLockerHandleGrips, static_cast<int>(std::size(kLockerHandleGrips)) };
        case kDoorEdge: return { kDoorEdgeGrips, static_cast<int>(std::size(kDoorEdgeGrips)) };
        case kDoorEdgeFar: return { kDoorEdgeFarGrips, static_cast<int>(std::size(kDoorEdgeFarGrips)) };
        case kFlatKnob: return { kFlatKnobGrips, static_cast<int>(std::size(kFlatKnobGrips)) };
        default: return {};
        }
    }

    // Where the hand's wrist is round the handle (TurnGrip::wrist).
    inline float WristRound(const Hand& h, const Handle& hd, const M34& world)
    {
        const V3 w = world.Dir(h.fingers) * -1.f;
        return std::atan2(Dot(w, hd.ey) * (h.right ? -1.f : 1.f), Dot(w, hd.ex)) * 57.29578f;
    }

    // The hold with the wrist there, between the two nearest rows; past the ends, the end's. One row: always that.
    inline Joints Turned(const Hand& h, const Handle& hd, float wrist, M34& world)
    {
        const TurnGrips t = TurnGripsOf(hd.section);
        wrist = std::clamp(wrist, t.row[0].wrist, t.row[t.n - 1].wrist);
        int i = 0;
        while (i + 2 < t.n && wrist > t.row[i + 1].wrist)
            ++i;
        const TurnGrip &a = t.row[i], &b = t.row[std::min(i + 1, t.n - 1)];
        const float k = b.wrist > a.wrist ? (wrist - a.wrist) / (b.wrist - a.wrist) : 0.f;
        auto mix = [k](float p, float q) { return p + (q - p) * k; };
        const float my = h.right ? -1.f : 1.f;
        auto in = [&](const V3& v) { return hd.ex * v.x + hd.ey * (v.y * my) + hd.ez * v.z; };
        const float at = wrist * 0.0174533f, down = mix(a.down, b.down), roll = mix(a.roll, b.roll);
        // The left hand: fingers, knuckle line (thumb up, then turned over), out of the palm.
        const V3 fingers{ -std::cos(at) * std::cos(down), -std::sin(at) * std::cos(down), std::sin(down) };
        const V3 up{ 0.f, 0.f, 1.f };
        const V3 thumbUp = Unit(up - fingers * Dot(up, fingers));
        const V3 knuckles = thumbUp * std::cos(roll) + Cross(fingers, thumbUp) * std::sin(roll);
        const V3 to[3] = { in(knuckles), in(fingers), in(Cross(fingers, knuckles)) };
        const V3 from[3] = { h.knuckles, h.fingers, h.out };
        const float s = Len(world.Dir({ 1.f, 0.f, 0.f }));
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
            {
                float v = 0.f;
                for (int q = 0; q < 3; ++q)
                    v += (r == 0 ? to[q].x : r == 1 ? to[q].y : to[q].z) * (c == 0 ? from[q].x : c == 1 ? from[q].y : from[q].z);
                world.m[r][c] = v * s;
            }
        const V3 mid{ mix(a.x, b.x), mix(a.y, b.y), mix(a.z, b.z) };
        world.Move(hd.o + in(mid) * (s / 33.4645f) - world.Point(h.mid));   // found at this glove size
        Joints out;
        for (int f = 0; f < 5; ++f)
            for (int g = 0; g < 3; ++g)
                out.curl[f][g] = mix(a.curl[f][g], b.curl[f][g]);
        out.swing = mix(a.swing, b.swing);
        return out;
    }
}
