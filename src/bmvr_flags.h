#pragma once
#include <atomic>
#include <Windows.h>
#include <cstdint>
#include <string>
#include <unordered_map>

struct IDirect3DDevice9;
struct IDirect3DTexture9;
struct IDirect3DSurface9;
class Game;

// Crash-sticky retries of L4D2VR mechanisms the old OpenXR prototype banned.
// If Black Mesa dies mid-attempt, the in-progress flag remains on disk and
// that attempt is skipped next launch. Successful completion deletes the flag.
// Durable skips also live in bmvr_skip.txt next to bms.exe (probe loop + DLL).

namespace bmvr
{
    // Time stamps other threads check: set with TickStamp (0 = never), read with StampFresh.
    // TickStamp is up to 1 ms ahead of the clock, which stands still for ~16 ms at a time. Plain
    // "now - stamp < ms" then wraps to 4 billion = "long ago": the flat laser beam came back over the
    // world beam in 17-52 % of frames at 90 fps (measured under Proton, user's captures 2026-12-24).
    inline DWORD TickStamp() { return GetTickCount() | 1u; }
    inline bool StampFresh(DWORD stamp, int ms) { return stamp != 0 && static_cast<int>(GetTickCount() - stamp) < ms; }

    void SetDllModule(HMODULE module);
    HMODULE DllModule();
    void InitFromDisk();
    // This DLL's PE time stamp. The clang build makes it a hash of the contents (/Brepro), so every different build has
    // its own, uncommitted ones too, and the same commit always the same. Never use __DATE__ / __TIME__ for this.
    unsigned BuildId();
    void StartWatchdog();
    // Address-space monitor (src/bmvr_vamap.cpp): VA lines + VR/vamap-*.txt.
    void StartVaMonitor();
    void NoteVaPhase(int phase, const char* map);   // 0 other, 1 loading, 2 gameplay

    void Log(const char* fmt, ...);
    void SetStage(const char* stage);
    // New game UI study (2026-11-23): DXVK reports every shared texture or
    // surface (created or opened from a handle). Logged; the ones on the VR
    // (game) device are kept so `dump` can write them to VR/.
    void NoteSharedResource(void* device, IDirect3DTexture9* texture, IDirect3DSurface9* surface, const char* kind,
        bool opened, void* handle);
    // A shared texture was bound for drawing (SetTexture). On the game device
    // the last one bound in a frame is the top UI layer the game composites.
    void NoteSharedTextureBound(void* device, void* texture);
    // UI device window (second device, 1x1 back buffer), or nullptr.
    void SetNewUiWindow(void* hwnd);
    void* NewUiWindow();

    bool TryHmdFramebuffer();
    bool TryHmdNative();
    bool TryNamedRenderTargets();
    bool TryStereoRenderView();
    bool TryMenuCompositor();
    bool TryRelativeHmdLook();
    bool TryMatQueue();
    bool TryOffscreenHmd();
    // LITERAL FullFrame/G-buffer at SteamVR rec. The 2026-08-26 miss
    // (worldMatch+redirect drew HWND 2560x1440 into 2544x2480) is explained:
    // FullFrame never grew, so worldMatch stayed 0 and the viewport/view-lock
    // fixes never engaged. Retried behind WorldRenderAtEyeSize in config.txt.
    bool TryOffscreenWorldGrow();
    // Grow gate for `_rt_FullFrameFB*`. FullFrame is created at SetMode, before
    // Game hooks. Early CreateNamedRT (InstallEarlyFramebufferHook) must be
    // live by then. Menu maps no longer block grow — New Game reused the
    // background01 HWND RTs and left worldMatch=0 (G2, 2026-09-05).
    bool WorldRtGrowActive();
    // Peeked from GetLevelNameShort during CreateNamedRT / LevelInit.
    // background* still blocks OffscreenWorldMatchesEyes (menu 2D path).
    void NoteEngineMapName(const char* map);
    // A level the player plays in (not "dedicated", not a menu background
    // map). The one map classifier: VR::IsGameplayMapName uses it too.
    bool MapNameIsGameplay(const char* map);
    // gbmatch keeps CViewSetup at HWND/G-buffer size unless FullFrame and
    // G-buffers actually allocated at offscreen eye size (native HMD pixels).
    bool UseGbMatchViewLock();
    bool OffscreenWorldMatchesEyes();
    // OpenXR helper session: stereo views must use HMD-aspect pixels so ATW
    // does not warp a 16:9 framebuffer. Disables the flashlight gbmatch lock.
    void SetOpenXrHelperSession(bool active);

    void DisableNamedRenderTargets(const char* reason);
    void DisableStereoRenderView(const char* reason);
    void PersistSkip(const char* name, const char* reason);

    void BeginRisky(const wchar_t* name);
    void EndRisky(const wchar_t* name);

    // Set around MaterialSystem CreateNamedRenderTarget for one scene RT.
    // DXVK stamps hlvr_msaa on color and depth created on this thread at
    // that size. Width/height 0 means "whatever size this call creates".
    // Eye MSAA post switch (implemented in DXVK d3d9_device.cpp): Retire at
    // the start of post-processing resolves the eye colour + depth once and
    // makes every later use of those surfaces 1x; Begin undoes it at eye start.
    void MsaaEyeRetire(IDirect3DDevice9* device, IDirect3DSurface9* color, IDirect3DSurface9* depth);
    void MsaaEyeBegin(IDirect3DDevice9* device, IDirect3DSurface9* color, IDirect3DSurface9* depth);
    // Audit: " ms=N ret=R pend=P sic=S" for a depth surface (eye MSAA state), "" when not multisampled.
    void MsaaDepthStateText(IDirect3DSurface9* depth, char* out, size_t outSize);

    struct Hl2vrMsaaScope
    {
        static int& Depth()
        {
            static thread_local int depth = 0;
            return depth;
        }
        static uint32_t& Width()
        {
            static thread_local uint32_t width = 0;
            return width;
        }
        static uint32_t& Height()
        {
            static thread_local uint32_t height = 0;
            return height;
        }
        static bool Active() { return Depth() > 0; }
    };

    class Hl2vrMsaaScopeGuard
    {
    public:
        Hl2vrMsaaScopeGuard(bool enable, uint32_t width, uint32_t height)
            : m_on(enable)
        {
            if (!m_on)
                return;
            int& depth = Hl2vrMsaaScope::Depth();
            if (depth == 0)
            {
                Hl2vrMsaaScope::Width() = width;
                Hl2vrMsaaScope::Height() = height;
            }
            ++depth;
        }
        ~Hl2vrMsaaScopeGuard()
        {
            if (m_on && Hl2vrMsaaScope::Depth() > 0)
                --Hl2vrMsaaScope::Depth();
        }
        Hl2vrMsaaScopeGuard(const Hl2vrMsaaScopeGuard&) = delete;
        Hl2vrMsaaScopeGuard& operator=(const Hl2vrMsaaScopeGuard&) = delete;
    private:
        bool m_on;
    };

    // L4D2VR/Portal2: G-buffer = OpenVR recommended size. Window-fit is only
    // the fallback if recommended size crash-stickies. GetScreenSize must
    // return the same values or HUD composite uses 16:9 CViewSetup on HMD RTs.
    void ComputeHmdFramebufferSize(uint32_t recW, uint32_t recH, uint32_t winW, uint32_t winH, float projAspect);
    void FitHmdAspectInWindow(uint32_t winW, uint32_t winH, float aspect, uint32_t& eyeW, uint32_t& eyeH);
    // GMod/L4D2VR: OpenVR recommended * RenderScale, 16-aligned, cap 4096.
    // Independent of HWND. False if offscreen path is skipped or rec is unknown.
    bool ComputeOffscreenEyeSize(uint32_t& width, uint32_t& height);
    // Why OffscreenWorldMatchesEyes() is true or false, for the render-path log.
    void DescribeWorldRtMatch(char* buf, size_t size);
    // `_rt_FullFrameFB*` target size. False unless WorldRtGrowActive.
    bool ComputeGrownWorldFramebuffer(uint32_t& width, uint32_t& height);
    // `_rt_gb*` target size. Additionally requires FullFrame to already be at
    // eye size, so the two never disagree (that mismatch is the hmd_world warp).
    bool ComputeGrownWorldGbuffer(uint32_t& width, uint32_t& height);
    // Size to pass to SetRenderTargetFrameBufferSizeOverrides. Eye size only
    // after FullFrame already allocated at that size. Otherwise false so the
    // caller pins HWND — advertising 3168 here before FullFrame grew is what
    // created 3168 G-buffers behind a 2560 FullFrame (flashlight + ghost world,
    // 2026-09-01).
    // Explicit eye-sized render targets by exact name. Bloom: own depth,
    // aux class. Scene: keeps the engine's depth (it binds the G-buffer depth
    // with it) and counts as an eye-sized world target.
    enum class EyeRtClass { None, Bloom, Scene };
    EyeRtClass EyeScaledRtClass(const char* name);
    bool EyeScaledRtSize(const char* name, uint32_t& width, uint32_t& height);
    bool HaveHmdFramebufferSize(uint32_t& width, uint32_t& height);
    // Cached game HWND (Valve001 / "Black Mesa"). Null while the window is
    // missing; re-searched at most every 250 ms. Never call FindWindow per
    // D3D call — see QueryWindowClientSize.
    HWND GameWindow();
    // Client size of GameWindow(), cached for a few ms. Thread-safe.
    bool QueryWindowClientSize(uint32_t& width, uint32_t& height);
    // The thread that refreshes that cache (main/RenderView thread, every frame); others only read it.
    void NoteClientSizeRefreshThread();
    void InvalidateClientSizeCache();  // device Reset: the window size may have changed
    void InstallEarlyFramebufferHook();
    void InstallEngineRestartGuard();  // src/bmvr_restart_guard.cpp
    void SetGameplayWorldRts(bool gameplayMap);

    extern uint32_t g_RecommendedEyeWidth;
    extern uint32_t g_RecommendedEyeHeight;
    extern uint32_t g_FramebufferWidth;
    extern uint32_t g_FramebufferHeight;
    extern float g_RenderScale;
    extern float g_TurnSpeed;
    extern bool g_SnapTurning;
    // StopBrake=false (default; user 2026-12-06: feels bad, opt-in): letting the move stick go stops the player within a few ticks instead of
    // the engine's ground-friction coast (~0.5 s / ~1 m from run speed, worse with sv_always_run).
    // CreateMove sends a move against the velocity, sized so the engine's acceleration never reverses it.
    extern bool g_StopBrake;
    // Walk direction (config WalkDir), what stick forward means (hooks.cpp CreateMove):
    // kWalkHead = where the head looks (default, old behaviour); kWalkHand = where the controller
    // holding the move stick points (Pavlov's default); developer options (user 2026-12-15: games
    // offer head and hand): kWalkBody = an estimate of where the body faces (VR::UpdateWalkBodyYaw:
    // glances inside the BodyYaw dead zone and anything while walking stay out, past the hard
    // limit it is dragged along), kWalkTurnOnly = the turn stick / snap turns (VR::PairYaw), head
    // and hands ignored. Old key WalkDirection (0 head, 1 body, 2 turn only, 3 hand) is read once.
    enum : int { kWalkHead = 0, kWalkHand = 1, kWalkBody = 2, kWalkTurnOnly = 3 };
    extern float g_WalkDirection;
    extern float g_SnapTurnAngle;
    // sd805 / Portal 2 uncoupled viewmodel (Source units along controller axes).
    extern float g_ViewmodelPosOffsetX;
    extern float g_ViewmodelPosOffsetY;
    extern float g_ViewmodelPosOffsetZ;
    // Touch OpenXR aim origin sits ahead of grip. Extra ox pulls the gun
    // back along -forward (same as numpad 7/9). G2/Index/Vive stay 0.
    extern float g_ViewmodelPosOffsetXTouch;
    extern float g_ViewmodelAngOffsetX;
    extern float g_ViewmodelAngOffsetY;
    extern float g_ViewmodelAngOffsetZ;
    // L4D2VR tilts Vive wands -45°. G2 points more forward; default -35.
    // Quest/Touch OpenXR aim already points; that family uses
    // ControllerPitchTiltTouch (0) instead of this G2 default.
    extern float g_ControllerPitchTilt;
    extern float g_ControllerPitchTiltTouch;
    extern float g_ControllerPitchTiltIndex;
    extern float g_ControllerPitchTiltVive;
    // Player's extra gun pitch in degrees on top of the per-family tilt
    // (GunPitchOffset in config.txt, bmvr_gun_pitch / Options -> Game).
    extern float g_GunPitchOffset;
    float EffectiveControllerPitchTilt(uint32_t controllerFamily);
    // Trim applied to the firing pitch only, in degrees, positive = shoot
    // higher. Leaves the viewmodel alone, so it corrects a grip that aims low
    // without disturbing tuned weapon poses. Live-tune with Ctrl+Numpad +/-.
    extern float g_AimPitchOffset;
    // Drop the weapon-recoil term from the server's shot direction so sustained
    // fire stops walking upward. The viewmodel still kicks.
    extern bool g_DisableRecoilAim;
    extern float g_IPDScale;
    extern float g_HeightOffsetCm;
    extern bool g_AutoMatQueueMode;
    // Default play path: 1x-eye stereo + SetThreadMode(2) after warmup.
    // Menu / load stay queue 0. Config MulticoreMode=false turns it off.
    extern bool g_MulticoreMode;
    // HL2VR hlvr_msaa. 0 is off; 2 / 4 / 8 / 16 are sample counts. Applied in
    // DXVK to separate-depth scene render targets (not the swapchain, not the
    // private eye copies). Set by VR/config.txt `Msaa`. The Advanced Video
    // dropdown stays stock (None / FXAA); rewriting it crashes that page.
    // A crash during the scoped create persist-skips it (g_MsaaAllowed = false).
    extern uint32_t g_Msaa;
    extern bool g_AlphaToCoverage;   // AlphaToCoverage (default true, needs Msaa): alpha-tested draws use the eye MSAA samples (foliage, fences)
    extern float g_LodBias;          // LodBias (default 0): extra mip LOD bias in the 3D views (softer textures; foliage/fences more solid)
    extern bool g_RefractOncePerEye; // RefractOncePerEye (default true): glass refraction copied once per eye
    extern float g_RefractCopiesPerEye; // RefractCopiesPerEye (1..20, default 18): copies per eye RefractOncePerEye lets through
    extern float g_MsaaF;           // VR panel copy of g_Msaa (0/2/4); applied live by recreating the eyes
    extern bool g_SunShadowAlign; // SunShadowAlign (default true): the sun shadow gather reads the depth of its own pixel
    extern bool g_MsaaParticles1x; // MsaaParticles1x (default true, needs Msaa): particles drawn last, on the 1x resolve (the gun too in frames with particles)
    extern bool g_MsaaPostSwitch;   // MsaaPostSwitch (default true): post chain on the 1x resolve
    // PostCopySwap (default true, panel DEBUG > LIGHTS & FRAME): the post chain's
    // eye -> _rt_FullFrameFB copies swap image storage in DXVK instead of copying
    // (same image; the copy still runs if anything reads the eye before the
    // next full-screen pass). The arm values are the thread id of the hook
    // that may swap / overwrite, 0 = not armed.
    extern bool g_PostCopySwap;
    // ShadowsOncePerFrame (default true, panel DEBUG > LIGHTS & FRAME): the deferred lights' shadow
    // atlas tiles are rendered by the first eye only; the second eye skips a light whose
    // render call (light, atlas slot, flags) matches one the first eye made in this stereo
    // pair (same frame, same content). Saves engine CPU (shadow views) and GPU.
    extern bool g_ShadowsOncePerFrame;
    // SunShadowsOncePerFrame: the sun's shadow maps are drawn by the first eye only, for the point between the eyes.
    extern bool g_SunShadowsOncePerFrame;
    // DeviceLockBias: the render thread takes the d3d9 device lock without a locked instruction (sync_recursive.h).
    extern bool g_DeviceLockBias;
    extern bool g_DepthRt32;  // scene depth the lights read: 32-bit float instead of the game's 16-bit
    // Bumped once per stereo pair on the main thread (dRenderView), before the first eye.
    extern int g_StereoPairSeq;
    // bmvr_shadows_once_test (test, not saved): the second eye skips every light shadow, matched or not.
    extern bool g_ShadowsOnceTestSkipAll;
    // bmvr_cpu_sample <s> (test, not saved): sample main + render thread CPU for s seconds, log the result.
    extern float g_CpuSampleSeconds;
    // PostCopySwapAlpha (cvar bmvr_post_copy_swap_alpha, default 1): 0 = an RGBA write is
    // needed to drop the debt, 1 = RGB-only writes count (eye alpha mid-post is
    // not needed), 2/3 = as 1 and the owed eye is cleared to alpha 0/1 (test).
    extern float g_PostCopySwapAlpha;
    extern volatile unsigned long g_PostSwapArmThread;
    extern volatile unsigned long g_FullOverwriteArmThread;
    extern bool g_MsaaAllowed;
    uint32_t NormalizeMsaa(int samples);
    extern bool g_Haptics;
    // Last round out of the gun (LastShotHaptic): 0 = the normal shot buzz, 1 = a double
    // buzz (default), 2 = one longer buzz. Amplitude = LastShotHapticStrength (0.05-1).
    extern float g_LastShotHaptic;
    extern float g_LastShotHapticStrength;
    // Trigger pulled on an empty gun (DryFireHaptic): 0 = no buzz, 1 = one tick,
    // 2 = a quick "nope" double tick (default). Amplitude = DryFireHapticStrength (0.05-1).
    extern float g_DryFireHaptic;
    extern float g_DryFireHapticStrength;
    // The heartbeat in both controllers while health is low (LowHealthHaptic, vr_heartbeat.h).
    extern bool g_LowHealthHaptic;
    extern float g_ScreenShakeHaptics;  // the game's screen shake in both hands, 0..1 at its strongest (0 = off)
    extern float g_HeartbeatStrength;   // its first beat, 0..1; the second is two thirds of it
    extern bool g_HideCrosshair;
    extern bool g_MatchHmdHz;
    extern bool g_DisableViewBob;
    // Gun hand left (CONTROLS > Gun hand): weapon model, gloves, grab zones,
    // manual reloads and HUD mirrored. The buttons and sticks are the bind
    // layout's (the "Left-handed" preset, vr_button_map.h), not this flag's.
    extern bool g_LeftHanded;
    // AutoRecenterOnResume (default true): closing the pause menu (GameUI) in
    // a map recenters the head position (not the turn direction), so a walk
    // away from the play spot while paused does not leave the eye in walls.
    extern bool g_AutoRecenterOnResume;
    extern bool g_HideLocalPlayerModel;
    // Hybrid VR hands: hide FP `arms` bodypart by zeroing studiohdr nummeshes
    // (not MATERIAL_VAR_NO_DRAW). Opposite of L4D2VR NativeViewmodelHandsOnly.
    extern bool g_HideViewmodelArms;
    // The mod's gloves (Black Mesa's arms, built from the game files) on each
    // controller where the game does not draw the hand. Default on.
    extern bool g_VrHandsGlovesEnabled;
    extern bool g_HevrShowArms, g_HevrLadderClearance, g_HevrChestClearance;
    extern float g_HevrBodyBackset, g_HevrBodySide, g_HevrBodyHeight;
    extern float g_HevrSuitModel;   // 0 = Gordon's suit, 1 = the multiplayer one
    extern bool g_HevrBank;
    extern bool g_HevrBodyTracking;
    extern bool g_HevrStretch;
    extern bool g_HevrTiptoe;
    extern bool g_HevrNeutral;
    extern bool g_HevrStains;
    extern bool g_HevrGibs, g_HevrGibDiagnostics;
    extern bool g_HevrAdaptiveReach, g_HevrShowChestInAir, g_HevrRefineBend;
    extern bool g_HevrLegacyWalking, g_HevrLegacyCrouch, g_HevrRequireEngineWalking;
    extern bool g_HevrNativeBody; // experimental, restart required
    extern bool g_HevrGameBody;
    // Temporary: right HEV glove off while holding a gun. Left stays on.
    // Both hands still draw when inventory is empty (intro tram, after HEV
    // before the first weapon).
    extern bool g_VrHandsRightEnabled;
    extern float g_VrHandsModelScale;
    // Debug boxes at each controller. Drawn if gloves are off, or if the glove
    // draw fails. Leave off once gloves are verified.
    extern bool g_VrHandsDebugBoxes;
    // Wrist HUD: health+suit flat on the off-hand, ammo sideways beside the gun hand.
    extern bool g_HandHud;
    // ... at the ends of the wrists instead: health at the off hand's, the ammo at the gun hand's with both hands on the gun.
    extern bool g_VrWristHud;
    extern float g_VrWristHudLook;   // 0 both arcs alike, 1 armor / the reserve in plates (vr_wrist_hud.cpp)
    extern bool g_VrWristHudArcsLevel;   // the arcs stay level with the numbers (only while those do)
    extern bool g_VrWristHudLevel;   // its numbers stay level when the hand turns; off: fixed to the wrist, the thumb's side up
    // Red flash on the eye edges when health or armor drops; strength = peak alpha.
    extern bool g_DamageFlash;
    extern float g_DamageFlashStrength;
    // Off-hand (health/suit) panel placement, relative to the controller after
    // the tilt/roll: size and offsets in game units, angles in degrees. Roll is
    // mirrored for a right-hand panel (left-handed play).
    extern float g_HandHudSize;
    extern float g_HandHudUp;
    extern float g_HandHudForward;
    extern float g_HandHudSide;
    extern float g_HandHudTilt;
    extern float g_HandHudRoll;
    // Aim marker preset (AimMarker, user 2026-11-27): 0 = off, 1 = red dot only
    // on guns without sights (tau, gluon, unscoped crossbow), 2 = red dot
    // (default), 3 = red dot + laser beam from the gun to where it points.
    // Replaces the VrCrosshair / VrLaserBeam switches (still read once as a
    // migration when AimMarker is missing).
    extern float g_AimMarker;
    // Dim "0" backing digits on the wrist HUD (HudLeadingZeros, user 2026-11-27:
    // "006" rockets looks lame): 0 = shown everywhere, 1 = off on ammo, 2 = off on ammo + health.
    // Player row in HUD since 2026-12-11 (HUD style covers it).
    extern float g_HudLeadingZeros;
    // Ammo HUD layout (AmmoHudLayout, user 2026-12-11): which built-in per-weapon
    // table places the ammo panel: 0 = Large, 1 = Compact (smaller, the user's
    // headset tuning). Each layout has its own tuning file (ammo_hud::Path).
    extern float g_AmmoHudLayout;
    // Ammo HUD size (AmmoHudScale): multiplier on the per-weapon panel size.
    extern float g_AmmoHudScale;
    // HUD style "Custom" copy of the rows the style covers ("Key=v,...",
    // vr_settings_panel.cpp StyleNext), as g_WeaponPresetCustom for Gunplay style.
    extern std::string g_HudPresetCustom;
    // Gun feel (plan bmvr-gun-feel): "Custom" copy as g_HudPresetCustom; g_GunFeelSaved =
    // developer "Save as Light/Standard/Heavy" values ("Key=v,...", config GunFeelLight/
    // Standard/Heavy) that replace the built-in preset; g_GunFeelSavedGen bumps on a change.
    extern std::string g_GunFeelPresetCustom;
    extern std::string g_GunFeelSaved[3];
    extern unsigned g_GunFeelSavedGen;
    // Gun auto pose (GunAutoPose, DEBUG row, vm_autopose): mod guns whose model
    // differs from Black Mesa's are moved so barrel + fist match Black Mesa's.
    // 0 = off, 1 = guns without hand tuning for that game (default), 2 = every
    // mod gun (hand tuning ignored; A/B against it).
    extern float g_GunAutoPose;
    inline int AimMarkerMode()
    {
        const int m = static_cast<int>(g_AimMarker + 0.5f);
        return m < 0 ? 0 : (m > 3 ? 3 : m);
    }
    inline bool AimLaserBeamOn() { return AimMarkerMode() == 3; }
    // Reticle size multiplier (panel developer row "Red dot size").
    extern float g_VrCrosshairScale;
    // The size row as drawn. The world dot has no dark rim (30 % wider than the disc) and looked smaller than the
    // flat dot at the same setting: 0.8 of it matches 0.7 of the flat one (user, headset 2026-12-21), so it is
    // drawn that much larger and sizes set for the flat dot keep their look.
    inline float AimDotScale(bool world)
    {
        const float s = (g_VrCrosshairScale > 0.05f && g_VrCrosshairScale <= 8.f) ? g_VrCrosshairScale : 1.f;
        return world ? s * (0.8f / 0.7f) : s;
    }
    // Reticle drawn as a red laser dot; false (config.txt only) = the amber ticks.
    extern bool g_VrCrosshairDot;
    // Developer row "Red dot as world glow" (on): the red dot drawn in the world as the game's RPG dot
    // (sprites/redglow1, additive) at the end of each world view's translucent pass, so water
    // reflections and bloom get it; off = the flat disc over the eye image (2026-12-21).
    extern bool g_VrAimDotWorld;
    // Strength of its halo: a second sprite at the RPG dot's size (8..16 u half size over 0..256 u,
    // C_EnvLaserDot::Draw), whose faint additive edge lights the surface around the dot; 0 = core only.
    extern float g_VrAimDotWorldGlow;
    // Halo size as a share of the RPG dot's (user 2026-12-21: the RPG dot is far too large), at red dot size 0.7;
    // it grows and shrinks with the red dot size.
    extern float g_VrAimDotWorldGlowSize;
    // World red dot in daylight: how much of the green and blue behind it is filtered out first (0 = off, the plain
    // additive glow). The scene is 8-bit: red added to a bright surface clipped to pale pink (user 2026-12-21).
    extern float g_VrAimDotWorldContrast;
    // World red dot: the overlay dot's solid disc in the middle of the glow (the glow texture alone has faded to
    // ~20 % red at that disc's edge: far fainter indoors, user 2026-12-21).
    extern bool g_VrAimDotWorldSolid;
    // Beam half width in game units (1 unit ~ 2.5 cm).
    extern float g_VrLaserWidth;
    // World laser beam (developer rows, on by default, 2026-12-23): drawn in the world like the red dot above (water reflections,
    // refraction, bloom) as a thin line with a soft glow, lit unevenly by hazy air and dust specks
    // (vr_world_beam.h). Off = the flat strip over the eye image.
    extern bool g_VrBeamWorld;
    // World red dot and beam below a water surface, seen from above: 1 = as in air, 0 = gone.
    extern float g_VrLaserUnderWater;
    // World red dot and beam fade in the game's fog (A/B, for foggy rooms; no difference in the bm_c2a5d tunnel
    // or its water, 2026-12-23); off = they shine through it.
    extern bool g_VrLaserFog;
    extern float g_VrBeamWorldCore;   // How solid its thin middle line is.
    extern float g_VrBeamWorldGlow;   // Strength of the soft glow around the line.
    extern float g_VrBeamWorldGlowSize;   // Glow width, times the laser width.
    extern float g_VrBeamWorldHaze;   // Brighter and darker patches of air along the beam (0 = even).
    extern float g_VrBeamWorldHazeCm;   // Size of those patches.
    extern float g_VrBeamWorldDust;   // How many dust specks light up in the beam.
    extern float g_VrBeamWorldDustSize;   // Size of the specks.
    extern float g_VrBeamWorldDustLight;  // ... and how bright.
    extern float g_VrBeamWorldDrift;   // How fast haze and dust drift (0 = still air).
    // Moves the beam start along the barrel (game units, + = forward).
    extern float g_VrLaserStartForward;
    // AimDebug=true: per shot, log the server bullet origin/direction and its
    // traced hit next to the reticle ray and hit (bmvr_log "AimDebug").
    extern bool g_AimDebug;
    // AimHitLog=true (Debug tab "Log what the laser hits"): on every trigger
    // press, one bmvr_log "AimHit" line with what the laser/bullet ray hit
    // (class, model, surface, contents, distance) and the same aim traced from
    // the eye, to tell clip brushes and prop hulls from the muzzle sitting lower.
    extern bool g_AimHitLog;
    // HandSyncLog=true (Debug tab "Log hand/gun sync"): per stereo pair, how
    // far the gun viewmodel's controller pose (CalcViewModelView) is from the
    // pose the ammo HUD / gloves draw with, and pairs where an eye drew no
    // viewmodel while a weapon is held (bmvr_log "Hand sync"). User 2026-11-27:
    // ammo HUD a frame ahead of the gun hand, gun hand missing for one frame
    // in heavy scenes.
    extern bool g_HandSyncLog;
    // bmvr_sync_probe N: the next N eye draws log "SyncProbe" (eye, HUD hand,
    // gun wrist, cuff-cap wrist, laser start in world units) for an offline
    // frame-by-frame check of what each consumer draws (2026-11-27).
    extern float g_SyncProbeEyes;
    // bmvr_test_hint N: usage hint N stays up, for looking at it (vr_world_hints.cpp).
    extern float g_TestHint;
    // cvar bmvr_tram_trace N (tests): the next N frames on a rail tram log its drawn yaw, the view turn and the eye on it.
    extern float g_TramTrace;
    extern float g_HoldTrace;     // the next N draws of a hand on a door / lever handle: hand against the drawn handle
    // OffCenterTest=true (flat only, diagnostic): while VR/offcenter_test_on
    // exists, the main view renders the PSVR2 left-eye off-centre subrect
    // (left 0, right 0.758 of the frustum) to check the engine's off-centre
    // projection path (deferred lights, sky, water, viewmodel) on the desktop.
    extern bool g_OffCenterTest;
    // OffCenterEyes=true: each eye renders only its own asymmetric HMD
    // frustum (CViewSetup m_bOffCenter) instead of the symmetric union, and
    // is submitted at the runtime's per-eye FOV. PSVR2: ~54 % -> 100 % of
    // the rendered pixels reach the eye.
    extern bool g_OffCenterEyes;
    bool OffCenterTestActive();
    // Headless tests. BMVR_TESTDIR (a Windows path) stands in for the game
    // folder for VR\config.txt, the logs, heartbeat, skip and crash-sticky
    // flag files, so a test never reads or writes the player's files.
    const std::wstring& TestDir();
    // "<TestDir>\VR\<leaf>" when BMVR_TESTDIR is set, else "VR\<leaf>"
    // (relative to the game folder, as before).
    std::string VrFilePath(const char* leaf);
    // Strips white space at both ends.
    void TrimString(std::string& s);
    // key=value lines of VR\config.txt, then VR\config2.txt over it (// # ; comments, UTF-8 BOM ok). For code
    // that runs before the settings are loaded.
    std::unordered_map<std::string, std::string> ReadVrConfigValues();
    // The mod log this process writes (<exe or TestDir>\bmvr_log.txt).
    std::wstring LogFilePath();
    // VRRuntimeBackend=fake: the OpenXR helper path with an in-process fake
    // helper (scripted poses/buttons from VR\fake.txt, PSVR2 projection, no
    // SteamVR). See vr_fake_helper.cpp.
    extern bool g_FakeRuntime;
    // MirrorBothEyes=true: the desktop window shows both eye images side by
    // side, each whole eye texture stretched into one half (tests take
    // screenshots of it).
    extern bool g_MirrorBothEyes;
    // DesktopEye=right (default) / left: which eye the desktop window shows
    // (cover-cropped to the window aspect).
    extern bool g_DesktopEyeRight;
    // VrShotOriginFix=true (default): bullets fired through server player
    // vtable +0x474 leave from the controller ray (TryGetVrShootOrigin), not
    // the head. false = old behaviour (tests compare both).
    extern bool g_VrShotOriginFix;
    // Shots start at the muzzle attachment (not slid onto the controller axis).
    extern bool g_VrShootFromMuzzle;
    // Fixes, default on (a config key can turn each off):
    extern bool g_TwoHandHoldWhileGrip;  // long guns stay two-handed while the grip is held
    extern bool g_TwoHandGripToggle;     // support grip latches: squeeze on the gun = on, squeeze again = off
    // Weapons collide with world (one setting, user 2026-12-08: was "Feel walls
    // with the gun" + "Weapons stop at walls"; player row, beta, on by default):
    // contact pulses the hand, guns (and hands) lower / stop at the surface,
    // the crowbar stops and pivots about the hand instead of swinging through.
    extern bool g_FingerTouch;   // a free hand's fingers bend on what they touch (vr_finger_touch.h)
    extern bool g_WeaponCollision;
    // How items are picked up (vr_pickup.cpp; user 2026-12-23): 0 by hand (the item a Use hand points at in reach glows,
    // Use makes it fly to the hand and it stays there until it is put away, ammo at the ammo pouch, health kits and
    // batteries at the chest; ammo comes out of lying guns; walking over items does not take them), 1 walk over (the
    // game's own), 2 both (Use takes it at once).
    // Player row and setup page.
    extern std::atomic<float> g_MoveCmd[2];   // forward, side of the last user command (for log lines)
    extern float g_PickupMode;
    inline bool PickupGrabOn() { return g_PickupMode < 0.5f || g_PickupMode > 1.5f; }
    // An item that is in the hand can be put away or go into the gun, also with Both (user 2026-12-29: neither taken nor put away).
    inline bool HeldItemsOn() { return PickupGrabOn(); }
    inline bool StashOn() { return g_PickupMode < 0.5f; }   // items put away by hand: not with Both, walking over them would take them (user 2026-12-26)
    // Off: the item pointed at does not light up; Use takes it all the same.
    extern bool g_PickupGlow;
    // With it: physics props the game lets you carry glow the same way when
    // pointed at, and Use carries the lit one (the game's own carry). Player
    // row, on (user 2026-12-29).
    extern bool g_PickupCarryGlow;
    // Off hand (and the ammo it holds) stops at the held gun and the gun
    // hand instead of passing through; never near a grab spot, the magazine
    // well, or while racking / holding a magazine (developer row, off).
    extern bool g_OffhandGunCollision;
    extern float g_TwoHandGripScale;     // support-hand grip zone scale (1 = default; long guns grow sideways/down/forward, rear + top fixed; pistols max 2; 0.5..3)
    // Pistols (glock, .357): one shot per trigger pull; holding fires no more (off = hold repeats, game default).
    extern bool g_VrPistolSemiAuto;
    // Glock fast pulls (VrGlockFastPulls, choice; plan bmvr-gun-feel 2026-12-14):
    // 0 = Quick shot: a fresh pull cuts the glock's 0.32 s wait (floor 0.18 s, the
    // alt-fire's rate), primary fire + spread; 1 = a pull within 0.4 s of the last one
    // fires Black Mesa's alt-fire (fast, wide spread). Old key VrGlockRapidAlt migrates.
    extern float g_VrGlockFastPulls;
    extern unsigned long g_ScreenshotAt;     // VR panel "Screenshot": GetTickCount when to dump the eyes (0 = none)
    extern unsigned long g_SteamScreenshotAt; // gesture screenshot: GetTickCount when to send the right eye to Steam (0 = none)
    extern unsigned long g_DebugCaptureAt;   // VR panel "Capture debug frame": GetTickCount when to capture (0 = none)
    extern unsigned long g_FogDumpAt;        // VR panel "Fog dump": GetTickCount of the next fog dump step (0 = none)
    extern int g_FogDumpOverride;            // Fog dump: global Xen fog 0 = as set, 1 = drawn, 2 = hidden (not saved)
    extern bool g_FlareLog;              // VR panel DEBUG "Flare position log" / bmvr_flare_log / env BMVR_FLARE_LOG=1: log lens flare positions + visibility; each switch-on starts fresh line caps (not saved)
    extern bool g_FreezeHead;            // VR panel debug row / bmvr_freeze_head: game view keeps the head pose of the moment it was switched on (not saved)
    extern float g_DebugHideXog;         // VR panel debug row: skip Xen fog draws, 1 = global (__gbxog0), 2 = volumes, 3 = both (not saved)
    extern float g_DebugBlankEye;        // VR panel debug row: 1 = blank the left eye, 2 = the right (not saved)
    extern bool g_DebugGripZones;        // VR panel debug row: support-hand grab zones on guns as wire boxes (not saved)
    extern float g_GunRaisePerSec;   // gun lowering: full poses per second coming back up (Debug, not saved)
    extern float g_GunLowerDropCm;   // long guns: both hands down this much in the full lowered pose
    extern float g_GunLowerDownDeg;  // long guns: lowered muzzle this far below level
    extern float g_GunLowerInDeg;    // long guns: and this far toward the off side
    extern bool g_XenHandleGunHandAims; // tau/gluon two-hand: gun hand aims, support hand only rolls it (XenHandleGunHandAims, default off, saved)
    extern float g_XenHandleSupportShare; // with it on: share of the support hand's swing that turns the gun (0..1, XenHandleSupportShare, saved)
    extern bool g_XenHandleRigid; // tau/gluon two-hand: blend both controllers' rotations (XenHandleRigid, default off, saved)
    // VR panel Debug tab, HAPTIC TEST (not saved): what the Buzz / ladder buttons send.
    // Hand 0 = right, 1 = left, 2 = both; frequency 0 = the runtime's default.
    extern float g_HapticTestHand;
    extern float g_HapticTestFreq;
    extern float g_HapticTestAmp;
    extern float g_HapticTestMs;
    // Haptic strength per category (weapons, reload, world, ui; Debug tab rows, saved as
    // HapticScaleWeapons/Reload/World/Ui, 0..2, default 1).
    extern float g_HapticScale[4];
    // Crowbar hit feel (developer A/B rows, user 2026-12-15): CrowbarRing = three decaying
    // 150 Hz ticks after the hit; CrowbarHitHz = the hit's frequency (40-160).
    extern bool g_CrowbarRing;
    extern float g_CrowbarHitHz;
    const char* HapticTestStatusText();   // the Playing row (vr_weapon_menu.cpp)
    extern float g_CollisionScale;  // VR panel debug row: wall-check box sizes x this (0.1..2, not saved)
    extern bool g_DebugCollisionShapes;  // VR panel debug row: gun/crowbar wall-check sweeps as wire boxes (not saved)
    extern bool g_PauseMenuColourFromFrame; // pause-menu layer colour from the presented desktop frame (VR repaint stacks windows wrongly)
    extern float g_PauseMenuAlphaPasses; // pause-menu layer: N passes of a -> a + a(1-a), i.e. 1-(1-a)^(2^N); 0 = off
    // Flashlight from (FlashlightFrom): 0 = right (gun) hand (default), 1 = left hand (along the
    // gun while two-handed), 2 = head (the light follows the view, as in the flat game).
    // The old FlashlightLeftHand=true maps to 1.
    extern float g_FlashlightFrom;
    extern bool g_FlashlightOnSquare;    // left Square toggles the flashlight (replaces previous weapon)
    extern float g_FrameCapMode;         // fps_max: 0 = game's own, 1 = headset rate + 10, 2 = 2x headset rate
    extern bool g_VrHandThrow;           // frag leaves the hand at the hand's speed (Lambda1VR-style throw)
    extern float g_SnarkThrowScale;      // snark hand throw: x this on top of the frag throw speed
    extern float g_ThrowScale;           // hand speed x 2/3 x this, capped at 1500 u/s (Lambda1VR vr_throw_scale)
    extern bool g_VrSkipScreenEffects;   // skip env_screeneffect overlays (stun / intro blur) in VR
    // EnvmapScaleWorld / EnvmapScaleModels (0..1, default 0.4 / 0.8): cubemap reflection
    // strength ($envmaptint) of brush materials / model materials in VR.
    // models/weapons/* (view models, hands) are never scaled.
    extern float g_EnvmapScaleWorld;
    extern float g_EnvmapScaleModels;
    // Cubemap reflection on the game-drawn HEV gloves' orange metal parts
    // (materials models/weapons/v_hand/v_hand and v_hand_m, masked by their
    // normal-map alpha, which is high on the orange plates only): $envmaptint
    // = this x a warm tint, like the mod's own glove shader (user 2026-12-07:
    // the shine should be on every hand). 0 = the game's own tint.
    extern float g_HandMetalReflect;
    extern bool g_StereoEnginePost;      // run engine_post (tonemap / colour correction / FXAA) on eyes, bloom zeroed
    // MaxEyeSize (default 4096, 2048..8192): largest eye RT side. Both axes
    // shrink by one factor when RenderScale asks for more. MulticoreMode also
    // caps the height at 5456 (ring = 3 eye heights, DXVK max 16384).
    extern uint32_t g_MaxEyeSize;
    // ReflectionRtScale (default 0.5; 0 = engine 1024x1024; 0.25..1 = fraction
    // of the eye size): grow _rt_Water*, *Reflect*/*Refract* and _rt_PowerOfTwoFB.
    // At 1024 mirrored floors / refract glass shimmered at the edges; 0.5 fixes
    // that at an acceptable cost in the headset (2026-10-30).
    extern float g_ReflectionRtScale;
    // RefractCopyRtScale (default -1 = same as ReflectionRtScale; 0 = engine
    // 1024x1024; 0.25..1 = fraction of the eye size): _rt_PowerOfTwoFB only,
    // the screen copy refract materials (shiny floors, wired glass) sample.
    // It is a copy, not a scene render, so it is cheap to grow on its own.
    extern float g_RefractCopyRtScale;
    float RefractCopyRtScale();
    // Size _rt_PowerOfTwoFB was grown to (0 = not grown).
    extern int g_RefractCopyRtW;
    extern int g_RefractCopyRtH;
    // w x h is the grown reflection set or the grown refract copy.
    bool GrownAuxRtSized(int w, int h);
    // Size the reflection set was grown to (0 = not grown). Set by the
    // CreateNamedRT hook; read by the viewport/scissor/clear/constant hooks.
    extern int g_ReflectionRtW;
    // GpuPassTiming (default false): log
    // GPU ms per frame for eye-sized RTs, the reflection set and refract
    // copies, per eye, every ~5 s (D3D timestamp queries, no stalls).
    extern bool g_GpuPassTiming;
    // GpuPassDetail (default false, test aid): GpuPassTiming split by every
    // RT0 and material group (Bind hook on) plus copies and eye MSAA
    // switches, per eye, logged every ~10 s as "GPU pass" lines.
    extern bool g_GpuPassDetail;
    // Foveated rendering (VK_KHR_fragment_shading_rate rate image per eye,
    // DXVK d3d9_device.cpp BmvrFoveationSelect). Foveated: 0 off, 1 fixed
    // rings around each eye's lens centre, 2 eye-tracked (centre follows the
    // OpenXR eye gaze; lens centre while there is none). FoveatedGazeStep:
    // gaze change (tangent units) before the centre moves. The GPU feature is only enabled
    // when Foveated > 0 at game start (g_FoveatedAtStart); later the panel
    // switches it live. Rings in units of half the eye height on the PS VR2:
    // inside Inner full rate, to Mid 2x1/1x2, to Outer 2x2, beyond 4x4 (driver
    // clamps to its largest rate, 2x2 on RDNA4). g_FoveatedRingScale (set per
    // eye pass) keeps them the same angle on other headsets: PS VR2 vertical
    // eye span (tangent) / this headset's.
    extern float g_Foveated;
    extern bool g_FoveatedAtStart;
    extern float g_FoveatedInner;
    extern float g_FoveatedMid;
    extern float g_FoveatedOuter;
    extern float g_FoveatedRingScale;
    // FoveatedSoftEdge: width of a blend band around each ring edge (same units
    // as the radii, 0 = hard edges). Inside the band texels take the sharper or
    // the coarser rate by a fixed per-texel noise, the coarse share rising
    // across the band, so no hard line where texture detail steps down.
    extern float g_FoveatedSoftEdge;
    // Panel/log status: "off", "eye-tracked", "fixed (no eye tracking)", ...
    std::string FoveationStatusText();
    std::string HeadsetSmoothingStatusText();
    extern float g_FoveatedGazeStep;
    // Called on the D3D thread after RT0 changes: stereoEye 1/2 = this eye's
    // world pass (rate image on eye-sized targets), 0 = none. centreU/V =
    // lens centre in the eye texture (0..1, v down).
    void FoveationSelect(IDirect3DDevice9* device, int stereoEye, uint32_t eyeW, uint32_t eyeH, float centreU, float centreV);
    bool FoveationAvailable(IDirect3DDevice9* device);
    // PerfLog (default false): playtest performance log. Turns on GpuPassTiming
    // and the engine world batch counters (per eye/view: surface groups, mesh
    // changes vs the engine's 127 limit, player position) and the glow
    // pixel-visibility stats (drops, swings by head roll) every ~5 s.
    extern bool g_PerfLog;
    extern int g_ReflectionRtH;
    // Test aid: frames left to log every render pass (VR/trace.txt, headless runs only).
    extern int g_PassTraceFrames;
    extern bool g_SprintAimedPose;       // sprint animations show the aimed idle pose
    extern float g_QuickDrawSec;         // after a weapon switch the draw wait is cut to this many seconds (< 0 = off)
    extern bool g_SkipDrawAnim;          // draw/holster/pickup animations show the idle pose
    // Game auto-switches (user 2026-11-23: both off). A picked-up weapon: 0 = to the inventory only
    // (CBM_SP_GameRules::FShouldSwitchWeapon -> false), 1 = a new one into an empty hand (the mod's, vr_pickup.cpp
    // NewWeaponStep; default, user 2026-12-29), 2 = the game's own switch as well.
    // Empty off: an emptied weapon stays in the hand (ReloadOrSwitchWeapons sees ITEM_FLAG_NOAUTOSWITCHEMPTY on every weapon).
    extern float g_AutoSwitchPickup;
    inline bool PickupSwitchesAlways() { return g_AutoSwitchPickup > 1.5f; }
    extern bool g_AutoSwitchEmpty;
    extern bool g_ThrowStroke;           // frag throw velocity from the throwing stroke (far point of the hold -> release)
    extern bool g_SnarkIdleAlive;        // snark idle/fidget clips play in the hand, the hand held on its idle anchor
    extern bool g_DeltaSeqIdle;          // a delta layer as the main viewmodel sequence shows idle (tau/crossbow)
    extern bool g_CrowbarHitDrawnBar;    // crowbar hit sweep along the drawn v_crowbar bar (not the old HL2VR grip frame)
    extern bool g_NoLowerAtFriendly;     // no lowered clip at friendlies (one or two hands), laser stays on
    extern bool g_ScopeClipIdle;         // crossbow to/from-scope clips show idle (the clip moves the gun to the eye)
    extern bool g_MuteFidgetSounds;      // weapon fidget + draw_admire clips play no sound (the pose is frozen in VR)
    // Optional features, default off:
    // Grab zones (grip with the hand there). Every zone has a slot per hand
    // (user 2026-11-23): the left hand does an action, the right hand takes a
    // weapon. The forehead (head frame) has a left-hand slot only: the gun
    // hand aims and scopes there.
    enum GestureZoneId
    {
        kGestureShoulderLeft = 0,
        kGestureShoulderRight,
        kGestureHipLeft,        // right hand: just above it (cross draw)
        kGestureHipRight,       // left hand: just above it (cross draw)
        kGestureHead,
        kGestureZoneCount
    };
    constexpr int kGestureWeaponZoneCount = 4;   // all but the forehead
    // Left-hand actions. Ammo = the manual-reload ammo pouch (live only while
    // manual reload is on). Quick load needs a ~1 s grip hold.
    enum GestureAction
    {
        kGestureOff = -1,
        kGestureQuickSave = 0,
        kGestureFlashlight,
        kGestureAmmo,
        kGestureQuickLoad,
        kGestureScreenshot,
        kGestureRecenter,
        // Developer: writes a numbered mark into bmvr_log.txt (plus any
        // debug history that is armed, e.g. the publish trace). Offered only
        // while "Show developer rows" is on.
        kGestureMarkLog,
        // Developer: a log mark tagged as a verdict on what just happened
        // (good / bad), same mark + dumps as Mark log with YES / NO on the
        // line. About anything: what was judged logs its own details.
        kGestureMarkYes,
        kGestureMarkNo,
        // Developer: the helper writes the last ~4 s of headset images to
        // VR-side BMP files (both eyes), plus a log mark. The helper keeps that
        // ring (~425 MB video memory) only while a zone has this action.
        kGestureSaveFrames,
        kGestureActionMax = kGestureSaveFrames
    };
    extern float g_GestureLeft[kGestureZoneCount];
    bool GestureHasAction(int action);   // any left-hand zone
    // Hip zone height offset in cm (+ = up), [0] left hip, [1] right hip: moves
    // every box at that hip (holster, cross draw, ammo). GESTURES tab arrows.
    extern float g_GestureHipUpCm[2];
    // Each grab zone's own offset in cm: forward, outward (toward its side;
    // the forehead: to the right), up (hips: their hip height above instead).
    // Set by dragging the zone with a grip on the GESTURES tab; config keys
    // GestureZone<n>Fwd / Out / Up, n = GestureZoneId.
    extern float g_GestureZoneCm[kGestureZoneCount][3];
    // Right-hand slots: -1 off, a weapon (index into GestureWeaponName / parts:
    // 0 crowbar, 1 pistol, 2 .357, 3 MP5, 4 shotgun, 5 crossbow, 6 RPG, 7 tau,
    // 8 gluon, 9 hivehand, 10 grenade), or kGestureDynamic: the zone holds the
    // weapon last put away there (g_GestureDyn, -1 = none yet; written by the
    // game). Floats for the panel's Choice rows. The old ShoulderGestures /
    // HipGestures switches and VrHolsterDynamic migrate once and are dropped.
    constexpr int kGestureWeaponCount = 11;
    constexpr int kGestureDynamic = kGestureWeaponCount;
    extern float g_GestureRight[kGestureWeaponZoneCount];
    extern float g_GestureDyn[kGestureWeaponZoneCount];
    const char* GestureLeftKey(int zone);    // config.txt keys
    const char* GestureRightKey(int zone);
    const char* GestureDynKey(int zone);
    const char* GestureZoneName(int zone);   // "left shoulder", ...
    const char* GestureActionName(int action);
    // The right-hand slot's weapon now (a Dynamic zone's stored one), -1 = none.
    int GestureWeaponAt(int zone);
    // Grab zones follow an estimated body yaw + neck point, not the headset
    // (debug A/B, not saved; on by default). Tunables in VR/config.txt and the
    // Debug tab GRAB ZONES rows.
    extern bool g_GestureBodyFrame;
    // DynamicHolsterLongSwap (A/B row, user 2026-12-18 from Discord: replace vs draw was hard
    // to keep track of): in a Dynamic zone that holds a weapon, a short grip (let go within
    // 0.3 s) draws it, like a fixed zone; the grip kept down DynamicHolsterSwapSec (rising
    // buzz) puts the held weapon there, then empty hands; let go during the buzz = nothing.
    // An empty zone stores at once. Off = old: the grip there always puts the held weapon away.
    extern bool g_DynamicHolsterLongSwap;
    extern float g_DynamicHolsterSwapSec;
    // MenuRoomFront (panel GENERAL > MENUS, saved; default off): main menu +
    // pause overlay face the room's front (STAGE forward) at eye height unless
    // the head is > 90 deg off it, and an open menu re-anchors when the head
    // moved/turned away. Off = the menu opens straight ahead of the head.
    extern bool g_MenuRoomFront;
    extern float g_BodyYawDeadzoneDeg;    // head turns this far without moving the body (35)
    extern float g_BodyYawHardLimitDeg;   // body dragged along past this (80)
    extern float g_BodyYawCatchUpSec;     // head held past the dead zone this long -> body turns (0.8)
    extern float g_BodyYawCatchUpDegPerSec; // turn speed while catching up (120)
    const char* GestureWeaponName(int index);
    // Name parts matched against the inventory's network / model names (nullptr-terminated).
    const char* const* GestureWeaponParts(int index);
    extern bool g_SettingsTriangleHold;  // Triangle/Y hold opens the VR settings panel, tap pauses on release
    // Weapon menu old look (developer A/B row, off by default, user 2026-12-13):
    // the textured hexes from before the hologram wheel (02917b9), loaded from
    // VR\weapon_wheel\RadialMenu_Background_*.vtf if the install still has
    // them (no longer shipped); without them the flat wheel.
    extern bool g_WeaponMenuOldLook;
    extern bool g_WeaponMenuSettingsGear; // VR gear slot in the weapon menu (always shown without SettingsTriangleHold)
    extern bool g_WeaponMenuTilt;        // weapon menu opened low tilts back to face the eye
    // Weapon menu tape look: flicker, row wobble, the band sweeping the pointed slot and glitch bursts
    // (off: a still menu; user 2026-12-13). Row "Weapon menu animations" (GENERAL > WEAPON MENU).
    extern bool g_WeaponMenuTapeFx;
    // CrouchStickHold=true: right stick down crouches only while held
    // (default false = each push toggles crouch).
    extern bool g_CrouchStickHold;
    // StickJumpCrouchThreshold: how far (0..1) the right stick must go up/down
    // for jump/crouch (default 0.8); it also has to point within
    // StickJumpCrouchAngle degrees of straight up/down (default 30).
    extern float g_StickJumpCrouchThreshold;
    extern float g_StickJumpCrouchAngle;
    // TurnBlocksJumpCrouch=true: after the right stick went sideways (turn),
    // no stick jump/crouch until it returns near the centre.
    extern bool g_TurnBlocksJumpCrouch;
    // Button mapping: a button with a hold action mapped fires it after this
    // long (ms); released earlier = its press action. One global value.
    extern float g_ButtonHoldMs;
    // Button mapping on (OpenXR helper with raw inputs). false = the helper's
    // fixed bindings, as before mapping existed (fallback if a mapping bug
    // blocks a button).
    extern bool g_ButtonMapping;
    // VR panel CONTROLS tab: show each controller as a picture (SteamVR render
    // model) with a label per button, and label the controllers in your hands.
    // false (or no model found) = the plain list.
    extern bool g_ControlsPicture;
    // SprintToggle=true (default): one sprint click (left stick click) keeps
    // sprinting until the left stick returns to centre or sprint is clicked
    // again; false = hold the click. Fixed button layout only (ButtonMapping
    // off): with mapping, the "Sprint toggle" / "Sprint (hold)" actions pick
    // it, and an old SprintToggle=false becomes a Sprint (hold) mapping.
    extern bool g_SprintToggle;
    // VR settings panel pauses the game while open (setpause / unpause).
    extern bool g_VrSettingsPause;
    // First-start setup wizard finished or skipped (VrWelcomeSeen=true, written by the mod;
    // key from the welcome message it replaced, so existing players do not get it).
    extern bool g_VrWelcomeSeen;
    // SetupSeen=pickup,doors,...: the setup choices this player was already asked (WizRow::ask
    // ids, vr_settings_panel.cpp; written by the mod). Choices missing here are offered once to
    // players who are past the setup. Ids, not a version number: branches merge in any order.
    extern std::string g_SetupSeen;
    // Logs (and resets) the access-violation count since the last call.
    void LogFaultStats();
    // Hide HEV gloves and wrist HUD until the HEV suit is picked up. Bare
    // hands still draw on the intro tram. Depends on a scanned m_bWearingSuit
    // offset; set false if the scan ever misfires.
    extern bool g_HideHandsWithoutSuit;
    // While scoped (crossbow), aim from the headset instead of the controller so
    // bolts land in the middle of the scope picture.
    extern bool g_ScopeUsesHmdAim;
    // Stereo world FOV as a fraction of the HMD FOV while the crossbow is
    // zoomed. Compositor / OpenXR submit keep the real HMD FOV, so the
    // narrower render is magnified in the lenses. 0.28 ≈ 3.5× (HL2 20/75).
    extern float g_ScopeZoomFovScale;
    // Zoomed view starts on the laser's aim instead of straight ahead of the
    // head, keeping that offset while zoomed (config ScopeKeepsAimOffset).
    extern bool g_ScopeKeepsAimOffset;
    // Zoomed view points along the gun's aim every frame instead of the head
    // (config ScopeFollowsGun, VR panel). The head still sets the roll.
    extern bool g_ScopeFollowsGun;
    // Smoothing time in seconds for that gun-driven view (0 = raw aim).
    extern float g_ScopeGunSmoothSec;
    // Crossbow's own motion smoothing (developer rows, user 2026-12-20): the
    // same One Euro filter as MotionSmoothing on both controllers, but only
    // with the crossbow. ScopeMotionSmoothing 0 = off, 1 = while scoped (zoom
    // on or the lens picture showing), 2 = whenever the crossbow is in hand.
    // Own strength 0..1. General MotionSmoothing on wins (its strength).
    // While it filters, "Zoom smoothing" (ScopeGunSmoothSec) is not applied.
    extern float g_ScopeMotionSmoothing;
    extern float g_ScopeMotionSmoothingStrength;
    // Virtual stock (vr_virtual_stock.h; developer rows, WEAPON GRIP): two hands on the MP5,
    // shotgun or crossbow at the shoulder aim from a stock point behind the gun hand.
    // VirtualStock 0 = off (default), 1 = light, 2 = strong. VirtualStockXen: the tau / gluon
    // too, at any height (their handle sits beside the gun hand, a lever of only ~15 cm).
    extern float g_VirtualStock;
    extern bool g_VirtualStockXen;
    // Crossbow held with both hands and the gun hand brought within
    // ScopeRaiseMeters of the headset (pointing roughly where the head
    // looks) zooms in; taking it 0.10 m further away zooms out. Holds the
    // game's alt-fire (hold-to-zoom) meanwhile (config ScopeRaiseToZoom).
    extern bool g_ScopeRaiseToZoom;
    extern float g_ScopeRaiseMeters;
    // Eye the scoped crossbow bolt starts from (1 left, 2 right = default,
    // 0 = between the eyes). A scope is one-eyed: from the head centre the
    // bolt hit half an IPD beside the reticle in both eyes (2026-11-03).
    extern int g_ScopeEye;
    // ScopeMonoZoom (default on, user 2026-11-18): while the crossbow is
    // zoomed both eyes render from the head centre (zero IPD) and the bolt
    // starts there, so both eyes see the same picture and reticle. Stereo
    // zoomed 3.5x magnified the eyes' disparity: the target showed doubled
    // and only ScopeEye's copy matched the bolt (users closed the left eye).
    // ScopeEye then does nothing. Debug-tab A/B row, off = the old stereo zoom.
    extern bool g_ScopeMonoZoom;
    // Scope picture (developer rows, default 1 since 2026-12-17): a third world view
    // from the gun into its own texture (m_D9ScopeSurface), MulticoreMode
    // only. Drawn through the left eye's targets before the left eye.
    // ScopePip: 0 off (the model's own glass), 1 fades from the glass
    // to the picture as the lens comes to an eye,
    // 2 whenever an eye can see the lens. Both only with the crossbow in hand.
    // ScopePipFov: its horizontal FOV. ScopePipEvery: new picture every Nth
    // frame. ScopePipCoarse: 0 full shading rate, 1 = 2x2, 2 = 4x4 (driver
    // clamps to its largest). ScopePipMsaa: eye MSAA in this view too.
    extern float g_ScopePip;
    extern float g_ScopePipFov;
    extern float g_ScopePipEvery;
    extern float g_ScopePipCoarse;
    extern bool g_ScopePipMsaa;
    // Mode 1's fade, in cm between the lens and the nearest eye: starts at
    // ScopePipStartCm, full picture ScopePipFadeCm closer.
    extern float g_ScopePipStartCm;
    extern float g_ScopePipFadeCm;
    // ScopePipLens: the picture on the crossbow's own lens. ScopePipEyebox:
    // how much an eye off the scope's axis darkens it (1 = like a real scope,
    // 0 = never).
    extern bool g_ScopePipLens;
    extern float g_ScopePipEyebox;
    // ScopePipReticle: crosshair in the picture. The view runs along the
    // shot's own line, so its centre is the aim point at any distance.
    extern bool g_ScopePipReticle;
    // ScopePipBulge: how much the picture is squeezed toward the rim, like
    // seen through a curved lens (0 = none). Its middle stays in place.
    extern float g_ScopePipBulge;
    // ScopePipCrack: how strongly the crack in Blue Shift's scope glass shows over the picture (0 = not at all).
    extern float g_ScopePipCrack;
    // LeftEyeCullPad (default 0 = off since 2026-10-30, max 0.25): the left eye's right
    // edge is pushed out by this fraction of the half-FOV tangent (off-centre
    // CViewSetup) and submitted at that FOV (OpenXR explicit tangents, OpenVR
    // texture bounds). Black Mesa culls props for the right eye with what it
    // computed for the left eye; the right eye sees ~IPD/z further right, so
    // near props popped in late at the far right (HMD 2026-10-17; a widened
    // left eye fixed it). 0.05 covers props from ~0.7 m at 64 mm IPD (PSVR2).
    // Works with and without OffCenterEyes. Same RT size, so the left eye
    // loses ~2.5 % horizontal sharpness at 0.05; no extra pixels.
    // The late props were the occlusion tracker reusing the first eye's
    // results (OcclusionTrackerPerEye fixes that at the source), so the pad is
    // off by default: it also made the left eye off-centre with OffCenterEyes
    // off, which exposed off-centre bugs (mirror views) on default settings.
    extern float g_LeftEyeCullPad;
    // MenuCursorHook (default true): GetCursorPos reports the VR menu pointer
    // while it is on a menu panel. false = real cursor (A/B test aid).
    extern bool g_MenuCursorHook;
    // DebugDumps (default false): poll VR/dump.txt and VR/trace.txt in a
    // normal session too (else headless tests only), so a headset session
    // can write full uncropped eye images plus the head pose of that frame.
    extern bool g_DebugDumps;
    // RightEyeFirst (default false, test aid, MulticoreMode only): record the
    // right eye's RenderView before the left one.
    extern bool g_RightEyeFirst;
    // bmvr_mc_frame_reset (default on): MulticoreMode resets the per-frame
    // "eyes drawn" / "poses waited" flags at the main thread's frame end
    // instead of the render thread's Present (which skipped every other
    // frame's view when the render thread lagged). 0 = old behaviour.
    extern bool g_McFrameReset;
    // bmvr_pose_flags_noblink (default on): HMD/controller "pose valid" flags
    // keep their last value while a tracking update runs (cleared only if the
    // update fails), so the other thread never sees a mid-update "invalid"
    // (laser from the forehead / hands gone for a frame). 0 = old behaviour.
    extern bool g_PoseFlagsNoBlink;
    // OcclusionTrackerPerEye (default true): Black Mesa's occlusion tracker
    // (r_occlusion_tracker_enabled) keys its results by view id, and both
    // eyes render as the same main view, so objects hidden from the first
    // eye were culled in the second too (pop-in at the far right and behind
    // doorways). The right eye's views get their own id, so they get their
    // own queries against their own depth. false = stock (A/B aid).
    extern bool g_OcclusionTrackerPerEye;
    // PixelVisPerEye (default true, cvar bmvr_pixelvis_per_eye): glows (light
    // halos, sprites, monitors) fade by a GPU visible-pixel query kept per view
    // id. Both eyes are the main view, so the right eye's query replaced the
    // left eye's and a glow outside one eye dropped out in both (flicker while
    // the head moves). The right eye gets its own queries for all its views
    // (incl. floor/water reflections). false = stock (A/B aid).
    extern bool g_PixelVisPerEye;
    // GlowCountDepthFix (default true): the glow queries' "pixels possible"
    // draw keeps its DepthRange(0, 0.01) instead of the viewmodel 0..1 rewrite;
    // false = glows behind objects show full bright when a sliver peeks out.
    extern bool g_GlowCountDepthFix;
    extern bool g_McHandSnapshot;
    // Who draws each hand (gun model, game, the mod's glove) is settled per frame (EngineOffHand::PairHands). false = by the
    // time of the last draw, as up to 98f11472: a frame without hands on R3.
    extern bool g_HandFrameOwner;
    extern float g_HandTrace;     // the next N eye draws log HandTrace lines
    extern bool g_SkyWaterPerEye;
    extern bool g_EyeUnderwaterWorld;
    // Eye at the water line (near plane crosses the surface): the eye view drops the engine's
    // "keep above the water" clip, so the G-buffer has the world under the surface for the
    // engine's water intersection view (false = stock: black/fog-green lower part of the view).
    extern bool g_WaterLineClipFix;
    // WaterReflectWorldAboveM (metres, 0 = off): from this high above a water surface its reflection draws the
    // world only, as r_waterforcereflectentities 0 would; closer by nothing changes. The game's cvar is only read.
    extern float g_WaterReflectWorldAboveM;
    // The dam map (bm_c2a5a) only, at any height: of all props and characters only those from
    // DamReflectMinM metres across (box diagonal) and helicopters are in water reflections.
    extern bool g_DamReflectLargeOnly;
    extern float g_DamReflectMinM;
    // HiddenWaterNoReflection: no reflection is drawn while the water that shows it is behind the world in both eyes.
    // The D3D9 layer tests every water draw against the eye's G-buffer depth (D3D9DeviceEx::BmvrWaterTest).
    extern bool g_HiddenWaterNoReflection;
    enum class WaterTest { World, Sky, Untested };                // Sky = the 3D skybox's water
    void NoteWaterTest(WaterTest kind, int eye, uint32_t pixels); // playback thread; Untested counts as seen
    bool WaterHidden();                                           // any thread
    // WaterBubblesMaxM (metres, 0 = off): bubbles rising in water thin out from a third of this on; none are drawn beyond it.
    extern float g_WaterBubblesMaxM;
    // HeadphoneMix: sounds are panned for headphones in VR. The game pans for two desktop speakers (what Windows
    // and Proton report for most headsets): one ear gets nothing from 45 to 135 degrees off centre. false = as the game.
    extern bool g_HeadphoneMix;
    // Screen-space quads (DrawScreenSpaceRectangle: underwater warp, post chain; lens flare layers) get an
    // identity model matrix around the draw. Both set identity view + projection but inherit the model
    // matrix; a leftover translation drew the warp / flares shifted for a whole launch (2026-11-17).
    extern bool g_ScreenSpaceModelFix;
    // Reflective glass views (any plane, e.g. vertical tram windows): mirror the eye's off-centre window
    // left-right, as for mirror floors (2026-11-30, bs_c0m0c double/sliding reflections).
    extern bool g_GlassMirrorFix;
    // Wet blood layer over the game's blood on the gloves and guns (vr_wet_blood.cpp): developer row,
    // off by default (test, user 2026-12-08). Its textures are made from the game's splats at start.
    extern bool g_WetBlood;
    extern bool g_HeldInWater;   // hands, gun and body stay visible below a water surface (vr_held_water.h)
    // Reflective glass see-through (CRefractiveGlassView = one more world render per eye into
    // _rt_WaterRefraction): skipped; the eye image is copied into that texture right before the glass
    // draws (2026-11-30, Blue Shift tram perf). Downside: things between eye and glass show in it.
    extern bool g_GlassRefractFromEye;
    // Debug (not saved): identity MODEL matrix before each eye pass. Some launches draw world brushes
    // with a leftover model translation of (+1,+1,0) (2026-11-26: lobby walls ~2.5 cm off doors/props;
    // Capture debug frame logs "audit world model"); this repairs it headless. A/B row for bad launches.
    extern bool g_DebugModelReset;
    // World model leak fix (bmvr_world_model_fix, default on): the VS constant hook sees the leftover
    // (+1,+1,0) model rows being uploaded (g_ModelLeakSeen set); the next eye pass then loads an identity
    // MODEL matrix once. A launch without the leak never triggers it.
    extern bool g_WorldModelFix;
    extern volatile long g_ModelLeakSeen;
    // true = Black Mesa's global Xen fog pass (__gbxog0) is not drawn in VR. Default false since its noise is
    // looked up per world position / centre eye (g_XenFogNoiseMode Auto, vr_xen_fog.cpp); stock noise was by view
    // direction = infinite stereo depth. Local fog volumes are drawn either way.
    extern bool g_XenGlobalFogOff;
    // Xen fog stereo fix (src/vr_xen_fog.cpp), XenFogNoise: 0 stock (each
    // eye's view direction, noise at infinity), 1 direction from the centre eye
    // (stock look, on the surfaces in stereo; default), 2 fixed to the world
    // with XenFogNoiseSize units per repeat, 3 Auto (default, user
    // 2026-11-27): world up to XenFogWorldNear units from the centre eye,
    // centre-eye direction from XenFogWorldFar on, faded between. Live, Debug
    // XEN FOG rows.
    extern float g_XenFogNoiseMode;
    // God rays (GodRayRadialMask, default on): mask depth tested as if the head
    // looked level toward the light (src/vr_godrays.h). false = stock depth
    // along the view axis (rays come and go with head pitch).
    extern bool g_GodRayRadialMask;
    // God rays blur size (GodRayBlurScale): 0 full (stock), 1 half, 2 quarter
    // (src/vr_godrays.h GodRayBlurDivisor).
    extern float g_GodRayBlurScale;
    // Debug (not saved, cvar bmvr_godray_log): log this many god ray blur/mask
    // draws (eye, light index, screen position, mask constants), then stop.
    extern float g_GodRayLog;
    // Debug A/B (not saved): god ray taps, 0 = the game's (the menus force
    // np_gr_quality_sample_count 3 = 64), 1 = 32, 2 = 16, 3 = 128 (cvar 4). Applied only while a
    // level is loaded; the game's value goes back on level shutdown so the
    // archived cvar never reaches config.cfg (vr_settings_panel.cpp).
    extern float g_GodRaySamples;
    // God rays (Debug row "God rays smooth layers", not saved, cvar
    // bmvr_godray_jitter, default on): the blur starts each pixel's taps at a
    // per-pixel offset (src/vr_godrays.h GodRayJitterBlurPs), so its 64 evenly
    // spaced copies of the mask blend instead of reading as stacked cards
    // that swing with the head. false = the game's blur.
    extern bool g_GodRayJitter;
    // God rays final pass measured on a level plane facing the light instead of
    // in eye UV (src/vr_godrays.h GodRaySunPatchPs). Developer rows, off = the
    // game's look; DiscWorld default on, FadeWorld default off:
    // - GodRayDiscWorld (bmvr_godray_disc_world): the sun disc + its rim + the
    //   glow close to it, so it stays round off the view axis and does not turn
    //   with head roll. Also the suns and moons drawn other ways: the moon sprite
    //   (particle/moon) and the Xen suns' lens flare layers (hooks.cpp).
    // - GodRayFadeWorld (bmvr_godray_fade_world): how the glow + rays fade with
    //   distance from the light.
    extern bool g_GodRayDiscWorld;
    extern bool g_GodRayFadeWorld;
    extern float g_XenFogNoiseSize;
    extern float g_XenFogWorldNear;
    extern float g_XenFogWorldFar;
    extern bool g_FlareEyeAxis;
    // Lens flare layers are turned so their streaks stay level with the world
    // horizon at the light, not with the eye's image (which rolls with the head).
    extern bool g_FlareLevel;
    // View-parallel sprites (light glows) face each eye with world up instead
    // of copying the eye's right/up (which roll and turn with the head).
    extern bool g_SpriteLevel;
    // Screen-aligned particles (spritecard: smoke, fog, steam) keep their
    // up with world up when the head rolls; they still turn with head yaw.
    extern bool g_ParticleLevel;
    // SpriteFace ("Smoke faces you"): those particles face the point between the
    // eyes, so they do not swing with head yaw either (vr_sprite_face.h; wins over
    // ParticleLevel). SpriteFaceFrom: units from the head where a sprite fully
    // faces it; view-aligned up to half of that.
    extern bool g_SpriteFace;
    extern float g_SpriteFaceFrom;
    // Light glows (SpriteLevel on) face: 0 = each eye, 1 = the point between the eyes.
    extern float g_GlowFaceMode;
    // ScreenFlicker: how much of the game's fast brightness flicker monitors and TVs keep
    // (1 = the game's own, 0 = steady; vr_screen_flicker.h).
    extern float g_ScreenFlicker;
    // Muzzle flashes etc. follow the gun while moving (control point shifted
    // by the player's move since last frame's view).
    extern bool g_ViewmodelFxCatchUp;
    extern bool g_LightCullEyeView;
    extern bool g_FlareSharedLayout;
    extern float g_FlareHazeScale;
    extern float g_FlareHazeMinSize;
    extern float g_FlareGhostScale;
    extern float g_FlareFadeAngle;
    extern float g_FlareLightScale;
    // ViewProjNormalFix (default true, cvar bmvr_viewproj_normal_fix): vertex
    // shaders that turn normals into view space with cViewProj rows (Black
    // Mesa's rope g-buffer shader) get those rows without the off-centre
    // projection's forward part, so an off-centre eye (OffCenterEyes) writes
    // the same normal as a centred one. Without it the left eye's ropes went
    // dark over spotlit walls (normal-offset shadow bias into their own
    // shadow). false = stock rows (A/B aid). No effect on centred eyes.
    extern bool g_ViewProjNormalFix;
    // EyeBloom (default false, cvar bmvr_eye_bloom): test switch. true lets
    // the stock bloom chain (downsample / blur pyramid / bloomadd), the
    // auto-exposure histogram (lumcompare) and engine_post's bloom var run
    // on the eyes unchanged. false = the eye skip (2026-09-03 ghosts).
    extern bool g_EyeBloom;
    // FXAA quality parameters. The game never passes the mat_fxaa_* cvars to the
    // shader, so it runs with all of them at 0. FxaaApply (default true; false =
    // that stock behaviour) sends these instead. Values are FXAA 3.11's own terms.
    extern bool g_FxaaApply;
    // VR settings panel (vr_settings_panel.cpp): records every panel setting's
    // built-in default; called before config.txt is read. The panel then saves
    // only values that differ from it, so a later default change reaches players
    // who never touched that setting.
    void CapturePanelDefaults();
    // Header of VR/config.txt as the mod writes it (new file, or once over the
    // full file older releases shipped). The marker line says it is done.
    const char* UserConfigHeader();
    const char* UserConfigHeaderMarker();
    // Debug capture: the VR panel's switches and engine settings as bm-scenario
    // "cmd" lines (bmvr_* cvars, engine cvars), so a headless restore runs with
    // exactly the session's settings. Game thread (reads engine cvars).
    std::string CaptureSettingsScenario(Game* game);
    extern float g_FxaaSubpixel;
    extern float g_FxaaEdgeThreshold;
    extern float g_FxaaEdgeThresholdMin;
    // GlowHold (seconds, default 0 = off, cvar bmvr_glow_hold): a glow
    // that dims keeps its brightest recent value this long, then fades over
    // the same time, so partial occlusion (dirty glass, the edge of an eye's
    // view, small head movements) no longer flickers it. Brightening is
    // immediate. Per glow, per eye and view.
    extern float g_GlowHold;
    // GlowSmooth (seconds, default 0.15, cvar bmvr_glow_smooth, 0 = off): each
    // glow's visible fraction is averaged over both eyes and smoothed with this
    // time constant. The tiny glow proxies cover a few pixels, so sub-pixel head
    // motion made the fraction jump every frame, differently per eye.
    // GlowHideMs (default 20 since 2026-11-11, was 100; cvar bmvr_glow_hide_ms): an eye whose query reads
    // 0 this long shows the glow at 0 at once (no glow through walls).
    extern float g_GlowSmooth;
    extern float g_GlowHideMs;
    // GlowFadeMode (default 1 = new, cvar bmvr_glow_fade_mode, developer row
    // "Glow fade"): 0 = the smoothing step from before e8254326, to compare. There
    // a glow only one eye sees goes dark on a hitch and takes 10+ s to come back.
    extern float g_GlowFadeMode;
    // Tuning cvars; the PoseHold pair also has Debug-tab developer rows.
    // GlowProxyScale (bmvr_glow_proxy_scale, default 1 since 2026-11-22 (was 1.5),
    // 1 = stock): the glow occlusion test area is this many times wider, so a query counts more pixels and
    // its visible fraction moves in finer steps.
    // PoseHoldDeg / PoseHoldMm (bmvr_pose_hold_deg / _mm, 0 = off): the game
    // keeps the previous head pose until the head turns or moves more than
    // this; the frame goes out with that pose, SteamVR reprojects the rest.
    // A still head then renders identical frames (no glow / shimmer crawl).
    extern float g_GlowProxyScale;
    // VrRpgRingScale (bmvr_rpg_ring_scale): size of the spinning red lines
    // around the RPG laser point. 1 = the flat HUD's size (10-18 px per 1440 px
    // of eye height); default 0.25. Own setting, not the aim marker size.
    extern float g_VrRpgRingScale;
    extern float g_PoseHoldDeg;
    extern float g_PoseHoldMm;
    // LOADING card on in-game loads (bmvr_loading_card, default on). Test switch
    // for the 2026-11-11 stuck-head-pose-after-load report.
    extern bool g_LoadingCard;
    extern bool g_BlackLoadingScreen;
    extern bool g_LoadingText3D;   // in-game loads: the helper's floating letters instead of text on the frozen picture
    // The crowbar held in either hand or both, dropped and picked up (VR::StepFreeBar): 0 off, 1 Steam Frame, 2 every controller.
    extern float g_FreeCrowbar;
    bool FreeCrowbar(uint32_t controllerFamily);
    extern bool g_FreeCrowbarPull;    // lying out of reach it lights up and the trigger calls it
    extern bool g_FreeCrowbarStow;    // let go of at its holster it is put away, not dropped
    // The gloves' fingers follow the player's own (the controllers' finger sensors): 0 off, 1 Index and Steam Frame, 2 every controller.
    extern float g_FingerTracking;
    bool FingerTracking(uint32_t controllerFamily);
    // Steam Frame: guns sit at the controller's handle instead of its aim point. No other controller is touched.
    extern bool g_FrameGunFitOn;
    extern float g_FramePistolPitch;  // degrees, negative = muzzle down
    bool FrameGunFit(uint32_t controllerFamily);
    // Close the finished loading screen once this many eye pairs in a row came
    // on time (VR::TickLoadEnd); 0 = wait for Black Mesa's own fade.
    extern float g_LoadEndSteadyPairs;
    // TitleLevel (default true since 2026-11-17, no panel row): intro logo / chapter
    // titles placed level with the room at the head's yaw when they appear and
    // left there (like the pause menu) instead of head-locked (turning,
    // pitching and rolling with the headset).
    extern bool g_TitleLevel;
    // TitleGlow (default on, bmvr_title_glow, not saved): the
    // title layer gets flat Black Mesa's hud_post look (bloom + scanlines,
    // client 0x267c40). Skipped while a boot-up panel shows (HEV / long jump).
    extern bool g_TitleGlow;
    // HEV suit / long jump boot-up sequence on the head-locked title layer
    // (cvars only, not saved). BootHudInset: the left and
    // right parts moved this many pixels (of the 1920-wide screen) toward the
    // centre for the paint, so the text sits inside the clear part of the
    // lens. BootHudScale: the layer's width while a boot-up shows.
    extern float g_BootHudInset;
    extern float g_BootHudScale;
    // ParticlesLast (default true since 2026-11-17, panel DEBUG > GLASS & WATER): hold the main view's
    // particles to the end of the translucent pass also when "MSAA skips
    // particles" does not (MSAA 0 or that row off), as a pure draw-order change
    // without the 1x switch. The engine's distance sort can put a big water
    // model after a waterfall splash; the water then paints its refraction
    // texture (no particles in it) over the splash (capture 213054 vs 213110).
    extern bool g_ParticlesLast;
    // bmvr_glow_trace <seconds> / panel DEBUG "Record glow trace": start a glow
    // trace of that length (bmvr_glowtrace.h); reset to 0 once it starts.
    extern float g_GlowTraceSeconds;
    // FollowScriptedCamera (default true, cvar bmvr_follow_scripted_camera):
    // while a cutscene camera drives the view (fall + drag scene, tram), the
    // view takes its orientation with the head turning relative to it.
    extern bool g_FollowScriptedCamera;
    // FollowRideYaw (default true, player row, cvar bmvr_follow_ride_yaw): a turn the
    // game gives the player's view angles (a turning tram/train carries the flat view round)
    // goes into the VR turn offset too. Off = the view keeps its world heading (old
    // behaviour: each usercmd sends the head-driven yaw and overwrote that turn).
    extern bool g_FollowRideYaw;
    // RideYawSmoothSec (default 0.10, developer row, cvar bmvr_ride_yaw_smooth): time
    // constant (s) for FollowRideYaw's turn; 0 = each tick's turn at once (stepped).
    extern float g_RideYawSmoothSec;
    // OccluderViewPerEye (default true): the engine's occluder system
    // (r_occlusion, map func_occluder) takes its view in Push3DView, but the
    // client tests renderables against it before pushing the view. Flat, that
    // is the previous frame's view; in stereo the right eye was tested from the
    // left eye's position (static props pop in/out behind occluders). Each eye
    // now gets its own previous-frame occluder view. false = stock (A/B aid).
    extern bool g_OccluderViewPerEye;
    // Exponential smoothing time (seconds) applied to HMD pitch/yaw while
    // scoped. Magnification otherwise turns every micro-movement into shake.
    extern float g_ScopeZoomSmoothSec;
    // SteamVR glove local Rx,Ry,Rz (degrees) inside BuildControllerWorld.
    // Default yaw 180: OpenVR glove +Z is opposite Source controller forward,
    // which made the mesh point backward and clip the near plane (mostly invisible).
    extern float g_VrHandsPoseRotX;
    extern float g_VrHandsPoseRotY;
    extern float g_VrHandsPoseRotZ;
    // Glove-only roll around the controller's forward axis so the drawn hands
    // match a hand wrapped around the grip (thumb up) instead of lying flat.
    // Left = -deg, right = +deg. One value for every controller. Also on a
    // hand posed on a weapon (it then sits under the gun);
    // never touches the tracked pose, so guns and aim are unaffected.
    extern float g_VrHandsRollDeg;
    // VR panel DEBUG "Show developer rows" (VrPanelDevRows, default off): shows the
    // developer groups (A/B switches, tests, engine cvars) on the DEBUG tab.
    extern bool g_PanelDevRows;
    // GRAPHICS tab "Warn when too heavy" (GameVideoWarn, default on): one headset
    // warning while Black Mesa's own video options are too heavy for VR.
    extern bool g_GameVideoWarn;
    // VR panel headings folded shut with "Show developer rows" on (VrPanelCollapsed,
    // heading labels joined by '|'; vr_settings_panel.cpp SectionCollapsed).
    extern std::string g_PanelCollapsed;
    extern float g_VrHandsGunGripRight;
    extern float g_VrHandsGunGripUp;
    extern float g_VrHandsGunGripForward;
    // Gesture easter egg: while the G-Man is in front of you, grip shows only
    // the middle finger extended.
    extern bool g_VrGmanGesture;
    // Gesture middle finger, same model as the push-button index finger
    // (g_ButtonFingerStraight / g_ButtonFingerRot): straightened along the
    // knuckle line (0 = the glove's bent rest pose .. 1 = straight, above =
    // bent back), then per joint (base, middle, tip) bend (+ toward the palm),
    // side (+ toward the thumb), twist (about the finger), degrees, mirrored
    // per hand. Config VrGmanFingerStraighten, VrGmanFinger{Base,Mid,Tip}{Bend,Side,Twist}
    // (old VrGmanFingerTwist = base twist); dev rows G-MAN GESTURE TUNING.
    extern float g_VrGmanFingerStraight;
    extern float g_VrGmanFingerRot[3][3];   // [joint][bend, side, twist]
    // Index, ring and pinky curl at full grip (0 = open .. 1 = fist). Config VrGmanFoldCurl.
    extern float g_VrGmanFoldCurl;
    // Gesture thumb: g_VrGmanThumbCurl scales its joint angles (1 = rests on the
    // folded fingers, more presses into them), g_VrGmanThumbSwingDeg is the swing
    // across the fingers at its root (0 = plain curl, which goes through them).
    // Config VrGmanThumbCurl / VrGmanThumbSwingDeg (old VrGmanThumbSwing in radians),
    // cvars bmvr_gman_thumb_curl / _swing.
    extern float g_VrGmanThumbCurl;
    extern float g_VrGmanThumbSwingDeg;
    // Test aid (cvar bmvr_gman_gesture_force, not saved): gesture on without a G-Man in view.
    extern bool g_VrGmanGestureForce;
    // L4D2VR BuildControllerWorld local translation (meters, before model
    // scale). Controller basis Z is -forward, so a negative local Z moves the
    // mesh further along aim. HEV gloves sat behind the controller; -0.10 m
    // is ~60% of a ~16 cm scaled hand along aim.
    extern float g_VrHandsPoseOffX;
    extern float g_VrHandsPoseOffY;
    extern float g_VrHandsPoseOffZ;
    extern float g_VrHandsTouchOffX;
    extern float g_VrHandsTouchOffY;
    extern float g_VrHandsTouchOffZ;
    void EffectiveVrHandsPoseOffset(uint32_t controllerFamily, float& x, float& y, float& z);
    extern float g_VrHandsLeftPoseOffX;
    extern float g_VrHandsLeftPoseOffY;
    extern float g_VrHandsLeftPoseOffZ;
    extern float g_VrHandsRightPoseOffX;
    extern float g_VrHandsRightPoseOffY;
    extern float g_VrHandsRightPoseOffZ;
    extern float g_VrHandsRightGripRotX;
    extern float g_VrHandsRightGripRotY;
    extern float g_VrHandsRightGripRotZ;
    extern bool g_EngineOffHand; // off hand drawn by the game as the gun's own left hand (vr_engine_offhand.h)
    extern float g_VrHandsBlackMesaScale;
    // The weapon's own right hand (viewmodel arms, left arm + forearms collapsed) on the gun.
    extern bool g_VrGunRightHand;
    // Black Mesa hands: the support glove on the gun takes the stock left
    // hand's finger pose (idle), and pinches the MP5 bolt / grenade pin.
    extern bool g_VrStockHandPose;
    // Support hand locks to the gun (user, 2026-11-18): while the left hand
    // holds the gun (two-hand latch) the gun's own stock left hand is drawn
    // in its grip pose (follows the shotgun pump) and the left glove is
    // hidden. Needs VrGunRightHand (the viewmodel's arms drawn).
    extern bool g_VrSupportHandLock;
    // A/B (user, 2026-11-18): VR hands lit with the raw light at the palm
    // (GetLightForPoint + flashlight) instead of the lifted/tinted value with
    // a floor ("indoor gloves stay readable", Aug 2026). Off = the old look.
    extern bool g_VrHandLightRaw;
    // Satchel (user, 2026-11-18): bag in the left hand (v_satchel's own left
    // hand), detonator in the right (v_satchel_radio's own right hand), both
    // pinned to the controllers by SatchelPinHand; left trigger throws from
    // the left hand on the release, right trigger detonates, left grip = Use.
    // Fist centre target in the controller frame (cm: forward, right, up;
    // right is mirrored for the left hand).
    extern bool g_VrSatchelHands;
    extern bool g_VrGrenadeWristAlign; // grenade own hand turned to the gun hands' wrist pose
    extern float g_VrSatchelFist[3];
    // Two-handed: health panel above the ammo panel on the gun (not on the support wrist).
    extern bool g_HudHealthOnGun;
    extern bool g_VrSupportHandForce; // test: lock as if the left hand held the gun
    // Pinch curls (thumb, index; 0-1) and a test switch that pinches the left
    // glove everywhere. Cvars only (bmvr_pinch_*), for tuning.
    extern float g_VrPinchThumb;
    extern float g_VrPinchIndex;
    extern bool g_VrPinchForce;
    // "Physical weapons" master switch (VR panel HANDS & WEAPONS; on by default
    // since 2026-11-26, off = button reloads as in older releases). The rows under it
    // (manual reloads, grenade pin, support hand pose and
    // lock, satchel detonator in the hand, snark hand throw, recoil) only act
    // while it is on; read them through PhysicalWeapon().
    extern bool g_PhysicalWeapons;
    inline bool PhysicalWeapon(bool sub) { return g_PhysicalWeapons && sub; }
    // Manual MP5 magazine (prototype): reload ejects, left grip at the left hip takes a magazine, seat it in the well.
    extern bool g_VrMagReload;
    // Frag grenade: pull the pin with the left hand before it can be thrown
    // (only with VrMagReload on). On by default.
    extern bool g_VrGrenadePin;
    // Small usage hints (VR::ShowUsageHint): reload steps ("PUMP IT"), and the
    // first two carried props / mounted guns of a game start. On by default.
    // config.txt key VrUsageHints (old VrReloadHints migrated at startup).
    extern bool g_VrUsageHints;
    // Left glove takes Black Mesa's own reload-clip hand pose on a held magazine, the MP5 bolt
    // and the glock slide (vr_clip_hand_poses.h); the magazine sits where that hand holds it.
    extern bool g_VrClipHandPose;
    // While the MP5 bolt / glock slide is held: the gun's own left hand in that clip pose sits on
    // it (like the support-hand lock), the glove hides.
    extern bool g_VrClipHandSnap;
    // The off hand goes onto the grips and moving parts of the gun as it comes near them (vr_grip_approach.h).
    extern bool g_GripApproach;
    // Pistols: a free hand at the grip holds it without a squeeze, a two-hand hold in every way (VR::ApplyTwoHandWeaponAim).
    extern bool g_PistolAutoGrip;
    // Manual reloads: rounds left in an ejected magazine / an opened .357
    // cylinder are lost (not topped up again); a chambered MP5/glock round
    // stays. Only while there is reserve ammo (user, 2026-11-18).
    // A magazine, shell or rocket let go of lies there as the game's ammo item with its rounds; at the ammo pouch it goes back
    // to the reserve (vr_pickup.cpp). Beta, developer row.
    extern float g_DroppedMagAmmo;        // config MagDropItems: 0 the rounds return by themselves, 1 they lie there to be picked up
    inline bool MagDropItems() { return g_DroppedMagAmmo > 0.5f; }
    // Reload guides (vr_reload_ghost.h): an orange hologram of the part the
    // next manual-reload step needs (magazine well, slide/handle, shotgun
    // port/pump, grenade pin). On by default; needs Physical weapons.
    extern bool g_VrReloadGuides;
    // Their brightness (1 = default, 0.2..2).
    extern float g_ReloadGuideStrength;
    // Shotgun manual reload: one push loads two shells (on by default).
    extern bool g_ShotgunTwoShells;
    // MP5 handle / glock slide on a chambered gun and the seated MP5 magazine
    // can be taken any time (user 2026-12-01). Off: the handle / slide only
    // when the gun needs it (no round chambered), no squeeze on a seated
    // magazine; the grip wins there (as the shotgun pump). Developer row.
    extern bool g_ActionGrabAnyTime;
    // MP5 / glock: a full magazine seated behind a chambered round holds one
    // more (glock 18, MP5 31). Off (Casual preset, user 2026-12-05:
    // not HL1): the chambered round counts as one of the magazine's.
    extern bool g_ChamberPlusOne;
    // Push-in magazines (MagSlideIn) lock onto the rail from a relaxed hold:
    // within 55 deg / 5 cm instead of the gun's own 25-40 deg / 3 cm (Casual
    // preset on, Simulation off; user 2026-12-05).
    extern bool g_MagCaptureEasy;
    // Gunplay style "Custom" copy of the rows the presets cover ("Key=v,...",
    // vr_settings_panel.cpp GunplayNext); kept when a preset replaces them.
    extern std::string g_WeaponPresetCustom;
    // Magazines slide in (MagReload WeaponDef::slideDepth: glock, MP5,
    // crossbow magazine / Blue Shift's bolt): one in
    // line with the magwell locks onto its axis and has to be pushed home
    // (click) instead of snapping in near it. On by default.
    extern bool g_MagSlideIn;
    // Black Mesa crossbow: its cocking handle turned to the gun's other side,
    // by the off hand (user 2026-12-02: hard to reach over to the right).
    // Only the lever moves (turned 180 deg about the gun's up axis); the gun
    // and the hands stay as they are.
    extern bool g_CrossbowLeftHandle;
    // Fast fire after a manual reload (user 2026-12-10): once the hands have
    // finished a reload (magazine seated + chambered, pump forward, cylinder
    // closed, rocket seated, string drawn) the game's own wait (its reload /
    // pump / cycle animation) is cut until the first shot (hooks.cpp
    // ApplyFastFire). Only with physical reloads on (else the game's
    // animation still plays). Developer row, off by default (A/B).
    extern bool g_FastFireAfterReload;
    // Crowbar: quicker second hit (user 2026-12-10): refire 0.25 s instead of
    // 0.4 s, a new hit only after the swing slowed once (one swing, one
    // hit), and the game's own crowbar wait cut at each hit. Developer row,
    // off by default (A/B).
    extern bool g_CrowbarFastRefire;
    // The crowbar's search for its place at a surface (vr_gun_collision.cpp) finds the same places with fewer engine
    // traces and a time limit (user 2026-12-24: up to 4 ms a frame before).
    // That search for the free hands too: the same places with a third fewer traces, but dearer ones: hands moving fast
    // over a desk cost up to twice as much in the slow frames (p95 1.4 / 0.8 ms). Off; config.txt only.
    extern bool g_CollisionSearchHands;
    // New search: ms a frame (each hand its own), then the rest goes on the next frame; 0 = no limit. config.txt only.
    extern float g_CollisionSearchMs;
    // Shotgun slam fire (developer row, off by default, user 2026-12-10):
    // a trigger held through the pump fires as the action closes. Off = a
    // modern pump gun's disconnector: let go and pull again after the pump.
    extern bool g_ShotgunSlamFire;
    // Gun weight (A/B, user 2026-12-11: guns felt "loose" / floaty, hard-locked to the
    // controllers): the drawn gun's turn follows the hands through an angular spring-damper
    // about the gun hand (VR::ApplyGunWeight); the shot follows the drawn gun. GunWeight
    // 0 = off (stock), 1 = medium, 2 = heavy; per gun from pistol (light) to tau / RPG.
    // GunWeightTwoHand: spring stiffness with the second hand on the gun (x, 1..4).
    // GunWeightCrisp: small aim errors pulled in faster (fine aim stays crisp, flicks swing).
    // GunWeightDroop: long gun held in one hand, the muzzle sags this many degrees (level).
    // Recoil goes into the same spring while gun weight is on (GunWeightRecoil retired
    // 2026-12-14). Developer rows, GUN FEEL section.
    extern float g_GunWeight;
    extern float g_GunWeightTwoHand;
    extern bool g_GunWeightCrisp;
    extern float g_GunWeightDroop;
    // GunPivotGrip (tester 2026-12-29): a gun turned off the controller turns about the hand's grip (vr_gun_pivot.h).
    extern bool g_GunPivotGrip;
    // GunWeightLift (user 2026-12-11: letting go of the support hand snapped the gun up,
    // weightless): one hand, the spring lifts the muzzle slower than it lets it fall
    // (stronger with weight and droop), and a long gun dips as the support hand lets go.
    extern bool g_GunWeightLift;
    // GunWeightReleaseHold (user 2026-12-17: letting go of the support hand still lifted a
    // heavy gun, despite the droop; the right wrist drifts while two hands aim): the gun
    // stays where the two-hand aim left it, the gap to the wrist's aim fades out over
    // GunWeightReleaseSec (smoothstep); turning the wrist toward the gun takes up the gap
    // with a share that grows as it closes (30 % -> 100 % of the wrist's turn).
    extern bool g_GunWeightReleaseHold;
    extern float g_GunWeightReleaseSec;
    // RecoilReturn (user 2026-12-15: in an MP5 burst the muzzle pulled back down between shots
    // faster than expected): while a burst plays (0.12 s after a kick) the spring brings the
    // gun back at this share of its speed (same damping ratio), easing to full over 0.35 s.
    // The kick itself (the way up) is unchanged. 1 = old. Developer row, GUN FEEL.
    extern float g_RecoilReturn;
    // Rapid-fire climb (plan bmvr-gun-feel, 2026-12-14; VR::UpdateVrRecoil): each shot adds
    // heat (cools ~4 shots/s); the climb added per shot grows with heat squared up to
    // RecoilClimb (one hand) / RecoilClimbTwoHand degrees at RecoilClimbShots of heat, plus a
    // random sideways wander (RecoilClimbWander deg at full heat, scaled like the climb by
    // hands). Climb returns with a 0.35 s time constant. Needs Recoil on.
    extern float g_RecoilClimb;
    extern float g_RecoilClimbTwoHand;
    extern float g_RecoilClimbShots;
    extern float g_RecoilClimbWander;
    // Motion smoothing (VR::ConsumeOpenXrTracking, One Euro filter on both
    // controllers, e.g. for hand tremor). Off by default; strength 0..1.
    // Not the crossbow scope's own ScopeGunSmoothSec (zoomed view only).
    extern bool g_MotionSmoothing;
    // Headset smoothing (GRAPHICS > PERFORMANCE, saved): lets the headset's own
    // software make the in-between frames. 0 = off (the helper submits every
    // refresh), 1 = when the game is too slow, 2 = always half rate. The work
    // is in OpenXRHelper64/frame_smoother.h.
    extern float g_HeadsetSmoothing;
    // MulticoreMode: a Present that finds the material thread's eye copy
    // already done publishes nothing (21b1748, no old pair re-sent with the
    // next frame's pose). Off = the old Present fallback, for A/B (developer row).
    extern bool g_McDupSkip;
    // Frame handoff thread (developer A/B row, on): a small thread checks the
    // GPU copy of each finished pair about every millisecond and hands it to
    // the helper as soon as it is done, so every pair goes out at the same
    // point. Off = only the frame loop's polls hand it over: usually a frame
    // later at the next copy, now and then early at Present; an early one
    // overtakes its predecessor at the helper (skip + repeat), which made the
    // held gun / HUD step back and forth (user 2026-12-13).
    extern bool g_HandoffThread;
    extern float g_HelperReadWaitMs;
    extern bool g_HelperWaitStopsEarly;
    extern float g_HelperPhaseMode;
    extern float g_MotionSmoothingStrength;
    // Eye near clip plane, game units (BM's own is 7, ~18 cm at the VR
    // scale). Lower = guns/hands held at the face clip later (sights), at
    // some depth precision far away. Only ever lowers the game's value.
    extern float g_VrNearZ;
    // Fake runtime only (key gunswitch): 1 = log the gun's drawn pose after a switch, 2 = also without the switch fixes.
    extern int g_TestGunSwitch;
    // Adaptive near clip (vr_near_clip.h, user 2026-12-30), instead of VrNearZ: NearClipMax with nothing near the face, down
    // to NearClipMin as the held gun (its whole mesh) or a hand comes to the eyes.
    extern bool g_NearClipAdaptive;
    extern float g_NearClipMin;
    extern float g_NearClipMax;
    extern float g_NearClipStartCm;
    extern float g_NearClipFullCm;
    extern float g_NearClipMarginCm;
    extern float g_NearClipHandCm;
    extern float g_NearClipReleaseSec;
    extern float g_NearClipStep;
    std::string NearClipStatusText();   // "Near clip now" row
    // Subtitles / closed captions (panel GENERAL > VIEW, saved): CaptionHeight
    // moves the head-locked caption layer up (+) / down (-) in degrees,
    // CaptionScale sizes it around the caption text. Both relative to a
    // built-in base (+4 deg, 1.1x; vr.cpp). Only while captions show without
    // a title / logo / boot-up on the same layer.
    extern float g_CaptionHeightDeg;
    extern float g_CaptionScale;
    // VR recoil: each shot kicks the gun + aim up (per-weapon amount, back in
    // ~0.15 s); both hands on the gun cut it to 30 % (pistol grip 50 %).
    // Off by default (user A/B). Strength scales every weapon's kick.
    extern bool g_VrRecoil;
    // How each interaction is worked (panel rows "Ladders", "Valves", "Levers",
    // "Doors", "Buttons"; user 2026-12-23): 0 = by hand only, 1 = both, 2 = the
    // game's way (Use button; ladders: the stick). By hand takes Use away only
    // where a hand can do it: other buttons and doors keep it.
    extern float g_LaddersBy, g_ValvesBy, g_LeversBy, g_DoorsBy, g_ButtonsBy;
    inline bool HandOnlyMode(float by) { return by < 0.5f; }
    // Physical ladders: grip a ladder with either hand and pull/push to climb.
    inline bool LaddersByHand() { return g_LaddersBy < 1.5f; }
    inline bool LaddersByStick() { return g_LaddersBy > 0.5f; }   // the stick mounts (walk-on, mount assist) and climbs; else sv_ladder_useonly
    inline bool ValvesByHand() { return g_ValvesBy < 1.5f; }
    inline bool LeversByHand() { return g_LeversBy < 1.5f; }
    inline bool DoorsByHand() { return g_DoorsBy < 1.5f; }
    inline bool ButtonsByHand() { return g_ButtonsBy < 1.5f; }
    // Physical valves (player row, default on): grip a valve wheel
    // (momentary_rot_button) with either hand and turn it by hand; wheels
    // that spin back need a hand on them (two hands to re-grip).
    // Physical levers (player row, default on; own toggle since
    // 2026-12-08): lever handles pulled by hand.
    // With physical levers: the rail trams' speed lever too, orange and yellow (developer row, default on; vr_tram.cpp, 2026-12-22).
    extern bool g_PhysicalTramLever;
    // With levers by hand: the test chamber's sample cart is pushed by its handlebars, not by walking into it (vr_cart.h).
    extern bool g_PhysicalCart;
    // Rail trams tipping onto a slope keep a player who touches the console aboard (vr_tram.cpp HoldRider; stock Black
    // Mesa drives out from under them, to the rear railing). Developer row, default on (2026-12-22).
    extern bool g_TramHoldRider;
    // A rail tram that changes direction in a bend turns over about a second (vr_tram.cpp EaseTurn; stock Black Mesa
    // snaps it up to ~10 degrees in a tick or two). Developer row, default on (2026-12-23).
    extern bool g_TramEaseTurn;
    // Physical doors tuning (developer rows, DOORS section, 2026-12-18): push
    // strength of an open hand / the gun / the body (x the angle each pushes
    // the door this tick, so also the speed it swings on with), the gap a hand
    // or the gun keeps to the door's face, how far off the body keeps a free
    // door (u), and the swing's slowdown (per s exponential + deg/s^2) and top speed.
    extern float g_DoorPushHand, g_DoorPushGun, g_DoorPushBody;
    extern float g_DoorPushGapHu, g_DoorBodyGapHu;
    extern float g_DoorFriction, g_DoorDrag, g_DoorMaxSpeed;
    extern float g_DoorThrow;     // door handle let go: x the speed the hand swung the door at
    extern float g_DoorHandSmash; // open hand bumping an ajar door: x the hand's speed it swings off with
    extern float g_DoorBarKick;   // push bar: x the hand's speed the door swings off with
    inline bool PhysicalValvesOrLevers() { return ValvesByHand() || LeversByHand() || DoorsByHand() || ButtonsByHand(); }
    // Push small buttons by finger (player row "Physical buttons",
    // default on; vr_valves.cpp PhysicalButton*): an empty hand near a usable
    // func_button points its index finger; the fingertip in the button's box
    // uses it (+ a buzz). Big buttons stay on Use. Health/HEV chargers (palm
    // held) do not depend on it: always on.
    // Pointing finger (developer rows): how far the index finger is
    // straightened (0 = the glove's bent rest pose .. 1 = along the knuckle
    // line; above 1 = past it, bent back), then its curl on top (negative = bent back).
    extern float g_ButtonFingerStraight;
    // Per joint of the pointing index finger (base, middle, tip), degrees,
    // in the finger's own frame after the straightening: bend (toward the
    // palm +), side (+ toward the thumb), twist (about the finger). Mirrored
    // per hand. Thumb: curl 0..1 over the folded fingers.
    extern float g_ButtonFingerRot[3][3];   // [joint][bend, side, twist]
    extern float g_ButtonThumbCurl;
    // Pointing finger presses this far inside a small button's Use box
    // (cm; at most half its thinnest side). The hands pass those boxes, so
    // the finger reaches the drawn button behind (user 2026-12-18).
    extern float g_ButtonPressDepthCm;
    // Big push buttons (developer rows; Use box over 32 u on a side, or a
    // fire box pane): a flat open hand instead of the pointing finger,
    // pressed with the palm, and only on a quick move (any direction).
    extern float g_ButtonFlatStraight;     // fingers straightened, 0 .. 1.5 (as ButtonFingerStraight)
    extern float g_ButtonFlatBendDeg;      // all finger joints toward the palm (+), degrees
    extern float g_ButtonFlatSpreadDeg;    // fingers fanned apart, degrees per finger
    extern float g_ButtonFlatThumbCurl;    // 0 .. 1
    extern float g_ButtonFlatThumbSwingDeg;   // thumb in (+, toward the palm) / out
    extern float g_ButtonPalmFwdCm, g_ButtonPalmSideCm, g_ButtonPalmUpCm;   // press point from the palm centre, controller frame (side + = right)
    extern float g_ButtonPalmRadiusCm;     // press sphere round that point
    extern float g_SmashBy;                // vents, windows, glass panes, fire-box glass: 0 off, 1 the held gun, 2 the gun or a bare hand
    inline bool SmashOn() { return g_SmashBy > 0.5f; }
    inline bool SmashByHand() { return g_SmashBy > 1.5f; }
    extern float g_VentSmashSpeedCmS;      // hand / gun speed needed for a vent smash, cm/s (0 = any)
    extern float g_VentSmashDamage;        // club damage one smash deals (TakeDamage)
    extern float g_SmashWindowGunCmS;      // the hand's speed into the glass needed with a gun, cm/s
    extern float g_SmashWindowHandCmS;     // ... with a bare hand
    extern bool g_PropSmash;               // a swung or thrown prop breaks windows, vents, fire-box glass (vr_prop_smash.h)
    extern float g_PropSmashCmS;           // speed into it needed, cm/s: held prop (the hand's own speed)
    extern float g_PropSmashThrowCmS;      // ... thrown prop from 2 kg (the prop's speed: ~3.7 x the hand's, ThrowScale)
    extern float g_PropSmashLightCmS;      // ... thrown prop under 2 kg (the game lets those bounce off glass)
    extern float g_ButtonSlamSpeedCmS;     // hand speed needed for a big button press, cm/s (0 = any)
    // Xen stick levers (jumpplatform_lever) follow the "Levers" row (own row
    // dropped, user 2026-12-24): by hand they are drawn g_XenLeverLength
    // bigger, and a bump with a hand or the held gun throws them.
    // Physical valves: one grip turns a wheel at most this far either way
    // (degrees, a wrist and arm's reach), then the hand stops: more turns go
    // hand over hand. 0 = no limit. Developer row.
    extern float g_ValveHandTurnDeg;
    // Physical carry (always on since 2026-12-07, vr_carry.cpp): a carried
    // prop keeps the pose it had in the hand when grabbed (turns with the
    // hand), does not block the player, is drawn at the hand's latest pose
    // and leaves the hand with its velocity.
    // ThrowByWeight: a thrown prop leaves at the hand's speed x sqrt(10 kg / mass), 0.35..1
    // (10 kg and lighter = full speed). ThrowBreaksCrates: a thrown supply crate (CItem_Crate)
    // takes the game's first-impact x10 damage as when launched (HL2VR does the same for
    // item crates), so it breaks open. Developer A/B rows (user 2026-12-15).
    extern bool g_ThrowByWeight;
    extern bool g_ThrowBreaksCrates;
    // ThrowCrateEnergyScale: a thrown supply crate's m_impactEnergyScale (map physdamagescale,
    // 0.1 on BM's supply crates) is raised to this until its first impact; 0 = keep the map's.
    extern float g_ThrowCrateEnergyScale;
    // CarryCrateEnergyScale: a carried supply crate's m_impactEnergyScale while in the hand
    // (game carry mass 1 kg vs HL2VR's 10 kg: 1.0 = HL2VR's smack-into-the-floor break);
    // 0 = keep the map's. CrateRearmFirstImpact: a thrown crate's first contact within 0.1 s
    // of the let-go that did no damage does not spend the x10 first impact. Developer rows.
    extern float g_CarryCrateEnergyScale;
    extern bool g_CrateRearmFirstImpact;
    // LetGoPassesHands: a prop just let go (dropped or thrown) is no wall / push for the hands
    // and guns until it is clear of both hands (3 s at most), so it falls out of the hand
    // instead of being pushed up off the palm (user 2026-12-20: a dropped flare floated and
    // jittered in the hand). Developer A/B row.
    extern bool g_LetGoPassesHands;
    // CarryFitHands: the glove closes round a carried prop as its shape is, and the prop sits in the
    // palm for it (vr_prop_grip.h); off = the fingers follow the controller. Developer A/B row.
    extern bool g_CarryFitHands;
    // PropWeight 0..2: carried props hang on the hand by their weight (vr_prop_weight.h: they sag, come along late, tip
    // toward the heavy end); 0 = stuck to the hand. HeavyPropsTwoHands: props too heavy or big for one hand (barrels,
    // crates) are lifted with both, one only drags and tips them; off = any prop in one hand (vr_heavy_props.cpp).
    // PropSecondHand: the other hand's Use on a carried prop with room for it holds it too, and the hand that stays keeps
    // it; off = it takes the prop over at once. HeldPropSolid: a carried prop stops the other hand and the weapon in it,
    // and gives way to them (vr_held_touch.cpp); off = they pass through it. PropEachHand: with a prop in one
    // hand the other one takes a prop of its own (vr_second_prop.cpp). Player rows (user 2026-12-25).
    extern float g_PropWeight;
    extern bool g_HeavyPropsTwoHands;
    extern bool g_PropSecondHand;
    extern bool g_HeldPropSolid;
    extern bool g_PropEachHand;
    // DroppedMagWalkCarry 0..1: share of the body's (stick walking) velocity a magazine
    // ejected from the gun or let go from the hand keeps; the hand's own motion is kept in
    // full. 1 = full physics (it falls beside you), 0 = you walk on past it. Developer row.
    extern float g_DroppedMagWalkCarry;
    // Physical levers: Xen jump-platform lever handles (a stick, grabbed from
    // the side) drawn this much bigger, scaled about the pivot (client model
    // scale only: saves and the server keep 1). 1 = the game's size.
    extern float g_XenLeverLength;
    // Xen stick levers: a hand / gun still moving this fast (cm/s) as it goes
    // through the stick, the way it is thrown, throws it. A hand reaching to
    // grip it slows down before that.
    extern float g_XenLeverBumpCmS;
    // ... and they can be gripped too: the stick follows the hand and tips
    // over by itself after XenLeverTipCm of hand travel (cm).
    extern bool g_XenLeverGrab;
    extern float g_XenLeverTipCm;
    // Physical crouching: the head this many cm below the recenter height
    // crouches the player (back up 6 cm higher stands again). The view stays
    // at the real head: the engine's lower crouch eye is added back while
    // the duck is a physical one. Off by default.
    extern bool g_PhysicalCrouch;
    extern float g_PhysicalCrouchDropCm;
    // Roomscale (beta): the player's body walks after the real head once the
    // head is more than RoomscaleDeadzoneCm from it (engine movement, so
    // walls and steps apply); the view stays within that distance + 10 cm of
    // the body, so walking into a wall does not put the head through it.
    // Turns pivot around the head. On by default.
    extern bool g_Roomscale;
    extern float g_RoomscaleDeadzoneCm;
    // Lean over tables / railings (user 2026-12-21: desk buttons out of reach): where the body is held
    // (desk, wall), the view may go up to g_RoomscaleLeanCm from the body while a head-sized trace from
    // above the body to the real head is clear (never into a wall). Player row, on.
    extern bool g_RoomscaleLean;
    extern float g_RoomscaleLeanCm;
    // Stand closer to low obstacles (user 2026-12-21: stopped too far from desks; railings, crates and low walls too): the player's box is 82 cm wide and never
    // turns, so the body stops 41 cm from a straight desk and up to 58 cm from one at 45 degrees. While the stick
    // pushes on against something low, the view glides on until the body would be g_RoomscaleCloserGapCm from it.
    extern bool g_RoomscaleCloser;
    extern float g_RoomscaleCloserGapCm;
    // That gap is for something to work by hand (button, lever, valve, charger, tram lever) ahead within
    // g_RoomscaleCloserUseM metres of the body; else the plain one (user 2026-12-22: plain railings and low windows
    // were leaned through at the short gap). 0 m = always the plain gap.
    extern float g_RoomscaleCloserPlainGapCm;
    extern float g_RoomscaleCloserUseM;
    // The body against loose props (user 2026-12-22: props were shoved away before a hand reached them): half its
    // width; the game's box is 82 cm wide. It still shoves what it touches; walls keep the game's box
    // (vr_body_radius.cpp). config.txt only; 0 = the game's box. Used from the next level load.
    // Only with the developer row on (off by default; read at the game's start).
    extern bool g_PropBodySlim;
    extern float g_PropBodyRadiusCm;
    // Debug A/B (not saved, default on), report 2026-12-06 "sluggish/nauseating vs HL2VR": the body's
    // walk speed grows with the distance to the head (was a flat ~60 u/s within reach), and the view
    // only stops at deadzone + 10 cm when the body is blocked (wall), not while it is catching up
    // (then up to 38 cm, inside the hull);
    // the limit then shrinks with the head, never pulls the view back. Off = old behaviour.
    extern bool g_RoomscaleKeepUp;
    extern int g_HevrTrace;        // config HevrTrace=N: log N body poses (tests)
    extern int g_RoomscaleTrace;   // config RoomscaleTrace=N: log N follow steps (tests)
    // VR panel DEBUG "HELD WEAPON ANGLE": pitch/yaw/roll (degrees) of the held
    // weapon, on top of the built-in table; live, saved per weapon in
    // VR/viewmodel_offsets.txt (ax ay az), not in config.txt.
    extern float g_VmTunePitch, g_VmTuneYaw, g_VmTuneRoll;
    // Same rows: position extras (Source units, ox oy oz in the file; + = back / left / down).
    extern float g_VmTuneOx, g_VmTuneOy, g_VmTuneOz;
    // Same rows: support (left) hand point along the held gun, cm (+ = forward).
    extern float g_VmTuneSupportCm;
    // Same rows: how close (cm, magazine centre to the well) and how
    // straight (deg between the magazine in the hand and its seated pose,
    // 180 = any angle) a magazine/shell/loader must be to seat. Per weapon,
    // built-in defaults until changed (vm_numpad seat columns).
    extern float g_VmTuneSeatCm, g_VmTuneSeatDeg;
    // Built-in seat values for the weapon in the hand (vr.cpp): what
    // "Reset tab" puts back on those two rows.
    void HeldWeaponSeatDefaults(float& cm, float& deg);
    // Physical ladders: the view follows the climb hand every frame instead
    // of LadderMove's per-tick bursts (render offset only). On by default.
    extern bool g_PhysicalLadderSmooth;
    extern bool g_LadderCentreHead;      // hand climbing: head slid sideways onto the ladder's middle at the start of a climb
    extern bool g_LadderBodyFollowsArms; // hand climbing: view closer/further from the ladder with the arms
    // Physical ladders, the gun hand: 0 = grabbing holsters the weapon (back
    // when off the ladder), 1 = only an empty hand grabs a ladder (default),
    // 2 = grabbing holsters it and it stays holstered.
    extern float g_LadderGunHand;
    // Physical ladders: near the top, a hand pull the engine no longer turns
    // into height steps off like the stick does (no stick needed). Developer
    // row, default off (A/B, user 2026-12-07).
    extern bool g_LadderPullOver;
    // Physical ladders: glove this far (units) in front of the rung it holds.
    extern float g_LadderHandBack;
    // Physical ladders: the glove on a rung is turned so its fist closes round
    // the rung (knuckle line along the rung, overhand), fingers at
    // g_LadderGripCurl; off = the controller's angle and curls.
    extern bool g_LadderHandWrap;
    extern float g_LadderGripCurl;
    // VR panel DEBUG "LADDER GRIP TUNING": the last held ladder model's grip
    // (out toward the player / up, cm; curl), saved in VR/ladder_grip.txt.
    extern float g_LadderTuneOutCm, g_LadderTuneUpCm, g_LadderTuneCurl;
    // DEBUG "LEVER GRIP TUNING" rows: the last held lever model's values (VR::SyncLeverGripRows, VR/lever_grip.txt).
    extern float g_LeverTuneOutCm, g_LeverTuneTowardCm, g_LeverTuneAlongCm, g_LeverTuneRollDeg, g_LeverTuneTiltDeg,
        g_LeverTuneCurl, g_LeverTuneThumbCurl, g_LeverTuneThumbSwingDeg,
        g_LeverTuneBarOutCm, g_LeverTuneBarAcrossCm, g_LeverTuneBarTiltDeg, g_LeverTuneBarTurnDeg;
    // DEBUG "VALVE GRIP TUNING (ALL WHEELS)" rows, saved in config.txt: one set
    // for every valve wheel (user 2026-12-08: both wheels off by the same amount).
    // Rim out (from the hub, cm), toward you (along the wheel axis, cm), fist
    // toward its knuckles / wrist (hand frame, cm), turn round the rim, tilt
    // off it (deg), finger / thumb curl, thumb in (deg). Tune with the hand
    // frame ones: rim out / toward you go with the wheel, so they fit only
    // wheels lying the same way as the one tuned on.
    extern float g_ValveTuneRimOutCm, g_ValveTuneTowardCm, g_ValveTuneKnucklesCm, g_ValveTuneWristCm, g_ValveTuneRollDeg,
        g_ValveTuneTiltDeg, g_ValveTuneCurl, g_ValveTuneThumbCurl, g_ValveTuneThumbSwingDeg;
    // Panel row `f` is a lever grip row: `def` = the held lever model's built-in
    // value (unchanged marker, "Reset tab"), not a fixed default.
    bool LeverGripRowDefault(const float* f, float& def);
    bool IsXenLeverModel(int model);   // vr_valves.cpp: a lever_tune / kLeverModels index
    // VR panel DEBUG "AMMO HUD (SAVED PER WEAPON)": the ammo panel beside the gun
    // hand, for the weapon in the hand. Forward / sideways (+ = away from the
    // gun) / up in game units, tilt / turn / roll in degrees, size in game units
    // (2 = the old fixed size). Live, saved per weapon in VR/ammo_hud.txt.
    extern float g_AmmoHudForward, g_AmmoHudSide, g_AmmoHudUp, g_AmmoHudTilt, g_AmmoHudTurn, g_AmmoHudRoll, g_AmmoHudSize;
    // Health/HEV panel next to the ammo panel while the gun is held with both hands (HudHealthOnGun),
    // in the ammo panel's plane: 0 above, 1 left, 2 right, 3 below. Saved per weapon (VR/ammo_hud.txt).
    extern float g_AmmoHudHealthSide;
    // Extra space between that health panel and the ammo panel, in panel widths (per weapon, 10th column).
    extern float g_AmmoHudHealthGap;
    // Panel row `f` is one of the ammo HUD rows: `def` = its built-in value
    // for the weapon in the hand (what "Reset tab" puts back).
    bool AmmoHudRowDefault(const float* f, float& def);
    extern float g_SatchelBagDepth;
    // Turn, roll, spin (degrees), in, up, right (cm): the defaults for the bag hung from the open hand. In the baked hold only
    // what a row differs from them counts.
    inline constexpr float kSatchelBagRows[6] = { -20.f, 25.f, 95.f, -3.5f, 15.f, -5.5f };
    extern float g_SatchelBagTurn, g_SatchelBagInCm, g_SatchelBagUpCm; // satchel bag hand tuning
    extern float g_SatchelBagRoll, g_SatchelBagSpin, g_SatchelBagSideCm; // satchel bag top this far into the fist (units at scale 1)
    extern float g_SatchelGripCurl; // left glove fist round the satchel bag top
    // Thumb on top of the finger curl while the left fist holds the satchel bag:
    // curl added to the fingers' (clamped 0-1), swing in/out (degrees, as the lever rows).
    extern float g_SatchelThumbCurl, g_SatchelThumbSwing;
    extern float g_SatchelRadioFwdCm, g_SatchelRadioSideCm, g_SatchelRadioUpCm; // detonator hand trim (cm, controller frame)
    extern float g_PauseSkipPaints; // pause-menu paints dropped at the start of each pause
    extern bool g_TripmineFaceAim;
    extern bool g_PauseCaptureArm; // DEBUG: capture the next pause (not saved)
    extern bool g_DesktopMouseGuard; // VR: no desktop mouse fire, stuck desktop buttons released
    extern bool g_PumpStrokeAtController; // bolt/pump stroke measured at the controller (99c2b29); off = at the grab anchor
    extern float g_GunHandStumpWidth;    // stump width vs the forearm's (1 = unchanged), cloth sleeves
    extern float g_GunHandStumpWidthHev; // same for HEV-suit arms
    extern bool g_GunHandStump; // gun's own hands: forearm squashed along its axis to a stump (off = folded to a point)
    extern bool g_GunHandCuffCap; // cap the open HEV cuff of the gun's own hands // tripmine placed along the mine face (controller up)
    extern float g_GunHandCuff; // gun's own right hand: forearm folds this far behind the wrist (units at scale 1)
    extern float g_VrRecoilScale;
    // Kick with the second hand on the gun, as a share of the one-handed kick (default 0.3;
    // pistols use x5/3 of it, capped at 1).
    extern float g_VrRecoilTwoHand;
    // Bullet spread of the player's own primary fire (all bullet guns except the shotgun), as a
    // share of the weapon script's cone: one hand on the gun / second hand on it too. 1 = game
    // (glock 1 deg, MP5 1.75 deg, .357), 0 = none. Hands & Weapons tab rows next to recoil,
    // independent of it (user 2026-12-10, issue #31).
    // Long guns: VrSpreadOneHand / VrSpreadTwoHand; pistols (glock, .357): VrSpreadPistol*.
    extern float g_VrSpreadOneHand;
    extern float g_VrSpreadTwoHand;
    extern float g_VrSpreadPistolOneHand;
    extern float g_VrSpreadPistolTwoHand;
    // Any spread row off the game's cone (the bullet hooks only act then).
    inline bool SpreadRowsChanged()
    {
        return g_VrSpreadOneHand != 1.f || g_VrSpreadTwoHand != 1.f
            || g_VrSpreadPistolOneHand != 1.f || g_VrSpreadPistolTwoHand != 1.f;
    }
    // Show the RPG rocket whenever the RPG is loaded (stock loses it on a save load / a cut-off clip).
    extern bool g_RpgRocketShown;
    extern float g_DebugVmSeq, g_DebugVmCycle; // debug: hold the viewmodel on a sequence/cycle (-1 = off)
    extern bool g_DebugDumpHandPose; // debug hold: keep the stock left hand + log its pose around the object
    extern float g_VrMagHandForward, g_VrMagHandUp; // game units
    extern float g_VrShellOut; // shotgun shell centre beyond the pinch, fraction of its length
    extern bool g_VrShellFlip; // test: the other shell end in the fingers
    extern bool g_Vr357Flick;     // .357 cylinder closes on a wrist flick (or the reload button)
    extern float g_Vr357FlickSpeed; // deg/s
    extern bool g_Vr357Tilt;        // .357 empties stay in the open cylinder until the muzzle is tilted up
    extern float g_Vr357TiltPitch;  // muzzle-up degrees that dump them
    extern bool g_Vr357FireBeamHide; // laser beam off during the .357 fire clip (big kick)
    extern float g_VrBoltGrabRadius; // game units (before the viewmodel scale)
    // True for this process when launched with -game bshift (or a bs_* map).
    // Calhoun never wears the HEV suit — use bare-hand GLBs the whole session.
    extern bool g_IsBlueShift;
    bool IsBlueShift();
    // True when launched with -game asheep (or an as_* map). Same security-guard
    // HUD and bare hands as Blue Shift.
    extern bool g_IsAzureSheep;
    bool IsAzureSheep();
    bool IsAzureSheepReborn();   // -game asheep_reborn (own guard arms in v_glock)
    bool IsBmMilitary();         // -game bmmilitary (marine arms: v_glock HEV rig with marine_d)
    // Gun's own hands get the forearm stump + arm caps (2026-12-01 Blue Shift work) only in mods
    // with their own arm models; Black Mesa itself keeps the point fold + HEV wrist cap.
    bool ModArmRig();
    extern bool g_ArmClip;       // mods' arms (ModArmRig): cut behind the cuff at model load (off = the stump squash)
    extern float g_ArmClipCuff;  // how much sleeve stays, model units from where it starts
    // Folder of the running game: <game root>\bms, or the -game folder (a name next to bms.exe or a full
    // path, e.g. a workshop addon started from the addon list).
    std::wstring GameDirPath();
    // Black Mesa own folder (bms next to bms.exe), also in test runs, where
    // GameDirPath is the test folder: for reading the stock archives.
    std::wstring StockGameDirPath();
    // Wrist HUD, weapon-wheel chrome, HUD icons, and the pause cursor use
    // Calhoun blue (64,168,255) instead of HEV orange.
    bool UseBlueHud();
    // Old stereo vis workaround: r_portalsopenall + r_occlusion 0. Default
    // off — that pair draws the whole map and tanks open/complex areas.
    extern bool g_ForceOpenVis;
    // Dummy-draw materials after LevelInit. Verified miss 2026-09-05:
    // DrawScreenSpaceRectangle null-called shaderapidx9 (C0000005 eip=0)
    // and leftover hmd_offscreen dropped the next launch onto HWND gbmatch.
    extern bool g_MaterialPredraw;
    // CPU-wait the GPU after the left-eye StretchRect. The HMD-fb blit path
    // always flushes regardless of this flag (shared FullFrame/BB hazard).
    extern bool g_StereoBlitGpuFlush;
    // OpenXR helper eye publish: copy eyes into a slot, issue a GPU event and
    // hand the slot over on a later Present once the event signalled, instead
    // of vkDeviceWaitIdle on every publish (CPU/GPU serialisation). Default
    // false: HMD runs 2026-09-06 showed deferred=true raises fps but breaks
    // WMR motion smoothing, so framedrops feel like stutter. true keeps the
    // throughput path for A/B.
    extern bool g_OpenXrDeferredPublish;
    // Minimum ms a publish slot rests after it stopped being the helper's
    // visible slot before the game writes it again. Safety margin only: the
    // real gate is the helper's consumed frame id (bridge v14).
    extern float g_OpenXrSlotCoolingMs;
    // Deferred publish run-ahead: how many eye copies may be in flight on the
    // GPU before Present blocks on the oldest one. 1 = CPU at most one frame
    // ahead of the GPU (pose paired with a frame is <= 1 GPU frame old when
    // the helper gets it). 2-3 trade latency and reprojection quality for
    // throughput (measured 2026-09-06: unbounded run-ahead sat at 2 pending
    // frames on a 90Hz WMR headset at ~75fps and felt like judder). Range 1-3.
    extern uint32_t g_OpenXrMaxPending;
    // World-space v_ models vs world props. Applied in DrawModelExecute around
    // the controller (not m_flModelScale at entity origin). Range 0.2–1.5.
    extern float g_ViewmodelScale;
    extern float g_HudMaxFov;
    extern float g_HudDisplayRatio;
    extern float g_HudDistance;
    extern float g_HudSize;
    // 2D GameUI in the HMD: fraction of the full-width letterbox (1 = glued to
    // the view). ~0.70 is a closer monitor; lower = farther / smaller.
    extern float g_MenuPanelScale;
    // Main menu background size (MenuBackgroundSize, GAME MENUS row, saved; user
    // 2026-12-08 A/B): 0 = off (one menu picture), 1/2/3 = the background map
    // alone on a quad 1.5x/2x/3x the menu's size behind it. New game UI only.
    extern float g_MenuBackgroundSize;
    // The main and pause menu's see-through backdrop over the map: this much of it (MenuBackdropOpacity, GAME MENUS row, saved;
    // 0 = none, the default; 1 = as the game draws it). Text, buttons and save pictures keep theirs.
    extern float g_MenuBackdropOpacity;
    // Main menu: stand in the background map (MenuInMap, GAME MENUS row, saved; user
    // 2026-12-26): the map is drawn in stereo from its own camera spot, looking around
    // only; the menu hangs still in front, where the map's camera points. New game UI
    // only. Off = the map is a flat picture behind the menu. Read when the menu map loads.
    extern bool g_MenuInMap;
    float MenuBackgroundScale();
    // HL2VR hlvr_menu_forward / overlay width, in metres (main menu quad and
    // pause overlay; the game publishes them to the OpenXR helper, bridge v16).
    // 1.4 m × 1.6 m (~60°) since 2026-10-26: 0.65 m × 1.05 m (~78°, 2026-09-03)
    // felt too close and made pointer lag obvious next to the hand. Do not
    // copy HL2VR's 150 Source-unit (~3.8 m) distance — too far here. VR
    // settings panel: MENU section.
    extern float g_MenuForwardMeters;
    extern float g_MenuWidthMeters;
    extern float g_MenuHeightOffsetMeters;
    // Seconds of low-pass on the VR menu pointer (hand tremor). 0.05 since
    // 2026-10-26 (0.18 dragged behind slow aiming).
    extern float g_MenuCursorSmoothSec;

    bool TryHudOverlay();
    bool TryVguiPaint();
    bool TryGameUiActivate();
    bool TryMeleeTrace();
    // Stereo view stays 2560 (G-buffer size) with HMD fov/aspect/IPD so the
    // deferred flashlight apply runs, then squash-blit into 1584 eyes.
    // Sticky fl_gbmatch.
    bool TryFlashlightGbMatch();
    // Under gbmatch, skip the leftover 16:9 desktop main (2 renders/frame).
    // Own sticky gb_leftskip; a death falls back to 3-render gbmatch.
    bool TryGbLeftSkip();
    bool TryDrawHud();
    bool TryDrawModelExecute();
    // Apply OpenXR/OpenVR controller poses into tracking (viewmodel + gloves).
    bool TryCtrlPose();
    // CalcViewModelView hard-lock to the aim controller.
    bool TryCtrlVm();
    // Draw GLB gloves / independent hand meshes into the eye.
    bool TryVrGloves();
    // 2D wrist HUD / weapon menu / debug boxes on the stereo eye (FVF overlay).
    bool TryHandOverlay();

    extern uint32_t g_FullFrameActualWidth;
    extern uint32_t g_FullFrameActualHeight;
    extern uint32_t g_GbActualWidth;
    extern uint32_t g_GbActualHeight;
    // false (default) skips the leftover 16:9 desktop scene after stereo.
    extern bool g_DesktopLeftoverRender;
}
