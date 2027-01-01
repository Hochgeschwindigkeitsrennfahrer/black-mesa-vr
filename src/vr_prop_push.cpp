// Hands and weapons vs physics props, after HL2VR's physical hands
// (CVRPlayerHand: a 25 kg vphysics box a shadow controller drives to the
// controller at up to 1000 u/s, slowed to a quarter in contact with something
// heavy, so props are shoved by real collisions). Black Mesa's classes are not
// changed, so here the contact is found with the hand / weapon traces the wall
// collision already makes, and the prop gets the impulse such a hand would
// give it (IPhysicsObject::ApplyForceOffset), the larger of:
//  - a strike, on a new contact: an arm of kHandMassKg hitting it with
//    restitution kBounce. A can flies off faster than the hand, a crate
//    barely moves;
//  - a push, while the hand stays at it: the arm brings the prop up to the
//    hand's speed into it (plus closing how far the controller is past its
//    surface) with at most kArmForceN, so light things move with the hand
//    and heavy ones creep (user 2026-12-13: a slight push knocked a barrel
//    over, "like superman"). Ground friction holds what is not pushed.
//  - a drag, while the crowbar's claw is hooked behind it: the prop follows
//    the claw and is kept from spinning off its narrow tip (user 2026-12-22:
//    the claw "didn't allow for proper dragging of small props").
// Pushes and strikes act at the contact turned in toward the prop's centre height
// (kPushLever / kStrikeLever): a push high up on a barrel slides it more
// than it tips it; off-centre to the side it still turns.
// Hands (free, or holding a grenade), guns and the crowbar stop at props as
// at walls (the drawn hand / weapon stays on the surface and slides; user
// 2026-12-13: guns that passed props got them stuck on the barrel and
// spinning) and push with the controller behind them. Guns do not lower at
// props up to kGunPassMassKg (they pointed down at every crate). Nothing
// heavier than kMaxPushMassKg (or frozen) is pushed.
// Items lying around (vr_pickup.cpp) are props too. Also the nearby-entity
// scan the pickup highlight uses.
#include "bmvr_prof.h"
#include "vr.h"
#include "vr_ladder_rungs.h"
#include "vr_npc_touch.h"
#include "vr_hand_parts.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "offsets.h"
#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "server_datamap.h"
#include "vr_phys.h"
#include <algorithm>
#include <unordered_map>
#include <cmath>
#include <cstring>

namespace
{
    using namespace ServerDataMap;

    constexpr float kScanRadius = 200.f;     // props this near the player (u)
    constexpr float kPickupScanRadius = 160.f;
    constexpr int kScanFrames = 8;          // every entity is looked at once in this many frames
    constexpr float kScanMargin = 128.f;    // u it can come nearer until then
    constexpr float kNpcScanRadius = 500.f;  // NPC origins (big ones reach far from theirs)
    constexpr float kMaxPushMassKg = 300.f;  // heavier: not pushed (a wall for everything)
    constexpr float kGunPassMassKg = 120.f;  // up to this the gun is not lowered at it (held at it instead)
    constexpr float kArmForceN = 400.f;      // the most an arm pushes with (newtons)
    constexpr float kUnitsPerMetre = 39.37f; // vphysics: 1 u = 1 inch
    constexpr float kHandMassKg = 8.f;       // the arm behind a hand / weapon, for strikes
    constexpr float kBounce = 0.2f;
    constexpr float kTangential = 0.1f;      // share of the sideways speed passed on (brushing drags a little)
    constexpr float kFriction = 0.5f;        // sideways drag at most this share of the push into it
    constexpr float kInsideLeaveSpeed = 60.f; // u/s: a prop moving faster through a part is not pushed out
    constexpr float kMinApproach = 8.f;      // u/s into the prop below this: none (resting, tracking jitter)
    constexpr float kDepthTau = 0.1f;        // s to close the controller's depth past the surface
    constexpr float kDepthDeadzone = 0.5f;   // u of depth that pushes nothing (resting on it)
    constexpr float kPushOutSpeed = 30.f;    // u/s a prop is moved off a part inside it
    constexpr float kMaxApproach = 600.f;    // u/s, ~15 m/s: tracking glitches do not launch props
    constexpr float kMinDeltaV = 0.05f;      // u/s: smaller changes are not applied
    constexpr float kPushLever = 0.25f;      // share of the contact's height off the centre a push keeps
    constexpr float kStrikeLever = 0.6f;     // the same for a strike (a knock at the top tips a can)
    constexpr float kMaxStep = 20.f;         // a part moved further in one frame: teleport, no push
    constexpr float kMaxPartSpeed = 1500.f;  // u/s, faster: a tracking jump, no push
    constexpr float kMaxTurnStepDeg = 6.f;   // view turned more in one frame: a snap turn
    constexpr float kMaxBodyStep = 16.f;     // body moved more in one frame: a teleport
    constexpr float kFeetMargin = 1.5f;      // ground unknown: contacts below the feet + this are the prop stood on
    constexpr DWORD kNewContactMs = 200;     // no push by this hand for this long: the next contact is a strike
    constexpr float kHeldGap = 1.f;          // a held hand this near a prop's surface is held by it (u)
    constexpr float kHeldProbe = 1.5f;       // a held weapon's parts this far into the surface find the prop (u)
    constexpr float kMaxLead = 24.f;         // server and client prop further apart: a teleport, not a lag
    constexpr float kPressDown = 600.f;      // u/s^2: pressing down on a prop, at most its own weight again
    constexpr float kMaxCarryStep = 12.f;    // a held prop moved further in one frame: not carried (a hit, a teleport)
    constexpr float kHeldSpringMin = 0.3f;   // controller this far past a held part: look for the prop that way (else against the normal)
    constexpr float kMinFacing = 0.2f;       // a contact counts when the surface faces the push at least this much
    constexpr float kLevel = 0.6f;           // a push at least this much down presses the prop on the floor
    constexpr float kDragMassKg = 80.f;      // heavier props are only pushed by the claw
    constexpr float kDragDeadzone = 0.3f;    // u the claw may be behind the controller before it pulls
    constexpr float kMaxDragSpeed = 250.f;   // u/s
    constexpr float kDragSideGrip = 2.f;     // sideways at most this many times the pull (the claw's sides hold it)
    constexpr float kPartSpeedTau = 0.03f;   // s, smoothing of the parts' speeds: pushes only add speed, so a prop took the peaks of the tracking's jitter
    constexpr float kDragLever = 0.15f;      // share of the off-centre distance a drag keeps
    constexpr float kDragSpinTau = 0.06f;    // s to stop the prop's own spin while dragged
    constexpr int kMaxHeldProps = 3;         // props a held weapon pushes in one frame
    constexpr unsigned int kPushMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE | CONTENTS_DEBRIS;
    constexpr float kRagdollNear = 32.f;     // TraceRayProps: a ray this near a ragdoll prop's centre asks the server trace (u)
    constexpr unsigned char kMoveTypeVPhysics = 6;
    constexpr float kLetGoHandHalf = 3.f;    // a hand this near a let-go prop (box half size, u) still holds it
    constexpr double kLetGoMaxSec = 3.0;     // a let-go prop resting in a hand is pushed again after this
    // Per server datamap: where the fields are.
    struct EntFields
    {
        const void* map = nullptr;
        int phys = -1, touch = -1, classname = -1, absOrigin = -1, absAngles = -1, mins = -1, maxs = -1, spawnflags = -1;
        int freedByPickup = 0;   // the spawnflag "Enable motion on pickup" (VR::MovesForHand)
        bool ragdoll = false;   // CRagdollProp (VR::TraceRayProps)
        bool grenade = false;   // a thrown grenade / satchel (CBaseGrenade): flies as thrown, never pushed
        bool kit = false;       // a health kit lying loose (CItem_HealthKitRagdoll): KitWatch
    };

    const EntFields& FieldsOf(const void* map)
    {
        static std::unordered_map<const void*, EntFields> s_known;   // game thread; references stay valid
        const auto it = s_known.find(map);
        if (it != s_known.end())
            return it->second;
        EntFields& f = s_known[map];
        f.map = map;
        f.phys = FindField(map, "m_pPhysicsObject", kFieldCustom);
        f.touch = FindField(map, "m_pfnTouch", kFieldFunction);
        f.classname = FindField(map, "m_iClassname", kFieldString);
        f.absOrigin = FindField(map, "m_vecAbsOrigin", kFieldPositionVector);
        f.absAngles = FindField(map, "m_angAbsRotation", kFieldVector);
        const void* coll = nullptr;
        const int base = FindEmbedded(map, "m_Collision", coll);
        const int mn = coll ? FindField(coll, "m_vecMins", kFieldVector) : -1;
        const int mx = coll ? FindField(coll, "m_vecMaxs", kFieldVector) : -1;
        if (base > 0 && mn >= 0 && mx >= 0)
        {
            f.mins = base + mn;
            f.maxs = base + mx;
        }
        f.spawnflags = FindField(map, "m_spawnflags", kFieldInteger);
        f.freedByPickup = DataMapChainHas(map, "CPhysBox") ? 0x20000 : DataMapChainHas(map, "CPhysicsProp") ? 0x40 : 0;
        f.ragdoll = DataMapChainHas(map, "CRagdollProp");
        f.kit = DataMapChainHas(map, "CItem_HealthKitRagdoll");
        f.grenade = DataMapChainHas(map, "CBaseGrenade") || DataMapChainHas(map, "CBlackMesaBaseGrenade");
        static int s_logs;
        if (s_logs++ < 24)
        {
            const char* cls = DataMapClass(map);
            Game::logMsg("Nearby entities: datamap '%s' phys 0x%X touch 0x%X classname 0x%X origin 0x%X angles 0x%X mins 0x%X maxs 0x%X grenade %d",
                cls ? cls : "?", f.phys, f.touch, f.classname, f.absOrigin, f.absAngles, f.mins, f.maxs, f.grenade ? 1 : 0);
        }
        return f;
    }

    // A creature or person, by server class (cached per datamap; game thread).
    // Not the tanks and scripted furniture: those stay walls.
    bool IsNpcMap(const void* map)
    {
        static std::unordered_map<const void*, bool> s_known;
        const auto it = s_known.find(map);
        if (it != s_known.end())
            return it->second;
        const bool npc = DataMapChainHas(map, "CAI_BaseNPC") && !DataMapChainHas(map, "CNPC_Furniture")
            && !DataMapChainHas(map, "CNPC_Abrams") && !DataMapChainHas(map, "CNPC_Lav");
        s_known.emplace(map, npc);
        if (npc)
        {
            const char* cls = DataMapClass(map);
            Game::logMsg("Nearby NPC class '%s': guns are not lowered at it", cls ? cls : "?");
        }
        return npc;
    }

    // Client entity: abs origin, move type, effects (one guarded read).
    bool ReadClientBasics(const void* ent, Vector& origin, unsigned char& moveType, int& effects)
    {
        bool ok = false;
        BMVR_TRY
        {
            const char* c = static_cast<const char*>(ent);
            origin = *reinterpret_cast<const Vector*>(c + Offsets::kCBaseEntity_AbsOrigin);
            moveType = *reinterpret_cast<const unsigned char*>(c + Offsets::kCBaseEntity_MoveType);
            effects = *reinterpret_cast<const int*>(c + Offsets::kCBaseEntity_fEffects);
            ok = true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // The centre of a server entity's collision box (world) and half its
    // diagonal. False: a field missing.
    bool BoxCentre(const void* server, const EntFields& f, Vector& centre, float& radius)
    {
        Vector so{}, mins{}, maxs{};
        QAngle sa{};
        if (!ReadAt(server, f.absOrigin, so) || !ReadAt(server, f.absAngles, sa) || !ReadAt(server, f.mins, mins)
            || !ReadAt(server, f.maxs, maxs) || !std::isfinite(so.x) || !std::isfinite(mins.x) || !std::isfinite(maxs.x))
            return false;
        Vector fw, rt, up;
        QAngle::AngleVectors(sa, &fw, &rt, &up);
        const Vector lc = (mins + maxs) * 0.5f;
        centre = so + fw * lc.x - rt * lc.y + up * lc.z;
        radius = (maxs - mins).Length() * 0.5f;
        return true;
    }

    // Props only (the push traces).
    class PushPropsFilter : public CTraceFilter
    {
    public:
        explicit PushPropsFilter(const VR* vr) : CTraceFilter(nullptr, 0), m_VR(vr) {}
        bool ShouldHitEntity(IHandleEntity* ent, int) override { return ent && m_VR->IsPushableProp(ent); }
        TraceType GetTraceType() const override { return TraceType::TRACE_ENTITIES_ONLY; }

    private:
        const VR* m_VR;
    };

    // One server entity only (TraceRayProps).
    class OneServerEntityFilter : public CTraceFilter
    {
    public:
        explicit OneServerEntityFilter(const void* ent) : CTraceFilter(nullptr, 0), m_Ent(ent) {}
        bool ShouldHitEntity(IHandleEntity* ent, int) override { return ent && static_cast<const void*>(ent) == m_Ent; }
        TraceType GetTraceType() const override { return TraceType::TRACE_ENTITIES_ONLY; }

    private:
        const void* m_Ent;
    };
}

void VrPhys::LogSlotMismatch(int vt, void* fn, int rva)
{
    static int s_logged[64];
    const int i = (vt / 4) & 63;
    if (s_logged[i])
        return;
    s_logged[i] = 1;
    Game::logMsg("IPhysicsObject slot 0x%X is %p, not vphysics+0x%X: hand throws / prop pushes that need it are off",
        vt, fn, rva);
    Game::noteMissingOffset("IPhysicsObject slots");
}

bool VR::IsPushableProp(const void* clientEnt) const
{
    if (!clientEnt)
        return false;
    std::lock_guard<std::mutex> lock(m_PushPropsMutex);
    for (const PushProp& p : m_PushProps)
        if (p.client == clientEnt)
            return !p.held || m_HandTraceHeldProp;
    return false;
}

float VR::PushablePropMass(const void* clientEnt) const
{
    if (!clientEnt)
        return -1.f;
    std::lock_guard<std::mutex> lock(m_PushPropsMutex);
    for (const PushProp& p : m_PushProps)
        if (p.client == clientEnt)
            return std::max(p.mass, 0.f);
    return -1.f;
}

bool VR::IsGunPassProp(const void* clientEnt) const
{
    if (!clientEnt)
        return false;
    std::lock_guard<std::mutex> lock(m_PushPropsMutex);
    for (const PushProp& p : m_PushProps)
        if (p.client == clientEnt)
            return p.gunPass;
    return false;
}

bool VR::IsNearbyNpc(const void* clientEnt) const
{
    if (!clientEnt)
        return false;
    std::lock_guard<std::mutex> lock(m_PushPropsMutex);
    return std::find(m_NearbyNpcs.begin(), m_NearbyNpcs.end(), clientEnt) != m_NearbyNpcs.end();
}

bool VR::ServerPropBox(void* serverEnt, PropBox& out)
{
    const void* map = serverEnt ? DataMapOf(serverEnt) : nullptr;
    if (!map)
        return false;
    const EntFields& f = FieldsOf(map);
    const bool ok = f.phys > 0 && !f.grenade && ReadAt(serverEnt, f.phys, out.phys) && out.phys && ReadAt(serverEnt, f.absOrigin, out.origin)
        && ReadAt(serverEnt, f.absAngles, out.angles) && ReadAt(serverEnt, f.mins, out.mins) && ReadAt(serverEnt, f.maxs, out.maxs);
    if (ok)
        KitBox(serverEnt, out);
    return ok;
}

// A plug in its socket is pinned (DisableMotion) and still there to be taken: the prop's own OnPhysGunPickup frees it when it
// has this spawnflag (server.dll, disassembled 2026-12-28: CPhysBox bit 17, CPhysicsProp bit 6).
bool VR::MovesForHand(void* serverEnt, void* phys)
{
    if (!phys || VrPhys::IsMoveable(phys))
        return phys != nullptr;
    const void* map = serverEnt ? DataMapOf(serverEnt) : nullptr;
    if (!map)
        return false;
    const EntFields& f = FieldsOf(map);
    int flags = 0;
    return f.freedByPickup && f.spawnflags > 0 && ReadAt(serverEnt, f.spawnflags, flags) && (flags & f.freedByPickup);
}

// A health kit out of a smashed crate fell through the floor once (user 2026-12-28; not reproduced headless in 133 crates). The last
// seconds of each loose kit near the player are kept, and logged only when one drops far below where it was first seen.
namespace
{
    struct KitSample { DWORD ms; Vector at, v, push; };
    struct KitTrack
    {
        const void* ent = nullptr;
        DWORD lastMs = 0;
        float startZ = 0.f;
        bool told = false;
        unsigned n = 0;
        KitSample ring[192];
    };
    constexpr float kKitLostDrop = 96.f;      // u below where it was first seen (it must still be within kScanRadius)
    constexpr DWORD kKitGapMs = 1000;         // not seen for this long: another one, or a load
    KitTrack g_Kits[4];                       // game thread

    void KitWatch(int index, const void* server, void* phys)
    {
        Vector at{}, v{};
        QAngle ang{};
        if (!phys || !VrPhys::GetPosition(phys, at, ang) || !VrPhys::GetVelocity(phys, v))
            return;
        const DWORD now = GetTickCount();
        KitTrack* t = nullptr;
        for (KitTrack& k : g_Kits)
            if (k.ent == server && now - k.lastMs < kKitGapMs)
                t = &k;
        if (!t)
        {
            t = &g_Kits[0];
            for (KitTrack& k : g_Kits)
                if (now - k.lastMs > now - t->lastMs)
                    t = &k;
            *t = KitTrack{};
            t->ent = server;
            t->startZ = at.z;
        }
        t->lastMs = now;
        const unsigned size = static_cast<unsigned>(std::size(t->ring));
        // Lying still, or no physics step since the last frame: nothing new.
        if (!t->n || (t->ring[(t->n - 1) % size].at - at).LengthSqr() > 1e-6f)
            t->ring[t->n++ % size] = { now, at, v, Vector{} };
        if (t->told || at.z > t->startZ - kKitLostDrop)
            return;
        t->told = true;
        static int s_logs;
        if (s_logs++ >= 3)
            return;
        Game::logMsg("Health kit fell far: entity %d from z %.0f to %.0f (through the floor?); its last steps (ms before now, place, speed, our push):", index, t->startZ, at.z);
        for (unsigned i = t->n > size ? t->n - size : 0; i < t->n; ++i)
        {
            const KitSample& k = t->ring[i % size];
            Game::logMsg("  kit %5lu (%.1f %.1f %.1f) (%.0f %.0f %.0f) (%.0f %.0f %.0f)", now - k.ms, k.at.x, k.at.y, k.at.z,
                k.v.x, k.v.y, k.v.z, k.push.x, k.push.y, k.push.z);
        }
    }

    void KitPushed(const void* server, const Vector& dv)
    {
        for (KitTrack& k : g_Kits)
            if (k.ent == server && k.n)
                k.ring[(k.n - 1) % std::size(k.ring)].push += dv;
    }
}

void VR::RefreshNearbyEntities(const Vector& body)
{
    BMVR_PROF("vr RefreshNearbyEntities");
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    m_PushDt = (m_PushPrevQpc.QuadPart && freq.QuadPart)
        ? static_cast<float>(static_cast<double>(now.QuadPart - m_PushPrevQpc.QuadPart) / freq.QuadPart) : 0.f;
    if (m_PushDt > 0.1f)
        m_PushDt = 0.f;   // a hitch or a pause: no speed from it
    m_PushPrevQpc = now;
    // A snap turn or a teleport moves every part in one frame: no speed from
    // it (it would throw what is next to the gun). Smooth turns stay (the arm
    // sweeps the prop as it would).
    {
        const float yaw = PairYaw();
        float dy = std::fabs(yaw - m_PushPrevYaw);
        dy = std::fmod(dy, 360.f);
        if (dy > 180.f)
            dy = 360.f - dy;
        if (dy > kMaxTurnStepDeg || (body - m_PushBody).Length() > kMaxBodyStep)
            m_PushDt = 0.f;
        m_PushPrevYaw = yaw;
    }
    m_PushBody = body;
    m_PushedThisFrame.clear();
    m_PushMarks.clear();

    std::vector<PushProp> props;
    std::vector<const void*> npcs;
    std::vector<std::pair<int, const void*>> bodies;
    m_PickupCands.clear();
    const bool wantProps = bmvr::g_WeaponCollision;
    const bool wantPickups = bmvr::PickupGrabOn();
    m_PushGroundIndex = -1;
    m_PushFeetValid = false;
    const C_BaseEntity* carried = CarriedPropClientEntity();
    if (NoteHeldProp(carried))
    {
        PushProp p;
        p.client = carried;
        p.held = p.gunPass = true;
        props.push_back(p);
    }
    if ((wantProps || wantPickups) && m_IsVREnabled && m_Game && m_Game->m_ClientEntityList && m_Game->m_EngineClient
        && body.LengthSqr() > 1.f)
    {
        // What the player stands on is not pushed (a hand or the gun at the
        // crate underfoot must not slide it away). body is at the eyes.
        m_PushGroundIndex = m_Game->LocalPlayerGroundIndex();
        Vector feet{};
        if (m_Game->LocalPlayerAbsOrigin(feet) && std::isfinite(feet.z))
        {
            m_PushFeetZ = feet.z;
            m_PushFeetValid = true;
        }
        const float pickupScan = std::max(kPickupScanRadius, PickupReach() * 1.5f + 32.f);
        const int self = m_Game->m_EngineClient->GetLocalPlayer();
        const int hi = std::min(m_Game->m_ClientEntityList->GetHighestEntityIndex(), 8191);
        const void* letGo[3] = { LetGoPropInHand(0), LetGoPropInHand(1), LetGoPropInHand(2) };
        const void* second = SecondPropClientEntity();   // moved by its hand, no prop to push
        bool gunLeft = false;
        const int heldGun = HeldGun(gunLeft);            // nor this one
        // Which entities are near is looked up for an eighth of them each frame (all after a jump); only those are
        // read below, every frame. The margin: how far something can come in that time.
        static std::vector<unsigned char> s_near;
        static int s_phase = 0;
        static Vector s_body{};
        const bool all = static_cast<int>(s_near.size()) <= hi || (body - s_body).Length() > kMaxBodyStep;
        if (static_cast<int>(s_near.size()) <= hi)
            s_near.resize(hi + 257, 0);
        s_body = body;
        s_phase = (s_phase + 1) % kScanFrames;
        auto isNear = [&](int e) {
            const void* ent = m_Game->m_ClientEntityList->GetClientEntity(e);
            Vector origin{};
            unsigned char moveType = 0;
            int effects = 0;
            if (!ent || !ReadClientBasics(ent, origin, moveType, effects) || !std::isfinite(origin.x))
                return false;
            const float d = (origin - body).Length() - kScanMargin;
            if (d < std::max(kScanRadius, pickupScan))
                return true;
            if (moveType == kMoveTypeVPhysics || d >= kNpcScanRadius)
                return false;
            void* server = m_Game->ServerEntityByIndex(e);
            const void* map = server ? DataMapOf(server) : nullptr;
            return map && IsNpcMap(map);
        };
        for (int e = 1; e <= hi; ++e)
        {
            if (all || e % kScanFrames == s_phase)
                s_near[e] = isNear(e) ? 1 : 0;
            if (!s_near[e] || e == self)
                continue;
            const void* ent = m_Game->m_ClientEntityList->GetClientEntity(e);
            if (!ent || ent == carried || ent == second || (heldGun && e == heldGun))
                continue;
            Vector origin{};
            unsigned char moveType = 0;
            int effects = 0;
            if (!ReadClientBasics(ent, origin, moveType, effects) || !std::isfinite(origin.x))
                continue;
            const float d2 = (origin - body).LengthSqr();
            const bool propNear = wantProps && moveType == kMoveTypeVPhysics && d2 < kScanRadius * kScanRadius && !IsPulledMagazine(e);
            const bool pickupNear = wantPickups && !(effects & Offsets::kEF_NODRAW) && d2 < pickupScan * pickupScan;
            const bool npcNear = moveType != kMoveTypeVPhysics && d2 < kNpcScanRadius * kNpcScanRadius;
            if (!propNear && !pickupNear && !npcNear)
                continue;
            void* server = m_Game->ServerEntityByIndex(e);
            const void* map = server ? DataMapOf(server) : nullptr;
            if (!map)
                continue;
            if (npcNear && IsNpcMap(map))
            {
                npcs.push_back(ent);
                if (wantProps)
                    bodies.push_back({ e, ent });
            }
            if (!propNear && !pickupNear)
                continue;
            const EntFields& f = FieldsOf(map);
            if (f.kit && f.phys > 0)
            {
                void* phys = nullptr;
                if (ReadAt(server, f.phys, phys))
                    KitWatch(e, server, phys);
            }
            const bool counterGun = pickupNear && CounterGunButton(server);
            if (pickupNear && (f.touch > 0 || counterGun))
            {
                PickupTaker taker;
                const char* cls = nullptr;
                if (counterGun || (FindPickupTaker(server, f.touch, taker)
                    && !(ReadAt(server, f.classname, cls) && cls && std::strcmp(cls, "item_suit") == 0)))
                {
                    PickupCand c;
                    c.client = ent;
                    c.index = e;
                    c.server = server;
                    float radius = 0.f;
                    // A ragdoll's box can be empty or the whole limp body: the
                    // client origin then.
                    if (BoxCentre(server, f, c.centre, radius) && radius >= 0.5f && radius <= 48.f)
                        c.radius = std::clamp(radius, 1.f, 32.f);
                    else
                    {
                        c.centre = origin;
                        c.radius = 6.f;
                    }
                    m_PickupCands.push_back(c);
                }
            }
            // A prop the game carries on Use (row "Highlight items you can
            // grab"): Use on it does something on a press (ObjectCaps, as
            // PlayerUse checks) and it moves; not an item already (weapons).
            if (pickupNear && bmvr::g_PickupCarryGlow && moveType == kMoveTypeVPhysics && f.phys > 0 && !f.grenade
                && e != m_PushGroundIndex && (m_PickupCands.empty() || m_PickupCands.back().index != e))
            {
                void* phys = nullptr;
                int caps = 0;
                if (ReadAt(server, f.phys, phys) && phys && MovesForHand(server, phys) && ServerUseCaps(server, caps)
                    && (caps & kUseCapsCarry) && !(caps & 0x40))
                {
                    PickupCand c;
                    c.client = ent;
                    c.index = e;
                    c.server = server;
                    c.carry = true;
                    float radius = 0.f;
                    if (BoxCentre(server, f, c.centre, radius) && radius >= 0.5f)
                        c.radius = std::clamp(radius, 1.f, 64.f);
                    else
                    {
                        c.centre = origin;
                        c.radius = 8.f;
                    }
                    m_PickupCands.push_back(c);
                }
            }
            if (propNear && f.phys > 0 && !f.grenade && ent != letGo[0] && ent != letGo[1] && ent != letGo[2])
            {
                void* phys = nullptr;
                if (!ReadAt(server, f.phys, phys) || !phys || !VrPhys::IsMoveable(phys))
                    continue;
                const float mass = VrPhys::GetMass(phys);
                if (!(mass > 0.f) || mass > kMaxPushMassKg)
                    continue;
                PushProp p;
                p.client = ent;
                p.index = e;
                p.server = server;
                p.phys = phys;
                p.mass = mass;
                p.gunPass = mass <= kGunPassMassKg;
                p.ragdoll = f.ragdoll;
                p.origin = origin;
                float radius = 0.f;
                if (!BoxCentre(server, f, p.centre, radius))
                    p.centre = origin;
                Vector so{};
                if (ReadAt(server, f.absOrigin, so) && (so - origin).LengthSqr() < kMaxLead * kMaxLead)
                    p.lead = so - origin;
                props.push_back(p);
            }
        }
    }
    NpcTouch::SetNear(bodies);
    m_PushThreadId = GetCurrentThreadId();
    m_RagdollPropCount.store(static_cast<int>(std::count_if(props.begin(), props.end(),
        [](const PushProp& p) { return p.ragdoll; })), std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(m_PushPropsMutex);
    m_PushProps.swap(props);
    m_NearbyNpcs.swap(npcs);
}

// The prop just let go while still in a hand (else nullptr): not pushed,
// and IsCarriedPart keeps the hand / gun traces from stopping at it, so it
// falls out of the hand. Before, the part-inside-it push read the hand as
// moving up into the falling prop and held it up, jittering (user
// 2026-12-20, a dropped flare; a prop let go by a hand inside it). Once
// both hands are clear of it (or after kLetGoMaxSec) it is a prop again:
// a thrown one can be knocked in the air.
const void* VR::LetGoPropInHand(int which)
{
    double age = 0.0;
    const int index = LetGoPropIndex(which, age);
    if (index <= 0)
        return nullptr;
    C_BaseEntity* ent = m_Game->GetClientEntity(index);
    const char* why = nullptr;
    if (!ent)
        why = "gone";
    else if (age > kLetGoMaxSec)
        why = "still in a hand after the time limit";
    else
    {
        OneServerEntityFilter only(ent);
        const Vector h(kLetGoHandHalf, kLetGoHandHalf, kLetGoHandHalf);
        bool inside = false;
        for (int left = 0; left < 2 && !inside; ++left)
        {
            if (index == HeavyPropGripped() && HeavyPropInHand(left != 0))
                continue;   // still on it, and passes it for that
            Vector at[2];
            int n = 0;
            QAngle a{};
            if (CarryHandPose(left != 0, at[n], a))
                ++n;
            if (m_FreeHandProxy[left].valid && m_FreeHandProxy[left].p.LengthSqr() > 1.f)
                at[n++] = m_FreeHandProxy[left].Palm();
            for (int i = 0; i < n && !inside; ++i)
            {
                Ray_t ray;
                ray.Init(at[i], at[i], h * -1.f, h);
                CGameTrace tr{};
                tr.fraction = 1.f;
                m_Game->m_EngineTrace->TraceRay(ray, kPushMask, &only, &tr);
                inside = tr.m_pEnt == ent && (tr.startsolid || tr.allsolid);
            }
        }
        if (!inside)
            why = "clear of the hands";
    }
    if (!why)
        return ent;
    ClearLetGoProp(index);
    static int s_logs;
    if (s_logs++ < 60)
        Game::logMsg("Let-go prop: entity %d %s after %.2f s: hands and guns collide with it again", index, why, age);
    return nullptr;
}

void VR::TraceRayProps(const Ray_t& ray, unsigned int mask, CTraceFilter* filter, CGameTrace* tr) const
{
    m_Game->m_EngineTrace->TraceRay(ray, mask, filter, tr);
    bmvr::staticprops::ClipToRacks(ray, *tr, m_Game->GetClientEntity(0));
    if (m_RagdollPropCount.load(std::memory_order_relaxed) <= 0 || !m_Game->m_EngineTraceServer
        || GetCurrentThreadId() != m_PushThreadId)
        return;
    // A copy: the filter takes the props mutex itself.
    constexpr int kMaxRagdolls = 8;
    PushProp near_[kMaxRagdolls];
    float dist[kMaxRagdolls];
    int n = 0;
    const Vector from = ray.m_Start, delta = ray.m_Delta, ext = ray.m_Extents;
    {
        std::lock_guard<std::mutex> lock(m_PushPropsMutex);
        const float len2 = delta.LengthSqr();
        for (const PushProp& p : m_PushProps)
        {
            if (!p.ragdoll || n >= kMaxRagdolls)
                continue;
            const float t = len2 > 0.f ? std::clamp((p.centre - from).Dot(delta) / len2, 0.f, 1.f) : 0.f;
            const float d = (from + delta * t - p.centre).Length();
            if (d > kRagdollNear + ext.Length())
                continue;
            dist[n] = d;
            near_[n++] = p;
        }
    }
    for (int i = 0; i < n; ++i)
    {
        const PushProp& p = near_[i];
        IHandleEntity* client = reinterpret_cast<IHandleEntity*>(const_cast<void*>(p.client));
        if (m_Game->ServerEntityByIndex(p.index) != p.server || (filter && !filter->ShouldHitEntity(client, mask)))
            continue;
        const bool clientHit = tr->m_pEnt == p.client && (tr->startsolid || tr->fraction < 1.f);
        OneServerEntityFilter one(p.server);
        CGameTrace st{};
        st.fraction = 1.f;
        m_Game->m_EngineTraceServer->TraceRay(ray, 0xFFFFFFFFu, &one, &st);
        const bool hit = st.m_pEnt == p.server && (st.startsolid || st.fraction < 1.f);
        // Evidence for the headset log: does the client trace miss it, does
        // the server's find it (a miss only counts right through the middle).
        if (hit || dist[i] < 3.f)
        {
            static DWORD s_lastMs[2];
            static int s_logs[2];
            const int k = hit ? 0 : 1;
            const DWORD now = GetTickCount();
            if (s_logs[k] < 20 && now - s_lastMs[k] > 1000)
            {
                ++s_logs[k];
                s_lastMs[k] = now;
                Game::logMsg("Ragdoll prop: entity %d %.1f kg, server trace %s (fraction %.2f, start in it %d), client trace %s, %.1f u from its centre",
                    p.index, p.mass, hit ? "hit" : "MISSED", st.fraction, st.startsolid ? 1 : 0, clientHit ? "hit" : "missed", dist[i]);
            }
        }
        if (!hit || (tr->startsolid && !st.startsolid) || (!st.startsolid && st.fraction >= tr->fraction))
            continue;
        std::memcpy(static_cast<void*>(tr), &st, sizeof(*tr));
        tr->m_pEnt = static_cast<C_BaseEntity*>(const_cast<void*>(p.client));
    }
}

void VR::PushPropContact(const void* ent, const Vector& contact, Vector into, const Vector& v, float depth,
    bool inside, vr::ETrackedControllerRole role, const Vector* claw)
{
    if (m_PushDt <= 0.f)
        return;
    PushProp p;
    {
        std::lock_guard<std::mutex> lock(m_PushPropsMutex);
        const auto it = std::find_if(m_PushProps.begin(), m_PushProps.end(),
            [&](const PushProp& q) { return q.client == ent; });
        if (it == m_PushProps.end())
            return;
        p = *it;
        if (p.held)
        {
            TouchHeldProp(contact, into, v, depth, inside, role);
            return;
        }
        if (p.index == HeavyPropGripped() && !HeavyPropSolidFor(role == vr::TrackedControllerRole_LeftHand))
            return;   // this hand pulls at it (vr_heavy_props.cpp)
    }
    if (std::find(m_PushedThisFrame.begin(), m_PushedThisFrame.end(), p.index) != m_PushedThisFrame.end())
        return;
    if (m_PushGroundIndex > 0 && p.index == m_PushGroundIndex)
        return;   // standing on it
    if (m_PushGroundIndex < 0 && m_PushFeetValid && contact.z < m_PushFeetZ + kFeetMargin)
        return;   // ground unknown: what is under the feet
    Vector vp{}, spin{};
    if (!VrPhys::GetVelocity(p.phys, vp, &spin))
        return;
    const Vector rel = v - vp;
    // Inside it and it is moving on its own (just thrown or let go from this
    // hand, falling through it): leave it be (user 2026-12-13: a dropped
    // grenade floated in the hand, held up every frame).
    if (inside && vp.Length() > kInsideLeaveSpeed)
        return;
    if (inside)
    {
        // No surface: along the part's motion into it, or (resting in it)
        // away from the part, level (not up into the air, not into the floor).
        into = rel;
        if (VectorNormalize(into) < kMinApproach)
        {
            into = p.centre - contact;
            into.z = 0.f;
            if (VectorNormalize(into) < 0.01f)
                return;
        }
    }
    else if (VectorNormalize(into) < 0.5f)
        return;
    const int hand = role == vr::TrackedControllerRole_LeftHand ? 0 : 1;
    const DWORD now = GetTickCount();
    const bool newContact = now - m_PushLastMs[hand] > kNewContactMs;
    float approach = v.Dot(into);           // the part's own speed into it
    if (!(approach > kMinApproach))
        approach = 0.f;
    approach = std::min(approach, kMaxApproach);
    // The part's depth is behind the prop as drawn; the real one has moved on
    // by that much already (2026-12-22, headless: dragged at 60 u/s, a mug shot
    // 20 u ahead of the claw).
    depth = std::max(0.f, depth - std::max(0.f, p.lead.Dot(into)));
    if (claw && p.mass <= kDragMassKg)
    {
        // The claw on the prop, behind it or dug into its top: level, toward
        // the claw's speed plus what closes its distance behind the controller.
        // It only pulls the way the claw presses, sideways as far as that pull
        // grips (on top the press grips: any way the claw goes); gravity and
        // what the prop stands on keep the height.
        Vector gap(claw->x - p.lead.x, claw->y - p.lead.y, 0.f);
        const float gapLen = VectorNormalize(gap);
        Vector pull(into.x, into.y, 0.f);
        const float level = VectorNormalize(pull);
        const bool onTop = level < 0.35f;
        if (onTop)
            pull = gap;
        if (pull.LengthSqr() > 0.5f)
        {
            Vector want = Vector(v.x, v.y, 0.f) + gap * (std::max(0.f, gapLen - kDragDeadzone) / kDepthTau);
            if (const float len = want.Length(); len > kMaxDragSpeed)
                want = want * (kMaxDragSpeed / len);
            Vector dv = want - Vector(vp.x, vp.y, 0.f);
            const float in = dv.Dot(pull);
            if (!(in > kMinDeltaV))
                return;   // it already moves off the claw
            Vector across = dv - pull * in;
            const float grip = kDragSideGrip / std::max(level, 0.35f) * in;
            if (const float len = across.Length(); len > grip)
                across = across * (grip / len);
            dv = pull * in + across;
            const float most = kArmForceN * kUnitsPerMetre * m_PushDt / p.mass;
            if (const float len = dv.Length(); len > most)
                dv = dv * (most / len);
            // Both speeds set at once: SetVelocity drops the pending pushes
            // GetVelocity counted. The spin runs down (else the prop turns off
            // the claw's tip), then the pull turns it a little about its centre.
            spin = spin * std::exp(-m_PushDt / kDragSpinTau);
            if (!VrPhys::SetVelocity(p.phys, vp, &spin))
                return;
            Vector at = p.centre + (contact - p.centre) * kDragLever;
            at.z = p.centre.z;
            if (!VrPhys::ApplyForceOffset(p.phys, dv * p.mass, at))
                return;
            KitPushed(p.server, dv);
            m_PushedThisFrame.push_back(p.index);
            m_PushMarks.push_back({ contact, pull, true });
            if (newContact)
                Buzz(bmvr::haptics::Ev::PropPush, role, std::clamp(0.12f + approach / 250.f, 0.12f, 0.7f) / 0.7f);
            m_PushLastMs[hand] = now;
            static DWORD s_logMs;
            static int s_logs;
            if (s_logs < 200 && GetTickCount() - s_logMs > 1500)
            {
                ++s_logs;
                s_logMs = GetTickCount();
                Game::logMsg("Prop drag: entity %d %.1f kg on the claw, claw %.1f u behind the controller, %.0f u/s, prop %.0f u/s: +%.1f u/s",
                    p.index, p.mass, gapLen, approach, vp.Dot(pull), dv.Length());
            }
            return;
        }
    }
    const float vpn = vp.Dot(into);          // the prop's, already
    Vector side = rel - into * rel.Dot(into);
    const float sideLen = side.Length();
    if (sideLen > kMaxApproach)
        side = side * (kMaxApproach / sideLen);
    // Push: toward the hand's speed into it (and closing the depth), with at
    // most the arm's force over this frame.
    float target = inside ? kPushOutSpeed
        : std::min(approach + std::max(0.f, depth - kDepthDeadzone) / kDepthTau, kMaxApproach);
    // Pressed down on it: with the arm's full force it squirted out from under
    // the claw (2026-12-22, headless: a flask, claw pushed to the floor).
    if (into.z < -kLevel)
        target = std::min(target, std::max(0.f, vpn) + kPressDown * m_PushDt);
    // Sideways drag only as friction: at most kFriction of the push into it
    // (no push into it: none; it held a falling grenade up before).
    const float pushIn = p.mass * std::max(0.f, target - vpn);
    Vector drag = side * (kTangential * p.mass);
    const float dragLen = drag.Length();
    if (dragLen > kFriction * pushIn)
        drag = dragLen > 0.f ? drag * (kFriction * pushIn / dragLen) : Vector{};
    Vector push = into * pushIn + drag;
    const float cap = kArmForceN * kUnitsPerMetre * m_PushDt;
    const float pushLen = push.Length();
    if (pushLen > cap)
        push = push * (cap / pushLen);
    // Strike: a new contact, the arm hitting it.
    const float mu = p.mass * kHandMassKg / (p.mass + kHandMassKg);
    Vector strike{};
    if (newContact && !inside)
    {
        const float hitIn = (1.f + kBounce) * mu * std::max(0.f, approach - vpn);
        Vector hitDrag = side * (kTangential * mu);
        const float hdLen = hitDrag.Length();
        if (hdLen > kFriction * hitIn)
            hitDrag = hdLen > 0.f ? hitDrag * (kFriction * hitIn / hdLen) : Vector{};
        strike = into * hitIn + hitDrag;
    }
    const bool struck = strike.LengthSqr() > push.LengthSqr();
    const Vector impulse = struck ? strike : push;
    const float j = impulse.Length();
    if (!(j > p.mass * kMinDeltaV))
        return;
    // Turned in toward the centre's height, so it slides more than it tips;
    // a part inside it moves it without turning it.
    Vector at = contact;
    if (inside)
        at = p.centre;
    else
        at.z = p.centre.z + (contact.z - p.centre.z) * (struck ? kStrikeLever : kPushLever);
    if (!VrPhys::ApplyForceOffset(p.phys, impulse, at))
        return;
    KitPushed(p.server, impulse * (1.f / p.mass));
    m_PushedThisFrame.push_back(p.index);
    m_PushMarks.push_back({ contact, into, false });
    // A buzz on a new contact, by how hard it hit (the hands' own contact
    // haptics tick while they are held at it).
    if (newContact)
    {
        const float amp = std::clamp(0.12f + approach / 250.f, 0.12f, 0.7f);
        Buzz(bmvr::haptics::Ev::PropPush, role, amp / 0.7f);
    }
    m_PushLastMs[hand] = now;
    static DWORD s_logMs;
    static int s_logs;
    if (s_logs < 200 && now - s_logMs > 1500)
    {
        ++s_logs;
        s_logMs = now;
        Game::logMsg("Prop push: entity %d %.1f kg, part %.0f u/s into it, depth %.1f%s, prop %.0f u/s: %s, +%.1f u/s",
            p.index, p.mass, approach, depth, inside ? " (part inside it)" : "", vpn, struck ? "strike" : "push",
            j / p.mass);
    }
}

// The first prop that can be pushed in a box's way.
bool VR::TracePushProps(const Vector& from, const Vector& to, float half, CGameTrace& tr) const
{
    PushPropsFilter filter(this);
    const Vector h(half, half, half);
    Ray_t ray;
    ray.Init(from, to, h * -1.f, h);
    tr = CGameTrace{};
    tr.fraction = 1.f;
    TraceRayProps(ray, kPushMask, &filter, &tr);
    return tr.m_pEnt && (tr.startsolid || tr.fraction < 1.f);
}

void VR::PushPropsWithPart(const Vector& a, const Vector& b, const Vector& a0, const Vector& b0, float half,
    vr::ETrackedControllerRole role)
{
    if (!bmvr::g_WeaponCollision || m_PushDt <= 0.f || !m_Game || !m_Game->m_EngineTrace)
        return;
    {
        std::lock_guard<std::mutex> lock(m_PushPropsMutex);
        if (m_PushProps.empty())
            return;
    }
    if ((a - a0).Length() > kMaxStep || (b - b0).Length() > kMaxStep)
        return;
    const float inv = 1.f / m_PushDt;
    const Vector va = (a - a0) * inv, vb = (b - b0) * inv;
    if (va.Length() > kMaxPartSpeed || vb.Length() > kMaxPartSpeed)
        return;
    auto trace = [&](const Vector& from, const Vector& to, CGameTrace& tr) { return TracePushProps(from, to, half, tr); };
    // The contact on the prop's surface: the box centre where it stopped, out
    // by its half size against the normal (inside it: where it started).
    auto hit = [&](const CGameTrace& t, const Vector& from, const Vector& v) {
        const Vector at = t.startsolid ? from : t.endpos - t.plane.normal * half;
        PushPropContact(t.m_pEnt, at, t.plane.normal * -1.f, v, 0.f, t.startsolid, role);
    };
    CGameTrace tr;
    const bool point = (b - a).LengthSqr() < 0.01f;
    if (!point && trace(a, b, tr))
    {
        const float len = (b - a).Length();
        const float t = tr.startsolid ? 0.f : std::clamp((tr.endpos - a).Length() / len, 0.f, 1.f);
        hit(tr, a, va + (vb - va) * t);
    }
    // The far end (or the whole part) swept from where it was: a fast swing
    // passes a small prop between two frames.
    if ((b - b0).LengthSqr() > 0.01f && trace(b0, b, tr))
        hit(tr, b0, vb);
    else if (point && trace(b, b, tr))
        hit(tr, b, vb);
}

// Anything to push in the box around the parts, now and the frame before.
bool VR::PropsNearParts(const Vector* a, const Vector* b, const Vector* a0, const Vector* b0, const float* half, int n) const
{
    if (!m_Game || !m_Game->m_EngineTrace || n < 1)
        return false;
    {
        std::lock_guard<std::mutex> lock(m_PushPropsMutex);
        if (m_PushProps.empty())
            return false;
    }
    Vector lo = a[0], hi = a[0];
    for (int i = 0; i < n; ++i)
        for (const Vector* p : { &a[i], &b[i], &a0[i], &b0[i] })
            for (int k = 0; k < 3; ++k)
            {
                lo[k] = std::min(lo[k], (*p)[k]);
                hi[k] = std::max(hi[k], (*p)[k]);
            }
    if ((hi - lo).Length() > 200.f)
        return false;   // a teleport
    // As thick as the thickest part (an MP5's body: 4.3 u; looked for 3 u around its middle, props it stopped at were not found).
    const float room = std::max(3.f, *std::max_element(half, half + n) * CollisionBoxScale() + kHeldProbe);
    const Vector c = (lo + hi) * 0.5f, ext = (hi - lo) * 0.5f + Vector(room, room, room);
    PushPropsFilter filter(this);
    Ray_t ray;
    ray.Init(c, c, ext * -1.f, ext);
    CGameTrace tr{};
    tr.fraction = 1.f;
    TraceRayProps(ray, kPushMask, &filter, &tr);
    return tr.m_pEnt && (tr.startsolid || tr.allsolid || tr.fraction < 1.f);
}

// The props the drawn weapon rests on: every part is moved a little the way
// its controller part is pulling, and where it then meets a prop is swept from
// the drawn pose for the point and the surface's normal. One contact per prop,
// the strongest first.
int VR::HeldPropContacts(const WeaponSweepShape& shape, const HeldWeaponPose& held, const Vector* a, const Vector* b,
    bool prev, PropContact* out, int max)
{
    if (!bmvr::g_WeaponCollision || !m_Game || !m_Game->m_EngineTrace)
        return 0;
    const int n = std::min(shape.n, WeaponSweepShape::kMax);
    auto place = [](const Vector& at, const Vector& axis, float deg, const Vector& r) {
        return at + (deg != 0.f && axis.LengthSqr() > 0.5f ? VectorRotate(r, axis, deg) : r);
    };
    // Where to look from a drawn point: toward the controller's, or against
    // the surface when it is there already.
    const bool hasN = held.n.LengthSqr() > 0.25f;
    auto reach = [&](const Vector& spring) {
        const float len = spring.Length();
        if (len > kHeldSpringMin)
            return spring * (std::clamp(len, 0.8f, kHeldProbe) / len);
        return hasN ? held.n * -0.8f : Vector{};
    };
    Vector da[WeaponSweepShape::kMax], db[WeaponSweepShape::kMax], sa[WeaponSweepShape::kMax], sb[WeaponSweepShape::kMax];
    for (int i = 0; i < n; ++i)
    {
        da[i] = place(held.p, held.axis, held.deg, shape.a[i]);
        db[i] = place(held.p, held.axis, held.deg, shape.b[i]);
        sa[i] = place(held.target, held.targetAxis, held.targetDeg, shape.a[i]) - da[i];
        sb[i] = place(held.target, held.targetAxis, held.targetDeg, shape.b[i]) - db[i];
    }
    if (!PropsNearParts(da, db, da, db, shape.half, n))
        return 0;
    int count = 0;
    for (int i = 0; i < n; ++i)
    {
        const float half = shape.half[i] * CollisionBoxScale();
        auto trace = [&](const Vector& from, const Vector& to, CGameTrace& tr) { return TracePushProps(from, to, half, tr); };
        const Vector ra = reach(sa[i]), rb = reach(sb[i]);
        if (ra.LengthSqr() < 0.01f && rb.LengthSqr() < 0.01f)
            continue;
        CGameTrace tr;
        if (!trace(da[i] + ra, db[i] + rb, tr))
            continue;
        // The middle of the stretch that is in it (from its near edge only, a
        // crate pushed with the shaft across it spun away).
        const void* ent = tr.m_pEnt;
        const float t0 = tr.startsolid ? 0.f : tr.fraction;
        const float t1 = trace(db[i] + rb, da[i] + ra, tr) && tr.m_pEnt == ent ? (tr.startsolid ? 1.f : 1.f - tr.fraction) : t0;
        const float t = 0.5f * (t0 + std::max(t0, t1));
        PropContact c;
        c.ent = ent;
        c.part = i;
        c.spring = sa[i] + (sb[i] - sa[i]) * t;
        const Vector from = da[i] + (db[i] - da[i]) * t;
        Vector dir = ra + (rb - ra) * t;
        const float len = VectorNormalize(dir);
        if (!(len > 0.01f))
            continue;
        if (trace(from, from + dir * (len + half + 0.3f), tr) && tr.m_pEnt == ent && !tr.startsolid)
        {
            c.into = tr.plane.normal * -1.f;
            c.at = tr.endpos + c.into * half;
            if (c.into.Dot(dir) < kMinFacing)
                continue;
        }
        else
        {
            c.into = dir;   // no normal: the way it is pulled
            c.at = from + dir * half;
        }
        if (prev)
            c.v = m_PushGunVelA[i] + (m_PushGunVelB[i] - m_PushGunVelA[i]) * t;
        const float depth = std::max(0.f, c.spring.Dot(c.into)), speed = std::max(0.f, c.v.Dot(c.into));
        c.score = depth + 0.02f * speed;
        // Not from below: that lifts it.
        c.hook = (shape.hookMask >> i & 1u) && c.into.z < 0.5f && (depth > kDragDeadzone || speed > kMinApproach);
        if (c.hook)
            c.score += 100.f;
        int at = 0;
        while (at < count && out[at].ent != ent)
            ++at;
        if (at < count)
        {
            if (c.score > out[at].score)
                out[at] = c;
        }
        else if (count < max)
            out[count++] = c;
    }
    std::sort(out, out + count, [](const PropContact& x, const PropContact& y) { return x.score > y.score; });
    return count;
}

void VR::PushPropsWithShape(const WeaponSweepShape& shape, const Vector& pivot, int kind, vr::ETrackedControllerRole role,
    const HeldWeaponPose* held)
{
    static_assert(sizeof(m_PushGunPrevA) / sizeof(m_PushGunPrevA[0]) == WeaponSweepShape::kMax);
    const int n = std::min(shape.n, WeaponSweepShape::kMax);
    Vector a[WeaponSweepShape::kMax], b[WeaponSweepShape::kMax];
    for (int i = 0; i < n; ++i)
    {
        a[i] = pivot + shape.a[i];
        b[i] = pivot + shape.b[i];
    }
    const bool prev = m_PushGunPrevValid && m_PushGunPrevN == n && m_PushGunPrevKind == kind;
    for (int i = 0; i < n; ++i)
    {
        const Vector da = a[i] - m_PushGunPrevA[i], db = b[i] - m_PushGunPrevB[i];
        if (!prev || !(m_PushDt > 0.f) || da.Length() > kMaxStep || db.Length() > kMaxStep)
        {
            m_PushGunVelA[i] = m_PushGunVelB[i] = Vector{};
            continue;
        }
        const float k = 1.f - std::exp(-m_PushDt / kPartSpeedTau);
        m_PushGunVelA[i] += (da * (1.f / m_PushDt) - m_PushGunVelA[i]) * k;
        m_PushGunVelB[i] += (db * (1.f / m_PushDt) - m_PushGunVelB[i]) * k;
    }
    if (prev && !held && PropsNearParts(a, b, m_PushGunPrevA, m_PushGunPrevB, shape.half, n))
        for (int i = 0; i < n; ++i)
            PushPropsWithPart(a[i], b[i], m_PushGunPrevA[i], m_PushGunPrevB[i], shape.half[i] * CollisionBoxScale(), role);
    // Held at a surface: the prop the drawn weapon rests on (its parts a
    // little into the surface), pushed by the controller's part speeds and
    // how far the controller is past the surface, and remembered so the next
    // frame's pose moves with it (CarrySolidPoseWithProp).
    m_SolidPoseProp = nullptr;
    m_SolidPoseHookN = Vector{};
    // Each prop it presses on, once: the claw's pull if the claw is behind it,
    // else the part pressing hardest (the shaft lying on top of a crate must
    // not take the claw's pull; user 2026-12-13).
    PropContact found[kMaxHeldProps];
    const int props = held ? HeldPropContacts(shape, *held, a, b, prev, found, kMaxHeldProps) : 0;
    for (int i = 0; i < props; ++i)
    {
        const PropContact& c = found[i];
        // Remember the first contact in the prop's frame (client pose: what
        // the traces see).
        Vector o{};
        QAngle ang{};
        if (i == 0 && ReadAt(c.ent, Offsets::kCBaseEntity_AbsOrigin, o) && ReadAt(c.ent, Offsets::kCBaseEntity_AbsAngles, ang)
            && std::isfinite(o.x) && std::isfinite(ang.x))
        {
            Vector fw, rt, up;
            QAngle::AngleVectors(ang, &fw, &rt, &up);
            const Vector d = c.at - o;
            m_SolidPoseProp = c.ent;
            m_SolidPosePropMs = GetTickCount() ? GetTickCount() : 1;
            m_SolidPosePropLocal = Vector(d.Dot(fw), -d.Dot(rt), d.Dot(up));
            m_SolidPosePropContact = c.at;
            if (c.hook)
                m_SolidPoseHookN = c.into * -1.f;
        }
        if (prev && m_PushDt > 0.f && c.v.Length() <= kMaxPartSpeed)
            PushPropContact(c.ent, c.at, c.into, c.v, std::max(0.f, c.spring.Dot(c.into)), false, role, c.hook ? &c.spring : nullptr);
    }
    for (int i = 0; i < n; ++i)
    {
        m_PushGunPrevA[i] = a[i];
        m_PushGunPrevB[i] = b[i];
    }
    m_PushGunPrevN = n;
    m_PushGunPrevKind = kind;
    m_PushGunPrevValid = true;
}

void VR::PushPropsWithHandProxy(int key, const Vector& proxy, const Vector& target, const HandShape& hand,
    vr::ETrackedControllerRole role, const HandShape* moved)
{
    if (key < 0 || key > 2)
        return;
    // How fast the controller moves each part of the hand (a turned wrist or a closing finger pushes too).
    HandPushPrev& prev = m_PushHandPrev[key];
    static_assert(sizeof(prev.at) / sizeof(prev.at[0]) == HandShape::kMax);
    const bool had = prev.n == hand.n && hand.n > 0;
    bool jumped = false;
    Vector v[HandShape::kMax];
    for (int i = 0; i < hand.n; ++i)
    {
        const Vector now = target + (moved ? moved->at[i] : hand.at[i]), d = now - prev.at[i];
        v[i] = had && m_PushDt > 0.f ? d * (1.f / m_PushDt) : Vector{};
        jumped |= d.Length() > kMaxStep || v[i].Length() > kMaxPartSpeed;
        prev.at[i] = now;
    }
    prev.n = hand.n;
    if (!had || jumped || !bmvr::g_WeaponCollision || m_PushDt <= 0.f || !m_Game || !m_Game->m_EngineTrace)
        return;
    {
        std::lock_guard<std::mutex> lock(m_PushPropsMutex);
        if (m_PushProps.empty())
            return;
    }
    PushPropsFilter filter(this);
    auto trace = [&](const Vector& from, const Vector& to, const Vector& lo, const Vector& hi, CGameTrace& tr) {
        Ray_t ray;
        ray.Init(from, to, lo, hi);
        tr = CGameTrace{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kPushMask, &filter, &tr);
        return tr.m_pEnt && (tr.startsolid || tr.fraction < 1.f);
    };
    // Any prop at the hand at all: one box around it.
    Vector lo = hand.at[0], hi = hand.at[0];
    for (int i = 0; i < hand.n; ++i)
        for (int k = 0; k < 3; ++k)
        {
            lo[k] = std::min(lo[k], hand.at[i][k] - hand.half[i]);
            hi[k] = std::max(hi[k], hand.at[i][k] + hand.half[i]);
        }
    // Only what it meets within kHeldGap counts below: no need to look further (g_CollisionSearchHands off: as before, all the way).
    const float way = (target - proxy).Length(), look = kHeldGap + 0.1f;
    const Vector reach = bmvr::g_CollisionSearchHands && way > look ? proxy + (target - proxy) * (look / way) : target;
    CGameTrace tr;
    if (!trace(proxy, reach, lo, hi, tr))
        return;
    // Each part of the hand from where it is drawn (held on this side of the
    // prop) to where the controller has it: the prop it stopped at, the contact,
    // and how far the controller is past that surface. One push per prop, at
    // the middle of what touches it (a flat hand pushes flat). Only props the
    // hand is held at (the trace sees no walls: a hand held by a wall does not
    // push what is behind it).
    struct Touch { const void* ent = nullptr; bool inside = false; float weight = 0.f, depth = 0.f; Vector at{}, into{}, v{}; };
    Touch found[kMaxHeldProps];
    int count = 0;
    const unsigned parts = HandPartsNear(hand, nullptr, proxy, reach, 0.1f, [&](const Vector& bl, const Vector& bh) {
        const Vector c = (bl + bh) * 0.5f;
        CGameTrace t;
        return trace(c, c, bl - c, bh - c, t);
    });
    for (int i = 0; i < hand.n; ++i)
    {
        if (!(parts >> i & 1u))
            continue;
        const float h = hand.half[i];
        const Vector from = proxy + hand.at[i], to = target + hand.at[i];
        if (!trace(from, to, Vector(-h, -h, -h), Vector(h, h, h), tr)
            || (!tr.startsolid && tr.fraction * (to - from).Length() > kHeldGap))
            continue;
        int f = 0;
        while (f < count && found[f].ent != tr.m_pEnt)
            ++f;
        if (f == kMaxHeldProps)
            continue;
        count = std::max(count, f + 1);
        Touch& t = found[f];
        t.ent = tr.m_pEnt;
        const Vector into = tr.startsolid ? Vector{} : tr.plane.normal * -1.f;
        const float depth = tr.startsolid ? 0.f : std::max(0.f, (to - tr.endpos).Dot(into));
        const float w = 0.1f + depth;
        t.at += (tr.startsolid ? from : tr.endpos + into * h) * w;
        t.into += into * w;
        t.v += v[i] * w;
        t.weight += w;
        t.depth = std::max(t.depth, depth);
    }
    for (int f = 0; f < count; ++f)
    {
        Touch& t = found[f];
        const float inv = 1.f / t.weight;
        // No surface found: the prop came into the hand (rolled, fell, was
        // knocked): move it off along the hand's motion, or away from the hand.
        const bool inside = VectorNormalize(t.into) < 0.01f;
        PushPropContact(t.ent, t.at * inv, inside ? Vector{} : t.into, t.v * inv, t.depth, inside, role);
    }
}

namespace
{
    DWORD g_PropWatchUntil = 0, g_PropWatchNext = 0, g_PropWatchStart = 0;
}

// Game thread, fake runtime only (headless scenarios, from VR/cmd.txt):
//   bmvr_propwatch <seconds>   every 50 ms: the drawn weapon's ends (the
//                              crowbar: chisel end and claw tip) and the
//                              props nearest to it that can be pushed
bool VR::HandlePropWatchCommand(const char* cmd)
{
    static const char kVerb[] = "bmvr_propwatch";
    if (!cmd || std::strncmp(cmd, kVerb, sizeof(kVerb) - 1) != 0)
        return false;
    const float sec = std::clamp(static_cast<float>(std::atof(cmd + sizeof(kVerb) - 1)), 0.05f, 60.f);
    g_PropWatchStart = g_PropWatchNext = GetTickCount();
    g_PropWatchUntil = g_PropWatchStart + static_cast<DWORD>(sec * 1000.f);
    return true;
}

bool VR::CollisionDebugDue(DWORD& lastMs) const
{
    const DWORD now = GetTickCount();
    if (!bmvr::g_DebugCollisionShapes && !g_PropWatchUntil && now - lastMs < 150)
        return false;
    lastMs = now;
    return true;
}

void VR::TickPropWatch()
{
    BMVR_PROF("vr TickPropWatch");
    const DWORD now = GetTickCount();
    if (!g_PropWatchUntil || static_cast<LONG>(now - g_PropWatchNext) < 0)
        return;
    g_PropWatchNext = now + 50;
    if (static_cast<LONG>(now - g_PropWatchUntil) > 0)
        g_PropWatchUntil = 0;
    std::string t;
    char b[200];
    Vector at = m_PushBody;
    {
        std::lock_guard<std::mutex> lk(m_CollisionDbgMutex);
        const CollisionDebug& cd = m_CollisionDbg;
        // The parts in order: as drawn while held, else as last tested.
        const CollisionDebug::Sweep* part[10]{};
        int n = 0;
        for (int pass = 0; pass < 2 && n < 2; ++pass)
        {
            n = 0;
            for (int i = 0; i < cd.count && n < 10; ++i)
                if (pass == 0 ? cd.sweeps[i].kind == CollisionDebug::Drawn : cd.sweeps[i].kind <= CollisionDebug::StartSolid)
                    part[n++] = &cd.sweeps[i];
        }
        const CollisionDebug::Sweep* first = n > 1 ? part[0] : nullptr;
        const CollisionDebug::Sweep* last = n > 1 ? part[n - 1] : nullptr;
        if (first && last && cd.ms && now - cd.ms < 250)
        {
            // Each one's far end: a test may have run it from either side.
            auto farEnd = [](const CollisionDebug::Sweep& x, const CollisionDebug::Sweep& from) {
                return (x.s - from.s).LengthSqr() > (x.e - from.s).LengthSqr() ? x.s : x.e;
            };
            const Vector s = m_PushBody + farEnd(*first, *part[1]), e = m_PushBody + farEnd(*last, *part[n - 2]);
            std::snprintf(b, sizeof(b), " held %d turn %.1f us %.0f start (%.1f %.1f %.1f) tip (%.1f %.1f %.1f)", cd.held ? 1 : 0, cd.turnDeg, cd.us,
                s.x, s.y, s.z, e.x, e.y, e.z);
            t += b;
            at = e;
        }
    }
    std::vector<PushProp> props;
    {
        std::lock_guard<std::mutex> lock(m_PushPropsMutex);
        props = m_PushProps;
    }
    props.erase(std::remove_if(props.begin(), props.end(), [](const PushProp& p) { return p.held; }), props.end());   // the carried one: no body in it
    std::sort(props.begin(), props.end(), [&](const PushProp& x, const PushProp& y) {
        return (x.centre - at).LengthSqr() < (y.centre - at).LengthSqr(); });
    for (size_t i = 0; i < props.size() && i < 6; ++i)
    {
        Vector vel{}, spin{}, half{}, mins{}, maxs{};
        VrPhys::GetVelocity(props[i].phys, vel, &spin);
        // Half its box along the world axes.
        QAngle ang{};
        const void* map = m_Game->ServerEntityByIndex(props[i].index) == props[i].server ? DataMapOf(props[i].server) : nullptr;
        if (map)
        {
            const EntFields& f = FieldsOf(map);
            if (ReadAt(props[i].server, f.absAngles, ang) && ReadAt(props[i].server, f.mins, mins) && ReadAt(props[i].server, f.maxs, maxs))
            {
                Vector ax[3];
                QAngle::AngleVectors(ang, &ax[0], &ax[1], &ax[2]);
                for (int k = 0; k < 3; ++k)
                    for (int c = 0; c < 3; ++c)
                        half[k] += std::fabs(ax[c][k]) * 0.5f * (maxs[c] - mins[c]);
            }
        }
        std::snprintf(b, sizeof(b), " | %d %.1fkg (%.1f %.1f %.1f) v %.0f spin %.0f half (%.1f %.1f %.1f) lead %.1f", props[i].index, props[i].mass,
            props[i].centre.x, props[i].centre.y, props[i].centre.z, vel.Length(), spin.Length(), half.x, half.y, half.z, props[i].lead.Length());
        t += b;
    }
    std::snprintf(b, sizeof(b), " ; body (%.1f %.1f %.1f) n (%.2f %.2f %.2f) hooked %d", m_PushBody.x, m_PushBody.y, m_PushBody.z,
        m_SolidPoseN.x, m_SolidPoseN.y, m_SolidPoseN.z, m_SolidPoseHooked ? 1 : 0);
    t += b;
    std::snprintf(b, sizeof(b), " ; tip travel controller %.2f drawn %.2f", m_CrowbarTravel[0], m_CrowbarTravel[1]);
    t += b;
    std::fill(std::begin(m_CrowbarTravel), std::end(m_CrowbarTravel), 0.f);
    // The free hands: how far off the controller they are drawn, and the box around them there.
    {
        std::lock_guard<std::mutex> lk(m_CollisionDbgMutex);
        for (int i = 0; i < 2; ++i)
        {
            const FreeHandDebug& d = m_FreeHandDbg[i];
            if (!d.ms || now - d.ms > 250 || d.shape.n < 1)
                continue;
            Vector lo(1e9f, 1e9f, 1e9f), hi(-1e9f, -1e9f, -1e9f);
            for (int k = 0; k < d.shape.n; ++k)
                for (int c = 0; c < 3; ++c)
                {
                    const float at = m_PushBody[c] + d.proxy[c] + d.shape.at[k][c];
                    lo[c] = std::min(lo[c], at - d.shape.half[k]);
                    hi[c] = std::max(hi[c], at + d.shape.half[k]);
                }
            std::snprintf(b, sizeof(b), " ; %s hand boxes %d off %.1f us %.0f traces %d lo (%.2f %.2f %.2f) hi (%.2f %.2f %.2f)", i ? "right" : "left",
                d.shape.n, (d.proxy - d.target).Length(), d.us, d.traces, lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
            t += b;
        }
    }
    Game::logMsg("propwatch %lu%s", static_cast<unsigned long>(now - g_PropWatchStart), t.c_str());
}

void VR::CarrySolidPoseWithProp()
{
    const void* ent = m_SolidPoseProp;
    m_SolidPoseProp = nullptr;
    if (!ent || !m_SolidPoseValid || !IsPushableProp(ent))
        return;
    Vector o{};
    QAngle ang{};
    if (!ReadAt(ent, Offsets::kCBaseEntity_AbsOrigin, o) || !ReadAt(ent, Offsets::kCBaseEntity_AbsAngles, ang)
        || !std::isfinite(o.x) || !std::isfinite(ang.x))
        return;
    // Where last frame's contact point is now, the prop having moved / turned.
    Vector fw, rt, up;
    QAngle::AngleVectors(ang, &fw, &rt, &up);
    const Vector& l = m_SolidPosePropLocal;
    const Vector now = o + fw * l.x - rt * l.y + up * l.z;
    const Vector delta = now - m_SolidPosePropContact;
    if (!(delta.Length() < kMaxCarryStep))
        return;
    m_SolidPoseP += delta;
}
