// Where the player looked for a grenade throw, against where the grenade went (user 2026-12-28). A log only: the throw is
// not touched. It is to show whether eye tracking could help a throw along: is the look on the target, how far off are the
// throws, what would have put them right. Without a live eye tracker nothing here logs anything.
//
// A window two floors up is the case in mind: the look goes through it to the ceiling behind, so the miss is given as an
// angle from the eye between the look and the first impact, not only as a distance.
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "openxr_helper_bridge.h"
#include "openxr_bridge_protocol.h"
#include "server_datamap.h"
#include <algorithm>
#include <chrono>
#include <cmath>

namespace
{
    using namespace ServerDataMap;

    constexpr double kLookSec = 0.5;          // the look: this long up to the release
    constexpr float kSameSpotDeg = 2.f;       // looks this near each other are one spot
    constexpr double kFlightSec = 4.0;        // followed at most this long
    constexpr double kStepSec = 0.06;         // one stretch of the path: four server ticks, one more or less is no stop
    constexpr float kBounceDeg = 25.f;        // the path bends more than gravity does: it hit something
    constexpr float kBounceSpeed = 0.45f;     // ... or only this much of its speed is left at once
    constexpr float kRadDeg = 57.29578f;

    struct Look
    {
        double t = 0.0;
        Vector eye{}, dir{};
    };
    Look g_Looks[256];
    int g_Next = 0;

    struct Flight
    {
        bool on = false;
        int number = 0, index = 0;
        void* ent = nullptr;
        double start = 0.0, lastT = 0.0;
        Vector eye{}, dir{}, target{};        // the look
        bool hasTarget = false;
        Vector from{}, vel{};                 // the throw
        Vector last{}, lastVel{};
        float gravity = 600.f;
        int steps = 0;
    };
    Flight g_Flight;

    double NowSec()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();   // as ThrowNowSec
    }

    float AngleDeg(const Vector& a, const Vector& b)
    {
        const float l = a.Length() * b.Length();
        return l > 1e-6f ? std::acos(std::clamp(a.Dot(b) / l, -1.f, 1.f)) * kRadDeg : 0.f;
    }
    float YawDeg(const Vector& v) { return std::atan2(v.y, v.x) * kRadDeg; }
    float UpDeg(const Vector& v) { return std::atan2(v.z, std::sqrt(v.x * v.x + v.y * v.y)) * kRadDeg; }
    float Turn(float deg) { return std::remainder(deg, 360.f); }

    bool OriginOf(void* ent, Vector& out)
    {
        const void* map = DataMapOf(ent);
        return map && ReadAt(ent, FindField(map, "m_vecAbsOrigin", kFieldPositionVector), out) && std::isfinite(out.x);
    }

    void Finish(const Flight& f, const Vector& hit, double t, const char* how)
    {
        const Vector seen = hit - f.eye;
        const Vector way = hit - f.from;
        const float flat = std::sqrt(way.x * way.x + way.y * way.y), out = std::sqrt(f.vel.x * f.vel.x + f.vel.y * f.vel.y);
        const float s = static_cast<float>(t);
        // From this flight itself: what pulled it down, and how much of its speed over ground it kept.
        // Too short to tell: the game's gravity.
        const float g = s > 0.3f ? 2.f * (f.vel.z * s - way.z) / (s * s) : f.gravity;
        Game::logMsg("Throw look #%d: %s after %.2f s at (%.0f,%.0f,%.0f), seen %+.1f deg right, %+.1f deg up of the look | pull %.0f u/s2, "
            "ground speed kept %.2f", f.number, how, s, hit.x, hit.y, hit.z, Turn(YawDeg(f.dir) - YawDeg(seen)), UpDeg(seen) - UpDeg(f.dir),
            g, out > 1.f && s > 0.f ? flat / (out * s) : 0.f);
        if (!f.hasTarget || out < 1.f)
            return;
        // The same arc (its angle up) through the point looked at: how much faster or slower, and turned how far.
        const Vector to = f.target - f.from;
        const float far_ = std::sqrt(to.x * to.x + to.y * to.y), tanUp = f.vel.z / out, drop = far_ * tanUp - to.z;
        const float turn = Turn(YawDeg(f.vel) - YawDeg(to));   // + = the throw has to go further right
        const float miss = (hit - f.target).Length() * 0.0254f;
        if (g > 50.f && drop > 1.f)
            Game::logMsg("Throw look #%d: %.1f m from the point looked at; the same arc needs speed x%.2f, %+.1f deg to the right",
                f.number, miss, std::sqrt(g * far_ * far_ / (2.f * drop)) / out, turn);
        else
            Game::logMsg("Throw look #%d: %.1f m from the point looked at; no speed takes this arc there (thrown %.0f deg up, the point is %.0f deg up), "
                "%+.1f deg to the right", f.number, miss, UpDeg(f.vel), UpDeg(to), turn);
    }
}

// Every frame, with the hand's sample.
void VR::SampleThrowLook(const Vector& body)
{
    const double now = NowSec();
    L4D2VROpenXrEyeGazeDesc gaze{};
    if (L4D2VR_ReadOpenXrEyeGaze(gaze) && gaze.valid && gaze.tracked && gaze.focused && GetTickCount64() - gaze.publishTickMs <= 150)
    {
        Vector fw, rt, up;
        GetViewBasis(&fw, &rt, &up);
        Look& l = g_Looks[g_Next];
        l.t = now;
        l.eye = GetViewOrigin(body);
        l.dir = fw * -gaze.dir[2] + rt * gaze.dir[0] + up * gaze.dir[1];
        if (VectorNormalize(l.dir) > 0.01f)
            g_Next = (g_Next + 1) % 256;
        else
            l.t = 0.0;
    }

    Flight& f = g_Flight;
    if (!f.on)
        return;
    Vector at{};
    if (m_Game->ServerEntityByIndex(f.index) != f.ent || !OriginOf(f.ent, at))
    {
        f.on = false;
        Finish(f, f.last, f.lastT - f.start, "gone");
        return;
    }
    const double dt = now - f.lastT;
    if (dt < kStepSec)
        return;
    if ((at - f.last).LengthSqr() < 0.01f)
    {
        if (dt > 0.3)   // lies still (or the game is paused: then the times say nothing)
        {
            f.on = false;
            Finish(f, f.last, f.lastT - f.start, "still");
        }
        return;
    }
    const Vector v = (at - f.last) * static_cast<float>(1.0 / dt);
    // What the last stretch and gravity make of this one. The first stretch starts between two ticks: no measure.
    const Vector due = f.lastVel - Vector(0.f, 0.f, f.gravity * static_cast<float>(dt));
    if (f.steps > 1 && (AngleDeg(v, due) > kBounceDeg || v.Length() < due.Length() * kBounceSpeed))
    {
        f.on = false;
        Finish(f, f.last, f.lastT - f.start, "hit");
        return;
    }
    ++f.steps;
    f.lastVel = v;
    f.last = at;
    f.lastT = now;
    if (now - f.start > kFlightSec)
    {
        f.on = false;
        Finish(f, at, now - f.start, "still flying");
    }
}

// A grenade left the hand (hooks.cpp, dGrenadeCreate).
void VR::NoteThrowLook(void* grenade, const Vector& from, const Vector& vel, int number)
{
    double release = 0.0;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        release = m_ThrowReleaseT;
    }
    const double now = NowSec();
    if (release <= 0.0 || now - release > 1.0)
        release = now;
    const Look* look[256];
    int n = 0;
    for (const Look& l : g_Looks)
        if (l.t > 0.0 && l.t <= release && l.t >= release - kLookSec)
            look[n++] = &l;
    if (n < 5)
        return;   // no eye tracking, or the eyes were not seen
    // The spot looked at longest: the eyes often leave it before the hand opens.
    const float same = std::cos(kSameSpotDeg / kRadDeg);
    int best = 0, most = 0;
    const Look* newest = look[0];
    for (int i = 0; i < n; ++i)
    {
        int c = 0;
        for (int k = 0; k < n; ++k)
            c += look[i]->dir.Dot(look[k]->dir) >= same ? 1 : 0;
        if (c > most)
        {
            most = c;
            best = i;
        }
        if (look[i]->t > newest->t)
            newest = look[i];
    }
    Flight f;
    f.number = number;
    f.eye = newest->eye;
    double lastOn = 0.0;
    for (int k = 0; k < n; ++k)
        if (look[best]->dir.Dot(look[k]->dir) >= same)
        {
            f.dir += look[k]->dir;
            lastOn = std::max(lastOn, look[k]->t);
        }
    VectorNormalize(f.dir);
    if (m_Game->m_EngineTrace && m_Game->m_EngineClient)
    {
        CTraceFilterSkipSelf filter(reinterpret_cast<IHandleEntity*>(m_Game->GetClientEntity(m_Game->m_EngineClient->GetLocalPlayer())), 0);
        CGameTrace tr{};
        tr.fraction = 1.f;
        Ray_t ray;
        ray.Init(f.eye, f.eye + f.dir * 8192.f);
        m_Game->m_EngineTrace->TraceRay(ray, MASK_SHOT, &filter, &tr);
        f.hasTarget = tr.fraction < 1.f && !tr.startsolid;
        f.target = f.eye + f.dir * (8192.f * tr.fraction);
    }
    Game::logMsg("Throw look #%d: %d looks in the last %.1f s, %d%% on one spot, left it %.0f ms before the release, %.1f deg off it then | "
        "eye (%.0f,%.0f,%.0f) look %.1f deg up, point (%.0f,%.0f,%.0f) %.1f m%s | thrown from (%.0f,%.0f,%.0f) at (%.0f,%.0f,%.0f)",
        number, n, kLookSec, most * 100 / n, (release - lastOn) * 1000.0, AngleDeg(newest->dir, f.dir), f.eye.x, f.eye.y, f.eye.z, UpDeg(f.dir),
        f.target.x, f.target.y, f.target.z, (f.target - f.eye).Length() * 0.0254f, f.hasTarget ? "" : " (nothing there)",
        from.x, from.y, from.z, vel.x, vel.y, vel.z);
    for (int e = 1; grenade && e < 2048 && !f.index; ++e)
        if (m_Game->ServerEntityByIndex(e) == grenade)
            f.index = e;
    if (!f.index)
        return;
    f.ent = grenade;
    f.from = f.last = from;
    f.vel = vel;
    m_Game->GetConVarFloat("sv_gravity", f.gravity);
    f.start = f.lastT = now;
    f.on = true;
    g_Flight = f;   // a second one in the air: the newest is followed
}
