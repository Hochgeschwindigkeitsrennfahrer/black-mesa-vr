#include "bmvr_cvars.h"
#include "bmvr_flags.h"
#include "game.h"

#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "bmvr_seh.h"

// No Source SDK here, so a ConVar is built by cloning an existing client.dll
// ConVar and patching its fields. Layout (BM, Alien Swarm-era tier1; the same
// offsets Game::SetConVarInt writes):
//   0x00 ConCommandBase vtable   0x04 m_pNext   0x08 m_bRegistered
//   0x0C m_pszName   0x10 m_pszHelpString   0x14 m_nFlags
//   0x18 IConVar vtable   0x1C m_pParent   0x20 m_pszDefaultValue
//   0x24 m_pszString   0x28 m_StringLength   0x2C m_fValue ^ this
//   0x30 m_nValue ^ this   0x34 m_bHasMin   0x38 m_fMinVal
//   0x3C m_bHasMax   0x40 m_fMaxVal   0x44 change callbacks (CUtlVector)
// The cloned vtables are client.dll's tier1 code: the console and the
// options dialog set our values through it, and its GetDLLIdentifier makes
// the engine unregister our cvars together with client.dll's at shutdown.
// m_pszString points at our own buffer with a capacity the short values
// never exceed, so tier1 never reallocates or frees it.

namespace bmvr
{
    namespace
    {
        constexpr size_t kCloneBytes = 0x58;
        constexpr size_t kObjBytes = 0x80;
        constexpr int kStrCap = 64;
        // ICvar (VEngineCvar004 on BM): RegisterConCommand.
        constexpr int kICvarRegisterConCommand = 9;
        // ConCommandBase::GetName: slot 6 (2013 layout), 4 on 2007 builds
        // (same probe as Game's ConVarGetName).
        constexpr int kGetNameSlots[] = { 6, 4 };

        enum class Kind { Bool, Float };

        struct VrCvar
        {
            const char* name;
            const char* help;
            Kind kind;
            float minVal;
            float maxVal;
            bool* boolTarget;
            float* floatTarget;
            alignas(8) uint8_t obj[kObjBytes];
            char str[kStrCap];
            char def[kStrCap];
            float lastSeen;
        };

        VrCvar g_Cvars[] = {
            { "bmvr_mc_frame_reset", "VR: MulticoreMode resets per-frame eye/pose flags at the game thread's frame end (0 = at the render thread's Present, skips frames when it lags)",
              Kind::Bool, 0.f, 1.f, &g_McFrameReset, nullptr },
            { "bmvr_pose_flags_noblink", "VR: pose valid flags never blink off during a tracking update (0 = old: laser could start at the eye for a frame)",
              Kind::Bool, 0.f, 1.f, &g_PoseFlagsNoBlink, nullptr },
            { "bmvr_crouch_hold", "VR: right stick down crouches only while held (0 = each push toggles)",
              Kind::Bool, 0.f, 1.f, &g_CrouchStickHold, nullptr },
            { "bmvr_stick_jump_crouch", "VR: how far the right stick goes up/down before it jumps/crouches (0.3..0.95)",
              Kind::Float, 0.3f, 0.95f, nullptr, &g_StickJumpCrouchThreshold },
            { "bmvr_stick_jump_crouch_angle", "VR: right stick must point within this many degrees of straight up/down to jump/crouch (10..45)",
              Kind::Float, 10.f, 45.f, nullptr, &g_StickJumpCrouchAngle },
            { "bmvr_skip_screen_effects", "VR: leave out the stun / intro-blur screen overlays (they paste one flat copy of the view over both eyes)",
              Kind::Bool, 0.f, 1.f, &g_VrSkipScreenEffects, nullptr },
            { "bmvr_envmap_scale_world", "VR: cubemap reflection strength on walls/floors (brush materials), 0..1",
              Kind::Float, 0.f, 1.f, nullptr, &g_EnvmapScaleWorld },
            { "bmvr_envmap_scale_models", "VR: cubemap reflection strength on props/NPCs (not your weapons/hands), 0..1",
              Kind::Float, 0.f, 1.f, nullptr, &g_EnvmapScaleModels },
            { "bmvr_turn_blocks_jump_crouch", "VR: after the right stick turned, no stick jump/crouch until it is centred",
              Kind::Bool, 0.f, 1.f, &g_TurnBlocksJumpCrouch, nullptr },
            { "bmvr_sprint_toggle", "VR: a sprint click keeps sprinting until the move stick is released (0 = hold the click)",
              Kind::Bool, 0.f, 1.f, &g_SprintToggle, nullptr },
            { "bmvr_scope_mono_zoom", "VR: A/B: zoomed crossbow renders both eyes from the head centre (same picture in both eyes)",
              Kind::Bool, 0.f, 1.f, &g_ScopeMonoZoom, nullptr },
            { "bmvr_scope_pip", "VR: scope picture test: third world view from the gun (0 off, 1 lens near an eye, 2 whenever the lens is in view)",
              Kind::Float, 0.f, 2.f, nullptr, &g_ScopePip },
            { "bmvr_scope_pip_fov", "VR: scope picture test: horizontal FOV in degrees",
              Kind::Float, 2.f, 60.f, nullptr, &g_ScopePipFov },
            { "bmvr_near_clip_adaptive", "VR: near clip goes down as the held gun or a hand comes to the face (0 = the fixed value)",
              Kind::Bool, 0.f, 1.f, &g_NearClipAdaptive, nullptr },
            { "bmvr_near_clip_min", "VR: adaptive near clip: nearest value, game units",
              Kind::Float, 1.f, 7.f, nullptr, &g_NearClipMin },
            { "bmvr_near_clip_max", "VR: adaptive near clip: value with nothing near the face, game units",
              Kind::Float, 1.f, 7.f, nullptr, &g_NearClipMax },
            { "bmvr_near_clip_start_cm", "VR: adaptive near clip: starts going down with the gun or a hand this near the eyes",
              Kind::Float, 5.f, 100.f, nullptr, &g_NearClipStartCm },
            { "bmvr_near_clip_full_cm", "VR: adaptive near clip: at its nearest value from here",
              Kind::Float, 0.f, 60.f, nullptr, &g_NearClipFullCm },
            { "bmvr_near_clip_margin_cm", "VR: adaptive near clip: everything counts as this much nearer",
              Kind::Float, 0.f, 15.f, nullptr, &g_NearClipMarginCm },
            { "bmvr_near_clip_hand_cm", "VR: adaptive near clip: size of a hand round its controller (0 = hands do not count)",
              Kind::Float, 0.f, 20.f, nullptr, &g_NearClipHandCm },
            { "bmvr_near_clip_release_sec", "VR: adaptive near clip: time back up over the whole range",
              Kind::Float, 0.f, 2.f, nullptr, &g_NearClipReleaseSec },
            { "bmvr_near_clip_step", "VR: adaptive near clip: changes in steps of this many units (0 = none)",
              Kind::Float, 0.f, 2.f, nullptr, &g_NearClipStep },
            { "bmvr_scope_pip_every", "VR: scope picture test: new picture every Nth frame",
              Kind::Float, 1.f, 4.f, nullptr, &g_ScopePipEvery },
            { "bmvr_scope_pip_coarse", "VR: scope picture test: shading rate (0 full, 1 2x2, 2 4x4)",
              Kind::Float, 0.f, 2.f, nullptr, &g_ScopePipCoarse },
            { "bmvr_sun_shadow_align", "VR: sun shadows read the depth of their own pixel (0 = the game's own, lit lines right of and below objects)",
              Kind::Bool, 0.f, 1.f, &g_SunShadowAlign, nullptr },
            { "bmvr_scope_pip_msaa", "VR: scope picture test: eye MSAA in the scope view too",
              Kind::Bool, 0.f, 1.f, &g_ScopePipMsaa, nullptr },
            { "bmvr_scope_pip_start_cm", "VR: scope picture test: mode 1 starts fading in with the lens this many cm from the nearest eye",
              Kind::Float, 10.f, 100.f, nullptr, &g_ScopePipStartCm },
            { "bmvr_scope_pip_fade_cm", "VR: scope picture test: mode 1 shows the full picture this many cm closer than the start",
              Kind::Float, 2.f, 80.f, nullptr, &g_ScopePipFadeCm },
            { "bmvr_scope_pip_lens", "VR: scope picture test: draw it on the crossbow's lens",
              Kind::Bool, 0.f, 1.f, &g_ScopePipLens, nullptr },
            { "bmvr_scope_pip_eyebox", "VR: scope picture test: darken for an eye off the scope's axis (1 real scope, 0 never)",
              Kind::Float, 0.f, 1.f, nullptr, &g_ScopePipEyebox },
            { "bmvr_scope_pip_bulge", "VR: scope picture test: picture squeezed toward the rim like through a curved lens (0 = none)",
              Kind::Float, 0.f, 0.6f, nullptr, &g_ScopePipBulge },
            { "bmvr_scope_pip_crack", "VR: Blue Shift crossbow: how strongly the crack in the scope's glass shows over the picture (0 = off)",
              Kind::Float, 0.f, 1.f, nullptr, &g_ScopePipCrack },
            { "bmvr_scope_pip_reticle", "VR: scope picture test: crosshair in the picture",
              Kind::Bool, 0.f, 1.f, &g_ScopePipReticle, nullptr },
            { "bmvr_scope_follows_gun", "VR: zoomed crossbow view follows the gun's aim instead of the head",
              Kind::Bool, 0.f, 1.f, &g_ScopeFollowsGun, nullptr },
            { "bmvr_scope_gun_smooth", "VR: smoothing time in seconds for the gun-driven scope view (0 = raw aim)",
              Kind::Float, 0.f, 0.5f, nullptr, &g_ScopeGunSmoothSec },
            { "bmvr_scope_motion_smoothing", "VR: crossbow's own motion smoothing (0 off, 1 while scoped, 2 crossbow in hand)",
              Kind::Float, 0.f, 2.f, nullptr, &g_ScopeMotionSmoothing },
            { "bmvr_scope_motion_smoothing_strength", "VR: crossbow motion smoothing strength (0 = light, 1 = strong)",
              Kind::Float, 0.f, 1.f, nullptr, &g_ScopeMotionSmoothingStrength },
            { "bmvr_virtual_stock", "VR: virtual stock, two hands on a long gun at the shoulder: 0 off, 1 light, 2 strong",
              Kind::Float, 0.f, 2.f, nullptr, &g_VirtualStock },
            { "bmvr_virtual_stock_xen", "VR: virtual stock for the tau / gluon too (needs bmvr_virtual_stock)",
              Kind::Bool, 0.f, 1.f, &g_VirtualStockXen, nullptr },
            { "bmvr_scope_raise", "VR: two-handed crossbow raised to the face zooms in, lowered zooms out",
              Kind::Bool, 0.f, 1.f, &g_ScopeRaiseToZoom, nullptr },
            { "bmvr_scope_raise_dist", "VR: gun hand to headset distance in metres that counts as raised to the face (out at +0.10)",
              Kind::Float, 0.1f, 0.6f, nullptr, &g_ScopeRaiseMeters },
            { "bmvr_gun_pitch", "VR: extra gun pitch in degrees on top of the controller's own tilt (negative = lower)",
              Kind::Float, -45.f, 45.f, nullptr, &g_GunPitchOffset },
            { "bmvr_hand_gun_right", "VR: support hand on the gun, along the gun: toward the gun hand's side, game units",
              Kind::Float, -8.f, 8.f, nullptr, &g_VrHandsGunGripRight },
            { "bmvr_hand_gun_up", "VR: support hand on the gun, along the gun: up, game units",
              Kind::Float, -8.f, 8.f, nullptr, &g_VrHandsGunGripUp },
            { "bmvr_hand_gun_forward", "VR: support hand on the gun, along the gun: toward the muzzle, game units",
              Kind::Float, -12.f, 12.f, nullptr, &g_VrHandsGunGripForward },
            { "bmvr_hand_hud", "VR: health/suit panel on the off-hand and ammo beside the gun hand",
              Kind::Bool, 0.f, 1.f, &g_HandHud, nullptr },
            { "bmvr_wrist_hud", "VR: that HUD at the ends of the wrists (the ammo at the gun hand's, not beside the gun)",
              Kind::Bool, 0.f, 1.f, &g_VrWristHud, nullptr },
            { "bmvr_wrist_hud_look", "VR: its look: 0 both arcs alike, 1 armor / the reserve in plates",
              Kind::Float, 0.f, 1.f, nullptr, &g_VrWristHudLook },
            { "bmvr_finger_touch", "VR: an empty hand's fingers bend on the surfaces they touch",
              Kind::Bool, 0.f, 1.f, &g_FingerTouch, nullptr },
            { "bmvr_wrist_hud_level", "VR: its numbers stay level however the hand turns; 0 = they turn with the wrist, the thumb's side up",
              Kind::Bool, 0.f, 1.f, &g_VrWristHudLevel, nullptr },
            { "bmvr_wrist_hud_arcs_level", "VR: its arcs stay level with the numbers; 0 = they turn with the wrist",
              Kind::Bool, 0.f, 1.f, &g_VrWristHudArcsLevel, nullptr },
            { "bmvr_low_health_haptic", "VR: both controllers beat like a heart while health is low",
              Kind::Bool, 0.f, 1.f, &g_LowHealthHaptic, nullptr },
            { "bmvr_damage_flash", "VR: red flash on the eye edges when health or armor drops (flat HUD damage indicator)",
              Kind::Bool, 0.f, 1.f, &g_DamageFlash, nullptr },
            { "bmvr_damage_flash_strength", "VR: damage flash peak opacity (0..1)",
              Kind::Float, 0.f, 1.f, nullptr, &g_DamageFlashStrength },
            { "bmvr_hand_hud_size", "VR: off-hand health/suit panel size, game units",
              Kind::Float, 1.f, 6.f, nullptr, &g_HandHudSize },
            { "bmvr_hand_hud_up", "VR: off-hand panel height above the controller, game units",
              Kind::Float, -4.f, 8.f, nullptr, &g_HandHudUp },
            { "bmvr_hand_hud_forward", "VR: off-hand panel along the controller (negative = toward the wrist), game units",
              Kind::Float, -8.f, 8.f, nullptr, &g_HandHudForward },
            { "bmvr_hand_hud_side", "VR: off-hand panel sideways (positive = left), game units",
              Kind::Float, -6.f, 6.f, nullptr, &g_HandHudSide },
            { "bmvr_hand_hud_tilt", "VR: off-hand panel pitch vs the controller, degrees (negative = front edge down)",
              Kind::Float, -90.f, 90.f, nullptr, &g_HandHudTilt },
            { "bmvr_hand_hud_roll", "VR: off-hand panel roll toward the body, degrees (mirrored for the right hand)",
              Kind::Float, -180.f, 180.f, nullptr, &g_HandHudRoll },
            { "bmvr_hand_roll", "VR: hand models rolled thumb-up around the controller, degrees (90 = palms facing each other; not while holding a weapon)",
              Kind::Float, -135.f, 135.f, nullptr, &g_VrHandsRollDeg },
            { "bmvr_engine_off_hand", "VR: off hand drawn by the game as the gun's own left hand (same lighting as the gun hand); 0 = the mod's glove",
              Kind::Bool, 0.f, 1.f, &g_EngineOffHand, nullptr },
            { "bmvr_physical_weapons", "VR: physical weapons master switch: manual reloads, grenade pin, support hand pose/lock, satchel/snark hand throw, recoil",
              Kind::Bool, 0.f, 1.f, &g_PhysicalWeapons, nullptr },
            { "bmvr_mag_reload", "VR: manual magazines, MP5 + glock (reload ejects, left grip at the left hip takes one, seat it, pull the bolt/slide)",
              Kind::Bool, 0.f, 1.f, &g_VrMagReload, nullptr },
            { "bmvr_mag_hand_forward", "VR: magazine centre ahead of the drawn left fist (game units, hand frame)",
              Kind::Float, -8.f, 8.f, nullptr, &g_VrMagHandForward },
            { "bmvr_mag_hand_up", "VR: magazine centre above the drawn left fist (game units; positive = sticks up out of the fist)",
              Kind::Float, -8.f, 8.f, nullptr, &g_VrMagHandUp },
            { "bmvr_shell_out", "VR: shotgun shell centre beyond the left hand's pinch point (fraction of its length)",
              Kind::Float, -0.5f, 1.f, nullptr, &g_VrShellOut },
            { "bmvr_357_flick", "VR: .357 cylinder stays open after the speed loader until a flick of the gun wrist (or the reload button)",
              Kind::Bool, 0.f, 1.f, &g_Vr357Flick, nullptr },
            { "bmvr_357_flick_speed", "VR: gun wrist turn speed that closes the .357 cylinder (deg/s, two updates in a row)",
              Kind::Float, 100.f, 2000.f, nullptr, &g_Vr357FlickSpeed },
            { "bmvr_357_tilt", "VR: .357 empties stay in the open cylinder until the gun is tipped muzzle-up",
              Kind::Bool, 0.f, 1.f, &g_Vr357Tilt, nullptr },
            { "bmvr_357_tilt_pitch", "VR: muzzle-up angle that dumps the .357 empties (deg, raw controller)",
              Kind::Float, 0.f, 85.f, nullptr, &g_Vr357TiltPitch },
            { "bmvr_357_fire_beam_hide", "VR: laser beam hidden while the .357 fire clip kicks the gun",
              Kind::Bool, 0.f, 1.f, &g_Vr357FireBeamHide, nullptr },
            { "bmvr_shell_flip", "VR test: the shotgun shell's other end in the fingers",
              Kind::Bool, 0.f, 1.f, &g_VrShellFlip, nullptr },
            { "bmvr_bolt_grab_radius", "VR: left hand within this distance of the bolt/slide grabs it (game units)",
              Kind::Float, 1.f, 15.f, nullptr, &g_VrBoltGrabRadius },
            { "bmvr_debug_vm_seq", "VR debug: hold the weapon viewmodel on this sequence index (-1 = off)",
              Kind::Float, -1.f, 255.f, nullptr, &g_DebugVmSeq },
            { "bmvr_debug_vm_cycle", "VR debug: cycle (0..1) for bmvr_debug_vm_seq",
              Kind::Float, 0.f, 1.f, nullptr, &g_DebugVmCycle },
            { "bmvr_ladder_hand_wrap", "VR: physical ladders: the glove on a rung closes round it (knuckles along the rung, overhand)",
              Kind::Bool, 0.f, 1.f, &g_LadderHandWrap, nullptr },
            { "bmvr_ladder_grip_curl", "VR: physical ladders: finger curl of a glove wrapped round a rung (0..1)",
              Kind::Float, 0.f, 1.f, nullptr, &g_LadderGripCurl },
            { "bmvr_satchel_grip_curl", "VR: left glove finger curl round the satchel bag (0..1)",
              Kind::Float, 0.f, 1.f, nullptr, &g_SatchelGripCurl },
            { "bmvr_satchel_bag_depth", "VR: satchel bag top edge this far into the left fist (units at scale 1)",
              Kind::Float, -5.f, 8.f, nullptr, &g_SatchelBagDepth },
            { "bmvr_gun_hand_cuff", "VR: gun's own right hand: the forearm folds this far behind the wrist, closing the cuff (units at scale 1, 0 = into the wrist)",
              Kind::Float, 0.f, 6.f, nullptr, &g_GunHandCuff },
            { "bmvr_tripmine_face_aim", "VR: the tripmine is placed along the mine's face (controller up) instead of the controller's forward",
              Kind::Bool, 0.f, 1.f, &g_TripmineFaceAim, nullptr },
            { "bmvr_desktop_mouse_guard", "VR: ignore desktop mouse fire and release desktop mouse buttons Windows reports held > 0.5 s",
              Kind::Bool, 0.f, 1.f, &g_DesktopMouseGuard, nullptr },
            { "bmvr_gun_hand_cuff_cap", "VR: cap the open wrist cuff of the gun's own hands (seen from the wrist side), any hand model",
              Kind::Bool, 0.f, 1.f, &g_GunHandCuffCap, nullptr },
            { "bmvr_arm_clip", "VR: mods with their own arms (Blue Shift, Azure Sheep, Military): cut the arms cleanly behind the cuff when a gun model loads (0 = squash the forearm; restart to change)",
              Kind::Bool, 0.f, 1.f, &g_ArmClip, nullptr },
            { "bmvr_arm_clip_cuff", "VR: bmvr_arm_clip: how much sleeve stays behind the hand (units from where the sleeve starts; restart to change)",
              Kind::Float, 0.2f, 8.f, nullptr, &g_ArmClipCuff },
            { "bmvr_gun_hand_stump", "VR: gun's own hands: forearm squashed along its axis to bmvr_gun_hand_cuff behind the wrist (0 = folded to a point)",
              Kind::Bool, 0.f, 1.f, &g_GunHandStump, nullptr },
            { "bmvr_gun_hand_stump_width", "VR: gun's own hands, cloth sleeves (Blue Shift, addons, scientist): stump width vs the forearm's (1 = full width, 0 = onto the forearm axis)",
              Kind::Float, 0.f, 1.f, nullptr, &g_GunHandStumpWidth },
            { "bmvr_gun_hand_stump_width_hev", "VR: gun's own hands, HEV suit arms: stump width vs the forearm's",
              Kind::Float, 0.f, 1.f, nullptr, &g_GunHandStumpWidthHev },
            { "bmvr_pump_stroke_controller", "VR: A/B: bolt/pump stroke measured at the controller, shotgun back stroke at 0.75 (0 = before 99c2b29: grab anchor, 0.85)",
              Kind::Bool, 0.f, 1.f, &g_PumpStrokeAtController, nullptr },
            { "bmvr_pause_skip_paints", "VR: pause-menu paints dropped at the start of each pause (the first carry the flat menu background)",
              Kind::Float, 0.f, 10.f, nullptr, &g_PauseSkipPaints },
            { "bmvr_clip_hand_pose", "VR: left glove takes Black Mesa's reload-clip hand pose on a held magazine, the MP5 bolt and the glock slide",
              Kind::Bool, 0.f, 1.f, &g_VrClipHandPose, nullptr },
            { "bmvr_clip_hand_snap", "VR: while the MP5 bolt / glock slide is held, the gun's own left hand sits on it in Black Mesa's clip pose",
              Kind::Bool, 0.f, 1.f, &g_VrClipHandSnap, nullptr },
            { "bmvr_grip_approach", "VR: the off hand goes onto the gun's grips and moving parts as it comes near them (0 = only once it holds them)",
              Kind::Bool, 0.f, 1.f, &g_GripApproach, nullptr },
            { "bmvr_pistol_auto_grip", "VR: a free hand at a pistol's grip holds it without a squeeze (0 = squeeze to hold it)",
              Kind::Bool, 0.f, 1.f, &g_PistolAutoGrip, nullptr },
            { "bmvr_dump_hand_pose", "VR debug: with bmvr_debug_vm_seq, keep the gun's own left hand and log it relative to the magazine/bolt",
              Kind::Bool, 0.f, 1.f, &g_DebugDumpHandPose, nullptr },
            { "bmvr_rpg_rocket_fix", "VR fix: the RPG shows its rocket whenever it is loaded (Black Mesa loses it on a save load or a cut-off reload/pickup clip)",
              Kind::Bool, 0.f, 1.f, &g_RpgRocketShown, nullptr },
            { "bmvr_gun_right_hand", "VR: the weapon's own right hand holds the gun (first-person arms with the left arm and forearm hidden)",
              Kind::Bool, 0.f, 1.f, &g_VrGunRightHand, nullptr },
            { "bmvr_stock_hand_pose", "VR: Black Mesa hands: the support glove on the gun takes the gun's own left-hand finger pose; pinch on the MP5 bolt and the grenade pin",
              Kind::Bool, 0.f, 1.f, &g_VrStockHandPose, nullptr },
            { "bmvr_support_hand_lock", "VR: support hand on the gun = the gun's own stock left hand (left glove hidden; needs Gun's own right hand)",
              Kind::Bool, 0.f, 1.f, &g_VrSupportHandLock, nullptr },
            { "bmvr_hand_light_raw", "VR: A/B: VR hands lit with the raw light at the palm (no brightness floor / lift / tint)",
              Kind::Bool, 0.f, 1.f, &g_VrHandLightRaw, nullptr },
            { "bmvr_satchel_hands", "VR: satchel: bag in the left hand (left trigger throws from it), detonator in the right (right trigger detonates), left grip = Use",
              Kind::Bool, 0.f, 1.f, &g_VrSatchelHands, nullptr },
            { "bmvr_snark_throw_scale", "VR: snark hand throw speed relative to a frag throw (0.5 = half)",
              Kind::Float, 0.1f, 1.5f, nullptr, &g_SnarkThrowScale },
            { "bmvr_grenade_wrist_align", "VR: grenade's (and satchel detonator's) own right hand turned to the gun hands' wrist pose (needs a glock/.357/MP5 drawn once)",
              Kind::Bool, 0.f, 1.f, &g_VrGrenadeWristAlign, nullptr },
            { "bmvr_satchel_fist_fwd", "VR: satchel hands: fist centre ahead of the controller (cm)", Kind::Float, -25.f, 25.f, nullptr, &g_VrSatchelFist[0] },
            { "bmvr_satchel_fist_right", "VR: satchel hands: fist centre right of the controller (cm, mirrored for the left)", Kind::Float, -15.f, 15.f, nullptr, &g_VrSatchelFist[1] },
            { "bmvr_satchel_fist_up", "VR: satchel hands: fist centre above the controller (cm)", Kind::Float, -15.f, 15.f, nullptr, &g_VrSatchelFist[2] },
            { "bmvr_mag_drop_items", "VR: manual reloads: a dropped magazine, shell or rocket: 0 = its rounds return by themselves, 1 = it lies there as ammo to pick up",
              Kind::Float, 0.f, 1.f, nullptr, &g_DroppedMagAmmo },
            { "bmvr_action_grab_any_time", "VR: MP5 handle / glock slide on a chambered gun and the seated MP5 magazine can be grabbed any time (0 = only when needed)",
              Kind::Bool, 0.f, 1.f, &g_ActionGrabAnyTime, nullptr },
            { "bmvr_mag_capture_easy", "VR: push-in magazines lock onto the rail from a relaxed hold (55 deg / 5 cm instead of 25-40 deg / 3 cm)",
              Kind::Bool, 0.f, 1.f, &g_MagCaptureEasy, nullptr },
            { "bmvr_chamber_plus_one", "VR: MP5 / glock: a full magazine behind a chambered round holds one more (glock 18, MP5 31)",
              Kind::Bool, 0.f, 1.f, &g_ChamberPlusOne, nullptr },
            { "bmvr_shotgun_two_shells", "VR: shotgun manual reload: one push loads two shells",
              Kind::Bool, 0.f, 1.f, &g_ShotgunTwoShells, nullptr },
            { "bmvr_mag_slide_in", "VR: manual reload: magazines lock onto the magwell and are pushed in (off = snap in near it)",
              Kind::Bool, 0.f, 1.f, &g_MagSlideIn, nullptr },
            { "bmvr_crossbow_left_handle", "VR: Black Mesa crossbow cocking handle on the off hand's side",
              Kind::Bool, 0.f, 1.f, &g_CrossbowLeftHandle, nullptr },
            { "bmvr_fast_fire_after_reload", "VR: A/B: after a manual reload the gun fires at once (the game's reload / pump wait cut until the first shot)",
              Kind::Bool, 0.f, 1.f, &g_FastFireAfterReload, nullptr },
            { "bmvr_crowbar_fast_refire", "VR: A/B: crowbar hits every 0.25 s (was 0.4 s), one hit per swing, the game's crowbar wait cut",
              Kind::Bool, 0.f, 1.f, &g_CrowbarFastRefire, nullptr },
            { "bmvr_shotgun_slam_fire", "VR: A/B: shotgun fires as the pump closes while the trigger is held (off = let go and pull again)",
              Kind::Bool, 0.f, 1.f, &g_ShotgunSlamFire, nullptr },
            { "bmvr_gun_weight", "VR: A/B: gun weight, the gun's turn follows the hands through a spring (0 = off, 1 = medium, 2 = heavy)",
              Kind::Float, 0.f, 2.f, nullptr, &g_GunWeight },
            { "bmvr_gun_weight_two_hand", "VR: A/B: gun weight: spring stiffness with the second hand on the gun (x)",
              Kind::Float, 1.f, 4.f, nullptr, &g_GunWeightTwoHand },
            { "bmvr_gun_weight_crisp", "VR: A/B: gun weight: small aim errors pulled in faster (fine aim stays crisp)",
              Kind::Bool, 0.f, 1.f, &g_GunWeightCrisp, nullptr },
            { "bmvr_gun_weight_droop", "VR: A/B: gun weight: a long gun held in one hand sags this many degrees",
              Kind::Float, 0.f, 12.f, nullptr, &g_GunWeightDroop },
            { "bmvr_gun_pivot_grip", "VR: A/B: with two hands (and with gun weight) the gun turns about the trigger hand's grip, 0 = about the controller's aim point as before",
              Kind::Bool, 0.f, 1.f, &g_GunPivotGrip, nullptr },
            { "bmvr_gun_weight_lift", "VR: A/B: gun weight: one hand lifts the muzzle slower than it falls, a long gun dips when the support hand lets go",
              Kind::Bool, 0.f, 1.f, &g_GunWeightLift, nullptr },
            { "bmvr_gun_weight_release_hold", "VR: A/B: gun weight: letting go of the support hand, the gun stays where two hands held it and eases onto the gun hand's aim",
              Kind::Bool, 0.f, 1.f, &g_GunWeightReleaseHold, nullptr },
            { "bmvr_dynamic_holster_long_swap", "VR: A/B: a short grip in a Dynamic grab zone draws its weapon; held there longer it puts the weapon you held there (empty hands)",
              Kind::Bool, 0.f, 1.f, &g_DynamicHolsterLongSwap, nullptr },
            { "bmvr_dynamic_holster_swap_sec", "VR: A/B: seconds the grip stays down in a Dynamic grab zone to swap the weapon into it",
              Kind::Float, 0.3f, 3.f, nullptr, &g_DynamicHolsterSwapSec },
            { "bmvr_gun_weight_release_sec", "VR: A/B: gun weight: seconds the gun takes to ease from the two-hand aim onto the gun hand's aim",
              Kind::Float, 0.25f, 8.f, nullptr, &g_GunWeightReleaseSec },
            { "bmvr_recoil_return", "VR: A/B: gun weight: recoil return speed during and just after a burst (1 = full spring)",
              Kind::Float, 0.1f, 1.f, nullptr, &g_RecoilReturn },
            { "bmvr_left_handed", "VR: gun hand left: weapon model, grab zones and manual reloads mirrored (buttons: the Left-handed bind preset)",
              Kind::Bool, 0.f, 1.f, &g_LeftHanded, nullptr },
            { "bmvr_motion_smoothing", "VR: smooth both controllers' motion (steadies a shaky hand), fast moves keep little lag",
              Kind::Bool, 0.f, 1.f, &g_MotionSmoothing, nullptr },
            { "bmvr_motion_smoothing_strength", "VR: motion smoothing strength (0 = light, 1 = strong)",
              Kind::Float, 0.f, 1.f, nullptr, &g_MotionSmoothingStrength },
            { "bmvr_reload_guides", "VR: manual reloads: orange hologram of the part the next reload step needs (magazine well, slide, port, pump, pin)",
              Kind::Bool, 0.f, 1.f, &g_VrReloadGuides, nullptr },
            { "bmvr_reload_guide_strength", "VR: reload guide brightness (1 = default)",
              Kind::Float, 0.2f, 2.f, nullptr, &g_ReloadGuideStrength },
            { "bmvr_hud_health_on_gun", "VR: holding the gun with both hands, the health panel sits above the ammo panel on the gun",
              Kind::Bool, 0.f, 1.f, &g_HudHealthOnGun, nullptr },
            { "bmvr_support_hand_force", "VR test: show the gun's own left hand as if the left hand held the gun",
              Kind::Bool, 0.f, 1.f, &g_VrSupportHandForce, nullptr },
            { "bmvr_pinch_thumb", "VR: thumb curl of the left-hand pinch (MP5 bolt, glock slide, grenade pin)",
              Kind::Float, -0.5f, 1.f, nullptr, &g_VrPinchThumb },
            { "bmvr_pinch_index", "VR: index curl of the left-hand pinch",
              Kind::Float, -0.5f, 1.f, nullptr, &g_VrPinchIndex },
            { "bmvr_pinch_force", "VR test: the left glove pinches everywhere (for tuning bmvr_pinch_thumb/index)",
              Kind::Bool, 0.f, 1.f, &g_VrPinchForce, nullptr },
            { "bmvr_hands_blackmesa_size", "VR: size of the Black Mesa hands (1 = the game's first-person size)",
              Kind::Float, 0.4f, 1.5f, nullptr, &g_VrHandsBlackMesaScale },
            { "bmvr_gman_gesture", "VR: grip shows a different gesture while the G-Man is in front of you",
              Kind::Bool, 0.f, 1.f, &g_VrGmanGesture, nullptr },
            { "bmvr_gman_finger_straight", "VR: how far the G-Man gesture finger is straightened (0 = the glove's relaxed bend, 1 = straight, above = bent back)",
              Kind::Float, 0.f, 1.5f, nullptr, &g_VrGmanFingerStraight },
            { "bmvr_gman_thumb_curl", "VR: how far the G-Man gesture thumb folds (1 = rests on the folded fingers)",
              Kind::Float, 0.f, 2.f, nullptr, &g_VrGmanThumbCurl },
            { "bmvr_gman_thumb_swing", "VR: swing of the G-Man gesture thumb across the fingers at its root, degrees (0 = plain curl, goes through the fingers)",
              Kind::Float, -45.f, 90.f, nullptr, &g_VrGmanThumbSwingDeg },
            { "bmvr_gman_finger_twist", "VR: G-Man gesture middle finger turned about its own length at the base, degrees",
              Kind::Float, -90.f, 90.f, nullptr, &g_VrGmanFingerRot[0][2] },
            { "bmvr_gman_gesture_force", "VR test: grip shows the G-Man gesture everywhere (for tuning bmvr_gman_finger_straight)",
              Kind::Bool, 0.f, 1.f, &g_VrGmanGestureForce, nullptr },
            { "bmvr_snap_turn", "VR: snap turning (0 = smooth)",
              Kind::Bool, 0.f, 1.f, &g_SnapTurning, nullptr },
            { "bmvr_stop_brake", "VR: releasing the move stick stops at once (0 = the engine's friction coast)",
              Kind::Bool, 0.f, 1.f, &g_StopBrake, nullptr },
            { "bmvr_walk_direction", "VR: move stick forward = 0 where the head looks, 1 where the move-stick hand points, 2 where the body faces (estimate), 3 the turn direction only",
              Kind::Float, 0.f, 3.f, nullptr, &g_WalkDirection },
            { "bmvr_ladder_pull_over", "VR: physical ladders, pulling up at the top steps off the ladder (0 = stick or let go)",
              Kind::Bool, 0.f, 1.f, &g_LadderPullOver, nullptr },
            { "bmvr_valves_by", "VR: valves: 0 = by hand, 1 = by hand and with the Use button, 2 = the Use button only",
              Kind::Float, 0.f, 2.f, nullptr, &g_ValvesBy },
            { "bmvr_levers_by", "VR: levers: 0 = by hand, 1 = by hand and with the Use button, 2 = the Use button only",
              Kind::Float, 0.f, 2.f, nullptr, &g_LeversBy },
            { "bmvr_doors_by", "VR: doors: 0 = by hand, 1 = by hand and with the Use button, 2 = the Use button only",
              Kind::Float, 0.f, 2.f, nullptr, &g_DoorsBy },
            { "bmvr_buttons_by", "VR: buttons: 0 = by hand, 1 = by hand and with the Use button, 2 = the Use button only",
              Kind::Float, 0.f, 2.f, nullptr, &g_ButtonsBy },
            { "bmvr_smash_by", "VR: a hard blow breaks vent covers, windows and glass: 0 = off, 1 = with the held gun, 2 = gun or bare hand",
              Kind::Float, 0.f, 2.f, nullptr, &g_SmashBy },
            { "bmvr_prop_smash", "VR: a prop swung in the hand or thrown breaks windows, vents and fire-box glass (0 = the game's own rules)",
              Kind::Bool, 0.f, 1.f, &g_PropSmash, nullptr },
            { "bmvr_prop_weight", "VR: carried props hang on the hand by their weight (0 = off, 1 = normal, 2 = twice as heavy)",
              Kind::Float, 0.f, 2.f, nullptr, &g_PropWeight },
            { "bmvr_heavy_props_two_hands", "VR: barrels, crates and other heavy or big props are lifted with both hands (0 = any prop in one hand)",
              Kind::Bool, 0.f, 1.f, &g_HeavyPropsTwoHands, nullptr },
            { "bmvr_prop_second_hand", "VR: the other hand can hold a carried prop too (0 = it takes the prop over)",
              Kind::Bool, 0.f, 1.f, &g_PropSecondHand, nullptr },
            { "bmvr_held_prop_solid", "VR: a carried prop stops the other hand and its weapon, and gives way to them (0 = they pass through it)",
              Kind::Bool, 0.f, 1.f, &g_HeldPropSolid, nullptr },
            { "bmvr_prop_each_hand", "VR: with a prop in one hand the other one can take a prop of its own (0 = one prop at a time)",
              Kind::Bool, 0.f, 1.f, &g_PropEachHand, nullptr },
            { "bmvr_tram_hold_rider", "VR: rail trams keep you in place when they tip onto a slope (0 = the game's: slide to the rear railing)",
              Kind::Bool, 0.f, 1.f, &g_TramHoldRider, nullptr },
            { "bmvr_tram_ease_turn", "VR: rail trams that change direction in a bend turn smoothly (0 = the game's: they snap a few degrees at once)",
              Kind::Bool, 0.f, 1.f, &g_TramEaseTurn, nullptr },
            { "bmvr_physical_cart", "VR: with physical levers, the test chamber's sample cart is pushed by its handlebars (0 = by walking into it)",
              Kind::Bool, 0.f, 1.f, &g_PhysicalCart, nullptr },
            { "bmvr_physical_tram_lever", "VR: with physical levers, the rail trams' speed lever (orange and yellow) is pushed and pulled by hand (0 = Use + stick only)",
              Kind::Bool, 0.f, 1.f, &g_PhysicalTramLever, nullptr },
            { "bmvr_snap_angle", "VR: snap turn angle in degrees",
              Kind::Float, 15.f, 90.f, nullptr, &g_SnapTurnAngle },
            { "bmvr_turn_speed", "VR: smooth turn speed",
              Kind::Float, 0.05f, 1.f, nullptr, &g_TurnSpeed },
            { "bmvr_recenter_on_resume", "VR: closing the pause menu recenters the head position (not the turn direction)",
              Kind::Bool, 0.f, 1.f, &g_AutoRecenterOnResume, nullptr },
            { "bmvr_aim_marker", "VR: aim marker (0 = off, 1 = red dot on guns without sights, 2 = red dot, 3 = red dot + laser beam)",
              Kind::Float, 0.f, 3.f, nullptr, &g_AimMarker },
            { "bmvr_spread_one_hand", "VR: bullet spread of your primary fire with one hand on the gun, share of the game's cone (1 = game, 0 = none; not the shotgun)",
              Kind::Float, 0.f, 2.f, nullptr, &g_VrSpreadOneHand },
            { "bmvr_spread_two_hand", "VR: bullet spread of your primary fire with both hands on the gun, share of the game's cone (1 = game, 0 = none; not the shotgun)",
              Kind::Float, 0.f, 2.f, nullptr, &g_VrSpreadTwoHand },
            { "bmvr_spread_pistol_one_hand", "VR: bullet spread of a pistol (glock, .357) with one hand on it, share of the game's cone (1 = game, 0 = none)",
              Kind::Float, 0.f, 2.f, nullptr, &g_VrSpreadPistolOneHand },
            { "bmvr_spread_pistol_two_hand", "VR: bullet spread of a pistol (glock, .357) with both hands on it, share of the game's cone (1 = game, 0 = none)",
              Kind::Float, 0.f, 2.f, nullptr, &g_VrSpreadPistolTwoHand },
            { "bmvr_aim_dot", "VR: aim marker as a red laser dot (0 = amber crosshair)",
              Kind::Bool, 0.f, 1.f, &g_VrCrosshairDot, nullptr },
            { "bmvr_aim_dot_world", "VR: red dot drawn in the world as a glow sprite like the RPG dot (reflects in water, blooms; 0 = flat disc over the eye image)",
              Kind::Bool, 0.f, 1.f, &g_VrAimDotWorld, nullptr },
            { "bmvr_aim_dot_world_glow", "VR: world red dot halo strength (the RPG dot's glow around the point; 0 = no halo)",
              Kind::Float, 0.f, 2.f, nullptr, &g_VrAimDotWorldGlow },
            { "bmvr_aim_dot_world_glow_size", "VR: world red dot halo size as a share of the RPG dot's (8..16 u half size) at red dot size 0.7",
              Kind::Float, 0.05f, 1.f, nullptr, &g_VrAimDotWorldGlowSize },
            { "bmvr_skip_draw_anim", "VR: guns appear in the hand in their idle pose (no draw/holster/pickup animation)",
              Kind::Bool, 0.f, 1.f, &g_SkipDrawAnim, nullptr },
            { "bmvr_quick_draw_sec", "VR: after a weapon switch the gun can fire after this many seconds (the game's own draw wait is ~0.5 s; -1 = game default)",
              Kind::Float, -1.f, 1.f, nullptr, &g_QuickDrawSec },
            { "bmvr_throw_stroke", "VR: frag throw speed and direction from the whole throwing stroke, far point of the hold to the release (0 = strongest ~66 ms fit, default)",
              Kind::Bool, 0.f, 1.f, &g_ThrowStroke, nullptr },
            { "bmvr_snark_idle_alive", "VR: the snark squirms in the hand (its idle clip plays, the hand held still on the idle pose)",
              Kind::Bool, 0.f, 1.f, &g_SnarkIdleAlive, nullptr },
            { "bmvr_delta_seq_idle", "VR: tau/crossbow show idle instead of the sideways reference pose after a fast weapon-menu switch",
              Kind::Bool, 0.f, 1.f, &g_DeltaSeqIdle, nullptr },
            { "bmvr_crowbar_hit_drawn_bar", "VR: crowbar hits along the drawn crowbar bar (0 = the old HL2VR grip frame)",
              Kind::Bool, 0.f, 1.f, &g_CrowbarHitDrawnBar, nullptr },
            { "bmvr_no_lower_at_friendly", "VR: aiming at a friendly does not lower the gun, one- or two-handed (laser stays on)",
              Kind::Bool, 0.f, 1.f, &g_NoLowerAtFriendly, nullptr },
            { "bmvr_scope_clip_idle", "VR: the crossbow stays in the hand while the scope opens/closes (no to-scope animation)",
              Kind::Bool, 0.f, 1.f, &g_ScopeClipIdle, nullptr },
            { "bmvr_mute_fidget_sound", "VR: weapon fidget and draw-admire clips play no sound (the gun shows neither in VR)",
              Kind::Bool, 0.f, 1.f, &g_MuteFidgetSounds, nullptr },
            { "bmvr_laser_width", "VR: laser beam half width in game units (0.06 = ~3 mm beam)",
              Kind::Float, 0.01f, 0.5f, nullptr, &g_VrLaserWidth },
            { "bmvr_beam_world", "VR: laser beam drawn in the world with glow, haze and dust (reflects in water, blooms; 0 = flat strip over the eye image)",
              Kind::Bool, 0.f, 1.f, &g_VrBeamWorld, nullptr },
            { "bmvr_laser_under_water", "VR: how much of the world red dot and laser beam is left under water, seen from above (1 = as in air, 0 = none)",
              Kind::Float, 0.f, 1.f, nullptr, &g_VrLaserUnderWater },
            { "bmvr_laser_fog", "VR: world red dot and laser beam fade in the game's fog (0 = shine through it)",
              Kind::Bool, 0.f, 1.f, &g_VrLaserFog, nullptr },
            { "bmvr_beam_world_core", "VR: world laser beam: how solid the thin middle line is (0 = only glow and dust)",
              Kind::Float, 0.f, 1.f, nullptr, &g_VrBeamWorldCore },
            { "bmvr_beam_world_glow", "VR: world laser beam: strength of the soft glow around the line (0 = none)",
              Kind::Float, 0.f, 2.f, nullptr, &g_VrBeamWorldGlow },
            { "bmvr_beam_world_glow_size", "VR: world laser beam: glow width as a multiple of the laser width",
              Kind::Float, 2.f, 30.f, nullptr, &g_VrBeamWorldGlowSize },
            { "bmvr_beam_world_haze", "VR: world laser beam: brighter and darker patches of air along the beam (0 = even beam)",
              Kind::Float, 0.f, 1.f, nullptr, &g_VrBeamWorldHaze },
            { "bmvr_beam_world_haze_cm", "VR: world laser beam: size of the haze patches in cm",
              Kind::Float, 10.f, 200.f, nullptr, &g_VrBeamWorldHazeCm },
            { "bmvr_beam_world_dust", "VR: world laser beam: how many dust specks light up in the beam (0 = none)",
              Kind::Float, 0.f, 2.f, nullptr, &g_VrBeamWorldDust },
            { "bmvr_beam_world_dust_size", "VR: world laser beam: size of the dust specks",
              Kind::Float, 0.3f, 3.f, nullptr, &g_VrBeamWorldDustSize },
            { "bmvr_beam_world_dust_light", "VR: world laser beam: brightness of the dust specks",
              Kind::Float, 0.f, 2.f, nullptr, &g_VrBeamWorldDustLight },
            { "bmvr_beam_world_drift", "VR: world laser beam: how fast haze and dust drift (0 = still air)",
              Kind::Float, 0.f, 4.f, nullptr, &g_VrBeamWorldDrift },
            { "bmvr_flare_shared", "VR: both eyes use one flare layout, from the point between the eyes",
              Kind::Bool, 0.f, 1.f, &g_FlareSharedLayout, nullptr },
            { "bmvr_flare_fade_angle", "VR: degrees off the view axis where a flare has faded out (0 = no fade)",
              Kind::Float, 0.f, 90.f, nullptr, &g_FlareFadeAngle },
            { "bmvr_flare_light", "VR: strength of the flare layers on the light (0 = off, 1 = stock)",
              Kind::Float, 0.f, 1.f, nullptr, &g_FlareLightScale },
            { "bmvr_flare_ghosts", "VR: strength of the flare layers placed away from the light (0 = off, 1 = stock)",
              Kind::Float, 0.f, 1.f, nullptr, &g_FlareGhostScale },
            { "bmvr_flare_haze", "VR: strength of the large square flare layers placed away from the light (0 = off, 1 = stock)",
              Kind::Float, 0.f, 1.f, nullptr, &g_FlareHazeScale },
            { "bmvr_flare_haze_size", "VR: a square flare layer away from the light this wide, as a fraction of the eye height, counts as haze",
              Kind::Float, 0.05f, 4.f, nullptr, &g_FlareHazeMinSize },
            { "bmvr_sky_water_per_eye", "VR: water drawn before an eye's own reflection (3D skybox) gets that eye's previous reflection/refraction, not the other eye's",
              Kind::Bool, 0.f, 1.f, &g_SkyWaterPerEye, nullptr },
            { "bmvr_eye_underwater_world", "VR: the G-buffer also gets the world under the water surface, as at nr_lights_quality 3 (0 = stock at 2 and below: clear patches in the water)",
              Kind::Bool, 0.f, 1.f, &g_EyeUnderwaterWorld, nullptr },
            { "bmvr_xen_fog_off", "VR: Black Mesa's global Xen ground fog is not drawn (default 0: drawn, noise per Xen fog noise mode); fog volumes stay",
              Kind::Bool, 0.f, 1.f, &g_XenGlobalFogOff, nullptr },
            { "bmvr_waterline_clip_fix", "VR: eye at the water line: the eye view is not clipped at the water surface, so the part of the view under the water is lit (0 = stock: black lower part)",
              Kind::Bool, 0.f, 1.f, &g_WaterLineClipFix, nullptr },
            { "bmvr_water_reflect_world_above", "VR: from this many metres above a water surface its reflection shows the world only, no props or characters (0 = off: always as the game's water detail says)",
              Kind::Float, 0.f, 1000.f, nullptr, &g_WaterReflectWorldAboveM },
            { "bmvr_dam_reflect_large_only", "VR: on the dam map (bm_c2a5a) water reflections show only large props and helicopters (0 = as on other maps)",
              Kind::Bool, 0.f, 1.f, &g_DamReflectLargeOnly, nullptr },
            { "bmvr_dam_reflect_min_m", "VR: how large (metres across) a prop must be for bmvr_dam_reflect_large_only to keep it",
              Kind::Float, 0.f, 1000.f, nullptr, &g_DamReflectMinM },
            { "bmvr_hidden_water_no_reflection", "VR: no reflection is drawn while the water is hidden behind the world in both eyes (0 = stock: also for water nobody sees)",
              Kind::Bool, 0.f, 1.f, &g_HiddenWaterNoReflection, nullptr },
            { "bmvr_water_bubbles_max", "VR: bubbles rising in water thin out from a third of this many metres on and are not drawn beyond it (0 = off: all, at any distance)",
              Kind::Float, 0.f, 1000.f, nullptr, &g_WaterBubblesMaxM },
            { "bmvr_headphone_mix", "VR: sounds are panned for headphones, both ears hear every sound (0 = as the game: for two desktop speakers, one ear silent from 45 degrees off centre)",
              Kind::Bool, 0.f, 1.f, &g_HeadphoneMix, nullptr },
            { "bmvr_screenspace_model_fix", "VR: screen-space quads (underwater warp, post passes, lens flares) are drawn with an identity model matrix, whatever an earlier draw left (0 = stock: inherit it)",
              Kind::Bool, 0.f, 1.f, &g_ScreenSpaceModelFix, nullptr },
            { "bmvr_glass_mirror_fix", "VR: reflective glass (any plane, e.g. tram windows) reads each eye's reflection from the matching part of the window (0 = old: only mirror floors did; glass reflections doubled and slid with the head)",
              Kind::Bool, 0.f, 1.f, &g_GlassMirrorFix, nullptr },
            { "bmvr_glass_refract_from_eye", "VR: reflective glass (tram windows) shows a copy of the eye image as its see-through picture instead of rendering the world once more per eye (0 = stock refraction view)",
              Kind::Bool, 0.f, 1.f, &g_GlassRefractFromEye, nullptr },
            { "bmvr_world_model_fix", "VR: when the leftover (+1,+1,0) model matrix is seen on uploads (world ~2.5 cm off doors/props), load an identity model once (0 = leave it)",
              Kind::Bool, 0.f, 1.f, &g_WorldModelFix, nullptr },
            { "bmvr_debug_model_reset", "VR debug: load an identity MODEL matrix before each eye pass (repairs world brushes drawn with a leftover (+1,+1,0) model offset)",
              Kind::Bool, 0.f, 1.f, &g_DebugModelReset, nullptr },
            { "bmvr_light_cull_eye", "VR: deferred lights are culled from each eye's view, not the main view that follows the aim",
              Kind::Bool, 0.f, 1.f, &g_LightCullEyeView, nullptr },
            { "bmvr_flare_level", "VR: lens flare streaks stay level with the horizon when the head rolls (0 = stock: they roll with the head)",
              Kind::Bool, 0.f, 1.f, &g_FlareLevel, nullptr },
            { "bmvr_sprite_level", "VR: light glows and other view-facing sprites face each eye and stay level (0 = stock: they roll and turn with the head)",
              Kind::Bool, 0.f, 1.f, &g_SpriteLevel, nullptr },
            { "bmvr_particle_level", "VR: smoke/fog particles stay upright when the head rolls (0 = stock: they roll with the head)",
              Kind::Bool, 0.f, 1.f, &g_ParticleLevel, nullptr },
            { "bmvr_sprite_face", "VR: smoke/fog particles face the point between the eyes, so they do not swing when the head turns (0 = they turn with the head)",
              Kind::Bool, 0.f, 1.f, &g_SpriteFace, nullptr },
            { "bmvr_sprite_face_from", "VR: distance (units) from which such a particle fully faces you; nearer ones blend back to the view's axes",
              Kind::Float, 4.f, 200.f, nullptr, &g_SpriteFaceFrom },
            { "bmvr_glow_face_mode", "VR: light glows face each eye (0) or the point between the eyes (1)",
              Kind::Float, 0.f, 1.f, nullptr, &g_GlowFaceMode },
            { "bmvr_screen_flicker", "VR: share of the game's fast brightness flicker that monitors and TVs keep (1 = the game's own, 0 = steady)",
              Kind::Float, 0.f, 1.f, nullptr, &g_ScreenFlicker },
            { "bmvr_vm_fx_catchup", "VR: muzzle flashes follow the gun while moving (0 = old: they trail behind when strafing)",
              Kind::Bool, 0.f, 1.f, &g_ViewmodelFxCatchUp, nullptr },
            { "bmvr_flare_eye_axis", "VR: lens flares lay out around each eye's view axis instead of the image centre",
              Kind::Bool, 0.f, 1.f, &g_FlareEyeAxis, nullptr },
            { "bmvr_pixelvis_per_eye", "VR: each eye keeps its own glow visibility queries (0 = stock: the eyes share one, glows can drop out)",
              Kind::Bool, 0.f, 1.f, &g_PixelVisPerEye, nullptr },
            { "bmvr_glow_count_depth_fix", "VR: glow visibility counts the full proxy (0 = glows show at full brightness through objects when a sliver peeks out)",
              Kind::Bool, 0.f, 1.f, &g_GlowCountDepthFix, nullptr },
            { "bmvr_mc_hand_snapshot", "VR (MulticoreMode): hands and laser of both eyes come from one snapshot per frame (0 = live state, can differ per eye)",
              Kind::Bool, 0.f, 1.f, &g_McHandSnapshot, nullptr },
            { "bmvr_godray_radial_mask", "VR: god ray mask tested as if the head looked level toward the light (0 = stock depth along the view axis: rays come and go as the head pitches)",
              Kind::Bool, 0.f, 1.f, &g_GodRayRadialMask, nullptr },
            { "bmvr_godray_jitter", "VR: god ray blur starts each pixel's taps at a per-pixel offset (0 = stock: the taps show as stacked layers that swing with the head)",
              Kind::Bool, 0.f, 1.f, &g_GodRayJitter, nullptr },
            { "bmvr_godray_disc_world", "VR: suns and moons stay round and level wherever you look: god ray sun disc, moon sprite, Xen sun flares (0 = stock: oval off-centre)",
              Kind::Bool, 0.f, 1.f, &g_GodRayDiscWorld, nullptr },
            { "bmvr_godray_fade_world", "VR: god ray glow + rays fade with the distance on a level plane facing the light (0 = stock: distance in eye UV)",
              Kind::Bool, 0.f, 1.f, &g_GodRayFadeWorld, nullptr },
            { "bmvr_godray_samples", "VR test: god ray taps 0 = game's (64), 1 = 32, 2 = 16, 3 = 128; only while in a level, the game's value is put back on level shutdown",
              Kind::Float, 0.f, 3.f, nullptr, &g_GodRaySamples },
            { "bmvr_godray_blur_scale", "VR: god ray blur size: 0 full (stock), 1 half, 2 quarter (default)",
              Kind::Float, 0.f, 2.f, nullptr, &g_GodRayBlurScale },
            { "bmvr_godray_log", "VR debug: log the next N god ray blur/mask draws (eye, light index, screen position, mask result)",
              Kind::Float, 0.f, 20000.f, nullptr, &g_GodRayLog },
            { "bmvr_xen_fog_noise", "VR: Xen fog noise: 0 stock (each eye's view direction, at infinity in stereo), 1 from the centre eye (flat look, on the surfaces), 2 fixed to the world (bmvr_xen_fog_noise_size), 3 auto (world near, centre eye far)",
              Kind::Float, 0.f, 3.f, nullptr, &g_XenFogNoiseMode },
            { "bmvr_xen_fog_world_near", "VR: Xen fog noise auto mode: fixed to the world up to this distance from the eye, units",
              Kind::Float, 0.f, 8192.f, nullptr, &g_XenFogWorldNear },
            { "bmvr_xen_fog_world_far", "VR: Xen fog noise auto mode: centre-eye direction from this distance on, units",
              Kind::Float, 16.f, 16384.f, nullptr, &g_XenFogWorldFar },
            { "bmvr_xen_fog_noise_size", "VR: Xen global fog noise size, units per texture repeat",
              Kind::Float, 16.f, 4096.f, nullptr, &g_XenFogNoiseSize },
            { "bmvr_test_hint", "VR test: usage hint N stays up (1 flick to close ... 10 both hands, 11 LOADING; 0 = off)",
              Kind::Float, 0.f, 17.f, nullptr, &g_TestHint },
            { "bmvr_sync_probe", "VR test: the next N eye draws log SyncProbe lines (eye, HUD hand, gun wrist, cuff cap, laser start)",
              Kind::Float, 0.f, 20000.f, nullptr, &g_SyncProbeEyes },
            { "bmvr_tram_trace", "VR test: the next N frames on a rail tram log TramTrace lines (drawn tram yaw, view turn, eye on the tram)",
              Kind::Float, 0.f, 20000.f, nullptr, &g_TramTrace },
            { "bmvr_hand_frame_owner", "VR: who draws each hand is settled per frame (0 = by time: a frame without hands when the gun is put away)",
              Kind::Bool, 0.f, 1.f, &g_HandFrameOwner, nullptr },
            { "bmvr_hand_trace", "VR test: the next N eye draws log HandTrace lines (who drew each hand, NONE or TWO = wrong)",
              Kind::Float, 0.f, 200000.f, nullptr, &g_HandTrace },
            { "bmvr_hold_trace", "VR test: the next N draws of a hand on a door / lever handle log HoldTrace lines (drawn wrist in the drawn handle's bones)",
              Kind::Float, 0.f, 20000.f, nullptr, &g_HoldTrace },
            { "bmvr_viewproj_normal_fix", "VR: ropes get the same normals in both off-centre eyes (0 = stock: one eye's ropes can sit in their own shadow)",
              Kind::Bool, 0.f, 1.f, &g_ViewProjNormalFix, nullptr },
            { "bmvr_eye_bloom", "VR: bloom + auto-exposure on the eyes (0 = skipped on the eyes)",
              Kind::Bool, 0.f, 1.f, &g_EyeBloom, nullptr },
            { "bmvr_fxaa_apply", "VR: send the bmvr_fxaa_* values to FXAA (0 = stock: the game sends all 0, mat_fxaa_* have no effect)",
              Kind::Bool, 0.f, 1.f, &g_FxaaApply, nullptr },
            { "bmvr_fxaa_subpixel", "VR: FXAA sub-pixel smoothing (0 = off, 0.25 = mod default, 0.75 = FXAA default, 1 = softest)",
              Kind::Float, 0.f, 1.f, nullptr, &g_FxaaSubpixel },
            { "bmvr_fxaa_edge", "VR: FXAA edge contrast needed to smooth (0.063 = most edges, 0.166 = FXAA default, 0.333 = fewest)",
              Kind::Float, 0.f, 0.5f, nullptr, &g_FxaaEdgeThreshold },
            { "bmvr_fxaa_edge_min", "VR: FXAA skips darks below this contrast (0.0312 = treats most, 0.0833 = FXAA default)",
              Kind::Float, 0.f, 0.1f, nullptr, &g_FxaaEdgeThresholdMin },
            { "bmvr_follow_scripted_camera", "VR: cutscene cameras (drag scene, tram) turn the view; the head turns relative to them (0 = head only)",
              Kind::Bool, 0.f, 1.f, &g_FollowScriptedCamera, nullptr },
            { "bmvr_follow_ride_yaw", "VR: trains/trams that turn the player's view turn the VR view with them (0 = the view keeps its world heading)",
              Kind::Bool, 0.f, 1.f, &g_FollowRideYaw, nullptr },
            { "bmvr_ride_yaw_smooth", "VR: seconds over which a train's turn reaches the view (0 = at once, stepped)",
              Kind::Float, 0.f, 1.f, nullptr, &g_RideYawSmoothSec },
            { "bmvr_glow_hold", "VR: seconds a dimming light glow keeps its brightness before it fades (0 = off; stops flicker behind dirty glass / at the view edge)",
              Kind::Float, 0.f, 2.f, nullptr, &g_GlowHold },
            { "bmvr_glow_smooth", "VR: light glow brightness averaged over both eyes and smoothed over this many seconds (0 = off, per-eye raw)",
              Kind::Float, 0.f, 0.5f, nullptr, &g_GlowSmooth },
            { "bmvr_glow_hide_ms", "VR: a glow hidden this many ms in an eye goes dark at once despite smoothing (no glow through walls)",
              Kind::Float, 0.f, 500.f, nullptr, &g_GlowHideMs },
            { "bmvr_glow_fade_mode", "VR: light glow fade: 1 = new, 0 = old (a glow only one eye sees goes dark on a hitch and comes back slowly), to compare",
              Kind::Float, 0.f, 1.f, nullptr, &g_GlowFadeMode },
            { "bmvr_loading_card", "VR: LOADING card on the eyes during in-game loads (0 = old frozen world; test switch)",
              Kind::Bool, 0.f, 1.f, &g_LoadingCard, nullptr },
            { "bmvr_load_end_steady", "VR: the finished loading screen closes once this many frames in a row came on time (0 = Black Mesa's own fade, about a second)",
              Kind::Float, 0.f, 120.f, nullptr, &g_LoadEndSteadyPairs },
            { "bmvr_post_copy_swap", "VR: post-process eye copies swap images instead of copying (same image, less GPU work; 0 = stock copies)",
              Kind::Bool, 0.f, 1.f, &g_PostCopySwap, nullptr },
            { "bmvr_shadows_once", "VR: light shadow maps rendered once per frame, the second eye reuses them (same image, less CPU/GPU; 0 = per eye)",
              Kind::Bool, 0.f, 1.f, &g_ShadowsOncePerFrame, nullptr },
            { "bmvr_sun_shadows_once", "VR: sun shadow maps drawn once per frame, the second eye reuses them (0 = per eye)",
              Kind::Bool, 0.f, 1.f, &g_SunShadowsOncePerFrame, nullptr },
            { "bmvr_device_lock_bias", "VR: cheaper graphics device lock for the render thread (0 = stock)",
              Kind::Bool, 0.f, 1.f, &g_DeviceLockBias, nullptr },
            { "bmvr_shadows_once_test", "VR test: second eye skips every light shadow render, matched or not (negative control for bmvr_shadows_once)",
              Kind::Bool, 0.f, 1.f, &g_ShadowsOnceTestSkipAll, nullptr },
            { "bmvr_cpu_sample", "VR test: sample the main and render thread's CPU for this many seconds and log where it goes",
              Kind::Float, 0.f, 120.f, nullptr, &g_CpuSampleSeconds },
            { "bmvr_post_copy_swap_alpha", "VR test: post copy swap also on RGB-only passes (1); 2/3 = and clear the owed eye to alpha 0/1 (shows any use of that alpha)",
              Kind::Float, 0.f, 3.f, nullptr, &g_PostCopySwapAlpha },
            { "bmvr_headset_smoothing", "VR: the headset's own software makes in-between frames (0 off, 1 when the game is too slow, 2 always half rate; must be on in the VR software too)",
              Kind::Float, 0.f, 2.f, nullptr, &g_HeadsetSmoothing },
            { "bmvr_foveated", "VR: foveated rendering, coarser shading away from the centre (0 off, 1 fixed lens centre, 2 eye-tracked; needs Foveated 1/2 at game start)",
              Kind::Float, 0.f, 2.f, nullptr, &g_Foveated },
            { "bmvr_foveated_gaze_step", "VR: eye-tracked foveation moves its centre only after the gaze moved this far (tangent units, 0.02 = ~1 deg)",
              Kind::Float, 0.f, 0.2f, nullptr, &g_FoveatedGazeStep },
            { "bmvr_foveated_inner", "VR: foveated full-rate radius (fraction of half the eye height on the PS VR2; same angle on other headsets)",
              Kind::Float, 0.05f, 2.f, nullptr, &g_FoveatedInner },
            { "bmvr_foveated_mid", "VR: foveated half-rate (2x1/1x2) ring outer radius",
              Kind::Float, 0.05f, 3.f, nullptr, &g_FoveatedMid },
            { "bmvr_foveated_outer", "VR: foveated 2x2 ring outer radius (4x4 beyond, where supported)",
              Kind::Float, 0.05f, 4.f, nullptr, &g_FoveatedOuter },
            { "bmvr_foveated_soft", "VR: foveation ring edges blended over this width (same units as the radii, 0 = hard edges)",
              Kind::Float, 0.f, 0.3f, nullptr, &g_FoveatedSoftEdge },
            { "bmvr_particles_last", "VR: particles drawn after the rest of the translucent pass also without MSAA (splash over water; with MSAA the 1x switch already does it)",
              Kind::Bool, 0.f, 1.f, &g_ParticlesLast, nullptr },
            { "bmvr_title_level", "VR: intro logo / chapter titles level in the room at the head's yaw (0 = head-locked)",
              Kind::Bool, 0.f, 1.f, &g_TitleLevel, nullptr },
            { "bmvr_title_glow", "VR: intro logo / credits / chapter titles with flat Black Mesa's HUD bloom + scanlines",
              Kind::Bool, 0.f, 1.f, &g_TitleGlow, nullptr },
            { "bmvr_boot_hud_inset", "VR: HEV boot-up HUD: left text / suit figure moved this many pixels (1920-wide screen) toward the centre",
              Kind::Float, 0.f, 500.f, nullptr, &g_BootHudInset },
            { "bmvr_boot_hud_scale", "VR: HEV boot-up HUD layer width (1 = pause menu / title width)",
              Kind::Float, 0.5f, 2.f, nullptr, &g_BootHudScale },
            { "bmvr_glow_proxy_scale", "VR test: glow occlusion test area this many times wider (1 = stock): finer visibility steps, less flicker",
              Kind::Float, 1.f, 8.f, nullptr, &g_GlowProxyScale },
            { "bmvr_rpg_ring_scale", "VR: size of the spinning red lines around the RPG laser point (1 = flat HUD size)",
              Kind::Float, 0.1f, 3.f, nullptr, &g_VrRpgRingScale },
            { "bmvr_pose_hold_deg", "VR test: keep the previous head pose until the head turns more than this many degrees (0 = off)",
              Kind::Float, 0.f, 1.f, nullptr, &g_PoseHoldDeg },
            { "bmvr_pose_hold_mm", "VR test: keep the previous head pose until the head moves more than this many mm (0 = off)",
              Kind::Float, 0.f, 20.f, nullptr, &g_PoseHoldMm },
            { "bmvr_hide_xog", "VR debug: skip Xen fog (Xog) draws: 1 = global fog, 2 = fog volumes, 3 = both",
              Kind::Float, 0.f, 3.f, nullptr, &g_DebugHideXog },
            { "bmvr_flare_log", "VR debug: log lens flare screen positions + visibility per eye (each switch-on starts fresh line caps)",
              Kind::Bool, 0.f, 1.f, &g_FlareLog, nullptr },
            { "bmvr_freeze_head", "VR debug: the game view keeps the current head pose (SteamVR still reprojects it to the real head); hands keep tracking",
              Kind::Bool, 0.f, 1.f, &g_FreezeHead, nullptr },
            { "bmvr_collision_shapes", "VR debug: draw what the gun / crowbar wall check traces (panel Debug row Show collision shapes)",
              Kind::Bool, 0.f, 1.f, &g_DebugCollisionShapes, nullptr },
            { "bmvr_collision_scale", "VR test: gun / crowbar / hand wall-check box sizes x this (panel Debug row Collision box scale)",
              Kind::Float, 0.1f, 2.f, nullptr, &g_CollisionScale },
            { "bmvr_glow_trace", "VR debug: record every light glow's brightness + frame timing for N seconds into VR/glowtrace-*.csv",
              Kind::Float, 0.f, 120.f, nullptr, &g_GlowTraceSeconds },
            { "bmvr_menu_smooth", "VR: menu pointer smoothing in seconds (lower = more direct)",
              Kind::Float, 0.02f, 0.6f, nullptr, &g_MenuCursorSmoothSec },
        };

        enum class Reg { NotYet, Done, Failed };
        bool g_Registered = false;
        bool g_Gave_up = false;
        int g_Attempts = 0;

        template <typename T>
        T& Field(void* obj, size_t off) { return *reinterpret_cast<T*>(static_cast<uint8_t*>(obj) + off); }

        float CurrentDefault(const VrCvar& c)
        {
            if (c.kind == Kind::Bool)
                return (c.boolTarget && *c.boolTarget) ? 1.f : 0.f;
            return c.floatTarget ? *c.floatTarget : 0.f;
        }

        void FormatValue(const VrCvar& c, float v, char* out, int cap)
        {
            if (c.kind == Kind::Bool)
                _snprintf(out, cap, "%d", v != 0.f ? 1 : 0);
            else
                _snprintf(out, cap, "%g", v);
            out[cap - 1] = 0;
        }

        // Same representation tier1's InternalSetValue leaves behind.
        void WriteValue(VrCvar& c, float v)
        {
            if (!(v >= c.minVal))   // NaN too
                v = c.minVal;
            if (v > c.maxVal)
                v = c.maxVal;
            void* o = c.obj;
            const uint32_t key = reinterpret_cast<uint32_t>(o);
            union { float f; uint32_t u; } fu;
            fu.f = v;
            Field<uint32_t>(o, 0x2C) = fu.u ^ key;
            Field<uint32_t>(o, 0x30) = static_cast<uint32_t>(static_cast<int>(v)) ^ key;
            FormatValue(c, v, c.str, kStrCap);
        }

        float ReadValue(const VrCvar& c)
        {
            const void* o = c.obj;
            const uint32_t key = reinterpret_cast<uint32_t>(o);
            union { float f; uint32_t u; } fu;
            fu.u = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(o) + 0x2C) ^ key;
            return fu.f;
        }

        bool CallGetNameAt(void* obj, int slot, const char*& out)
        {
            out = nullptr;
            BMVR_TRY
            {
                void** vt = *reinterpret_cast<void***>(obj);
                using tGetName = const char*(__thiscall*)(void*);
                out = reinterpret_cast<tGetName>(vt[slot])(obj);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return true;
        }

        bool ReportsName(void* obj, const char* name)
        {
            for (int slot : kGetNameSlots)
            {
                const char* got = nullptr;
                if (CallGetNameAt(obj, slot, got) && got == name)
                    return true;
            }
            return false;
        }

        bool CallRegister(void* icvar, void* obj)
        {
            BMVR_TRY
            {
                void** vt = *reinterpret_cast<void***>(icvar);
                using tRegister = void(__thiscall*)(void*, void*);
                reinterpret_cast<tRegister>(vt[kICvarRegisterConCommand])(icvar, obj);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return true;
        }

        bool CopyTemplate(const void* tmpl, void* dst)
        {
            BMVR_TRY
            {
                std::memcpy(dst, tmpl, kCloneBytes);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return true;
        }

        void* FindTemplate(Game* game)
        {
            // Plain archived client.dll cvars (no callbacks, no material-thread flag).
            for (const char* name : { "cl_auto_crouch_jump", "cl_ironsight_sticky", "hud_fastswitch" })
            {
                void* c = game->FindConVar(name);
                if (!c)
                    continue;
                void* parent = nullptr;
                BMVR_TRY { parent = Field<void*>(c, 0x1C); }
                __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
                if (parent != c)
                    continue;
                Game::logMsg("VR cvars: template '%s' at %p", name, c);
                return c;
            }
            return nullptr;
        }

        Reg RegisterAll(Game* game)
        {
            void* icvar = game->m_Cvar;
            void* tmpl = icvar ? FindTemplate(game) : nullptr;
            if (!tmpl)
                return Reg::NotYet;
            int ok = 0;
            for (VrCvar& c : g_Cvars)
            {
                if (game->FindConVar(c.name))
                {
                    Game::logMsg("VR cvars: %s already exists, skipped", c.name);
                    continue;
                }
                std::memset(c.obj, 0, sizeof(c.obj));
                if (!CopyTemplate(tmpl, c.obj))
                    return Reg::Failed;
                void* o = c.obj;
                Field<void*>(o, 0x04) = nullptr;                 // m_pNext
                Field<uint32_t>(o, 0x08) = 0;                    // m_bRegistered (+pad)
                Field<const char*>(o, 0x0C) = c.name;
                Field<const char*>(o, 0x10) = c.help;
                // Not archived: VR/config.txt (the VR settings panel) is the one
                // place these are stored. Archived, config.cfg overrode the panel
                // at every start and kept stale values (2026-10-27).
                Field<int>(o, 0x14) = 0;
                Field<void*>(o, 0x1C) = o;                       // m_pParent
                FormatValue(c, CurrentDefault(c), c.def, kStrCap);
                Field<const char*>(o, 0x20) = c.def;
                Field<char*>(o, 0x24) = c.str;
                Field<int>(o, 0x28) = kStrCap;
                std::memset(static_cast<uint8_t*>(o) + 0x34, 0, kCloneBytes - 0x34); // min/max off, no callbacks
                WriteValue(c, CurrentDefault(c));

                if (!ReportsName(o, c.name))
                {
                    Game::logMsg("VR cvars: clone of the template does not report its name - layout differs, giving up");
                    return Reg::Failed;
                }
                if (!CallRegister(icvar, o) || game->FindConVar(c.name) != o)
                {
                    Game::logMsg("VR cvars: RegisterConCommand failed for %s, giving up", c.name);
                    return Reg::Failed;
                }
                ++ok;
            }
            Game::logMsg("VR cvars: registered %d", ok);
            return Reg::Done;
        }
    }

    void TickVrCvars(Game* game)
    {
        if (!game || g_Gave_up)
            return;
        if (!g_Registered)
        {
            if (++g_Attempts > 600)
            {
                g_Gave_up = true;
                Game::logMsg("VR cvars: no usable template cvar, menu/console settings off (VR/config.txt still applies)");
                return;
            }
            const Reg r = RegisterAll(game);
            if (r == Reg::Failed)
            {
                g_Gave_up = true;
                return;
            }
            if (r == Reg::NotYet)
            {
                if (g_Attempts == 1 || g_Attempts % 120 == 0)
                    Game::logMsg("VR cvars: not registered yet (attempt %d)", g_Attempts);
                return;
            }
            g_Registered = true;
            for (VrCvar& c : g_Cvars)
            {
                WriteValue(c, CurrentDefault(c));
                c.lastSeen = ReadValue(c);
            }
        }
        // A console change writes its flag; a panel change (flag moved, cvar
        // still at the last seen value) is mirrored into the cvar.
        for (VrCvar& c : g_Cvars)
        {
            float v = ReadValue(c);
            if (v == c.lastSeen)
            {
                float flag = CurrentDefault(c);
                if (flag != flag && c.floatTarget)
                    flag = *c.floatTarget = c.minVal;   // NaN never compares equal: it was mirrored and logged every frame
                if (flag != v)
                {
                    WriteValue(c, flag);
                    c.lastSeen = ReadValue(c);
                }
                continue;
            }
            Game::logMsg("VR cvar %s: console value %g copied into the flag (was %g)", c.name, v, CurrentDefault(c));
            if (!(v >= c.minVal) || !(v <= c.maxVal))
            {
                // Out of range or NaN: the cvar gets the value in use, or it
                // would differ from lastSeen again next frame (NaN).
                v = v > c.maxVal ? c.maxVal : c.minVal;
                WriteValue(c, v);
            }
            c.lastSeen = ReadValue(c);
            if (c.kind == Kind::Bool && c.boolTarget)
                *c.boolTarget = v != 0.f;
            else if (c.floatTarget)
                *c.floatTarget = v;
        }
    }

    const char* VrCvarNameFor(const void* target)
    {
        if (!target)
            return nullptr;
        for (const VrCvar& c : g_Cvars)
            if (static_cast<const void*>(c.boolTarget) == target || static_cast<const void*>(c.floatTarget) == target)
                return c.name;
        return nullptr;
    }
}
