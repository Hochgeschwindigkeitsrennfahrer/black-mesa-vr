#pragma once
#include "vr_clip_hand_poses.h"

#include <atomic>

// Manual magazines (VrMagReload): MP5, glock, crossbow, .357, the shotgun (pump + shells) and the RPG
// (rocket pushed into the tube from the front). State is shared between the
// input code (game thread, VR::UpdateMagReload) and the viewmodel draw
// (render thread, ApplyMagReloadBones in hooks.cpp), which moves the gun's
// own magazine and bolt/slide bones. Nothing new is drawn: the magazine in
// the hand is the gun's own magazine bone placed at the left hand.
// Black Mesa: Blue Shift ships its own viewmodels (other bones, mesh centres,
// clips, a single-shot crossbow) under the same names: Def() and
// ClipHandPose::Get() hand out the running game's numbers.
namespace ClipHandPose
{
    // The running game's baked poses: Blue Shift's own (vr_clip_hand_poses_bshift.h)
    // or Black Mesa's (vr_clip_hand_poses.h). Same ids.
    const Pose& Get(int id);
}

namespace MagReload
{
    enum : int
    {
        kLoaded = 0, // magazine in the gun
        kEmpty = 1,  // no magazine in the gun, trigger blocked
        kInHand = 2, // a fresh magazine in the left hand
        kDry = 3,    // fired empty: magazine still in, trigger blocked until a swap
    };
    enum : int
    {
        kWeaponNone = 0,
        kWeaponMp5 = 1,
        kWeaponGlock = 2,
        kWeaponShotgun = 3,
        kWeaponCrossbow = 4,
        kWeapon357 = 5,
        kWeaponRpg = 6,
        kWeaponCount = 7,
    };

    struct WeaponDef
    {
        const char* name;
        const char* magBone;   // magazine, rigid on its own bone
        const char* boltBone;  // charging handle (MP5) / slide (glock)
        int maxClip;
        float boltTravel;      // model units the bolt/slide moves back
        bool slideLocksBack;   // empty gun: slide held open until racked
        const char* emptyClick;
        const char* boltSound; // bolt/slide let go after a full pull
        // Mesh centres in the bone's own frame (from the model's vertices),
        // since the bone origins sit elsewhere on the gun.
        float magCenter[3];
        float boltCenter[3];
        // Tube-fed (shotgun): "magazine" = one shell, "bolt" = the pump,
        // "well" = the loading port on wellBone (not the shell's own pose).
        bool tube;
        const char* wellBone;
        float wellCenter[3];
        // Gun body bone: held at its idle pose while a stock clip is
        // scrubbed by the hands (nullptr = no scrubbing for this gun).
        const char* bodyBone;
        // Held shell / rocket length along its bone x (model units, from
        // the mesh): the shell is held by its base, the rocket by its body.
        float objLength = 0.f;
        // Magazine centre to its bottom along the gun's up axis (model
        // units, idle): its bottom goes to the bottom of the fist.
        float magBelowCentre = 0.f;
        // Below the well along the gun's up axis, the first entryCm count
        // as at the well (glock: the seated magazine is up in the grip).
        float entryCm = 0.f;
        // Stock clip the hands scrub (.357 cylinder), nullptr = none.
        const char* scrubSeq = nullptr;
        // .357 round bones (1..6) and, where a round is two bones, its tip
        // that rides it (Blue Shift: casing Shell%d + bullet Bullet%d).
        const char* roundBone = nullptr;
        const char* roundTip = nullptr;
        // Bone that moves with the bolt/pump (shotgun: Black Mesa's bolt with
        // its handle and slide, Blue Shift's action bar in the ejection port),
        // nullptr = none.
        const char* boltRider = nullptr;
        // Seat check: -1 = the magazine's whole turn against its seated
        // pose; 0..2 = only that bone axis (a round bolt can roll).
        int seatAxis = -1;
        // One round, no magazine (Blue Shift crossbow): the shot empties
        // the gun, a round from the hip goes straight in, the reload
        // button does nothing.
        bool singleShot = false;
        // Seated magazine pose in this body bone's frame (3x4 rows, model
        // units), nullptr = the pose the shown clip gives it. Blue Shift's
        // unloaded crossbow idle parks the bolt off the rail.
        const char* seatBody = nullptr;
        float seatRel[12] = {};
        // Magazine in the hand moved towards its top (cm): a pose that holds
        // it deep in the palm left it below the grip, against the gun fist.
        float handRaiseCm = 0.f;
        // Slide-in rail (bmvr::g_MagSlideIn): the magazine's travel into the
        // well from where its top meets the well's mouth to seated (model
        // units at scale 1); 0 = it snaps in near the well.
        float slideDepth = 0.f;
        // Rail direction: -1 = the seated magazine's axis that points up the
        // gun; 0..2 = this bone axis, the magazine coming from its - side;
        // 3 = drawn back along the gun from slideDepth in front of the seat
        // (Blue Shift's crossbow: the bolt nocks on the loose string and
        // pulling it back draws the string, as its own reload clip does).
        int slideAxis = -1;
        // How far in (0..1 of slideDepth) it seats, held or let go, and how
        // far (deg) it may be tilted off the well's axis to lock on. The MP5
        // went home in the air at 25 % and only took a magazine held straight
        // (user 2026-12-01: its curved magazine is rocked in).
        float slideSeat = 0.25f;
        float slideConeDeg = 25.f;
        // > 0: the magazine locks onto the rail when its top is within this
        // many cm of the well's mouth (slideDepth below its seated top) and it
        // is turned at most slideConeDeg from its seated pose, from any
        // approach; the hand then pushes it the rest of the way (MP5, user
        // 2026-12-01).
        float tipSnapCm = 0.f;
        // Ejected: how far (cm) it slides out of the well riding the gun before
        // it falls free; 0 = slideDepth (6-12 cm). The crossbow's rail is a
        // short straight push into a deep well: on it the magazine went free
        // still inside the gun and fell through its side (user 2026-12-20).
        float ejectCm = 0.f;
    };
    // The running game's numbers for the held gun's own model: BaseDef(), with
    // the parts its model lacks taken out (RigFlags).
    const WeaponDef& Def(int weapon);
    // Black Mesa's (or Blue Shift's) numbers, as tuned on their own v_*.mdl.
    const WeaponDef& BaseDef(int weapon);

    // A gun model without a part BaseDef() names (a weapon pack's own model,
    // e.g. Juniez's Classic Weapons Pack, Workshop 2332773947: its MP5 has no
    // charging handle bone Bolt_New, its crossbow's cocking knob is part of
    // the slider, slider_export_bone, with no "handle" bone). Read from the
    // drawn model's bones by the viewmodel draw (NoteReloadRig, hooks.cpp):
    // bits 0..7 = kRig* flags, bits 8..15 = the weapon they were read for.
    enum : unsigned
    {
        kRigNoBolt = 1u,      // no bolt / slide / handle: nothing to rack
        kRigXbowSlider = 2u,  // crossbow: the string is drawn by the slider's knob
        kRigClassicShotgun = 4u, // Juniez's Classic Weapons Pack shotgun: its own loading port
        kRigClassicRpg = 8u,     // the same pack's RPG: a rocket half as long, held by its nose
    };
    extern std::atomic<unsigned> g_RigFlags;
    inline unsigned RigFlags(int weapon)
    {
        const unsigned v = g_RigFlags.load(std::memory_order_relaxed);
        return ((v >> 8) & 0xffu) == static_cast<unsigned>(weapon) ? (v & 0xffu) : 0u;
    }

    // Game thread -> draw.
    extern std::atomic<int> g_Weapon;      // weapon the state below is for
    // Gun put away with empty hands (still the game's active weapon), else
    // kWeaponNone: its stock reload clips stay hidden too, or the game's own
    // refill played their shell / cylinder sounds (user 2026-11-27).
    extern std::atomic<int> g_HolsteredWeapon;
    extern std::atomic<int> g_State;
    extern std::atomic<bool> g_SlideLocked; // draw the slide/bolt held back
    // Held back = this fraction of boltTravel: almost fully, so a short pull
    // still moves it (glock fired dry).
    constexpr float kSlideHeldBack = 0.9f;
    // MP5: the hand's lift (cm) at full back that turns the charging handle
    // all the way up into its notch (and down out of it).
    constexpr float kMp5NotchLiftCm = 2.5f;
    extern std::atomic<bool> g_BoltGrab;    // left grip holds the bolt/slide
    // MP5 / crossbow: the hand that seated the magazine still holds it (grip kept
    // held, user 2026-12-01); the gun's own left hand is drawn on it.
    extern std::atomic<bool> g_MagHold;
    // The hold came from seating it with the grip still held: no pull-out
    // until the grip opens and takes it again (it flapped in and out).
    extern std::atomic<bool> g_MagHoldFromSeat;
    // +1 each time a hold on the seated magazine starts (the draw code starts
    // its pull measurement on a change; it cannot see every hold end).
    extern std::atomic<unsigned> g_MagHoldSerial;
    // Draw -> game: the held seated magazine broke out of its latch / was
    // pushed back into it (GetTickCount, for the click and the buzz).
    extern std::atomic<unsigned> g_MagUnlatchMs;
    extern std::atomic<unsigned> g_MagRelatchMs;
    // Game -> draw: the action just cycled; the slide / handle goes home
    // while the hand stays on it (the stroke restarts from the hand).
    extern std::atomic<bool> g_BoltRearm;
    // Draw -> glove draw: while a magazine / bolt rides its rail, the left
    // glove is moved by this (world units) so it stays on it instead of the
    // controller (user 2026-12-01); g_GloveShiftMs = when it was last set.
    extern std::atomic<float> g_GloveShift[3];
    extern std::atomic<unsigned> g_GloveShiftMs;
    // The gun's axes as drawn (forward, right, up: 9 floats, world) and
    // whether the off hand holds the Black Mesa crossbow's handle: the glove
    // then keeps the turn it had on the gun when it took hold.
    extern std::atomic<float> g_GunAxes[9];
    extern std::atomic<bool> g_GloveLockTurn;
    // Blue Shift crossbow bolt on its rail: the glove keeps the turn it had on
    // the gun when the bolt locked on (g_GunAxes), turned about the bolt's grip
    // point (controller frame, as g_LeftPalmLocal); g_GloveRailTurnMs = when
    // last set (0 = off).
    extern std::atomic<float> g_GloveRailPivot[3];
    // Where that grip point goes on the gun (world, mirrored as drawn): the
    // game-drawn hand's anchor (EngineOffHand::kGunMag).
    extern std::atomic<float> g_GloveRailTarget[3];
    extern std::atomic<unsigned> g_GloveRailTurnMs;
    // The crossbow lever's grip point (world, as drawn) while the off hand
    // holds it: the glove pass puts its pinch there after its turn lock.
    extern std::atomic<float> g_HandleTarget[3];
    extern std::atomic<unsigned> g_HandleTargetMs;
    // The lever knob's axis (world, as drawn): the fist's grip tunnel is
    // turned onto it.
    extern std::atomic<float> g_HandleAxis[3];
    // GetTickCount() of the last shell pushed into the shotgun (its guide
    // stays on between shells while reloading).
    extern std::atomic<unsigned> g_ShellInMs;
    // Draw -> game (MP5 charging handle, HK slap): how far (cm) the hand
    // holding the handle has moved up the gun since it took it (a flick up
    // at the back locks it in the notch), and a fast strike of the free hand
    // on a locked handle (slaps it home).
    extern std::atomic<float> g_BoltLiftCm;
    extern std::atomic<bool> g_BoltSlap;
    extern std::atomic<bool> g_NeedRack;    // chamber empty: the bolt/slide is grabbable
    extern std::atomic<unsigned> g_DropTick; // a magazine left the gun/hand at this GetTickCount
    extern std::atomic<int> g_DropFrom;     // 0 = from the gun, 1 = from the hand
    extern std::atomic<unsigned> g_357EjectTick; // .357 cylinder open: old bullets fall out from here
    extern std::atomic<bool> g_EjectedEmpty;    // the magazine that left the gun (or the hand) last had no rounds
    extern std::atomic<int> g_HandRounds;       // in the one in the hand; kFullMag = a full one
    inline constexpr int kFullMag = 99;
    // How fast one falls (units/s^2). The game's props fall with 600, which looked heavy; 386 as real things do looked too
    // light (user 2026-12-28).
    inline constexpr float kItemFallGravity = 500.f;
    extern std::atomic<int> g_DisplayClip;  // ammo HUD count while on (-1 = the game's)
    // Added to the HUD reserve: shotgun shells the game's background reload
    // already took into its tube that the hands have not loaded yet (they
    // still come off the hip), so the reserve does not drop by a tube's worth
    // when the gun runs dry (user 2026-11-19). 0 for every other gun.
    extern std::atomic<int> g_DisplayReserveExtra;
    extern std::atomic<int> g_DisplayReserve;       // the reserve that goes on top of
    extern std::atomic<uint32_t> g_DisplayGun;      // the gun these three are for (client handle)

    // Stock clip scrubbed by the hands: sequence label + cycle, frozen (the
    // gun body is held at its idle pose so only the moving parts animate).
    extern std::atomic<const char*> g_ScrubSeq; // nullptr = not scrubbing
    extern std::atomic<float> g_ScrubCycle;
    // Set by the viewmodel code when a scrub (or the debug hold) is applied.
    extern std::atomic<bool> g_ScrubActive;

    // Draw -> game thread.
    extern std::atomic<bool> g_NearWell;   // magazine in the hand is at the well
    extern std::atomic<unsigned> g_ShellGrabs; // shotgun shells taken in the hand so far: each starts its own way into the port
    extern std::atomic<float> g_SeatDistCm;   // last magazine -> well distance (cm)
    extern std::atomic<float> g_SeatAngleDeg; // last magazine angle off its seated pose
    extern std::atomic<bool> g_NearBolt;   // left hand is at the bolt/slide
    // Hand distance to the bolt/slide over its grab radius (< 1 = in reach,
    // 9 = no bolt), and to the two-hand grip spot over its grab zone (same
    // scale). A squeeze where both reach takes the nearer one (BoltWins).
    extern std::atomic<float> g_BoltScore;
    extern std::atomic<float> g_SupportScore;
    // A rack that is not needed (or a seated magazine) takes the squeeze only
    // well inside its reach, and inside the grip zone only when much nearer
    // than the grip spot (user 2026-12-01: the MP5 handle took squeezes
    // meant for the handguard).
    // Black Mesa crossbow not drawn yet (g_NeedRack): its handle takes a
    // squeeze anywhere near it, before the grip spot (user 2026-12-02: the
    // two fought over the hand).
    inline bool XbowHandleFirst()
    {
        return g_Weapon.load(std::memory_order_relaxed) == kWeaponCrossbow
            && g_NeedRack.load(std::memory_order_relaxed)
            && g_BoltScore.load(std::memory_order_relaxed) < 1.8f;
    }
    // The off hand's squeeze belongs to the gun: it holds the handle / bolt
    // or a seated magazine, or a handle / bolt that needs drawing is within
    // reach (g_BoltScore, set every frame, so before the squeeze's edge
    // reaches either side). The off hand's gesture slots then
    // do nothing (user 2026-12-18: the crossbow handle taken by the forehead
    // also turned the flashlight on). Defined below g_SqueezeSpent.
    inline bool OffHandSqueezeIsGuns();
    // A bolt / handle that needs racking (MP5 right after a magazine): the
    // nearer of it and the grip spot takes the squeeze. Was: anywhere in the
    // (large) bolt zone the bolt took it and the grip could not be taken at
    // all until the gun was racked (user 2026-12-03: no two-hand grip right
    // after a reload).
    inline bool RackWins()
    {
        const float b = g_BoltScore.load(std::memory_order_relaxed);
        const float s = g_SupportScore.load(std::memory_order_relaxed);
        return b < 1.f && (s >= 1.f || b < s);
    }
    inline bool BoltWins()
    {
        const float b = g_BoltScore.load(std::memory_order_relaxed);
        const float s = g_SupportScore.load(std::memory_order_relaxed);
        return b < 0.7f && (s >= 1.f || b < 0.5f * s);
    }
    // MP5: hand to the seated magazine over its grab reach (same scale, 9 =
    // none). A squeeze there holds the magazine (g_MagHold) when it is
    // nearer than the grip spot and the handle.
    extern std::atomic<float> g_MagScore;
    inline bool MagWins()
    {
        const float m = g_MagScore.load(std::memory_order_relaxed);
        const float s = g_SupportScore.load(std::memory_order_relaxed);
        // In its zone (glock floor plate, inside the cupping grip spot under
        // the grip, user 2026-12-02: the grip kept winning): the magazine.
        if (m < 1.f)
            return m < g_BoltScore.load(std::memory_order_relaxed);
        return m < 0.8f && (s >= 1.f || m < 0.5f * s)
            && m < g_BoltScore.load(std::memory_order_relaxed);
    }
    // Draw -> game: the held seated magazine was pulled down out of the well.
    extern std::atomic<bool> g_MagPulled;
    // The off hand's current squeeze already did something (took or let go
    // of the gun, took a handle / bolt / seated magazine): nothing else takes
    // it; cleared once the grip is let go (below 0.20). One press = one action
    // (user 2026-12-06: the toggle-grip press that let go of the crossbow
    // briefly took its handle through the 0.4 s grab grace).
    extern std::atomic<bool> g_SqueezeSpent;
    // An ejected magazine still falling (draw -> game): the off hand's distance to it over the reach it is caught in, when that
    // was drawn and of which eject (g_DropTick). A squeeze there catches it, wherever the gun is.
    extern std::atomic<float> g_FallScore;
    extern std::atomic<unsigned> g_FallMs, g_FallTick;
    inline constexpr float kFallReachCm = 13.f;
    // The off hand is about there: its squeeze waits for the magazine, the gun's grip and things behind it come after.
    bool FallingMagNear(float within = 1.6f);
    inline bool OffHandSqueezeIsGuns()
    {
        if (g_Weapon.load(std::memory_order_relaxed) == kWeaponNone)
            return false;
        return FallingMagNear() || g_BoltGrab.load(std::memory_order_relaxed) || g_MagHold.load(std::memory_order_relaxed)
            || XbowHandleFirst() || (g_NeedRack.load(std::memory_order_relaxed) && RackWins());
    }
    // The hands reload this gun (in the hand or put away with empty hands):
    // the game's own reload of it is a silent refill.
    inline bool HandsReload(int weapon)
    {
        return weapon != kWeaponNone
            && (g_Weapon.load(std::memory_order_relaxed) == weapon
                || g_HolsteredWeapon.load(std::memory_order_relaxed) == weapon);
    }
    extern std::atomic<float> g_BoltPull;  // 0..1 of boltTravel while grabbed
    // RPG: the rocket in the hand is on the tube axis in front of the muzzle
    // (0 = just engaged at the muzzle .. 1 = seated), -1 = not in the tube.
    extern std::atomic<float> g_RpgInsert;
    // Magazine on its slide-in rail (WeaponDef::slideDepth): 0 = top at the
    // well's mouth .. 1 = seated; -1 = not on the rail.
    extern std::atomic<float> g_MagSlide;

    // Glove draw -> viewmodel draw: centre of the drawn left fist in the
    // left controller's frame (forward, right, up; game units) and when it
    // was last written (GetTickCount, 0 = never). The magazine/shell in the
    // hand sits there, so it follows the glove's own pose offsets and size.
    extern std::atomic<float> g_LeftPalmLocal[3];
    extern std::atomic<unsigned> g_LeftPalmMs;
    // Point between the drawn left thumb and index (distal joints), same
    // frame as g_LeftPalmLocal: where a pinched shotgun shell is held.
    extern std::atomic<float> g_LeftPinchLocal[3];
    extern std::atomic<unsigned> g_LeftPinchMs;
    // VrClipHandPose: the reload-clip hand pose (ClipHandPose::Id) the left
    // glove drew last, when (GetTickCount), and Black Mesa's L_Wrist frame on
    // that glove in the same controller frame as g_LeftPalmLocal (rows =
    // forward, right, up; columns = the wrist's x, y, z axes, unit length,
    // then its origin) plus game units per viewmodel model unit at the
    // glove's size. The held magazine is placed from it.
    // Fist tunnel of the drawn left glove, same controller frame: centre
    // (0..2) and unit knuckle-line direction pinky -> index (3..5).
    extern std::atomic<float> g_LeftTunnelLocal[6];
    extern std::atomic<unsigned> g_LeftTunnelMs;
    extern std::atomic<int> g_LeftClipPose;
    extern std::atomic<unsigned> g_LeftClipMs;
    extern std::atomic<float> g_LeftClipWrist[12];
    extern std::atomic<float> g_LeftClipUnit;
    // How far the left glove is eased off its clip wrist this frame (world):
    // the glove shift fading out and the ease back from the gun's own hand.
    // A magazine pulled out by hand rides it (user 2026-12-02: it popped out
    // of the hand and back in). A shift still held (a magazine on its rail)
    // is not in it: that is placed from the rail, not from the hand.
    extern std::atomic<float> g_LeftClipEase[3];
    // Which reload-clip hand pose the left glove should take now
    // (ClipHandPose::Id, -1 = none): magazine in the hand, MP5 bolt or
    // glock slide held.
    int WantedClipHandPose();
    // The reload-clip pose for this weapon's magazine/loader/shell in the hand (-1 = none).
    int InHandClipPose(int weapon);
    // GetTickCount of the last viewmodel draw that showed the gun's own
    // left hand as the support hand (VrSupportHandLock): the glove skips it.
    extern std::atomic<unsigned> g_SupportHandFromGunMs;
    // World position of the gun's own (kept) left wrist while it is drawn as
    // the support hand; the glove starts there when it comes back and eases
    // onto the controller (user 2026-12-02: it teleported back).
    extern std::atomic<float> g_KeptWrist[3];
    extern std::atomic<unsigned> g_KeptWristMs;
    // Tau / gluon held by the side handle: how far the drawn handle is from
    // where the glove was put on it (their fire / charge clips shake the
    // gun); the glove follows it.
    extern std::atomic<float> g_SupportShift[3];
    extern std::atomic<unsigned> g_SupportShiftMs;
    // Black Mesa crossbow: its bolt on the string is shown (string drawn on a
    // magazine with bolts); game -> viewmodel draw (dart_live bodygroup).
    extern std::atomic<bool> g_XbowDart;
    // The hand on a Glock magazine going in (vr_mag_palm.h): its wrist in the controller's frame (3x4 rows, forward /
    // right / up; unreflected, as g_LeftClipWrist) and how far it has opened from the pinch to the flat palm (0..1).
    // Magazine draw -> glove draw.
    extern std::atomic<float> g_PalmWrist[12];
    extern std::atomic<float> g_PalmOpen;
    extern std::atomic<unsigned> g_PalmMs;
    bool PalmOnMag();
    // Tau / gluon held by the side handle: Black Mesa's own left wrist on
    // the drawn gun (3x4 rows, world, unreflected); the glove takes its
    // place and turn (as the flat game's hand holds it).
    extern std::atomic<float> g_XenWrist[12];
    extern std::atomic<unsigned> g_XenWristMs;
    // The crossbow's string is drawn by hand: Black Mesa's cocking lever
    // ("handle"), Blue Shift's slider knob ("slider_export_bone", after its
    // one bolt is on the loose string).
    inline bool StringDrawn(const WeaponDef& d)
    {
        return d.boltBone && d.name && d.name[0] == 'c' && d.name[1] == 'r'; // "crossbow"
    }
    // The satchel radio (detonator) draws: EngineOffHand::SatchelRadioOut.
    // GetTickCount of the last satchel bag draw (hung from the left glove):
    // the left glove closes into a fist round its top while it is drawn.
    extern std::atomic<unsigned> g_SatchelBagMs;
    // Gun's own hands as drawn (viewmodel R_Wrist / L_Wrist bone-to-world,
    // 3x4 rows, after every bone edit) and when (GetTickCount, 0 = never):
    // the glove renderer caps their open HEV cuffs there.
    extern std::atomic<float> g_GunWrist[2][12];
    extern std::atomic<unsigned> g_GunWristMs[2];
    // The crossbow's "bone_scope" as drawn (x forward, y up), for the picture
    // on its lens; when = GetTickCount, 0 = never.
    extern std::atomic<float> g_ScopeBone[12];
    extern std::atomic<unsigned> g_ScopeBoneMs;
    // Arm bones as drawn (BmHands::kArmCapBones order, same publish as
    // g_GunWrist): the arm caps are skinned to them. Bit j = bone found.
    extern std::atomic<float> g_GunArmBones[2][5][12];
    // The drawn gun is Black Mesa's own model in Blue Shift (guard arms):
    // no arm / cuff caps, they are cut from Blue Shift's own sleeves.
    extern std::atomic<bool> g_GunArmsForeign;   // [side 0 left][bone][3x4]
    extern std::atomic<unsigned> g_GunArmMask[2];
    // GetTickCount of the last input frame with the detonate trigger held
    // (satchel hands): the radio's own thumb is drawn on the button at once,
    // the game's detonate clip only arrives a few frames after the blast.
    extern std::atomic<unsigned> g_DetonateHeldMs;
    // Shotgun pump back stroke: a spent hull flies out of the ejection port
    // (GetTickCount, 0 = none).
    extern std::atomic<unsigned> g_EjectTick;
    // Game -> draw: a live round racked out of a glock / MP5 (its magazine's
    // top round bone flies out of the ejection port).
    extern std::atomic<unsigned> g_RoundEjectTick;
    // The floor under the gun (world z) when rounds last left it, set before
    // their tick; kNoRoundFloor = none found (the player's feet then).
    constexpr float kNoRoundFloor = -1e9f;
    extern std::atomic<float> g_RoundFloorZ;
    // Trigger pulls on a gun fired dry since it ran dry (the magazine guide
    // shows from the second).
    extern std::atomic<int> g_DryClicks;
    // GetTickCount() when the hand last let go of a slide / handle.
    extern std::atomic<unsigned> g_BoltGrabEndMs;
    // Black Mesa's glock (no round bone): the flying round's bone-to-world
    // matrix (3x4 rows, as drawn), drawn by the glove pass while recent.
    extern std::atomic<float> g_RoundWorld[12];
    extern std::atomic<unsigned> g_RoundWorldMs;

    // Frag grenade pin (VrGrenadePin). Game thread -> draw: state; draw ->
    // game thread: left fist at the ring, how far the pin has been pulled.
    enum : int { kPinIn = 0, kPinHeld = 1, kPinPulledInHand = 2, kPinDropped = 3 };
    extern std::atomic<bool> g_PinWeapon;   // the frag grenade is drawn with the feature on
    extern std::atomic<int> g_PinState;
    extern std::atomic<unsigned> g_PinDropTick;
    extern std::atomic<bool> g_PinNear;
    extern std::atomic<float> g_PinPull;    // since the grab; 1 = the pin is out
    extern std::atomic<bool> g_PinThrown;   // set by the frag spawn hook: next grenade has its pin

    // Shotgun: the attached support hand holds the pump and works it (toggle
    // hold: no squeeze needed; hold mode: while the grip is held).
    bool PumpFollowsSupportHand();
}
