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
// Both act at the contact turned in toward the prop's centre height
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
#include "vr.h"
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
    constexpr float kMaxCarryStep = 12.f;    // a held prop moved further in one frame: not carried (a hit, a teleport)
    constexpr float kHeldSpringMin = 0.5f;   // controller this far past the held pose: push along that
    constexpr unsigned int kPushMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE | CONTENTS_DEBRIS;
    constexpr float kRagdollNear = 32.f;     // TraceRayProps: a ray this near a ragdoll prop's centre asks the server trace (u)
    constexpr unsigned char kMoveTypeVPhysics = 6;
    constexpr float kLetGoHandHalf = 3.f;    // a hand this near a let-go prop (box half size, u) still holds it
    constexpr double kLetGoMaxSec = 3.0;     // a let-go prop resting in a hand is pushed again after this
    // Per server datamap: where the fields are.
    struct EntFields
    {
        const void* map = nullptr;
        int phys = -1, touch = -1, classname = -1, absOrigin = -1, absAngles = -1, mins = -1, maxs = -1;
        bool ragdoll = false;   // CRagdollProp (VR::TraceRayProps)
        bool grenade = false;   // a thrown grenade / satchel (CBaseGrenade): flies as thrown, never pushed
    };
    EntFields g_Fields[16];
    int g_FieldsNext = 0;

    const EntFields& FieldsOf(const void* map)
    {
        for (const EntFields& f : g_Fields)
            if (f.map == map)
                return f;
        EntFields& f = g_Fields[g_FieldsNext];
        g_FieldsNext = (g_FieldsNext + 1) % 16;
        f = EntFields{};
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
        f.ragdoll = DataMapChainHas(map, "CRagdollProp");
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
            return true;
    return false;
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

void VR::RefreshNearbyEntities(const Vector& body)
{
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

    std::vector<PushProp> props;
    std::vector<const void*> npcs;
    m_PickupCands.clear();
    const bool wantProps = bmvr::g_WeaponCollision;
    const bool wantPickups = bmvr::g_PickupPointing;
    m_PushGroundIndex = -1;
    m_PushFeetValid = false;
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
        const C_BaseEntity* carried = CarriedPropClientEntity();
        const void* letGo = LetGoPropInHand();
        for (int e = 1; e <= hi; ++e)
        {
            if (e == self)
                continue;
            const void* ent = m_Game->m_ClientEntityList->GetClientEntity(e);
            if (!ent || ent == carried)
                continue;
            Vector origin{};
            unsigned char moveType = 0;
            int effects = 0;
            if (!ReadClientBasics(ent, origin, moveType, effects) || !std::isfinite(origin.x))
                continue;
            const float d2 = (origin - body).LengthSqr();
            const bool propNear = wantProps && moveType == kMoveTypeVPhysics && d2 < kScanRadius * kScanRadius;
            const bool pickupNear = wantPickups && !(effects & Offsets::kEF_NODRAW) && d2 < pickupScan * pickupScan;
            const bool npcNear = moveType != kMoveTypeVPhysics && d2 < kNpcScanRadius * kNpcScanRadius;
            if (!propNear && !pickupNear && !npcNear)
                continue;
            void* server = m_Game->ServerEntityByIndex(e);
            const void* map = server ? DataMapOf(server) : nullptr;
            if (!map)
                continue;
            if (npcNear && IsNpcMap(map))
                npcs.push_back(ent);
            if (!propNear && !pickupNear)
                continue;
            const EntFields& f = FieldsOf(map);
            if (pickupNear && f.touch > 0)
            {
                PickupTaker taker;
                const char* cls = nullptr;
                if (FindPickupTaker(server, f.touch, taker)
                    && !(ReadAt(server, f.classname, cls) && cls && std::strcmp(cls, "item_suit") == 0))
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
            // A prop the game carries on Use (row "Highlight props you can
            // carry"): Use on it does something on a press (ObjectCaps, as
            // PlayerUse checks) and it moves; not an item already (weapons).
            if (pickupNear && bmvr::g_PickupCarryGlow && moveType == kMoveTypeVPhysics && f.phys > 0 && !f.grenade
                && e != m_PushGroundIndex && (m_PickupCands.empty() || m_PickupCands.back().index != e))
            {
                void* phys = nullptr;
                int caps = 0;
                if (ReadAt(server, f.phys, phys) && phys && VrPhys::IsMoveable(phys) && ServerUseCaps(server, caps)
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
            if (propNear && f.phys > 0 && !f.grenade && ent != letGo)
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
                props.push_back(p);
            }
        }
    }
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
const void* VR::LetGoPropInHand()
{
    double age = 0.0;
    const int index = LetGoPropIndex(age);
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
            Vector at[2];
            int n = 0;
            QAngle a{};
            if (CarryHandPose(left != 0, at[n], a))
                ++n;
            if (m_FreeHandProxyValid[left] && m_FreeHandProxy[left].LengthSqr() > 1.f)
                at[n++] = m_FreeHandProxy[left];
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
    bool inside, vr::ETrackedControllerRole role)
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
    }
    if (std::find(m_PushedThisFrame.begin(), m_PushedThisFrame.end(), p.index) != m_PushedThisFrame.end())
        return;
    if (m_PushGroundIndex > 0 && p.index == m_PushGroundIndex)
        return;   // standing on it
    if (m_PushGroundIndex < 0 && m_PushFeetValid && contact.z < m_PushFeetZ + kFeetMargin)
        return;   // ground unknown: what is under the feet
    Vector vp{};
    if (!VrPhys::GetVelocity(p.phys, vp))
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
    const float vpn = vp.Dot(into);          // the prop's, already
    Vector side = rel - into * rel.Dot(into);
    const float sideLen = side.Length();
    if (sideLen > kMaxApproach)
        side = side * (kMaxApproach / sideLen);
    // Push: toward the hand's speed into it (and closing the depth), with at
    // most the arm's force over this frame.
    const float target = inside ? kPushOutSpeed
        : std::min(approach + std::max(0.f, depth - kDepthDeadzone) / kDepthTau, kMaxApproach);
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
    m_PushedThisFrame.push_back(p.index);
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
    PushPropsFilter filter(this);
    const Vector h(half, half, half);
    auto trace = [&](const Vector& from, const Vector& to, CGameTrace& tr) {
        Ray_t ray;
        ray.Init(from, to, h * -1.f, h);
        tr = CGameTrace{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kPushMask, &filter, &tr);
        return tr.m_pEnt && (tr.startsolid || tr.fraction < 1.f);
    };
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

void VR::PushPropsWithShape(const WeaponSweepShape& shape, const Vector& pivot, int kind, vr::ETrackedControllerRole role,
    const HeldWeaponPose* held)
{
    const int n = std::min(shape.n, WeaponSweepShape::kMax);
    Vector a[WeaponSweepShape::kMax], b[WeaponSweepShape::kMax];
    for (int i = 0; i < n; ++i)
    {
        a[i] = pivot + shape.a[i];
        b[i] = pivot + shape.b[i];
    }
    const bool prev = m_PushGunPrevValid && m_PushGunPrevN == n && m_PushGunPrevKind == kind;
    if (prev && !held)
        for (int i = 0; i < n; ++i)
            PushPropsWithPart(a[i], b[i], m_PushGunPrevA[i], m_PushGunPrevB[i], shape.half[i] * CollisionBoxScale(), role);
    // Held at a surface: the prop the drawn weapon rests on (its parts a
    // little into the surface), pushed by the controller's part speeds and
    // how far the controller is past the surface, and remembered so the next
    // frame's pose moves with it (CarrySolidPoseWithProp).
    m_SolidPoseProp = nullptr;
    // The push: where the hand pulls the weapon (drawn pose -> controller),
    // not the contact normal, which for a part started inside the prop is
    // its top (the "resting on it" lift; user 2026-12-13: the claw pushed
    // sideways against a prop pressed it into the floor and it stuck).
    // Normal only with the controller (nearly) at the pose.
    Vector spring = held ? held->target - held->p : Vector{};
    const float springLen = VectorNormalize(spring);
    const bool useSpring = springLen > kHeldSpringMin;
    if (held && (useSpring || held->n.LengthSqr() > 0.25f) && bmvr::g_WeaponCollision && m_Game && m_Game->m_EngineTrace)
    {
        bool props = false;
        {
            std::lock_guard<std::mutex> lock(m_PushPropsMutex);
            props = !m_PushProps.empty();
        }
        const bool turn = held->deg != 0.f && held->axis.LengthSqr() > 0.5f;
        const Vector into = useSpring ? spring : held->n * -1.f;
        const Vector probe = into * kHeldProbe;
        auto at = [&](const Vector& r) { return held->p + (turn ? VectorRotate(r, held->axis, held->deg) : r) + probe; };
        // The part pressing on the prop: of the parts that find one, the one
        // furthest along the push (user 2026-12-13: with the shaft lying on a
        // crate and the claw hooked behind it, the shaft's contact took the
        // pull and the crate spun).
        void* bestEnt = nullptr;
        Vector bestContact{};
        float bestOut = -1e30f, bestT = 0.f;
        int bestPart = -1;
        PushPropsFilter filter(this);
        for (int i = 0; i < n && props; ++i)
        {
            const Vector da = at(shape.a[i]), db = at(shape.b[i]);
            const float half = shape.half[i] * CollisionBoxScale();
            const Vector h(half, half, half);
            const bool point = (db - da).LengthSqr() < 0.01f;
            Ray_t ray;
            ray.Init(da, point ? da : db, h * -1.f, h);
            CGameTrace tr{};
            tr.fraction = 1.f;
            TraceRayProps(ray, kPushMask, &filter, &tr);
            if (!tr.m_pEnt || !(tr.startsolid || tr.fraction < 1.f))
                continue;
            const float len = (db - da).Length();
            const float t = (tr.startsolid || point || len < 0.01f) ? 0.f
                : std::clamp((tr.endpos - da).Length() / len, 0.f, 1.f);
            const Vector contact = (tr.startsolid ? da : tr.endpos) - probe;
            const float out = contact.Dot(into);
            if (out > bestOut)
            {
                bestOut = out;
                bestEnt = tr.m_pEnt;
                bestContact = contact;
                bestT = t;
                bestPart = i;
            }
        }
        if (bestEnt)
        {
            // Remember the contact in the prop's frame (client pose: what the
            // traces see).
            Vector o{};
            QAngle ang{};
            if (ReadAt(bestEnt, Offsets::kCBaseEntity_AbsOrigin, o) && ReadAt(bestEnt, Offsets::kCBaseEntity_AbsAngles, ang)
                && std::isfinite(o.x) && std::isfinite(ang.x))
            {
                Vector fw, rt, up;
                QAngle::AngleVectors(ang, &fw, &rt, &up);
                const Vector d = bestContact - o;
                m_SolidPoseProp = bestEnt;
                m_SolidPosePropMs = GetTickCount() ? GetTickCount() : 1;
                m_SolidPosePropLocal = Vector(d.Dot(fw), -d.Dot(rt), d.Dot(up));
                m_SolidPosePropContact = bestContact;
            }
            bool sane = prev && m_PushDt > 0.f;
            Vector va{}, vb{};
            if (sane)
            {
                const int i = bestPart;
                sane = (a[i] - m_PushGunPrevA[i]).Length() <= kMaxStep && (b[i] - m_PushGunPrevB[i]).Length() <= kMaxStep;
                va = (a[i] - m_PushGunPrevA[i]) * (1.f / m_PushDt);
                vb = (b[i] - m_PushGunPrevB[i]) * (1.f / m_PushDt);
                sane = sane && va.Length() <= kMaxPartSpeed && vb.Length() <= kMaxPartSpeed;
            }
            if (sane)
            {
                const float depth = std::max(0.f, (held->target - held->p).Dot(into));
                PushPropContact(bestEnt, bestContact, into, va + (vb - va) * bestT, depth, false, role);
            }
        }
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

void VR::PushPropsWithHandProxy(int key, const Vector& proxy, const Vector& target, float half,
    vr::ETrackedControllerRole role)
{
    if (key < 0 || key > 2)
        return;
    const bool prevValid = m_PushHandPrevValid[key];
    const Vector prev = m_PushHandPrev[key];
    m_PushHandPrev[key] = target;
    m_PushHandPrevValid[key] = true;
    if (!prevValid || !bmvr::g_WeaponCollision || m_PushDt <= 0.f || !m_Game || !m_Game->m_EngineTrace)
        return;
    {
        std::lock_guard<std::mutex> lock(m_PushPropsMutex);
        if (m_PushProps.empty())
            return;
    }
    if ((target - prev).Length() > kMaxStep)
        return;
    const Vector v = (target - prev) * (1.f / m_PushDt);
    if (v.Length() > kMaxPartSpeed)
        return;
    // The hand box from where it is drawn (held on this side of the prop) to
    // where the controller has it: the prop it stopped at, the contact, and
    // how far the controller is past that surface.
    PushPropsFilter filter(this);
    const Vector h(half, half, half);
    Ray_t ray;
    ray.Init(proxy, target, h * -1.f, h);
    CGameTrace tr{};
    tr.fraction = 1.f;
    TraceRayProps(ray, kPushMask, &filter, &tr);
    if (!tr.m_pEnt)
        return;
    if (tr.startsolid)
    {
        // The prop came into the hand (rolled, fell, was knocked): move it
        // off along the hand's motion, or away from the hand.
        PushPropContact(tr.m_pEnt, proxy, Vector{}, v, 0.f, true, role);
        return;
    }
    // Only the prop the hand is held at (the trace sees no walls: a hand held
    // by a wall does not push what is behind it).
    if (!(tr.fraction < 1.f) || tr.fraction * (target - proxy).Length() > kHeldGap)
        return;
    const Vector into = tr.plane.normal * -1.f;
    const float depth = std::max(0.f, (target - tr.endpos).Dot(into));
    PushPropContact(tr.m_pEnt, tr.endpos - tr.plane.normal * half, into, v, depth, false, role);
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
