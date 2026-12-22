// Physical tram lever (vr_tram.h). Facts from the model and the game's code
// (stable 26768221, 2026-12-22):
// - The T bar is bone Bone02 of oar_awesome_tram.mdl, turned by the pose
//   parameter "turn_lever" (index 1, -100..100). Offline poses (mdl_anim.py),
//   prop space: pivot (8.64, -73.6, 63.11), axis +x; bar centre at rest
//   (8.64, -69.87, 72.6), at +100 (8.64, -74.43, 73.11), at -100
//   (8.64, -66.17, 69.93): 26 deg each way, + = toward the tram's front.
// - The client poses it from the tram's actual speed, so it trails the hand
//   by the whole acceleration (4 s on most trams).
// - Flat play steps the speed 33 / 66 / 100 % forward and 33 % back
//   (CFuncTrackTrain::Use, SetSpeed with acceleration when m_eVelocityType is
//   1), and notes the player as the driver: the tram stops when its driver is
//   left behind. The lever sets any speed in that range the same way, through
//   the tram's own SetSpeedDirAccel / SetSpeedDir input.
// - Changing direction moves the tram's track pointer at once, so forward to
//   back goes through a standstill (as it has to in flat play).
#include "vr_tram.h"
#include "game.h"
#include "offsets.h"
#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace
{
    using namespace ServerDataMap;

    const Vector kPivot(8.64f, -73.60f, 63.11f);
    constexpr float kArm = 10.2f;            // pivot to the bar's centre
    constexpr float kRestDeg = 21.5f;        // the arm at rest, back from straight up
    constexpr float kThrowDeg = 26.f;        // each way
    constexpr float kDead = 0.12f;           // this near the middle = neutral
    constexpr float kReverse = 0.33f;        // full back = this share of the top speed (flat play's)
    constexpr float kNearHu = 192.f;
    constexpr int kSfNoControl = 2, kSfForwardOnly = 4;   // SF_TRACKTRAIN_*
    constexpr int kPoseParam = 1;            // "turn_lever"
    constexpr int kHandleEntityMask = 0x1FFF;

    struct Tram { int prop = 0, train = 0; };

    std::recursive_mutex g_Lock;
    // Server side, from ServerTick.
    std::vector<Tram> g_Trams;
    Tram g_Near;                   // the tram in reach (0 = none)
    float g_Set = 0.f;             // speed the tram is told to go, share of its top speed (signed)
    bool g_Stuck = false, g_ForwardOnly = false;
    bool g_TakenOver = false;
    // Client side, from Frame.
    bool g_On = false;
    bool g_Held[2] = { false, false };
    bool g_NewGrab[2] = { false, false };
    float g_Off[2] = { 0.f, 0.f }; // lever less hand at the grab (lever units)
    Vector g_Hand[2]{};            // controller in the tram's frame
    bool g_HandOk[2] = { false, false };
    TramLever::Feel g_Feel[2] = { TramLever::Feel::None, TramLever::Feel::None };
    float g_Drawn = 0.f;           // the lever as drawn, -1 (back) .. 1 (front)
    bool g_HaveDrawn = false;
    int g_DrawnProp = 0;
    int g_Zone = 0;
    // Asked for by a hand; kept after the let-go until the tram has it.
    bool g_Ask = false;
    float g_AskSpeed = 0.f;

    float LeverToSpeed(float lever)
    {
        const float a = fabsf(lever);
        if (a <= kDead)
            return 0.f;
        const float f = std::min(1.f, (a - kDead) / (1.f - kDead));
        return lever > 0.f ? f : -f * kReverse;
    }
    float SpeedToLever(float speed)
    {
        const float f = std::min(1.f, speed >= 0.f ? speed : -speed / kReverse);
        if (f < 0.005f)
            return 0.f;
        return (kDead + f * (1.f - kDead)) * (speed > 0.f ? 1.f : -1.f);
    }
    // Neutral, then a notch at each third of the travel (flat play's steps).
    int Zone(float lever)
    {
        const float f = fabsf(LeverToSpeed(lever)) / (lever < 0.f ? kReverse : 1.f);
        if (f <= 0.f)
            return 0;
        const int n = 1 + std::min(2, static_cast<int>(f * 3.f));
        return lever > 0.f ? n : -n;
    }
    // Where a point in the tram's frame would put the lever (unclamped).
    float HandLever(const Vector& p)
    {
        const float back = atan2f(p.y - kPivot.y, p.z - kPivot.z) * 57.29578f;
        return (kRestDeg - back) / kThrowDeg;
    }
    Vector ArmDir(float lever)
    {
        const float a = (kRestDeg - lever * kThrowDeg) / 57.29578f;
        return Vector(0.f, sinf(a), cosf(a));
    }

    // Client entity's origin and axes, only if it is the tram.
    bool ClientFrame(Game* game, int index, C_BaseEntity*& ent, Vector& o, QAngle& ang, Vector& f, Vector& r, Vector& u)
    {
        ent = index > 0 ? game->GetClientEntity(index) : nullptr;
        const char* model = ent ? game->GetEntityModelName(ent) : nullptr;
        if (!model || !std::strstr(model, TramLever::kModel))
            return false;
        // Through the game's getters: the prop hangs on the tram, its own fields are relative to it.
        const char* base = reinterpret_cast<const char*>(GetModuleHandleA("client.dll"));
        using GetVecFn = const float*(__thiscall*)(void*);
        float p[3]{}, a[3]{};
        bool ok = false;
        BMVR_TRY
        {
            void* org = Vfn(ent, Offsets::kC_BaseEntity_GetAbsOriginVt);
            void* rot = Vfn(ent, Offsets::kC_BaseEntity_GetAbsAnglesVt);
            if (org == base + Offsets::kClientGetAbsOriginRva && rot == base + Offsets::kClientGetAbsAnglesRva)
            {
                std::memcpy(p, reinterpret_cast<GetVecFn>(org)(ent), sizeof(p));
                std::memcpy(a, reinterpret_cast<GetVecFn>(rot)(ent), sizeof(a));
                ok = true;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        if (!ok)
        {
            static bool s_told = false;
            if (!s_told)
            {
                s_told = true;
                Game::logMsg("Tram lever: position getters not at their place: lever stays on the game's controls");
                Game::noteMissingOffset("client GetAbsOrigin / GetAbsAngles (tram lever)");
            }
            return false;
        }
        o = Vector(p[0], p[1], p[2]);
        ang = QAngle(a[0], a[1], a[2]);
        QAngle::AngleVectors(ang, &f, &r, &u);
        return std::isfinite(o.x) && std::isfinite(o.y) && std::isfinite(o.z);
    }

    // m_flPoseParameter's place, checked once against SetPoseParameter's own write.
    bool PoseArrayOk()
    {
        static int s_state = 0;
        if (!s_state)
        {
            const char* base = reinterpret_cast<const char*>(GetModuleHandleA("client.dll"));
            unsigned char b[9]{};
            static const unsigned char kWrite[5] = { 0xF3, 0x0F, 0x11, 0x84, 0xB7 };   // movss [edi+esi*4+off], xmm0
            const bool ok = base && ReadAt(base, Offsets::kClientSetPoseParameterStoreRva, b) && !std::memcmp(b, kWrite, 5)
                && *reinterpret_cast<const int*>(b + 5) == Offsets::kC_BaseAnimating_PoseParameters;
            s_state = ok ? 1 : -1;
            Game::logMsg("Tram lever: pose parameters %s", ok ? "ok" : "bytes differ: lever stays on the game's controls");
            if (!ok)
                Game::noteMissingOffset("client SetPoseParameter (tram lever)");
        }
        return s_state == 1;
    }

    // The tram's driver field, from the game's own store in CFuncTrackTrain::Use.
    bool OwnerFieldOk()
    {
        static int s_state = 0;
        if (!s_state)
        {
            const char* base = reinterpret_cast<const char*>(GetModuleHandleA("server.dll"));
            unsigned char b[6]{};
            const bool ok = base && ReadAt(base, Offsets::kServerTrackTrainOwnerStoreRva, b) && b[0] == 0x89 && b[1] == 0x86
                && *reinterpret_cast<const int*>(b + 2) == Offsets::kServerTrackTrain_Owner;
            s_state = ok ? 1 : -1;
            Game::logMsg("Tram lever: driver field %s", ok ? "ok" : "bytes differ: lever stays on the game's controls");
            if (!ok)
                Game::noteMissingOffset("server CFuncTrackTrain::Use driver store (tram lever)");
        }
        return s_state == 1;
    }

    struct Variant { uint32_t v[3]; uint32_t ehandle; int fieldType; };
    bool SendSpeed(void* train, void* player, bool accel, float speed)
    {
        using tAcceptInput = bool(__thiscall*)(void*, const char*, void*, void*, Variant, int);
        bool ok = false;
        BMVR_TRY
        {
            Variant v{ { 0, 0, 0 }, 0xFFFFFFFFu, kFieldFloat };
            std::memcpy(&v.v[0], &speed, sizeof(float));
            ok = BMVR_OFFSET_OK(kServerEntity_AcceptInputVtOff)
                && reinterpret_cast<tAcceptInput>(Vfn(train, Offsets::kServerEntity_AcceptInputVtOff))(
                train, accel ? "SetSpeedDirAccel" : "SetSpeedDir", player, player, v, 0);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    void WritePose(C_BaseEntity* ent, float lever)
    {
        // Stored 0..1 over the parameter's -100..100.
        WriteAt(ent, Offsets::kC_BaseAnimating_PoseParameters + 4 * kPoseParam, std::clamp(0.5f + 0.5f * lever, 0.f, 1.f));
    }

    void Clear()
    {
        g_Trams.clear();
        g_Near = Tram{};
        g_On = g_HaveDrawn = g_Ask = g_TakenOver = false;
        g_Held[0] = g_Held[1] = g_HandOk[0] = g_HandOk[1] = false;
        g_Zone = 0;
    }
}

bool TramLever::Now(Game* game, Pose& p)
{
    int prop = 0;
    float lever = 0.f;
    {
        std::lock_guard<std::recursive_mutex> lock(g_Lock);
        if (!g_On || !g_HaveDrawn || !g_Near.prop || g_DrawnProp != g_Near.prop)
            return false;
        prop = g_Near.prop;
        lever = g_Drawn;
        p.stuck = g_Stuck;
    }
    C_BaseEntity* ent = nullptr;
    Vector o{};
    if (!game || !ClientFrame(game, prop, ent, o, p.ang, p.hF, p.hR, p.hU))
        return false;
    auto dir = [&](const Vector& v) { return p.hF * v.x - p.hR * v.y + p.hU * v.z; };
    p.index = prop;
    p.pivot = o + dir(kPivot);
    p.axis = p.bar = p.hF;
    p.out = dir(ArmDir(lever));
    p.grip = p.pivot + p.out * kArm;
    return true;
}

float TramLever::HandDist(int hand)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    if (hand < 0 || hand > 1 || !g_HandOk[hand])
        return 1e9f;
    return (g_Hand[hand] - (kPivot + ArmDir(g_Drawn) * kArm)).Length();
}

void TramLever::Grab(int hand)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    g_Held[hand] = g_NewGrab[hand] = true;
    g_Feel[hand] = Feel::None;
    g_TakenOver = false;
    Game::logMsg("Tram lever: %s hand on it (lever %.2f, tram set to %.0f %%%s)", hand == 0 ? "left" : "right", g_Drawn, g_Set * 100.f,
        g_Stuck ? ", controls off" : "");
}

void TramLever::Release(int hand)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    if (!g_Held[hand])
        return;
    g_Held[hand] = false;
    Game::logMsg("Tram lever: %s hand off it (lever %.2f, asked %.0f %%)", hand == 0 ? "left" : "right", g_Drawn, g_AskSpeed * 100.f);
}

bool TramLever::TakenOver()
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    const bool t = g_TakenOver;
    g_TakenOver = false;
    return t;
}

TramLever::Feel TramLever::TakeFeel(int hand)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    const Feel f = g_Feel[hand];
    g_Feel[hand] = Feel::None;
    return f;
}

C_BaseEntity* TramLever::Frame(Game* game, bool newPoses, const Vector& body, const Vector hands[2], const bool ok[2])
{
    int prop = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(g_Lock);
        if (!g_On)
            return nullptr;
        prop = g_Near.prop;
    }
    C_BaseEntity* ent = nullptr;
    Vector o{}, f{}, r{}, u{};
    QAngle ang{};
    if (!prop || !PoseArrayOk() || !ClientFrame(game, prop, ent, o, ang, f, r, u))
    {
        std::lock_guard<std::recursive_mutex> lock(g_Lock);
        g_HaveDrawn = false;
        return nullptr;
    }
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    if (g_DrawnProp != prop)
    {
        g_DrawnProp = prop;
        g_HaveDrawn = false;
    }
    const float rest = SpeedToLever(g_Ask ? g_AskSpeed : g_Set);
    const float was = g_Drawn;
    if (!g_HaveDrawn)
        g_Drawn = rest;
    const bool first = !g_HaveDrawn;
    g_HaveDrawn = true;
    if (newPoses)
    {
        static ULONGLONG s_ms = 0;
        const ULONGLONG now = GetTickCount64();
        const float dt = s_ms ? std::min(0.1f, (now - s_ms) / 1000.f) : 0.f;
        s_ms = now;
        // Moving: is the player drawn where the tram is? (tram's frame, all this frame's)
        {
            static Vector s_last{};
            static ULONGLONG s_logMs = 0;
            static int s_logs = 0;
            Vector b{};
            const float moved = (o - s_last).Length();
            s_last = o;
            if (moved > 0.05f && now - s_logMs > 250 && s_logs < 200 && game->LocalPlayerAbsOrigin(b))
            {
                s_logMs = now;
                ++s_logs;
                const Vector d = b - o;
                const Vector v = body - o;
                Game::logMsg("Tram drawn: player (%.2f %.2f %.2f), view body (%.2f %.2f %.2f) on it, tram moved %.2f u this frame of %.1f ms",
                    d.Dot(f), -d.Dot(r), d.Dot(u), v.Dot(f), -v.Dot(r), v.Dot(u), moved, dt * 1000.f);
            }
        }
        for (int h = 0; h < 2; ++h)
        {
            g_HandOk[h] = ok[h];
            if (!ok[h])
                continue;
            const Vector d = hands[h] - o;
            g_Hand[h] = Vector(d.Dot(f), -d.Dot(r), d.Dot(u));
            if (g_Held[h] && g_NewGrab[h])
            {
                g_NewGrab[h] = false;
                g_Off[h] = g_Drawn - HandLever(g_Hand[h]);
                g_Zone = Zone(g_Drawn);
            }
        }
        float want = 0.f;
        int n = 0;
        for (int h = 0; h < 2; ++h)
            if (g_Held[h] && !g_NewGrab[h] && g_HandOk[h])
            {
                want += HandLever(g_Hand[h]) + g_Off[h];
                ++n;
            }
        if (n && g_Stuck)
        {
            if (fabsf(want / n - g_Drawn) > 0.3f)
                for (int h = 0; h < 2; ++h)
                    if (g_Held[h])
                    {
                        g_Feel[h] = Feel::Locked;
                        g_NewGrab[h] = true;   // counts from here again: one buzz per try
                    }
        }
        else if (n)
        {
            g_Drawn = std::clamp(want / n, g_ForwardOnly ? 0.f : -1.f, 1.f);
            g_Ask = true;
            g_AskSpeed = LeverToSpeed(g_Drawn);
            const int zone = Zone(g_Drawn);
            if (zone != g_Zone)
            {
                g_Zone = zone;
                for (int h = 0; h < 2; ++h)
                    if (g_Held[h])
                        g_Feel[h] = zone ? Feel::Notch : Feel::Neutral;
            }
        }
        if (!n || g_Stuck)
            g_Drawn += (rest - g_Drawn) * (1.f - expf(-dt / 0.12f));
    }
    if (first)
    {
        const Vector g = kPivot + ArmDir(g_Drawn) * kArm;
        const Vector w = o + f * g.x - r * g.y + u * g.z;
        Game::logMsg("Tram lever: tram prop %d drawn by the mod, lever %.2f at (%.1f %.1f %.1f), tram yaw %.1f", prop, g_Drawn, w.x, w.y, w.z, ang.y);
    }
    WritePose(ent, g_Drawn);
    return first || fabsf(g_Drawn - was) > 0.001f ? ent : nullptr;
}

void TramLever::AfterGamePose(void* clientEnt)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    if (!g_On || !g_HaveDrawn || !g_DrawnProp || !g_Game)
        return;
    C_BaseEntity* ent = g_Game->GetClientEntity(g_DrawnProp);
    if (ent && ent == clientEnt)
        WritePose(ent, g_Drawn);
}

void TramLever::ServerTick(Game* game, void* player, bool on)
{
    static ULONGLONG s_scanMs = 0;
    static const void* s_train = nullptr;   // the tram g_Set / s_desired belong to
    static float s_desired = 0.f;           // its wanted speed as we last left or saw it
    static size_t s_logged = 0;
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    if (!on || !game || !player || !OwnerFieldOk())
    {
        if (g_On || !g_Trams.empty())
            Clear();
        s_train = nullptr;
        s_scanMs = 0;
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (now - s_scanMs > 1000)
    {
        s_scanMs = now;
        g_Trams.clear();
        for (int i = 1; i < 2048; ++i)
        {
            void* e = game->ServerEntityByIndex(i);
            const void* m = e ? DataMapOf(e) : nullptr;
            if (!m || !DataMapChainHas(m, "CBasePropTrain"))
                continue;
            C_BaseEntity* ce = game->GetClientEntity(i);
            const char* model = ce ? game->GetEntityModelName(ce) : nullptr;
            if (!model || !std::strstr(model, kModel))
                continue;
            uint32_t parent = 0xFFFFFFFFu;
            if (!ReadAt(e, FindField(m, "m_hMoveParent", kFieldEHandle), parent) || parent == 0xFFFFFFFFu)
                continue;
            const int ti = static_cast<int>(parent & kHandleEntityMask);
            void* t = game->ServerEntityByIndex(ti);
            const void* tm = t ? DataMapOf(t) : nullptr;
            if (tm && DataMapChainHas(tm, "CFuncTrackTrain"))
                g_Trams.push_back({ i, ti });
        }
        if (g_Trams.size() != s_logged)
        {
            s_logged = g_Trams.size();
            Game::logMsg("Tram lever: %d tram(s) with a lever on this map", static_cast<int>(s_logged));
        }
    }
    // The nearest one, by the lever.
    Vector me{};
    const void* pm = DataMapOf(player);
    const bool haveMe = ReadAt(player, FindField(pm, "m_vecAbsOrigin", kFieldPositionVector), me);
    Tram best;
    float bestD = kNearHu;
    for (const Tram& t : g_Trams)
    {
        void* e = game->ServerEntityByIndex(t.prop);
        const void* m = e ? DataMapOf(e) : nullptr;
        Vector o{};
        if (!haveMe || !m || !ReadAt(e, FindField(m, "m_vecAbsOrigin", kFieldPositionVector), o))
            continue;
        const float d = (o - me).Length();
        if (d < bestD)
        {
            bestD = d;
            best = t;
        }
    }
    if (best.prop != g_Near.prop)
    {
        g_Near = best;
        g_Held[0] = g_Held[1] = g_Ask = g_HaveDrawn = false;
    }
    void* train = g_Near.train ? game->ServerEntityByIndex(g_Near.train) : nullptr;
    void* propEnt = g_Near.prop ? game->ServerEntityByIndex(g_Near.prop) : nullptr;
    const void* tm = train ? DataMapOf(train) : nullptr;
    const void* prm = propEnt ? DataMapOf(propEnt) : nullptr;
    float top = 0.f, speed = 0.f, desired = 0.f;
    int flags = 0, velType = 0;
    bool off = false;
    if (!tm || !prm || !DataMapChainHas(tm, "CFuncTrackTrain")
        || !ReadAt(train, FindField(tm, "m_maxSpeed", kFieldFloat), top) || !(top > 1.f)
        || !ReadAt(train, FindField(tm, "m_flSpeed", kFieldFloat), speed)
        || !ReadAt(train, FindField(tm, "m_spawnflags", kFieldInteger), flags)
        || !ReadAt(train, FindField(tm, "m_eVelocityType", kFieldInteger), velType)
        || !ReadAt(train, Offsets::kServerTrackTrain_DesiredSpeed, desired))
    {
        static bool s_told = false;
        if (train && !s_told)
        {
            s_told = true;
            Game::logMsg("Tram lever: tram %d fields not readable: left to the game's controls", g_Near.train);
        }
        g_On = false;
        s_train = nullptr;
        return;
    }
    ReadAt(propEnt, FindField(prm, "m_bTrainDisabled", kFieldBoolean), off);
    // Without acceleration the game keeps the wanted speed unsigned and the
    // speed itself changes at once: go by that.
    const bool accel = velType == 1;
    auto share = [&]() { return std::clamp((accel ? desired : speed) / top, -1.f, 1.f); };
    const bool fresh = s_train != train;
    if (fresh)
    {
        s_train = train;
        s_desired = desired;
        Game::logMsg("Tram lever: tram %d in reach, top speed %.0f, speed %.0f, set %.0f, flags 0x%X, acceleration %d", g_Near.train, top, speed,
            desired, flags, accel ? 1 : 0);
    }
    g_On = true;
    g_ForwardOnly = (flags & kSfForwardOnly) != 0;
    // Where the player stands on the moving tram, once a second and at once
    // when shoved (the slopes of bm_c2a2a push the player back, user 2026-12-22).
    {
        static ULONGLONG s_rideMs = 0;
        static Vector s_rideAt{};
        static int s_rideLogs = 0;
        Vector to{};
        float ta[3]{};
        if (fabsf(speed) > 1.f && s_rideLogs < 400 && ReadAt(train, FindField(tm, "m_vecAbsOrigin", kFieldPositionVector), to)
            && ReadAt(train, FindField(tm, "m_angAbsRotation", kFieldVector), ta))
        {
            Vector f{}, r{}, u{};
            QAngle::AngleVectors(QAngle(ta[0], ta[1], ta[2]), &f, &r, &u);
            const Vector d = me - to;
            const Vector at(d.Dot(f), -d.Dot(r), d.Dot(u));
            if (now - s_rideMs > 1000 || ((at - s_rideAt).Length() > 3.f && now - s_rideMs > 100))
            {
                s_rideMs = now;
                s_rideAt = at;
                ++s_rideLogs;
                int pf = 0;
                ReadAt(player, FindField(pm, "m_fFlags", kFieldInteger), pf);
                Game::logMsg("Tram ride: player at (%.1f %.1f %.1f) on the tram, pitch %.1f, speed %.0f, on ground %d, tram at (%.0f %.0f %.0f)",
                    at.x, at.y, at.z, ta[0], speed, pf & 1, to.x, to.y, to.z);
            }
        }
    }
    const bool stuck = off || (flags & kSfNoControl) != 0;
    if (stuck != g_Stuck)
        Game::logMsg("Tram lever: controls %s", stuck ? "off" : "on");
    g_Stuck = stuck;
    g_Set = share();
    if (stuck)
    {
        g_Ask = false;
        s_desired = desired;
        return;
    }
    // Changed by something else (emergency stop, the map, the stick on the
    // game's own controls): that counts, and a hand on the lever lets go.
    if (!fresh && fabsf(desired - s_desired) > 0.5f)
    {
        if (g_Held[0] || g_Held[1])
            Game::logMsg("Tram lever: the game set the speed itself (%.0f -> %.0f): hand let go", s_desired, desired);
        g_TakenOver = g_Held[0] || g_Held[1];
        g_Held[0] = g_Held[1] = g_Ask = false;
        s_desired = desired;
        return;
    }
    if (!g_Ask)
        return;
    float want = g_AskSpeed;
    bool waiting = false;
    if (want * speed < 0.f && fabsf(speed) > 1.f)
    {
        want = 0.f;       // the other way: stop first
        waiting = true;
    }
    const bool held = g_Held[0] || g_Held[1];
    const float gap = fabsf(want - g_Set);
    if (gap > 0.02f || (gap > 0.002f && (want == 0.f || fabsf(want) >= 0.999f || !held)))
    {
        if (!SendSpeed(train, player, accel, want))
        {
            g_Ask = false;
            Game::logMsg("Tram lever: tram %d refused the speed", g_Near.train);
            return;
        }
        // As the game's own controls do: the tram stops if its driver is left behind.
        WriteAt(train, Offsets::kServerTrackTrain_Owner, player);
        ReadAt(train, Offsets::kServerTrackTrain_DesiredSpeed, desired);
        ReadAt(train, FindField(tm, "m_flSpeed", kFieldFloat), speed);
        s_desired = desired;
        g_Set = share();
        static int s_logs = 0;
        if (s_logs++ < 80)
            Game::logMsg("Tram lever: tram %d told %.0f %% (now %.0f, set %.0f of %.0f)%s", g_Near.train, want * 100.f, speed, desired, top,
                waiting ? ", stops before it turns round" : "");
    }
    if (!held && !waiting)
        g_Ask = false;    // let go, and the tram has it: it drives on
}

void TramLever::HoldRider(Game* game, void* player)
{
    using tSetLocalOrigin = void(__thiscall*)(void*, const Vector&);
    static tSetLocalOrigin s_set = nullptr;
    static int s_state = 0;
    static const void* s_tram = nullptr;   // the tram stood on, and as of the last look:
    static Vector s_at{};                  // the player's place on it
    static Vector s_me{}, s_to{};          // the player and the tram in the world
    static ULONGLONG s_ms = 0;
    static int s_run = 0, s_logs = 0;      // ticks held in a row
    if (!bmvr::g_TramHoldRider || !game || !player)
    {
        s_tram = nullptr;
        return;
    }
    if (!s_state)
    {
        char* base = reinterpret_cast<char*>(GetModuleHandleA("server.dll"));
        static const unsigned char kBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0xF3, 0x0F, 0x10, 0x05 };
        unsigned char b[sizeof(kBytes)]{};
        const bool ok = base && ReadAt(base, Offsets::kServerSetLocalOriginRva, b) && !std::memcmp(b, kBytes, sizeof(kBytes));
        s_state = ok ? 1 : -1;
        if (ok)
            s_set = reinterpret_cast<tSetLocalOrigin>(base + Offsets::kServerSetLocalOriginRva);
        else
            Game::noteMissingOffset("server SetLocalOrigin (trams hold you on slopes)");
        Game::logMsg("Tram slopes: server SetLocalOrigin %s", ok ? "ok" : "bytes differ: not held");
    }
    if (s_state != 1)
        return;
    // What the player stands on: the tram, or a part of it.
    const void* pm = DataMapOf(player);
    uint32_t ground = 0xFFFFFFFFu, parent = 0xFFFFFFFFu;
    Vector me{}, vel{};
    if (!pm || !ReadAt(player, FindField(pm, "m_hGroundEntity", kFieldEHandle), ground)
        || !ReadAt(player, FindField(pm, "m_hMoveParent", kFieldEHandle), parent)
        || !ReadAt(player, FindField(pm, "m_vecAbsOrigin", kFieldPositionVector), me)
        || !ReadAt(player, FindField(pm, "m_vecVelocity", kFieldVector), vel))
    {
        s_tram = nullptr;
        return;
    }
    void* tram = nullptr;
    const void* tm = nullptr;
    if (parent == 0xFFFFFFFFu)   // parented to something: carried anyway
        for (uint32_t h = ground, k = 0; h != 0xFFFFFFFFu && k < 3 && !tram; ++k)
        {
            void* e = game->ServerEntityByIndex(static_cast<int>(h & kHandleEntityMask));
            const void* m = e ? DataMapOf(e) : nullptr;
            h = 0xFFFFFFFFu;
            if (!m)
                break;
            if (DataMapChainHas(m, "CFuncTrackTrain"))
            {
                tram = e;
                tm = m;
            }
            else if (!ReadAt(e, FindField(m, "m_hMoveParent", kFieldEHandle), h))
                break;
        }
    Vector to{};
    float ta[3]{};
    if (!tram || !ReadAt(tram, FindField(tm, "m_vecAbsOrigin", kFieldPositionVector), to)
        || !ReadAt(tram, FindField(tm, "m_angAbsRotation", kFieldVector), ta))
    {
        s_tram = nullptr;
        return;
    }
    Vector f{}, r{}, u{};
    QAngle::AngleVectors(QAngle(ta[0], ta[1], ta[2]), &f, &r, &u);
    const Vector d = me - to;
    const Vector at(d.Dot(f), -d.Dot(r), d.Dot(u));
    const ULONGLONG now = GetTickCount64();
    const Vector ride = to - s_to;
    const float rode = ride.Length();
    if (s_tram == tram && rode < 0.05f)
        return;   // no server tick since, or standing still
    const bool follows = s_tram == tram && now - s_ms < 250 && rode < 40.f;
    // Left behind: the tram went on, the player did not, and did not walk either.
    const Vector went = me - s_me;
    const bool left = follows && rode > 0.5f && went.Dot(ride) < 0.25f * rode * rode
        && vel.x * vel.x + vel.y * vel.y < 40.f * 40.f;
    s_tram = tram;
    s_to = to;
    s_ms = now;
    // The player's box stays upright: on a floor tipped by the pitch its corner
    // (half width 16) sits this much lower than its middle.
    const float corner = 16.f * tanf(std::min(45.f, fabsf(ta[0])) / 57.29578f);
    static float s_rest = 6.7f;            // height on the level floor
    static float s_backed = 0.f;           // stepped back so far on this slope
    static ULONGLONG s_leftMs = 0;
    if (left && s_run < 200)
    {
        // Up off the tipping floor, and toward the middle of the tram, clear of
        // the console (or the railing, tipping the other way): 9 u does at 18 deg.
        constexpr float kMiddle = -10.f, kBack = 2.f, kBackMax = 9.f;
        if (now - s_leftMs > 1000)
            s_backed = 0.f;
        s_leftMs = now;
        Vector put = s_at;
        if (s_backed < kBackMax)
        {
            put.x += put.x > kMiddle ? -kBack : kBack;
            s_backed += kBack;
        }
        put.z = std::max(put.z, s_rest + corner + 0.5f);
        const Vector w = to + f * put.x - r * put.y + u * put.z;
        BMVR_TRY { s_set(player, w); }
        __except (EXCEPTION_EXECUTE_HANDLER) { s_state = -1; }
        if (!s_run && s_logs++ < 40)
            Game::logMsg("Tram slopes: left behind at (%.1f %.1f %.1f) on the tram, pitch %.1f: put back", s_at.x, s_at.y, s_at.z, ta[0]);
        ++s_run;
        s_at = put;
        s_me = w;
        return;
    }
    if (s_run && s_logs < 80)
    {
        ++s_logs;
        Game::logMsg("Tram slopes: %s after %d ticks, at (%.1f %.1f %.1f), pitch %.1f", left ? "given up" : "carried again", s_run, at.x, at.y, at.z, ta[0]);
    }
    if (!left)
    {
        s_run = 0;
        if (fabsf(ta[0]) < 0.2f && fabsf(vel.z) < 1.f)
            s_rest = at.z;
    }
    s_at = at;
    s_me = me;
}
