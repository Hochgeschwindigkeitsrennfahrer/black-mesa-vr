// Mounted guns by their handles (vr_mounted_gun.h). Facts from the models
// (stable 26768221, 2026-12-22, bind pose of the .mdl / .vvd):
// - 50cal.mdl: the gun (barrel, body, pitch and yaw) is bone 2 aim_yaw, whose
//   origin is the pivot, on the barrel's line. Two upright spade grips
//   (cylinders) 25 u behind it and 2.9 u to each side as posed in the game (20 and 2.3 in the bind pose),
//   on bones 3 (right) and 4 (left).
// - tow_missile_system(_mp).mdl: the launcher is bone 2 tow.yaw, its origin
//   6.7 u beside the pivot. No handles at all: the hands go on the rear half
//   of the tube and the sight beside it, held where they take it.
// - The props' attachments cannot be read on the client (2026-11-01), the
//   bones can (Game::ClientSetupBones, as the game draws it).
#include "vr_mounted_gun.h"
#include "game.h"
#include "offsets.h"
#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include <cmath>
#include <cstring>
#include <mutex>

namespace
{
    constexpr float kNearHu = 110.f;         // gun's pivot this near the player's body
    constexpr float kHandleReachHu = 7.f;    // hand to a handle's middle (as the levers)
    constexpr float kTubeReachHu = 11.f;     // no handles: hand to the tube's middle line
    constexpr float kTubeFrom = 3.f, kTubeTo = 24.f;   // ... that line, behind the pivot

    struct Model
    {
        const char* name;
        Vector pivot;                        // in bone 2
        Vector barrel, up;                   // directions in bone 2
        bool handles;
        Vector left, right;                  // spade grips' middles in bones 4 and 3
    };
    const Model kModels[] = {
        { "props_marines/50cal.mdl", Vector(0.f, 0.f, 0.f), Vector(-0.476f, -0.879f, 0.f), Vector(0.879f, -0.476f, 0.f),
            true, Vector(1.146f, 0.080f, -0.140f), Vector(0.902f, 0.155f, 0.024f) },
        { "props_marines/tow_missile_system", Vector(6.738f, 0.f, 0.f), Vector(0.f, -1.f, 0.f), Vector(0.f, 0.f, 1.f),
            false, Vector(0.f, 0.f, 0.f), Vector(0.f, 0.f, 0.f) },
    };

    std::mutex g_Lock;
    MountedGun::Pose g_Pose;
    bool g_Ok = false;
    Vector g_Aim{};                          // under g_Lock
    bool g_AimOk = false;
    void* g_HeldGun = nullptr;               // server thread: ServerTick's gun

    // m = 3x4 bone to world, rows.
    Vector Turn(const float* m, const Vector& v)
    {
        return Vector(m[0] * v.x + m[1] * v.y + m[2] * v.z, m[4] * v.x + m[5] * v.y + m[6] * v.z,
            m[8] * v.x + m[9] * v.y + m[10] * v.z);
    }
    Vector Put(const float* m, const Vector& v) { return Turn(m, v) + Vector(m[3], m[7], m[11]); }

    // False: not a known gun, or its bones are not where the model has them.
    bool Read(Game* game, int index, MountedGun::Pose& p)
    {
        C_BaseEntity* ent = game->GetClientEntity(index);
        const char* name = ent ? game->GetEntityModelName(ent) : nullptr;
        const Model* model = nullptr;
        for (const Model& m : kModels)
            if (name && std::strstr(name, m.name))
                model = &m;
        static float s_bones[Offsets::kMaxStudioBones][12];   // game thread only
        if (!model || !game->ClientSetupBones(ent, s_bones))
        {
            static int s_fails = 0;
            if (s_fails++ < 3)
            {
                uintptr_t slot = 0;
                BMVR_TRY
                {
                    const uintptr_t* vt = ent ? *reinterpret_cast<uintptr_t* const*>(reinterpret_cast<const char*>(ent) + 4) : nullptr;
                    slot = vt ? vt[Offsets::kIClientRenderable_SetupBones / 4] : 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER) { slot = 0; }
                Game::logMsg("Mounted gun by hand: prop %d %s: no bones (SetupBones slot rva 0x%X, known 0x%X): skipped", index, name ? name : "?",
                    static_cast<unsigned>(slot - reinterpret_cast<uintptr_t>(GetModuleHandleA("client.dll"))), Offsets::kClientSetupBonesRva);
            }
            return false;
        }
        p = MountedGun::Pose{};
        p.index = index;
        p.pivot = Put(s_bones[2], model->pivot);
        p.back = Turn(s_bones[2], model->barrel) * -1.f;
        p.up = Turn(s_bones[2], model->up);
        p.handles = model->handles;
        bool ok = VectorNormalize(p.back) > 0.5f && VectorNormalize(p.up) > 0.5f && fabsf(p.back.Dot(p.up)) < 0.1f
            && p.up.z > 0.f && std::isfinite(p.pivot.x) && std::isfinite(p.pivot.y) && std::isfinite(p.pivot.z);
        if (ok && p.handles)
        {
            p.handle[0] = Put(s_bones[4], model->left);
            p.handle[1] = Put(s_bones[3], model->right);
            for (const Vector& h : p.handle)
            {
                const Vector l = p.ToLocal(h);
                ok = ok && l.x > 14.f && l.x < 34.f && fabsf(l.y) < 6.f && fabsf(l.z) < 6.f;
            }
        }
        static int s_logs = 0, s_last = 0;
        if ((!ok || index != s_last) && s_logs < 20)
        {
            ++s_logs;
            s_last = index;
            const Vector l = p.handles ? p.ToLocal(p.handle[0]) : Vector(0.f, 0.f, 0.f), r = p.handles ? p.ToLocal(p.handle[1]) : l;
            Game::logMsg("Mounted gun by hand: prop %d %s: pivot (%.1f,%.1f,%.1f) back (%.2f,%.2f,%.2f) up (%.2f,%.2f,%.2f) handles L (%.1f,%.1f,%.1f) R (%.1f,%.1f,%.1f)%s",
                index, name, p.pivot.x, p.pivot.y, p.pivot.z, p.back.x, p.back.y, p.back.z, p.up.x, p.up.y, p.up.z,
                l.x, l.y, l.z, r.x, r.y, r.z, ok ? "" : ": not as in the model, skipped");
        }
        return ok;
    }
}

Vector MountedGun::Pose::ToLocal(const Vector& w) const
{
    const Vector d = w - pivot;
    return Vector(d.Dot(back), d.Dot(CrossProduct(up, back)), d.Dot(up));
}

Vector MountedGun::Pose::Point(int h, const Vector& local) const
{
    if (h == 0 || h == 1)
        return handle[h];
    return pivot + back * local.x + CrossProduct(up, back) * local.y + up * local.z;
}

bool MountedGun::Pose::Reach(const Vector& hand, int taken, int& h, Vector& local) const
{
    h = -1;
    local = ToLocal(hand);
    if (!handles)
    {
        const float along = local.x < kTubeFrom ? kTubeFrom : local.x > kTubeTo ? kTubeTo : local.x;
        return (local - Vector(along, 0.f, 0.f)).LengthSqr() < kTubeReachHu * kTubeReachHu;
    }
    float best = kHandleReachHu * kHandleReachHu;
    for (int i = 0; i < 2; ++i)
    {
        const float d = (hand - handle[i]).LengthSqr();
        if (i != taken && d < best)
        {
            best = d;
            h = i;
        }
    }
    return h >= 0;
}

bool MountedGun::Pose::Near(const Vector& w, float dist) const
{
    const Vector l = ToLocal(w);
    const float along = l.x < kTubeFrom ? kTubeFrom : l.x > kTubeTo ? kTubeTo : l.x;
    return (l - Vector(along, 0.f, 0.f)).LengthSqr() < dist * dist;
}

void MountedGun::Frame(Game* game, const Vector& body, bool eligible)
{
    int props[32];
    const int n = eligible && body.LengthSqr() > 1.f ? game->CollectMountedGunProps(props, 32) : 0;
    // The nearest whose bones read: a second entity with the gun's model but
    // no bones (a C_BaseEntity) sits at the same spot (bm_c2a5i, 2026-12-22).
    Pose p;
    bool ok = false;
    float best = kNearHu * kNearHu;
    for (int i = 0; i < n; ++i)
    {
        C_BaseEntity* ent = game->GetClientEntity(props[i]);
        Vector o{};
        if (!ent || !game->GetEntityAbsOrigin(ent, o) || (o - body).LengthSqr() >= best)
            continue;
        Pose q;
        if (!Read(game, props[i], q))
            continue;
        best = (o - body).LengthSqr();
        p = q;
        ok = true;
    }
    std::lock_guard<std::mutex> lock(g_Lock);
    g_Ok = ok;
    if (ok)
        g_Pose = p;
}

bool MountedGun::Now(Pose& p)
{
    std::lock_guard<std::mutex> lock(g_Lock);
    if (g_Ok)
        p = g_Pose;
    return g_Ok;
}

void MountedGun::SetAim(const Vector* point)
{
    std::lock_guard<std::mutex> lock(g_Lock);
    g_AimOk = point != nullptr;
    if (point)
        g_Aim = *point;
}

bool MountedGun::ServerAim(const void* gun, Vector& point)
{
    if (!gun || gun != g_HeldGun)
        return false;
    std::lock_guard<std::mutex> lock(g_Lock);
    if (g_AimOk)
        point = g_Aim;
    return g_AimOk;
}

// The game turns the gun toward the aim at 10 x the angle left per second, but at most the map's yawrate / pitchrate
// (func_tank; 60 / 45 deg/s on bm_c2a5g). A hand is faster: the gun went along, stayed behind and caught up again
// (user 2026-12-24). Held by hand the limit is raised; the map's own values come back on letting go.
void MountedGun::ServerTick(Game* game, void* player, bool held)
{
    using namespace ServerDataMap;
    constexpr float kHandRate = 720.f;
    void*& s_gun = g_HeldGun;
    static int s_index = 0, s_yawOff = -1, s_pitchOff = -1;
    static float s_yaw = 0.f, s_pitch = 0.f;
    void* gun = nullptr;
    int index = 0;
    if (held && game && player)
    {
        uint32_t use = 0xFFFFFFFFu;
        const void* map = DataMapOf(player);
        static const void* s_map = nullptr;
        static int s_useOff = -1;
        if (map && map != s_map)
        {
            s_map = map;
            s_useOff = FindField(map, "m_hUseEntity", kFieldEHandle);
        }
        if (map && ReadAt(player, s_useOff, use) && use != 0xFFFFFFFFu)
        {
            index = static_cast<int>(use & Offsets::kEHandleEntryMask);
            gun = index > 0 ? game->ServerEntityByIndex(index) : nullptr;
        }
    }
    float raised = 0.f;
    if (gun == s_gun && (!gun || (ReadAt(gun, s_yawOff, raised) && raised == kHandRate)))
        return;   // (a load in between puts the map's value back)
    if (s_gun && game && game->ServerEntityByIndex(s_index) == s_gun)
    {
        // Only what was raised here: a map change can put something else at that address.
        float now = 0.f;
        if (ReadAt(s_gun, s_yawOff, now) && now == kHandRate)
            WriteAt(s_gun, s_yawOff, s_yaw);
        if (ReadAt(s_gun, s_pitchOff, now) && now == kHandRate)
            WriteAt(s_gun, s_pitchOff, s_pitch);
    }
    s_gun = nullptr;
    const void* map = gun ? DataMapOf(gun) : nullptr;
    if (!map)
        return;
    s_yawOff = FindField(map, "m_yawRate", kFieldFloat);
    s_pitchOff = FindField(map, "m_pitchRate", kFieldFloat);
    if (!ReadAt(gun, s_yawOff, s_yaw) || !ReadAt(gun, s_pitchOff, s_pitch))
        return;
    // A save made while holding it has the raised values: the maps' usual ones instead.
    if (s_yaw >= kHandRate)
        s_yaw = 60.f;
    if (s_pitch >= kHandRate)
        s_pitch = 45.f;
    s_gun = gun;
    s_index = index;
    WriteAt(gun, s_yawOff, kHandRate);
    WriteAt(gun, s_pitchOff, kHandRate);
    static int s_logs = 0;
    if (s_logs++ < 12)
        Game::logMsg("Mounted gun: entity %d turns with the hands (the map's limit: %.0f / %.0f deg/s)", index, s_yaw, s_pitch);
}

void MountedGun::FreeFromAbsentGunner(Game* game, void* player)
{
    using namespace ServerDataMap;
    constexpr float kSameSpot = 40.f;    // the gun's brush to the pivot of the drawn one
    constexpr float kAbsent = 200.f;     // a gunner this far from the gun is not at it
    constexpr DWORD kEveryMs = 250;
    static DWORD s_ms = 0;
    const DWORD now = GetTickCount();
    Pose p;
    if (!game || !player || now - s_ms < kEveryMs || !Now(p))
        return;
    s_ms = now;
    const auto originOf = [](void* ent, Vector& at) {
        const void* map = ent ? DataMapOf(ent) : nullptr;
        return map && ReadAt(ent, FindField(map, "m_vecAbsOrigin", kFieldPositionVector), at);
    };
    // The gun's brush: looked up once for each gun the player comes to.
    static int s_prop = 0, s_brush = 0;
    static void* s_gun = nullptr;
    Vector at{}, his{};
    if (s_prop != p.index || !s_gun || game->ServerEntityByIndex(s_brush) != s_gun)
    {
        s_prop = p.index;
        s_gun = nullptr;
        for (int i = 1; i < kMaxEdicts && !s_gun; ++i)
        {
            void* ent = game->ServerEntityByIndex(i);
            if (!originOf(ent, at) || (at - p.pivot).LengthSqr() > kSameSpot * kSameSpot || !DataMapChainHas(DataMapOf(ent), "CFuncTank"))
                continue;
            s_gun = ent;
            s_brush = i;
        }
    }
    const int controller = s_gun ? FindField(DataMapOf(s_gun), "m_hController", kFieldEHandle) : -1;
    uint32_t h = 0xFFFFFFFFu;
    if (!ReadAt(s_gun, controller, h) || h == 0xFFFFFFFFu || !originOf(s_gun, at))
        return;
    const int who = static_cast<int>(h & Offsets::kEHandleEntryMask);
    void* gunner = who > 0 ? game->ServerEntityByIndex(who) : nullptr;
    if (!gunner || gunner == player || !originOf(gunner, his) || (his - at).LengthSqr() < kAbsent * kAbsent)
        return;
    const uint32_t none = 0xFFFFFFFFu;
    const bool ok = WriteAt(s_gun, controller, none);
    static int s_logs = 0;
    if (s_logs++ < 12)
        Game::logMsg("Mounted gun: entity %d was kept for entity %d, %.0f units away: %s", s_brush, who, (his - at).Length(), ok ? "free for the player" : "not changed");
}
