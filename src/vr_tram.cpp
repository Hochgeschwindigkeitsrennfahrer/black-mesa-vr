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
// - The yellow train (offline, stable 26768221 = beta 27526170): the T bar stands
//   upright in a quadrant 5 u to the front and back of it; bar centre
//   (18.77, -34.3, 86.15) when upright; ours stops 22 deg back. It only drives forward (spawnflag 4), with the same
//   steps and inputs; the lever stands still in flat play.
// - Changing direction moves the tram's track pointer at once, so forward to
//   back goes through a standstill (as it has to in flat play).
#include "vr_tram.h"
#include "vr_yellow_tram_model.h"
#include "game.h"
#include "offsets.h"
#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace
{
    using namespace ServerDataMap;

    struct Kind
    {
        const char* model;
        Vector pivot;          // the lever's turning point, prop's frame (front = -y)
        float arm;             // pivot to the bar's centre
        float restDeg;         // the arm at rest, back from straight up
        float throwDeg;        // stop to full
        // Pinned (a hand on the lever): the player's middle no closer to the console
        // than this, in the prop's frame. The box reaches 16 u, 22.6 with the tram at
        // 45 deg (it never turns), and an uphill console tips ~9 u toward the player
        // at 18 deg. Console faces: orange y -62, yellow -27.
        float pinFrontY;
        float middle;          // middle of the standing room, along the train entity
        float floor;           // the player's height on the level floor, train entity's frame
    };
    const Kind kOrange{ TramLever::kModel, Vector(8.64f, -73.60f, 63.11f), 10.2f, 21.5f, 26.f, -36.f, -10.f, 6.7f };
    // Forward only: stop at the back end of the slot, toward the player, full at the front end (user 2026-12-24: from
    // upright, half the slot, all speeds were within 6 cm).
    const Kind kYellow{ TramLever::kYellowModel,
        Vector(bmvr::kYellowLeverPivot[0], bmvr::kYellowLeverPivot[1], bmvr::kYellowLeverPivot[2]), 15.15f, 22.f, 44.f, -2.f, 87.f, 19.4f };
    const Kind* KindOf(const char* model)
    {
        return !model ? nullptr : std::strstr(model, kOrange.model) ? &kOrange : std::strstr(model, kYellow.model) ? &kYellow : nullptr;
    }

    constexpr float kReverse = 0.33f;        // full back = this share of the top speed (flat play's)
    constexpr float kNearHu = 192.f;
    constexpr float kLevelStick = 0.03f;     // a step holds on this far past the halfway point to the next
    constexpr float kPinEaseHu = 40.f;       // stepped back to there at this speed (u/s); the view stays
    constexpr int kSfNoControl = 2, kSfForwardOnly = 4;   // SF_TRACKTRAIN_*
    constexpr int kPoseParam = 1;            // "turn_lever"
    constexpr int kHandleEntityMask = 0x1FFF;

    struct Tram { int prop = 0, train = 0; const Kind* kind = &kOrange; };
    std::atomic<bool> g_YellowMovable{ false };
    const void* g_EasedTrain = nullptr;      // EaseTurn left a turn speed on this train (under g_Lock)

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
    // Haptics: grinding ticks by the way the lever goes, a clunk as it comes onto a
    // speed step (where the step is, not halfway, where the speed changes).
    constexpr float kRubStep = 0.05f;        // lever units between ticks: 6 mm of hand (orange 12 cm each way, yellow 15)
    constexpr float kSpotIn = 0.03f, kSpotOut = 0.10f;   // on a step this close, off it again this far
    constexpr int kNoSpot = -9;
    float g_Rub[2] = { 0.f, 0.f };
    float g_RubWay = 0.f;          // moved since the last tick
    int g_Spot = kNoSpot;          // the step the lever is on
    float g_Drawn = 0.f;           // the lever as drawn, -1 (back) .. 1 (front)
    bool g_HaveDrawn = false;
    int g_DrawnProp = 0;
    int g_Level = 0;               // the speed step the held lever is on, -1 .. 3
    bool g_Pinned = false;         // HoldRider holds the player to their place (g_PinProp)
    int g_PinProp = 0;
    // Asked for by a hand; kept after the let-go until the tram has it.
    bool g_Ask = false;
    float g_AskSpeed = 0.f;

    // The game's own steps (CFuncTrackTrain::Use): back, stop, 0.33, 0.66, full. Not 1/3 and 2/3: the gauge on the
    // tram counts 0.33 and up as its second lamp, 0.66 and up as its last (user 2026-12-23: lamp 1 skipped).
    float LevelSpeed(int level) { return level < 0 ? -kReverse : level == 1 ? 0.33f : level == 2 ? 0.66f : static_cast<float>(level) / 3.f; }
    float LevelLever(int level) { return level < 0 ? -1.f : level / 3.f; }
    // Where the lever stands for a speed (the map can set any).
    float SpeedToLever(float speed)
    {
        return std::clamp(speed >= 0.f ? speed : speed / kReverse, -1.f, 1.f);
    }
    // The step nearest to the lever; the current one keeps a little more room.
    int LevelAt(float lever, int current)
    {
        int best = current;
        float bestD = fabsf(lever - LevelLever(current)) - 2.f * kLevelStick;
        for (int l = g_ForwardOnly ? 0 : -1; l <= 3; ++l)
        {
            const float d = fabsf(lever - LevelLever(l));
            if (l != current && d < bestD)
            {
                bestD = d;
                best = l;
            }
        }
        return best;
    }
    int NearestLevel(float lever)
    {
        const int l = lever < -0.5f ? -1 : static_cast<int>(std::max(0.f, lever) * 3.f + 0.5f);
        return std::clamp(l, g_ForwardOnly ? 0 : -1, 3);
    }
    // The lever went from a to b (hands on it) in dt seconds.
    void LeverFeel(float a, float b, float dt)
    {
        if (g_Spot != kNoSpot && fabsf(b - LevelLever(g_Spot)) > kSpotOut)
            g_Spot = kNoSpot;
        int hit = kNoSpot;
        for (int l = g_ForwardOnly ? 0 : -1; l <= 3; ++l)
        {
            const float s = LevelLever(l);
            const bool passed = (a < s && b >= s) || (a > s && b <= s);   // a quick pull goes over it in one frame
            if (l != g_Spot && (passed || fabsf(b - s) < kSpotIn))
                hit = l;
        }
        if (hit != kNoSpot)
        {
            g_Spot = fabsf(b - LevelLever(hit)) <= kSpotOut ? hit : kNoSpot;
            g_RubWay = 0.f;
            for (int h = 0; h < 2; ++h)
                if (g_Held[h])
                    g_Feel[h] = hit ? TramLever::Feel::Notch : TramLever::Feel::Neutral;
            return;
        }
        g_RubWay += fabsf(b - a);
        if (g_RubWay < kRubStep)
            return;
        g_RubWay = 0.f;
        // Rust: no two spots alike, but the same spot always the same.
        const float at = sinf(floorf(b / kRubStep) * 12.9898f) * 43758.547f;
        const float rough = 0.65f + 0.5f * (at - floorf(at));
        const float speed = dt > 0.001f ? fabsf(b - a) / dt : 0.f;       // lever units a second, 2 = a quick pull
        const float rub = rough * std::clamp(0.75f + 0.25f * speed, 0.75f, 1.4f);
        for (int h = 0; h < 2; ++h)
            if (g_Held[h])
                g_Rub[h] = rub;
    }
    // Where a point in the tram's frame would put the lever (unclamped).
    float HandLever(const Vector& p)
    {
        const Kind& k = *g_Near.kind;
        const float back = atan2f(p.y - k.pivot.y, p.z - k.pivot.z) * 57.29578f;
        return (k.restDeg - back) / k.throwDeg;
    }
    Vector ArmDir(const Kind& k, float lever)
    {
        const float a = (k.restDeg - lever * k.throwDeg) / 57.29578f;
        return Vector(0.f, sinf(a), cosf(a));
    }

    // Client entity's origin and axes, only if it is the tram.
    bool ClientFrame(Game* game, int index, C_BaseEntity*& ent, Vector& o, QAngle& ang, Vector& f, Vector& r, Vector& u)
    {
        ent = index > 0 ? game->GetClientEntity(index) : nullptr;
        const char* model = ent ? game->GetEntityModelName(ent) : nullptr;
        if (!KindOf(model))
            return false;
        // Through the game's getters: the prop hangs on the tram, its own fields are relative to it.
        const bool ok = Game::GetEntityPlace(ent, o, ang);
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

    using SetLocalOriginFn = void(__thiscall*)(void*, const Vector&);
    bool MovePlayer(SetLocalOriginFn fn, void* player, const Vector& to)
    {
        BMVR_TRY { fn(player, to); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        return true;
    }

    void Clear()
    {
        g_Trams.clear();
        g_Near = Tram{};
        g_On = g_HaveDrawn = g_Ask = g_TakenOver = false;
        g_Held[0] = g_Held[1] = g_HandOk[0] = g_HandOk[1] = false;
        g_Level = 0;
    }
}

bool TramLever::PivotOf(const char* model, Vector& pivot)
{
    const Kind* k = KindOf(model);
    if (!k)
        return false;
    pivot = k->pivot;
    return true;
}

void TramLever::SetYellowMovable(bool on)
{
    g_YellowMovable.store(on, std::memory_order_release);
}

float TramLever::YellowTilt(int entity)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    return entity > 0 && g_On && g_HaveDrawn && g_DrawnProp == entity && g_Near.prop == entity && g_Near.kind == &kYellow
        ? g_Drawn * kYellow.throwDeg - kYellow.restDeg : -kYellow.restDeg;   // others: at stop, no jump as one comes in reach
}

bool TramLever::Now(Game* game, Pose& p)
{
    int prop = 0;
    const Kind* kind = nullptr;
    float lever = 0.f;
    {
        std::lock_guard<std::recursive_mutex> lock(g_Lock);
        if (!g_On || !g_HaveDrawn || !g_Near.prop || g_DrawnProp != g_Near.prop)
            return false;
        prop = g_Near.prop;
        lever = g_Drawn;
        kind = g_Near.kind;
        p.stuck = g_Stuck;
        p.yellow = kind == &kYellow;
    }
    C_BaseEntity* ent = nullptr;
    Vector o{};
    if (!game || !ClientFrame(game, prop, ent, o, p.ang, p.hF, p.hR, p.hU))
        return false;
    auto dir = [&](const Vector& v) { return p.hF * v.x - p.hR * v.y + p.hU * v.z; };
    p.index = prop;
    p.pivot = o + dir(kind->pivot);
    p.axis = p.bar = p.hF;
    p.out = dir(ArmDir(*kind, lever));
    p.grip = p.pivot + p.out * kind->arm;
    return true;
}

float TramLever::HandDist(int hand)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    if (hand < 0 || hand > 1 || !g_HandOk[hand])
        return 1e9f;
    const Kind& k = *g_Near.kind;
    return (g_Hand[hand] - (k.pivot + ArmDir(k, g_Drawn) * k.arm)).Length();
}

void TramLever::Grab(int hand)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    g_Held[hand] = g_NewGrab[hand] = true;
    g_Feel[hand] = Feel::None;
    g_Rub[hand] = 0.f;
    if (!g_Held[1 - hand])
    {
        const int l = NearestLevel(g_Drawn);
        g_Spot = fabsf(g_Drawn - LevelLever(l)) <= kSpotOut ? l : kNoSpot;   // no clunk for the step it already stands on
        g_RubWay = 0.f;
    }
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
    Game::logMsg("Tram lever: %s hand off it (lever %.2f, tram set to %.0f %%)", hand == 0 ? "left" : "right", g_Drawn,
        (g_Ask ? g_AskSpeed : g_Set) * 100.f);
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

float TramLever::TakeRub(int hand)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    const float r = g_Rub[hand];
    g_Rub[hand] = 0.f;
    return r;
}

C_BaseEntity* TramLever::Frame(Game* game, bool newPoses, const Vector& body, const Vector hands[2], const bool ok[2], float yawToCome)
{
    int prop = 0;
    const Kind* kind = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(g_Lock);
        if (!g_On)
            return nullptr;
        prop = g_Near.prop;
        kind = g_Near.kind;
    }
    C_BaseEntity* ent = nullptr;
    Vector o{}, f{}, r{}, u{};
    QAngle ang{};
    if (!prop || (kind == &kOrange && !PoseArrayOk()) || !ClientFrame(game, prop, ent, o, ang, f, r, u))
    {
        std::lock_guard<std::recursive_mutex> lock(g_Lock);
        g_HaveDrawn = false;
        return nullptr;
    }
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    if (g_Near.prop != prop)
        return nullptr;   // another tram since: next frame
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
            Vector at = hands[h];
            if (g_Held[h])
            {
                // The view turns after the tram with a delay, and the hands with it: in a
                // bend a still hand swung over the lever and changed the speed back and forth.
                const float a = yawToCome / 57.29578f, c = cosf(a), s = sinf(a);
                const Vector b = at - body;
                at.x = body.x + b.x * c - b.y * s;
                at.y = body.y + b.x * s + b.y * c;
            }
            const Vector d = at - o;
            g_Hand[h] = Vector(d.Dot(f), -d.Dot(r), d.Dot(u));
            if (g_Held[h] && g_NewGrab[h])
            {
                g_NewGrab[h] = false;
                g_Off[h] = g_Drawn - HandLever(g_Hand[h]);
                if (!g_Held[1 - h] || g_NewGrab[1 - h])
                    g_Level = NearestLevel(rest);   // a grab alone changes no speed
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
            LeverFeel(was, g_Drawn, dt);
            // The lever follows the hand, the speed goes in steps; let go, the
            // lever eases to its step (rest).
            const int level = LevelAt(g_Drawn, g_Level);
            if (level != g_Level)
            {
                g_Level = level;
                g_Ask = true;
                g_AskSpeed = LevelSpeed(level);
            }
        }
        if (!n || g_Stuck)
            g_Drawn += (rest - g_Drawn) * (1.f - expf(-dt / 0.12f));
    }
    if (first)
    {
        const Vector g = kind->pivot + ArmDir(*kind, g_Drawn) * kind->arm;
        const Vector w = o + f * g.x - r * g.y + u * g.z;
        Game::logMsg("Tram lever: tram prop %d (%s) drawn by the mod, lever %.2f at (%.1f %.1f %.1f), tram yaw %.1f", prop, kind->model, g_Drawn,
            w.x, w.y, w.z, ang.y);
    }
    if (kind == &kYellow)
        return nullptr;   // its lever is turned as it is drawn (YellowTilt)
    WritePose(ent, g_Drawn);
    return first || fabsf(g_Drawn - was) > 0.001f ? ent : nullptr;
}

void TramLever::AfterGamePose(void* clientEnt)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    if (!g_On || !g_HaveDrawn || !g_DrawnProp || !g_Game || g_Near.prop != g_DrawnProp || g_Near.kind != &kOrange)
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
        for (int i = 1; i < kMaxEdicts; ++i)
        {
            void* e = game->ServerEntityByIndex(i);
            const void* m = e ? DataMapOf(e) : nullptr;
            if (!m || !DataMapChainHas(m, "CBasePropTrain"))
                continue;
            C_BaseEntity* ce = game->GetClientEntity(i);
            const char* model = ce ? game->GetEntityModelName(ce) : nullptr;
            const Kind* kind = KindOf(model);
            if (!kind || (kind == &kYellow && !g_YellowMovable.load(std::memory_order_acquire)))
                continue;
            uint32_t parent = 0xFFFFFFFFu;
            if (!ReadAt(e, FindField(m, "m_hMoveParent", kFieldEHandle), parent) || parent == 0xFFFFFFFFu)
                continue;
            const int ti = static_cast<int>(parent & kHandleEntityMask);
            void* t = game->ServerEntityByIndex(ti);
            const void* tm = t ? DataMapOf(t) : nullptr;
            if (tm && DataMapChainHas(tm, "CFuncTrackTrain"))
                g_Trams.push_back({ i, ti, kind });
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
    // Stopped halfway an eased turn: the turn speed written last must not stay on, or the train keeps turning on
    // the spot, off its track (user 2026-12-23, bm_c2a2a: > 90 degrees after a stop in a bend).
    if (g_EasedTrain == train && fabsf(speed) < 0.01f)
    {
        g_EasedTrain = nullptr;
        const int velOff = FindField(tm, "m_vecAngVelocity", kFieldVector);
        float vel[3]{};
        if (velOff > 0 && ReadAt(train, velOff, vel) && (vel[0] != 0.f || vel[1] != 0.f || vel[2] != 0.f))
        {
            Game::logMsg("Tram turn: stopped halfway an eased turn, turn speed %.2f %.2f %.2f deg/s cleared", vel[0], vel[1], vel[2]);
            const float none[3]{};
            WriteAt(train, velOff, none);
        }
    }
    ReadAt(propEnt, FindField(prm, "m_bTrainDisabled", kFieldBoolean), off);
    // Without acceleration the game keeps the wanted speed unsigned and the
    // speed itself changes at once: go by that.
    const bool accel = velType == 1;
    const bool fresh = s_train != train;
    // A level change forgets the wanted speed, the tram drives on: by its speed until one is set.
    static bool s_forgot = false;
    if (fresh)
        s_forgot = desired == 0.f && fabsf(speed) > 1.f;
    else if (desired != 0.f || fabsf(speed) <= 1.f)
        s_forgot = false;
    // A wanted speed the tram does not follow: bm_c2a2a's is lowered in with "back 33 %" set by the game and stands
    // still (user 2026-12-24: the lever starts at -1). Standing for a second with no hand on it: the lever goes by the
    // tram itself, until it drives or another speed is set.
    static bool s_idle = false;
    static float s_idleWant = 0.f;
    static ULONGLONG s_stillMs = 0;
    if (fresh || fabsf(speed) > 1.f || desired == 0.f || fabsf(desired - s_idleWant) > 0.5f)
    {
        s_idle = false;
        s_idleWant = desired;
        s_stillMs = now;
    }
    else if (!s_idle && accel && !g_Ask && !g_Held[0] && !g_Held[1] && now - s_stillMs > 1000)
    {
        s_idle = true;
        Game::logMsg("Tram lever: tram %d stands still, though set to %.0f of %.0f: lever at stop", g_Near.train, desired, top);
    }
    auto share = [&]() { return std::clamp((accel && !s_idle && !(s_forgot && desired == 0.f) ? desired : speed) / top, -1.f, 1.f); };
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
    if (fabsf(want - g_Set) > 0.002f)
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
        s_forgot = s_idle = false;
        s_idleWant = desired;
        s_stillMs = now;
        g_Set = share();
        static int s_logs = 0;
        if (s_logs++ < 80)
            Game::logMsg("Tram lever: tram %d told %.0f %% (now %.0f, set %.0f of %.0f)%s", g_Near.train, want * 100.f, speed, desired, top,
                waiting ? ", stops before it turns round" : "");
    }
    if (!held && !waiting)
        g_Ask = false;    // let go, and the tram has it: it drives on
}

bool TramLever::Pinned()
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    return g_Pinned;
}

bool TramLever::PinSlide(Game* game, const Vector& body, Vector& moved)
{
    static int s_prop = 0;      // s_at is on this tram (0 = none yet)
    static Vector s_at{};
    moved = Vector(0.f, 0.f, 0.f);
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    C_BaseEntity* ent = nullptr;
    Vector o{}, f{}, r{}, u{};
    QAngle ang{};
    if (!g_Pinned || !ClientFrame(game, g_PinProp, ent, o, ang, f, r, u))
    {
        s_prop = 0;
        return false;
    }
    const Vector d = body - o;
    const Vector at(d.Dot(f), -d.Dot(r), 0.f);
    if (s_prop == g_PinProp)
        moved = f * (at.x - s_at.x) - r * (at.y - s_at.y);
    moved.z = 0.f;
    s_prop = g_PinProp;
    s_at = at;
    return true;
}

// A rail tram: its train carries a prop_train_* (CBasePropTrain). Lifts, the slammer pistons of bm_c2a3b and much else are
// func_tracktrain too: whoever stepped or jumped off one of those was put back on it every tick (user 2027-01-02, flattened).
static bool IsRailTram(Game* game, void* train, const void* map)
{
    static const void* s_train = nullptr;   // game thread
    static ULONGLONG s_ms = 0;
    static bool s_is = false;
    const ULONGLONG now = GetTickCount64();
    if (s_train == train && now - s_ms < 1000)
        return s_is;
    s_train = train;
    s_ms = now;
    s_is = false;
    uint32_t h = 0xFFFFFFFFu;
    ReadAt(train, FindField(map, "m_hMoveChild", kFieldEHandle), h);
    for (int n = 0; n < 128 && h != 0xFFFFFFFFu && !s_is; ++n)
    {
        void* child = game->ServerEntityByIndex(static_cast<int>(h & kHandleEntityMask));
        const void* cm = child ? DataMapOf(child) : nullptr;
        s_is = cm && DataMapChainHas(cm, "CBasePropTrain");
        if (!cm || !ReadAt(child, FindField(cm, "m_hMovePeer", kFieldEHandle), h))
            break;
    }
    static const void* s_told = nullptr;
    if (s_told != train)
    {
        s_told = train;
        static int s_logs = 0;
        if (s_logs++ < 20)
            Game::logMsg("Tram hold: the player stands on %s", s_is ? "a rail tram" : "a train that is no rail tram (lift, piston): left to the game");
    }
    return s_is;
}

void TramLever::HoldRider(Game* game, void* player, bool walking)
{
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    const bool wasPinned = g_Pinned;
    g_Pinned = false;                      // until the end of the pin below
    static Vector s_pin{};                 // the pinned place, prop's frame
    static SetLocalOriginFn s_set = nullptr;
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
            s_set = reinterpret_cast<SetLocalOriginFn>(base + Offsets::kServerSetLocalOriginRva);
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
    if (tram && !IsRailTram(game, tram, tm))
        tram = nullptr;
    const bool held = (g_Held[0] || g_Held[1]) && g_On && g_Near.prop && !walking;
    // Off its floor for a moment while pinned (a bump): still on it.
    static int s_air = 0;
    if (tram)
        s_air = 0;
    else if (wasPinned && held && ground == 0xFFFFFFFFu && parent == 0xFFFFFFFFu && ++s_air <= 10)
    {
        tram = game->ServerEntityByIndex(g_Near.train);
        tm = tram ? DataMapOf(tram) : nullptr;
    }
    Vector to{};
    float ta[3]{};
    if (!tram || !tm || !ReadAt(tram, FindField(tm, "m_vecAbsOrigin", kFieldPositionVector), to)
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
    // The player's box stays upright: on a tipped floor its corner (half width
    // 16) sits this much lower than its middle.
    const float corner = u.z > 0.5f ? 16.f * (fabsf(u.x) + fabsf(u.y)) / u.z : 16.f;
    const float lift = corner > 0.1f ? corner + 0.5f : 0.f;
    const Kind& kind = game->ServerEntityByIndex(g_Near.train) == tram ? *g_Near.kind : kOrange;
    static float s_rest = kOrange.floor;   // height on the level floor
    static const void* s_restTram = nullptr;
    static float s_restZ = 0.f;            // the height now, and since when it is that
    static ULONGLONG s_restMs = 0;
    static ULONGLONG s_leftMs = 0;         // last put somewhere here
    const bool onFloor = ground != 0xFFFFFFFFu && corner < 0.1f && fabsf(vel.z) < 1.f;
    if (s_restTram != tram)
    {
        s_restTram = tram;
        s_rest = kind.floor;
        s_restMs = now;
        s_restZ = at.z;
    }
    if (!onFloor || fabsf(at.z - s_restZ) > 0.05f)
    {
        s_restMs = now;
        s_restZ = at.z;
    }
    // Only once settled: the game says "on the ground" from 2 u above the floor, so a player just landing gave a
    // floor up to 2 u too high, and a hand on the lever then lifted them there every tick while the game pulled them
    // down again (user 2026-12-23: spazzing up and down on some trams). Lower counts always, the game never lets a
    // player sink into the floor; higher never from a height just put here: that climbed 0.5 u a go until the
    // player was in the air and the tram drove off (user 2026-12-22).
    else if (now - s_restMs > 150 && fabsf(at.z - s_rest) > 0.05f && (at.z < s_rest || now - s_leftMs > 1000))
    {
        static int s_floorLogs = 0;
        if (s_floorLogs++ < 20)
            Game::logMsg("Tram hold: floor at %.2f on the tram (was taken as %.2f)", at.z, s_rest);
        s_rest = at.z;
    }
    // A hand on the lever: held to one place on the tram. The console wedged the
    // player's box in turns and on slopes (user 2026-12-22: shoved 6-18 u, walked
    // back in by roomscale, over and over).
    void* prop = held ? game->ServerEntityByIndex(g_Near.prop) : nullptr;
    const void* prm = prop ? DataMapOf(prop) : nullptr;
    Vector po{};
    float pa[3]{};
    if (prm && game->ServerEntityByIndex(g_Near.train) == tram
        && ReadAt(prop, FindField(prm, "m_vecAbsOrigin", kFieldPositionVector), po)
        && ReadAt(prop, FindField(prm, "m_angAbsRotation", kFieldVector), pa))
    {
        Vector pf{}, pr{}, pu{};
        QAngle::AngleVectors(QAngle(pa[0], pa[1], pa[2]), &pf, &pr, &pu);
        const Vector pd = me - po;
        const Vector on(pd.Dot(pf), -pd.Dot(pr), pd.Dot(pu));
        const float dt = wasPinned ? std::min(0.1f, (now - s_ms) / 1000.f) : 0.f;
        if (!wasPinned || g_PinProp != g_Near.prop)
            s_pin = on;
        if (s_pin.y < kind.pinFrontY)
            s_pin.y = std::min(kind.pinFrontY, s_pin.y + kPinEaseHu * dt);
        Vector w = po + pf * s_pin.x - pr * s_pin.y + pu * on.z;
        const float z = (w - to).Dot(u);
        if ((z < s_rest + corner - 0.1f || z > s_rest + corner + 1.f) && fabsf(s_rest + lift - z) < 12.f)
            w += u * (s_rest + lift - z);
        const float off = (w - me).Length();
        if (off > 0.05f && !MovePlayer(s_set, player, w))
            s_state = -1;
        static int s_pinLogs = 0;
        if (s_pinLogs < 60 && (!wasPinned || off > 2.f))
        {
            ++s_pinLogs;
            Game::logMsg("Tram hold: %s at (%.1f %.1f) by the lever, was %.1f u off, pitch %.1f", wasPinned ? "put back" : "player held",
                s_pin.x, s_pin.y, off, ta[0]);
        }
        g_PinProp = g_Near.prop;
        g_Pinned = true;
        const Vector wd = w - to;
        s_at = Vector(wd.Dot(f), -wd.Dot(r), wd.Dot(u));
        s_me = w;
        s_to = to;
        s_tram = tram;
        s_ms = s_leftMs = now;
        s_run = 0;
        return;
    }
    const Vector ride = to - s_to;
    const float rode = ride.Length();
    if (s_tram == tram && rode < 0.05f)
        return;   // no server tick since, or standing still
    const bool follows = s_tram == tram && now - s_ms < 250 && rode < 40.f;
    // Left behind: the tram went on, the player did not, their own walking aside
    // (roomscale walks after the head at 60 u/s and up).
    float speed = 0.f;
    ReadAt(tram, FindField(tm, "m_flSpeed", kFieldFloat), speed);
    const float tick = fabsf(speed) > 1.f ? std::min(0.05f, rode / fabsf(speed)) : 0.f;
    const Vector went = me - s_me - Vector(vel.x * tick, vel.y * tick, 0.f);
    const bool left = follows && rode > 0.1f && went.Dot(ride) < 0.25f * rode * rode;
    s_tram = tram;
    s_to = to;
    s_ms = now;
    static float s_backed = 0.f;           // stepped back so far on this slope
    if (left && s_run < 200)
    {
        // Up off the tipping floor, and toward the middle of the tram, clear of
        // the console (or the railing, tipping the other way): 9 u does at 18 deg.
        constexpr float kBack = 2.f, kBackMax = 9.f;
        if (now - s_leftMs > 1000)
            s_backed = 0.f;
        s_leftMs = now;
        Vector put = s_at;
        if (s_backed < kBackMax)
        {
            put.x += put.x > kind.middle ? -kBack : kBack;
            s_backed += kBack;
        }
        put.z = std::max(put.z, s_rest + lift);
        const Vector w = to + f * put.x - r * put.y + u * put.z;
        if (!MovePlayer(s_set, player, w))
            s_state = -1;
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
        s_run = 0;
    s_at = at;
    s_me = me;
}

// CFuncTrackTrain points itself along the track ahead of it in its direction of
// travel and sets the angular velocity that gets it there within one tick (SDK
// trains.cpp UpdateOrientationAtPathTracks, DoUpdateOrientation). In a bend the
// track behind lies up to ~10 degrees off the one ahead: each change of
// direction snapped the tram (3 and 6 degrees in one frame, headless bm_c2a2a
// 2026-12-23), and the view swung after it. A jump in the wanted angle goes into
// an offset that dies out; a steady bend has no jumps and stays the game's.
// Has to run right after Next: the turn is applied later in that same tick (a
// write between ticks came too late).
void TramLever::EaseTurn(Game* game, void* train)
{
    constexpr float kJumpDeg = 1.f;        // per tick; a bend at full speed turns up to 0.6
    constexpr float kOmega = 5.f;          // 1/s, critically damped: 10 degrees peak at ~18 deg/s, gone in ~1.2 s
    static const void* s_train = nullptr;
    static ULONGLONG s_ms = 0;
    static float s_want[2]{}, s_off[2]{}, s_rate[2]{};   // pitch, yaw: wanted angle, offset still to go, its speed
    std::lock_guard<std::recursive_mutex> lock(g_Lock);
    // The last tick of a stop: Next has written all that was still to be eased as one tick's turn, and the train keeps
    // that turn speed for its last half second (~230 deg/s, 110 degrees). Here and not in ServerTick alone: the player
    // may just have left the train (headless 2026-12-24). It stays a few degrees short, as it does while easing.
    if (g_EasedTrain && g_EasedTrain == train)
    {
        const void* m = DataMapOf(train);
        const int at = m && DataMapChainHas(m, "CFuncTrackTrain") ? FindField(m, "m_vecAngVelocity", kFieldVector) : -1;
        float left = 1.f, turn[3]{};
        if (at > 0 && ReadAt(train, FindField(m, "m_flSpeed", kFieldFloat), left) && left == 0.f && ReadAt(train, at, turn))
        {
            g_EasedTrain = nullptr;
            const float none[3]{};
            WriteAt(train, at, none);
            Game::logMsg("Tram turn: stopped halfway an eased turn, turn speed %.2f %.2f %.2f deg/s dropped in the last tick",
                turn[0], turn[1], turn[2]);
            return;
        }
    }
    // The yellow train never reverses, and at its speed a plain bend turns more than kJumpDeg a tick.
    if (!bmvr::g_TramEaseTurn || !game || !train || !g_On || !g_Near.train || g_Near.kind != &kOrange || game->ServerEntityByIndex(g_Near.train) != train)
        return;
    const void* tm = DataMapOf(train);
    const int velOff = tm ? FindField(tm, "m_vecAngVelocity", kFieldVector) : -1;
    float cur[3]{}, vel[3]{}, speed = 0.f;
    if (!tm || velOff <= 0 || !DataMapChainHas(tm, "CFuncTrackTrain")
        || !ReadAt(train, FindField(tm, "m_flSpeed", kFieldFloat), speed)
        || !ReadAt(train, FindField(tm, "m_angAbsRotation", kFieldVector), cur) || !ReadAt(train, velOff, vel))
    {
        s_train = nullptr;
        return;
    }
    if (speed == 0.f)
        return;   // Next set nothing
    const ULONGLONG now = GetTickCount64();
    const bool follows = s_train == train && now - s_ms < 250;
    const float dt = game->TickInterval();
    bool write = false;
    for (int i = 0; i < 2; ++i)
    {
        const float turn = vel[i] * dt;    // what the game wants done in the next tick
        if (!follows)
        {
            s_want[i] = cur[i];
            s_off[i] = s_rate[i] = 0.f;
        }
        const float want = cur[i] + turn;
        const float jump = remainderf(want - s_want[i], 360.f);
        s_want[i] = want;
        if (fabsf(turn) < 0.01f)           // there, or stopped
        {
            s_off[i] = s_rate[i] = 0.f;
            continue;
        }
        if (fabsf(jump) > kJumpDeg)
        {
            static int s_logs = 0;
            if (s_logs++ < 60)
                Game::logMsg("Tram turn: %s jump of %.1f deg eased", i ? "yaw" : "pitch", jump);
            s_off[i] += jump;
        }
        if (s_off[i] == 0.f)
            continue;
        s_rate[i] -= (2.f * kOmega * s_rate[i] + kOmega * kOmega * s_off[i]) * dt;
        s_off[i] += s_rate[i] * dt;
        if (fabsf(s_off[i]) < 0.02f)
            s_off[i] = s_rate[i] = 0.f;
        vel[i] = (turn - s_off[i]) / dt;
        write = true;
    }
    if (write)
    {
        WriteAt(train, velOff, vel);
        g_EasedTrain = train;
    }
    else if (g_EasedTrain == train)
        g_EasedTrain = nullptr;   // the game's own turn again
    s_train = train;
    s_ms = now;
}
