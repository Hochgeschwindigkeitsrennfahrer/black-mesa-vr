// Windows and glass panes broken by a hard blow with the held gun or a bare hand (row "Smash vents and glass", user
// 2026-12-28), as vent covers and fire-box glass are (vr_valves.cpp). It has to be meant: what counts is the hand's own
// speed straight into the glass, in tracking space, so walking, turning with the stick or a swing along the window never
// break it, and the gun or hand has to go through the pane in that same movement, from the side the head is on. The damage
// is the crowbar's kind (PropSmash::BreakWindow): a hole where it hits. What is left in a broken window takes no force: a
// pane falls out when the hand, gun or crowbar touches it, at any speed and from either side.
// CreateMove, main thread: the server's entities are read and hit directly.
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "vr_engine_offhand.h"
#include "vr_prop_smash.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

namespace
{
    constexpr double kScanSec = 1.0;
    constexpr double kSpanSec = 0.03;     // speed over at least this much time
    constexpr double kKeepSec = 0.15;     // the best speed this long ago still counts: the hand slows down as it lands
    constexpr double kAgainSec = 0.25;    // one hand's next blow
    constexpr float kNearHu = 120.f;      // glass this near the hand is looked at
    constexpr double kNearSec = 0.2;      // ... picked this often from the map's, with room for the way until then
    constexpr float kNearRoomHu = 100.f;
    constexpr float kJumpHu = 40.f;       // further in one step: tracking came back, no movement
    constexpr float kSoftShare = 0.4f;    // slower than this share of what is needed: no blow at all, not looked at

    constexpr unsigned int kMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE;

    struct Sample { double t; Vector p; };
    struct Hand
    {
        Sample s[16]{};
        int n = 0;
        double lastBlow = 0.0;
    };

    struct Point { Vector at; float r; };

    class OnlyThis : public CTraceFilter
    {
    public:
        explicit OnlyThis(const void* ent) : CTraceFilter(nullptr, 0), m_Ent(ent) {}
        bool ShouldHitEntity(IHandleEntity* ent, int) override { return ent == m_Ent; }

    private:
        const void* m_Ent;
    };

    // From a to b through the flat pane, from the eye's side of it: where, and the direction into it.
    bool ThroughPane(const PropSmash::Pane& p, const Vector& eye, const Vector& a, const Vector& b, Vector& at, Vector& into)
    {
        int thin = 0;
        for (int k = 1; k < 3; ++k)
            if (p.half[k] < p.half[thin])
                thin = k;
        const float side = (eye - p.centre).Dot(p.axis[thin]);
        if (fabsf(side) < 0.5f)
            return false;
        into = p.axis[thin] * (side > 0.f ? -1.f : 1.f);
        const float da = (a - p.centre).Dot(into), db = (b - p.centre).Dot(into);
        if (!(da < 0.f && db >= 0.f))
            return false;
        at = a + (b - a) * (da / (da - db));
        for (int k = 0; k < 3; ++k)
            if (k != thin && fabsf((at - p.centre).Dot(p.axis[k])) > p.half[k])
                return false;
        return true;
    }

    bool GlassTexture(const CGameTrace& tr)
    {
        char name[128]{};
        BMVR_TRY
        {
            for (int i = 0; tr.surface.name && i < 127 && tr.surface.name[i]; ++i)
                name[i] = static_cast<char>(tolower(static_cast<unsigned char>(tr.surface.name[i])));
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { name[0] = 0; }
        return std::strstr(name, "glass") || std::strstr(name, "window");
    }

    // The same for an angled one (a box round a bent window): the game's own trace, on glass only.
    bool ThroughShape(Game* game, const PropSmash::Pane& p, const Vector& eye, const Vector& a, const Vector& b, Vector& at, Vector& into)
    {
        const void* ent = game->GetClientEntity(p.index);
        if (!ent || !game->m_EngineTrace)
            return false;
        OnlyThis filter(ent);
        Ray_t ray;
        ray.Init(a, b);
        CGameTrace tr{};
        tr.fraction = 1.f;
        game->m_EngineTrace->TraceRay(ray, kMask, &filter, &tr);
        if (tr.startsolid || !(tr.fraction < 1.f) || tr.m_pEnt != ent || (eye - tr.endpos).Dot(tr.plane.normal) <= 0.f)
            return false;
        if (!GlassTexture(tr))
        {
            // Its back may have no texture (the mapper left out what is hardly seen): then the front says what it is.
            constexpr float kThroughHu = 8.f;
            const Vector in = tr.plane.normal * -1.f;
            Ray_t back;
            back.Init(tr.endpos + in * kThroughHu, tr.endpos);
            CGameTrace front{};
            front.fraction = 1.f;
            game->m_EngineTrace->TraceRay(back, kMask, &filter, &front);
            if (front.startsolid || !(front.fraction < 1.f) || front.m_pEnt != ent || !GlassTexture(front))
                return false;
        }
        at = tr.endpos;
        into = tr.plane.normal * -1.f;
        return true;
    }

    // What moves from a to b touches the flat pane's plane inside the window, r around it: where.
    bool Touches(const PropSmash::Pane& p, const Vector& a, const Vector& b, float r, Vector& at)
    {
        int thin = 0;
        for (int k = 1; k < 3; ++k)
            if (p.half[k] < p.half[thin])
                thin = k;
        const float da = (a - p.centre).Dot(p.axis[thin]), db = (b - p.centre).Dot(p.axis[thin]);
        if (fabsf(db) <= p.half[thin] + r)
            at = b - p.axis[thin] * db;
        else if (da * db < 0.f)
            at = a + (b - a) * (da / (da - db));
        else
            return false;
        for (int k = 0; k < 3; ++k)
            if (k != thin && fabsf((at - p.centre).Dot(p.axis[k])) > p.half[k])
                return false;
        return true;
    }

    bool Near(const PropSmash::Pane& p, const Vector& at, float range)
    {
        float sq = 0.f;
        for (int k = 0; k < 3; ++k)
        {
            const float out = (std::max)(0.f, fabsf((at - p.centre).Dot(p.axis[k])) - p.half[k]);
            sq += out * out;
        }
        return sq < range * range;
    }
}

void VR::GlassSmashStep(void* player)
{
    static std::vector<int> s_glass;   // this map's windows and panes
    static std::vector<int> s_near;    // those round the player
    static double s_scanT = 0.0, s_nearT = 0.0;
    static size_t s_logged = ~size_t{ 0 };
    static Hand s_hand[2];
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    // Row on "Crowbar only": the crowbar still clears what is left in a broken window.
    const bool crowbarOut = IsCrowbarEquipped();
    if (!m_Game || !player || !(bmvr::SmashOn() || crowbarOut))
    {
        s_glass.clear();
        s_near.clear();
        s_scanT = s_nearT = 0.0;
        s_hand[0].n = s_hand[1].n = 0;
        return;
    }
    if (now - s_scanT > kScanSec)
    {
        s_scanT = now;
        s_glass.clear();
        int windows = 0;
        for (int i = 1; i < kMaxEdicts; ++i)
            if (PropSmash::Pane p; PropSmash::ReadPane(m_Game, i, p))
            {
                s_glass.push_back(i);
                windows += p.window ? 1 : 0;
            }
        if (s_glass.size() != s_logged)
        {
            s_logged = s_glass.size();
            static int s_logs = 0;
            if (s_logs++ < 60)
                Game::logMsg("Glass smash: %d window(s), %d other glass pane(s) on this map", windows, static_cast<int>(s_glass.size()) - windows);
        }
    }

    bool valid[2]{};
    Vector pos[2]{};
    QAngle ang[2]{};
    TrackedHands(valid, pos, ang);
    const float ucm = (m_VRScale > 1.f ? m_VRScale : 39.37f) * 0.01f;   // units per cm
    const Vector body = BodyOrigin();
    const int gunHand = bmvr::g_LeftHanded ? 0 : 1;
    if (now - s_nearT > kNearSec)
    {
        s_nearT = now;
        s_near.clear();
        for (int i : s_glass)
            if (PropSmash::Pane p; PropSmash::ReadPane(m_Game, i, p) && Near(p, body, kNearHu + kNearRoomHu))
                s_near.push_back(i);
    }
    const bool blocked = s_near.empty() || IsMenuUp() || m_WeaponMenuOpen;
    // The crowbar in both hands or the off hand: with the hand its parts are measured from (UpdateFreeBarWallBlock).
    int freeBarHand = -1;
    if (FreeBarActive())
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        if (m_FreeBar.held[m_FreeBar.lead])
            freeBarHand = m_FreeBar.lead;
    }
    for (int h = 0; h < 2; ++h)
    {
        Hand& hand = s_hand[h];
        if (!valid[h] || (hand.n && (pos[h] - hand.s[hand.n - 1].p).Length() > kJumpHu))
            hand.n = 0;
        if (!valid[h])
            continue;
        if (hand.n == 16)
        {
            std::memmove(hand.s, hand.s + 1, sizeof(Sample) * 15);
            hand.n = 15;
        }
        hand.s[hand.n++] = Sample{ now, pos[h] };
        const bool gun = FreeBarActive() ? h == freeBarHand : h == gunHand && GunInHand();
        const bool crowbar = gun && crowbarOut;
        if (blocked || hand.n < 3 || !(bmvr::SmashOn() || crowbar))
            continue;
        const Vector ctrl = ControllerTrackingToWorld(body, pos[h]);
        const Vector step = ctrl - ControllerTrackingToWorld(body, hand.s[hand.n - 2].p);
        const float stepLen = step.Length();

        // What hits or touches: the gun's or crowbar's parts (the hand too) as the wall check built them, or the hand's
        // joints. Whole glass the crowbar breaks with its own swing (vr_crowbar.cpp); here it only touches broken windows.
        std::vector<Point> points;
        if (gun)
        {
            GunSmashParts parts;
            {
                std::lock_guard<std::mutex> lock(m_GunSmashLock);
                parts = m_GunSmashParts;
            }
            if (GetTickCount64() - parts.ms <= 150)
                for (int i = 0; i < parts.shape.n; ++i)
                    for (int k = 0; k <= 4; ++k)
                        points.push_back(Point{ ctrl + parts.shape.a[i] + (parts.shape.b[i] - parts.shape.a[i]) * (k * 0.25f), parts.shape.half[i] });
        }
        if (points.empty())
        {
            Vector f, r, u;
            QAngle::AngleVectors(ang[h], &f, &r, &u);
            float rel[EngineOffHand::kJoints][12];
            int anchor = -1;
            if (EngineOffHand::Read((h == 0) != bmvr::g_LeftHanded ? 0 : 1, rel, 250, &anchor) && anchor == EngineOffHand::kController)
                for (const auto& j : rel)
                    if (const Vector l(j[3], j[7], j[11]); std::isfinite(l.x + l.y + l.z) && l.Length() < 15.f)
                        points.push_back(Point{ ctrl + f * l.x + r * l.y + u * l.z, 0.8f });
            if (points.empty())
                for (float ahead : { 0.f, 3.f })
                    points.push_back(Point{ ctrl + f * ahead, 1.5f });
        }

        // A broken window: every pane touched falls out, pushed the way the hand goes.
        int fell = 0, from = 0;
        for (int index : s_near)
        {
            PropSmash::Pane p;
            if (!PropSmash::ReadPane(m_Game, index, p) || !p.window || !p.broken || !Near(p, ctrl, kNearHu))
                continue;
            const float secs = static_cast<float>(now - hand.s[hand.n - 2].t);
            Vector push = secs > 0.001f ? step * (1.f / secs) : Vector(0.f, 0.f, 0.f);
            if (const float l = push.Length(); l > 300.f)
                push = push * (300.f / l);
            for (const Point& pt : points)
                if (Vector at{}; Touches(p, pt.at - step, pt.at, pt.r, at) && PropSmash::DropPane(m_Game, index, at, push))
                {
                    ++fell;
                    from = index;
                }
        }
        if (fell)
        {
            Buzz(gun ? bmvr::haptics::Ev::GunKnock : bmvr::haptics::Ev::HandKnock,
                h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand, 0.4f);
            static int s_touchLogs = 0;
            if (s_touchLogs++ < 100)
                Game::logMsg("Glass smash: %s touches broken window %d: %d pane(s) fall out", crowbar ? "crowbar" : gun ? "gun" : "hand", from, fell);
        }

        if (stepLen < 0.01f || now - hand.lastBlow < kAgainSec || (gun ? crowbar : (!bmvr::SmashByHand() || HandTaken(h))))
            continue;
        // The hand's speeds of the last moments, in the world's directions (cm/s). All from this moment's body and
        // head: only the hand's own movement is in them.
        Vector v[16]{};
        int steps = 0;
        float fastest = 0.f;
        for (int i = hand.n - 1; i > 0 && now - hand.s[i].t < kKeepSec; --i)
        {
            int o = i - 1;
            while (o > 0 && hand.s[i].t - hand.s[o].t < kSpanSec)
                --o;
            const double span = hand.s[i].t - hand.s[o].t;
            if (span < 0.005 || span > 0.25)
                continue;
            v[steps] = (ControllerTrackingToWorld(body, hand.s[i].p) - ControllerTrackingToWorld(body, hand.s[o].p))
                * (1.f / (static_cast<float>(span) * ucm));
            fastest = (std::max)(fastest, v[steps++].Length());
        }
        const float need = gun ? bmvr::g_SmashWindowGunCmS : bmvr::g_SmashWindowHandCmS;
        if (fastest < need * kSoftShare)
            continue;

        const Vector eye = GetViewOrigin(body), ahead = step * (1.f / stepLen);
        bool hit = false;
        for (size_t n = 0; n < s_near.size() && !hit; ++n)
        {
            PropSmash::Pane p;
            if (!PropSmash::ReadPane(m_Game, s_near[n], p) || p.broken || !Near(p, ctrl, kNearHu))
                continue;
            Vector at{}, into{};
            float speed = 0.f;
            for (const Point& pt : points)
            {
                const Vector a = pt.at - step, b = pt.at + ahead * pt.r;
                if (!(p.thick ? ThroughShape(m_Game, p, eye, a, b, at, into) : ThroughPane(p, eye, a, b, at, into)))
                    continue;
                hit = true;
                break;
            }
            if (!hit)
                continue;
            for (int i = 0; i < steps; ++i)
                speed = (std::max)(speed, v[i].Dot(into));
            const char* const what = p.window ? "window" : "glass pane";
            if (speed < need)
            {
                static int s_soft = 0;
                if (speed > need * kSoftShare && s_soft++ < 60)
                    Game::logMsg("Glass smash: %s on %s %d at %.0f cm/s into it, needs %.0f: whole", gun ? "gun" : "hand", what, p.index, speed, need);
                hand.lastBlow = now;
                break;
            }
            hand.lastBlow = now;
            void* const ent = m_Game->ServerEntityByIndex(p.index);
            const int answer = p.window ? (PropSmash::BreakWindow(ent, player, at, into) ? 1 : 0) : PropSmash::Knock(ent, player, at, into);
            PropSmash::Pane after;
            const bool there = PropSmash::ReadPane(m_Game, p.index, after);
            Buzz(gun ? bmvr::haptics::Ev::GunKnock : bmvr::haptics::Ev::HandKnock,
                h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
            static int s_logs = 0;
            if (s_logs++ < 200)
            {
                if (p.window)
                    Game::logMsg("Glass smash: %s hit window %d at (%.0f,%.0f,%.0f), %.0f cm/s into it (needs %.0f): %s, %d -> %d pane(s) out (%d)",
                        gun ? "gun" : "hand", p.index, at.x, at.y, at.z, speed, need,
                        !there ? "gone" : after.broken ? "broken" : "still whole", p.gone, there ? after.gone : -1, answer);
                else
                    Game::logMsg("Glass smash: %s hit glass pane %d at (%.0f,%.0f,%.0f), %.0f cm/s into it (needs %.0f): health %d -> %s (%d)",
                        gun ? "gun" : "hand", p.index, at.x, at.y, at.z, speed, need, p.health,
                        there ? std::to_string(after.health).c_str() : "broken", answer);
            }
        }
    }
}
