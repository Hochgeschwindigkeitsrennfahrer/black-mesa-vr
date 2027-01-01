// Mirror cameras: a ride seen through a camera that copies the player's eyes.
//
// Hazard Course hc_t0a0 (first tram ride): the player stands in a fixed,
// hidden copy of the tram. A point_viewcontrol on the moving tram is their
// view, and a logic_measure_movement (MeasureType 1 = eyes) places it every
// tick at real tram x copy tram^-1 x player's eyes. Those eye angles are the
// usercmd's, in VR the gun aim, so followed as a cutscene camera the view
// turned with the hand (and with the head on top).
//
// Here the view stays the normal head view at the camera's position. The turn
// between the two trams goes into the turn offset, as on trains that turn the
// player (FollowRideYaw), so eyes, hands and sound agree; hooks.cpp takes it
// out of the usercmd again, where the player's body stands in the copy.
#include "bmvr_prof.h"
#include "vr.h"
#include "game.h"
#include "offsets.h"
#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "bmvr_entity_lump.h"
#include "server_datamap.h"
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
#include <windows.h>

using namespace ServerDataMap;

namespace
{
    struct Mirror
    {
        std::string camera;      // Target
        std::string moving;      // TargetReference (the real tram)
        std::string fixed;       // MeasureReference (the copy)
    };
    std::vector<Mirror> g_Mirrors;

    // The entities of the mirror camera in use, found by name once per view entity.
    struct Resolved
    {
        unsigned int viewHandle = 0;
        void* camera = nullptr;
        void* moving = nullptr;
        void* fixed = nullptr;
        int movingIndex = 0;
        int fixedIndex = 0;
        ULONGLONG nextTryMs = 0;
    } g_Found;

    bool NameIs(void* ent, const std::string& name)
    {
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const char* n = nullptr;
        if (!map || !ReadAt(ent, FindField(map, "m_iName", kFieldString), n) || !n)
            return false;
        bool same = false;
        BMVR_TRY { same = _stricmp(n, name.c_str()) == 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) { same = false; }
        return same;
    }

    bool ReadPose(void* ent, Vector& origin, QAngle& angles)
    {
        const void* map = ent ? DataMapOf(ent) : nullptr;
        return map && ReadAt(ent, FindField(map, "m_vecAbsOrigin", kFieldPositionVector), origin)
            && ReadAt(ent, FindField(map, "m_angAbsRotation", kFieldVector), angles)
            && std::isfinite(origin.z) && std::isfinite(angles.x) && std::isfinite(angles.y) && std::isfinite(angles.z);
    }

    float Wrap(float a) { return a - 360.f * floorf((a + 180.f) / 360.f); }

    bool Resolve(Game* game, unsigned int viewHandle)
    {
        const int viewIndex = static_cast<int>(viewHandle & Offsets::kEHandleEntryMask);
        void* camera = game->ServerEntityByIndex(viewIndex);
        if (g_Found.viewHandle == viewHandle && camera && g_Found.camera == camera)
        {
            if (g_Found.moving && g_Found.fixed
                && game->ServerEntityByIndex(g_Found.movingIndex) == g_Found.moving
                && game->ServerEntityByIndex(g_Found.fixedIndex) == g_Found.fixed)
                return true;
            if (GetTickCount64() < g_Found.nextTryMs)
                return false;
        }
        g_Found = Resolved{};
        g_Found.viewHandle = viewHandle;
        g_Found.camera = camera;
        g_Found.nextTryMs = GetTickCount64() + 1000;
        for (const Mirror& m : g_Mirrors)
        {
            if (!NameIs(camera, m.camera))
                continue;
            for (int i = 1; i < kMaxEdicts && !(g_Found.moving && g_Found.fixed); ++i)
            {
                void* ent = game->ServerEntityByIndex(i);
                if (!ent)
                    continue;
                if (!g_Found.moving && NameIs(ent, m.moving))
                {
                    g_Found.moving = ent;
                    g_Found.movingIndex = i;
                }
                if (!g_Found.fixed && NameIs(ent, m.fixed))
                {
                    g_Found.fixed = ent;
                    g_Found.fixedIndex = i;
                }
            }
            Game::logMsg("Mirror camera %s: moving %s %s, fixed %s %s", m.camera.c_str(),
                m.moving.c_str(), g_Found.moving ? "found" : "MISSING", m.fixed.c_str(), g_Found.fixed ? "found" : "MISSING");
            return g_Found.moving && g_Found.fixed;
        }
        return false;
    }
}

void VR::ScanMapForMirrorCameras(const std::string& lump)
{
    g_Mirrors.clear();
    g_Found = Resolved{};
    bmvr::entlump::ForEachEntity(lump.data(), lump.size(), [&](const bmvr::entlump::Key* keys, int count) {
        std::string cls, target, targetRef, measureTarget, measureRef, type;
        for (int i = 0; i < count; ++i)
        {
            const bmvr::entlump::Key& k = keys[i];
            if (bmvr::entlump::KeyIs(k, "classname")) cls = Value(k);
            else if (bmvr::entlump::KeyIs(k, "target")) target = Value(k);
            else if (bmvr::entlump::KeyIs(k, "targetreference")) targetRef = Value(k);
            else if (bmvr::entlump::KeyIs(k, "measuretarget")) measureTarget = Value(k);
            else if (bmvr::entlump::KeyIs(k, "measurereference")) measureRef = Value(k);
            else if (bmvr::entlump::KeyIs(k, "measuretype")) type = Value(k);
        }
        if (cls != "logic_measure_movement" || type != "1" || _stricmp(measureTarget.c_str(), "!player") != 0
            || target.empty() || targetRef.empty() || measureRef.empty())
            return;
        Game::logMsg("Mirror camera listed: %s copies the player's eyes from %s to %s",
            target.c_str(), measureRef.c_str(), targetRef.c_str());
        g_Mirrors.push_back(Mirror{ target, targetRef, measureRef });
    });
}

// Once per usercmd, before the load yaw sync.
void VR::UpdateMirrorCamera()
{
    BMVR_PROF("vr UpdateMirrorCamera");
    unsigned int view = 0;
    Vector movingPos, fixedPos;
    QAngle movingAng, fixedAng;
    const bool on = !g_Mirrors.empty() && bmvr::g_FollowScriptedCamera && m_Game
        && m_Game->ReadLocalPlayerViewEntity(view) && view != 0
        && Resolve(m_Game, view)
        && ReadPose(g_Found.moving, movingPos, movingAng) && ReadPose(g_Found.fixed, fixedPos, fixedAng);
    if (!on)
    {
        // The view keeps its heading. The map puts the player into the real
        // tram once it stands as the copy does, so nothing is left to undo.
        if (m_MirrorCamActive)
            Game::logMsg("Mirror camera off: turn between the trams %.1f", m_MirrorCamYaw);
        m_MirrorCamActive = false;
        m_MirrorCamYaw = 0.f;
        m_MirrorCamDz = 0.f;
        return;
    }
    // Heading of moving x fixed^-1: where the copy's forward went.
    Vector mf, mr, mu, ff, fr, fu;
    QAngle::AngleVectors(movingAng, &mf, &mr, &mu);
    QAngle::AngleVectors(fixedAng, &ff, &fr, &fu);
    constexpr float kDeg = 180.f / 3.14159265f;
    const float yaw = Wrap((atan2f(mf.y, mf.x) - atan2f(ff.y, ff.x)) * kDeg);
    const float delta = Wrap(yaw - m_MirrorCamYaw);
    const bool start = !m_MirrorCamActive;
    m_MirrorCamActive = true;
    m_MirrorCamYaw = yaw;
    m_MirrorCamDz = movingPos.z - fixedPos.z;
    if (start || fabsf(delta) > 10.f)
    {
        float offset = m_RotationOffsetY.load(std::memory_order_acquire) + delta;
        offset -= 360.f * floorf(offset / 360.f);
        m_RotationOffsetY.store(offset, std::memory_order_release);
        Game::logMsg("Mirror camera %s: turn between the trams %.1f, turn offset -> %.1f", start ? "on" : "jumped", yaw, offset);
    }
    else if (bmvr::g_FollowRideYaw && delta != 0.f)
    {
        // Smoothed per frame like any other ride (DrainRideYaw).
        float p = m_RideYawPending.load(std::memory_order_acquire);
        while (!m_RideYawPending.compare_exchange_weak(p, p + delta, std::memory_order_acq_rel))
        {
        }
    }
}
