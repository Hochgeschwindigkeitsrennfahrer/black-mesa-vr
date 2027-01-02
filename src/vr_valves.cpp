// Physical valves (bmvr::ValvesByHand(); levers: LeversByHand()): grip a valve wheel
// (momentary_rot_button) with either hand and turn it by hand instead of
// holding Use. The glove stays on the rim and turns with the wheel (as on
// ladder rungs). Wheels that spin back on their own (returnspeed) keep their
// position only while a hand holds them: re-gripping hand over hand needs
// the other hand on the wheel meanwhile.
//
// Client (VR::PhysicalValveStep, CreateMove): grab / release per hand and
// the angle each holding hand turned round the wheel's axis since the last
// tick. Server half (VR::PhysicalValveServerTick, also from CreateMove): the
// valve list near the player, and the wheel driven through its own
// SetPosition input, so its Position / OnFullyOpen / OnFullyClosed outputs
// fire as with Use. Approach after HL2VR (CMomentaryRotButton::StartHandGrab /
// HandMoveThink / GetGrabDirection, server buttons.cpp); BM's class is not
// changed, so its fields are read by name from its datamap.
#include "bmvr_prof.h"
#include "vr.h"
#include "vr_heavy_props.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "offsets.h"

#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include "vr_engine_offhand.h"
#include "vr_button_models.h"
#include "vr_prop_smash.h"
#include "vr_ladder_rungs.h"
#include "vr_finger_fit.h"
#include "vr_tram.h"
#include "vr_hand_way.h"
#include "vr_mounted_gun.h"
#include "vr_cart.h"
#include "vr_mag_reload.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

namespace
{
    constexpr int kSfToggle = 32;            // SF_BUTTON_TOGGLE: stays where left
    constexpr int kSfUseActivates = 1024;    // SF_BUTTON_USE_ACTIVATES: the player can turn it
    constexpr int kSfDoorUseOpens = 256;     // SF_DOOR_USE_OPENS: a lever pivot that is itself the Use target
    constexpr int kSfRotateRoll = 64;        // SF_DOOR_ROTATE_ROLL
    constexpr int kSfRotatePitch = 128;      // SF_DOOR_ROTATE_PITCH
    using ServerDataMap::kFieldFloat; using ServerDataMap::kFieldVector; using ServerDataMap::kFieldInteger; using ServerDataMap::kFieldString; using ServerDataMap::kFieldCustom;
    using ServerDataMap::kFieldBoolean; using ServerDataMap::kFieldEmbedded; using ServerDataMap::kFieldPositionVector; using ServerDataMap::kFieldEHandle;
    constexpr float kNearHu = 192.f;         // valves published to the client within this of the player
    constexpr float kReleaseHu = 24.f;       // controller this farthest off its pin lets go
    constexpr float kLeverGrabHu = 7.f;      // hand this close to a lever's grip point grabs it
    constexpr float kLeverFinish = 0.75f;    // let go past this share of the throw: it finishes (was 0.85: let-gos at 0.79 / 0.83 sprang back, user 2026-12-08)
    constexpr int kTsAtTop = 0;              // m_toggle_state TS_AT_TOP (thrown)
    constexpr int kTsAtBottom = 1;           // m_toggle_state TS_AT_BOTTOM (closed)

    // Server -> client: valves near the player, this tick.
    struct LeverPoseNow
    {
        Vector origin{}, f{}, r{}, u{};   // the handle prop
        Vector grip{}, bar{};
    };
    // A vector's (x forward, y left, z up) world direction in a frame.
    Vector InFrame(const Vector& f, const Vector& r, const Vector& u, const Vector& v) { return f * v.x - r * v.y + u * v.z; }
    LeverPoseNow LeverPoseAt(const LeverChain& c, float deg)
    {
        float a[3] = { c.ang[0], c.ang[1], c.ang[2] };
        a[c.comp] = deg;
        Vector lf{}, lr{}, lu{};
        QAngle::AngleVectors(QAngle(a[0], a[1], a[2]), &lf, &lr, &lu);
        const Vector f = InFrame(c.pF, c.pR, c.pU, lf), r = InFrame(c.pF, c.pR, c.pU, lr), u = InFrame(c.pF, c.pR, c.pU, lu);
        LeverPoseNow p;
        p.origin = c.pivot + InFrame(f, r, u, c.cO);
        p.f = InFrame(f, r, u, c.cF);
        p.r = InFrame(f, r, u, c.cR);
        p.u = InFrame(f, r, u, c.cU);
        p.grip = p.origin + p.f * c.gripL[0] + p.r * c.gripL[1] + p.u * c.gripL[2];
        p.bar = p.f * c.barL[0] + p.r * c.barL[1] + p.u * c.barL[2];
        return p;
    }

    // The held point moved along the bar (a Xen stick is held anywhere on its red handle).
    void SlideGrip(LeverChain& c, float along)
    {
        for (int k = 0; k < 3; ++k)
            c.gripL[k] += c.barL[k] * along;
    }

    struct ValveInfo
    {
        LeverChain chain;    // lever with a handle prop on a pivot
        int index = 0;
        Vector origin{};
        Vector axis{};       // world axis the wheel turns round (unit)
        float axisDeg = 0.f; // its angle about that axis
        float pos = 0.f;     // 0..1 along its travel
        float radius = 0.f;  // rim radius (collision bounds, in the wheel's plane)
        float depth = 0.f;   // half thickness along the axis
        float rimLine = 0.f; // wheel: radius of the rim tube's centre line (0 = radius - 2)
        bool knob = false;   // wheel: a dial knob, turned by the wrist (WheelModel::knob); bar = its ridge
        bool locked = false;
        bool lever = false;  // a lever (pivot + handle), not a wheel
        bool stick = false;  // lever: a stick handle, the fist round the stick (else round a bar along the axis)
        bool xen = false;    // lever: a Xen stick, a bump throws it
        float bumpDeg = 0.f; // ... which way about axis (its throw, signed; 0 = thrown, moving or held: a bump does nothing)
        int model = -1;      // lever: kLeverModels index (grip tuning)
        Vector grip{};       // lever: the handle's grip point now (world)
        Vector bar{};        // lever: the line the fist closes round now (world, from the handle's model)
        Vector hF{}, hR{}, hU{};   // lever: the handle prop's own axes now (from its angles); door: the door's
        bool door = false;   // a door (PhysicalDoors): origin = hinge, axis = up, model = kDoorTuneBase + kDoorModels index
        float handleDeg = 0.f;   // door: its handle's turn now (deg down)
        float doorRel = 0.f;     // door: its yaw off shut now (deg)
        float doorLo = 0.f, doorHi = 0.f;      // door: its open range (yaw off shut)
        float doorPitch = 0.f, doorRoll = 0.f; // door: its other two angles
        bool doorStuck = false;  // door: held, but moving by itself / locked at the grab (the hand only holds)
        bool tram = false;       // a rail tram's speed lever (vr_tram.cpp)
        bool gun = false;        // a mounted gun by its handles (vr_mounted_gun.cpp)
        bool cart = false;       // the sample cart by its handlebars (vr_cart.cpp)
        bool slide = false;      // a handle pushed straight along axis (HandCtl; lever is set too)
        bool latch = false;      // ... a door's or locker's latch
        float travel = 0.f;      // slide: this far (u) for pos 0..1; twist console: this much wrist (deg)
    };
    // A door held by its handle, as the hand has it: the press, whether the latch is free (it depends on the presses
    // before), and the yaw off shut it is held at (client prediction, sent absolute).
    struct HeldDoorIn { int index = 0; float handleDeg = 0.f; bool latchFree = false; float rel = 0.f; };
    // Client -> server: what each hand holds and the turn not yet applied.
    struct Shared
    {
        std::mutex lock;
        std::vector<ValveInfo> infos;
        int held[2] = { 0, 0 };
        int pendingIndex = 0;     // one valve turns per tick (both hands on it = averaged)
        float pendingDeg = 0.f;
        int leverIndex[2] = { 0, 0 };   // per hand: the lever it holds, and the pivot angle it holds it at
        float leverWant[2] = { 0.f, 0.f };   // (client prediction, sent absolute, as doorRel)
        int buzz = 0;             // locked / disabled wheel turned: buzz the hands on it
        HeldDoorIn door[2];       // doors whose handle a hand holds: both hands on one = the first entry only
        int pushIndex = 0;        // door an open hand pushes (off shut only), and the turn not yet applied
        float pushDeg = 0.f;
        int pushBy = 0;           // ... and what pushes it: 0 / 1 left / right hand, 2..4 the gun's grip, middle, muzzle
        float barKick = 0.f;      // deg/s the bar was struck with (barIndex's door), once per press
        int hitIndex = 0;         // door an open hand bumped into (off shut), and the speed that gives it (deg/s), once per touch
        float hitVel = 0.f;
        int throwIndex[2] = {};   // per hand: door whose handle was just let go, and the speed it swings on with (deg/s), once per release
        float throwVel[2] = {};
        int barIndex = 0;         // push-bar door whose bar a hand / the gun presses in, and how far (0..1)
        float barPress = 0.f;
        int bumpIndex = 0;        // Xen lever a hand or the gun just bumped, once per touch
    } g_Shared;

    // Levers drawn by the mod (VR::LeverDrawPoses): held ones, and let go until they are still.
    struct LeverDrawn
    {
        LeverChain chain;
        float deg = 0.f, lastDeg = 0.f;      // drawn, and the server's last
        double changeT = 0.0, frameT = 0.0;
        bool held = false;
    };
    std::mutex g_LeverDrawnMutex;
    std::map<int, LeverDrawn> g_LeverDrawn;   // by pivot

    // Server entities the hands turn (valve wheels, lever buttons), for the
    // ObjectCaps hooks (VR::ValveObjectCaps): rebuilt with the once-a-second
    // scan; a stale entry only costs that entity its Use for up to a second.
    constexpr int kHandOnlyMax = 64;
    std::atomic<const void*> g_HandOnly[kHandOnlyMax]{};
    std::atomic<int> g_HandOnlyKind[kHandOnlyMax]{};   // 0 a valve (ValvesBy), 1 a lever (LeversBy)
    std::atomic<int> g_HandOnlyCount{ 0 };
    // Buttons a finger or a flat hand can press (VR::ButtonObjectCaps); the
    // once-a-second button scan.
    constexpr int kHandButtonMax = 512;
    std::atomic<const void*> g_HandButton[kHandButtonMax]{};
    std::atomic<int> g_HandButtonCount{ 0 };
    // The jammed crowbar's button while a hand is at the bar: the trigger grabs there, no Use (JammedCrowbarStep).
    std::atomic<const void*> g_JammedCrowbarNear{ nullptr };
    std::atomic<bool> g_JammedCrowbarAt[2]{};   // this hand is at / on the bar: its grip and trigger are the grab
    // Doors the hands open, for VR::DoorObjectCaps; same scan.
    constexpr int kHandDoorMax = 256;
    std::atomic<const void*> g_HandDoor[kHandDoorMax]{};
    std::atomic<int> g_HandDoorCount{ 0 };

    // Client entities of owned levers that are no wall for the hand / gun
    // traces (VR::IsLeverBox): pivot, Use button, handle, cover door; rebuilt
    // every tick.
    constexpr int kLeverBoxMax = 64;
    std::atomic<const void*> g_LeverBox[kLeverBoxMax]{};
    std::atomic<int> g_LeverBoxCount{ 0 };
    // Middles of the blasting machines on the map (VR::PlungerAhead).
    struct { std::mutex lock; std::vector<Vector> at; } g_Plungers;
    // Client entities of the doors a hand holds by the handle (VR::IsHeldDoor); rebuilt every tick.
    std::atomic<const void*> g_HeldDoorEnt[2]{};
    // Client entities of the push buttons the finger presses (small ones, and
    // big Use boxes pressed at their drawn buttons: ModelZones), no wall
    // for the hand / gun traces either (VR::IsButtonBox); rebuilt every tick
    // by PhysicalButtonServerTick.
    constexpr int kButtonBoxMax = 64;
    std::atomic<const void*> g_ButtonBox[kButtonBoxMax]{};
    std::atomic<int> g_ButtonBoxCount{ 0 };

    // Field offsets of the CMomentaryRotButton datamap chain (by name).
    struct Fields
    {
        const void* map = nullptr;
        bool ok = false;
        int moveAng = -1, moveDist = -1, start = -1, returnSpeed = -1, speed = -1;
        int locked = -1, disabled = -1, spawnflags = -1, angRotation = -1, absOrigin = -1, lastUsed = -1;
        int mins = -1, maxs = -1;   // CCollisionProperty m_vecMins / m_vecMaxs (entity offset)
    } g_Fields;

    using ServerDataMap::Vfn;
    using ServerDataMap::DataMapOf;
    using ServerDataMap::DataMapClass;
    using ServerDataMap::FindField;
    using ServerDataMap::FindEmbedded;
    using ServerDataMap::FindCollisionBounds;

    bool IsValveClass(const void* map)
    {
        bool is = false;
        BMVR_TRY
        {
            const char* n = DataMapClass(map);
            is = n && std::strcmp(n, "CMomentaryRotButton") == 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { is = false; }
        return is;
    }

    void ResolveFields(const void* map)
    {
        if (g_Fields.map == map)
            return;
        Fields f;
        f.map = map;
        f.moveAng = FindField(map, "m_vecMoveAng", kFieldVector);
        f.moveDist = FindField(map, "m_flMoveDistance", kFieldFloat);
        f.start = FindField(map, "m_start", kFieldVector);
        f.returnSpeed = FindField(map, "m_returnSpeed", kFieldFloat);
        f.speed = FindField(map, "m_flSpeed", kFieldFloat);
        f.locked = FindField(map, "m_bLocked", kFieldBoolean);
        f.disabled = FindField(map, "m_bDisabled", kFieldBoolean);   // optional
        f.spawnflags = FindField(map, "m_spawnflags", kFieldInteger);
        f.angRotation = FindField(map, "m_angRotation", kFieldVector);
        f.absOrigin = FindField(map, "m_vecAbsOrigin", kFieldPositionVector);
        f.lastUsed = FindField(map, "m_lastUsed", kFieldInteger);
        FindCollisionBounds(map, f.mins, f.maxs);
        f.ok = f.moveAng > 0 && f.moveDist > 0 && f.start > 0 && f.returnSpeed > 0 && f.speed > 0 && f.locked > 0
            && f.spawnflags > 0 && f.angRotation > 0 && f.absOrigin > 0 && f.lastUsed > 0 && f.mins > 0 && f.maxs > 0;
        g_Fields = f;
        Game::logMsg("Physical valves: CMomentaryRotButton fields %s (moveAng 0x%X moveDist 0x%X start 0x%X returnSpeed 0x%X speed 0x%X "
            "locked 0x%X disabled 0x%X spawnflags 0x%X angRotation 0x%X absOrigin 0x%X lastUsed 0x%X mins 0x%X maxs 0x%X)",
            f.ok ? "ok" : "MISSING: physical valves off", f.moveAng, f.moveDist, f.start, f.returnSpeed, f.speed,
            f.locked, f.disabled, f.spawnflags, f.angRotation, f.absOrigin, f.lastUsed, f.mins, f.maxs);
    }

    // One wheel's state as the server sees it.
    struct WheelState
    {
        bool ok = false;
        int spawnflags = 0;
        int axis = 1;          // angle component: 0 pitch, 1 yaw, 2 roll
        float scale = 1.f;     // GetPos sign (-1 when the move angle is negative)
        float moveDist = 0.f;
        float returnSpeed = 0.f;
        float startDeg = 0.f;
        float deg = 0.f;
        bool locked = false, disabled = false;
        Vector origin{};
        float radius = 0.f, depth = 0.f, planeOff = 0.f;
        float rimLine = 0.f;   // rim tube centre line radius (known wheel model), 0 = radius - 2
        bool knob = false;     // a dial knob (WheelModel::knob): turned by the wrist, not hand round the rim
        Vector ridge{};        // knob: its ridge across the face now (world, unit): the part the hand holds
        float ang[3]{};
    };

    WheelState ReadWheel(void* ent)
    {
        WheelState w;
        const Fields& f = g_Fields;
        BMVR_TRY
        {
            const char* e = static_cast<const char*>(ent);
            w.spawnflags = *reinterpret_cast<const int*>(e + f.spawnflags);
            w.axis = (w.spawnflags & kSfRotateRoll) ? 2 : (w.spawnflags & kSfRotatePitch) ? 0 : 1;
            const float* mv = reinterpret_cast<const float*>(e + f.moveAng);
            w.scale = (mv[0] < 0.f || mv[1] < 0.f || mv[2] < 0.f) ? -1.f : 1.f;
            w.moveDist = *reinterpret_cast<const float*>(e + f.moveDist);
            w.returnSpeed = *reinterpret_cast<const float*>(e + f.returnSpeed);
            w.startDeg = reinterpret_cast<const float*>(e + f.start)[w.axis];
            std::memcpy(w.ang, e + f.angRotation, sizeof(w.ang));
            w.deg = w.ang[w.axis];
            w.locked = *reinterpret_cast<const bool*>(e + f.locked);
            w.disabled = f.disabled > 0 && *reinterpret_cast<const bool*>(e + f.disabled);
            w.origin = *reinterpret_cast<const Vector*>(e + f.absOrigin);
            // Bounds round the origin: the largest in-plane extent is the
            // rim (the wheel turns about the axis, so any angle gives it).
            const float* mn = reinterpret_cast<const float*>(e + f.mins);
            const float* mx = reinterpret_cast<const float*>(e + f.maxs);
            const int ax = w.axis == 2 ? 0 : w.axis == 0 ? 1 : 2;   // world axis index (roll X, pitch Y, yaw Z)
            for (int k = 0; k < 3; ++k)
            {
                if (k == ax)
                {
                    // The wheel's disc need not sit on its origin (the
                    // origin brush can be behind it): its middle along the axis.
                    w.planeOff = 0.5f * (mn[k] + mx[k]);
                    w.depth = 0.5f * (mx[k] - mn[k]);
                }
                else
                    w.radius = std::max(w.radius, std::max(fabsf(mn[k]), fabsf(mx[k])));
            }
            w.ok = std::isfinite(w.deg) && std::isfinite(w.moveDist) && w.moveDist > 0.5f && std::isfinite(w.origin.x) && std::isfinite(w.origin.y) && std::isfinite(w.origin.z);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { w.ok = false; }
        return w;
    }

    float WheelPos(const WheelState& w)
    {
        const float p = w.scale * (w.deg - w.startDeg) / w.moveDist;
        return p < 0.f ? 0.f : (p > 1.f ? 1.f : p);
    }

    struct Variant { uint32_t v[3]; uint32_t ehandle; int fieldType; };
    using tAcceptInput = bool(__thiscall*)(void*, const char*, void*, void*, Variant, int);

    // An input with no value (useType 3 = USE_TOGGLE, as the player's Use).
    void SendInput(void* ent, const char* input, void* player)
    {
        BMVR_TRY
        {
            const Variant empty{ { 0, 0, 0 }, 0xFFFFFFFFu, 0 };
            if (BMVR_OFFSET_OK(kServerEntity_AcceptInputVtOff))
                reinterpret_cast<tAcceptInput>(Vfn(ent, Offsets::kServerEntity_AcceptInputVtOff))(ent, input, player, player, empty, 3);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    // The same, with AcceptInput's answer (false: refused, or a fault).
    bool SendInputOk(void* ent, const char* input, void* player)
    {
        bool ok = false;
        BMVR_TRY
        {
            const Variant empty{ { 0, 0, 0 }, 0xFFFFFFFFu, 0 };
            ok = BMVR_OFFSET_OK(kServerEntity_AcceptInputVtOff)
                && reinterpret_cast<tAcceptInput>(Vfn(ent, Offsets::kServerEntity_AcceptInputVtOff))(ent, input, player, player, empty, 3);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    void SendUse(void* ent, void* player) { SendInput(ent, "Use", player); }

    // The entity's ObjectCaps (FCAP_* use flags); 0 on a fault.
    int ObjectCaps(void* ent)
    {
        int caps = 0;
        BMVR_TRY
        {
            if (BMVR_OFFSET_OK(kServerEntity_ObjectCapsVtOff))
                caps = reinterpret_cast<int(__thiscall*)(void*)>(Vfn(ent, Offsets::kServerEntity_ObjectCapsVtOff))(ent);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { caps = 0; }
        return caps;
    }

    // SetPosition moves at the wheel's own speed (m_flSpeed) and lands
    // within a tick when that is fast enough. The hand sets the pace, so the
    // speed is raised for the call only (InputSetPosition reads it there; the
    // move then ends within the tick) and put back at once, so saves and the
    // old hold-Use keep the map's value.
    void SendSetPosition(void* ent, void* player, float pos)
    {
        if (!BMVR_OFFSET_OK(kServerEntity_AcceptInputVtOff))
            return;
        BMVR_TRY
        {
            float* speed = reinterpret_cast<float*>(static_cast<char*>(ent) + g_Fields.speed);
            const float keep = *speed;
            *speed = 100000.f;
            Variant v{ { 0, 0, 0 }, 0xFFFFFFFFu, kFieldFloat };
            std::memcpy(&v.v[0], &pos, sizeof(float));
            reinterpret_cast<tAcceptInput>(Vfn(ent, Offsets::kServerEntity_AcceptInputVtOff))(ent, "SetPosition", player, player, v, 0);
            *speed = keep;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    void ClearLastUsed(void* ent)
    {
        BMVR_TRY { *reinterpret_cast<int*>(static_cast<char*>(ent) + g_Fields.lastUsed) = 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    // Rodrigues: v turned by deg about the unit axis k (right-handed, as
    // Source's angles turn about their world axes).
    Vector RotateAbout(const Vector& v, const Vector& k, float deg)
    {
        const float r = deg * 3.14159265f / 180.f;
        const float c = cosf(r), s = sinf(r);
        return v * c + CrossProduct(k, v) * s + k * (k.Dot(v) * (1.f - c));
    }

    float WrapDeg(float d)
    {
        while (d > 180.f) d -= 360.f;
        while (d < -180.f) d += 360.f;
        return d;
    }

    // World axis that a change of angle component c (0 pitch, 1 yaw,
    // 2 roll) turns about, right-handed, for an entity at angles a.
    // Source builds the rotation as yaw, then pitch, then roll: yaw turns
    // about world Z, pitch about the yawed Y, roll about the forward axis.
    Vector AxisFor(const float a[3], int c)
    {
        const float d2r = 3.14159265f / 180.f;
        const float p = a[0] * d2r, y = a[1] * d2r;
        if (c == 1)
            return Vector(0.f, 0.f, 1.f);
        if (c == 0)
            return Vector(-sinf(y), cosf(y), 0.f);
        return Vector(cosf(p) * cosf(y), cosf(p) * sinf(y), -sinf(p));
    }

    // Field offsets by name for any server class (cached per datamap).
    int FieldOf(const void* map, const char* name, int type)
    {
        struct Entry { const void* map; const char* name; int off; };
        static std::vector<Entry> s_cache;
        for (const Entry& e : s_cache)
            if (e.map == map && e.name == name)
                return e.off;
        const int off = FindField(map, name, type);
        s_cache.push_back(Entry{ map, name, off });
        return off;
    }

    // m_Collision m_vecMins / m_vecMaxs offsets (entity) for a datamap.
    bool CollisionOf(const void* map, int& mins, int& maxs)
    {
        struct Entry { const void* map; int mins, maxs; };
        static std::vector<Entry> s_cache;
        for (const Entry& e : s_cache)
            if (e.map == map)
            {
                mins = e.mins;
                maxs = e.maxs;
                return mins > 0;
            }
        Entry e{ map, -1, -1 };
        FindCollisionBounds(map, e.mins, e.maxs);
        s_cache.push_back(e);
        mins = e.mins;
        maxs = e.maxs;
        return mins > 0;
    }

    bool ClassIs(const void* map, const char* cls)
    {
        bool is = false;
        BMVR_TRY
        {
            const char* n = map ? DataMapClass(map) : nullptr;
            is = n && std::strcmp(n, cls) == 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { is = false; }
        return is;
    }

    void WriteInt(void* ent, int off, int v)
    {
        if (!ent || off <= 0)
            return;
        BMVR_TRY { *reinterpret_cast<int*>(static_cast<char*>(ent) + off) = v; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    bool ReadBytes(const void* ent, int off, void* out, size_t n)
    {
        if (!ent || off <= 0)
            return false;
        bool ok = true;
        BMVR_TRY { std::memcpy(out, static_cast<const char*>(ent) + off, n); }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // CBaseEntity::SetLocalAngles (offsets.h), checked once.
    using tSetLocalAngles = void(__thiscall*)(void*, const float*);
    tSetLocalAngles SetLocalAnglesFn()
    {
        static int s_state = 0;   // 0 unchecked, 1 ok, -1 off
        static tSetLocalAngles s_fn = nullptr;
        if (s_state == 0)
        {
            s_state = -1;
            const unsigned char* base = reinterpret_cast<const unsigned char*>(GetModuleHandleA("server.dll"));
            static const unsigned char kBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x57, 0x68, 0xC0, 0x03, 0x00, 0x00,
                0x68, 0x00, 0x03, 0x00, 0x00, 0xFF, 0x75, 0x08 };
            bool match = false;
            if (base)
            {
                BMVR_TRY { match = std::memcmp(base + Offsets::kCBaseEntity_SetLocalAngles_Server, kBytes, sizeof(kBytes)) == 0; }
                __except (EXCEPTION_EXECUTE_HANDLER) { match = false; }
            }
            if (match)
            {
                s_fn = reinterpret_cast<tSetLocalAngles>(const_cast<unsigned char*>(base) + Offsets::kCBaseEntity_SetLocalAngles_Server);
                s_state = 1;
            }
            Game::logMsg("Physical levers: server SetLocalAngles rva 0x%X %s", Offsets::kCBaseEntity_SetLocalAngles_Server,
                match ? "ok" : "bytes differ: physical levers off");
            if (!match)
                Game::noteMissingOffset("server SetLocalAngles (physical levers)");
        }
        return s_fn;
    }

    // The entity's UpdatePhysicsShadowToCurrentPosition (offsets.h), through its vtable slot only when the slot
    // holds CBaseEntity's own (checked bytes): a class that overrides it is left alone.
    using tUpdateShadow = void(__thiscall*)(void*, float);
    tUpdateShadow UpdateShadowFn(void* ent)
    {
        static int s_state = 0;   // 0 unchecked, 1 ok, -1 off
        static const unsigned char* s_base = nullptr;
        static int s_logs = 0;
        if (s_state == 0)
        {
            s_state = -1;
            s_base = reinterpret_cast<const unsigned char*>(GetModuleHandleA("server.dll"));
            static const unsigned char kBytes[] = { 0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1, 0x80, 0xBE, 0x3E, 0x01, 0x00, 0x00,
                0x06, 0x74, 0x53, 0x57, 0x8B, 0xBE, 0xE4, 0x01, 0x00, 0x00 };
            bool match = false;
            if (s_base)
            {
                BMVR_TRY { match = std::memcmp(s_base + Offsets::kCBaseEntity_UpdatePhysicsShadow_Server, kBytes, sizeof(kBytes)) == 0; }
                __except (EXCEPTION_EXECUTE_HANDLER) { match = false; }
            }
            s_state = match ? 1 : -1;
            Game::logMsg("Physical doors: server UpdatePhysicsShadowToCurrentPosition rva 0x%X %s",
                Offsets::kCBaseEntity_UpdatePhysicsShadow_Server, match ? "ok" : "bytes differ: physics blocks stay where the game put them");
            if (!match)
                Game::noteMissingOffset("server UpdatePhysicsShadowToCurrentPosition (physical doors)");
        }
        if (s_state != 1 || !ent)
            return nullptr;
        const void* slot = nullptr;
        BMVR_TRY { slot = (*reinterpret_cast<void* const* const*>(ent))[Offsets::kCBaseEntity_UpdatePhysicsShadowVt / 4]; }
        __except (EXCEPTION_EXECUTE_HANDLER) { slot = nullptr; }
        if (slot != s_base + Offsets::kCBaseEntity_UpdatePhysicsShadow_Server)
        {
            if (s_logs++ < 5)
                Game::logMsg("Physical doors: entity's shadow update slot is overridden, not called");
            return nullptr;
        }
        return reinterpret_cast<tUpdateShadow>(const_cast<void*>(slot));
    }

    // Turns a door / lever pivot / wheel. The game's own moves (MOVETYPE_PUSH) bring its physics block (vphysics
    // shadow) along in FinishPushers; SetLocalAngles alone does not, so physics props (a carried valve, user
    // 2026-12-21) still hit the door where it was shut, while the player's movement traces pass.
    void SetAngles(void* ent, const float a[3], Game* game = nullptr)
    {
        tSetLocalAngles fn = SetLocalAnglesFn();
        if (!fn || !ent)
            return;
        BMVR_TRY { fn(ent, a); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        auto bringShadow = [](void* e) {
            if (tUpdateShadow shadow = UpdateShadowFn(e))
            {
                BMVR_TRY { shadow(e, 0.015f); }   // one server tick, as the game passes its frametime
                __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
        };
        bringShadow(ent);
        if (!game)
            return;
        // What hangs on it has a block of its own: a locker's door model stayed shut in the opening, so nothing could
        // be carried out (user 2026-12-24, bm_c1a0a).
        uint32_t h = 0xFFFFFFFFu;
        const void* map = DataMapOf(ent);
        if (!map || !ReadBytes(ent, FieldOf(map, "m_hMoveChild", kFieldEHandle), &h, 4))
            return;
        for (int n = 0; n < 8 && h != 0xFFFFFFFFu; ++n)
        {
            void* child = game->ServerEntityByIndex(static_cast<int>(h & Offsets::kEHandleEntryMask));
            const void* cm = child ? DataMapOf(child) : nullptr;
            if (!cm)
                return;
            bringShadow(child);
            if (!ReadBytes(child, FieldOf(cm, "m_hMovePeer", kFieldEHandle), &h, 4))
                return;
        }
    }

    // A lever: a usable func_button and, next to it, a small
    // func_door_rotating (the pivot) with the handle model parented to it.
    // The button's Use runs the map's own logic (power on, Xen ramps);
    // the hand moves only the pivot until then.
    struct Lever
    {
        int door = 0, button = 0, child = 0;
        int cover = 0;            // the cabinet's cover door prop next to it (kLeverCover), 0 = none
        bool xen = false;         // Xen stick handle (kLeverModels), drawn g_XenLeverLength bigger
        // Driving state.
        bool held = false;
        bool stuck = false;       // button locked / pivot not closed: does not move
        bool done = false;        // Use sent: the map's door finishes the throw
        bool spring = false;      // let go short of kLeverFinish: back to where the pull started
        bool back = false;        // this pull starts thrown (f 1) and goes to closed (bm_c2a2a power switch, user 2026-12-12)
        float f = 0.f;            // 0 closed .. 1 open
        float tryDeg = 0.f;
        ULONGLONG lastTryMs = 0, doneMs = 0;
    };

    // Handle grip per lever model, model space: the middle of the
    // handle's end, 1 u in from its tip (measured 2026-12-07 from the .vvd
    // vertices against the map pivots: the vertices farthest from the
    // pivot axis; both bm_c4a1a jump-platform placements gave the same
    // point). The model bounds reach well past the visible handles.
    // stick: the handle is a stick out from the pivot, held from the side
    // like the crowbar (user 2026-12-07: the palm sat on the Xen lever's
    // top): the fist closes round the stick kStickGripIn below the table
    // point, and the model is drawn g_XenLeverLength bigger about its
    // origin (the pivot), the grip point with it.
    // bar: the line the fist closes round, model space (round: across the
    // arm; stick: along it). xen: a stick drawn g_XenLeverLength bigger and
    // thrown by a bump.
    // hold: what the fingers close round (vr_finger_fit.h): the outline, the
    // model axes its ex and ey lie along (0 x, 1 y, 2 z; ez = their cross), and
    // its middle off the grip point along those two.
    struct LeverHold { int section, ex, ey; float x, y; };
    struct LeverModel { const char* name; float x, y, z; bool stick; float barX, barY, barZ; bool xen; LeverHold hold; };
    constexpr LeverModel kLeverModels[] = {
        { "faf_lever_handle.mdl", -1.88f, -7.53f, 17.78f, false, 0.f, 1.f, 0.f, false, { FingerFit::kPowerBar, 0, 2, 0.03f, -0.70f } },       // lift / power levers (bm_c1a1d ...)
        { "jumpplatform_lever.mdl", -0.24f, 3.75f, 42.34f, true, 0.f, 0.f, 1.f, true, { FingerFit::kXenStick, 0, 1, -0.11f, -0.11f } },       // Xen jump platform / bridge levers
        // Measured 2026-12-22 from the .vvd: the middle of the crossbar (z 7.2..9.5).
        { "panel_leverhandle001a.mdl", 1.7f, 0.f, 8.3f, false, 0.f, 1.f, 0.f, false, { FingerFit::kBreakerPlate, 0, 2, 0.075f, 0.385f } },          // breakers (bm_c2a1a, bm_c2a1b console)
        { "prison_throwswitchlever001.mdl", 0.f, 0.f, 8.f, true, 0.f, 0.f, 1.f, false, { FingerFit::kThrowPaddle, 0, 1, 0.01f, -0.035f } },        // throw levers: grip part z 4..12.5 (bm_c2a4a/c, Blue Shift cranes)
        { "c1a2c_fridgelever_lever.mdl", -12.f, 1.3f, 0.f, true, 1.f, 0.f, 0.f, false, { FingerFit::kFreezerBar, 1, 2, -0.30f, 0.f } },        // flat bar x -5..-16 (bm_c1a2c freezer, bm_c2a5b)
        { "train_engine_interior_handle.mdl", -45.1f, -87.7f, 53.6f, true, 0.f, 0.4226f, 0.9063f, false, { FingerFit::kThrottleGrip, 0, 1, 0.01f, 0.14f } },   // Blue Shift freight engine throttle (Throttle)
        { "turntable_crank.mdl", 7.8f, 0.f, 8.5f, false, 0.f, 0.f, 1.f, false, { FingerFit::kCrankBall, 0, 1, -0.05f, -0.025f } },                // ball knob on an upright post (bs_c3m1c/d); drawn 90 deg on from the .vvd
    };
    // kLeverModels index of a model path, -1 = none.
    int LeverModelOf(const char* model)
    {
        int i = 0;
        for (const LeverModel& k : kLeverModels)
        {
            bool hit = false;
            BMVR_TRY { hit = model && std::strstr(model, k.name) != nullptr; }
            __except (EXCEPTION_EXECUTE_HANDLER) { hit = false; }
            if (hit)
                return i;
            ++i;
        }
        return -1;
    }

    // No room for a second hand: the breakers' crossbar (two clipped its side arms) and twist locks / dials (two hands
    // in the same spot). User 2026-12-24. Nor on the freezer lever's short bar (2026-12-28: the two hands clip). Nor on a door's handle or latch (user 2026-12-27: "things get weird"); the other
    // hand can still push the leaf, or hold another door.
    bool OneHandOnly(const ValveInfo& v)
    {
        constexpr int n = static_cast<int>(sizeof(kLeverModels) / sizeof(kLeverModels[0]));
        const int section = v.lever && v.model >= 0 && v.model < n ? kLeverModels[v.model].hold.section : -1;
        return v.knob || v.door || v.latch || section == FingerFit::kBreakerPlate || section == FingerFit::kFreezerBar;
    }
    // The cabinet door prop the maps put next to a faf_lever_handle. Its
    // collision block (.phy) is turned 90 deg against the drawn door, as the
    // handle's is: an invisible 28x6x34 slab from 16 to 44 units out in front
    // of the open cabinet (handle: 12x2x14, to 15 units out). Measured 2026-12-17.
    constexpr const char* kLeverCover = "faf_lever_cover.mdl";
    constexpr float kLeverCoverHu = 48.f;   // cover's origin this close to the pivot (30..31 in the maps)
    constexpr float kXenGripDown = 0.35f; // a Xen stick's red handle: from its grip point this share of the arm down
    constexpr float kStickGripIn = 3.f;   // fist centre this far further in from the stick's grip point (units, drawn)

    // Physical doors (DoorsByHand(), first pass 2026-12-18): prop_door_rotating
    // with one of these models, hardware 1 (lever handle), single or one leaf
    // of a double door (2026-12-21); push bars (hardware 2, the oc_door rail
    // doors) and every other model stay on Use. Mesh space (measured from the
    // .vvd with tools/mdl_preview.py): hinge at the origin, the door along
    // +x, its face normal y (slab y -2..0), up z. Drawn, the root bone turns
    // it +90 deg about up (entity = (-y, x, z): the door runs along the
    // entity's left; server collision bounds (-5.9,-1.3,-54)..(5.8,47.3,54),
    // 2026-12-18). The handle on each face: a bar turning about the face
    // normal through its rose (pivotX, pivotZ), bar centre line at yPos /
    // yNeg, grip point `arm` units from the rose toward the hinge. Sequences: idle seqIdle, the game's "open"
    // seqOpen turns the handle bone down to 51 deg at frame 7 of 13
    // (decoded from the .mdl); frames 0..6 drive it at the hand's pace.
    // rootF / rootL: the idle sequence's root bone also moves the mesh
    // (door01_left: root pos (-1, -1, 0), rot quaternion (.5,.5,.5,.5) =
    // entity (-y - 1, x - 1, z); decoded from the .mdl 2026-12-18). Without
    // it both handles were 1 unit off along the face normal in the same world
    // direction, so out on one face and in on the other: no grip tuning fit
    // both (user 2026-12-18, collision view). The server's collision bounds
    // (-5.9..5.8 across, -1.3..47.3 along) agree with the shifted mesh.
    //
    // More models (2026-12-21, user: the five most common door kinds with a
    // handle): measured offline with tools/mdl_anim.py in the entity's frame
    // (idle pose, root bone applied: rootF = rootL = 0 then). All run along
    // the entity's left from the hinge with the bar toward the hinge, turning
    // down about the face normal, as door01_left. The same method gives
    // door01_left's hand-tuned row to 0.1 u. bm_door_window carries
    // door01_left's handle and root bone: its row. The handle's "open"
    // curve differs: frameDeg[] (handle bone angle per frame from frame0),
    // frames = the sequence's frame count; handleMax = its bottom; the latch
    // frees at 60 % of it (door01_left: 30 of 50 deg). tune = the grip
    // tuning key (lever_grip.txt): one per handle mesh.
    // Counts over BM + BS + HC + addons (2026-12-21, prop_door_rotating,
    // hardware 1): door01_left 634 (149 in pairs), bs_metaldoor01 * 20,
    // rust_heavy_door_001a 18, bm_door_window 5.
    constexpr float kDoor01Deg[] = { 0.f, 5.1f, 14.9f, 27.0f, 37.7f, 45.4f, 50.0f };   // door01_left "open" frames 0..6 (also rust_heavy_door from frame 1)
    constexpr float kBsDoorDeg[] = { 0.f, 3.2f, 10.9f, 20.1f, 27.9f, 31.1f };          // bs_metaldoor01 "open" frames 0..5
    struct DoorModel
    {
        const char* name; const char* path; const char* tune;
        float width, pivotX, pivotZ, yPos, yNeg, arm, rootF, rootL;
        int seqIdle, seqOpen;
        const float* frameDeg; int frameCount, frame0, frames;
        // Door frame: the code works in a frame where the door runs along
        // its left from the hinge (door01_left's). axisOff = that frame's
        // yaw minus the entity's (oc_door_l runs along the entity's back:
        // +90; oc_door_r along its front: -90). slabMid / zMid: the slab's
        // middle across (door frame forward) and up from the origin.
        float axisOff = 0.f, slabMid = 0.f, zMid = 0.f;
        // Push bar (2026-12-21, user: fire exit doors): no handle to grip;
        // the bar across one face (side barSide = sign of door-frame
        // forward) from barA0 to barA1 along the door, barZ0..barZ1 up,
        // its outside barOut from the door plane, pressed in barTravel by
        // its "open" frames. Pressed past the unlatch, a push opens the door.
        bool pushBar = false;
        float barA0 = 0.f, barA1 = 0.f, barZ0 = 0.f, barZ1 = 0.f, barOut = 0.f, barTravel = 0.f, barSide = 1.f;
        // Fixed grips (2026-12-22): a handle that does not turn, gripped where it is: Blue Shift's pull handle
        // on the bare face of its push-bar doors, door_locked_01's knobs. fixedSides: bit 0 = face 0 (out = -f),
        // bit 1 = face 1 (+f), as DoorHandleAt's side. The grip's centre gripL along from the hinge, gripOut0 /
        // gripOut1 out from the door plane on face 0 / 1, gripZ up; the bar is vertical. Held, it counts as
        // pressed all the way (unlatched; a locked door rattles once per grab).
        int fixedSides = 0;
        float gripL = 0.f, gripOut0 = 0.f, gripOut1 = 0.f, gripZ = 0.f;
        // What the glove closes round on face holdSide (vr_finger_fit.h): the outline's middle from the grip, out of the
        // door, sideways (up x out) and up; lean = how far the bar leans out per unit up. section -1: the fixed fist.
        struct Hold { int section = -1; float out = 0.f, side = 0.f, up = 0.f, lean = 0.f; } hold;
        int holdSide = 0;   // -1: both faces alike
        bool fixedGrip(int side) const { return ((fixedSides >> side) & 1) != 0; }
        float handleMax() const { return frameDeg[frameCount - 1]; }
        float unlatch() const { return 0.6f * handleMax(); }
        // A hand that pressed it free keeps it free until the handle is nearly up again: a hand swinging the door
        // drifts about the small handle, and one angle for both caught the latch on the way through shut with the
        // hand still down (user 2026-12-22; logs: back under 30 deg at 22..28).
        float relatch() const { return 0.2f * handleMax(); }
        bool latchFree(bool wasFree, float press) const { return press >= (wasFree ? relatch() : unlatch()); }
    };
    constexpr float kBarPress[] = { 0.f, 0.5f, 1.f };   // oc_door push bar: press 0..1 over "open" frames 6..8 (in 1.2 u at frame 8)
    constexpr float kFixedPress[] = { 0.f, 1.f };       // no handle animation: press 0..1, nothing drawn moving
    constexpr int kDoor01N = static_cast<int>(sizeof(kDoor01Deg) / sizeof(kDoor01Deg[0]));
    constexpr int kBsDoorN = static_cast<int>(sizeof(kBsDoorDeg) / sizeof(kBsDoorDeg[0]));
    constexpr DoorModel kDoorModels[] = {
        { "door01_left.mdl", "props_c17/door01_left.mdl", "door01_left.mdl", 48.f, 43.89f, -10.38f, 4.56f, -6.47f, 4.4f, -1.f, -1.f, 0, 3, kDoor01Deg, kDoor01N, 0, 13 },
        { "bm_door_window.mdl", "props_blackmesa/bm_door_window.mdl", "door01_left.mdl", 48.f, 43.89f, -10.38f, 4.56f, -6.47f, 4.4f, -1.f, -1.f, 0, 3, kDoor01Deg, kDoor01N, 0, 13 },
        { "rust_heavy_door_001a.mdl", "props_generic/rust_heavy_door_001a.mdl", "rust_heavy_door_001a.mdl", 48.2f, 44.f, -1.78f, 2.97f, -4.97f, 5.13f, 0.f, 0.f, 0, 2, kDoor01Deg, kDoor01N, 1, 14 },
        { "bs_metaldoor01_lft.mdl", "bs_generic/bs_metaldoor01_lft.mdl", "bs_metaldoor01.mdl", 52.4f, 46.93f, -7.65f, 5.15f, -4.15f, 4.29f, 0.f, 0.f, 0, 3, kBsDoorDeg, kBsDoorN, 0, 11 },
        { "bs_metaldoor01_rgt.mdl", "bs_generic/bs_metaldoor01_rgt.mdl", "bs_metaldoor01.mdl", 52.4f, 46.93f, -7.65f, 4.15f, -5.15f, 4.29f, 0.f, 0.f, 0, 3, kBsDoorDeg, kBsDoorN, 0, 11 },
        { "bs_metaldoor01_window_lft.mdl", "bs_generic/bs_metaldoor01_window_lft.mdl", "bs_metaldoor01.mdl", 52.4f, 46.93f, -7.65f, 5.15f, -4.15f, 4.29f, 0.f, 0.f, 0, 3, kBsDoorDeg, kBsDoorN, 0, 11 },
        { "bs_metaldoor01_window_rgt.mdl", "bs_generic/bs_metaldoor01_window_rgt.mdl", "bs_metaldoor01.mdl", 52.4f, 46.93f, -7.65f, 4.15f, -5.15f, 4.29f, 0.f, 0.f, 0, 3, kBsDoorDeg, kBsDoorN, 0, 11 },
        { "bs_metaldoor01_window_big_lft.mdl", "bs_generic/bs_metaldoor01_window_big_lft.mdl", "bs_metaldoor01.mdl", 52.4f, 46.93f, -7.65f, 5.15f, -4.15f, 4.29f, 0.f, 0.f, 0, 3, kBsDoorDeg, kBsDoorN, 0, 11 },
        { "bs_metaldoor01_window_big_rgt.mdl", "bs_generic/bs_metaldoor01_window_big_rgt.mdl", "bs_metaldoor01.mdl", 52.4f, 46.93f, -7.65f, 4.15f, -5.15f, 4.29f, 0.f, 0.f, 0, 3, kBsDoorDeg, kBsDoorN, 0, 11 },
        // Fire exit doors with a push bar (oc_door_l / _r: 220 in BM + BS +
        // HC + addons, 133 of them in pairs; measured with tools/mdl_anim.py
        // 2026-12-21). Origin at the floor, slab 4.67 thick on the bar's
        // side of the hinge plane; bar 2.6..45.3 along, 48..52.7 up, outside
        // 7.05 out, in 1.19 at "open" frame 8 of 18. The other face is bare:
        // held by the leaf's free edge there (2 u thick; tour 2026-12-27: shut from that side, nothing opened it any more). Hardware does not
        // matter (the bar is in the mesh).
        { "oc_door_l.mdl", "props_doors/oc_door_l.mdl", "oc_door.mdl", 48.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0, 2, kBarPress, 3, 6, 18,
            90.f, 2.33f, 54.f, true, 2.6f, 45.3f, 48.f, 52.7f, 7.05f, 1.19f, 1.f, 1, 48.f, 0.f, 0.f, 50.f, { FingerFit::kDoorEdge, 0.f, 0.f, 0.f }, 0 },
        { "oc_door_r.mdl", "props_doors/oc_door_r.mdl", "oc_door.mdl", 48.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0, 2, kBarPress, 3, 6, 18,
            -90.f, -2.33f, 54.f, true, 2.6f, 45.3f, 48.f, 52.7f, 7.05f, 1.19f, -1.f, 2, 48.f, 0.f, 0.f, 50.f, { FingerFit::kDoorEdge, 0.f, 0.f, 0.f }, 1 },
        // Blue Shift metal doors with hardware 2 (2026-12-22; 13 in BS, until now Use only): the same models, a
        // push paddle across one face and a pull handle on the other (body part "handle01" model 2). Measured in
        // the entity frame (idle pose skinned, mdl_anim, all six variants): paddle (bone Pushbar) left 3.53..48.30,
        // up -10.96..-6.22, out to 6.14 on +f (_lft) / -f (_rgt), swung in ~1.8 u at "openbar" frame 5 (44.8 deg);
        // pull grip bar left 45.54..46.34, up -13.00..-0.25, out 3.28..5.01 on the other face.
        // TODO: the paddle is not drawn moving: "openbar" has no root bone turn (idle, open and locked turn the
        // root +90 deg), so played on the door it would likely draw the door turned 90 deg. Check the game's own
        // "openbar" in a headless run (ent_fire setanimation), then press it with kBsBarPress frames 0..5.
        { "bs_metaldoor01_lft.mdl", "bs_generic/bs_metaldoor01_lft.mdl", "bs_metaldoor01_pull.mdl", 52.4f, 46.93f, -7.65f, 5.15f, -4.15f, 4.29f, 0.f, 0.f, 0, 0, kFixedPress, 2, 0, 1,
            0.f, 0.f, 0.f, true, 3.53f, 48.3f, -10.96f, -6.22f, 6.14f, 1.8f, 1.f, 1, 45.94f, 4.15f, 0.f, -6.6f },
        { "bs_metaldoor01_rgt.mdl", "bs_generic/bs_metaldoor01_rgt.mdl", "bs_metaldoor01_pull.mdl", 52.4f, 46.93f, -7.65f, 4.15f, -5.15f, 4.29f, 0.f, 0.f, 0, 0, kFixedPress, 2, 0, 1,
            0.f, 0.f, 0.f, true, 3.54f, 48.3f, -10.96f, -6.22f, 6.14f, 1.8f, -1.f, 2, 45.94f, 0.f, 4.15f, -6.6f },
        { "bs_metaldoor01_window_lft.mdl", "bs_generic/bs_metaldoor01_window_lft.mdl", "bs_metaldoor01_pull.mdl", 52.4f, 46.93f, -7.65f, 5.15f, -4.15f, 4.29f, 0.f, 0.f, 0, 0, kFixedPress, 2, 0, 1,
            0.f, 0.f, 0.f, true, 3.53f, 48.3f, -10.96f, -6.22f, 6.14f, 1.8f, 1.f, 1, 45.94f, 4.15f, 0.f, -6.6f },
        { "bs_metaldoor01_window_rgt.mdl", "bs_generic/bs_metaldoor01_window_rgt.mdl", "bs_metaldoor01_pull.mdl", 52.4f, 46.93f, -7.65f, 4.15f, -5.15f, 4.29f, 0.f, 0.f, 0, 0, kFixedPress, 2, 0, 1,
            0.f, 0.f, 0.f, true, 3.54f, 48.3f, -10.96f, -6.22f, 6.14f, 1.8f, -1.f, 2, 45.94f, 0.f, 4.15f, -6.6f },
        { "bs_metaldoor01_window_big_lft.mdl", "bs_generic/bs_metaldoor01_window_big_lft.mdl", "bs_metaldoor01_pull.mdl", 52.4f, 46.93f, -7.65f, 5.15f, -4.15f, 4.29f, 0.f, 0.f, 0, 0, kFixedPress, 2, 0, 1,
            0.f, 0.f, 0.f, true, 3.53f, 48.3f, -10.96f, -6.22f, 6.14f, 1.8f, 1.f, 1, 45.94f, 4.15f, 0.f, -6.6f },
        { "bs_metaldoor01_window_big_rgt.mdl", "bs_generic/bs_metaldoor01_window_big_rgt.mdl", "bs_metaldoor01_pull.mdl", 52.4f, 46.93f, -7.65f, 4.15f, -5.15f, 4.29f, 0.f, 0.f, 0, 0, kFixedPress, 2, 0, 1,
            0.f, 0.f, 0.f, true, 3.54f, 48.3f, -10.96f, -6.22f, 6.14f, 1.8f, -1.f, 2, 45.94f, 0.f, 4.15f, -6.6f },
        // door_locked_01 (2026-12-22; 5 in BM): one static bone, no sequences but idle; a flat knob 1.2 u proud of
        // each face (out 2.22 / 2.40), left 40.2..44.6, up 6.3..10.6; slab out -1..1, along -1..47. Grabbed, a
        // locked one rattles (the game's locked sound); unlocked by the map, it opens by the knob. Held like a lid
        // (kFlatKnobGrips), not by the fixed fist in front of it (user 2026-12-27).
        { "door_locked_01.mdl", "props_generic/door_locked_01.mdl", "door_locked_01.mdl", 47.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0, 0, kFixedPress, 2, 0, 1,
            0.f, 0.f, 0.f, false, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 3, 42.4f, 3.2f, 3.4f, 8.4f, { FingerFit::kFlatKnob, -0.99f, 0.f, 0.03f }, -1 },
        // Blue Shift's always locked door, frame and leaf in one fixed model (323 in BS): the same knob, both faces, the
        // origin in the middle of the leaf (knob left 16.6..22.2, up 9.65..15.2, out 2.40 / -2.22; from the .vvd).
        { "bs_gen_doorframe_locked.mdl", "bs_generic/bs_gen_doorframe_locked.mdl", "door_locked_01.mdl", 47.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0, 0, kFixedPress, 2, 0, 1,
            0.f, 0.f, 0.f, false, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 1.f, 3, 19.4f, 3.2f, 3.4f, 12.4f, { FingerFit::kFlatKnob, -0.99f, 0.f, 0.03f }, -1 },
        // bm_c2a5g's trapped garage door (TrapDoor below): door01_left's leaf and handle inside the explosion's model,
        // hung without door01_left's root shift (bones and vertices read from the .mdl: every edge within 0.1 u).
        { "cinderblock_part2.mdl", "props_stu/cinderblock_part2.mdl", "door01_left.mdl", 48.f, 43.74f, -10.39f, 4.56f, -6.47f, 4.4f, 0.f, 0.f, 0, 0, kDoor01Deg, kDoor01N, 0, 1 },
    };
    constexpr int kDoorModelCount = static_cast<int>(sizeof(kDoorModels) / sizeof(kDoorModels[0]));
    constexpr int kGunTuneIndex = 14;          // lever_tune model index of the 50cal's handles (vr_mounted_gun.h)
    constexpr float kGunReleaseHu = 30.f;      // as kReleaseHu: the gun turns slower than a quick hand (45-60 deg/s)
    constexpr int kTramTuneIndex = 15;         // lever_tune model index of the rail tram's lever (vr_tram.h)
    constexpr int kYellowTramTuneIndex = 16;   // ... and of the yellow train's
    constexpr int kDoorTuneBase = 17;          // lever_tune model index of kDoorModels[0] (after kLeverModels)
    constexpr float kDoorGrabHu = 8.f;         // hand this close to a handle's grip point grabs it
    constexpr float kDoorLatchDeg = 2.f;       // door this close to shut with the handle up: latches
    constexpr float kPushBarBodyDeg = 15.f;    // push-bar door open this far (by a hand): the body may shove it further open
    constexpr float kDoorBodyInHu = 15.f;      // door slab inside the player's box (hull half 16; touching = 16 = not in): body passes
    constexpr float kDoorBodyOutHu = 18.f;     // ... and clear of it again: solid to the body again
    constexpr float kDoorBodyRestHu = 16.5f;   // ... kept this clear of a player who stands still (walking into it: g_DoorBodyGapHu)
    // Push gap, body distance, slowdown, drag, top speed: developer rows
    // (bmvr::g_DoorPushGapHu, g_DoorBodyGapHu, g_DoorFriction, g_DoorDrag, g_DoorMaxSpeed).
    constexpr int kDoorStateClosed = 0, kDoorStateOpen = 2, kDoorStateAjar = 4;   // DoorState_t (CBasePropDoor m_eDoorState)
    constexpr int kDoorLogs = 100, kDoorPushLogs = 8;   // log lines per door (its own budget: a busy door does not hide the next)
    constexpr int kSfDoorIgnoreUse = 32768;    // prop_door_rotating "Ignore player +USE"

    // Hinged brush doors with a model on them (func_door_rotating, spawnflag "Use opens"): lockers, a fridge, fence
    // gates (user 2026-12-24: Gordon's locker). Measured on the meshes, in the prop's own axes (x forward, y left,
    // z up): every leaf runs along y. The hinge is the brush door's origin, on either end, so each door gets its own
    // DoorModel row from where the prop hangs on it (MakeRotDoorModel). A grip at x 0 = none on that face.
    struct RotDoorModel
    {
        const char* name; const char* path;
        float y0, y1, x0, x1, z0, z1;
        float gripY, gripZ, gripBack, gripFront;   // grip centre; x on the -x and the +x face
        DoorModel::Hold hold;                      // ... and what is held on the +x face
    };
    constexpr RotDoorModel kRotDoorModels[] = {
        { "locker_door.mdl", "props_am/locker_door.mdl", -23.f, 14.f, -0.5f, 0.5f, 3.f, 99.f, 6.5f, 40.f, -2.5f, 1.8f, { FingerFit::kLockerDial, -1.55f, 0.f, -0.5f } },   // front: a small latch in a recess, 5.7..7.3, 38.7..43.2; back: its box, 1.5 out (mesh turned 90 deg to the prop)
        { "lockerdoor.mdl", "props_lab/lockerdoorright.mdl", -8.f, 7.f, 0.f, 1.f, -31.f, 31.f, -5.f, 2.f, 0.f, 2.5f, { FingerFit::kLockerLatch, -1.74f, 0.06f, 1.9f } },
        { "lockerdoor.mdl", "props_lab/lockerdoorleft.mdl", -8.f, 7.f, 0.f, 1.f, -31.f, 31.f, 5.1f, 2.f, 0.f, 2.5f, { FingerFit::kLockerPlate, -1.19f, 0.03f, 0.f } },
        { "lockerdoor.mdl", "props_lab/lockerdoorsingle.mdl", -7.f, 7.f, 0.f, 1.f, -31.f, 31.f, -3.f, 2.f, 0.f, 2.5f, { FingerFit::kLockerLatch, -1.84f, 0.f, 1.9f } },
        { "frig_door.mdl", "props_generic/frig_door1.mdl", -16.1f, 16.1f, -1.f, 2.f, -27.8f, 27.8f, 12.9f, 21.6f, 0.f, 3.9f, { FingerFit::kFridgeBar, 0.1f, -0.1f, -1.f, 0.095f } },   // bar 16.5..26.5 up
        { "frig_door.mdl", "props_generic/frig_door2.mdl", -16.1f, 16.1f, -1.f, 2.f, -8.7f, 8.7f, 12.8f, -2.7f, 0.f, 3.9f, { FingerFit::kFridgeBar, 0.29f, -0.05f, -1.f, -0.095f } },
        { "am_stall_door.mdl", "props_am/am_stall_door.mdl", -42.2f, 0.f, -1.f, 1.f, -40.f, 40.f, -38.f, -3.8f, -3.f, 2.3f },   // knob one side, latch the other
        { "fence_gate.mdl", "props_wasteland/exterior_fence003b.mdl", -23.4f, 23.3f, -1.f, 1.f, -74.f, 32.4f, -22.2f, -25.6f, -4.3f, 4.2f },   // U bars, 9 u tall, both faces
        { "fence_gate.mdl", "props_wasteland/interior_fence001g.mdl", -23.1f, 23.3f, -1.f, 1.f, -61.6f, 43.5f, -21.9f, -13.7f, -4.3f, 4.2f },
    };
    // Rows made at run time, found by content and never removed (a few per map); index kMadeDoorBase + n.
    constexpr int kMadeDoorBase = 1000, kMadeDoorMax = 128;
    DoorModel g_MadeDoors[kMadeDoorMax]{};
    std::atomic<int> g_MadeDoorCount{ 0 };

    // The row of a door model index (Door::model, or ValveInfo / ValvePin model - kDoorTuneBase).
    const DoorModel& DoorModelRow(int i)
    {
        if (i >= kMadeDoorBase && i - kMadeDoorBase < g_MadeDoorCount.load(std::memory_order_acquire))
            return g_MadeDoors[i - kMadeDoorBase];
        return kDoorModels[std::clamp(i, 0, kDoorModelCount - 1)];
    }

    // The row for a prop that hangs at `at`, turned by `yaw`, in its brush door's own frame. -1: no room left.
    int MakeRotDoorModel(const RotDoorModel& k, const Vector& at, float yaw)
    {
        const float a = yaw * 3.14159265f / 180.f, c = cosf(a), n = sinf(a);
        auto place = [&](float x, float y, float z) { return at + Vector(x * c - y * n, x * n + y * c, z); };
        const Vector mid = place(0.5f * (k.x0 + k.x1), 0.5f * (k.y0 + k.y1), 0.5f * (k.z0 + k.z1));
        const float way = mid.x * -n + mid.y * c >= 0.f ? 1.f : -1.f;   // the leaf runs along the prop's +y or -y from the hinge
        const Vector left(-n * way, c * way, 0.f), f(c * way, n * way, 0.f);
        DoorModel m{};
        m.name = k.name;
        m.path = k.path;
        m.tune = k.name;
        m.width = place(0.f, way > 0.f ? k.y1 : k.y0, 0.f).Dot(left);
        m.frameDeg = kFixedPress;
        m.frameCount = 2;
        m.frames = 1;
        m.axisOff = atan2f(f.y, f.x) * 57.2958f;
        m.slabMid = mid.Dot(f);
        m.zMid = mid.z;
        for (const float x : { k.gripBack, k.gripFront })
        {
            if (x == 0.f)
                continue;
            const Vector g = place(x, k.gripY, k.gripZ);
            const float out = g.Dot(f);
            const int side = out < m.slabMid ? 0 : 1;
            m.fixedSides |= 1 << side;
            (side == 0 ? m.gripOut0 : m.gripOut1) = side == 0 ? -out : out;
            m.gripL = g.Dot(left);
            m.gripZ = g.z;
            if (x == k.gripFront && x > 0.f)
            {
                m.hold = k.hold;
                m.holdSide = side;
            }
        }
        const int count = g_MadeDoorCount.load(std::memory_order_relaxed);
        for (int i = 0; i < count; ++i)
        {
            const DoorModel& o = g_MadeDoors[i];
            if (o.path == m.path && fabsf(WrapDeg(o.axisOff - m.axisOff)) < 0.05f && fabsf(o.width - m.width) < 0.05f && fabsf(o.slabMid - m.slabMid) < 0.05f
                && fabsf(o.zMid - m.zMid) < 0.05f)
                return kMadeDoorBase + i;
        }
        if (count >= kMadeDoorMax || m.width < 8.f)
            return -1;
        g_MadeDoors[count] = m;
        g_MadeDoorCount.store(count + 1, std::memory_order_release);
        return kMadeDoorBase + count;
    }

    const DoorModel* DoorModelOf(const char* model, int* index = nullptr)
    {
        if (!model)
            return nullptr;
        const size_t n = std::strlen(model);
        for (int i = 0; i < kDoorModelCount; ++i)
        {
            const size_t m = std::strlen(kDoorModels[i].path);
            if (n >= m && _stricmp(model + n - m, kDoorModels[i].path) == 0)
            {
                if (index)
                    *index = i;
                return &kDoorModels[i];
            }
        }
        return nullptr;
    }

    // "open" cycle for a handle turn: the bone's angle per frame, linear between.
    float DoorHandleCycle(const DoorModel& m, float deg)
    {
        if (m.frames <= 1)
            return 0.f;   // no handle animation (kFixedPress rows)
        const int last = m.frameCount - 1;
        float frame = static_cast<float>(last);
        for (int i = 0; i < last; ++i)
            if (deg <= m.frameDeg[i + 1])
            {
                frame = i + std::clamp((deg - m.frameDeg[i]) / (m.frameDeg[i + 1] - m.frameDeg[i]), 0.f, 1.f);
                break;
            }
        return (m.frame0 + frame) / static_cast<float>(m.frames - 1);
    }

    // A door handle in the world: rose (turn centre), grip point, bar
    // direction (rose -> grip, turned down by deg) and the face normal out.
    struct DoorHandle { Vector rose, grip, bar, out; };
    // f, r, u: the door entity's axes. Mesh x -> entity left (-r), mesh y -> -f.
    DoorHandle DoorHandleAt(const Vector& hinge, const Vector& f, const Vector& r, const Vector& u, const DoorModel& m, int side, float deg)
    {
        if (m.fixedGrip(side))
        {
            DoorHandle h;
            h.grip = hinge - r * m.gripL + (side == 0 ? f * -m.gripOut0 : f * m.gripOut1) + u * m.gripZ;
            h.rose = h.grip;
            h.out = side == 0 ? f * -1.f : f;
            h.bar = u;
            return h;
        }
        const float y = side == 0 ? m.yPos : m.yNeg;
        DoorHandle h;
        h.rose = hinge - r * (m.pivotX + m.rootL) + f * (m.rootF - y) + u * m.pivotZ;
        h.out = side == 0 ? f * -1.f : f;
        const float a = deg * 3.14159265f / 180.f;
        h.bar = r * cosf(a) - u * sinf(a);   // rest: toward the hinge (mesh -x = entity right)
        h.grip = h.rose + h.bar * m.arm;
        return h;
    }

    // A hand's touch on a push-bar door, m/s: how much of a strike it is (0: the door only follows it).
    float StrikeShare(float ms) { return std::clamp((ms - 0.8f) / 0.8f, 0.f, 1.f); }

    // A leaf held by its free edge: do this hand's fingers go round it (the palm on the face), or does the hand come from
    // beyond the edge? along: hinge -> edge; out: of the face it is held on.
    bool EdgeRound(const Vector& along, const Vector& up, const Vector& out, bool leftHand)
    {
        return (CrossProduct(up, out).Dot(along) > 0.f) == leftHand;
    }

    // The door frame (DoorModel::axisOff) of a door entity at `ang`.
    void DoorFrame(const DoorModel& m, const QAngle& ang, Vector& f, Vector& r, Vector& u)
    {
        QAngle::AngleVectors(QAngle(ang.x, ang.y + m.axisOff, ang.z), &f, &r, &u);
    }

    // The hand's angle (deg, down positive) about a handle's rose, from the
    // bar's rest direction (toward the hinge, the door's right), in the door's plane.
    float DoorHandAngle(const Vector& hand, const Vector& rose, const Vector& r, const Vector& u)
    {
        const Vector d = hand - rose;
        return atan2f(-d.Dot(u), d.Dot(r)) * 57.2958f;
    }

    // A point's yaw about a door's hinge (deg, CCW +: the way the door's yaw grows).
    float DoorHandYaw(const Vector& hand, const Vector& hinge)
    {
        return atan2f(hand.y - hinge.y, hand.x - hinge.x) * 57.2958f;
    }

    // A door swung from rel toward next (yaw off shut): within its range;
    // shut with the latch not free it latches (no swinging through). Server
    // and client (prediction) both go by this.
    float DoorSwingTo(float rel, float next, bool latchFree, float lo, float hi)
    {
        next = std::clamp(next, lo, hi);
        if (!latchFree && (fabsf(next) < kDoorLatchDeg || (next > 0.f) != (rel > 0.f)))
            next = 0.f;
        return next;
    }

    // A held door: the hand's turn about the hinge `delta` swings it when
    // it is off shut or the latch is free (else the latch holds it).
    float DoorHeldStep(float rel, float delta, bool latchFree, float lo, float hi)
    {
        if (fabsf(rel) < 0.5f && !latchFree)
            return rel;
        return DoorSwingTo(rel, rel + delta, latchFree, lo, hi);
    }

    // Door slab (hinge + width along yawDeg = the entity's yaw + 90, flat) through the player's box
    // (half width `half` round the origin): 2D segment / square.
    constexpr float kDoorBodyMinWidth = 34.f;   // the player's box is 32 u wide
    // The player's slim body (round, PropBodyRadiusCm, as against loose props: vr_body_radius.cpp) + half a slab against
    // the door. The game's box is 81 cm wide with corners 57 cm out: a door swung by hand stopped well before it reached
    // the player (user 2026-12-24).
    float DoorBodySlimHu()
    {
        const float cm = bmvr::g_PropBodySlim && bmvr::g_PropBodyRadiusCm > 0.f ? bmvr::g_PropBodyRadiusCm : 38.f;
        return std::clamp(cm, 10.f, 38.f) * 0.394f + 1.f;
    }
    bool DoorHitsSlimBody(const Vector& hinge, float yawDeg, float width, const Vector& player)
    {
        if (fabsf(player.z - hinge.z) > 110.f)
            return false;
        const float y = yawDeg * 3.14159265f / 180.f;
        const float px = player.x - hinge.x, py = player.y - hinge.y, dx = cosf(y), dy = sinf(y);
        const float at = std::clamp(px * dx + py * dy, 0.f, width);
        const float ox = px - dx * at, oy = py - dy * at;
        return ox * ox + oy * oy < DoorBodySlimHu() * DoorBodySlimHu();
    }
    bool DoorHitsBody(const Vector& hinge, float yawDeg, float width, const Vector& player, float half)
    {
        if (fabsf(player.z - hinge.z) > 110.f)
            return false;
        const float y = yawDeg * 3.14159265f / 180.f;
        const float x0 = hinge.x - player.x, y0 = hinge.y - player.y;
        const float dx = cosf(y) * width, dy = sinf(y) * width;
        float t0 = 0.f, t1 = 1.f;
        const float p[4] = { -dx, dx, -dy, dy };
        const float q[4] = { x0 + half, half - x0, y0 + half, half - y0 };
        for (int i = 0; i < 4; ++i)
        {
            if (fabsf(p[i]) < 1e-6f)
            {
                if (q[i] < 0.f)
                    return false;
                continue;
            }
            const float t = q[i] / p[i];
            if (p[i] < 0.f)
                t0 = std::max(t0, t);
            else
                t1 = std::min(t1, t);
            if (t0 > t1)
                return false;
        }
        return true;
    }
    constexpr int kFieldModelName = 18;
    constexpr int kFieldSoundName = 19;

    struct LeverRead
    {
        bool ok = false;
        int comp = 1;
        float a1[3]{}, a2[3]{}, ang[3]{};
        float range = 0.f;        // a2 - a1 along comp (degrees, signed)
        float speed = 0.f;
        int toggle = -1;
        Vector pivot{}, axis{}, grip{};
        Vector bar{};             // handle model +y in the world
        Vector hF{}, hR{}, hU{};  // handle prop's forward / right / up in the world
        float radius = 0.f;
        float boundsTip = 0.f;    // handle model bounds' reach (log only: the bounds overshoot)
        bool known = false;       // handle model in kLeverModels
        bool stick = false;       // kLeverModels stick handle
        bool xen = false;         // ... and a Xen one
        int model = -1;           // kLeverModels index
        float originOff = 0.f;    // handle origin's distance from the pivot (log: the scale is about the origin)
        bool locked = false;
        bool parented = false;    // pivot on a moving parent: posed from the local chain
        LeverChain chain;
    };

    // A lever handle prop, read now: its pose in the world and, from its
    // model alone, where and along which line the fist closes. What it hangs
    // on (door pivot, button, momentary button) and how that is turned does
    // not come into it, so one tuning per model fits every placement.
    struct HandleRead
    {
        int model = -1;           // kLeverModels index
        bool stick = false, xen = false;
        Vector origin{}, hF{}, hR{}, hU{};
        Vector grip{}, bar{};
    };

    // Grip and bar from the model's table row and the pose (h.model, origin, axes).
    void PlaceHandle(HandleRead& h)
    {
        const LeverModel& lm = kLeverModels[h.model];
        h.bar = h.hF * lm.barX - h.hR * lm.barY + h.hU * lm.barZ;
        h.grip = h.origin + h.hF * lm.x - h.hR * lm.y + h.hU * lm.z;
        h.stick = lm.stick;
        h.xen = lm.xen;
    }

    // A dummy lever: the handle is a static prop (part of the map, it cannot
    // turn) with an invisible Use button over it, mostly locked and wired to
    // nothing (bm_c1a2c: 10 next to the one freezer lever that works, same
    // model). Held like the real one, by the model's grip tuning; it never
    // moves, a pull gives the button's own sound and a buzz (user 2026-12-22;
    // before, the finger pressed the box as a small button).
    // Latches in the models that are a whole row of locker_door.mdl lockers (kRotDoorModels[0]), from their vertices: the
    // latch's round part, 24 below the origin; yaw = the way the door faces.
    struct RowLatch { const char* path; float x, y, yaw; };
    constexpr RowLatch kLockerRows[] = {
        { "locker_cluster001.mdl", 1.3f, -153.5f, 0.f }, { "locker_cluster001.mdl", 1.3f, -57.5f, 0.f },
        { "locker_cluster001.mdl", 1.3f, 6.5f, 0.f }, { "locker_cluster001.mdl", 1.3f, 102.5f, 0.f },
        { "locker_cluster002.mdl", -56.5f, -156.8f, 90.f }, { "locker_cluster002.mdl", 7.5f, -156.8f, 90.f },
        { "locker_cluster002.mdl", 77.7f, -99.5f, 180.f }, { "locker_cluster002.mdl", 77.7f, -35.5f, 180.f },
        { "locker_cluster002.mdl", 77.7f, 60.5f, 180.f }, { "locker_cluster002.mdl", 77.7f, 124.5f, 180.f },
        { "locker_cluster003.mdl", -134.5f, 0.2f, -90.f }, { "locker_cluster003.mdl", -71.5f, 0.2f, -90.f },
        { "locker_cluster003.mdl", 24.5f, 0.2f, -90.f }, { "locker_cluster003.mdl", 88.5f, 0.3f, -90.f },
    };
    // lock: the map's own locked door over it (invisible, for the Use key), whose locked sound it makes. likeIt: only one
    // of the same kind elsewhere on the map (a room door: any door with a locked sound): its sound, played here. 0: none.
    // yaw: how the model's row is turned (0 for the rows of MakeRotDoorModel, which have it in them).
    struct FakeDoor { int model = 0; Vector hinge{}; Vector latch{}; int lock = 0; bool likeIt = false; float yaw = 0.f; };
    constexpr int kFakeDoorIndex = 0x10000;   // past every entity index
    constexpr int kTrapDoorIndex = kFakeDoorIndex - 1;   // TrapDoor: its button is gone a second after the press
    struct DummyLever
    {
        int button = 0;
        HandleRead handle;
        bool held = false;
        float tryDeg = 0.f;       // pull since the last rattle, signed (a hand at rest does not add up)
        ULONGLONG lastTryMs = 0;
        Vector bodyAt{ 0.f, 0.f, 0.f };      // the player's place at the grab and at the last log line
        Vector bodyLogged{ 0.f, 0.f, 0.f };
        ULONGLONG bodyUntilMs = 0;           // watched until a second after letting go
    };
    constexpr float kDummyLeverHu = 14.f;   // grip point this close to the button's centre (bm_c1a2c: 9, the lever behind the wall 26)

    // fromChain: the abs fields of a prop under a moved parent are stale.
    bool ReadHandle(Game* game, void* child, bool fromChain, HandleRead& h)
    {
        const void* cm = child ? DataMapOf(child) : nullptr;
        const char* model = nullptr;
        if (!cm || !ReadBytes(child, FieldOf(cm, "m_ModelName", kFieldModelName), &model, 4))
            return false;
        h.model = LeverModelOf(model);
        const LeverModel* lm = h.model >= 0 ? &kLeverModels[h.model] : nullptr;
        if (!lm)
            return false;
        if (fromChain)
        {
            if (!bmvr::ladders::ServerWorldPose(game, child, h.origin, h.hF, h.hR, h.hU))
                return false;
        }
        else
        {
            float a[3]{};
            if (!ReadBytes(child, FieldOf(cm, "m_vecAbsOrigin", kFieldPositionVector), &h.origin, 12)
                || !ReadBytes(child, FieldOf(cm, "m_angAbsRotation", kFieldVector), a, 12))
                return false;
            QAngle::AngleVectors(QAngle(a[0], a[1], a[2]), &h.hF, &h.hR, &h.hU);
        }
        PlaceHandle(h);
        const Vector local = h.grip - h.origin;
        if (lm->xen && FieldOf(cm, "m_flModelScale", kFieldFloat) > 0)
            h.grip = h.origin + local * bmvr::g_XenLeverLength - local * (kStickGripIn / std::max(1.f, local.Length()));
        return std::isfinite(h.grip.x + h.grip.y + h.grip.z);
    }

    // The world axis a change of ent's local angle component turns about
    // (ang = its local angles): through its move parent, which may be turned.
    // origin: set too when there is a parent. False: a link is unreadable.
    bool PivotAxis(Game* game, void* ent, const void* map, const float ang[3], int comp, Vector& axis, Vector& origin, bool& parented)
    {
        axis = AxisFor(ang, comp);
        parented = false;
        uint32_t ph = 0xFFFFFFFFu;
        if (!ReadBytes(ent, FieldOf(map, "m_hMoveParent", kFieldEHandle), &ph, 4) || ph == 0xFFFFFFFFu || ph == 0)
            return true;
        void* parent = game->ServerEntityByIndex(static_cast<int>(ph & Offsets::kEHandleEntryMask));
        Vector pO{}, pF{}, pR{}, pU{}, eF{}, eR{}, eU{};
        if (!parent || !bmvr::ladders::ServerWorldPose(game, parent, pO, pF, pR, pU)
            || !bmvr::ladders::ServerWorldPose(game, ent, origin, eF, eR, eU))
            return false;
        const Vector a = axis;
        axis = pF * a.x - pR * a.y + pU * a.z;
        parented = true;
        return true;
    }

    // The lever handle a pivot / button / momentary button carries
    // (kLeverModels); of several the one nearest to it (bm_c4a1b: two sticks
    // on one pivot, one of them 1300 u off).
    void* LeverChildOf(Game* game, void* ent, const void* map, int* index = nullptr)
    {
        Vector at{};
        ReadBytes(ent, FieldOf(map, "m_vecAbsOrigin", kFieldPositionVector), &at, 12);
        void* found = nullptr;
        float foundD = 1e18f;
        uint32_t h = 0xFFFFFFFFu;
        ReadBytes(ent, FieldOf(map, "m_hMoveChild", kFieldEHandle), &h, 4);
        for (int n = 0; n < 8 && h != 0xFFFFFFFFu; ++n)
        {
            void* child = game->ServerEntityByIndex(static_cast<int>(h & Offsets::kEHandleEntryMask));
            const void* cm = child ? DataMapOf(child) : nullptr;
            if (!cm)
                return found;
            const char* model = nullptr;
            ReadBytes(child, FieldOf(cm, "m_ModelName", kFieldModelName), &model, 4);
            if (LeverModelOf(model) >= 0)
            {
                Vector o{};
                ReadBytes(child, FieldOf(cm, "m_vecAbsOrigin", kFieldPositionVector), &o, 12);
                if (const float d = (o - at).LengthSqr(); !found || d < foundD)
                {
                    found = child;
                    foundD = d;
                    if (index)
                        *index = static_cast<int>(h & Offsets::kEHandleEntryMask);
                }
            }
            h = 0xFFFFFFFFu;
            ReadBytes(child, FieldOf(cm, "m_hMovePeer", kFieldEHandle), &h, 4);
        }
        return found;
    }

    // The chain of a lever: ent = its pivot (world origin `pivot`, local angles `ang`), child = the
    // handle prop parented to it, h = that prop read now.
    LeverChain LeverChainOf(Game* game, void* ent, int childIndex, const HandleRead& h, const Vector& pivot, const float ang[3], int comp)
    {
        LeverChain c;
        void* child = childIndex > 0 ? game->ServerEntityByIndex(childIndex) : nullptr;
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const void* cm = child ? DataMapOf(child) : nullptr;
        if (!map || !cm || comp < 0 || comp > 2)
            return c;
        float a[3]{};
        unsigned char attachment = 0;
        ReadBytes(child, FieldOf(cm, "m_iParentAttachment", ServerDataMap::kFieldCharacter), &attachment, 1);
        if (attachment || !ReadBytes(child, FieldOf(cm, "m_vecOrigin", kFieldVector), &c.cO, 12)
            || !ReadBytes(child, FieldOf(cm, "m_angRotation", kFieldVector), a, 12))
            return c;
        QAngle::AngleVectors(QAngle(a[0], a[1], a[2]), &c.cF, &c.cR, &c.cU);
        uint32_t ph = 0xFFFFFFFFu;
        if (ReadBytes(ent, FieldOf(map, "m_hMoveParent", kFieldEHandle), &ph, 4) && ph != 0xFFFFFFFFu && ph != 0)
        {
            void* parent = game->ServerEntityByIndex(static_cast<int>(ph & Offsets::kEHandleEntryMask));
            Vector o{};
            if (!parent || !bmvr::ladders::ServerWorldPose(game, parent, o, c.pF, c.pR, c.pU))
                return c;
        }
        const Vector g = h.grip - h.origin;
        const Vector* axes[3] = { &h.hF, &h.hR, &h.hU };
        for (int k = 0; k < 3; ++k)
        {
            c.ang[k] = ang[k];
            c.gripL[k] = g.Dot(*axes[k]);
            c.barL[k] = h.bar.Dot(*axes[k]);
        }
        c.child = childIndex;
        c.comp = comp;
        c.deg = ang[comp];
        c.pivot = pivot;
        c.ok = std::isfinite(c.cO.x + c.cO.y + c.cO.z + c.pivot.x + c.pivot.y + c.pivot.z + c.deg);
        return c;
    }

    // Door (pivot), its child (handle) and the button, read now.
    LeverRead ReadLever(Game* game, const Lever& l)
    {
        LeverRead r;
        void* door = game->ServerEntityByIndex(l.door);
        void* child = game->ServerEntityByIndex(l.child);
        void* button = game->ServerEntityByIndex(l.button);
        const void* dm = door ? DataMapOf(door) : nullptr;
        const void* cm = child ? DataMapOf(child) : nullptr;
        const void* bm = button ? DataMapOf(button) : nullptr;
        // A Use-opens pivot is its own button (m_bLocked is CBaseDoor's then).
        const bool selfUse = l.button == l.door;
        if (!ClassIs(dm, "CRotDoor") || !cm || !bm || (!selfUse && !ClassIs(bm, "CBaseButton")))
            return r;
        if (!ReadBytes(door, FieldOf(dm, "m_vecAngle1", kFieldVector), r.a1, 12)
            || !ReadBytes(door, FieldOf(dm, "m_vecAngle2", kFieldVector), r.a2, 12)
            || !ReadBytes(door, FieldOf(dm, "m_angRotation", kFieldVector), r.ang, 12)
            || !ReadBytes(door, FieldOf(dm, "m_vecAbsOrigin", kFieldPositionVector), &r.pivot, 12)
            || !ReadBytes(door, FieldOf(dm, "m_toggle_state", kFieldInteger), &r.toggle, 4)
            || !ReadBytes(door, FieldOf(dm, "m_flSpeed", kFieldFloat), &r.speed, 4)
            || !ReadBytes(button, FieldOf(bm, "m_bLocked", kFieldBoolean), &r.locked, 1))
            return r;
        float best = 0.f;
        for (int k = 0; k < 3; ++k)
        {
            const float d = r.a2[k] - r.a1[k];
            if (fabsf(d) > fabsf(best))
            {
                best = d;
                r.comp = k;
            }
        }
        r.range = best;
        if (fabsf(r.range) < 3.f || fabsf(r.range) > 270.f)
            return r;
        r.axis = AxisFor(r.ang, r.comp);
        // Grip: the handle's farthest end from the pivot axis, in the middle of
        // the handle's bounds along the axis.
        Vector cOrigin{};
        float cAng[3]{};
        int mnOff = -1, mxOff = -1;
        float mn[3]{}, mx[3]{};
        if (!ReadBytes(child, FieldOf(cm, "m_vecAbsOrigin", kFieldPositionVector), &cOrigin, 12)
            || !ReadBytes(child, FieldOf(cm, "m_angAbsRotation", kFieldVector), cAng, 12)
            || !CollisionOf(cm, mnOff, mxOff) || !ReadBytes(child, mnOff, mn, 12) || !ReadBytes(child, mxOff, mx, 12))
            return r;
        Vector fwd{}, right{}, up{};
        QAngle::AngleVectors(QAngle(cAng[0], cAng[1], cAng[2]), &fwd, &right, &up);
        // Pivot on a moving parent (bm_c1a4c turbine switch: the panel it sits
        // on swings open 30 deg at map spawn; the bm_c2a1a breaker panels
        // stand at +18 and -18 deg): the server's abs pose of the pivot and of
        // the handle stays where it was last computed (user 2026-12-10:
        // grabbed only by leaning far past the handle), and the local angles
        // lack the parent's turn (the hand's bar line 18 deg off, mirrored
        // between the two breaker walls). Pose both from the parents' local
        // poses. Levers without a parent keep the abs fields.
        if (!PivotAxis(game, door, dm, r.ang, r.comp, r.axis, r.pivot, r.parented))
            return r;   // not ok: the lever stays on the Use button
        HandleRead handle;
        const bool known = ReadHandle(game, child, r.parented, handle);
        if (known)
        {
            cOrigin = handle.origin;
            fwd = handle.hF;
            right = handle.hR;
            up = handle.hU;
        }
        r.hF = fwd;
        r.hR = right;
        r.hU = up;
        Vector corners[8];
        Vector centre{};
        for (int i = 0; i < 8; ++i)
        {
            const float x = (i & 1) ? mx[0] : mn[0], y = (i & 2) ? mx[1] : mn[1], z = (i & 4) ? mx[2] : mn[2];
            corners[i] = cOrigin + fwd * x - right * y + up * z;
            centre += corners[i] * 0.125f;
        }
        {
            Vector out = centre - r.pivot;
            out -= r.axis * out.Dot(r.axis);
            if (VectorNormalize(out) > 0.5f)
                for (const Vector& c : corners)
                    r.boundsTip = std::max(r.boundsTip, (c - r.pivot).Dot(out));
        }
        // Known handle model: its grip point and bar, turned with the handle.
        r.model = handle.model;
        r.bar = handle.bar;
        r.grip = handle.grip;
        r.stick = handle.stick;
        r.xen = handle.xen;
        r.originOff = (cOrigin - r.pivot).Length();
        // Only known handle models: a rotating part next to a button is
        // otherwise anything (bm_c2a1a: a breaker cabinet's door, with the
        // button itself on it).
        if (!known)
        {
            r.model = -1;
            return r;
        }
        {
            Vector g = r.grip - r.pivot;
            g -= r.axis * g.Dot(r.axis);
            r.radius = g.Length();
        }
        r.known = known;
        // The limit is for the game's size: a Xen stick is drawn longer.
        if (r.radius < 3.f || r.radius > 64.f * (handle.xen ? std::max(1.f, bmvr::g_XenLeverLength) : 1.f))
            return r;
        r.chain = LeverChainOf(game, door, l.child, handle, r.pivot, r.ang, r.comp);
        r.chain.lo = std::min(r.a1[r.comp], r.a2[r.comp]);
        r.chain.hi = std::max(r.a1[r.comp], r.a2[r.comp]);
        r.ok = std::isfinite(r.grip.x) && std::isfinite(r.grip.y) && std::isfinite(r.grip.z);
        return r;
    }

    float LeverFrac(const LeverRead& r)
    {
        const float f = (r.ang[r.comp] - r.a1[r.comp]) / r.range;
        return f < 0.f ? 0.f : (f > 1.f ? 1.f : f);
    }

    void SetLeverFrac(Game* game, const Lever& l, const LeverRead& r, float f)
    {
        float a[3];
        for (int k = 0; k < 3; ++k)
            a[k] = r.a1[k] + (r.a2[k] - r.a1[k]) * f;
        SetAngles(game->ServerEntityByIndex(l.door), a);
    }

    // Share of this pull done: 0 where it started .. 1 at the other end.
    float LeverProgress(const Lever& l) { return l.back ? 1.f - l.f : l.f; }
    // Pivot resting where this pull started (closed, or thrown for a pull back).
    bool LeverAtStart(const Lever& l, const LeverRead& r) { return r.toggle == (l.back ? kTsAtTop : kTsAtBottom); }
}

void VR::SendEntityInput(void* server, const char* input, float value, void* player)
{
    BMVR_TRY
    {
        Variant v{ { 0, 0, 0 }, 0xFFFFFFFFu, kFieldFloat };
        std::memcpy(&v.v[0], &value, sizeof(value));
        if (BMVR_OFFSET_OK(kServerEntity_AcceptInputVtOff))
            reinterpret_cast<tAcceptInput>(Vfn(server, Offsets::kServerEntity_AcceptInputVtOff))(server, input, player, player, v, 0);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool VR::SendEntityInput(void* server, const char* input, void* player) { return SendInputOk(server, input, player); }

namespace
{
    // Stick lever handle drawn at scale (client m_flModelScale; the server
    // keeps 1, so it is never sent back and saves hold the game's size).
    // Rewritten every tick: a handle that leaves the PVS comes back at 1.
    void DrawLeverScale(Game* game, const Lever& l, float scale)
    {
        if (!l.xen || !l.child)
            return;
        C_BaseEntity* ce = game->GetClientEntity(l.child);
        if (!ce)
            return;
        float* ms = reinterpret_cast<float*>(reinterpret_cast<char*>(ce) + Offsets::kC_BaseAnimating_ModelScale);
        float was = scale;
        BMVR_TRY
        {
            was = *ms;
            if (was != scale)
                *ms = scale;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { was = scale; }
        static int s_logs = 0;
        if (was != scale && s_logs < 20)
        {
            ++s_logs;
            Game::logMsg("Physical lever: handle %d drawn at size %.2f (was %.2f)", l.child, scale, was);
        }
    }

    // Wheel models a valve can carry, by name: disc axis = the model's local
    // z, disc centre at z = along, outer rim radius, rim tube centre line
    // radius, disc half-thickness (units, from the .vvd). bms_valvewheel:
    // stem from the origin to z ~10, rim tube r 11..13 at z 11..13 (centre
    // line r 12), knurls out to 13.5.
    // along: the disc centre along the model's turning axis (+z, or +x for a
    // knob); up: a knob's disc centre off its origin along model +z.
    struct WheelModel { const char* name; float along, radius, rimLine, half; bool knob = false; float up = 0.f; };
    constexpr WheelModel kWheelModels[] = {
        { "bms_valvewheel.mdl", 12.f, 13.5f, 12.f, 1.f },   // bm_c1a1c, bm_c1a2c inserted crank (pdo_crank_inserted)
        // Measured 2026-12-09 from the .vvd (vertex radius / height bands),
        // found by tools/interactables_audit.py: rim tube r 16..18.6 at z 2.9..6.1.
        { "bs_pipe_valvewheel_big.mdl", 4.5f, 18.6f, 17.3f, 1.6f },          // bs_c3m0c steamer boss tank valves
        // Azure Sheep (as_c5map05 gas pipe valves): flat rim r 12..16.5 at z 28.1..30.1.
        { "metal_pipe_001b_valve_handle.mdl", 29.1f, 16.5f, 14.5f, 1.f },
        // Dial knob on a func_rot_button (bm_c4a1a1 Xen camp airlock doors P1..P4 and the inner
        // airlock; bm_c1a4b core power / fuel / entry): measured 2026-12-22 from the .vvd (one
        // bone, idle only): disc in the model's y-z plane, y -3.1..3.1, z -0.36..5.83 (centre
        // z 2.74), x 2.31..3.12 with a low ridge across it; the maps turn the button about the
        // knob's +x (checked against all six: the button's move axis = the knob's forward, disc
        // centre on the button's origin within 0.1 u off the axis). Held by its edge, turned
        // by the wrist (user 2026-12-22: a posed hand on the knob, not the pointing finger).
        { "blast_door_switch_button.mdl", 2.72f, 3.1f, 2.9f, 0.4f, true, 2.74f },
    };

    const WheelModel* WheelModelOf(const char* model)
    {
        const WheelModel* wm = nullptr;
        BMVR_TRY
        {
            if (model)
                for (const WheelModel& k : kWheelModels)
                    if (std::strstr(model, k.name))
                        wm = &k;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { wm = nullptr; }
        return wm;
    }

    // The wheel the player sees, when it is a model parented to the valve
    // (bm_c1a2c's inserted crank: the valve is an invisible clip brush
    // turned 45 deg, the bms_valvewheel prop sits 6 u from its origin along
    // the axis). The brush's bounds then say nothing about the disc (on a
    // turned brush its width counts as depth: +-11.3 u there, hands pinned
    // to a plane up to ~8 u off the drawn wheel), and the model's own bounds
    // hold its stem too, so a known wheel model (kWheelModels) gives the
    // disc. No known child: the brush's bounds, as before (an unknown
    // child model is logged once, to add it).
    // A valve can carry a wheel on each side of a door (bm_c2a3a's flooded
    // ichy_door, user 2026-12-15: every grip on the near wheel measured
    // against the far one, ~28 u off): the one nearest the player counts.
    // axisWorld: the valve's axis when the caller knows it better than the
    // entity's local angles (RotWheel). True when a known wheel gave the disc.
    bool WheelFromModel(Game* game, int index, void* ent, const Vector& playerPos, WheelState& w, const Vector* axisWorld = nullptr)
    {
        if (!w.ok)
            return false;
        const void* map = DataMapOf(ent);
        uint32_t h = 0xFFFFFFFFu;
        if (!map || !ReadBytes(ent, FieldOf(map, "m_hMoveChild", kFieldEHandle), &h, 4))
            return false;
        static std::vector<int> s_logged;
        const bool log = std::find(s_logged.begin(), s_logged.end(), index) == s_logged.end() && s_logged.size() < 64;
        if (log)
            s_logged.push_back(index);
        const Vector axis = axisWorld ? *axisWorld : AxisFor(w.ang, w.axis);
        const WheelState bounds = w;
        float bestD = 0.f;
        bool found = false;
        for (int n = 0; n < 8 && h != 0xFFFFFFFFu; ++n)
        {
            void* child = game->ServerEntityByIndex(static_cast<int>(h & Offsets::kEHandleEntryMask));
            const void* cm = child ? DataMapOf(child) : nullptr;
            h = 0xFFFFFFFFu;
            if (!cm)
                break;
            ReadBytes(child, FieldOf(cm, "m_hMovePeer", kFieldEHandle), &h, 4);
            const char* model = nullptr;
            ReadBytes(child, FieldOf(cm, "m_ModelName", kFieldModelName), &model, 4);
            const WheelModel* wm = WheelModelOf(model);
            char name[96] = "";
            BMVR_TRY
            {
                if (model)
                    strncpy_s(name, model, _TRUNCATE);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { wm = nullptr; }
            Vector o{};
            float a[3]{};
            if (!wm)
            {
                if (log && std::strstr(name, ".mdl"))
                    Game::logMsg("Valve: entity %d carries model %s (not a known wheel): disc from its bounds", index, name);
                continue;
            }
            if (!ReadBytes(child, FieldOf(cm, "m_vecAbsOrigin", kFieldPositionVector), &o, 12)
                || !ReadBytes(child, FieldOf(cm, "m_angAbsRotation", kFieldVector), a, 12))
                continue;
            Vector fwd{}, right{}, up{};
            QAngle::AngleVectors(QAngle(a[0], a[1], a[2]), &fwd, &right, &up);
            const Vector& own = wm->knob ? fwd : up;   // the model's own turning axis
            if (fabsf(own.Dot(axis)) < 0.9f)
            {
                if (log)
                    Game::logMsg("Valve: entity %d wheel model %s not turned about the valve's axis (%.2f): disc from its bounds", index, name, own.Dot(axis));
                continue;
            }
            const Vector disc = o + own * wm->along + up * wm->up;
            Vector off = disc - bounds.origin;
            const float planeOff = off.Dot(axis);
            off -= axis * planeOff;
            if (log)
                Game::logMsg("Valve: entity %d disc from its model %s: rim %.1f disc %+.1f +-%.1f, hub %.1f u off the axis (bounds said rim %.1f disc %+.1f +-%.1f)",
                    index, name, wm->radius + off.Length(), planeOff, wm->half, off.Length(), bounds.radius, bounds.planeOff, bounds.depth);
            const float d = (disc - playerPos).LengthSqr();
            if (found && d >= bestD)
                continue;
            found = true;
            bestD = d;
            w.radius = wm->radius + off.Length();
            w.rimLine = wm->rimLine + off.Length();
            w.planeOff = planeOff;
            w.depth = wm->half;
            w.knob = wm->knob;
            if (wm->knob)
                w.ridge = up;   // the ridge runs along the model's +z through the centre
        }
        return found;
    }

    // The hand's view of a lever handle turning about vi.axis through pivot.
    void FillLeverInfo(ValveInfo& vi, const HandleRead& h, const Vector& pivot)
    {
        vi.origin = pivot;
        vi.lever = true;
        vi.stick = h.stick;
        vi.model = h.model;
        vi.grip = h.grip;
        vi.bar = h.bar;
        vi.hF = h.hF;
        vi.hR = h.hR;
        vi.hU = h.hU;
        Vector g = h.grip - pivot;
        g -= vi.axis * g.Dot(vi.axis);
        vi.radius = g.Length();
    }

    // Controls inside a big Use box that are no push buttons (user 2026-12-23): the hand holds the drawn
    // part and moves it, the map's button gets its Use at the end of the way (or let go past kLeverFinish).
    //  Plunger: bm_c4a2b's four blasting machines. The T handle hangs on the button, which slides down
    //    m_vecPosition1 -> 2 by itself once used; the hand slides it, the game does the rest.
    //  Latch: a lever handle that only sets off its button. bm_c2a5g's trapped garage door is one only with doors
    //    left on Use: by hand it is a door (TrapDoor).
    //  Twist: bm_c3a2g's containment consoles. The model's own "disengage" clip pulls the red disc out 1.2 u
    //    (cycle 0..1/6), turns it a quarter clockwise (1/6..1/2, smoothstep) and pushes it in; the wrist
    //    drives the turn as on the airlock knobs, the map's clip goes on from there.
    // Points in the model's own frame (x forward, y left, z up), as posed.
    //  Clip: a small lever the model's own clip moves (Blue Shift's crystal mount console, bs_c4m0c "press"):
    //    pushed over along `way`, the clip follows the hand.
    // Add-ons: a lever handle or a locker's latch are Latches (Azure Sheep's storage door as_c6map03, Calhoun's
    // locker); a handle hung on a button that slides (its drawer, as_c1map01) goes as a Plunger.
    //  Grab: taking hold is all, once per grip: a forklift's lever sends its forks up or down (user 2026-12-23);
    //    the hand rides on the lever as the map moves it. (Hazard Course's forklift to sit in stays on Use.)
    enum class CtlKind { Plunger, Latch, Twist, Clip, Grab };
    struct HandCtlModel
    {
        const char* name;
        CtlKind kind;
        float grip[2][3];    // where the hand holds it; Latch: one per door face (x low, x high), else [0]
        float bar[3];        // the line the fist closes round
        const char* tune;    // lever_tune key
        float out[3];        // from the part toward the hand (two faces: on the second)
        float way[3];        // Latch, Clip: the hand's way for 0..1
        // What the fingers close round (vr_finger_fit.h), -1 = not measured: the fixed grip. Its middle off `grip`
        // along out, along bar x out, and along the bar.
        struct { int section = -1; float x = 0.f, y = 0.f, z = 0.f; } hold;
    };
    constexpr HandCtlModel kHandCtlModels[] = {
        { "blastingkit01_blastingmachine_handle.mdl", CtlKind::Plunger, { { -2.4f, 0.f, 18.6f }, { -2.4f, 0.f, 18.6f } }, { 0.f, 1.f, 0.f },
            "blastingkit01_blastingmachine_handle.mdl", { 0.f, 0.f, 1.f }, {}, { FingerFit::kPlungerBar } },
        { "cinderblock_part2.mdl", CtlKind::Latch, { { 338.7f, -287.2f, 43.6f }, { 349.2f, -287.2f, 43.6f } }, { 0.f, 1.f, 0.f }, "door01_left.mdl",
            { 1.f, 0.f, 0.f }, { 0.f, 0.f, -2.5f }, { FingerFit::kDoorLever } },
        { "c3a2e_containment_console.mdl", CtlKind::Twist, { { 0.f, -4.4f, 58.44f }, { 0.f, -4.4f, 58.44f } }, { 1.f, 0.f, 0.f }, nullptr, {}, {} },
        { "door_handle.mdl", CtlKind::Latch, { { -3.6f, -4.5f, 0.f }, { -3.6f, -4.5f, 0.f } }, { 0.f, 1.f, 0.f }, "door01_left.mdl",
            { -1.f, 0.f, 0.f }, { 0.f, 0.f, -2.5f }, { FingerFit::kRoundLever } },
        { "insecurity_lockers_001_door.mdl", CtlKind::Latch, { { 0.92f, -35.7f, -0.6f }, { 0.92f, -35.7f, -0.6f } }, { 0.f, 0.f, 1.f },
            "insecurity_lockers_001_door.mdl", { 1.f, 0.f, 0.f }, { 3.f, 0.f, 0.f }, { FingerFit::kLockerHandle } },
        // Azure Sheep Reborn's own model of that name, turned a quarter: the entry whose latch is at the button counts.
        { "insecurity_lockers_001_door.mdl", CtlKind::Latch, { { -35.f, -0.6f, -1.f }, { -35.f, -0.6f, -1.f } }, { 0.f, 0.f, 1.f },
            "insecurity_lockers_001_door.mdl", { 0.f, -1.f, 0.f }, { 0.f, -3.f, 0.f } },
        { "bs_xen_survey_mountconsole.mdl", CtlKind::Clip, { { 0.f, -15.7f, 21.f }, { 0.f, -15.7f, 21.f } }, { 1.f, 0.f, 0.f },
            "bs_xen_survey_mountconsole.mdl", { 0.f, 0.f, 1.f }, { 0.f, 4.5f, 1.4f }, { FingerFit::kPanelBar, 0.39f, 0.28f, 0.f } },
        // Forklifts whose forks go up and down as a lift (Blue Shift bs_c2m0b, bs_c3m1d): the hand lever, forward and
        // pulled back (ForkLeverAt for where it is now). Azure Sheep's stay finger buttons: not where a lever is drawn.
        { "bs_forklift_body_useable.mdl", CtlKind::Grab, { { 7.7f, -13.f, 1.8f }, { 1.7f, -12.8f, -0.3f } }, { 0.f, 0.f, 1.f },
            "bs_forklift_body_useable.mdl", { 0.f, 0.f, 1.f }, {}, { FingerFit::kSmallKnob } },
        { "bs_forklift_body_mirror_useable.mdl", CtlKind::Grab, { { 7.7f, 13.f, 1.8f }, { 1.8f, 13.5f, -0.3f } }, { 0.f, 0.f, 1.f },
            "bs_forklift_body_useable.mdl", { 0.f, 0.f, 1.f }, {}, { FingerFit::kSmallKnob } },
    };
    constexpr int kHandCtlModelCount = static_cast<int>(sizeof(kHandCtlModels) / sizeof(kHandCtlModels[0]));
    constexpr int kHandCtlTuneBase = kDoorTuneBase + kDoorModelCount;   // lever_tune model index of kHandCtlModels[0]
    constexpr float kCtlFarHu = 12.f;          // a longer slide (a drawer) is the game's after this much
    constexpr float kTwistDeg = 90.f;          // Twist: the clip's quarter turn
    constexpr float kTwistHandDeg = 75.f;      // ... done with this much of the wrist (90 is a stretch)
    constexpr float kTwistOutHu = 1.21f;       // ... after coming out this far
    constexpr int kCtlSeq = 1;                 // Twist, Clip: the moving clip ("disengage", "press"); 0 = at rest
    constexpr float kCtlBoxHu = 6.f;           // held point at most this far outside its button's box

    struct HandCtl
    {
        int index = 0;       // the func_button
        int prop = 0;        // the drawn part
        int model = 0;       // kHandCtlModels
        CtlKind kind = CtlKind::Latch;   // the model's, or Plunger when its part hangs on a button that slides
        bool held = false, stuck = false, done = false;
        float f = 0.f;       // 0 start .. 1 end
        float out = 0.f;     // Twist: 0 in .. 1 pulled out
        float tryBy = 0.f;   // moved on a locked one since its last locked sound
        ULONGLONG doneMs = 0, tryMs = 0;
        Vector gripOff{};    // Plunger: held point from the button's origin
    };
    // A clip moved by hand whose Use went out: the map restarts it from 0, it goes on from where the hand had it.
    struct TwistEnd { int prop; ULONGLONG untilMs; float cycle; };

    struct HandCtlRead
    {
        bool ok = false, locked = false, atStart = false, atEnd = false;
        Vector at{}, p1{}, p2{};               // the button: origin, its two ends (Plunger)
        Vector bf{}, br{}, bu{};               // ... its frame
        Vector o{}, f{}, r{}, u{};             // the drawn part's frame
        Vector Point(const float* v) const { return o + Dir(v); }
        Vector Dir(const float* v) const { return f * v[0] - r * v[1] + u * v[2]; }
    };

    // bm_c2a5g's trapped garage door as a door (user 2026-12-27). To the game it is a button in the doorway; the leaf
    // and its handle are bones 118..125 of the explosion's model. The hand presses the handle and swings the leaf as
    // on any door01_left; the button's Use goes out once, with the handle down, and starts the countdown. The map plays
    // the model's clip half a second later: in its first second it opens the door by itself, then the leaf stands
    // open until the blast 4 s in. That clip runs on untouched: only the bones are drawn at the hand's pose
    // (hooks.cpp TrapDoorBones), and from the blast on they are the clip's again.
    constexpr int kTrapCtl = 1;                      // kHandCtlModels row
    static_assert(kHandCtlModels[kTrapCtl].name[0] == 'c' && kHandCtlModels[kTrapCtl].name[5] == 'r');
    constexpr int kTrapDoorModel = kDoorModelCount - 1;
    static_assert(kDoorModels[kTrapDoorModel].name[0] == 'c');
    constexpr float kTrapHinge[3] = { 343.f, -327.8f, 54.f };   // in the prop's frame (x forward, y left, z up)
    constexpr float kTrapOpenDeg = -81.f;            // where the clip leaves the leaf
    constexpr float kTrapFire = 0.7f;                // handle this far down: the button's Use
    constexpr float kTrapBlastCycle = 116.f / 270.f; // the clip's blast is frame 120 of 270 (the server steps it by 3)
    constexpr float kTrapBumpSpeed = 200.f;          // deg/s when the body bumps it
    constexpr float kTrapBodyHalf = 18.f;            // the hull and a little
    struct TrapDoor
    {
        int button = 0, prop = 0;        // prop 0 = none
        const void* ent = nullptr;       // the prop: another one at the index = a load
        bool held = false, fired = false;
        ULONGLONG firedMs = 0;
        float rel = 0.f, vel = 0.f, press = 0.f;
        Vector bodyWas{};
    };

    // CBaseEntity::SetLocalOrigin (offsets.h), checked once.
    using tSetLocalOrigin = void(__thiscall*)(void*, const Vector&);
    tSetLocalOrigin SetLocalOriginFn()
    {
        static int s_state = 0;   // 0 unchecked, 1 ok, -1 off
        static tSetLocalOrigin s_fn = nullptr;
        if (s_state == 0)
        {
            s_state = -1;
            unsigned char* base = reinterpret_cast<unsigned char*>(GetModuleHandleA("server.dll"));
            static const unsigned char kBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0xF3, 0x0F, 0x10, 0x05 };
            bool match = false;
            if (base)
            {
                BMVR_TRY { match = std::memcmp(base + Offsets::kServerSetLocalOriginRva, kBytes, sizeof(kBytes)) == 0; }
                __except (EXCEPTION_EXECUTE_HANDLER) { match = false; }
            }
            if (match)
            {
                s_fn = reinterpret_cast<tSetLocalOrigin>(base + Offsets::kServerSetLocalOriginRva);
                s_state = 1;
            }
            else
                Game::noteMissingOffset("server SetLocalOrigin (plungers by hand)");
            Game::logMsg("Hand controls: server SetLocalOrigin %s", match ? "ok" : "bytes differ: plungers do not follow the hand");
        }
        return s_fn;
    }

    bool MoveEntity(void* ent, const Vector& to)
    {
        const tSetLocalOrigin set = SetLocalOriginFn();
        if (!set || !ent)
            return false;
        BMVR_TRY { set(ent, to); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        return true;
    }

    // The kHandCtlModels entry (from `from` on) of a prop's model, -1 = none.
    int HandCtlModelOf(void* ent, int from = 0)
    {
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const char* model = nullptr;
        if (!ClassIs(map, "CDynamicProp") || !ReadBytes(ent, FieldOf(map, "m_ModelName", kFieldModelName), &model, 4) || !model)
            return -1;
        int at = -1;
        BMVR_TRY
        {
            for (int k = kHandCtlModelCount - 1; k >= from; --k)
                if (const char* n = std::strstr(model, kHandCtlModels[k].name); n && n > model && (n[-1] == '/' || n[-1] == '\\'))
                    at = k;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { at = -1; }
        return at;
    }

    HandCtlRead ReadHandCtl(Game* game, const HandCtl& c)
    {
        HandCtlRead r;
        void* ent = game->ServerEntityByIndex(c.index);
        void* prop = game->ServerEntityByIndex(c.prop);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const void* pm = prop ? DataMapOf(prop) : nullptr;
        int flags = 0, toggle = -1;
        if (!ClassIs(map, "CBaseButton") || !pm || HandCtlModelOf(prop, c.model) != c.model
            || !ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4) || !(flags & kSfUseActivates)
            || !ReadBytes(ent, FieldOf(map, "m_toggle_state", kFieldInteger), &toggle, 4)
            || !ReadBytes(ent, FieldOf(map, "m_bLocked", kFieldBoolean), &r.locked, 1)
            || !bmvr::ladders::ServerWorldPose(game, ent, r.at, r.bf, r.br, r.bu)   // (the abs fields are stale on a moved parent)
            || !bmvr::ladders::ServerWorldPose(game, prop, r.o, r.f, r.r, r.u))
            return r;
        if (c.kind == CtlKind::Plunger
            && (!ReadBytes(ent, FieldOf(map, "m_vecPosition1", kFieldPositionVector), &r.p1, 12)
                || !ReadBytes(ent, FieldOf(map, "m_vecPosition2", kFieldPositionVector), &r.p2, 12)
                || !((r.p2 - r.p1).Length() > 2.f && (r.p2 - r.p1).Length() < 64.f)))
            return r;
        r.atStart = toggle == kTsAtBottom;
        r.atEnd = toggle == kTsAtTop;
        r.ok = std::isfinite(r.at.x + r.at.y + r.at.z) && std::isfinite(r.o.x + r.o.y + r.o.z);
        return r;
    }

    constexpr int kBlastPlunger = 0;   // kHandCtlModels row
    static_assert(kHandCtlModels[kBlastPlunger].kind == CtlKind::Plunger);

    // The clips ease in and out (smoothstep, checked against both models): where 0..1 of the way is.
    // Twist: the quarter turn is cycle 1/6..1/2.
    float EaseAt(float f)
    {
        float lo = 0.f, hi = 1.f;
        for (int k = 0; k < 14; ++k)
        {
            const float s = 0.5f * (lo + hi);
            (s * s * (3.f - 2.f * s) < f ? lo : hi) = s;
        }
        return 0.5f * (lo + hi);
    }
    float TwistCycle(float f, float out) { return f <= 0.f ? out / 6.f : 1.f / 6.f + EaseAt(f) / 3.f; }

    // A prop's clip, written on the server entity as SetDoorHandle does.
    bool ReadPropClip(void* ent, int& seq, float& cycle, float& rate)
    {
        const void* m = ent ? DataMapOf(ent) : nullptr;
        return m && ReadBytes(ent, FieldOf(m, "m_nSequence", kFieldInteger), &seq, 4)
            && ReadBytes(ent, FieldOf(m, "m_flCycle", kFieldFloat), &cycle, 4)
            && ReadBytes(ent, FieldOf(m, "m_flPlaybackRate", kFieldFloat), &rate, 4);
    }
    void WritePropClip(Game* game, int index, int seq, float cycle, float rate)
    {
        void* ent = game->ServerEntityByIndex(index);
        const void* m = ent ? DataMapOf(ent) : nullptr;
        const int seqOff = FieldOf(m, "m_nSequence", kFieldInteger);
        const int cycOff = FieldOf(m, "m_flCycle", kFieldFloat);
        const int rateOff = FieldOf(m, "m_flPlaybackRate", kFieldFloat);
        if (!m || seqOff <= 0 || cycOff <= 0 || rateOff <= 0)
            return;
        BMVR_TRY
        {
            char* e = static_cast<char*>(ent);
            *reinterpret_cast<int*>(e + seqOff) = seq;
            *reinterpret_cast<float*>(e + rateOff) = rate;
            *reinterpret_cast<float*>(e + cycOff) = cycle;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        game->MarkServerEntityChanged(index);
    }

    // Blue Shift's forklift lever now, 0 forward .. 1 pulled back, from its clip (0 default, 1 forward, 2 "pulldown",
    // 3 back, 4 "pullup"; the way over the clip measured from both models).
    float ForkLeverAt(void* prop)
    {
        int seq = 0;
        float cycle = 0.f, rate = 0.f;
        if (!ReadPropClip(prop, seq, cycle, rate))
            return 0.f;
        auto ramp = [cycle](float a, float b) { return std::clamp((cycle - a) / (b - a), 0.f, 1.f); };
        return seq == 1 ? 0.f : seq == 2 ? ramp(0.08f, 0.21f) : seq == 4 ? 1.f - 0.75f * ramp(0.2f, 0.48f) - 0.25f * ramp(0.68f, 0.85f) : 1.f;
    }

    // Their buttons, for VR::ButtonObjectCaps (By hand: no Use) in the button scan. Same thread.
    std::vector<int> g_CtlButtons;

    // Every such control on the map, state kept from `old`.
    std::vector<HandCtl> HandCtls(Game* game, const std::vector<HandCtl>& old)
    {
        std::vector<HandCtl> props, out;
        for (int i = 1; i < kMaxEdicts; ++i)
            if (void* ent = game->ServerEntityByIndex(i))
                for (int m = HandCtlModelOf(ent); m >= 0; m = HandCtlModelOf(ent, m + 1))
                {
                    HandCtl c;
                    c.prop = i;
                    c.model = m;
                    c.kind = kHandCtlModels[m].kind;
                    props.push_back(c);
                }
        if (props.empty())
            return out;
        for (int i = 1; i < kMaxEdicts; ++i)
        {
            void* ent = game->ServerEntityByIndex(i);
            const void* map = ent ? DataMapOf(ent) : nullptr;
            float mn[3]{}, mx[3]{};
            int mnOff = -1, mxOff = -1;
            if (!ClassIs(map, "CBaseButton") || !CollisionOf(map, mnOff, mxOff) || !ReadBytes(ent, mnOff, mn, 12) || !ReadBytes(ent, mxOff, mx, 12))
                continue;
            for (HandCtl c : props)
            {
                c.index = i;
                if (c.kind == CtlKind::Latch)
                {
                    uint32_t up = 0xFFFFFFFFu;
                    int flags = 0;
                    void* part = game->ServerEntityByIndex(c.prop);
                    ReadBytes(part, FieldOf(part ? DataMapOf(part) : nullptr, "m_hMoveParent", kFieldEHandle), &up, 4);
                    ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4);
                    // Hung on a button: that one's only (as_c1map01: a small lock button sits beside the drawer's handle).
                    const int parent = up != 0xFFFFFFFFu ? static_cast<int>(up & Offsets::kEHandleEntryMask) : 0;
                    void* pe = parent ? game->ServerEntityByIndex(parent) : nullptr;
                    if (parent != i && ClassIs(pe ? DataMapOf(pe) : nullptr, "CBaseButton"))
                        continue;
                    if (parent == i && !(flags & 1))   // 1 = SF_BUTTON_DONTMOVE
                        c.kind = CtlKind::Plunger;
                }
                const HandCtlRead rd = ReadHandCtl(game, c);
                if (!rd.ok)
                    continue;
                bool in = false;
                for (const auto& grip : kHandCtlModels[c.model].grip)
                {
                    const Vector d = rd.Point(grip) - rd.at;
                    const float l[3] = { d.Dot(rd.bf), -d.Dot(rd.br), d.Dot(rd.bu) };
                    float sq = 0.f;
                    for (int k = 0; k < 3; ++k)
                    {
                        const float o = std::max({ mn[k] - l[k], l[k] - mx[k], 0.f });
                        sq += o * o;
                    }
                    in = in || sq <= kCtlBoxHu * kCtlBoxHu;
                }
                if (!in)
                    continue;
                bool known = false;
                for (const HandCtl& o : old)
                    if (o.index == i && o.prop == c.prop && o.model == c.model)
                    {
                        c = o;
                        known = true;
                    }
                if (!known && c.model == kBlastPlunger)
                {
                    // The maps give it a big valve's sound (Buttons.snd22) at the end of the push; a metal thud
                    // instead, always loaded (surface sounds). User 2026-12-24.
                    static const char kThud[] = "Metal_Box.ImpactHard";
                    const int off = FieldOf(map, "m_sNoise", kFieldSoundName);
                    static int s_soundLogs = 0;
                    const bool ok = off > 0 && ServerDataMap::WriteAt(ent, off, static_cast<const char*>(kThud));
                    if (s_soundLogs++ < 8)
                        Game::logMsg("Hand control: plunger %d end sound %s", i, ok ? "replaced" : "not found, the map's stays");
                }
                if (!known)
                {
                    c.gripOff = rd.Point(kHandCtlModels[c.model].grip[0]) - rd.at;
                    if (c.kind == CtlKind::Plunger)   // a save made half way
                        c.f = std::clamp((rd.at - rd.p1).Dot(rd.p2 - rd.p1) / (rd.p2 - rd.p1).LengthSqr(), 0.f, 1.f);
                    const Vector gp = rd.Point(kHandCtlModels[c.model].grip[0]);
                    static int s_logs = 0;
                    if (s_logs++ < 24)
                        Game::logMsg("Hand control: button %d with %s (prop %d), held at (%.1f,%.1f,%.1f)%s", i, kHandCtlModels[c.model].name, c.prop,
                            gp.x, gp.y, gp.z, rd.locked ? ", locked" : "");
                }
                out.push_back(c);
                break;
            }
        }
        return out;
    }

    // Blue Shift's freight engine (bs_c3m1b..d, user 2026-12-23): Use on the cab's control box puts the player at
    // the controls (game_ui: the stick runs a timer that adds to the speed counter, and the throttle handle only
    // follows it). By hand: taking the handle does that Use, then the handle is the throttle, as the rail trams'
    // lever: middle = stop, ahead / back of it = the way and the speed. Let go, the train goes on to the speed the
    // handle stands at (user 2026-12-29: put in the middle and let go, it kept its speed); leaving the controls stops
    // it, as in the game.
    struct Throttle
    {
        int handle = 0, box = 0, train = 0;   // the handle, the cab's control box, the func_tracktrain; 0 = none on this map
        bool held = false;
        bool settling = false;   // let go, not at the handle's speed yet
        float at = 0.5f;         // where the hand left the handle
        int going = 0;           // timer running for the hand: 1 faster ahead, -1 back, 0 none
        float pos = 0.5f;        // the handle, smoothed: the running engine shakes the view and the hand with it
        float set = 0.f;         // the map's speed counter, as the hand's timers have moved it
        int logs = 0;
    };
    constexpr float kThrottleStop = 0.15f;     // this near the middle = stop
    constexpr float kThrottleRate = 0.2f;      // the map's timers: 0.02 every 0.1 s

    bool IsThrottle(Game* game, void* ent, const void* map)
    {
        int child = 0;
        void* c = LeverChildOf(game, ent, map, &child);
        const void* cm = c ? DataMapOf(c) : nullptr;
        const char* model = nullptr;
        bool is = false;
        if (cm && ReadBytes(c, FieldOf(cm, "m_ModelName", kFieldModelName), &model, 4) && model)
        {
            BMVR_TRY { is = std::strstr(model, "train_engine_interior_handle") != nullptr; }
            __except (EXCEPTION_EXECUTE_HANDLER) { is = false; }
        }
        return is;
    }

    // An input to a named entity of the map, also one without an edict (counters, relays, timers): through the
    // game's own map logic, as an output `via` fires once.
    void SendNamed(void* via, void* player, const char* what)   // "target:input:parameter"
    {
        static char s_text[160];   // string_t: read by the call only
        if (!via || !BMVR_OFFSET_OK(kServerEntity_AcceptInputVtOff))
            return;
        std::snprintf(s_text, sizeof(s_text), "OnUser1 %s:0:1", what);
        BMVR_TRY
        {
            const char* text = s_text;
            Variant a{ { 0, 0, 0 }, 0xFFFFFFFFu, kFieldString };
            std::memcpy(&a.v[0], &text, sizeof(text));
            reinterpret_cast<tAcceptInput>(Vfn(via, Offsets::kServerEntity_AcceptInputVtOff))(via, "AddOutput", player, player, a, 0);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        SendInput(via, "FireUser1", player);
    }

    // The engine's parts, for the handle found.
    void FindThrottle(Game* game, int handle, Throttle& t)
    {
        Throttle n;
        if (t.handle == handle)
            n = t;
        n.handle = handle;
        n.box = n.train = 0;
        for (int i = 1; handle && i < kMaxEdicts; ++i)
        {
            void* e = game->ServerEntityByIndex(i);
            const void* m = e ? DataMapOf(e) : nullptr;
            const char* name = nullptr;
            char low[64]{};
            if (!m || !ReadBytes(e, FieldOf(m, "m_iName", kFieldString), &name, 4) || !name)
                continue;
            BMVR_TRY
            {
                for (int k = 0; k < 63 && name[k]; ++k)
                    low[k] = static_cast<char>(tolower(static_cast<unsigned char>(name[k])));
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { low[0] = 0; }
            if (!std::strcmp(low, "cftrain_engine_usercontrol"))
                n.box = i;
            else if (!std::strcmp(low, "cftrain_engine"))
                n.train = i;
        }
        if (handle && t.handle != handle)
            Game::logMsg("Train throttle: handle %d, control box %d, train %d", handle, n.box, n.train);
        t = n;
    }

    // At the controls: the box is a toggle button, thrown while they are taken.
    bool ThrottleTaken(Game* game, const Throttle& t, bool* locked = nullptr)
    {
        void* e = t.box ? game->ServerEntityByIndex(t.box) : nullptr;
        const void* m = e ? DataMapOf(e) : nullptr;
        int toggle = -1;
        bool lock = true;
        if (!ClassIs(m, "CBaseButton") || !ReadBytes(e, FieldOf(m, "m_toggle_state", kFieldInteger), &toggle, 4)
            || !ReadBytes(e, FieldOf(m, "m_bLocked", kFieldBoolean), &lock, 1))
            return false;
        if (locked)
            *locked = lock;
        return toggle == kTsAtTop;
    }

    // How fast the train runs now, -1 back .. 1 ahead of its top speed.
    float ThrottleSpeed(Game* game, const Throttle& t)
    {
        void* train = t.train ? game->ServerEntityByIndex(t.train) : nullptr;
        const void* m = train ? DataMapOf(train) : nullptr;
        float speed = 0.f, top = 0.f, dir = 1.f;
        if (!m || !ReadBytes(train, FieldOf(m, "m_flSpeed", kFieldFloat), &speed, 4)
            || !ReadBytes(train, FieldOf(m, "m_maxSpeed", kFieldFloat), &top, 4) || !(top > 1.f))
            return 0.f;
        ReadBytes(train, FieldOf(m, "m_dir", kFieldFloat), &dir, 4);
        return std::clamp(fabsf(speed) / top * (dir < 0.f ? -1.f : 1.f), -1.f, 1.f);
    }

    // The handle at pos (0..1), held or just let go (held false: what the hand had running stops). Works the map's
    // own timers as the stick does, until the train runs at the handle's speed: a direction the map has closed
    // (relay disabled) stays closed by itself.
    void ThrottleStep(Game* game, void* player, Throttle& t, void* via, float pos, bool held, float dt)
    {
        auto go = [&](int way) {
            if (way == t.going)
                return;
            if (t.going)
                SendNamed(via, player, t.going > 0 ? "cftrain_engine_acc:Disable:" : "cftrain_engine_dcc:Disable:");
            t.going = way;
        };
        if (!held)
        {
            go(0);
            return;
        }
        t.pos += (pos - t.pos) * (1.f - expf(-dt / 0.25f));
        t.set = std::clamp(t.set + static_cast<float>(t.going) * kThrottleRate * dt, -1.f, 1.f);
        float want = 2.f * (t.pos - 0.5f);
        want = fabsf(want) < kThrottleStop ? 0.f : std::clamp(want, -1.f, 1.f);
        const int was = t.going;
        if (want == 0.f && fabsf(t.set) < 0.05f)
        {
            go(0);
            if (t.set != 0.f)
                SendNamed(via, player, "cftrain_engine_speed:SetValue:0");   // the map stops it at 0
            t.set = 0.f;
        }
        else if (const float off = want - t.set; fabsf(off) > (t.going ? 0.02f : 0.08f))
        {
            const int way = off > 0.f ? 1 : -1;
            go(way);
            if (was != way)
                SendNamed(via, player, way > 0 ? "cftrain_engine_forward:Trigger:" : "cftrain_engine_backward:Trigger:");
        }
        else
            go(0);
        if (t.going != was && t.logs++ < 80)
            Game::logMsg("Train throttle: handle at %.2f, speed set %.2f, wanted %.2f, train runs %.2f: %s", t.pos, t.set, want,
                ThrottleSpeed(game, t), t.going > 0 ? "faster ahead" : t.going < 0 ? "faster back" : "holds");
    }

    // A valve that is a button to the game (func_rot_button carrying a wheel
    // prop: bm_c2a4a gas / water / hatch, bm_c1a4c oxygen / fuel, 180..720
    // deg): Use fires its outputs at once and the game then spins the wheel
    // from m_vecAngle1 to m_vecAngle2. By hand it works as a lever does: the
    // hand turns the entity between those angles, its Use goes out at the end
    // of the travel (or let go past kLeverFinish), and the game's own move
    // does what is left. Let go before that, it stays where it is.
    // A wheel on a motor (bm_c3a1a's hatch): the wheel hangs on a func_rotating
    // and an invisible func_button in front of it starts that motor and opens
    // the hatch. The hand turns the motor's entity from its start angle, the way
    // StartForward turns it, and the button gets the Use.
    constexpr float kMotorWheelDeg = 270.f;      // that hand turn (the map spins it 450 deg)
    constexpr float kMotorWheelButtonHu = 12.f;  // button box centre this close to the wheel's disc (there: 3.5)
    // A dial Use does not reach (bm_c4a1a1 a2b_button, bm_c4a1b airlock_switch_button): an invisible func_button
    // over it takes the Use and presses the dial. Turned by hand as the other dials, that button gets the Use.
    constexpr float kCoveredDialButtonHu = 6.f;  // button box centre this close to the dial's disc
    struct RotWheel
    {
        int index = 0;
        int button = 0;       // wheel on a motor, covered dial: the func_button that gets the Use (index = what turns)
        bool covered = false; // a dial under that button (kCoveredDialButtonHu), not a wheel on a motor
        bool held = false;
        bool stuck = false;   // locked, used or moving: does not turn
        bool done = false;    // Use sent by this hand
        bool back = false;    // lever: this pull starts thrown (f 1) and goes to the start (toggle buttons)
        bool spring = false;  // lever: let go short of kLeverFinish: back to where the pull started
        float f = 0.f;        // 0 start .. 1 end
        float tryDeg = 0.f;
        ULONGLONG lastTryMs = 0, doneMs = 0;
    };

    struct RotWheelRead
    {
        bool ok = false;
        WheelState w;
        float a1[3]{}, a2[3]{};
        float range = 0.f;    // a2 - a1 along w.axis (degrees, signed)
        Vector axis{};        // world
        bool atStart = false; // never used (TS_AT_BOTTOM)
        bool atEnd = false;   // resting thrown, and the next Use brings it back (toggle)
        bool lever = false;   // carries a lever handle, not a wheel
        bool motorOn = false; // wheel on a motor: the map is spinning it
        HandleRead handle;
    };

    // A prop parented straight to ent whose model the test accepts.
    template <typename Test>
    bool CarriesModel(Game* game, void* ent, const void* map, Test test)
    {
        uint32_t h = 0xFFFFFFFFu;
        ReadBytes(ent, FieldOf(map, "m_hMoveChild", kFieldEHandle), &h, 4);
        for (int n = 0; n < 8 && h != 0xFFFFFFFFu; ++n)
        {
            void* child = game->ServerEntityByIndex(static_cast<int>(h & Offsets::kEHandleEntryMask));
            const void* cm = child ? DataMapOf(child) : nullptr;
            if (!cm)
                return false;
            const char* model = nullptr;
            if (ReadBytes(child, FieldOf(cm, "m_ModelName", kFieldModelName), &model, 4) && test(model))
                return true;
            h = 0xFFFFFFFFu;
            ReadBytes(child, FieldOf(cm, "m_hMovePeer", kFieldEHandle), &h, 4);
        }
        return false;
    }

    bool CarriesAnyModel(Game* game, void* ent, const void* map)
    {
        return CarriesModel(game, ent, map, [](const char* m) {
            bool is = false;
            BMVR_TRY { is = m && std::strstr(m, ".mdl") != nullptr; }
            __except (EXCEPTION_EXECUTE_HANDLER) { is = false; }
            return is;
        });
    }

    bool CarriesWheel(Game* game, void* ent, const void* map)
    {
        return CarriesModel(game, ent, map, [](const char* m) { return WheelModelOf(m) != nullptr; });
    }

    // A dial knob button (kWheelModels knob): the hand turns it (RotWheel), no finger press.
    bool CarriesKnob(Game* game, void* ent, const void* map)
    {
        return CarriesModel(game, ent, map, [](const char* m) {
            const WheelModel* wm = WheelModelOf(m);
            return wm && wm->knob;
        });
    }

    // A button that is a lever to the player (func_rot_button with a lever
    // prop: bm_c2a4a lever_button, bm_c2a5b cave_button).
    bool CarriesLever(Game* game, void* ent, const void* map)
    {
        return CarriesModel(game, ent, map, [](const char* m) {
            bool is = false;
            BMVR_TRY { is = m && std::strstr(m, "lever") != nullptr; }
            __except (EXCEPTION_EXECUTE_HANDLER) { is = false; }
            return is;
        });
    }

    bool IsLeverCover(const void* ent, const void* map)
    {
        const char* model = nullptr;
        if (!ReadBytes(ent, FieldOf(map, "m_ModelName", kFieldModelName), &model, 4))
            return false;
        bool is = false;
        BMVR_TRY { is = model && std::strstr(model, kLeverCover) != nullptr; }
        __except (EXCEPTION_EXECUTE_HANDLER) { is = false; }
        return is;
    }

    // The body passes through a lever the hands own: its Use box (bm_c1a4c
    // turbine 40x37x24 over the handle, bm_c2a5a 19x27x34), the handle,
    // which swings out at the player during a throw, and the cover door's
    // misplaced block (kLeverCover). Same group as carried
    // props (player movement passes, Use and bullets hit). The maps leave
    // these at group 0, so that is what they get back, also when a save was
    // made with the lever taken over. The pivot of a self-Use lever is a
    // "passable door" (group 15, door spawnflag 4), but the game's collision
    // rule lets only the player's physics object (5) through that, not
    // player movement (8): its 16x16x28 block stopped the body 14 u in front
    // of the cabinet until the pull turned it into the wall (bm_c2a4b, user
    // 2026-12-17; rule read in server + client.dll). For the hands see
    // VR::IsLeverBox.
    void LeverBlocksBody(Game* game, const Lever& l, bool blocks)
    {
        constexpr int kNone = 0, kInteractiveDebris = 3, kPassableDoor = 15;   // COLLISION_GROUP_*
        constexpr int kSfDoorNonsolidToPlayer = 4;
        const int parts[4] = { l.door, l.button, l.child, l.cover };
        for (int k = 0; k < 4; ++k)
        {
            void* ent = parts[k] && (k != 1 || l.button != l.door) ? game->ServerEntityByIndex(parts[k]) : nullptr;
            const void* map = ent ? DataMapOf(ent) : nullptr;
            int group = -1;
            if (!map || !ReadBytes(ent, FieldOf(map, "m_CollisionGroup", kFieldInteger), &group, 4))
                continue;
            static std::vector<int> s_seen;
            if (std::find(s_seen.begin(), s_seen.end(), parts[k]) == s_seen.end() && s_seen.size() < 40)
            {
                s_seen.push_back(parts[k]);
                Game::logMsg("Physical lever: pivot %d, entity %d collision group %d", l.door, parts[k], group);
            }
            int own = kNone;
            if (k == 0)
            {
                int flags = 0;
                ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4);
                if (flags & kSfDoorNonsolidToPlayer)
                    own = kPassableDoor;
            }
            const int from = blocks ? kInteractiveDebris : own, to = blocks ? own : kInteractiveDebris;
            if (group != from)
                continue;
            const bool ok = ServerDataMap::SetServerCollisionGroup(ent, to);
            static int s_logs = 0;
            if (s_logs++ < 40)
                Game::logMsg("Physical lever: pivot %d, entity %d %s the player's body%s", l.door, parts[k],
                    blocks ? "blocks" : "no longer blocks", ok ? "" : " (FAILED)");
        }
    }

    // The same for a lever that is a button to the game (RotWheel): what turns and the handle on it, as LeverBlocksBody takes
    // them. The console lever in bm_c2a1b came down into the player's body and held them there (headset, 2026-12-28).
    Lever ButtonLeverParts(Game* game, int index)
    {
        Lever l;
        void* ent = game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        int child = 0;
        if (map && LeverChildOf(game, ent, map, &child))
        {
            l.door = index;
            l.child = child;
        }
        return l;
    }

    // What stops the player's body: server entities, with the groups the
    // game's rule lets player movement (8) through left out (read from
    // server.dll 2026-12-17). World and static props always count.
    class BodyBlockFilter : public CTraceFilter
    {
    public:
        explicit BodyBlockFilter(const void* player) : CTraceFilter(nullptr, 0), m_Player(player) {}
        bool ShouldHitEntity(IHandleEntity* ent, int) override
        {
            if (!ent || static_cast<const void*>(ent) == m_Player)
                return false;
            const void* map = DataMapOf(ent);
            int group = 0;
            if (!map || !ReadBytes(ent, FieldOf(map, "m_CollisionGroup", kFieldInteger), &group, 4))
                return false;
            for (int pass : { 1, 2, 3, 4, 10, 11, 12, 14, 16, 17, 18, 25, 26, 27 })
                if (group == pass)
                    return false;
            return true;
        }

    private:
        const void* m_Player;
    };

    // Log what is in the body's way next to a lever (an invisible box there
    // keeps the hand out of reach; user 2026-12-17). Log only.
    void LogBodyBlock(Game* game, void* player, const Vector& playerPos, const std::vector<Lever>& levers)
    {
        static ULONGLONG s_ms = 0;
        static int s_logs = 0, s_lastDoor = 0, s_lastBox = 0;
        static const void* s_lastEnt = nullptr;
        const ULONGLONG now = GetTickCount64();
        if (s_logs >= 60 || now - s_ms < 250 || !game->m_EngineTraceServer)
            return;
        s_ms = now;
        const void* pm = DataMapOf(player);
        int mnOff = 0, mxOff = 0;
        float mn[3]{}, mx[3]{};
        if (!pm || !CollisionOf(pm, mnOff, mxOff) || !ReadBytes(player, mnOff, mn, 12) || !ReadBytes(player, mxOff, mx, 12))
            return;
        for (const Lever& l : levers)
        {
            void* door = game->ServerEntityByIndex(l.door);
            const void* dm = door ? DataMapOf(door) : nullptr;
            Vector at{};
            if (!dm || !ReadBytes(door, FieldOf(dm, "m_vecAbsOrigin", kFieldPositionVector), &at, 12)
                || fabsf(at.z - playerPos.z) > 96.f)
                continue;
            Vector to = at - playerPos;
            to.z = 0.f;
            const float dist = to.Length();
            if (dist > 64.f || dist < 1.f)
                continue;
            // 1 u up: the floor is not in the way.
            const Vector from = playerPos + Vector(0.f, 0.f, 1.f);
            Ray_t ray;
            ray.Init(from, from + to * (std::min(dist, 8.f) / dist), Vector(mn[0], mn[1], mn[2]), Vector(mx[0], mx[1], mx[2]));
            BodyBlockFilter filter(player);
            CGameTrace tr{};
            tr.fraction = 1.f;
            constexpr unsigned int kMaskPlayerSolid = 0x0201400B;
            game->m_EngineTraceServer->TraceRay(ray, kMaskPlayerSolid, &filter, &tr);
            if (!tr.startsolid && tr.fraction >= 1.f)
                return;
            if (tr.m_pEnt == s_lastEnt && tr.hitbox == s_lastBox && l.door == s_lastDoor)
                return;
            s_lastEnt = tr.m_pEnt;
            s_lastBox = tr.hitbox;
            s_lastDoor = l.door;
            ++s_logs;
            const void* em = tr.m_pEnt ? DataMapOf(tr.m_pEnt) : nullptr;
            int group = -1;
            const char* model = nullptr;
            char name[96] = "?";
            if (em)
            {
                ReadBytes(tr.m_pEnt, FieldOf(em, "m_CollisionGroup", kFieldInteger), &group, 4);
                if (ReadBytes(tr.m_pEnt, FieldOf(em, "m_ModelName", kFieldModelName), &model, 4) && model)
                    BMVR_TRY { std::strncpy(name, model, sizeof(name) - 1); name[sizeof(name) - 1] = 0; }
                    __except (EXCEPTION_EXECUTE_HANDLER) { name[0] = '?'; name[1] = 0; }
            }
            Game::logMsg("Lever %d: body at (%.0f,%.0f,%.0f) height %.0f, %.0f u from the pivot, stopped by %s group %d, static prop %d (contents 0x%X, normal %.2f,%.2f,%.2f%s)",
                l.door, playerPos.x, playerPos.y, playerPos.z, mx[2] - mn[2], dist, name, group, tr.hitbox - 1, tr.contents,
                tr.plane.normal.x, tr.plane.normal.y, tr.plane.normal.z, tr.startsolid ? ", inside it" : "");
            return;
        }
    }

    // A wheel on a motor (RotWheel::button); button 0: only the wheel itself (the scan, before a button is found).
    RotWheelRead ReadMotorWheel(Game* game, int index, int button, const Vector& playerPos)
    {
        RotWheelRead r;
        void* ent = game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        void* btn = button ? game->ServerEntityByIndex(button) : nullptr;
        const void* bm = btn ? DataMapOf(btn) : nullptr;
        float move[3]{}, speed = 0.f;
        int toggle = kTsAtBottom;
        if (!ClassIs(map, "CFuncRotating") || !CarriesWheel(game, ent, map)
            || !ReadBytes(ent, FieldOf(map, "m_angStart", kFieldVector), r.a1, 12)
            || !ReadBytes(ent, FieldOf(map, "m_vecMoveAng", kFieldVector), move, 12)
            || !ReadBytes(ent, FieldOf(map, "m_flSpeed", kFieldFloat), &speed, 4)
            || !ReadBytes(ent, FieldOf(map, "m_angRotation", kFieldVector), r.w.ang, 12)
            || !ReadBytes(ent, FieldOf(map, "m_vecAbsOrigin", kFieldPositionVector), &r.w.origin, 12))
            return r;
        if (button && (!ClassIs(bm, "CBaseButton")
            || !ReadBytes(btn, FieldOf(bm, "m_toggle_state", kFieldInteger), &toggle, 4)
            || !ReadBytes(btn, FieldOf(bm, "m_bLocked", kFieldBoolean), &r.w.locked, 1)))
            return r;
        for (int k = 0; k < 3; ++k)
        {
            r.a2[k] = r.a1[k];
            if (fabsf(move[k]) > 0.5f)
            {
                r.w.axis = k;
                r.range = move[k] > 0.f ? kMotorWheelDeg : -kMotorWheelDeg;
            }
        }
        if (r.range == 0.f)
            return r;
        r.a2[r.w.axis] += r.range;
        r.w.deg = r.w.ang[r.w.axis];
        r.w.moveDist = kMotorWheelDeg;
        r.motorOn = speed != 0.f;
        r.atStart = toggle == kTsAtBottom && !r.motorOn;
        r.axis = AxisFor(r.w.ang, r.w.axis);
        r.w.ok = std::isfinite(r.w.deg) && std::isfinite(r.axis.x + r.axis.y + r.axis.z)
            && std::isfinite(r.w.origin.x + r.w.origin.y + r.w.origin.z);
        r.ok = WheelFromModel(game, index, ent, playerPos, r.w, &r.axis);
        return r;
    }

    // covered: a dial without a Use of its own (kCoveredDialButtonHu); button = the one over it, 0: not found yet (the scan).
    RotWheelRead ReadRotWheel(Game* game, int index, const Vector& playerPos, bool covered = false, int button = 0)
    {
        RotWheelRead r;
        void* ent = game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        float abs[3]{};
        int toggle = -1;
        if (!ClassIs(map, "CBaseButton")
            || !ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &r.w.spawnflags, 4)
            || ((r.w.spawnflags & kSfUseActivates) != 0) == covered || (covered && !CarriesKnob(game, ent, map))
            || !ReadBytes(ent, FieldOf(map, "m_vecAngle1", kFieldVector), r.a1, 12)
            || !ReadBytes(ent, FieldOf(map, "m_vecAngle2", kFieldVector), r.a2, 12)
            || !ReadBytes(ent, FieldOf(map, "m_angRotation", kFieldVector), r.w.ang, 12)
            || !ReadBytes(ent, FieldOf(map, "m_angAbsRotation", kFieldVector), abs, 12)
            || !ReadBytes(ent, FieldOf(map, "m_vecAbsOrigin", kFieldPositionVector), &r.w.origin, 12)
            || !ReadBytes(ent, FieldOf(map, "m_toggle_state", kFieldInteger), &toggle, 4)
            || !ReadBytes(ent, FieldOf(map, "m_bLocked", kFieldBoolean), &r.w.locked, 1))
            return r;
        for (int k = 0; k < 3; ++k)
            if (const float d = r.a2[k] - r.a1[k]; fabsf(d) > fabsf(r.range))
            {
                r.range = d;
                r.w.axis = k;
            }
        void* leverChild = LeverChildOf(game, ent, map);
        if (!std::isfinite(r.range) || fabsf(r.range) < (leverChild ? 10.f : 30.f) || (!leverChild && !CarriesWheel(game, ent, map)))
            return r;   // a plain button does not turn
        r.w.deg = r.w.ang[r.w.axis];
        r.atStart = toggle == kTsAtBottom;
        if (button)
        {
            void* btn = game->ServerEntityByIndex(button);
            const void* bm = btn ? DataMapOf(btn) : nullptr;
            if (!ClassIs(bm, "CBaseButton") || !ReadBytes(btn, FieldOf(bm, "m_toggle_state", kFieldInteger), &toggle, 4)
                || !ReadBytes(btn, FieldOf(bm, "m_bLocked", kFieldBoolean), &r.w.locked, 1))
                return r;
            r.atStart = r.atStart && toggle == kTsAtBottom;
        }
        if (leverChild)
        {
            bool parented = false;
            r.lever = true;
            r.atEnd = toggle == kTsAtTop && (r.w.spawnflags & kSfToggle);
            r.w.moveDist = fabsf(r.range);
            r.ok = PivotAxis(game, ent, map, r.w.ang, r.w.axis, r.axis, r.w.origin, parented)
                && ReadHandle(game, leverChild, parented, r.handle)
                && std::isfinite(r.w.deg) && std::isfinite(r.axis.x + r.axis.y + r.axis.z);
            return r;
        }
        // The angles are the parent's (bm_c2a4a's hatch valve hangs on a
        // hatch turned 270 deg): the local axis through the entity's own
        // frame, which is the same vector in local and world terms.
        Vector lf{}, lr{}, lu{}, wf{}, wr{}, wu{};
        QAngle::AngleVectors(QAngle(r.w.ang[0], r.w.ang[1], r.w.ang[2]), &lf, &lr, &lu);
        QAngle::AngleVectors(QAngle(abs[0], abs[1], abs[2]), &wf, &wr, &wu);
        const Vector local = AxisFor(r.w.ang, r.w.axis);
        r.axis = wf * local.Dot(lf) + wr * local.Dot(lr) + wu * local.Dot(lu);
        r.w.moveDist = fabsf(r.range);
        r.w.ok = std::isfinite(r.w.deg) && std::isfinite(r.axis.x + r.axis.y + r.axis.z)
            && std::isfinite(r.w.origin.x + r.w.origin.y + r.w.origin.z);
        r.ok = WheelFromModel(game, index, ent, playerPos, r.w, &r.axis);
        return r;
    }

    RotWheelRead ReadRotWheel(Game* game, const RotWheel& rw, const Vector& playerPos)
    {
        if (rw.button && !rw.covered)
            return ReadMotorWheel(game, rw.index, rw.button, playerPos);
        return ReadRotWheel(game, rw.index, playerPos, rw.covered, rw.button);
    }

    float RotWheelFrac(const RotWheelRead& r)
    {
        return std::clamp((r.w.deg - r.a1[r.w.axis]) / r.range, 0.f, 1.f);
    }

    // A door the hands open (PhysicalDoors): driving state kept across scans.
    struct Door
    {
        int index = 0;
        void* ent = nullptr;         // the entity at index when listed (a load makes new ones: state starts over)
        int model = 0;               // DoorModelRow
        int leaf = 0;                // brush door (CRotDoor): the prop on it that is drawn; 0 a prop_door_rotating
        int leafGroup = 0;           // ... and its collision group (DoorLetsBodyThrough)
        int logs = 0, pushLogs = 0, bodyLogs = 0;   // log lines written (kDoorLogs; kDoorPushLogs each for pushes, body passes)
        bool portalClosedLogged = false;   // a portal read closed while ajar by hand: logged once per opening
        std::vector<int> portals;    // func_areaportal entities whose target is this door or its partner leaf, or that its outputs open
        std::vector<int> portalsStay;   // of those, the ones the map opens but never shuts
        std::string name, slave;     // targetname, partner leaf's name (m_SlaveName; double doors)
        bool held = false;
        bool stuck = false;          // grabbed while moving by itself: holds only
        bool rattled = false;        // locked: this press of the handle sent its Use (the game's locked sound)
        bool notOfferedLogged = false;   // near but not offered (moving / game-owned state): logged once
        bool ajar = false;           // moved off shut by hand: AJAR, portals open
        bool anim = false;           // handle on the "open" sequence, held still
        int animParity = 0;          // ... and the entity's m_nNewSequenceParity then (SetDoorHandle)
        float still = 1.f;           // how long it has (nearly) not moved (s), and the way the last creak went: DoorSounds
        float swing = 0.f;          // its speed (deg/s, signed) over the last ~0.05 s: DoorSounds
        int creakDir = 0;
        bool creakReady = true;      // it came to rest, was held or was shut since the last creak
        ULONGLONG creakMs = 0, endMs = 0;   // last creak, last shut / open-stop sound
        float handleDeg = 0.f;       // handle turn now
        bool latchFree = false;      // the latch is out of the way (held: as the hand has it, DoorModel::latchFree)
        float vel = 0.f;             // swing speed (deg/s): a push or a throw carries on, slowing down
        bool passable = false;       // in the player's box: the body passes (DoorLetsBodyThrough)
        Vector bodyWas{};            // the player last step, and when they last came nearer to it
        ULONGLONG bodyCameMs = 0;
        ULONGLONG handToBodyMs = 0;  // ... and when a hand last drove it toward them
        int ownGroup = 0;            // its collision group before that
        // The map's outputs (OnOpen ...), fired as the game's own opening and closing do (DoorOutputs).
        bool evInit = false;         // the three below are known (first step after a load / a new scan)
        bool opened = false;         // its opening has fired, and its closing not since
        bool fullDone = false;       // ... and its "fully open"
        bool byGame = false;         // the game is moving it: its own code fires them
        bool gameShut = false;       // ... and just shut it
        float evBase = 0.f;          // the angle the map put it ajar at (deg)
        float openSide = 0.f;        // the player's side of the doorway when it opened (+ / -, 0 unknown)
        // After this server step, for DoorOutputs:
        bool nowOk = false, nowCloses = false, nowSpawnAjar = false;
        int nowState = 0, nowMaster = 0;
        float nowRel = 0.f, nowRange = 1.f, nowSide = 0.f, nowAlong = 0.f, nowWidth = 0.f;
    };

    // Each listed door's angle after the server step (PhysicalValveServerTick, CreateMove), for the
    // client's smoothed draw of a door the hands moved (VR::DoorDrawPoses). Same thread in single
    // player; the lock keeps it safe if the step ever moves.
    struct DoorPub
    {
        int index = 0;
        Vector hinge{};
        float pitch = 0.f, roll = 0.f, closedYaw = 0.f;
        float rel = 0.f, vel = 0.f, lo = 0.f, hi = 0.f;   // yaw off shut now, coasting speed (deg/s), range
        double t = 0.0;                                  // when (DoorClockS)
        bool held = false;
        int leaf = 0;                                    // Door::leaf
        int bones = 0;                                   // TrapDoor::prop: the leaf is bones of this prop
        float handleDeg = 0.f;                           // ... and its handle's turn
    };
    std::mutex g_DoorPubMutex;
    std::vector<DoorPub> g_DoorPub;
    double DoorClockS()
    {
        using namespace std::chrono;
        return duration<double>(steady_clock::now().time_since_epoch()).count();
    }
    void PublishDoor(const DoorPub& p)
    {
        std::lock_guard<std::mutex> lock(g_DoorPubMutex);
        for (DoorPub& q : g_DoorPub)
            if (q.index == p.index)
            {
                q = p;
                return;
            }
        g_DoorPub.erase(std::remove_if(g_DoorPub.begin(), g_DoorPub.end(), [&](const DoorPub& q) { return p.t - q.t > 2.0; }),
            g_DoorPub.end());
        g_DoorPub.push_back(p);
    }

    void UnpublishDoor(int index)
    {
        std::lock_guard<std::mutex> lock(g_DoorPubMutex);
        g_DoorPub.erase(std::remove_if(g_DoorPub.begin(), g_DoorPub.end(), [&](const DoorPub& q) { return q.index == index; }), g_DoorPub.end());
    }

    // A door in the player's box (pulled into the body, let go there, pushed
    // shut past the player) takes the carried props' group while it is:
    // player movement passes, bullets, NPCs and Use still hit it (the rule
    // read in server.dll 2026-12-17, see LeverBlocksBody). The map's group
    // comes back once the body is clear.
    void DoorLetsBodyThrough(Game* game, void* ent, Door& d, bool pass)
    {
        constexpr int kInteractiveDebris = 3;   // COLLISION_GROUP_INTERACTIVE_DEBRIS
        if (pass == d.passable || !ent)
            return;
        const void* map = DataMapOf(ent);
        int group = -1;
        if (!map || !ReadBytes(ent, FieldOf(map, "m_CollisionGroup", kFieldInteger), &group, 4))
            return;
        bool ok = true;
        if (pass)
        {
            d.ownGroup = group;
            ok = group == kInteractiveDebris || ServerDataMap::SetServerCollisionGroup(ent, kInteractiveDebris);
        }
        else if (group == kInteractiveDebris)
            ok = ServerDataMap::SetServerCollisionGroup(ent, d.ownGroup);
        d.passable = pass;
        // A brush door's leaf: the prop on it is as solid as the brush.
        if (void* leaf = d.leaf ? game->ServerEntityByIndex(d.leaf) : nullptr)
        {
            int own = -1;
            const void* lm = DataMapOf(leaf);
            if (lm && ReadBytes(leaf, FieldOf(lm, "m_CollisionGroup", kFieldInteger), &own, 4) && (own == kInteractiveDebris) != pass)
            {
                if (pass)
                    d.leafGroup = own;
                ServerDataMap::SetServerCollisionGroup(leaf, pass ? kInteractiveDebris : d.leafGroup);
            }
        }
        if (d.bodyLogs++ < kDoorPushLogs)
            Game::logMsg("Door %d: the body %s (collision group %d -> %d)%s", d.index, pass ? "passes" : "is blocked again",
                group, pass ? kInteractiveDebris : d.ownGroup, ok ? "" : " (FAILED)");
    }

    std::string SafeString(const char* s);

    // A sound of the game's sound scripts from this entity; stop: cut it instead. False: functions not found.
    bool EntitySound(void* ent, const char* name, bool stop = false)
    {
        using tEmitSound = void(__thiscall*)(void*, const char*, float, float*);
        using tStopSound = void(__thiscall*)(void*, const char*);
        static int s_state = 0;   // 0 unchecked, 1 ok, -1 off
        static tEmitSound s_emit = nullptr;
        static tStopSound s_stop = nullptr;
        if (s_state == 0)
        {
            s_state = -1;
            unsigned char* base = reinterpret_cast<unsigned char*>(GetModuleHandleA("server.dll"));
            static const unsigned char kEmit[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x6C, 0x56, 0x57, 0x8B, 0xF9, 0x8B, 0x0D };
            static const unsigned char kStop[] = { 0x55, 0x8B, 0xEC, 0x51, 0x8B, 0x41, 0x18, 0x56, 0x85, 0xC0, 0x74, 0x06,
                0x0F, 0xBF, 0x70, 0x06 };
            bool match = false;
            if (base)
            {
                BMVR_TRY
                {
                    match = std::memcmp(base + Offsets::kCBaseEntity_EmitSound_Server, kEmit, sizeof(kEmit)) == 0
                        && std::memcmp(base + Offsets::kCBaseEntity_StopSound_Server, kStop, sizeof(kStop)) == 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER) { match = false; }
            }
            if (match)
            {
                s_emit = reinterpret_cast<tEmitSound>(base + Offsets::kCBaseEntity_EmitSound_Server);
                s_stop = reinterpret_cast<tStopSound>(base + Offsets::kCBaseEntity_StopSound_Server);
                s_state = 1;
            }
            Game::logMsg("Physical doors: server EmitSound / StopSound %s", match ? "ok" : "bytes differ: doors and struck vents are silent");
            if (!match)
                Game::noteMissingOffset("server EmitSound / StopSound (physical door sounds)");
        }
        if (s_state != 1 || !ent || !name)
            return false;
        BMVR_TRY
        {
            if (stop)
                s_stop(ent, name);
            else
                s_emit(ent, name, 0.f, nullptr);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        return true;
    }

    // The door's own sounds (map override or the model's, resolved by the game at spawn: string_t), played as the
    // game's DoorOpen / DoorClose do. Swung by hand the door never runs those (user 2026-12-21: no squeak).
    // stop: cut it instead. False: silent door, no such sound, functions not found.
    // always: this sound instead of a field's.
    bool DoorSound(void* ent, const char* field, bool stop = false, const char* always = nullptr)
    {
        const void* m = ent ? DataMapOf(ent) : nullptr;
        if (!m)
            return false;
        constexpr int kSfDoorSilent = 0x1000;
        int flags = 0;
        const char* name = nullptr;
        if (!ReadBytes(ent, FieldOf(m, "m_spawnflags", kFieldInteger), &flags, 4) || (flags & kSfDoorSilent)
            || (!always && !ReadBytes(ent, FieldOf(m, field, kFieldSoundName), &name, 4)))
            return false;
        if (always)
            name = always;
        if (SafeString(name).empty())
            return false;
        static int s_logs = 0;
        if (!stop && s_logs++ < 40)
            Game::logMsg("Door sound: %s \"%s\"", field, SafeString(name).c_str());
        return EntitySound(ent, name, stop);
    }

    // Swung by hand from `from` to `to` (yaw off shut) this tick: a creak as it swings free (let go with speed, pushed,
    // a struck bar) or turns back, the shut sound at shut, the stop at an open end. In the hand it does not creak: the
    // clip has a fixed length and fits the swing after the release (user 2026-12-21). So it only plays when a real
    // swing follows: a door eased open and let go near the end played the whole clip over a few degrees (user
    // 2026-12-23).
    constexpr float kCreakSpeed = 45.f;    // deg/s at least
    constexpr float kCreakTravel = 25.f;   // deg at least still to go
    // How far a free door at `rel` still swings: slows down as in the server step, stops at its ends and at shut.
    float DoorCoastTravel(float rel, float vel, float lo, float hi)
    {
        constexpr float kStep = 0.02f;
        float gone = 0.f;
        for (float v = fabsf(vel), t = 0.f; v > 0.f && t < 3.f; t += kStep)
        {
            gone += v * kStep;
            v = v * expf(-bmvr::g_DoorFriction * kStep) - bmvr::g_DoorDrag * kStep;
        }
        const float room = vel > 0.f ? (rel < 0.f ? -rel : hi - rel) : (rel > 0.f ? rel : rel - lo);
        return std::min(gone, std::max(room, 0.f));
    }

    // coast: the speed it swings on with by itself (0: it goes with a hand or the body).
    void DoorSounds(void* ent, Door& d, float from, float to, float lo, float hi, float dt, ULONGLONG now, float coast)
    {
        if (dt <= 0.f)
            return;
        // Not one step's own speed: the body shoves it in whole degrees and steps can be 1-2 ms apart, so a door that
        // crept read as 65-90 deg/s and played its moving or stop sound (user 2026-12-24: at odd moments).
        d.swing += ((to - from) / dt - d.swing) * (1.f - expf(-dt / 0.05f));
        const float speed = std::max(fabsf(d.swing), to != from ? fabsf(coast) : 0.f);   // (stopped by the body: no swing)
        const int dir = to > from ? 1 : to < from ? -1 : 0;
        // A brush door opens and shuts with one sound each, played as it leaves shut and is back (the server step:
        // eased shut in the hand it never jumps to 0 from half a degree); no creak.
        const bool brush = d.leaf != 0;
        if (to == 0.f && fabsf(from) >= 0.5f)
        {
            if (!brush && now - d.endMs > 300)
            {
                DoorSound(ent, "m_SoundMoving", true);
                DoorSound(ent, "m_SoundClose");
                d.endMs = now;
            }
            d.still = 1.f;   // the next opening creaks again
            d.creakReady = true;
            return;
        }
        if (to != 0.f && lo < hi && speed > 30.f && (to <= lo || to >= hi) && now - d.endMs > 300)
        {
            DoorSound(ent, brush ? "m_NoiseArrived" : "m_SoundOpen");
            d.endMs = now;
        }
        else if (!brush && !d.held && speed > kCreakSpeed && (d.creakReady || dir != d.creakDir) && now - d.creakMs > 900)
        {
            const float travel = DoorCoastTravel(to, dir * speed, lo, hi);
            if (travel >= kCreakTravel)
            {
                DoorSound(ent, "m_SoundMoving");
                d.creakMs = now;
                d.creakDir = dir;
                d.creakReady = false;
            }
            static int s_logs = 0;
            if (s_logs++ < 40)
                Game::logMsg("Door %d: swings at %.0f deg/s from %.1f, %.0f deg to go: %s", d.index, speed, to, travel,
                    travel >= kCreakTravel ? "moving sound" : "no moving sound");
        }
        d.still = d.held ? 1.f : speed < 8.f ? d.still + dt : 0.f;   // held: the release creaks
        if (d.still >= 0.25f)
            d.creakReady = true;
    }

    struct DoorRead
    {
        bool ok = false;
        Vector origin{};
        float ang[3]{}, closed[3]{}, fwd[3]{}, back[3]{};
        int dir = 0, state = 0;
        bool locked = false;
        bool autoReturnRead = false;
        float autoReturn = -1.f;               // m_flAutoReturnDelay: < 0 stays open once opened
        float lo = 0.f, hi = 0.f, rel = 0.f;   // yaw range and now, from shut (deg)
        Vector f{}, r{}, u{};
        int master = 0;                        // double door: the leaf the game works both by (0: this one)
        bool closes = false;                   // Use shuts it again (SF_DOOR_USE_CLOSES; of the master)
        bool brush = false;                    // a CRotDoor (func_door_rotating), not a prop_door_rotating
    };

    // CRotDoor: m_toggle_state 0 open, 1 shut, 2 opening, 3 shutting (DoorState_t 2, 0, 1, 3 for the code here). It
    // has no "ajar": off shut by hand it is open for the game.
    constexpr int kSfRotDoorToggle = 32;       // Use shuts it again
    bool ReadRotDoor(void* ent, const void* m, DoorRead& d)
    {
        int toggle = -1, flags = 0;
        if (!ReadBytes(ent, FieldOf(m, "m_vecAbsOrigin", kFieldPositionVector), &d.origin, 12)
            || !ReadBytes(ent, FieldOf(m, "m_angRotation", kFieldVector), d.ang, 12)
            || !ReadBytes(ent, FieldOf(m, "m_vecAngle1", kFieldVector), d.closed, 12)
            || !ReadBytes(ent, FieldOf(m, "m_vecAngle2", kFieldVector), d.fwd, 12)
            || !ReadBytes(ent, FieldOf(m, "m_toggle_state", kFieldInteger), &toggle, 4) || toggle < 0 || toggle > 3
            || !ReadBytes(ent, FieldOf(m, "m_spawnflags", kFieldInteger), &flags, 4)
            || !ReadBytes(ent, FieldOf(m, "m_bLocked", kFieldBoolean), &d.locked, 1))
            return false;
        static constexpr int kState[4] = { kDoorStateOpen, kDoorStateClosed, 1, 3 };
        d.brush = true;
        d.state = kState[toggle];
        d.autoReturnRead = ReadBytes(ent, FieldOf(m, "m_flWait", kFieldFloat), &d.autoReturn, 4);
        d.closes = (flags & kSfRotDoorToggle) != 0;
        for (int k = 0; k < 3; k += 2)   // upright, turning about z only
            if (fabsf(WrapDeg(d.ang[k])) > 1.f || fabsf(WrapDeg(d.closed[k])) > 1.f || fabsf(WrapDeg(d.fwd[k])) > 1.f)
                return false;
        const float open = WrapDeg(d.fwd[1] - d.closed[1]);
        d.lo = std::min(0.f, open);
        d.hi = std::max(0.f, open);
        d.rel = WrapDeg(d.ang[1] - d.closed[1]);
        QAngle::AngleVectors(QAngle(d.ang[0], d.ang[1], d.ang[2]), &d.f, &d.r, &d.u);
        d.ok = d.hi - d.lo > 5.f;
        return d.ok;
    }

    DoorRead ReadDoor(void* ent)
    {
        DoorRead d;
        const void* m = ent ? DataMapOf(ent) : nullptr;
        if (ClassIs(m, "CRotDoor"))
        {
            ReadRotDoor(ent, m, d);
            return d;
        }
        if (!ClassIs(m, "CPropDoorRotating"))
            return d;
        if (!ReadBytes(ent, FieldOf(m, "m_vecAbsOrigin", kFieldPositionVector), &d.origin, 12)
            || !ReadBytes(ent, FieldOf(m, "m_angRotation", kFieldVector), d.ang, 12)
            || !ReadBytes(ent, FieldOf(m, "m_angRotationClosed", kFieldVector), d.closed, 12)
            || !ReadBytes(ent, FieldOf(m, "m_angRotationOpenForward", kFieldVector), d.fwd, 12)
            || !ReadBytes(ent, FieldOf(m, "m_angRotationOpenBack", kFieldVector), d.back, 12)
            || !ReadBytes(ent, FieldOf(m, "m_eOpenDirection", kFieldInteger), &d.dir, 4)
            || !ReadBytes(ent, FieldOf(m, "m_eDoorState", kFieldInteger), &d.state, 4)
            || !ReadBytes(ent, FieldOf(m, "m_bLocked", kFieldBoolean), &d.locked, 1))
            return d;
        d.autoReturnRead = ReadBytes(ent, FieldOf(m, "m_flAutoReturnDelay", kFieldFloat), &d.autoReturn, 4);
        // Upright doors only (yaw hinge).
        if (fabsf(WrapDeg(d.ang[0])) > 1.f || fabsf(WrapDeg(d.ang[2])) > 1.f)
            return d;
        const float df = WrapDeg(d.fwd[1] - d.closed[1]), db = WrapDeg(d.back[1] - d.closed[1]);
        // m_eOpenDirection: 0 both ways, 1 forward only, 2 backward only.
        d.lo = d.dir == 1 ? std::min(0.f, df) : d.dir == 2 ? std::min(0.f, db) : std::min(df, db);
        d.hi = d.dir == 1 ? std::max(0.f, df) : d.dir == 2 ? std::max(0.f, db) : std::max(df, db);
        d.rel = WrapDeg(d.ang[1] - d.closed[1]);
        QAngle::AngleVectors(QAngle(d.ang[0], d.ang[1], d.ang[2]), &d.f, &d.r, &d.u);
        d.ok = true;
        return d;
    }

    // A double door's second leaf goes by its master, as the game's Use does: locked with it, shut again by Use or
    // not (server.dll 26768221: Use 0x25B420 passes it on to m_hMaster, 0x258E9B asks m_spawnflags bit 13).
    void DoorMaster(Game* game, void* ent, DoorRead& r)
    {
        constexpr int kSfDoorUseCloses = 0x2000;
        if (r.brush)
            return;   // no partner leaf; `closes` is read already
        void* lead = ent;
        uint32_t master = 0xFFFFFFFFu;
        if (ReadBytes(ent, FieldOf(DataMapOf(ent), "m_hMaster", kFieldEHandle), &master, 4) && master != 0xFFFFFFFFu && (master & 0x1FFF))
            if (void* e = game->ServerEntityByIndex(master & 0x1FFF); e && e != ent && ClassIs(DataMapOf(e), "CPropDoorRotating"))
            {
                bool locked = false;
                lead = e;
                r.master = master & 0x1FFF;
                if (ReadBytes(e, FieldOf(DataMapOf(e), "m_bLocked", kFieldBoolean), &locked, 1))
                    r.locked = r.locked || locked;
            }
        int flags = 0;
        r.closes = ReadBytes(lead, FieldOf(DataMapOf(lead), "m_spawnflags", kFieldInteger), &flags, 4) && (flags & kSfDoorUseCloses);
    }

    // Fires a door's output with all the map hung on it: delays, times to fire, parameters are the game's.
    // False: nothing on it, or the function was not found.
    bool FireDoorOutput(void* ent, const char* field, void* activator)
    {
        using tFireOutput = void(__thiscall*)(void*, void*, void*, float);
        static int s_state = 0;   // 0 unchecked, 1 ok, -1 off
        static tFireOutput s_fire = nullptr;
        if (s_state == 0)
        {
            unsigned char* base = reinterpret_cast<unsigned char*>(GetModuleHandleA("server.dll"));
            static const unsigned char kFire[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14, 0xD9, 0x45, 0x10, 0x8B, 0xD1, 0x51, 0xD9, 0x1C, 0x24,
                0xFF, 0x75, 0x0C };
            bool match = false;
            if (base)
            {
                BMVR_TRY { match = std::memcmp(base + Offsets::kCOutputEvent_FireOutput_Server, kFire, sizeof(kFire)) == 0; }
                __except (EXCEPTION_EXECUTE_HANDLER) { match = false; }
            }
            s_state = match ? 1 : -1;
            s_fire = match ? reinterpret_cast<tFireOutput>(base + Offsets::kCOutputEvent_FireOutput_Server) : nullptr;
            Game::logMsg("Physical doors: server FireOutput %s", match ? "ok" : "bytes differ: doors opened by hand start nothing in the map");
            if (!match)
                Game::noteMissingOffset("server COutputEvent::FireOutput (what the map does when a door opens)");
        }
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const int off = map ? FieldOf(map, field, kFieldCustom) : -1;
        void* actions = nullptr;
        if (s_state != 1 || off <= 0 || !ReadBytes(ent, off + static_cast<int>(sizeof(Variant)), &actions, 4) || !actions)
            return false;
        BMVR_TRY { s_fire(static_cast<char*>(ent) + off, activator, ent, 0.f); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        return true;
    }

    // Headless (bmvr_door <x y z> <deg>): the door hinged there is swung to that angle off shut.
    struct DoorTest { bool active = false; Vector at{}; float rel = 0.f; };
    DoorTest s_doorTest;

    // Opened, fully open and shut by hand, for the map: the outputs the game's own DoorOpen / DoorOpenMoveDone /
    // DoorClose / DoorCloseMoveDone fire (server.dll 26768221 0x253E20 / 0x253F90 / 0x253BF0 / 0x253D30), which a
    // door turned by a hand never runs (user 2026-12-23: the level change at the end of bm_c2a5i, scenes).
    // - The leaves of a double door open and shut together for the map, as in the game: the first one moved opens
    //   both, the last one shut shuts both; one leaf far enough open, or the player through, is "fully open".
    // - A door Use does not shut (no SF_DOOR_USE_CLOSES) opens once: shut by hand it says nothing, and opened
    //   again nothing starts twice. It is left AJAR at shut, so a save keeps that.
    // - A door the game moves fires them itself.
    constexpr float kDoorOpenedDeg = 5.f;      // off shut (from where the map left it ajar): opened
    constexpr float kDoorFullPart = 0.8f;      // of its range: fully open
    void DoorOutputs(Game* game, std::vector<Door>& doors, void* player)
    {
        constexpr int kOpening = 1, kClosing = 3;
        auto key = [](const Door& d) { return d.nowMaster ? d.nowMaster : d.index; };
        auto full = [](const Door& d) { return fabsf(d.nowRel) >= kDoorFullPart * d.nowRange; };
        for (Door& d : doors)
        {
            if (!d.nowOk)
                continue;
            const bool moving = d.nowState == kOpening || d.nowState == kClosing;
            if (!d.evInit)
            {
                d.evBase = 0.f;
                d.opened = d.nowState != kDoorStateClosed;
                if (d.nowState == kDoorStateAjar)
                {
                    if (d.nowSpawnAjar)
                    {
                        d.evBase = d.nowRel;
                        d.opened = false;
                    }
                    else   // at shut: a door that opens once, shut by hand
                        d.opened = fabsf(d.nowRel) < 0.5f || fabsf(d.nowRel) >= kDoorOpenedDeg;
                }
                d.fullDone = d.opened && (d.nowState == kDoorStateOpen || full(d));
                d.openSide = fabsf(d.nowSide) > 8.f ? d.nowSide : 0.f;
            }
            if (moving)
            {
                if (d.nowState == kOpening && !d.byGame && d.evInit && d.opened && d.logs++ < kDoorLogs)
                    Game::logMsg("Door %d: the game opens it after the hand did: the map's OnOpen fires again", d.index);
                d.opened = d.byGame = true;
            }
            else if (d.byGame)
            {
                d.byGame = false;
                d.evBase = 0.f;
                if (d.nowState == kDoorStateClosed)
                {
                    d.opened = d.fullDone = false;
                    d.gameShut = true;
                }
                else if (d.nowState == kDoorStateOpen)
                    d.fullDone = true;
            }
        }
        for (size_t i = 0; i < doors.size(); ++i)
        {
            const int k = key(doors[i]);
            if (!doors[i].nowOk)
                continue;
            Door* leaf[4] = {};
            int n = 0;
            bool first = true;
            for (size_t j = 0; j < doors.size() && n < 4; ++j)
                if (doors[j].nowOk && key(doors[j]) == k)
                {
                    first = first && j >= i;
                    leaf[n++] = &doors[j];
                }
            if (!first)
                continue;   // done with its other leaf
            bool fresh = false, opened = false, fullDone = false, byGame = false, byHand = false, shut = true, gameShut = false;
            for (int l = 0; l < n; ++l)
            {
                Door& d = *leaf[l];
                fresh = fresh || !d.evInit;
                opened = opened || d.opened;
                fullDone = fullDone || d.fullDone;
                byGame = byGame || d.byGame;
                byHand = byHand || d.ajar;
                gameShut = gameShut || d.gameShut;
                shut = shut && fabsf(d.nowRel) < 0.5f && !(d.held && d.latchFree);
                d.evInit = true;
                d.gameShut = false;
            }
            if (fresh)   // a load: what one leaf shows goes for both
                for (int l = 0; l < n; ++l)
                {
                    leaf[l]->opened = opened;
                    leaf[l]->fullDone = fullDone;
                }
            if (byGame)
                continue;
            auto fire = [&](const char* what, const char* const* fields, int count, bool shutting) {
                int with = 0;
                for (int l = 0; l < n; ++l)
                {
                    void* e = game->ServerEntityByIndex(leaf[l]->index);
                    if (!e || e != leaf[l]->ent || (shutting && !leaf[l]->opened && leaf[l]->evBase == 0.f))
                        continue;   // (shutting: a leaf the game shut has fired its own)
                    bool any = false;
                    for (int c = 0; c < count; ++c)
                        any = FireDoorOutput(e, fields[c], shutting && c == count - 1 ? player : e) || any;
                    with += any ? 1 : 0;
                }
                static int s_logs = 0;
                if (s_logs++ < 200)
                    Game::logMsg("Door %d: %s for the map (leaves %d, with something on it %d)", leaf[0]->index, what, n, with);
            };
            // Opened: one leaf moved off shut, or further open than the map left it ajar (not: shut from there).
            bool opens = false, through = false, wide = false, wasAjar = false;
            for (int l = 0; l < n; ++l)
            {
                const Door& d = *leaf[l];
                opens = opens || (d.ajar && fabsf(d.nowRel) >= kDoorOpenedDeg
                    && (d.nowRel * d.evBase <= 0.f || fabsf(d.nowRel) >= fabsf(d.evBase) + kDoorOpenedDeg));
                wasAjar = wasAjar || d.evBase != 0.f;
                wide = wide || (d.ajar && full(d));
                // Through the doorway: on its other side, still in front of the opening.
                through = through || (d.openSide * d.nowSide < 0.f && fabsf(d.nowSide) > 20.f && fabsf(d.nowSide) < 60.f
                    && d.nowAlong > -4.f && d.nowAlong < d.nowWidth + 4.f);
            }
            if (opens && !opened)
            {
                static const char* const kOpen[] = { "m_OnOpen" };
                fire("opened", kOpen, 1, false);
                opened = true;
                through = false;
                for (int l = 0; l < n; ++l)
                {
                    leaf[l]->opened = true;
                    leaf[l]->fullDone = false;
                    leaf[l]->openSide = leaf[l]->nowSide;
                }
                fullDone = false;
            }
            if (opened && !fullDone && byHand && (wide || through))
            {
                static const char* const kFull[] = { "m_OnFullyOpen" };
                fire(wide ? "fully open" : "fully open (the player is through)", kFull, 1, false);
                for (int l = 0; l < n; ++l)
                    leaf[l]->fullDone = true;
            }
            if ((opened || wasAjar) && shut && (leaf[0]->nowCloses || gameShut))
            {
                static const char* const kShut[] = { "m_OnClose", "m_OnFullyClosed" };
                fire("shut", kShut, 2, true);
                for (int l = 0; l < n; ++l)
                {
                    leaf[l]->opened = leaf[l]->fullDone = false;
                    leaf[l]->evBase = 0.f;
                }
            }
            else if (shut)
                for (int l = 0; l < n; ++l)
                    leaf[l]->evBase = 0.f;
        }
    }

    // Shut, ajar, or open and staying open: the hands can take it.
    bool DoorForHands(const DoorRead& r)
    {
        const bool openStays = r.state == kDoorStateOpen && r.autoReturnRead && r.autoReturn < 0.f;
        return r.state == kDoorStateClosed || r.state == kDoorStateAjar || openStays;
    }

    // A game string (string_t) copied out under a fault guard ("" on a fault).
    std::string SafeString(const char* s)
    {
        char buf[128] = {};
        BMVR_TRY
        {
            if (s)
                for (size_t i = 0; i + 1 < sizeof(buf) && s[i]; ++i)
                    buf[i] = s[i];
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { buf[0] = 0; }
        return buf;
    }

    // What a locked brush door says when used ("" = nothing).
    std::string LockedSoundOf(void* ent)
    {
        const char* name = nullptr;
        const void* m = ent ? DataMapOf(ent) : nullptr;
        return m && ReadBytes(ent, FieldOf(m, "m_ls.sLockedSound", kFieldSoundName), &name, 4) ? SafeString(name) : std::string();
    }

    // Does the entity's output (OnOpen ...) send this input to an entity of this name? An output is its value
    // (Variant) and then its list of actions; an action: target, input, parameter, delay, times, stamp, next
    // (server.dll's own field table, the same in 26768221 and 27526170).
    struct OutputAction { const char* target; const char* input; const char* param; float delay; int times, stamp; void* next; };
    static_assert(sizeof(OutputAction) == 0x1C);
    bool OutputSends(void* ent, const char* output, const std::string& target, const char* input)
    {
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const int off = map ? FieldOf(map, output, kFieldCustom) : -1;
        using Action = OutputAction;
        void* at = nullptr;
        if (off <= 0 || !ReadBytes(ent, off + static_cast<int>(sizeof(Variant)), &at, 4))
            return false;
        for (int n = 0; at && n < 32; ++n)
        {
            Action a{};
            if (!ReadBytes(static_cast<const char*>(at) - 4, 4, &a, sizeof(a)))   // (it takes no offset 0)
                return false;
            if (_stricmp(SafeString(a.target).c_str(), target.c_str()) == 0 && _stricmp(SafeString(a.input).c_str(), input) == 0)
                return true;
            at = a.next;
        }
        return false;
    }

    // For its lifetime a button's short waits are next to nothing. The map starts them at the press, to run while its own
    // valve turns; after a hand has turned it nothing happened for that long (hatch wheel in bm_c3a1a, user 2026-12-28).
    // Longer ones are the map's own timing and stay. A fiftieth, not 0: what comes first stays first.
    class ShortWaitsSkipped
    {
    public:
        explicit ShortWaitsSkipped(void* button)
        {
            constexpr float kLongestS = 3.f;   // the valves' waits for their own turn: 1 to 3 s; the next one up is 5 s (bm_c2a4a)
            const void* map = button ? DataMapOf(button) : nullptr;
            const int off = map ? FieldOf(map, "m_OnPressed", kFieldCustom) : -1;
            void* at = nullptr;
            if (off <= 0 || !ReadBytes(button, off + static_cast<int>(sizeof(Variant)), &at, 4))
                return;
            for (int n = 0; at && n < 32 && m_Count < kMax; ++n)
            {
                OutputAction a{};
                if (!ReadBytes(static_cast<const char*>(at) - 4, 4, &a, sizeof(a)))
                    return;
                if (a.delay > 0.f && a.delay <= kLongestS && ServerDataMap::WriteAt(at, kDelayOff, a.delay * 0.02f))
                {
                    m_Was[m_Count++] = { at, a.delay };
                    longest = std::max(longest, a.delay);
                }
                at = a.next;
            }
        }
        ~ShortWaitsSkipped()
        {
            for (int i = 0; i < m_Count; ++i)
                ServerDataMap::WriteAt(m_Was[i].action, kDelayOff, m_Was[i].delay);
        }
        ShortWaitsSkipped(const ShortWaitsSkipped&) = delete;
        ShortWaitsSkipped& operator=(const ShortWaitsSkipped&) = delete;
        float longest = 0.f;   // the longest one skipped, s

    private:
        static constexpr int kMax = 32, kDelayOff = static_cast<int>(offsetof(OutputAction, delay));
        struct Was { void* action; float delay; };
        Was m_Was[kMax]{};
        int m_Count = 0;
    };

    // An output's actions, in order. f(at, action): at = where it is.
    template <typename F>
    void ForEachAction(void* ent, const char* output, F f)
    {
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const int off = map ? FieldOf(map, output, kFieldCustom) : -1;
        void* at = nullptr;
        if (off <= 0 || !ReadBytes(ent, off + static_cast<int>(sizeof(Variant)), &at, 4))
            return;
        for (int n = 0; at && n < 32; ++n)
        {
            OutputAction a{};
            if (!ReadBytes(static_cast<const char*>(at) - 4, 4, &a, sizeof(a)))   // (it takes no offset 0)
                return;
            f(at, a);
            at = a.next;
        }
    }

    // A wheel or lever that moves something back and forth, but turns it round at every new grip, whichever way the hand
    // goes. Grip = start, let go = stop and turn round; two wirings: "SetSpeed" + "Reverse" on the func_tracktrain itself
    // (bm_c2a4c, the bs_c2m0b cranes), or a logic_branch that is tested and toggled (bm_c1a4e; it has no edict, so it is
    // known by these inputs only: true = forward, as there). In the hand its own turn says which way: more open = forward,
    // what the first grip does in the flat game (user 2026-12-30).
    struct TwoWayDrive
    {
        std::vector<int> trains;   // the func_tracktrains; empty = not such a wheel
        bmvr::HandWay hand{ false };
        int way = 0, last = 0;     // now; the last way it went (0 = not moved this grip)
    };

    // What an output's actions send, changed for as long as this lives (the game's event queue copies it at the firing).
    class ActionsChanged
    {
    public:
        ActionsChanged() = default;
        ActionsChanged(const ActionsChanged&) = delete;
        ActionsChanged& operator=(const ActionsChanged&) = delete;
        ~ActionsChanged()
        {
            while (m_Count--)
                Put(m_Was[m_Count].at, m_Was[m_Count].a);
        }
        void Mute(void* at, OutputAction a) { a.target = ""; Set(at, a); }
        void Send(void* at, OutputAction a, const char* input, const char* param) { a.input = input; a.param = param; Set(at, a); }

    private:
        struct Was { void* at; OutputAction a; };
        static void Put(void* at, const OutputAction& a)
        {
            const char* const now[3] = { a.target, a.input, a.param };   // not the counts: the game takes off what has fired
            ServerDataMap::WriteAt(static_cast<char*>(at) - 4, 4, now);
        }
        void Set(void* at, const OutputAction& a)
        {
            OutputAction was{};
            if (m_Count < kMax && ReadBytes(static_cast<const char*>(at) - 4, 4, &was, sizeof(was)))
            {
                m_Was[m_Count++] = { at, was };
                Put(at, a);
            }
        }
        static constexpr int kMax = 8;
        Was m_Was[kMax]{};
        int m_Count = 0;
    };

    bool Is(const char* s, const char* what) { return _stricmp(SafeString(s).c_str(), what) == 0; }

    // The start the map gives at the grip, which the hand takes over.
    bool IsMapStart(void* ent, const OutputAction& a)
    {
        const std::string target = SafeString(a.target);
        return (Is(a.input, "SetSpeed") && OutputSends(ent, "m_OnUnpressed", target, "Reverse") && OutputSends(ent, "m_OnUnpressed", target, "Stop"))
            || (Is(a.input, "Test") && OutputSends(ent, "m_OnUnpressed", target, "Toggle"));
    }

    TwoWayDrive ReadTwoWay(Game* game, void* ent, bool lever)
    {
        TwoWayDrive d;
        d.hand = bmvr::HandWay{ lever };
        bool wired = false;
        ForEachAction(ent, "m_OnPressed", [&](void*, const OutputAction& a) { wired = wired || IsMapStart(ent, a); });
        if (!wired)
            return d;
        std::vector<std::string> names;   // what the let-go stops
        ForEachAction(ent, "m_OnUnpressed", [&](void*, const OutputAction& a) {
            if (Is(a.input, "Stop"))
                names.push_back(SafeString(a.target));
        });
        for (int i = 1; i < kMaxEdicts && !names.empty(); ++i)
        {
            void* e = game->ServerEntityByIndex(i);
            const void* m = e ? DataMapOf(e) : nullptr;
            const char* n = nullptr;
            if (!m || !ServerDataMap::DataMapChainHas(m, "CFuncTrackTrain") || !ReadBytes(e, FieldOf(m, "m_iName", kFieldString), &n, 4))
                continue;
            for (const std::string& name : names)
                if (Is(n, name.c_str()))
                {
                    d.trains.push_back(i);
                    break;
                }
        }
        return d;
    }

    // The grip's Use without the map's own start of the load.
    void UseTwoWay(void* ent, void* player)
    {
        ActionsChanged change;
        ForEachAction(ent, "m_OnPressed", [&](void* at, const OutputAction& a) {
            if (IsMapStart(ent, a))
                change.Mute(at, a);
        });
        SendUse(ent, player);
    }

    // Where the load is, for the log.
    std::string LoadAt(Game* game, const TwoWayDrive& d)
    {
        void* train = d.trains.empty() ? nullptr : game->ServerEntityByIndex(d.trains[0]);
        float at[3]{};
        char text[64] = "?";
        if (train && ReadBytes(train, FieldOf(DataMapOf(train), "m_vecAbsOrigin", kFieldPositionVector), at, 12))
            std::snprintf(text, sizeof(text), "%.0f,%.0f,%.0f", at[0], at[1], at[2]);
        return text;
    }

    // Stopped just short of its track's end, the train still "arrives" a moment later, and with its speed gone it always
    // takes the far end and fires that: bm_c2a4c's wheel was locked with the load back at its start (headless
    // 2026-12-30). So a stop on the way back takes the planned arrival with it. Not on the way forward: there it is the
    // right end, and without it the map never hears that the load is there.
    void StopTrain(void* train, void* player, bool goingBack)
    {
        SendInput(train, "Stop", player);
        if (!goingBack)
            return;
        const int off = FieldOf(DataMapOf(train), "m_flMoveDoneTime", kFieldFloat);
        static int s_logs = 0;
        float at = 0.f;
        if (!ReadBytes(train, off, &at, 4))
        {
            if (s_logs++ < 3)
                Game::logMsg("Valve: m_flMoveDoneTime not found on the load: a stop near its track's end may end it");
        }
        else if (at > 0.f && ServerDataMap::WriteAt(train, off, -1.f) && s_logs++ < 20)
            Game::logMsg("Valve: load stopped on its way back, planned arrival taken back");
    }

    void DriveTwoWay(Game* game, void* player, int index, TwoWayDrive& d, int way)
    {
        if (way == d.way)
            return;
        for (int t : d.trains)
            if (void* train = game->ServerEntityByIndex(t))
            {
                if (d.way)
                    StopTrain(train, player, d.way < 0);
                if (way)
                    SendInput(train, way > 0 ? "StartForward" : "StartBackward", player);
            }
        static int s_logs = 0;
        if (s_logs++ < 60)
            Game::logMsg("Valve: entity %d moves its load %s (at %s)", index, way > 0 ? "forward" : way < 0 ? "back" : "no more", LoadAt(game, d).c_str());
        d.way = way;
        if (way)
            d.last = way;
    }

    // Before the let-go fires OnUnpressed: the map turns the load round for the next Use only if this grip has moved it.
    void EndTwoWay(void* ent, const TwoWayDrive& d, ActionsChanged& change)
    {
        ForEachAction(ent, "m_OnUnpressed", [&](void* at, const OutputAction& a) {
            const std::string target = SafeString(a.target);
            if (Is(a.input, "Reverse") && !d.last && OutputSends(ent, "m_OnPressed", target, "SetSpeed"))
                change.Mute(at, a);
            else if (Is(a.input, "Toggle") && OutputSends(ent, "m_OnPressed", target, "Test"))
            {
                if (d.last)
                    change.Send(at, a, "SetValue", d.last > 0 ? "0" : "1");
                else
                    change.Mute(at, a);
            }
        });
    }

    // Is this a door the hands open (scan): known model, lever handle
    // (hardware 1), Use not ignored. A leaf of a double door (slavename /
    // master) counts since 2026-12-21: each leaf swings by itself, they
    // share their area portals (the scan).
    bool DoorEligible(void* ent, int* model)
    {
        const void* m = ent ? DataMapOf(ent) : nullptr;
        if (!ClassIs(m, "CPropDoorRotating"))
        {
            // Diagnostic: door classes seen (once each).
            static const void* s_seen[16] = {};
            static int s_n = 0;
            bool seen = !m;
            for (int i = 0; i < s_n && !seen; ++i)
                seen = s_seen[i] == m;
            if (!seen && s_n < 16)
            {
                const char* cls = nullptr;
                BMVR_TRY { cls = DataMapClass(m); if (cls && !strstr(cls, "Door")) cls = nullptr; }
                __except (EXCEPTION_EXECUTE_HANDLER) { cls = nullptr; }
                s_seen[s_n++] = m;
                if (cls)
                    Game::logMsg("Physical doors: door class seen: %s", cls);
            }
            return false;
        }
        const char* name = nullptr;
        const char* slave = nullptr;
        int hardware = -1, flags = 0;
        uint32_t master = 0;
        const char* why = nullptr;
        if (!ReadBytes(ent, FieldOf(m, "m_ModelName", kFieldModelName), &name, 4))
            why = "m_ModelName unread";
        else if (!DoorModelOf(name, model))
            return false;   // another door model (not logged)
        else if (!ReadBytes(ent, FieldOf(m, "m_nHardwareType", kFieldInteger), &hardware, 4))
            why = "m_nHardwareType unread";
        else if (hardware == 2 && !kDoorModels[*model].pushBar)
        {
            // Push-bar hardware on a model that also has a lever handle (BS metal doors): its own row.
            for (int i = 0; i < kDoorModelCount; ++i)
                if (kDoorModels[i].pushBar && _stricmp(kDoorModels[i].path, kDoorModels[*model].path) == 0)
                {
                    *model = i;
                    break;
                }
        }
        else if (!ReadBytes(ent, FieldOf(m, "m_SlaveName", kFieldString), &slave, 4))
            why = "m_SlaveName unread";
        else if (!ReadBytes(ent, FieldOf(m, "m_hMaster", kFieldEHandle), &master, 4))
            why = "m_hMaster unread";
        else if (!ReadBytes(ent, FieldOf(m, "m_spawnflags", kFieldInteger), &flags, 4))
            why = "m_spawnflags unread";
        else if (!ReadDoor(ent).ok)
            why = "door fields unread / not upright";
        bool slaveNamed = false;
        if (!why)
        {
            BMVR_TRY { slaveNamed = slave && slave[0]; }
            __except (EXCEPTION_EXECUTE_HANDLER) { slaveNamed = true; }
        }
        static int s_logs = 0;
        if (s_logs < 12)
        {
            ++s_logs;
            Game::logMsg("Physical doors: door model entity: %s (hardware %d, partner %s, master %s, flags 0x%X)",
                why ? why : hardware != 1 && !kDoorModels[*model].pushBar && kDoorModels[*model].fixedSides != 3 ? "not a lever handle" : (flags & kSfDoorIgnoreUse) ? "ignores Use" : slaveNamed || master != 0xFFFFFFFFu ? "ok, double door" : "ok",
                hardware, slaveNamed ? "named" : "none", master != 0xFFFFFFFFu ? "set" : "none", static_cast<unsigned>(flags));
        }
        return !why && (hardware == 1 || kDoorModels[*model].pushBar || kDoorModels[*model].fixedSides == 3) && !(flags & kSfDoorIgnoreUse);
    }

    // A hinged brush door the hands open: Use opens it, it stays open (no wait), stands by itself (no parent), and
    // carries a prop of kRotDoorModels. model: its own row (MakeRotDoorModel); leaf: that prop.
    bool RotDoorEligible(Game* game, void* ent, int* model, int* leaf)
    {
        const void* m = ent ? DataMapOf(ent) : nullptr;
        int flags = 0;
        uint32_t h = 0xFFFFFFFFu, parent = 0xFFFFFFFFu;
        if (!ClassIs(m, "CRotDoor") || !ReadBytes(ent, FieldOf(m, "m_spawnflags", kFieldInteger), &flags, 4) || !(flags & kSfDoorUseOpens)
            || !ReadBytes(ent, FieldOf(m, "m_hMoveParent", kFieldEHandle), &parent, 4) || parent != 0xFFFFFFFFu
            || !ReadBytes(ent, FieldOf(m, "m_hMoveChild", kFieldEHandle), &h, 4))
            return false;
        for (int n = 0; n < 8 && h != 0xFFFFFFFFu; ++n)
        {
            const int index = static_cast<int>(h & Offsets::kEHandleEntryMask);
            void* child = game->ServerEntityByIndex(index);
            const void* cm = child ? DataMapOf(child) : nullptr;
            const char* name = nullptr;
            if (!cm)
                return false;
            if (ReadBytes(child, FieldOf(cm, "m_ModelName", kFieldModelName), &name, 4) && name)
            {
                const std::string path = SafeString(name);
                for (const RotDoorModel& k : kRotDoorModels)
                {
                    const size_t len = std::strlen(k.path);
                    if (path.size() < len || _stricmp(path.c_str() + path.size() - len, k.path) != 0)
                        continue;
                    Vector at{};
                    float ang[3]{};
                    const DoorRead r = ReadDoor(ent);
                    const bool ok = r.ok && r.autoReturnRead && r.autoReturn < 0.f
                        && ReadBytes(child, FieldOf(cm, "m_vecOrigin", kFieldVector), &at, 12)
                        && ReadBytes(child, FieldOf(cm, "m_angRotation", kFieldVector), ang, 12)
                        && fabsf(WrapDeg(ang[0])) < 1.f && fabsf(WrapDeg(ang[2])) < 1.f;
                    const int row = ok ? MakeRotDoorModel(k, at, ang[1]) : -1;
                    static std::map<const void*, int> s_logged;   // entity -> row last logged
                    const auto was = s_logged.find(ent);
                    if (s_logged.size() < 60 && (was == s_logged.end() || was->second != row))
                    {
                        s_logged[ent] = row;
                        const DoorModel& dm = DoorModelRow(row);
                        if (row < 0)
                            Game::logMsg("Physical doors: brush door with %s left to Use (fields %d, stays open %d, state %d)", k.path, r.ok, r.autoReturn < 0.f, r.state);
                        else
                            Game::logMsg("Physical doors: brush door with %s at (%.1f,%.1f,%.1f): range %.0f..%.0f, now %.1f, state %d%s, %.1f u wide, frame %.1f deg, grip %.1f along %.1f up, out %.1f / %.1f, faces %d",
                                k.path, r.origin.x, r.origin.y, r.origin.z, r.lo, r.hi, r.rel, r.state, r.locked ? " LOCKED" : "", dm.width,
                                r.closed[1] + dm.axisOff, dm.gripL, dm.gripZ, dm.gripOut0, dm.gripOut1, dm.fixedSides);
                    }
                    // Gordon's locker opens inward, out of the room's light: at ~7 degrees the lights on the leaf changed and
                    // it jumped a third darker in one frame. Lit from the hinge, which stays where it is (as the game's own
                    // SetLightingOrigin input), nothing changes while it opens.
                    const int lit = &k == &kRotDoorModels[0] && row >= 0 ? FieldOf(cm, "m_hLightingOrigin", kFieldEHandle) : 0;
                    uint32_t from = 0, door = 0xFFFFFFFFu;
                    if (ReadBytes(child, lit, &from, 4) && from == 0xFFFFFFFFu
                        && ReadBytes(child, FieldOf(cm, "m_hMoveParent", kFieldEHandle), &door, 4) && door != 0xFFFFFFFFu)
                    {
                        WriteInt(child, lit, static_cast<int>(door));
                        game->MarkServerEntityChanged(index);
                        Game::logMsg("Physical doors: locker door %d lit from its hinge", index);
                    }
                    *model = row;
                    *leaf = index;
                    return row >= 0;
                }
            }
            h = 0xFFFFFFFFu;
            ReadBytes(child, FieldOf(cm, "m_hMovePeer", kFieldEHandle), &h, 4);
        }
        return false;
    }

    // The state the game sees on a door a hand moved (kDoorStateClosed / Ajar / Open).
    void WriteDoorState(void* ent, bool brush, int state)
    {
        const void* m = DataMapOf(ent);
        if (brush)
            WriteInt(ent, FieldOf(m, "m_toggle_state", kFieldInteger), state == kDoorStateClosed ? kTsAtBottom : kTsAtTop);
        else
            WriteInt(ent, FieldOf(m, "m_eDoorState", kFieldInteger), state);
    }

    // The handle drawn at a turn: the "open" sequence held still at that
    // frame (idle at 0, unless a hand holds it: `hold`). Written on the server
    // entity directly, so the entity is marked fully changed to send it
    // (Game::MarkServerEntityChanged).
    // The client fades 0.2 s from one sequence to the next (the models' fade
    // times), and does so again on every step of m_nNewSequenceParity: the
    // drawn handle trailed the glove by up to 40 deg on each press from all
    // the way up (user 2026-12-24: the handle goes through the hand). So a
    // held handle stays on "open", also at 0 (its first frame = idle), and
    // the parity is kept.
    void SetDoorHandle(Game* game, void* ent, const DoorModel& dm, Door& d, float deg, bool hold = false)
    {
        const void* m = DataMapOf(ent);
        const int seqOff = FieldOf(m, "m_nSequence", kFieldInteger);
        const int cycOff = FieldOf(m, "m_flCycle", kFieldFloat);
        const int rateOff = FieldOf(m, "m_flPlaybackRate", kFieldFloat);
        if (seqOff <= 0 || cycOff <= 0 || rateOff <= 0)
            return;
        const int parityOff = FieldOf(m, "m_nNewSequenceParity", kFieldInteger);
        const bool anim = (hold || deg > 0.05f) && dm.seqOpen != dm.seqIdle;
        if (dm.seqOpen == dm.seqIdle && !d.anim)
            return;   // nothing drawn moving (fixed grips, the BS paddle for now)
        BMVR_TRY
        {
            char* e = static_cast<char*>(ent);
            *reinterpret_cast<int*>(e + seqOff) = anim ? dm.seqOpen : dm.seqIdle;
            *reinterpret_cast<float*>(e + rateOff) = 0.f;
            *reinterpret_cast<float*>(e + cycOff) = anim ? DoorHandleCycle(dm, deg) : 0.f;
            if (parityOff > 0)
            {
                if (anim && d.anim)
                    *reinterpret_cast<int*>(e + parityOff) = d.animParity;
                else
                    d.animParity = *reinterpret_cast<int*>(e + parityOff);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        d.anim = anim;
        game->MarkServerEntityChanged(d.index);
    }

    // The game put another clip on a door whose handle we hold still (its Use
    // on a locked door plays "locked").
    bool DoorHandleTaken(void* ent, const DoorModel& dm, const Door& d)
    {
        const void* m = DataMapOf(ent);
        int seq = 0, parity = 0;
        return d.anim && ((ReadBytes(ent, FieldOf(m, "m_nSequence", kFieldInteger), &seq, 4) && seq != dm.seqOpen)
            || (ReadBytes(ent, FieldOf(m, "m_nNewSequenceParity", kFieldInteger), &parity, 4) && parity != d.animParity));
    }
}

// ---------------------------------------------------------------------------
// Server half, from CreateMove (main thread, between server ticks).
void VR::PhysicalValveServerTick(void* player)
{
    struct Driven
    {
        int index = 0;
        bool held = false;
        bool returning = false;
        bool stuck = false;        // locked / disabled while held: does not turn
        float tryDeg = 0.f;        // turn tried on a stuck wheel since the last locked sound
        ULONGLONG lastTryMs = 0;
        float target = 0.f;
        bool floorLogged = false;  // "kept off the start" logged this grip
        TwoWayDrive twoWay;
    };
    // A held wheel turned back to the start stops here (0.002 of its travel,
    // under half a degree on a 210-degree wheel); the release takes it to 0.
    constexpr float kHeldFloor = 0.002f;
    static std::vector<int> s_valves;     // usable valve indices on this map
    static std::vector<RotWheel> s_rotWheels;   // valves that are buttons to the game (state kept across scans)
    static std::vector<Lever> s_buttonLevers;   // ... of those the levers, as the body passes them (ButtonLeverParts)
    static std::vector<int> s_covers;           // cover door props of lever cabinets (kLeverCover)
    static std::vector<Lever> s_levers;   // levers on this map (driving state kept across scans)
    static std::vector<FakeDoor> s_fakeDoors;
    static std::vector<DummyLever> s_dummies;   // levers that are only drawn (state kept across scans)
    static std::vector<HandCtl> s_ctls;         // plungers, the trapped door handle, twist consoles (state kept across scans)
    static std::vector<TwistEnd> s_twistEnds;
    static TrapDoor s_trap;
    static Throttle s_throttle;
    static std::vector<Door> s_doors;     // doors the hands open (PhysicalDoors; driving state kept across scans)
    static ULONGLONG s_scanMs = 0;
    static size_t s_loggedCount = static_cast<size_t>(-1);
    static std::vector<Driven> s_driven;
    static ULONGLONG s_lastTickMs = 0;
    static int s_logs = 0;

    const ULONGLONG now = GetTickCount64();
    const float dt = s_lastTickMs && now > s_lastTickMs ? std::min(0.1f, (now - s_lastTickMs) / 1000.f) : 0.015f;
    s_lastTickMs = now;

    static bool s_ranLog = false;
    if (bmvr::PhysicalValvesOrLevers() && !s_ranLog)
    {
        s_ranLog = true;
        Game::logMsg("Physical valves: on (server tick)");
    }
    if (!bmvr::PhysicalValvesOrLevers() || !m_Game || !player)
    {
        if (s_trap.prop)
            UnpublishDoor(kTrapDoorIndex);
        s_trap = TrapDoor{};
        if (!s_driven.empty() || !s_valves.empty() || !s_levers.empty() || !s_rotWheels.empty() || !s_doors.empty() || !s_dummies.empty() || !s_ctls.empty() || !s_fakeDoors.empty())
        {
            for (const HandCtl& c : s_ctls)   // a console held part way goes back
                if (m_Game && (c.kind == CtlKind::Twist || c.kind == CtlKind::Clip) && !c.done && (c.out > 0.f || c.f > 0.f) && ReadHandCtl(m_Game, c).ok)
                    WritePropClip(m_Game, c.prop, 0, 0.f, 1.f);
            s_ctls.clear();
            s_twistEnds.clear();
            g_CtlButtons.clear();
            // A handle held down springs up (the door stays where it is).
            for (Door& d : s_doors)
                if (void* e = m_Game ? m_Game->ServerEntityByIndex(d.index) : nullptr)
                {
                    if (d.anim)
                        SetDoorHandle(m_Game, e, DoorModelRow(d.model), d, 0.f);
                    DoorLetsBodyThrough(m_Game, e, d, false);
                }
            s_doors.clear();
            // A lever held part way goes back to where the pull started.
            for (const Lever& l : s_levers)
                if (m_Game)
                {
                    DrawLeverScale(m_Game, l, 1.f);
                    LeverBlocksBody(m_Game, l, true);
                }
            for (const Lever& l : s_buttonLevers)
                if (m_Game)
                    LeverBlocksBody(m_Game, l, true);
            s_buttonLevers.clear();
            for (const Lever& l : s_levers)
                if (m_Game && !l.done && !l.stuck && LeverProgress(l) > 0.f)
                {
                    const LeverRead r = ReadLever(m_Game, l);
                    if (r.ok && LeverAtStart(l, r))
                        SetLeverFrac(m_Game, l, r, l.back ? 1.f : 0.f);
                }
            s_levers.clear();
            s_dummies.clear();
            s_fakeDoors.clear();
            for (const Driven& d : s_driven)
                if (void* ent = m_Game ? m_Game->ServerEntityByIndex(d.index) : nullptr)
                    if (d.held && g_Fields.ok && IsValveClass(DataMapOf(ent)))
                    {
                        TwoWayDrive t = d.twoWay;
                        DriveTwoWay(m_Game, player, d.index, t, 0);
                        ClearLastUsed(ent);
                    }
            s_driven.clear();
            s_valves.clear();
            s_rotWheels.clear();
            s_covers.clear();
            g_HandOnlyCount.store(0, std::memory_order_release);
            g_HandDoorCount.store(0, std::memory_order_release);
            g_LeverBoxCount.store(0, std::memory_order_release);
            g_HeldDoorEnt[0] = g_HeldDoorEnt[1] = nullptr;
            s_loggedCount = static_cast<size_t>(-1);
            std::lock_guard<std::mutex> lock(g_Shared.lock);
            g_Shared.infos.clear();
        }
        return;
    }

    // Usable valves on the map, once a second.
    if (now - s_scanMs > 1000)
    {
        s_scanMs = now;
        s_valves.clear();
        struct Found { int index; Vector at; bool useOpens = false; };
        std::vector<Found> buttons, doors, covers;
        struct LockedDoor { int index; Vector lo, hi; };
        std::vector<LockedDoor> lockedDoors;   // brush doors with a locked sound (FakeDoor::lock)
        std::vector<RotWheel> rotWheels;
        std::vector<Found> motorWheels;   // func_rotating carrying a wheel; at = the disc's centre
        std::vector<Found> coveredDials;  // dials worked by the button over them (kCoveredDialButtonHu); at = the disc's centre
        std::vector<Door> propDoors;
        struct Portal { int index; std::string target, name; };
        std::vector<Portal> portals;
        bool valveFieldsBad = false;
        int throttleHandle = 0;
        for (int i = 1; i < kMaxEdicts; ++i)
        {
            void* ent = m_Game->ServerEntityByIndex(i);
            if (!ent)
                continue;
            const void* map = DataMapOf(ent);
            if (!map)
                continue;
            if (IsValveClass(map))
            {
                if (valveFieldsBad || !(LeverChildOf(m_Game, ent, map) ? bmvr::LeversByHand() : bmvr::ValvesByHand()))
                    continue;
                ResolveFields(map);
                if (!g_Fields.ok)
                {
                    valveFieldsBad = true;
                    continue;
                }
                const WheelState w = ReadWheel(ent);
                const bool throttle = w.ok && !(w.spawnflags & kSfUseActivates) && IsThrottle(m_Game, ent, map);
                // Nothing on it = no wheel, only an invisible box that wants Use held: Blue Shift's retina scanners, cargo
                // locks, retro health chargers, the interceptor's controls. They keep their Use button, a scanner takes the
                // finger (IsScanner; 2026-12-25).
                const bool drawn = CarriesAnyModel(m_Game, ent, map);
                if (w.ok && (((w.spawnflags & kSfUseActivates) && drawn) || throttle))
                    s_valves.push_back(i);
                if (throttle)
                    throttleHandle = i;
                continue;
            }
            if (bmvr::DoorsByHand() && SetLocalAnglesFn())
            {
                int model = 0, leaf = 0;
                if (DoorEligible(ent, &model) || RotDoorEligible(m_Game, ent, &model, &leaf))
                {
                    Door d;
                    for (const Door& old : s_doors)
                        if (old.index == i && old.ent == ent)
                            d = old;   // keep the driving state (same entity: not after a load)
                    d.index = i;
                    d.ent = ent;
                    d.model = model;
                    d.leaf = leaf;
                    propDoors.push_back(d);
                    continue;
                }
                if (ClassIs(map, "CAreaPortal"))
                {
                    const char* target = nullptr;
                    const char* name = nullptr;
                    ReadBytes(ent, FieldOf(map, "m_target", kFieldString), &target, 4);
                    ReadBytes(ent, FieldOf(map, "m_iName", kFieldString), &name, 4);
                    if (target || name)
                        portals.push_back(Portal{ i, SafeString(target), SafeString(name) });
                    continue;
                }
            }
            if (ClassIs(map, "CFuncRotating"))
            {
                if (bmvr::ValvesByHand() && SetLocalAnglesFn())
                    if (const RotWheelRead rr = ReadMotorWheel(m_Game, i, 0, Vector{}); rr.ok)
                        motorWheels.push_back(Found{ i, rr.w.origin + rr.axis * rr.w.planeOff });
                continue;
            }
            const bool isButton = ClassIs(map, "CBaseButton");
            const bool isDoor = !isButton && ClassIs(map, "CRotDoor");
            if (!isButton && !isDoor)
            {
                Vector o{};
                if (bmvr::LeversByHand() && IsLeverCover(ent, map) && ReadBytes(ent, FieldOf(map, "m_vecAbsOrigin", kFieldPositionVector), &o, 12))
                    covers.push_back(Found{ i, o });
                continue;
            }
            if (const RotWheelRead rr = isButton ? ReadRotWheel(m_Game, i, Vector{}) : RotWheelRead{};
                rr.ok && (rr.lever ? bmvr::LeversByHand() : bmvr::ValvesByHand()) && SetLocalAnglesFn())
            {
                RotWheel rw;
                rw.index = i;
                for (const RotWheel& old : s_rotWheels)
                    if (old.index == i)
                        rw = old;   // keep the driving state
                rotWheels.push_back(rw);
                continue;
            }
            if (isButton && bmvr::ValvesByHand() && SetLocalAnglesFn())
                if (const RotWheelRead rr = ReadRotWheel(m_Game, i, Vector{}, true); rr.ok)
                {
                    coveredDials.push_back(Found{ i, rr.w.origin + rr.axis * rr.w.planeOff });
                    continue;
                }
            Vector at{};
            int mnOff = -1, mxOff = -1;
            float mn[3]{}, mx[3]{};
            if (!ReadBytes(ent, FieldOf(map, "m_vecAbsOrigin", kFieldPositionVector), &at, 12)
                || !CollisionOf(map, mnOff, mxOff) || !ReadBytes(ent, mnOff, mn, 12) || !ReadBytes(ent, mxOff, mx, 12))
                continue;
            if (isButton)
            {
                int flags = 0;
                if (ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4) && (flags & kSfUseActivates))
                    buttons.push_back(Found{ i, at + Vector(mn[0] + mx[0], mn[1] + mx[1], mn[2] + mx[2]) * 0.5f });
            }
            else
            {
                bool locked = false;
                if (bmvr::DoorsByHand() && ReadBytes(ent, FieldOf(map, "m_bLocked", kFieldBoolean), &locked, 1) && locked && !LockedSoundOf(ent).empty())
                    lockedDoors.push_back(LockedDoor{ i, at + Vector(mn[0], mn[1], mn[2]), at + Vector(mx[0], mx[1], mx[2]) });
                // Small pivot with a model on it (a whole door is bigger), or any size with a known
                // lever handle on it (Blue Shift's fence gate and ladder levers: hinge brushes of 42-44 u).
                uint32_t childHandle = 0xFFFFFFFFu;
                float ext = 0.f;
                for (int k = 0; k < 3; ++k)
                    ext = std::max(ext, std::max(fabsf(mn[k]), fabsf(mx[k])));
                if ((ext < 40.f || LeverChildOf(m_Game, ent, map)) && ReadBytes(ent, FieldOf(map, "m_hMoveChild", 13), &childHandle, 4) && childHandle != 0xFFFFFFFFu)
                {
                    int flags = 0;
                    ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4);
                    doors.push_back(Found{ i, at, (flags & kSfDoorUseOpens) != 0 });
                }
            }
        }
        // Wheels and dials whose Use goes to a button in front of them: the nearest one.
        const auto addButtonWheel = [&](const Found& mw, bool covered) {
            RotWheel rw;
            rw.index = mw.index;
            rw.covered = covered;
            float best = covered ? kCoveredDialButtonHu : kMotorWheelButtonHu;
            for (const Found& b : buttons)
                if (const float d = (b.at - mw.at).Length(); d < best)
                {
                    best = d;
                    rw.button = b.index;
                }
            if (!rw.button)
                return;   // a wheel the map only spins for show
            for (const RotWheel& old : s_rotWheels)
                if (old.index == rw.index && old.button == rw.button)
                    rw = old;
            rotWheels.push_back(rw);
        };
        for (const Found& mw : motorWheels)
            addButtonWheel(mw, false);
        for (const Found& cd : coveredDials)
            addButtonWheel(cd, true);
        s_rotWheels.swap(rotWheels);
        // Each door's area portals (by the door's name), opened / shut as the
        // hand moves it. A double door's leaves share theirs: a portal may
        // name either leaf (or both share one name), and either leaf off shut
        // keeps it open (DoorPortalShared).
        for (Door& d : propDoors)
        {
            d.portals.clear();
            d.portalsStay.clear();
            d.name.clear();
            d.slave.clear();
            void* e = m_Game->ServerEntityByIndex(d.index);
            const void* dmap = e ? DataMapOf(e) : nullptr;
            const char* name = nullptr;
            const char* slave = nullptr;
            if (dmap && ReadBytes(e, FieldOf(dmap, "m_iName", kFieldString), &name, 4) && name)
                d.name = SafeString(name);
            if (dmap && ReadBytes(e, FieldOf(dmap, "m_SlaveName", kFieldString), &slave, 4) && slave)
                d.slave = SafeString(slave);
        }
        for (Door& d : propDoors)
        {
            std::vector<std::string> names;
            if (!d.name.empty())
                names.push_back(d.name);
            if (!d.slave.empty())
                names.push_back(d.slave);   // this leaf's partner
            for (const Door& o : propDoors)
                if (&o != &d && !o.slave.empty() && !d.name.empty() && _stricmp(o.slave.c_str(), d.name.c_str()) == 0 && !o.name.empty())
                    names.push_back(o.name);   // the leaf that names this one as its partner
            for (const Portal& pt : portals)
                for (const std::string& n : names)
                    if (_stricmp(pt.target.c_str(), n.c_str()) == 0)
                    {
                        if (std::find(d.portals.begin(), d.portals.end(), pt.index) == d.portals.end())
                            d.portals.push_back(pt.index);
                        break;
                    }
            // Or by the map's outputs on the door (OnOpen > the portal's Open), which a door moved by hand does not
            // fire: the far side stayed black (bm_c2a5f armoury doors 05 / 12, user 2026-12-22).
            void* e = m_Game->ServerEntityByIndex(d.index);
            for (const Portal& pt : portals)
                if (!pt.name.empty() && std::find(d.portals.begin(), d.portals.end(), pt.index) == d.portals.end()
                    && (OutputSends(e, "m_OnOpen", pt.name, "Open") || OutputSends(e, "m_OnFullyOpen", pt.name, "Open")))
                {
                    d.portals.push_back(pt.index);
                    if (!OutputSends(e, "m_OnFullyClosed", pt.name, "Close") && !OutputSends(e, "m_OnClose", pt.name, "Close"))
                        d.portalsStay.push_back(pt.index);   // the map never shuts it again
                }
        }
        // Doors no longer listed (row off, now paired / locked by name ...): handle up.
        // A new entity at the index (a load) starts fresh and is left alone.
        int restarted = 0;
        for (Door& old : s_doors)
        {
            bool kept = false, same = false;
            for (const Door& d : propDoors)
            {
                kept = kept || d.index == old.index;
                same = same || (d.index == old.index && d.ent == old.ent);
            }
            if (kept && !same)
                ++restarted;
            if (!kept)
                if (void* e = m_Game->ServerEntityByIndex(old.index); e && e == old.ent)
                {
                    if (old.anim)
                        SetDoorHandle(m_Game, e, DoorModelRow(old.model), old, 0.f);
                    DoorLetsBodyThrough(m_Game, e, old, false);
                }
        }
        s_doors.swap(propDoors);
        if (restarted > 0)
            Game::logMsg("Physical doors: %d door(s) are new entities (a load): their hand state starts over", restarted);
        // A door open by hand whose portal reads closed (the other leaf shut by the game, the map): the far side
        // draws black. Opened again; logged once per opening.
        for (Door& d : s_doors)
        {
            if (!d.ajar)
                continue;
            for (int pi : d.portals)
            {
                void* pe = m_Game->ServerEntityByIndex(pi);
                int st = -1;
                if (pe && ReadBytes(pe, FieldOf(DataMapOf(pe), "m_state", kFieldInteger), &st, 4) && st == 0)
                {
                    SendInputOk(pe, "Open", player);
                    if (d.portalClosedLogged)
                        continue;
                    d.portalClosedLogged = true;
                    void* de = m_Game->ServerEntityByIndex(d.index);
                    const DoorRead r = ReadDoor(de);
                    Game::logMsg("Door %d: area portal %d reads CLOSED while the door is ajar by hand (door state %d, %.1f deg from shut): opened",
                        d.index, pi, r.state, r.rel);
                }
            }
        }
        static size_t s_doorLogged = static_cast<size_t>(-1);
        if (s_doors.size() != s_doorLogged)
        {
            s_doorLogged = s_doors.size();
            int withPortal = 0;
            for (const Door& d : s_doors)
                withPortal += d.portals.empty() ? 0 : 1;
            Game::logMsg("Physical doors: %d door(s) on this map the hands open (%d with an area portal)",
                static_cast<int>(s_doors.size()), withPortal);
        }
        s_covers.clear();
        for (const Found& c : covers)
            s_covers.push_back(c.index);
        // Each pivot takes the nearest usable button within reach.
        std::vector<Lever> levers;
        if (bmvr::LeversByHand() && SetLocalAnglesFn())
        {
            for (const Found& d : doors)
            {
                int best = 0;
                float bestD = 72.f;
                for (const Found& b : buttons)
                {
                    const float dist = (b.at - d.at).Length();
                    if (dist < bestD)
                    {
                        bestD = dist;
                        best = b.index;
                    }
                }
                // No button: a pivot the player uses directly (bm_c1a2c's
                // fan-room switch door_01-02_lever, user 2026-12-08) is its
                // own button. ReadLever still wants a known handle model.
                if (!best && d.useOpens)
                    best = d.index;
                if (!best)
                    continue;
                void* door = m_Game->ServerEntityByIndex(d.index);
                uint32_t childHandle = 0xFFFFFFFFu;
                ReadBytes(door, FieldOf(DataMapOf(door), "m_hMoveChild", 13), &childHandle, 4);
                Lever l;
                l.door = d.index;
                l.button = best;
                l.child = static_cast<int>(childHandle & Offsets::kEHandleEntryMask);
                LeverChildOf(m_Game, door, DataMapOf(door), &l.child);
                for (const Lever& old : s_levers)
                    if (old.door == l.door && old.button == l.button && old.child == l.child)
                        l = old;   // keep the driving state
                l.cover = 0;
                float coverD = kLeverCoverHu;
                for (const Found& c : covers)
                    if (const float dist = (c.at - d.at).Length(); dist < coverD)
                    {
                        coverD = dist;
                        l.cover = c.index;
                    }
                const LeverRead lr = ReadLever(m_Game, l);
                l.xen = lr.xen;
                if (lr.ok)
                    levers.push_back(l);
                else if (LeverChildOf(m_Game, door, DataMapOf(door)))
                {
                    static int s_skipLogs = 0;
                    if (s_skipLogs++ < 12)
                        Game::logMsg("Physical lever: pivot %d (button %d, handle %d) has a lever handle but stays on Use: throw %.0f, model %d, grip %.0f out",
                            l.door, l.button, l.child, lr.range, lr.model, lr.radius);
                }
            }
        }
        // A stick lever no longer on the list (LeversBy turned
        // to Use) is drawn at the game's size again.
        for (const Lever& old : s_levers)
        {
            bool kept = false;
            for (const Lever& l : levers)
                kept = kept || l.door == old.door;
            if (!kept)
            {
                DrawLeverScale(m_Game, old, 1.f);
                LeverBlocksBody(m_Game, old, true);
            }
        }
        s_levers.swap(levers);
        // Locker, fridge and stall doors that are only scenery: held and rattled as a locked one (user 2026-12-24); so are
        // the always locked room doors (door_locked_01 1039 times in BM + BS, 5 real ones; user 2026-12-27).
        s_fakeDoors.clear();
        if (bmvr::DoorsByHand())
        {
            std::vector<bmvr::staticprops::LeverProp> props;
            bmvr::staticprops::LeverProps(props);
            auto add = [&](const RotDoorModel& k, const Vector& origin, float yaw) {
                if (s_fakeDoors.size() >= 512)
                    return;
                // The hinge on the end away from the grip.
                const float y = k.gripY > 0.5f * (k.y0 + k.y1) ? k.y0 + 1.f : k.y1 - 1.f;
                const float a = yaw * 3.14159265f / 180.f;
                const Vector hinge(-sinf(a) * y, cosf(a) * y, 0.5f * (k.z0 + k.z1));
                FakeDoor d;
                d.model = MakeRotDoorModel(k, hinge * -1.f, yaw);
                if (d.model < 0)
                    return;
                d.hinge = origin + hinge;
                const float x = k.gripFront != 0.f ? k.gripFront : k.gripBack;
                d.latch = origin + Vector(x * cosf(a) - k.gripY * sinf(a), x * sinf(a) + k.gripY * cosf(a), k.gripZ);
                float best = 6.f;
                for (const LockedDoor& l : lockedDoors)
                {
                    const Vector& p = d.latch;
                    const float off = std::max({ l.lo.x - p.x, p.x - l.hi.x, l.lo.y - p.y, p.y - l.hi.y, l.lo.z - p.z, p.z - l.hi.z, 0.f });
                    if (off < best)
                    {
                        best = off;
                        d.lock = l.index;
                    }
                }
                s_fakeDoors.push_back(d);
            };
            for (const auto& p : props)
            {
                if (fabsf(p.angles.x) > 1.f || fabsf(p.angles.z) > 1.f)
                    continue;
                int row = 0;
                if (const DoorModel* k = DoorModelOf(p.model.c_str(), &row); k && k->hold.section == FingerFit::kFlatKnob && s_fakeDoors.size() < 512)
                {
                    FakeDoor d;
                    d.model = row;
                    d.hinge = d.latch = p.origin;
                    d.yaw = p.angles.y;
                    for (const Door& o : s_doors)
                        if (!d.lock && !LockedSoundOf(m_Game->ServerEntityByIndex(o.index)).empty())
                        {
                            d.lock = o.index;
                            d.likeIt = true;
                        }
                    s_fakeDoors.push_back(d);
                    continue;
                }
                for (const RotDoorModel& k : kRotDoorModels)
                    if (p.model.find(k.path) != std::string::npos && !std::strstr(k.path, "fence"))
                    {
                        add(k, p.origin, p.angles.y);
                        break;
                    }
                // A whole row of lockers in one model: the same door at each latch.
                for (const RowLatch& l : kLockerRows)
                    if (p.model.find(l.path) != std::string::npos)
                    {
                        const RotDoorModel& k = kRotDoorModels[0];
                        const float a = p.angles.y * 3.14159265f / 180.f, b = l.yaw * 3.14159265f / 180.f;
                        const float x = l.x - cosf(b) * 0.3f + sinf(b) * k.gripY, y = l.y - sinf(b) * 0.3f - cosf(b) * k.gripY;
                        add(k, p.origin + Vector(x * cosf(a) - y * sinf(a), x * sinf(a) + y * cosf(a), -24.f - k.gripZ), p.angles.y + l.yaw);
                    }
            }
        }
        int withLock = 0;
        for (const FakeDoor& d : s_fakeDoors)
            withLock += d.lock && !d.likeIt;
        for (FakeDoor& d : s_fakeDoors)
            for (size_t i = 0; i < s_fakeDoors.size() && !d.lock; ++i)
                if (const FakeDoor& o = s_fakeDoors[i]; o.lock && !o.likeIt && DoorModelRow(o.model).path == DoorModelRow(d.model).path)
                {
                    d.lock = o.lock;
                    d.likeIt = true;
                }
        static size_t s_fakeLogged = 0;
        if (s_fakeDoors.size() != s_fakeLogged)
            Game::logMsg("Physical doors: %d door(s) that are only scenery, held as locked ones (%d with a locked door of the map over them)",
                static_cast<int>(s_fakeDoors.size()), withLock);
        s_fakeLogged = s_fakeDoors.size();
        // Static lever handles with a free Use button at them.
        std::vector<DummyLever> dummies;
        if (bmvr::LeversByHand())
        {
            std::vector<bmvr::staticprops::LeverProp> props;
            bmvr::staticprops::LeverProps(props);
            for (const auto& p : props)
            {
                DummyLever l;
                l.handle.model = LeverModelOf(p.model.c_str());
                if (l.handle.model < 0 || kLeverModels[l.handle.model].xen)
                    continue;
                l.handle.origin = p.origin;
                QAngle::AngleVectors(p.angles, &l.handle.hF, &l.handle.hR, &l.handle.hU);
                PlaceHandle(l.handle);
                float bestD = kDummyLeverHu;
                for (const Found& b : buttons)
                {
                    const auto taken = [&](const auto& o) { return o.button == b.index; };
                    const float dist = (b.at - l.handle.grip).Length();
                    if (dist >= bestD || std::any_of(s_levers.begin(), s_levers.end(), taken) || std::any_of(dummies.begin(), dummies.end(), taken))
                        continue;
                    // One with its own moving handle is a real lever (bm_c2a1b's console switch, a drawn handle 9 u away).
                    void* be = m_Game->ServerEntityByIndex(b.index);
                    if (!be || CarriesLever(m_Game, be, DataMapOf(be)))
                        continue;
                    bestD = dist;
                    l.button = b.index;
                }
                if (!l.button)
                    continue;
                for (const DummyLever& old : s_dummies)
                    if (old.button == l.button)
                    {
                        l.held = old.held;
                        l.tryDeg = old.tryDeg;
                        l.lastTryMs = old.lastTryMs;
                        l.bodyAt = old.bodyAt;
                        l.bodyLogged = old.bodyLogged;
                        l.bodyUntilMs = old.bodyUntilMs;
                    }
                dummies.push_back(l);
            }
        }
        const bool dummiesChanged = dummies.size() != s_dummies.size();
        s_dummies.swap(dummies);
        if (dummiesChanged)
            for (const DummyLever& l : s_dummies)
                Game::logMsg("Physical lever: button %d has a handle that is only drawn (static prop): held, never moves; grip at (%.1f,%.1f,%.1f)",
                    l.button, l.handle.grip.x, l.handle.grip.y, l.handle.grip.z);
        for (const Lever& l : s_levers)
            LeverBlocksBody(m_Game, l, false);
        std::vector<Lever> buttonLevers;
        for (const RotWheel& rw : s_rotWheels)
            if (!rw.button && ReadRotWheel(m_Game, rw, Vector{}).lever)
                buttonLevers.push_back(ButtonLeverParts(m_Game, rw.index));
        for (const Lever& old : s_buttonLevers)
            if (std::none_of(buttonLevers.begin(), buttonLevers.end(), [&](const Lever& l) { return l.door == old.door; })
                && old.child && ButtonLeverParts(m_Game, old.door).child == old.child)   // still that lever, not another map's entity
                LeverBlocksBody(m_Game, old, true);
        s_buttonLevers.swap(buttonLevers);
        for (const Lever& l : s_buttonLevers)
            LeverBlocksBody(m_Game, l, false);
        static size_t s_leverLogged = static_cast<size_t>(-1);
        if (s_levers.size() != s_leverLogged)
        {
            s_leverLogged = s_levers.size();
            Game::logMsg("Physical levers: %d lever(s) on this map (%d usable buttons, %d small pivots with a model)",
                static_cast<int>(s_levers.size()), static_cast<int>(buttons.size()), static_cast<int>(doors.size()));
            for (const Lever& l : s_levers)
            {
                const LeverRead r = ReadLever(m_Game, l);
                Game::logMsg("Physical lever: pivot %d button %d handle %d at (%.0f,%.0f,%.0f) throw %.0f deg about %s (axis %.2f %.2f %.2f), grip %.1f out at (%.1f,%.1f,%.1f) from %s (model bounds reach %.1f, handle origin %.1f from the pivot%s%s), cover door %d",
                    l.door, l.button, l.child, r.pivot.x, r.pivot.y, r.pivot.z, r.range,
                    r.comp == 0 ? "pitch" : r.comp == 1 ? "yaw" : "roll", r.axis.x, r.axis.y, r.axis.z, r.radius, r.grip.x, r.grip.y, r.grip.z, "the model table", r.boundsTip,
                    r.originOff, l.xen ? ", stick, drawn bigger" : l.button == l.door ? ", the pivot is its own button" : "",
                    r.parented ? ", on a moving parent: posed from its parents" : "", l.cover);
            }
        }
        if (throttleHandle || s_throttle.handle)
            FindThrottle(m_Game, throttleHandle, s_throttle);
        s_ctls = bmvr::ButtonsByHand() ? HandCtls(m_Game, s_ctls) : std::vector<HandCtl>{};
        g_CtlButtons.clear();
        for (const HandCtl& c : s_ctls)
            g_CtlButtons.push_back(c.index);
        {
            int n = 0;
            auto add = [&](int index, int kind) {
                void* e = index ? m_Game->ServerEntityByIndex(index) : nullptr;
                if (e && n < kHandOnlyMax)
                {
                    g_HandOnlyKind[n].store(kind, std::memory_order_relaxed);
                    g_HandOnly[n++].store(e, std::memory_order_relaxed);
                }
            };
            for (int index : s_valves)
            {
                void* e = m_Game->ServerEntityByIndex(index);
                const void* em = e ? DataMapOf(e) : nullptr;
                add(index, em && LeverChildOf(m_Game, e, em) ? 1 : 0);
            }
            for (const RotWheel& rw : s_rotWheels)
                add(rw.button ? rw.button : rw.index, ReadRotWheel(m_Game, rw, Vector{}).lever ? 1 : 0);
            for (const Lever& l : s_levers)
                add(l.button, 1);
            for (const DummyLever& l : s_dummies)
                add(l.button, 1);
            g_HandOnlyCount.store(n, std::memory_order_release);
            int doorCount = 0;
            for (const Door& d : s_doors)
                if (doorCount < kHandDoorMax)
                    g_HandDoor[doorCount++].store(d.ent, std::memory_order_relaxed);
            g_HandDoorCount.store(doorCount, std::memory_order_release);
        }
        if (s_valves.size() * 256 + s_rotWheels.size() != s_loggedCount)
        {
            s_loggedCount = s_valves.size() * 256 + s_rotWheels.size();
            Game::logMsg("Physical valves: %d usable valve wheel(s) on this map, %d more that are buttons to the game",
                static_cast<int>(s_valves.size()), static_cast<int>(s_rotWheels.size()));
            auto logLever = [&](int index, const char* kind) {
                void* ent = m_Game->ServerEntityByIndex(index);
                const void* map = ent ? DataMapOf(ent) : nullptr;
                void* child = map ? LeverChildOf(m_Game, ent, map) : nullptr;
                HandleRead h;
                if (child)
                {
                    const bool ok = ReadHandle(m_Game, child, true, h);
                    Game::logMsg("Physical lever: entity %d (%s) handle model %d %s, grip at (%.1f,%.1f,%.1f) bar %.2f %.2f %.2f",
                        index, kind, h.model, ok ? "ok" : "NOT READ, stays on Use", h.grip.x, h.grip.y, h.grip.z, h.bar.x, h.bar.y, h.bar.z);
                }
            };
            for (int index : s_valves)
                logLever(index, "momentary button");
            for (const RotWheel& rw : s_rotWheels)
                logLever(rw.index, "button");
        }
    }

    {
        int n = 0;
        auto add = [&](int index) {
            if (const void* ce = index && n < kLeverBoxMax ? m_Game->GetClientEntity(index) : nullptr)
                g_LeverBox[n++].store(ce, std::memory_order_relaxed);
        };
        for (const Lever& l : s_levers)
            for (int index : { l.door, l.button, l.child })
                add(index);
        for (const DummyLever& l : s_dummies)
            add(l.button);
        std::vector<Vector> plungers;
        for (const HandCtl& c : s_ctls)
        {
            add(c.index);
            if (c.kind != CtlKind::Plunger)
                continue;
            add(c.prop);
            if (c.model == kBlastPlunger)
                if (const HandCtlRead r = ReadHandCtl(m_Game, c); r.ok)
                    plungers.push_back(r.o);
        }
        {
            std::lock_guard<std::mutex> lock(g_Plungers.lock);
            g_Plungers.at.swap(plungers);
        }
        // Levers that are buttons / momentary buttons to the game: the box and the handle.
        auto addWithHandle = [&](int index) {
            void* ent = m_Game->ServerEntityByIndex(index);
            const void* map = ent ? DataMapOf(ent) : nullptr;
            uint32_t h = 0xFFFFFFFFu;
            if (!map || !LeverChildOf(m_Game, ent, map))
                return;
            add(index);
            if (ReadBytes(ent, FieldOf(map, "m_hMoveChild", kFieldEHandle), &h, 4) && h != 0xFFFFFFFFu)
                add(static_cast<int>(h & Offsets::kEHandleEntryMask));
        };
        for (int index : s_valves)
            addWithHandle(index);
        for (const RotWheel& rw : s_rotWheels)
            addWithHandle(rw.index);
        // Every cover door, also on a cabinet without a lever the hands own:
        // its collision is never where it is drawn.
        for (int index : s_covers)
            add(index);
        g_LeverBoxCount.store(n, std::memory_order_release);
        // A door while a hand holds its handle. That hand has no collision
        // then (HandAtPhysicalValve); a gun in the other hand stops at the
        // door (user 2026-12-21: a glock fired through the gap went through
        // the door the left hand held; it was no wall for anything held).
        int held = 0;
        for (const Door& d : s_doors)
            if (d.held && held < 2)
                g_HeldDoorEnt[held++].store(m_Game->GetClientEntity(d.index), std::memory_order_release);
        for (; held < 2; ++held)
            g_HeldDoorEnt[held].store(nullptr, std::memory_order_release);
    }

    Vector playerPos{};
    m_Game->LocalPlayerAbsOrigin(playerPos);
    LogBodyBlock(m_Game, player, playerPos, s_levers);
    int held[2];
    int pendingIndex;
    float pendingDeg;
    HeldDoorIn doorIn[2];
    int pushIndex;
    float pushDeg;
    int barIndex;
    float barPress;
    float barKick;
    int throwIndex[2];
    float throwVel[2];
    int pushBy = 0;
    int hitIndex;
    float hitVel;
    int leverIndex[2];
    float leverWant[2];
    int bumpIndex;
    {
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        held[0] = g_Shared.held[0];
        held[1] = g_Shared.held[1];
        pendingIndex = g_Shared.pendingIndex;
        pendingDeg = g_Shared.pendingDeg;
        g_Shared.pendingIndex = 0;
        g_Shared.pendingDeg = 0.f;
        doorIn[0] = g_Shared.door[0];
        doorIn[1] = g_Shared.door[1];
        pushIndex = g_Shared.pushIndex;
        pushDeg = g_Shared.pushDeg;
        pushBy = g_Shared.pushBy;
        g_Shared.pushIndex = 0;
        g_Shared.pushDeg = 0.f;
        barIndex = g_Shared.barIndex;
        barPress = g_Shared.barPress;
        barKick = g_Shared.barKick;
        g_Shared.barKick = 0.f;
        for (int h = 0; h < 2; ++h)
        {
            throwIndex[h] = std::exchange(g_Shared.throwIndex[h], 0);
            throwVel[h] = std::exchange(g_Shared.throwVel[h], 0.f);
        }
        hitIndex = g_Shared.hitIndex;
        hitVel = g_Shared.hitVel;
        g_Shared.hitIndex = 0;
        g_Shared.hitVel = 0.f;
        bumpIndex = g_Shared.bumpIndex;
        g_Shared.bumpIndex = 0;
        for (int h = 0; h < 2; ++h)
        {
            leverIndex[h] = g_Shared.leverIndex[h];
            leverWant[h] = g_Shared.leverWant[h];
        }
    }
    // The pivot angle a hand holds this lever at (both hands on it send the same one).
    auto leverAt = [&](int index, float& deg) {
        for (int h = 0; h < 2; ++h)
            if (leverIndex[h] == index && held[h] == index)
            {
                deg = leverWant[h];
                return true;
            }
        return false;
    };

    std::vector<ValveInfo> infos;
    int buzz = 0;
    for (int index : s_valves)
    {
        void* ent = m_Game->ServerEntityByIndex(index);
        if (!ent || !IsValveClass(DataMapOf(ent)))
            continue;
        WheelState w = ReadWheel(ent);
        if (!LeverChildOf(m_Game, ent, DataMapOf(ent)))
            WheelFromModel(m_Game, index, ent, playerPos, w);
        if (!w.ok)
            continue;
        const bool nowHeld = held[0] == index || held[1] == index;
        const bool throttle = index == s_throttle.handle && s_throttle.box != 0;
        if (throttle)
        {
            bool locked = false;
            bool taken = ThrottleTaken(m_Game, s_throttle, &locked);
            if (nowHeld && !s_throttle.held && !taken && !locked)
            {
                SendUse(m_Game->ServerEntityByIndex(s_throttle.box), player);
                taken = ThrottleTaken(m_Game, s_throttle);
                Game::logMsg("Train throttle: handle grabbed, controls %s", taken ? "taken" : "NOT taken");
            }
            if (!nowHeld && s_throttle.held)
            {
                s_throttle.settling = true;
                s_throttle.pos = s_throttle.at;
            }
            if (nowHeld && !s_throttle.held)
            {
                s_throttle.settling = false;
                s_throttle.pos = s_throttle.at = WheelPos(w);
                s_throttle.set = ThrottleSpeed(m_Game, s_throttle);
            }
            s_throttle.held = nowHeld;
            w.disabled = w.disabled || !taken;   // the handle does nothing without the controls
            Vector f{}, r{}, u{};
            bmvr::ladders::ServerWorldPose(m_Game, ent, w.origin, f, r, u);   // moving train
        }
        Driven* d = nullptr;
        for (Driven& x : s_driven)
            if (x.index == index)
                d = &x;
        // One Use is a tap to the game: 0.1 s later its use move ends and fires OnUnpressed, with the hand still on
        // the wheel (server.dll 26768221 0x144E33; headless 2026-12-23, bm_c2a4c coolant pipe: the conveyor got
        // start, stop and reverse at the grab). A SetPosition elsewhere takes that move's place: a hair off here.
        auto holdUse = [&]() {
            d->target = WheelPos(w);
            d->target += d->target < 0.5f ? kHeldFloor : -kHeldFloor;
            SendSetPosition(ent, player, d->target);
        };
        // The game's Use at the grip; a load that goes both ways waits for the hand's turn.
        auto startUse = [&]() {
            d->twoWay = throttle ? TwoWayDrive{} : ReadTwoWay(m_Game, ent, LeverChildOf(m_Game, ent, DataMapOf(ent)) != nullptr);
            if (d->twoWay.trains.empty())
                SendUse(ent, player);
            else
            {
                UseTwoWay(ent, player);
                if (s_logs++ < 40)
                    Game::logMsg("Valve: entity %d: the hand's turn says which way its load goes (%d train(s), at %s)", index,
                        static_cast<int>(d->twoWay.trains.size()), LoadAt(m_Game, d->twoWay).c_str());
            }
        };
        // ... and OnUnpressed fires when the use really ends. m_lastUsed: still set = the game has not fired it.
        auto endUse = [&]() {
            int lastUsed = 0;
            ActionsChanged change;
            if (!d->twoWay.trains.empty())
            {
                EndTwoWay(ent, d->twoWay, change);
                DriveTwoWay(m_Game, player, index, d->twoWay, 0);
            }
            if (ReadBytes(ent, g_Fields.lastUsed, &lastUsed, 4) && lastUsed != 0
                && FireDoorOutput(ent, "m_OnUnpressed", player) && s_logs++ < 40)
                Game::logMsg("Valve: entity %d use ends: OnUnpressed for the map", index);
            ClearLastUsed(ent);
        };
        if (nowHeld && (!d || !d->held))
        {
            // New grab. A locked / disabled wheel is held too (the glove on
            // it), it just does not turn: trying gives the game's locked
            // sound and a buzz (below). Otherwise the game's Use once
            // (OnPressed, the wheel's sound), then hold it where it is.
            if (!d)
            {
                s_driven.push_back(Driven{});
                d = &s_driven.back();
                d->index = index;
            }
            d->held = true;
            d->returning = false;
            d->tryDeg = 0.f;
            d->floorLogged = false;
            d->stuck = w.locked || w.disabled;
            d->twoWay = TwoWayDrive{};
            if (!d->stuck)
            {
                startUse();
                w = ReadWheel(ent);
                WheelFromModel(m_Game, index, ent, playerPos, w);
                d->stuck = w.locked || w.disabled;
            }
            if (!d->stuck)
                holdUse();
            if (s_logs++ < 40)
                Game::logMsg("Valve grab: entity %d pos %.3f axis %s travel %.0f deg return %.0f deg/s%s%s origin (%.0f,%.0f,%.0f) rim %.1f disc %+.1f +-%.1f",
                    index, WheelPos(w), w.axis == 2 ? "roll" : w.axis == 0 ? "pitch" : "yaw", w.moveDist, w.returnSpeed,
                    (w.spawnflags & kSfToggle) ? " toggle" : "", w.locked ? " LOCKED" : w.disabled ? " DISABLED" : "",
                    w.origin.x, w.origin.y, w.origin.z, w.radius, w.planeOff, w.depth);
        }
        else if (nowHeld && d && d->held)
        {
            if (w.locked || w.disabled)
            {
                // Held but stuck: every ~8 degrees tried (at most every
                // 0.7 s) the game's Use = locked sound (+ jiggle on wheels
                // that have it), and the hands buzz.
                if (!d->stuck)
                    endUse();   // locked in the hand by the map: the game's Use ends there too
                d->stuck = true;
                if (pendingIndex == index)
                    d->tryDeg += fabsf(pendingDeg);
                if (d->tryDeg >= 8.f && now - d->lastTryMs > 700)
                {
                    if (w.locked)
                        SendUse(ent, player);
                    buzz = index;
                    d->tryDeg = 0.f;
                    d->lastTryMs = now;
                    if (s_logs++ < 40)
                        Game::logMsg("Valve: entity %d is %s, turn refused", index, w.locked ? "locked" : "disabled");
                }
            }
            else
            {
                if (d->stuck)
                {
                    // Unlocked while held (a script): turns from here, a new Use as holding the key would be.
                    d->stuck = false;
                    startUse();
                    w = ReadWheel(ent);
                    WheelFromModel(m_Game, index, ent, playerPos, w);
                    holdUse();
                }
                if (!d->twoWay.trains.empty())
                    DriveTwoWay(m_Game, player, index, d->twoWay, d->twoWay.hand.Step(pendingIndex == index ? w.scale * pendingDeg : 0.f, now / 1000.0));
                float want = 0.f;
                const bool absolute = leverAt(index, want);
                if (absolute || (pendingIndex == index && pendingDeg != 0.f))
                {
                    float t = absolute ? w.scale * (want - w.startDeg) / w.moveDist : d->target + w.scale * pendingDeg / w.moveDist;
                    // Its load can go on past the wheel's own end: a whole turn back looks the same.
                    const float round = 360.f / w.moveDist;
                    if (!absolute && !d->twoWay.trains.empty() && round < 0.9f && (t <= kHeldFloor || t >= 1.f))
                    {
                        t += t >= 1.f ? -round : round;
                        if (s_logs++ < 40)
                            Game::logMsg("Valve: entity %d at its own end, goes on a whole turn back (%.3f)", index, t);
                    }
                    t = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
                    // Off the start, a held wheel stays off it until let go.
                    // Position 0 makes the target report fully closed (a
                    // func_movelinear at its start fires OnFullyClosed at
                    // once), which maps use to close an area portal that only
                    // the wheel's OnPressed opens; the game fires that once
                    // per Use, and the grip is one Use. bm_c2a5b rollup door:
                    // a wobble back to 0 at the start of the turn left the
                    // far side undrawn while the door opened.
                    if (t < kHeldFloor && d->target > 0.f)
                    {
                        t = kHeldFloor;
                        if (!d->floorLogged && s_logs++ < 40)
                            Game::logMsg("Valve: entity %d turned back to the start while held: kept at %.3f until let go", index, kHeldFloor);
                        d->floorLogged = true;
                    }
                    if (t != d->target)
                    {
                        d->target = t;
                        SendSetPosition(ent, player, t);
                    }
                }
            }
        }
        else if (!nowHeld && d && d->held)
        {
            // Let go: the wheel is the game's again. Wheels with a return
            // speed (not toggles) spin back to the start, as after Use.
            d->held = false;
            if (d->stuck)
                d->returning = false;   // never moved it
            else
            {
                endUse();
                d->returning = w.returnSpeed > 0.f && !(w.spawnflags & kSfToggle) && d->target > 0.f;
                // Kept just off the start while held (kHeldFloor): the start
                // now, so its outputs fire at the release.
                if (!d->returning && d->target > 0.f && d->target <= kHeldFloor)
                {
                    d->target = 0.f;
                    SendSetPosition(ent, player, 0.f);
                }
            }
            d->stuck = false;
            if (s_logs++ < 40)
                Game::logMsg("Valve release: entity %d pos %.3f%s", index, d->target, d->returning ? " (spins back)" : "");
        }
        if (throttle && nowHeld && d && d->held && !d->stuck && !w.disabled)
        {
            s_throttle.at = d->target;
            ThrottleStep(m_Game, player, s_throttle, ent, d->target, true, dt);
        }
        else if (throttle && !nowHeld && s_throttle.settling)
        {
            const bool taken = ThrottleTaken(m_Game, s_throttle);
            ThrottleStep(m_Game, player, s_throttle, ent, s_throttle.at, taken, dt);
            s_throttle.settling = s_throttle.going != 0;
            if (s_throttle.settling)
                SendSetPosition(ent, player, s_throttle.at);   // the map's timers move the handle too
        }
        if (d && d->returning && !d->held)
        {
            d->target -= w.returnSpeed * dt / w.moveDist;
            if (d->target <= 0.f)
            {
                d->target = 0.f;
                d->returning = false;
            }
            SendSetPosition(ent, player, d->target);
        }
        if (d && !d->held && !d->returning)
            d->index = 0;   // dropped below
        if ((w.origin - playerPos).LengthSqr() < kNearHu * kNearHu)
        {
            ValveInfo vi;
            vi.index = index;
            vi.axis = AxisFor(w.ang, w.axis);   // tilted wheels turn about their own axis
            // A lever handle on it (Blue Shift crane levers): held by the
            // handle like any lever, not anywhere round a rim the size of its
            // brush. The turn drives it as it does a wheel.
            int childIndex = 0;
            if (void* child = LeverChildOf(m_Game, ent, DataMapOf(ent), &childIndex))
            {
                HandleRead hr;
                Vector pivot = w.origin;
                bool parented = false;
                if (!PivotAxis(m_Game, ent, DataMapOf(ent), w.ang, w.axis, vi.axis, pivot, parented) || !ReadHandle(m_Game, child, parented, hr))
                    continue;
                FillLeverInfo(vi, hr, pivot);
                vi.axisDeg = w.deg;
                vi.pos = WheelPos(w);
                vi.locked = w.locked || w.disabled;
                vi.chain = LeverChainOf(m_Game, ent, childIndex, hr, pivot, w.ang, w.axis);
                {
                    const float end = w.startDeg + w.scale * w.moveDist;
                    vi.chain.lo = std::min(w.startDeg, end);
                    vi.chain.hi = std::max(w.startDeg, end);
                }
                vi.chain.drive = !vi.locked && !(d && d->returning);
                infos.push_back(vi);
                continue;
            }
            vi.origin = w.origin + vi.axis * w.planeOff;
            vi.axisDeg = w.deg;
            vi.pos = WheelPos(w);
            vi.locked = w.locked || w.disabled;
            vi.radius = w.radius;
            vi.depth = w.depth;
            vi.rimLine = w.rimLine;
            vi.knob = w.knob;
            vi.bar = w.ridge;
            infos.push_back(vi);
        }
    }
    // Valves that are buttons to the game (RotWheel).
    for (RotWheel& rw : s_rotWheels)
    {
        const RotWheelRead r = ReadRotWheel(m_Game, rw, playerPos);
        if (!r.ok)
            continue;
        void* ent = m_Game->ServerEntityByIndex(rw.index);
        void* used = rw.button ? m_Game->ServerEntityByIndex(rw.button) : ent;   // what gets the Use
        const bool nowHeld = held[0] == rw.index || held[1] == rw.index;
        auto use = [&](const char* how) {
            float skipped = 0.f;
            if (r.lever)
                SendUse(used, player);
            else
            {
                const ShortWaitsSkipped waits(used);
                skipped = waits.longest;
                SendUse(used, player);
            }
            rw.done = true;
            rw.doneMs = now;
            buzz = rw.index;
            if (s_logs++ < 40)
                Game::logMsg("Valve: entity %d %s at %.2f of %.0f deg: used, waits up to %.1f s skipped", rw.index, how, rw.f, r.range, skipped);
        };
        // Used but it never moved (a script refused it): may be tried again.
        if (rw.done && r.atStart && now - rw.doneMs > 3000)
            rw.done = false;
        // A toggle lever rests at either end and is pulled back the same way, by a new grab: cleared while still
        // held, letting go at the end sent a second Use and the lever went back.
        if (r.lever && rw.done && !nowHeld && !rw.held && (rw.back ? r.atStart : r.atEnd))
            rw.done = false;
        if (r.lever && rw.done && (rw.back ? r.atEnd : r.atStart) && now - rw.doneMs > 3000)
            rw.done = false;
        // The hand has turned it: the map's own spin does not go on under a hand still on the rim.
        if (r.motorOn && rw.done && nowHeld)
            SendInput(ent, "Stop", player);
        const bool stuck = r.w.locked || !(r.atStart || r.atEnd) || rw.done;
        auto turnTo = [&](float f) {
            rw.f = f;
            float a[3];
            for (int k = 0; k < 3; ++k)
                a[k] = r.a1[k] + (r.a2[k] - r.a1[k]) * f;
            SetAngles(ent, a);
        };
        const auto progress = [&]() { return rw.back ? 1.f - rw.f : rw.f; };
        if (rw.spring && !nowHeld)
        {
            if (stuck)
                rw.spring = false;
            else
            {
                const float step = 180.f * dt / fabsf(r.range);
                turnTo(rw.back ? std::min(1.f, rw.f + step) : std::max(0.f, rw.f - step));
                if (progress() <= 0.f)
                    rw.spring = false;
            }
        }
        if (nowHeld && (!rw.held || (rw.stuck && !stuck)))
        {
            rw.spring = false;
            rw.back = r.atEnd;
            // New grab, or unlocked while held: turns from where it is.
            if (!rw.held && s_logs++ < 40)
                Game::logMsg("Valve grab: entity %d (button) pos %.3f axis %.2f %.2f %.2f travel %.0f deg%s origin (%.0f,%.0f,%.0f) rim %.1f disc %+.1f +-%.1f",
                    rw.index, RotWheelFrac(r), r.axis.x, r.axis.y, r.axis.z, r.range,
                    !r.atStart ? " USED" : r.w.locked ? " LOCKED" : "", r.w.origin.x, r.w.origin.y, r.w.origin.z, r.w.radius, r.w.planeOff, r.w.depth);
            rw.held = true;
            rw.tryDeg = 0.f;
            rw.f = RotWheelFrac(r);
        }
        else if (nowHeld && stuck)
        {
            // The button's own locked sound, as on the other valves.
            if (pendingIndex == rw.index)
                rw.tryDeg += fabsf(pendingDeg);
            if (r.w.locked && r.atStart && !rw.done && rw.tryDeg >= 8.f && now - rw.lastTryMs > 700)
            {
                SendUse(used, player);
                buzz = rw.index;
                rw.tryDeg = 0.f;
                rw.lastTryMs = now;
                if (s_logs++ < 40)
                    Game::logMsg("Valve: entity %d is locked, turn refused", rw.index);
            }
        }
        else if (float want = 0.f; nowHeld && (leverAt(rw.index, want) || (pendingIndex == rw.index && pendingDeg != 0.f)))
        {
            const float f = std::clamp(leverAt(rw.index, want) ? (want - r.a1[r.w.axis]) / r.range : rw.f + pendingDeg / r.range, 0.f, 1.f);
            if (f != rw.f)
            {
                turnTo(f);
                if (progress() >= 1.f)
                    use("turned all the way");
            }
        }
        else if (!nowHeld && rw.held)
        {
            rw.held = false;
            if (!stuck && progress() >= kLeverFinish)
                use("let go");
            else if (r.lever && !stuck && progress() > 0.f)
            {
                rw.spring = true;
                if (s_logs++ < 40)
                    Game::logMsg("Lever: entity %d (button) let go at %.2f: springs back", rw.index, rw.f);
            }
            else if (s_logs++ < 40)
                Game::logMsg("Valve release: entity %d (button) pos %.3f", rw.index, RotWheelFrac(r));
        }
        rw.stuck = stuck;
        if ((r.w.origin - playerPos).LengthSqr() < kNearHu * kNearHu)
        {
            ValveInfo vi;
            vi.index = rw.index;
            vi.axis = r.axis;
            if (r.lever)
            {
                FillLeverInfo(vi, r.handle, r.w.origin);
                vi.axisDeg = r.w.deg;
                vi.pos = RotWheelFrac(r);
                vi.locked = stuck;
                int childIndex = 0;
                LeverChildOf(m_Game, ent, DataMapOf(ent), &childIndex);
                vi.chain = LeverChainOf(m_Game, ent, childIndex, r.handle, r.w.origin, r.w.ang, r.w.axis);
                vi.chain.lo = std::min(r.a1[r.w.axis], r.a2[r.w.axis]);
                vi.chain.hi = std::max(r.a1[r.w.axis], r.a2[r.w.axis]);
                vi.chain.drive = !stuck && !rw.done;
                infos.push_back(vi);
                continue;
            }
            vi.origin = r.w.origin + r.axis * r.w.planeOff;
            vi.axisDeg = r.w.deg;
            vi.pos = RotWheelFrac(r);
            vi.locked = stuck;
            vi.radius = r.w.radius;
            vi.depth = r.w.depth;
            vi.rimLine = r.w.rimLine;
            vi.knob = r.w.knob;
            vi.bar = r.w.ridge;
            infos.push_back(vi);
        }
    }
    // Plungers, the trapped door's handle, twist consoles (HandCtl).
    for (HandCtl& c : s_ctls)
    {
        const HandCtlRead r = ReadHandCtl(m_Game, c);
        if (!r.ok)
            continue;
        if (c.model == kTrapCtl && bmvr::DoorsByHand())
        {
            // A door to the hands (below).
            int seq = -1;
            float cycle = 0.f, rate = 0.f;
            void* prop = m_Game->ServerEntityByIndex(c.prop);
            if (!s_trap.prop && r.atStart && !r.locked && ReadPropClip(prop, seq, cycle, rate) && seq == 0)
            {
                s_trap = TrapDoor{};
                s_trap.button = c.index;
                s_trap.prop = c.prop;
                s_trap.ent = prop;
                s_trap.bodyWas = playerPos;
                if (s_logs++ < 60)
                    Game::logMsg("Trapped door: button %d, prop %d: a door to the hands", c.index, c.prop);
            }
            continue;
        }
        const HandCtlModel& m = kHandCtlModels[c.model];
        void* ent = m_Game->ServerEntityByIndex(c.index);
        const bool nowHeld = held[0] == c.index || held[1] == c.index;
        const Vector way = c.kind == CtlKind::Plunger ? r.p2 - r.p1 : r.Dir(m.way);
        const float range = c.kind == CtlKind::Twist ? kTwistHandDeg : way.Length();
        const float doneAt = c.kind == CtlKind::Plunger ? std::min(0.97f, kCtlFarHu / range) : 0.97f;
        // Used but nothing came of it (a script refused it): may be tried again.
        if (c.done && c.kind != CtlKind::Grab && r.atStart && now - c.doneMs > 3000)
            c.done = false;
        const bool grab = c.kind == CtlKind::Grab;
        if (grab && !nowHeld)
            c.done = false;   // the next grip works it again
        const bool stuck = r.locked || !(r.atStart || (grab && r.atEnd)) || c.done;
        const float was = c.f;
        auto use = [&](const char* how) {
            c.done = true;
            c.doneMs = now;
            buzz = c.index;
            if (c.kind == CtlKind::Twist || c.kind == CtlKind::Clip)
                s_twistEnds.push_back(TwistEnd{ c.prop, now + 2500, c.kind == CtlKind::Twist ? 0.5f : 0.98f });
            if (s_logs++ < 60)
                Game::logMsg("Hand control: button %d %s at %.2f: used", c.index, how, c.f);
            SendUse(ent, player);
        };
        if (nowHeld && !c.held)
        {
            c.held = true;
            c.tryBy = 0.f;
            if (s_logs++ < 60)
                Game::logMsg("Hand control: button %d (%s) held at %.2f%s%s", c.index, m.name, c.f, r.locked ? ", locked" : "", !r.atStart || c.done ? ", used" : "");
        }
        bool send = c.kind == CtlKind::Grab && nowHeld && !stuck;
        if (c.kind == CtlKind::Grab)
        {
            if (!nowHeld)
                c.held = false;
        }
        else if (nowHeld && pendingIndex == c.index && pendingDeg != 0.f)
        {
            if (!stuck)
            {
                c.f = std::clamp(c.f + pendingDeg / range, 0.f, 1.f);
                send = c.f >= doneAt;
            }
            else if (r.locked && !c.done)
            {
                c.tryBy += fabsf(pendingDeg) / range;
                if (c.tryBy >= 0.25f && now - c.tryMs > 700)   // the button's own locked sound
                {
                    SendUse(ent, player);
                    buzz = c.index;
                    c.tryBy = 0.f;
                    c.tryMs = now;
                }
            }
        }
        else if (!nowHeld && c.held)
        {
            c.held = false;
            send = !stuck && c.f >= kLeverFinish * doneAt;
            if (!send && s_logs++ < 60)
                Game::logMsg("Hand control: button %d let go at %.2f", c.index, c.f);
        }
        else if (!nowHeld && !stuck && c.f > 0.f && c.kind != CtlKind::Plunger)
            c.f = std::max(0.f, c.f - 4.f * dt);   // springs back; a plunger stays where it is left
        Vector at = r.at;
        if (c.kind == CtlKind::Plunger && !stuck && c.f != was)
            if (const Vector to = r.p1 + way * c.f; MoveEntity(ent, to))   // (no parent on any of them: local = world)
                at = to;
        if (c.kind == CtlKind::Twist && !c.done)
        {
            const float outWas = c.out;
            c.out = std::clamp(c.out + ((c.held && !stuck) || c.f > 0.f ? dt : -dt) / 0.15f, 0.f, 1.f);
            if (c.out > 0.f)
                WritePropClip(m_Game, c.prop, kCtlSeq, TwistCycle(c.f, c.out), 0.f);
            else if (outWas > 0.f)
                WritePropClip(m_Game, c.prop, 0, 0.f, 1.f);
        }
        if (c.kind == CtlKind::Clip && !c.done)
        {
            if (c.f > 0.f)
                WritePropClip(m_Game, c.prop, kCtlSeq, EaseAt(c.f), 0.f);
            else if (was > 0.f)
                WritePropClip(m_Game, c.prop, 0, 0.f, 1.f);
        }
        if (send)
            use(nowHeld ? (c.kind == CtlKind::Twist ? "turned" : c.kind == CtlKind::Grab ? "grabbed" : "pushed") : "let go");
        c.stuck = stuck;
        if ((r.at - playerPos).LengthSqr() < kNearHu * kNearHu)
        {
            ValveInfo vi;
            vi.index = c.index;
            vi.pos = c.f;
            vi.locked = stuck;
            if (c.kind == CtlKind::Twist)
            {
                vi.axis = r.r * -1.f;   // into the console: clockwise for the player is +
                vi.origin = r.Point(m.grip[0]) - vi.axis * (kTwistOutHu * c.out);
                vi.axisDeg = kTwistDeg * c.f;
                vi.radius = 5.5f;
                vi.depth = 0.6f;
                vi.knob = true;
                vi.travel = range;
                vi.bar = RotateAbout(r.Dir(m.bar), vi.axis, vi.axisDeg);
            }
            else
            {
                vi.lever = true;
                vi.slide = c.kind != CtlKind::Grab;
                vi.latch = c.kind == CtlKind::Latch;
                vi.axis = vi.slide ? way : Vector(0.f, 0.f, 1.f);
                VectorNormalize(vi.axis);
                vi.travel = range;
                Vector out = r.Dir(m.out);
                vi.grip = at + c.gripOff;
                if (grab)
                {
                    const float t = ForkLeverAt(m_Game->ServerEntityByIndex(c.prop));
                    vi.grip = r.Point(m.grip[0]) + (r.Point(m.grip[1]) - r.Point(m.grip[0])) * t;
                }
                else if (c.kind != CtlKind::Plunger)
                {
                    const Vector g0 = r.Point(m.grip[0]), g1 = r.Point(m.grip[1]);
                    const bool far1 = (g1 - playerPos).LengthSqr() < (g0 - playerPos).LengthSqr();
                    // The locker's handle does not come along: the hand stays on it, the pull still counts (user 2026-12-27:
                    // a gap between hand and locker).
                    const bool stays = m.hold.section == FingerFit::kLockerHandle;
                    vi.grip = (far1 ? g1 : g0) + (stays ? Vector(0.f, 0.f, 0.f) : way * c.f);
                    if (!far1 && (g1 - g0).LengthSqr() > 1.f)
                        out = out * -1.f;
                }
                vi.bar = r.Dir(m.bar);
                vi.hF = r.f;
                vi.hR = r.r;
                vi.hU = r.u;
                vi.origin = vi.grip - out * 6.f;
                vi.radius = 6.f;
                vi.model = kHandCtlTuneBase + c.model;
            }
            infos.push_back(vi);
        }
    }
    for (size_t k = 0; k < s_twistEnds.size();)
    {
        // The map plays the clip from its start: on from the turned half instead, once.
        int seq = -1;
        float cycle = 0.f, rate = 0.f;
        void* prop = m_Game->ServerEntityByIndex(s_twistEnds[k].prop);
        const bool ok = HandCtlModelOf(prop) >= 0 && ReadPropClip(prop, seq, cycle, rate) && seq == kCtlSeq;
        const bool late = now > s_twistEnds[k].untilMs;
        if (ok && (rate > 0.f || late))
        {
            if (cycle < s_twistEnds[k].cycle)
                WritePropClip(m_Game, s_twistEnds[k].prop, kCtlSeq, s_twistEnds[k].cycle, 1.f);
            Game::logMsg("Hand control: console %d clip goes on from the turn (was at %.2f%s)", s_twistEnds[k].prop, cycle, late ? ", the map never played it" : "");
        }
        if (!ok || rate > 0.f || late)
            s_twistEnds.erase(s_twistEnds.begin() + k);
        else
            ++k;
    }
    // Levers: the hand moves the pivot; at the end (or let go past
    // kLeverFinish) the button's Use runs the map's logic and the door
    // finishes the throw itself; let go short of that, it springs back.
    // A thrown lever (pivot resting open) is pulled back the same way, the
    // other direction: the map's Use toggles it closed (bm_c2a2a power
    // switch; before 2026-12-12 a thrown lever could only be held).
    for (Lever& l : s_levers)
    {
        const LeverRead r = ReadLever(m_Game, l);
        if (!r.ok)
            continue;
        DrawLeverScale(m_Game, l, bmvr::g_XenLeverLength);
        void* button = m_Game->ServerEntityByIndex(l.button);
        const int index = l.door;
        const bool nowHeld = held[0] == index || held[1] == index;
        const bool idle = r.toggle == kTsAtBottom || r.toggle == kTsAtTop;
        // A bump (Xen sticks): the button's Use, the map's door throws the
        // stick. Only from rest: a thrown one stays, the hand on its way
        // back would undo the throw.
        if (bumpIndex == index && l.xen && !nowHeld && !l.held && !l.done && r.toggle == kTsAtBottom)
        {
            SendUse(button, player);   // locked: its locked sound
            if (!r.locked)
            {
                l.done = true;
                l.back = l.spring = false;
                l.doneMs = now;
            }
            if (s_logs++ < 40)
                Game::logMsg("Lever: pivot %d bumped%s: button %d used", index, r.locked ? " (LOCKED: refused)" : "", l.button);
        }
        if (nowHeld && !l.held)
        {
            l.held = true;
            l.spring = false;
            l.tryDeg = 0.f;
            if (!l.done)
                l.back = r.toggle == kTsAtTop;
            l.stuck = !idle || r.locked || l.done;
            l.f = LeverFrac(r);
            if (s_logs++ < 40)
                Game::logMsg("Lever grab: pivot %d f %.2f%s%s", index, l.f, r.locked ? " LOCKED" : "",
                    !idle ? " (moving: holds only)" : l.done ? " (already pulled)" : l.back ? " (thrown: pulls back)" : "");
        }
        else if (nowHeld && l.held)
        {
            if (!l.stuck && r.locked)
                l.stuck = true;
            if (l.stuck)
            {
                if (r.locked && idle && !l.done)
                {
                    if (pendingIndex == index)
                        l.tryDeg += fabsf(pendingDeg);
                    if (l.tryDeg >= 6.f && now - l.lastTryMs > 700)
                    {
                        SendUse(button, player);   // the button's locked sound
                        buzz = index;
                        l.tryDeg = 0.f;
                        l.lastTryMs = now;
                        if (s_logs++ < 40)
                            Game::logMsg("Lever: pivot %d button locked, pull refused", index);
                    }
                }
            }
            else if (float want = 0.f; !l.done && (leverAt(index, want) || (pendingIndex == index && pendingDeg != 0.f)))
            {
                float f = leverAt(index, want) ? (want - r.a1[r.comp]) / r.range : l.f + pendingDeg / r.range;
                f = f < 0.f ? 0.f : (f > 1.f ? 1.f : f);
                if (f != l.f)
                {
                    l.f = f;
                    SetLeverFrac(m_Game, l, r, f);
                }
                // A Xen stick tips over by itself after XenLeverTipCm of the
                // hand's way: its full throw is an awkwardly long reach.
                const float travelCm = LeverProgress(l) * fabsf(r.range) * 0.0174533f * r.radius / (m_VRScale > 1.f ? m_VRScale : 39.37f) * 100.f;
                const bool tips = l.xen && travelCm >= bmvr::g_XenLeverTipCm;
                if (LeverProgress(l) >= 1.f || tips)
                {
                    SendUse(button, player);
                    l.done = true;
                    l.doneMs = now;
                    buzz = index;
                    if (s_logs++ < 40)
                        Game::logMsg("Lever: pivot %d %s%s (%.0f cm, f %.2f): button %d used", index, tips ? "tips over" : "pulled all the way", l.back ? " back" : "", travelCm, l.f, l.button);
                }
            }
        }
        else if (!nowHeld && l.held)
        {
            l.held = false;
            if (!l.stuck && !l.done)
            {
                if (LeverProgress(l) >= kLeverFinish)
                {
                    SendUse(button, player);
                    l.done = true;
                    l.doneMs = now;
                    if (s_logs++ < 40)
                        Game::logMsg("Lever: pivot %d let go at %.2f: finishes (button %d used)", index, l.f, l.button);
                }
                else
                {
                    l.spring = LeverProgress(l) > 0.f;
                    if (s_logs++ < 40)
                        Game::logMsg("Lever: pivot %d let go at %.2f: springs back", index, l.f);
                }
            }
            l.stuck = false;
        }
        // Used and the door finished the throw (resting at the other end):
        // the next grab pulls it the other way.
        if (l.done && !l.held && idle && !LeverAtStart(l, r))
        {
            l.done = false;
            l.spring = false;
            l.f = LeverFrac(r);
        }
        // Used, but the pivot never moved (nothing listening, a one-way
        // button, a delay that never came): back to the start after 3 s.
        if (l.done && !l.held && LeverAtStart(l, r) && now - l.doneMs > 3000)
        {
            l.done = false;
            l.f = LeverFrac(r);
            l.spring = LeverProgress(l) > 0.f;
        }
        if (l.spring && !l.held)
        {
            const float speed = std::clamp(r.speed, 90.f, 400.f);
            const float step = speed * dt / fabsf(r.range);
            l.f += l.back ? step : -step;
            if (LeverProgress(l) <= 0.f)
            {
                l.f = l.back ? 1.f : 0.f;
                l.spring = false;
            }
            SetLeverFrac(m_Game, l, r, l.f);
        }
        if ((r.grip - playerPos).LengthSqr() < kNearHu * kNearHu)
        {
            ValveInfo vi;
            vi.index = index;
            vi.lever = true;
            vi.stick = r.stick;
            vi.model = r.model;
            vi.origin = r.pivot;
            vi.axis = r.axis;
            vi.axisDeg = r.ang[r.comp];
            vi.pos = LeverFrac(r);
            vi.radius = r.radius;
            vi.grip = r.grip;
            vi.bar = r.bar;
            vi.hF = r.hF;
            vi.hR = r.hR;
            vi.hU = r.hU;
            vi.locked = r.locked;
            vi.chain = r.chain;
            vi.xen = l.xen;
            vi.bumpDeg = l.xen && !l.held && !l.done && r.toggle == kTsAtBottom ? r.range : 0.f;
            vi.chain.drive = !l.done && (l.held ? !l.stuck : idle && !r.locked);
            infos.push_back(vi);
        }
    }

    for (DummyLever& l : s_dummies)
    {
        void* button = m_Game->ServerEntityByIndex(l.button);
        if (!button)
            continue;
        const bool nowHeld = held[0] == l.button || held[1] == l.button;
        if (nowHeld != l.held)
        {
            l.held = nowHeld;
            l.tryDeg = 0.f;
            if (nowHeld)
                l.bodyAt = l.bodyLogged = playerPos;
        }
        else if (nowHeld && pendingIndex == l.button)
        {
            l.tryDeg += pendingDeg;
            if (fabsf(l.tryDeg) >= 6.f && now - l.lastTryMs > 700)
            {
                SendUse(button, player);   // locked: its locked sound
                buzz = l.button;
                l.tryDeg = 0.f;
                l.lastTryMs = now;
                if (s_logs++ < 40)
                    Game::logMsg("Lever: button %d has a handle that is only drawn, pull refused", l.button);
            }
        }
        // The first pull moved the player sideways (bm_c1a2c, user 2026-12-24; not seen headless): says what moved them.
        if (l.held)
            l.bodyUntilMs = now + 1000;
        if (now < l.bodyUntilMs && (playerPos - l.bodyLogged).LengthSqr() > (l.held && (l.bodyLogged - l.bodyAt).LengthSqr() < 0.01f ? 0.25f : 4.f))
        {
            static int s_bodyLogs = 0;
            if (s_bodyLogs++ < 100)
            {
                Vector vel(0.f, 0.f, 0.f);
                m_Game->LocalPlayerVelocity(vel);
                Game::logMsg("Lever: button %d %s, body moved (%.1f %.1f %.1f) since the grab, at (%.1f %.1f %.1f), velocity (%.0f %.0f), stick forward %.0f side %.0f, last pull %d ms ago",
                    l.button, l.held ? "held" : "let go", playerPos.x - l.bodyAt.x, playerPos.y - l.bodyAt.y, playerPos.z - l.bodyAt.z,
                    playerPos.x, playerPos.y, playerPos.z, vel.x, vel.y, bmvr::g_MoveCmd[0].load(std::memory_order_relaxed),
                    bmvr::g_MoveCmd[1].load(std::memory_order_relaxed), l.lastTryMs ? static_cast<int>(now - l.lastTryMs) : -1);
            }
            l.bodyLogged = playerPos;
        }
        if ((l.handle.grip - playerPos).LengthSqr() < kNearHu * kNearHu)
        {
            ValveInfo vi;
            vi.index = l.button;
            vi.axis = l.handle.hR;   // the hinge of these handles: the model's side axis, through its origin
            FillLeverInfo(vi, l.handle, l.handle.origin);
            vi.locked = true;
            infos.push_back(vi);
        }
    }

    // Doors (PhysicalDoors): the handle turns at the hand's pace; pushed
    // down past the model's unlatch angle the door follows the hand round its hinge
    // (the hand's turn about the hinge, as a wheel's), within its open
    // range, and stays where it is let go. Back at shut with the handle up
    // it latches. Off shut, an open hand pushes it too. The door stays
    // solid (bullets stop at it); in the player's box the body passes.
    for (Door& d : s_doors)
    {
        d.nowOk = false;
        void* ent = m_Game->ServerEntityByIndex(d.index);
        if (ent != d.ent)
            continue;   // a new entity at the index (a load): the next scan lists it fresh
        DoorRead r = ReadDoor(ent);
        if (!r.ok)
            continue;
        DoorMaster(m_Game, ent, r);
        // Locked by the map while the hand has it part open: a gate that locks itself "fully open", told so as the player
        // slipped through at 8 deg, was stuck there and shut them in (bm_c2a4e, user 2026-12-28). It may still open
        // further, never close: open for good, as the map means it. The game itself never leaves an open door in between,
        // so this holds after a load too.
        if (r.locked && r.state == kDoorStateOpen && fabsf(r.rel) >= kDoorLatchDeg && r.rel > r.lo + 1.f && r.rel < r.hi - 1.f)
        {
            r.locked = false;
            (r.rel > 0.f ? r.lo : r.hi) = r.rel;
        }
        int stateNow = r.state;
        const DoorModel& dm = DoorModelRow(d.model);
        const int index = d.index;
        const bool nowHeld = held[0] == index || held[1] == index;
        const HeldDoorIn& in = doorIn[doorIn[1].index == index ? 1 : 0];
        const bool handOn = in.index == index;
        // Shut, ajar, or opened by the game (Use, an NPC, the map) and staying
        // open: the hand takes it (moved off, it is AJAR). A door that closes
        // itself again (auto return) or is moving is left to the game.
        const bool idleState = DoorForHands(r);
        // Moved off shut by hand and now the game swings it (Use, an NPC, the map): its state and portals are the
        // game's again. Kept as ours, passing shut on the way to the other side counted as shut by hand: marked closed
        // and its portal shut while it swung on open, the far side black (user 2026-12-21). The game opens a door left
        // ajar, through shut to the far side; the player's Use means close it.
        if (d.ajar && !idleState)
        {
            d.ajar = false;
            d.vel = 0.f;
            constexpr int kDoorStateOpening = 1;
            uint32_t by = 0;
            const bool used = r.state == kDoorStateOpening && !d.held
                && ReadBytes(ent, FieldOf(DataMapOf(ent), "m_hActivator", kFieldEHandle), &by, 4) && by != 0xFFFFFFFFu && (by & 0x1FFF) == 1;
            const bool closes = used && SendInputOk(ent, "Close", player);
            if (d.logs++ < kDoorLogs)
                Game::logMsg("Door %d: the game moves it from where the hand left it (state %d, %.1f deg from shut)%s", index, r.state, r.rel,
                    closes ? ": used by the player, closes" : "");
        }
        if (nowHeld && !d.held)
        {
            d.held = true;
            d.stuck = !idleState;   // locked: the handle turns, the door stays (lo = hi below)
            d.rattled = false;
            if (d.logs++ < kDoorLogs)
                Game::logMsg("Door grab: %d at %.1f deg from shut (range %.0f..%.0f, state %d, %d portal(s))%s", index, r.rel, r.lo, r.hi, r.state,
                    static_cast<int>(d.portals.size()),
                    r.locked ? " LOCKED" : !idleState ? " (moving by itself: holds only)" : r.state == kDoorStateOpen && !d.ajar ? " (opened by the game)" : "");
        }
        else if (!nowHeld && d.held)
        {
            d.held = false;
            // Swings on with the speed the hand had it at (PhysicalValveStep). The per-tick speed below halves and
            // settles while held, so a hand slowing as the fingers open left next to none (user 2026-12-21: brake-y).
            const float settled = d.vel;
            for (int h = 0; h < 2; ++h)
                if (throwIndex[h] == index && !d.stuck && !r.locked && (throwVel[h] * d.vel <= 0.f || fabsf(throwVel[h]) > fabsf(d.vel)))
                    d.vel = std::clamp(throwVel[h], -bmvr::g_DoorMaxSpeed, bmvr::g_DoorMaxSpeed);
            if (d.logs++ < kDoorLogs)
                Game::logMsg("Door let go: %d at %.1f deg from shut, swings on at %.0f deg/s (tick speed %.0f)%s", index, r.rel, d.vel, settled,
                    d.passable ? ", in the body" : "");
        }
        else if (d.held && !d.stuck && !idleState)
        {
            // The game moves it itself while held (an input, a script): the hand only holds.
            d.stuck = true;
            if (d.logs++ < kDoorLogs)
                Game::logMsg("Door %d: the game moves it while held (state %d): the hand holds only", index, r.state);
        }
        // Locked (user 2026-12-21: feeling the handle is how you find a door
        // is locked): the handle turns as on any door, the door does not
        // move (its range shrinks to where it is), and each press past the
        // unlatch angle sends the door a Use, as the Use key would: the game
        // plays its locked sound and fires the map's OnLockedUse.
        const float lo = r.locked ? r.rel : r.lo, hi = r.locked ? r.rel : r.hi;
        // Handle: the hand's press while held; let go, it springs up.
        float want = 0.f;
        if (dm.pushBar && d.held && !d.stuck && handOn)
            want = std::clamp(in.handleDeg, 0.f, dm.handleMax());   // held by the pull handle (fixed grip): unlatched
        else if (dm.pushBar)
            want = barIndex == index ? std::clamp(barPress, 0.f, dm.handleMax()) : std::max(0.f, d.handleDeg - 4.f * dt);   // springs out in 1/4 s
        else if (d.held && !d.stuck && handOn)
            want = std::clamp(in.handleDeg, 0.f, dm.handleMax());
        else if (!d.held)
            want = std::max(0.f, d.handleDeg - 400.f * dt);
        else
            want = d.handleDeg;
        const bool holdAnim = d.held && !d.stuck && handOn && !dm.pushBar;
        if (fabsf(want - d.handleDeg) > 0.2f || (want == 0.f && d.anim && !holdAnim) || (holdAnim && !d.anim && dm.seqOpen != dm.seqIdle))
        {
            d.handleDeg = want;
            SetDoorHandle(m_Game, ent, dm, d, want, holdAnim);
            if (r.locked && (d.held || dm.pushBar) && !d.rattled && d.handleDeg >= dm.unlatch())
            {
                d.rattled = true;
                buzz = index;   // the handle stops against the lock
                const bool used = SendInputOk(ent, "Use", player);
                if (d.logs++ < kDoorLogs)
                    Game::logMsg("Door %d: %s on a LOCKED door (%.2f): Use sent%s", index, dm.pushBar ? "push bar in" : "handle down", d.handleDeg, used ? "" : " (refused)");
            }
            else if (d.handleDeg < 0.3f * dm.handleMax())
                d.rattled = false;   // back up: the next press rattles again
        }
        // The Use above, before the client hears of it: the clip and its fade are not drawn, the handle stays the hand's.
        if (holdAnim && DoorHandleTaken(ent, dm, d))
        {
            SetDoorHandle(m_Game, ent, dm, d, d.handleDeg, true);
            if (d.logs++ < kDoorLogs)
                Game::logMsg("Door %d: the game's own handle clip replaced, the hand holds the handle", index);
        }
        // Latch: a holding hand's own state (the client swings the door by it); let go or a push bar, by the press.
        const bool wasFree = d.latchFree;
        d.latchFree = d.held && !d.stuck && handOn ? in.latchFree : d.handleDeg >= dm.unlatch();
        if (!r.locked && d.latchFree != wasFree && fabsf(r.rel) < kDoorLatchDeg)
        {
            buzz = index;   // the latch clicks free / back
            if (!wasFree)
                DoorSound(ent, "m_ls.sUnlockedSound");   // as the game's Use on an unlocked door
            if (d.logs++ < kDoorLogs)
                Game::logMsg("Door %d: %s %s (%.2f)", index, dm.pushBar ? "push bar" : "handle", wasFree ? "out: latched" : "in: unlatched", d.handleDeg);
        }
        // Swing: the hand on the handle, or an open hand / the gun pushing it
        // off shut. What it was moved with carries on (momentum), slowing down.
        float rel = r.rel;
        float input = 0.f;
        bool canSwing = false;
        // Held: the client sends the yaw off shut it draws the door at
        // (prediction, the same rule: DoorHeldStep), not a turn to add.
        if (d.held && !d.stuck && handOn && in.rel != r.rel)
        {
            input = in.rel - r.rel;
            canSwing = fabsf(r.rel) >= 0.5f || d.latchFree;
        }
        else if (!d.held && idleState && pushIndex == index && pushDeg != 0.f)
        {
            input = pushDeg;
            canSwing = fabsf(r.rel) >= 0.5f || d.latchFree;   // shut: a push bar pressed in frees the latch
        }
        if (s_doorTest.active && !d.held && idleState && !r.locked && (r.origin - s_doorTest.at).LengthSqr() < 4.f)
        {
            // Headless: swung as an open hand would.
            const float want = std::clamp(s_doorTest.rel, r.lo, r.hi);
            input = want - r.rel;
            d.latchFree = want != 0.f;
            canSwing = fabsf(input) > 0.01f;
            if (!canSwing)
            {
                d.vel = 0.f;
                s_doorTest.active = false;
                Game::logMsg("door test: %d at %.1f deg, state %d, opened %d, fully %d", index, r.rel, r.state, d.opened, d.fullDone);
            }
        }
        const bool driven = canSwing;
        const float byHand = driven && !d.held ? input : 0.f;
        bool pushed = canSwing && !d.held;
        if (pushed && d.pushLogs < kDoorPushLogs && fabsf(input) > 0.5f)
        {
            ++d.pushLogs;
            static const char* const kBy[] = { "the left hand", "the right hand", "the weapon's grip", "the weapon's middle", "the weapon's tip" };
            Game::logMsg("Door %d: pushed by %s %.1f deg (at %.1f from shut)", index, kBy[std::clamp(pushBy, 0, 4)], input, r.rel);
        }
        // A struck push bar: the door swings off with the hand's speed (user 2026-12-21), not only as far as the
        // hand follows it.
        bool outruns = false;
        if (barKick != 0.f && barIndex == index)
        {
            d.handleDeg = std::max(d.handleDeg, barPress);   // small bar moves are not written to it above
            d.latchFree = d.latchFree || d.handleDeg >= dm.unlatch();
        }
        if (barKick != 0.f && barIndex == index && !d.held && idleState && !r.locked && d.latchFree)
        {
            if (barKick * d.vel <= 0.f || fabsf(barKick) > fabsf(d.vel))
                d.vel = std::clamp(barKick, -bmvr::g_DoorMaxSpeed, bmvr::g_DoorMaxSpeed);
            outruns = canSwing = pushed = true;
            if (d.pushLogs++ < kDoorPushLogs)
                Game::logMsg("Door %d: bar struck, swings off at %.0f deg/s (at %.1f from shut)", index, d.vel, r.rel);
        }
        // An open hand bumped into it: it swings off with the hand's speed, as a struck bar.
        else if (hitVel != 0.f && hitIndex == index && !d.held && idleState && fabsf(r.rel) >= 0.5f)
        {
            if (hitVel * d.vel <= 0.f || fabsf(hitVel) > fabsf(d.vel))
                d.vel = std::clamp(hitVel, -bmvr::g_DoorMaxSpeed, bmvr::g_DoorMaxSpeed);
            outruns = canSwing = pushed = true;
            if (d.pushLogs++ < kDoorPushLogs)
                Game::logMsg("Door %d: bumped by a hand / the gun, swings off at %.0f deg/s (at %.1f from shut)", index, d.vel, r.rel);
        }
        // A door already faster than the hand behind it is not slowed by it.
        else if (driven && !d.held && d.vel * input > 0.f && fabsf(d.vel * dt) > fabsf(input))
            outruns = true;
        if (outruns)
            input = d.vel * dt;
        // Free (off shut, nothing holds it, not in the body): coasts on.
        // Too small for the player to ever fit through (lockers, a fridge): the body and the door ignore each other. The
        // body shoved the leaf away from the hand leaning in to push it (user 2026-12-24, bm_c2a2b).
        const bool smallDoor = dm.width < kDoorBodyMinWidth;
        const bool free = !d.held && idleState && fabsf(r.rel) >= 0.5f && (smallDoor || !d.passable);
        // In the player's box (the body passes): coasts on until it reaches the body itself, or away from the player.
        bool clearing = false;
        if (d.passable && !d.held && idleState && fabsf(r.rel) >= 0.5f)
        {
            const Vector toP = playerPos - r.origin;
            const float y = (r.closed[1] + r.rel + 90.f + dm.axisOff) * 3.14159265f / 180.f;
            clearing = (cosf(y) * toP.y - sinf(y) * toP.x) * d.vel < 0.f   // player CCW of the door, swing CW (or the reverse)
                || !DoorHitsSlimBody(r.origin, r.closed[1] + r.rel + 90.f + dm.axisOff, dm.width, playerPos);
        }
        if (!driven && !outruns && (free || clearing) && d.vel != 0.f)
        {
            input = d.vel * dt;
            canSwing = true;
            pushed = true;
        }
        // The body pushes a free door away (walking into it), instead of being stopped by it. A push-bar door only
        // further open once a hand opened it: walking into it never opens it (user 2026-12-21).
        bool byBody = false;
        if (free && !smallDoor && !d.held && (!dm.pushBar || fabsf(r.rel) >= kPushBarBodyDeg))
        {
            const float yawNow = r.closed[1] + r.rel + input + 90.f + dm.axisOff;
            // Only a body that comes nearer shoves it, and never against the hand: a player standing by a fully open
            // door held it there, a gentle push went up to 17 deg into it and nothing moved (user 2026-12-24).
            const float yawWas = (r.closed[1] + r.rel + 90.f + dm.axisOff) * 3.14159265f / 180.f;
            const Vector toBody = playerPos - r.origin, step = playerPos - d.bodyWas;
            const float offNow = cosf(yawWas) * toBody.y - sinf(yawWas) * toBody.x;
            const float came = (cosf(yawWas) * step.y - sinf(yawWas) * step.x) * (offNow > 0.f ? -1.f : 1.f);
            if (came > 0.02f)
                d.bodyCameMs = now;
            const float bodyGap = now - d.bodyCameMs < 100 ? bmvr::g_DoorBodyGapHu : kDoorBodyRestHu;
            // Toward the player: goes with the hand, as when held. Also just after its last touch: the door coasts a
            // little ahead of a pushing hand, and the body threw it back 2-3 deg each time.
            if (driven && input * offNow > 0.f)
                d.handToBodyMs = now;
            const bool handDrives = now - d.handToBodyMs < 150;
            if (!handDrives && DoorHitsBody(r.origin, yawNow, dm.width, playerPos, bodyGap))
            {
                // Away from the player: the side of the face the player is on.
                const Vector toP = playerPos - r.origin;
                const float y = yawNow * 3.14159265f / 180.f;
                const float side = cosf(y) * toP.y - sinf(y) * toP.x;   // > 0: player CCW of the door
                const float dir = side > 0.f ? -1.f : 1.f;
                float extra = 0.f;
                while (extra < 30.f && DoorHitsBody(r.origin, yawNow + dir * extra, dm.width, playerPos, bodyGap))
                    extra += 1.f;
                if (extra < 30.f && (!dm.pushBar || dir * r.rel > 0.f))
                {
                    byBody = true;
                    // Body strength > 1: the door is shoved further than clear (a faster swing on).
                    input += dir * extra * std::max(1.f, bmvr::g_DoorPushBody);
                    canSwing = pushed = true;
                    if (d.vel * dir < 0.f)
                        d.vel = 0.f;   // swinging at the player: stops there
                    if (d.pushLogs++ < kDoorPushLogs)
                        Game::logMsg("Door %d: pushed by the body %.0f deg (at %.1f from shut)", index, dir * extra, r.rel);
                }
            }
        }
        d.bodyWas = playerPos;
        if (canSwing)
        {
            // Shut with the handle up: latches there (no swinging through).
            float next = r.rel + input;
            if (!d.held && !byBody)
            {
                // A push or the swing after it: no faster than the door's top speed (one fast push turned it up to
                // 60 deg in a tick), and it stops at the player's body: a smashed push bar shut the door onto the
                // player, who then stood inside it (user 2026-12-21).
                const float most = std::max(1.f, bmvr::g_DoorMaxSpeed * dt);
                next = r.rel + std::clamp(next - r.rel, -most, most);
                auto hits = [&](float at) { return DoorHitsSlimBody(r.origin, r.closed[1] + at + 90.f + dm.axisOff, dm.width, playerPos); };
                const bool handDrives = driven && !outruns;   // goes with the hand, as when held; the body passes
                if (!handDrives && !smallDoor && !hits(r.rel))
                {
                    const int steps = std::max(1, static_cast<int>(ceilf(fabsf(next - r.rel))));
                    const float step = (next - r.rel) / steps;
                    float at = r.rel;
                    for (int i = 0; i < steps && !hits(at + step); ++i)
                        at += step;
                    // As far as the hand or tool itself goes, also at the player: a tip that hooked the door and pulled
                    // counted as a bump, and the door stopped dead at the body.
                    if (byHand * (next - r.rel) > 0.f)
                    {
                        const float own = r.rel + std::clamp(byHand, -fabsf(next - r.rel), fabsf(next - r.rel));
                        at = byHand > 0.f ? std::max(at, own) : std::min(at, own);
                    }
                    if (fabsf(at - next) > 0.01f)
                    {
                        next = at;
                        d.vel = 0.f;
                        if (d.pushLogs++ < kDoorPushLogs)
                            Game::logMsg("Door %d: stopped at the body (%.1f deg from shut)", index, at);
                    }
                }
            }
            rel = DoorSwingTo(r.rel, next, d.latchFree, lo, hi);
        }
        // Momentum: from what moved it this tick; coasting slows down; stops at the ends / latched.
        if (dt > 0.f)
        {
            if (!outruns && driven)
                d.vel = std::clamp(0.5f * d.vel + 0.5f * (rel - r.rel) / dt, -bmvr::g_DoorMaxSpeed, bmvr::g_DoorMaxSpeed);
            else if (d.held)
                d.vel *= 0.6f;   // held still: settles (a throw keeps the last moves' speed)
            else
            {
                const float v = d.vel * expf(-bmvr::g_DoorFriction * dt);
                const float drag = bmvr::g_DoorDrag * dt;
                d.vel = fabsf(v) <= drag ? 0.f : v - (v > 0.f ? 1.f : -1.f) * drag;
            }
            if (rel == 0.f || rel <= lo || rel >= hi)
                d.vel = 0.f;
        }
        // Let go near shut with the handle up: it latches.
        if (!d.held && d.ajar && fabsf(rel) < kDoorLatchDeg && !d.latchFree)
            rel = 0.f;
        if (rel != r.rel)
        {
            const float a[3] = { r.ang[0], r.closed[1] + rel, r.ang[2] };
            SetAngles(ent, a, m_Game);
        }
        {
            DoorPub pub;
            pub.index = index;
            pub.hinge = r.origin;
            pub.pitch = r.ang[0];
            pub.roll = r.ang[2];
            pub.closedYaw = r.closed[1];
            pub.rel = rel;
            pub.vel = !d.held && rel != r.rel ? d.vel : 0.f;   // coasting: the client carries it on between steps
            pub.lo = lo;
            pub.hi = hi;
            pub.t = DoorClockS();
            pub.held = d.held;
            pub.leaf = d.leaf;
            PublishDoor(pub);
        }
        if (idleState)
            DoorSounds(ent, d, r.rel, rel, lo, hi, dt, now, d.held || (driven && !outruns) ? 0.f : d.vel);   // moved by the game: its own sounds
        else
            d.swing = 0.f;
        // In the player's box: the body passes (hysteresis: clear by a few units first).
        {
            const float yaw = r.closed[1] + rel + 90.f + dm.axisOff;
            // A hand that drives it at the player: before it touches them (16 u), a solid leaf dragged them along 4-14 u.
            const bool inBody = smallDoor ? fabsf(rel) >= kDoorLatchDeg : d.passable || now - d.handToBodyMs < 150 ? DoorHitsBody(r.origin, yaw, dm.width, playerPos, kDoorBodyOutHu)
                                       : fabsf(rel) >= kDoorLatchDeg && DoorHitsBody(r.origin, yaw, dm.width, playerPos, kDoorBodyInHu);
            DoorLetsBodyThrough(m_Game, ent, d, inBody);
        }
        // State and area portals follow the hand's moves only (the door's
        // own open / close keeps managing them otherwise).
        if ((d.held && idleState) || d.ajar || pushed)
        {
            const bool off = fabsf(rel) >= 0.5f;
            if (off != d.ajar)
            {
                d.ajar = off;
                // A door Use does not shut stays open for the game, shut by hand or not (DoorOutputs).
                const int state = off || (d.opened && !r.closes) ? kDoorStateAjar : kDoorStateClosed;
                stateNow = state;
                WriteDoorState(ent, r.brush, state);
                if (r.brush)
                {
                    if (!off)
                        DoorSound(ent, "m_NoiseMoving", true);
                    DoorSound(ent, off ? "m_NoiseMoving" : "m_NoiseArrivedClosed");
                }
                d.portalClosedLogged = false;
                // Each portal's state read back after the input (0 closed, 1 open, -1 unread).
                char states[128] = {};
                size_t len = 0;
                for (int pi : d.portals)
                {
                    void* pe = m_Game->ServerEntityByIndex(pi);
                    // Shut: a portal another door (the other leaf) holds open stays open.
                    bool keep = !off && std::find(d.portalsStay.begin(), d.portalsStay.end(), pi) != d.portalsStay.end();
                    if (!off)
                        for (const Door& o : s_doors)
                            if (&o != &d && std::find(o.portals.begin(), o.portals.end(), pi) != o.portals.end())
                            {
                                void* oe = m_Game->ServerEntityByIndex(o.index);
                                const DoorRead orr = oe == o.ent ? ReadDoor(oe) : DoorRead{};
                                keep = keep || (orr.ok && (orr.state != kDoorStateClosed || fabsf(orr.rel) >= 0.5f));
                            }
                    const bool accepted = pe && (keep || SendInputOk(pe, off ? "Open" : "Close", player));
                    int st = -1;
                    if (pe)
                        ReadBytes(pe, FieldOf(DataMapOf(pe), "m_state", kFieldInteger), &st, 4);
                    if (len + 16 < sizeof(states))
                        len += snprintf(states + len, sizeof(states) - len, " %d:%s%d", pi, !accepted ? "refused," : keep ? "kept," : "", st);
                }
                if (d.logs++ < kDoorLogs)
                    Game::logMsg("Door %d: %s by hand (%d area portal(s) %s; now%s)", index, off ? "ajar" : "shut",
                        static_cast<int>(d.portals.size()), off ? "opened" : "closed", d.portals.empty() ? " -" : states);
            }
        }
        // Wide open by hand: OPEN for the game too (a door that stays open), so an NPC or the map does not open it
        // once more and start the map's OnOpen again.
        const float range = std::max(1.f, rel < 0.f ? -r.lo : r.hi);
        if (d.ajar && idleState && r.autoReturnRead && r.autoReturn < 0.f)
        {
            const float part = fabsf(rel) / range;
            const int want = part >= kDoorFullPart ? kDoorStateOpen : part < kDoorFullPart - 0.05f ? kDoorStateAjar : stateNow;
            if (want != stateNow)
            {
                WriteDoorState(ent, r.brush, want);
                stateNow = want;
            }
        }
        {
            d.nowOk = true;
            d.nowCloses = r.closes;
            d.nowMaster = r.master;
            d.nowState = stateNow;
            d.nowRel = rel;
            d.nowRange = range;
            d.nowWidth = dm.width;
            // The player against the doorway (the door at shut).
            Vector cf{}, cr{}, cu{};
            QAngle::AngleVectors(QAngle(r.ang[0], r.closed[1] + dm.axisOff, r.ang[2]), &cf, &cr, &cu);
            const Vector toP = playerPos - r.origin;
            d.nowSide = toP.Dot(cf) - dm.slabMid;
            d.nowAlong = toP.Dot(cr) * -1.f;
            if (!d.evInit)
            {
                // Ajar where the map put it (spawnpos 3): not opened yet.
                constexpr int kSpawnAjar = 3;
                int spawn = 0;
                float ajarAng[3]{};
                const void* dmap = DataMapOf(ent);
                d.nowSpawnAjar = stateNow == kDoorStateAjar && ReadBytes(ent, FieldOf(dmap, "m_eSpawnPosition", kFieldInteger), &spawn, 4) && spawn == kSpawnAjar
                    && ReadBytes(ent, FieldOf(dmap, "m_angRotationAjar", kFieldVector), ajarAng, 12)
                    && (fabsf(WrapDeg(ajarAng[1] - r.ang[1])) < 1.f || fabsf(WrapDeg(ajarAng[1] - r.rel)) < 1.f);
            }
        }
        const bool isNear = (r.origin - playerPos).LengthSqr() < kNearHu * kNearHu;
        if (isNear && !idleState && !d.held && !d.notOfferedLogged && (r.origin - playerPos).LengthSqr() < 96.f * 96.f)
        {
            d.notOfferedLogged = true;   // once per door (fresh after a load)
            if (d.logs++ < kDoorLogs)
                Game::logMsg("Door %d: near, not offered to the hands (state %d, %.1f deg from shut, auto return %.1f%s)", index, r.state, r.rel,
                    r.autoReturn, r.locked ? ", locked" : "");
        }
        if ((idleState || d.held) && isNear)
        {
            ValveInfo vi;
            vi.index = index;
            vi.door = true;
            vi.lever = true;
            vi.model = kDoorTuneBase + d.model;
            vi.origin = r.origin;
            vi.axis = Vector(0.f, 0.f, 1.f);
            vi.axisDeg = r.closed[1] + rel;
            vi.pos = hi > lo ? (rel - lo) / (hi - lo) : 0.f;
            vi.radius = dm.width;
            DoorFrame(dm, QAngle(r.ang[0], r.closed[1] + rel, r.ang[2]), vi.hF, vi.hR, vi.hU);   // the door frame
            vi.handleDeg = d.handleDeg;
            vi.doorRel = rel;
            vi.doorLo = lo;   // locked: lo = hi = now (the client's prediction does not swing it either)
            vi.doorHi = hi;
            vi.doorPitch = r.ang[0];
            vi.doorRoll = r.ang[2];
            vi.doorStuck = d.held && d.stuck;
            infos.push_back(vi);
        }
    }

    for (size_t i = 0; i < s_fakeDoors.size(); ++i)
    {
        const FakeDoor& d = s_fakeDoors[i];
        if ((d.hinge - playerPos).LengthSqr() >= kNearHu * kNearHu)
            continue;
        const int index = kFakeDoorIndex + static_cast<int>(i);
        static int s_rattled[2] = {};
        for (int h = 0; h < 2; ++h)
        {
            if (held[h] == index && s_rattled[h] != index)
            {
                static int s_fakeLogs = 0;
                // Loaded with the map as that door's own; else a surface sound, which always is.
                void* lock = d.lock ? m_Game->ServerEntityByIndex(d.lock) : nullptr;
                const std::string sound = lock ? LockedSoundOf(lock) : std::string();
                if (sound.empty() || !(d.likeIt ? DoorSound(player, "scenery", false, sound.c_str()) : DoorSound(lock, "m_ls.sLockedSound")))
                    DoorSound(player, "scenery", false, "SolidMetal.ImpactSoft");
                buzz = index;
                if (s_fakeLogs++ < 20)
                    Game::logMsg("Door scenery %d: held at (%.0f,%.0f,%.0f), rattles (locked door %d%s)", static_cast<int>(i), d.hinge.x, d.hinge.y, d.hinge.z,
                        d.lock, d.likeIt ? ", another one's" : "");
            }
            if (held[h] == index || s_rattled[h] == index)
                s_rattled[h] = held[h] == index ? index : 0;
        }
        const DoorModel& dm = DoorModelRow(d.model);
        ValveInfo vi;
        vi.index = index;
        vi.door = vi.lever = vi.locked = true;
        vi.model = kDoorTuneBase + d.model;
        vi.origin = d.hinge;
        vi.axis = Vector(0.f, 0.f, 1.f);
        vi.radius = dm.width;
        vi.axisDeg = d.yaw;
        DoorFrame(dm, QAngle(0.f, d.yaw, 0.f), vi.hF, vi.hR, vi.hU);
        vi.doorStuck = held[0] == index || held[1] == index;
        infos.push_back(vi);
    }

    if (s_trap.prop)
    {
        TrapDoor& t = s_trap;
        void* prop = m_Game->ServerEntityByIndex(t.prop);
        HandCtl c;
        c.index = t.button;
        c.prop = t.prop;
        c.model = kTrapCtl;
        const HandCtlRead b = ReadHandCtl(m_Game, c);   // the button: killed a second after the press
        int seq = 0;
        float cycle = 0.f, rate = 0.f;
        Vector o{}, f{}, r{}, u{};
        const char* over = prop != t.ent || HandCtlModelOf(prop, kTrapCtl) != kTrapCtl ? "gone (a load)"
            : !bmvr::DoorsByHand() || !bmvr::ButtonsByHand() ? "doors or buttons not by hand"
            : !ReadPropClip(prop, seq, cycle, rate) || !bmvr::ladders::ServerWorldPose(m_Game, prop, o, f, r, u) ? "not read"
            : seq != 0 && (seq != kCtlSeq || cycle >= kTrapBlastCycle) ? "the blast"
            : !t.fired && (seq != 0 || !b.ok || !b.atStart) ? "set off without the hand"
            : t.fired && seq == 0 && now - t.firedMs > 3000 ? "the button did nothing" : nullptr;
        if (over)
        {
            Game::logMsg("Trapped door: the map's again: %s (at %.1f deg, clip %d at %.3f)", over, t.rel, seq, cycle);
            UnpublishDoor(kTrapDoorIndex);
            t = TrapDoor{};
        }
        else
        {
            const DoorModel& dm = DoorModelRow(kTrapDoorModel);
            const HeldDoorIn& in = doorIn[doorIn[1].index == kTrapDoorIndex ? 1 : 0];
            const bool nowHeld = held[0] == kTrapDoorIndex || held[1] == kTrapDoorIndex;
            const bool handOn = nowHeld && in.index == kTrapDoorIndex;
            const Vector hinge = o + f * kTrapHinge[0] - r * kTrapHinge[1] + u * kTrapHinge[2];
            const float closedYaw = atan2f(f.y, f.x) * 57.2958f;
            if (nowHeld != t.held)
            {
                t.held = nowHeld;
                if (!nowHeld)
                    for (int h = 0; h < 2; ++h)
                        if (throwIndex[h] == kTrapDoorIndex && fabsf(throwVel[h]) > fabsf(t.vel))
                            t.vel = std::clamp(throwVel[h], -bmvr::g_DoorMaxSpeed, bmvr::g_DoorMaxSpeed);
                if (s_logs++ < 60)
                    Game::logMsg(nowHeld ? "Door grab: trapped door at %.1f deg from shut, handle at %.0f" : "Door let go: trapped door at %.1f deg from shut, handle at %.0f, swings on at %.0f deg/s",
                        t.rel, t.press, t.vel);
            }
            t.press = handOn ? std::clamp(in.handleDeg, 0.f, dm.handleMax()) : nowHeld ? t.press : std::max(0.f, t.press - 400.f * dt);
            if (!t.fired && handOn && t.press >= kTrapFire * dm.handleMax())
            {
                t.fired = true;
                t.firedMs = now;
                buzz = kTrapDoorIndex;
                Game::logMsg("Trapped door: handle down (%.0f deg): button %d used, the countdown runs", t.press, t.button);
                SendUse(m_Game->ServerEntityByIndex(t.button), player);
            }
            const float lo = t.fired ? kTrapOpenDeg : 0.f, was = t.rel;
            bool coasts = false;
            if (t.fired && handOn)
            {
                t.rel = std::clamp(in.rel, lo, 0.f);
                t.vel = dt > 0.f ? std::clamp(0.5f * t.vel + 0.5f * (t.rel - was) / dt, -bmvr::g_DoorMaxSpeed, bmvr::g_DoorMaxSpeed) : 0.f;
            }
            else if (t.fired && !nowHeld)
            {
                // As the other doors: pushed or bumped by an open hand or the gun, else it swings on and slows down.
                if (hitIndex == kTrapDoorIndex && fabsf(hitVel) > fabsf(t.vel))
                    t.vel = std::clamp(hitVel, -bmvr::g_DoorMaxSpeed, bmvr::g_DoorMaxSpeed);
                const float most = std::max(1.f, bmvr::g_DoorMaxSpeed * dt);
                if (pushIndex == kTrapDoorIndex && pushDeg != 0.f && !(t.vel * pushDeg > 0.f && fabsf(t.vel * dt) > fabsf(pushDeg)))
                {
                    t.rel += std::clamp(pushDeg, -most, most);
                    t.vel = dt > 0.f ? std::clamp(0.5f * t.vel + 0.5f * (t.rel - was) / dt, -bmvr::g_DoorMaxSpeed, bmvr::g_DoorMaxSpeed) : 0.f;
                }
                else
                {
                    t.rel += t.vel * dt;
                    coasts = t.vel != 0.f;
                    const float v = t.vel * expf(-bmvr::g_DoorFriction * dt), drag = bmvr::g_DoorDrag * dt;
                    t.vel = fabsf(v) <= drag ? 0.f : v - (v > 0.f ? drag : -drag);
                }
                // Bumped by a body walking into it, it swings open. Nobody gets in: the map has an always solid brush right
                // behind the closed leaf (g_garage_ambush_blocker), so the body stops at it and cannot push on.
                const float yaw = (closedYaw + t.rel + 90.f) * 0.0174533f;
                const Vector step = playerPos - t.bodyWas;
                if (sinf(yaw) * step.x - cosf(yaw) * step.y > 0.02f && step.LengthSqr() < 400.f && t.vel > -kTrapBumpSpeed
                    && DoorHitsBody(hinge, closedYaw + t.rel + 90.f, dm.width, playerPos, kTrapBodyHalf))
                    t.vel = -kTrapBumpSpeed;
            }
            t.bodyWas = playerPos;
            if (t.rel <= lo || t.rel >= 0.f)
            {
                t.rel = std::clamp(t.rel, lo, 0.f);
                if (!nowHeld && t.vel * (t.rel - 0.5f * lo) >= 0.f)   // into the stop, not away from it
                    t.vel = 0.f;
            }
            DoorPub pub;
            pub.index = kTrapDoorIndex;
            pub.bones = t.prop;
            pub.hinge = hinge;
            pub.closedYaw = closedYaw;
            pub.rel = t.rel;
            pub.vel = coasts ? t.vel : 0.f;
            pub.lo = lo;
            pub.t = DoorClockS();
            pub.held = nowHeld;
            pub.handleDeg = t.press;
            PublishDoor(pub);
            if ((hinge - playerPos).LengthSqr() < kNearHu * kNearHu)
            {
                ValveInfo vi;
                vi.index = kTrapDoorIndex;
                vi.door = vi.lever = true;
                vi.model = kDoorTuneBase + kTrapDoorModel;
                vi.origin = hinge;
                vi.axis = Vector(0.f, 0.f, 1.f);
                vi.axisDeg = closedYaw + t.rel;
                vi.pos = t.rel / kTrapOpenDeg;
                vi.radius = dm.width;
                DoorFrame(dm, QAngle(0.f, closedYaw + t.rel, 0.f), vi.hF, vi.hR, vi.hU);
                vi.handleDeg = t.press;
                vi.doorRel = t.rel;
                vi.doorLo = lo;
                infos.push_back(vi);
            }
        }
    }

    DoorOutputs(m_Game, s_doors, player);

    // Driven wheels gone (map change, removed) or idle again.
    for (size_t i = 0; i < s_driven.size();)
    {
        bool listed = false;
        for (int index : s_valves)
            listed |= index == s_driven[i].index;
        if (!s_driven[i].index || !listed)
            s_driven.erase(s_driven.begin() + static_cast<ptrdiff_t>(i));
        else
            ++i;
    }
    std::lock_guard<std::mutex> lock(g_Shared.lock);
    g_Shared.infos.swap(infos);
    if (buzz)
        g_Shared.buzz = buzz;
}

// Fake runtime only (headless scenarios, from VR/cmd.txt): bmvr_door <x y z> <deg> swings the prop_door_rotating with
// that origin to deg off shut the way a hand does, at the door's top speed; "door test: ..." when it is there.
bool VR::HandleDoorCommand(const char* cmd)
{
    static const char kDoor[] = "bmvr_door ";
    if (!cmd || std::strncmp(cmd, kDoor, sizeof(kDoor) - 1) != 0)
        return false;
    DoorTest t;
    if (std::sscanf(cmd + sizeof(kDoor) - 1, "%f %f %f %f", &t.at.x, &t.at.y, &t.at.z, &t.rel) != 4)
    {
        Game::logMsg("door test: needs x y z deg: '%s'", cmd);
        return true;
    }
    t.active = true;
    s_doorTest = t;
    return true;
}

namespace
{
    // A trigger at its handle grabs it. Not where the row is on Both (Use works it there), nor a mounted gun (it fires).
    bool TriggerGrabs(const ValveInfo& v)
    {
        return !v.gun && (v.door ? bmvr::g_DoorsBy : v.lever ? bmvr::g_LeversBy : bmvr::g_ValvesBy) < 0.5f;
    }
}

// ---------------------------------------------------------------------------
// Client tick (CreateMove).
void VR::PhysicalValveStep()
{
    static bool s_prevGrip[2] = {}, s_prevTrigger[2] = {};
    static bool s_autoHolstered = false;
    static ULONGLONG s_freeSince = 0;
    static int s_logs = 0;
    auto releaseAll = [&]() {
        m_ValvePin[0].valid = m_ValvePin[1].valid = false;
        m_ValveTouch[0].store(false, std::memory_order_release);
        m_ValveTouch[1].store(false, std::memory_order_release);
        m_HandleTrigger[0].store(false, std::memory_order_release);
        m_HandleTrigger[1].store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        g_Shared.held[0] = g_Shared.held[1] = 0;
        g_Shared.pendingIndex = 0;
        g_Shared.pendingDeg = 0.f;
        g_Shared.door[0] = g_Shared.door[1] = HeldDoorIn{};
        g_Shared.leverIndex[0] = g_Shared.leverIndex[1] = 0;
        g_Shared.hitIndex = 0;
        g_Shared.hitVel = 0.f;
        g_Shared.bumpIndex = 0;
        g_Shared.pushIndex = 0;
        g_Shared.pushDeg = 0.f;
        g_Shared.barIndex = 0;
        g_Shared.barPress = 0.f;
        g_Shared.barKick = 0.f;
        g_Shared.throwIndex[0] = g_Shared.throwIndex[1] = 0;
        g_Shared.throwVel[0] = g_Shared.throwVel[1] = 0.f;
        TramLever::Release(0);
        TramLever::Release(1);
        m_GunPins.store(0, std::memory_order_release);
        const Vector* none[2] = {};
        const int noBar[2] = { -1, -1 };
        const bool notNew[2] = {};
        PushCart::Hands(none, noBar, notNew);
    };
    if (!m_Game)
    {
        if (m_ValvePin[0].valid || m_ValvePin[1].valid || m_ValveTouch[0].load() || m_ValveTouch[1].load())
            releaseAll();
        s_prevGrip[0] = s_prevGrip[1] = s_prevTrigger[0] = s_prevTrigger[1] = false;
        return;
    }
    std::vector<ValveInfo> infos;
    int buzz = 0;
    {
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        infos = g_Shared.infos;
        buzz = g_Shared.buzz;
        g_Shared.buzz = 0;
    }
    const bool tramTaken = TramLever::TakenOver();
    if (TramLever::Pose t; bmvr::LeversByHand() && bmvr::g_PhysicalTramLever && TramLever::Now(m_Game, t))
    {
        ValveInfo vi;
        vi.index = t.index;
        vi.tram = vi.lever = true;
        vi.model = t.yellow ? kYellowTramTuneIndex : kTramTuneIndex;
        vi.origin = t.pivot;
        vi.axis = t.axis;
        vi.grip = t.grip;
        vi.bar = t.bar;
        vi.hF = t.hF;
        vi.hR = t.hR;
        vi.hU = t.hU;
        vi.radius = (t.grip - t.pivot).Length();
        vi.locked = t.stuck;
        infos.push_back(vi);
    }
    MountedGun::Pose gunPose;
    if (MountedGun::Now(gunPose))
    {
        ValveInfo vi;
        vi.index = gunPose.index;
        vi.gun = vi.lever = true;
        vi.model = kGunTuneIndex;
        vi.origin = gunPose.pivot;
        vi.axis = CrossProduct(gunPose.up, gunPose.back);
        vi.grip = gunPose.pivot + gunPose.back * 25.f;
        vi.bar = gunPose.up;
        vi.hF = gunPose.back;
        vi.hR = vi.axis;
        vi.hU = gunPose.up;
        vi.radius = 25.f;
        infos.push_back(vi);
    }
    PushCart::Pose cartPose;
    if (PushCart::Now(cartPose))
    {
        ValveInfo vi;
        vi.index = cartPose.index;
        vi.cart = vi.lever = true;
        vi.model = kYellowTramTuneIndex;   // the same kind of round bar, held the same way
        vi.origin = cartPose.origin;
        vi.axis = Vector(0.f, 0.f, 1.f);
        vi.grip = (cartPose.handle[0] + cartPose.handle[1]) * 0.5f;
        vi.bar = cartPose.left;
        vi.hF = cartPose.ahead;
        vi.hR = cartPose.left * -1.f;
        vi.hU = vi.axis;
        vi.radius = 48.f;
        infos.push_back(vi);
    }
    bool cartTaken[2] = {};

    const Vector body = BodyOrigin();
    // Which side of a wheel the player is on goes by the eyes: the body
    // origin is at the feet, below the disc of a wheel lying flat at waist
    // height (bm_c1a4c oxygen / fuel).
    const Vector eye = GetViewOrigin(body);
    bool valid[2]{};
    Vector world[2]{};
    QAngle ctrlAng[2]{};   // world angles (as the push buttons use them): a knob's twist
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        valid[0] = m_LeftControllerTrackingValid;
        valid[1] = m_PhysicalRightTrackingValid;
        if (valid[0])
            world[0] = ControllerTrackingToWorld(body, m_LeftControllerPosAbs);
        if (valid[1])
            world[1] = ControllerTrackingToWorld(body, m_PhysicalRightPosAbs);
        ctrlAng[0] = m_LeftControllerAngAbs;
        ctrlAng[1] = m_PhysicalRightAngAbs;
    }
    // Knob: controller axis `ref` (0 up, 1 right, 2 forward) in the knob's
    // plane (unit); its length there before normalising in `len`.
    auto twistAxis = [&](int h, const Vector& axis, int ref, float& len) {
        Vector f{}, r{}, u{};
        QAngle::AngleVectors(ctrlAng[h], &f, &r, &u);
        Vector d = ref == 0 ? u : ref == 1 ? r : f;
        d -= axis * d.Dot(axis);
        len = VectorNormalize(d);
        return d;
    };
    // Knob: the controller axis most square to the knob's axis (its roll is the turn).
    auto twistPick = [&](int h, const Vector& axis, ValvePin& pin) {
        float best = -1.f;
        for (int k = 0; k < 3; ++k)
        {
            float len = 0.f;
            const Vector d = twistAxis(h, axis, k, len);
            if (len > best)
            {
                best = len;
                pin.twistRef = k;
                pin.twistPrev = d;
            }
        }
    };
    auto findInfo = [&](int index) -> const ValveInfo* {
        for (const ValveInfo& v : infos)
            if (v.index == index)
                return &v;
        return nullptr;
    };
    auto role = [](int h) {
        return h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand;
    };
    // In-plane direction from the wheel's centre to p (unit), and the radius.
    auto planeDir = [](const ValveInfo& v, const Vector& p, float& radius, float& along) {
        Vector d = p - v.origin;
        along = d.Dot(v.axis);
        d -= v.axis * along;
        radius = VectorNormalize(d);
        return d;
    };

    // Hand at a wheel: within its disc (rim radius + a little, the wheel's
    // thickness + a little). The client does not collide these brushes
    // (a trace from the hand to the hub hit the world behind), so this goes
    // by the server's bounds.
    // Door: the handle on face `side` now (rose, grip, bar, face normal).
    auto doorHandle = [](const ValveInfo& v, int side) {
        const DoorModel& dm = DoorModelRow(v.model - kDoorTuneBase);
        return DoorHandleAt(v.origin, v.hF, v.hR, v.hU, dm, side, v.handleDeg);
    };
    // Door: the face whose handle is nearer the hand, and how far.
    auto doorNearSide = [&](const ValveInfo& v, const Vector& hand, float& dist) {
        const DoorModel& dm = DoorModelRow(v.model - kDoorTuneBase);
        // A push bar is pressed, not gripped: only a fixed grip on its other face (BS pull handle) is.
        const bool bare = dm.pushBar || dm.fixedSides;
        bool g0 = !bare || dm.fixedGrip(0), g1 = !bare || dm.fixedGrip(1);
        // Shut, the player only reaches the grip on their own side. A hand pushed through a thin locker door was nearer the
        // one inside, and the glove went in there (user 2026-12-25, the lockers beside Gordon's).
        if (dm.fixedSides && g0 && g1 && fabsf(v.doorRel) < 10.f)
        {
            g0 = (GetViewOrigin(BodyOrigin()) - v.origin).Dot(v.hF) < dm.slabMid;
            g1 = !g0;
        }
        else if (dm.pushBar && fabsf(v.doorRel) < 10.f && (g0 || g1)
            && ((GetViewOrigin(BodyOrigin()) - v.origin).Dot(v.hF) < dm.slabMid) != g0)
            g0 = g1 = false;   // the grip is on the other side of a shut door
        if (!g0 && !g1)
        {
            dist = 1e9f;
            return 0;
        }
        const float d0 = g0 ? (hand - doorHandle(v, 0).grip).Length() : 1e9f, d1 = g1 ? (hand - doorHandle(v, 1).grip).Length() : 1e9f;
        dist = std::min(d0, d1);
        return d0 <= d1 ? 0 : 1;
    };
    // Mounted gun: the handle nearest the hand that the other hand is not on
    // (-1 = taken where the hand is), and how far; big when out of reach.
    auto gunNear = [&](int h, int& handle, Vector& local) {
        const ValvePin& other = m_ValvePin[1 - h];
        return gunPose.Reach(world[h], other.valid && other.gun ? other.gunHandle : -1, handle, local);
    };
    auto cartNear = [&](int h, int& bar) {
        const ValvePin& other = m_ValvePin[1 - h];
        return cartPose.Reach(world[h], other.valid && other.cart ? other.cartBar : -1, bar);
    };
    // How far a hand is from a lever's handle: its grip point; a Xen stick is
    // held anywhere on its red handle (along: where, from the grip point).
    auto leverDist = [](const ValveInfo& v, const Vector& hand, float& along) {
        along = v.xen ? std::clamp((hand - v.grip).Dot(v.bar), -kXenGripDown * v.radius, kStickGripIn) : 0.f;
        return (hand - (v.grip + v.bar * along)).Length();
    };
    auto touching = [&](const ValveInfo& v, const Vector& hand) {
        if (v.door)
        {
            float dist = 0.f;
            doorNearSide(v, hand, dist);
            return dist < kDoorGrabHu;
        }
        // Lever: a small zone round the handle's grip point (a Xen stick: its red handle) only.
        if (v.xen && !bmvr::g_XenLeverGrab)
            return false;
        if (v.lever && !v.tram)
        {
            float at = 0.f;
            return leverDist(v, hand, at) < kLeverGrabHu;
        }
        float radius = 0.f, along = 0.f;
        planeDir(v, hand, radius, along);
        // Knob: anywhere on it (the wrist turns it, not the hand round the hub).
        if (v.knob)
            return radius < v.radius + 3.f && fabsf(along) < v.depth + 5.f;
        // Not at the hub: no leverage there (and its direction is noisy).
        return v.radius > 2.f && radius > std::max(3.f, 0.35f * v.radius) && radius < v.radius + 4.f
            && fabsf(along) < v.depth + 5.f;
    };

    // Glove axis at the held point: along the rim (wheel), the handle bar =
    // the pivot axis (lever), the stick itself (stick lever), both from the
    // handle's model. Its
    // sign only follows the wheel's turn: WrapGloveOnRung picks the way
    // round from the hand's knuckle line. (A "thumb toward the body" sign
    // flipped twice per turn where the rim point passes nearest/farthest
    // from the player, and the fist snapped upside down whenever the
    // knuckles were near square to the rim; tester video 2026-12-07. Set at
    // the grab too: a placeholder there made the glove pick its side
    // against the wrong axis.)
    auto rimDir = [](const ValveInfo& v, const Vector& rim) {
        Vector radial = rim - v.origin;
        radial -= v.axis * radial.Dot(v.axis);
        VectorNormalize(radial);
        if (v.knob && v.bar.LengthSqr() > 0.25f)
            return v.bar;   // knob: along its ridge (thumb one side, fingers the other)
        return v.lever ? v.bar : CrossProduct(v.axis, radial);
    };

    // Gun hand: as on ladders (LadderGunHand): 0 = holstered for the turn
    // and drawn again after, 1 = only an empty hand grabs, 2 = holstered.
    const int gunHand = bmvr::g_LeftHanded ? 0 : 1;
    const bool gunOut = GunInHand();
    const int gunHandMode = static_cast<int>(bmvr::g_LadderGunHand + 0.5f);

    // Held doors: where the hand had the door over the last ticks (the speed it is let go with).
    struct Swing { float rel; double t; };
    static Swing s_swing[2][16];
    static unsigned s_swingN[2] = {};
    static int s_throwDoor[2] = {};
    static float s_throwVel[2] = {};
    static double s_throwT[2] = {};
    // The door each hand last let go of, until that hand has been clear of it once: the face it held the
    // handle on (as s_pushSide), and when. logged = where the hand was at the first step after is logged.
    struct LetGo { int door = 0; int side = 0; double t = 0.0; bool logged = false; };
    static LetGo s_letGo[2];
    int throwIndex[2] = {};
    float throwVel[2] = {};
    double stepT = 0.0;
    {
        LARGE_INTEGER q{}, fq{};
        QueryPerformanceCounter(&q);
        QueryPerformanceFrequency(&fq);
        stepT = double(q.QuadPart) / double(fq.QuadPart);
    }

    float turn[2] = { 0.f, 0.f };
    for (int h = 0; h < 2; ++h)
    {
        ValvePin& pin = m_ValvePin[h];
        const bool grip = m_LadderGrip[h].load(std::memory_order_acquire) && valid[h];
        // The trigger holds a handle as well (user 2026-12-26, as in Half-Life: Alyx).
        const bool trigger = m_HandTrigger[h].load(std::memory_order_acquire) && valid[h]
            && GetTickCount64() - m_HandTriggerMs.load(std::memory_order_relaxed) < 250;
        const bool ladder = m_LadderPin[h].valid && bmvr::LaddersByHand();
        const bool blocked = !pin.valid && gunOut
            && ((h == gunHand && gunHandMode == 1) || (h != gunHand && m_SupportNearGun.load(std::memory_order_acquire)));
        // Holding: follow the hand round the axis.
        if (pin.valid)
        {
            const ValveInfo* v = findInfo(pin.index);
            if (pin.gun)
            {
                if (m_OnGun)
                {
                    pin.gunMounted = true;
                    pin.gunOffMs = 0;
                }
                else if (!pin.gunOffMs)
                    pin.gunOffMs = GetTickCount64();
            }
            const char* why = !grip && !(trigger && v && TriggerGrabs(*v)) ? "grip released"
                : pin.gun && pin.gunMounted && pin.gunOffMs && GetTickCount64() - pin.gunOffMs > 300 ? "the game took the player off the gun" : !v ? "valve gone" : v->tram && tramTaken ? "the tram set its own speed" : nullptr;
            if (!why)
            {
                // Rim point turned with the wheel; the controller is drawn
                // LadderHandBack in front of it (the player's side), as on rungs.
                pin.rim = v->origin + RotateAbout(pin.offset, v->axis, WrapDeg(v->axisDeg - pin.grabDeg));
                pin.hub = v->origin;
                if (v->door)
                {
                    // Door (client prediction): the hand swings the door here,
                    // by the server's rule (DoorHeldStep), and the server is
                    // sent the result. The glove and the drawn door follow it
                    // (and the hand's turn since, per frame: HeldDoorNow), not
                    // the server's door a tick or two late (user 2026-12-18:
                    // jittery, as levers were). The press = the hand's turn
                    // about the handle's rose since the grab.
                    const float handYaw = DoorHandYaw(world[h], v->origin);
                    const ValvePin& other = m_ValvePin[1 - h];
                    pin.doorLo = v->doorLo;
                    pin.doorHi = v->doorHi;
                    pin.doorStuck = v->doorStuck;
                    if (pin.doorStuck)
                    {
                        pin.doorRel = v->doorRel;
                        pin.doorHandle = v->handleDeg;
                    }
                    else
                    {
                        Vector f{}, r{}, u{};
                        const DoorModel& dm = DoorModelRow(v->model - kDoorTuneBase);
                        DoorFrame(dm, QAngle(pin.doorPitch, pin.doorClosedYaw + pin.doorRel, pin.doorRoll), f, r, u);
                        const DoorHandle dh = DoorHandleAt(v->origin, f, r, u, dm, pin.doorSide, pin.doorHandle);
                        pin.doorHandle = dm.fixedGrip(pin.doorSide) ? dm.handleMax()
                            : std::clamp(DoorHandAngle(world[h], dh.rose, r, u) - pin.doorHandOff, 0.f, dm.handleMax());
                        // Both hands on it: the first hand swings it, the other follows.
                        const bool shared = other.valid && other.door && other.index == pin.index;
                        if (h == 1 && shared)
                        {
                            pin.doorRel = other.doorRel;
                            pin.doorLatchFree = other.doorLatchFree;   // kept when the first hand lets go
                        }
                        else
                        {
                            pin.doorLatchFree = dm.latchFree(pin.doorLatchFree || (shared && other.doorLatchFree),
                                std::max(pin.doorHandle, shared ? other.doorHandle : 0.f));
                            pin.doorRel = DoorHeldStep(pin.doorRel, WrapDeg(handYaw - pin.doorHandYaw), pin.doorLatchFree, pin.doorLo, pin.doorHi);
                        }
                        // The server's door far off ours (something else moved it): take its.
                        static int s_syncLogs = 0;
                        if (fabsf(pin.doorRel - v->doorRel) > 45.f)
                        {
                            if (s_syncLogs++ < 10)
                                Game::logMsg("Door %d: hand's swing %.1f deg, server's door %.1f: back to the server's", pin.index, pin.doorRel, v->doorRel);
                            pin.doorRel = v->doorRel;
                            s_swingN[h] = 0;   // a jump, not the hand's speed
                        }
                    }
                    pin.doorHandYaw = handYaw;
                    s_swing[h][s_swingN[h]++ % 16] = { pin.doorRel, stepT };
                    Vector f{}, r{}, u{};
                    const DoorModel& dm = DoorModelRow(v->model - kDoorTuneBase);
                    DoorFrame(dm, QAngle(pin.doorPitch, pin.doorClosedYaw + pin.doorRel, pin.doorRoll), f, r, u);
                    const DoorHandle dh = DoorHandleAt(v->origin, f, r, u, dm, pin.doorSide, pin.doorHandle);
                    pin.rim = dh.grip;
                    pin.leverOut = dh.out;
                    pin.leverBar = dh.bar;
                }
                else if (v->tram)
                {
                    // Drawn (glove and lever) from the tram of each frame: HeldDoorForDraw.
                    pin.rim = v->grip;
                    pin.pivot = v->origin;
                    pin.leverOut = v->grip - v->origin;
                    VectorNormalize(pin.leverOut);
                    pin.leverBar = v->bar;
                }
                else if (v->gun)
                {
                    // Drawn from the gun of each frame, as the tram's lever.
                    pin.rim = gunPose.Point(pin.gunHandle, pin.gunLocal);
                    pin.pivot = v->origin;
                    pin.leverOut = gunPose.back;
                    pin.leverBar = gunPose.up;
                }
                else if (v->cart)
                {
                    // Drawn from the cart of each frame, as the tram's lever.
                    pin.rim = cartPose.handle[pin.cartBar == 1 ? 1 : 0];
                    pin.pivot = v->origin;
                    pin.leverOut = Vector(0.f, 0.f, 1.f);
                    pin.leverBar = h == 0 ? cartPose.left * -1.f : cartPose.left;
                }
                // (On a moving parent the game draws the pivot behind the server's place: not from here.)
                else if (pin.leverDraw && v->chain.ok && (v->chain.pivot - pin.chain.pivot).LengthSqr() < 0.05f * 0.05f)
                {
                    // Lever (client prediction, as doors): the hand turns the handle here, the
                    // server is sent the angle; handle and glove are drawn from it plus the
                    // hand's turn since, each frame (HeldLeverNow). From the server's pose the
                    // glove ran ahead of the handle, which the game draws ~0.1 s behind: a fast
                    // pull put the hand through it (user 2026-12-22).
                    pin.chain = v->chain;
                    SlideGrip(pin.chain, pin.leverAlong);
                    pin.leverAxis = v->axis;
                    pin.pivot = v->origin;
                    pin.leverLag = std::max(pin.leverLag, fabsf(pin.leverAng - v->chain.deg));
                    if (!v->chain.drive || fabsf(pin.leverAng - v->chain.deg) > 45.f)
                        pin.leverAng = v->chain.deg;   // not the hand's to move, or moved by something else
                    HeldDoorPose now;
                    if (HeldLeverNow(h, world[h], now))
                    {
                        pin.rim = now.grip;
                        pin.leverOut = now.out;
                        pin.leverBar = now.bar;
                        pin.leverLine = now.line;
                    }
                }
                else if (v->lever)
                {
                    pin.leverDraw = false;
                    // Lever: the handle prop's own grip point this tick (ReadLever,
                    // from its origin + angles), not the grab point turned about
                    // the door's pivot by us (user 2026-12-08: the hand seemed
                    // to turn about the wrong point). Log how far that copy was off.
                    static float s_driftMax = 0.f;
                    static int s_driftLogs = 0;
                    const float drift = (v->grip + v->bar * pin.leverAlong - pin.rim).Length();
                    pin.hF = v->hF;
                    pin.hR = v->hR;
                    pin.hU = v->hU;
                    if (drift > s_driftMax + 0.5f && s_driftLogs < 20)
                    {
                        ++s_driftLogs;
                        Game::logMsg("Lever: pivot %d turned grip point %.1f units off the handle's own (pos %.2f)", v->index, drift, v->pos);
                    }
                    s_driftMax = std::max(s_driftMax, drift);
                    pin.rim = v->grip + v->bar * pin.leverAlong;
                    // The handle frame from the handle prop's own axes (the grab-time
                    // arm / bar kept in its local coordinates), not turned about
                    // the door axis by us (user 2026-12-08: a breaker bar line
                    // tuned at the bottom was far off halfway; that turn's sign
                    // is not the prop's on every door axis). Log how far off.
                    auto fromLocal = [v](const float* l) { return v->hF * l[0] + v->hR * l[1] + v->hU * l[2]; };
                    const Vector turned = RotateAbout(pin.leverOut0, v->axis, WrapDeg(v->axisDeg - pin.grabDeg));
                    pin.leverOut = fromLocal(pin.leverOutLocal);
                    pin.leverBar = fromLocal(pin.leverBarLocal);
                    static int s_frameLogs = 0;
                    const float offDeg = acosf(std::clamp(turned.Dot(pin.leverOut), -1.f, 1.f)) * 57.2958f;
                    if (offDeg > 5.f && s_frameLogs < 10)
                    {
                        ++s_frameLogs;
                        Game::logMsg("Lever: pivot %d handle frame from its own angles, the turned one was %.0f deg off (pos %.2f)", v->index, offDeg, v->pos);
                    }
                }
                // (Levers: none; their axis runs along the handle bar.)
                const Vector front = (eye - v->origin).Dot(v->axis) >= 0.f ? v->axis : v->axis * -1.f;
                pin.world = v->lever ? pin.rim : pin.rim + front * bmvr::g_LadderHandBack;
                pin.front = front;
                const float off = v->tram ? TramLever::HandDist(h) : (world[h] - pin.world).Length();
                pin.maxOff = std::max(pin.maxOff, off);
                if (off > (v->gun || v->cart ? kGunReleaseHu : kReleaseHu))
                    why = "hand pulled off";
            }
            if (why)
            {
                pin.valid = false;
                if (pin.tram)
                {
                    TramLever::Release(h);
                    if (v && tramTaken)
                        Buzz(bmvr::haptics::Ev::ValveLocked, role(h));
                }
                // A door let go by its last hand: the fastest it was swung over the last 0.15 s (as the push bar's
                // strike), the way it was going at the end; held still that long, it stays put.
                const ValvePin& other = m_ValvePin[1 - h];
                if (pin.door)
                    s_letGo[h] = { pin.index, pin.doorSide == 0 ? 1 : -1, stepT, false };
                if (pin.door && !pin.doorStuck && !(other.valid && other.index == pin.index))
                {
                    const unsigned n = std::min(s_swingN[h], 16u);
                    auto at = [&](unsigned k) -> const Swing& { return s_swing[h][(s_swingN[h] - 1 - k) % 16]; };   // 0 = newest
                    unsigned last = 0;
                    while (last + 1 < n && stepT - at(last + 1).t <= 0.15)
                        ++last;
                    const float net = last ? at(0).rel - at(last).rel : 0.f;
                    float fastest = 0.f;
                    for (unsigned k = 0; k < last; ++k)
                    {
                        // Over 20 ms or more: one tick's tracking noise is not a throw.
                        unsigned j = k + 1;
                        while (j < last && at(k).t - at(j).t < 0.02)
                            ++j;
                        const double span = at(k).t - at(j).t;
                        if (span < 0.01)
                            break;
                        const float v = (at(k).rel - at(j).rel) / static_cast<float>(span);
                        if (v * net > 0.f && fabsf(v) > fabsf(fastest))
                            fastest = v;
                    }
                    if (fabsf(fastest) > 10.f)
                    {
                        throwIndex[h] = pin.index;
                        throwVel[h] = fastest * bmvr::g_DoorThrow;
                        s_throwDoor[h] = pin.index;
                        s_throwVel[h] = throwVel[h];
                        s_throwT[h] = stepT;
                    }
                }
                if (s_logs++ < 60)
                    Game::logMsg("Valve: %s hand lets go of entity %d (%s; hand at most %.1f units off the rim point%s)",
                        h == 0 ? "left" : "right", pin.index, why, pin.maxOff,
                        pin.leverDraw ? (", drawn at the hand, the server at most " + std::to_string(static_cast<int>(pin.leverLag + 0.5f)) + " deg behind").c_str() : "");
            }
            else
            {
                if (buzz == pin.index)
                    Buzz(v->xen && !v->locked ? bmvr::haptics::Ev::LeverBump : bmvr::haptics::Ev::ValveLocked, role(h));   // locked: it does not give; or thrown (a Xen stick knocks as from a bump)
                if (pin.lever && !pin.door && !pin.gun)
                {
                    // One hand holds the bar in the middle; when the other takes hold too the first makes room,
                    // side by side, and goes back once alone (user 2026-12-23; every lever 2026-12-24).
                    const ValvePin& o = m_ValvePin[1 - h];
                    const float to = o.valid && o.index == pin.index ? pin.barSide : 0.f;
                    const float most = pin.barShiftT > 0.0 ? static_cast<float>(std::clamp(stepT - pin.barShiftT, 0.0, 0.1)) * 7.f : 0.f;
                    pin.barShift += std::clamp(to - pin.barShift, -most, most);
                    pin.barShiftT = stepT;
                }
                if (v->tram)
                {
                    // (Weaker than the clunk still playing: SendHaptic drops it.)
                    if (const float rub = TramLever::TakeRub(h); rub > 0.f)
                        Buzz(bmvr::haptics::Ev::TramRub, role(h), rub);
                    switch (TramLever::TakeFeel(h))
                    {
                    case TramLever::Feel::Notch:
                        Buzz(bmvr::haptics::Ev::TramNotch, role(h));
                        BuzzLater(140, bmvr::haptics::Ev::TramNotch, role(h), 0.4f, 0.5f);   // the handle settling
                        break;
                    case TramLever::Feel::Neutral:
                        Buzz(bmvr::haptics::Ev::TramStop, role(h));
                        BuzzLater(180, bmvr::haptics::Ev::TramNotch, role(h), 0.4f, 0.5f);
                        break;
                    case TramLever::Feel::Locked: Buzz(bmvr::haptics::Ev::ValveLocked, role(h)); break;
                    default: break;
                    }
                }
                float radius = 0.f, along = 0.f;
                const Vector cur = planeDir(*v, world[h], radius, along);
                if (v->slide)
                {
                    // Pushed straight: the hand's way along it since the grab, sent as steps (so clamping never
                    // loses the hand: it takes the handle back up only from where it is).
                    const float at = world[h].Dot(v->axis) - pin.slideFrom;
                    const float to = v->locked ? at : std::clamp(at, 0.f, v->travel);
                    turn[h] = to - pin.slideAt;
                    if (!v->locked && static_cast<int>(to / 1.5f) != static_cast<int>(pin.slideAt / 1.5f))
                        Buzz(bmvr::haptics::Ev::ValveTick, role(h));
                    pin.slideAt = to;
                }
                else if ((radius > 1.f || pin.knob) && !v->door && !v->tram && !v->gun && !v->cart)   // doors: their own swing above (sent absolute)
                {
                    if (pin.knob)
                    {
                        // Knob: the controller's roll about the knob's axis
                        // (user 2026-12-22: turned by a turn of the hand, not
                        // pressed). The axis read is re-picked when the hand
                        // tips it near the knob's axis (its turn gets noisy).
                        float len = 0.f;
                        const Vector now = twistAxis(h, v->axis, pin.twistRef, len);
                        if (len < 0.4f)
                            twistPick(h, v->axis, pin);
                        else
                        {
                            turn[h] = atan2f(v->axis.Dot(CrossProduct(pin.twistPrev, now)), pin.twistPrev.Dot(now)) * 57.2958f;
                            pin.twistPrev = now;
                            // Twist console: turned the wrong way first, the hand has to come back before it gives.
                            if (v->travel > 0.f && !v->locked)
                            {
                                const float from = pin.slideAt;
                                pin.slideAt += turn[h];
                                turn[h] = std::clamp(pin.slideAt, 0.f, v->travel) - std::clamp(from, 0.f, v->travel);
                            }
                        }
                    }
                    else
                    {
                    // Adapted from HL2VR (server/buttons.cpp, CMomentaryRotButton::HandMoveThink)
                    const float det = v->axis.Dot(CrossProduct(pin.prevDir, cur));
                    const float dot = pin.prevDir.Dot(cur);
                    turn[h] = atan2f(det, dot) * 180.f / 3.14159265f;
                    }
                    pin.prevDir = cur;
                    // Wheels: one grip turns only as far as a wrist and arm
                    // reach (ValveHandTurnDeg either way from the grab); past
                    // it the wheel stays and the glove with it, so more turns
                    // go hand over hand (user 2026-12-14: swinging one
                    // controller round spun multi-turn wheels). The hand's own
                    // angle runs on up to 45 deg past, so swinging back first
                    // comes back to the limit before the wheel follows.
                    const float lim = bmvr::g_ValveHandTurnDeg;
                    if (!v->lever && lim > 0.f)
                    {
                        const float before = std::clamp(pin.handDeg, -lim, lim);
                        pin.handDeg = std::clamp(pin.handDeg + turn[h], -lim - 45.f, lim + 45.f);
                        turn[h] = std::clamp(pin.handDeg, -lim, lim) - before;
                        const bool atLimit = fabsf(pin.handDeg) >= lim;
                        if (atLimit && !pin.atLimit)
                        {
                            Buzz(bmvr::haptics::Ev::ValveLimit, role(h));
                            if (s_logs++ < 60)
                                Game::logMsg("Valve: %s hand at its turn limit on entity %d (%.0f deg this grip)",
                                    h == 0 ? "left" : "right", pin.index, pin.handDeg > 0.f ? lim : -lim);
                        }
                        pin.atLimit = atLimit;
                    }
                }
                pin.tangent = pin.leverDraw ? pin.leverLine : rimDir(*v, pin.rim);
                pin.wheelAxis = v->lever ? Vector(0.f, 0.f, 0.f) : v->axis;
                // A light tick every 12 degrees of wheel turn.
                if (fabsf(WrapDeg(v->axisDeg - pin.hapticDeg)) >= 12.f)
                {
                    pin.hapticDeg = v->axisDeg;
                    Buzz(bmvr::haptics::Ev::ValveTick, role(h));
                }
            }
        }
        // Touch / grab.
        bool touch = false;
        const ValveInfo* at = nullptr;
        int gunHandle = -1, cartBar = -1;
        Vector gunLocal{};
        // A mounted gun takes a hand with a weapon out too (the game puts the
        // weapon away for it), but not one supporting it or a carried prop.
        const bool gunFree = m_OnGun || ((h == gunHand || !blocked || !TwoHandGripSqueezed()) && !HeavyProps::HeldIn(0).index && !HeavyProps::HeldIn(1).index);
        if (!pin.valid && valid[h] && !ladder && !HandHoldsProp(h == 0))
        {
            // The first in reach, but of doors the nearest handle: two locker latches sit 5 u apart (bm_c2a2b).
            float doorDist = 0.f;
            for (const ValveInfo& v : infos)
            {
                if ((v.gun ? !gunFree : blocked) || (at && !v.door))
                    continue;
                if (m_ValvePin[1 - h].valid && m_ValvePin[1 - h].index == v.index && OneHandOnly(v))
                    continue;
                if (!(v.gun ? gunNear(h, gunHandle, gunLocal) : v.cart ? cartNear(h, cartBar) : v.tram ? TramLever::HandDist(h) < kLeverGrabHu : touching(v, world[h])))
                    continue;
                float d = 0.f;
                if (v.door)
                {
                    // The free edges of a pair meet: each hand takes the leaf its fingers go round.
                    const int side = doorNearSide(v, world[h], d);
                    if (DoorModelRow(v.model - kDoorTuneBase).hold.section == FingerFit::kDoorEdge && !EdgeRound(v.hR * -1.f, v.hU, v.hF * (side == 0 ? -1.f : 1.f), h == 0))
                        d += kDoorGrabHu;
                }
                if (at && d >= doorDist)
                    continue;
                at = &v;
                touch = true;
                doorDist = d;
                if (!v.door)
                    break;
            }
        }
        if (!at && !pin.valid && grip && !s_prevGrip[h] && valid[h] && s_logs < 60)
        {
            // Grip with no wheel in reach: the nearest one, for the log.
            for (const ValveInfo& v : infos)
            {
                float radius = 0.f, along = 0.f;
                planeDir(v, world[h], radius, along);
                if (v.door)
                {
                    float d = 0.f;
                    const int side = doorNearSide(v, world[h], d);
                    const Vector g = doorHandle(v, side).grip;
                    if (d < 64.f)
                    {
                        ++s_logs;
                        Game::logMsg("Door: %s grip not at entity %d (%.1f from its handle at (%.1f,%.1f,%.1f), hand at (%.1f,%.1f,%.1f), grabs within %.0f%s%s)",
                            h == 0 ? "left" : "right", v.index, d, g.x, g.y, g.z, world[h].x, world[h].y, world[h].z, kDoorGrabHu,
                            ladder ? ", hand on a ladder" : "", blocked ? ", gun hand blocked" : "");
                    }
                }
                else if (v.lever)
                {
                    const float d = v.tram ? TramLever::HandDist(h) : leverDist(v, world[h], along);
                    if (d < (v.gun ? 24.f : 48.f))
                    {
                        ++s_logs;
                        Game::logMsg("Lever: %s grip not at entity %d (%.1f from the handle, grabs within %.0f%s%s)",
                            h == 0 ? "left" : "right", v.index, d, kLeverGrabHu,
                            ladder ? ", hand on a ladder" : "", blocked ? ", gun hand blocked" : "");
                    }
                }
                else if (radius < 96.f && fabsf(along) < 48.f)
                {
                    ++s_logs;
                    Game::logMsg("Valve: %s grip not at entity %d (radius %.1f of %.1f, %.1f off the plane of %.1f%s%s)",
                        h == 0 ? "left" : "right", v.index, radius, v.radius, along, v.depth,
                        ladder ? ", hand on a ladder" : "", blocked ? ", gun hand blocked" : "");
                }
            }
        }
        const bool takes = at && TriggerGrabs(*at);
        if (at && ((grip && !s_prevGrip[h]) || (takes && trigger && !s_prevTrigger[h])))
        {
            float radius = 0.f, along = 0.f;
            pin.prevDir = planeDir(*at, world[h], radius, along);
            pin.knob = at->knob && !at->lever && !at->door;
            if (pin.knob)
            {
                twistPick(h, at->axis, pin);
                radius = std::max(radius, 3.f);
            }
            pin.slideAt = at->pos * at->travel;
            if (at->slide)
            {
                pin.slideFrom = world[h].Dot(at->axis) - pin.slideAt;
                radius = std::max(radius, 3.f);
            }
            if (radius > 2.f)
            {
                pin.valid = true;
                pin.index = at->index;
                // Wheel: on the rim's centre line, in the wheel's plane (a
                // known wheel model's; else the bounds radius less the rim's
                // own half thickness). Lever: on the handle's grip point.
                const float rim = at->rimLine > 3.f ? at->rimLine : at->radius - 2.f > 3.f ? at->radius - 2.f : radius;
                pin.offset = at->lever ? at->grip - at->origin : pin.prevDir * rim;
                // Knob: held by the ridge across its face (user 2026-12-22: thumb one side,
                // fingers the other; not by the edge): on its centre line, half the knob's
                // depth out on the player's side.
                if (pin.knob)
                    pin.offset = ((eye - at->origin).Dot(at->axis) >= 0.f ? at->axis : at->axis * -1.f) * (0.5f * at->depth);
                pin.lever = at->lever;
                pin.leverDraw = false;
                pin.stick = at->stick;
                pin.model = at->model;
                pin.twist = pin.knob && at->travel > 0.f;
                pin.barSide = 1.f;
                if (at->lever && at->bar.LengthSqr() > 0.25f)
                {
                    // The other hand has it already: each to the side it is on (the arms never cross), else its own.
                    ValvePin& o = m_ValvePin[1 - h];
                    if (o.valid && o.index == at->index)
                    {
                        const float along = (world[h] - world[1 - h]).Dot(at->bar);
                        const Vector right = CrossProduct(at->grip - eye, Vector(0.f, 0.f, 1.f));
                        pin.barSide = fabsf(along) > 1.5f ? (along > 0.f ? 1.f : -1.f)
                            : (right.Dot(at->bar) >= 0.f) == (h == 1) ? 1.f : -1.f;
                        o.barSide = -pin.barSide;
                    }
                }
                pin.barShift = m_ValvePin[1 - h].valid && m_ValvePin[1 - h].index == at->index ? pin.barSide : 0.f;
                pin.barShiftT = 0.0;
                pin.rimLine = at->lever ? 0.f : at->rimLine;
                pin.rimOut = at->radius - at->rimLine;
                pin.rimHalf = at->depth;
                pin.pivot = at->origin;
                pin.door = at->door;
                pin.tram = at->tram;
                pin.gun = at->gun;
                pin.cart = at->cart;
                pin.cartBar = cartBar;
                cartTaken[h] = at->cart;
                if (at->cart)
                    pin.offset = cartPose.handle[cartBar] - at->origin;
                if (at->gun)
                {
                    pin.gunHandle = gunHandle;
                    pin.gunLocal = gunLocal;
                    pin.gunMounted = false;
                    pin.gunOffMs = 0;
                    pin.offset = gunPose.Point(gunHandle, gunLocal) - at->origin;
                }
                if (at->tram)
                    TramLever::Grab(h);
                if (at->door)
                {
                    float dist = 0.f;
                    pin.doorSide = doorNearSide(*at, world[h], dist);
                    const DoorHandle dh = doorHandle(*at, pin.doorSide);
                    pin.offset = dh.grip - at->origin;
                    pin.leverOut0 = pin.leverOut = dh.out;
                    pin.leverBar0 = pin.leverBar = dh.bar;
                    pin.doorHandOff = DoorHandAngle(world[h], dh.rose, at->hR, at->hU) - at->handleDeg;
                    pin.doorHandle = at->handleDeg;
                    pin.doorLatchFree = false;   // the first step takes it from the press / the other hand
                    pin.doorRel = at->doorRel;
                    s_swingN[h] = 0;
                    pin.doorHandYaw = DoorHandYaw(world[h], at->origin);
                    pin.doorClosedYaw = at->axisDeg - at->doorRel;
                    pin.doorLo = at->doorLo;
                    pin.doorHi = at->doorHi;
                    pin.doorPitch = at->doorPitch;
                    pin.doorRoll = at->doorRoll;
                    pin.doorStuck = at->doorStuck;
                    lever_tune::NoteHeld(at->model);
                }
                else if (at->lever)
                {
                    lever_tune::NoteHeld(at->model);
                    // lever_tune frame: the arm from the pivot axis out to the
                    // grip, and the bar from the handle's model (a stick's
                    // line runs along the arm: there the pivot axis, signed by
                    // the model's side axis).
                    Vector arm = pin.offset - at->axis * pin.offset.Dot(at->axis);
                    if (VectorNormalize(arm) < 0.5f)
                        arm = Vector(0.f, 0.f, 1.f);
                    const float side = at->hR.Dot(at->axis);
                    pin.leverOut0 = pin.leverOut = arm;
                    pin.hF = at->hF;
                    pin.hR = at->hR;
                    pin.hU = at->hU;
                    pin.leverBar0 = pin.leverBar = !at->stick ? at->bar : side > 0.f ? at->axis * -1.f : at->axis;
                    const Vector* hb[3] = { &at->hF, &at->hR, &at->hU };
                    for (int k = 0; k < 3; ++k)
                    {
                        pin.leverOutLocal[k] = pin.leverOut0.Dot(*hb[k]);
                        pin.leverBarLocal[k] = pin.leverBar0.Dot(*hb[k]);
                    }
                    pin.leverLine = at->bar;
                    pin.leverLag = 0.f;
                    leverDist(*at, world[h], pin.leverAlong);   // (a Xen stick's only)
                    pin.offset = pin.offset + at->bar * pin.leverAlong;
                    if (at->chain.ok)
                    {
                        // The chain must put the handle where the server has it.
                        const LeverPoseNow p = LeverPoseAt(at->chain, at->chain.deg);
                        const float off = (p.grip - at->grip).Length(), square = p.bar.Dot(at->bar);
                        pin.leverDraw = off < 2.f && square > 0.95f;
                        pin.chain = at->chain;
                        SlideGrip(pin.chain, pin.leverAlong);
                        pin.leverAng = at->chain.deg;
                        pin.leverAxis = at->axis;
                        // The other hand has it already: as that one holds it.
                        const ValvePin& o = m_ValvePin[1 - h];
                        if (o.valid && o.index == at->index && o.leverDraw)
                            pin.leverAng = o.leverAng;
                        static int s_chainLogs = 0;
                        if (s_chainLogs++ < 40)
                            Game::logMsg("Lever: entity %d handle %d %s (%.2f units, %.3f off the server's), angle %.1f of %.1f..%.1f%s", at->index, at->chain.child,
                                pin.leverDraw ? "drawn at the hand" : "NOT drawn at the hand: its pose does not match", off, 1.f - square,
                                at->chain.deg, at->chain.lo, at->chain.hi, at->chain.drive ? "" : ", does not move");
                    }
                }
                pin.grabDeg = at->axisDeg;
                pin.hapticDeg = at->axisDeg;
                pin.handDeg = pin.wheelDeg = 0.f;
                pin.atLimit = false;
                pin.maxOff = 0.f;
                pin.rim = at->origin + pin.offset;
                pin.hub = at->origin;
                pin.front = (eye - at->origin).Dot(at->axis) >= 0.f ? at->axis : at->axis * -1.f;
                // As while holding (above), from the first tick on: at the hand itself for that tick, the glove drawn from
                // it jumped past the handle for a frame (freezer lever, user 2026-12-24).
                pin.world = at->lever ? pin.rim : pin.rim + pin.front * bmvr::g_LadderHandBack;
                pin.tangent = rimDir(*at, pin.rim);
                pin.wheelAxis = at->lever ? Vector(0.f, 0.f, 0.f) : at->axis;
                Buzz(bmvr::haptics::Ev::ValveGrab, role(h));
                if (h == gunHand && gunOut && !at->gun)
                {
                    m_EmptyHands = true;
                    s_autoHolstered = gunHandMode == 0;
                    Game::logMsg("Valve grab: weapon holstered%s", gunHandMode == 0 ? "" : " (stays holstered)");
                }
                if (s_logs++ < 60)
                    Game::logMsg("%s: %s hand grabs entity %d (radius %.1f of %.1f, %.1f off the plane, pos %.3f%s%s) at (%.1f,%.1f,%.1f)",
                        at->lever ? "Lever" : "Valve", h == 0 ? "left" : "right", at->index, radius, at->radius, along, at->pos,
                        at->locked ? ", locked" : "", pin.knob ? ", knob: turned by the wrist" : "",
                        at->lever ? at->grip.x : at->origin.x, at->lever ? at->grip.y : at->origin.y, at->lever ? at->grip.z : at->origin.z);
            }
        }
        const bool atBar = g_JammedCrowbarAt[h].load(std::memory_order_acquire);
        m_ValveTouch[h].store(touch || pin.valid || atBar, std::memory_order_release);
        if (!pin.valid)
            m_HandleTrigger[h].store(takes || atBar, std::memory_order_release);
        else if (const ValveInfo* v = findInfo(pin.index))
            m_HandleTrigger[h].store(TriggerGrabs(*v), std::memory_order_release);
        s_prevGrip[h] = grip;
        s_prevTrigger[h] = trigger;
    }

    m_GunPins.store((m_ValvePin[0].valid && m_ValvePin[0].gun ? 1 : 0) | (m_ValvePin[1].valid && m_ValvePin[1].gun ? 2 : 0),
        std::memory_order_release);

    {
        const Vector* at[2] = {};
        int bar[2] = { -1, -1 };
        for (int h = 0; h < 2; ++h)
            if (m_ValvePin[h].valid && m_ValvePin[h].cart)
            {
                at[h] = &world[h];
                bar[h] = m_ValvePin[h].cartBar;
            }
        PushCart::Hands(at, bar, cartTaken);
    }

    // One turn per valve and tick; both hands on it = their average.
    int index = 0;
    float deg = 0.f;
    if (m_ValvePin[0].valid && m_ValvePin[1].valid && m_ValvePin[0].index == m_ValvePin[1].index)
    {
        index = m_ValvePin[0].index;
        deg = 0.5f * (turn[0] + turn[1]);
    }
    else
    {
        for (int h = 0; h < 2 && !index; ++h)
            if (m_ValvePin[h].valid && turn[h] != 0.f)
            {
                index = m_ValvePin[h].index;
                deg = turn[h];
            }
    }
    // Levers drawn at the hand: the angle this step (both hands on one = their average).
    {
        float add[2] = { 0.f, 0.f };
        for (int h = 0; h < 2; ++h)
        {
            const ValvePin& pin = m_ValvePin[h];
            const ValvePin& other = m_ValvePin[1 - h];
            const bool both = other.valid && other.leverDraw && other.index == pin.index;
            add[h] = both ? 0.5f * (turn[0] + turn[1]) : turn[h];
        }
        for (int h = 0; h < 2; ++h)
        {
            ValvePin& pin = m_ValvePin[h];
            if (pin.valid && pin.leverDraw && pin.chain.drive)
                pin.leverAng = std::clamp(pin.leverAng + add[h], pin.chain.lo, pin.chain.hi);
        }
    }
    // Both hands hold the wheel rigidly: it turns no further than the hand
    // nearest its limit allows (one hand at its limit stops the wheel).
    if (index && bmvr::g_ValveHandTurnDeg > 0.f)
    {
        const float lim = bmvr::g_ValveHandTurnDeg;
        for (int h = 0; h < 2; ++h)
        {
            ValvePin& pin = m_ValvePin[h];
            if (pin.valid && pin.index == index && !pin.lever)
                deg = std::clamp(pin.wheelDeg + deg, -lim, lim) - pin.wheelDeg;
        }
        for (int h = 0; h < 2; ++h)
        {
            ValvePin& pin = m_ValvePin[h];
            if (pin.valid && pin.index == index && !pin.lever)
                pin.wheelDeg += deg;
        }
    }
    // Doors off shut: a hand not holding anything, and the gun (grip,
    // middle, muzzle), push the door's face round its hinge, kept
    // g_DoorPushGapHu off the point (on the side it came from; a point
    // starting inside the slab pushes nothing), x the hand / gun strength row.
    // One door per tick.
    constexpr int kPushPoints = 5;
    static int s_pushDoor[kPushPoints] = {}, s_pushSide[kPushPoints] = {};
    Vector pts[kPushPoints]{};
    bool ptValid[kPushPoints]{};
    for (int h = 0; h < 2; ++h)
    {
        pts[h] = world[h];
        ptValid[h] = valid[h] && !m_ValvePin[h].valid;
    }
    {
        Vector go{}, gf{}, gr{}, gu{}, muzzle{};
        // Only a gun in the hand: put away it still has a pose at the controller. Pushing a door open with that
        // hand its muzzle was through the door, counted as behind it, and drew it shut again (user 2026-12-22).
        const bool crowbar = ViewmodelIsCrowbar();
        if (crowbar && FreeBarActive())
        {
            // In both hands or the off hand: its ends and middle, as the hands have it.
            std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
            const FreeBar& b = m_FreeBar;
            for (int k = 0; k < 3 && b.active && b.held[b.lead]; ++k)
            {
                pts[2 + k] = b.wantCentre + b.wantAxis * (12.25f * (k - 1));
                ptValid[2 + k] = true;
            }
        }
        else if (GunInHand() && !crowbar && GunFrameNow(go, gf, gr, gu) && TryGetVrMuzzleWorld(muzzle) && (muzzle - go).LengthSqr() < 60.f * 60.f)
        {
            // The gun as the controller holds it, not as drawn: the gun
            // collision stops (lowers) the drawn gun at the door's face, so
            // its points never got past the push gap and it pushed far
            // weaker than a hand (user 2026-12-18; the hands push from the
            // controller too). Undo the lowering: turn about the controller's
            // aim point, then the shift (GunLowerNow / GunLowerShift).
            Vector axis{}, pivot{}, shiftW{};
            float deg = 0.f;
            bool turned = false;
            {
                std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
                turned = GunLowerNow(axis, deg);
                pivot = ControllerTrackingToWorld(body, GunTrackPosRaw());
                shiftW = ControllerTrackingToWorld(body, GunTrackPos()) - pivot;
            }
            auto raw = [&](const Vector& p) {
                const Vector q = p - shiftW - pivot;
                return pivot + (turned && deg != 0.f ? RotateAbout(q, axis, -deg) : q);
            };
            go = raw(go);
            muzzle = raw(muzzle);
            for (int k = 0; k < 3; ++k)
            {
                pts[2 + k] = go + (muzzle - go) * (0.5f * k);
                ptValid[2 + k] = true;
            }
        }
        // The crowbar's "muzzle" is not on the bar, so it pushed no door (user 2026-12-24): its fist, the bar's middle and its tip,
        // as the controller holds them (UpdateCrowbarWallBlock).
        else if (GunInHand() && crowbar)
        {
            std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
            if (m_DrawnCrowbarMs != 0 && GetTickCount() - m_DrawnCrowbarMs < 1000)
            {
                Vector cf{}, cr{}, cu{};
                QAngle::AngleVectors(GunTrackAngRaw(), &cf, &cr, &cu);
                const Vector tip = cf * m_DrawnCrowbarTipLocal.x + cr * m_DrawnCrowbarTipLocal.y + cu * m_DrawnCrowbarTipLocal.z;
                const float len = tip.Length();
                go = ControllerTrackingToWorld(body, GunTrackPosRaw());
                for (int k = 0; k < 3 && len > 4.f && len < 60.f; ++k)
                {
                    pts[2 + k] = go + tip * (0.5f * k);
                    ptValid[2 + k] = true;
                }
            }
        }
    }
    struct Sample { Vector p; double t; };
    static Sample s_hist[kPushPoints][16];   // the hands, the gun's points
    static unsigned s_histN = 0;
    // Hand (or gun point) h's fastest move along dir over the last 0.12 s, against the body (u/s).
    auto fastestAlong = [&](int h, const Vector& dir) {
        float fastest = 0.f;
        for (unsigned k = 1; k < 16 && k < s_histN; ++k)
        {
            const Sample& a = s_hist[h][(s_histN - 1 - k) % 16];
            const Sample& b = s_hist[h][(s_histN - k) % 16];
            if (a.t < 0.0 || b.t < 0.0 || stepT - a.t > 0.12)
                break;
            if (b.t - a.t > 0.002)
                fastest = std::max(fastest, (b.p - a.p).Dot(dir) / static_cast<float>(b.t - a.t));
        }
        return fastest;
    };
    {
        for (int h = 0; h < 2; ++h)
            s_hist[h][s_histN % 16] = { world[h] - body, valid[h] ? stepT : -1.0 };
        // Another gun drawn: its muzzle is elsewhere at once, not a move.
        static float s_gunLen = 0.f;
        const float gunLen = ptValid[2] ? (pts[4] - pts[2]).Length() : 0.f;
        const bool sameGun = ptValid[2] && fabsf(gunLen - s_gunLen) < 0.5f;
        s_gunLen = gunLen;
        for (int h = 2; h < kPushPoints; ++h)
            s_hist[h][s_histN % 16] = { pts[h] - body, sameGun ? stepT : -1.0 };
        ++s_histN;
    }
    // Push-bar doors answer to a free hand only (user 2026-12-21: they opened from just walking into them): not
    // a hand that holds the gun. The gun itself opens them with a strike into the bar (tour 2026-12-27: it did nothing at
    // all), and pushes on while it stays on them; carried into one it does nothing.
    bool barHand[kPushPoints]{};
    barHand[0] = ptValid[0];
    barHand[1] = ptValid[1];
    if (GunInHand())
    {
        barHand[gunHand] = false;
        if (m_TwoHandActive)
            barHand[1 - gunHand] = false;
    }
    for (int h = 0; h < 2; ++h)
        barHand[h] = barHand[h] && !FreeBarInHand(h);
    constexpr float kBarGunMs = 1.2f;      // m/s into the bar, against the body: a strike
    constexpr double kBarGunSec = 0.3;     // off the door this long: strike it again
    static double s_barGunT = -1e9;
    for (int h = 2; h < kPushPoints; ++h)
        barHand[h] = ptValid[h];
    // Push bars: the deepest press of a hand into a bar (the
    // controller point, not the drawn glove: the hand solid stops at the bar).
    static int s_barLogged = 0;
    int barPresser = 0;
    // A hand that comes through the door from behind is on the bar as well once it is past the slab: that opened the door
    // toward the player (user 2026-12-29, a fist against the pull handle's side). It pushes the bar once it has been in front.
    struct Side { int door = 0; bool behind = false; double t = -1e9; };
    static Side s_side[kPushPoints][4];
    auto fromBehind = [&](int h, int door, float out, float front) {
        Side* s = &s_side[h][0];
        for (Side& x : s_side[h])
            if (x.door == door)
            {
                s = &x;
                break;
            }
            else if (x.t < s->t)
                s = &x;
        if (s->door != door || stepT - s->t > 0.5 || stepT < s->t)
            *s = { door, out < 0.f, stepT };
        else if (out < -6.f)   // not a hand that only goes in a little deep
            s->behind = true;
        else if (out > front)
            s->behind = false;
        s->t = stepT;
        return s->behind;
    };
    float barUp = 0.f;
    int barIndex = 0;
    float barPress = 0.f;
    bool barNear[2] = { false, false };   // a hand reaching for a bar: the charger's flat hand
    for (int h = 0; h < kPushPoints; ++h)
        for (const ValveInfo& v : infos)
        {
            const DoorModel& dm = DoorModelRow(v.model - kDoorTuneBase);
            if (!barHand[h] || !v.door || !dm.pushBar)
                continue;
            const Vector d = pts[h] - v.origin;
            const float a = d.Dot(v.hR * -1.f), out = d.Dot(v.hF) * dm.barSide, up = d.Dot(v.hU);
            const bool behind = d.LengthSqr() < 90.f * 90.f && fromBehind(h, v.index, out, dm.barOut + 1.f);
            if (behind || a < dm.barA0 - 2.f || a > dm.barA1 + 2.f || up < dm.barZ0 - 8.f || up > dm.barZ1 + 8.f || out < 0.f)
                continue;
            if (h < 2 && out < dm.barOut + 10.f && fabsf(v.doorRel) < 30.f)
                barNear[h] = true;
            // On the bar itself (+ half a palm): lower, hands at rest pressed it on the way through.
            if (up < dm.barZ0 - 3.f || up > dm.barZ1 + 3.f)
                continue;
            // In from the bar's outside (+1 u for the palm), over twice the
            // bar's real travel (1.2 u is too fine to feel).
            const float press = std::clamp((dm.barOut + 1.f - out) / (2.f * dm.barTravel), 0.f, 1.f);
            if (h >= 2 && press > 0.f)
            {
                if (stepT - s_barGunT > kBarGunSec && fastestAlong(h, v.hF * -dm.barSide) < kBarGunMs * m_VRScale)
                    continue;
                s_barGunT = stepT;
            }
            if (press > barPress && (!barIndex || barIndex == v.index))
            {
                barIndex = v.index;
                barPress = press;
                barPresser = h;
                barUp = up;
            }
        }
    for (int h = 2; h < kPushPoints; ++h)
        barHand[h] = ptValid[h] && stepT - s_barGunT <= kBarGunSec;
    if (!barIndex)
        s_barLogged = 0;
    else if (s_barLogged != barIndex && barPress >= 0.6f)
    {
        s_barLogged = barIndex;
        static int s_barLogs = 0;
        if (s_barLogs++ < 60)
            Game::logMsg("Door %d: bar pressed by the %s, %.1f u up", barIndex, barPresser == 0 ? "left hand" : barPresser == 1 ? "right hand" : "weapon", barUp);
    }
    // The strike: the hand's fastest move into the bar over the last 0.12 s (against the body, so walking in with
    // a hand out does not count), sent once per press.
    float barKick = 0.f;
    {
        static bool s_struck = false;
        if (!barIndex || barPress < 0.2f)
            s_struck = false;
        for (const ValveInfo& v : infos)
        {
            if (v.index != barIndex || s_struck || !v.door)
                continue;
            const DoorModel& dm = DoorModelRow(v.model - kDoorTuneBase);
            if (barPress < dm.unlatch())
                break;
            s_struck = true;
            const float fastest = fastestAlong(barPresser, v.hF * -dm.barSide);
            const float arm = std::clamp((pts[barPresser] - v.origin).Dot(v.hR * -1.f), 12.f, dm.width);
            // A hand's gentle press only follows it, a real strike throws it, in between by share (tour 2026-12-27: a light
            // touch threw it far open).
            const float strike = barPresser > 1 ? 1.f : StrikeShare(fastest / m_VRScale);
            if (strike > 0.f && fastest > 0.4f * m_VRScale)
                barKick = (dm.barSide > 0.f ? 1.f : -1.f) * std::min(fastest, 6.f * m_VRScale) / arm * 57.2958f * bmvr::g_DoorBarKick * strike;
            static int s_logs = 0;
            if (s_logs++ < 60)
                Game::logMsg("Door %d: bar struck at %.0f cm/s, %.0f u from the hinge", barIndex, fastest / m_VRScale * 100.f, arm);
            break;
        }
    }
    {
        // Into the flat hand in ~0.1 s, out in ~0.2 s (as at a charger).
        static ULONGLONG s_barMs = 0;
        const ULONGLONG nowMs = GetTickCount64();
        const float bdt = s_barMs ? std::min(0.1f, (nowMs - s_barMs) / 1000.f) : 0.f;
        s_barMs = nowMs;
        for (int h = 0; h < 2; ++h)
        {
            float amt = m_DoorBarPalm[h].load(std::memory_order_relaxed);
            amt = barNear[h] ? std::min(1.f, amt + bdt * 10.f) : std::max(0.f, amt - bdt * 5.f);
            m_DoorBarPalm[h].store(amt, std::memory_order_relaxed);
        }
    }
    int pushIndex = 0;
    float pushDeg = 0.f;
    int pushBy = 0;
    // A free hand pushes with all of the drawn hand: the box its own collision goes by. From the
    // controller's point the drawn hand stopped at the door, and the door only moved ~10 cm of
    // pushing later: a bump did next to nothing (user 2026-12-22).
    int hitIndex = 0;
    float hitVel = 0.f;
    static float s_pushGap[2] = {};
    static double s_touchFrom[kPushPoints] = {}, s_touchLast[kPushPoints] = {};
    Vector handMid[2]{};
    float handHalf[2]{};
    for (int h = 0; h < 2; ++h)
    {
        float c[3];
        EngineOffHand::HandBox(((h == 0) != bmvr::g_LeftHanded) ? 0 : 1, c, handHalf[h]);
        Vector f{}, r{}, u{};
        QAngle::AngleVectors(ctrlAng[h], &f, &r, &u);
        handMid[h] = world[h] + f * c[0] + r * c[1] + u * c[2];
    }
    // Xen stick levers: a hand (also one with a gun) or the held gun bumping
    // the stick the way it is thrown throws it (user 2026-12-23: they are
    // pushed away, not pulled). It must come from the near side and be clear
    // of the stick before the next one. Reaching to grip it is no bump: the
    // hand must still be fast as its middle goes through the stick, and not
    // hold the grip button.
    int bumpIndex = 0;
    {
        // Along dir over the last ~0.05 s, against the body (cm/s): the speed now, not the reach's peak.
        auto speedNow = [&](int h, const Vector& dir) {
            const Sample& now = s_hist[h][(s_histN - 1) % 16];
            const Sample* from = nullptr;
            for (unsigned k = 1; k < 16 && k < s_histN; ++k)
            {
                const Sample& a = s_hist[h][(s_histN - 1 - k) % 16];
                if (a.t < 0.0 || (from && now.t - a.t > 0.05))
                    break;
                from = &a;
            }
            if (!from || now.t < 0.0 || now.t - from->t < 0.002 || now.t - from->t > 0.25)
                return 0.f;
            return (now.p - from->p).Dot(dir) / static_cast<float>(now.t - from->t) / (m_VRScale > 1.f ? m_VRScale : 39.37f) * 100.f;
        };
        static int s_bumpAt[kPushPoints] = {};         // stick this point touches
        static bool s_bumpReady[kPushPoints] = {};     // ... came at it from the side it is pushed from, not used up yet
        static float s_bumpBest[kPushPoints] = {};     // ... its fastest through the stick so far, for the log
        static int s_bumpLogs = 0;
        const bool off = IsMenuUp() || m_WeaponMenuOpen;
        for (int h = 0; h < kPushPoints; ++h)
        {
            const ValveInfo* at = nullptr;
            Vector push{};
            float side = 0.f;
            if (ptValid[h] && !off)
                for (const ValveInfo& v : infos)
                {
                    if (!v.xen)
                        continue;
                    const Vector p = h < 2 && barHand[h] ? handMid[h] : pts[h];
                    // The stick: its upper two thirds, up to the tip.
                    const float t = std::clamp((p - v.grip).Dot(v.bar), -0.65f * v.radius, kStickGripIn);
                    const Vector q = v.grip + v.bar * t;
                    const float reach = (h < 2 ? handHalf[h] + 1.5f : 3.f) + (s_bumpAt[h] == v.index ? 2.f : 0.f);
                    if ((p - q).LengthSqr() > reach * reach)
                        continue;
                    at = &v;
                    push = CrossProduct(v.axis, q - v.origin);
                    VectorNormalize(push);
                    if (v.bumpDeg < 0.f)
                        push = push * -1.f;
                    side = (p - q).Dot(push);
                    break;
                }
            if (!at)
            {
                if (s_bumpAt[h] && s_bumpReady[h] && s_bumpBest[h] > 0.f && s_bumpLogs++ < 60)
                    Game::logMsg("Lever: %s went through pivot %d at %.0f cm/s, a bump needs %.0f", h == 0 ? "left hand" : h == 1 ? "right hand" : "gun",
                        s_bumpAt[h], s_bumpBest[h], bmvr::g_XenLeverBumpCmS);
                s_bumpAt[h] = 0;
                s_bumpReady[h] = false;
                continue;
            }
            if (s_bumpAt[h] != at->index)
            {
                s_bumpAt[h] = at->index;
                s_bumpReady[h] = at->bumpDeg != 0.f && side < 1.f;
                s_bumpBest[h] = 0.f;
            }
            if (!s_bumpReady[h] || at->bumpDeg == 0.f || side < -0.5f)
                continue;
            if (h < 2 && m_LadderGrip[h].load(std::memory_order_acquire))
                continue;
            const float cmS = speedNow(h, push);
            s_bumpBest[h] = std::max(s_bumpBest[h], cmS);
            if (cmS < bmvr::g_XenLeverBumpCmS)
                continue;
            s_bumpReady[h] = false;
            bumpIndex = at->index;
            Buzz(at->locked ? bmvr::haptics::Ev::ValveLocked : bmvr::haptics::Ev::LeverBump, h < 2 ? role(h) : GunHandRole(),
                at->locked ? 1.f : std::clamp(cmS / 200.f, 0.7f, 1.f));
            if (s_bumpLogs++ < 60)
                Game::logMsg("Lever: %s bumps pivot %d at %.0f cm/s (needs %.0f), %.1f u to the push side%s",
                    h == 0 ? "left hand" : h == 1 ? "right hand" : "gun", at->index, cmS, bmvr::g_XenLeverBumpCmS, side, at->locked ? ", LOCKED" : "");
        }
    }
    constexpr float kClawHu = 12.f;   // a crowbar's claw reaches this far in behind a door's edge
    const bool claw = ViewmodelIsCrowbar();
    static int s_toolDoor = 0, s_toolSide = 0;   // the door a gun / crowbar pushed last, from which side
    static double s_toolT = -1e9;
    for (int h = 0; h < kPushPoints; ++h)
    {
        const ValveInfo* hit = nullptr;
        bool wholeHand = false;
        float off = 0.f;
        float beta = 0.f, along = 0.f;
        bool through = false;
        if (ptValid[h])
            for (const ValveInfo& v : infos)
            {
                const DoorModel& dm = DoorModelRow(v.model - kDoorTuneBase);
                // Shut: only a push bar pressed in (the server's press) lets a push through.
                if (!v.door || (fabsf(v.doorRel) < 0.5f && !(dm.pushBar && v.handleDeg >= dm.unlatch())))
                    continue;
                if (dm.pushBar && !barHand[h])
                    continue;
                wholeHand = h < 2 && barHand[h];
                Vector d = (wholeHand ? handMid[h] : pts[h]) - v.origin;
                if (claw && h == 4 && ptValid[2])
                {
                    // Its end sticks out past the free edge: where the shaft lies on the edge.
                    const Vector fist = pts[2] - v.origin;
                    const float edge = dm.width - 0.5f, fistA = fist.Dot(v.hR * -1.f), tipA = d.Dot(v.hR * -1.f);
                    if (tipA > edge && fistA < edge)
                        d = fist + (d - fist) * ((edge - fistA) / (tipA - fistA));
                }
                const float a = d.Dot(v.hR * -1.f), across = d.Dot(v.hF) - dm.slabMid, up = d.Dot(v.hU) - dm.zMid;
                if (a < 4.f || a > dm.width + 2.f || fabsf(up) > 56.f)
                    continue;
                if (fabsf(across) > 12.f)
                {
                    // Right through a door that could not follow (at its stop): still the face it came from, or on its
                    // way back it would count as behind the door and draw it along.
                    through = through || (s_pushDoor[h] == v.index && across * s_pushSide[h] > 0.f && fabsf(across) < 48.f);
                    continue;
                }
                hit = &v;
                along = a;
                off = across;
                beta = atan2f(-across, a) * 57.2958f;   // the point's angle about the hinge off the face, CCW +
                break;
            }
        // Just let go of this door's handle: the hand is on the face it held it on, also when the middle of the hand
        // is past the slab at that moment (by position it would count as behind the door).
        LetGo* letGo = h < 2 && s_letGo[h].door ? &s_letGo[h] : nullptr;
        const float fullGap = wholeHand ? handHalf[h] + 1.f : bmvr::g_DoorPushGapHu;
        // Out past the other face counts only when the door was thrown at the hand (pulled open): it swung past it.
        const bool thrownAt = letGo && s_throwDoor[h] == letGo->door && s_throwT[h] >= letGo->t && s_throwVel[h] * letGo->side > 0.f;
        if (letGo && stepT - letGo->t > 0.3 && (!hit || hit->index != letGo->door
            || (thrownAt ? fabsf(off) : -off * letGo->side) >= fullGap + 1.f))
        {
            // Clear of it: from here on by position again.
            letGo->door = 0;
            letGo = nullptr;
            s_pushSide[h] = 0;
        }
        if (letGo && hit && hit->index != letGo->door)
            letGo = nullptr;   // another door (the other leaf)
        if (!hit && through)
            continue;
        if (!hit)
        {
            s_pushDoor[h] = s_pushSide[h] = 0;
            continue;
        }
        if (s_pushDoor[h] != hit->index)
        {
            s_pushDoor[h] = hit->index;
            s_pushSide[h] = 0;
        }
        float gap = bmvr::g_DoorPushGapHu;
        if (letGo)
        {
            // From where it is (< 0: past the slab), growing as it backs off, so the door is not shoved at once.
            const float out = -off * letGo->side;
            const bool first = s_pushSide[h] != letGo->side || !letGo->logged;
            s_pushGap[h] = std::min(fullGap, first ? out : std::max(s_pushGap[h], out));
            s_pushSide[h] = letGo->side;
            gap = s_pushGap[h];
            if (!letGo->logged)
            {
                letGo->logged = true;
                static int s_logs = 0;
                if (s_logs++ < 60)
                    Game::logMsg("Door %d: %s hand let go on the %s face, %.1f u out from the slab's middle%s", hit->index, h == 0 ? "left" : "right",
                        letGo->side > 0 ? "-f" : "+f", out, out < 0.f ? " (past it: by position it would count as behind the door)" : "");
            }
        }
        else if (wholeHand)
        {
            // Push-bar door: the hand comes from the side the head is on, or presses the bar of a shut one. A fast hand
            // could first be seen past the slab and then pushed the door the wrong way (shut, onto the player).
            const DoorModel& pm = DoorModelRow(hit->model - kDoorTuneBase);
            const bool first = s_pushSide[h] == 0;
            const int barFace = pm.barSide > 0.f ? -1 : 1;
            if (first && pm.pushBar)
            {
                const float headAcross = (GetViewOrigin(m_SetupOrigin) - hit->origin).Dot(hit->hF) - pm.slabMid;
                s_pushSide[h] = fabsf(hit->doorRel) < 0.5f ? barFace : fabsf(headAcross) > 6.f ? (headAcross > 0.f ? -1 : 1) : 0;
            }
            // Half the hand + half the slab, or up to the bar. First seen closer (it just let go of the handle, pressed the bar
            // in): from where it is, growing as it backs off, so the door is not shoved at once.
            const float up = (handMid[h] - hit->origin).Dot(hit->hU);
            const bool onBar = pm.pushBar && s_pushSide[h] == barFace && up > pm.barZ0 - 3.f && up < pm.barZ1 + 3.f;
            const float full = onBar ? pm.barOut - pm.barTravel - fabsf(pm.slabMid) + handHalf[h] : fullGap;
            if (first)
            {
                s_pushGap[h] = std::min(full, s_pushSide[h] != 0 ? -off * s_pushSide[h] : fabsf(off));
                if (s_pushSide[h] == 0 && fabsf(off) > 1.5f)
                    s_pushSide[h] = off < 0.f ? 1 : -1;
            }
            else if (off * s_pushSide[h] < 0.f)
                s_pushGap[h] = std::min(full, std::max(s_pushGap[h], fabsf(off)));
            gap = s_pushGap[h];
        }
        const float margin = atan2f(gap, along) * 57.2958f;
        if (const DoorModel& pm = DoorModelRow(hit->model - kDoorTuneBase); h >= 2 && s_pushSide[h] == 0 && pm.pushBar && fabsf(hit->doorRel) < 0.5f)
            s_pushSide[h] = pm.barSide > 0.f ? -1 : 1;   // a shut one: from the bar's face
        if (s_pushSide[h] == 0)
        {
            s_pushSide[h] = beta > margin ? 1 : beta < -margin ? -1 : 0;
            // The far end of a gun or crowbar on the other side of the door than the hand holding it: it pushes only when
            // it went round the door's free edge, not through the leaf (a shut door the other hand opens). Nor when it
            // just pushed the other way and slipped past the edge: taken back, it drew the door along until it is clear.
            // Standing near the edge, the hand is soon past the leaf's plane: with every such push refused, the door
            // would not move until the player stepped back (user 2026-12-24). Not a crowbar: used on both faces of an open door
            // in turn, every other hit was refused (tour 2026-12-27).
            const DoorModel& tm = DoorModelRow(hit->model - kDoorTuneBase);
            const Vector grip = pts[2] - hit->origin;
            const float gripOff = grip.Dot(hit->hF) - tm.slabMid;
            const bool slipped = h >= 2 && !claw && s_pushSide[h] != 0 && s_toolDoor == hit->index && s_toolSide == -s_pushSide[h] && stepT - s_toolT < 1.0;
            if (h > 2 && gripOff * s_pushSide[h] > 0.f)
            {
                const float gripAlong = grip.Dot(hit->hR * -1.f);
                const float crossAt = gripAlong + (along - gripAlong) * gripOff / (gripOff - off);   // off has the other sign
                // A crowbar's claw hooks round the edge: its shaft crosses the leaf's plane a little inside it, and drawn back it
                // pulls the door along (tour 2026-12-27: it never did).
                const bool hook = claw && crossAt > tm.width - kClawHu;
                if (slipped)
                    s_toolT = stepT;
                if (!hook && (slipped || crossAt < tm.width))
                    s_pushSide[h] = 0;
            }
            else if (slipped)   // the hand slipped past the edge as well: a second to take it back, then it is a reach around
                s_pushSide[h] = 0;
        }
        const DoorModel& hm = DoorModelRow(hit->model - kDoorTuneBase);
        float push = 0.f;
        if (s_pushSide[h] > 0 && beta < margin)
            push = beta - margin;
        else if (s_pushSide[h] < 0 && beta > -margin)
            push = beta + margin;
        // The hand that let go does not stop the door it threw (pulled open, it swings at that hand) until it has
        // been clear of it once.
        if (h < 2 && s_throwDoor[h] == hit->index && (stepT - s_throwT[h] < 0.3 || (letGo && s_throwT[h] >= letGo->t)) && push * s_throwVel[h] < 0.f)
            push = 0.f;
        if ((wholeHand || h >= 2) && push != 0.f)
        {
            // A bump: the door swings off with the hand's (the gun's) speed, not only as far as it follows.
            if (stepT - s_touchLast[h] > 0.1)
                s_touchFrom[h] = stepT;
            s_touchLast[h] = stepT;
            const float dir = s_pushSide[h] > 0 ? 1.f : -1.f;   // the way along the door's normal the hand goes
            const float fastest = stepT - s_touchFrom[h] < 0.05 ? fastestAlong(h, hit->hF * dir) : 0.f;
            // A push-bar door only follows a gentle hand (StrikeShare); a real bump throws it as any door.
            const float vel = -dir * std::min(fastest, 6.f * m_VRScale) / std::max(along, 12.f) * 57.2958f * bmvr::g_DoorHandSmash
                * (h < 2 && hm.pushBar ? StrikeShare(fastest / m_VRScale) : 1.f);
            if (fastest > 0.4f * m_VRScale && vel != 0.f && (!hitIndex || (hitIndex == hit->index && fabsf(vel) > fabsf(hitVel))))   // slower: a plain push
            {
                hitIndex = hit->index;
                hitVel = vel;
                static int s_logs = 0;
                if (s_logs++ < 60)
                    Game::logMsg("Door %d: %s bumps it at %.0f cm/s, %.0f u from the hinge", hitIndex,
                        h == 0 ? "left hand" : h == 1 ? "right hand" : h == 2 ? "weapon's grip" : h == 3 ? "weapon's middle" : "weapon's tip",
                        fastest / m_VRScale * 100.f, along);
            }
        }
        if (h >= 2 && push != 0.f)
        {
            if (hm.pushBar)
                s_barGunT = stepT;
            s_toolDoor = hit->index;
            s_toolSide = s_pushSide[h];
            s_toolT = stepT;
        }
        if (push != 0.f && fabsf(push) < 60.f && (!pushIndex || pushIndex == hit->index))
        {
            // Strength rows: x the angle this point pushes the door (and so
            // the speed it swings on with); > 1 shoves it ahead of the point.
            push *= h < 2 ? bmvr::g_DoorPushHand : bmvr::g_DoorPushGun;
            pushIndex = hit->index;
            if (fabsf(push) > fabsf(pushDeg))
            {
                pushDeg = push;
                pushBy = h;
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        if (pushIndex)
        {
            if (g_Shared.pushIndex != pushIndex)
                g_Shared.pushDeg = 0.f;
            g_Shared.pushIndex = pushIndex;
            g_Shared.pushBy = pushBy;
            g_Shared.pushDeg = pushDeg;   // the door's offset to the hand now (not a sum: the server applies the latest)
        }
        if (bumpIndex)
            g_Shared.bumpIndex = bumpIndex;
        g_Shared.barIndex = barIndex;
        g_Shared.barPress = barPress;
        if (barKick != 0.f)
            g_Shared.barKick = barKick;
        for (int h = 0; h < 2; ++h)
            if (throwIndex[h])
            {
                g_Shared.throwIndex[h] = throwIndex[h];
                g_Shared.throwVel[h] = throwVel[h];
            }
        g_Shared.held[0] = m_ValvePin[0].valid ? m_ValvePin[0].index : 0;
        g_Shared.held[1] = m_ValvePin[1].valid ? m_ValvePin[1].index : 0;
        for (int h = 0; h < 2; ++h)
        {
            const ValvePin& pin = m_ValvePin[h];
            g_Shared.leverIndex[h] = pin.valid && pin.leverDraw && pin.chain.drive ? pin.index : 0;
            g_Shared.leverWant[h] = pin.leverAng;
        }
        if (hitIndex)
        {
            g_Shared.hitIndex = hitIndex;
            g_Shared.hitVel = hitVel;
        }
        // Door handles: a door per hand (user 2026-12-24: two locker doors at once, one stayed shut); both hands on one
        // door = one entry, the first hand swings it, the deeper press counts.
        g_Shared.door[0] = g_Shared.door[1] = HeldDoorIn{};
        for (int h = 0; h < 2; ++h)
        {
            const ValvePin& pin = m_ValvePin[h];
            if (!pin.valid || !pin.door)
                continue;
            HeldDoorIn& in = g_Shared.door[h == 1 && g_Shared.door[0].index == pin.index ? 0 : h];
            if (in.index != pin.index)
                in.rel = pin.doorRel;
            in.index = pin.index;
            in.handleDeg = std::max(in.handleDeg, pin.doorHandle);
            in.latchFree = in.latchFree || pin.doorLatchFree;
        }
        if (index)
        {
            if (g_Shared.pendingIndex != index)
                g_Shared.pendingDeg = 0.f;
            g_Shared.pendingIndex = index;
            g_Shared.pendingDeg += deg;
        }
    }

    // Holstered for the turn: the weapon comes back 300 ms after the gun
    // hand lets go, unless the player changed weapons meanwhile.
    if (s_autoHolstered)
    {
        const ULONGLONG now = GetTickCount64();
        if (!m_EmptyHands)
            s_autoHolstered = false;
        else if (!m_ValvePin[gunHand].valid)
        {
            if (!s_freeSince)
                s_freeSince = now;
            else if (now - s_freeSince > 300)
            {
                m_EmptyHands = false;
                s_autoHolstered = false;
                s_freeSince = 0;
                Game::logMsg("Valve: let go, weapon back");
            }
        }
        else
            s_freeSince = 0;
    }
}

// A held door at the hand's pose now: the tick's swing (pin.doorRel) plus the
// hand's turn about the hinge since, by the same rule the tick and the
// server use. The glove (LadderRungGrip / TryGetLadderPinDrawPos) and the
// drawn door (hooks.cpp SnapHeldDoor) go by this every frame, so neither
// steps at the tick rate nor trails the hand by the server's interpolation.
bool VR::HeldDoorNow(int h, const Vector& hand, HeldDoorPose& p) const
{
    const ValvePin& pin = m_ValvePin[h];
    if (!pin.valid || !pin.door || !bmvr::DoorsByHand())
        return false;
    const ValvePin& other = m_ValvePin[1 - h];
    const bool shared = other.valid && other.door && other.index == pin.index;
    const DoorModel& dm = DoorModelRow(pin.model - kDoorTuneBase);
    auto frameAt = [&](float rel, Vector& f, Vector& r, Vector& u) {
        DoorFrame(dm, QAngle(pin.doorPitch, pin.doorClosedYaw + rel, pin.doorRoll), f, r, u);
    };
    auto pressAt = [&](const ValvePin& q, const Vector& at, float rel) {
        Vector f{}, r{}, u{};
        frameAt(rel, f, r, u);
        if (dm.fixedGrip(q.doorSide))
            return dm.handleMax();
        const DoorHandle dh = DoorHandleAt(q.pivot, f, r, u, dm, q.doorSide, q.doorHandle);
        return std::clamp(DoorHandAngle(at, dh.rose, r, u) - q.doorHandOff, 0.f, dm.handleMax());
    };
    float rel = pin.doorRel;
    float handle = pin.doorHandle;
    if (!pin.doorStuck)
    {
        handle = pressAt(pin, hand, pin.doorRel);
        // Both hands on it: the left (first) swings it; the right follows.
        const ValvePin& lead = shared && h == 1 ? other : pin;
        Vector leadHand = hand;
        if (&lead != &pin && !DrawHandWorld(0, leadHand))
            return false;
        const float press = std::max(handle, shared ? (&lead != &pin ? pressAt(lead, leadHand, lead.doorRel) : other.doorHandle) : 0.f);
        rel = DoorHeldStep(lead.doorRel, WrapDeg(DoorHandYaw(leadHand, lead.pivot) - lead.doorHandYaw),
            dm.latchFree(lead.doorLatchFree, press), lead.doorLo, lead.doorHi);
    }
    Vector f{}, r{}, u{};
    frameAt(rel, f, r, u);
    const DoorHandle dh = DoorHandleAt(pin.pivot, f, r, u, dm, pin.doorSide, handle);
    p.index = pin.index;
    p.hinge = pin.pivot;
    p.ang = QAngle(pin.doorPitch, pin.doorClosedYaw + rel, pin.doorRoll);
    p.handleDeg = handle;
    p.cycle = DoorHandleCycle(dm, handle);
    p.grip = dh.grip;
    p.out = dh.out;
    p.bar = dh.bar;
    return true;
}

bool VR::DrawHandWorld(int h, Vector& out) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    const bool frame = m_StereoFramePoseActive;
    const bool ok = frame ? (h == 0 ? m_StereoFrameLeftCtrlValid : m_StereoFrameRightCtrlValid)
                          : (h == 0 ? m_LeftControllerTrackingValid : m_PhysicalRightTrackingValid);
    if (!ok)
        return false;
    const Vector& pos = frame ? (h == 0 ? m_StereoFrameLeftCtrlPos : m_StereoFrameRightCtrlPos)
                              : (h == 0 ? m_LeftControllerPosAbs : m_PhysicalRightPosAbs);
    out = ControllerTrackingToWorld(BodyOrigin(), pos);
    return true;
}

C_BaseEntity* VR::TramLeverFrame(bool newPoses)
{
    BMVR_PROF("vr TramLeverFrame");
    if (!m_Game || !bmvr::LeversByHand() || !bmvr::g_PhysicalTramLever)
        return nullptr;
    Vector hand[2]{};
    bool ok[2] = { false, false };
    if (newPoses)
        for (int h = 0; h < 2; ++h)
            ok[h] = DrawHandWorld(h, hand[h]);
    C_BaseEntity* changed = TramLever::Frame(m_Game, newPoses, BodyOrigin(), hand, ok,
        m_RideYawPending.load(std::memory_order_acquire));
    if (TramLever::Pose p; newPoses && bmvr::g_TramTrace >= 1.f && TramLever::Now(m_Game, p))
    {
        bmvr::g_TramTrace -= 1.f;
        LARGE_INTEGER qpc{}, freq{};
        QueryPerformanceCounter(&qpc);
        QueryPerformanceFrequency(&freq);
        const Vector b = BodyOrigin() - p.pivot, e = GetViewOrigin(BodyOrigin()) - p.pivot;
        Game::logMsg("TramTrace t %.2f tram %.3f at %.2f %.2f turn %.3f pend %.3f view %.3f body %.3f %.3f eye %.3f %.3f %.3f",
            1000.0 * double(qpc.QuadPart) / double(freq.QuadPart), p.ang.y, p.pivot.x, p.pivot.y,
            m_RotationOffsetY.load(std::memory_order_acquire), m_RideYawPending.load(std::memory_order_acquire), GetViewAngle().y,
            b.Dot(p.hF), -b.Dot(p.hR), e.Dot(p.hF), -e.Dot(p.hR), e.Dot(p.hU));
    }
    return changed;
}

bool VR::HeldDoorHandFrame(int h, Vector& o, Vector& f, Vector& r, Vector& u) const
{
    HeldDoorPose p;
    if (!HeldDoorForDraw(h, p))
    {
        // A wheel, knob or twist lock: its glove goes with the rim / ridge (FitGloveToHandle, WrapGloveOnRung), whatever
        // the controller's turn. Against the controller the wrap was a frame old: on the grab, while the closing hand
        // still turns, it sat beside the handle for 1-2 frames (user 2026-12-24, twist lock).
        const ValvePin& pin = ValvePinForDraw(h);
        if (!pin.valid || pin.lever || pin.door || pin.wheelAxis.LengthSqr() < 0.25f || !bmvr::g_LadderHandWrap)
            return false;
        r = pin.wheelAxis;
        f = pin.tangent - r * pin.tangent.Dot(r);
        if (VectorNormalize(f) < 0.5f || VectorNormalize(r) < 0.5f)
            return false;
        u = CrossProduct(f, r);
        o = pin.knob ? pin.hub : pin.rim;
        return true;
    }
    return HandleFrame(p, o, f, r, u);
}

bool VR::HandleFrame(const HeldDoorPose& p, Vector& o, Vector& f, Vector& r, Vector& u)
{
    f = p.bar;
    r = p.out - f * p.out.Dot(f);
    if (VectorNormalize(f) < 1e-4f || VectorNormalize(r) < 1e-4f)
        return false;
    u = CrossProduct(f, r);
    o = p.grip;
    return true;
}

bool VR::HeldDoorDrawPose(HeldDoorPose& p, int fromHand) const
{
    if (!bmvr::DoorsByHand())
        return false;
    for (int h = fromHand; h < 2; ++h)
    {
        if (!m_ValvePin[h].valid || !m_ValvePin[h].door)
            continue;
        Vector hand{};
        if (!DrawHandWorld(h, hand))
            continue;
        if (HeldDoorNow(h, hand, p))
        {
            // The other hand on it presses deeper: the drawn handle goes by the deeper press.
            const ValvePin& o = m_ValvePin[1 - h];
            if (h == 0 && o.valid && o.door && o.index == p.index)
            {
                HeldDoorPose q;
                Vector right{};
                if (DrawHandWorld(1, right) && HeldDoorNow(1, right, q))
                {
                    p.handleDeg = std::max(p.handleDeg, q.handleDeg);
                    p.cycle = DoorHandleCycle(DoorModelRow(m_ValvePin[h].model - kDoorTuneBase), p.handleDeg);
                }
            }
            return true;
        }
    }
    return false;
}

int VR::DoorDrawPoses(bool frameStart, DoorDrawPose* out, int max)
{
    // Per door the hands moved: the yaw off shut drawn last, and since when the server's has not changed.
    struct Smooth
    {
        float drawn = 0.f, lastRel = 0.f;
        double changeT = 0.0, frameT = 0.0;
        bool active = false, seen = false;
    };
    static std::map<int, Smooth> s_smooth;
    static std::vector<DoorDrawPose> s_free;   // the free doors' poses this frame (the eye views reuse them)
    constexpr float kTau = 0.03f;              // s: smoothing of the server's per-step angle
    constexpr double kStillS = 0.4;            // s still: the game's interpolation (~0.1 s) has caught up, hand back
    constexpr float kExtrapS = 0.03f;          // s at most a coasting door is carried on past the last step
    if (!out || max <= 0 || !bmvr::DoorsByHand())
    {
        s_smooth.clear();
        s_free.clear();
        return 0;
    }
    std::vector<DoorPub> pubs;
    {
        std::lock_guard<std::mutex> lock(g_DoorPubMutex);
        pubs = g_DoorPub;
    }
    auto pubOf = [&](int index) -> const DoorPub* {
        for (const DoorPub& q : pubs)
            if (q.index == index)
                return &q;
        return nullptr;
    };
    const double now = DoorClockS();
    int n = 0;
    // A door in each hand: both at their hand. Only the first was, and the other trailed its glove (user 2026-12-24).
    HeldDoorPose hps[2];
    int heldCount = HeldDoorDrawPose(hps[0]) ? 1 : 0;
    if (heldCount && max > 1 && HeldDoorDrawPose(hps[1], 1) && hps[1].index != hps[0].index)
        heldCount = 2;
    auto isHeld = [&](int index) {
        return (heldCount > 0 && hps[0].index == index) || (heldCount > 1 && hps[1].index == index);
    };
    for (int k = 0; k < heldCount; ++k)
    {
        const HeldDoorPose& hp = hps[k];
        DoorDrawPose& o = out[n++];
        o.index = hp.index;
        o.hinge = hp.hinge;
        o.ang = hp.ang;
        o.hasCycle = true;
        for (const DoorPub& q : pubs)
            if (q.index == hp.index)
            {
                o.leaf = q.leaf;
                o.bones = q.bones;
                o.rel = WrapDeg(hp.ang.y - q.closedYaw);
            }
        o.cycle = hp.cycle;
        o.handleDeg = hp.handleDeg;
        // Let go, the smoothing starts from here: no jump back to the server's angle.
        if (const DoorPub* q = pubOf(hp.index))
        {
            Smooth& sm = s_smooth[hp.index];
            sm.drawn = WrapDeg(hp.ang.y - q->closedYaw);
            sm.lastRel = q->rel;
            sm.changeT = sm.frameT = now;
            sm.active = sm.seen = true;
        }
    }
    if (frameStart)
    {
        s_free.clear();
        // The trapped door is never the game's to draw: in every frame, its handle too.
        auto freeBones = [&](const DoorPub& q, float rel) {
            DoorDrawPose o;
            o.index = q.index;
            o.hinge = q.hinge;
            o.bones = q.bones;
            o.rel = rel;
            o.handleDeg = q.handleDeg;
            s_free.insert(s_free.begin(), o);
        };
        for (const DoorPub& q : pubs)
        {
            if (isHeld(q.index))
                continue;
            Smooth& sm = s_smooth[q.index];
            if (now - q.t > 0.5 && !q.bones)   // (bones: until the server takes it back, also paused)
            {
                sm.active = false;   // not stepped any more (off the list, a load): the game's again
                continue;
            }
            if (!sm.seen)
            {
                sm.seen = true;
                sm.drawn = sm.lastRel = q.rel;
                sm.changeT = sm.frameT = now - kStillS;
            }
            if (q.rel != sm.lastRel)
            {
                if (!sm.active)
                {
                    // It was still past kStillS: the game draws it at lastRel now.
                    sm.active = true;
                    sm.drawn = sm.lastRel;
                    sm.frameT = now;
                    static int s_logs = 0;
                    if (s_logs++ < 20)
                        Game::logMsg("Door %d: moves (%.1f -> %.1f deg from shut): drawn at the server's angle, smoothed", q.index, sm.lastRel, q.rel);
                }
                sm.lastRel = q.rel;
                sm.changeT = now;
            }
            if (!sm.active)
            {
                if (q.bones)
                    freeBones(q, q.rel);
                continue;
            }
            const float ahead = static_cast<float>(std::clamp(now - q.t, 0.0, static_cast<double>(kExtrapS)));
            const float target = std::clamp(q.rel + q.vel * ahead, std::min(q.lo, q.rel), std::max(q.hi, q.rel));
            const float dt = static_cast<float>(std::clamp(now - sm.frameT, 0.0, 0.1));
            sm.frameT = now;
            sm.drawn += (target - sm.drawn) * (1.f - expf(-dt / kTau));
            if (now - sm.changeT > kStillS && fabsf(sm.drawn - q.rel) < 0.05f)
            {
                sm.active = false;
                if (q.bones)
                    freeBones(q, q.rel);
                continue;
            }
            if (q.bones)
            {
                freeBones(q, sm.drawn);
                continue;
            }
            DoorDrawPose o;
            o.index = q.index;
            o.hinge = q.hinge;
            o.ang = QAngle(q.pitch, q.closedYaw + sm.drawn, q.roll);
            o.leaf = q.leaf;
            s_free.push_back(o);
        }
    }
    for (const DoorDrawPose& o : s_free)
    {
        if (n >= max)
            break;
        if (isHeld(o.index))
            continue;
        out[n++] = o;
    }
    return n;
}

bool VR::HeldLeverNow(int h, const Vector& hand, HeldDoorPose& p) const
{
    const ValvePin& pin = m_ValvePin[h];
    if (!pin.valid || !pin.leverDraw || !pin.chain.ok || !bmvr::PhysicalValvesOrLevers())
        return false;
    // The hand's turn about the pivot since the tick, as the tick measures it.
    auto turned = [](const ValvePin& q, const Vector& at) {
        Vector d = at - q.pivot;
        d -= q.leverAxis * d.Dot(q.leverAxis);
        if (VectorNormalize(d) <= 1.f)
            return 0.f;
        return atan2f(q.leverAxis.Dot(CrossProduct(q.prevDir, d)), q.prevDir.Dot(d)) * 57.2958f;
    };
    float deg = pin.leverAng;
    if (pin.chain.drive)
    {
        float add = turned(pin, hand);
        const ValvePin& other = m_ValvePin[1 - h];
        if (other.valid && other.leverDraw && other.index == pin.index)
        {
            Vector at{};
            add = 0.5f * (add + (DrawHandWorld(1 - h, at) ? turned(other, at) : 0.f));
        }
        deg = std::clamp(deg + add, pin.chain.lo, pin.chain.hi);
    }
    else
    {
        std::lock_guard<std::mutex> lock(g_LeverDrawnMutex);
        const auto it = g_LeverDrawn.find(pin.index);
        if (it != g_LeverDrawn.end())
            deg = it->second.deg;
    }
    const LeverPoseNow now = LeverPoseAt(pin.chain, deg);
    auto fromLocal = [&](const float* l) { return now.f * l[0] + now.r * l[1] + now.u * l[2]; };
    p.index = pin.index;
    p.hinge = now.origin;
    QAngle::VectorAngles(now.f, now.u, p.ang);
    p.handleDeg = deg;
    p.grip = now.grip;
    p.line = now.bar;
    p.out = fromLocal(pin.leverOutLocal);
    p.bar = fromLocal(pin.leverBarLocal);
    return true;
}

int VR::LeverDrawPoses(bool frameStart, DoorDrawPose* out, int max)
{
    constexpr float kTau = 0.03f;      // s: smoothing of the server's per-tick angle
    constexpr double kStillS = 0.4;    // s still: the game's interpolation (~0.1 s) has caught up, hand back
    const double now = DoorClockS();
    HeldDoorPose at[2];
    bool ok[2] = { false, false };
    for (int h = 0; h < 2; ++h)
        ok[h] = m_ValvePin[h].valid && m_ValvePin[h].leverDraw && HeldDoorForDraw(h, at[h]);
    std::vector<ValveInfo> infos;
    if (frameStart)
    {
        std::lock_guard<std::mutex> lock(g_Shared.lock);
        if (!g_LeverDrawn.empty() || ok[0] || ok[1])
            infos = g_Shared.infos;
    }
    std::lock_guard<std::mutex> lock(g_LeverDrawnMutex);
    if (!bmvr::PhysicalValvesOrLevers())
        g_LeverDrawn.clear();
    for (auto& it : g_LeverDrawn)
        it.second.held = false;
    for (int h = 0; h < 2; ++h)
        if (ok[h])
        {
            const ValvePin& pin = m_ValvePin[h];
            const bool fresh = g_LeverDrawn.find(pin.index) == g_LeverDrawn.end();
            LeverDrawn& d = g_LeverDrawn[pin.index];
            d.chain = pin.chain;
            d.held = true;
            if (fresh)
            {
                d.deg = d.lastDeg = pin.leverAng;
                d.frameT = now;
            }
            d.changeT = now;
            if (pin.chain.drive)
            {
                // At the hand; let go, the smoothing starts from here (no jump back).
                d.deg = at[h].handleDeg;
                d.frameT = now;
            }
        }
    int n = 0;
    for (auto it = g_LeverDrawn.begin(); it != g_LeverDrawn.end();)
    {
        LeverDrawn& d = it->second;
        if (frameStart && !(d.held && d.chain.drive))
        {
            const ValveInfo* v = nullptr;
            for (const ValveInfo& i : infos)
                if (i.index == it->first && i.chain.ok)
                    v = &i;
            // Off the list, on the move, another entity: the game's again.
            if (!v || v->chain.child != d.chain.child || (v->chain.pivot - d.chain.pivot).LengthSqr() > 0.05f * 0.05f)
            {
                it = g_LeverDrawn.erase(it);
                continue;
            }
            d.chain = v->chain;
            if (v->chain.deg != d.lastDeg)
            {
                d.lastDeg = v->chain.deg;
                d.changeT = now;
            }
            const float dt = static_cast<float>(std::clamp(now - d.frameT, 0.0, 0.1));
            d.frameT = now;
            d.deg += (v->chain.deg - d.deg) * (1.f - expf(-dt / kTau));
            if (now - d.changeT > kStillS && fabsf(d.deg - v->chain.deg) < 0.05f)
            {
                it = g_LeverDrawn.erase(it);
                continue;
            }
        }
        if (n < max)
        {
            float a[3] = { d.chain.ang[0], d.chain.ang[1], d.chain.ang[2] };
            a[d.chain.comp] = d.deg;
            DoorDrawPose& o = out[n++];
            o = DoorDrawPose{};
            o.index = it->first;
            o.handle = d.chain.child;
            o.hinge = d.chain.cO;
            o.ang = QAngle(a[0], a[1], a[2]);
        }
        ++it;
    }
    return n;
}

bool VR::HoldsDoorLever(bool physicalLeft) const
{
    // Upright grips (pull handles, a round knob) have no palm down side.
    const ValvePin& pin = ValvePinForDraw(physicalLeft ? 0 : 1);
    return pin.valid && pin.door && fabsf(pin.leverBar0.z) < 0.5f;
}

bool VR::HeldLeafFace(bool physicalLeft, Vector& face, Vector* edge) const
{
    const int h = physicalLeft ? 0 : 1;
    const ValvePin& pin = ValvePinForDraw(h);
    HeldDoorPose now;
    if (!pin.valid || !pin.door || pin.model < kDoorTuneBase + kMadeDoorBase || !HeldDoorForDraw(h, now))
        return false;
    face = now.out;
    if (edge)
    {
        *edge = now.grip - now.hinge;
        edge->z = 0.f;
        *edge -= face * edge->Dot(face);
        VectorNormalize(*edge);
    }
    return true;
}

Vector VR::LeverPairShift(int h, const HeldDoorPose* now, float* side, const Vector* ez) const
{
    const ValvePin& pin = ValvePinForDraw(h);
    if (side)
        *side = 0.f;
    if (!pin.valid || !pin.lever || pin.door || pin.gun || pin.barShift == 0.f)
        return Vector(0.f, 0.f, 0.f);
    constexpr int n = static_cast<int>(sizeof(kLeverModels) / sizeof(kLeverModels[0]));
    const int c = pin.model - kHandCtlTuneBase;
    const int section = pin.tram ? (pin.model == kYellowTramTuneIndex ? FingerFit::kYellowTramBar : FingerFit::kTramBar)
        : c >= 0 && c < kHandCtlModelCount ? kHandCtlModels[c].hold.section
        : pin.model >= 0 && pin.model < n ? kLeverModels[pin.model].hold.section : -1;
    // The bar's line, the way barShift counts. A tram's is given toward each hand's thumb (HeldDoorForDraw).
    const Vector line = pin.tram && now ? (h == 0 ? now->bar * -1.f : now->bar) : pin.leverDraw && now ? now->line : pin.leverLine;
    if (side && ez)
        *side = line.Dot(*ez) >= 0.f ? pin.barShift : -pin.barShift;
    return line * (FingerFit::PairOffset(section) * pin.barShift);
}

// The part of a held lever, wheel or knob the glove closes round, as drawn now
// (vr_finger_fit.h). False: no outline for it (door levers, mounted guns, wheels with
// no known model), the glove takes the fixed grip (LadderRungGrip).
bool VR::GloveHandle(bool physicalLeft, FingerFit::Handle& out) const
{
    const int h = physicalLeft ? 0 : 1;
    const ValvePin& pin = ValvePinForDraw(h);
    if (const LadderPin& bar = BarPinForDraw(h); bar.valid)
    {
        // The jammed crowbar's shaft: a round bar 1.25 u thick (w_crowbar).
        const auto to = [](const Vector& v) { return FingerFit::V3{ v.x, v.y, v.z }; };
        out = FingerFit::Handle{};
        out.section = FingerFit::kRungRound;
        out.sx = out.sy = 1.25f;
        out.o = to(bar.rung);
        out.ez = FingerFit::Unit(to(bar.axis));
        out.ey = FingerFit::Unit(FingerFit::Cross(out.ez, to(bar.out)));
        out.ex = FingerFit::Cross(out.ey, out.ez);
        return bmvr::g_LadderHandWrap && FingerFit::Len(out.ey) > 0.5f;
    }
    if (const LadderPin& rung = LadderPinForDraw(h); !pin.valid && rung.valid && rung.hasAxis)
        return bmvr::g_LadderHandWrap && bmvr::ladders::RungHandle(rung.model, rung.rung, rung.axis, rung.out, rung.face, out);
    if (!pin.valid || pin.gun || !bmvr::g_LadderHandWrap || (!pin.door && !bmvr::PhysicalValvesOrLevers()))
        return false;
    auto v3 = [](const Vector& v) { return FingerFit::V3{ v.x, v.y, v.z }; };
    out = FingerFit::Handle{};
    if (pin.door)
    {
        const DoorModel& dm = DoorModelRow(pin.model - kDoorTuneBase);
        HeldDoorPose now;
        if (dm.hold.section < 0 || (dm.holdSide >= 0 && pin.doorSide != dm.holdSide) || !HeldDoorForDraw(h, now))
            return false;
        const FingerFit::V3 face = FingerFit::Unit(v3(now.out)), up = FingerFit::Unit(v3(now.bar));
        out.section = dm.hold.section;
        if (out.section == FingerFit::kDoorEdge && !EdgeRound(now.grip - now.hinge, now.bar, now.out, physicalLeft))
            out.section = FingerFit::kDoorEdgeFar;
        out.ez = FingerFit::Unit(up + face * dm.hold.lean);
        out.ey = FingerFit::Unit(FingerFit::Cross(out.ez, face));
        out.ex = FingerFit::Cross(out.ey, out.ez);
        out.o = v3(now.grip) + face * dm.hold.out + out.ey * dm.hold.side + up * dm.hold.up;
        FingerFit::AddStand(out, 1.f);
        return true;
    }
    if (!pin.lever)
    {
        const Vector axis = pin.wheelAxis;
        if (axis.LengthSqr() < 0.25f)
            return false;
        if (pin.knob)
        {
            // Its ridge (tangent), out of the face toward the player.
            Vector ridge = pin.tangent - pin.front * pin.tangent.Dot(pin.front);
            if (VectorNormalize(ridge) < 0.5f)
                return false;
            out.section = pin.twist ? FingerFit::kTwistBar : FingerFit::kDial;
            out.o = v3(pin.hub);
            out.ex = v3(pin.front);
            out.ez = v3(ridge);
            out.ey = FingerFit::Cross(out.ez, out.ex);
            if (pin.twist)
                out.o = out.o + out.ex * 0.08f;
            return true;
        }
        Vector radial = pin.rim - pin.hub;
        radial -= axis * radial.Dot(axis);
        if (pin.rimLine < 3.f || VectorNormalize(radial) < 1.f)
            return false;
        out.section = FingerFit::kWheelRim;
        out.o = v3(pin.hub + radial * pin.rimLine);
        out.ex = v3(radial);
        out.ey = v3(axis);
        out.ez = FingerFit::Cross(out.ex, out.ey);
        out.ring = pin.rimLine;
        out.sx = std::clamp(pin.rimOut / 1.5f, 0.6f, 2.f);   // the outline is bms_valvewheel's (rim 1.5 out, 1 thick)
        out.sy = std::clamp(pin.rimHalf, 0.6f, 2.f);
        return true;
    }
    // How far off the bar's middle, in the outline's own direction (its ez).
    auto pairSide = [&](const HeldDoorPose* now) {
        const Vector ez(out.ez.x, out.ez.y, out.ez.z);
        float side = 0.f;
        LeverPairShift(h, now, &side, &ez);
        return side;
    };
    Vector grip = pin.rim, f = pin.hF, r = pin.hR, u = pin.hU;
    HeldDoorPose drawn;
    if (pin.tram || pin.cart || pin.leverDraw)
    {
        HeldDoorPose& now = drawn;
        if (!HeldDoorForDraw(h, now))
            return false;
        grip = now.grip;
        if (pin.cart)
        {
            // A round bar 2.1 u thick (crystal_cart), no post: each hand has its own.
            out.section = FingerFit::kYellowTramBar;
            out.sx = out.sy = 0.92f;
            out.ex = FingerFit::Unit(v3(now.out));
            out.ez = FingerFit::Unit(v3(now.bar));
            out.ey = FingerFit::Cross(out.ez, out.ex);
            out.o = v3(grip);
            return true;
        }
        if (pin.tram)
        {
            const bool yellow = pin.model == kYellowTramTuneIndex;
            out.section = yellow ? FingerFit::kYellowTramBar : FingerFit::kTramBar;
            out.ex = FingerFit::Unit(v3(now.out));
            out.ez = FingerFit::Unit(v3(now.bar));
            out.ey = FingerFit::Cross(out.ez, out.ex);
            out.o = v3(grip);
            if (!yellow)
                out.o = out.o + out.ex * 0.115f + out.ey * -0.03f;
            FingerFit::AddStand(out, pairSide(&now));
            return true;
        }
        QAngle::AngleVectors(now.ang, &f, &r, &u);
    }
    if (const int c = pin.model - kHandCtlTuneBase; c >= 0 && c < kHandCtlModelCount && f.LengthSqr() > 0.5f)
    {
        const HandCtlModel& m = kHandCtlModels[c];
        if (m.hold.section < 0)
            return false;
        if (m.hold.section != FingerFit::kPlungerBar && m.hold.section != FingerFit::kDoorLever)
        {
            auto dir = [&](const float (&d)[3]) { return FingerFit::Unit(v3(f * d[0] - r * d[1] + u * d[2])); };
            out.section = m.hold.section;
            out.ez = dir(m.bar);
            out.ex = dir(m.out);
            if (fabsf(FingerFit::Dot(out.ex, out.ez)) > 0.9f)
                out.ex = v3(f);   // a ball held along its rod: any way round
            out.ey = FingerFit::Cross(out.ez, out.ex);
            out.o = v3(grip) + out.ex * m.hold.x + out.ey * m.hold.y + out.ez * m.hold.z;
            FingerFit::AddStand(out, 1.f);
            return true;
        }
        // Prop axes: f = x, r = -y, u = z. These two have their bar along y.
        const bool plunger = m.hold.section == FingerFit::kPlungerBar;
        const float face = (grip - pin.pivot).Dot(f) >= 0.f ? 1.f : -1.f;   // Latch: which face of the door
        out.section = plunger ? FingerFit::kPlungerBar : FingerFit::kDoorLever;
        out.ex = v3(f * (plunger ? -1.f : face));
        out.ey = v3(u);
        out.ez = FingerFit::Cross(out.ex, out.ey);
        out.o = v3(grip) + (plunger ? out.ey * 0.02f : out.ex * 0.29f + out.ey * 0.01f);
        FingerFit::AddStand(out, plunger ? pairSide(nullptr) : -face);   // the leg into the door is toward the prop's +y
        return true;
    }
    constexpr int n = static_cast<int>(sizeof(kLeverModels) / sizeof(kLeverModels[0]));
    if (pin.model < 0 || pin.model >= n || f.LengthSqr() < 0.5f)
        return false;
    const LeverModel& lm = kLeverModels[pin.model];
    if (lm.hold.section < 0)
        return false;   // not measured: the fixed grip
    if (lm.hold.section == FingerFit::kThrottleGrip)
    {
        // Leans: no model axis lies along it.
        out.section = lm.hold.section;
        out.ez = FingerFit::Unit(v3(f * lm.barX - r * lm.barY + u * lm.barZ));
        out.ex = FingerFit::Unit(FingerFit::Cross(out.ez, v3(u)));
        out.ey = FingerFit::Cross(out.ez, out.ex);
        out.o = v3(grip) + out.ex * lm.hold.x + out.ey * lm.hold.y;
        FingerFit::AddStand(out, 1.f);
        return true;
    }
    const Vector axes[3] = { f, r * -1.f, u };
    const float size = lm.xen ? std::max(1.f, bmvr::g_XenLeverLength) : 1.f;
    out.section = lm.hold.section;
    out.ex = v3(axes[lm.hold.ex]);
    out.ey = v3(axes[lm.hold.ey]);
    out.ez = FingerFit::Cross(out.ex, out.ey);
    out.sx = out.sy = size;
    out.o = v3(grip) + out.ex * (lm.hold.x * size) + out.ey * (lm.hold.y * size);
    if (FingerFit::PairOffset(out.section) > 0.f)
        FingerFit::AddStand(out, pairSide(pin.leverDraw ? &drawn : nullptr));
    return true;
}

int VR::ValveObjectCaps(const void* ent, int caps)
{
    constexpr int kUseCaps = 0x10 | 0x20 | 0x40;   // FCAP_IMPULSE_USE | FCAP_CONTINUOUS_USE | FCAP_ONOFF_USE
    if (!ent || !(caps & kUseCaps))
        return caps;
    const int n = g_HandOnlyCount.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i)
        if (g_HandOnly[i].load(std::memory_order_relaxed) == ent)
        {
            const int kind = g_HandOnlyKind[i].load(std::memory_order_relaxed);
            if (!bmvr::HandOnlyMode(kind == 1 ? bmvr::g_LeversBy : bmvr::g_ValvesBy))
                return caps;
            static const void* s_logged = nullptr;
            if (s_logged != ent)
            {
                s_logged = ent;
                Game::logMsg("Valve: Use button off for %p (caps 0x%X -> 0x%X; by hand only)",
                    ent, caps, caps & ~kUseCaps);
            }
            return caps & ~kUseCaps;
        }
    return caps;
}

// Caps without the Use bits, for a thing worked by hand only; `logged` = the caller's last logged entity and count.
struct UseOffLog { const void* ent = nullptr; int count = 0; };
static int CapsWithoutUse(const char* what, const void* ent, int caps, int useCaps, UseOffLog& logged)
{
    if (logged.ent != ent && logged.count < 30)
    {
        ++logged.count;
        logged.ent = ent;
        Game::logMsg("%s: Use button off for %p (caps 0x%X -> 0x%X; by hand only)", what, ent, caps, caps & ~useCaps);
    }
    return caps & ~useCaps;
}

int VR::ButtonObjectCaps(const void* ent, int caps)
{
    constexpr int kUseCaps = 0x10 | 0x20 | 0x40;   // as ValveObjectCaps
    if (ent && ent == g_JammedCrowbarNear.load(std::memory_order_acquire))
        return caps & ~kUseCaps;
    if (!bmvr::HandOnlyMode(bmvr::g_ButtonsBy) || !ent || !(caps & kUseCaps))
        return caps;
    const int n = g_HandButtonCount.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i)
        if (g_HandButton[i].load(std::memory_order_relaxed) == ent)
        {
            static UseOffLog s_logged;
            return CapsWithoutUse("Button", ent, caps, kUseCaps, s_logged);
        }
    return caps;
}

int VR::DoorObjectCaps(void* ent, int caps)
{
    constexpr int kUseCaps = 0x10 | 0x20 | 0x40;   // as ValveObjectCaps
    if (!bmvr::HandOnlyMode(bmvr::g_DoorsBy) || !ent || !(caps & kUseCaps))
        return caps;
    const int n = g_HandDoorCount.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i)
        if (g_HandDoor[i].load(std::memory_order_relaxed) == ent)
        {
            const DoorRead r = ReadDoor(ent);
            if (!r.ok || !DoorForHands(r))
                return caps;
            static UseOffLog s_logged;
            return CapsWithoutUse("Door", ent, caps, kUseCaps, s_logged);
        }
    return caps;
}

// The pivot that is its own Use target is a 16x16x28 block reaching 12-14 u
// past the handle (for the body see LeverBlocksBody). The hand
// and gun traces hit it: the glove stopped in mid-air and the gun swung down
// as at a wall (bm_c2a3c, bm_c2a4b, bm_c2a5a; user 2026-12-16). The handle
// and the cover door have collision blocks out in front of the cabinet,
// nowhere near what is drawn (kLeverCover; user 2026-12-17: the hand still
// stopped on the way to those switches).
bool VR::IsLeverBox(const void* clientEnt) const
{
    if (!clientEnt)
        return false;
    const int n = g_LeverBoxCount.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i)
        if (g_LeverBox[i].load(std::memory_order_relaxed) == clientEnt)
        {
            static std::atomic<const void*> s_logged{ nullptr };
            if (s_logged.exchange(clientEnt) != clientEnt)
                Game::logMsg("Physical lever: hand / gun passes a lever's invisible box %p", clientEnt);
            return true;
        }
    return false;
}

bool VR::IsHeldDoor(const void* clientEnt) const
{
    return clientEnt && (g_HeldDoorEnt[0].load(std::memory_order_acquire) == clientEnt
        || g_HeldDoorEnt[1].load(std::memory_order_acquire) == clientEnt);
}

bool VR::HeldDoorFaceToward(const Vector& at, Vector& normal) const
{
    HeldDoorPose p;
    if (!HeldDoorDrawPose(p))
        return false;
    normal = Vector(p.out.x, p.out.y, 0.f);
    if (VectorNormalize(normal) < 0.5f)
        return false;
    if ((at - p.hinge).Dot(normal) < 0.f)
        normal = normal * -1.f;
    return true;
}

// Small push buttons: the Use box is an invisible brush in front of / around
// the drawn button (483 of the 486 small finger buttons in Black Mesa have no
// drawn face; the other three are 1..5 u thick lift buttons). The hand
// stopped at its face, well short of the button (user 2026-12-18). The
// finger now goes in; the press comes ButtonPressDepth inside the box.
bool VR::IsButtonBox(const void* clientEnt) const
{
    if (!clientEnt)
        return false;
    const int n = g_ButtonBoxCount.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i)
        if (g_ButtonBox[i].load(std::memory_order_relaxed) == clientEnt)
        {
            static std::atomic<const void*> s_logged{ nullptr };
            if (s_logged.exchange(clientEnt) != clientEnt)
                Game::logMsg("Physical button: hand / gun passes a push button's Use box %p", clientEnt);
            return true;
        }
    return false;
}

bool VR::HandAtPhysicalValve(int hand, const Vector& world) const
{
    if (hand < 0 || hand > 1)
        return false;
    if (m_ValvePin[hand].valid || m_BarPin[hand].valid)
        return true;
    if (bmvr::LeversByHand() && bmvr::g_PhysicalTramLever && TramLever::HandDist(hand) < 16.f)
        return true;
    if (MountedGun::Pose g; MountedGun::Now(g) && g.Near(world, 16.f))
        return true;
    if (PushCart::Pose c; PushCart::Now(c) && ((world - c.handle[0]).LengthSqr() < 16.f * 16.f || (world - c.handle[1]).LengthSqr() < 16.f * 16.f))
        return true;
    std::lock_guard<std::mutex> lock(g_Shared.lock);
    for (const ValveInfo& v : g_Shared.infos)
    {
        if (v.lever)
        {
            if ((world - v.grip).LengthSqr() < 16.f * 16.f)
                return true;
            continue;
        }
        Vector d = world - v.origin;
        const float along = d.Dot(v.axis);
        d -= v.axis * along;
        if (d.Length() < v.radius + 8.f && fabsf(along) < v.depth + 12.f)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Lever grip tuning per handle model (DEBUG "LEVER GRIP TUNING" rows, like
// the ladder grip rows): VR/lever_grip.txt ("model out_cm along_cm roll_deg
// tilt_deg curl"), for the last lever held. User 2026-12-07: the fist did not
// sit right round the power switch handle; wants palm/roll tunables.
namespace lever_tune
{
    std::mutex g_Lock;
    std::map<std::string, Grip> g_Grip;
    bool g_Loaded = false;
    std::atomic<int> g_HeldModel{ -1 };

    std::string Path() { return bmvr::VrFilePath("lever_grip.txt"); }
    constexpr const char* kHandFrameMarker = "hand frame";   // since 2026-12-08: out/toward = fist shift in the hand's frame

    const char* Name(int model)
    {
        constexpr int n = static_cast<int>(sizeof(kLeverModels) / sizeof(kLeverModels[0]));
        static_assert(n <= kGunTuneIndex && kGunTuneIndex < kTramTuneIndex && kYellowTramTuneIndex < kDoorTuneBase, "kDoorTuneBase must stay past kLeverModels");
        if (model == kTramTuneIndex)
            return TramLever::kModel;
        if (model == kYellowTramTuneIndex)
            return TramLever::kYellowModel;
        if (model == kGunTuneIndex)
            return MountedGun::kTuneName;
        if (model >= kDoorTuneBase && model < kDoorTuneBase + kDoorModelCount)
            return kDoorModels[model - kDoorTuneBase].tune;   // door handles (PhysicalDoors) tune like levers, one key per handle mesh
        if (model >= kDoorTuneBase + kMadeDoorBase)
            return DoorModelRow(model - kDoorTuneBase).tune;
        if (model >= kHandCtlTuneBase && model < kHandCtlTuneBase + kHandCtlModelCount)
            return kHandCtlModels[model - kHandCtlTuneBase].tune;
        return model >= 0 && model < n ? kLeverModels[model].name : nullptr;
    }

    bool IsStick(const std::string& name)
    {
        for (const LeverModel& lm : kLeverModels)
            if (name == lm.name)
                return lm.stick;
        return false;
    }

    // Built-in tuning (the user's headset values; power switch 2026-12-08 on
    // Office Complex, retuned the same day); the file overrides. Also what the DEBUG rows count as
    // unchanged and "Reset tab" puts back.
    Grip Builtin(const char* name)
    {
        // Hand frame (2026-12-08): out = fist toward its knuckles, toward =
        // toward the wrist; then along the bar, turn, tilt, curls, thumb in,
        // bar line out / across (handle frame).
        // Handles with an outline (LeverModel::hold) use only turn and tilt of
        // these: the hand's place and its fingers are fitted (vr_finger_fit.h).
        if (name && !strcmp(name, "faf_lever_handle.mdl"))
            return Grip{ 0.5f, -1.f, 0.f, 0.f, 20.f, 0.45f, 0.25f, 30.f, 1.5f, 0.f };   // power / lift switches (user's headset tuning 2026-12-08, hand frame + bar line)
        if (name && !strcmp(name, "jumpplatform_lever.mdl"))
            return Grip{ 0.f, 0.f, 0.5f, 0.f, 10.f, 0.10f, 0.15f, 25.f };     // Xen jump-platform levers
        for (const char* n : { "panel_leverhandle001a.mdl", "prison_throwswitchlever001.mdl", "c1a2c_fridgelever_lever.mdl", "blastingkit01_blastingmachine_handle.mdl" })
            if (name && !strcmp(name, n))
                return Grip{ 0.f, 0.f, 0.f, 0.f, 10.f };
        // Door lever handles: door01_left's tuning for all (the same kind of
        // bar); rust_heavy_door and bs_metaldoor01 get their own key to tune.
        if (name && (!strcmp(name, "door01_left.mdl") || !strcmp(name, "rust_heavy_door_001a.mdl") || !strcmp(name, "bs_metaldoor01.mdl")))
            return Grip{ -1.f, -1.f, -1.5f, 0.f, 0.f, 0.35f, 0.65f, 25.f, -0.5f, 0.f, 0.f, 0.f };   // door lever handle (user's headset tuning 2026-12-18, both faces)
        if (name && (!strcmp(name, TramLever::kModel) || !strcmp(name, TramLever::kYellowModel)))
            return Grip{ 0.f, -1.5f, 0.f, 0.f, 20.f, 0.30f, 0.10f, 30.f };   // rail tram lever (user's headset tuning 2026-12-22)
        return Grip{};
    }

    void Load()
    {
        if (g_Loaded)
            return;
        g_Loaded = true;
        for (const LeverModel& lm : kLeverModels)
            g_Grip[lm.name] = Builtin(lm.name);
        for (const DoorModel& dm : kDoorModels)
            g_Grip[dm.tune] = Builtin(dm.tune);
        for (const HandCtlModel& hc : kHandCtlModels)
            if (hc.tune)
                g_Grip[hc.tune] = Builtin(hc.tune);
        g_Grip[TramLever::kModel] = Builtin(TramLever::kModel);
        g_Grip[TramLever::kYellowModel] = Builtin(TramLever::kYellowModel);
        g_Grip[MountedGun::kTuneName] = Builtin(MountedGun::kTuneName);
        std::ifstream in(Path());
        std::string line;
        int n = 0, converted = 0;
        bool handFrame = false;     // file written in the hand frame (header marker)
        while (in && std::getline(in, line))
        {
            if (!line.empty() && line[0] == '#' && line.find(kHandFrameMarker) != std::string::npos)
                handFrame = true;
            if (line.empty() || line[0] == '#')
                continue;
            char key[128]{};
            float v[12]{};
            const int got = sscanf_s(line.c_str(), "%127s %f %f %f %f %f %f %f %f %f %f %f %f", key, static_cast<unsigned>(sizeof(key)),
                &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11]);
            Grip g;
            if (got >= 8)
                g = Grip{ v[0], v[1], v[2], v[3], v[4], v[5], v[6], got >= 9 ? v[7] : 0.f, got >= 11 ? v[8] : 0.f, got >= 11 ? v[9] : 0.f,
                    got >= 13 ? v[10] : 0.f, got >= 13 ? v[11] : 0.f };
            else if (got == 6)
            {
                // Old file (2e5b14e): out along roll tilt curl. Out was toward
                // the player; along ran up the Xen stick / right on bars.
                const bool stick = IsStick(key);
                g = Grip{ -v[0], stick ? v[1] : 0.f, stick ? 0.f : v[1], v[2], v[3], v[4], -1.f, 0.f };
            }
            else
                continue;
            if (!handFrame)
            {
                // Handle- or view-frame offsets do not map onto the hand's
                // frame: out / toward start at 0 (along, angles, curls kept).
                g.out = 0.f;
                g.toward = 0.f;
                ++converted;
            }
            g_Grip[key] = g;
            ++n;
        }
        Game::logMsg("Lever grip tuning: %d lever models from %s%s", n, Path().c_str(),
            converted ? " (old out/toward offsets reset: they are in the hand's frame now)" : "");
    }

    void Save()
    {
        std::ofstream out(Path(), std::ios::trunc);
        if (!out)
            return;
        out << "# Lever grip tuning (VR panel DEBUG rows), per lever handle model:\n";
        out << "# " << kHandFrameMarker << ": model knuckles_cm(fist toward its knuckles) wrist_cm(fist toward the wrist) along_cm(along the bar) roll_deg tilt_deg fingers_curl thumb_curl (curls 0..1, -1 = default) thumb_in_deg bar_out_cm(bar line toward the handle's end) bar_across_cm bar_tilt_deg bar_turn_deg\n";
        for (const auto& kv : g_Grip)
            out << kv.first << " " << kv.second.out << " " << kv.second.toward << " " << kv.second.along << " " << kv.second.roll << " "
                << kv.second.tilt << " " << kv.second.curl << " " << kv.second.thumb << " " << kv.second.thumbSwing << " "
                << kv.second.barOut << " " << kv.second.barAcross << " " << kv.second.barTilt << " " << kv.second.barTurn << "\n";
    }

    void NoteHeld(int model)
    {
        if (model >= 0)
            g_HeldModel.store(model, std::memory_order_relaxed);
    }

    Grip For(int model)
    {
        const char* name = Name(model);
        std::lock_guard<std::mutex> lock(g_Lock);
        Load();
        auto it = name ? g_Grip.find(name) : g_Grip.end();
        return it != g_Grip.end() ? it->second : Grip{};
    }
}

bool bmvr::LeverGripRowDefault(const float* f, float& def)
{
    if (!f)
        return false;
    const lever_tune::Grip g = lever_tune::Builtin(lever_tune::Name(lever_tune::g_HeldModel.load(std::memory_order_relaxed)));
    const float fingers = g.curl >= 0.f ? g.curl : g_LadderGripCurl;   // as SyncLeverGripRows shows them
    if (f == &g_LeverTuneOutCm) def = g.out;
    else if (f == &g_LeverTuneTowardCm) def = g.toward;
    else if (f == &g_LeverTuneAlongCm) def = g.along;
    else if (f == &g_LeverTuneRollDeg) def = g.roll;
    else if (f == &g_LeverTuneTiltDeg) def = g.tilt;
    else if (f == &g_LeverTuneCurl) def = fingers;
    else if (f == &g_LeverTuneThumbCurl) def = g.thumb >= 0.f ? g.thumb : fingers;
    else if (f == &g_LeverTuneThumbSwingDeg) def = g.thumbSwing;
    else if (f == &g_LeverTuneBarOutCm) def = g.barOut;
    else if (f == &g_LeverTuneBarAcrossCm) def = g.barAcross;
    else if (f == &g_LeverTuneBarTiltDeg) def = g.barTilt;
    else if (f == &g_LeverTuneBarTurnDeg) def = g.barTurn;
    else return false;
    return true;
}

bool bmvr::IsXenLeverModel(int model)
{
    return model >= 0 && model < static_cast<int>(sizeof(kLeverModels) / sizeof(kLeverModels[0])) && kLeverModels[model].xen;
}

void VR::SyncLeverGripRows()
{
    constexpr int kN = 12;
    const int model = lever_tune::g_HeldModel.load(std::memory_order_relaxed);
    const char* name = lever_tune::Name(model);
    static int s_model = -2;
    static float s_v[kN]{};
    float* rows[kN] = { &bmvr::g_LeverTuneOutCm, &bmvr::g_LeverTuneTowardCm, &bmvr::g_LeverTuneAlongCm, &bmvr::g_LeverTuneRollDeg,
        &bmvr::g_LeverTuneTiltDeg, &bmvr::g_LeverTuneCurl, &bmvr::g_LeverTuneThumbCurl, &bmvr::g_LeverTuneThumbSwingDeg,
        &bmvr::g_LeverTuneBarOutCm, &bmvr::g_LeverTuneBarAcrossCm, &bmvr::g_LeverTuneBarTiltDeg, &bmvr::g_LeverTuneBarTurnDeg };
    if (model != s_model)
    {
        // New lever model held: the rows show its values.
        s_model = model;
        const lever_tune::Grip g = lever_tune::For(model);
        const float fingers = g.curl >= 0.f ? g.curl : bmvr::g_LadderGripCurl;
        const float v[kN] = { g.out, g.toward, g.along, g.roll, g.tilt, fingers, g.thumb >= 0.f ? g.thumb : fingers, g.thumbSwing, g.barOut, g.barAcross, g.barTilt, g.barTurn };
        for (int i = 0; i < kN; ++i)
            s_v[i] = *rows[i] = v[i];
        return;
    }
    if (!name)
        return;
    bool changed = false;
    for (int i = 0; i < kN; ++i)
        changed |= *rows[i] != s_v[i];
    if (!changed)
        return;
    for (int i = 0; i < kN; ++i)
        s_v[i] = *rows[i];
    std::lock_guard<std::mutex> lock(lever_tune::g_Lock);
    lever_tune::Load();
    lever_tune::g_Grip[name] = lever_tune::Grip{ s_v[0], s_v[1], s_v[2], s_v[3], s_v[4], s_v[5], s_v[6], s_v[7], s_v[8], s_v[9], s_v[10], s_v[11] };
    lever_tune::Save();
    Game::logMsg("Lever grip tune %s: bar line tilt %+.1f turn %+.1f deg, out %+.2f across %+.2f, fist knuckles %+.1f wrist %+.1f, along %+.1f cm, roll %+.0f tilt %+.0f deg, fingers %.2f thumb %.2f in %+.0f deg",
        name, s_v[10], s_v[11], s_v[8], s_v[9], s_v[0], s_v[1], s_v[2], s_v[3], s_v[4], s_v[5], s_v[6], s_v[7]);
}

// ---------------------------------------------------------------------------
// Push buttons by finger (bmvr::ButtonsByHand(), beta; small buttons only,
// big Use boxes only at known drawn buttons, ModelZones): an empty hand near a
// usable func_button points its index finger (glove pose: vr_hands.cpp,
// ButtonPointAmount); the fingertip ButtonPressDepth inside the button's box
// presses it once (the button's own Use input, as a Use press would) with a
// short buzz, and again only after the tip has left the box. Nearly all of
// them are an invisible Use box over the drawn button, which the hands pass
// (VR::IsButtonBox). The Use button still works them.
// Health / HEV chargers (palm resting on them = Use held) are always on, not
// part of the button toggle (user 2026-12-15: a charger is no button).
namespace
{
    constexpr int kSfButtonUseActivates = 1024;   // SF_BUTTON_USE_ACTIVATES
    constexpr float kButtonMaxHu = 64.f;          // larger Use boxes (fire doors, whole machines) are not push buttons;
                                                  // was 32, which left out the big red buttons (bm_c2a2a bridge_button
                                                  // 15x46x46, plungers, call boxes; user 2026-12-12). Lever reach boxes
                                                  // (4..6 x 26..28 x 33..34) are left out by LeverButtons instead.
    constexpr float kButtonNearHu = 160.f;        // buttons published to the client within this of the player
    constexpr float kPointHu = 10.f;              // hand this close to a button's box: the finger points
    constexpr float kPointOutHu = 16.f;           // ... and keeps pointing until this far (hysteresis)
    constexpr ULONGLONG kPointHoldMs = 300;        // ... and for at least this long
    constexpr float kPressMarginHu = 1.f;         // fingertip this far outside the box already presses
    constexpr float kRearmHu = 3.f;               // tip this far outside the box again: the next touch presses again
    constexpr float kRearmGapHu = 2.f;            // fingertip this far back from its press depth: the next push presses again
    constexpr float kTipFallbackHu = 6.f;         // fingertip along the controller's forward when no glove pose is published
    constexpr float kKnockSpeedCmS = 25.f;        // a fist into what is knocked on (ButtonInfo::fist), headset tuning pending
    constexpr float kBigButtonHu = 32.f;          // a side over this: big Use box, pressed only at known drawn buttons in it (ModelZones);
                                                  // a slam zone there takes a flat hand's palm on a quick move (ButtonSlamSpeed)

    struct ButtonInfo
    {
        int index = 0;
        Vector origin{}, f{}, r{}, u{};   // world = origin + f*x - r*y + u*z (Source entity axes)
        float mn[3]{}, mx[3]{};
        bool locked = false;
        bool big = false;   // flat hand + palm, quick move (kBigButtonHu)
        bool hold = false;  // health/HEV charger: flat hand, palm resting on it = Use held (no speed)
        int panel = 0;      // ... with a front of its own (vr_charger_front.h): 1 health, 2 HEV; 0 = none (a retro charger)
        bool smash = false; // breakable vent cover / grate: flat hand (or the held gun), quick move = TakeDamage (big too)
        bool glass = false; // ... a fire box's pane: as hard to break as a window (vr_glass_smash.cpp)
        bool sunk = false;    // drawn behind the collision (buttonmodels::Model::sunk)
        bool passBox = false; // a zone at a drawn button: the hands pass the button's own (larger) Use box (VR::IsButtonBox)
        bool item = false;    // something to take (Calhoun's uniform, bs_c1m0a): the open hand reaches for it, no pointing finger
        bool recess = false;  // drawn button in a recess, front = +y (buttonmodels::Model::recess)
        Vector top{};         // the drawn button's own top: outward normal (world), a point on it; 0 = the box's faces
        Vector topAt{};
        bool face = false;    // pressed at that top's plane, not at the box's faces (buttonmodels::Model::face)
        bool fist = false;    // big, knocked on with a fist (buttonmodels::Model::fist)
        bool spent = false;   // client only: gone from the game while a hand was still on it (the microwave after its press)
    };
    // A vent smash, client -> server: where the palm / gun hit it and the push direction.
    struct VentSmash
    {
        int index = 0;
        Vector pos{}, dir{};
        float speedCmS = 0.f;
        bool gun = false;
    };
    struct ButtonShared
    {
        std::mutex lock;
        std::vector<ButtonInfo> infos;
        std::vector<int> presses;         // client -> server: Use these this tick
        std::vector<int> holds;           // client -> server: chargers a palm rests on (Use every tick)
        std::vector<VentSmash> smashes;   // client -> server: vents hit this tick (TakeDamage)
    } g_Buttons;
    constexpr float kChargerMaxHu = 96.f;   // a charger's model box side at most this

    bool IsBigButton(const ButtonInfo& b)
    {
        for (int k = 0; k < 3; ++k)
            if (b.mx[k] - b.mn[k] > kBigButtonHu)
                return true;
        return false;
    }

    // How far p is in front of a button pressed at its top's plane (ButtonInfo::face); below 0 behind it, and for the others.
    float InFrontOfFace(const ButtonInfo& b, const Vector& p)
    {
        return b.face ? (p - b.topAt).Dot(b.top) : -1e9f;
    }

    // Distance from p to the button's box (0 inside).
    float ButtonDistance(const ButtonInfo& b, const Vector& p)
    {
        const Vector d = p - b.origin;
        const float l[3] = { d.Dot(b.f), -d.Dot(b.r), d.Dot(b.u) };
        float sq = 0.f;
        for (int k = 0; k < 3; ++k)
        {
            const float o = l[k] < b.mn[k] ? b.mn[k] - l[k] : (l[k] > b.mx[k] ? l[k] - b.mx[k] : 0.f);
            sq += o * o;
        }
        return std::max(sqrtf(sq), InFrontOfFace(b, p));
    }

    // How far p is inside the button's box (distance to its nearest face;
    // minus the distance to the box when outside).
    float ButtonDepth(const ButtonInfo& b, const Vector& p)
    {
        const Vector d = p - b.origin;
        const float l[3] = { d.Dot(b.f), -d.Dot(b.r), d.Dot(b.u) };
        float in = -InFrontOfFace(b, p);
        if (in < 0.f)
            return -ButtonDistance(b, p);
        for (int k = 0; k < 3; ++k)
        {
            if (l[k] < b.mn[k] || l[k] > b.mx[k])
                return -ButtonDistance(b, p);
            in = std::min(in, std::min(l[k] - b.mn[k], b.mx[k] - l[k]));
        }
        return in;
    }

    // How fast a point at p that moves by `move` a second goes into the button's box, by its nearest surface.
    float SpeedInto(const ButtonInfo& b, const Vector& p, const Vector& move)
    {
        constexpr float kSec = 0.02f;
        return (ButtonDepth(b, p) - ButtonDepth(b, p - move * kSec)) / kSec;
    }

    // Press depth for this button: the row, at most just short of the
    // middle of its thinnest side (a deeper point can not be reached). A
    // zone at a drawn button (passBox) is that button's surface, not an
    // invisible box in front of it: pressed as soon as the tip is in.
    constexpr float kDrawnPressHu = 0.3f;
    float ButtonPressDepth(const ButtonInfo& b, float ucm)
    {
        if (b.passBox)
            return std::min(bmvr::g_ButtonPressDepthCm * ucm, kDrawnPressHu);
        float thin = 1e9f;
        for (int k = 0; k < 3; ++k)
            thin = std::min(thin, b.mx[k] - b.mn[k]);
        return std::min(bmvr::g_ButtonPressDepthCm * ucm, std::max(0.f, thin * 0.5f - 0.25f));
    }

    // Any entity's box (origin, axes, collision mins/maxs) into b; false
    // when unreadable or larger than maxHu on a side.
    bool ReadBox(void* ent, const void* map, ButtonInfo& b, float maxHu)
    {
        int mnOff = -1, mxOff = -1;
        float ang[3]{};
        if (!ReadBytes(ent, FieldOf(map, "m_vecAbsOrigin", kFieldPositionVector), &b.origin, 12)
            || !ReadBytes(ent, FieldOf(map, "m_angAbsRotation", kFieldVector), ang, 12)
            || !CollisionOf(map, mnOff, mxOff) || !ReadBytes(ent, mnOff, b.mn, 12) || !ReadBytes(ent, mxOff, b.mx, 12))
            return false;
        for (int k = 0; k < 3; ++k)
            if (!std::isfinite(b.mn[k]) || !std::isfinite(b.mx[k]) || b.mx[k] - b.mn[k] < 0.f || b.mx[k] - b.mn[k] > maxHu)
                return false;
        QAngle::AngleVectors(QAngle(ang[0], ang[1], ang[2]), &b.f, &b.r, &b.u);
        return std::isfinite(b.origin.x) && std::isfinite(b.origin.y) && std::isfinite(b.origin.z);
    }

    // A usable func_button's own box (any size: callers check it).
    // Blue Shift's retina scanners (Azure Sheep's too): a bare box the game turns while Use is held, 90 degrees at 77 a
    // second. In Black Mesa a scanner is a push button of the same size that scans by itself after one press; here one
    // finger press holds Use until the scan is through (user 2026-12-25). Longer holds (cargo locks, 7.5 s) and the
    // interceptor's large box stay on the Use button; retro chargers take the palm (IsCharger).
    constexpr float kScanMaxS = 2.f;
    bool IsScanner(Game* game, void* ent, const void* map, float* seconds = nullptr)
    {
        if (!IsValveClass(map))
            return false;
        ResolveFields(map);
        if (!g_Fields.ok)
            return false;
        const WheelState w = ReadWheel(ent);
        float speed = 0.f;
        ButtonInfo b;
        if (!w.ok || !(w.spawnflags & kSfUseActivates) || !ReadBytes(ent, g_Fields.speed, &speed, 4) || !(speed > 1.f)
            || w.moveDist / speed > kScanMaxS || !ReadBox(ent, map, b, kButtonMaxHu) || IsBigButton(b) || CarriesAnyModel(game, ent, map))
            return false;
        if (seconds)
            *seconds = w.moveDist / speed;
        return true;
    }

    bool NameHas(void* ent, const void* map, const char* part)
    {
        const char* name = nullptr;
        return ReadBytes(ent, FieldOf(map, "m_iName", kFieldString), &name, 4) && name && SafeString(name).find(part) != std::string::npos;
    }

    // The scanner beside bs_c3m2c / bs_c4m3a's sliding doors: a small sliding brush door that opens by Use, OnOpen opens
    // the real ones (proto_mainroom_slidedoor_retinal, the only two on all maps). By name: sinks, padlocks and keypads
    // are built the same way.
    bool IsDoorScanner(void* ent, const void* map)
    {
        constexpr int kSfDoorUseOpens = 0x100;
        int flags = 0;
        ButtonInfo b;
        return ClassIs(map, "CBaseDoor") && ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4) && (flags & kSfDoorUseOpens)
            && NameHas(ent, map, "retinal") && ReadBox(ent, map, b, kButtonMaxHu) && !IsBigButton(b);
    }

    // What a resting palm works: the health and suit chargers, and Blue Shift's retro health chargers, a bare box of the
    // valve class that wants Use held (bs_retrocharger_btn on five maps; user 2026-12-26).
    bool IsRetroCharger(Game* game, void* ent, const void* map)
    {
        int flags = 0;
        return IsValveClass(map) && ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4) && (flags & kSfUseActivates)
            && NameHas(ent, map, "charger") && !CarriesAnyModel(game, ent, map);
    }
    bool IsCharger(Game* game, void* ent, const void* map)
    {
        return map && (ClassIs(map, "CItem_HealthCharger") || ClassIs(map, "CItem_SuitCharger") || IsRetroCharger(game, ent, map));
    }

    // The lobby's alarm: a red button under the edge of the front desk, part of the map. bm_c1a1b's Use box is just around it,
    // bm_c1a0a's is the whole corner of the desk: the finger gets the first one's there too. People stand in front of it, so
    // the Use button keeps working on it whatever the Buttons row says (user 2027-01-01).
    bool IsLobbyAlarm(void* ent, const void* map)
    {
        return NameHas(ent, map, "func_lobby_alarm");
    }

    // Blue Shift's first gun (bs_c1m0a): the Glock the guard lays on the armory counter is a prop (armory_glock); what gives it
    // is an invisible button that hangs 12 to 17 units above it. The prop is the item to point at (VR::CounterGunButton), its
    // button takes no finger and always works by Use (player report 2027-01-02: "could not be picked up").
    std::atomic<int> g_CounterGunButton{ 0 };
    bool IsCounterGunButton(void* ent, const void* map)
    {
        return ClassIs(map, "CBaseButton") && NameHas(ent, map, "armory_wpn_btn");
    }

    bool ReadButtonAnySize(Game* game, int index, ButtonInfo& out)
    {
        void* ent = game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        if (!map)   // an empty slot
            return false;
        if (IsDoorScanner(ent, map))
        {
            ButtonInfo b;
            b.index = index;
            if (!ReadBox(ent, map, b, kButtonMaxHu))
                return false;
            ReadBytes(ent, FieldOf(map, "m_bLocked", kFieldBoolean), &b.locked, 1);
            out = b;
            return true;
        }
        if (!ClassIs(map, "CBaseButton") && !IsScanner(game, ent, map))
            return false;
        int flags = 0;
        ButtonInfo b;
        b.index = index;
        if (!ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4) || !(flags & kSfButtonUseActivates)
            || !ReadBox(ent, map, b, 1e6f))
            return false;
        if (IsBigButton(b) && IsLobbyAlarm(ent, map))
        {
            constexpr float kMn[3] = { -6.2f, -7.f, -3.f }, kMx[3] = { 1.8f, 3.f, 7.f };   // bm_c1a1b's box from this one's origin
            std::copy(kMn, kMn + 3, b.mn);
            std::copy(kMx, kMx + 3, b.mx);
        }
        ReadBytes(ent, FieldOf(map, "m_bLocked", kFieldBoolean), &b.locked, 1);
        out = b;
        return true;
    }

    bool FitsButton(const ButtonInfo& b)
    {
        for (int k = 0; k < 3; ++k)
            if (b.mx[k] - b.mn[k] > kButtonMaxHu)
                return false;
        return true;
    }

    bool ReadButton(Game* game, int index, ButtonInfo& out)
    {
        ButtonInfo b;
        if (!ReadButtonAnySize(game, index, b) || !FitsButton(b))
            return false;
        out = b;
        return true;
    }

    // ---- Vent smashing (bmvr::g_SmashBy, user 2026-12-21) ----
    // Breakable vent covers (prop_physics bms_vent_*_break.mdl, prop_data
    // health 12) and grates (func_breakable named *vent* / *grate*) break when
    // a flat hand or the held gun hits them quickly: the game's own
    // CBaseEntity::TakeDamage with club damage from the player, as the crowbar
    // does (gibs pushed along the hit, break sound, the map's OnBreak). Only
    // these vents: NPCs and other props never take damage from hands or guns.
    constexpr float kVentMaxHu = 96.f;   // a vent's box side at most this
    // Fire-box glass panes (func_breakable in front of a wgh_firebutton zone,
    // PhysicalButtonServerTick scan): smashed like a vent (user 2026-12-21:
    // break the glass first, then slam the button). Breaking it fires the
    // map's own OnBreak relay, which presses the fire-door button.
    std::vector<int> g_FirePanes;
    constexpr int kPaneMaxHealth = 100;   // scripted unbreakable glass (bm_c1a3a no_return_glass: 666666) is no target

    bool NameHasVent(const char* s)
    {
        char low[96]{};
        size_t i = 0;
        for (; s[i] && i + 1 < sizeof(low); ++i)
            low[i] = static_cast<char>(tolower(static_cast<unsigned char>(s[i])));
        return std::strstr(low, "vent") || std::strstr(low, "grate");
    }

    // A breakable vent the player can damage now (health left, takes damage);
    // its box into out (big + smash). healthOut: its health.
    bool ReadVent(Game* game, int index, ButtonInfo& out, int* healthOut = nullptr)
    {
        void* ent = game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        if (!map)
            return false;
        const bool prop = ClassIs(map, "CPhysicsProp");
        if (!prop && !ClassIs(map, "CBreakable"))
            return false;
        const char* name = nullptr;
        if (!ReadBytes(ent, prop ? FieldOf(map, "m_ModelName", kFieldModelName) : FieldOf(map, "m_iName", kFieldString), &name, 4))
            return false;
        // Most fire-box panes have no name (13 of 18): found by index, before the name is asked for.
        const bool pane = !prop && std::find(g_FirePanes.begin(), g_FirePanes.end(), index) != g_FirePanes.end();
        bool vent = pane;
        if (!vent && name)
        {
            BMVR_TRY { vent = NameHasVent(name); }
            __except (EXCEPTION_EXECUTE_HANDLER) { vent = false; }
        }
        int health = 0;
        unsigned char take = 0;
        if (!vent || !ReadBytes(ent, FieldOf(map, "m_iHealth", kFieldInteger), &health, 4) || health <= 0
            || !ReadBytes(ent, FieldOf(map, "m_takedamage", ServerDataMap::kFieldCharacter), &take, 1) || take == 0)
            return false;
        ButtonInfo b;
        b.index = index;
        if (!ReadBox(ent, map, b, kVentMaxHu))
            return false;
        b.big = b.smash = true;
        b.glass = pane;
        out = b;
        if (healthOut)
            *healthOut = health;
        return true;
    }

    // Push direction of a smash at p: toward the vent's box centre (a palm or
    // gun at the face pushes it in, whichever way the hand came).
    Vector SmashDir(const ButtonInfo& b, const Vector& p)
    {
        const Vector c = b.origin + b.f * ((b.mn[0] + b.mx[0]) * 0.5f) - b.r * ((b.mn[1] + b.mx[1]) * 0.5f)
            + b.u * ((b.mn[2] + b.mx[2]) * 0.5f);
        Vector d = c - p;
        if (VectorNormalize(d) < 0.01f)
            d = b.f;
        return d;
    }

    // CBaseEntity::TakeDamage and the entity's own EHANDLE (offsets.h), checked once.
    using tTakeDamage = int(__thiscall*)(void*, const void*);
    tTakeDamage TakeDamageFn()
    {
        static int s_state = 0;   // 0 unchecked, 1 ok, -1 off
        static tTakeDamage s_fn = nullptr;
        if (s_state == 0)
        {
            s_state = -1;
            const unsigned char* base = reinterpret_cast<const unsigned char*>(GetModuleHandleA("server.dll"));
            static const unsigned char kHead[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x78, 0x57, 0x8B, 0xF9, 0x8B, 0x0D };
            static const unsigned char kTail[] = { 0x85, 0xC9, 0x75, 0x09, 0x33, 0xC0, 0x5F, 0x8B, 0xE5, 0x5D, 0xC2, 0x04, 0x00 };
            static const unsigned char kRefEHandle[] = { 0x8D, 0x81, 0x20, 0x03, 0x00, 0x00, 0xC3 };
            static_assert(Offsets::kServerEntity_RefEHandle == 0x320, "kRefEHandle bytes name +0x320");
            bool match = false;
            if (base)
            {
                BMVR_TRY
                {
                    const unsigned char* f = base + Offsets::kCBaseEntity_TakeDamage_Server;
                    match = std::memcmp(f, kHead, sizeof(kHead)) == 0 && std::memcmp(f + 15, kTail, sizeof(kTail)) == 0
                        && std::memcmp(base + Offsets::kCBaseEntity_GetRefEHandle_Server, kRefEHandle, sizeof(kRefEHandle)) == 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER) { match = false; }
            }
            if (match)
            {
                s_fn = reinterpret_cast<tTakeDamage>(const_cast<unsigned char*>(base) + Offsets::kCBaseEntity_TakeDamage_Server);
                s_state = 1;
            }
            Game::logMsg("Vent smash: server TakeDamage rva 0x%X, GetRefEHandle rva 0x%X %s", Offsets::kCBaseEntity_TakeDamage_Server,
                Offsets::kCBaseEntity_GetRefEHandle_Server, match ? "ok" : "bytes differ: vent smashing off");
            if (!match)
                Game::noteMissingOffset("server TakeDamage (vent smashing)");
        }
        return s_fn;
    }

    // Club damage from the player to the vent at the hit, pushed along dir
    // (the SDK's ImpulseScale: damage x 75 kg x 4). Returns TakeDamage's answer.
    constexpr int kDmgCrush = 1, kDmgClub = 1 << 7;
    // The damage info of that blow. False when the player's handle could not be read.
    bool BlowInfo(unsigned char (&info)[Offsets::kTakeDamageInfoSize], const void* player, const Vector& pos, const Vector& dir,
        float damage, int type)
    {
        auto f32 = [&](int off, float v) { std::memcpy(info + off, &v, 4); };
        auto u32 = [&](int off, uint32_t v) { std::memcpy(info + off, &v, 4); };
        const float force = damage * 75.f * 4.f;
        for (int k = 0; k < 3; ++k)
        {
            f32(0x00 + 4 * k, (&dir.x)[k] * force);
            f32(0x0C + 4 * k, (&pos.x)[k]);
            f32(0x18 + 4 * k, (&pos.x)[k]);
        }
        uint32_t eh = 0;
        if (!ReadBytes(player, Offsets::kServerEntity_RefEHandle, &eh, 4))
            return false;
        u32(0x24, eh);           // inflictor
        u32(0x28, eh);           // attacker
        u32(0x2C, 0xFFFFFFFFu);  // weapon: none
        f32(0x30, damage);
        f32(0x34, damage);
        u32(0x38, 0x7F7FFFFFu);  // base damage: not specified (FLT_MAX)
        u32(0x3C, static_cast<uint32_t>(type));
        u32(0x48, 0xFFFFFFFFu);  // ammo type
        u32(0x58, 0xFFFFFFFFu);  // damage bonus provider: none
        return true;
    }
    int SmashVent(void* ent, void* player, const Vector& pos, const Vector& dir, float damage, int type = kDmgClub)
    {
        tTakeDamage fn = TakeDamageFn();
        alignas(4) unsigned char info[Offsets::kTakeDamageInfoSize]{};
        if (!fn || !ent || !player || !BlowInfo(info, player, pos, dir, damage, type))
            return 0;
        int answer = 0;
        BMVR_TRY { answer = fn(ent, info); }
        __except (EXCEPTION_EXECUTE_HANDLER) { answer = -1; }
        return answer;
    }

    // An office window (func_breakable_surf, glass, not tiles) from its four corners: x = through the pane. Unbroken only,
    // unless brokenToo: a broken one still has the panes nothing has knocked out.
    bool ReadWindow(Game* game, int index, ButtonInfo& out, bool brokenToo = false)
    {
        void* ent = game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        if (!map || !ClassIs(map, "CBreakableSurface"))
            return false;
        bool broken = true;
        int surface = -1;
        unsigned char take = 0;
        Vector ll{}, ul{}, lr{};
        if (!ReadBytes(ent, FieldOf(map, "m_bIsBroken", kFieldBoolean), &broken, 1) || (broken && !brokenToo)
            || !ReadBytes(ent, FieldOf(map, "m_nSurfaceType", kFieldInteger), &surface, 4) || surface != 0
            || !ReadBytes(ent, FieldOf(map, "m_takedamage", ServerDataMap::kFieldCharacter), &take, 1) || take == 0
            || !ReadBytes(ent, FieldOf(map, "m_vLLVertex", kFieldVector), &ll, 12)
            || !ReadBytes(ent, FieldOf(map, "m_vULVertex", kFieldVector), &ul, 12)
            || !ReadBytes(ent, FieldOf(map, "m_vLRVertex", kFieldVector), &lr, 12))
            return false;
        Vector side = lr - ll, up = ul - ll;
        const float w = VectorNormalize(side), h = VectorNormalize(up);
        if (!(w > 1.f && w < 4096.f && h > 1.f && h < 4096.f) || fabsf(side.Dot(up)) > 0.1f)
            return false;
        ButtonInfo b;
        b.index = index;
        b.origin = ll;
        b.f = Vector(side.y * up.z - side.z * up.y, side.z * up.x - side.x * up.z, side.x * up.y - side.y * up.x);
        b.r = side * -1.f;
        b.u = up;
        b.mn[0] = -1.f;
        b.mx[0] = 1.f;
        b.mx[1] = w;
        b.mx[2] = h;
        out = b;
        return true;
    }

    // Any other glass pane (func_breakable): a door's window, a vending machine's front, an angled lab window. "Glass" is
    // also the map editor's first choice, so Xen ledges and a lift's floor have it too: a named one must say what it is,
    // and a thick one (more than a flat pane) is for the caller to check by its texture. Trigger-only ones take no damage.
    constexpr float kGlassMaxHu = 1024.f, kGlassThinHu = 6.f;
    bool ReadGlass(Game* game, int index, ButtonInfo& out, bool& thick, int* healthOut = nullptr)
    {
        void* ent = game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        int material = -1, health = 0;
        unsigned char take = 0;
        if (!map || !ClassIs(map, "CBreakable")
            || !ReadBytes(ent, FieldOf(map, "m_Material", kFieldInteger), &material, 4) || material != 0
            || !ReadBytes(ent, FieldOf(map, "m_iHealth", kFieldInteger), &health, 4) || health <= 0 || health > kPaneMaxHealth
            || !ReadBytes(ent, FieldOf(map, "m_takedamage", ServerDataMap::kFieldCharacter), &take, 1) || take == 0)
            return false;
        const char* name = nullptr;
        if (ReadBytes(ent, FieldOf(map, "m_iName", kFieldString), &name, 4) && name)
            if (const std::string s = SafeString(name); !s.empty() && s.find("glass") == std::string::npos
                && s.find("window") == std::string::npos)
                return false;
        ButtonInfo b;
        b.index = index;
        if (ButtonInfo v; (bmvr::SmashOn() && ReadVent(game, index, v)) || !ReadBox(ent, map, b, kGlassMaxHu))
            return false;
        thick = (std::min)({ b.mx[0] - b.mn[0], b.mx[1] - b.mn[1], b.mx[2] - b.mn[2] }) > kGlassThinHu;
        out = b;
        if (healthOut)
            *healthOut = health;
        return true;
    }

    // Press zones of a button whose Use box is too big to push: the small
    // glass panes (func_breakable, <= kZoneMaxHu a side) inside it. The
    // bm_c1a3a/c1a3b fire-door buttons (fd_b_*) are one 208x168x24 slab
    // across the doorway at waist height covering both fire boxes; each
    // fire box has a 2x24x24 pane over its button (user 2026-12-12: fire
    // boxes feel like push buttons).
    // Also the glass check for model zones (ModelZones): a Use box with a
    // pane in it is a fire box (break the glass, then the button behind it),
    // which stays on Use and the weapons (user 2026-12-21: the pane zone
    // let the finger press through unbroken glass, and once the glass was
    // broken the zone was gone with it).
    constexpr float kZoneMaxHu = 32.f;
    constexpr float kZoneInHu = 4.f;   // pane origin at most this far outside the button's box
    struct Pane { int index; Vector centre; };
    // The map's small func_breakable panes (one pass over the entities per scan).
    std::vector<Pane> BreakablePanes(Game* game)
    {
        BMVR_PROF("button scan: panes");
        std::vector<Pane> out;
        for (int i = 1; i < kMaxEdicts; ++i)
        {
            void* ent = game->ServerEntityByIndex(i);
            const void* map = ent ? DataMapOf(ent) : nullptr;
            ButtonInfo z;
            if (!map || !ClassIs(map, "CBreakable") || !ReadBox(ent, map, z, kZoneMaxHu))
                continue;
            // Glass that only the map breaks is none to smash first: the cover on Blast Pit's FIRE button goes by a trigger
            // on the way there, and would keep the button shut without it. No other big button has one (all maps, 2026-12-28).
            constexpr int kSfBreakTriggerOnly = 1;
            if (int flags = 0; ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4) && (flags & kSfBreakTriggerOnly))
                continue;
            out.push_back(Pane{ i, z.origin + z.f * ((z.mn[0] + z.mx[0]) * 0.5f) - z.r * ((z.mn[1] + z.mx[1]) * 0.5f)
                + z.u * ((z.mn[2] + z.mx[2]) * 0.5f) });
        }
        return out;
    }
    std::vector<int> ButtonZones(const std::vector<Pane>& panes, const ButtonInfo& big)
    {
        std::vector<int> out;
        for (const Pane& p : panes)
            if (ButtonDistance(big, p.centre) <= kZoneInHu)
                out.push_back(p.index);
        return out;
    }

    // Finger zones at the drawn buttons inside a Use box too big to push
    // (bmvr::buttonmodels: vending machine soda buttons, shutter switches,
    // the microwave's control strip, lift call panels): one small box per
    // drawn button, all pressing the same func_button. Props are read live
    // (a lift's panel may move, a killed microwave is gone); static props
    // come from the map's lump (bmvr::staticprops::ButtonProps).
    constexpr float kModelInHu = 4.f;   // model origin at most this far outside the button's box
    struct ButtonModelProp { int prop; int model; Vector origin; QAngle angles; };   // prop: server entity, 0 = static prop
    // pane: the glass in front of a fire box's knob (0 = none); the zone is off
    // while that pane is still there (same entity, box centre where it was).
    struct ModelZone { int button; ButtonModelProp at; int pane = 0; Vector paneCentre{}; };

    void SetModelBox(ButtonInfo& z, const ButtonModelProp& p)
    {
        const bmvr::buttonmodels::Model& m = bmvr::buttonmodels::kModels[p.model];
        z.origin = p.origin;
        QAngle::AngleVectors(p.angles, &z.f, &z.r, &z.u);
        for (int k = 0; k < 3; ++k)
        {
            z.mn[k] = m.mn[k];
            z.mx[k] = m.mx[k];
        }
        z.top = z.f * m.top[0] - z.r * m.top[1] + z.u * m.top[2];
        z.topAt = z.origin + z.top * m.topAt;
        z.face = m.face;
        z.fist = m.fist;
    }

    // Row of a model path in kModels, or -1, remembered per name in the game's memory. The name is kept and compared: after a
    // map change or a load the same address can hold another one. Not guarded (a game string). Game thread.
    int ButtonModelOf(const char* model)
    {
        struct Known { char name[128]; int row; };
        static std::unordered_map<const char*, Known> s_known;
        if (const auto it = s_known.find(model); it != s_known.end() && std::strcmp(it->second.name, model) == 0)
            return it->second.row;
        const size_t len = strnlen(model, 260);
        const int row = bmvr::buttonmodels::Of(model, len);
        Known k{};
        if (len < sizeof(k.name))
        {
            std::memcpy(k.name, model, len);
            k.row = row;
            if (s_known.size() > 4096)
                s_known.clear();
            s_known[model] = k;
        }
        return row;
    }

    // A prop entity's button model (kModels index), origin and angles; false
    // when it is no prop with a known button model (any more).
    bool ReadButtonModelProp(Game* game, int index, ButtonModelProp& out)
    {
        void* ent = game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const char* model = nullptr;
        ButtonModelProp p{ index, -1, {}, {} };
        float ang[3]{};
        // CPhysicsProp: two of the three army radios.
        if ((!ClassIs(map, "CDynamicProp") && !ClassIs(map, "CPhysicsProp"))
            || !ReadBytes(ent, FieldOf(map, "m_ModelName", kFieldModelName), &model, 4) || !model
            || !ReadBytes(ent, FieldOf(map, "m_vecAbsOrigin", kFieldPositionVector), &p.origin, 12)
            || !ReadBytes(ent, FieldOf(map, "m_angAbsRotation", kFieldVector), ang, 12))
            return false;
        BMVR_TRY { p.model = ButtonModelOf(model); }
        __except (EXCEPTION_EXECUTE_HANDLER) { p.model = -1; }
        if (p.model < 0 || !std::isfinite(p.origin.x) || !std::isfinite(p.origin.y) || !std::isfinite(p.origin.z))
            return false;
        p.angles = QAngle(ang[0], ang[1], ang[2]);
        out = p;
        return true;
    }

    // Every button-model prop of the map: entities, then static props.
    std::vector<ButtonModelProp> ButtonModelProps(Game* game)
    {
        BMVR_PROF("button scan: models");
        std::vector<ButtonModelProp> out;
        for (int i = 1; i < kMaxEdicts; ++i)
        {
            ButtonModelProp p;
            if (ReadButtonModelProp(game, i, p))
                for (; p.model >= 0; p.model = bmvr::buttonmodels::Next(p.model))
                    out.push_back(p);
        }
        std::vector<bmvr::staticprops::ButtonProp> statics;
        bmvr::staticprops::ButtonProps(statics);
        for (const auto& s : statics)
            if (s.model < bmvr::buttonmodels::kCount)
                for (int row = s.model; row >= 0; row = bmvr::buttonmodels::Next(row))
                    out.push_back(ButtonModelProp{ 0, row, s.origin, s.angles });
        return out;
    }

    // Box centre of a model zone (world).
    Vector ZoneCentre(const ButtonModelProp& p)
    {
        ButtonInfo z;
        SetModelBox(z, p);
        return z.origin + z.f * ((z.mn[0] + z.mx[0]) * 0.5f) - z.r * ((z.mn[1] + z.mx[1]) * 0.5f) + z.u * ((z.mn[2] + z.mx[2]) * 0.5f);
    }

    // A drawn button belongs to the Use box nearest it. Lambda Core's blast doors have a button on either side, close
    // enough that both boxes took both drawn ones, and the first in the list got every press: on bm_c3a2c's orange door
    // the far side's, which only toggles the door, not the level change (user 2026-12-25). Measured on all maps: its own
    // box 1.3 u away, the other side's 6.7. Boxes about as near (two states of one button) keep it both, and a box
    // keeps its zones when none is its own.
    void ZonesToNearestButton(Game* game, std::vector<ModelZone>& zones)
    {
        constexpr float kNearerHu = 2.f;
        std::vector<float> dist(zones.size(), 0.f);
        for (size_t i = 0; i < zones.size(); ++i)
            if (ButtonInfo b; ReadButtonAnySize(game, zones[i].button, b))
                dist[i] = ButtonDistance(b, ZoneCentre(zones[i].at));
        std::vector<bool> other(zones.size(), false);
        for (size_t i = 0; i < zones.size(); ++i)
            for (size_t k = 0; k < zones.size(); ++k)
                if (zones[k].button != zones[i].button && zones[k].at.prop == zones[i].at.prop
                    && (zones[k].at.origin - zones[i].at.origin).LengthSqr() < 0.01f && dist[k] + kNearerHu < dist[i])
                    other[i] = true;
        std::vector<ModelZone> kept;
        for (size_t i = 0; i < zones.size(); ++i)
        {
            bool hasOwn = false;
            for (size_t k = 0; k < zones.size(); ++k)
                hasOwn = hasOwn || (zones[k].button == zones[i].button && !other[k]);
            if (!other[i] || !hasOwn)
                kept.push_back(zones[i]);
        }
        zones.swap(kept);
    }

    // The brush door a drawn button sits in, 0 = none. Lambda Core's blast doors: the door you see is a model, the
    // moving brush is an invisible slab whose face is 8 u in front of the drawn button. The hand stopped there, 20 cm
    // short, and only a hard punch through it pressed (user 2026-12-25). A button seen inside a brush means the brush
    // is not seen: the hands pass it and stop at the model.
    int DoorSlabAround(Game* game, int button, const ButtonModelProp& drawn)
    {
        constexpr float kInsideHu = 1.f, kDoorMaxHu = 512.f;
        const Vector at = ZoneCentre(drawn);
        // The Use brush's parent name does not resolve on some of these doors, the drawn button's does.
        for (int part : { drawn.prop, button })
        {
            void* ent = part ? game->ServerEntityByIndex(part) : nullptr;
            uint32_t ph = 0xFFFFFFFFu;
            if (!ent || !ReadBytes(ent, FieldOf(DataMapOf(ent), "m_hMoveParent", kFieldEHandle), &ph, 4) || ph == 0xFFFFFFFFu || ph == 0)
                continue;
            const int index = static_cast<int>(ph & Offsets::kEHandleEntryMask);
            void* door = game->ServerEntityByIndex(index);
            const void* map = door ? DataMapOf(door) : nullptr;
            ButtonInfo box;
            if (map && ClassIs(map, "CBaseDoor") && ReadBox(door, map, box, kDoorMaxHu) && ButtonDepth(box, at) >= kInsideHu)
                return index;
        }
        return 0;
    }

    // The drawn buttons in a big Use box. A box with glass panes in it (fire
    // box): only the slam models (wgh_firebutton), each behind its nearest pane
    // within kPaneNearHu (user 2026-12-21: the old pane zones pressed through
    // unbroken glass and vanished with it; now the glass is smashed first).
    constexpr float kPaneNearHu = 24.f;
    // A fire-box zone keeps the pane it was first seen with, also once the
    // glass is gone: a rescan after the break must not turn it into a plain
    // zone (no open delay: one punch through the glass slammed the button too
    // and toggled the door back, headless 2026-12-21). Cleared on map change.
    struct KnownPane { Vector zone; int pane; Vector paneCentre; };
    std::vector<KnownPane> g_KnownPanes;
    // slamOnly: a small Use box, which stays a finger button unless a
    // palm-sized button is drawn in it (user 2026-12-22). Not one deep on every side and nearly all air: the 16 u
    // cube in the corner of bm_c1a4a's lift was pressed by walking into it (headset, 2026-12-28). There the small switch drawn in
    // it counts. The lift posts' panel fills 30 % of theirs and stays as it was.
    constexpr float kDeepBoxHu = 12.f, kMostlyAir = 0.15f;
    std::vector<ModelZone> ModelZones(const std::vector<ButtonModelProp>& props, const std::vector<Pane>& panes, const ButtonInfo& big, bool slamOnly)
    {
        BMVR_PROF("button scan: zones");
        std::vector<ModelZone> out;
        const std::vector<int> inBox = ButtonZones(panes, big);
        const float side[3] = { big.mx[0] - big.mn[0], big.mx[1] - big.mn[1], big.mx[2] - big.mn[2] };
        const bool deep = std::min({ side[0], side[1], side[2] }) >= kDeepBoxHu;
        for (const ButtonModelProp& p : props)
        {
            const bmvr::buttonmodels::Model& model = bmvr::buttonmodels::kModels[p.model];
            const float drawn = (model.mx[0] - model.mn[0]) * (model.mx[1] - model.mn[1]) * (model.mx[2] - model.mn[2]);
            if (slamOnly && !model.slam && !(deep && drawn < side[0] * side[1] * side[2] * kMostlyAir))
                continue;
            // Counts by where it is drawn too: a console's origin is on the
            // floor, 30 u from a Use box around its button.
            const Vector c = ZoneCentre(p);
            if (ButtonDistance(big, p.origin) > kModelInHu && ButtonDistance(big, c) > kModelInHu)
                continue;
            ModelZone z{ big.index, p };
            auto known = std::find_if(g_KnownPanes.begin(), g_KnownPanes.end(), [&](const KnownPane& k) { return (k.zone - c).Length() < 1.f; });
            // A pane there now wins over the remembered one: a save load of the
            // same map renumbers the entities, and the remembered index then
            // names something else (user 2026-12-21, bm_c1a3a after a load: the
            // zone slammed through intact glass, the glass was no smash target).
            if (!inBox.empty() && bmvr::buttonmodels::kModels[p.model].slam)
            {
                float best = kPaneNearHu;
                for (const Pane& pn : panes)
                    if (std::find(inBox.begin(), inBox.end(), pn.index) != inBox.end() && (pn.centre - c).Length() < best)
                    {
                        best = (pn.centre - c).Length();
                        z.pane = pn.index;
                        z.paneCentre = pn.centre;
                    }
            }
            if (z.pane)
            {
                if (known != g_KnownPanes.end())
                {
                    known->pane = z.pane;
                    known->paneCentre = z.paneCentre;
                }
                else
                    g_KnownPanes.push_back(KnownPane{ c, z.pane, z.paneCentre });
            }
            else if (known != g_KnownPanes.end())   // the glass is gone: its zone stays a fire box
            {
                z.pane = known->pane;
                z.paneCentre = known->paneCentre;
            }
            else if (!inBox.empty() && !bmvr::buttonmodels::kModels[p.model].slam)
                continue;
            out.push_back(z);
        }
        // A desk's own little buttons count only when no real button is put on it.
        if (std::any_of(out.begin(), out.end(), [](const ModelZone& z) { return !bmvr::buttonmodels::kModels[z.at.model].plain; }))
            out.erase(std::remove_if(out.begin(), out.end(), [](const ModelZone& z) { return bmvr::buttonmodels::kModels[z.at.model].plain; }), out.end());
        return out;
    }

    // A deep box that is nearly all air (ModelZones) is solid to the player too: the switch at its back was hard to reach in
    // bm_c1a4a's lift (headset, 2026-12-29). Same group as LeverBlocksBody: movement passes, Use still hits.
    void ButtonBoxBlocksBody(Game* game, int index, bool blocks)
    {
        constexpr int kNone = 0, kInteractiveDebris = 3;   // COLLISION_GROUP_*
        void* ent = game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        ButtonInfo b;
        int group = -1;
        if (!map || !ReadButtonAnySize(game, index, b) || !ReadBytes(ent, FieldOf(map, "m_CollisionGroup", kFieldInteger), &group, 4)
            || group != (blocks ? kInteractiveDebris : kNone))
            return;
        const bool ok = ServerDataMap::SetServerCollisionGroup(ent, blocks ? kNone : kInteractiveDebris);
        static int s_logs = 0;
        if (s_logs++ < 40)
            Game::logMsg("Physical buttons: box of button %d %s the player's body%s", index, blocks ? "blocks" : "no longer blocks",
                ok ? "" : " (FAILED)");
    }

    // Is the glass in front of a fire box still there?
    bool PaneIntact(Game* game, const ModelZone& z)
    {
        if (!z.pane)
            return false;
        void* ent = game->ServerEntityByIndex(z.pane);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        ButtonInfo b;
        if (!map || !ClassIs(map, "CBreakable") || !ReadBox(ent, map, b, kZoneMaxHu))
            return false;
        const Vector c = b.origin + b.f * ((b.mn[0] + b.mx[0]) * 0.5f) - b.r * ((b.mn[1] + b.mx[1]) * 0.5f) + b.u * ((b.mn[2] + b.mx[2]) * 0.5f);
        return (c - z.paneCentre).Length() < 2.f;
    }

    // Buttons that work a lever (the nearest Use button within 72 u of a
    // small pivot with a model on it, as the physical lever scan pairs
    // them): never push buttons, whether physical levers are on or not.
    std::vector<int> LeverButtons(Game* game)
    {
        struct Found { int index; Vector at; };
        std::vector<Found> buttons, pivots;
        for (int i = 1; i < kMaxEdicts; ++i)
        {
            void* ent = game->ServerEntityByIndex(i);
            const void* map = ent ? DataMapOf(ent) : nullptr;
            if (!map)
                continue;
            const bool isButton = ClassIs(map, "CBaseButton");
            if (!isButton && !ClassIs(map, "CRotDoor"))
                continue;
            Vector at{};
            int mnOff = -1, mxOff = -1;
            float mn[3]{}, mx[3]{};
            if (!ReadBytes(ent, FieldOf(map, "m_vecAbsOrigin", kFieldPositionVector), &at, 12)
                || !CollisionOf(map, mnOff, mxOff) || !ReadBytes(ent, mnOff, mn, 12) || !ReadBytes(ent, mxOff, mx, 12))
                continue;
            if (isButton)
            {
                int flags = 0;
                if (ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4) && (flags & kSfButtonUseActivates))
                    buttons.push_back(Found{ i, at + Vector(mn[0] + mx[0], mn[1] + mx[1], mn[2] + mx[2]) * 0.5f });
                continue;
            }
            // A door the hands open is no lever: a locker 65 u from a vending machine took its button (user 2026-12-25,
            // bm_c3a1b).
            int doorModel = 0, leaf = 0;
            if (RotDoorEligible(game, ent, &doorModel, &leaf))
                continue;
            // Only a pivot with a known lever handle: any other small hinge with something on it (a gauge needle, a microwave
            // door, a lift telephone's cover, a hatch) took the button beside it, which then was left to Use (2026-12-25:
            // Blast Pit's launch button bm_c1a4b, 14 in Blue Shift).
            if (LeverChildOf(game, ent, map))
                pivots.push_back(Found{ i, at });
        }
        std::vector<int> out;
        for (const Found& d : pivots)
        {
            int best = 0;
            float bestD = 72.f;
            for (const Found& b : buttons)
            {
                const float dist = (b.at - d.at).Length();
                if (dist < bestD)
                {
                    bestD = dist;
                    best = b.index;
                }
            }
            if (best)
                out.push_back(best);
        }
        return out;
    }

    // Where the map's valve wheel props are (kWheelModels). Some "valves" are
    // buttons to the game: a func_rot_button that spins the wheel itself once
    // used (bm_c2a4a gas / water / hatch, bm_c1a4c oxygen / fuel; its datamap
    // is CBaseButton's), or an invisible func_button in front of a wheel
    // (bm_c3a1a). Their boxes are button-sized, but nobody pokes a wheel with
    // a finger: the hands turn them (RotWheel), or they stay on Use (user 2026-12-16).
    constexpr float kWheelButtonHu = 16.f;   // wheel prop origin this close to a button's box (measured 1..12)
    std::vector<Vector> WheelProps(Game* game)
    {
        std::vector<Vector> out;
        for (int i = 1; i < kMaxEdicts; ++i)
        {
            void* ent = game->ServerEntityByIndex(i);
            const void* map = ent ? DataMapOf(ent) : nullptr;
            const char* model = nullptr;
            Vector at{};
            if (!ClassIs(map, "CDynamicProp") || !ReadBytes(ent, FieldOf(map, "m_ModelName", kFieldModelName), &model, 4)
                || !WheelModelOf(model) || WheelModelOf(model)->knob
                || !ReadBytes(ent, FieldOf(map, "m_vecAbsOrigin", kFieldPositionVector), &at, 12))
                continue;
            out.push_back(at);
        }
        return out;
    }

    bool HandOnly(const void* ent)
    {
        const int n = g_HandOnlyCount.load(std::memory_order_acquire);
        for (int i = 0; i < n; ++i)
            if (g_HandOnly[i].load(std::memory_order_relaxed) == ent)
                return true;
        return false;
    }

    // Everything on the map worked by hand or Use on the spot (buttons of any
    // size, valves, levers, chargers, the rail trams' lever), for
    // VR::UsableAhead. Independent of the physical-hands switches: the Use
    // button's reach matters just as much. No props to pick up, no doors.
    struct UsableShared
    {
        std::mutex lock;
        std::vector<ButtonInfo> infos;   // near the player, every server tick
    } g_Usables;

    bool ReadUsable(Game* game, int index, ButtonInfo& b)
    {
        void* ent = game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        if (!map)
            return false;
        b.index = index;
        if (HandOnly(ent))   // also pivots the hands turn that are no button (Lever::button == door)
            return ReadBox(ent, map, b, 1e6f);
        if (ClassIs(map, "CBaseButton") || IsDoorScanner(ent, map))
            return ReadButtonAnySize(game, index, b);
        if (IsValveClass(map))
        {
            int flags = 0;
            return ReadBytes(ent, FieldOf(map, "m_spawnflags", kFieldInteger), &flags, 4) && (flags & kSfUseActivates)
                && ReadBox(ent, map, b, 1e6f);
        }
        if (ClassIs(map, "CItem_HealthCharger") || ClassIs(map, "CItem_SuitCharger"))
            return ReadBox(ent, map, b, kChargerMaxHu);
        const char* model = nullptr;
        Vector pivot{};
        if (!ServerDataMap::DataMapChainHas(map, "CBasePropTrain") || !ReadBytes(ent, FieldOf(map, "m_ModelName", kFieldModelName), &model, 4)
            || !model || !TramLever::PivotOf(SafeString(model).c_str(), pivot) || !ReadBox(ent, map, b, 1e6f))
            return false;
        // The lever, not the prop's box: that is the whole tram, railings too.
        const float at[3] = { pivot.x, pivot.y, pivot.z };
        for (int k = 0; k < 3; ++k)
        {
            b.mn[k] = at[k] - 4.f;
            b.mx[k] = at[k] + 4.f;
        }
        return true;
    }
}

int VR::UsableAhead(const Vector& body, const Vector& dir, float range, float& dist) const
{
    const Vector chest(body.x, body.y, body.z + 44.f);
    int best = 0;
    dist = range;
    std::lock_guard<std::mutex> lock(g_Usables.lock);
    for (const ButtonInfo& b : g_Usables.infos)
    {
        // The box's point nearest to the chest.
        const Vector d = chest - b.origin;
        const float l[3] = { d.Dot(b.f), -d.Dot(b.r), d.Dot(b.u) };
        float c[3];
        for (int k = 0; k < 3; ++k)
            c[k] = std::clamp(l[k], b.mn[k], b.mx[k]);
        Vector to = b.origin + b.f * c[0] - b.r * c[1] + b.u * c[2] - body;
        if (to.z < 8.f || to.z > 84.f)   // on another floor
            continue;
        to.z = 0.f;
        const float flat = to.Length();
        // Ahead within ~70 degrees (a railing with the button behind you is just a railing), unless right at the body.
        if (flat > dist || (flat > 16.f && to.Dot(dir) < 0.35f * flat))
            continue;
        dist = flat;
        best = b.index;
    }
    return best;
}

bool VR::WaterOnTheWay(const Vector& a, const Vector& b, float& at, float& z) const
{
    constexpr unsigned kWater = 0x10 | 0x20;   // CONTENTS_SLIME, CONTENTS_WATER
    if (!m_Game || !m_Game->m_EngineTrace || !m_Game->m_EngineClient)
        return false;
    CTraceFilterSkipSelf filter(m_Game->GetClientEntity(m_Game->m_EngineClient->GetLocalPlayer()), 0);
    CGameTrace tr{};
    tr.fraction = 1.f;
    Ray_t ray;
    ray.Init(a, b);
    m_Game->m_EngineTrace->TraceRay(ray, kWater, &filter, &tr);
    if (tr.startsolid || !(tr.fraction < 1.f) || tr.plane.normal.z < 0.99f)
        return false;
    at = tr.fraction * (b - a).Length();
    z = tr.endpos.z;
    return true;
}

bool VR::PlungerAhead(const Vector& body, const Vector& dir, Vector& to) const
{
    std::lock_guard<std::mutex> lock(g_Plungers.lock);
    for (const Vector& p : g_Plungers.at)
    {
        Vector d = p - body;
        if (d.z < -16.f || d.z > 60.f)
            continue;
        d.z = 0.f;
        const float flat = d.Length();
        if (flat < 1.f || flat > 48.f || d.Dot(dir) < 0.8f * flat)
            continue;
        to = d * (1.f / flat);
        return true;
    }
    return false;
}

bool VR::StoppedAtPlunger(const Vector& wish) const
{
    Vector dir(wish.x, wish.y, 0.f), to{};
    if (!m_Game || !m_Game->m_EngineTrace || !m_Game->m_EngineClient || VectorNormalize(dir) < 1.f)
        return false;
    const Vector body = BodyOrigin();
    if (!PlungerAhead(body, dir, to))
        return false;
    CTraceFilterSkipSelf filter(m_Game->GetClientEntity(m_Game->m_EngineClient->GetLocalPlayer()), 0);
    CGameTrace tr{};
    tr.fraction = 1.f;
    Ray_t ray;   // the player's box over a step's height, 2 u on
    ray.Init(body, body + to * 2.f, Vector(-16.f, -16.f, 18.f), Vector(16.f, 16.f, 60.f));
    m_Game->m_EngineTrace->TraceRay(ray, CONTENTS_SOLID | CONTENTS_MOVEABLE | CONTENTS_WINDOW | CONTENTS_GRATE, &filter, &tr);
    return tr.startsolid || tr.fraction < 1.f;
}

// ---- Props smash glass and vents (vr_prop_smash.h, bmvr::g_PropSmash, user 2026-12-24) ----
namespace
{
    std::vector<int> g_PropTargets;   // windows, vents, fire-box panes of the last scan
    constexpr float kPropGapHu = 2.f;       // this close to the face = touching
    constexpr float kPropLookSec = 0.017f;  // ... plus the way of one tick (it bounces off within the next one)
    constexpr float kPropInPlane = 0.6f;    // of the prop's box beside its centre: a corner of the box is mostly air

    bool ReadPropTarget(Game* game, int index, ButtonInfo& out, bool& window)
    {
        window = ReadWindow(game, index, out);
        bool thick = false;
        return window || (bmvr::SmashOn() && ReadVent(game, index, out)) || (ReadGlass(game, index, out, thick) && !thick);
    }
}

void PropSmash::Scan(Game* game)
{
    g_PropTargets.clear();
    if (!game || !bmvr::g_PropSmash || !TakeDamageFn())
        return;
    int windows = 0;
    for (int i = 1; i < kMaxEdicts; ++i)
    {
        ButtonInfo b;
        bool window = false;
        if (ReadPropTarget(game, i, b, window) || (window = ReadWindow(game, i, b, true)))   // broken ones: what is left in them
        {
            g_PropTargets.push_back(i);
            windows += window ? 1 : 0;
        }
    }
    static int s_last = -1, s_logs = 0;
    const int key = windows * 10000 + static_cast<int>(g_PropTargets.size());
    if (key != s_last && s_logs++ < 40)
        Game::logMsg("Prop smash: %d window(s), %d vent(s) / fire-box pane(s) on this map", windows,
            static_cast<int>(g_PropTargets.size()) - windows);
    s_last = key;
}

bool PropSmash::ReadPane(Game* game, int index, Pane& out)
{
    ButtonInfo b;
    Pane p;
    p.index = index;
    p.window = ReadWindow(game, index, b, true);
    if (!p.window && !ReadGlass(game, index, b, p.thick, &p.health))
        return false;
    const Vector ax[3] = { b.f, b.r * -1.f, b.u };
    p.centre = b.origin;
    for (int k = 0; k < 3; ++k)
    {
        p.axis[k] = ax[k];
        p.half[k] = 0.5f * (b.mx[k] - b.mn[k]);
        p.centre += ax[k] * (0.5f * (b.mx[k] + b.mn[k]));
    }
    if (p.window)
    {
        void* ent = game->ServerEntityByIndex(index);
        const void* map = DataMapOf(ent);
        ReadBytes(ent, FieldOf(map, "m_bIsBroken", kFieldBoolean), &p.broken, 1);
        ReadBytes(ent, FieldOf(map, "m_nNumBrokenPanes", kFieldInteger), &p.gone, 4);
    }
    out = p;
    return true;
}

bool PropSmash::DropPane(Game* game, int index, const Vector& at, const Vector& force)
{
    static unsigned char* const s_server = reinterpret_cast<unsigned char*>(GetModuleHandleA("server.dll"));
    using tPanePos = void(__thiscall*)(void*, const Vector* at, float* across, float* up);
    using tShatterPane = bool(__thiscall*)(void*, int across, int up, const Vector* force, const Vector* at);
    Pane p;
    if (!s_server || !BMVR_OFFSET_OK(kCBreakableSurface_PanePos_Server) || !BMVR_OFFSET_OK(kCBreakableSurface_ShatterPane_Server)
        || !ReadPane(game, index, p) || !p.window || !p.broken)
        return false;
    void* const ent = game->ServerEntityByIndex(index);
    bool fell = false;
    BMVR_TRY
    {
        float across = -1.f, up = -1.f;
        reinterpret_cast<tPanePos>(s_server + Offsets::kCBreakableSurface_PanePos_Server)(ent, &at, &across, &up);
        if (across >= 0.f && up >= 0.f && across < 256.f && up < 256.f)
            fell = reinterpret_cast<tShatterPane>(s_server + Offsets::kCBreakableSurface_ShatterPane_Server)(
                ent, static_cast<int>(across), static_cast<int>(up), &force, &at);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { fell = false; }
    return fell;
}

int PropSmash::Knock(void* ent, void* player, const Vector& at, const Vector& dir) { return SmashVent(ent, player, at, dir, kGlassBlow); }

bool PropSmash::BreakWindow(void* ent, void* player, const Vector& at, const Vector& dir)
{
    static const unsigned char* const s_server = reinterpret_cast<const unsigned char*>(GetModuleHandleA("server.dll"));
    using tTraceAttack = void(__thiscall*)(void*, const void* info, const Vector* dir, const CGameTrace* tr, void* accumulator);
    using tPassesFilter = bool(__thiscall*)(void*, const void* info);
    alignas(4) unsigned char info[Offsets::kTakeDamageInfoSize]{};
    if (!s_server || !ent || !player || !BMVR_OFFSET_OK(kCBreakableSurface_TraceAttack_Server)
        || !BMVR_OFFSET_OK(kServerEntity_PassesDamageFilterVtOff) || !BlowInfo(info, player, at, dir, kGlassBlow, kDmgClub))
        return false;
    CGameTrace tr{};
    tr.startpos = at - dir * 8.f;
    tr.endpos = at;
    tr.plane.normal = dir * -1.f;
    tr.contents = CONTENTS_WINDOW;
    tr.m_pEnt = ent;
    bool done = false;
    BMVR_TRY
    {
        void* const attack = Vfn(ent, Offsets::kServerEntity_TraceAttackVtOff);
        void* const filter = Vfn(ent, Offsets::kServerEntity_PassesDamageFilterVtOff);
        // As the game's own blows: a window with a damage filter only takes what its map lets through.
        if (attack == s_server + Offsets::kCBreakableSurface_TraceAttack_Server
            && reinterpret_cast<tPassesFilter>(filter)(ent, info))
        {
            reinterpret_cast<tTraceAttack>(attack)(ent, info, &dir, &tr, nullptr);
            done = true;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { done = false; }
    return done;
}

int PropSmash::Crush(void* ent, void* player, const Vector& at, const Vector& dir) { return SmashVent(ent, player, at, dir, 100.f, kDmgCrush); }

bool PropSmash::Check(Game* game, void* player, const Prop& p)
{
    if (!game || !player || !bmvr::g_PropSmash)
        return false;
    for (size_t n = 0; n < g_PropTargets.size(); ++n)
    {
        ButtonInfo b;
        bool window = false;
        const int index = g_PropTargets[n];
        if (index == p.index)
            continue;
        const bool left = !ReadPropTarget(game, index, b, window);   // no whole target: a broken window's last panes?
        if (left && !ReadWindow(game, index, b, true))
            continue;
        const Vector ax[3] = { b.f, b.r * -1.f, b.u };
        int thin = 0;
        for (int k = 1; k < 3; ++k)
            if (b.mx[k] - b.mn[k] < b.mx[thin] - b.mn[thin])
                thin = k;
        float c[3], e[3];
        bool beside = false;
        for (int k = 0; k < 3; ++k)
        {
            c[k] = (p.centre - b.origin).Dot(ax[k]);
            e[k] = 0.f;
            for (int i = 0; i < 3; ++i)
                e[k] += p.half[i] * fabsf(p.axis[i].Dot(ax[k]));
            if (k != thin && (c[k] + e[k] * kPropInPlane < b.mn[k] || c[k] - e[k] * kPropInPlane > b.mx[k]))
                beside = true;
        }
        if (beside)
            continue;
        const float mid = 0.5f * (b.mn[thin] + b.mx[thin]);
        const Vector into = ax[thin] * (c[thin] > mid ? -1.f : 1.f);
        float speed = 0.f;
        for (int i = 0; i < p.steps; ++i)
            speed = (std::max)(speed, p.v[i].Dot(into));
        const float gap = fabsf(c[thin] - mid) - 0.5f * (b.mx[thin] - b.mn[thin]) - e[thin];
        if (gap > (left ? 0.f : kPropGapHu) + speed * kPropLookSec)
            continue;
        if (left)
        {
            // As the hand and the gun (vr_glass_smash.cpp): every pane it touches falls out, at any speed (user 2026-12-28:
            // a keyboard thrown through a broken window took nothing along and made no sound).
            constexpr float kStepHu = 6.f;   // half a pane
            const int a1 = thin == 1 ? 0 : 1, a2 = thin == 2 ? 0 : 2;
            const float r1 = e[a1] * kPropInPlane, r2 = e[a2] * kPropInPlane;
            const int n1 = (std::min)(static_cast<int>(r1 * 2.f / kStepHu) + 2, 8), n2 = (std::min)(static_cast<int>(r2 * 2.f / kStepHu) + 2, 8);
            Vector push = p.steps ? p.v[0] : Vector(0.f, 0.f, 0.f);
            if (const float l = push.Length(); l > 300.f)
                push = push * (300.f / l);
            int fell = 0;
            for (int i = 0; i < n1; ++i)
                for (int j = 0; j < n2; ++j)
                {
                    const float o1 = c[a1] + r1 * (2.f * i / (n1 - 1) - 1.f), o2 = c[a2] + r2 * (2.f * j / (n2 - 1) - 1.f);
                    if (o1 > b.mn[a1] && o1 < b.mx[a1] && o2 > b.mn[a2] && o2 < b.mx[a2])
                        fell += DropPane(game, index, b.origin + ax[thin] * mid + ax[a1] * o1 + ax[a2] * o2, push) ? 1 : 0;
                }
            static int s_left = 0;
            if (fell && s_left++ < 100)
                Game::logMsg("Prop smash: %s prop %d touches broken window %d: %d pane(s) fall out", p.held ? "held" : "thrown", p.index, index, fell);
            continue;
        }
        const float cmS = speed * 2.54f;
        static int s_soft = 0;
        if (cmS < p.needCmS)
        {
            if (cmS > 0.4f * p.needCmS && s_soft++ < 60)
                Game::logMsg("Prop smash: %s prop %d on %s %d at %.0f cm/s, needs %.0f", p.held ? "held" : "thrown", p.index,
                    window ? "window" : "vent / pane", index, cmS, p.needCmS);
            continue;
        }
        Vector at = b.origin;
        for (int k = 0; k < 3; ++k)
            at += ax[k] * (std::clamp)(c[k], b.mn[k], b.mx[k]);
        // A window: the panes behind the prop fall out. Crush damage (what the game deals for a heavy thrown prop) only
        // cracks it: the prop then had to go on touching it for a hole (user 2026-12-28: cracked, nothing fell out).
        void* const target = game->ServerEntityByIndex(index);
        int answer = 0;
        if (window)
        {
            constexpr float kPaneHu = 12.f;   // one pane of a broken window
            const int a1 = thin == 1 ? 0 : 1, a2 = thin == 2 ? 0 : 2;
            const float r1 = e[a1] * kPropInPlane, r2 = e[a2] * kPropInPlane;
            const int n1 = (std::min)(static_cast<int>(r1 * 2.f / kPaneHu) + 1, 4), n2 = (std::min)(static_cast<int>(r2 * 2.f / kPaneHu) + 1, 4);
            for (int i = 0; i < n1; ++i)
                for (int j = 0; j < n2; ++j)
                {
                    const float o1 = c[a1] + (n1 > 1 ? r1 * (2.f * i / (n1 - 1) - 1.f) : 0.f);
                    const float o2 = c[a2] + (n2 > 1 ? r2 * (2.f * j / (n2 - 1) - 1.f) : 0.f);
                    if (o1 > b.mn[a1] && o1 < b.mx[a1] && o2 > b.mn[a2] && o2 < b.mx[a2])
                        answer += BreakWindow(target, player, b.origin + ax[thin] * mid + ax[a1] * o1 + ax[a2] * o2, into) ? 1 : 0;
                }
        }
        else if (bool thick = false; ReadGlass(game, index, b, thick))
            answer = Knock(target, player, at, into);
        else
            answer = SmashVent(target, player, at, into, bmvr::g_VentSmashDamage);
        ButtonInfo after;
        bool w2 = false;
        const bool whole = ReadPropTarget(game, index, after, w2);
        Game::logMsg("Prop smash: %s prop %d hit %s %d at %.0f cm/s (needs %.0f): %s (%d)", p.held ? "held" : "thrown",
            p.index, window ? "window" : "vent / pane", index, cmS, p.needCmS, whole ? "still whole" : "broken", answer);
        return !whole;
    }
    return false;
}

// The crowbar jammed in the handles of bm_c1a1b's lab doors: a prop inside a 4 m Use box (func_button), whose press
// opens the doors, removes the prop and gives the crowbar 0.2 s later. Grabbed at the bar and pulled, that box gets the
// Use, and the crowbar goes into the hand also with "Switch to picked-up weapon" off (user 2026-12-29). The hands
// pass the box; the body must not: it keeps the player off the doors, which open at a touch (headless).
// It is 48 cm deep, the bar stays in reach. The Use button still works it from further off. Game thread.
namespace
{
    struct { int prop = 0, button = 0; } g_JammedCrowbar;

    bool ReadJammedCrowbar(Game* game, int index, ButtonInfo& box)
    {
        void* ent = index > 0 ? game->ServerEntityByIndex(index) : nullptr;
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const char* model = nullptr;
        if (!ClassIs(map, "CDynamicProp") || !ReadBytes(ent, FieldOf(map, "m_ModelName", kFieldModelName), &model, 4) || !model
            || SafeString(model).find("w_crowbar.mdl") == std::string::npos)
            return false;
        box.index = index;
        return ReadBox(ent, map, box, kButtonMaxHu);
    }

    // The nearest point of its straight shaft (w_crowbar as its idle pose draws it: a quarter turn from the mesh), a hand's half width off the hook and the tip.
    Vector ShaftPoint(const ButtonInfo& bar, const Vector& p, Vector& along)
    {
        const auto at = [&](float x, float y, float z) { return bar.origin + bar.f * x - bar.r * y + bar.u * z; };
        const Vector a = at(3.23f, -11.5f, 2.74f), b = at(-1.23f, 12.5f, 4.f);
        along = b - a;
        const float len = VectorNormalize(along);
        return a + along * std::clamp((p - a).Dot(along), 0.f, len);
    }

    // The usable button round it; 0 = a crowbar that is only scenery.
    int JammedCrowbarButton(Game* game, const ButtonInfo& bar)
    {
        for (int i = 1; i < kMaxEdicts; ++i)
            if (ButtonInfo b; ReadButtonAnySize(game, i, b) && !b.locked && !FitsButton(b) && ButtonDistance(b, bar.origin) <= 0.f)
                return i;
        return 0;
    }

    // The press also swings the bar's hinge (a func_door_rotating, its parent) to the middle of the doors, 0.2 s before the
    // bar is gone: out of the hand that pulls it (user 2026-12-29). Locked, that one door ignores the map's Open; the rest runs on.
    bool HoldCrowbarHinge(Game* game, int prop, void* player)
    {
        void* const ent = game->ServerEntityByIndex(prop);
        const void* const map = ent ? DataMapOf(ent) : nullptr;
        unsigned int ph = 0xFFFFFFFFu;
        if (!map || !ReadBytes(ent, FieldOf(map, "m_hMoveParent", kFieldEHandle), &ph, 4) || ph == 0xFFFFFFFFu || !ph)
            return false;
        void* const hinge = game->ServerEntityByIndex(static_cast<int>(ph & Offsets::kEHandleEntryMask));
        const void* const hm = hinge ? DataMapOf(hinge) : nullptr;
        bool locked = false;
        return hm && ClassIs(hm, "CRotDoor") && SendInputOk(hinge, "Lock", player)
            && ReadBytes(hinge, FieldOf(hm, "m_bLocked", kFieldBoolean), &locked, 1) && locked;
    }
}

void VR::JammedCrowbarStep(void* player)
{
    constexpr float kGrabHu = 8.f;      // the controller this close to the shaft (as a door handle)
    constexpr float kNearHu = 12.f;     // ... this close: no Use on the box
    constexpr float kLightHu = 32.f;    // ... this close: its outline shows, dim until a grab takes it (user 2026-12-29)
    constexpr float kPullCm = 11.f;     // pulled this far: it comes out (8 gave too easily, user 2026-12-29)
    constexpr ULONGLONG kGiveMs = 3000; // the map gives it 0.2 s after the press
    static ULONGLONG s_scanMs = 0, s_waitMs = 0;
    static bool s_was[2]{}, s_held[2]{};
    static Vector s_from[2]{};
    static float s_creakCm[2]{};        // pulled this far at the last creak
    static ULONGLONG s_creakMs[2]{};
    static int s_creaks[2]{};
    static int s_pulled = -1;           // the hand that pulled it out: stays on the bar until the map takes that away
    auto letGo = [&]() {
        for (int h = 0; h < 2; ++h)
        {
            s_held[h] = m_BarPin[h].valid = false;
            m_BarGlow[h].store(0, std::memory_order_release);
            g_JammedCrowbarAt[h].store(false, std::memory_order_release);
        }
        s_pulled = -1;
    };
    auto crowbar = [&]() {
        Game::InventoryWeapon inv[32]{};
        const int n = m_Game->CollectInventoryWeapons(inv, 32);
        for (int i = 0; i < n; ++i)
            if ((inv[i].modelName && std::strstr(inv[i].modelName, "crowbar")) || (inv[i].networkName && std::strstr(inv[i].networkName, "rowbar")))
                return inv[i].entityIndex;
        return 0;
    };
    const ULONGLONG now = GetTickCount64();
    if (!m_Game || !player || !bmvr::ButtonsByHand())
    {
        g_JammedCrowbar = {};
        g_JammedCrowbarNear.store(nullptr, std::memory_order_release);
        letGo();
        s_waitMs = 0;
        return;
    }
    // Pulled out: into the hand as soon as the game has given it.
    if (s_waitMs)
    {
        if (const int weapon = crowbar())
        {
            DrawWeapon(weapon);
            Game::logMsg("Jammed crowbar: in the hand (weapon %d, %llu ms after the pull)", weapon, now - s_waitMs);
            s_waitMs = 0;
        }
        else if (now - s_waitMs > kGiveMs)
        {
            Game::logMsg("Jammed crowbar: the game gave none");
            s_waitMs = 0;
        }
    }
    ButtonInfo bar;
    if (now - s_scanMs > 1000 || now < s_scanMs)
    {
        s_scanMs = now;
        const int before = g_JammedCrowbar.prop;
        g_JammedCrowbar = {};
        for (int i = 1; i < kMaxEdicts && !g_JammedCrowbar.prop; ++i)
            if (ReadJammedCrowbar(m_Game, i, bar))
                if (const int button = JammedCrowbarButton(m_Game, bar))
                {
                    g_JammedCrowbar.prop = i;
                    g_JammedCrowbar.button = button;
                }
        if (g_JammedCrowbar.prop && g_JammedCrowbar.prop != before)
            Game::logMsg("Jammed crowbar: prop %d at (%.0f %.0f %.0f), button %d", g_JammedCrowbar.prop, bar.origin.x, bar.origin.y,
                bar.origin.z, g_JammedCrowbar.button);
    }
    ButtonInfo box;
    const bool drawn = g_JammedCrowbar.prop && ReadJammedCrowbar(m_Game, g_JammedCrowbar.prop, bar);
    const bool there = drawn && ReadButtonAnySize(m_Game, g_JammedCrowbar.button, box) && !box.locked && !s_waitMs;
    // Pressed with the Use button: the map removes the prop only 0.2 s later.
    void* const button = there ? m_Game->ServerEntityByIndex(g_JammedCrowbar.button) : nullptr;
    int toggle = kTsAtBottom;
    if (button && ReadBytes(button, FieldOf(DataMapOf(button), "m_toggle_state", kFieldInteger), &toggle, 4) && toggle != kTsAtBottom)
    {
        s_waitMs = now;
        letGo();
        Game::logMsg("Jammed crowbar: taken with Use");
        return;
    }
    bool valid[2]{};
    Vector pos[2]{};
    QAngle ang[2]{};
    TrackedHands(valid, pos, ang);
    const Vector body = BodyOrigin();
    bool near_ = false;
    for (int h = 0; h < 2; ++h)
        near_ = near_ || (button && valid[h] && ButtonDistance(bar, ControllerTrackingToWorld(body, pos[h])) < kNearHu);
    g_JammedCrowbarNear.store(near_ ? button : nullptr, std::memory_order_release);
    for (int h = 0; h < 2; ++h)
    {
        const bool trigger = m_HandTrigger[h].load(std::memory_order_acquire) && now - m_HandTriggerMs.load(std::memory_order_relaxed) < 250;
        const bool grip = valid[h] && (m_LadderGrip[h].load(std::memory_order_acquire) || trigger);
        const bool fresh = grip && !s_was[h];
        s_was[h] = grip;
        const Vector at = ControllerTrackingToWorld(body, pos[h]);
        Vector along{};
        const Vector shaft = drawn ? ShaftPoint(bar, at, along) : Vector(0.f, 0.f, 0.f);
        const float off = drawn && valid[h] ? (at - shaft).Length() : 1e6f;
        // Not HandTaken: the trigger is Use too, and its latch would count.
        const bool taken = (h == (bmvr::g_LeftHanded ? 0 : 1) ? GunInHand() : m_TwoHandActive) || m_ValvePin[h].valid
            || (m_LadderPin[h].valid && bmvr::LaddersByHand()) || HandHoldsProp(h == 0);
        const auto role = h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand;
        if (!there || !grip || IsMenuUp() || m_WeaponMenuOpen)
            s_held[h] = false;
        else if (fresh && !taken && off < kGrabHu)
        {
            s_held[h] = true;
            s_from[h] = pos[h];
            LadderPin& pin = m_BarPin[h];
            pin = LadderPin{};
            pin.world = pin.rung = shaft;
            pin.axis = along;
            pin.hasAxis = true;
            pin.out = at - shaft;   // the outline is round: any way across it will do
            pin.out -= along * pin.out.Dot(along);
            if (VectorNormalize(pin.out) < 0.1f)
                pin.out = CrossProduct(along, Vector(0.f, 0.f, 1.f));
            s_creakCm[h] = 0.f;
            s_creakMs[h] = now;
            s_creaks[h] = 0;
            Buzz(bmvr::haptics::Ev::ValveGrab, role, 1.6f);
            Game::logMsg("Jammed crowbar: %s hand on it (%.1f u off)", h == 0 ? "left" : "right", off);
        }
        // Tracking space: the player's own steps count as well, the stick does not.
        const float cm = (pos[h] - s_from[h]).Length() / (m_VRScale > 1.f ? m_VRScale : 39.37f) * 100.f;
        // Heavy to pull (user 2026-12-29): it grinds in the handles every bit of the way, harder and lower the further it is
        // pulled, shakes without a pause just before it gives, and comes loose with a jolt. Eased back: nothing.
        if (const float strain = std::min(cm / kPullCm, 1.f); s_held[h] && cm < kPullCm && !s_waitMs)
        {
            s_creakCm[h] = std::min(s_creakCm[h], cm);
            const ULONGLONG since = now - s_creakMs[h];
            if ((since >= 35 && cm - s_creakCm[h] >= 0.7f) || (strain > 0.7f && since >= 50))
            {
                const float uneven = ++s_creaks[h] % 3 == 0 ? 0.7f : 1.f;
                Buzz(bmvr::haptics::Ev::TramRub, role, (1.5f + 3.f * strain) * uneven, 1.f + 1.2f * strain, 90.f - 35.f * strain);
                s_creakCm[h] = cm;
                s_creakMs[h] = now;
            }
        }
        if (s_held[h] && cm >= kPullCm && !s_waitMs)
        {
            s_waitMs = now;
            s_pulled = h;
            const bool still = HoldCrowbarHinge(m_Game, g_JammedCrowbar.prop, player);
            SendUse(button, player);
            Buzz(bmvr::haptics::Ev::TramStop, role);
            BuzzLater(150, bmvr::haptics::Ev::TramNotch, role, 0.4f);
            Game::logMsg("Jammed crowbar: pulled out by the %s hand (%.0f cm, %d creaks), %s", h == 0 ? "left" : "right", cm, s_creaks[h],
                still ? "stays in it" : "the map swings it");
        }
        m_BarPin[h].valid = s_held[h] || (s_pulled == h && s_waitMs && drawn);
        g_JammedCrowbarAt[h].store(m_BarPin[h].valid || (there && !taken && off < kGrabHu), std::memory_order_release);
        m_BarGlowFar[h].store(std::clamp((off - kGrabHu) / (kLightHu - kGrabHu), 0.f, 1.f), std::memory_order_relaxed);
        m_BarGlow[h].store(there && !taken && off < kLightHu ? g_JammedCrowbar.prop : 0, std::memory_order_release);
    }
    if (m_BarPin[0].valid || m_BarPin[1].valid)   // in a hand: that shows it
        for (auto& lit : m_BarGlow)
            lit.store(0, std::memory_order_release);
    if (!s_waitMs)
        s_pulled = -1;
}

void* VR::CounterGunButton(void* server) const
{
    const int index = g_CounterGunButton.load(std::memory_order_acquire);
    if (!index || !server || !m_Game)
        return nullptr;
    const void* map = DataMapOf(server);
    const char* name = nullptr;
    if (!map || !ReadBytes(server, FieldOf(map, "m_iName", kFieldString), &name, 4) || !name || SafeString(name) != "armory_glock")
        return nullptr;
    // Locked until the guard has laid it down.
    void* button = m_Game->ServerEntityByIndex(index);
    const void* bm = button ? DataMapOf(button) : nullptr;
    bool locked = true;
    return bm && IsCounterGunButton(button, bm) && ReadBytes(button, FieldOf(bm, "m_bLocked", kFieldBoolean), &locked, 1) && !locked ? button : nullptr;
}

bool VR::TakeCounterGun(void* server, void* player)
{
    void* button = CounterGunButton(server);
    if (!button || !player)
        return false;
    SendUse(button, player);
    return true;
}

void VR::PhysicalButtonServerTick(void* player)
{
    static std::vector<int> s_usables;   // ReadUsable's, for UsableAhead
    static std::vector<int> s_buttons;   // push buttons on this map
    static std::vector<ModelZone> s_modelZones;   // big buttons pressed at their drawn buttons (ModelZones)
    static int s_modelButtons = 0;       // ... how many big buttons that is
    static std::vector<int> s_openBoxes; // buttons whose box lets the body through (ButtonBoxBlocksBody)
    static std::vector<int> s_chargers;  // item_healthcharger / item_suitcharger (palm held)
    static std::vector<int> s_vents;     // breakable vents (flat hand / gun smash, SmashOn)
    static int s_wheelSkipped = 0;       // buttons that are a valve wheel or lever to the player, left to Use / the hands (WheelProps)
    static int s_bigSkipped = 0;         // big buttons with no known drawn button in them: left to Use
    static ULONGLONG s_scanMs = 0;
    static ULONGLONG s_logged = ~0ull;
    if (!m_Game || !player)
    {
        s_openBoxes.clear();
        if (!s_usables.empty())
        {
            s_usables.clear();
            std::lock_guard<std::mutex> lock(g_Usables.lock);
            g_Usables.infos.clear();
        }
        if (!s_buttons.empty() || !s_modelZones.empty() || !s_chargers.empty() || !s_vents.empty())
        {
            s_vents.clear();
            s_buttons.clear();
            g_FirePanes.clear();
            g_KnownPanes.clear();
            s_modelZones.clear();
            s_chargers.clear();
            s_logged = ~0ull;
            g_ButtonBoxCount.store(0, std::memory_order_release);
            g_HandButtonCount.store(0, std::memory_order_release);
            std::lock_guard<std::mutex> lock(g_Buttons.lock);
            g_Buttons.infos.clear();
            g_Buttons.presses.clear();
            g_Buttons.holds.clear();
            g_Buttons.smashes.clear();
        }
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (now - s_scanMs > 1000 || now < s_scanMs)
    {
        s_scanMs = now;
        s_usables.clear();
        s_buttons.clear();
        s_modelZones.clear();
        s_modelButtons = 0;
        s_chargers.clear();
        const size_t ventsBefore = s_vents.size();
        s_vents.clear();
        s_bigSkipped = 0;
        s_wheelSkipped = 0;
        if (!bmvr::ButtonsByHand())
        {
            for (int index : s_openBoxes)
                ButtonBoxBlocksBody(m_Game, index, true);
            s_openBoxes.clear();
        }
        const std::vector<int> leverButtons = [&] { BMVR_PROF("button scan: levers"); return LeverButtons(m_Game); }();
        const std::vector<Vector> wheels = [&] { BMVR_PROF("button scan: wheels"); return WheelProps(m_Game); }();
        const std::vector<Pane> panes = bmvr::ButtonsByHand() ? BreakablePanes(m_Game) : std::vector<Pane>{};
        const std::vector<ButtonModelProp> modelProps = bmvr::ButtonsByHand() ? ButtonModelProps(m_Game) : std::vector<ButtonModelProp>{};
        int counterGun = 0;
        {
        BMVR_PROF("button scan: entities");
        for (int i = 1; i < kMaxEdicts; ++i)
        {
            ButtonInfo b;
            if (ButtonInfo any; ReadUsable(m_Game, i, any))
                s_usables.push_back(i);
            if (bmvr::SmashOn() && ReadVent(m_Game, i, b))
            {
                s_vents.push_back(i);
                continue;
            }
            void* ent = m_Game->ServerEntityByIndex(i);
            if (const void* map = ent ? DataMapOf(ent) : nullptr;
                IsCharger(m_Game, ent, map))
            {
                if (ReadBox(ent, map, b, kChargerMaxHu))
                    s_chargers.push_back(i);
                continue;
            }
            if (const void* map = ent && !counterGun ? DataMapOf(ent) : nullptr; map && IsCounterGunButton(ent, map))
                counterGun = i;
            if (!bmvr::ButtonsByHand())   // chargers stay on without it
                continue;
            if (!ent || !ReadButtonAnySize(m_Game, i, b) || HandOnly(ent)
                || std::find(g_CtlButtons.begin(), g_CtlButtons.end(), i) != g_CtlButtons.end()
                || std::find(leverButtons.begin(), leverButtons.end(), i) != leverButtons.end())
                continue;
            if (std::any_of(wheels.begin(), wheels.end(),
                    [&](const Vector& w) { return ButtonDistance(b, w) < kWheelButtonHu; })
                || CarriesLever(m_Game, ent, DataMapOf(ent))
                || (bmvr::ValvesByHand() && CarriesKnob(m_Game, ent, DataMapOf(ent))))
            {
                ++s_wheelSkipped;
                continue;
            }
            // A big Use box (a side over kBigButtonHu) is pressed only at the
            // known drawn buttons in it (ModelZones: finger, or a flat-hand
            // slam on the big red ones and fire boxes); never the box itself
            // (user 2026-12-14: slamming the whole box felt wrong; 2026-12-21:
            // on the button, never anywhere on the desk). Others: Use button.
            // A small box takes the finger, unless a palm-sized button is
            // drawn in it (HEV cabinet, launch / fire consoles): slammed too.
            const bool smallBox = FitsButton(b) && !IsBigButton(b);
            if (std::vector<ModelZone> mz = ModelZones(modelProps, panes, b, smallBox); !mz.empty())
            {
                // Small box, no slam model: only the deep, nearly empty ones get here (ModelZones).
                if (smallBox && !bmvr::buttonmodels::kModels[mz.front().at.model].slam)
                {
                    ButtonBoxBlocksBody(m_Game, i, false);
                    if (std::find(s_openBoxes.begin(), s_openBoxes.end(), i) == s_openBoxes.end())
                        s_openBoxes.push_back(i);
                }
                s_modelZones.insert(s_modelZones.end(), mz.begin(), mz.end());
                ++s_modelButtons;
            }
            else if (smallBox)
                s_buttons.push_back(i);
            else
                ++s_bigSkipped;
        }
        }
        ZonesToNearestButton(m_Game, s_modelZones);
        g_CounterGunButton.store(counterGun, std::memory_order_release);
        {
            int n = 0;
            auto add = [&](int index) {
                if (const void* e = m_Game->ServerEntityByIndex(index); e && n < kHandButtonMax)
                    g_HandButton[n++].store(e, std::memory_order_relaxed);
            };
            for (int index : s_buttons)
                if (void* ent = m_Game->ServerEntityByIndex(index); ent && !IsLobbyAlarm(ent, DataMapOf(ent)) && index != counterGun)
                    add(index);
            for (const ModelZone& z : s_modelZones)
                add(z.button);
            for (int index : g_CtlButtons)
                add(index);
            g_HandButtonCount.store(n, std::memory_order_release);
        }
        // Fire-box glass: smash targets from the next scan on (ReadVent), unless
        // scripted unbreakable (health over kPaneMaxHealth).
        g_FirePanes.clear();
        for (const ModelZone& z : s_modelZones)
            if (z.pane)
                if (void* ent = m_Game->ServerEntityByIndex(z.pane))
                {
                    const void* map = DataMapOf(ent);
                    int health = 0;
                    if (map && ReadBytes(ent, FieldOf(map, "m_iHealth", kFieldInteger), &health, 4) && health > 0 && health <= kPaneMaxHealth)
                        g_FirePanes.push_back(z.pane);
                }
        if (s_vents.size() != ventsBefore)
        {
            Game::logMsg("Vent smash: %d breakable vent(s) on this map", static_cast<int>(s_vents.size()));
            static int s_ventLogs = 0;
            for (int index : s_vents)
            {
                ButtonInfo v;
                int health = 0;
                if (s_ventLogs < 60 && ReadVent(m_Game, index, v, &health))
                {
                    ++s_ventLogs;
                    void* ent = m_Game->ServerEntityByIndex(index);
                    const void* map = ent ? DataMapOf(ent) : nullptr;
                    const Vector c = v.origin + v.f * ((v.mn[0] + v.mx[0]) * 0.5f) - v.r * ((v.mn[1] + v.mx[1]) * 0.5f)
                        + v.u * ((v.mn[2] + v.mx[2]) * 0.5f);
                    Game::logMsg("Vent smash: vent %d (%s), health %d, %.0f x %.0f x %.0f u, centre (%.0f,%.0f,%.0f)", index,
                        map && ClassIs(map, "CPhysicsProp") ? "prop" : "brush", health, v.mx[0] - v.mn[0], v.mx[1] - v.mn[1],
                        v.mx[2] - v.mn[2], c.x, c.y, c.z);
                }
            }
            if (!s_vents.empty())
                TakeDamageFn();   // the offset check's log line now, not at the first smash
        }
        const ULONGLONG total = ((((static_cast<ULONGLONG>(s_buttons.size()) * 4096 + g_FirePanes.size()) * 64 + s_chargers.size()) * 64 + s_bigSkipped) * 64
            + s_wheelSkipped) * 4096 + s_modelZones.size();
        if (total != s_logged)
        {
            s_logged = total;
            Game::logMsg("Physical buttons: %d push button(s) on this map, %d zone(s) at drawn buttons in %d Use box(es), %d fire-box pane(s) to smash, %d charger(s) (palm held), %d big button(s) left to Use, %d at a valve wheel or lever (no finger press)",
                static_cast<int>(s_buttons.size()), static_cast<int>(s_modelZones.size()), s_modelButtons, static_cast<int>(g_FirePanes.size()),
                static_cast<int>(s_chargers.size()), s_bigSkipped, s_wheelSkipped);
            for (const ModelZone& z : s_modelZones)
            {
                ButtonInfo box;
                SetModelBox(box, z.at);
                const Vector c = box.origin + box.f * ((box.mn[0] + box.mx[0]) * 0.5f) - box.r * ((box.mn[1] + box.mx[1]) * 0.5f)
                    + box.u * ((box.mn[2] + box.mx[2]) * 0.5f);
                Game::logMsg("Physical buttons: button %d pressed at %s (%s %d) by %s, centre (%.0f,%.0f,%.0f)%s", z.button,
                    bmvr::buttonmodels::kModels[z.at.model].name, z.at.prop ? "prop" : "static prop", z.at.prop,
                    box.fist ? "a knock" : bmvr::buttonmodels::kModels[z.at.model].slam ? "flat-hand slam" : "finger", c.x, c.y, c.z,
                    z.pane ? (std::string(", behind glass pane ") + std::to_string(z.pane)).c_str() : "");
            }
            for (int index : s_chargers)
            {
                ButtonInfo b;
                void* ent = m_Game->ServerEntityByIndex(index);
                const void* map = ent ? DataMapOf(ent) : nullptr;
                if (map && ReadBox(ent, map, b, kChargerMaxHu))
                    Game::logMsg("Physical buttons: charger %d (%s): %.0f x %.0f x %.0f u at (%.0f,%.0f,%.0f)", index,
                        ClassIs(map, "CItem_SuitCharger") ? "HEV" : "health", b.mx[0] - b.mn[0], b.mx[1] - b.mn[1], b.mx[2] - b.mn[2],
                        b.origin.x, b.origin.y, b.origin.z);
            }
            for (int index : s_buttons)
            {
                ButtonInfo b;
                if (!ReadButton(m_Game, index, b))
                    continue;
                const Vector c = b.origin + b.f * ((b.mn[0] + b.mx[0]) * 0.5f) - b.r * ((b.mn[1] + b.mx[1]) * 0.5f)
                    + b.u * ((b.mn[2] + b.mx[2]) * 0.5f);
                if (IsBigButton(b))
                    Game::logMsg("Physical buttons: button %d is big (flat hand): %.0f x %.0f x %.0f u, centre (%.0f,%.0f,%.0f)",
                        index, b.mx[0] - b.mn[0], b.mx[1] - b.mn[1], b.mx[2] - b.mn[2], c.x, c.y, c.z);
            }
        }
    }
    Vector playerPos{};
    m_Game->LocalPlayerAbsOrigin(playerPos);
    {
        // RoomscaleCloserUseM goes up to 5 m.
        std::vector<ButtonInfo> usables;
        const float nearHu = std::max(kButtonNearHu, bmvr::g_RoomscaleCloserUseM * m_VRScale + 64.f);
        for (int index : s_usables)
        {
            ButtonInfo b;
            if (ReadUsable(m_Game, index, b) && ButtonDistance(b, playerPos) < nearHu)
                usables.push_back(b);
        }
        std::lock_guard<std::mutex> lock(g_Usables.lock);
        g_Usables.infos.swap(usables);
    }
    std::vector<ButtonInfo> infos;
    std::vector<int> passBoxes;   // Use boxes the hands pass although no zone of theirs is published (glass still there)
    if (g_JammedCrowbar.button)
        passBoxes.push_back(g_JammedCrowbar.button);
    // When each fire-box pane was first seen broken: its button zone opens
    // kPaneOpenMs later, so one punch through the glass (which already
    // presses the button through the map) does not slam the button too and
    // toggle the door back.
    static std::vector<std::pair<int, ULONGLONG>> s_paneGone;
    constexpr ULONGLONG kPaneOpenMs = 1000;
    for (int index : s_buttons)
    {
        ButtonInfo b;
        if (index == g_CounterGunButton.load(std::memory_order_relaxed))
        {
            passBoxes.push_back(index);   // nothing is drawn there
            continue;
        }
        if (ReadButton(m_Game, index, b) && ButtonDistance(b, playerPos) < kButtonNearHu)
        {
            b.big = IsBigButton(b);
            void* ent = m_Game->ServerEntityByIndex(index);
            b.item = ent && NameHas(ent, DataMapOf(ent), "uniform_btn");
            infos.push_back(b);
        }
    }
    for (const ModelZone& z : s_modelZones)
    {
        ButtonInfo btn, box;
        ButtonModelProp at = z.at;
        if (!ReadButtonAnySize(m_Game, z.button, btn) || (at.prop && (!ReadButtonModelProp(m_Game, at.prop, at)
            || std::strcmp(bmvr::buttonmodels::kModels[at.model].name, bmvr::buttonmodels::kModels[z.at.model].name) != 0)))
            continue;
        at.model = z.at.model;   // the row of this zone, not the model's first
        SetModelBox(box, at);
        if (ButtonDistance(box, playerPos) >= kButtonNearHu)
            continue;
        if (z.pane)   // fire box: glass first
        {
            auto gone = std::find_if(s_paneGone.begin(), s_paneGone.end(), [&](const auto& g) { return g.first == z.pane; });
            if (PaneIntact(m_Game, z))
            {
                if (gone != s_paneGone.end())
                    s_paneGone.erase(gone);   // index reused by a new pane
                passBoxes.push_back(z.button);
                continue;
            }
            const ULONGLONG nowMs = GetTickCount64();
            if (gone == s_paneGone.end())
            {
                s_paneGone.emplace_back(z.pane, nowMs);
                Game::logMsg("Physical buttons: glass pane %d of button %d broken, its button zone opens in %llu ms", z.pane, z.button, kPaneOpenMs);
                passBoxes.push_back(z.button);
                continue;
            }
            if (nowMs - gone->second < kPaneOpenMs)
            {
                passBoxes.push_back(z.button);
                continue;
            }
        }
        box.index = z.button;
        box.locked = btn.locked;
        box.big = bmvr::buttonmodels::kModels[at.model].slam;   // flat-hand slam, else the finger
        box.recess = bmvr::buttonmodels::kModels[at.model].recess;
        box.sunk = bmvr::buttonmodels::kModels[at.model].sunk;
        box.passBox = true;   // the hands pass the button's own Use box (a whole console / the fire-door slab)
        infos.push_back(box);
        if (box.big)
            if (const int slab = DoorSlabAround(m_Game, z.button, at))
                passBoxes.push_back(slab);
    }
    for (int index : s_chargers)
    {
        ButtonInfo b;
        void* ent = m_Game->ServerEntityByIndex(index);
        const void* map = ent ? DataMapOf(ent) : nullptr;
        if (!map || !ReadBox(ent, map, b, kChargerMaxHu) || ButtonDistance(b, playerPos) >= kButtonNearHu)
            continue;
        b.index = index;
        b.big = b.hold = true;
        b.panel = ClassIs(map, "CItem_HealthCharger") ? 1 : ClassIs(map, "CItem_SuitCharger") ? 2 : 0;
        infos.push_back(b);
    }
    if (bmvr::SmashOn() && TakeDamageFn())
        for (int index : s_vents)
        {
            ButtonInfo b;
            if (ReadVent(m_Game, index, b) && ButtonDistance(b, playerPos) < kButtonNearHu)
                infos.push_back(b);
        }
    {
        int n = 0;
        std::vector<int> listed;   // a button with several zones (ModelZones) once
        for (const ButtonInfo& b : infos)
            if (b.passBox || (!b.big && !b.hold))
                passBoxes.push_back(b.index);
        for (int index : passBoxes)
            if (n < kButtonBoxMax && std::find(listed.begin(), listed.end(), index) == listed.end())
                if (const void* ce = m_Game->GetClientEntity(index))
                {
                    listed.push_back(index);
                    g_ButtonBox[n++].store(ce, std::memory_order_relaxed);
                }
        g_ButtonBoxCount.store(n, std::memory_order_release);
    }
    std::vector<int> presses, holds;
    std::vector<VentSmash> smashes;
    {
        std::lock_guard<std::mutex> lock(g_Buttons.lock);
        g_Buttons.infos.swap(infos);
        presses.swap(g_Buttons.presses);
        smashes.swap(g_Buttons.smashes);
        holds = g_Buttons.holds;
    }
    for (const VentSmash& v : smashes)
    {
        ButtonInfo b;
        int before = 0;
        if (!bmvr::SmashOn() || !ReadVent(m_Game, v.index, b, &before))
            continue;
        void* const vent = m_Game->ServerEntityByIndex(v.index);
        // A vent cover (a prop) only falls apart when damaged: a weapon's blow brings its own sound, this one has none
        // (user 2026-12-29: silent). Grates and panes (func_breakable) have theirs.
        const bool heard = ClassIs(DataMapOf(vent), "CPhysicsProp") && EntitySound(vent, "MetalVent.ImpactHard");
        const int answer = SmashVent(vent, player, v.pos, v.dir, bmvr::g_VentSmashDamage);
        ButtonInfo after;
        int left = 0;
        const bool still = ReadVent(m_Game, v.index, after, &left);
        Game::logMsg("Vent smash: %s hit vent %d at %.0f cm/s, %.0f damage, TakeDamage %d, health %d -> %s%s", v.gun ? "gun" : "hand",
            v.index, v.speedCmS, bmvr::g_VentSmashDamage, answer, before, still ? std::to_string(left).c_str() : "broken", heard ? ", with the hit's sound" : "");
    }
    // Scans under way (IsScanner): Use every tick, as the game's PlayerUse does for a held button, until the scanner is
    // all the way round (the map then locks it) or the time is up.
    struct Scan { int index; ULONGLONG endMs; bool full; };
    static std::vector<Scan> s_scans;
    for (int index : presses)
        if (void* ent = m_Game->ServerEntityByIndex(index))
        {
            float seconds = 0.f;
            if (IsScanner(m_Game, ent, DataMapOf(ent), &seconds) && !ReadWheel(ent).locked)
            {
                if (std::none_of(s_scans.begin(), s_scans.end(), [&](const Scan& s) { return s.index == index; }))
                    s_scans.push_back(Scan{ index, now + static_cast<ULONGLONG>(seconds * 1500.f) + 500, false });
            }
            else
                SendUse(ent, player);
        }
    for (size_t i = 0; i < s_scans.size();)
    {
        Scan& s = s_scans[i];
        void* ent = m_Game->ServerEntityByIndex(s.index);
        const bool there = ent && IsScanner(m_Game, ent, DataMapOf(ent));
        const WheelState w = there ? ReadWheel(ent) : WheelState{};
        if (there && !s.full && WheelPos(w) > 0.999f)
        {
            s.full = true;
            s.endMs = std::min(s.endMs, now + 150);   // a map that does not lock it: no second scan
        }
        if (!there || w.locked || now > s.endMs)
        {
            static int s_scanLogs = 0;
            if (s_scanLogs++ < 20)
                Game::logMsg("Physical button: scanner %d %s", s.index, there && (w.locked || s.full) ? "scan done" : "scan stopped early");
            s_scans.erase(s_scans.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        SendUse(ent, player);
        ++i;
    }
    // A palm on a charger: as the game's PlayerUse does for a held Use
    // button: every tick while the charger takes continuous Use (it switches
    // itself off ~0.25 s after the last one), once per contact otherwise (an
    // empty charger turns to impulse Use: one deny click, not one every
    // 0.62 s while the palm rests on it).
    static std::vector<int> s_prevHolds;
    for (int index : holds)
        if (void* ent = m_Game->ServerEntityByIndex(index))
        {
            constexpr int kCapImpulse = 0x10, kCapContinuous = 0x20, kCapOnOff = 0x40;
            const int caps = ObjectCaps(ent);
            const bool fresh = std::find(s_prevHolds.begin(), s_prevHolds.end(), index) == s_prevHolds.end();
            if ((caps & kCapContinuous) || (fresh && (caps & (kCapImpulse | kCapOnOff))))
                SendUse(ent, player);
        }
    s_prevHolds = holds;
}

void VR::TrackedHands(bool (&valid)[2], Vector (&pos)[2], QAngle (&ang)[2]) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    valid[0] = m_LeftControllerTrackingValid;
    valid[1] = m_PhysicalRightTrackingValid;
    pos[0] = m_LeftControllerPosAbs;
    pos[1] = m_PhysicalRightPosAbs;
    ang[0] = m_LeftControllerAngAbs;
    ang[1] = m_PhysicalRightAngAbs;
}

bool VR::HandTaken(int hand) const
{
    return (hand == (bmvr::g_LeftHanded ? 0 : 1) ? GunInHand()
            : (m_TwoHandActive || m_SupportNearGun.load(std::memory_order_acquire)
                || MagReload::g_State.load(std::memory_order_relaxed) == MagReload::kInHand))
        || (m_LadderPin[hand].valid && bmvr::LaddersByHand()) || m_ValvePin[hand].valid
        || m_ValveTouch[hand].load(std::memory_order_acquire)
        || (m_GrabLatched && m_GrabHandLeft == (hand == 0)) || HandHoldsProp(hand == 0);
}

void VR::PhysicalButtonStep()
{
    static int s_armed[2] = { 0, 0 };   // button this hand pressed; 0 = ready (tip back from the press depth)
    static int s_armedLogs = 0;
    static int s_pointAt[2] = { 0, 0 }; // button this hand points at (hysteresis); 0 = none
    static ULONGLONG s_pointMs[2] = { 0, 0 };
    static ULONGLONG s_lastMs = 0;
    static bool s_tipLogged = false;
    static bool s_palmLogged = false;
    static bool s_slowLogged[2] = { false, false };   // a slow palm in this big button was logged (once per entry)
    // Last time each palm was clear of every slam / smash box: a slam counts
    // only on the way in (within kSlamWindowS of being clear), never while
    // the palm rests in a box or pulls out of it quickly (headless
    // 2026-12-21: pulling back out of a fire box pressed it).
    static double s_palmFreeS[2] = { 0.0, 0.0 };
    // Hand speed for big buttons: tracking-space controller positions (the
    // body's own movement does not count), any direction; the peak over the
    // last kSlamWindowS counts, so the hand may already slow down as it
    // reaches the button.
    struct Sample { double t; Vector p; };
    static Sample s_hist[2][16]{};
    static int s_histN[2] = { 0, 0 };
    constexpr double kSpeedSpanS = 0.03;    // speed over at least this much time
    constexpr double kSlamWindowS = 0.15;   // peak speed kept this long
    static float s_peak[2] = { 0.f, 0.f };
    static double s_peakT[2] = { 0.0, 0.0 };
    const double nowS = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const ULONGLONG now = GetTickCount64();
    const float dt = s_lastMs && now > s_lastMs ? std::min(0.1f, (now - s_lastMs) / 1000.f) : 0.015f;
    s_lastMs = now;
    std::vector<ButtonInfo> infos;
    if (m_Game)   // buttons only with ButtonsByHand() (server tick); chargers always
    {
        std::lock_guard<std::mutex> lock(g_Buttons.lock);
        infos = g_Buttons.infos;
    }
    // The drawn button a hand is on: when the game drops it after the press,
    // its surface stays until the hand is off it (the finger went on through
    // the panel). It takes no press.
    static ButtonInfo s_keep[2];
    static bool s_keepOn[2] = { false, false };
    for (int h = 0; h < 2; ++h)
        if (s_keepOn[h] && std::none_of(infos.begin(), infos.end(), [&](const ButtonInfo& i) { return i.index == s_keep[h].index; }))
        {
            infos.push_back(s_keep[h]);
            infos.back().spent = true;
        }
    const Vector body = BodyOrigin();
    bool valid[2]{};
    Vector pos[2]{};
    QAngle ang[2]{};
    TrackedHands(valid, pos, ang);
    const bool blockedAll = infos.empty() || IsMenuUp() || m_WeaponMenuOpen;
    const int gunHand = bmvr::g_LeftHanded ? 0 : 1;
    const bool gunOut = GunInHand();
    const float ucm = (m_VRScale > 1.f ? m_VRScale : 39.37f) * 0.01f;   // units per cm
    float speedCm[2] = { 0.f, 0.f };
    Vector move[2]{};   // now, in the world, units/s (speedCm is the peak of the last kSlamWindowS)
    for (int h = 0; h < 2; ++h)
    {
        if (!valid[h])
        {
            s_histN[h] = 0;
            s_peak[h] = 0.f;
            continue;
        }
        Sample* hist = s_hist[h];
        int& n = s_histN[h];
        if (n == 16)
        {
            std::memmove(hist, hist + 1, sizeof(Sample) * 15);
            n = 15;
        }
        hist[n++] = Sample{ nowS, pos[h] };
        // Newest sample at least kSpeedSpanS old (else the oldest one).
        int o = 0;
        for (int i = n - 2; i >= 0; --i)
            if (nowS - hist[i].t >= kSpeedSpanS)
            {
                o = i;
                break;
            }
        const double span = nowS - hist[o].t;
        const float v = span > 0.005 && span < 0.25 ? static_cast<float>((pos[h] - hist[o].p).Length() / span) / ucm : 0.f;
        if (v > 0.f)
            move[h] = (ControllerTrackingToWorld(body, pos[h]) - ControllerTrackingToWorld(body, hist[o].p)) * static_cast<float>(1.0 / span);
        if (v >= s_peak[h] || nowS - s_peakT[h] > kSlamWindowS)
        {
            s_peak[h] = v;
            s_peakT[h] = nowS;
        }
        speedCm[h] = s_peak[h];
    }
    // The hand's fastest speed into this box over the last kSlamWindowS, for its point at p (cm/s).
    auto peakInto = [&](int h, const ButtonInfo& b, const Vector& p) {
        float most = 0.f;
        for (int i = s_histN[h] - 1; i > 0 && nowS - s_hist[h][i].t < kSlamWindowS; --i)
        {
            int o = i - 1;
            while (o > 0 && s_hist[h][i].t - s_hist[h][o].t < kSpeedSpanS)
                --o;
            const double span = s_hist[h][i].t - s_hist[h][o].t;
            if (span > 0.005 && span < 0.25)
                most = std::max(most, SpeedInto(b, p, (ControllerTrackingToWorld(body, s_hist[h][i].p) - ControllerTrackingToWorld(body, s_hist[h][o].p))
                    * static_cast<float>(1.0 / span)) / ucm);
        }
        return most;
    };
    // Nearest button per hand (distance from the hand), the hand's fingertip and palm.
    float nearD[2] = { 1e9f, 1e9f };
    const ButtonInfo* nearB[2] = { nullptr, nullptr };
    Vector tip[2]{}, tipLocal[2]{};
    Vector palm[2]{};
    Vector fist[2]{}, fistLocal[2]{};   // middle of the closed fingers, for what is knocked on
    auto contact = [&](int h, const ButtonInfo& b) { return b.fist ? fist[h] : palm[h]; };
    Vector palmSkin[2]{};   // the palm's surface over that centre (controller frame)
    Vector palmAlong[2]{}, palmAcross[2]{};   // that surface's directions: to the knuckles, to the side
    for (int h = 0; h < 2; ++h)
    {
        const bool left = h == 0;
        const bool busy = blockedAll || !valid[h]
            || HandTaken(h);
        if (busy)
            continue;
        Vector f, r, u;
        QAngle::AngleVectors(ang[h], &f, &r, &u);
        const Vector ctrl = ControllerTrackingToWorld(body, pos[h]);
        // Fingertip: the drawn glove's index finger (last joint + its
        // segment again, ~ the nail) when the glove pass published it for
        // this controller; else a fixed point ahead of the controller.
        Vector local(kTipFallbackHu, 0.f, 0.f);
        // Palm centre: between the wrist and the four knuckles of the drawn
        // glove (any finger pose), then the ButtonPalm* rows (controller
        // frame, cm); else on the controller.
        Vector palmLocal(0.f, 0.f, 0.f);
        Vector knock(0.f, 0.f, 0.f);
        Vector palmOut(0.f, left ? 1.f : -1.f, 0.f), palmTo(1.f, 0.f, 0.f);
        {
            float rel[EngineOffHand::kJoints][12];
            int anchor = -1;
            const int side = (left != bmvr::g_LeftHanded) ? 0 : 1;
            const bool glove = EngineOffHand::Read(side, rel, 250, &anchor) && anchor == EngineOffHand::kController;
            if (glove)
            {
                Vector knuckles(0.f, 0.f, 0.f);
                for (int j : { 4, 7, 10, 13 })
                    knuckles += Vector(rel[j][3], rel[j][7], rel[j][11]);
                const Vector p = Vector(rel[0][3], rel[0][7], rel[0][11]) * 0.4f + knuckles * (0.6f / 4.f);
                if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && p.Length() < 15.f)
                {
                    palmLocal = p;
                    for (int j : { 4, 7, 10, 13 })   // the fist: between the knuckles and the fingers' middle joints
                        knock += Vector(rel[j][3] + rel[j + 1][3], rel[j][7] + rel[j + 1][7], rel[j][11] + rel[j + 1][11]) * (1.f / 8.f);
                    const Vector across = Vector(rel[4][3], rel[4][7], rel[4][11]) - Vector(rel[13][3], rel[13][7], rel[13][11]);
                    Vector n = CrossProduct(across, knuckles * 0.25f - Vector(rel[0][3], rel[0][7], rel[0][11]));
                    if (n.Dot(palmOut) < 0.f)   // the left palm faces right
                        n = n * -1.f;
                    if (VectorNormalize(n) > 0.1f)
                    {
                        palmOut = n;
                        palmTo = knuckles * 0.25f - Vector(rel[0][3], rel[0][7], rel[0][11]);
                        VectorNormalize(palmTo);
                    }
                    if (!s_palmLogged)
                    {
                        s_palmLogged = true;
                        Game::logMsg("Physical buttons: palm centre at (%.1f, %.1f, %.1f) in the controller frame", p.x, p.y, p.z);
                    }
                }
            }
            if (glove && m_ButtonPoint[h].load(std::memory_order_relaxed) > 0.9f && !m_ButtonFlat[h].load(std::memory_order_relaxed))
            {
                const Vector j2(rel[5][3], rel[5][7], rel[5][11]), j3(rel[6][3], rel[6][7], rel[6][11]);
                const Vector t = j3 + (j3 - j2) * 1.3f;   // the glove mesh's fingertip (0.9 was 3 mm short)
                if (std::isfinite(t.x) && std::isfinite(t.y) && std::isfinite(t.z) && t.Length() < 15.f)
                {
                    local = t;
                    if (!s_tipLogged)
                    {
                        s_tipLogged = true;
                        Game::logMsg("Physical buttons: pointing fingertip at (%.1f, %.1f, %.1f) in the controller frame (fallback %.1f ahead)",
                            t.x, t.y, t.z, kTipFallbackHu);
                    }
                }
            }
        }
        tipLocal[h] = local;
        constexpr float kPalmSkinHu = 1.5f;   // palm centre (between the joints) to the glove's skin, measured on its mesh
        palmSkin[h] = palmLocal + palmOut * kPalmSkinHu;
        palmAlong[h] = palmTo;
        fistLocal[h] = knock;
        fist[h] = ctrl + f * knock.x + r * knock.y + u * knock.z;
        palmAcross[h] = CrossProduct(palmOut, palmTo);
        tip[h] = ctrl + f * local.x + r * local.y + u * local.z;
        palm[h] = ctrl + f * (palmLocal.x + bmvr::g_ButtonPalmFwdCm * ucm) + r * (palmLocal.y + bmvr::g_ButtonPalmSideCm * ucm)
            + u * (palmLocal.z + bmvr::g_ButtonPalmUpCm * ucm);
        if (std::none_of(infos.begin(), infos.end(), [&](const ButtonInfo& i) {
                return i.big && !i.hold && ButtonDistance(i, contact(h, i)) <= bmvr::g_ButtonPalmRadiusCm * ucm; }))
            s_palmFreeS[h] = nowS;
        // Reach goes by a fixed point ahead of the controller, not the
        // posed fingertip: that moves with the pose, and at the edge the
        // pose then switched itself on and off (user 2026-12-11).
        const Vector reach = ctrl + f * kTipFallbackHu;
        for (const ButtonInfo& b : infos)
        {
            if (b.smash && !bmvr::SmashByHand())
                continue;
            float d = std::min(ButtonDistance(b, reach), ButtonDistance(b, ctrl));
            // The button already pointed at wins within its wider zone; of
            // its zones (8 soda buttons = one func_button) the nearest one.
            if (b.index == s_pointAt[h] && (d < kPointOutHu || now - s_pointMs[h] < kPointHoldMs))
                d -= 1000.f;
            if (d < nearD[h])
            {
                nearD[h] = d;
                nearB[h] = &b;
            }
        }
    }
    // Both hands at the same button: both point, each presses on its own
    // (one press per step, below). The old "nearer one only" compared the
    // hysteresis-biased distances, so the hand that got there first (e.g.
    // hanging at the side) kept it and the reaching hand did nothing
    // (user 2026-12-21).
    std::vector<int> presses;
    std::vector<VentSmash> smashes;
    static int s_held[2] = { 0, 0 };   // charger this palm rested on last step
    int holding[2] = { 0, 0 };          // ... and this step
    // At a recessed button: the zone the fingertip is in front of (or in),
    // sideways within kRecessSideHu, a little more once it is there.
    {
        constexpr float kRecessSideHu = 2.f, kRecessSideOutHu = 4.f, kRecessFrontHu = 10.f;
        static bool s_in[2] = { false, false };
        FingerRecess at[2];
        for (int h = 0; h < 2; ++h)
        {
            float best = s_in[h] ? kRecessSideOutHu : kRecessSideHu;
            if (nearB[h] && nearB[h]->recess && nearD[h] < kPointHu)
                for (const ButtonInfo& i : infos)
                {
                    if (!i.recess || i.index != nearB[h]->index)
                        continue;
                    const Vector d = tip[h] - i.origin;
                    const float x = d.Dot(i.f), y = -d.Dot(i.r), z = d.Dot(i.u);
                    const float sx = std::max({ 0.f, i.mn[0] - x, x - i.mx[0] }), sz = std::max({ 0.f, i.mn[2] - z, z - i.mx[2] });
                    const float side = sqrtf(sx * sx + sz * sz);
                    if (side > best || y < i.mn[1] || y > i.mx[1] + kRecessFrontHu)
                        continue;
                    best = side;
                    at[h].ms = now;
                    at[h].normal = i.r * -1.f;
                    at[h].face = i.origin + at[h].normal * i.mx[1];
                    at[h].tipLocal = tipLocal[h];
                }
            if ((at[h].ms != 0) != s_in[h])
            {
                s_in[h] = at[h].ms != 0;
                static int s_recessLogs = 0;
                if (s_recessLogs++ < 40)
                    Game::logMsg("Physical button: %s finger %s button %d in its recess, tip (%.1f,%.1f,%.1f)", h == 0 ? "left" : "right",
                        s_in[h] ? "at" : "left", s_in[h] ? nearB[h]->index : s_pointAt[h], tip[h].x, tip[h].y, tip[h].z);
            }
        }
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        for (int h = 0; h < 2; ++h)
            m_FingerRecess[h] = at[h];
    }
    // A drawn button (not one in a recess, above): the fingertip, or the palm,
    // stops on its surface. The side it stops at is the one it came in
    // through (kept while it is inside). Only the drawn hand: a press still
    // goes by the real one.
    {
        static int s_side[2] = { -1, -1 };          // 0..5: axis * 2 + (high side)
        static Vector s_sideAt[2]{};                // of the zone at this place
        VR::ButtonStop stop[2];
        for (int h = 0; h < 2; ++h)
        {
            const ButtonInfo* zone = nullptr;
            const bool flat = nearB[h] && nearB[h]->big;
            float best = kPointHu;
            if (nearB[h] && nearD[h] < kPointHu)
                for (const ButtonInfo& i : infos)
                {
                    if (i.index != nearB[h]->index || !i.passBox || i.recess || i.hold || i.smash)
                        continue;
                    const float d = ButtonDistance(i, flat ? contact(h, i) : tip[h]);
                    if (d < best)
                    {
                        best = d;
                        zone = &i;
                    }
                }
            s_keepOn[h] = zone && best < (s_keepOn[h] ? kPointHu : kRearmGapHu) && s_side[h] >= 0;
            if (s_keepOn[h])
                s_keep[h] = *zone;
            if (!zone)
            {
                s_side[h] = -1;
                continue;
            }
            const Vector at = flat ? contact(h, *zone) : tip[h];
            const Vector d = at - zone->origin;
            const Vector axes[3] = { zone->f, zone->r * -1.f, zone->u };
            if (zone->top.LengthSqr() > 0.5f)
            {
                // Its own top: from the moment the hand is in front of it, while it stays over the button.
                constexpr float kOverHu = 1.5f;
                const float front = (at - zone->topAt).Dot(zone->top);
                bool over = true;
                for (int k = 0; k < 3; ++k)
                    if (fabsf(zone->top.Dot(axes[k])) < 0.9f)   // sideways to the top
                    {
                        // where the hand would come through the top's plane
                        const float l = (d - zone->top * front).Dot(axes[k]);
                        over = over && l > zone->mn[k] - kOverHu && l < zone->mx[k] + kOverHu;
                    }
                if (front > 0.f)
                    s_side[h] = 6;
                else if (!over || s_side[h] != 6 || s_sideAt[h].DistToSqr(zone->origin) > 0.25f)
                    s_side[h] = -1;
                s_sideAt[h] = zone->origin;
                if (s_side[h] < 0 || !over)
                    continue;
                stop[h].ms = now;
                stop[h].normal = zone->top;
                stop[h].sunk = zone->sunk;
                stop[h].face = zone->topAt;
                stop[h].tipLocal = flat ? palmSkin[h] : tipLocal[h];
                if (zone->fist)
                {
                    // The fist's side toward the surface, however it is turned.
                    constexpr float kFistHu = 1.5f;
                    Vector hf, hr, hu;
                    QAngle::AngleVectors(ang[h], &hf, &hr, &hu);
                    stop[h].tipLocal = fistLocal[h] - Vector(zone->top.Dot(hf), zone->top.Dot(hr), zone->top.Dot(hu)) * kFistHu;
                }
                else if (flat)
                {
                    stop[h].along = palmAlong[h];
                    stop[h].across = palmAcross[h];
                    stop[h].centre = zone->origin;
                    for (int k = 0; k < 3; ++k)
                    {
                        stop[h].centre += axes[k] * ((zone->mn[k] + zone->mx[k]) * 0.5f);
                        stop[h].radius = std::max(stop[h].radius, (zone->mx[k] - zone->mn[k]) * 0.5f);
                    }
                }
                continue;
            }
            float out = 0.f;
            int side = -1;
            for (int k = 0; k < 3; ++k)
            {
                const float l = d.Dot(axes[k]);
                if (l - zone->mx[k] > out) { out = l - zone->mx[k]; side = k * 2 + 1; }
                if (zone->mn[k] - l > out) { out = zone->mn[k] - l; side = k * 2; }
            }
            // Out at the back of a shallow box (the microwave's panel, 2 u) is still in through the front.
            constexpr float kThroughHu = 6.f;
            const bool same = s_side[h] >= 0 && s_side[h] < 6 && s_sideAt[h].DistToSqr(zone->origin) <= 0.25f;
            if (side >= 0 && !(same && side == (s_side[h] ^ 1) && out < kThroughHu))
                s_side[h] = side;
            else if (s_sideAt[h].DistToSqr(zone->origin) > 0.25f)
                s_side[h] = -1;   // another zone, and already inside: no stop
            s_sideAt[h] = zone->origin;
            if (s_side[h] < 0 || s_side[h] > 5)
                continue;
            const int k = s_side[h] / 2;
            const bool high = (s_side[h] & 1) != 0;
            stop[h].ms = now;
            stop[h].normal = axes[k] * (high ? 1.f : -1.f);
            stop[h].face = zone->origin + axes[k] * (high ? zone->mx[k] : zone->mn[k]);
            stop[h].tipLocal = flat ? palmSkin[h] : tipLocal[h];
        }
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        for (int h = 0; h < 2; ++h)
            m_ButtonStop[h] = stop[h];
    }
    // A health / HEV charger: the drawn hand stays in front of its panel. From where the hand goes flat on.
    {
        VR::ChargerStop at[2];
        for (int h = 0; h < 2; ++h)
            if (const ButtonInfo* b = nearB[h]; b && b->hold && b->panel && nearD[h] < kPointHu)
            {
                at[h].ms = now;
                at[h].origin = b->origin;
                at[h].f = b->f;
                at[h].r = b->r;
                at[h].u = b->u;
                at[h].hev = b->panel == 2;
                at[h].skin = palmSkin[h];
                at[h].along = palmAlong[h];
                at[h].across = palmAcross[h];
            }
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        for (int h = 0; h < 2; ++h)
            m_ChargerStop[h] = at[h];
    }
    for (int h = 0; h < 2; ++h)
    {
        const ButtonInfo* b = nearB[h];
        const bool point = b && nearD[h] < kPointHu;
        if (point && s_pointAt[h] != b->index)
        {
            s_pointAt[h] = b->index;
            s_pointMs[h] = now;
            s_slowLogged[h] = false;
        }
        else if (!point)
            s_pointAt[h] = 0;
        if (point)   // kept while the pose blends out
        {
            m_ButtonFlat[h].store(b->big, std::memory_order_relaxed);
            m_ButtonFist[h].store(b->fist, std::memory_order_relaxed);
        }
        const float palmR = bmvr::g_ButtonPalmRadiusCm * ucm;
        // Into the pose in ~0.1 s, out in ~0.2 s, from where the hand points on. Not faded in over the distance: from further
        // out the change was too slow to notice at the button (headset, user 2026-12-28).
        float amt = m_ButtonPoint[h].load(std::memory_order_relaxed);
        amt = point && !b->item ? std::min(1.f, amt + dt * 10.f) : std::max(0.f, amt - dt * 5.f);
        m_ButtonPoint[h].store(amt, std::memory_order_relaxed);
        if (point && b->hold)
        {
            // Charger (user 2026-12-13): flat hand, the palm resting on it
            // holds Use; a little slack before it lets go, so the hand may
            // drift. No speed needed.
            static int s_holdLogs = 0;
            const float d = ButtonDistance(*b, palm[h]);
            const bool on = amt >= 0.6f && d <= palmR + (s_held[h] == b->index ? kRearmHu : 0.f);
            if (on != (s_held[h] == b->index) && s_holdLogs < 30)
            {
                ++s_holdLogs;
                Game::logMsg("Physical button: %s palm %s charger %d (%.1f u from the box)", h == 0 ? "left" : "right",
                    on ? "on" : "off", b->index, d);
            }
            if (on && s_held[h] != b->index)
                Buzz(bmvr::haptics::Ev::ChargerPalm, h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
            holding[h] = on ? b->index : 0;
            s_armed[h] = 0;
            continue;
        }
        if (s_armed[h])
        {
            // A button can have several zones (fire boxes): the nearest one
            // counts. A fingertip re-arms kRearmGapHu back from its press
            // depth, not only once out of the box: the drawn hand rests on
            // the button's model while the real tip is inside the box, so a
            // short poke never left it (bm_c3a2h lift call button pressed
            // while locked, then never again by finger; user 2026-12-18).
            float wasD = 1e9f;
            for (const ButtonInfo& i : infos)
                if (i.index == s_armed[h])
                    wasD = std::min(wasD, i.big ? ButtonDistance(i, contact(h, i)) - palmR
                                                : std::max(-kPressMarginHu, ButtonPressDepth(i, ucm)) - ButtonDepth(i, tip[h]));
            if (!point || wasD > (nearB[h] && nearB[h]->big ? kRearmHu : kRearmGapHu))
            {
                if (s_armedLogs < 40 && point)
                {
                    ++s_armedLogs;
                    Game::logMsg("Physical button: %s finger ready for button %d again", h == 0 ? "left" : "right", s_armed[h]);
                }
                s_armed[h] = 0;
            }
            continue;
        }
        if (!point || (amt < 0.6f && !b->item) || b->spent)   // (an item is taken without the pose)
            continue;
        if (b->big)
        {
            // Palm sphere touching the box, on a quick move (any direction:
            // some are on walls or slanted).
            const Vector at = contact(h, *b);
            const float palmD = ButtonDistance(*b, at);
            if (palmD > palmR)
            {
                s_slowLogged[h] = false;
                // A quick move that ends near the button but not on it: log where (a zone on the wrong part of the
                // model looks like this; user 2026-12-21, desk console).
                static ULONGLONG s_missMs = 0;
                static int s_missLogs = 0;
                if (!b->smash && palmD < kPointHu && speedCm[h] >= bmvr::g_ButtonSlamSpeedCmS && s_missLogs < 40 && now - s_missMs > 1000)
                {
                    s_missMs = now;
                    ++s_missLogs;
                    Game::logMsg("Physical button: %s palm at (%.0f,%.0f,%.0f), %.0f cm/s, %.1f u from big button %d (touches within %.1f): no press yet",
                        h == 0 ? "left" : "right", at.x, at.y, at.z, speedCm[h], palmD, b->index, palmR);
                }
                continue;
            }
            if (nowS - s_palmFreeS[h] > kSlamWindowS)
                continue;   // the palm was already in: resting there or pulling out, not a slam
            const float need = b->glass ? bmvr::g_SmashWindowHandCmS : b->smash ? bmvr::g_VentSmashSpeedCmS
                : b->fist ? std::min(kKnockSpeedCmS, bmvr::g_ButtonSlamSpeedCmS) : bmvr::g_ButtonSlamSpeedCmS;
            // A button: how fast the hand goes into it as it touches. By its peak, reaching for it quickly and laying the hand
            // down pressed it (user 2026-12-28: 54..76 cm/s, need 35). Glass: its peak into the pane, as a window. A vent: the peak.
            const float into = b->glass ? peakInto(h, *b, palm[h]) : b->smash ? speedCm[h] : SpeedInto(*b, at, move[h]) / ucm;
            if (need > 0.f && into < need)
            {
                if (!s_slowLogged[h])
                {
                    s_slowLogged[h] = true;
                    Game::logMsg("Physical button: %s palm on %s %d at %.0f cm/s (peak %.0f), needs %.0f: no %s", h == 0 ? "left" : "right",
                        b->glass ? "fire box glass" : b->smash ? "vent" : "big button", b->index, into, speedCm[h], need, b->smash ? "smash" : "press");
                }
                continue;
            }
        }
        else if (std::none_of(infos.begin(), infos.end(), [&](const ButtonInfo& i) {   // any of its zones
                     return i.index == b->index && !i.big && ButtonDepth(i, tip[h]) >= std::max(-kPressMarginHu, ButtonPressDepth(i, ucm)); }))
            continue;
        s_armed[h] = b->index;
        if (b->smash)
        {
            smashes.push_back(VentSmash{ b->index, palm[h], SmashDir(*b, palm[h]), speedCm[h], false });
            Buzz(bmvr::haptics::Ev::HandKnock, h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
            Game::logMsg("Physical button: %s palm smashed vent %d at %.0f cm/s", h == 0 ? "left" : "right", b->index, speedCm[h]);
            continue;
        }
        if (std::find(presses.begin(), presses.end(), b->index) == presses.end())
            presses.push_back(b->index);
        Buzz(b->fist ? bmvr::haptics::Ev::HandKnock : b->big ? bmvr::haptics::Ev::ButtonSlam : bmvr::haptics::Ev::ButtonPress, h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand);
        if (b->big)
            Game::logMsg("Physical button: %s %s big button %d at (%.0f,%.0f,%.0f), %.0f cm/s into it (peak %.0f)%s", h == 0 ? "left" : "right",
                b->fist ? "fist knocked on" : "palm pressed", b->index, b->origin.x, b->origin.y, b->origin.z, SpeedInto(*b, contact(h, *b), move[h]) / ucm, speedCm[h], b->locked ? " (locked: the game refuses)" : "");
        else
            Game::logMsg("Physical button: %s finger pressed button %d at (%.0f,%.0f,%.0f)%s", h == 0 ? "left" : "right",
                b->index, b->origin.x, b->origin.y, b->origin.z, b->locked ? " (locked: the game refuses)" : "");
    }
    for (int h = 0; h < 2; ++h)
    {
        s_held[h] = holding[h];
        m_ChargerPalm[h].store(holding[h], std::memory_order_release);
    }
    // The held gun (not the crowbar: it has its own swing) knocks a vent out:
    // any part of it as the wall check built it (raw controller pose) in the
    // vent's box on a quick move. Once per contact.
    {
        static int s_gunArmed = 0;
        int touching = 0;
        Vector at{};
        const ButtonInfo* hitVent = nullptr;
        GunSmashParts parts;
        {
            std::lock_guard<std::mutex> lock(m_GunSmashLock);
            parts = m_GunSmashParts;
        }
        if (bmvr::SmashOn() && gunOut && valid[gunHand] && !blockedAll && now - parts.ms < 150 && !IsCrowbarEquipped())
            for (const ButtonInfo& b : infos)
            {
                if (!b.smash)
                    continue;
                for (int i = 0; i < parts.shape.n && !touching; ++i)
                    for (int k = 0; k <= 4 && !touching; ++k)
                    {
                        const Vector p = parts.pivot + parts.shape.a[i] + (parts.shape.b[i] - parts.shape.a[i]) * (k * 0.25f);
                        if (ButtonDistance(b, p) <= parts.shape.half[i])
                        {
                            touching = b.index;
                            at = p;
                            hitVent = &b;
                        }
                    }
                if (touching)
                    break;
            }
        if (touching && touching != s_gunArmed)
        {
            const float sp = hitVent->glass ? peakInto(gunHand, *hitVent, at) : speedCm[gunHand];
            const float need = hitVent->glass ? bmvr::g_SmashWindowGunCmS : bmvr::g_VentSmashSpeedCmS;
            static int s_gunSlowLogged = 0;
            if (need > 0.f && sp < need)
            {
                if (s_gunSlowLogged != touching)
                {
                    s_gunSlowLogged = touching;
                    Game::logMsg("Physical button: gun on vent %d at %.0f cm/s, needs %.0f: no smash", touching, sp, need);
                }
            }
            else
            {
                s_gunArmed = touching;
                smashes.push_back(VentSmash{ touching, at, SmashDir(*hitVent, at), sp, true });
                Buzz(bmvr::haptics::Ev::GunKnock, GunHandRole());
                Game::logMsg("Physical button: gun smashed vent %d at %.0f cm/s", touching, sp);
            }
        }
        else if (!touching)
            s_gunArmed = 0;
    }
    {
        std::lock_guard<std::mutex> lock(g_Buttons.lock);
        g_Buttons.smashes.insert(g_Buttons.smashes.end(), smashes.begin(), smashes.end());
        g_Buttons.presses.insert(g_Buttons.presses.end(), presses.begin(), presses.end());
        g_Buttons.holds.clear();
        for (int h = 0; h < 2; ++h)
            if (holding[h] && (h == 0 || holding[h] != holding[0]))
                g_Buttons.holds.push_back(holding[h]);
    }
}
