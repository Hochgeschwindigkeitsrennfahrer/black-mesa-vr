#include "bmvr_prof.h"
#include "vr_finger_touch_game.h"
#include "vr_npc_touch.h"
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "bmvr_flags.h"

#include <cstring>
#include <memory>
#include <mutex>

namespace
{
    using namespace FingerTouch;

    constexpr DWORD kFreshMs = 250;      // the glove pass drew this hand with the controller's curls just now
    constexpr DWORD kAgainMs = 100;      // a hand held still looks again after this: a door may have moved
    constexpr float kStill = 0.03f;      // units the hand moves (and its fingertips turn) unnoticed
    constexpr float kMaxPush = 3.f;      // units the fingers move the hand in a frame

    struct Side   // one hand; [0] = the left controller's
    {
        std::shared_ptr<const Reach> reach;
        float want[5]{};
        DWORD wantMs = 0, poseMs = 0;    // 0 = none
        Pose pose;
    };
    std::mutex g_Lock;
    Side g_Side[2];

    struct Last   // game thread: the last look, for a hand held still
    {
        bool valid = false, moving = false;   // moving: at something that can be pushed
        DWORD ms = 0;
        const Reach* reach = nullptr;
        M34 at;
        float want[5]{};
        unsigned stiff = 0;
        Pose pose;
    } g_Last[2];

    DWORD Now() { const DWORD t = GetTickCount(); return t ? t : 1; }
    bool Fresh(DWORD ms) { return ms && GetTickCount() - ms < kFreshMs; }
}

void FingerTouch::NoteGlove(bool physLeft, const PropGrip::Hand& hand, bool mirrored)
{
    auto r = std::make_shared<Reach>();
    r->Build(hand, mirrored);
    static int s_logs = 0;
    if (s_logs++ < 12)
        Game::logMsg("Fingers at surfaces: %s glove%s %s (fingers %.2f units thick)", physLeft ? "left" : "right", mirrored ? " (mirrored)" : "",
            r->ok ? "ready" : "NOT usable, its fingers stay as the controller has them", 2.f * r->half[2]);
    std::lock_guard<std::mutex> lock(g_Lock);
    g_Side[physLeft ? 0 : 1].reach = r->ok ? r : nullptr;
}

bool FingerTouch::Show(bool physLeft, bool plain, float* curls, float seconds)
{
    BMVR_PROF("gloves: finger touch");
    static Ease s_ease[2];   // glove pass only
    Ease& e = s_ease[physLeft ? 0 : 1];
    float to[5];
    bool lies = false;
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        Side& s = g_Side[physLeft ? 0 : 1];
        s.wantMs = plain && bmvr::g_FingerTouch ? Now() : 0;
        std::memcpy(s.want, curls, sizeof(s.want));
        lies = s.wantMs && Fresh(s.poseMs);
        std::memcpy(to, s.pose.curl, sizeof(to));
    }
    e.Step(curls, lies ? to : nullptr, seconds);
    bool changed = false;
    for (int f = 0; f < 5; ++f)
        if (e.off[f] != 0.f)
        {
            curls[f] = std::clamp(curls[f] + e.off[f], kOpen, kFist);
            changed = true;
        }
    return changed;
}

float FingerTouch::RestShare(bool physLeft, bool plain, float seconds, Rest& out)
{
    BMVR_PROF("gloves: finger rest");
    static float s_share[2], s_at[2] = { -1.f, -1.f };   // glove pass only
    const int h = physLeft ? 0 : 1;
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        if (!g_Side[h].reach)
            return s_share[h] = 0.f;
        out = g_Side[h].reach->rest;
    }
    const float dt = seconds - s_at[h], step = dt / 0.12f;
    s_at[h] = seconds;
    if (dt < 0.f || dt > 0.5f)
        s_share[h] = plain ? 1.f : 0.f;
    else
        s_share[h] = std::clamp(s_share[h] + (plain ? step : -step), 0.f, 1.f);
    return s_share[h];
}

bool VR::HandShapeFromGlove(int hnd, const Vector& f, const Vector& r, const Vector& u, HandShape& out) const
{
    std::shared_ptr<const Reach> reach;
    Pose pose;
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        const Side& s = g_Side[hnd];
        if (!bmvr::g_FingerTouch || !s.reach || !Fresh(s.wantMs))
            return false;
        reach = s.reach;
        std::memcpy(pose.curl, Fresh(s.poseMs) ? s.pose.curl : s.want, sizeof(pose.curl));
    }
    const auto rel = [&](const V3& p) { return f * p.x - r * p.y + u * p.z; };
    Vector joints[16];
    joints[0] = rel(reach->wrist);
    for (int a = 0; a < 5; ++a)
        for (int k = 0; k < 3; ++k)
            joints[1 + 3 * a + k] = rel(reach->At(a, k, pose.curl[a]));
    return HandShapeFromJoints(joints, out);
}

void VR::FingersForPush(int hnd, const Vector& f, const Vector& r, const Vector& u, unsigned stiff, HandShape& at, HandShape& moved) const
{
    std::shared_ptr<const Reach> reach;
    float lies[5], want[5];
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        const Side& s = g_Side[hnd];
        reach = s.reach;
        std::memcpy(lies, s.pose.curl, sizeof(lies));
        std::memcpy(want, s.want, sizeof(want));
    }
    moved = at;
    if (!reach)
        return;
    const auto rel = [&](const V3& p) { return f * p.x - r * p.y + u * p.z; };
    for (int a = 0; a < 5; ++a)
        for (int k = 1; k < 4 && !(stiff >> a & 1u); ++k)
        {
            const float half = reach->half[a] * 0.9f;   // on the surface they lie on, not in it
            at.Add(rel(reach->At(a, k, lies[a])), half);
            moved.Add(rel(reach->At(a, k, want[a])), half);
        }
}

bool VR::FingersGiveWay(int hnd, HandShape& hand, unsigned& stiff) const
{
    stiff = 0;
    std::lock_guard<std::mutex> lock(g_Lock);
    const Side& s = g_Side[hnd];
    if (!bmvr::g_FingerTouch || !s.reach || !Fresh(s.wantMs))
        return false;
    // A finger pointed at something and a fist hold against it, as before.
    constexpr float kFistFrom = 0.8f;
    if (s.want[1] < 0.3f && s.want[2] > 0.6f)
        stiff |= 2u;
    if (Fresh(s.poseMs))
        for (int f = 0; f < 5; ++f)
            if (s.want[f] >= kFistFrom && s.pose.side[f] >= kFistFrom)
                stiff |= 1u << f;
    // Prop in the other hand: its touch is tuned to a hand that does not give (StepHandAtHeldProp).
    if (m_HandTraceHeldProp)
        stiff = 31u;
    // HandShapeFromJoints: six boxes of the palm, then four per finger, its knuckle first. The knuckles stay.
    if (hand.n == 26 && stiff != 31u)
    {
        int n = 6;
        for (int f = 0; f < 5; ++f)
            for (int k = 0; k < ((stiff >> f & 1u) ? 4 : 1); ++k, ++n)
            {
                hand.at[n] = hand.at[6 + 4 * f + k];
                hand.half[n] = hand.half[6 + 4 * f + k];
            }
        hand.n = n;
    }
    return true;
}

Vector VR::SettleFingers(int hnd, const Vector& at, const Vector& f, const Vector& r, const Vector& u, unsigned stiff,
    const std::function<bool(const Vector&, const Vector&, const Vector&, const Vector&, CGameTrace&)>& trace, bool& touching)
{
    std::shared_ptr<const Reach> reach;
    float want[5], side[5];
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        const Side& s = g_Side[hnd];
        reach = s.reach;
        std::memcpy(want, s.want, sizeof(want));
        std::memcpy(side, Fresh(s.poseMs) ? s.pose.side : s.want, sizeof(side));
    }
    touching = false;
    if (!reach)
        return {};
    M34 m;
    for (int k = 0; k < 3; ++k)
    {
        m.m[k][0] = f[k];
        m.m[k][1] = -r[k];
        m.m[k][2] = u[k];
        m.m[k][3] = at[k];
    }
    const DWORD now = Now();
    Last& l = g_Last[hnd];
    // Held still: as it was (Alyx looks again every half second then).
    bool same = l.valid && !l.moving && l.reach == reach.get() && l.stiff == stiff && now - l.ms < kAgainMs;
    for (int k = 0; same && k < 5; ++k)
        same = std::fabs(want[k] - l.want[k]) < 0.005f;
    for (const V3& p : { reach->lo, reach->hi, V3{} })
        same = same && FingerFit::Len(m.Point(p) - l.at.Point(p)) < kStill;
    if (!same)
    {
        const auto vec = [](const V3& v) { return Vector(v.x, v.y, v.z); };
        l.moving = false;
        CGameTrace tr;
        const auto meets = [&](const V3& lo, const V3& hi) {
            const Vector c = vec((lo + hi) * 0.5f), e = vec((hi - lo) * 0.5f);
            return trace(c, c, e * -1.f, e, tr);
        };
        const auto sweep = [&](const V3& a, const V3& b, float half, Hit& h) {
            const Vector e(half, half, half);
            if (!trace(vec(a), vec(b), e * -1.f, e, tr))
                return false;
            h.inside = tr.startsolid;
            h.at = { tr.endpos.x, tr.endpos.y, tr.endpos.z };
            h.n = { tr.plane.normal.x, tr.plane.normal.y, tr.plane.normal.z };
            h.inside |= FingerFit::Len(h.n) < 0.5f;   // no surface to go by
            l.moving |= NpcTouch::Has(tr.m_pEnt);   // it never lies still
            // A light prop gives way before the fingers do.
            if (const float kg = PushablePropMass(tr.m_pEnt); kg >= 0.f)
            {
                l.moving = true;
                h.fold = std::clamp(0.15f + (kg - 2.f) * (kFoldMost - 0.15f) / 18.f, 0.15f, kFoldMost);
            }
            return true;
        };
        // One look round the hand first.
        V3 lo{ 1e9f, 1e9f, 1e9f }, hi{ -1e9f, -1e9f, -1e9f };
        for (int i = 0; i < 8; ++i)
        {
            const V3 p = m.Point({ i & 1 ? reach->hi.x : reach->lo.x, i & 2 ? reach->hi.y : reach->lo.y, i & 4 ? reach->hi.z : reach->lo.z });
            lo = { std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z) };
            hi = { std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z) };
        }
        Pose pose;
        if (meets(lo, hi))
            pose = Settle(*reach, want, side, stiff, m, sweep, meets);
        else
        {
            std::memcpy(pose.curl, want, sizeof(want));
            std::memcpy(pose.side, want, sizeof(want));
        }
        l.valid = true;
        l.ms = now;
        l.reach = reach.get();
        l.at = m;
        std::memcpy(l.want, want, sizeof(want));
        l.stiff = stiff;
        l.pose = pose;
    }
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        Side& s = g_Side[hnd];
        s.pose = l.pose;
        s.poseMs = now;
    }
    for (int k = 0; k < 5; ++k)
        touching |= (l.pose.touch >> k & 1u) && std::fabs(l.pose.curl[k] - want[k]) > 0.05f;
    if (stiff == 31u)
        return {};
    const float len = FingerFit::Len(l.pose.push);
    const V3 push = l.pose.push * (len > kMaxPush ? kMaxPush / len : 1.f);
    return Vector(push.x, push.y, push.z);
}
