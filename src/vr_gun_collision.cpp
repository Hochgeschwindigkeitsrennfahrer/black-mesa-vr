// Gun vs walls: the held gun is traced against the world every input frame.
// Contact pulses the gun hand; WeaponCollision also lowers the gun
// just far enough that it clears: muzzle turned down toward the off-side foot,
// both hands dropped a little and pulled in toward the chest (arms hanging
// relaxed). The hand itself is a proxy that sweeps and slides along surfaces
// (StepHandProxy), so it stays on this side of a railing or wall until the
// real hand goes around it. The
// lowering is one rigid transform (turn about the controller's aim point, then
// a shift), latched with the gun pose for each stereo pair and applied to the
// gun, the gun-hand angles, the gloves on the gun and the ammo panel alike.
#include "bmvr_prof.h"
#include "vr.h"
#include "vr_hand_parts.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "bmvr_flags.h"
#include "vr_charger_front.h"
#include "vr_engine_offhand.h"
#include "vr_ladder_rungs.h"
#include "vr_mag_reload.h"
#include "vr_npc_touch.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace
{
    // World + props + glass + grates, no debris (cans), no player clip
    // (invisible). NPCs do get through it: Black Mesa's NPC models are
    // CONTENTS_SOLID, not MONSTER, so the gun skips them by class
    // (NpcsPassScope).
    constexpr unsigned int kGunWallMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE;
    // The wall traces of the hand / gun collision: as CTraceFilterSkipTwoEntities,
    // and props up to a mass are no walls for the gun's lowering
    // (vr_prop_push.cpp; user 2026-12-13: guns pointed down at props). The
    // solid pose and the hands (m_HandTracePropsSolid) stop at every prop and
    // push it from there.
    class HandWallFilter : public CTraceFilterSkipTwoEntities
    {
    public:
        HandWallFilter(const VR* vr, IHandleEntity* player, IHandleEntity* vm, IHandleEntity* carried)
            : CTraceFilterSkipTwoEntities(player, vm, 0), m_VR(vr), m_Held(carried) {}
        bool ShouldHitEntity(IHandleEntity* ent, int mask) override
        {
            if (!CTraceFilterSkipTwoEntities::ShouldHitEntity(ent, mask) || bmvr::staticprops::IsMisplaced(ent) || (ent && ent == m_Held ? !m_VR->m_HandTraceHeldProp : m_VR->IsCarriedPart(ent)) || m_VR->IsLeverBox(ent) || m_VR->IsButtonBox(ent))
                return false;
            if (m_VR->m_HandTraceNpcsPass && ent && m_VR->IsNearbyNpc(ent))
                return false;
            if (m_VR->m_HandTraceNpcBodies && NpcTouch::Has(ent))
                return false;
            // A door the other hand holds: as a prop, the gun is stopped, not lowered (its aim through the gap stays).
            return m_VR->m_HandTracePropsSolid || !(ent && (m_VR->IsGunPassProp(ent) || m_VR->IsHeldDoor(ent)));
        }
        // The engine asks a filter about static props only with this type, so
        // only on maps that have one to skip.
        TraceType GetTraceType() const override
        {
            return bmvr::staticprops::HasMisplaced() ? TraceType::TRACE_EVERYTHING_FILTER_PROPS : TraceType::TRACE_EVERYTHING;
        }

    protected:
        const VR* m_VR;
        const IHandleEntity* m_Held;   // the carried prop: solid for the hand that does not hold it
    };
    // The arm line (chest to hand): walls and railings only, never a prop the
    // hand can push (user 2026-12-13: pulling a crate in with the crowbar's
    // claw, the arm crossed the crate as it came close and held the bar
    // frozen; the hand / weapon itself still stops at props). Nor a door the
    // other hand holds: a gun reached through the gap would freeze at its edge.
    class ArmWallFilter : public HandWallFilter
    {
    public:
        using HandWallFilter::HandWallFilter;
        bool ShouldHitEntity(IHandleEntity* ent, int mask) override
        {
            return HandWallFilter::ShouldHitEntity(ent, mask) && !(ent && (m_VR->IsPushableProp(ent) || m_VR->IsHeldDoor(ent)));
        }
    };
    // The traces of a hand: characters are met by their hitboxes (NpcTouch::Clip after each trace).
    class NpcBodiesScope
    {
    public:
        explicit NpcBodiesScope(VR* vr) : m_VR(vr), m_Prev(vr->m_HandTraceNpcBodies) { vr->m_HandTraceNpcBodies = true; }
        ~NpcBodiesScope() { m_VR->m_HandTraceNpcBodies = m_Prev; }
        NpcBodiesScope(const NpcBodiesScope&) = delete;
        NpcBodiesScope& operator=(const NpcBodiesScope&) = delete;

    private:
        VR* m_VR;
        bool m_Prev;
    };
    // Hand / weapon traces with every prop solid for the scope (the solid
    // weapon pose, free hands, the grenade hand).
    class PropsSolidScope
    {
    public:
        explicit PropsSolidScope(VR* vr) : m_VR(vr), m_Prev(vr->m_HandTracePropsSolid) { vr->m_HandTracePropsSolid = true; }
        ~PropsSolidScope() { m_VR->m_HandTracePropsSolid = m_Prev; }
        PropsSolidScope(const PropsSolidScope&) = delete;
        PropsSolidScope& operator=(const PropsSolidScope&) = delete;

    private:
        VR* m_VR;
        bool m_Prev;
    };
    // The traces of one hand and its weapon: a prop the other hand holds is solid for them (vr_held_touch.cpp).
    class HeldPropScope
    {
    public:
        HeldPropScope(VR* vr, bool physLeft) : m_VR(vr), m_Prev(vr->m_HandTraceHeldProp), m_PrevHeavy(vr->m_HandTraceHeavyProp)
        {
            vr->m_HandTraceHeldProp = vr->HeldPropSolidFor(physLeft);
            vr->m_HandTraceHeavyProp = vr->HeavyPropSolidFor(physLeft);
        }
        ~HeldPropScope()
        {
            m_VR->m_HandTraceHeldProp = m_Prev;
            m_VR->m_HandTraceHeavyProp = m_PrevHeavy;
        }
        HeldPropScope(const HeldPropScope&) = delete;
        HeldPropScope& operator=(const HeldPropScope&) = delete;

    private:
        VR* m_VR;
        bool m_Prev, m_PrevHeavy;
    };
    // Gun traces that pass NPCs for the scope: aiming at a headcrab next to the
    // player lowered the gun as at a wall (user 2026-12-21). The crowbar, the
    // grenade hand and free hands still stop at them.
    class NpcsPassScope
    {
    public:
        explicit NpcsPassScope(VR* vr) : m_VR(vr), m_Prev(vr->m_HandTraceNpcsPass) { vr->m_HandTraceNpcsPass = true; }
        ~NpcsPassScope() { m_VR->m_HandTraceNpcsPass = m_Prev; }
        NpcsPassScope(const NpcsPassScope&) = delete;
        NpcsPassScope& operator=(const NpcsPassScope&) = delete;

    private:
        VR* m_VR;
        bool m_Prev;
    };
    constexpr float kBarrelHalf = 1.25f;     // hull half size around the barrel (HU)
    constexpr float kMuzzleMargin = 1.f;     // keep the muzzle this far off the surface
    constexpr float kClearMargin = 0.03f;    // lower this much (of the full pose) past the first clear one
    constexpr float kLowerPerSec = 6.f;      // full pose per second, going down
    // Coming back up: bmvr::g_GunRaisePerSec (Debug row, user 2026-12-06: was
    // 1.5 full poses/s, too slow).
    constexpr float kChestBelowEyeM = 0.30f; // chest point for the arm check
    // Full lowered pose per gun class: hands down, pulled in toward the chest
    // (not closer than keep, horizontal), and how much of the turn toward
    // the off-side foot. Pistols mostly drop the hand (user 2026-12-01: the
    // turn about the hand looked like a wrist flick, not relaxed arms).
    struct LowerPose { float dropM, pullInM, keepM, turnScale; };
    // Long guns: up to 30 cm in, to 10 cm from the chest (user 2026-12-01:
    // 15 cm / 22 cm still clipped against a wall, logged lower=1.00).
    constexpr LowerPose kLongGunPose{ 0.10f, 0.30f, 0.10f, 1.f };
    constexpr float kHandHalf = 1.5f;        // the gun hand's box for lowering the gun, half size (HU)
    constexpr float kHeldThingHalf = 1.6f;   // what a grenade hand holds
    constexpr float kArmHalf = 0.75f;        // the arm line's box half size (HU)
    constexpr float kShoulderBelowEyeM = 0.25f;
    constexpr float kShoulderSideM = 0.18f;
    // An arm kept crossing something this long, with the controller this far
    // from the held hand (walked away, a door carried it): let the hand go.
    // Playing in one spot it stays held (user 2026-12-04).
    constexpr DWORD kArmGiveUpMs = 2000;
    constexpr float kArmGiveUpM = 0.5f;
    // Proxy / solid pose this far off the controller: start over only when
    // the controller's pose is clear and reachable from the chest (the hand
    // came around), or at the teleport distance (user 2026-12-01: at 50 cm
    // it was easy to push through).
    constexpr float kProxyResetM = 0.5f;
    constexpr float kProxyTeleportM = 1.2f;
    constexpr float kProxyShallowM = 0.08f;    // the palm inside something: only just, this far
    constexpr DWORD kProxyInsideMs = 250;      // ... else let go after this
    // Caught behind a prop in the other hand: it lets go of the hand / weapon sooner than the world does.
    constexpr float kHeldPastM = 0.15f;
    constexpr DWORD kHeldPastMs = 200;
    // Letting go of a prop the pose rested on (within kPropGlideMs of the
    // last contact): this part of the way to the controller per frame
    // (~0.1 s at 90 Hz), done within kGlideEnd units.
    constexpr DWORD kPropGlideMs = 250;
    constexpr float kGlideFrac = 0.3f;
    constexpr float kGlideEnd = 1.5f;
    constexpr float kGlideStart = 6.f;      // a jump of more than this starts the swept glide
    constexpr DWORD kGlideMaxMs = 200;      // then the rest at once (a fast hand: no lag)
    constexpr LowerPose kPistolPose{ 0.25f, 0.20f, 0.18f, 0.45f };
    constexpr float kMaxLiftM = 0.5f;        // resting on a table / low wall: lift at most this
    constexpr float kLiftMarginHu = 0.5f;
    constexpr float kUpFacing = 0.6f;        // surface normal z above this = from below
    // Lowering (muzzle down, pulled in) only for a surface the barrel runs into
    // head-on: normal . barrel below -this (user 2026-12-04: MP5 resting on a
    // railing and moved down got pulled in through it; the solid pose holds the
    // gun on anything else).
    constexpr float kFrontFacing = 0.5f;
    constexpr float kPastItHalf = 0.25f;     // the line down the middle of a gun, half size (HU)
    // Head-on: the raw gun this far into the surface = the full lowered pose
    // (less = that share of it, never below the least pose that clears).
    constexpr float kLowerFullPushM = 0.15f;
    constexpr int kCoarseSteps = 8;
    constexpr int kBisectSteps = 4;
    constexpr DWORD kRearmMs = 100;          // clear this long before a new contact pulse
    constexpr float kScrapeStepHu = 3.f;
    constexpr DWORD kScrapeMinMs = 70;
    constexpr float kStrainStepHu = 1.5f;    // the caught crowbar's creak (GunHandContactHaptics)
    constexpr float kStrainAlways = 0.8f;

    // Black Mesa's gun outlines: capsules in viewmodel model space (x forward,
    // y left, z up, model units) at the idle pose, gun bodypart only (no arms).
    // Two to four per gun, as thin as the gun allows: a wide one meets the wall beside a door gap (user 2026-12-30, after
    // the MP5 2026-12-28; before that two fitted parts, 7 to 12 units wide). The first part runs down the middle from the
    // rear to the muzzle: its line decides whether a wall is beside the gun (pastIt). Fitted to the mesh, set by hand;
    // tools/gun_collision_shape.py <dir with models/weapons/v_*.mdl> --check scores this table.
    struct GunCapsule { float a[3], b[3], r; };
    struct GunShapeDef { const char* key; int n; GunCapsule caps[6]; };
    const GunShapeDef kGunShapes[] = {
    // v_glock: 9359 verts, 100.0% inside (+0.75), worst 0.7 units out
    { "glock", 2, {
        { { 16.0f, -3.7f, -4.2f }, { 23.1f, -3.7f, -4.2f }, 1.8f },
        { { 16.6f, -3.7f, -8.4f }, { 15.2f, -3.8f, -9.1f }, 1.6f },
    } },
    // v_357: the old grip part reached 4 units below the grip.
    { "357", 3, {
        { { 9.2f, -3.7f, -3.6f }, { 20.8f, -3.6f, -3.1f }, 1.0f },
        { { 9.8f, -3.3f, -8.2f }, { 8.5f, -3.9f, -8.0f }, 0.9f },
        { { 13.7f, -3.7f, -5.2f }, { 9.6f, -3.5f, -5.7f }, 1.3f },
    } },
    // v_mp5: 13722 verts, 99.7% inside (+0.75), worst 1.2 units out. By hand: the gun is 3 units wide and the fitted
    // two parts were 12, it met the wall beside a door gap (user 2026-12-28). Lower and upper half, magazine + grip.
    { "mp5", 3, {
        { { -3.5f, -4.4f, -7.4f }, { 27.5f, -4.4f, -7.2f }, 2.2f },
        { { -2.5f, -4.4f, -4.6f }, { 26.0f, -4.4f, -3.9f }, 2.0f },
        { { 18.2f, -4.5f, -12.0f }, { 7.0f, -4.7f, -10.4f }, 2.0f },
    } },
    // v_shotgun: the gun runs askew in the model and is 3 to 4 wide, the two old parts lay straight and were 7 and 10.
    { "shotgun", 3, {
        { { 9.8f, -7.5f, -5.2f }, { 51.0f, -4.4f, -4.7f }, 1.7f },
        { { 8.5f, -8.3f, -14.2f }, { 9.5f, -7.8f, -7.3f }, 2.2f },
        { { 12.7f, -7.5f, -8.2f }, { 44.4f, -5.2f, -6.3f }, 1.7f },
    } },
    // v_crossbow: stock, a limb each side, grip + foregrip. Out: the string and what hangs under the middle.
    { "crossbow", 4, {
        { { -5.0f, -11.8f, -12.8f }, { 41.5f, -9.4f, -10.2f }, 2.7f },
        { { 30.5f, 5.2f, -9.6f }, { 40.7f, -3.1f, -10.0f }, 2.2f },
        { { 32.5f, -23.6f, -10.2f }, { 40.9f, -16.1f, -9.3f }, 2.2f },
        { { 30.4f, -9.5f, -18.4f }, { 17.5f, -10.3f, -5.6f }, 2.3f },
    } },
    // v_rpg: tube with room for the rocket's nose (x 43, always kept, loaded or not), left side, grips. Out: the thin sight on top.
    { "rpg", 3, {
        { { -14.5f, -12.7f, -2.5f }, { 39.9f, -9.9f, -1.8f }, 3.1f },
        { { 12.4f, -7.6f, -1.3f }, { 31.4f, -7.0f, -5.5f }, 1.9f },
        { { 3.9f, -12.1f, -8.9f }, { 26.7f, -10.4f, -8.7f }, 2.5f },
    } },
    // v_gauss: middle, body, left side, grip.
    { "gauss", 4, {
        { { 5.5f, -12.8f, -10.8f }, { 46.5f, -6.6f, -7.0f }, 2.8f },
        { { 16.6f, -11.6f, -9.4f }, { 31.5f, -9.2f, -7.3f }, 5.2f },
        { { 22.7f, -1.0f, -14.1f }, { 37.0f, -3.9f, -10.6f }, 2.6f },
        { { 13.9f, -11.3f, -15.9f }, { 9.0f, -12.3f, -12.5f }, 3.2f },
    } },
    // v_egon: middle, body, rear. Out: the handle on top, the hose on the left (it held the gun off door frames).
    { "gluon", 3, {
        { { -3.0f, -10.3f, -15.6f }, { 32.5f, -6.0f, -11.3f }, 2.2f },
        { { 23.2f, -10.2f, -11.4f }, { 32.3f, -5.5f, -11.4f }, 4.9f },
        { { -1.7f, -9.3f, -15.2f }, { 18.4f, -5.0f, -9.4f }, 4.0f },
    } },
    // v_hgun: top, body, left and right side.
    { "hgun", 4, {
        { { 23.0f, -10.7f, -11.1f }, { 46.5f, -9.0f, -8.0f }, 2.6f },
        { { 22.9f, -10.9f, -16.1f }, { 34.8f, -10.0f, -13.4f }, 6.0f },
        { { 25.6f, -15.0f, -13.7f }, { 46.0f, -14.9f, -11.9f }, 3.1f },
        { { 25.1f, -7.0f, -13.6f }, { 44.7f, -2.4f, -11.9f }, 3.3f },
    } },
    };
    constexpr DWORD kClawStuckMs = 300;       // the claw inside the prop it pulls: held this long, then let through
    constexpr float kClawGrip = 2.f;          // the claw on a prop it pulls: held up to this many times the pull sideways (kDragSideGrip)
    // The crowbar caught behind something that does not move (user 2026-12-22: once the hand was 50 cm away the bar came
    // through it to the hand). It stays there while it is pulled and lets go, back to the hand through whatever it was
    // behind, when the hand pulls it further than an arm can (kCaughtPullM), the body has walked away (kCaughtWalkM
    // further from it than when it was caught, and further than an arm reaches), or it has been caught this long with
    // the hand out in the open: the way out of any spot the player cannot work it free from.
    constexpr float kCaughtPullM = 0.75f;
    constexpr float kCaughtReachM = 0.9f;
    constexpr float kCaughtWalkM = 0.35f;
    constexpr float kCaughtSlackM = 0.25f;    // less pull than this: not caught, the clock starts over
    constexpr DWORD kCaughtMs = 6000;
    constexpr float kCaughtMovedM = 0.1f;
    constexpr float kRestGap = 0.25f;         // u, a held bar to the surfaces it rests on
    constexpr float kCaughtGrip = 1.2f;       // sideways on it, as kClawGrip on a prop
    constexpr float kCaughtFacing = 0.3f;     // "behind": the surface looks away from the shoulder by at least this (cosine)
    constexpr float kShapeMarginHu = 0.25f;   // added to each part's radius (world units)


    // The crowbar the same way, in bone crowbar_new's frame: the centreline's
    // y, z (x = kCrowbarX) and half thickness, from the chisel end over the
    // shaft round the claw. The one claw box before (z 10 .. 12.5, half 1)
    // filled the hook's pocket and the bar's (half 1.25, the bar is 0.42)
    // stood out as far as half the claw, so nothing could be hooked.
    // Checked by tools/gun_collision_shape.py <dir> --crowbar: sticks out of
    // the mesh by at most 0.4 (was 1.8), the pocket is open (was 0 %).
    struct CrowbarPart { float ay, az, by, bz, r; bool hook; };
    constexpr float kCrowbarX = 0.05f;
    constexpr CrowbarPart kCrowbarParts[] = {
        { 2.86f, -13.15f, 2.05f, -12.2f, 0.30f, false },
        { 1.95f, -12.1f, 1.50f, -10.9f, 0.40f, false },
        { 1.45f, -10.7f, 1.57f, 0.0f, 0.42f, false },
        { 1.57f, 0.0f, 1.67f, 10.4f, 0.42f, false },
        { 1.67f, 10.4f, 1.38f, 11.9f, 0.42f, false },
        { 1.38f, 11.9f, 0.62f, 12.7f, 0.42f, true },
        { 0.62f, 12.7f, -0.45f, 12.92f, 0.42f, true },
        { -0.45f, 12.92f, -1.45f, 12.4f, 0.42f, true },
        { -1.45f, 12.4f, -2.2f, 11.6f, 0.36f, true },
        { -2.2f, 11.6f, -2.85f, 10.85f, 0.28f, true },
    };
    constexpr float kHandSolidHalf = 1.f;     // the hand point "inside a surface" test
    // The crowbar's quicker search (SolidPoseStep).
    constexpr float kTraceGap = 0.05f;        // a trace stops 1/32 off a surface: a box that is to rule one out is this much bigger
    constexpr float kShortRoom = 1.5f;        // a sweep into a prop's model can stop most of a unit early along its way (0.8 measured)
    constexpr float kNearRoom = 0.75f;        // u, the parts with something this near are looked up once per frame
    constexpr float kCloseRoom = 0.4f;
    constexpr int kSearchLeast = 60;          // traces a frame gets whatever the clock says (g_CollisionSearchMs)
    constexpr int kSearchLeastHand = 30;
    constexpr float kLateGain = 0.3f;         // u, out of time: a held bar or hand only moves to get this much nearer (no trembling)

    // Tracking -> world orientation for yawDeg > 0 (as ControllerTrackingToWorld).
    void YawRotate(Vector& v, float yawDeg)
    {
        const float rad = yawDeg * (3.14159265f / 180.f);
        const float s = sinf(rad);
        const float c = cosf(rad);
        const float nx = v.x * c - v.y * s;
        const float ny = v.x * s + v.y * c;
        v.x = nx;
        v.y = ny;
    }

    void RotateAngles(QAngle& ang, const Vector& axis, float deg)
    {
        Vector f, r, u;
        QAngle::AngleVectors(ang, &f, &r, &u);
        f = VectorRotate(f, axis, deg);
        u = VectorRotate(u, axis, deg);
        QAngle out{};
        QAngle::VectorAngles(f, u, out);
        if (std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z))
            ang = out;
    }

    bool ThrownOrPlaced(const std::string& model)
    {
        static const char* kNames[] = { "grenade", "Grenade", "frag", "tripmine", "Tripmine",
            "satchel", "Satchel", "snark", "Snark" };
        for (const char* n : kNames)
            if (model.find(n) != std::string::npos)
                return true;
        return false;
    }
}

bool VR::GunLowerNow(Vector& axisWorld, float& deg) const
{
    const bool latched = m_StereoFramePoseActive;
    deg = latched ? m_StereoFrameGunLowerDeg : m_GunLowerDeg;
    if (!(deg > 0.01f))
        return false;
    const Vector& l = latched ? m_StereoFrameGunLowerAxis : m_GunLowerAxis;
    Vector f, r, u;
    GunBasisRaw(f, r, u);
    axisWorld = f * l.x + r * l.y + u * l.z;
    return VectorNormalize(axisWorld) > 0.5f;
}

void VR::GunBasis(Vector& f, Vector& r, Vector& u) const
{
    GunBasisRaw(f, r, u);
    Vector k{};
    float deg = 0.f;
    if (!GunLowerNow(k, deg))
        return;
    f = VectorRotate(f, k, deg);
    r = VectorRotate(r, k, deg);
    u = VectorRotate(u, k, deg);
}

QAngle VR::GunTrackAng() const
{
    QAngle ang = GunTrackAngRaw();
    Vector k{};
    float deg = 0.f;
    if (GunLowerNow(k, deg))
        RotateAngles(ang, k, deg);
    return ang;
}

void VR::ApplyGunLowerToHandPose(Vector& trackingPos, QAngle& ang) const
{
    // Same transform as the gun: turn about GunTrackPosRaw (in world
    // orientation with the yaw toWorld uses: CurrentTrackFrame = PairYaw),
    // then the tracking-space shift.
    const Vector raw = GunTrackPosRaw();
    Vector off = trackingPos - raw;
    Vector k{};
    float deg = 0.f;
    if (GunLowerNow(k, deg))
    {
        const float yaw = PairYaw();
        YawRotate(off, yaw);
        off = VectorRotate(off, k, deg);
        YawRotate(off, -yaw);
        RotateAngles(ang, k, deg);
    }
    trackingPos = raw + off + GunLowerShift();
}

void VR::ApplyGunLowerToHandPoses(Vector& leftPos, QAngle& leftAng, Vector& rightPos, QAngle& rightAng) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    if (!m_HasHeldWeapon || m_EmptyHands)
        return;
    const bool gunLeft = bmvr::g_LeftHanded;
    if (gunLeft)
        ApplyGunLowerToHandPose(leftPos, leftAng);
    else
        ApplyGunLowerToHandPose(rightPos, rightAng);
    // Support hand on the gun (its draw pose was put on the raw gun).
    if (m_TwoHandActive && m_TwoHandDrawValid)
    {
        if (gunLeft)
            ApplyGunLowerToHandPose(rightPos, rightAng);
        else
            ApplyGunLowerToHandPose(leftPos, leftAng);
    }
}

void VR::CheckGunLowerLock(const Vector& rawPos, const QAngle& rawAng, const Vector& lowPos, const QAngle& lowAng) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    Vector k{};
    float deg = 0.f;
    const bool turned = GunLowerNow(k, deg);
    if (!turned && GunLowerShift().LengthSqr() < 0.0001f)
        return;
    // Hand pose in the gun's own frame (viewmodel basis and aim angles),
    // raw vs lowered: equal when gun, gloves and ammo panel turn as one.
    const float yaw = PairYaw();
    Vector rF, rR, rU, lF, lR, lU;
    GunBasisRaw(rF, rR, rU);
    GunBasis(lF, lR, lU);
    Vector aRF, aLF, hRF, hRU, hLF, hLU;
    QAngle::AngleVectors(GunTrackAngRaw(), &aRF, nullptr, nullptr);
    QAngle::AngleVectors(GunTrackAng(), &aLF, nullptr, nullptr);
    QAngle::AngleVectors(rawAng, &hRF, nullptr, &hRU);
    QAngle::AngleVectors(lowAng, &hLF, nullptr, &hLU);
    Vector offR = rawPos - GunTrackPosRaw(), offL = lowPos - GunTrackPos();
    YawRotate(offR, yaw);
    YawRotate(offL, yaw);
    auto local = [](const Vector& v, const Vector& f, const Vector& r, const Vector& u) {
        return Vector(v.Dot(f), v.Dot(r), v.Dot(u));
    };
    const float posHu = (local(offR, rF, rR, rU) - local(offL, lF, lR, lU)).Length();
    const float fwdErr = (local(hRF, rF, rR, rU) - local(hLF, lF, lR, lU)).Length();
    const float upErr = (local(hRU, rF, rR, rU) - local(hLU, lF, lR, lU)).Length();
    const float aimErr = (local(aRF, rF, rR, rU) - local(aLF, lF, lR, lU)).Length();
    const float angDeg = asinf(std::min(1.f, std::max({ fwdErr, upErr, aimErr }))) * 57.29578f;
    const float cm = m_VRScale > 0.f ? posHu / m_VRScale * 100.f : 0.f;
    static DWORD s_logMs;
    static float s_maxCm, s_maxDeg;
    static unsigned s_checks;
    ++s_checks;
    s_maxCm = std::max(s_maxCm, cm);
    s_maxDeg = std::max(s_maxDeg, angDeg);
    const DWORD now = GetTickCount();
    if (now - s_logMs > 5000 || (s_logMs == 0))
    {
        s_logMs = now;
        Game::logMsg("Gun lower lock: %u checks, max %.2f cm / %.2f deg hand-vs-gun drift (turn %.0f deg, shift %.1f cm)%s",
            s_checks, s_maxCm, s_maxDeg, deg, m_VRScale > 0.f ? GunLowerShift().Length() / m_VRScale * 100.f : 0.f, (s_maxCm > 0.2f || s_maxDeg > 0.2f) ? " MISMATCH" : "");
        s_checks = 0;
        s_maxCm = s_maxDeg = 0.f;
    }
}

// Panel "Collision box scale" (thickness of every wall-check box; the prop
// pushes use it too, vr_prop_push.cpp).
float VR::CollisionBoxScale()
{
    const float k = bmvr::g_CollisionScale;
    return std::isfinite(k) ? std::clamp(k, 0.1f, 2.f) : 1.f;
}

namespace
{
    float CollisionScale() { return VR::CollisionBoxScale(); }
}

bool VR::ArmBlocked(const Vector& chest, const Vector& hand, float handHalf) const
{
    Vector d = hand - chest;
    const float len = VectorNormalize(d);
    // Up to just short of the hand's centre (user 2026-12-04: the arm went
    // past a thin railing). It stopped a hand box's half short (up to 5.5
    // units for a free hand): with the hand just past the railing the bar sat
    // in that unchecked piece, the hand box having slid over it.
    (void)handHalf;
    const float stop = len - 1.f;
    if (!(stop > 1.f) || !std::isfinite(stop))
        return false;
    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    ArmWallFilter filter(this, player, vm, CarriedPropClientEntity());
    const float a = kArmHalf * CollisionScale();
    Ray_t ray;
    ray.Init(chest, chest + d * stop, Vector(-a, -a, -a), Vector(a, a, a));
    CGameTrace tr{};
    tr.fraction = 1.f;
    m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
    ++m_WallTraceCount;
    return !tr.startsolid && tr.fraction < 1.f;
}

Vector VR::ShoulderPoint(const Vector& body, bool physicalLeft, float scale) const
{
    Vector f, r, u;
    GetViewBasis(&f, &r, &u);
    r.z = 0.f;
    if (VectorNormalize(r) < 0.01f)
        r = Vector(0.f, -1.f, 0.f);
    // The body turns slower than the head (user 2026-12-04: a head turn swung
    // the shoulder, and the arm line with it, through a railing): the side
    // vector follows the head's with a ~0.5 s lag.
    const DWORD now = GetTickCount();
    if (!m_ShoulderSideMs || now - m_ShoulderSideMs > 500 || m_ShoulderSide.LengthSqr() < 0.25f)
        m_ShoulderSide = r;
    else if (now != m_ShoulderSideMs)
    {
        const float k = std::clamp((now - m_ShoulderSideMs) / 500.f, 0.f, 1.f);
        Vector s = m_ShoulderSide + (r - m_ShoulderSide) * k;
        if (VectorNormalize(s) > 0.01f)
            m_ShoulderSide = s;
    }
    m_ShoulderSideMs = now;
    r = m_ShoulderSide;
    return GetViewOrigin(body) - Vector(0.f, 0.f, kShoulderBelowEyeM * scale)
        + r * ((physicalLeft ? -kShoulderSideM : kShoulderSideM) * scale);
}

// Measured on the game's glove (v_crowbar's arms, 2026-12-22), as shares of the hand's length from wrist to middle
// knuckle: its skin is 0.10 around the finger bones, 0.2 around those of the palm; a finger ends 0.24 past its last
// joint. The boxes sit on the joints, so close that nothing thicker than a pencil fits between two.
bool VR::HandShapeFromJoints(const Vector* j, HandShape& out)
{
    const float len = (j[7] - j[0]).Length();
    if (!(len > 1.f && len < 12.f))
        return false;
    for (int i = 1; i < 16; ++i)
        if (!((j[i] - j[0]).Length() < 3.f * len))
            return false;
    out.n = 0;
    const float k = len * CollisionScale();
    const Vector& wrist = j[0];
    const Vector mid = (j[7] + j[10]) * 0.5f;
    out.Add(wrist + (mid - wrist) * 0.6f, 0.17f * k);
    out.Add(wrist + (mid - wrist) * 0.2f, 0.17f * k);
    for (const Vector& side : { j[4], j[13] })
        for (float t : { 0.35f, 0.7f })
            out.Add(wrist + (side - wrist) * t, 0.17f * k);
    for (int f = 0; f < 5; ++f)
    {
        const Vector* b = &j[1 + 3 * f];   // thumb first
        Vector tip = b[2] - b[1];
        VectorNormalize(tip);
        out.Add(b[0], (f == 0 ? 0.17f : 0.12f) * k);
        out.Add(b[1], (f == 0 ? 0.13f : 0.10f) * k);
        out.Add(b[2], (f == 0 ? 0.11f : 0.09f) * k);
        out.Add(b[2] + tip * (0.15f * len), 0.09f * k);
    }
    return true;
}

template <class Clear> bool VR::PastHeldProp(float offM, DWORD& since, Clear&& clear) const
{
    if (!m_HandTraceHeldProp || offM < kHeldPastM || !HeldPropTouched() || !clear())
    {
        since = 0;
        return false;
    }
    const DWORD now = std::max<DWORD>(GetTickCount(), 1u);
    if (!since)
        since = now;
    return now - since > kHeldPastMs;
}

bool VR::StepHandProxy(const Vector& target, const HandShape& hand, const Vector& chest, float scale, Vector& normal, HandProxy& hp)
{
    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    HandWallFilter filter(this, player, vm, CarriedPropClientEntity());
    const Vector palm = hand.at[0];
    const float palmHalf = hand.half[0];
    auto trace = [&](const Vector& from, const Vector& to, const Vector& lo, const Vector& hi, CGameTrace& tr) {
        Ray_t ray;
        ray.Init(from, to, lo, hi);
        tr = CGameTrace{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kGunWallMask, &filter, &tr);
        if (m_HandTraceNpcBodies)
            NpcTouch::Clip(ray, tr);
        ++m_WallTraceCount;
        return tr.startsolid || tr.fraction < 1.f;
    };
    auto box = [&](const Vector& from, const Vector& to, float h, CGameTrace& tr) {
        return trace(from, to, Vector(-h, -h, -h), Vector(h, h, h), tr);
    };
    // A body that breathes or walks into the hand takes it along (else the palm starts in it and is let through).
    if (m_HandTraceNpcBodies && hp.valid && hp.n == hand.n)
        if (const Vector push = NpcTouch::PushOut(hp.p, hp.at, hand.half, hp.n); push.LengthSqr() > 0.f)
        {
            CGameTrace tr;
            box(hp.p + hp.at[0], hp.p + hp.at[0] + push, palmHalf * 0.5f, tr);
            if (tr.startsolid || tr.fraction >= 1.f)   // nothing behind it
                hp.p += push;
        }
    // "Collision search" (g_CollisionSearchHands, off): as before, or the same answer with fewer traces: one box around
    // several parts' way first, and only when that meets something each of them.
    const bool quick = bmvr::g_CollisionSearchHands;
    m_SearchLate = false;
    if (quick)
        StartSearchClock(1.f, kSearchLeastHand);   // each hand; with half of it a fast swipe over a desk was often cut short
    // Anything on these parts' way (each from a[i] to b[i], off0 / off1 added)?
    auto groupMeets = [&](unsigned bits, const Vector& off0, const Vector* a, const Vector& off1, const Vector* b) {
        Vector lo(1e9f, 1e9f, 1e9f), hi(-1e9f, -1e9f, -1e9f);
        for (int i = 0; i < hand.n; ++i)
        {
            if (!(bits >> i & 1u))
                continue;
            const Vector p0 = off0 + a[i], p1 = off1 + b[i];
            const float h = hand.half[i] + kTraceGap;
            for (int k = 0; k < 3; ++k)
            {
                lo[k] = std::min({ lo[k], p0[k] - h, p1[k] - h });
                hi[k] = std::max({ hi[k], p0[k] + h, p1[k] + h });
            }
        }
        if (lo.x > hi.x)
            return false;
        const Vector c = (lo + hi) * 0.5f;
        CGameTrace tr;
        return trace(c, c, lo - c, hi - c, tr);
    };
    // Calls each(i) for the parts of bits that can meet something on that way.
    auto eachNear = [&](unsigned bits, const Vector& off0, const Vector* a, const Vector& off1, const Vector* b, auto&& each) {
        if (!bits || ((bits & (bits - 1)) != 0 && !groupMeets(bits, off0, a, off1, b)))
            return;
        for (int first = 0; first < hand.n;)
        {
            const int end = std::min(hand.n, first + (first == 0 ? 6 : 4));   // the palm, then a finger each (HandPartsNear)
            const unsigned group = bits & ((end < 32 ? 1u << end : 0u) - (1u << first));
            if (group && ((group & (group - 1)) == 0 || groupMeets(group, off0, a, off1, b)))
                for (int i = first; i < end; ++i)
                    if (group >> i & 1u)
                        each(i);
            first = end;
        }
    };
    unsigned near_ = ~0u;   // the parts with something near this frame's move (set below)
    // The whole hand from one place to another: the first surface any part of it meets. A part that starts inside
    // something is left out (it was let through, see below); the palm inside something is reported (startsolid).
    auto sweep = [&](const Vector& from, const Vector& to, CGameTrace& hit) {
        hit = CGameTrace{};
        hit.fraction = 1.f;
        if (quick)
        {
            int at = -1;
            auto part = [&](int i) {
                CGameTrace tr;
                if (!box(from + hand.at[i], to + hand.at[i], hand.half[i], tr) || (tr.startsolid && i > 0))
                    return;
                if (tr.startsolid || tr.fraction < hit.fraction || (tr.fraction == hit.fraction && i < at))
                {
                    hit = tr;
                    at = i;
                }
            };
            // The palm, and the part that stopped the hand last; the others only count on the way up to there (and a bit:
            // kShortRoom).
            part(0);
            if (hit.startsolid)
                return true;
            const int last = hp.last > 0 && hp.last < hand.n ? hp.last : 0;
            if (last)
                part(last);
            const unsigned rest = (hand.n < 32 ? (1u << hand.n) - 1u : ~0u) & ~(1u | 1u << last);
            const float way = std::max((to - from).Length(), 0.01f);
            eachNear(rest, from, hand.at, from + (to - from) * std::min(1.f, hit.fraction + kShortRoom / way), hand.at, part);
            if (at >= 0)
                hp.last = at;
            return hit.fraction < 1.f;
        }
        for (int i = 0; i < hand.n; ++i)
        {
            if (!(near_ >> i & 1u))
                continue;
            CGameTrace tr;
            if (!box(from + hand.at[i], to + hand.at[i], hand.half[i], tr) || (tr.startsolid && i > 0))
                continue;
            if (tr.startsolid || tr.fraction < hit.fraction)
                hit = tr;
            if (tr.startsolid)
                break;
        }
        return hit.startsolid || hit.fraction < 1.f;
    };
    // Start (or start over after a teleport / level change / stuck proxy):
    // the hand as seen from the chest, in front of any surface between.
    bool restart = !hp.valid || (hp.p - target).Length() > kProxyTeleportM * scale;
    CGameTrace fromChest;
    // Not while the arm holds this hand or crosses something from it (user
    // 2026-12-04: the hand jumped through the railing as soon as the
    // controller was in plain view of the body).
    if (!restart && (hp.p - target).Length() > kProxyResetM * scale && !hp.armSince
        && !ArmBlocked(chest, hp.p + palm, palmHalf))
        restart = !box(chest, target + palm, palmHalf, fromChest);
    // Behind a prop in the other hand, and clear at the controller: there through it, in a few frames.
    if (!restart && !hp.throughSince && PastHeldProp((hp.p - target).Length() / scale, hp.pastSince, [&] {
            CGameTrace tr;
            bool hit = false;
            eachNear(hand.n < 32 ? (1u << hand.n) - 1u : ~0u, target, hand.at, target, hand.at,
                [&](int i) { hit = hit || box(target + hand.at[i], target + hand.at[i], hand.half[i], tr); });
            m_HandTraceHeldProp = false;
            hit = hit || box(chest, target + palm, palmHalf, tr);
            m_HandTraceHeldProp = true;
            return !hit;
        }))
        hp.throughSince = std::max<DWORD>(GetTickCount(), 1u);
    if (hp.throughSince)
    {
        hp.pastSince = 0;
        const bool there = restart || (target - hp.p).Length() < kGlideEnd || GetTickCount() - hp.throughSince > kGlideMaxMs;
        hp.p = there ? target : hp.p + (target - hp.p) * kGlideFrac;
        hp.n = hand.n;
        std::copy(hand.at, hand.at + hand.n, hp.at);
        if (there)
            hp.throughSince = 0;
        return !there;
    }
    if (restart)
    {
        hp.p = (!box(chest, target + palm, palmHalf, fromChest) || fromChest.startsolid) ? target : fromChest.endpos - palm;
        hp.valid = true;
        hp.n = 0;
    }
    m_HandProxyHit = nullptr;
    auto note = [&](const CGameTrace& tr) {
        m_HandProxyHit = tr.m_pEnt;
        m_HandProxyHitBox = tr.hitbox;
        normal = tr.plane.normal;
    };
    const bool sameParts = hp.n == hand.n;   // else (just started, another shape) every part comes out of the palm
    bool blocked = false;
    // Nothing near this step at all (one box around the hand then and now): most frames.
    bool open;
    {
        Vector lo = palm, hi = palm;
        for (int i = 0; i < hand.n; ++i)
            for (int k = 0; k < 3; ++k)
            {
                const float was = sameParts ? hp.at[i][k] : hand.at[i][k];
                lo[k] = std::min({ lo[k], hand.at[i][k] - hand.half[i], was - hand.half[i] });
                hi[k] = std::max({ hi[k], hand.at[i][k] + hand.half[i], was + hand.half[i] });
            }
        CGameTrace tr;
        open = !trace(hp.p, target, lo, hi, tr);
    }
    // First the hand's own change (the wrist turned, fingers opened): a part that would go into a surface pushes the
    // hand back off it, as far as the palm has room.
    if (!open)
    {
        const Vector base = hp.p;
        const float margin = 0.75f + 0.5f * (target - hp.p).Length();   // room for sliding aside and giving way
        // Parts that come out of the palm (started, another shape) sweep further: all of them.
        if (sameParts && !quick)
            near_ = HandPartsNear(hand, hp.at, hp.p, target, margin, [&](const Vector& lo, const Vector& hi) {
                const Vector c = (lo + hi) * 0.5f;
                CGameTrace tr;
                return trace(c, c, lo - c, hi - c, tr);
            });
        for (int it = 0; it < 4; ++it)
        {
            if ((hp.p - base).Length() > 0.7f)
                near_ = ~0u;
            float deepest = 0.01f;
            Vector push{};
            CGameTrace tr;
            auto part = [&](int i) {
                const Vector to = hp.p + hand.at[i];
                if (!box(base + (sameParts ? hp.at[i] : palm), to, hand.half[i], tr))
                    return;
                // Inside already (a mover, a tight corner): out from the palm. Not from there either: left alone until it is out.
                if (tr.startsolid && (i == 0 || !box(base + palm, to, hand.half[i], tr) || tr.startsolid))
                    return;
                const float in = (tr.endpos - to).Dot(tr.plane.normal);
                if (in > deepest)
                {
                    deepest = in;
                    push = tr.plane.normal * (in + 0.03f);
                    note(tr);
                }
            };
            if (quick)
            {
                Vector palms[HandShape::kMax];
                std::fill(std::begin(palms), std::end(palms), palm);
                eachNear(hand.n < 32 ? (1u << hand.n) - 1u : ~0u, base, sameParts ? hp.at : palms, hp.p, hand.at, part);
            }
            else
                for (int i = 0; i < hand.n; ++i)
                    if (near_ >> i & 1u)
                        part(i);
            if (deepest <= 0.01f)
                break;
            blocked = true;
            const bool narrow = box(hp.p + palm, hp.p + palm + push, palmHalf, tr);
            if (!tr.startsolid)
                hp.p += push * tr.fraction;
            if (narrow)
                break;
        }
    }
    hp.n = hand.n;
    std::copy(hand.at, hand.at + hand.n, hp.at);
    // Then collide and slide to the controller: up to three planes.
    const Vector start = hp.p;
    Vector pos = open ? target : start;
    Vector want = target;
    Vector onSurface = pos;   // pos without the bit off the last surface
    bool planes = false, inside = false;
    for (int i = 0; i < 3; ++i)
    {
        if ((want - pos).LengthSqr() < 0.0001f)
            break;
        // Out of time: the slide goes on next frame, from where the hand is.
        if (quick && i > 0 && SearchLate())
        {
            if ((pos - target).Length() > (start - target).Length() - kLateGain)
                pos = start;
            break;
        }
        CGameTrace tr;
        bool hit = sweep(pos, want, tr);
        if (tr.startsolid && planes)
        {
            // The bit off that surface went into the next one: along between them.
            pos = onSurface;
            hit = sweep(pos, want, tr);
            if (tr.startsolid)
                break;
        }
        if (tr.startsolid)
        {
            // The palm inside something (a prop that came back, a mover): out again on the arm's side if it is only just
            // in, else it waits there a moment. Then, or when nothing is at the controller: let go (user 2026-12-27: it
            // jumped to the controller at once, again and again, sliding along characters and props).
            inside = true;
            CGameTrace out;
            if (i == 0 && box(chest, pos + palm, palmHalf, out) && !out.startsolid && (out.endpos - palm - pos).Length() < kProxyShallowM * scale)
            {
                pos = onSurface = out.endpos - palm;
                want = target;
                blocked = planes = true;
                hp.insideSince = 0;
                note(out);
                Vector rest = want - pos;
                if (const float in = rest.Dot(normal); in < 0.f)
                    rest -= normal * in;
                want = pos + rest;
                continue;
            }
            const DWORD ms = std::max<DWORD>(GetTickCount(), 1u);
            if (!hp.insideSince)
                hp.insideSince = ms;
            CGameTrace there;
            if (ms - hp.insideSince > kProxyInsideMs || !box(target + palm, target + palm, palmHalf, there))
            {
                pos = target;
                blocked = false;
            }
            break;
        }
        pos += (want - pos) * tr.fraction;
        if (!hit)
            break;
        blocked = true;
        note(tr);
        onSurface = pos;
        pos += normal * 0.05f;
        Vector rest = want - pos;
        rest -= normal * rest.Dot(normal);
        planes = true;
        want = pos + rest;
    }
    if (!inside)
        hp.insideSince = 0;
    // The arm (user 2026-12-04: the hand went round a railing, which an arm
    // through it cannot): a step that puts the shoulder-to-hand line through
    // something is not taken, the hand stays. Also when the arm already
    // crosses something (it got past: a fast move, the shoulder moved): the
    // hand stays where it is until the arm to the controller's hand is clear
    // again (pull back), at most kArmGiveUpMs (a door closed on the arm, the
    // body walked round).
    const DWORD nowMs = GetTickCount();
    bool startArm = !quick && ArmBlocked(chest, start + palm, palmHalf);
    bool armHold = false;
    if ((pos - start).LengthSqr() > 0.0001f && ArmBlocked(chest, pos + palm, palmHalf))
    {
        if (quick)   // of no use before
            startArm = ArmBlocked(chest, start + palm, palmHalf);
        if (!startArm)
        {
            // Half the step, else none.
            const Vector half1 = start + (pos - start) * 0.5f;
            CGameTrace tr;
            pos = (!sweep(start, half1, tr) && !ArmBlocked(chest, half1 + palm, palmHalf)) ? half1 : start;
            armHold = true;
        }
        else if (!hp.armSince || nowMs - hp.armSince < kArmGiveUpMs || (target - start).Length() < kArmGiveUpM * scale)
        {
            pos = start;
            armHold = true;
        }
    }
    if (!armHold || !startArm)
        hp.armSince = (armHold && startArm) ? hp.armSince : 0;
    if (armHold && startArm && !hp.armSince)
        hp.armSince = nowMs ? nowMs : 1;
    if (armHold)
    {
        blocked = true;
        ++m_ArmHolds;
        static DWORD s_logMs;
        if (GetTickCount() - s_logMs > 2000)
        {
            s_logMs = GetTickCount();
            Game::logMsg("Arm holds a hand: the shoulder-to-hand line would cross something (hand %.1f units short)",
                (target - pos).Length());
        }
    }
    hp.p = pos;
    return blocked || (pos - target).LengthSqr() > 0.25f;
}

bool VR::StepHandAtHeldProp(const Vector& target, const HandShape& hand, const Vector& chest, float scale, Vector& normal, HandProxy& hp)
{
    if (!m_HandTraceHeldProp || !hp.valid || hp.n != hand.n || hand.n < 1)
        return StepHandProxy(target, hand, chest, scale, normal, hp);
    Vector was[HandShape::kMax];
    for (int i = 0; i < hp.n; ++i)
        was[i] = hp.p + hp.at[i];
    if (HeldPropSwept(was, was, hand.half, hp.n))
        MoveWithHeldProp(hp.p, nullptr);
    const Vector rest = hp.p;
    const bool blocked = StepHandProxy(target, hand, chest, scale, normal, hp);
    // A small prop moves a hair, a finger is in it, and the hand jumps to its other side and back the next frame (a mug,
    // 2 u to and fro): it stays, unless that brings it nearer to the controller or the prop is well into it.
    constexpr float kJump = 0.3f, kGain = 0.25f, kInto = 0.5f;
    if (hp.throughSince || !HeldPropTouched() || (hp.p - rest).Length() < kJump
        || (hp.p - target).Length() < (rest - target).Length() - kGain)
        return blocked;
    for (int i = 0; i < hand.n; ++i)
        was[i] = rest + hand.at[i];
    if (HeldPropIn(was, hand.half, hand.n, kInto))
        return blocked;
    hp.p = rest;
    return true;
}

void VR::BuildGunSweepShape(const Vector& muzzleRel, const Vector& drawnCtrl, bool lowered, const Vector& lowerAxis,
    float lowerDeg, WeaponSweepShape& out) const
{
    out = WeaponSweepShape{};
    std::string key;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        key = m_VmClass.numpadKey;
    }
    const GunCapsule* caps = nullptr;
    int count = 0;
    for (const GunShapeDef& d : kGunShapes)
        if (key == d.key)
        {
            caps = d.caps;
            count = d.n;
        }
    Vector vo{}, vf{}, vr{}, vu{};
    const float s = ViewmodelVisualScale();
    if (caps && GunFrameNow(vo, vf, vr, vu))
    {
        auto rel = [&](const float* m) {
            Vector w = vo + (vf * m[0] - vr * m[1] + vu * m[2]) * s;
            Vector r = w - drawnCtrl;
            return lowered ? VectorRotate(r, lowerAxis, -lowerDeg) : r;
        };
        out.n = std::min(count, WeaponSweepShape::kMax);
        for (int i = 0; i < out.n; ++i)
        {
            out.a[i] = rel(caps[i].a);
            out.b[i] = rel(caps[i].b);
            out.half[i] = caps[i].r * s + kShapeMarginHu;
        }
        out.fromModel = true;
        static std::string s_logged;
        if (s_logged != key)
        {
            s_logged = key;
            // Sanity: the spine's front end should sit just behind the muzzle.
            Game::logMsg("Gun shape %s: %d parts from the model (scale %.2f), spine front %.1fHU from the muzzle",
                key.c_str(), out.n, s, (out.b[0] - muzzleRel).Length());
        }
        return;
    }
    Vector d = muzzleRel;
    VectorNormalize(d);
    out.n = 1;
    out.a[0] = Vector{};
    out.b[0] = muzzleRel + d * kMuzzleMargin;
    out.half[0] = kBarrelHalf;
}

// In a part mask (WeaponPartsNear): the palm's own box, the arm (SolidPoseStep).
static constexpr unsigned kPalmBit = 1u << 31, kArmBit = 1u << 30;
// Neighbours, four at a time, the palm with the last of them (the crowbar's hand): PartsTest::Grouped, SolidPoseStep.
static constexpr int kFewGroups = 3;
static constexpr unsigned kPartGroups[] = { 0xfu, 0xf0u, 0xf00u, 0xff000u | kPalmBit };

void VR::StartSearchClock(float share, int least)
{
    m_SearchLate = false;
    m_SearchFrom = m_WallTraceCount;
    m_SearchLeast = least;
    m_SearchEnd = 0;
    LARGE_INTEGER f{}, now{};
    if (!(bmvr::g_CollisionSearchMs > 0.f) || !QueryPerformanceFrequency(&f) || !QueryPerformanceCounter(&now))
        return;
    m_SearchEnd = now.QuadPart + static_cast<LONGLONG>(bmvr::g_CollisionSearchMs * share * 0.001 * f.QuadPart);
}

bool VR::SearchLate()
{
    if (m_SearchLate || !m_SearchEnd || m_WallTraceCount - m_SearchFrom < m_SearchLeast)
        return m_SearchLate;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (now.QuadPart < m_SearchEnd)
        return false;
    ++m_SearchLateCount;
    return m_SearchLate = true;
}

int VR::WeaponShapeHit(const WeaponSweepShape& s, const Vector& hand, const Vector& axis, float deg,
    float* depth, Vector* normal, CollisionDebug* dbg, int dbgKind, unsigned mask, unsigned* first) const
{
    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    HandWallFilter filter(this, player, vm, CarriedPropClientEntity());
    const bool turn = deg != 0.f && axis.LengthSqr() > 0.5f;
    auto at = [&](const Vector& r) { return hand + (turn ? VectorRotate(r, axis, deg) : r); };
    auto trace = [&](const Vector& from, const Vector& to, const Vector& mins, const Vector& maxs, CGameTrace& tr) {
        Ray_t ray;
        ray.Init(from, to, mins, maxs);
        tr = CGameTrace{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kGunWallMask, &filter, &tr);
        ++m_WallTraceCount;
    };
    bool handSolid = false;
    if (mask & kPalmBit)
    {
        CGameTrace tr;
        const float hs = kHandSolidHalf * CollisionScale();
        const Vector h(hs, hs, hs);
        const Vector palm = at(s.palm);
        trace(palm, palm, h * -1.f, h, tr);
        handSolid = tr.startsolid;
        if (handSolid && first)
            *first = kPalmBit;
        if (handSolid && !dbg)
            return 2;
    }
    const float scaleHalf = CollisionScale();
    Vector pa[WeaponSweepShape::kMax], pb[WeaponSweepShape::kMax];
    Vector lo(1e9f, 1e9f, 1e9f), hi(-1e9f, -1e9f, -1e9f);
    int tested = 0;
    for (int i = 0; i < s.n; ++i)
    {
        if (!(mask >> i & 1u))
            continue;
        ++tested;
        pa[i] = at(s.a[i]);
        pb[i] = at(s.b[i]);
        for (const Vector& p : { pa[i], pb[i] })
            for (int k = 0; k < 3; ++k)
            {
                lo[k] = std::min(lo[k], p[k] - (s.half[i] * scaleHalf));
                hi[k] = std::max(hi[k], p[k] + (s.half[i] * scaleHalf));
            }
    }
    // Broadphase: the whole weapon's box touches nothing -> clear (one trace).
    if (!tested)
        return handSolid ? 2 : 0;
    bool nothing = false;
    if (tested > 4 && !first)   // first: only parts known to be near something
    {
        const Vector c = (lo + hi) * 0.5f;
        CGameTrace tr;
        trace(c, c, lo - c, hi - c, tr);
        nothing = !tr.startsolid && !tr.allsolid;
        if (nothing && !dbg)
            return 0;
    }
    auto touchesAtAll = [&]() {
        Vector l(1e9f, 1e9f, 1e9f), g(-1e9f, -1e9f, -1e9f);
        for (int i = 0; i < s.n; ++i)
            for (const Vector& p : { at(s.a[i]), at(s.b[i]) })
                for (int k = 0; k < 3; ++k)
                {
                    l[k] = std::min(l[k], p[k] - s.half[i] * scaleHalf);
                    g[k] = std::max(g[k], p[k] + s.half[i] * scaleHalf);
                }
        const Vector c = (l + g) * 0.5f;
        CGameTrace tr;
        trace(c, c, l - c, g - c, tr);
        return tr.startsolid || tr.allsolid;
    };
    int result = 0;
    float best = -1.f;
    for (int i = 0; i < s.n; ++i)
    {
        if (!(mask >> i & 1u))
            continue;
        // From the end nearer the hand outward; a point part from the hand.
        Vector from = pa[i], to = pb[i];
        if ((to - from).LengthSqr() < 0.01f)
            from = hand;
        else if ((pb[i] - hand).LengthSqr() < (pa[i] - hand).LengthSqr())
            std::swap(from, to);
        const Vector h((s.half[i] * scaleHalf), (s.half[i] * scaleHalf), (s.half[i] * scaleHalf));
        CGameTrace tr{};
        tr.fraction = 1.f;
        if (!nothing)
            trace(from, to, h * -1.f, h, tr);
        const float len = (to - from).Length();
        const bool hit = tr.startsolid || tr.fraction < 1.f;
        if (dbg && dbg->count < CollisionDebug::kMaxSweeps)
        {
            CollisionDebug::Sweep& sw = dbg->sweeps[dbg->count++];
            sw.s = from;
            sw.e = to;
            sw.half = (s.half[i] * scaleHalf);
            sw.kind = dbgKind >= 0 ? dbgKind
                : tr.startsolid ? CollisionDebug::StartSolid : hit ? CollisionDebug::Hit : CollisionDebug::Clear;
            sw.hitPos = tr.endpos;
            sw.hitNormal = tr.plane.normal;
        }
        if (!hit)
            continue;
        result = 1;
        // A part that starts inside a surface reports no normal. Probe it from
        // above its lower end: a floor / table top answers with an up-facing
        // normal, so the "resting on it" lift can take over (else the gun
        // stays in the table). Walls keep no normal -> lowering, as before.
        Vector n = tr.plane.normal;
        if (tr.startsolid && (normal || dbg))
        {
            n = Vector{};
            const Vector low = from.z < to.z ? from : to;
            const Vector top = low + Vector(0.f, 0.f, 2.f * (s.half[i] * scaleHalf) + 4.f);
            CGameTrace up;
            trace(top, low, h * -1.f, h, up);
            if (!up.startsolid && up.fraction < 1.f)
                n = up.plane.normal;
            if (dbg && dbg->count > 0)
                dbg->sweeps[dbg->count - 1].hitNormal = n;
        }
        const float dep = tr.startsolid ? len + (s.half[i] * scaleHalf) : (1.f - tr.fraction) * len;
        if (dep > best)
        {
            best = dep;
            if (depth)
                *depth = dep;
            if (normal)
                *normal = n;
        }
        if (first)
        {
            // Within a trace's gap of a surface is a hit for a part, but the box around the whole weapon, which decides
            // the search without `first`, does not touch it yet: clear.
            if (!tr.startsolid && !touchesAtAll())
                return 0;
            *first = 1u << i;
        }
        if (!dbg && !depth && !normal)
            break;
    }
    return handSolid ? 2 : result;
}

namespace
{
    // A weapon's shape at p, turned the short way from rawDir to d.
    struct WeaponPlace
    {
        Vector p, axis{};
        float deg = 0.f;
        WeaponPlace(const Vector& rawDir, const Vector& at, const Vector& d) : p(at)
        {
            Vector ax = CrossProduct(rawDir, d);
            const float a = acosf(std::clamp(rawDir.Dot(d), -1.f, 1.f)) * 57.29578f;
            if (VectorNormalize(ax) > 0.001f && a > 0.01f)
            {
                axis = ax;
                deg = a;
            }
        }
        Vector operator()(const Vector& r) const { return p + (deg != 0.f ? VectorRotate(r, axis, deg) : r); }
    };
}

void VR::SolidPoseWithHeldProp(const Vector& rawDir, const WeaponSweepShape& s)
{
    if (!m_HandTraceHeldProp || !m_SolidPoseValid)
        return;
    const WeaponPlace at(rawDir, m_SolidPoseP, m_SolidPoseD);
    Vector a[WeaponSweepShape::kMax], b[WeaponSweepShape::kMax];
    float half[WeaponSweepShape::kMax];
    const int n = std::min(s.n, WeaponSweepShape::kMax);
    for (int i = 0; i < n; ++i)
    {
        a[i] = at(s.a[i]);
        b[i] = at(s.b[i]);
        half[i] = s.half[i] * CollisionScale();
    }
    if (HeldPropSwept(a, b, half, n))
        m_SolidPoseN = MoveWithHeldProp(m_SolidPoseP, &m_SolidPoseD);
}

unsigned VR::WeaponPartsNear(const WeaponSweepShape& s, const Vector& rawDir, const Vector& p0, const Vector& d0,
    const Vector& p1, const Vector& d1, float margin, unsigned among, PartsTest test) const
{
    HandWallFilter filter(this, m_Game->GetLocalPlayerEntity(), m_Game->GetViewModelEntity(), CarriedPropClientEntity());
    auto touches = [&](const Vector& lo, const Vector& hi) {
        const Vector c = (lo + hi) * 0.5f;
        Ray_t ray;
        ray.Init(c, c, lo - c, hi - c);
        CGameTrace tr{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kGunWallMask, &filter, &tr);
        ++m_WallTraceCount;
        return tr.startsolid || tr.allsolid;
    };
    const WeaponPlace at0(rawDir, p0, d0), at1(rawDir, p1, d1);
    const float k = CollisionScale();
    const int n = std::min(s.n, WeaponSweepShape::kMax);
    Vector lo[WeaponSweepShape::kMax], hi[WeaponSweepShape::kMax];
    Vector allLo(1e9f, 1e9f, 1e9f), allHi(-1e9f, -1e9f, -1e9f);
    for (int i = 0; i < n; ++i)
    {
        if (!(among >> i & 1u))
            continue;
        const Vector pts[4] = { at0(s.a[i]), at0(s.b[i]), at1(s.a[i]), at1(s.b[i]) };
        const float r = s.half[i] * k + margin;
        for (int c = 0; c < 3; ++c)
        {
            lo[i][c] = std::min({ pts[0][c], pts[1][c], pts[2][c], pts[3][c] }) - r;
            hi[i][c] = std::max({ pts[0][c], pts[1][c], pts[2][c], pts[3][c] }) + r;
            allLo[c] = std::min(allLo[c], lo[i][c]);
            allHi[c] = std::max(allHi[c], hi[i][c]);
        }
    }
    if (n < 1)
        return kPalmBit;
    if (allLo.x > allHi.x && !(among & kPalmBit))
        return 0;
    Vector palmLo, palmHi;
    if (among & kPalmBit)
    {
        const Vector p[2] = { at0(s.palm), at1(s.palm) };
        const float r = kHandSolidHalf * k + margin;
        for (int c = 0; c < 3; ++c)
        {
            palmLo[c] = std::min(p[0][c], p[1][c]) - r;
            palmHi[c] = std::max(p[0][c], p[1][c]) + r;
            allLo[c] = std::min(allLo[c], palmLo[c]);
            allHi[c] = std::max(allHi[c], palmHi[c]);
        }
    }
    if (!touches(allLo, allHi))
        return 0;
    if (test == PartsTest::Whole)
        return among;
    if (test == PartsTest::Grouped)
    {
        unsigned found = 0;
        int groups = 0;
        for (const unsigned group : kPartGroups)
        {
            const unsigned bits = among & group;
            Vector gLo(1e9f, 1e9f, 1e9f), gHi(-1e9f, -1e9f, -1e9f);
            auto add = [&](const Vector& l, const Vector& h) {
                for (int c = 0; c < 3; ++c)
                {
                    gLo[c] = std::min(gLo[c], l[c]);
                    gHi[c] = std::max(gHi[c], h[c]);
                }
            };
            for (int i = 0; i < n; ++i)
                if (bits >> i & 1u)
                    add(lo[i], hi[i]);
            if (bits & kPalmBit)
                add(palmLo, palmHi);
            if (gLo.x <= gHi.x && touches(gLo, gHi))
            {
                found |= bits;
                ++groups;
            }
        }
        // Most of the weapon along a wall: each part by itself would cost more than it saves.
        if (groups > kFewGroups)
            return found;
        among = found;
    }
    unsigned mask = (among & kPalmBit) && touches(palmLo, palmHi) ? kPalmBit : 0u;
    for (int i = 0; i < n; ++i)
        if ((among >> i & 1u) && touches(lo[i], hi[i]))
            mask |= 1u << i;
    return mask;
}

bool VR::WeaponContactNormal(const WeaponSweepShape& s, const Vector& rawDir, const Vector& p0, const Vector& d0,
    const Vector& p1, const Vector& d1, unsigned mask, Vector& normal) const
{
    HandWallFilter filter(this, m_Game->GetLocalPlayerEntity(), m_Game->GetViewModelEntity(), CarriedPropClientEntity());
    const WeaponPlace at0(rawDir, p0, d0), at1(rawDir, p1, d1);
    float best = 0.05f;
    bool found = false;
    for (int i = 0; i < std::min(s.n, WeaponSweepShape::kMax); ++i)
    {
        if (!(mask >> i & 1u))
            continue;
        const float half = s.half[i] * CollisionScale();
        const Vector h(half, half, half);
        auto trace = [&](const Vector& from, const Vector& to, CGameTrace& tr) {
            Ray_t ray;
            ray.Init(from, to, h * -1.f, h);
            tr = CGameTrace{};
            tr.fraction = 1.f;
            TraceRayProps(ray, kGunWallMask, &filter, &tr);
            ++m_WallTraceCount;
            return tr.startsolid || tr.fraction < 1.f;
        };
        // Where along the part it is in the surface: from both ends, the middle.
        const Vector a1 = at1(s.a[i]), b1 = at1(s.b[i]);
        CGameTrace tr;
        if (!trace(a1, b1, tr))
            continue;
        // Only just touching, one of the two runs can miss: the other stopped short of the surface, and a box there meets
        // the wrong face of it (a bar pushed sideways against a pole: the pole's front). Half a box further on it is past the edge.
        const float past = (half + 0.1f) / std::max((b1 - a1).Length(), 0.1f);
        const float t0 = tr.startsolid ? 0.f : tr.fraction;
        const float t1 = trace(b1, a1, tr) ? (tr.startsolid ? 1.f : 1.f - tr.fraction) : t0 + 2.f * past;
        const Vector a0 = at0(s.a[i]), b0 = at0(s.b[i]);
        // The middle of it, else just inside either edge.
        for (float t : { 0.5f * (t0 + std::max(t0, t1)), t0 + past, t1 - past })
        {
            t = std::clamp(t, 0.f, 1.f);
            const Vector from = a0 + (b0 - a0) * t;
            Vector move = a1 + (b1 - a1) * t - from;
            const float len = VectorNormalize(move);
            if (!(len > 1e-4f) || !trace(from, from + move * (len + 0.5f), tr) || tr.startsolid)
                continue;
            const float facing = -tr.plane.normal.Dot(move);
            if (facing > best)
            {
                best = facing;
                normal = tr.plane.normal;
                found = true;
            }
            break;
        }
    }
    return found;
}

bool VR::SolidPoseStep(const Vector& rawDir, const WeaponSweepShape& shape, const Vector& targetP,
    const Vector& targetD, const Vector& chest, float scale, Vector& outP, Vector& outD, Vector& normal)
{
    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    HandWallFilter filter(this, player, vm, CarriedPropClientEntity());
    // 0 clear, 1 hit (normal), 2 in solid. The shape turned from rawDir to d.
    // With armCheck: a pose whose arm (chest to palm) crosses something counts
    // as hit too (the crowbar has no hand proxy; user 2026-12-04: arms go
    // round railings).
    bool armCheck = false;
    // Only the parts with something solid near this frame's move are tested
    // (set below; until then all).
    unsigned mask = ~0u;
    bool armNear = true;   // something solid where the arm can be this frame
    const float palmHalf = kHandSolidHalf * CollisionScale();
    const bool crowbar = shape.hookMask != 0;
    // The crowbar only (guns meet little): the same poses found with fewer traces and within a time limit.
    // What was near the pose the frame starts from is looked up once and holds for every pose close to that; the part
    // that hit last is asked first; and a contact is narrowed down with the parts that hit (march below).
    const bool quick = crowbar;
    m_SearchLate = false;
    struct NearPose
    {
        bool known = false;
        unsigned parts = ~0u;     // with something within kNearRoom
        unsigned close = ~0u;     // within kCloseRoom
        Vector p{}, ax[3]{};
    } home;
    unsigned stretch = ~0u;   // the parts near the stretch march is on
    Vector span{};            // the shape's furthest points along each axis
    if (quick)
        for (int i = 0; i < shape.n; ++i)
            for (int c = 0; c < 3; ++c)
                span[c] = std::max({ span[c], fabsf(shape.a[i][c]), fabsf(shape.b[i][c]), fabsf(shape.palm[c]) });
    auto axesAt = [&](const Vector& d, Vector* ax) {
        const WeaponPlace turn(rawDir, Vector{}, d);
        for (int c = 0; c < 3; ++c)
        {
            Vector e{};
            e[c] = 1.f;
            ax[c] = turn(e);
        }
    };
    // The furthest any point of the shape is from where it is at home, along an axis (at most).
    auto fromHome = [&](const Vector& p, const Vector& d) {
        if (!home.known)
            return 1e9f;
        float most = 0.f;
        Vector ax[3];
        axesAt(d, ax);
        for (int c = 0; c < 3; ++c)
        {
            float way = fabsf(p[c] - home.p[c]);
            for (int e = 0; e < 3; ++e)
                way += fabsf(ax[e][c] - home.ax[e][c]) * span[e];
            most = std::max(most, way);
        }
        return most;
    };
    auto atHome = [&](const Vector& p, const Vector& d) { return fromHome(p, d) <= kNearRoom - kTraceGap; };
    auto partsAt = [&](const Vector& p, const Vector& d) {
        const float way = fromHome(p, d);
        return mask & (way <= kCloseRoom - kTraceGap ? home.close : way <= kNearRoom - kTraceGap ? home.parts : stretch);
    };
    unsigned leaky = 0;       // groups whose box met something while none of its parts did: not worth asking again this frame
    // None of these neighbours meets anything there: one box around them says so.
    auto groupClear = [&](unsigned bits, const Vector& p, const Vector& d) {
        return (bits & (bits - 1)) != 0 && !(leaky & bits)
            && !WeaponPartsNear(shape, rawDir, p, d, p, d, kTraceGap, bits, PartsTest::Whole);
    };
    const unsigned allParts = ((1u << shape.n) - 1u) | kPalmBit;
    // Does one of these parts (kPalmBit, kArmBit too) hit there? Which one.
    auto anyHit = [&](const Vector& hand, const Vector& d, unsigned parts, unsigned& who) -> int {
        const WeaponPlace at(rawDir, hand, d);
        who = 0;
        for (const unsigned some : { parts & m_SolidPoseHitPart, parts & ~m_SolidPoseHitPart })
        {
            for (const unsigned group : kPartGroups)
            {
                const unsigned bar = some & group & allParts;
                if (!bar || groupClear(bar, hand, d))
                    continue;
                if (const int r = WeaponShapeHit(shape, hand, at.axis, at.deg, nullptr, nullptr, nullptr, -1, bar, &who))
                {
                    m_SolidPoseHitPart = who;
                    return r;
                }
                if (bar & (bar - 1))
                    leaky |= bar;
            }
            if ((some & kArmBit) && armCheck && armNear && ArmBlocked(chest, hand + shape.palm, palmHalf))
            {
                ++m_ArmHolds;
                m_SolidPoseHitPart = who = kArmBit;
                return 1;
            }
        }
        return 0;
    };
    auto poseHit = [&](const Vector& hand, const Vector& d, Vector* n) -> int {
        unsigned who = 0;
        if (quick && home.known && !n)
            return anyHit(hand, d, partsAt(hand, d) | kArmBit, who);
        Vector axis = CrossProduct(rawDir, d);
        const float deg = acosf(std::clamp(rawDir.Dot(d), -1.f, 1.f)) * 57.29578f;
        const bool turn = VectorNormalize(axis) > 0.001f && deg > 0.01f;
        const int r = WeaponShapeHit(shape, hand, axis, turn ? deg : 0.f, nullptr, n, nullptr, -1, mask);
        if (r == 0 && armCheck && armNear && ArmBlocked(chest, hand + shape.palm, palmHalf))
        {
            ++m_ArmHolds;
            return 1;
        }
        return r;
    };
    auto lerpDir = [&](const Vector& from, const Vector& to, float t) {
        Vector ax = CrossProduct(from, to);
        const float deg = acosf(std::clamp(from.Dot(to), -1.f, 1.f)) * 57.29578f;
        if (VectorNormalize(ax) < 0.001f)
            return t < 0.5f ? from : to;
        Vector d = VectorRotate(from, ax, deg * t);
        VectorNormalize(d);
        return d;
    };
    // Start over: first frame, teleport distance, or far off while the
    // wanted pose is clear and the hand is reachable from the chest.
    const float off = (m_SolidPoseP - targetP).Length();
    bool restart = !m_SolidPoseValid || off > kProxyTeleportM * scale;
    auto handInTheOpen = [&](bool weaponToo) {
        if (weaponToo && poseHit(targetP, targetD, nullptr) != 0)
            return false;
        Ray_t ray;
        ray.Init(chest, targetP, Vector(-kHandHalf, -kHandHalf, -kHandHalf), Vector(kHandHalf, kHandHalf, kHandHalf));
        CGameTrace tr{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kGunWallMask, &filter, &tr);
        return !tr.startsolid && !(tr.fraction < 1.f);
    };
    const bool wasHeld = m_SolidPoseHeld, wasHooked = m_SolidPoseHooked;
    m_SolidPoseHeld = m_SolidPoseHooked = m_SolidPoseLetGo = false;
    if (!wasHeld)
        m_SolidPoseBehindN = m_SolidPoseBesideN = Vector{};
    if (restart)
        m_SolidPoseCaughtMs = 0;
    else if (crowbar)
    {
        // Caught (kCaughtPullM). The clock only runs while the bar stays put (not with a crate that comes along).
        const DWORD nowMs = GetTickCount();
        if (!wasHeld || off < kCaughtSlackM * scale)
            m_SolidPoseCaughtMs = 0;
        else if (!m_SolidPoseCaughtMs || (m_SolidPoseP - m_SolidPoseCaughtP).Length() > kCaughtMovedM * scale)
        {
            m_SolidPoseCaughtMs = std::max<DWORD>(nowMs, 1u);
            m_SolidPoseCaughtP = m_SolidPoseP;
        }
        const float reach = (m_SolidPoseP + shape.palm - chest).Length();
        m_SolidPoseCaughtReach = wasHeld ? std::min(m_SolidPoseCaughtReach, reach) : reach;
        const char* why = nullptr;
        if (wasHeld && off > kCaughtPullM * scale)
            why = "pulled too far";
        else if (wasHeld && reach > std::max(kCaughtReachM * scale, m_SolidPoseCaughtReach + kCaughtWalkM * scale))
            why = "walked away from it";
        else if (m_SolidPoseCaughtMs && nowMs - m_SolidPoseCaughtMs > kCaughtMs)
        {
            if (handInTheOpen(!wasHooked))
                why = "caught too long";
            else
                m_SolidPoseCaughtMs = std::max<DWORD>(nowMs, 1u);
        }
        if (why)
        {
            restart = m_SolidPoseLetGo = true;
            m_SolidPoseCaughtMs = 0;
            static DWORD s_logMs;
            if (nowMs - s_logMs > 2000)
            {
                s_logMs = nowMs;
                Game::logMsg("Crowbar lets go of what it was caught on, back to the hand: %s (%.0f cm off)", why, off / scale * 100.f);
            }
        }
    }
    // Not while the arm holds the pose or crosses something from it (user
    // 2026-12-04 snapshots: the crowbar jumped through the railing as soon as
    // the controller was in plain view of the body).
    else if (off > kProxyResetM * scale && !m_SolidPoseArmSince && !ArmBlocked(chest, m_SolidPoseP + shape.palm, palmHalf))
        restart = handInTheOpen(true);
    if (!restart && PastHeldProp(off / scale, m_SolidPosePastMs, [&] {
            if (poseHit(targetP, targetD, nullptr) != 0)
                return false;
            m_HandTraceHeldProp = false;
            const bool open = handInTheOpen(false);
            m_HandTraceHeldProp = true;
            return open;
        }))
    {
        restart = true;
        m_SolidPoseLetGo = crowbar;
        m_SolidPosePastMs = 0;
    }
    // Resting on a prop the hand can push (a claw pull the prop did not
    // follow, the hand gone on), or a crowbar that lets go: no jump to the
    // controller, the pose glides there through the prop over a few frames.
    const bool onProp = m_SolidPosePropMs && GetTickCount() - m_SolidPosePropMs < kPropGlideMs;
    if (restart && m_SolidPoseValid && (onProp || crowbar || m_SolidPoseGlide)
        && (m_SolidPoseP - targetP).Length() < 2.f * kProxyTeleportM * scale)
    {
        restart = false;
        if (m_SolidPoseGlide != 2)
            m_SolidPoseGlideMs = GetTickCount();
        m_SolidPoseGlide = 2;
    }
    if (restart)
    {
        m_SolidPoseP = targetP;
        m_SolidPoseD = targetD;
        m_SolidPoseN = Vector{};
        m_SolidPoseValid = true;
        m_SolidPoseGlide = 0;
    }
    if (m_SolidPoseGlide == 2)
    {
        const float len = (targetP - m_SolidPoseP).Length();
        const bool done = len < kGlideEnd || GetTickCount() - m_SolidPoseGlideMs > kGlideMaxMs;
        outP = done ? targetP : m_SolidPoseP + (targetP - m_SolidPoseP) * kGlideFrac;
        outD = done ? targetD : lerpDir(m_SolidPoseD, targetD, kGlideFrac);
        if (done)
            m_SolidPoseGlide = 0;
        normal = Vector{};
        m_SolidPoseN = Vector{};
        m_SolidPoseArmSince = 0;
        m_SolidPoseP = outP;
        m_SolidPoseD = outD;
        return false;
    }
    if (quick)
        StartSearchClock(1.f, kSearchLeast);
    const Vector prevP = m_SolidPoseP, prevD = m_SolidPoseD;
    Vector p0 = m_SolidPoseP;
    const Vector d0 = m_SolidPoseD;
    // The arm: always checked. Already crossing something (it got past: a fast
    // move, the shoulder moved; user 2026-12-04 snapshots: arm red, crowbar
    // free): the pose stays until the controller's arm is clear again (pull
    // back), at most kArmGiveUpMs (a door, walking round).
    {
        const DWORD nowMs = GetTickCount();
        const bool startArm = ArmBlocked(chest, p0 + shape.palm, palmHalf);
        // The way out has to keep the arm clear too, not only its end (the
        // controller in plain view of the body behind the railing): the
        // first step toward the controller, a hand's width.
        bool targetArm = startArm;
        if (startArm)
        {
            const float dist = (targetP - p0).Length();
            const Vector first = dist > 2.f ? p0 + (targetP - p0) * (2.f / dist) : targetP;
            targetArm = ArmBlocked(chest, first + shape.palm, palmHalf)
                || ArmBlocked(chest, targetP + shape.palm, palmHalf);
        }
        if (startArm && targetArm && (!m_SolidPoseArmSince || nowMs - m_SolidPoseArmSince < kArmGiveUpMs
            || (targetP - p0).Length() < kArmGiveUpM * scale))
        {
            if (!m_SolidPoseArmSince)
                m_SolidPoseArmSince = nowMs ? nowMs : 1;
            ++m_ArmHolds;
            outP = p0;
            outD = d0;
            normal = Vector{};
            m_SolidPoseP = outP;
            m_SolidPoseD = outD;
            m_SolidPoseHeld = true;
            return true;
        }
        if (!startArm || !targetArm)
            m_SolidPoseArmSince = 0;
        // Arm clear at the start: steps that would cross something are hits.
        // Leaving a hold: the steps after the first one too. Given up (held
        // too long): no arm check, the pose follows (still solid itself).
        armCheck = !startArm || !targetArm;
    }
    outP = targetP;
    outD = targetD;
    bool held = false;
    // Room for the arc a turned part makes and for sliding aside.
    auto roomFor = [&](const Vector& from, const Vector& fromD) {
        const float turn = acosf(std::clamp(fromD.Dot(targetD), -1.f, 1.f));
        return 0.75f + 0.5f * (targetP - from).Length() + 25.f * (1.f - cosf(0.5f * turn));
    };
    auto partsNear = [&](const Vector& from, const Vector& fromD) {
        const float margin = roomFor(from, fromD);
        if (armCheck)
        {
            const Vector pts[3] = { chest, from + shape.palm, targetP + shape.palm };
            const float r = kArmHalf * CollisionScale() + margin;
            Vector lo, hi;
            for (int c = 0; c < 3; ++c)
            {
                lo[c] = std::min({ pts[0][c], pts[1][c], pts[2][c] }) - r;
                hi[c] = std::max({ pts[0][c], pts[1][c], pts[2][c] }) + r;
            }
            ArmWallFilter armFilter(this, player, vm, CarriedPropClientEntity());
            const Vector mid = (lo + hi) * 0.5f;
            Ray_t ray;
            ray.Init(mid, mid, lo - mid, hi - mid);
            CGameTrace tr{};
            tr.fraction = 1.f;
            m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &armFilter, &tr);
            ++m_WallTraceCount;
            armNear = tr.startsolid || tr.allsolid;
        }
        return WeaponPartsNear(shape, rawDir, from, fromD, targetP, targetD, margin, ~0u,
            quick ? PartsTest::Whole : PartsTest::Each);
    };
    auto lookAround = [&](const Vector& p, const Vector& d) {
        if (!quick || !mask || atHome(p, d))
            return;
        home.known = true;
        home.p = p;
        axesAt(d, home.ax);
        home.parts = home.close = WeaponPartsNear(shape, rawDir, p, d, p, d, kNearRoom, ~0u, PartsTest::Grouped);
        // All along a wall: most tests are right beside it, worth a closer look at each part once.
        if ((home.parts & allParts) == allParts)
            home.close = WeaponPartsNear(shape, rawDir, p, d, p, d, kCloseRoom, ~0u);
    };
    mask = partsNear(p0, d0);
    lookAround(p0, d0);
    bool start = poseHit(p0, d0, nullptr) == 0;
    const bool startMoved = !start;
    if (!start)
    {
        mask = ~0u;
        armNear = true;
        // Last frame's pose slid into the surface it rests on (the crowbar's
        // shape comes from the animated bones: idle sway alone did it, and the
        // bar then followed the controller through the wall until all of it
        // was clear again; user 2026-12-04 snapshots). Back out along the
        // contact normal, or pull the weapon back along itself, before letting
        // go (a mover / door closing on it).
        // A door the other hand swings into the weapon pushes it off its face.
        Vector doorN{};
        const bool door = HeldDoorFaceToward(p0 + shape.palm, doorN);
        for (float k : { 0.25f, 0.5f, 1.f, 2.f, 4.f })
        {
            if (door && poseHit(p0 + doorN * k, d0, nullptr) == 0)
            {
                p0 = p0 + doorN * k;
                start = true;
                break;
            }
            // Off a prop the claw pulls first, and off that and what the bar
            // rests on together: by the floor's or the prop's top alone the claw
            // went up over it (2026-12-22, headless).
            const bool hasN = m_SolidPoseN.LengthSqr() > 0.25f;
            const Vector& hookN = m_SolidPoseHookN.LengthSqr() > 0.25f ? m_SolidPoseHookN : m_SolidPoseBehindN;
            const Vector& restN = m_SolidPoseBesideN.LengthSqr() > 0.25f ? m_SolidPoseBesideN : m_SolidPoseN;
            const bool hook = hookN.LengthSqr() > 0.25f;
            const Vector byN = hasN ? m_SolidPoseN * k : d0 * -k;
            const Vector byHook = hook ? hookN * k : byN;
            const Vector both = hook && hasN ? byHook + restN * std::min(k, 0.5f) : byN;
            const Vector out[] = { p0 + byHook, p0 + both, p0 + byN, p0 - d0 * k };
            for (int i = hook ? 0 : 2; i < 4; ++i)
            {
                const Vector& c = out[i];
                if (poseHit(c, d0, nullptr) == 0)
                {
                    p0 = c;
                    start = true;
                    break;
                }
            }
            if (start)
                break;
        }
        // Neither: the prop turned into it, or the wrist rolled the claw into
        // something. The nearest clear spot up, down or to a side; for a held
        // crowbar between those too (the claw behind an edge the bar lies on:
        // up alone or away alone stays inside one of the two).
        if (!start && crowbar)
        {
            Vector side = CrossProduct(d0, Vector(0.f, 0.f, 1.f));
            if (VectorNormalize(side) < 0.01f)
                side = Vector(1.f, 0.f, 0.f);
            const Vector up = CrossProduct(side, d0);
            const Vector dirs[] = { up, side, side * -1.f, up * -1.f, up + d0, up + side, up - side, d0, d0 + side, d0 - side, up - d0,
                d0 - up, side - up, (side + up) * -1.f };
            const int nd = wasHeld ? static_cast<int>(std::size(dirs)) : 4;
            for (float k : { 0.3f, 0.7f, 1.5f })
                for (int i = 0; i < nd && !start; ++i)
                    if (poseHit(p0 + dirs[i] * k, d0, nullptr) == 0)
                    {
                        p0 = p0 + dirs[i] * k;
                        start = true;
                    }
        }
        // In a prop the other hand holds, and in nothing else: no jump out of it, through it to the controller.
        if (!start && m_HandTraceHeldProp)
        {
            m_HandTraceHeldProp = false;
            const bool only = poseHit(p0, d0, nullptr) == 0;
            m_HandTraceHeldProp = true;
            if (only)
            {
                m_SolidPoseGlide = 2;
                m_SolidPoseGlideMs = GetTickCount();
                outP = p0 + (targetP - p0) * kGlideFrac;
                outD = lerpDir(d0, targetD, kGlideFrac);
                normal = m_SolidPoseN = Vector{};
                m_SolidPoseP = outP;
                m_SolidPoseD = outD;
                return false;
            }
        }
        // Started inside (first frame, after a reset or weapon switch with the
        // controller in a wall): the same pose drawn back along the arm toward
        // the chest, the nearest clear one; the sweep below then brings it to
        // the surface. Before, it followed the controller through the wall
        // until all of the weapon was clear again.
        for (float f : { 0.85f, 0.7f, 0.5f, 0.3f })
        {
            if (start)
                break;
            const Vector c = chest + (targetP - chest) * f;
            if (poseHit(c, targetD, nullptr) == 0)
            {
                p0 = c;
                m_SolidPoseD = targetD;
                start = true;
            }
        }
        // A long gun through a door that shut on it: the arm is shorter than what sticks through (the shotgun stayed in the
        // door, the MP5 came out; user 2027-01-01). Straight back, by up to its own length.
        if (!start && !crowbar)
        {
            float length = 0.f;
            for (int i = 0; i < shape.n; ++i)
                length = std::max({ length, shape.a[i].Dot(rawDir), shape.b[i].Dot(rawDir) });
            for (float k = 6.f; k < length + 4.f && !start; k += 3.f)
            {
                const Vector c = p0 - d0 * k;
                if (poseHit(c, d0, nullptr) != 0 || ArmBlocked(chest, c + shape.palm, palmHalf))
                    continue;
                p0 = c;
                start = true;
                static int s_logs = 0;
                if (s_logs++ < 20)
                    Game::logMsg("Gun pulled back %.0f units out of what closed on it", k);
            }
            static DWORD s_stuckMs = 0;
            if (!start && GetTickCount() - s_stuckMs > 5000)
            {
                s_stuckMs = GetTickCount();
                Game::logMsg("Gun in something closed, no free place for it: drawn where the hand has it");
            }
        }
    }
    const Vector d0s = m_SolidPoseD;
    if (start && !crowbar)
    {
        // Guns: the whole way in steps, then once along the surface.
        if (mask == ~0u)
            mask = partsNear(p0, d0s);
        auto at = [&](float t, Vector& p, Vector& d) {
            p = p0 + (targetP - p0) * t;
            d = lerpDir(d0s, targetD, t);
        };
        float clear = 0.f, blocked = -1.f;
        // Steps of at most 1.5 units (user 2026-12-04: 8 steps over a long
        // move jumped a thin railing), 8..24.
        const int steps = std::clamp(static_cast<int>(ceilf((targetP - p0).Length() / 1.5f)), kCoarseSteps, 24);
        for (int i = 1; i <= steps; ++i)
        {
            const float t = static_cast<float>(i) / steps;
            Vector p, d, n{};
            at(t, p, d);
            if (poseHit(p, d, &n) != 0)
            {
                blocked = t;
                normal = n;
                break;
            }
            clear = t;
        }
        if (blocked >= 0.f)
        {
            for (int b = 0; b < kBisectSteps + 1; ++b)
            {
                const float mid = 0.5f * (clear + blocked);
                Vector p, d, n{};
                at(mid, p, d);
                if (poseHit(p, d, &n) == 0)
                    clear = mid;
                else
                {
                    blocked = mid;
                    normal = n;
                }
            }
            at(clear, outP, outD);
            held = true;
            m_SolidPoseN = normal;
            // A small gap to the surface, so a shape that sways a little (the
            // crowbar's animated bones) does not start inside it next frame.
            if (normal.LengthSqr() > 0.25f && poseHit(outP + normal * 0.25f, outD, nullptr) == 0)
                outP += normal * 0.25f;
            // Slide: the rest of the hand motion along the surface.
            Vector rest = targetP - outP;
            rest -= normal * rest.Dot(normal);
            for (int k = 0; k < 2 && rest.LengthSqr() > 0.01f; ++k)
            {
                if (poseHit(outP + rest, outD, nullptr) == 0)
                {
                    outP += rest;
                    break;
                }
                rest *= 0.5f;
            }
        }
    }
    else if (start)
    {
        if (quick ? startMoved : mask == ~0u)
            mask = partsNear(p0, d0s);
        lookAround(p0, d0s);
        // The longest way a part goes that has something near this frame's move (as the mask of all of them says).
        // Quick: asked from the longest way down, until one has.
        const Vector moveP = p0;
        unsigned isNear = 0, isFar = 0;
        auto longestWay = [&](const Vector& a, const Vector& da, const Vector& b, const Vector& db) {
            const WeaponPlace at0(rawDir, a, da), at1(rawDir, b, db);
            float best = (b - a).Length() * 0.4f;
            float way[WeaponSweepShape::kMax]{};
            for (int i = 0; i < shape.n; ++i)
                if (mask >> i & 1u)
                    way[i] = std::max((at1(shape.a[i]) - at0(shape.a[i])).Length(), (at1(shape.b[i]) - at0(shape.b[i])).Length());
            for (;;)
            {
                const int i = static_cast<int>(std::max_element(way, way + shape.n) - way);
                if (!(way[i] > best))
                    return best;
                if (quick && way[i] <= 1.2f)
                    return way[i];   // two steps, whichever part it is
                const unsigned bit = 1u << i;
                if (quick && !((isNear | isFar) & bit))
                    (WeaponPartsNear(shape, rawDir, moveP, d0s, targetP, targetD, roomFor(moveP, d0s), bit, PartsTest::Whole)
                        ? isNear : isFar) |= bit;
                if (!quick || (isNear & bit))
                    return way[i];
                way[i] = 0.f;
            }
        };
        // From one pose toward another as far as it is clear: the last clear
        // part of the way, and where it was blocked (-1 = never). Steps no part
        // makes longer than a thin bar is thick (user 2026-12-04: 8 steps over
        // a long move jumped a thin railing).
        auto march = [&](const Vector& a, const Vector& da, const Vector& b, const Vector& db, int least, float& blocked, Vector& n) {
            const float move = mask ? longestWay(a, da, b, db) : (b - a).Length() * 0.4f;
            const int steps = std::clamp(static_cast<int>(ceilf(move / 0.6f)), least, 32);
            float clear = 0.f;
            blocked = -1.f;
            if (!mask && !(armCheck && armNear))
                return 1.f;   // nothing near at all
            // Four steps at a time: only the parts with something near that stretch are tested on it.
            constexpr int kStretch = 4;
            const unsigned all = mask;
            unsigned hitters = 0;   // quick: the parts found in the way
            auto stepAt = [&](float t, Vector& p, Vector& d) {
                p = a + (b - a) * t;
                d = lerpDir(da, db, t);
            };
            Vector p, d;
            int until = 0;          // quick: the last step the stretch looked at reaches
            for (int i = 1; i <= steps && blocked < 0.f; ++i)
            {
                // Out of time: as far as it got, the rest next frame.
                if (quick && SearchLate())
                    break;
                bool look = false;
                if (quick && i > until)
                {
                    stretch = ~0u;
                    stepAt(static_cast<float>(i) / steps, p, d);
                    look = all && !atHome(p, d);
                    // Not when the part that hit last is in the way right here.
                    if (look && m_SolidPoseHitPart && anyHit(p, d, partsAt(p, d) & m_SolidPoseHitPart, hitters))
                    {
                        blocked = static_cast<float>(i) / steps;
                        break;
                    }
                }
                if (quick ? look : all && (i - 1) % kStretch == 0)
                {
                    mask = all;
                    const int end = std::min(steps, i - 1 + kStretch);
                    if (end - i >= (quick ? 1 : 2))
                    {
                        until = end;
                        const float t0 = static_cast<float>(i - 1) / steps, t1 = static_cast<float>(end) / steps;
                        const Vector e0 = lerpDir(da, db, t0), e1 = lerpDir(da, db, t1);
                        const float turn = acosf(std::clamp(e0.Dot(e1), -1.f, 1.f));
                        const unsigned found = WeaponPartsNear(shape, rawDir, a + (b - a) * t0, e0, a + (b - a) * t1, e1,
                            0.1f + 60.f * (1.f - cosf(0.5f * turn)), all & ~isFar, quick ? PartsTest::Grouped : PartsTest::Each);
                        (quick ? stretch : mask) = found;
                    }
                }
                if (!(mask & stretch) && !(armCheck && armNear))
                {
                    clear = static_cast<float>(i) / steps;
                    continue;
                }
                const float t = static_cast<float>(i) / steps;
                stepAt(t, p, d);
                if ((quick ? anyHit(p, d, partsAt(p, d) | kArmBit, hitters) : poseHit(p, d, &n)) != 0)
                    blocked = t;
                else
                    clear = t;
            }
            mask = all;
            // As exact as eight steps (and no longer than 0.6) halved kBisectSteps times, however few it took: a claw on
            // a can slips off with less (2026-12-22, headless).
            const float exact = std::min(1.f / kCoarseSteps, 0.6f / std::max(move, 0.01f)) / (1 << kBisectSteps);
            // Quick: with only the parts found in the way so far. The end is tested with all of them; another one in the way
            // there: the same again with that one too.
            for (const float clear0 = clear, blocked0 = blocked; quick && blocked >= 0.f;)
            {
                clear = clear0;
                blocked = blocked0;
                while (blocked - clear > exact * 1.01f && !SearchLate())
                {
                    const float mid = 0.5f * (clear + blocked);
                    unsigned who = 0;
                    stepAt(mid, p, d);
                    (anyHit(p, d, hitters, who) ? blocked : clear) = mid;
                }
                unsigned who = 0;
                stepAt(clear, p, d);
                if (clear == clear0 || !anyHit(p, d, (partsAt(p, d) | kArmBit) & ~hitters, who))
                    break;
                hitters |= who;
                if (SearchLate())
                {
                    clear = clear0;   // tested
                    blocked = blocked0;
                    break;
                }
            }
            while (!quick && blocked >= 0.f && blocked - clear > exact * 1.01f)
            {
                const float mid = 0.5f * (clear + blocked);
                Vector m{};
                if (poseHit(a + (b - a) * mid, lerpDir(da, db, mid), &m) == 0)
                    clear = mid;
                else
                {
                    blocked = mid;
                    n = m;
                }
            }
            if (blocked >= 0.f)
            {
                Vector m{};
                stepAt(blocked, p, d);
                unsigned parts = quick ? partsAt(p, d) : mask;
                if (quick)
                    for (const unsigned group : kPartGroups)
                        if (groupClear(parts & group & allParts, p, d))
                            parts &= ~group;
                if (quick)   // the parts' own answer, for when there is none below
                    n = Vector{};
                if (WeaponContactNormal(shape, rawDir, a + (b - a) * clear, lerpDir(da, db, clear), p, d, parts, m))
                    n = m;
                // Only a surface it moves into can hold it (the probe along the bar answers with the bar's own direction).
                // Else what it rested on last frame, if it moves into that.
                else
                {
                    if (quick && parts)
                    {
                        const WeaponPlace at(rawDir, p, d);
                        WeaponShapeHit(shape, p, at.axis, at.deg, nullptr, &n, nullptr, -1, parts);
                    }
                    const float into = -0.05f * (b - a).Length();
                    for (const Vector& last : { n, m_SolidPoseN, m_SolidPoseBehindN, m_SolidPoseBesideN, Vector{} })
                    {
                        n = last;
                        if (n.LengthSqr() > 0.25f && n.Dot(b - a) < into)
                            break;
                    }
                }
            }
            stretch = ~0u;
            return clear;
        };
        float blocked = -1.f;
        const float clear = march(p0, d0s, targetP, targetD, 2, blocked, normal);
        if (blocked < 0.f && clear < 1.f)
        {
            // Out of time on the way: held there, tested and clear.
            outP = p0 + (targetP - p0) * clear;
            outD = lerpDir(d0s, targetD, clear);
            held = true;
        }
        if (blocked >= 0.f)
        {
            outP = p0 + (targetP - p0) * clear;
            outD = lerpDir(d0s, targetD, clear);
            held = true;
            if (normal.LengthSqr() > 0.25f)
                m_SolidPoseN = normal;
            // Behind something that does not move, the crowbar's claw end being on its far side: it catches there
            // instead of sliding up over the edge with the first bit of lift in the pull.
            auto behind = [&](const Vector& n1) {
                const WeaponPlace at(rawDir, outP, outD);
                Vector claw{};
                int parts = 0;
                for (int i = 0; i < shape.n; ++i)
                    if (shape.hookMask >> i & 1u)
                    {
                        claw += at(shape.b[i]);
                        ++parts;
                    }
                Vector home = chest - claw * (1.f / std::max(parts, 1));
                return VectorNormalize(home) > 1.f && n1.Dot(home) < -kCaughtFacing;
            };
            // The way that is left along every surface met so far: along one, along the edge between two, none in a corner.
            Vector met[4];
            int nMet = 0;
            auto along = [&](const Vector& way) {
                auto into = [&](const Vector& w) {
                    for (int i = 0; i < nMet; ++i)
                        if (w.Dot(met[i]) < -1e-3f)
                            return true;
                    return false;
                };
                if (!into(way))
                    return way;
                for (int i = 0; i < nMet; ++i)
                {
                    const Vector w = way - met[i] * std::min(0.f, way.Dot(met[i]));
                    if (!into(w))
                        return w;
                }
                for (int i = 0; i < nMet; ++i)
                    for (int j = i + 1; j < nMet; ++j)
                    {
                        Vector edge = CrossProduct(met[i], met[j]);
                        if (VectorNormalize(edge) < 0.05f)
                            continue;
                        const Vector w = edge * way.Dot(edge);
                        if (!into(w))
                            return w;
                    }
                return Vector{};
            };
            // A still hand has to give a still bar: the pose this ends at must be the one it starts from next frame.
            // It once kept its gap to the first surface only and went to and fro between two for ever (2026-12-23,
            // tools/tests/crowbar_pose_test.cpp); that was eased over in the drawn pose, which then trailed the player.
            Vector n = normal;
            for (int k = 0; k < 4 && n.LengthSqr() > 0.25f; ++k)
            {
                if (quick && k > 0 && SearchLate())
                    break;
                const float press = -std::min(0.f, (targetP - outP).Dot(n));
                // A small gap to the surface, so a shape that sways a little (the crowbar's animated bones) does not
                // start inside it next frame. As far off as it was, if that is about right: no trembling by how
                // exactly the contact was found.
                const float gap = std::clamp((p0 - outP).Dot(n), kRestGap * 0.6f, kRestGap * 1.4f);
                if (poseHit(outP + n * gap, outD, nullptr) == 0)
                    outP += n * gap;
                // The claw pulling a prop grips it (as wide as its pull does,
                // PushPropContact): without, it slid round a can or a flask
                // instead of taking it along (2026-12-22, headless).
                float grip = 0.f;
                if (press > 0.f && m_SolidPoseHookN.LengthSqr() > 0.25f && n.Dot(m_SolidPoseHookN) > 0.7f)
                    grip = kClawGrip;
                else if (press > 0.f && behind(n))
                {
                    grip = kCaughtGrip;
                    m_SolidPoseHooked = true;
                    m_SolidPoseBehindN = n;
                    // Caught already: only what the grip below lets through moves it sideways, not the way here.
                    const Vector stay = p0 + n * (outP - p0).Dot(n);
                    if (wasHooked && poseHit(stay, outD, nullptr) == 0)
                        outP = stay;
                }
                if (n.Dot(m_SolidPoseBehindN) < 0.5f)
                    m_SolidPoseBesideN = n;
                met[nMet++] = n;
                Vector rest = along(targetP - outP);
                const float len = rest.Length();
                if (grip > 0.f)
                    rest = len > grip * press ? rest * (1.f - grip * press / len) : Vector{};
                if (rest.LengthSqr() < 1e-4f)
                    break;
                float b = -1.f;
                Vector n2{};
                const float c = march(outP, outD, outP + rest, outD, 2, b, n2);
                outP += rest * c;
                if (b < 0.f)
                    break;
                n = n2;
            }
            // And the rest of the turn about the hand: a claw behind something
            // is unhooked by tipping the bar, not only by moving it.
            if (outD.Dot(targetD) < 0.99999f && !(quick && SearchLate()))
            {
                float b = -1.f;
                Vector n2{};
                outD = lerpDir(outD, targetD, march(outP, outD, outP, targetD, 2, b, n2));
            }
            // On an edge the two faces beside it can take turns: never to a place further from the controller than the
            // one it has.
            const float reach = shape.b[0].Length();
            auto away = [&](const Vector& p, const Vector& d) {
                return (p - targetP).Length() + reach * (d - targetD).Length();
            };
            if (away(outP, outD) > away(p0, d0s) + 0.02f)
            {
                outP = p0;
                outD = d0s;
            }
        }
        if (quick && m_SearchLate && held)
        {
            // Out of time: nothing lets go because of it, and a still bar stays still (without its last slides a step ends
            // beside the place it rests at): it only moves to get clearly nearer to the controller.
            m_SolidPoseHooked |= wasHooked;
            const float reach = shape.b[0].Length();
            auto away = [&](const Vector& p, const Vector& d) { return (p - targetP).Length() + reach * (d - targetD).Length(); };
            if (wasHeld && away(outP, outD) > away(p0, d0s) - kLateGain)
            {
                outP = p0;
                outD = d0s;
            }
        }
    }
    // The prop the claw pulls turned into it (or the wrist turned the caught
    // bar into something) and no way out: the pose waits while the pull moves
    // the prop off it. Following the hand here jumped the claw through the prop
    // (2026-12-22, headless: a flask).
    else if ((m_SolidPoseHookN.LengthSqr() > 0.25f || (crowbar && wasHeld))
        && (!m_SolidPoseStuckMs || GetTickCount() - m_SolidPoseStuckMs < kClawStuckMs))
    {
        if (!m_SolidPoseStuckMs)
            m_SolidPoseStuckMs = std::max<DWORD>(GetTickCount(), 1u);
        outP = m_SolidPoseP;
        outD = m_SolidPoseD;
        normal = m_SolidPoseN;
        m_SolidPoseHeld = true;
        return true;
    }
    if (start)
        m_SolidPoseStuckMs = 0;
    // else: last frame's pose is blocked now (a mover, a door): follow, a crowbar over a few frames.
    else if (crowbar && wasHeld && (targetP - prevP).Length() > kGlideStart)
    {
        m_SolidPoseGlide = 2;
        m_SolidPoseGlideMs = GetTickCount();
        outP = prevP + (targetP - prevP) * kGlideFrac;
        outD = lerpDir(prevD, targetD, kGlideFrac);
        m_SolidPoseP = outP;
        m_SolidPoseD = outD;
        return false;
    }
    // Just slipped off a prop it rested on (the claw past the crate's edge):
    // the free path to the controller over a few frames, not in one.
    if (held)
        m_SolidPoseGlide = 0;
    else if (start && (onProp || m_SolidPoseGlide == 1))
    {
        const float len = (outP - prevP).Length();
        if (m_SolidPoseGlide == 0 && len > kGlideStart)
        {
            m_SolidPoseGlide = 1;
            m_SolidPoseGlideMs = GetTickCount();
        }
        if (len < kGlideEnd || GetTickCount() - m_SolidPoseGlideMs > kGlideMaxMs)
            m_SolidPoseGlide = 0;
        else if (m_SolidPoseGlide == 1)
        {
            outP = prevP + (outP - prevP) * kGlideFrac;
            outD = lerpDir(prevD, outD, kGlideFrac);
        }
    }
    m_SolidPoseP = outP;
    m_SolidPoseD = outD;
    m_SolidPoseHeld = held;
    return held;
}

void VR::UpdateFreeHandsSolid()
{
    BMVR_PROF("vr UpdateFreeHandsSolid");
    Vector body{}, pos[2]{};
    QAngle ang[2]{};
    bool ok[2]{}, gunHeld = false, twoHand = false, pinned[2]{};
    FingerRecess recess[2];
    ButtonStop button[2];
    ChargerStop charger[2];
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        recess[0] = m_FingerRecess[0];
        recess[1] = m_FingerRecess[1];
        button[0] = m_ButtonStop[0];
        button[1] = m_ButtonStop[1];
        charger[0] = m_ChargerStop[0];
        charger[1] = m_ChargerStop[1];
        body = BodyOrigin();
        ok[0] = m_LeftControllerTrackingValid;
        ok[1] = m_PhysicalRightTrackingValid;
        pos[0] = m_LeftControllerPosAbs;
        pos[1] = m_PhysicalRightPosAbs;
        ang[0] = m_LeftControllerAngAbs;
        ang[1] = m_PhysicalRightAngAbs;
        gunHeld = GunInHand();   // put away for a carry: a free hand
        twoHand = m_TwoHandActive;
        pinned[0] = m_LadderPin[0].valid && bmvr::LaddersByHand();
        pinned[1] = m_LadderPin[1].valid && bmvr::LaddersByHand();
    }
    const bool base = bmvr::g_WeaponCollision && m_IsVREnabled && m_ControllerPoseValid && m_Game
        && m_Game->m_EngineTrace && !m_WeaponMenuOpen && !IsMenuUp() && !MenuGameplayBlocked() && body.LengthSqr() > 1.f;
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;
    const float yaw = PairYaw();
    if (m_SearchLateCount)
    {
        static DWORD s_lateMs;
        const DWORD now = GetTickCount();
        if (now - s_lateMs > 10000)
        {
            s_lateMs = now;
            Game::logMsg("Collision search: out of time (%.2f ms) in %d updates since the last line, the rest went on the next frame",
                bmvr::g_CollisionSearchMs, m_SearchLateCount);
            m_SearchLateCount = 0;
        }
    }
    // Hands stop at props and push them (vr_prop_push.cpp).
    PropsSolidScope solidProps(this);
    NpcBodiesScope npcBodies(this);
    for (int hnd = 0; hnd < 2; ++hnd)
    {
        const bool left = hnd == 0;
        const Vector chest = ShoulderPoint(body, left, scale);   // this hand's shoulder
        const bool gunHand = left == bmvr::g_LeftHanded;
        // The gun hand with a weapon: the gun / crowbar check owns it. The off
        // hand on the gun goes with the gun; a hand on a rung stays there.
        // A hand at a physical valve / lever handle: no collision (power
        // switch handles sit in a recess the hand box could not enter,
        // user 2026-12-07).
        const bool atValve = base && ok[hnd] && HandAtPhysicalValve(hnd, ControllerTrackingToWorld(body, pos[hnd]));
        const bool isFree = base && ok[hnd] && !(gunHand && gunHeld) && !(!gunHand && twoHand) && !pinned[hnd] && !atValve;
        if (!isFree)
        {
            m_FreeHandProxy[hnd].valid = false;
            m_FreeHandGlide[hnd].valid = false;
            m_PushHandPrev[hnd].n = 0;
            m_OffGunValid[hnd] = false;
            std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
            m_FreeHandShiftValid[hnd] = false;
            continue;
        }
        const HeldPropScope heldProp(this, left);
        // The drawn hand, all of it (user 2026-12-04: the box sat at the wrist
        // and the fingers went through; 2026-12-22: one cube around the 16
        // joints was far bigger than the hand), from the joints the glove pass
        // published against this controller (EngineOffHand, game-drawn hands).
        // Without a fresh pose: a 3-unit box a little in front of the controller.
        Vector f, r, u;
        QAngle::AngleVectors(ang[hnd], &f, &r, &u);
        const Vector ctrl = ControllerTrackingToWorld(body, pos[hnd]);
        HandShape hand;
        {
            // Published by glove role: [0] left, [1] right (left-handed mode: swapped).
            float rel[EngineOffHand::kJoints][12];
            int anchor = -1;
            const int side = (left != bmvr::g_LeftHanded) ? 0 : 1;
            Vector joints[EngineOffHand::kJoints];
            bool shaped = EngineOffHand::Read(side, rel, 250, &anchor) && anchor == EngineOffHand::kController;
            for (int j = 0; j < EngineOffHand::kJoints && shaped; ++j)
                joints[j] = f * rel[j][3] + r * rel[j][7] + u * rel[j][11];
            shaped = shaped && joints[0].Length() < 15.f && HandShapeFromJoints(joints, hand);
            if (!shaped && !HandShapeFromGlove(hnd, f, r, u, hand))
            {
                hand.n = 0;
                hand.Add(f * 1.5f - u * 0.5f, 3.f * CollisionScale());
            }
        }
        const Vector palm = ctrl + hand.at[0];
        Vector normal{};
        const int holdsBefore = m_ArmHolds, tracesBefore = m_WallTraceCount;
        LARGE_INTEGER qpc0{}, qpc1{}, qpcF{};
        QueryPerformanceCounter(&qpc0);
        // The pointing finger at a button in a recess (a vending machine's
        // sodas): the collision there is one box 10 cm in front of the
        // buttons, the drawn finger stopped short of them (user 2026-12-21).
        // No collision, only the fingertip stops at the button's face; when
        // it leaves, the hand starts over in front of the surfaces.
        const bool atRecess = recess[hnd].ms && GetTickCount64() - recess[hnd].ms < 250;
        bool blocked = false;
        // Fingers that bend on what they touch are no part of what stops the hand (vr_finger_touch_game.cpp).
        const bool atButton = button[hnd].ms && GetTickCount64() - button[hnd].ms < 250;
        HandShape solid = hand;
        unsigned stiff = 0;
        const bool fingers = !atRecess && !atButton && FingersGiveWay(hnd, solid, stiff);
        bool fingersTouch = false;
        Vector carried{};   // by the gun
        if (atRecess)
        {
            const Vector& t = recess[hnd].tipLocal;
            const float in = (recess[hnd].face - (ctrl + f * t.x + r * t.y + u * t.z)).Dot(recess[hnd].normal);
            blocked = in > 0.f;
            normal = recess[hnd].normal;
            m_FreeHandProxy[hnd] = HandProxy{};
            m_FreeHandProxy[hnd].p = ctrl + normal * std::max(0.f, in);
            m_HandProxyHit = nullptr;
        }
        else if (atButton && button[hnd].sunk)   // stops at what is drawn, below
        {
            m_FreeHandProxy[hnd] = HandProxy{};
            m_FreeHandProxy[hnd].p = ctrl;
            m_HandProxyHit = nullptr;
        }
        else
            blocked = StepHandAtHeldProp(ctrl, solid, chest, scale, normal, m_FreeHandProxy[hnd]);
        // The off hand next to a held gun: it stops at the gun and the gun
        // hand too (not where it grabs or loads, StepOffhandAgainstGun).
        if (!gunHand && gunHeld && bmvr::g_OffhandGunCollision)
        {
            const bool ammo = MagReload::g_State.load(std::memory_order_relaxed) == MagReload::kInHand;
            if (StepOffhandAgainstGun(hnd, body, hand, m_FreeHandProxy[hnd].p, ammo))
            {
                blocked = true;
                carried = m_OffGunCarried[hnd];
            }
        }
        else
            m_OffGunValid[hnd] = false;
        if (fingers)
        {
            HandWallFilter filter(this, m_Game->GetLocalPlayerEntity(), m_Game->GetViewModelEntity(), CarriedPropClientEntity());
            const auto trace = [&](const Vector& from, const Vector& to, const Vector& lo, const Vector& hi, CGameTrace& tr) {
                Ray_t ray;
                ray.Init(from, to, lo, hi);
                tr = CGameTrace{};
                tr.fraction = 1.f;
                TraceRayProps(ray, kGunWallMask, &filter, &tr);
                NpcTouch::Clip(ray, tr);
                ++m_WallTraceCount;
                return tr.startsolid || tr.fraction < 1.f;
            };
            Vector& p = m_FreeHandProxy[hnd].p;
            const Vector push = SettleFingers(hnd, p, f, r, u, stiff, trace, fingersTouch);
            if (push.LengthSqr() > 1e-6f)
            {
                const Vector h(hand.half[0], hand.half[0], hand.half[0]), from = p + hand.at[0];
                CGameTrace tr;
                trace(from, from + push, h * -1.f, h, tr);
                if (!tr.startsolid)
                    p += push * tr.fraction;
                blocked = true;
            }
        }
        const bool armHeldNow = m_ArmHolds != holdsBefore;
        // A prop the hand stopped at is pushed by the controller behind it
        // (vr_prop_push.cpp).
        if (!atRecess)
        {
            HandShape at = fingers ? solid : hand, moved;
            if (fingers)
                FingersForPush(hnd, f, r, u, stiff, at, moved);
            PushPropsWithHandProxy(hnd, m_FreeHandProxy[hnd].p, ctrl, at,
                left ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand, fingers ? &moved : nullptr);
        }
        QueryPerformanceCounter(&qpc1);
        QueryPerformanceFrequency(&qpcF);
        Vector drawn = m_FreeHandProxy[hnd].p;
        // The finger or palm on a drawn button (m_ButtonStop).
        if (!atRecess && atButton)
        {
            const Vector& t = button[hnd].tipLocal;
            auto world = [&](const Vector& l) { return f * l.x + r * l.y + u * l.z; };
            float in = (button[hnd].face - (drawn + world(t))).Dot(button[hnd].normal);
            // A flat hand at another angle than a tilted button went in with its heel or fingers (laser and rocket consoles,
            // headset 2026-12-28): all of the palm that is over the button stays out, not its middle alone.
            if (button[hnd].radius > 0.f && in > -4.f && in < 12.f)
            {
                constexpr float kBack = -2.f, kFront = 4.f, kSide = 1.5f, kStep = 0.5f, kMostMore = 3.f;   // u: heel, first finger joints, half the width
                const Vector mid = drawn + world(t), along = world(button[hnd].along), across = world(button[hnd].across);
                float most = in;
                for (float a = kBack; a <= kFront; a += kStep)
                    for (float b = -kSide; b <= kSide; b += kStep)
                    {
                        const Vector p = mid + along * a + across * b;
                        const float deep = (button[hnd].face - p).Dot(button[hnd].normal);
                        const Vector off = p + button[hnd].normal * deep - button[hnd].centre;
                        const Vector flatOff = off - button[hnd].normal * off.Dot(button[hnd].normal);
                        if (flatOff.LengthSqr() < button[hnd].radius * button[hnd].radius)
                            most = std::max(most, deep);
                    }
                in = std::min(most, std::max(in, 0.f) + kMostMore);
            }
            if (in > 0.f && in < 12.f)
                drawn += button[hnd].normal * in;
            static DWORD s_restMs[2];
            static int s_restLogs = 0;
            if (in > 0.5f && s_restLogs < 40 && GetTickCount() - s_restMs[hnd] > 2000)
            {
                ++s_restLogs;
                s_restMs[hnd] = GetTickCount();
                Game::logMsg("Physical button: drawn %s hand stays on the button's surface at (%.1f,%.1f,%.1f), facing (%.2f,%.2f,%.2f), the real one %.1f u further",
                    left ? "left" : "right", button[hnd].face.x, button[hnd].face.y, button[hnd].face.z, button[hnd].normal.x,
                    button[hnd].normal.y, button[hnd].normal.z, in);
            }
        }
        // A health / HEV charger's collision lies well behind its panel: the hand's parts and the palm's skin stay in front of
        // what is seen (m_ChargerStop).
        if (charger[hnd].ms && GetTickCount64() - charger[hnd].ms < 250)
        {
            const ChargerStop& c = charger[hnd];
            const ChargerFront::Frame panel{ c.origin, c.f, c.r, c.u, c.hev };
            constexpr float kBack = -2.f, kFront = 4.f, kSide = 1.5f;   // u: the palm's skin, as at a big button (above)
            float in = 0.f;
            for (int i = 0; i < hand.n; ++i)
                in = std::max(in, ChargerFront::Behind(panel, drawn + hand.at[i], hand.half[i]));
            auto world = [&](const Vector& l) { return f * l.x + r * l.y + u * l.z; };
            const Vector mid = drawn + world(c.skin), along = world(c.along), across = world(c.across);
            for (float a = kBack; a <= kFront; a += 1.f)
                for (float b = -kSide; b <= kSide; b += kSide)
                    in = std::max(in, ChargerFront::Behind(panel, mid + along * a + across * b, 0.f));
            if (in > 0.f && in < 14.f)
                drawn += c.r * -in;
            static DWORD s_restMs[2];
            static int s_restLogs = 0;
            if (in > 0.25f && s_restLogs < 40 && GetTickCount() - s_restMs[hnd] > 2000)
            {
                ++s_restLogs;
                s_restMs[hnd] = GetTickCount();
                Game::logMsg("Physical button: drawn %s hand stays on the %s charger's panel, %.1f u out of it", left ? "left" : "right",
                    c.hev ? "HEV" : "health", in);
            }
        }
        {
            static LONGLONG s_last[2];
            const float dt = qpcF.QuadPart ? static_cast<float>(static_cast<double>(qpc1.QuadPart - s_last[hnd]) / qpcF.QuadPart) : 1.f;
            s_last[hnd] = qpc1.QuadPart;
            drawn = m_FreeHandGlide[hnd].Step(drawn, ctrl, dt, scale, carried);
        }
        Vector d = drawn - ctrl;
        {
            std::lock_guard<std::mutex> lk(m_CollisionDbgMutex);
            FreeHandDebug& fd = m_FreeHandDbg[hnd];
            fd.ms = GetTickCount() ? GetTickCount() : 1;
            fd.target = ctrl - body;
            fd.proxy = drawn - body;
            fd.chest = chest - body;
            fd.shape = hand;
            fd.traces = m_WallTraceCount - tracesBefore;
            fd.us = qpcF.QuadPart ? static_cast<float>((qpc1.QuadPart - qpc0.QuadPart) * 1000000.0 / qpcF.QuadPart) : 0.f;
            if (CollisionDebugDue(m_CollisionDbgDueMs[1 + hnd]))
                fd.armBlocked = ArmBlocked(chest, palm, hand.half[0]);
            static DWORD s_secMs[2];
            static int s_holds[2];
            if (armHeldNow)
                ++s_holds[hnd];
            if (GetTickCount() - s_secMs[hnd] > 1000)
            {
                s_secMs[hnd] = GetTickCount();
                fd.armHolds = s_holds[hnd];
                s_holds[hnd] = 0;
            }
        }
        const bool moved = d.LengthSqr() > 0.0025f && d.LengthSqr() < 60.f * 60.f;
        {
            static bool s_was[2];
            static DWORD s_logMs[2], s_clearSince[2], s_pulseMs[2], s_prevMs[2];
            static float s_pulseDepth[2];
            static Vector s_prevPalm[2];
            const DWORD now = GetTickCount();
            const bool touch = blocked || fingersTouch || d.LengthSqr() > 0.25f;
            const float depth = d.Length();
            float speed = 0.f;
            if (s_prevMs[hnd] && now > s_prevMs[hnd] && now - s_prevMs[hnd] < 200)
                speed = (palm - s_prevPalm[hnd]).Length() / ((now - s_prevMs[hnd]) / 1000.f);
            s_prevPalm[hnd] = palm;
            s_prevMs[hnd] = now;
            if (touch && !s_was[hnd] && now - s_logMs[hnd] > 5000)
            {
                s_logMs[hnd] = now;
                const char* hit = m_HandProxyHit
                    ? m_Game->GetEntityModelName(static_cast<C_BaseEntity*>(const_cast<void*>(m_HandProxyHit))) : "nothing / the arm line";
                Game::logMsg("Free hand %s held at a surface: %.1f units from the controller, normal %.2f,%.2f,%.2f, at (%.0f,%.0f,%.0f), hit %s (hitbox %d)",
                    left ? "left" : "right", depth, normal.x, normal.y, normal.z,
                    drawn.x, drawn.y, drawn.z, hit ? hit : "?", m_HandProxyHitBox);
            }
            // Haptics as the guns (user 2026-12-04: empty hands gave no buzz):
            // a knock on contact by hand speed, ticks while pushed in / sliding.
            if (bmvr::g_WeaponCollision)
            {
                const vr::ETrackedControllerRole role = left ? vr::TrackedControllerRole_LeftHand
                                                             : vr::TrackedControllerRole_RightHand;
                if (touch && !s_was[hnd] && now - s_clearSince[hnd] >= kRearmMs)
                {
                    const float knock = std::clamp(0.33f + speed / 300.f, 0.33f, 1.f);   // x the event's strength
                    Buzz(bmvr::haptics::Ev::HandKnock, role, knock, 0.75f + 0.25f * knock);
                    s_pulseMs[hnd] = now;
                    s_pulseDepth[hnd] = depth;
                }
                else if (touch && s_was[hnd] && now - s_pulseMs[hnd] >= kScrapeMinMs
                    && (fabsf(depth - s_pulseDepth[hnd]) >= kScrapeStepHu || speed > 60.f))
                {
                    Buzz(bmvr::haptics::Ev::HandScrape, role);
                    s_pulseMs[hnd] = now;
                    s_pulseDepth[hnd] = depth;
                }
            }
            if (!touch && s_was[hnd])
                s_clearSince[hnd] = now;
            s_was[hnd] = touch;
        }
        if (moved)
            YawRotate(d, -yaw);
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        m_FreeHandShift[hnd] = moved ? d : Vector{};
        m_FreeHandShiftValid[hnd] = moved;
    }
}

namespace
{
    // Off hand vs the held gun (OffhandGunCollision). The palm is a ball;
    // the gun is its model capsules (kGunShapes) + the gun hand's fist.
    constexpr float kOffGunGiveWay = 2.f;     // a turned hand moves this far off the gun in a step, else through it (HU)
    constexpr float kOffGunAmmoR = 3.f;       // with a magazine / shell / rocket in it
    // Reaching for something on the gun: a grab zone score (1 = its edge)
    // below this, or ammo this near its well -> no collision at all.
    constexpr float kOffGunZoneScore = 1.25f;
    constexpr float kOffGunWellCm = 15.f;
    constexpr DWORD kOffGunRecentMs = 200;
    // Controller this far past the held hand (pushed right through the gun):
    // let go; the hand then passes freely until it is out of the gun.
    constexpr float kOffGunGiveUpHu = 15.f;

    float PointSegDist(const Vector& p, const Vector& a, const Vector& b, Vector& closest)
    {
        const Vector ab = b - a;
        const float l2 = ab.LengthSqr();
        float t = l2 > 1e-6f ? (p - a).Dot(ab) / l2 : 0.f;
        t = std::clamp(t, 0.f, 1.f);
        closest = a + ab * t;
        return (p - closest).Length();
    }
}

bool VR::StepOffhandAgainstGun(int hnd, const Vector& body, const HandShape& hand, Vector& proxy, bool ammo)
{
    auto off = [&]() {
        m_OffGunValid[hnd] = false;
        return false;
    };
    using namespace MagReload;
    const DWORD now = GetTickCount();
    auto recent = [&](unsigned ms) { return ms != 0 && now - ms < kOffGunRecentMs; };
    // Never in the way of grabbing or loading (the reload code reads the
    // drawn hand, so a held-back hand would miss the well / the handle):
    // a part held or riding its rail, the hand near a grab zone, the ammo
    // near its well.
    if (g_BoltGrab.load(std::memory_order_relaxed) || g_MagHold.load(std::memory_order_relaxed)
        || g_MagSlide.load(std::memory_order_relaxed) >= 0.f || g_RpgInsert.load(std::memory_order_relaxed) >= 0.f
        || g_ScrubActive.load(std::memory_order_relaxed)
        || recent(g_GloveShiftMs.load(std::memory_order_relaxed))
        || recent(g_HandleTargetMs.load(std::memory_order_relaxed))
        || recent(g_SupportHandFromGunMs.load(std::memory_order_relaxed))
        || g_SupportScore.load(std::memory_order_relaxed) < kOffGunZoneScore
        || g_BoltScore.load(std::memory_order_relaxed) < kOffGunZoneScore
        || g_MagScore.load(std::memory_order_relaxed) < kOffGunZoneScore
        || (ammo && (g_NearWell.load(std::memory_order_relaxed)
            || g_SeatDistCm.load(std::memory_order_relaxed) < kOffGunWellCm)))
        return off();
    Vector muzzle{};
    if (!TryGetVrMuzzleWorld(muzzle))
        return off();
    // The gun as drawn (lowered / held at a wall included), in the drawn
    // gun hand's frame: a hand resting on it moves with it.
    const Vector ctrl = ControllerTrackingToWorld(body, GunTrackPos());
    Vector cf, cr, cu;
    QAngle::AngleVectors(GunTrackAng(), &cf, &cr, &cu);
    WeaponSweepShape shape;
    BuildGunSweepShape(muzzle - ctrl, ctrl, false, Vector{}, 0.f, shape);
    if (!shape.fromModel)
        return off();   // crowbar, grenades, unknown guns
    AddHandPart(cf, cr, cu, shape, true);
    auto loc = [&](const Vector& w) { return Vector(w.Dot(cf), w.Dot(cr), w.Dot(cu)); };
    const float k = CollisionScale();
    // The hand's boxes as balls (with ammo in it one ball around both), in the gun hand's frame.
    int balls = 0;
    Vector ball[HandShape::kMax];
    float ballR[HandShape::kMax];
    if (ammo)
    {
        ball[0] = loc(hand.at[0]);
        ballR[0] = kOffGunAmmoR * k;
        balls = 1;
    }
    else
        for (; balls < hand.n; ++balls)
        {
            ball[balls] = loc(hand.at[balls]);
            ballR[balls] = hand.half[balls];
        }
    float reach = 0.f;   // all of it around the palm
    for (int i = 0; i < balls; ++i)
        reach = std::max(reach, (ball[i] - ball[0]).Length() + ballR[i]);
    Vector la[WeaponSweepShape::kMax], lb[WeaponSweepShape::kMax];
    float rad[WeaponSweepShape::kMax];
    for (int i = 0; i < shape.n; ++i)
    {
        la[i] = loc(shape.a[i]);
        lb[i] = loc(shape.b[i]);
        rad[i] = shape.half[i] * k;
    }
    // How deep the hand at p is in the gun (0 = clear), and the way out.
    auto inside = [&](const Vector& p, Vector* n) {
        float best = 0.f;
        for (int i = 0; i < shape.n; ++i)
        {
            Vector c;
            if (PointSegDist(p + ball[0], la[i], lb[i], c) > reach + rad[i])
                continue;
            for (int b = 0; b < balls; ++b)
            {
                const Vector at = p + ball[b];
                const float d = PointSegDist(at, la[i], lb[i], c);
                const float pen = rad[i] + ballR[b] - d;
                if (pen <= best)
                    continue;
                best = pen;
                if (n)
                    *n = d > 1e-3f ? (at - c) * (1.f / d) : Vector(0.f, 0.f, 1.f);
            }
        }
        return best;
    };
    const Vector target = loc(proxy - ctrl);
    auto world = [&](const Vector& p) { return ctrl + cf * p.x + cr * p.y + cu * p.z; };
    m_OffGunCarried[hnd] = m_OffGunValid[hnd] ? world(m_OffGunLocal[hnd]) - m_OffGunWorld[hnd] : Vector{};
    m_OffGunWorld[hnd] = proxy;   // the hand's place, unless the gun holds it (below)
    if (!m_OffGunValid[hnd] || (target - m_OffGunLocal[hnd]).Length() > 60.f)
    {
        m_OffGunValid[hnd] = true;
        m_OffGunInside[hnd] = inside(target, nullptr) > 0.f;
        m_OffGunLocal[hnd] = target;
        return false;
    }
    Vector p = m_OffGunLocal[hnd];
    // A finger or the turned wrist came against the gun: the hand gives way.
    bool blocked = false;
    for (int it = 0; it < 4 && !m_OffGunInside[hnd]; ++it)
    {
        Vector n{};
        const float in = inside(p, &n);
        if (!(in > 0.f))
            break;
        p += n * (in + 0.02f);
        blocked = true;
    }
    // Started inside (a grab or reload let go there, the gun came onto the
    // hand): free until it is out, no pop.
    if (m_OffGunInside[hnd] || (p - m_OffGunLocal[hnd]).Length() > kOffGunGiveWay || inside(p, nullptr) > 0.f)
    {
        m_OffGunInside[hnd] = inside(target, nullptr) > 0.f;
        m_OffGunLocal[hnd] = target;
        return false;
    }
    // Collide and slide, up to three surfaces.
    Vector want = target;
    Vector normal{};
    for (int it = 0; it < 3; ++it)
    {
        const Vector d = want - p;
        const float len = d.Length();
        if (len < 0.01f)
            break;
        const int steps = std::clamp(static_cast<int>(std::ceil(len / 0.5f)), 1, 64);
        float s0 = 0.f, s1 = -1.f;
        for (int j = 1; j <= steps; ++j)
        {
            const float s = static_cast<float>(j) / steps;
            if (inside(p + d * s, nullptr) > 0.f)
            {
                s1 = s;
                break;
            }
            s0 = s;
        }
        if (s1 < 0.f)
        {
            p = want;
            break;
        }
        for (int b = 0; b < 6; ++b)
        {
            const float mid = 0.5f * (s0 + s1);
            if (inside(p + d * mid, nullptr) > 0.f)
                s1 = mid;
            else
                s0 = mid;
        }
        inside(p + d * s1, &normal);
        p += d * s0;
        blocked = true;
        Vector rest = want - p;
        const float into = rest.Dot(normal);
        if (into < 0.f)
            rest -= normal * into;
        want = p + rest;
    }
    if ((target - p).Length() > kOffGunGiveUpHu * k)
    {
        m_OffGunInside[hnd] = inside(target, nullptr) > 0.f;
        m_OffGunLocal[hnd] = target;
        return false;
    }
    m_OffGunLocal[hnd] = p;
    if (!blocked)
        return false;
    proxy = m_OffGunWorld[hnd] = world(p);
    static DWORD s_logMs;
    if (now - s_logMs > 5000)
    {
        s_logMs = now;
        Game::logMsg("Off hand held at the gun: %.1f units from the controller%s, normal %.2f,%.2f,%.2f (gun hand frame)",
            (target - p).Length(), ammo ? " (ammo in hand)" : "", normal.x, normal.y, normal.z);
    }
    return true;
}

void VR::ApplyFreeHandSolid(bool physicalLeft, Vector& trackingPos) const
{
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    const int hnd = physicalLeft ? 0 : 1;
    if (m_FreeHandShiftValid[hnd])
        trackingPos += m_FreeHandShift[hnd];
}

void VR::StoreCollisionDebug(const CollisionDebug& d, const Vector& body)
{
    CollisionDebug rel = d;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        rel.palmLocal = m_DrawnPalmMs ? m_DrawnPalmLocal : Vector{};
    }
    for (int i = 0; i < rel.count; ++i)
    {
        CollisionDebug::Sweep& sw = rel.sweeps[i];
        sw.s -= body;
        sw.e -= body;
        sw.hitPos -= body;
    }
    rel.ms = GetTickCount();
    if (!rel.ms)
        rel.ms = 1;
    std::lock_guard<std::mutex> lk(m_CollisionDbgMutex);
    m_CollisionDbg = rel;
}

void VR::AddPushMarks(CollisionDebug& dbg) const
{
    for (const PushMark& m : m_PushMarks)
    {
        if (dbg.count >= CollisionDebug::kMaxSweeps)
            return;
        CollisionDebug::Sweep& sw = dbg.sweeps[dbg.count++];
        sw.s = m.at;
        sw.e = m.at + m.dir * 6.f;
        sw.kind = m.drag ? CollisionDebug::Drag : CollisionDebug::Push;
    }
}

// Body-relative HU; s, e = box centres; hit / n only on a hit.
std::string VR::CollisionDebugText() const
{
    CollisionDebug cd;
    {
        std::lock_guard<std::mutex> lk(m_CollisionDbgMutex);
        cd = m_CollisionDbg;
    }
    std::string fh;
    {
        std::lock_guard<std::mutex> lk(m_CollisionDbgMutex);
        for (int i = 0; i < 2; ++i)
        {
            const FreeHandDebug& d = m_FreeHandDbg[i];
            if (!d.ms || GetTickCount() - d.ms > 250)
                continue;
            char b[200];
            std::snprintf(b, sizeof(b), "collision_freehand %s at %.2f %.2f %.2f drawn %.2f %.2f %.2f moved %.1f boxes %d arm_blocked %d arm_holds_1s %d shoulder %.2f %.2f %.2f\n",
                i == 0 ? "left" : "right", d.target.x, d.target.y, d.target.z, d.proxy.x, d.proxy.y, d.proxy.z,
                (d.proxy - d.target).Length(), d.shape.n, d.armBlocked ? 1 : 0, d.armHolds, d.chest.x, d.chest.y, d.chest.z);
            fh += b;
        }
    }
    if (!cd.ms)
        return "collision none (no gun / crowbar wall check yet)\n" + fh;
    static const char* kKind[] = { "clear", "hit", "startsolid", "drawn", "hand", "handproxy", "arm", "lower", "push", "drag" };
    std::string t;
    char b[320];
    std::snprintf(b, sizeof(b), "collision %s model %s age_ms %lu block %d held %d lower %.2f turn %.1f traces %d us %.0f palm %.1f %.1f %.1f\n",
        cd.crowbar ? "crowbar" : "gun", cd.model[0] ? cd.model : "-",
        static_cast<unsigned long>(GetTickCount() - cd.ms), cd.block ? 1 : 0, cd.held ? 1 : 0, cd.lower, cd.turnDeg,
        cd.traces, cd.us, cd.palmLocal.x, cd.palmLocal.y, cd.palmLocal.z);
    t += b;
    for (int i = 0; i < cd.count && i < CollisionDebug::kMaxSweeps; ++i)
    {
        const CollisionDebug::Sweep& sw = cd.sweeps[i];
        const char* kind = (sw.kind >= 0 && sw.kind <= CollisionDebug::Drag) ? kKind[sw.kind] : "?";
        int n = std::snprintf(b, sizeof(b), "collision_sweep %d %s half %.2f s %.2f %.2f %.2f e %.2f %.2f %.2f len %.1f",
            i, kind, sw.half, sw.s.x, sw.s.y, sw.s.z, sw.e.x, sw.e.y, sw.e.z, (sw.e - sw.s).Length());
        if (sw.kind == CollisionDebug::Hit && n > 0 && n < static_cast<int>(sizeof(b)))
            std::snprintf(b + n, sizeof(b) - n, " hit %.2f %.2f %.2f n %.2f %.2f %.2f", sw.hitPos.x, sw.hitPos.y,
                sw.hitPos.z, sw.hitNormal.x, sw.hitNormal.y, sw.hitNormal.z);
        t += b;
        t += '\n';
    }
    return t + fh;
}

void VR::LogCollisionLines(const std::string& prefix, const std::string& text)
{
    size_t a = 0;
    while (a < text.size())
    {
        size_t e = text.find('\n', a);
        if (e == std::string::npos)
            e = text.size();
        Game::logMsg("%s: %s", prefix.c_str(), text.substr(a, e - a).c_str());
        a = e + 1;
    }
}


void VR::UpdateTripmineAim(const Vector& body)
{
    BMVR_PROF("vr UpdateTripmineAim");
    std::string key;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        key = m_VmClass.numpadKey;
    }
    bool valid = false;
    QAngle aim{};
    if (bmvr::g_TripmineFaceAim && key == "tripmine" && m_IsVREnabled && m_ControllerPoseValid && m_Game
        && m_Game->m_EngineTrace && body.LengthSqr() > 1.f)
    {
        // Out of the mine's back, as GetAimAngles: the gun hand's -up.
        Vector cf, cr, cu;
        QAngle::AngleVectors(GetRightControllerAbsAngle(), &cf, &cr, &cu);
        Vector dir = cu * -1.f;
        const Vector hand = ControllerTrackingToWorld(body, GunTrackPos());
        Vector eye{};
        if (VectorNormalize(dir) > 0.01f && hand.LengthSqr() > 1.f && m_Game->LocalPlayerEyePosition(eye))
        {
            // From a little behind the hand (held at the wall by the hand
            // box, it can sit right on it) to 48 units in front.
            C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
            C_BaseEntity* vm = m_Game->GetViewModelEntity();
            CTraceFilterSkipTwoEntities filter(player, vm, 0, CarriedPropClientEntity());
            Ray_t ray;
            ray.Init(hand - dir * 4.f, hand + dir * 48.f);
            CGameTrace tr{};
            tr.fraction = 1.f;
            m_Game->m_EngineTrace->TraceRay(ray, kGunWallMask, &filter, &tr);
            if (!tr.startsolid && tr.fraction < 1.f)
            {
                // Just short of the wall: the game's ray from its eye ends on it.
                Vector toWall = (tr.endpos + tr.plane.normal * 0.5f) - eye;
                if (VectorNormalize(toWall) > 0.01f)
                {
                    QAngle::VectorAngles(toWall, aim);
                    if (aim.x > 180.f) aim.x -= 360.f;
                    aim.x = std::clamp(aim.x, -89.f, 89.f);
                    aim.z = 0.f;
                    valid = true;
                }
            }
        }
    }
    static bool s_logged = false;
    if (valid && !s_logged)
    {
        s_logged = true;
        Game::logMsg("Tripmine: aimed from the game's eye onto the wall in front of the hand (%.1f, %.1f)", aim.x, aim.y);
    }
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    m_TripmineAimValid = valid;
    m_TripmineAim = aim;
}
void VR::UpdateGunWallBlock()
{
    BMVR_PROF("vr UpdateGunWallBlock");
    const DWORD now = GetTickCount();
    const float dt = (m_GunWallPrevMs != 0 && now > m_GunWallPrevMs)
        ? std::min(0.1f, (now - m_GunWallPrevMs) / 1000.f) : 0.011f;
    m_GunWallPrevMs = now;

    auto reset = [&]() {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        m_GunLowerDeg = 0.f;
        m_GunLowerAxis = Vector{};
        m_GunLowerShift = Vector{};
        m_GunLowerAmount = 0.f;
        m_GunWallTouching = false;
        m_GunWallPrevGrip = Vector{};
        m_HandProxy.valid = false;
        m_PushGunPrevValid = false;
        m_PushHandPrev[2].n = 0;
        m_SolidPoseValid = false;
    };

    const bool freeBar = ViewmodelIsCrowbar() && m_FreeBar.active;
    if (m_SolidPoseFreeBar && !freeBar)
    {
        m_SolidPoseFreeBar = false;   // its pose is about another point
        reset();
    }
    if (ViewmodelIsCrowbar())
    {
        m_PushHandPrev[2].n = 0;
        if (freeBar)
        {
            m_CrowbarWallPrevValid = false;
            if (!m_SolidPoseFreeBar)
                reset();
            UpdateFreeBarWallBlock(dt);
        }
        else
            UpdateCrowbarWallBlock(dt);
        return;
    }
    m_CrowbarWallPrevValid = false;

    std::string model;
    Vector body{};
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        model = m_LastViewmodelModel;
        body = BodyOrigin();
    }
    UpdateTripmineAim(body);
    if (ViewmodelIsSnark() || ViewmodelIsSatchel() || ThrownOrPlaced(model))
    {
        const bool handEligible = bmvr::g_WeaponCollision && m_IsVREnabled && m_ControllerPoseValid && m_Game
            && m_Game->m_EngineTrace && m_HasHeldWeapon && !GunOutOfSight() && !m_WeaponMenuOpen && !IsMenuUp()
            && !MenuGameplayBlocked() && body.LengthSqr() > 1.f;
        if (!handEligible)
        {
            reset();
            return;
        }
        UpdateThrowableHandBlock(body, dt);
        return;
    }
    m_PushHandPrev[2].n = 0;   // the grenade hand's (UpdateThrowableHandBlock)
    const bool eligible = bmvr::g_WeaponCollision
        && m_IsVREnabled && m_ControllerPoseValid && m_Game && m_Game->m_EngineTrace
        && m_HasHeldWeapon && !GunOutOfSight() && !m_WeaponMenuOpen && !IsMenuUp() && !MenuGameplayBlocked()
        && !m_ScopeZoomActive && !IsCrowbarEquipped() && !ViewmodelIsSnark() && !ViewmodelIsSatchel()
        && !ThrownOrPlaced(model) && body.LengthSqr() > 1.f;
    if (!eligible)
    {
        reset();
        return;
    }

    NpcsPassScope npcsPass(this);
    // The raw (unlowered) gun: the controller's aim point, and the muzzle as
    // drawn taken back through the current lowering. One lock = one pose.
    LARGE_INTEGER qpc0{}, qpcF{};
    QueryPerformanceCounter(&qpc0);
    m_WallTraceCount = 0;
    Vector pivot{}, rel{}, rawF{}, rawR{}, rawU{};
    float yaw = 0.f;
    bool pistol = false;
    WeaponSweepShape shape;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        pistol = m_VmClass.offhandPistol;
        Vector muzzle{};
        if (!TryGetVrMuzzleWorld(muzzle))
        {
            reset();
            return;
        }
        pivot = ControllerTrackingToWorld(body, GunTrackPosRaw());
        const Vector drawnCtrl = ControllerTrackingToWorld(body, GunTrackPos());
        rel = muzzle - drawnCtrl;
        Vector k{};
        float deg = 0.f;
        const bool lowered = GunLowerNow(k, deg);
        if (lowered)
            rel = VectorRotate(rel, k, -deg);
        BuildGunSweepShape(rel, drawnCtrl, lowered, k, deg, shape);
        GunBasisRaw(rawF, rawR, rawU);
        Vector cf{}, cr{}, cu{};
        QAngle::AngleVectors(GunTrackAngRaw(), &cf, &cr, &cu);
        shape.palm = PalmRel(cf, cr, cu);
        AddHandPart(cf, cr, cu, shape, true);
        yaw = PairYaw();
    }
    {
        std::lock_guard<std::mutex> lock(m_GunSmashLock);
        m_GunSmashParts.ms = GetTickCount64();
        m_GunSmashParts.pivot = pivot;
        m_GunSmashParts.shape = shape;
    }
    Vector dir = rel;
    const float barrelLen = VectorNormalize(dir);
    if (!(barrelLen > 2.f && barrelLen < 80.f) || !std::isfinite(barrelLen))
    {
        reset();
        return;
    }
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;

    C_BaseEntity* player = m_Game->GetLocalPlayerEntity();
    C_BaseEntity* vm = m_Game->GetViewModelEntity();
    HandWallFilter filter(this, player, vm, CarriedPropClientEntity());
    // The gun (model outline, or hand to muzzle) at hand, turned by deg about
    // axis. 0 clear, 1 hit, 2 hand in solid.
    auto barrelHit = [&](const Vector& hand, const Vector& axis, float deg, float* depth, Vector* normal = nullptr,
                         CollisionDebug* dbgOut = nullptr) -> int {
        return WeaponShapeHit(shape, hand, axis, deg, depth, normal, dbgOut);
    };
    const Vector eye = GetViewOrigin(body);
    const Vector chest = ShoulderPoint(body, bmvr::g_LeftHanded, scale);   // the gun hand's shoulder
    // Hand proxy: the drawn hand, held on this side of surfaces.
    Vector armNormal{};
    // The proxy follows the palm; proxy = the controller point it carries.
    const Vector palmRel = shape.palm;
    HandShape palmBox;
    palmBox.Add(palmRel, kHandHalf * CollisionScale());
    const bool through = bmvr::g_WeaponCollision && StepHandProxy(pivot, palmBox, chest, scale, armNormal, m_HandProxy);
    const Vector proxy = bmvr::g_WeaponCollision ? m_HandProxy.p : pivot;
    // A pose's hand must be reachable from the proxy without passing a surface.
    auto armBlocked = [&](const Vector& hand, Vector* hitPos, Vector* normal = nullptr) -> bool {
        Ray_t ray;
        ray.Init(proxy + palmRel, hand + palmRel, Vector(-kHandHalf, -kHandHalf, -kHandHalf),
            Vector(kHandHalf, kHandHalf, kHandHalf));
        CGameTrace tr{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kGunWallMask, &filter, &tr);
        if (tr.startsolid || !(tr.fraction < 1.f))
            return false;
        if (hitPos)
            *hitPos = tr.endpos;
        if (normal)
            *normal = tr.plane.normal;
        return true;
    };

    float depth = 0.f;
    Vector hitNormal{};
    CollisionDebug dbg;
    std::snprintf(dbg.model, sizeof(dbg.model), "%s", model.c_str());
    dbg.block = bmvr::g_WeaponCollision;
    const int hit0 = barrelHit(pivot, Vector{}, 0.f, &depth, &hitNormal, &dbg);
    const bool dbgDue = CollisionDebugDue(m_CollisionDbgDueMs[0]);
    if (dbgDue)
    {
        // The arm: chest to the hand the gun is drawn at (the proxy).
        CollisionDebug::Sweep& as = dbg.sweeps[dbg.count++];
        as.s = chest;
        as.e = proxy + palmRel;
        as.kind = ArmBlocked(as.s, as.e, kHandSolidHalf) ? CollisionDebug::Hit : CollisionDebug::Arm;
        if (bmvr::g_WeaponCollision && (proxy - pivot).LengthSqr() > 0.25f)
        {
            CollisionDebug::Sweep& ps = dbg.sweeps[dbg.count++];
            ps.s = ps.e = proxy + palmRel;
            ps.half = kHandHalf * CollisionScale();
            ps.kind = CollisionDebug::HandProxy;
        }
    }
    Vector pull = proxy - pivot;
    // Pushed down onto a table / low wall (surface facing up): lowering would
    // drive the gun further in. Rest on it instead (lift, below).
    const bool fromBelow = (hit0 == 1 && hitNormal.z > kUpFacing) || (through && armNormal.z > kUpFacing);
    const Vector base = proxy;
    LowerPose pose = pistol ? kPistolPose : kLongGunPose;
    // Long guns, low ready (user 2026-12-06): both hands down and in, the gun
    // hand less than the support hand, muzzle diagonally down past the
    // off-side foot (not straight down at the feet, which read as a turn
    // about the gun-hand wrist). Debug rows GUN LOWERING.
    if (!pistol)
        pose.dropM = std::clamp(bmvr::g_GunLowerDropCm, 0.f, 50.f) * 0.01f;
    const bool touching = hit0 == 1 || through;

    // Full lowered pose: muzzle toward the off-side foot (right hand -> left
    // foot), hands down a little and in toward the chest.
    Vector vf, vr, vu;
    GetViewBasis(&vf, &vr, &vu);
    vf.z = 0.f;
    vr.z = 0.f;
    if (VectorNormalize(vf) < 0.01f || VectorNormalize(vr) < 0.01f)
    {
        vf = Vector(dir.x, dir.y, 0.f);
        VectorNormalize(vf);
        vr = Vector(vf.y, -vf.x, 0.f);
    }
    const Vector inward = bmvr::g_LeftHanded ? vr : vr * -1.f;
    Vector lowDir{};
    const float eyeAboveFeet = eye.z - body.z;
    if (!pistol)
    {
        const float down = std::clamp(bmvr::g_GunLowerDownDeg, 10.f, 85.f) * 0.0174533f;
        const float in = std::clamp(bmvr::g_GunLowerInDeg, 0.f, 80.f) * 0.0174533f;
        lowDir = (vf * cosf(in) + inward * sinf(in)) * cosf(down) - Vector(0.f, 0.f, sinf(down));
    }
    else if (eyeAboveFeet > 20.f && eyeAboveFeet < 100.f)
        lowDir = Vector(eye.x, eye.y, body.z) + vf * 4.f + inward * 5.f - base;
    else
        lowDir = Vector(0.f, 0.f, -1.f) + vf * 0.15f + inward * 0.3f;
    VectorNormalize(lowDir);
    Vector axis = CrossProduct(dir, lowDir);
    const float fullDeg = acosf(std::clamp(dir.Dot(lowDir), -1.f, 1.f)) * 57.29578f * pose.turnScale;
    if (VectorNormalize(axis) < 0.01f)
    {
        axis = rawR * -1.f;   // straight up/down: turn muzzle-down about the gun's right
        VectorNormalize(axis);
    }
    Vector fullShift(0.f, 0.f, -pose.dropM * scale);
    {
        Vector toChest(chest.x - base.x, chest.y - base.y, 0.f);
        const float horiz = VectorNormalize(toChest);
        const float in = std::clamp(horiz - pose.keepM * scale, 0.f, pose.pullInM * scale);
        fullShift += toChest * in;
    }

    // Smallest amount of the lowered pose that clears the gun (and keeps the
    // hand on the chest's side): coarse steps, then bisect.
    auto clearAt = [&](float a) -> bool {
        const Vector hand = base + fullShift * a;
        if (a > 0.f && armBlocked(hand, nullptr))
            return false;
        return barrelHit(hand, axis, fullDeg * a, nullptr) == 0;
    };
    float want = 0.f;
    float baseDepth = depth;
    const int hitBase = through ? barrelHit(base, Vector{}, 0.f, &baseDepth) : hit0;
    // No normal = the barrel starts inside a wall (pistols nearly always: the
    // short barrel is past the surface before the first trace). That is the
    // head-on case, so it lowers (user 2026-12-06: the glock only went down,
    // never in, logged lower=0.00 depth=6.3 barrel=3.5 on every contact).
    // Unless the line through the middle of the gun is free: then only its thick outline is in a wall beside it. The MP5
    // aimed through a door gap went fully down at the frame (user 2026-12-28).
    auto pastIt = [&]() {
        Ray_t ray;
        const Vector h(kPastItHalf, kPastItHalf, kPastItHalf);
        ray.Init(base + shape.a[0], base + shape.b[0], h * -1.f, h);
        CGameTrace tr{};
        tr.fraction = 1.f;
        TraceRayProps(ray, kGunWallMask, &filter, &tr);
        return !tr.startsolid && !(tr.fraction < 1.f);
    };
    const bool noNormal = hitNormal.LengthSqr() <= 0.25f;
    const bool beside = bmvr::g_WeaponCollision
        && (noNormal ? hitBase == 1 && shape.fromModel && pastIt() : hitNormal.Dot(dir) >= -kFrontFacing);
    if (fromBelow)
        want = 0.f;                // resting on it: no lowering (lift below)
    else if (hitBase == 2)
        // Hand inside the wall: head-on, the full pose brings the hands in
        // (the solid pose keeps it on this side); else (table, railing) hold.
        want = beside ? m_GunLowerAmount : 1.f;
    else if (hitBase == 1 && beside)
        want = 0.f;                // under / beside the gun: just held (SolidPoseStep)
    else if (hitBase == 1)
    {
        want = 1.f;
        float blocked = 0.f;
        for (int i = 1; i <= kCoarseSteps; ++i)
        {
            const float a = static_cast<float>(i) / kCoarseSteps;
            if (clearAt(a))
            {
                float clear = a;
                for (int b = 0; b < kBisectSteps; ++b)
                {
                    const float mid = 0.5f * (blocked + clear);
                    if (clearAt(mid))
                        clear = mid;
                    else
                        blocked = mid;
                }
                want = std::min(1.f, clear + kClearMargin);
                break;
            }
            blocked = a;
        }
        // Not just the least that clears: pushing further in brings the gun
        // further into the relaxed pose (user 2026-12-06: walking into a wall
        // the MP5 kept its aim and only slid back, logged lower 0.06..0.20).
        want = std::max(want, std::clamp(baseDepth / (kLowerFullPushM * scale), 0.f, 1.f));
    }
    const float wantDeg = want * fullDeg;

    // Haptics: a knock on contact, scaled by hand speed; light ticks while
    // the barrel is pushed further in or slides.
    float speed = 0.f;
    if (m_GunWallPrevGrip.LengthSqr() > 1.f && dt > 0.f)
        speed = (pivot - m_GunWallPrevGrip).Length() / dt;
    m_GunWallPrevGrip = pivot;
    if (bmvr::g_WeaponCollision)
    {
        if (touching && !m_GunWallTouching && now - m_GunWallClearSinceMs >= kRearmMs)
        {
            const float knock = std::clamp(0.33f + speed / 300.f, 0.33f, 1.f);   // x the event's strength
            Buzz(bmvr::haptics::Ev::GunKnock, GunHandRole(), knock, 0.75f + 0.25f * knock);
            if (const auto off = SupportHandRole(); off != vr::TrackedControllerRole_Invalid)
                Buzz(bmvr::haptics::Ev::GunKnock, off, knock * 0.6f, 0.75f + 0.25f * knock);
            m_GunWallLastPulseMs = now;
            m_GunWallLastPulseDepth = depth;
        }
        else if (touching && m_GunWallTouching && now - m_GunWallLastPulseMs >= kScrapeMinMs
            && (fabsf(depth - m_GunWallLastPulseDepth) >= kScrapeStepHu || speed > 60.f))
        {
            Buzz(bmvr::haptics::Ev::GunScrape, GunHandRole());
            // Support hand on the gun: the slide ticks too (the first knock above already was).
            if (const auto off = SupportHandRole(); off != vr::TrackedControllerRole_Invalid)
                Buzz(bmvr::haptics::Ev::GunScrape, off, 0.67f);
            m_GunWallLastPulseMs = now;
            m_GunWallLastPulseDepth = depth;
        }
    }
    static float s_peakLower, s_peakDepth;
    if (touching)
    {
        s_peakLower = std::max(s_peakLower, m_GunLowerAmount);
        s_peakDepth = std::max(s_peakDepth, baseDepth);
    }
    if (!touching && m_GunWallTouching)
    {
        m_GunWallClearSinceMs = now;
        static DWORD s_endLogMs;
        if (now - s_endLogMs > 5000)
        {
            s_endLogMs = now;
            Game::logMsg("Gun wall contact end: %s peak lower=%.2f peak depth=%.1fHU", model.c_str(), s_peakLower, s_peakDepth);
        }
        s_peakLower = s_peakDepth = 0.f;
    }
    if (touching && !m_GunWallTouching)
    {
        static DWORD s_logMs;
        if (now - s_logMs > 5000)
        {
            s_logMs = now;
            Game::logMsg("Gun wall contact: %s depth=%.1fHU through=%d below=%d pistol=%d twohand=%d barrel=%.1fHU speed=%.0fHU/s lower=%.2f (%.0f/%.0fdeg) block=%d", model.c_str(),
                depth, through ? 1 : 0, fromBelow ? 1 : 0, pistol ? 1 : 0, m_TwoHandActive ? 1 : 0, barrelLen, speed, want, wantDeg, fullDeg, bmvr::g_WeaponCollision ? 1 : 0);
        }
    }

    if (!bmvr::g_WeaponCollision)
    {
        want = 0.f;
        pull = Vector{};
    }
    float cur = m_GunLowerAmount;
    if (want > cur)
        cur = std::min(want, cur + kLowerPerSec * dt);
    else
        cur = std::max(want, cur - std::clamp(bmvr::g_GunRaisePerSec, 0.5f, 20.f) * dt);
    if (cur < 0.001f)
        cur = 0.f;
    // Resistance from below: the pose as it will be drawn, lifted straight up
    // just enough that gun and arm stay on top of the surface. Follows the
    // surface each frame (no easing), so it feels solid.
    float lift = 0.f;
    if (bmvr::g_WeaponCollision)
    {
        const Vector up(0.f, 0.f, 1.f);
        const Vector hand0 = base + fullShift * cur;
        auto blockedFromBelow = [&](float h) -> int {   // 0 clear, 1 from below, 2 other
            const Vector hand = hand0 + up * h;
            Vector n{};
            const int bh = WeaponShapeHit(shape, hand, axis, fullDeg * cur, nullptr, &n, nullptr);
            if (bh == 1)
                return n.z > kUpFacing ? 1 : 2;
            if (bh == 2)
                return 1;   // hand inside the table top
            if (armBlocked(hand, nullptr, &n))
                return n.z > kUpFacing ? 1 : 2;
            return 0;
        };
        // Where the controller has it and clear there (hit0): nothing to lift.
        const bool asRaw = hit0 == 0 && !through && cur == 0.f && pull.LengthSqr() < 1e-4f;
        if (!asRaw && blockedFromBelow(0.f) == 1)
        {
            const float maxH = kMaxLiftM * scale;
            float blocked = 0.f, clear = -1.f;
            for (int i = 1; i <= kCoarseSteps; ++i)
            {
                const float h = maxH * i / kCoarseSteps;
                if (blockedFromBelow(h) != 1)
                {
                    clear = h;
                    break;
                }
                blocked = h;
            }
            if (clear < 0.f)
                lift = maxH;
            else
            {
                for (int b = 0; b < kBisectSteps + 1; ++b)
                {
                    const float mid = 0.5f * (blocked + clear);
                    if (blockedFromBelow(mid) != 1)
                        clear = mid;
                    else
                        blocked = mid;
                }
                lift = clear + kLiftMarginHu;
            }
        }
    }
    // The surface hold and the lift follow the surface (no easing); the pose eases.
    Vector shiftW = pull + fullShift * cur + Vector(0.f, 0.f, lift);
    Vector outAxis = axis;
    float outDeg = cur * fullDeg;
    bool held = false;
    if (bmvr::g_WeaponCollision)
    {
        // Solid gun: the wanted (lowered / lifted) pose is reached from last
        // frame's drawn pose without passing a surface; when lowering cannot
        // clear, the gun stops at the contact instead of clipping.
        // Props are solid here (not for the lowering above): the gun stops at
        // them and slides, and pushes them from there (user 2026-12-13: a gun
        // that passed props got them stuck on it and spinning).
        const HeldPropScope heldProp(this, GunHandIsLeft());
        Vector targetD = VectorRotate(dir, axis, outDeg);
        VectorNormalize(targetD);
        Vector drawnP{}, drawnD{}, n{};
        const Vector wanted = pivot + shiftW;
        {
            PropsSolidScope solidProps(this);
            CarrySolidPoseWithProp();
            SolidPoseWithHeldProp(dir, shape);
            held = SolidPoseStep(dir, shape, wanted, targetD, chest, scale, drawnP, drawnD, n);
        }
        // Against a door the other hand holds: a knock (a wall's is above, a prop's is its push).
        Vector doorN{};
        if (held && !touching && !m_GunWallTouching && now - m_GunWallClearSinceMs >= kRearmMs
            && HeldDoorFaceToward(drawnP + shape.palm, doorN) && fabsf(n.Dot(doorN)) > 0.7f)
        {
            const float knock = std::clamp(0.33f + speed / 300.f, 0.33f, 1.f);
            Buzz(bmvr::haptics::Ev::GunKnock, GunHandRole(), knock, 0.75f + 0.25f * knock);
            static int s_logs = 0;
            if (s_logs++ < 20)
                Game::logMsg("Gun stops at the held door: %s %.1f units from the controller, normal %.2f,%.2f,%.2f", model.c_str(),
                    (drawnP - wanted).Length(), n.x, n.y, n.z);
        }
        HeldWeaponPose hp;
        hp.targetAxis = axis;
        hp.targetDeg = outDeg;
        shiftW = drawnP - pivot;
        outAxis = CrossProduct(dir, drawnD);
        outDeg = acosf(std::clamp(dir.Dot(drawnD), -1.f, 1.f)) * 57.29578f;
        if (VectorNormalize(outAxis) < 0.001f)
        {
            outAxis = axis;
            outDeg = 0.f;
        }
        // Props: those the held gun rests on, or (drawn where the controller
        // has it) one that came into it.
        if (held)
        {
            hp.p = drawnP;
            hp.axis = outAxis;
            hp.deg = outDeg;
            hp.n = n;
            hp.target = wanted;
            PushPropsWithShape(shape, pivot, 1, GunHandRole(), &hp);
        }
        else if (shiftW.LengthSqr() < 0.01f && outDeg < 0.5f)
            PushPropsWithShape(shape, pivot, 1, GunHandRole(), nullptr);
        else
            m_PushGunPrevValid = false;
    }
    else
        m_PushGunPrevValid = false;
    // The barrel as it will be drawn, when that is not where the controller has it.
    if (shiftW.LengthSqr() > 0.01f || outDeg > 0.5f)
    {
        for (int i = 0; i < shape.n && dbg.count < CollisionDebug::kMaxSweeps; ++i)
        {
            CollisionDebug::Sweep& ds = dbg.sweeps[dbg.count++];
            const Vector p = pivot + shiftW;
            ds.s = p + (outDeg != 0.f ? VectorRotate(shape.a[i], outAxis, outDeg) : shape.a[i]);
            ds.e = p + (outDeg != 0.f ? VectorRotate(shape.b[i], outAxis, outDeg) : shape.b[i]);
            ds.half = shape.half[i] * CollisionScale();
            ds.kind = CollisionDebug::Drawn;
        }
    }
    AddPushMarks(dbg);
    QueryPerformanceCounter(&qpcF);
    {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        dbg.us = f.QuadPart ? static_cast<float>((qpcF.QuadPart - qpc0.QuadPart) * 1000000.0 / f.QuadPart) : 0.f;
    }
    dbg.traces = m_WallTraceCount;
    dbg.held = held;
    dbg.lower = cur;
    dbg.turnDeg = outDeg;
    if (dbgDue)
        StoreCollisionDebug(dbg, body);

    Vector shift = shiftW;
    YawRotate(shift, -yaw);

    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    // Axis in the raw gun basis: the draw rebuilds it from the same basis it
    // turns, so gun, hands and panel get the identical rotation.
    m_GunLowerAxis = Vector(outAxis.Dot(rawF), outAxis.Dot(rawR), outAxis.Dot(rawU));
    m_GunLowerAmount = cur;
    m_GunLowerDeg = outDeg;
    m_GunLowerShift = shift;
    m_GunWallTouching = touching || held;
}

// The gun hand at a surface (crowbar, throwables): a knock on contact scaled
// by hand speed, light ticks while it is pushed further in / slides. Reads
// m_GunWallTouching as last frame's contact: call before it is updated.
void VR::GunHandContactHaptics(bool touching, float depth, const Vector& grip, float dt, float strain, unsigned hands)
{
    auto buzz = [&](bmvr::haptics::Ev ev, float amp, float len, float hz = 0.f) {
        const unsigned on = hands ? hands : GunHandIsLeft() ? 1u : 2u;
        for (int h = 0; h < 2; ++h)
            if (on >> h & 1u)
                Buzz(ev, h ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand, amp, len, hz);
    };
    const DWORD now = GetTickCount();
    float speed = 0.f;
    if (m_GunWallPrevGrip.LengthSqr() > 1.f && dt > 0.f)
        speed = (grip - m_GunWallPrevGrip).Length() / dt;
    m_GunWallPrevGrip = grip;
    if (bmvr::g_WeaponCollision)
    {
        if (touching && !m_GunWallTouching && now - m_GunWallClearSinceMs >= kRearmMs)
        {
            const float knock = std::clamp(0.33f + speed / 300.f, 0.33f, 1.f);   // x the event's strength
            // A crowbar swing into the wall already buzzed as a hit: no second knock.
            // A bump is a bump, gun or crowbar (user 2026-12-14): the same as a gun's
            // (at most 0.6, under the weakest crowbar hit, 0.75).
            if (m_CrowbarHitHapticMs == 0 || now - m_CrowbarHitHapticMs > 150)
                buzz(bmvr::haptics::Ev::GunKnock, knock, 0.75f + 0.25f * knock);
            m_GunWallLastPulseMs = now;
            m_GunWallLastPulseDepth = depth;
        }
        // Pulled against what the bar is caught on: a creak every bit of the way, harder the further it is pulled, and
        // without a pause just before it comes loose.
        else if (touching && strain > 0.f)
        {
            if ((now - m_GunWallLastPulseMs >= kScrapeMinMs && fabsf(depth - m_GunWallLastPulseDepth) >= kStrainStepHu)
                || (strain > kStrainAlways && now - m_GunWallLastPulseMs >= kScrapeMinMs / 2))
            {
                buzz(bmvr::haptics::Ev::GunScrape, 1.f + 3.f * strain, 1.f + strain, 200.f - 110.f * strain);
                m_GunWallLastPulseMs = now;
                m_GunWallLastPulseDepth = depth;
            }
        }
        else if (touching && m_GunWallTouching && now - m_GunWallLastPulseMs >= kScrapeMinMs
            && (fabsf(depth - m_GunWallLastPulseDepth) >= kScrapeStepHu || speed > 60.f))
        {
            buzz(bmvr::haptics::Ev::GunScrape, 1.f, 1.f);
            m_GunWallLastPulseMs = now;
            m_GunWallLastPulseDepth = depth;
        }
    }
    if (!touching && m_GunWallTouching)
        m_GunWallClearSinceMs = now;
}

// Grenade, tripmine, satchel, snark in the gun hand (user 2026-12-12: those
// hands went through walls; the gun check skipped them, having no barrel,
// and the free-hand check skips the hand holding a weapon). The hand box
// the free hands use, with the thing held in it, kept on this side of
// surfaces and of what the arm would cross (StepHandProxy). The result goes
// out as the gun shift (no turn), so the game-drawn hand and what it holds
// move together, and a throw leaves from where the hand is drawn.
void VR::UpdateThrowableHandBlock(const Vector& body, float dt)
{
    Vector pivot{}, f{}, r{}, u{};
    float yaw = 0.f;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        pivot = ControllerTrackingToWorld(body, GunTrackPosRaw());
        QAngle::AngleVectors(GunTrackAngRaw(), &f, &r, &u);
        yaw = PairYaw();
    }
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;
    const Vector chest = ShoulderPoint(body, bmvr::g_LeftHanded, scale);
    // The hand as the game draws it, and what it holds as one box in it (a
    // grenade's size); without the joints the free hand's fallback box.
    HandShape hand;
    Vector joints[16];
    if (DrawnHandJoints(f, r, u, joints) && HandShapeFromJoints(joints, hand))
        hand.Add((joints[0] + joints[7] + joints[8] + joints[9]) * 0.25f, kHeldThingHalf * CollisionScale());
    else
    {
        hand.n = 0;
        hand.Add(f * 1.5f - u * 0.5f, 3.f * CollisionScale());
    }
    Vector normal{};
    // A hand: it stops at props and pushes them (vr_prop_push.cpp).
    PropsSolidScope solidProps(this);
    NpcBodiesScope npcBodies(this);
    const HeldPropScope heldProp(this, GunHandIsLeft());
    const bool blocked = StepHandAtHeldProp(pivot, hand, chest, scale, normal, m_HandProxy);
    PushPropsWithHandProxy(2, m_HandProxy.p, pivot, hand, GunHandRole());
    m_PushGunPrevValid = false;
    Vector pull = m_HandProxy.p - pivot;
    if (pull.LengthSqr() < 0.0025f || pull.LengthSqr() > 60.f * 60.f)
        pull = Vector{};
    const bool touching = blocked || pull.LengthSqr() > 0.25f;
    {
        CollisionDebug dbg;
        std::snprintf(dbg.model, sizeof(dbg.model), "%s", "throwable hand");
        dbg.block = true;
        for (int i = 0; i < hand.n; ++i)
        {
            CollisionDebug::Sweep& hs = dbg.sweeps[dbg.count++];
            hs.s = hs.e = pivot + pull + hand.at[i];
            hs.half = hand.half[i];
            hs.kind = touching ? CollisionDebug::HandProxy : CollisionDebug::HandTracked;
        }
        dbg.held = touching;
        StoreCollisionDebug(dbg, body);
    }
    GunHandContactHaptics(touching, pull.Length(), pivot, dt);
    if (touching && !m_GunWallTouching)
    {
        static DWORD s_logMs;
        const DWORD now = GetTickCount();
        if (now - s_logMs > 5000)
        {
            s_logMs = now;
            Game::logMsg("Throwable hand held at a surface: %.1f units from the controller, normal %.2f,%.2f,%.2f",
                pull.Length(), normal.x, normal.y, normal.z);
        }
    }
    YawRotate(pull, -yaw);
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    m_GunLowerAxis = Vector{};
    m_GunLowerDeg = 0.f;
    m_GunLowerAmount = 0.f;
    m_GunLowerShift = pull;
    m_GunWallTouching = touching;
    m_SolidPoseValid = false;
}

// The crowbar held by both hands or the off hand, as UpdateCrowbarWallBlock: one solid piece that stops, slides, catches and
// pushes props. About the leading hand's place on the bar instead of the gun controller (user 2027-01-01: held in both hands
// it did not always act on the world: only its two ends were kept back, along the bar, and no prop or door felt it).
void VR::UpdateFreeBarWallBlock(float dt)
{
    Vector body{};
    FreeBar b;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        body = BodyOrigin();
        b = m_FreeBar;
        m_FreeBar.regrip = false;
    }
    auto loose = [&]() {
        m_SolidPoseFreeBar = false;
        m_SolidPoseValid = false;
        m_PushGunPrevValid = false;
        m_GunWallTouching = false;
    };
    if (!b.held[b.lead])
    {
        loose();   // it lies, falls or is on its way to a hand
        return;
    }
    if (GunOutOfSight() || m_WeaponMenuOpen || IsMenuUp() || MenuGameplayBlocked() || body.LengthSqr() <= 1.f)
    {
        loose();   // stays where it is meanwhile
        return;
    }
    if (!bmvr::g_WeaponCollision || !m_IsVREnabled || !m_ControllerPoseValid || !m_Game || !m_Game->m_EngineTrace)
    {
        loose();
        DrawFreeBarAt(b.wantCentre, b.wantAxis, b.wantFace);
        return;
    }
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;
    const float at = b.at[b.lead];
    const Vector tDir = b.wantAxis;
    const Vector pivot = b.wantCentre + tDir * at;
    WeaponSweepShape shape;
    {
        // The mesh's own parts (BarBone's frame; x = kCrowbarX along the bone's x).
        const Vector y = b.wantFace * -1.f, x = CrossProduct(y, tDir);
        auto pt = [&](float py, float pz) { return x * kCrowbarX + y * (py - 1.5f) + tDir * (pz - at); };
        for (const CrowbarPart& part : kCrowbarParts)
        {
            shape.a[shape.n] = pt(part.ay, part.az);
            shape.b[shape.n] = pt(part.by, part.bz);
            shape.half[shape.n] = part.r;
            if (part.hook)
                shape.hookMask |= 1u << shape.n;
            ++shape.n;
        }
        // The fists round it.
        for (int h = 0; h < 2; ++h)
            if (b.held[h])
            {
                shape.a[shape.n] = tDir * (b.at[h] - at - 1.2f);
                shape.b[shape.n] = tDir * (b.at[h] - at + 1.2f);
                shape.half[shape.n++] = 0.9f;
            }
        shape.fromModel = true;
    }
    {
        // For broken windows (vr_glass_smash.cpp): from the leading hand's controller.
        Vector hand{};
        {
            std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
            hand = ControllerTrackingToWorld(body, b.lead ? m_PhysicalRightPosAbs : m_LeftControllerPosAbs);
        }
        std::lock_guard<std::mutex> lock(m_GunSmashLock);
        m_GunSmashParts.ms = GetTickCount64();
        m_GunSmashParts.pivot = hand;
        m_GunSmashParts.shape = shape;
        for (int i = 0; i < shape.n; ++i)
        {
            m_GunSmashParts.shape.a[i] += pivot - hand;
            m_GunSmashParts.shape.b[i] += pivot - hand;
        }
    }
    if (!m_SolidPoseFreeBar || b.regrip)
    {
        // Other hands on it: on from where it is drawn, no jump through what it rests on.
        m_SolidPoseFreeBar = true;
        m_SolidPoseP = b.centre + b.axis * at;
        m_SolidPoseD = b.axis;
        m_SolidPoseN = Vector{};
        m_SolidPoseValid = true;
        m_SolidPoseHeld = m_SolidPoseHooked = false;
        m_SolidPoseGlide = 0;
        m_SolidPoseProp = nullptr;
        m_PushGunPrevValid = false;
    }
    const Vector chest = ShoulderPoint(body, b.lead == 0, scale);
    const auto role = b.lead ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand;
    Vector drawnP{}, drawnD{}, normal{};
    m_WallTraceCount = 0;
    bool held = false;
    const HeldPropScope heldProp(this, b.lead == 0);
    {
        PropsSolidScope solidProps(this);
        CarrySolidPoseWithProp();
        SolidPoseWithHeldProp(tDir, shape);
        held = SolidPoseStep(tDir, shape, pivot, tDir, chest, scale, drawnP, drawnD, normal);
    }
    Vector axis = CrossProduct(tDir, drawnD);
    float turn = acosf(std::clamp(tDir.Dot(drawnD), -1.f, 1.f)) * 57.29578f;
    if (VectorNormalize(axis) < 0.001f)
        turn = 0.f;
    if (held)
    {
        HeldWeaponPose hp;
        hp.p = drawnP;
        hp.axis = axis;
        hp.deg = turn;
        hp.n = normal;
        hp.target = pivot;
        PushPropsWithShape(shape, pivot, 2, role, &hp);
    }
    else
        PushPropsWithShape(shape, pivot, 2, role, nullptr);
    DrawFreeBarAt(drawnP - drawnD * at, drawnD, turn != 0.f ? VectorRotate(b.wantFace, axis, turn) : b.wantFace);

    const unsigned hands = (b.held[0] ? 1u : 0u) | (b.held[1] ? 2u : 0u);
    const float pull = (drawnP - pivot).Length();
    const bool touching = held && (!m_SearchLate || m_GunWallTouching || normal.LengthSqr() > 0.25f);
    GunHandContactHaptics(touching, pull, pivot, dt,
        touching && m_SolidPoseHooked ? std::clamp(pull / (kCaughtPullM * scale), 0.01f, 1.f) : 0.f, hands);
    if (m_SolidPoseLetGo)
        Buzz(bmvr::haptics::Ev::GunKnock, role);
    if (touching && !m_GunWallTouching)
    {
        static DWORD s_logMs;
        const DWORD now = GetTickCount();
        if (now - s_logMs > 2000)
        {
            s_logMs = now;
            Game::logMsg("Free crowbar contact: hands=%u turn=%.0fdeg pull=%.1fHU normal=%.2f,%.2f,%.2f traces=%d",
                hands, turn, pull, normal.x, normal.y, normal.z, m_WallTraceCount);
        }
    }
    m_GunWallTouching = touching;
}

void VR::UpdateCrowbarWallBlock(float dt)
{
    (void)dt;
    auto reset = [&]() {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        m_GunLowerDeg = 0.f;
        m_GunLowerAxis = Vector{};
        m_GunLowerShift = Vector{};
        m_GunLowerAmount = 0.f;
        m_GunWallTouching = false;
        m_CrowbarWallPrevValid = false;
        m_PushGunPrevValid = false;
        m_HandProxy.valid = false;
        m_SolidPoseValid = false;
    };
    Vector body{}, startLocal{}, tipLocal{}, bone[4]{};
    DWORD drawnMs = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        body = BodyOrigin();
        // The whole bar, its own near end past the fist to the tip (user
        // 2026-12-01: from the hand only, pushing down led with the
        // unchecked end and went straight through).
        startLocal = m_DrawnCrowbarButtLocal;
        tipLocal = m_DrawnCrowbarTipLocal;
        std::copy(std::begin(m_DrawnCrowbarBone), std::end(m_DrawnCrowbarBone), std::begin(bone));
        drawnMs = m_DrawnCrowbarMs;
    }
    const bool eligible = bmvr::g_WeaponCollision && m_IsVREnabled && m_ControllerPoseValid && m_Game
        && m_Game->m_EngineTrace && !GunOutOfSight() && !m_WeaponMenuOpen && !IsMenuUp() && !MenuGameplayBlocked()
        && body.LengthSqr() > 1.f && drawnMs != 0 && GetTickCount() - drawnMs < 1000;
    if (!eligible)
    {
        reset();
        return;
    }

    // The bar where the real controller puts it (the drawn-bar locals are in
    // the drawn controller frame, which the transform moves rigidly).
    Vector pivot{}, cf{}, cr{}, cu{}, rawF{}, rawR{}, rawU{};
    float yaw = 0.f;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        pivot = ControllerTrackingToWorld(body, GunTrackPosRaw());
        QAngle::AngleVectors(GunTrackAngRaw(), &cf, &cr, &cu);
        GunBasisRaw(rawF, rawR, rawU);
        yaw = PairYaw();
    }
    const Vector relS = cf * startLocal.x + cr * startLocal.y + cu * startLocal.z;
    const Vector relT = cf * tipLocal.x + cr * tipLocal.y + cu * tipLocal.z;
    Vector tDir = relT;
    const float tipDist = VectorNormalize(tDir);
    if (!(tipDist > 4.f && tipDist < 80.f) || !std::isfinite(tipDist))
    {
        reset();
        return;
    }
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;

    // The crowbar (hand + bar) is one solid piece (user 2026-12-01: turning
    // the bar about a hand that kept moving forward only tilted the hand
    // while the rod slid through): SolidPoseStep.
    auto turnTo = [&](const Vector& d, Vector& axis) -> float {
        axis = CrossProduct(tDir, d);
        const float deg = acosf(std::clamp(tDir.Dot(d), -1.f, 1.f)) * 57.29578f;
        if (VectorNormalize(axis) < 0.001f)
        {
            axis = cu;
            return 0.f;
        }
        return deg;
    };
    const Vector chest = ShoulderPoint(body, bmvr::g_LeftHanded, scale);   // the gun hand's shoulder
    Vector drawnP{}, drawnD{}, normal{};
    WeaponSweepShape shape;
    {
        // The thin parts along the mesh, the claw's hook open (kCrowbarParts).
        Vector w[4];
        for (int c = 0; c < 4; ++c)
            w[c] = cf * bone[c].x + cr * bone[c].y + cu * bone[c].z;
        const float s = w[0].Length();
        if (s > 0.2f && s < 3.f)
        {
            auto pt = [&](float y, float z) { return w[0] * kCrowbarX + w[1] * y + w[2] * z + w[3]; };
            for (const CrowbarPart& part : kCrowbarParts)
            {
                shape.a[shape.n] = pt(part.ay, part.az);
                shape.b[shape.n] = pt(part.by, part.bz);
                shape.half[shape.n] = part.r * s;
                if (part.hook)
                    shape.hookMask |= 1u << shape.n;
                ++shape.n;
            }
            shape.fromModel = true;
        }
        else
        {
            shape.n = 1;
            shape.a[0] = relS;
            shape.b[0] = relT;
            shape.half[0] = kBarrelHalf;
        }
        shape.palm = PalmRel(cf, cr, cu);
        AddHandPart(cf, cr, cu, shape, false);
    }
    {
        // For what is left in a broken window (vr_glass_smash.cpp), as the guns.
        std::lock_guard<std::mutex> lock(m_GunSmashLock);
        m_GunSmashParts.ms = GetTickCount64();
        m_GunSmashParts.pivot = pivot;
        m_GunSmashParts.shape = shape;
    }
    LARGE_INTEGER qpc0{}, qpcF{};
    QueryPerformanceCounter(&qpc0);
    m_WallTraceCount = 0;
    bool held = false;
    const HeldPropScope heldProp(this, GunHandIsLeft());
    {
        // Props are solid for the bar as walls are (user 2026-12-13: props
        // the bar passed got stuck on it and spun).
        PropsSolidScope solidProps(this);
        CarrySolidPoseWithProp();
        SolidPoseWithHeldProp(tDir, shape);
        held = SolidPoseStep(tDir, shape, pivot, tDir, chest, scale, drawnP, drawnD, normal);
    }
    Vector axis{};
    const float turn = held ? turnTo(drawnD, axis) : 0.f;
    // Props the bar rests on get the controller's push past them
    // (vr_prop_push.cpp; a swing also hits them through the melee).
    if (held)
    {
        HeldWeaponPose hp;
        hp.p = drawnP;
        hp.axis = axis;
        hp.deg = turn;
        hp.n = normal;
        hp.target = pivot;
        PushPropsWithShape(shape, pivot, 2, GunHandRole(), &hp);
    }
    else
        PushPropsWithShape(shape, pivot, 2, GunHandRole(), nullptr);
    const Vector solidTip = held ? drawnP + drawnD * tipDist : pivot + relT;
    {
        static Vector s_last[2];
        const Vector tip[2] = { pivot + relT, solidTip };
        for (int i = 0; i < 2; ++i)
        {
            m_CrowbarTravel[i] += (tip[i] - s_last[i]).Length();
            s_last[i] = tip[i];
        }
    }
    // Debug view / snapshot / capture: the bar where the controller has it
    // (one extra trace), the hand, the arm and the bar as drawn.
    if (CollisionDebugDue(m_CollisionDbgDueMs[0]))
    {
        CollisionDebug dbg;
        dbg.crowbar = true;
        dbg.block = true;
        dbg.held = held;
        dbg.turnDeg = turn;
        std::snprintf(dbg.model, sizeof(dbg.model), "crowbar");
        QueryPerformanceCounter(&qpcF);
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        dbg.us = f.QuadPart ? static_cast<float>((qpcF.QuadPart - qpc0.QuadPart) * 1000000.0 / f.QuadPart) : 0.f;
        dbg.traces = m_WallTraceCount;
        WeaponShapeHit(shape, pivot, Vector{}, 0.f, nullptr, nullptr, &dbg);
        {
            CollisionDebug::Sweep& as = dbg.sweeps[dbg.count++];
            as.s = chest;
            as.e = (held ? drawnP : pivot) + shape.palm;
            as.kind = ArmBlocked(as.s, as.e, kHandSolidHalf) ? CollisionDebug::Hit : CollisionDebug::Arm;
        }
        if (held)
        {
            const bool t = turn != 0.f;
            for (int i = 0; i < shape.n && dbg.count < CollisionDebug::kMaxSweeps; ++i)
            {
                CollisionDebug::Sweep& ds = dbg.sweeps[dbg.count++];
                ds.s = drawnP + (t ? VectorRotate(shape.a[i], axis, turn) : shape.a[i]);
                ds.e = drawnP + (t ? VectorRotate(shape.b[i], axis, turn) : shape.b[i]);
                ds.half = shape.half[i] * CollisionScale();
                ds.kind = CollisionDebug::Drawn;
            }
        }
        AddPushMarks(dbg);
        StoreCollisionDebug(dbg, body);
    }
    const Vector pull = drawnP - pivot;
    // Only behind for lack of time (SearchLate), nothing met: no buzz.
    const bool touching = held && (!m_SearchLate || m_GunWallTouching || normal.LengthSqr() > 0.25f);
    // Haptics as the guns (user 2026-12-04: the crowbar on a railing gave no
    // buzz).
    GunHandContactHaptics(touching, pull.Length(), pivot, dt,
        touching && m_SolidPoseHooked ? std::clamp(pull.Length() / (kCaughtPullM * scale), 0.01f, 1.f) : 0.f);
    if (m_SolidPoseLetGo && bmvr::g_WeaponCollision)
        Buzz(bmvr::haptics::Ev::GunKnock, GunHandRole());
    if (touching && !m_GunWallTouching)
    {
        static DWORD s_logMs;
        const DWORD now = GetTickCount();
        if (now - s_logMs > 5000)
        {
            s_logMs = now;
            Game::logMsg("Crowbar wall contact: turn=%.0fdeg pull=%.1fHU normal=%.2f,%.2f,%.2f",
                turn, pull.Length(), normal.x, normal.y, normal.z);
        }
    }
    Vector shift = pull;
    YawRotate(shift, -yaw);
    std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
    m_GunLowerAxis = Vector(axis.Dot(rawF), axis.Dot(rawR), axis.Dot(rawU));
    m_GunLowerDeg = turn;
    m_GunLowerAmount = 0.f;
    m_GunLowerShift = shift;
    m_GunWallTouching = touching;
}
