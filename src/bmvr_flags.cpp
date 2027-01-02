#include "bmvr_flags.h"
#include "bmvr_version.h"
#include "openxr_bridge_protocol.h"
#include "vr_button_map.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <share.h>
#include <string.h>
#include <string>
#include <vector>
#include "bmvr_seh.h"

extern "C" volatile int g_BmvrFlashlightMatrixFix;
extern "C" IMAGE_DOS_HEADER __ImageBase;   // this DLL (from the linker)

namespace bmvr
{
    const std::wstring& TestDir()
    {
        static const std::wstring dir = [] {
            wchar_t buf[MAX_PATH]{};
            const DWORD n = GetEnvironmentVariableW(L"BMVR_TESTDIR", buf, MAX_PATH);
            std::wstring d = (n > 0 && n < MAX_PATH) ? std::wstring(buf, n) : std::wstring();
            while (!d.empty() && (d.back() == L'\\' || d.back() == L'/'))
                d.pop_back();
            return d;
        }();
        return dir;
    }

    std::string VrFilePath(const char* leaf)
    {
        std::string base;
        const std::wstring& d = TestDir();
        if (!d.empty())
        {
            const int n = WideCharToMultiByte(CP_ACP, 0, d.c_str(), -1, nullptr, 0, nullptr, nullptr);
            if (n > 1)
            {
                base.resize(static_cast<size_t>(n - 1));
                WideCharToMultiByte(CP_ACP, 0, d.c_str(), -1, &base[0], n - 1, nullptr, nullptr);
                base += "\\";
            }
        }
        return base + "VR\\" + leaf;
    }

    // <prefix>{Base,Mid,Tip}{Bend,Side,Twist}: one finger joint's turn (degrees). False for another key.
    static bool ParseFingerRot(const char* key, const char* prefix, const char* val, float (&rot)[3][3])
    {
        static const char* kJ[3] = { "Base", "Mid", "Tip" };
        static const char* kA[3] = { "Bend", "Side", "Twist" };
        for (int j = 0; j < 3; ++j)
            for (int a = 0; a < 3; ++a)
            {
                char name[48];
                snprintf(name, sizeof(name), "%s%s%s", prefix, kJ[j], kA[a]);
                if (std::strcmp(key, name) != 0)
                    continue;
                const float v = static_cast<float>(atof(val));
                if (v >= -90.f && v <= 90.f)
                    rot[j][a] = v;
                return true;
            }
        return false;
    }

    void TrimString(std::string& s)
    {
        auto space = [](unsigned char ch) { return std::isspace(ch) != 0; };
        s.erase(s.begin(), std::find_if_not(s.begin(), s.end(), space));
        s.erase(std::find_if_not(s.rbegin(), s.rend(), space).base(), s.end());
    }

    std::unordered_map<std::string, std::string> ReadVrConfigValues()
    {
        std::unordered_map<std::string, std::string> values;

        auto parsePath = [&](const char* path)
            {
                std::ifstream stream(path);
                if (!stream)
                    return;

                std::string line;
                while (std::getline(stream, line))
                {
                    size_t cut = std::string::npos;
                    const size_t p1 = line.find("//");
                    const size_t p2 = line.find('#');
                    const size_t p3 = line.find(';');
                    if (p1 != std::string::npos) cut = p1;
                    if (p2 != std::string::npos) cut = (cut == std::string::npos) ? p2 : std::min(cut, p2);
                    if (p3 != std::string::npos) cut = (cut == std::string::npos) ? p3 : std::min(cut, p3);
                    if (cut != std::string::npos)
                        line.erase(cut);

                    TrimString(line);
                    if (line.empty())
                        continue;

                    const size_t eq = line.find('=');
                    if (eq == std::string::npos)
                        continue;

                    std::string key = line.substr(0, eq);
                    std::string value = line.substr(eq + 1);
                    TrimString(key);
                    TrimString(value);
                    if (key.size() >= 3 &&
                        static_cast<unsigned char>(key[0]) == 0xEF &&
                        static_cast<unsigned char>(key[1]) == 0xBB &&
                        static_cast<unsigned char>(key[2]) == 0xBF)
                    {
                        key.erase(0, 3);
                        TrimString(key);
                    }

                    if (!key.empty())
                        values[key] = value;
                }
            };

        parsePath(VrFilePath("config.txt").c_str());
        parsePath(VrFilePath("config2.txt").c_str());
        return values;
    }

    uint32_t g_RecommendedEyeWidth = 0;
    uint32_t g_RecommendedEyeHeight = 0;
    uint32_t g_FramebufferWidth = 0;
    uint32_t g_FramebufferHeight = 0;
    float g_RenderScale = 1.f;
    float g_TurnSpeed = 0.25f;
    bool g_SnapTurning = false;
    bool g_StopBrake = false;
    float g_WalkDirection = 0.f;
    float g_SnapTurnAngle = 45.f;
    float g_ViewmodelPosOffsetX = 0.f;
    float g_ViewmodelPosOffsetY = 0.f;
    float g_ViewmodelPosOffsetZ = 0.f;
    float g_ViewmodelPosOffsetXTouch = 5.5f;
    float g_ViewmodelAngOffsetX = 0.f;
    float g_ViewmodelAngOffsetY = 0.f;
    float g_ViewmodelAngOffsetZ = 0.f;
    float g_ControllerPitchTilt = -35.f;
    float g_ControllerPitchTiltTouch = 0.f;
    float g_ControllerPitchTiltIndex = 0.f;
    float g_ControllerPitchTiltVive = -45.f;
    float g_GunPitchOffset = 0.f;
    float g_AimPitchOffset = 0.f;
    bool g_DisableRecoilAim = true;
    float g_IPDScale = 1.f;
    float g_HeightOffsetCm = 0.f;
    bool g_AutoMatQueueMode = false;
    bool g_MulticoreMode = true;
    uint32_t g_Msaa = 0; // eye MSAA 0/2/4 (private eye targets only; FXAA stays on next to it)
    bool g_MsaaPostSwitch = true;
    bool g_PostCopySwap = true;
    bool g_ShadowsOncePerFrame = true;
    bool g_SunShadowsOncePerFrame = false;
    bool g_DeviceLockBias = false;
    bool g_DepthRt32 = true;
    int g_StereoPairSeq = 0;
    bool g_ShadowsOnceTestSkipAll = false;
    float g_CpuSampleSeconds = 0.f;
    float g_PostCopySwapAlpha = 1.f;
    volatile unsigned long g_PostSwapArmThread = 0;
    volatile unsigned long g_FullOverwriteArmThread = 0;
    bool g_SunShadowAlign = true;
    bool g_MsaaParticles1x = true;   // no-op while Msaa is 0
    float g_MsaaF = 0.f;
    bool g_AlphaToCoverage = true;   // no-op while Msaa is 0
    float g_LodBias = 0.f;
    float g_RefractCopiesPerEye = 18.0f;
    bool g_RefractOncePerEye = true;   // also on at 0x: no visible cost there, big saving with MSAA
    bool g_MsaaAllowed = true;
    bool g_Haptics = true;
    bool g_HideCrosshair = true;
    bool g_MatchHmdHz = false;
    bool g_DisableViewBob = true;
    bool g_LeftHanded = false;
    bool g_AutoRecenterOnResume = true;
    bool g_HideLocalPlayerModel = true;
    bool g_HideViewmodelArms = true;
    bool g_VrHandsGlovesEnabled = true;
    float g_HevrSuitModel = 0.f;       // 0 = Gordon's suit, 1 = the multiplayer one
    bool g_HevrBank = true;            // legs from the game's own player animations; off = the solver's own steps
    bool g_HevrBodyTracking = true;    // only with g_HevrNativeBody; off = the body hangs on the hull, which roomscale walks about
    bool g_HevrStretch = false;
    bool g_HevrTiptoe = false;
    bool g_HevrNeutral = false;
    bool g_HevrStains = false;
    bool g_HevrGibs = false, g_HevrGibDiagnostics = false;
    bool g_HevrNativeBody = false;
    bool g_HevrGameBody = true;        // the game draws the body, with the materials and light it gives the hands; off = the mod's shader
    bool g_HevrAdaptiveReach = false, g_HevrShowChestInAir = false, g_HevrRefineBend = false;
    bool g_HevrLegacyWalking = true, g_HevrLegacyCrouch = true;
    bool g_HevrRequireEngineWalking = false;
    bool g_HevrShowArms=true, g_HevrLadderClearance=true, g_HevrChestClearance=true;
    float g_HevrBodyBackset=5.5f, g_HevrBodySide=0.f, g_HevrBodyHeight=0.f;
    bool g_VrHandsRightEnabled = false;
    float g_VrHandsModelScale = 0.85f;
    bool g_VrHandsDebugBoxes = false;
    bool g_HandHud = true;
    bool g_VrWristHud = true;   // default since 2026-12-29 (user)
    float g_VrWristHudLook = 0.f;
    bool g_VrWristHudLevel = true;
    bool g_VrWristHudArcsLevel = false;
    bool g_DamageFlash = true;
    float g_DamageFlashStrength = 0.6f;
    float g_HandHudSize = 2.5f;
    float g_HandHudUp = 2.5f;
    float g_HandHudForward = -0.55f;
    float g_HandHudSide = 0.3f;
    float g_HandHudTilt = -18.f;
    float g_HandHudRoll = 14.f;
    float g_AimMarker = 1.f;   // guns without sights, Simulation preset (user 2026-12-08; Casual 2026-12-05 was red dot)
    float g_HudLeadingZeros = 0.f;
    float g_AmmoHudLayout = 0.f;
    float g_AmmoHudScale = 1.f;
    float g_GunAutoPose = 1.f;
    float g_VrCrosshairScale = 0.6f;
    bool g_VrCrosshairDot = true;
    bool g_VrAimDotWorld = true;   // default since 2026-12-23 (user), as the beam below; glow = the user's headset tuning
    float g_VrAimDotWorldGlow = 1.4f;
    float g_VrAimDotWorldGlowSize = 0.15f;
    float g_VrAimDotWorldContrast = 1.f;
    bool g_VrAimDotWorldSolid = true;
    float g_VrLaserWidth = 0.06f;
    bool g_VrBeamWorld = true;
    float g_VrLaserUnderWater = 1.f;   // this and the beam below: the user's headset tuning (2026-12-24)
    bool g_VrLaserFog = true;
    float g_VrBeamWorldCore = 0.05f;
    float g_VrBeamWorldGlow = 0.f;
    float g_VrBeamWorldGlowSize = 10.f;
    float g_VrBeamWorldHaze = 0.9f;
    float g_VrBeamWorldHazeCm = 75.f;
    float g_VrBeamWorldDust = 0.15f;
    float g_VrBeamWorldDustSize = 0.3f;
    float g_VrBeamWorldDustLight = 0.4f;
    float g_VrBeamWorldDrift = 0.5f;
    float g_VrLaserStartForward = 0.f;
    bool g_AimDebug = false;
    bool g_AimHitLog = false;
    bool g_HandSyncLog = false;
    bool g_OffCenterTest = false;
    bool g_OffCenterEyes = true;
    bool g_FakeRuntime = false;
    bool g_MirrorBothEyes = false;
    bool g_DesktopEyeRight = true;
    // Fixes: on by default, a config key can turn each off.
    bool g_VrShotOriginFix = true;
    bool g_VrShootFromMuzzle = true;
    bool g_TwoHandHoldWhileGrip = true;
    bool g_TwoHandGripToggle = false;
    bool g_FingerTouch = true;        // user 2026-12-26
    bool g_WeaponCollision = true;    // player row (beta), on by default (user 2026-12-08)
    std::atomic<float> g_MoveCmd[2]{};
    float g_PickupMode = 0.f;         // player row and setup page: 0 by hand (default, user 2026-12-29), 1 walk over, 2 both
    bool g_PickupGlow = true;         // developer row: health, ammo and guns light up too (only with g_PickupCarryGlow)
    bool g_PickupCarryGlow = true;    // player row, on (user 2026-12-29)
    bool g_OffhandGunCollision = false;
    float g_TwoHandGripScale = 1.f;
    // On by default since the 2026-11-26 defaults review (user: immersive VR play).
    bool g_VrPistolSemiAuto = true;
    float g_VrGlockFastPulls = 0.f;  // 0 = Quick shot, 1 = alt-fire (plan bmvr-gun-feel, 2026-12-14)
    static bool g_GlockFastPullsSeen = false;
    float g_FlashlightFrom = 0.f;
    float g_LastShotHaptic = 1.f;
    float g_DryFireHaptic = 2.f;
    bool g_LowHealthHaptic = true;
    float g_ScreenShakeHaptics = 0.2f;   // subtle (user 2027-01-02); to be judged in the headset
    float g_HeartbeatStrength = 0.05f;   // the user's pick in the headset (2026-12-28); 0.40 drowned everything else
    float g_LastShotHapticStrength = 1.f;
    float g_DryFireHapticStrength = 0.8f;
    static bool g_FlashlightFromSeen = false;
    bool g_FlashlightOnSquare = false;
    float g_PauseMenuAlphaPasses = 3.f;
    bool g_PauseMenuColourFromFrame = true;
    unsigned long g_DebugCaptureAt = 0;
    unsigned long g_FogDumpAt = 0;
    int g_FogDumpOverride = 0;
    unsigned long g_ScreenshotAt = 0;
    unsigned long g_SteamScreenshotAt = 0;
    float g_DebugBlankEye = 0.f;
    bool g_DebugGripZones = false;
    bool g_DebugCollisionShapes = false;
    float g_GunRaisePerSec = 4.f;    // was 1.5 (user 2026-12-06: raise quicker)
    float g_GunLowerDropCm = 20.f;   // was 10 (user 2026-12-06: both hands down)
    float g_GunLowerDownDeg = 60.f;  // was aimed at the feet (~90)
    float g_GunLowerInDeg = 45.f;
    // On by default since 2026-12-07 with the user's headset values (aims + share 0.4):
    // "at least somewhat better" than the old two-hand aim, so it ships in the next release.
    // TODO: rework the tau/gluon two-hand aim itself.
    bool g_XenHandleGunHandAims = true;
    // With it on: how much of the support hand's swing turns the gun (0 = none, the gun hand
    // alone aims; 1 = all of it, = off). User 2026-12-07: 0.4 (was 0.5).
    float g_XenHandleSupportShare = 0.4f;
    // Rigid handle (user 2026-12-19, A/B, default off): both controllers' rotations held when
    // taking hold; the gun turns by a blend of the two (support share = support hand's weight).
    bool g_XenHandleRigid = false;
    float g_CollisionScale = 1.f;
    float g_HapticTestHand = 0.f;
    float g_HapticTestFreq = 160.f;
    float g_HapticTestAmp = 0.5f;
    float g_HapticTestMs = 45.f;
    float g_HapticScale[4] = { 1.f, 1.f, 1.f, 1.f };
    bool g_CrowbarRing = true;      // A/B (user 2026-12-15): ringing ticks after a crowbar hit
    float g_CrowbarHitHz = 55.f;    // crowbar hit frequency (user's headset tuning 2026-12-15; was 45)
    float g_DebugHideXog = 0.f;
    bool g_FlareLog = false;
    bool g_FreezeHead = false;
    float g_FrameCapMode = 1.f;
    bool g_VrHandThrow = true;
    float g_ThrowScale = 5.5f;
    float g_SnarkThrowScale = 0.7f;
    bool g_VrSkipScreenEffects = true;
    float g_EnvmapScaleWorld = 0.4f;
    float g_EnvmapScaleModels = 0.8f;
    float g_HandMetalReflect = 0.6f;
    bool g_StereoEnginePost = true;
    uint32_t g_MaxEyeSize = 4096;
    float g_ReflectionRtScale = 0.5f;
    float g_RefractCopyRtScale = -1.f;
    int g_ReflectionRtW = 0;
    int g_RefractCopyRtW = 0;
    int g_RefractCopyRtH = 0;
    bool g_GpuPassTiming = false;
    bool g_GpuPassDetail = false;
    float g_Foveated = 2.f;   // eye-tracked; lens centre (= fixed) without eye tracking
    bool g_FoveatedAtStart = false;
    float g_FoveatedInner = 0.25f;
    float g_FoveatedMid = 0.65f;
    float g_FoveatedOuter = 0.8f;
    float g_FoveatedRingScale = 1.f;
    float g_FoveatedSoftEdge = 0.f;
    float g_FoveatedGazeStep = 0.02f;
    bool g_PerfLog = false;
    int g_ReflectionRtH = 0;
    int g_PassTraceFrames = 0;
    bool g_SprintAimedPose = true;
    float g_QuickDrawSec = 0.12f;
    bool g_SkipDrawAnim = true;
    float g_AutoSwitchPickup = 1.f;
    bool g_AutoSwitchEmpty = false;
    bool g_DeltaSeqIdle = true;
    bool g_ScopeClipIdle = true;
    bool g_NoLowerAtFriendly = true;
    bool g_CrowbarHitDrawnBar = true;
    bool g_ThrowStroke = false;
    bool g_SnarkIdleAlive = true;
    bool g_MuteFidgetSounds = true;
    // Optional features: off unless enabled in VR/config.txt.
    static bool g_ShoulderGestures = true;   // old switches, read only for the migration
    static bool g_HipGestures = true;
    static bool g_OldGestureKeysSeen = false;
    static bool g_VrHolsterDynamic = false;    // old switch, read only for the migration
    static bool g_OldHolsterDynamicSeen = false;
    static bool g_OldReloadHintsSeen = false;  // VrReloadHints, renamed VrUsageHints 2026-11-26
    static bool s_walkDirSeen = false;        // WalkDir in config.txt
    static bool s_oldWalkDirection = false;   // WalkDirection (old numbering, 2026-12-15) in config.txt
    static int g_OldLeftHandedControls = -1;   // LeftHandedControls (retired 2026-12-01): -1 absent, 0 / 1
    // Defaults: left shoulder and left hip ammo (user 2026-12-29; the shoulder was quick save), forehead flashlight;
    // right shoulder crowbar, right hip pistol; left shoulder and above the left
    // hip Dynamic (user 2026-12-23), the hip starting with the MP5 it was fixed to.
    float g_GestureLeft[kGestureZoneCount] = { 2.f, -1.f, 2.f, -1.f, 1.f };
    float g_GestureRight[kGestureWeaponZoneCount] = { kGestureDynamic, 0.f, kGestureDynamic, 1.f };
    float g_GestureDyn[kGestureWeaponZoneCount] = { -1.f, -1.f, 3.f, -1.f };
    float g_GestureHipUpCm[2] = { 0.f, 0.f };
    float g_GestureZoneCm[kGestureZoneCount][3] = {};
    namespace
    {
        // Old keys kept: GestureLeftShoulder, GestureWeaponShoulder (right shoulder).
        const char* const kGestureLeftKeys[kGestureZoneCount] = { "GestureLeftShoulder",
            "GestureLeftHandShoulderRight", "GestureLeftHandHipLeft", "GestureLeftHandHipRight", "GestureLeftHandHead" };
        const char* const kGestureRightKeys[kGestureWeaponZoneCount] = { "GestureWeaponShoulderLeft",
            "GestureWeaponShoulder", "GestureWeaponHipLeft", "GestureWeaponHipRight" };
        const char* const kGestureDynKeys[kGestureWeaponZoneCount] = { "GestureDynShoulderLeft",
            "GestureDynShoulderRight", "GestureDynHipLeft", "GestureDynHipRight" };
        const char* const kGestureZoneNames[kGestureZoneCount] = { "left shoulder", "right shoulder", "left hip",
            "right hip", "forehead" };
        const char* const kGestureActionNames[kGestureActionMax + 1] = { "quick save", "flashlight", "ammo",
            "quick load", "screenshot", "recenter",
            "mark log", "mark yes", "mark no", "save last frames" };
    }
    const char* GestureLeftKey(int zone) { return zone >= 0 && zone < kGestureZoneCount ? kGestureLeftKeys[zone] : ""; }
    const char* GestureRightKey(int zone) { return zone >= 0 && zone < kGestureWeaponZoneCount ? kGestureRightKeys[zone] : ""; }
    const char* GestureDynKey(int zone) { return zone >= 0 && zone < kGestureWeaponZoneCount ? kGestureDynKeys[zone] : ""; }
    const char* GestureZoneName(int zone) { return zone >= 0 && zone < kGestureZoneCount ? kGestureZoneNames[zone] : ""; }
    bool GestureHasAction(int action)
    {
        for (float a : g_GestureLeft)
            if (static_cast<int>(std::lround(a)) == action)
                return true;
        return false;
    }
    const char* GestureActionName(int action)
    {
        return action >= 0 && action <= kGestureActionMax ? kGestureActionNames[action] : "off";
    }
    int GestureWeaponAt(int zone)
    {
        if (zone < 0 || zone >= kGestureWeaponZoneCount)
            return -1;
        int w = static_cast<int>(std::lround(g_GestureRight[zone]));
        if (w == kGestureDynamic)
            w = static_cast<int>(std::lround(g_GestureDyn[zone]));
        return w >= 0 && w < kGestureWeaponCount ? w : -1;
    }
    // Grab-zone slot keys; out-of-range values keep the default. False = not one.
    static bool ReadGestureKey(const char* n, const char* val)
    {
        if (std::strncmp(n, "Gesture", 7) != 0)
            return false;
        if (std::strcmp(n, "GestureHipLeftUpCm") == 0 || std::strcmp(n, "GestureHipRightUpCm") == 0)
        {
            const float cm = static_cast<float>(atof(val));
            if (cm >= -30.f && cm <= 20.f)
                g_GestureHipUpCm[n[10] == 'L' ? 0 : 1] = cm;
            return true;
        }
        // GestureZone<n>Fwd / Out / Up (dragged on the GESTURES tab).
        if (std::strncmp(n, "GestureZone", 11) == 0 && n[11] >= '0' && n[11] < '0' + kGestureZoneCount)
        {
            const char* axis = n + 12;
            const int k = std::strcmp(axis, "Fwd") == 0 ? 0 : std::strcmp(axis, "Out") == 0 ? 1
                : std::strcmp(axis, "Up") == 0 ? 2 : -1;
            const float cm = static_cast<float>(atof(val));
            if (k >= 0 && cm >= -40.f && cm <= 40.f)
                g_GestureZoneCm[n[11] - '0'][k] = cm;
            return k >= 0;
        }
        const int v = atoi(val);
        auto set = [&](float& f, int hi) {
            if (v >= -1 && v <= hi)
                f = static_cast<float>(v);
            return true;
        };
        for (int z = 0; z < kGestureZoneCount; ++z)
            if (std::strcmp(n, kGestureLeftKeys[z]) == 0)
                return set(g_GestureLeft[z], kGestureActionMax);
        for (int z = 0; z < kGestureWeaponZoneCount; ++z)
        {
            if (std::strcmp(n, kGestureRightKeys[z]) == 0)
                return set(g_GestureRight[z], kGestureDynamic);
            if (std::strcmp(n, kGestureDynKeys[z]) == 0)
                return set(g_GestureDyn[z], kGestureWeaponCount - 1);
        }
        return false;
    }
    bool g_GestureBodyFrame = true;
    bool g_DynamicHolsterLongSwap = true;   // A/B (user 2026-12-18), default on
    float g_DynamicHolsterSwapSec = 0.8f;
    bool g_MenuRoomFront = false;
    float g_BodyYawDeadzoneDeg = 35.f;
    float g_BodyYawHardLimitDeg = 80.f;
    float g_BodyYawCatchUpSec = 0.8f;
    float g_BodyYawCatchUpDegPerSec = 120.f;
    namespace
    {
        struct GestureWeapon { const char* name; const char* parts[4]; };
        const GestureWeapon kGestureWeapons[kGestureWeaponCount] =
        {
            { "crowbar", { "crowbar", "wrench", nullptr } },
            { "pistol", { "glock", nullptr } },
            { ".357", { "357", "python", nullptr } },
            { "mp5", { "mp5", nullptr } },
            { "shotgun", { "shotgun", nullptr } },
            { "crossbow", { "crossbow", nullptr } },
            { "rpg", { "rpg", nullptr } },
            { "tau", { "tau", "gauss", nullptr } },
            { "gluon", { "gluon", "egon", nullptr } },
            { "hivehand", { "hivehand", "hgun", nullptr } },
            { "grenade", { "frag", "grenade", nullptr } },
        };
    }
    const char* GestureWeaponName(int index)
    {
        return (index >= 0 && index < kGestureWeaponCount) ? kGestureWeapons[index].name : "crowbar";
    }
    const char* const* GestureWeaponParts(int index)
    {
        return kGestureWeapons[(index >= 0 && index < kGestureWeaponCount) ? index : 0].parts;
    }
    bool g_SettingsTriangleHold = true;
    bool g_WeaponMenuOldLook = false;     // developer A/B row (user 2026-12-13): the pre-02917b9 textured hexes
    bool g_WeaponMenuSettingsGear = false; // off by default (user 2026-11-27); shown anyway when no button opens the panel
    bool g_WeaponMenuTilt = true;
    bool g_WeaponMenuTapeFx = false;   // player row, off (user 2026-12-13)
    bool g_CrouchStickHold = true;
    float g_StickJumpCrouchThreshold = 0.8f;
    float g_StickJumpCrouchAngle = 30.f;
    bool g_TurnBlocksJumpCrouch = false; // user 2026-11-20: on was near unplayable (next release)
    float g_ButtonHoldMs = 500.f;
    bool g_ButtonMapping = true;
    bool g_ControlsPicture = true;
    bool g_SprintToggle = true;
    bool g_VrSettingsPause = true;
    bool g_VrWelcomeSeen = false;
    std::string g_SetupSeen;
    bool g_HideHandsWithoutSuit = true;
    bool g_ScopeUsesHmdAim = true;
    float g_ScopeZoomFovScale = 0.28f;
    bool g_ScopeKeepsAimOffset = true;
    bool g_ScopeFollowsGun = true;
    // User's tuned crossbow scope values, 2026-12-17.
    float g_ScopeGunSmoothSec = 0.02f;
    // User's tuned crossbow motion smoothing, 2026-12-20: while scoped, strength 0.3.
    float g_ScopeMotionSmoothing = 1.f;
    float g_ScopeMotionSmoothingStrength = 0.3f;
    float g_VirtualStock = 0.f;
    bool g_VirtualStockXen = false;
    bool g_ScopeRaiseToZoom = true;
    // 24 cm (user 2026-12-02: 30 cm zoomed on just holding the crossbow).
    float g_ScopeRaiseMeters = 0.24f;
    int g_ScopeEye = 2;
    bool g_ScopeMonoZoom = true;
    float g_ScopePip = 1.f;
    float g_ScopePipFov = 4.f;
    float g_ScopePipEvery = 1.f;
    float g_ScopePipCoarse = 2.f;
    bool g_ScopePipMsaa = false;
    float g_ScopePipStartCm = 75.f;
    float g_ScopePipFadeCm = 25.f;
    bool g_ScopePipLens = true;
    float g_ScopePipEyebox = 0.f;
    bool g_ScopePipReticle = true;
    float g_ScopePipBulge = 0.2f;
    float g_ScopePipCrack = 0.25f;
    float g_LeftEyeCullPad = 0.f;
    bool g_MenuCursorHook = true;
    bool g_DebugDumps = false;
    bool g_RightEyeFirst = false;
    bool g_McFrameReset = true;
    bool g_PoseFlagsNoBlink = true;
    bool g_OcclusionTrackerPerEye = true;
    bool g_PixelVisPerEye = true;
    bool g_GlowCountDepthFix = true;
    // MulticoreMode: hands/laser of both eyes drawn from one per-frame snapshot (VR::HandDrawSnap).
    bool g_McHandSnapshot = true;
    bool g_HandFrameOwner = true;
    float g_HandTrace = 0.f;
    // Off since 2026-11-27 (SyncProbe headless, live settings): placed at the
    // pair, the drawn gun trailed the HUD/laser by ~0.7 frame of walking
    // (1.6 u at 2.3 u/frame); off + the per-frame snapshot kept gun, HUD,
    // laser and cuff cap on the same frame for hand steps and walking.
    float g_SyncProbeEyes = 0.f;
    float g_TestHint = 0.f;
    float g_TramTrace = 0.f;
    float g_HoldTrace = 0.f;
    bool g_SkyWaterPerEye = true;
    bool g_EyeUnderwaterWorld = true;
    bool g_WaterLineClipFix = true;
    float g_WaterReflectWorldAboveM = 90.f;
    bool g_DamReflectLargeOnly = true;
    float g_DamReflectMinM = 10.f;
    bool g_HiddenWaterNoReflection = true;
    float g_WaterBubblesMaxM = 90.f;
    bool g_HeadphoneMix = true;
    bool g_ScreenSpaceModelFix = true;
    bool g_GlassMirrorFix = true;
    bool g_WetBlood = false;
    bool g_HeldInWater = true;
    bool g_GlassRefractFromEye = true;
    bool g_DebugModelReset = false;
    bool g_WorldModelFix = true;
    volatile long g_ModelLeakSeen = 0;
    bool g_XenGlobalFogOff = false;   // on since the Auto noise fix (user 2026-11-27)
    float g_XenFogNoiseMode = 3.f;
    bool g_GodRayRadialMask = true;
    float g_GodRayBlurScale = 2.f;   // quarter: blur 0.80 -> 0.17 ms, same look (user headset 2026-11-27)
    float g_GodRayLog = 0.f;
    float g_GodRaySamples = 0.f;
    bool g_GodRayJitter = true;   // user 2026-11-28: layers tilt with head yaw
    // Split (user 2026-12-15 headset): the ray fade puts a glow over the view, so
    // it stays off (kept to compare); round suns and moons on (user 2026-12-22).
    bool g_GodRayDiscWorld = true;
    bool g_GodRayFadeWorld = false;
    float g_XenFogNoiseSize = 256.f;
    float g_XenFogWorldNear = 300.f;
    float g_XenFogWorldFar = 1200.f;
    bool g_FlareEyeAxis = true;
    bool g_FlareLevel = true;
    bool g_SpriteLevel = true;
    bool g_ParticleLevel = true;
    bool g_SpriteFace = true;
    float g_SpriteFaceFrom = 24.f;
    float g_GlowFaceMode = 1.f;
    float g_ScreenFlicker = 0.2f;
    bool g_ViewmodelFxCatchUp = true;
    bool g_LightCullEyeView = true;
    bool g_FlareSharedLayout = true;
    float g_FlareHazeScale = 0.f;
    float g_FlareHazeMinSize = 0.5f;
    float g_FlareGhostScale = 0.f;
    float g_FlareFadeAngle = 45.f;
    float g_FlareLightScale = 1.f;
    bool g_ViewProjNormalFix = true;
    bool g_EyeBloom = true;
    bool g_FxaaApply = true;
    float g_FxaaSubpixel = 0.25f;
    float g_FxaaEdgeThreshold = 0.166f;
    float g_FxaaEdgeThresholdMin = 0.0833f;
    float g_GlowHold = 0.f;
    float g_GlowSmooth = 0.15f;
    float g_GlowHideMs = 20.f;
    float g_GlowFadeMode = 1.f;
    bool g_LoadingCard = true;
    bool g_BlackLoadingScreen = true;
    bool g_LoadingText3D = true;
    float g_FreeCrowbar = 1.f;
    bool g_FreeCrowbarPull = true;
    bool g_FreeCrowbarStow = true;
    float g_FingerTracking = 1.f;
    bool g_FrameGunFitOn = true;
    float g_FramePistolPitch = -14.f;
    float g_LoadEndSteadyPairs = 8.f;
    bool g_TitleLevel = true;
    bool g_TitleGlow = true;
    float g_BootHudInset = 125.f;
    float g_BootHudScale = 1.3f;
    bool g_ParticlesLast = true;
    float g_GlowProxyScale = 1.0f;
    float g_VrRpgRingScale = 0.25f;
    float g_PoseHoldDeg = 0.f;
    float g_PoseHoldMm = 0.f;
    float g_GlowTraceSeconds = 0.f;
    bool g_FollowScriptedCamera = true;
    bool g_FollowRideYaw = true;
    float g_RideYawSmoothSec = 0.10f;
    bool g_OccluderViewPerEye = true;
    float g_ScopeZoomSmoothSec = 0.16f;
    float g_VrHandsPoseRotX = 0.f;
    float g_VrHandsPoseRotY = 180.f;
    float g_VrHandsPoseRotZ = 0.f;
    float g_VrHandsRollDeg = 90.f;
    bool g_PanelDevRows = false;
    bool g_GameVideoWarn = true;
    std::string g_PanelCollapsed;
    float g_VrHandsGunGripRight = 1.2f;
    float g_VrHandsGunGripUp = 0.f;
    float g_VrHandsGunGripForward = 0.f;
    bool g_VrGmanGesture = true;
    // User's headset tuning 2026-12-14 (G-Man gesture rows).
    float g_VrGmanFingerStraight = 0.95f;
    float g_VrGmanFingerRot[3][3] = { { 0.f, -8.f, 4.f }, { 6.f, 6.f, 0.f }, { -4.f, -2.f, 4.f } };   // base / middle / tip: bend, side, twist
    float g_VrGmanFoldCurl = 0.8f;
    float g_VrGmanThumbCurl = 0.65f;
    float g_VrGmanThumbSwingDeg = -6.f;
    bool g_VrGmanGestureForce = false;
    // ~one hand-length back along aim after yaw 180 (user: gloves sat ahead
    // of the controller). Flip the Z sign in VR/config.txt if this goes the
    // wrong way on a given headset.
    // Hands lower in view (controller local +Y = up). Separate from weapon.
    float g_VrHandsPoseOffX = 0.f;
    // Raised from hanging under the controller. +Y is up.
    float g_VrHandsPoseOffY = -0.008f;
    float g_VrHandsPoseOffZ = -0.10f;
    // Additive on top of VrHandsPoseOffsetMeters for Quest/Touch.
    float g_VrHandsTouchOffX = 0.f;
    float g_VrHandsTouchOffY = 0.f;
    float g_VrHandsTouchOffZ = 0.f;
    float g_VrHandsLeftPoseOffX = 0.f;
    float g_VrHandsLeftPoseOffY = 0.f;
    float g_VrHandsLeftPoseOffZ = 0.f;
    float g_VrHandsRightPoseOffX = 0.f;
    float g_VrHandsRightPoseOffY = 0.f;
    float g_VrHandsRightPoseOffZ = 0.f;
    // Additive local Rx,Ry,Rz (deg) for the right glove only while a gun is
    // held. L4D2VR local correction is R=Rz*Ry*Rx on basis [R|U|-F].
    // -90 still left the thumb up / palm on the slide. One more 90° clockwise
    // on the same axis: Rz = -180. Do not add Rx.
    float g_VrHandsRightGripRotX = 0.f;
    float g_VrHandsRightGripRotY = 0.f;
    float g_VrHandsRightGripRotZ = -180.f;
    // The off hand drawn by the game as the gun's own left hand (EngineOffHand).
    bool g_EngineOffHand = true;
    bool g_VrGunRightHand = true;
    bool g_VrStockHandPose = true;
    bool g_VrSupportHandLock = true;
    bool g_VrHandLightRaw = false;
    bool g_VrSatchelHands = true;
    bool g_VrGrenadeWristAlign = true;
    // Gun fists sit ~10 cm behind the controller origin, a little low ("fist vs controller" log).
    float g_VrSatchelFist[3] = { -10.f, 0.5f, -1.5f };
    bool g_HudHealthOnGun = true;
    bool g_VrSupportHandForce = false;
    // Side (key) pinch: thumb pad on the half-bent index (headless, bare
    // hands from the thumb side, 2026-11-18; 0.6/0.55 was a fist).
    float g_VrPinchThumb = 0.50f;
    float g_VrPinchIndex = 0.30f;
    bool g_VrPinchForce = false;
    bool g_PhysicalWeapons = true;   // out of beta, on by default (user 2026-11-26)
    bool g_VrMagReload = true;
    bool g_VrGrenadePin = true;
    bool g_VrUsageHints = true;
    bool g_VrClipHandPose = true;
    bool g_VrClipHandSnap = true;
    bool g_GripApproach = true;
    bool g_PistolAutoGrip = true;
    float g_DroppedMagAmmo = 0.f;    // player row (beta); opt-in, nobody loses rounds unasked (user 2026-12-29)
    bool g_VrReloadGuides = true;
    bool g_MotionSmoothing = false;
    float g_HeadsetSmoothing = 0.f;   // player opt-in: off keeps the pacing as it was (2026-12-28)
    float g_HelperReadWaitMs = 4.0f;  // developer A/B row (2026-12-14, phase drift; 1.5 too short in the headset, user; 4 default by the user 2026-12-15): helper waits <= this for a pair landing just after its read; 0 = off
    bool g_HelperWaitStopsEarly = true;   // developer row (2026-12-15): that wait ends before SteamVR's pick-up point
    // Developer row (2026-12-15): 0 off, 1 keep fast, 2 force blocked (never loaded).
    // Keep fast = default since 2026-12-16, headset OK (user 2026-12-20: smoother overall, not worse).
    float g_HelperPhaseMode = 1.f;
    bool g_HandoffThread = true;      // developer A/B row (user 2026-12-13, gun/HUD judder); off = poll-only handoff
    bool g_McDupSkip = true;          // 21b1748 behaviour; off = A/B against the old fallback
    bool g_ShotgunTwoShells = false;  // Simulation preset: one shell per push (user 2026-12-12; was on since 2026-11-30)
    bool g_ActionGrabAnyTime = true;  // Simulation preset (user 2026-12-08; Casual 2026-12-05 off)
    std::string g_WeaponPresetCustom;
    std::string g_HudPresetCustom;
    std::string g_GunFeelPresetCustom;
    std::string g_GunFeelSaved[3];
    unsigned g_GunFeelSavedGen = 1;
    bool g_ChamberPlusOne = true;    // Simulation preset (user 2026-12-08)
    bool g_MagCaptureEasy = false;   // Simulation preset: precise fit (user 2026-12-08)
    bool g_MagSlideIn = true;         // user 2026-12-01: push the magazine in
    bool g_CrossbowLeftHandle = true; // user 2026-12-02: handle by the off hand
    bool g_FastFireAfterReload = true;  // A/B (user 2026-12-10); user's tuned value 2026-12-11
    bool g_CrowbarFastRefire = true;    // A/B (user 2026-12-10); user's tuned value 2026-12-11
    bool g_CollisionSearchHands = false;
    float g_CollisionSearchMs = 1.f;
    bool g_ShotgunSlamFire = false;     // user 2026-12-10: new pull after the pump
    float g_GunWeight = 0.5f;           // A/B (user 2026-12-11), 0 = off; user's tuned value
    float g_GunWeightTwoHand = 2.5f;
    bool g_GunWeightCrisp = true;
    float g_GunWeightDroop = 6.f;        // user's tuned value 2026-12-11
    bool g_GunPivotGrip = true;
    bool g_GunWeightLift = true;
    bool g_GunWeightReleaseHold = true;    // user asked for it 2026-12-17, row to compare
    float g_GunWeightReleaseSec = 1.0f;    // user tuned in game (2026-12-18)
    float g_RecoilReturn = 0.9f;        // user's headset tuning 2026-12-15 (0.4 cost too much accuracy), 1 = old
    float g_RecoilClimb = 0.8f;          // Gun feel Standard (plan bmvr-gun-feel, 2026-12-14)
    float g_RecoilClimbTwoHand = 0.45f;
    float g_RecoilClimbShots = 8.f;
    float g_RecoilClimbWander = 0.3f;
    float g_MotionSmoothingStrength = 0.5f;
    float g_ReloadGuideStrength = 1.f;
    float g_VrNearZ = 4.f;
    int g_TestGunSwitch = 0;
    bool g_NearClipAdaptive = false;   // needs more work: it changes the scene too visibly (user 2027-01-02)
    float g_NearClipMin = 1.f;         // user tuned in the headset 2027-01-01
    float g_NearClipMax = 7.f;
    float g_NearClipStartCm = 10.f;   // tuned in the headset, user 2026-12-30
    float g_NearClipFullCm = 5.f;
    float g_NearClipMarginCm = 2.f;
    float g_NearClipHandCm = 7.f;
    float g_NearClipReleaseSec = 0.3f;
    float g_NearClipStep = 0.25f;
    float g_CaptionHeightDeg = 0.f;
    float g_CaptionScale = 1.f;
    bool g_VrRecoil = true;          // Simulation preset (user 2026-12-08)
    // 0 by hand, 1 both, 2 the game's way (user 2026-12-23: all by hand)
    float g_LaddersBy = 0.f, g_ValvesBy = 0.f, g_LeversBy = 0.f, g_DoorsBy = 0.f, g_ButtonsBy = 0.f;
    // Old on/off keys in config.txt (-1 absent): Physical*, and the "Use button / stick too" ones. Migrated once.
    static int s_oldBy[5] = { -1, -1, -1, -1, -1 }, s_oldAlso[3] = { -1, -1, -1 };
    float g_ValveHandTurnDeg = 240.f; // no single-hand spinning in the air, never blocks a natural turn (user 2026-12-15; 180 on 2026-12-14)
    // Pointing finger: the user's headset tuning (2026-12-11).
    float g_ButtonFingerStraight = 0.5f;
    float g_ButtonFingerRot[3][3] = { { 6.f, -10.f, 14.f }, { -4.f, -8.f, 14.f }, { -36.f, -14.f, 14.f } };   // base, middle, tip: bend, side, twist
    float g_ButtonThumbCurl = 0.75f;
    float g_ButtonPressDepthCm = 4.f;   // starting value, headset tuning pending (2026-12-18)
    // Flat hand for big push buttons (new 2026-12-13, starting values; headset tuning pending).
    float g_ButtonFlatStraight = 0.7f;   // user tuning 2026-12-14
    float g_ButtonFlatBendDeg = 6.f;
    float g_ButtonFlatSpreadDeg = -5.f;  // user tuning 2026-12-14
    float g_ButtonFlatThumbCurl = 0.15f;
    float g_ButtonFlatThumbSwingDeg = 0.f;
    float g_ButtonPalmFwdCm = 0.f, g_ButtonPalmSideCm = 0.f, g_ButtonPalmUpCm = 0.f;
    float g_ButtonPalmRadiusCm = 4.f;
    float g_ButtonSlamSpeedCmS = 55.f;   // into the button. 60 (peak, any way) needed too hard a slam (user 2026-12-25); 51 went off with hardly any force (2026-12-28; full hits are 240..306)
    // Smash breakable vent covers / grates with a flat hand or the held gun (new 2026-12-21, user: not as a weapon,
    // vents only). Player row, on. Damage 12 = the vent covers' prop_data health (one push breaks them).
    // One row with the windows below since 2026-12-28 (user); before that a switch for vents only (PhysicalVents).
    float g_SmashBy = 2.f;
    static int s_oldVents = -1;
    float g_VentSmashSpeedCmS = 150.f;   // starting value, headset tuning pending
    float g_VentSmashDamage = 12.f;
    // Windows and glass panes broken by a hard blow with the held gun or a bare hand (user 2026-12-28: "clear intent, so
    // sufficient speed"). Speeds are starting values, headset tuning pending.
    float g_SmashWindowGunCmS = 225.f, g_SmashWindowHandCmS = 250.f;
    // Swung or thrown props break windows, vents and fire-box glass (user 2026-12-24). Player row, on.
    bool g_PropSmash = true;
    float g_PropSmashCmS = 250.f, g_PropSmashThrowCmS = 500.f, g_PropSmashLightCmS = 900.f;   // starting values, headset tuning pending
    float g_DoorPushHand = 1.f, g_DoorPushGun = 1.f, g_DoorPushBody = 1.f;
    float g_DoorPushGapHu = 3.f, g_DoorBodyGapHu = 19.f;
    float g_DoorFriction = 1.8f, g_DoorDrag = 15.f, g_DoorMaxSpeed = 360.f;
    float g_DoorBarKick = 1.5f, g_DoorThrow = 1.5f, g_DoorHandSmash = 1.5f;
    bool g_TramHoldRider = true;        // stock bug, flat too (user 2026-12-22)
    bool g_TramEaseTurn = true;         // stock snap (user 2026-12-23: view jitter working the lever in a bend)
    bool g_PhysicalCart = true;         // developer row
    bool g_PhysicalTramLever = true;    // developer row, on for the headset check (new 2026-12-22)
    bool g_ThrowByWeight = true;       // A/B (user 2026-12-15: heavy props flew like cans)
    bool g_ThrowBreaksCrates = true;
    float g_CarryCrateEnergyScale = 1.f;   // A/B (user 2026-12-20: held crates break when smacked down, as in HL2VR)
    bool g_CrateRearmFirstImpact = true;
    float g_DroppedMagWalkCarry = 0.25f; // A/B (user 2026-12-20: an ejected magazine kept walking pace beside you)
    bool g_CarryFitHands = true;       // A/B: hand poses from the prop's shape
    float g_PropWeight = 1.f;
    bool g_HeavyPropsTwoHands = true;
    bool g_PropSecondHand = true;
    bool g_HeldPropSolid = true;
    bool g_PropEachHand = true;
    bool g_LetGoPassesHands = true;    // A/B (user 2026-12-20: a dropped flare floated in the hand)
    float g_ThrowCrateEnergyScale = 1.f;   // A/B: thrown crate physics damage scale until the first impact (map 0.1), 0 = map value   // A/B (user 2026-12-15: supply crates break when thrown, as in HL2VR)
    float g_XenLeverBumpCmS = 80.f;   // Xen stick levers: a bump this fast throws them (user 2026-12-23: a real bump, reaching to grip is none)
    bool g_XenLeverGrab = true;       // ... and the grip holds them too
    float g_XenLeverTipCm = 15.f;     // ... tipping over after this much hand travel (the full throw is 36+ cm)
    float g_XenLeverLength = 1.40f;   // Xen jump-platform lever handles drawn this much longer (user 2026-12-23: 1.2 was too small to reach)
    bool g_PhysicalCrouch = false;
    float g_PhysicalCrouchDropCm = 50.f; // user 2026-11-25 (was 35)
    bool g_Roomscale = true;             // beta, on by default (user 2026-11-27)
    float g_RoomscaleDeadzoneCm = 15.f;
    bool g_RoomscaleLean = true;         // lean over tables (user 2026-12-21), developer row
    float g_RoomscaleLeanCm = 90.f;      // developer row: how far the view may go past the body when leaning (60 until RoomscaleCloser used up to ~45 of it)
    bool g_RoomscaleCloser = true;       // stand closer to desks (user 2026-12-21), developer row
    float g_RoomscaleCloserGapCm = 12.f; // developer row: distance kept to the desk with a button / lever / valve ahead
    float g_RoomscaleCloserPlainGapCm = 25.f; // developer row: ... without one (user 2026-12-22, headset-tuned: 12 was too close at metal railings)
    float g_RoomscaleCloserUseM = 1.f;   // developer row: how near that control has to be; 0 = always the plain gap
    bool g_PropBodySlim = true;          // developer row, on (user 2026-12-24: one slim body, for doors swung by hand too)
    float g_PropBodyRadiusCm = 20.f;     // config.txt only (user 2026-12-22)
    bool g_RoomscaleKeepUp = true;       // Debug A/B, not saved (2026-12-06)
    int g_HevrTrace = 0;
    int g_RoomscaleTrace = 0;
    float g_VmTunePitch = 0.f, g_VmTuneYaw = 0.f, g_VmTuneRoll = 0.f, g_VmTuneSupportCm = 0.f;
    float g_VmTuneOx = 0.f, g_VmTuneOy = 0.f, g_VmTuneOz = 0.f;
    float g_VmTuneSeatCm = 6.f, g_VmTuneSeatDeg = 45.f;
    bool g_PhysicalLadderSmooth = true;
    bool g_LadderBodyFollowsArms = true;
    bool g_LadderCentreHead = true;
    float g_LadderGunHand = 1.f;
    bool g_LadderPullOver = false;   // developer row since 2026-12-20, off by default (user 2026-12-08: issues at several ladders)
    float g_LadderHandBack = 1.5f;   // user 2026-11-20 (was 3)
    bool g_LadderHandWrap = true;
    float g_LadderGripCurl = 0.7f;
    float g_LadderTuneOutCm = 0.f, g_LadderTuneUpCm = 0.f, g_LadderTuneCurl = 0.7f;
    float g_LeverTuneOutCm = 0.f, g_LeverTuneTowardCm = 2.5f, g_LeverTuneAlongCm = 0.f, g_LeverTuneRollDeg = 0.f, g_LeverTuneTiltDeg = 0.f,
        g_LeverTuneCurl = 0.7f, g_LeverTuneThumbCurl = 0.7f, g_LeverTuneThumbSwingDeg = 0.f,
        g_LeverTuneBarOutCm = 0.f, g_LeverTuneBarAcrossCm = 0.f, g_LeverTuneBarTiltDeg = 0.f, g_LeverTuneBarTurnDeg = 0.f;
    // User's headset tuning 2026-12-08 on bm_c1a1c (rim out 2.5 cm = 1 unit at
    // scale 1, where the bounds-based rim had that wheel before a98906a), all
    // of it in the hand's frame since 2026-12-17: it was +2.5 out from the hub
    // and -3 toward the knuckles, which only cancel to -0.5 with the back of
    // the hand away from the hub (upright wheels). On a wheel lying flat
    // (bm_c1a4c oxygen / fuel) "out" runs along the fingers: hand ~3.5 cm off.
    float g_ValveTuneRimOutCm = 0.f, g_ValveTuneTowardCm = 0.f, g_ValveTuneKnucklesCm = -0.5f, g_ValveTuneWristCm = -1.5f, g_ValveTuneRollDeg = 0.f,
        g_ValveTuneTiltDeg = 0.f, g_ValveTuneCurl = 0.2f, g_ValveTuneThumbCurl = 0.15f, g_ValveTuneThumbSwingDeg = 25.f;
    float g_AmmoHudForward = 0.f, g_AmmoHudSide = 0.f, g_AmmoHudUp = 0.f, g_AmmoHudTilt = 0.f, g_AmmoHudTurn = 0.f, g_AmmoHudRoll = 0.f, g_AmmoHudSize = 2.f;
    float g_AmmoHudHealthSide = 0.f;
    float g_AmmoHudHealthGap = 0.f;
    // User's headset tuning 2026-12-14 (centre-pivot rows, 5d2b2b3): satchel bag in the hand.
    float g_SatchelGripCurl = 0.f;
    float g_SatchelThumbCurl = 0.f, g_SatchelThumbSwing = 10.f;
    float g_SatchelBagDepth = 1.f;
    float g_SatchelBagTurn = kSatchelBagRows[0], g_SatchelBagInCm = kSatchelBagRows[3], g_SatchelBagUpCm = kSatchelBagRows[4];
    float g_SatchelBagRoll = kSatchelBagRows[1], g_SatchelBagSpin = kSatchelBagRows[2], g_SatchelBagSideCm = kSatchelBagRows[5];
    // Detonator hand trim on top of the palm match (SatchelRadioToRightHand),
    // controller frame, cm (user 2026-12-14: still ahead of the empty hand).
    float g_SatchelRadioFwdCm = 0.f, g_SatchelRadioSideCm = 0.f, g_SatchelRadioUpCm = 0.f;
    float g_GunHandCuff = 1.5f;
    bool g_TripmineFaceAim = true;
    bool g_PauseCaptureArm = false;
    bool g_DesktopMouseGuard = true;
    bool g_GunHandCuffCap = true;
    bool g_GunHandStump = true;
    bool g_ArmClip = true;
    float g_ArmClipCuff = 1.7f;   // Blue Shift: the buttoned cuff, up to the fold behind it (2026-12-22)
    float g_GunHandStumpWidth = 0.7f;   // user 2026-12-01 (high-res A/B 0.3 / 0.5 / 0.7 / 1.0)
    float g_GunHandStumpWidthHev = 0.3f; // HEV armour: wider shows its inner lining
    bool g_PumpStrokeAtController = true;
    float g_PauseSkipPaints = 0.f;
    float g_VrRecoilScale = 1.f;
    float g_VrRecoilTwoHand = 0.3f;
    float g_VrSpreadOneHand = 0.2f;  // long guns; Gun feel Standard (user's tuned value; 1 = game cone)
    float g_VrSpreadTwoHand = 0.f;
    float g_VrSpreadPistolOneHand = 0.f;  // glock / .357 (plan bmvr-gun-feel, 2026-12-14)
    float g_VrSpreadPistolTwoHand = 0.f;
    bool g_RpgRocketShown = true;
    float g_DebugVmSeq = -1.f;
    float g_DebugVmCycle = 0.f;
    bool g_DebugDumpHandPose = false;
    float g_VrMagHandForward = 0.f;
    float g_VrMagHandUp = 0.f;
    float g_VrShellOut = 0.3f;
    bool g_VrShellFlip = false;
    bool g_Vr357Flick = true;
    float g_Vr357FlickSpeed = 400.f;
    bool g_Vr357Tilt = true;
    float g_Vr357TiltPitch = 30.f;
    bool g_Vr357FireBeamHide = true;
    float g_VrBoltGrabRadius = 7.f;
    float g_VrHandsBlackMesaScale = 0.8f;
    bool g_IsBlueShift = false;
    bool g_IsAzureSheep = false;
    bool g_IsAzureSheepReborn = false;
    bool g_IsBmMilitary = false;
    uint32_t g_FullFrameActualWidth = 0;
    uint32_t g_FullFrameActualHeight = 0;
    uint32_t g_GbActualWidth = 0;
    uint32_t g_GbActualHeight = 0;
    bool g_ForceOpenVis = false;
    bool g_MaterialPredraw = false;
    bool g_StereoBlitGpuFlush = true;
    // Synchronous publish spins ~12 ms per pair on the material thread
    // waiting for the GPU, so CPU and GPU never overlap (2026-10-14 bm_c1a0a:
    // pairs=25-42/s). Deferred + wait-for-previous keeps one frame in flight.
    bool g_OpenXrDeferredPublish = true;
    float g_OpenXrSlotCoolingMs = 4.f;
    uint32_t g_OpenXrMaxPending = 1;
    // Match L4D2VR weapon tables (designed for VRScale 43.2) to BM 39.37:
    // 0.91 was the 39.37/43.2 ratio; user 2026-08-25: ~25% smaller than that
    // (0.91 x 0.75 = 0.68). Crowbar forced to 1.0 in DME. Hands slightly larger.
    float g_ViewmodelScale = 0.68f;
    float g_HudMaxFov = 60.f;
    float g_HudDisplayRatio = 0.82f;
    // Overlay quad in HMD space. 1.3 m × 1.3 m filled the FOV with a black
    // rectangle when VGUI never painted. Smaller / closer keeps HUD central.
    float g_HudDistance = 1.05f;
    float g_HudSize = 0.70f;
    float g_MenuPanelScale = 0.70f;
    float g_MenuBackgroundSize = 2.f;   // 2x (user 2026-12-08)
    float g_MenuBackdropOpacity = 0.f; // none: user 2026-12-27 (0.3 before)
    bool g_MenuInMap = true;            // on by default: user 2026-12-26
    float g_MenuForwardMeters = 1.4f;   // one distance for main menu, loading and pause (user 2026-12-28)
    float g_MenuWidthMeters = 1.6f;
    float g_MenuHeightOffsetMeters = -0.02f;
    float g_MenuCursorSmoothSec = 0.1f;   // 0.05 before: calmer for a shaky hand (user 2026-12-27)

    static HMODULE g_Module = nullptr;
    static std::mutex g_LogMutex;
    static bool g_TryHmdFramebuffer = true;
    static bool g_TryHmdNative = true;
    static bool g_TryNamedRT = true;
    static bool g_TryStereoRV = true;
    static bool g_TryMenuCompositor = true;
    static bool g_TryRelativeHmdLook = true;
    static bool g_TryMatQueue = true;
    static bool g_TryCtrlPose = true;
    static bool g_TryCtrlVm = true;
    static bool g_TryVrGloves = true;
    static bool g_TryHandOverlay = true;
    // Private eyes at OpenVR recommended * RenderScale. World RTs stay at
    // the HWND (gbmatch squash-blit). LITERAL FullFrame/G-buffer at rec
    // filled only the top HWND slice of the eyes (2026-08-26, user miss).
    static bool g_TryOffscreenHmd = true;
    // World RTs grown to the eye size: on by default since 2026-11-26 (every
    // release shipped WorldRenderAtEyeSize=true in config.txt, which no longer
    // ships). WorldRenderAtEyeSize=false returns to the window-sized world + eye
    // upscale. On also overrides the policy hmd_world skip. Leftover
    // bmvr_in_hmd_world.flag (install killing bms.exe) is deleted, not honored.
    static bool g_TryOffscreenWorldGrow = true;
    static bool g_WorldEyeSizeOptIn = true;
    static bool g_GameplayWorldRts = false;
    // `_rt_FullFrameFB*` is created at map-load *before* client LevelInit.
    // Waiting for that hook (2026-09-01) left FullFrame at 2560x1440 while
    // SetRenderTargetFrameBufferSizeOverrides(eye) made `_rt_gb*` 3168x3104.
    // That mismatch is flashlight-dead + ghost world. FullFrame now grows at
    // CreateNamedRT on the same load; the override stays HWND until FullFrame
    // actually matches the eyes. background* still blocks grow.
    static bool g_WorldRtGrowArmed = false;
    static bool g_EngineMapIsBackground = false;
    static char g_NotedEngineMap[96] = {};
    static bool g_TryHudOverlay = true;
    static bool g_TryVguiPaint = true;
    static bool g_TryGameUiActivate = true;
    static bool g_TryMeleeTrace = true;
    // Keep stereo CViewSetup/viewport at 2560 GB size so deferred flashlight
    // apply runs; HMD fov+aspect+IPD; squash-blit into 1584 eyes. Not an RT
    // resize (ff_hmdfit / ff_gbfit). Sticky fl_gbmatch. Default on; leftover
    // 16:9 is skipped via gb_leftskip so this is 2 renders, not 3.
    static bool g_TryFlashlightGbMatch = true;
    static bool g_TryGbLeftSkip = true;
    bool g_DesktopLeftoverRender = false;
    static bool g_TryDrawHud = true;
    static bool g_TryDme = true;
    static bool g_Inited = false;
    static bool g_WatchdogStarted = false;
    static char g_Stage[64] = "dll_attach";

    static std::wstring ModuleDir()
    {
        if (!TestDir().empty())
            return TestDir();
        wchar_t path[MAX_PATH]{};
        HMODULE mod = g_Module;
        if (!mod)
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&ModuleDir), &mod);
        if (!mod)
            return L".";
        GetModuleFileNameW(mod, path, MAX_PATH);
        std::wstring full(path);
        const size_t slash = full.find_last_of(L"\\/");
        if (slash == std::wstring::npos)
            return L".";
        return full.substr(0, slash);
    }

    static std::wstring ExeDir()
    {
        if (!TestDir().empty())
            return TestDir();
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring full(path);
        const size_t slash = full.find_last_of(L"\\/");
        if (slash == std::wstring::npos)
            return L".";
        return full.substr(0, slash);
    }

    std::wstring LogFilePath()
    {
        return ExeDir() + L"\\bmvr_log.txt";
    }

    static std::wstring SkipPath()
    {
        return ExeDir() + L"\\bmvr_skip.txt";
    }

    static std::vector<std::wstring> FlagDirs()
    {
        std::vector<std::wstring> dirs;
        const std::wstring exe = ExeDir();
        const std::wstring mod = ModuleDir();
        dirs.push_back(exe);
        if (_wcsicmp(exe.c_str(), mod.c_str()) != 0)
            dirs.push_back(mod);
        return dirs;
    }

    static bool FileExists(const std::wstring& path)
    {
        const DWORD a = GetFileAttributesW(path.c_str());
        return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
    }

    static void WriteUtf8File(const std::wstring& path, const char* text, bool append)
    {
        FILE* f = nullptr;
        _wfopen_s(&f, path.c_str(), append ? L"ab" : L"wb");
        if (!f)
            return;
        fputs(text, f);
        if (text[0] && text[strlen(text) - 1] != '\n')
            fputc('\n', f);
        fflush(f);
        fclose(f);
    }

    static void WriteAll(const wchar_t* fileName, const char* text, bool append)
    {
        for (const auto& dir : FlagDirs())
            WriteUtf8File(dir + L"\\" + fileName, text, append);
    }

    static bool ParseCfgBool(const char* val, bool fallback)
    {
        if (!val || !*val)
            return fallback;
        char buf[16];
        size_t n = 0;
        while (val[n] && n + 1 < sizeof(buf))
        {
            buf[n] = static_cast<char>(tolower(static_cast<unsigned char>(val[n])));
            ++n;
        }
        buf[n] = 0;
        if (std::strcmp(buf, "1") == 0 || std::strcmp(buf, "true") == 0
            || std::strcmp(buf, "yes") == 0 || std::strcmp(buf, "on") == 0)
            return true;
        if (std::strcmp(buf, "0") == 0 || std::strcmp(buf, "false") == 0
            || std::strcmp(buf, "no") == 0 || std::strcmp(buf, "off") == 0)
            return false;
        return fallback;
    }

    static std::string ReadConfigFileText(const std::wstring& path)
    {
        FILE* f = nullptr;
        _wfopen_s(&f, path.c_str(), L"rb");
        if (!f)
            return {};
        if (fseek(f, 0, SEEK_END) != 0)
        {
            fclose(f);
            return {};
        }
        const long sz = ftell(f);
        if (sz <= 0 || sz > 1024 * 1024)
        {
            fclose(f);
            return {};
        }
        if (fseek(f, 0, SEEK_SET) != 0)
        {
            fclose(f);
            return {};
        }
        std::string raw(static_cast<size_t>(sz), '\0');
        const size_t got = fread(&raw[0], 1, static_cast<size_t>(sz), f);
        fclose(f);
        if (got == 0)
            return {};
        raw.resize(got);

        auto utf16leToAscii = [](const char* data, size_t bytes) -> std::string {
            if (bytes < 2)
                return {};
            const size_t nchars = bytes / 2;
            const auto* w = reinterpret_cast<const wchar_t*>(data);
            const int needed = WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(nchars),
                nullptr, 0, nullptr, nullptr);
            if (needed <= 0)
                return {};
            std::string out(static_cast<size_t>(needed), '\0');
            WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(nchars),
                &out[0], needed, nullptr, nullptr);
            return out;
        };

        if (got >= 2 && static_cast<unsigned char>(raw[0]) == 0xFF
            && static_cast<unsigned char>(raw[1]) == 0xFE)
            return utf16leToAscii(raw.data() + 2, got - 2);
        if (got >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF
            && static_cast<unsigned char>(raw[1]) == 0xBB
            && static_cast<unsigned char>(raw[2]) == 0xBF)
            return raw.substr(3);

        int nulEven = 0;
        const size_t probe = got < 64 ? got : 64;
        for (size_t i = 1; i + 1 < probe; i += 2)
        {
            if (raw[i] == 0)
                ++nulEven;
        }
        if (nulEven >= 16)
            return utf16leToAscii(raw.data(), got);
        return raw;
    }

    // FlashlightOnSquare / SettingsTriangleHold / CrouchStickHold were in
    // config.txt (turned into Bind.* mappings once, see InitFromDisk).
    static bool g_LegacyBindKeysSeen = false;
    static bool s_pistolAutoSeen = false;

    const char* UserConfigHeaderMarker() { return "# Black Mesa VR: only the settings you changed"; }
    const char* UserConfigHeader()
    {
        return "# Black Mesa VR: only the settings you changed (the VR panel writes here too).\r\n"
               "# The settings only this file holds, explained: VR\\config.example.txt\r\n"
               "# Read once at launch: quit the game fully before you edit this file.\r\n";
    }

    // Releases up to 2026-11 shipped a full VR/config.txt: these lines (all at
    // the built-in default) plus about 170 comment lines. Since then the zip ships
    // VR/config.example.txt and config.txt holds only the player's own changes,
    // so better defaults reach them. Once (no header yet): drop the shipped
    // lines and comments, keep every other setting, back up the old file.
    static void MigrateShippedUserConfig(const std::wstring& path)
    {
        const std::string text = ReadConfigFileText(path);
        if (text.empty() || text.find(UserConfigHeaderMarker()) != std::string::npos)
            return;
        static const char* const kShipped[] = {
            "RenderScale=1.0", "MaxEyeSize=4096", "OpenXRHelperDownsample=", "ReflectionRtScale=0.5",
            "RefractCopyRtScale=0.5", "WorldRenderAtEyeSize=true", "DesktopEye=right",
            "ViewmodelPosOffsetX=0.0", "ViewmodelPosOffsetY=0.0", "ViewmodelPosOffsetZ=0.0",
            "ViewmodelAngOffsetX=0.0", "ViewmodelAngOffsetY=0.0", "ViewmodelAngOffsetZ=0.0",
            "ViewmodelScale=0.68", "ControllerPitchTilt=-35.0", "ControllerPitchTiltTouch=0",
            "ControllerPitchTiltIndex=0", "ControllerPitchTiltVive=-45.0", "ViewmodelPosOffsetXTouch=5.5",
            "HudDistance=1.05", "HudSize=0.70", "IPDScale=1.0", "HeightOffset=0", "OffCenterEyes=true",
            "Haptics=true", "HideCrosshair=true", "DisableViewBob=true", "LeftHanded=false",
            "ScopeZoomFovScale=0.28", "ScopeEye=right", "LightCullEyeView=true", "FlareEyeAxis=true",
            "FlareLevel=true", "FlareSharedLayout=true",
        };
        auto trim = [](std::string v) {
            const size_t a = v.find_first_not_of(" \t\r");
            if (a == std::string::npos)
                return std::string();
            const size_t b = v.find_last_not_of(" \t\r");
            return v.substr(a, b - a + 1);
        };
        std::string out = UserConfigHeader();
        int kept = 0, dropped = 0;
        size_t pos = 0;
        while (pos < text.size())
        {
            size_t eol = text.find('\n', pos);
            if (eol == std::string::npos)
                eol = text.size();
            const std::string line = trim(text.substr(pos, eol - pos));
            pos = eol + 1;
            if (line.empty() || line[0] == '#' || line[0] == ';' || line.compare(0, 2, "//") == 0)
                continue;
            const size_t eq = line.find('=');
            std::string norm = line;
            if (eq != std::string::npos)
            {
                std::string val = line.substr(eq + 1);
                const size_t cut = val.find('#');
                if (cut != std::string::npos)
                    val.erase(cut);
                norm = trim(line.substr(0, eq)) + "=" + trim(val);
            }
            bool shipped = false;
            for (const char* s : kShipped)
                shipped = shipped || norm == s;
            if (shipped)
            {
                ++dropped;
                continue;
            }
            out += line + "\r\n";
            ++kept;
        }
        const std::wstring bak = path + L".bak";
        if (!CopyFileW(path.c_str(), bak.c_str(), FALSE))
        {
            Log("VR config: old shipped config.txt not cleaned up (backup failed, error %lu)", GetLastError());
            return;
        }
        const std::wstring tmp = path + L".tmp";
        FILE* f = nullptr;
        _wfopen_s(&f, tmp.c_str(), L"wb");
        bool ok = f && fwrite(out.data(), 1, out.size(), f) == out.size();
        if (f)
            fclose(f);
        ok = ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (!ok)
            DeleteFileW(tmp.c_str());
        Log("VR config: shipped config.txt cleaned up, %d shipped default%s and the comments removed, %d own "
            "setting%s kept, old file in config.txt.bak: %s",
            dropped, dropped == 1 ? "" : "s", kept, kept == 1 ? "" : "s", ok ? "ok" : "FAILED");
    }

    // Leaf of the running game's folder, lower case ("bms", "bshift", ...): `Key.<leaf>=` lines in
    // config.txt apply only in that game (2026-11-30: RenderScale.bshift, Blue Shift GPU-bound at 1.2).
    static std::string GameFolderLeafLower()
    {
        std::wstring dir = GameDirPath();
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos)
            dir.erase(0, slash + 1);
        std::string leaf;
        for (wchar_t c : dir)
            leaf.push_back(c < 128 ? static_cast<char>(std::tolower(static_cast<int>(c))) : '?');
        return leaf;
    }

    static void ReadUserConfig(const std::wstring& path)
    {
        std::string text = ReadConfigFileText(path);
        const std::string gameLeaf = GameFolderLeafLower();
        bool renderScaleForGame = false;
        if (text.empty())
        {
            Log("VR config %ls: none, built-in defaults", path.c_str());
            return;
        }
        for (char& c : text)
        {
            if (c == '\r')
                c = '\n';
        }
        bool sawWorldEyeSize = false;
        // Old aim switches (-1 = not in the file), mapped onto AimMarker below.
        bool sawAimMarker = false;
        int oldCrosshair = -1, oldLaserBeam = -1;
        size_t cursor = 0;
        while (cursor < text.size())
        {
            size_t eol = text.find('\n', cursor);
            if (eol == std::string::npos)
                eol = text.size();
            char line[1024];   // VrPanelCollapsed lists heading names
            const size_t len = (eol - cursor) < (sizeof(line) - 1) ? (eol - cursor) : (sizeof(line) - 1);
            memcpy(line, text.data() + cursor, len);
            line[len] = 0;
            cursor = eol + 1;
            char* n = line;
            while (*n == ' ' || *n == '\t')
                ++n;
            if (*n == '#' || *n == '\r' || *n == '\n' || !*n)
                continue;
            char* eq = strchr(n, '=');
            if (!eq)
                continue;
            *eq = 0;
            char* val = eq + 1;
            for (char* p = n + strlen(n); p > n && (p[-1] == ' ' || p[-1] == '\t'); --p)
                p[-1] = 0;
            while (*val == ' ' || *val == '\t')
                ++val;
            for (char* p = val; *p; ++p)
            {
                if (*p == '\r' || *p == '\n' || *p == '#')
                {
                    *p = 0;
                    break;
                }
            }
            if (std::strcmp(n, "RenderScale") == 0 || std::strcmp(n, "VRRenderScale") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.5f && s <= 2.0f && !renderScaleForGame)
                    g_RenderScale = s;
            }
            else if (std::strncmp(n, "RenderScale.", 12) == 0)
            {
                // Per game (folder leaf, any case): wins over plain RenderScale in any line order.
                std::string leaf(n + 12);
                for (char& c : leaf)
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                const float s = static_cast<float>(atof(val));
                if (leaf == gameLeaf && s >= 0.5f && s <= 2.0f)
                {
                    g_RenderScale = s;
                    renderScaleForGame = true;
                    Log("VR config: RenderScale.%s=%.2f applies (this game's folder is '%s')", leaf.c_str(), s, gameLeaf.c_str());
                }
            }
            else if (std::strncmp(n, "Bind.", 5) == 0)
                SetBindFromConfig(n + 5, val);
            else if (std::strcmp(n, "ButtonMapping") == 0)
                g_ButtonMapping = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ControlsPicture") == 0)
                g_ControlsPicture = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ButtonHoldMs") == 0)
            {
                const float ms = static_cast<float>(atof(val));
                if (ms >= 200.f && ms <= 1500.f)
                    g_ButtonHoldMs = ms;
            }
            else if (std::strcmp(n, "TurnSpeed") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.01f && s <= 5.f)
                    g_TurnSpeed = s;
            }
            else if (std::strcmp(n, "SnapTurning") == 0)
                g_SnapTurning = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "StopBrake") == 0)
                g_StopBrake = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WalkDir") == 0)
            {
                const int v = atoi(val);
                if (v >= 0 && v <= 3)
                {
                    g_WalkDirection = static_cast<float>(v);
                    s_walkDirSeen = true;
                }
            }
            else if (std::strcmp(n, "WalkDirection") == 0)
            {
                // Old numbering (next-patch 2026-12-14, never released): 0 head, 1 body,
                // 2 turn only, 3 hand. WalkDir wins when both are there.
                static const int kOld[4] = { kWalkHead, kWalkBody, kWalkTurnOnly, kWalkHand };
                const int v = atoi(val);
                if (v >= 0 && v <= 3 && !s_walkDirSeen)
                    g_WalkDirection = static_cast<float>(kOld[v]);
                s_oldWalkDirection = true;
            }
            else if (std::strcmp(n, "SnapTurnAngle") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 10.f && s <= 180.f)
                    g_SnapTurnAngle = s;
            }
            else if (std::strcmp(n, "ViewmodelPosOffsetX") == 0)
                g_ViewmodelPosOffsetX = static_cast<float>(atof(val));
            else if (std::strcmp(n, "ViewmodelPosOffsetY") == 0)
                g_ViewmodelPosOffsetY = static_cast<float>(atof(val));
            else if (std::strcmp(n, "ViewmodelPosOffsetZ") == 0)
                g_ViewmodelPosOffsetZ = static_cast<float>(atof(val));
            else if (std::strcmp(n, "ViewmodelPosOffsetXTouch") == 0)
                g_ViewmodelPosOffsetXTouch = static_cast<float>(atof(val));
            else if (std::strcmp(n, "ViewmodelAngOffsetX") == 0)
                g_ViewmodelAngOffsetX = static_cast<float>(atof(val));
            else if (std::strcmp(n, "ViewmodelAngOffsetY") == 0)
                g_ViewmodelAngOffsetY = static_cast<float>(atof(val));
            else if (std::strcmp(n, "ViewmodelAngOffsetZ") == 0)
                g_ViewmodelAngOffsetZ = static_cast<float>(atof(val));
            else if (std::strcmp(n, "ControllerPitchTilt") == 0)
                g_ControllerPitchTilt = static_cast<float>(atof(val));
            else if (std::strcmp(n, "ControllerPitchTiltTouch") == 0)
                g_ControllerPitchTiltTouch = static_cast<float>(atof(val));
            else if (std::strcmp(n, "ControllerPitchTiltIndex") == 0)
                g_ControllerPitchTiltIndex = static_cast<float>(atof(val));
            else if (std::strcmp(n, "GunPitchOffset") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= -60.f && s <= 60.f)
                    g_GunPitchOffset = s;
            }
            else if (std::strcmp(n, "ControllerPitchTiltVive") == 0)
                g_ControllerPitchTiltVive = static_cast<float>(atof(val));
            else if (std::strcmp(n, "AimPitchOffset") == 0)
                g_AimPitchOffset = static_cast<float>(atof(val));
            else if (std::strcmp(n, "DisableRecoilAim") == 0)
                g_DisableRecoilAim = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "IPDScale") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.8f && s <= 1.2f)
                    g_IPDScale = s;
            }
            else if (std::strcmp(n, "HeightOffset") == 0)
                g_HeightOffsetCm = static_cast<float>(atof(val));
            else if (std::strcmp(n, "AutoMatQueueMode") == 0)
                g_AutoMatQueueMode = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MulticoreMode") == 0)
                g_MulticoreMode = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FlashlightShadowMatrixFix") == 0)
                g_BmvrFlashlightMatrixFix = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0) ? 1 : 0;
            else if (std::strcmp(n, "Msaa") == 0 || std::strcmp(n, "msaa") == 0)
            {
                g_Msaa = NormalizeMsaa(atoi(val));
                g_MsaaF = static_cast<float>(g_Msaa);
            }
            else if (std::strcmp(n, "Haptics") == 0)
                g_Haptics = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HideCrosshair") == 0)
                g_HideCrosshair = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MatchHmdHz") == 0)
                g_MatchHmdHz = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DisableViewBob") == 0)
                g_DisableViewBob = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LeftHanded") == 0)
                g_LeftHanded = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LeftHandedControls") == 0)
                g_OldLeftHandedControls = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0) ? 1 : 0;
            else if (std::strcmp(n, "RecenterResetsYaw") == 0)
                ;   // retired 2026-11-11: recenter never resets the turn direction
            else if (std::strcmp(n, "AutoRecenterOnResume") == 0)
                g_AutoRecenterOnResume = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HideLocalPlayerModel") == 0)
                g_HideLocalPlayerModel = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HideViewmodelArms") == 0)
                g_HideViewmodelArms = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrShowArms") == 0)
                g_HevrShowArms = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrLadderClearance") == 0)
                g_HevrLadderClearance = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrChestClearance") == 0)
                g_HevrChestClearance = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrAdaptiveReach") == 0)
                g_HevrAdaptiveReach = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrShowChestInAir") == 0)
                g_HevrShowChestInAir = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrSuitModel") == 0)
                g_HevrSuitModel = atof(val) >= 0.5 ? 1.f : 0.f;
            else if (std::strcmp(n, "HevrBodyTracking") == 0) g_HevrBodyTracking = !std::strcmp(val,"true") || !std::strcmp(val,"1");
            else if (std::strcmp(n, "HevrBank") == 0) g_HevrBank = !std::strcmp(val,"true") || !std::strcmp(val,"1");
            else if (std::strcmp(n, "HevrStretch") == 0) g_HevrStretch = !std::strcmp(val,"true") || !std::strcmp(val,"1");
            else if (std::strcmp(n, "HevrTiptoe") == 0) g_HevrTiptoe = !std::strcmp(val,"true") || !std::strcmp(val,"1");
            else if (std::strcmp(n, "HevrNeutral") == 0) g_HevrNeutral = !std::strcmp(val,"true") || !std::strcmp(val,"1");
            else if (std::strcmp(n, "HevrGibs") == 0) g_HevrGibs = !std::strcmp(val,"true") || !std::strcmp(val,"1");
            else if (std::strcmp(n, "HevrGibDiagnostics") == 0) g_HevrGibDiagnostics = !std::strcmp(val,"true") || !std::strcmp(val,"1");
            else if (std::strcmp(n, "HevrStains") == 0) g_HevrStains = !std::strcmp(val,"true") || !std::strcmp(val,"1");
            else if (std::strcmp(n, "HevrRefineBend") == 0)
                g_HevrRefineBend = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrRequireEngineWalking") == 0)
                g_HevrRequireEngineWalking = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrLegacyWalking") == 0)
                g_HevrLegacyWalking = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrLegacyCrouch") == 0)
                g_HevrLegacyCrouch = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrBodyBackset") == 0)
            {
                const float f=static_cast<float>(atof(val));
                if(f>=-12.f&&f<=24.f)g_HevrBodyBackset=f;
            }
            else if (std::strcmp(n, "HevrBodySide") == 0)
            {
                const float f=static_cast<float>(atof(val));
                if(f>=-12.f&&f<=12.f)g_HevrBodySide=f;
            }
            else if (std::strcmp(n, "HevrBodyHeight") == 0)
            {
                const float f=static_cast<float>(atof(val));
                if(f>=-12.f&&f<=12.f)g_HevrBodyHeight=f;
            }
            else if (std::strcmp(n, "HevrGameBody") == 0)
                g_HevrGameBody = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrNativeBody") == 0)
                g_HevrNativeBody = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrHandsGlovesEnabled") == 0)
                g_VrHandsGlovesEnabled = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrHandsRightEnabled") == 0)
                g_VrHandsRightEnabled = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrHandsModelScale") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.2f && s <= 2.f)
                    g_VrHandsModelScale = s;
            }
            else if (std::strcmp(n, "VrHandsDebugBoxes") == 0)
                g_VrHandsDebugBoxes = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrHandHud") == 0)
                g_HandHud = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrWristHud") == 0)
                g_VrWristHud = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrWristHudLevel") == 0)
                g_VrWristHudLevel = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrWristHudArcsLevel") == 0)
                g_VrWristHudArcsLevel = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrWristHudLook") == 0)
                g_VrWristHudLook = atoi(val) == 1 ? 1.f : 0.f;
            else if (std::strcmp(n, "DamageFlash") == 0)
                g_DamageFlash = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DamageFlashStrength") == 0)
                g_DamageFlashStrength = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "HandHudSize") == 0)
                g_HandHudSize = std::clamp(static_cast<float>(atof(val)), 1.f, 6.f);
            else if (std::strcmp(n, "HandHudUp") == 0)
                g_HandHudUp = std::clamp(static_cast<float>(atof(val)), -4.f, 8.f);
            else if (std::strcmp(n, "HandHudForward") == 0)
                g_HandHudForward = std::clamp(static_cast<float>(atof(val)), -8.f, 8.f);
            else if (std::strcmp(n, "HandHudSide") == 0)
                g_HandHudSide = std::clamp(static_cast<float>(atof(val)), -6.f, 6.f);
            else if (std::strcmp(n, "HandHudTilt") == 0)
                g_HandHudTilt = std::clamp(static_cast<float>(atof(val)), -90.f, 90.f);
            else if (std::strcmp(n, "HandHudRoll") == 0)
                g_HandHudRoll = std::clamp(static_cast<float>(atof(val)), -180.f, 180.f);
            else if (std::strcmp(n, "HudLeadingZeros") == 0)
                g_HudLeadingZeros = static_cast<float>(std::clamp(atoi(val), 0, 2));
            else if (std::strcmp(n, "AmmoHudLayout") == 0)
                g_AmmoHudLayout = static_cast<float>(std::clamp(atoi(val), 0, 1));
            else if (std::strcmp(n, "AmmoHudScale") == 0)
                g_AmmoHudScale = std::clamp(static_cast<float>(atof(val)), 0.5f, 2.f);
            else if (std::strcmp(n, "GunAutoPose") == 0)
                g_GunAutoPose = static_cast<float>(std::clamp(atoi(val), 0, 2));
            else if (std::strcmp(n, "MenuBackgroundSize") == 0)
                g_MenuBackgroundSize = static_cast<float>(std::clamp(atoi(val), 0, 3));
            else if (std::strcmp(n, "MenuInMap") == 0)
                g_MenuInMap = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MenuBackdropOpacity") == 0)
                g_MenuBackdropOpacity = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "AimMarker") == 0)
            {
                const int v = atoi(val);
                if (v >= 0 && v <= 3)
                {
                    g_AimMarker = static_cast<float>(v);
                    sawAimMarker = true;
                }
            }
            else if (std::strcmp(n, "VrCrosshair") == 0)
                oldCrosshair = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0) ? 1 : 0;
            else if (std::strcmp(n, "VrCrosshairScale") == 0)
                g_VrCrosshairScale = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrCrosshairDot") == 0)
                g_VrCrosshairDot = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrAimDotWorld") == 0)
                g_VrAimDotWorld = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrAimDotWorldGlow") == 0)
                g_VrAimDotWorldGlow = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrAimDotWorldSolid") == 0)
                g_VrAimDotWorldSolid = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrAimDotWorldContrast") == 0)
                g_VrAimDotWorldContrast = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrAimDotWorldGlowSize") == 0)
                g_VrAimDotWorldGlowSize = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrLaserBeam") == 0)
                oldLaserBeam = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0) ? 1 : 0;
            else if (std::strcmp(n, "VrLaserWidth") == 0)
                g_VrLaserWidth = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrBeamWorld") == 0)
                g_VrBeamWorld = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrLaserUnderWater") == 0)
                g_VrLaserUnderWater = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrLaserFog") == 0)
                g_VrLaserFog = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrBeamWorldCore") == 0)
                g_VrBeamWorldCore = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrBeamWorldGlow") == 0)
                g_VrBeamWorldGlow = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrBeamWorldGlowSize") == 0)
                g_VrBeamWorldGlowSize = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrBeamWorldHaze") == 0)
                g_VrBeamWorldHaze = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrBeamWorldHazeCm") == 0)
                g_VrBeamWorldHazeCm = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrBeamWorldDust") == 0)
                g_VrBeamWorldDust = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrBeamWorldDustLight") == 0)
                g_VrBeamWorldDustLight = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrBeamWorldDustSize") == 0)
                g_VrBeamWorldDustSize = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrBeamWorldDrift") == 0)
                g_VrBeamWorldDrift = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrLaserStartForward") == 0)
                g_VrLaserStartForward = static_cast<float>(atof(val));
            else if (std::strcmp(n, "AimDebug") == 0)
                g_AimDebug = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "AimHitLog") == 0)
                g_AimHitLog = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HandSyncLog") == 0)
                g_HandSyncLog = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrShotOriginFix") == 0)
                g_VrShotOriginFix = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "CrouchStickHold") == 0)
            {
                g_CrouchStickHold = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
                g_LegacyBindKeysSeen = true;
            }
            else if (std::strcmp(n, "StickJumpCrouchThreshold") == 0)
            {
                const float t = static_cast<float>(atof(val));
                if (t >= 0.3f && t <= 0.95f)
                    g_StickJumpCrouchThreshold = t;
            }
            else if (std::strcmp(n, "StickJumpCrouchAngle") == 0)
            {
                const float a = static_cast<float>(atof(val));
                if (a >= 10.f && a <= 45.f)
                    g_StickJumpCrouchAngle = a;
            }
            else if (std::strcmp(n, "TurnBlocksJumpCrouch") == 0)
                g_TurnBlocksJumpCrouch = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "SprintToggle") == 0)
            {
                g_SprintToggle = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
                g_LegacyBindKeysSeen = true;
            }
            else if (std::strcmp(n, "VrSettingsPause") == 0)
                g_VrSettingsPause = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrWelcomeSeen") == 0)
                g_VrWelcomeSeen = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "SetupSeen") == 0)
                g_SetupSeen = val;
            else if (std::strcmp(n, "VrShootFromMuzzle") == 0)
                g_VrShootFromMuzzle = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ShoulderGestures") == 0)
            {
                g_ShoulderGestures = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
                g_OldGestureKeysSeen = true;
            }
            else if (std::strcmp(n, "HipGestures") == 0)
            {
                g_HipGestures = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
                g_OldGestureKeysSeen = true;
            }
            else if (ReadGestureKey(n, val))
                continue;
            else if (std::strcmp(n, "SettingsTriangleHold") == 0)
            {
                g_SettingsTriangleHold = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
                g_LegacyBindKeysSeen = true;
            }
            else if (std::strcmp(n, "WeaponMenuOldLook") == 0)
                g_WeaponMenuOldLook = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WeaponMenuSettingsGear") == 0)
                g_WeaponMenuSettingsGear = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "BlackLoadingScreen") == 0)
                g_BlackLoadingScreen = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LoadingText3D") == 0)
                g_LoadingText3D = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FreeCrowbar") == 0)
                g_FreeCrowbar = std::clamp(static_cast<float>(std::atof(val)), 0.f, 2.f);
            else if (std::strcmp(n, "FreeCrowbarPull") == 0)
                g_FreeCrowbarPull = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FreeCrowbarStow") == 0)
                g_FreeCrowbarStow = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FingerTracking") == 0)
                g_FingerTracking = std::clamp(static_cast<float>(std::atof(val)), 0.f, 2.f);
            else if (std::strcmp(n, "FrameGunFit") == 0)
                g_FrameGunFitOn = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FramePistolPitch") == 0)
                g_FramePistolPitch = std::clamp(static_cast<float>(std::atof(val)), -35.f, 10.f);
            else if (std::strcmp(n, "MenuRoomFront") == 0)
                g_MenuRoomFront = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WeaponMenuTilt") == 0)
                g_WeaponMenuTilt = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WeaponMenuTapeFx") == 0)
                g_WeaponMenuTapeFx = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "TwoHandGripToggle") == 0)
                g_TwoHandGripToggle = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FingerTouch") == 0)
                g_FingerTouch = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WeaponCollision") == 0)
                g_WeaponCollision = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PickupMode") == 0)
            {
                const int v = atoi(val);
                if (v >= 0 && v <= 2)
                    g_PickupMode = static_cast<float>(v);
            }
            else if (std::strcmp(n, "PickupStash") == 0 || std::strcmp(n, "StashFloorMag") == 0)
                ;   // retired 2026-12-29: part of PickupMode "By hand"
            else if (std::strcmp(n, "PickupGlow") == 0)
                g_PickupGlow = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PickupCarryGlow") == 0)
                g_PickupCarryGlow = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GunWallHaptics") == 0 || std::strcmp(n, "GunWallBlock") == 0)
                ;   // retired 2026-12-08: one WeaponCollision toggle (contact buzz + stop)
            else if (std::strcmp(n, "FlashlightPitchOffset") == 0 || std::strcmp(n, "FlashlightYawOffset") == 0
                || std::strcmp(n, "FlashlightHandAheadCm") == 0)
                ;   // retired 2026-12-23: the hand light aims right by itself (UndoGameLightBias), always 15 cm ahead of bare hands
            else if (std::strcmp(n, "OffhandGunCollision") == 0)
                g_OffhandGunCollision = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "XenHandleGunHandAims") == 0)
                g_XenHandleGunHandAims = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "XenHandleRigid") == 0)
                g_XenHandleRigid = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "XenHandleSupportShare") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.f && s <= 1.f)
                    g_XenHandleSupportShare = s;
            }
            else if (std::strcmp(n, "CrowbarWallBlock") == 0)
                ;   // retired 2026-12-01: the wall check covers the crowbar too
            else if (std::strcmp(n, "TwoHandToggleAutoRelease") == 0)
                ;   // retired 2026-12-07: a latched grip lets go only on a second squeeze
            else if (std::strcmp(n, "TwoHandGripScale") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.5f && v <= 3.f)
                    g_TwoHandGripScale = v;
            }
            else if (std::strcmp(n, "VrHolsterBack") == 0)
                ;   // retired 2026-11-24: holstering in the weapon's own zone is always on
            else if (std::strcmp(n, "VrHolsterDynamic") == 0)
            {
                g_VrHolsterDynamic = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
                g_OldHolsterDynamicSeen = true;
            }
            else if (std::strcmp(n, "VrPistolSemiAuto") == 0)
                g_VrPistolSemiAuto = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrGlockRapidAlt") == 0)
            {
                // Old switch (until 2026-12-14): true = fast pulls fire the alt-fire; false =
                // the game's wait, now Quick shot. Ignored once VrGlockFastPulls is set.
                if (!g_GlockFastPullsSeen)
                    g_VrGlockFastPulls = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0) ? 1.f : 0.f;
            }
            else if (std::strcmp(n, "VrGlockFastPulls") == 0)
            {
                const int v = atoi(val);
                if (v >= 0 && v <= 1)
                {
                    g_VrGlockFastPulls = static_cast<float>(v);
                    g_GlockFastPullsSeen = true;
                }
            }
            else if (std::strcmp(n, "PauseMenuColourFromFrame") == 0)
                g_PauseMenuColourFromFrame = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PauseMenuAlphaPasses") == 0)
                g_PauseMenuAlphaPasses = static_cast<float>(atof(val));
            else if (std::strcmp(n, "FlashlightLeftHand") == 0)
            {
                // Old switch: true = left hand, unless FlashlightFrom is set too.
                if (!g_FlashlightFromSeen && (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0))
                    g_FlashlightFrom = 1.f;
            }
            else if (std::strcmp(n, "FlashlightFrom") == 0)
            {
                const int v = atoi(val);
                if (v >= 0 && v <= 2)
                {
                    g_FlashlightFrom = static_cast<float>(v);
                    g_FlashlightFromSeen = true;
                }
            }
            else if (std::strcmp(n, "LastShotHaptic") == 0)
            {
                const int v = atoi(val);
                if (v >= 0 && v <= 2)
                    g_LastShotHaptic = static_cast<float>(v);
            }
            else if (std::strcmp(n, "LowHealthHaptic") == 0)
                g_LowHealthHaptic = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DryFireHaptic") == 0)
            {
                const int v = atoi(val);
                if (v >= 0 && v <= 2)
                    g_DryFireHaptic = static_cast<float>(v);
            }
            else if (std::strcmp(n, "LastShotHapticStrength") == 0)
                g_LastShotHapticStrength = std::clamp(static_cast<float>(atof(val)), 0.05f, 1.f);
            else if (std::strcmp(n, "DryFireHapticStrength") == 0)
                g_DryFireHapticStrength = std::clamp(static_cast<float>(atof(val)), 0.05f, 1.f);
            else if (std::strcmp(n, "CrowbarRing") == 0)
                g_CrowbarRing = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "CrowbarHitHz") == 0)
                g_CrowbarHitHz = std::clamp(static_cast<float>(atof(val)), 40.f, 160.f);
            else if (std::strcmp(n, "HapticScaleWeapons") == 0)
                g_HapticScale[0] = std::clamp(static_cast<float>(atof(val)), 0.f, 2.f);
            else if (std::strcmp(n, "HapticScaleReload") == 0)
                g_HapticScale[1] = std::clamp(static_cast<float>(atof(val)), 0.f, 2.f);
            else if (std::strcmp(n, "ScreenShakeHaptics") == 0)
                g_ScreenShakeHaptics = std::clamp(static_cast<float>(std::atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "HeartbeatStrength") == 0)
                g_HeartbeatStrength = std::clamp(static_cast<float>(std::atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "HapticScaleWorld") == 0)
                g_HapticScale[2] = std::clamp(static_cast<float>(atof(val)), 0.f, 2.f);
            else if (std::strcmp(n, "HapticScaleUi") == 0)
                g_HapticScale[3] = std::clamp(static_cast<float>(atof(val)), 0.f, 2.f);
            else if (std::strcmp(n, "FlashlightOnSquare") == 0)
            {
                g_FlashlightOnSquare = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
                g_LegacyBindKeysSeen = true;
            }
            else if (std::strcmp(n, "FrameCap") == 0)
                g_FrameCapMode = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrHandThrow") == 0)
                g_VrHandThrow = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MountedGunGain") == 0)
                ;   // retired 2026-12-23: by the handles the barrel goes one to one
            else if (std::strcmp(n, "ThrowScale") == 0)
                g_ThrowScale = static_cast<float>(atof(val));
            else if (std::strcmp(n, "TwoHandHoldWhileGrip") == 0)
                g_TwoHandHoldWhileGrip = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrSkipMotionBlur") == 0)
                ;   // retired 2026-12-22: motion blur is always off in VR
            else if (std::strcmp(n, "VrSkipScreenEffects") == 0)
                g_VrSkipScreenEffects = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "EnvmapScaleWorld") == 0)
                g_EnvmapScaleWorld = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "EnvmapScaleModels") == 0)
                g_EnvmapScaleModels = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "StereoEnginePost") == 0)
                g_StereoEnginePost = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "RefractOncePerEye") == 0)
                g_RefractOncePerEye = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "RefractCopiesPerEye") == 0)
                g_RefractCopiesPerEye = std::clamp(std::round(static_cast<float>(atof(val))), 1.f, 20.f);
            else if (std::strcmp(n, "GpuPassTiming") == 0)
                g_GpuPassTiming = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GpuPassDetail") == 0)
                g_GpuPassDetail = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "Foveated") == 0)
                g_Foveated = static_cast<float>(std::clamp(atoi(val), 0, 2));
            else if (std::strcmp(n, "FoveatedInner") == 0)
                g_FoveatedInner = std::clamp(static_cast<float>(atof(val)), 0.05f, 2.f);
            else if (std::strcmp(n, "FoveatedMid") == 0)
                g_FoveatedMid = std::clamp(static_cast<float>(atof(val)), 0.05f, 3.f);
            else if (std::strcmp(n, "FoveatedGazeStep") == 0)
                g_FoveatedGazeStep = std::clamp(static_cast<float>(atof(val)), 0.f, 0.2f);
            else if (std::strcmp(n, "FoveatedOuter") == 0)
                g_FoveatedOuter = std::clamp(static_cast<float>(atof(val)), 0.05f, 4.f);
            else if (std::strcmp(n, "FoveatedSoftEdge") == 0)
                g_FoveatedSoftEdge = std::clamp(static_cast<float>(atof(val)), 0.f, 0.3f);
            else if (std::strcmp(n, "LodBias") == 0)
                g_LodBias = std::clamp(static_cast<float>(atof(val)), -1.f, 2.f);
            else if (std::strcmp(n, "AlphaToCoverage") == 0)
                g_AlphaToCoverage = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "SunShadowAlign") == 0)
                g_SunShadowAlign = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MsaaParticles1x") == 0)
                g_MsaaParticles1x = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MsaaPostSwitch") == 0)
                g_MsaaPostSwitch = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PostCopySwap") == 0)
                g_PostCopySwap = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DepthRt32") == 0)
                g_DepthRt32 = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ShadowsOncePerFrame") == 0)
                g_ShadowsOncePerFrame = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "SunShadowsOncePerFrame") == 0)
                g_SunShadowsOncePerFrame = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DeviceLockBias") == 0)
                g_DeviceLockBias = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PerfLog") == 0)
                g_PerfLog = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ReflectionRtScale") == 0)
            {
                const float v = static_cast<float>(atof(val));
                g_ReflectionRtScale = (v > 0.f && v <= 1.f) ? v : 0.f;
            }
            else if (std::strcmp(n, "RefractCopyRtScale") == 0)
            {
                const float v = static_cast<float>(atof(val));
                g_RefractCopyRtScale = v < 0.f ? -1.f : ((v > 0.f && v <= 1.f) ? v : 0.f);
            }
            else if (std::strcmp(n, "MaxEyeSize") == 0)
            {
                const int v = atoi(val);
                g_MaxEyeSize = static_cast<uint32_t>(v < 2048 ? 2048 : (v > 8192 ? 8192 : v)) & ~15u;
            }
            else if (std::strcmp(n, "SprintAimedPose") == 0)
                g_SprintAimedPose = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "QuickDrawSec") == 0)
                g_QuickDrawSec = static_cast<float>(atof(val));
            else if (std::strcmp(n, "SkipDrawAnim") == 0)
                g_SkipDrawAnim = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "AutoSwitchPickup") == 0)
            {
                // Was on / off until 2026-12-29: on = always, off was only the default.
                const int v = std::strcmp(val, "true") == 0 ? 2 : std::strcmp(val, "false") == 0 ? 1 : atoi(val);
                g_AutoSwitchPickup = static_cast<float>(v < 0 ? 0 : v > 2 ? 2 : v);
            }
            else if (std::strcmp(n, "AutoSwitchEmpty") == 0)
                g_AutoSwitchEmpty = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DeltaSeqIdle") == 0)
                g_DeltaSeqIdle = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "CrowbarHitDrawnBar") == 0)
                g_CrowbarHitDrawnBar = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "NoLowerAtFriendly") == 0)
                g_NoLowerAtFriendly = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ScopeClipIdle") == 0)
                g_ScopeClipIdle = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ThrowStroke") == 0)
                g_ThrowStroke = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "SnarkIdleAlive") == 0)
                g_SnarkIdleAlive = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MuteFidgetSounds") == 0)
                g_MuteFidgetSounds = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MirrorBothEyes") == 0)
                g_MirrorBothEyes = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DesktopEye") == 0)
                g_DesktopEyeRight = _strnicmp(val, "left", 4) != 0;
            else if (std::strcmp(n, "VRRuntimeBackend") == 0)
                g_FakeRuntime = (_strnicmp(val, "fake", 4) == 0
                    && (val[4] == 0 || val[4] == ' ' || val[4] == '\t'));
            else if (std::strcmp(n, "OffCenterEyes") == 0)
                g_OffCenterEyes = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "OffCenterTest") == 0)
                g_OffCenterTest = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrHideHandsWithoutSuit") == 0)
                g_HideHandsWithoutSuit = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrScopeUsesHmdAim") == 0)
                g_ScopeUsesHmdAim = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ScopeKeepsAimOffset") == 0)
                g_ScopeKeepsAimOffset = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ScopeFollowsGun") == 0)
                g_ScopeFollowsGun = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ScopeGunSmoothSec") == 0)
                g_ScopeGunSmoothSec = std::clamp(static_cast<float>(atof(val)), 0.f, 0.5f);
            else if (std::strcmp(n, "ScopeMotionSmoothing") == 0)
                g_ScopeMotionSmoothing = std::clamp(std::round(static_cast<float>(atof(val))), 0.f, 2.f);
            else if (std::strcmp(n, "VirtualStock") == 0)
                g_VirtualStock = std::clamp(std::round(static_cast<float>(atof(val))), 0.f, 2.f);
            else if (std::strcmp(n, "VirtualStockXen") == 0)
                g_VirtualStockXen = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ScopeMotionSmoothingStrength") == 0)
                g_ScopeMotionSmoothingStrength = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "ScopeRaiseToZoom") == 0)
                g_ScopeRaiseToZoom = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ScopeRaiseMeters") == 0)
                g_ScopeRaiseMeters = std::clamp(static_cast<float>(atof(val)), 0.1f, 0.6f);
            else if (std::strcmp(n, "ScopeZoomFovScale") == 0)
                g_ScopeZoomFovScale = static_cast<float>(atof(val));
            else if (std::strcmp(n, "ScopeEye") == 0)
                g_ScopeEye = std::strcmp(val, "left") == 0 ? 1 : (std::strcmp(val, "center") == 0 ? 0 : 2);
            else if (std::strcmp(n, "ScopeMonoZoom") == 0)
                g_ScopeMonoZoom = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ScopePip") == 0)
                g_ScopePip = std::clamp(std::round(static_cast<float>(atof(val))), 0.f, 2.f);
            else if (std::strcmp(n, "ScopePipFov") == 0)
                g_ScopePipFov = std::clamp(static_cast<float>(atof(val)), 2.f, 60.f);
            else if (std::strcmp(n, "ScopePipEvery") == 0)
                g_ScopePipEvery = std::clamp(std::round(static_cast<float>(atof(val))), 1.f, 4.f);
            else if (std::strcmp(n, "ScopePipCoarse") == 0)
                g_ScopePipCoarse = std::clamp(std::round(static_cast<float>(atof(val))), 0.f, 2.f);
            else if (std::strcmp(n, "ScopePipMsaa") == 0)
                g_ScopePipMsaa = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ScopePipStartCm") == 0)
                g_ScopePipStartCm = std::clamp(static_cast<float>(std::atof(val)), 10.f, 100.f);
            else if (std::strcmp(n, "ScopePipFadeCm") == 0)
                g_ScopePipFadeCm = std::clamp(static_cast<float>(std::atof(val)), 2.f, 80.f);
            else if (std::strcmp(n, "ScopePipLens") == 0)
                g_ScopePipLens = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ScopePipEyebox") == 0)
                g_ScopePipEyebox = std::clamp(static_cast<float>(std::atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "ScopePipBulge") == 0)
                g_ScopePipBulge = std::clamp(static_cast<float>(std::atof(val)), 0.f, 0.6f);
            else if (std::strcmp(n, "ScopePipCrack") == 0)
                g_ScopePipCrack = std::clamp(static_cast<float>(std::atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "ScopePipReticle") == 0)
                g_ScopePipReticle = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MenuCursorHook") == 0)
                g_MenuCursorHook = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "OcclusionTrackerPerEye") == 0)
                g_OcclusionTrackerPerEye = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FollowScriptedCamera") == 0)
                g_FollowScriptedCamera = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FollowRideYaw") == 0)
                g_FollowRideYaw = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "RideYawSmoothSec") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.f && s <= 1.f)
                    g_RideYawSmoothSec = s;
            }
            else if (std::strcmp(n, "GlowHold") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 2.f)
                    g_GlowHold = v;
            }
            else if (std::strcmp(n, "FlareSharedLayout") == 0)
                g_FlareSharedLayout = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FlareHazeScale") == 0)
                g_FlareHazeScale = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "GlowSmooth") == 0)
                g_GlowSmooth = std::clamp(static_cast<float>(atof(val)), 0.f, 0.5f);
            else if (std::strcmp(n, "GlowHideMs") == 0)
                g_GlowHideMs = std::clamp(static_cast<float>(atof(val)), 0.f, 500.f);
            else if (std::strcmp(n, "GlowFadeMode") == 0)
                g_GlowFadeMode = std::atof(val) >= 0.5 ? 1.f : 0.f;
            else if (std::strcmp(n, "GlowProxyScale") == 0)
                g_GlowProxyScale = std::clamp(static_cast<float>(atof(val)), 1.f, 8.f);
            else if (std::strcmp(n, "VrRpgRingScale") == 0)
                g_VrRpgRingScale = std::clamp(static_cast<float>(atof(val)), 0.1f, 3.f);
            else if (std::strcmp(n, "ParticlesLast") == 0)
                g_ParticlesLast = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "TitleLevel") == 0)
                g_TitleLevel = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "BodyYawDeadzoneDeg") == 0)
                g_BodyYawDeadzoneDeg = std::clamp(static_cast<float>(atof(val)), 0.f, 90.f);
            else if (std::strcmp(n, "BodyYawHardLimitDeg") == 0)
                g_BodyYawHardLimitDeg = std::clamp(static_cast<float>(atof(val)), 20.f, 180.f);
            else if (std::strcmp(n, "BodyYawCatchUpSec") == 0)
                g_BodyYawCatchUpSec = std::clamp(static_cast<float>(atof(val)), 0.f, 5.f);
            else if (std::strcmp(n, "BodyYawCatchUpDegPerSec") == 0)
                g_BodyYawCatchUpDegPerSec = std::clamp(static_cast<float>(atof(val)), 10.f, 720.f);
            else if (std::strcmp(n, "PoseHoldDeg") == 0)
                g_PoseHoldDeg = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "PoseHoldMm") == 0)
                g_PoseHoldMm = std::clamp(static_cast<float>(atof(val)), 0.f, 20.f);
            else if (std::strcmp(n, "FlareFadeAngle") == 0)
                g_FlareFadeAngle = std::clamp(static_cast<float>(atof(val)), 0.f, 90.f);
            else if (std::strcmp(n, "FlareLightScale") == 0)
                g_FlareLightScale = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "FlareGhostScale") == 0)
                g_FlareGhostScale = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "FlareHazeMinSize") == 0)
                g_FlareHazeMinSize = std::clamp(static_cast<float>(atof(val)), 0.05f, 4.f);
            else if (std::strcmp(n, "SkyWaterPerEye") == 0)
                g_SkyWaterPerEye = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "EyeUnderwaterWorld") == 0)
                g_EyeUnderwaterWorld = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "XenGlobalFogOff") == 0)
                g_XenGlobalFogOff = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "XenFogNoise") == 0)
            {
                const int v = std::atoi(val);
                if (v >= 0 && v <= 3)
                    g_XenFogNoiseMode = static_cast<float>(v);
            }
            else if (std::strcmp(n, "XenFogWorldNear") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 8192.f)
                    g_XenFogWorldNear = v;
            }
            else if (std::strcmp(n, "XenFogWorldFar") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 16.f && v <= 16384.f)
                    g_XenFogWorldFar = v;
            }
            else if (std::strcmp(n, "XenFogNoiseSize") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 16.f && v <= 4096.f)
                    g_XenFogNoiseSize = v;
            }
            else if (std::strcmp(n, "DamReflectLargeOnly") == 0)
                g_DamReflectLargeOnly = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DamReflectMinM") == 0)
                g_DamReflectMinM = std::clamp(static_cast<float>(atof(val)), 0.f, 1000.f);
            else if (std::strcmp(n, "WaterReflectWorldAboveM") == 0)
                g_WaterReflectWorldAboveM = std::clamp(static_cast<float>(atof(val)), 0.f, 1000.f);
            else if (std::strcmp(n, "HiddenWaterNoReflection") == 0)
                g_HiddenWaterNoReflection = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WaterBubblesMaxM") == 0)
                g_WaterBubblesMaxM = std::clamp(static_cast<float>(atof(val)), 0.f, 1000.f);
            else if (std::strcmp(n, "HeadphoneMix") == 0)
                g_HeadphoneMix = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WaterLineClipFix") == 0)
                g_WaterLineClipFix = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WorldModelFix") == 0)
                g_WorldModelFix = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ScreenSpaceModelFix") == 0)
                g_ScreenSpaceModelFix = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GlassMirrorFix") == 0)
                g_GlassMirrorFix = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HeldInWater") == 0)
                g_HeldInWater = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WetBlood") == 0)
                g_WetBlood = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GlassRefractFromEye") == 0)
                g_GlassRefractFromEye = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LightCullEyeView") == 0)
                g_LightCullEyeView = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FlareLevel") == 0)
                g_FlareLevel = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "SpriteLevel") == 0)
                g_SpriteLevel = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "SpriteFace") == 0)
                g_SpriteFace = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "SpriteFaceFrom") == 0)
                g_SpriteFaceFrom = (std::min)(200.f, (std::max)(4.f, static_cast<float>(std::atof(val))));
            else if (std::strcmp(n, "GlowFaceMode") == 0)
                g_GlowFaceMode = std::atof(val) >= 0.5 ? 1.f : 0.f;
            else if (std::strcmp(n, "ScreenFlicker") == 0)
                g_ScreenFlicker = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "ParticleLevel") == 0)
                g_ParticleLevel = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FlareEyeAxis") == 0)
                g_FlareEyeAxis = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PixelVisPerEye") == 0)
                g_PixelVisPerEye = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GodRayBlurScale") == 0)
            {
                const float v = static_cast<float>(std::atof(val));
                if (v >= 0.f && v <= 2.f)
                    g_GodRayBlurScale = v;
            }
            else if (std::strcmp(n, "GodRayDiscWorld") == 0)
                g_GodRayDiscWorld = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GodRayFadeWorld") == 0)
                g_GodRayFadeWorld = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GodRayRadialMask") == 0)
                g_GodRayRadialMask = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GlowCountDepthFix") == 0)
                g_GlowCountDepthFix = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ViewProjNormalFix") == 0)
                g_ViewProjNormalFix = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "EyeBloom") == 0)
                g_EyeBloom = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FxaaApply") == 0)
                g_FxaaApply = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FxaaSubpixel") == 0)
                g_FxaaSubpixel = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "FxaaEdgeThreshold") == 0)
                g_FxaaEdgeThreshold = std::clamp(static_cast<float>(atof(val)), 0.f, 0.5f);
            else if (std::strcmp(n, "FxaaEdgeThresholdMin") == 0)
                g_FxaaEdgeThresholdMin = std::clamp(static_cast<float>(atof(val)), 0.f, 0.1f);
            else if (std::strcmp(n, "OccluderViewPerEye") == 0)
                g_OccluderViewPerEye = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "RightEyeFirst") == 0)
                g_RightEyeFirst = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DebugDumps") == 0)
                g_DebugDumps = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LeftEyeCullPad") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.f && s <= 0.25f)
                    g_LeftEyeCullPad = s;
            }
            else if (std::strcmp(n, "ScopeZoomSmoothSec") == 0)
                g_ScopeZoomSmoothSec = static_cast<float>(atof(val));
            else if (std::strcmp(n, "VrHandsPoseRotationOffset") == 0)
            {
                float x = 0.f, y = 180.f, z = 0.f;
                if (sscanf(val, "%f,%f,%f", &x, &y, &z) == 3)
                {
                    g_VrHandsPoseRotX = x;
                    g_VrHandsPoseRotY = y;
                    g_VrHandsPoseRotZ = z;
                }
            }
            else if (std::strcmp(n, "VrHandsIndexRollDeg") == 0)
                ;   // retired 2026-12-22: Index hands use the same frame as every controller
            else if (std::strcmp(n, "VrHandsGunGripRight") == 0)
                g_VrHandsGunGripRight = std::clamp(static_cast<float>(atof(val)), -8.f, 8.f);
            else if (std::strcmp(n, "VrHandsGunGripUp") == 0)
                g_VrHandsGunGripUp = std::clamp(static_cast<float>(atof(val)), -8.f, 8.f);
            else if (std::strcmp(n, "VrHandsGunGripForward") == 0)
                g_VrHandsGunGripForward = std::clamp(static_cast<float>(atof(val)), -12.f, 12.f);
            else if (std::strcmp(n, "VrPanelDevRows") == 0)
                g_PanelDevRows = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GameVideoWarn") == 0)
                g_GameVideoWarn = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrPanelCollapsed") == 0)
                g_PanelCollapsed = val;
            else if (std::strcmp(n, "VrHandsRollDeg") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= -180.f && s <= 180.f)
                    g_VrHandsRollDeg = s;
            }
            else if (std::strcmp(n, "VrGmanGesture") == 0)
                g_VrGmanGesture = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            // Old VrGmanFingerStraight (curl bent back, only non-Black-Mesa gloves) is ignored.
            else if (std::strcmp(n, "VrGmanFingerStraighten") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 1.5f)
                    g_VrGmanFingerStraight = v;
            }
            else if (std::strcmp(n, "VrGmanFoldCurl") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 1.f)
                    g_VrGmanFoldCurl = v;
            }
            else if (std::strcmp(n, "VrGmanThumbCurl") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 2.f)
                    g_VrGmanThumbCurl = v;
            }
            else if (std::strcmp(n, "VrGmanThumbSwing") == 0)   // old key, radians
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 1.5f)
                    g_VrGmanThumbSwingDeg = v * (180.f / 3.14159265f);
            }
            else if (std::strcmp(n, "VrGmanThumbSwingDeg") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= -45.f && v <= 90.f)
                    g_VrGmanThumbSwingDeg = v;
            }
            else if (std::strcmp(n, "VrGmanFingerTwist") == 0)   // old key = base twist
            {
                const float v = static_cast<float>(atof(val));
                if (v >= -30.f && v <= 30.f)
                    g_VrGmanFingerRot[0][2] = v;
            }
            else if (std::strncmp(n, "VrGmanFinger", 12) == 0 && std::strlen(n) > 12
                && ParseFingerRot(n, "VrGmanFinger", val, g_VrGmanFingerRot))
                ;
            else if (std::strcmp(n, "VrHandsPoseOffsetMeters") == 0)
            {
                float x = 0.f, y = 0.f, z = -0.20f;
                if (sscanf(val, "%f,%f,%f", &x, &y, &z) == 3)
                {
                    g_VrHandsPoseOffX = x;
                    g_VrHandsPoseOffY = y;
                    g_VrHandsPoseOffZ = z;
                }
            }
            else if (std::strcmp(n, "QuestHandsPoseOffsetMeters") == 0)
            {
                float x = 0.f, y = 0.f, z = 0.f;
                if (sscanf(val, "%f,%f,%f", &x, &y, &z) == 3)
                {
                    g_VrHandsTouchOffX = x;
                    g_VrHandsTouchOffY = y;
                    g_VrHandsTouchOffZ = z;
                }
            }
            else if (std::strcmp(n, "VrHandsLeftPoseOffsetMeters") == 0)
            {
                float x = 0.f, y = 0.f, z = 0.f;
                if (sscanf(val, "%f,%f,%f", &x, &y, &z) == 3)
                {
                    g_VrHandsLeftPoseOffX = x;
                    g_VrHandsLeftPoseOffY = y;
                    g_VrHandsLeftPoseOffZ = z;
                }
            }
            else if (std::strcmp(n, "VrHandsRightPoseOffsetMeters") == 0)
            {
                float x = 0.f, y = 0.f, z = 0.f;
                if (sscanf(val, "%f,%f,%f", &x, &y, &z) == 3)
                {
                    g_VrHandsRightPoseOffX = x;
                    g_VrHandsRightPoseOffY = y;
                    g_VrHandsRightPoseOffZ = z;
                }
            }
            else if (std::strcmp(n, "RpgRocketShown") == 0)
                g_RpgRocketShown = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LaddersBy") == 0)
                g_LaddersBy = static_cast<float>(std::clamp(atoi(val), 0, 2));
            else if (std::strcmp(n, "ValvesBy") == 0)
                g_ValvesBy = static_cast<float>(std::clamp(atoi(val), 0, 2));
            else if (std::strcmp(n, "LeversBy") == 0)
                g_LeversBy = static_cast<float>(std::clamp(atoi(val), 0, 2));
            else if (std::strcmp(n, "DoorsBy") == 0)
                g_DoorsBy = static_cast<float>(std::clamp(atoi(val), 0, 2));
            else if (std::strcmp(n, "ButtonsBy") == 0)
                g_ButtonsBy = static_cast<float>(std::clamp(atoi(val), 0, 2));
            else if (std::strcmp(n, "PhysicalLadders") == 0)
                s_oldBy[0] = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PhysicalValves") == 0)
                s_oldBy[1] = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PhysicalLevers") == 0)
                s_oldBy[2] = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PhysicalDoors") == 0)
                s_oldBy[3] = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PhysicalSmallButtons") == 0)
                s_oldBy[4] = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "SmashBy") == 0)
                g_SmashBy = static_cast<float>(std::clamp(atoi(val), 0, 2));
            else if (std::strcmp(n, "PropSmash") == 0)
                g_PropSmash = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PhysicalVents") == 0)
                s_oldVents = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ButtonFingerStraight") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 1.5f)
                    g_ButtonFingerStraight = v;
            }
            else if (std::strcmp(n, "ButtonThumbCurl") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 1.f)
                    g_ButtonThumbCurl = v;
            }
            else if ([&]() {
                    struct R { const char* key; float* v; float lo, hi; };
                    static const R kRows[] = {
                        { "ButtonFlatStraight", &g_ButtonFlatStraight, 0.f, 1.5f },
                        { "ButtonFlatBend", &g_ButtonFlatBendDeg, -45.f, 90.f },
                        { "ButtonFlatSpread", &g_ButtonFlatSpreadDeg, -20.f, 20.f },
                        { "ButtonFlatThumbCurl", &g_ButtonFlatThumbCurl, 0.f, 1.f },
                        { "ButtonFlatThumbSwing", &g_ButtonFlatThumbSwingDeg, -60.f, 60.f },
                        { "ButtonPalmFwd", &g_ButtonPalmFwdCm, -15.f, 15.f },
                        { "ButtonPalmSide", &g_ButtonPalmSideCm, -15.f, 15.f },
                        { "ButtonPalmUp", &g_ButtonPalmUpCm, -15.f, 15.f },
                        { "ButtonPalmRadius", &g_ButtonPalmRadiusCm, 0.5f, 15.f },
                        { "ButtonPressDepth", &g_ButtonPressDepthCm, -3.f, 20.f },
                        { "ButtonSlamSpeed", &g_ButtonSlamSpeedCmS, 0.f, 400.f },
                        { "VentSmashSpeed", &g_VentSmashSpeedCmS, 0.f, 600.f },
                        { "VentSmashDamage", &g_VentSmashDamage, 1.f, 100.f },
                        { "SmashWindowGunSpeed", &g_SmashWindowGunCmS, 50.f, 800.f },
                        { "SmashWindowHandSpeed", &g_SmashWindowHandCmS, 50.f, 800.f },
                        { "PropSmashSpeed", &g_PropSmashCmS, 50.f, 1500.f },
                        { "PropSmashThrowSpeed", &g_PropSmashThrowCmS, 50.f, 1500.f },
                        { "PropSmashLightSpeed", &g_PropSmashLightCmS, 50.f, 1500.f },
                        { "SatchelGripCurl", &g_SatchelGripCurl, 0.f, 1.f },
                        { "SatchelBagDepth", &g_SatchelBagDepth, -5.f, 8.f },
                        { "SatchelBagTurn", &g_SatchelBagTurn, -180.f, 180.f },
                        { "SatchelBagRoll", &g_SatchelBagRoll, -180.f, 180.f },
                        { "SatchelBagSpin", &g_SatchelBagSpin, -180.f, 180.f },
                        { "SatchelBagIn", &g_SatchelBagInCm, -30.f, 30.f },
                        { "SatchelBagUp", &g_SatchelBagUpCm, -30.f, 30.f },
                        { "SatchelBagSide", &g_SatchelBagSideCm, -30.f, 30.f },
                        { "SatchelRadioFwd", &g_SatchelRadioFwdCm, -15.f, 15.f },
                        { "SatchelRadioSide", &g_SatchelRadioSideCm, -15.f, 15.f },
                        { "SatchelRadioUp", &g_SatchelRadioUpCm, -15.f, 15.f },
                        { "SatchelThumbCurl", &g_SatchelThumbCurl, -1.f, 1.f },
                        { "SatchelThumbSwing", &g_SatchelThumbSwing, -60.f, 60.f },
                    };
                    for (const R& r : kRows)
                        if (std::strcmp(n, r.key) == 0)
                        {
                            const float v = static_cast<float>(atof(val));
                            if (v >= r.lo && v <= r.hi)
                                *r.v = v;
                            return true;
                        }
                    return false;
                }())
                ;
            else if (std::strncmp(n, "ButtonFinger", 12) == 0 && std::strlen(n) > 12
                && ParseFingerRot(n, "ButtonFinger", val, g_ButtonFingerRot))
                ;
            else if (std::strcmp(n, "DoorUseButton") == 0)
                s_oldAlso[2] = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ValveUseButton") == 0)
                s_oldAlso[1] = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "TramHoldRider") == 0)
                g_TramHoldRider = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "TramEaseTurn") == 0)
                g_TramEaseTurn = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PhysicalMountedGuns") == 0)
                ;   // retired 2026-12-23: mounted guns are always held by their handles
            else if (std::strcmp(n, "PhysicalCart") == 0)
                g_PhysicalCart = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PhysicalTramLever") == 0)
                g_PhysicalTramLever = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PhysicalXenLevers") == 0 || std::strcmp(n, "XenLeversBy") == 0)
                ;   // retired 2026-12-24: Xen's levers follow LeversBy
            else if (std::strcmp(n, "ThrowByWeight") == 0)
                g_ThrowByWeight = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ThrowBreaksCrates") == 0)
                g_ThrowBreaksCrates = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "CarryCrateEnergyScale") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 5.f)
                    g_CarryCrateEnergyScale = v;
            }
            else if (std::strcmp(n, "CrateRearmFirstImpact") == 0)
                g_CrateRearmFirstImpact = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DroppedMagWalkCarry") == 0)
                g_DroppedMagWalkCarry = std::clamp(static_cast<float>(atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "CarryFitHands") == 0)
                g_CarryFitHands = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PropWeight") == 0)
                g_PropWeight = std::clamp(static_cast<float>(atof(val)), 0.f, 2.f);
            else if (std::strcmp(n, "HeavyPropsTwoHands") == 0)
                g_HeavyPropsTwoHands = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PropSecondHand") == 0)
                g_PropSecondHand = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HeldPropSolid") == 0)
                g_HeldPropSolid = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PropEachHand") == 0)
                g_PropEachHand = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LetGoPassesHands") == 0)
                g_LetGoPassesHands = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ThrowCrateEnergyScale") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 5.f)
                    g_ThrowCrateEnergyScale = v;
            }
            else if (std::strcmp(n, "PhysicalCarry") == 0)
                ;   // retired 2026-12-07: physical carry is always on
            else if (std::strncmp(n, "CarryFlare", 10) == 0)
                ;   // retired 2026-12-25: a flare is held like any other prop
            else if (std::strcmp(n, "XenLeverBump") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 5.f && v <= 200.f)
                    g_XenLeverBumpCmS = v;
            }
            else if (std::strcmp(n, "XenLeverGrab") == 0)
                g_XenLeverGrab = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "XenLeverTipCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 5.f && v <= 60.f)
                    g_XenLeverTipCm = v;
            }
            else if (std::strcmp(n, "XenLeverLength") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 1.00f && v <= 1.80f)
                    g_XenLeverLength = v;
            }
            else if (std::strcmp(n, "PhysicalCrouch") == 0)
                g_PhysicalCrouch = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "Roomscale") == 0)
                g_Roomscale = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HevrTrace") == 0)
                g_HevrTrace = atoi(val);
            else if (std::strcmp(n, "RoomscaleTrace") == 0)
                g_RoomscaleTrace = atoi(val);
            else if (std::strcmp(n, "RoomscaleDeadzoneCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 5.f && v <= 40.f)
                    g_RoomscaleDeadzoneCm = v;
            }
            else if (std::strcmp(n, "RoomscaleLean") == 0)
                g_RoomscaleLean = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "RoomscaleCloser") == 0)
                g_RoomscaleCloser = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "RoomscaleCloserGapCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 5.f && v <= 40.f)
                    g_RoomscaleCloserGapCm = v;
            }
            else if (std::strcmp(n, "PropBodySlim") == 0)
                g_PropBodySlim = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PropBodyRadiusCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 60.f)
                    g_PropBodyRadiusCm = v;
            }
            else if (std::strcmp(n, "RoomscaleCloserPlainGapCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 5.f && v <= 40.f)
                    g_RoomscaleCloserPlainGapCm = v;
            }
            else if (std::strcmp(n, "RoomscaleCloserUseM") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 5.f)
                    g_RoomscaleCloserUseM = v;
            }
            else if (std::strcmp(n, "RoomscaleLeanCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 20.f && v <= 100.f)
                    g_RoomscaleLeanCm = v;
            }
            else if (std::strcmp(n, "PhysicalCrouchDropCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 15.f && v <= 80.f)
                    g_PhysicalCrouchDropCm = v;
            }
            else if (std::strcmp(n, "LadderBodyFollowsArms") == 0)
                g_LadderBodyFollowsArms = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LadderCentreHead") == 0)
                g_LadderCentreHead = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "PhysicalLadderSmooth") == 0)
                g_PhysicalLadderSmooth = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LadderStickClimb") == 0)
                s_oldAlso[0] = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LadderPullOver") == 0)
                g_LadderPullOver = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "LadderHandWrap") == 0)
                g_LadderHandWrap = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ValveTuneRimOutCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= -10.f && v <= 10.f)
                    g_ValveTuneRimOutCm = v;
            }
            else if (std::strcmp(n, "ValveTuneTowardCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= -10.f && v <= 10.f)
                    g_ValveTuneTowardCm = v;
            }
            else if (std::strcmp(n, "ValveTuneKnucklesCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= -15.f && v <= 15.f)
                    g_ValveTuneKnucklesCm = v;
            }
            else if (std::strcmp(n, "ValveTuneWristCm") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= -15.f && v <= 15.f)
                    g_ValveTuneWristCm = v;
            }
            else if (std::strcmp(n, "ValveTuneRollDeg") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= -180.f && v <= 180.f)
                    g_ValveTuneRollDeg = v;
            }
            else if (std::strcmp(n, "ValveTuneTiltDeg") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= -90.f && v <= 90.f)
                    g_ValveTuneTiltDeg = v;
            }
            else if (std::strcmp(n, "ValveTuneCurl") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 1.f)
                    g_ValveTuneCurl = v;
            }
            else if (std::strcmp(n, "ValveTuneThumbCurl") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 1.f)
                    g_ValveTuneThumbCurl = v;
            }
            else if (std::strcmp(n, "ValveTuneThumbSwingDeg") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= -60.f && v <= 60.f)
                    g_ValveTuneThumbSwingDeg = v;
            }
            else if (std::strcmp(n, "DoorPushHand") == 0 || std::strcmp(n, "DoorPushGun") == 0 || std::strcmp(n, "DoorPushBody") == 0
                || std::strcmp(n, "DoorPushGapHu") == 0 || std::strcmp(n, "DoorBodyGapHu") == 0 || std::strcmp(n, "DoorFriction") == 0
                || std::strcmp(n, "DoorDrag") == 0 || std::strcmp(n, "DoorMaxSpeed") == 0
                || std::strcmp(n, "DoorBarKick") == 0 || std::strcmp(n, "DoorThrow") == 0
                || std::strcmp(n, "DoorHandSmash") == 0)
            {
                struct R { const char* n; float* v; float lo, hi; };
                static const R kR[] = {
                    { "DoorPushHand", &g_DoorPushHand, 0.f, 3.f }, { "DoorPushGun", &g_DoorPushGun, 0.f, 3.f },
                    { "DoorPushBody", &g_DoorPushBody, 1.f, 3.f }, { "DoorPushGapHu", &g_DoorPushGapHu, 0.f, 8.f },
                    { "DoorBodyGapHu", &g_DoorBodyGapHu, 16.f, 40.f }, { "DoorFriction", &g_DoorFriction, 0.f, 8.f },
                    { "DoorDrag", &g_DoorDrag, 0.f, 120.f }, { "DoorMaxSpeed", &g_DoorMaxSpeed, 30.f, 720.f },
                    { "DoorBarKick", &g_DoorBarKick, 0.f, 4.f }, { "DoorThrow", &g_DoorThrow, 0.f, 4.f },
                    { "DoorHandSmash", &g_DoorHandSmash, 0.f, 4.f } };
                const float v = static_cast<float>(atof(val));
                for (const R& r : kR)
                    if (std::strcmp(n, r.n) == 0 && v >= r.lo && v <= r.hi)
                        *r.v = v;
            }
            else if (std::strcmp(n, "ValveHandTurnDeg") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 720.f)
                    g_ValveHandTurnDeg = v;
            }
            else if (std::strcmp(n, "LadderHandBack") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 10.f)
                    g_LadderHandBack = v;
            }
            else if (std::strcmp(n, "LadderGunHand") == 0)
            {
                const int v = atoi(val);
                if (v >= 0 && v <= 2)
                    g_LadderGunHand = static_cast<float>(v);
            }
            else if (std::strcmp(n, "VrRecoil") == 0)
                g_VrRecoil = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrRecoilScale") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.25f && v <= 3.f)
                    g_VrRecoilScale = v;
            }
            else if (std::strcmp(n, "VrRecoilTwoHand") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 1.f)
                    g_VrRecoilTwoHand = v;
            }
            else if (std::strcmp(n, "VrSpreadOneHand") == 0 || std::strcmp(n, "VrSpreadTwoHand") == 0
                || std::strcmp(n, "VrSpreadPistolOneHand") == 0 || std::strcmp(n, "VrSpreadPistolTwoHand") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 2.f)
                    (std::strcmp(n, "VrSpreadOneHand") == 0 ? g_VrSpreadOneHand
                        : std::strcmp(n, "VrSpreadTwoHand") == 0 ? g_VrSpreadTwoHand
                        : std::strcmp(n, "VrSpreadPistolOneHand") == 0 ? g_VrSpreadPistolOneHand
                        : g_VrSpreadPistolTwoHand) = v;
            }
            else if (std::strcmp(n, "RecoilClimb") == 0 || std::strcmp(n, "RecoilClimbTwoHand") == 0
                || std::strcmp(n, "RecoilClimbWander") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 3.f)
                    (std::strcmp(n, "RecoilClimb") == 0 ? g_RecoilClimb
                        : std::strcmp(n, "RecoilClimbTwoHand") == 0 ? g_RecoilClimbTwoHand : g_RecoilClimbWander) = v;
            }
            else if (std::strcmp(n, "RecoilClimbShots") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 2.f && v <= 20.f)
                    g_RecoilClimbShots = v;
            }
            else if (std::strcmp(n, "GunFeelPresetCustom") == 0)
                g_GunFeelPresetCustom = val;
            else if (std::strcmp(n, "GunFeelLight") == 0 || std::strcmp(n, "GunFeelStandard") == 0
                || std::strcmp(n, "GunFeelHeavy") == 0)
            {
                // Developer "Save as preset" values (plan bmvr-gun-feel): replace the built-in ones.
                g_GunFeelSaved[std::strcmp(n, "GunFeelLight") == 0 ? 0 : std::strcmp(n, "GunFeelStandard") == 0 ? 1 : 2] = val;
                ++g_GunFeelSavedGen;
            }
            else if (std::strcmp(n, "PhysicalWeapons") == 0)
                g_PhysicalWeapons = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrMagReload") == 0)
                g_VrMagReload = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrGrenadePin") == 0)
                g_VrGrenadePin = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "NearClipAdaptive") == 0)
                g_NearClipAdaptive = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "NearClipMin") == 0)
                g_NearClipMin = std::clamp(static_cast<float>(std::atof(val)), 1.f, 7.f);
            else if (std::strcmp(n, "NearClipMax") == 0)
                g_NearClipMax = std::clamp(static_cast<float>(std::atof(val)), 1.f, 7.f);
            else if (std::strcmp(n, "NearClipStartCm") == 0)
                g_NearClipStartCm = std::clamp(static_cast<float>(std::atof(val)), 5.f, 100.f);
            else if (std::strcmp(n, "NearClipFullCm") == 0)
                g_NearClipFullCm = std::clamp(static_cast<float>(std::atof(val)), 0.f, 60.f);
            else if (std::strcmp(n, "NearClipMarginCm") == 0)
                g_NearClipMarginCm = std::clamp(static_cast<float>(std::atof(val)), 0.f, 15.f);
            else if (std::strcmp(n, "NearClipHandCm") == 0)
                g_NearClipHandCm = std::clamp(static_cast<float>(std::atof(val)), 0.f, 20.f);
            else if (std::strcmp(n, "NearClipReleaseSec") == 0)
                g_NearClipReleaseSec = std::clamp(static_cast<float>(std::atof(val)), 0.f, 2.f);
            else if (std::strcmp(n, "NearClipStep") == 0)
                g_NearClipStep = std::clamp(static_cast<float>(std::atof(val)), 0.f, 2.f);
            else if (std::strcmp(n, "VrNearZ") == 0)
                g_VrNearZ = static_cast<float>(std::atof(val));
            else if (std::strcmp(n, "CaptionHeight") == 0)
                g_CaptionHeightDeg = std::clamp(static_cast<float>(std::atof(val)), -30.f, 30.f);
            else if (std::strcmp(n, "CaptionScale") == 0)
                g_CaptionScale = std::clamp(static_cast<float>(std::atof(val)), 0.5f, 2.f);
            else if (std::strcmp(n, "VrMagDiscard") == 0)
                ;   // retired 2026-12-29 ("Ejected magazines are lost"): "Ammo in dropped magazines: Pick it up"
            else if (std::strcmp(n, "MagDropItems") == 0)
                g_DroppedMagAmmo = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0) ? 1.f : 0.f;
            else if (std::strcmp(n, "MenuAConfirm") == 0)
                ;   // retired 2026-12-01: A / Cross always clicks the menu item under the pointer
            else if (std::strcmp(n, "ActionGrabAnyTime") == 0)
                g_ActionGrabAnyTime = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WeaponPresetCustom") == 0)
                g_WeaponPresetCustom = val;
            else if (std::strcmp(n, "HudPresetCustom") == 0)
                g_HudPresetCustom = val;
            else if (std::strcmp(n, "MagCaptureEasy") == 0)
                g_MagCaptureEasy = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ChamberPlusOne") == 0)
                g_ChamberPlusOne = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ShotgunTwoShells") == 0)
                g_ShotgunTwoShells = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MagSlideIn") == 0)
                g_MagSlideIn = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "CrossbowLeftHandle") == 0)
                g_CrossbowLeftHandle = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "FastFireAfterReload") == 0)
                g_FastFireAfterReload = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "CrowbarFastRefire") == 0)
                g_CrowbarFastRefire = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "CollisionSearchHands") == 0)
                g_CollisionSearchHands = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "CollisionSearchMs") == 0)
                g_CollisionSearchMs = std::clamp(static_cast<float>(atof(val)), 0.f, 20.f);
            else if (std::strcmp(n, "ShotgunSlamFire") == 0)
                g_ShotgunSlamFire = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GunWeight") == 0 || std::strcmp(n, "GunWeightTwoHand") == 0
                || std::strcmp(n, "GunWeightDroop") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (std::strcmp(n, "GunWeight") == 0 && v >= 0.f && v <= 2.f)
                    g_GunWeight = v;
                else if (std::strcmp(n, "GunWeightTwoHand") == 0 && v >= 1.f && v <= 4.f)
                    g_GunWeightTwoHand = v;
                else if (std::strcmp(n, "GunWeightDroop") == 0 && v >= 0.f && v <= 12.f)
                    g_GunWeightDroop = v;
            }
            else if (std::strcmp(n, "GunWeightCrisp") == 0)
                g_GunWeightCrisp = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GunWeightRecoil") == 0)
                ;   // retired 2026-12-14: recoil always goes through the gun weight spring while weight is on
            else if (std::strcmp(n, "RecoilReturn") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.1f && v <= 1.f)
                    g_RecoilReturn = v;
            }
            else if (std::strcmp(n, "GunPivotGrip") == 0)
                g_GunPivotGrip = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GunWeightLift") == 0)
                g_GunWeightLift = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GunWeightReleaseHold") == 0)
                g_GunWeightReleaseHold = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DynamicHolsterLongSwap") == 0)
                g_DynamicHolsterLongSwap = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "DynamicHolsterSwapSec") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.3f && v <= 3.f)
                    g_DynamicHolsterSwapSec = v;
            }
            else if (std::strcmp(n, "GunWeightReleaseSec") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.25f && v <= 8.f)
                    g_GunWeightReleaseSec = v;
            }
            else if (std::strcmp(n, "MotionSmoothing") == 0)
                g_MotionSmoothing = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HeadsetSmoothing") == 0)
                g_HeadsetSmoothing = static_cast<float>(std::clamp(atoi(val), 0, 2));
            else if (std::strcmp(n, "HelperReadWaitMs") == 0)
            {
                const float v = static_cast<float>(atof(val));
                if (v >= 0.f && v <= 8.f)
                    g_HelperReadWaitMs = v;
            }
            else if (std::strcmp(n, "HelperWaitStopsEarly") == 0)
                g_HelperWaitStopsEarly = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "HelperPhaseMode") == 0)
                g_HelperPhaseMode = atof(val) == 1.0 ? 1.f : 0.f;   // force blocked is for one session only
            else if (std::strcmp(n, "HandoffThread") == 0)
                g_HandoffThread = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "McDupSkip") == 0)
                g_McDupSkip = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MotionSmoothingStrength") == 0)
                g_MotionSmoothingStrength = std::clamp(static_cast<float>(std::atof(val)), 0.f, 1.f);
            else if (std::strcmp(n, "VrReloadGuides") == 0)
                g_VrReloadGuides = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ReloadGuideStrength") == 0)
                g_ReloadGuideStrength = std::clamp(static_cast<float>(std::atof(val)), 0.2f, 2.f);
            else if (std::strcmp(n, "VrUsageHints") == 0)
                g_VrUsageHints = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrReloadHints") == 0)
            {
                // Old name: migrated to VrUsageHints after the config is read.
                g_VrUsageHints = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
                g_OldReloadHintsSeen = true;
            }
            else if (std::strcmp(n, "VrClipHandPose") == 0)
                g_VrClipHandPose = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrClipHandSnap") == 0)
                g_VrClipHandSnap = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "GripApproach") == 0)
            {
                g_GripApproach = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
                if (!s_pistolAutoSeen)
                    g_PistolAutoGrip = g_GripApproach;   // one switch before PistolAutoGrip: off stays off
            }
            else if (std::strcmp(n, "PistolAutoGrip") == 0)
            {
                s_pistolAutoSeen = true;
                g_PistolAutoGrip = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            }
            else if (std::strcmp(n, "VrGunRightHand") == 0)
                g_VrGunRightHand = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrEngineOffHand") == 0)
                g_EngineOffHand = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrStockHandPose") == 0)
                g_VrStockHandPose = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrSatchelHands") == 0)
                g_VrSatchelHands = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrSupportHandLock") == 0)
                g_VrSupportHandLock = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrHandLightRaw") == 0)
                g_VrHandLightRaw = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "VrHandsBlackMesaScale") == 0)
                g_VrHandsBlackMesaScale = static_cast<float>(std::atof(val));
            else if (std::strcmp(n, "DesktopLeftoverRender") == 0)
                g_DesktopLeftoverRender = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "ForceOpenVis") == 0)
                g_ForceOpenVis = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "MaterialPredraw") == 0)
                g_MaterialPredraw = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "StereoBlitGpuFlush") == 0)
                g_StereoBlitGpuFlush = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "OpenXrDeferredPublish") == 0)
                g_OpenXrDeferredPublish = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "OpenXrSlotCoolingMs") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.f && s <= 50.f)
                    g_OpenXrSlotCoolingMs = s;
            }
            else if (std::strcmp(n, "OpenXrMaxPending") == 0)
            {
                const int v = atoi(val);
                if (v >= 1 && v <= 3)
                    g_OpenXrMaxPending = static_cast<uint32_t>(v);
            }
            else if (std::strcmp(n, "ViewmodelScale") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.2f && s <= 1.5f)
                    g_ViewmodelScale = s;
            }
            else if (std::strcmp(n, "HudDistance") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.4f && s <= 4.f)
                    g_HudDistance = s;
            }
            else if (std::strcmp(n, "HudSize") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.4f && s <= 4.f)
                    g_HudSize = s;
            }
            else if (std::strcmp(n, "MenuPanelScale") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.2f && s <= 1.f)
                    g_MenuPanelScale = s;
            }
            else if (std::strcmp(n, "MenuForwardMeters") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.2f && s <= 4.f)
                    g_MenuForwardMeters = s;
            }
            else if (std::strcmp(n, "MenuWidthMeters") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.4f && s <= 4.f)
                    g_MenuWidthMeters = s;
            }
            else if (std::strcmp(n, "MenuHeightOffsetMeters") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= -0.5f && s <= 0.5f)
                    g_MenuHeightOffsetMeters = s;
            }
            else if (std::strcmp(n, "MenuCursorSmoothSec") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.02f && s <= 0.6f)
                    g_MenuCursorSmoothSec = s;
            }
            else if (std::strcmp(n, "HudMaxFov") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 30.f && s <= 90.f)
                    g_HudMaxFov = s;
            }
            else if (std::strcmp(n, "HudDisplayRatio") == 0)
            {
                const float s = static_cast<float>(atof(val));
                if (s >= 0.4f && s <= 1.f)
                    g_HudDisplayRatio = s;
            }
            else if (std::strcmp(n, "ViewmodelDisableMoveBob") == 0)
                g_DisableViewBob = (std::strcmp(val, "true") == 0 || std::strcmp(val, "1") == 0);
            else if (std::strcmp(n, "WorldRenderAtEyeSize") == 0)
            {
                sawWorldEyeSize = true;
                g_WorldEyeSizeOptIn = ParseCfgBool(val, true);
                g_TryOffscreenWorldGrow = g_WorldEyeSizeOptIn;
            }
        }
        // The HUD at the wrists is on by default since 2026-12-29. A file from before it (SaveSettingsPanel always writes the
        // key) with a HUD of the player's own keeps the HUD on the hands.
        if (const auto file = ReadVrConfigValues(); !file.count("VrWristHud") && (file.count("HandHudSize") || file.count("AmmoHudLayout")
                || file.count("AmmoHudScale") || file.count("HudLeadingZeros")))
        {
            g_VrWristHud = false;
            Log("VR config: HUD changed before the wrist HUD was the default: stays on the hands");
        }
        if (!sawAimMarker && (oldCrosshair >= 0 || oldLaserBeam >= 0))
        {
            // Old defaults were marker on + beam on.
            const bool cross = oldCrosshair != 0, beam = oldLaserBeam != 0;
            g_AimMarker = beam ? 3.f : (cross ? 2.f : 0.f);
            Log("VR config: VrCrosshair=%d VrLaserBeam=%d -> AimMarker=%.0f", oldCrosshair, oldLaserBeam, g_AimMarker);
        }
        Log("VR config %ls RenderScale=%.2f TurnSpeed=%.2f snap=%d vm=(%.1f,%.1f,%.1f) touchOx=%.1f tilt=%.1f ipd=%.2f autoQueue=%d multicore=%d aa=%u worldEyeSize=%d key=%s",
            path.c_str(), g_RenderScale, g_TurnSpeed, g_SnapTurning ? 1 : 0,
            g_ViewmodelPosOffsetX, g_ViewmodelPosOffsetY, g_ViewmodelPosOffsetZ,
            g_ViewmodelPosOffsetXTouch,
            g_ControllerPitchTilt, g_IPDScale, g_AutoMatQueueMode ? 1 : 0, g_MulticoreMode ? 1 : 0, g_Msaa,
            g_WorldEyeSizeOptIn ? 1 : 0,
            sawWorldEyeSize ? (g_WorldEyeSizeOptIn ? "true" : "false") : "missing");
        if (!g_WorldEyeSizeOptIn)
        {
            Log("WorldRenderAtEyeSize is off: world RTs stay at the game window and are "
                "upscaled into SteamVR/OpenXR eyes. Raising the SteamVR SS slider will not "
                "add world pixels. Set WorldRenderAtEyeSize=true in that config.txt and restart.");
        }
    }

    // Skip-file names of removed experiments (docs/RETIRED.md). Old installs
    // may still list them; there is nothing left to turn off.
    static bool IsRetiredSkipName(const std::string& name)
    {
        static const char* const kRetired[] = {
            "hmd_swap", "wait_idle", "abs_view", "stereo_copy", "stereo_fov", "steamvr_rt",
            "ff_stereo", "ff_hmdfit", "ff_gbfit", "stereo_vis", "named_bind", "named_l4d",
            "named_eye", "named_push", "hl2vr_eye", "hl2vr_ham", "hl2vr_pixelvis",
            "hl2vr_playercull", "hl2vr_predraw", "hl2vr_proj", "hl2vr_cproj", "hl2vr_neye",
        };
        for (const char* n : kRetired)
        {
            if (name == n)
                return true;
        }
        return false;
    }

    static void ApplySkipName(const std::string& name, const char* via)
    {
        if (IsRetiredSkipName(name))
            return;
        if (name == "hmd_fb")
            g_TryHmdFramebuffer = false;
        else if (name == "hmd_native")
            g_TryHmdNative = false;
        else if (name == "named_rt")
            g_TryNamedRT = false;
        else if (name == "stereo_rv")
            g_TryStereoRV = false;
        else if (name == "menu_vr")
        {
            Log("Ignoring menu_vr skip (%s): empty-map GameUI Submit must stay on",
                via ? via : "skip file");
            return;
        }
        else if (name == "rel_look")
            g_TryRelativeHmdLook = false;
        else if (name == "mat_queue")
        {
            g_TryMatQueue = false;
        }
        else if (name == "hmd_offscreen")
            g_TryOffscreenHmd = false;
        else if (name == "hmd_world")
        {
            // GitHub path: WorldRenderAtEyeSize=true is an explicit retry.
            if (g_WorldEyeSizeOptIn)
            {
                Log("Ignoring hmd_world skip (%s): WorldRenderAtEyeSize=true", via ? via : "skip file");
                return;
            }
            g_TryOffscreenWorldGrow = false;
        }
        else if (name == "hud_overlay")
            g_TryHudOverlay = false;
        else if (name == "vgui_paint")
            g_TryVguiPaint = false;
        else if (name == "gameui")
            g_TryGameUiActivate = false;
        else if (name == "melee_trace")
        {
            // Legacy tip-origin ban. Do not disable the viewmodel-origin
            // TraceRay rewrite (melee_vm). Tip path is gone.
        }
        else if (name == "melee_vm")
            g_TryMeleeTrace = false;
        else if (name == "fl_gbmatch")
            g_TryFlashlightGbMatch = false;
        else if (name == "gb_leftskip")
            g_TryGbLeftSkip = false;
        else if (name == "drawhud")
            g_TryDrawHud = false;
        else if (name == "dme")
            g_TryDme = false;
        else if (name == "msaa")
        {
            g_MsaaAllowed = false;
            g_Msaa = 0;
        }
        else if (name == "ctrl_pose" || name == "ctrl_vm" || name == "vr_gloves"
            || name == "hand_overlay")
        {
            // Overlay after gloves AVed while ctrl_pose was still armed
            // (2026-09-04). That skip-filed tracking and the next launch had
            // no hands or wrist HUD. One-launch sticky only.
            Log("Ignoring %s skip (%s): not a permanent ban",
                name.c_str(), via ? via : "skip file");
            return;
        }
        else
            return;
        Log("Skip %s (%s)", name.c_str(), via ? via : "skip file");
    }

    static void ReadSkipFile(const std::wstring& path)
    {
        FILE* f = nullptr;
        _wfopen_s(&f, path.c_str(), L"r");
        if (!f)
            return;
        char line[128];
        while (fgets(line, sizeof(line), f))
        {
            char* n = line;
            while (*n == ' ' || *n == '\t')
                ++n;
            for (char* p = n; *p; ++p)
            {
                if (*p == '\r' || *p == '\n' || *p == '#')
                {
                    *p = 0;
                    break;
                }
            }
            if (!*n)
                continue;
            // named_rt was persisted because GetBackBufferFormat's vtable slot
            // is wrong on BM, not because CreateNamed crashed. Retry with the
            // verified RVAs. Crash-sticky bmvr_in_named_rt.flag still wins.
            // Named wrap onto HDR leftEye0 died in CSimpleWorldView after
            // three rewritten PushRT(NULL) even at 2560x1440. That skip must
            // not disable double RenderView / HMD-aspect G-buffer.
            if (std::strcmp(n, "hmd_fb") == 0)
            {
                // Matching swapchain still died after LevelInit. 2026-08-17
                // evening: GetScreenSize fix produced RenderView setup=1584,
                // then first stereo left RenderView during spawn crashed.
                // Crash-sticky is cleared without disabling the framebuffer.
                Log("Ignoring hmd_fb skip-file entry (1584 world RV works; stereo wrote height into m_eStereoEye at 0x1C)");
                continue;
            }
            if (std::strcmp(n, "named_rt") == 0)
            {
                Log("Ignoring named_rt skip-file entry (retry CreateNamedEx by RVA)");
                continue;
            }
            // rel_look sticky was left by a WaitGetPoses hang on the Present
            // thread (BeginRisky still set). That hang is not the look copy.
            if (std::strcmp(n, "rel_look") == 0)
            {
                Log("Ignoring rel_look skip-file entry (WaitGetPoses hang, not look)");
                continue;
            }
            // DME BeginRisky was held from createHook until the first gameplay
            // DrawModelExecute. Any later crash (ff_hmdfit, stereo, etc.)
            // persisted `dme` and skipped the bad197a viewmodel yFix/scale/arms
            // hide. Crash-sticky during createHook itself still wins.
            if (std::strcmp(n, "dme") == 0)
            {
                Log("Ignoring dme skip-file entry (startup-wide BeginRisky false-banned viewmodel hook)");
                continue;
            }
            if (std::strcmp(n, "mat_queue") == 0)
            {
                Log("Ignoring mat_queue skip-file entry (other-build policy; own crash-sticky still honored)");
                continue;
            }
            if (std::strcmp(n, "menu_vr") == 0)
            {
                Log("Ignoring menu_vr skip-file entry (retry 2D capture Submit on background*)");
                continue;
            }
            if (std::strcmp(n, "fl_gbmatch") == 0)
            {
                Log("Ignoring fl_gbmatch skip-file entry (other-build policy; own crash-sticky still honored)");
                continue;
            }
            if (std::strcmp(n, "gb_leftskip") == 0)
            {
                Log("Ignoring gb_leftskip skip-file entry (other-build policy; own crash-sticky still honored)");
                continue;
            }
            // Named-RT stereo_rv / named_push deaths. Retry named_l4d.
            if (std::strcmp(n, "stereo_rv") == 0)
            {
                Log("Ignoring stereo_rv skip-file entry (retry L4D2 wrap + null rewrite)");
                continue;
            }
            // Outer L4D2 PushRT(eye) then BM PushRT(NULL,0,0,0,0) died.
            // named_l4d keeps the wrap and rewrites those null PushRTs.
            if (std::strcmp(n, "named_push") == 0)
            {
                Log("Ignoring named_push skip-file entry (retry L4D2 wrap + null rewrite)");
                continue;
            }
            // Rewrite-only (no wrap) was not the L4D2 path. RenderView's
            // prologue GetRT / SetRT(+0x18) restore needs the eye already
            // pushed or it puts the backbuffer back.
            if (std::strcmp(n, "named_bind") == 0)
            {
                Log("Ignoring named_bind skip-file entry (retry framebuffer-sized named RT)");
                continue;
            }
            if (std::strcmp(n, "named_l4d") == 0)
            {
                Log("Ignoring named_l4d skip-file entry (retry framebuffer-sized named RT)");
                continue;
            }
            if (std::strcmp(n, "named_eye") == 0)
            {
                Log("Ignoring named_eye skip-file entry (named PushRT wrap is off; HMD-aspect G-buffer retry)");
                continue;
            }
            ApplySkipName(n, "bmvr_skip.txt");
        }
        fclose(f);
    }

    void PersistSkip(const char* name, const char* reason)
    {
        if (!name || !name[0])
            return;
        ApplySkipName(name, reason);

        std::string existing;
        FILE* f = nullptr;
        _wfopen_s(&f, SkipPath().c_str(), L"r");
        if (f)
        {
            char buf[1024];
            while (fgets(buf, sizeof(buf), f))
                existing += buf;
            fclose(f);
        }
        if (existing.find(name) != std::string::npos)
            return;

        char line[256];
        snprintf(line, sizeof(line), "%s\n", name);
        WriteUtf8File(SkipPath(), line, true);
        WriteUtf8File(ModuleDir() + L"\\bmvr_skip.txt", line, true);
        if (reason)
            Log("Disabled '%s' for later launches too (%s); delete bmvr_skip.txt next to bms.exe to retry it",
                name, reason);
    }

    void SetDllModule(HMODULE module)
    {
        g_Module = module;
    }

    HMODULE DllModule()
    {
        return g_Module;
    }

    void Log(const char* fmt, ...)
    {
        char buf[1024];
        va_list args;
        va_start(args, fmt);
        vsnprintf(buf, sizeof(buf), fmt, args);
        va_end(args);

        std::lock_guard<std::mutex> lock(g_LogMutex);
        // One OutputDebugString per line, not three: each call raises
        // DBG_PRINTEXCEPTION_C through the kernel and probes the DBWin mutex
        // even with no debugger attached (tens of microseconds apiece).
        char dbg[1040];
        snprintf(dbg, sizeof(dbg), "[BMVR] %s\n", buf);
        OutputDebugStringA(dbg);
        printf("%s", dbg);

        // Persistent append handles + batched flush. Opening/flushing every
        // line on the render thread was a stutter source during compositor
        // spirals (OpenCode 2026-08-24).
        static std::wstring exeLog;
        static std::wstring modLog;
        static FILE* s_exe = nullptr;
        static FILE* s_mod = nullptr;
        static DWORD s_lastFlush = 0;
        static int s_unflushed = 0;
        if (exeLog.empty())
        {
            exeLog = LogFilePath();
            modLog = ModuleDir() + L"\\bmvr_log.txt";
        }
        static std::string exeLogN;
        static std::string modLogN;
        if (exeLogN.empty())
        {
            auto narrow = [](const std::wstring& w) {
                std::string s;
                if (!w.empty())
                {
                    int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
                    if (n > 1)
                    {
                        s.resize(static_cast<size_t>(n - 1));
                        WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, &s[0], n - 1, nullptr, nullptr);
                    }
                }
                return s;
            };
            exeLogN = narrow(exeLog);
            modLogN = narrow(modLog);
        }
        // Each process start replaces the log so a tester can send the whole
        // file. Append mode stacked old launches; testers always pasted the header.
        if (!s_exe)
            s_exe = _fsopen(exeLogN.c_str(), "wb", _SH_DENYNO);
        if (s_exe)
        {
            fputs(buf, s_exe);
            fputc('\n', s_exe);
        }
        if (_stricmp(exeLogN.c_str(), modLogN.c_str()) != 0)
        {
            if (!s_mod)
                s_mod = _fsopen(modLogN.c_str(), "wb", _SH_DENYNO);
            if (s_mod)
            {
                fputs(buf, s_mod);
                fputc('\n', s_mod);
            }
        }
        ++s_unflushed;
        const DWORD nowMs = GetTickCount();
        const bool crashBoundary = strstr(buf, "Stereo HMD-fb") != nullptr
            || strstr(buf, "Stereo frame pose latch") != nullptr
            || strstr(buf, "first controller") != nullptr
            || strstr(buf, "ctrl_vm") != nullptr
            || strstr(buf, "VR gloves") != nullptr
            || strstr(buf, "controller poses") != nullptr
            || strstr(buf, "Controller tracking") != nullptr
            || strstr(buf, "Skip hand overlay") != nullptr
            || strstr(buf, "Hand overlay") != nullptr
            || strstr(buf, "Hand markers done") != nullptr
            || strstr(buf, "GameUI dismissed") != nullptr
            || strstr(buf, "HMD-fb pass-through") != nullptr
            || strstr(buf, "Viewmodel DME") != nullptr
            || strstr(buf, "offscreen native") != nullptr
            || strstr(buf, "CopyRTEx clip") != nullptr
            || strstr(buf, "BMVR-CRASH") != nullptr
            || strstr(buf, "WM_ACTIVATEAPP") != nullptr;
        if (crashBoundary || s_unflushed >= 16 || (s_unflushed > 0 && nowMs - s_lastFlush >= 500))
        {
            if (s_exe)
                fflush(s_exe);
            if (s_mod)
                fflush(s_mod);
            s_unflushed = 0;
            s_lastFlush = nowMs;
        }
    }

    static void WriteHeartbeat()
    {
        char buf[256];
        snprintf(buf, sizeof(buf), "stage=%s pid=%lu tick=%lu\n",
            g_Stage, GetCurrentProcessId(), GetTickCount());
        WriteUtf8File(ExeDir() + L"\\bmvr_heartbeat.txt", buf, false);
    }

    void SetStage(const char* stage)
    {
        if (!stage)
            return;
        strncpy_s(g_Stage, stage, _TRUNCATE);
        WriteHeartbeat();
    }

    static DWORD WINAPI WatchdogThread(LPVOID)
    {
        Sleep(200);
        while (true)
        {
            WriteHeartbeat();
            Sleep(500);
        }
        return 0;
    }

    void StartWatchdog()
    {
        if (g_WatchdogStarted)
            return;
        g_WatchdogStarted = true;
        CreateThread(nullptr, 0, WatchdogThread, nullptr, 0, nullptr);
    }

    static void ReadStackDwords(DWORD esp, DWORD* out, int count)
    {
        for (int i = 0; i < count; ++i)
            out[i] = 0;
        if (esp < 0x10000)
            return;
        const DWORD* stk = reinterpret_cast<const DWORD*>(static_cast<uintptr_t>(esp));
        for (int i = 0; i < count; ++i)
        {
            DWORD v = 0;
            BMVR_TRY
            {
                v = stk[i];
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                break;
            }
            out[i] = v;
        }
    }

    static LONG CALLBACK CrashVectored(PEXCEPTION_POINTERS info)
    {
        if (!info || !info->ExceptionRecord || !info->ContextRecord)
            return EXCEPTION_CONTINUE_SEARCH;
        const DWORD code = info->ExceptionRecord->ExceptionCode;
        // OutputDebugString raises 0x40010005/6 with no debugger. Logging
        // from this handler while Log() holds g_LogMutex deadlocked startup
        // at dll_attach (2026-09-09). Only dump NT error-severity faults.
        if ((code & 0xF0000000) != 0xC0000000)
            return EXCEPTION_CONTINUE_SEARCH;
        if (code == EXCEPTION_BREAKPOINT || code == EXCEPTION_SINGLE_STEP
            || code == EXCEPTION_GUARD_PAGE)
            return EXCEPTION_CONTINUE_SEARCH;
        static volatile LONG once = 0;
        if (InterlockedCompareExchange(&once, 1, 0) != 0)
            return EXCEPTION_CONTINUE_SEARCH;

        void* addr = info->ExceptionRecord->ExceptionAddress;
#ifdef _M_IX86
        const DWORD eip = info->ContextRecord->Eip;
        const DWORD esp = info->ContextRecord->Esp;
        const DWORD eax = info->ContextRecord->Eax;
        const DWORD ecx = info->ContextRecord->Ecx;
        const DWORD edx = info->ContextRecord->Edx;
        const DWORD esi = info->ContextRecord->Esi;
        const DWORD edi = info->ContextRecord->Edi;
        const DWORD ebp = info->ContextRecord->Ebp;
#else
        const DWORD eip = static_cast<DWORD>(info->ContextRecord->Rip);
        const DWORD esp = 0;
        const DWORD eax = 0, ecx = 0, edx = 0, esi = 0, edi = 0, ebp = 0;
#endif
        char base[64] = "?";
        DWORD off = 0;
        HMODULE mod = nullptr;
        if (addr && GetModuleHandleExA(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                static_cast<LPCSTR>(addr), &mod) && mod)
        {
            char path[MAX_PATH]{};
            GetModuleFileNameA(mod, path, MAX_PATH);
            const char* slash = strrchr(path, '\\');
            const char* name = slash ? slash + 1 : path;
            strncpy_s(base, name, _TRUNCATE);
            off = static_cast<DWORD>(reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(mod));
        }

        DWORD stk[8]{};
#ifdef _M_IX86
        ReadStackDwords(esp, stk, 8);
#else
        (void)esp;
#endif
        char body[1600];
        int n = snprintf(body, sizeof(body),
            "BMVR-CRASH code%08X tid=%08lX fault=%p eip=%s+%08X raw=%08X tick=%lu stage=%s\n"
            "  eax=%08X ecx=%08X edx=%08X esi=%08X edi=%08X ebp=%08X esp=%08X\n",
            code, GetCurrentThreadId(), addr, base, off, eip, GetTickCount(), g_Stage,
            eax, ecx, edx, esi, edi, ebp, esp);
        for (int i = 0; i < 8 && n > 0 && n < static_cast<int>(sizeof(body)) - 40; ++i)
        {
            n += snprintf(body + n, sizeof(body) - static_cast<size_t>(n),
                "  stk+%08X=%08X\n", i * 4, stk[i]);
        }
        WriteUtf8File(ExeDir() + L"\\bmvr_crash.txt", body, false);
        return EXCEPTION_CONTINUE_SEARCH;
    }

    static void InstallCrashHandler()
    {
        static bool s_once;
        if (s_once)
            return;
        s_once = true;
        // Continue handler runs after frame __try/__except. First-chance VEH
        // dumped caught AVs in SehCopyAndFixViewmodelMatrices and consumed the
        // once-flag so a later real fault was silent (2026-09-09).
        AddVectoredContinueHandler(1, CrashVectored);
    }

    static void ConsumeIfStuck(const wchar_t* name, bool& enabled, const char* key, const char* label, bool persist = true)
    {
        bool stuck = false;
        for (const auto& dir : FlagDirs())
        {
            const std::wstring path = dir + L"\\bmvr_in_" + name + L".flag";
            if (!FileExists(path))
                continue;
            stuck = true;
            DeleteFileW(path.c_str());
        }
        if (!stuck)
            return;
        enabled = false;
        if (persist)
        {
            PersistSkip(key, "previous launch died while trying it");
            Log("Disabled %s: previous launch died while trying it", label);
        }
        else
            Log("Disabled %s this launch only (previous launch died; not skip-filed)", label);
    }

    static float FamilyControllerPitchTilt(uint32_t controllerFamily)
    {
        switch (L4D2VR_ControllerFamilyPoseTuning(controllerFamily))
        {
        case L4D2VR_OPENXR_CONTROLLER_FAMILY_TOUCH:
            return g_ControllerPitchTiltTouch;
        case L4D2VR_OPENXR_CONTROLLER_FAMILY_KNUCKLES:
            return g_ControllerPitchTiltIndex;
        case L4D2VR_OPENXR_CONTROLLER_FAMILY_VIVE:
            return g_ControllerPitchTiltVive;
        case L4D2VR_OPENXR_CONTROLLER_FAMILY_HP_G2:
        default:
            return g_ControllerPitchTilt;
        }
    }

    bool FingerTracking(uint32_t controllerFamily)
    {
        return g_FingerTracking >= 1.5f || (g_FingerTracking >= 0.5f
            && (controllerFamily == L4D2VR_OPENXR_CONTROLLER_FAMILY_KNUCKLES || controllerFamily == L4D2VR_OPENXR_CONTROLLER_FAMILY_FRAME));
    }

    bool FreeCrowbar(uint32_t controllerFamily)
    {
        return g_FreeCrowbar >= 1.5f || (g_FreeCrowbar >= 0.5f && (controllerFamily == L4D2VR_OPENXR_CONTROLLER_FAMILY_FRAME
            || controllerFamily == L4D2VR_OPENXR_CONTROLLER_FAMILY_KNUCKLES));
    }

    bool FrameGunFit(uint32_t controllerFamily)
    {
        return g_FrameGunFitOn && controllerFamily == L4D2VR_OPENXR_CONTROLLER_FAMILY_FRAME;
    }

    float EffectiveControllerPitchTilt(uint32_t controllerFamily)
    {
        // The per-family tilt matches each controller's shape; the player's
        // own preference (menu / GunPitchOffset) comes on top.
        return FamilyControllerPitchTilt(controllerFamily) + g_GunPitchOffset;
    }

    void EffectiveVrHandsPoseOffset(uint32_t controllerFamily, float& x, float& y, float& z)
    {
        x = g_VrHandsPoseOffX;
        y = g_VrHandsPoseOffY;
        z = g_VrHandsPoseOffZ;
        if (L4D2VR_ControllerFamilyPoseTuning(controllerFamily) == L4D2VR_OPENXR_CONTROLLER_FAMILY_TOUCH)
        {
            x += g_VrHandsTouchOffX;
            y += g_VrHandsTouchOffY;
            z += g_VrHandsTouchOffZ;
        }
    }

    bool IsBlueShift()
    {
        return g_IsBlueShift;
    }

    bool IsAzureSheep()
    {
        return g_IsAzureSheep;
    }

    bool IsBmMilitary()
    {
        return g_IsBmMilitary;
    }

    bool IsAzureSheepReborn()
    {
        return g_IsAzureSheepReborn;
    }

    bool ModArmRig()
    {
        return g_IsBlueShift || g_IsAzureSheep || g_IsBmMilitary;
    }

    bool UseBlueHud()
    {
        return g_IsBlueShift || g_IsAzureSheep;
    }

    static bool PathLeafEquals(const wchar_t* tok, const wchar_t* name)
    {
        if (!tok || !tok[0] || !name || !name[0])
            return false;
        const wchar_t* leaf = tok;
        for (const wchar_t* p = tok; *p; ++p)
        {
            if (*p == L'/' || *p == L'\\')
                leaf = p + 1;
        }
        return _wcsicmp(leaf, name) == 0;
    }

    static std::wstring g_GameDirPath;  // folder of the running game, set by DetectCampaignSession

    std::wstring GameDirPath()
    {
        return g_GameDirPath.empty() ? ExeDir() + L"\\bms" : g_GameDirPath;
    }

    std::wstring StockGameDirPath()
    {
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring full(path);
        const size_t slash = full.find_last_of(L"\\/");
        return (slash == std::wstring::npos ? std::wstring(L".") : full.substr(0, slash)) + L"\\bms";
    }

    static void DetectCampaignSession()
    {
        g_IsBlueShift = false;
        g_IsAzureSheep = false;
        g_IsAzureSheepReborn = false;
        g_IsBmMilitary = false;
        const wchar_t* p = GetCommandLineW();
        if (!p)
            return;
        wchar_t tok[MAX_PATH]{};
        auto nextTok = [&]() -> bool {
            while (*p == L' ' || *p == L'\t')
                ++p;
            if (!*p)
                return false;
            size_t n = 0;
            if (*p == L'"')
            {
                ++p;
                while (*p && *p != L'"' && n + 1 < MAX_PATH)
                    tok[n++] = *p++;
                if (*p == L'"')
                    ++p;
            }
            else
            {
                while (*p && *p != L' ' && *p != L'\t' && n + 1 < MAX_PATH)
                    tok[n++] = *p++;
            }
            tok[n] = 0;
            return true;
        };
        if (!nextTok())
            return;
        while (nextTok())
        {
            if (_wcsicmp(tok, L"-game") != 0)
                continue;
            if (!nextTok())
                return;
            // -game is a folder name next to bms.exe (bms, or a link a mod's gamelink.bat made) or a full
            // path: the addon list hands workshop addons over by their own folder.
            {
                std::wstring dir(tok);
                while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/'))
                    dir.pop_back();
                const bool absolute = dir.find(L':') != std::wstring::npos
                    || (dir.size() > 1 && (dir[0] == L'\\' || dir[0] == L'/'));
                g_GameDirPath = absolute ? dir : ExeDir() + L"\\" + dir;
                Log("Game folder: %ls", g_GameDirPath.c_str());
            }
            if (PathLeafEquals(tok, L"bshift"))
            {
                g_IsBlueShift = true;
                Log("Blue Shift session (-game bshift)");
                return;
            }
            if (PathLeafEquals(tok, L"asheep"))
            {
                g_IsAzureSheep = true;
                Log("Azure Sheep session (-game asheep)");
                return;
            }
            if (PathLeafEquals(tok, L"bmmilitary"))
            {
                g_IsBmMilitary = true;
                Log("Black Mesa: Military session (-game bmmilitary)");
                return;
            }
            if (PathLeafEquals(tok, L"asheep_reborn"))
            {
                g_IsAzureSheep = true;
                g_IsAzureSheepReborn = true;
                Log("Azure Sheep: Reborn session (-game asheep_reborn)");
                return;
            }
        }
    }

    uint32_t NormalizeMsaa(int samples)
    {
        if (samples == 1)
            return 2;
        if (samples == 2 || samples == 4 || samples == 8 || samples == 16)
            return static_cast<uint32_t>(samples);
        return 0;
    }

    // The folder bms.exe is in, also in a test run (ExeDir() is then the test folder).
    static std::wstring GameDir()
    {
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring full(path);
        const size_t slash = full.find_last_of(L"\\/");
        return slash == std::wstring::npos ? L"." : full.substr(0, slash);
    }

    // "<buildid> <engine.dll size>": the game build, from Steam's manifest when it is readable.
    static std::string CurrentGameBuildId()
    {
        std::string id = "unknown";
        FILE* f = nullptr;
        _wfopen_s(&f, (GameDir() + L"\\..\\..\\appmanifest_362890.acf").c_str(), L"r");
        if (f)
        {
            char line[256];
            while (fgets(line, sizeof(line), f))
            {
                const char* k = std::strstr(line, "\"buildid\"");
                if (!k)
                    continue;
                int build = 0;
                if (sscanf_s(k + 9, " \"%d\"", &build) == 1)
                    id = std::to_string(build);
                break;
            }
            fclose(f);
        }
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (GetFileAttributesExW((GameDir() + L"\\bin\\engine.dll").c_str(), GetFileExInfoStandard, &info))
            id += " " + std::to_string(info.nFileSizeLow);
        return id;
    }

    unsigned BuildId()
    {
        const auto* base = reinterpret_cast<const unsigned char*>(&__ImageBase);
        return reinterpret_cast<const IMAGE_NT_HEADERS*>(base + __ImageBase.e_lfanew)->FileHeader.TimeDateStamp;
    }

    // Skip entries and crash flags record what died on one mod and game build. After either changes they say nothing
    // (a wrong-version install would disable features for good), so move them aside and start clean. Runs before the
    // skip file is read. A first run with no stamp counts as a change.
    static void ClearSkipsOnBuildChange()
    {
        char build[16];
        sprintf_s(build, "%08X", BuildId());
        const std::string want = std::string("mod ") + BMVR_COMMIT + " " + build + " game " + CurrentGameBuildId();
        const std::wstring stampPath = GameDir() + L"\\bmvr_build_stamp.txt";
        std::string have;
        FILE* f = nullptr;
        _wfopen_s(&f, stampPath.c_str(), L"r");
        if (f)
        {
            char buf[256]{};
            if (fgets(buf, sizeof(buf), f))
                have = buf;
            fclose(f);
            while (!have.empty() && (have.back() == '\n' || have.back() == '\r'))
                have.pop_back();
        }
        if (have == want)
            return;
        int moved = 0;
        const auto moveAside = [&moved](const std::wstring& path) {
            const std::wstring old = path + L".old";
            DeleteFileW(old.c_str());
            if (MoveFileW(path.c_str(), old.c_str()))
                ++moved;
        };
        std::vector<std::wstring> dirs = FlagDirs();
        dirs.push_back(GameDir());
        dirs.push_back(GameDir() + L"\\bin");
        dirs.push_back(ModuleDir());
        std::sort(dirs.begin(), dirs.end());
        dirs.erase(std::unique(dirs.begin(), dirs.end()), dirs.end());
        for (const auto& dir : dirs)
        {
            moveAside(dir + L"\\bmvr_skip.txt");
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW((dir + L"\\bmvr_in_*.flag").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE)
                continue;
            do
                moveAside(dir + L"\\" + fd.cFileName);
            while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        DeleteFileW(stampPath.c_str());
        WriteUtf8File(stampPath, want.c_str(), true);
        Log("Build changed (was '%s', now '%s'): moved %d skip/crash files aside as .old", have.c_str(), want.c_str(), moved);
    }

    void InitFromDisk()
    {
        if (g_Inited)
            return;
        g_Inited = true;
        InstallCrashHandler();
        StartWatchdog();
        DetectCampaignSession();
        CapturePanelDefaults();   // before config.txt: the panel saves only values that differ
        ReadUserConfig(ExeDir() + L"\\VR\\config.txt");
        // Old grab-zone switches (user 2026-11-19: one row per zone, Off as a
        // choice): off = those zones off. Written once, old keys dropped.
        if (g_OldGestureKeysSeen)
        {
            std::vector<std::pair<std::string, std::string>> set;
            auto off = [&](float& f, const char* key) {
                f = -1.f;
                set.emplace_back(key, "-1");
            };
            if (!g_ShoulderGestures)
            {
                off(g_GestureLeft[kGestureShoulderLeft], kGestureLeftKeys[kGestureShoulderLeft]);
                off(g_GestureRight[kGestureShoulderLeft], kGestureRightKeys[kGestureShoulderLeft]);
                off(g_GestureRight[kGestureShoulderRight], kGestureRightKeys[kGestureShoulderRight]);
            }
            if (!g_HipGestures)
            {
                off(g_GestureRight[kGestureHipRight], kGestureRightKeys[kGestureHipRight]);
                off(g_GestureRight[kGestureHipLeft], kGestureRightKeys[kGestureHipLeft]);
            }
            const bool ok = WriteVrConfigValues(set, { "ShoulderGestures", "HipGestures" });
            Log("Grab zones: old ShoulderGestures=%d HipGestures=%d migrated (%zu value%s), %s",
                g_ShoulderGestures ? 1 : 0, g_HipGestures ? 1 : 0, set.size(), set.size() == 1 ? "" : "s", ok ? "ok" : "FAILED");
        }
        // Old VrHolsterDynamic switch (user 2026-11-23: Dynamic is a choice per
        // zone now): on = every weapon zone that is on becomes Dynamic, keeping
        // its weapon. Written once, old key dropped.
        if (g_OldHolsterDynamicSeen)
        {
            std::vector<std::pair<std::string, std::string>> set;
            if (g_VrHolsterDynamic)
                for (int z = 0; z < kGestureWeaponZoneCount; ++z)
                {
                    const int w = static_cast<int>(std::lround(g_GestureRight[z]));
                    if (w < 0 || w >= kGestureWeaponCount)
                        continue;
                    g_GestureRight[z] = static_cast<float>(kGestureDynamic);
                    g_GestureDyn[z] = static_cast<float>(w);
                    set.emplace_back(kGestureRightKeys[z], std::to_string(kGestureDynamic));
                    set.emplace_back(kGestureDynKeys[z], std::to_string(w));
                }
            const bool ok = WriteVrConfigValues(set, { "VrHolsterDynamic" });
            Log("Grab zones: old VrHolsterDynamic=%d migrated (%zu value%s), %s", g_VrHolsterDynamic ? 1 : 0,
                set.size(), set.size() == 1 ? "" : "s", ok ? "ok" : "FAILED");
        }
        // VrReloadHints became VrUsageHints (2026-11-26: hints beyond reloads).
        // config.txt keeps only non-defaults, so the new key is written only when off.
        if (g_OldReloadHintsSeen)
        {
            std::vector<std::pair<std::string, std::string>> set;
            if (!g_VrUsageHints)
                set.emplace_back("VrUsageHints", "false");
            const bool ok = WriteVrConfigValues(set, { "VrReloadHints" });
            Log("Usage hints: old VrReloadHints=%d migrated to VrUsageHints, %s", g_VrUsageHints ? 1 : 0, ok ? "ok" : "FAILED");
        }
        // Panel rows removed in the 2026-11-19 review: their values are fixed
        // at the defaults, whatever an older config.txt still says.
        g_PhysicalLadderSmooth = true;
        g_VrHandsGunGripRight = 1.2f;
        g_VrHandsGunGripUp = 0.f;
        g_VrHandsGunGripForward = 0.f;
        g_VrGmanGesture = true;
        g_VrMagReload = true;            // manual reloads = the Physical weapons switch itself
        g_VrStockHandPose = true;        // support hand pose + lock and satchel hands:
        g_VrSupportHandLock = true;      // always on, beta switch or not
        g_VrSatchelHands = true;
        g_ScopeFollowsGun = true;
        g_ScopeRaiseToZoom = true;
        g_FxaaApply = true;              // stock FXAA = the "Stock" preset
        g_ParticleLevel = true;
        g_SpriteLevel = true;
        g_ScopeMonoZoom = true;
        g_VrHandLightRaw = false;
        g_TitleLevel = true;
        // Old switches that picked button defaults become mappings, once
        // (user, 2026-11-18: one place to change a button). Kept while the
        // fixed layout is in use (ButtonMapping=false), which still reads them.
        if (g_LegacyBindKeysSeen && g_ButtonMapping)
        {
            std::vector<std::pair<std::string, std::string>> set;
            MigrateLegacyBindSettings(g_FlashlightOnSquare, g_SettingsTriangleHold, g_CrouchStickHold, g_SprintToggle, set);
            const std::vector<std::string> drop = { "FlashlightOnSquare", "SettingsTriangleHold", "CrouchStickHold", "SprintToggle" };
            const bool ok = WriteVrConfigValues(set, drop);
            Log("Button map: old button switches migrated (%zu mapping%s), removed from config.txt: %s",
                set.size(), set.size() == 1 ? "" : "s", ok ? "ok" : "FAILED");
        }
        // LeftHandedControls (default on) read the binds from the other
        // controller while LeftHanded was on. Retired 2026-12-01 for the
        // "Left-handed" bind preset: those players get their (mirrored) binds
        // written on the physical controllers + the right move stick, once.
        // Only an explicit LeftHandedControls=true: the migration removes the
        // key, so "absent" re-mirrored the binds and reset the move stick on
        // every launch (tester report 2026-12-07). Old left-handed players
        // without the key pick the Left-handed preset once.
        if (g_ButtonMapping && g_LeftHanded && g_OldLeftHandedControls > 0)
        {
            std::vector<std::pair<std::string, std::string>> set;
            std::vector<std::string> drop = { "LeftHandedControls" };
            MigrateMirroredControls(set, drop);
            // Only the slots that differ from the defaults are written.
            const bool ok = WriteVrConfigValues(set, drop);
            Log("Left-handed: mirrored controls (LeftHandedControls=true) migrated to physical binds (%zu key%s), %s",
                set.size(), set.size() == 1 ? "" : "s", ok ? "ok" : "FAILED");
        }
        else if (g_OldLeftHandedControls >= 0)
        {
            const bool ok = WriteVrConfigValues({}, { "LeftHandedControls" });
            Log("Left-handed: retired LeftHandedControls=%d removed from config.txt, binds unchanged, %s",
                g_OldLeftHandedControls, ok ? "ok" : "FAILED");
        }
        // Walk direction renumbered (user 2026-12-15: Head / Move hand for players, Body / Turn only
        // developer options): WalkDirection -> WalkDir, once.
        if (s_oldWalkDirection)
        {
            std::vector<std::pair<std::string, std::string>> set;
            if (g_WalkDirection != 0.f)
                set.emplace_back("WalkDir", std::to_string(static_cast<int>(g_WalkDirection + 0.5f)));
            const bool ok = WriteVrConfigValues(set, { "WalkDirection" });
            Log("Walk direction: old WalkDirection migrated to WalkDir=%d, %s", static_cast<int>(g_WalkDirection + 0.5f), ok ? "ok" : "FAILED");
        }
        // Physical* on/off + "Use button too" became one three-way row each (2026-12-23).
        if (std::any_of(std::begin(s_oldBy), std::end(s_oldBy), [](int v) { return v >= 0; })
            || std::any_of(std::begin(s_oldAlso), std::end(s_oldAlso), [](int v) { return v >= 0; }))
        {
            struct { float* by; const char* key; int also; } rows[5] = { { &g_LaddersBy, "LaddersBy", s_oldAlso[0] },
                { &g_ValvesBy, "ValvesBy", s_oldAlso[1] }, { &g_LeversBy, "LeversBy", s_oldAlso[1] },
                { &g_DoorsBy, "DoorsBy", s_oldAlso[2] }, { &g_ButtonsBy, "ButtonsBy", -1 } };
            std::vector<std::pair<std::string, std::string>> set;
            for (int i = 0; i < 5; ++i)
            {
                const float def = *rows[i].by;
                if (s_oldBy[i] == 0)
                    *rows[i].by = 2.f;
                else if (rows[i].also > 0)
                    *rows[i].by = 1.f;
                if (*rows[i].by != def)
                    set.emplace_back(rows[i].key, std::to_string(static_cast<int>(*rows[i].by)));
            }
            const bool ok = WriteVrConfigValues(set, { "PhysicalLadders", "PhysicalValves", "PhysicalLevers", "PhysicalDoors",
                "PhysicalSmallButtons", "PhysicalXenLevers", "XenLeversBy", "LadderStickClimb", "ValveUseButton", "DoorUseButton" });
            Log("Physical interactions: old on/off keys migrated: ladders %g, valves %g, levers %g, doors %g, buttons %g (0 by hand, 1 both, 2 the game's way), %s",
                g_LaddersBy, g_ValvesBy, g_LeversBy, g_DoorsBy, g_ButtonsBy, ok ? "ok" : "FAILED");
        }
        if (s_oldVents >= 0)
        {
            std::vector<std::pair<std::string, std::string>> set;
            if (s_oldVents == 0)
            {
                g_SmashBy = 0.f;
                set.emplace_back("SmashBy", "0");
            }
            const bool ok = WriteVrConfigValues(set, { "PhysicalVents" });
            Log("Smash vents and glass: old vents switch (%d) migrated to %g, %s", s_oldVents, g_SmashBy, ok ? "ok" : "FAILED");
        }
        MigrateShippedUserConfig(ExeDir() + L"\\VR\\config.txt");   // after the key migrations above
        g_FoveatedAtStart = g_Foveated > 0.f;
        ClearSkipsOnBuildChange();
        ReadSkipFile(SkipPath());
        ReadSkipFile(ModuleDir() + L"\\bmvr_skip.txt");
        ConsumeIfStuck(L"msaa", g_MsaaAllowed, "msaa", "HL2VR scene MSAA");
        if (!g_MsaaAllowed)
            g_Msaa = 0;
        ConsumeIfStuck(L"hmd_native", g_TryHmdNative, "hmd_native", "L4D2VR recommended G-buffer size");
        // Last launch: 8 pass-through 1584 RenderViews (zNear=7) succeeded,
        // then stereo wrote 1440 into CViewSetup+0x1C (m_eStereoEye on BM).
        // RenderView indexes this+0x744 by that field. Do not disable hmd_fb.
        for (const auto& dir : FlagDirs())
            DeleteFileW((dir + L"\\bmvr_in_hmd_fb.flag").c_str());
        ConsumeIfStuck(L"named_rt", g_TryNamedRT, "named_rt", "MaterialSystem named eye RTs");
        // 2026-08-16 hang persist-skipped this. Skip-file is already ignored.
        // 2026-09-03: BeginRisky stayed armed until LevelInit, so quitting (or
        // an install killing bms.exe) from GameUI left bmvr_in_menu_vr.flag.
        // Next launch then set menuVR=0, createdRT=0, helper submitted=0,
        // HMD black. Do not ConsumeIfStuck — retry 2D capture every launch.
        for (const auto& dir : FlagDirs())
            DeleteFileW((dir + L"\\bmvr_in_menu_vr.flag").c_str());
        Log("Ignoring menu_vr crash-sticky (empty-map GameUI Submit must stay on)");
        // First gameplay RenderView BeginRisky(rel_look) then DME/FindMaterial
        // died (2026-08-19). That is not the look copy. Same as skip-file ignore.
        for (const auto& dir : FlagDirs())
            DeleteFileW((dir + L"\\bmvr_in_rel_look.flag").c_str());
        // Skip-file mat_queue is ignored. Do not PersistSkip a leftover flag
        // from an EndFrame/gbmatch death — that false-bans SetThreadMode.
        for (const auto& dir : FlagDirs())
            DeleteFileW((dir + L"\\bmvr_in_mat_queue.flag").c_str());
        // WorldRenderAtEyeSize keeps private eyes at recommended size.
        // Predraw's dummy DrawScreenSpaceRectangle AV'd after the first
        // stereo pair (2026-09-05, shaderapidx9+412FF eip=0) while
        // hmd_offscreen was still armed for 120 frames. That leftover
        // flag dropped the next launch onto HWND 2560 gbmatch (worldMatch=0,
        // eyes 1584). Same class as hmd_world leftover — ignore the sticky.
        if (g_WorldEyeSizeOptIn)
        {
            for (const auto& dir : FlagDirs())
                DeleteFileW((dir + L"\\bmvr_in_hmd_offscreen.flag").c_str());
            Log("Ignoring hmd_offscreen crash-sticky (WorldRenderAtEyeSize; predraw false-banned eyes)");
        }
        else
        {
            ConsumeIfStuck(L"hmd_offscreen", g_TryOffscreenHmd, "hmd_offscreen",
                "offscreen HMD eyes + gameplay FullFrame/G-buffer grow", false);
        }
        // WorldRenderAtEyeSize is an explicit config opt-in. Do not treat a
        // leftover in-progress flag as a miss: an install killing bms.exe
        // mid-stereo left this flag and the next launch drew the HWND into
        // the eyes (soft 16:9 stretch). Revert with the config key.
        for (const auto& dir : FlagDirs())
            DeleteFileW((dir + L"\\bmvr_in_hmd_world.flag").c_str());
        ConsumeIfStuck(L"hud_overlay", g_TryHudOverlay, "hud_overlay", "L4D2VR SteamVR HUD overlay");
        ConsumeIfStuck(L"vgui_paint", g_TryVguiPaint, "vgui_paint", "VGui_Paint redirect onto bmvrHUD");
        ConsumeIfStuck(L"gameui", g_TryGameUiActivate, "gameui", "gameui_activate from engine thread");
        // Tip-origin rewrite crash-stickied as melee_trace. Viewmodel-origin
        // rewrite (L4D2 adaptation) uses a fresh sticky key so the tip ban
        // does not permanently disable the researched path.
        ConsumeIfStuck(L"melee_vm", g_TryMeleeTrace, "melee_vm",
            "crowbar TraceRay viewmodel-origin rewrite");
        // Skip-file already ignores fl_gbmatch. ConsumeIfStuck still disabled
        // it from leftover bmvr_in_fl_gbmatch.flag (BeginRisky held when the
        // first simulator pair died). Next launch then double-RVed 1280 into
        // a 2560 G-buffer and died in DRAWHUD (2026-09-09). Same class as
        // hmd_world leftover — do not disable the HWND lock.
        for (const auto& dir : FlagDirs())
            DeleteFileW((dir + L"\\bmvr_in_fl_gbmatch.flag").c_str());
        Log("Ignoring fl_gbmatch crash-sticky (HWND blit when eyes fit in the window)");
        ConsumeIfStuck(L"gb_leftskip", g_TryGbLeftSkip, "gb_leftskip",
            "skip leftover 16:9 main under gbmatch");
        for (const auto& dir : FlagDirs())
            DeleteFileW((dir + L"\\bmvr_in_drawhud.flag").c_str());
        Log("Ignoring drawhud crash-sticky (third HWND HUD pass after small-eye stereo)");
        ConsumeIfStuck(L"ctrl_pose", g_TryCtrlPose, "ctrl_pose",
            "first OpenXR/OpenVR controller pose apply", false);
        ConsumeIfStuck(L"ctrl_vm", g_TryCtrlVm, "ctrl_vm",
            "CalcViewModelView controller hard-lock", false);
        ConsumeIfStuck(L"vr_gloves", g_TryVrGloves, "vr_gloves",
            "GLB glove draw into stereo eyes", false);
        ConsumeIfStuck(L"hand_overlay", g_TryHandOverlay, "hand_overlay",
            "wrist HUD / weapon menu FVF overlay", false);
        // Same false-ban as skip-file `dme`. Clear in-progress flags without
        // disabling the viewmodel hook; createHook still uses a short window.
        for (const auto& dir : FlagDirs())
            DeleteFileW((dir + L"\\bmvr_in_dme.flag").c_str());
        // Do not PersistSkip or ConsumeIfStuck fl_gbmatch. Skip-file ignore
        // was not enough: leftover bmvr_in_fl_gbmatch.flag still disabled
        // the HWND lock on OpenXR Simulator (2026-09-09).
        Log("hmd_offscreen=%d hmd_world=%d optIn=%d (%s)",
            g_TryOffscreenHmd ? 1 : 0, g_TryOffscreenWorldGrow ? 1 : 0,
            g_WorldEyeSizeOptIn ? 1 : 0,
            g_TryOffscreenWorldGrow
                ? "world FullFrame/G-buffer grown to eye size"
                : "eyes at SteamVR rec; world RTs stay HWND; gbmatch blit");
        SetStage("init");
    }

    bool TryHmdFramebuffer() { return g_TryHmdFramebuffer; }
    bool OffCenterTestActive()
    {
        if (!g_OffCenterTest)
            return false;
        static ULONGLONG s_lastCheck = 0;
        static bool s_on = false;
        const ULONGLONG now = GetTickCount64();
        if (now - s_lastCheck >= 500)
        {
            s_lastCheck = now;
            const std::wstring marker = ExeDir() + L"\\VR\\offcenter_test_on";
            const bool on = GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES;
            if (on != s_on)
                Log(on ? "OffCenterTest on" : "OffCenterTest off");
            s_on = on;
        }
        return s_on;
    }
    bool TryHmdNative() { return g_TryHmdNative; }
    bool TryNamedRenderTargets() { return g_TryNamedRT; }
    bool TryStereoRenderView() { return g_TryStereoRV; }
    bool TryMenuCompositor() { return g_TryMenuCompositor; }
    bool TryRelativeHmdLook() { return g_TryRelativeHmdLook; }
    bool TryMatQueue() { return g_TryMatQueue; }
    bool TryOffscreenHmd() { return g_TryOffscreenHmd; }
    bool TryOffscreenWorldGrow() { return g_TryOffscreenWorldGrow; }
    bool MapNameIsGameplay(const char* map)
    {
        if (!map || !map[0])
            return false;
        const char* slash = strrchr(map, '/');
        const char* bslash = strrchr(map, '\\');
        if (bslash && (!slash || bslash > slash))
            slash = bslash;
        const char* base = slash ? slash + 1 : map;
        std::string name(base);
        const auto dot = name.rfind('.');
        if (dot != std::string::npos)
            name = name.substr(0, dot);
        for (char& c : name)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        // Prefix (stock background01) or substring (Black Mesa Military
        // militarybackground01). Treating that menu map as gameplay armed stereo
        // and mat_queue before the first real level (bmvr_log 2026-09-13).
        if (name == "dedicated" || name.find("background") != std::string::npos)
            return false;
        return true;
    }

    void NoteEngineMapName(const char* map)
    {
        if (!map || !map[0])
            return;
        if (g_NotedEngineMap[0] && std::strcmp(g_NotedEngineMap, map) == 0)
            return;
        std::strncpy(g_NotedEngineMap, map, sizeof(g_NotedEngineMap) - 1);
        g_NotedEngineMap[sizeof(g_NotedEngineMap) - 1] = 0;
        const bool gameplay = MapNameIsGameplay(map);
        g_EngineMapIsBackground = !gameplay;
        Log("World RT map=%s gameplay=%d backgroundBlock=%d",
            map, gameplay ? 1 : 0, g_EngineMapIsBackground ? 1 : 0);
        if (!g_IsBlueShift && !g_IsAzureSheep)
        {
            const char* slash = strrchr(map, '/');
            const char* bslash = strrchr(map, '\\');
            if (bslash && (!slash || bslash > slash))
                slash = bslash;
            const char* base = slash ? slash + 1 : map;
            if ((base[0] == 'b' || base[0] == 'B')
                && (base[1] == 's' || base[1] == 'S')
                && base[2] == '_')
            {
                g_IsBlueShift = true;
                Log("Blue Shift session (map %s)", map);
            }
            else if ((base[0] == 'a' || base[0] == 'A')
                && (base[1] == 's' || base[1] == 'S')
                && base[2] == '_')
            {
                g_IsAzureSheep = true;
                Log("Azure Sheep session (map %s)", map);
            }
        }
    }

    void SetGameplayWorldRts(bool gameplayMap)
    {
        g_GameplayWorldRts = gameplayMap;
        if (gameplayMap && g_TryOffscreenWorldGrow && !g_WorldRtGrowArmed)
        {
            g_WorldRtGrowArmed = true;
            Log("World RT gameplay map (FullFrame grow is CreateNamedRT, not next-load)");
        }
    }
    bool TryHudOverlay() { return g_TryHudOverlay; }
    bool TryVguiPaint() { return g_TryVguiPaint; }
    bool TryGameUiActivate() { return g_TryGameUiActivate; }
    bool TryMeleeTrace() { return g_TryMeleeTrace; }
    bool TryFlashlightGbMatch() { return g_TryFlashlightGbMatch; }
    bool TryGbLeftSkip() { return g_TryGbLeftSkip; }
    bool TryDrawHud() { return g_TryDrawHud; }
    bool TryDrawModelExecute() { return g_TryDme; }
    bool TryCtrlPose() { return g_TryCtrlPose; }
    bool TryCtrlVm() { return g_TryCtrlVm; }
    bool TryVrGloves() { return g_TryVrGloves; }
    bool TryHandOverlay() { return g_TryHandOverlay; }

    void DisableNamedRenderTargets(const char* reason)
    {
        PersistSkip("named_rt", reason);
    }

    void DisableStereoRenderView(const char* reason)
    {
        PersistSkip("stereo_rv", reason);
    }

    // In-process record of which crash-sticky flags are currently on disk.
    // Callers re-issue EndRisky every frame (dRenderView clears nine flags per
    // stereo pair once s_hmdFbFrames >= 120, ctrl_pose / hand_overlay clear
    // per frame). Each real EndRisky is N DeleteFileW + a heartbeat file
    // rewrite on the render thread — ~0.3-1 ms per call, several ms per
    // frame. The disk state only changes on arm/disarm transitions, so only
    // those touch the filesystem. Disk semantics are unchanged: a flag file
    // exists exactly while the attempt is armed.
    static std::mutex g_RiskyMutex;
    static std::vector<std::wstring> g_RiskyArmed;

    static bool RiskyArmedLocked(const wchar_t* name)
    {
        for (const auto& n : g_RiskyArmed)
            if (n == name)
                return true;
        return false;
    }

    void BeginRisky(const wchar_t* name)
    {
        if (!name)
            return;
        {
            std::lock_guard<std::mutex> lock(g_RiskyMutex);
            if (RiskyArmedLocked(name))
                return;
            g_RiskyArmed.emplace_back(name);
        }
        char ascii[64]{};
        WideCharToMultiByte(CP_UTF8, 0, name, -1, ascii, sizeof(ascii) - 1, nullptr, nullptr);
        char stage[80];
        snprintf(stage, sizeof(stage), "in_%s", ascii);
        SetStage(stage);

        for (const auto& dir : FlagDirs())
        {
            const std::wstring path = dir + L"\\bmvr_in_" + name + L".flag";
            HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE)
                CloseHandle(h);
        }
    }

    void EndRisky(const wchar_t* name)
    {
        if (!name)
            return;
        {
            std::lock_guard<std::mutex> lock(g_RiskyMutex);
            bool found = false;
            for (size_t i = 0; i < g_RiskyArmed.size(); ++i)
            {
                if (g_RiskyArmed[i] == name)
                {
                    g_RiskyArmed.erase(g_RiskyArmed.begin() + static_cast<std::ptrdiff_t>(i));
                    found = true;
                    break;
                }
            }
            if (!found)
                return;
        }
        for (const auto& dir : FlagDirs())
            DeleteFileW((dir + L"\\bmvr_in_" + name + L".flag").c_str());
        SetStage("ok");
    }

    void FitHmdAspectInWindow(uint32_t winW, uint32_t winH, float aspect, uint32_t& eyeW, uint32_t& eyeH);

    void ComputeHmdFramebufferSize(uint32_t recW, uint32_t recH, uint32_t winW, uint32_t winH, float projAspect)
    {
        if (g_FramebufferWidth >= 640 && g_FramebufferHeight >= 360)
            return;
        if (recW < 640 || recH < 360)
            return;

        // L4D2VR/Portal2: m_RenderWidth/Height = GetRecommendedRenderTargetSize().
        // Named RTs at that size died on BM (PushRT NULL = backbuffer). Matching
        // G-buffer + swapchain is the equivalent. HWND stays the desktop window.
        // Exclusive 3k hmd_swap blacked the desktop; this path stays windowed.
        // Crash-sticky hmd_native falls back to fitting HMD aspect in the window.
        if (g_TryHmdNative)
        {
            uint32_t eyeW = (recW + 15u) & ~15u;
            uint32_t eyeH = (recH + 15u) & ~15u;
            if (eyeW >= 640 && eyeH >= 360)
            {
                // Index/G2 rec is often taller than a 1080p HWND (e.g. 1444x1800
                // vs 1920x1080). Stamping that as the engine G-buffer made
                // GetBackBufferDimensions 1456x1808 on a 1080 swapchain and
                // the world could not run. Eyes still use ComputeOffscreenEyeSize
                // (not HWND-clamped); world RTs stay at the window.
                const bool overWindow = winW >= 640 && winH >= 360
                    && (eyeW > winW + 32 || eyeH > winH + 32);
                if (overWindow)
                {
                    static bool s_loggedNativeOverWindow;
                    if (!s_loggedNativeOverWindow)
                    {
                        s_loggedNativeOverWindow = true;
                        Log("Skip hmd_native size %ux%u over window %ux%u (world stays HWND; eyes stay SteamVR rec)",
                            eyeW, eyeH, winW, winH);
                    }
                }
                else
                {
                    static bool s_stampedNative;
                    if (!s_stampedNative)
                    {
                        s_stampedNative = true;
                        BeginRisky(L"hmd_native");
                        Log("HMD native G-buffer %ux%u (OpenVR recommended %ux%u, window %ux%u)",
                            eyeW, eyeH, recW, recH, winW, winH);
                    }
                    g_FramebufferWidth = eyeW;
                    g_FramebufferHeight = eyeH;
                    return;
                }
            }
        }

        if (winW < 640)
            winW = recW;
        if (winH < 360)
            winH = recH;
        float aspect = projAspect;
        if (!(aspect > 0.5f && aspect < 3.f))
            aspect = static_cast<float>(recW) / static_cast<float>(recH);
        uint32_t eyeH = winH & ~1u;
        uint32_t eyeW = (static_cast<uint32_t>(static_cast<float>(eyeH) * aspect + 0.5f) + 1u) & ~1u;
        if (eyeW > winW)
        {
            eyeW = winW & ~1u;
            eyeH = (static_cast<uint32_t>(static_cast<float>(eyeW) / aspect + 0.5f) + 1u) & ~1u;
        }
        if (eyeW > recW || eyeH > recH)
        {
            const float sx = static_cast<float>(recW) / static_cast<float>(eyeW);
            const float sy = static_cast<float>(recH) / static_cast<float>(eyeH);
            const float s = sx < sy ? sx : sy;
            eyeW = (static_cast<uint32_t>(static_cast<float>(eyeW) * s) + 1u) & ~1u;
            eyeH = (static_cast<uint32_t>(static_cast<float>(eyeH) * s) + 1u) & ~1u;
        }
        if (eyeW < 640 || eyeH < 360)
            return;
        // Deferred MRT / HUD downsample want 16-pixel pitch. 1576 (1440*1.097
        // rounded even) is 1576%16=8. Menu 2D survived; first 3D/HUD did not.
        eyeW = (eyeW + 15u) & ~15u;
        eyeH = (eyeH + 15u) & ~15u;
        if (g_RenderScale > 1.001f || g_RenderScale < 0.999f)
        {
            uint32_t scaledW = (static_cast<uint32_t>(static_cast<float>(eyeW) * g_RenderScale + 0.5f) + 15u) & ~15u;
            uint32_t scaledH = (static_cast<uint32_t>(static_cast<float>(eyeH) * g_RenderScale + 0.5f) + 15u) & ~15u;
            const uint32_t recAlignW = (recW + 15u) & ~15u;
            const uint32_t recAlignH = (recH + 15u) & ~15u;
            if (scaledW > recAlignW)
                scaledW = recAlignW;
            if (scaledH > recAlignH)
                scaledH = recAlignH;
            if (scaledW >= 640 && scaledH >= 360)
            {
                Log("RenderScale %.2f G-buffer %ux%u -> %ux%u (OpenVR rec %ux%u)",
                    g_RenderScale, eyeW, eyeH, scaledW, scaledH, recW, recH);
                if (scaledW >= 2400 || scaledH >= 2400)
                    Log("RenderScale size is near the 2544 first-stereo crash. Lower RenderScale if this launch dies.");
                eyeW = scaledW;
                eyeH = scaledH;
            }
        }
        // RenderScale 1.5 of 1584x1440 is 2384x2160. That is taller than a
        // 1440p HWND. GetScreenSize 2160 on a 1440 swapchain smears the
        // bottom of the menu and spawn (2026-08-18) and stereo RenderView
        // at 2384 hung after pass-through 8/8.
        if (eyeW > winW || eyeH > winH)
        {
            const uint32_t beforeW = eyeW, beforeH = eyeH;
            FitHmdAspectInWindow(winW, winH, aspect, eyeW, eyeH);
            Log("G-buffer %ux%u exceeds window %ux%u, fitted HMD aspect %ux%u",
                beforeW, beforeH, winW, winH, eyeW, eyeH);
        }
        g_FramebufferWidth = eyeW;
        g_FramebufferHeight = eyeH;
    }

    void FitHmdAspectInWindow(uint32_t winW, uint32_t winH, float aspect, uint32_t& eyeW, uint32_t& eyeH)
    {
        if (winW < 640)
            winW = 1280;
        if (winH < 360)
            winH = 720;
        if (!(aspect > 0.5f && aspect < 3.f))
            aspect = 1.1f;
        uint32_t h = winH & ~1u;
        uint32_t w = (static_cast<uint32_t>(static_cast<float>(h) * aspect + 0.5f) + 1u) & ~1u;
        if (w > winW)
        {
            w = winW & ~1u;
            h = (static_cast<uint32_t>(static_cast<float>(w) / aspect + 0.5f) + 1u) & ~1u;
        }
        w = (w + 15u) & ~15u;
        h = (h + 15u) & ~15u;
        while (w > winW && w >= 16)
            w -= 16;
        while (h > winH && h >= 16)
            h -= 16;
        if (w < 640)
            w = winW & ~15u;
        if (h < 360)
            h = winH & ~15u;
        eyeW = w;
        eyeH = h;
    }

    // FindWindowA walks the desktop window list under the user32 lock. The D3D
    // SetViewport / SetScissorRect / Clear / StretchRect hooks, the
    // IMaterialSystem size hooks and DrawScreenSpaceRectangle all asked for the
    // client size per call — hundreds of window-list walks per frame on the
    // render thread. Cache the HWND (re-validated with IsWindow once a second,
    // re-searched at most every 250 ms while missing) and the client rect for
    // a few milliseconds. The window only changes size on a video-mode Reset.
    static std::atomic<HWND> g_GameHwnd{ nullptr };
    static std::atomic<DWORD> g_GameHwndCheckMs{ 0 };
    static std::atomic<uint64_t> g_ClientSizePacked{ 0 };
    static std::atomic<int64_t> g_ClientSizeQpc{ 0 };

    static int64_t QpcTicksPerMs()
    {
        static int64_t s_perMs = 0;
        if (s_perMs == 0)
        {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            s_perMs = f.QuadPart > 1000 ? f.QuadPart / 1000 : 1;
        }
        return s_perMs;
    }

    HWND GameWindow()
    {
        HWND hwnd = g_GameHwnd.load(std::memory_order_relaxed);
        const DWORD now = GetTickCount();
        const DWORD lastCheck = g_GameHwndCheckMs.load(std::memory_order_relaxed);
        if (hwnd)
        {
            if (now - lastCheck < 1000)
                return hwnd;
            if (IsWindow(hwnd))
            {
                g_GameHwndCheckMs.store(now, std::memory_order_relaxed);
                return hwnd;
            }
            g_GameHwnd.store(nullptr, std::memory_order_relaxed);
            g_ClientSizePacked.store(0, std::memory_order_relaxed);
        }
        else if (lastCheck != 0 && now - lastCheck < 250)
            return nullptr;
        g_GameHwndCheckMs.store(now ? now : 1, std::memory_order_relaxed);
        hwnd = FindWindowA("Valve001", nullptr);
        if (!hwnd)
            hwnd = FindWindowA(nullptr, "Black Mesa");
        g_GameHwnd.store(hwnd, std::memory_order_relaxed);
        return hwnd;
    }

    // Thread that refreshes the cached client size (the RenderView / main
    // thread, set every frame). Other threads (the render thread calls this
    // from per-constant d3d9 hooks thousands of times a frame) only read the
    // cache: under Wine both QueryPerformanceCounter (a syscall in 32-bit
    // processes) and GetClientRect (wineserver, 1.5-3 ms spikes) were on the
    // render thread's hot path (~6 % of it, 2026-11-16 CPU sampler).
    static std::atomic<DWORD> g_ClientSizeRefreshTid{ 0 };

    void InvalidateClientSizeCache()
    {
        g_ClientSizeQpc.store(0, std::memory_order_release);
    }

    void NoteClientSizeRefreshThread()
    {
        g_ClientSizeRefreshTid.store(GetCurrentThreadId(), std::memory_order_relaxed);
    }

    bool QueryWindowClientSize(uint32_t& width, uint32_t& height)
    {
        const int64_t last = g_ClientSizeQpc.load(std::memory_order_acquire);  // GetTickCount64 ms of the last refresh
        const DWORD refresher = g_ClientSizeRefreshTid.load(std::memory_order_relaxed);
        const bool mayRefresh = refresher == 0 || refresher == GetCurrentThreadId();
        int64_t now = 0;
        bool fresh = last != 0;
        if (fresh)
        {
            // Non-refreshing threads use the cache unless it is very old (main thread not calling, e.g. menus).
            now = static_cast<int64_t>(GetTickCount64());
            fresh = (now - last) < (mayRefresh ? 100 : 1000);
        }
        if (fresh)
        {
            const uint64_t packed = g_ClientSizePacked.load(std::memory_order_relaxed);
            if (packed == 0)
                return false;
            width = static_cast<uint32_t>(packed >> 32);
            height = static_cast<uint32_t>(packed & 0xffffffffu);
            return true;
        }
        if (!now)
            now = static_cast<int64_t>(GetTickCount64());
        uint64_t packed = 0;
        HWND hwnd = GameWindow();
        RECT rc{};
        if (hwnd && GetClientRect(hwnd, &rc))
        {
            const uint32_t w = static_cast<uint32_t>(rc.right - rc.left);
            const uint32_t h = static_cast<uint32_t>(rc.bottom - rc.top);
            if (w >= 640 && h >= 360)
                packed = (static_cast<uint64_t>(w) << 32) | h;
            // Minimised it has no size, but the game draws on at the old one: without it the window's depth buffer was no
            // longer known as such and the eyes were drawn on it (user 2027-01-01). Not IsIconic: that one is hooked.
            else if (GetWindowLongA(hwnd, GWL_STYLE) & WS_MINIMIZE)
                packed = g_ClientSizePacked.load(std::memory_order_relaxed);
        }
        g_ClientSizePacked.store(packed, std::memory_order_relaxed);
        g_ClientSizeQpc.store(now ? now : 1, std::memory_order_release);
        if (packed == 0)
            return false;
        width = static_cast<uint32_t>(packed >> 32);
        height = static_cast<uint32_t>(packed & 0xffffffffu);
        return true;
    }

    static bool SizesNear(uint32_t a, uint32_t b, int slop = 48)
    {
        const int d = static_cast<int>(a) - static_cast<int>(b);
        return d > -slop && d < slop;
    }

    bool ComputeOffscreenEyeSize(uint32_t& width, uint32_t& height)
    {
        if (!g_TryOffscreenHmd)
            return false;
        const uint32_t recW = g_RecommendedEyeWidth;
        const uint32_t recH = g_RecommendedEyeHeight;
        if (recW < 640 || recH < 360)
            return false;
        float s = g_RenderScale;
        if (!(s > 0.24f && s < 4.f))
            s = 1.f;
        // One factor for both axes. Clamping each axis on its own changed the
        // eye aspect once one side hit the cap (PSVR2 recommended 2884x2940
        // clamped only the height above RenderScale 1.39). DXVK's texture
        // limit is 16384; the MulticoreMode ring stacks three eye heights
        // (McRingHeight = 3 * h), so h <= 5456 there.
        const float cap = static_cast<float>(g_MaxEyeSize);
        const float capH = g_MulticoreMode ? std::min(cap, 5456.f) : cap;
        const float fw = static_cast<float>(recW) * s;
        const float fh = static_cast<float>(recH) * s;
        const float fit = std::min(1.f, std::min(cap / fw, capH / fh));
        uint32_t w = 0;
        uint32_t h = 0;
        if (fit < 1.f)
        {
            w = static_cast<uint32_t>(fw * fit) & ~15u;
            h = static_cast<uint32_t>(fh * fit) & ~15u;
        }
        else
        {
            w = (static_cast<uint32_t>(fw + 0.5f) + 15u) & ~15u;
            h = (static_cast<uint32_t>(fh + 0.5f) + 15u) & ~15u;
            if (w > static_cast<uint32_t>(cap))
                w = static_cast<uint32_t>(cap) & ~15u;
            if (h > static_cast<uint32_t>(capH))
                h = static_cast<uint32_t>(capH) & ~15u;
        }
        static uint32_t s_loggedW, s_loggedH;
        if (fit < 1.f && (s_loggedW != w || s_loggedH != h))
        {
            s_loggedW = w;
            s_loggedH = h;
            Log("Eye size %ux%u capped to %ux%u (MaxEyeSize %u%s; aspect kept)",
                static_cast<uint32_t>(fw + 0.5f), static_cast<uint32_t>(fh + 0.5f), w, h, g_MaxEyeSize,
                g_MulticoreMode ? ", MulticoreMode ring height 5456" : "");
        }
        if (w < 640)
            w = (recW + 15u) & ~15u;
        if (h < 360)
            h = (recH + 15u) & ~15u;
        width = w;
        height = h;
        return w >= 640 && h >= 360;
    }

    float RefractCopyRtScale()
    {
        return g_RefractCopyRtScale < 0.f ? g_ReflectionRtScale : g_RefractCopyRtScale;
    }

    bool GrownAuxRtSized(int w, int h)
    {
        return (g_ReflectionRtW > 0 && w == g_ReflectionRtW && h == g_ReflectionRtH)
            || (g_RefractCopyRtW > 0 && w == g_RefractCopyRtW && h == g_RefractCopyRtH);
    }

    bool WorldRtGrowActive()
    {
        // FullFrame is created at SetMode (inside CreateDevice), often before
        // any map name exists. Blocking on background* left G-buffers at the
        // HWND after New Game: background01 allocated 1920x1080, then bm_c0a0a
        // reused those RTs (G2 log 2026-09-05, worldMatch=0). Grow whenever
        // the user opted in; OffscreenWorldMatchesEyes still waits for a
        // gameplay map so the menu stays on the 2D letterbox path.
        return g_TryOffscreenWorldGrow && g_TryOffscreenHmd;
    }

    bool ComputeGrownWorldFramebuffer(uint32_t& width, uint32_t& height)
    {
        if (!WorldRtGrowActive())
            return false;
        uint32_t eyeW = 0, eyeH = 0;
        if (!ComputeOffscreenEyeSize(eyeW, eyeH))
            return false;
        uint32_t winW = 0, winH = 0;
        if (QueryWindowClientSize(winW, winH) && winW >= 640 && winH >= 360
            && eyeW <= winW && eyeH <= winH)
        {
            // Grow-only. Do not shrink FullFrame to a recommended eye that is
            // smaller than the HWND (simulator 1280 inside 2560). Cover-scaling
            // those eyes to 2560x2816 created a 5136x8448 MC ring and stopped
            // the OpenXR Simulator session on the menu (2026-09-09).
            static uint32_t s_skipW, s_skipH;
            if (s_skipW != eyeW || s_skipH != eyeH)
            {
                s_skipW = eyeW;
                s_skipH = eyeH;
                Log("World RT grow skipped: eye %ux%u is not larger than HWND %ux%u "
                    "(keep window-sized FullFrame/GB; blit into small eyes)",
                    eyeW, eyeH, winW, winH);
            }
            return false;
        }
        width = eyeW;
        height = eyeH;
        return true;
    }

    // Bloom chain, sized from the current eye size at creation instead of the
    // engine's frame buffer size. Divisors are the engine's own ratios for these
    // targets. Targets not listed and not grown elsewhere keep the engine's
    // window-based size (_rt_Hud, _rt_DofBlur).
    namespace
    {
        struct EyeRtEntry { const char* name; uint32_t divisor; EyeRtClass cls; };
        // Render targets sized from the eye by exact name (size-authority plan,
        // docs/plans/bmvr-size-authority.md). Names compare case-insensitively:
        // CreateNamedRT gets the engine's spelling, ITexture::GetName the
        // lower-case one.
        const EyeRtEntry kEyeRtTable[] = {
            { "_rt_Small2FB0", 2, EyeRtClass::Bloom }, { "_rt_Small2FB1", 2, EyeRtClass::Bloom },
            { "_rt_SmallFB0", 4, EyeRtClass::Bloom }, { "_rt_SmallFB1", 4, EyeRtClass::Bloom },
            { "_rt_SmallFB2", 4, EyeRtClass::Bloom }, { "_rt_SmallFB3", 4, EyeRtClass::Bloom },
            { "_rt_Small8FB0", 8, EyeRtClass::Bloom }, { "_rt_Small8FB1", 8, EyeRtClass::Bloom },
            { "_rt_Small16FB0", 16, EyeRtClass::Bloom }, { "_rt_Small16FB1", 16, EyeRtClass::Bloom },
            { "_rt_Small32FB0", 32, EyeRtClass::Bloom }, { "_rt_Small32FB1", 32, EyeRtClass::Bloom },
            // CSM sun shadow gather, one value per screen pixel, read back by the
            // lit passes at the eye's screen position. At the engine's window
            // size the D3D hook took it for the backbuffer and sent the gather
            // into the eye image: white sky, shadows read from an empty buffer.
            { "_rt_CSMShadowBuffer", 1, EyeRtClass::Scene },
        };

        const EyeRtEntry* FindEyeRt(const char* name)
        {
            if (!name || !name[0])
                return nullptr;
            for (const EyeRtEntry& entry : kEyeRtTable)
                if (_stricmp(name, entry.name) == 0)
                    return &entry;
            return nullptr;
        }
    }

    EyeRtClass EyeScaledRtClass(const char* name)
    {
        const EyeRtEntry* entry = FindEyeRt(name);
        return entry ? entry->cls : EyeRtClass::None;
    }

    bool EyeScaledRtSize(const char* name, uint32_t& width, uint32_t& height)
    {
        const EyeRtEntry* entry = FindEyeRt(name);
        if (!entry)
            return false;
        uint32_t eyeW = 0, eyeH = 0;
        if (!ComputeGrownWorldFramebuffer(eyeW, eyeH))
            return false;
        width = eyeW / entry->divisor;
        height = eyeH / entry->divisor;
        return true;
    }

    bool ComputeGrownWorldGbuffer(uint32_t& width, uint32_t& height)
    {
        uint32_t eyeW = 0, eyeH = 0;
        if (!ComputeGrownWorldFramebuffer(eyeW, eyeH))
            return false;
        // Eye-sized G-buffers behind a window-sized FullFrame is the 2026-08-26
        // miss: worldMatch stays 0, the view stays 2560x1440, and the scene
        // lands in the top slice of the G-buffer. Stay on the working path
        // until the level load actually grew FullFrame.
        if (!SizesNear(g_FullFrameActualWidth, eyeW) || !SizesNear(g_FullFrameActualHeight, eyeH))
        {
            static uint32_t s_loggedW, s_loggedH;
            if (s_loggedW != g_FullFrameActualWidth || s_loggedH != g_FullFrameActualHeight)
            {
                s_loggedW = g_FullFrameActualWidth;
                s_loggedH = g_FullFrameActualHeight;
                Log("World RT grow held: FullFrame %ux%u != eye %ux%u; override stays HWND "
                    "so G-buffers cannot outgrow FullFrame",
                    g_FullFrameActualWidth, g_FullFrameActualHeight, eyeW, eyeH);
            }
            return false;
        }
        width = eyeW;
        height = eyeH;
        return true;
    }

    bool OffscreenWorldMatchesEyes()
    {
        if (!g_TryOffscreenWorldGrow || !g_TryOffscreenHmd || !g_GameplayWorldRts)
            return false;
        uint32_t eyeW = 0, eyeH = 0;
        if (!ComputeOffscreenEyeSize(eyeW, eyeH))
            return false;
        if (g_FullFrameActualWidth < 640 || g_FullFrameActualHeight < 360)
            return false;
        if (g_GbActualWidth < 640 || g_GbActualHeight < 360)
            return false;
        return SizesNear(g_FullFrameActualWidth, eyeW) && SizesNear(g_FullFrameActualHeight, eyeH)
            && SizesNear(g_GbActualWidth, eyeW) && SizesNear(g_GbActualHeight, eyeH);
    }

    void DescribeWorldRtMatch(char* buf, size_t size)
    {
        if (!buf || !size)
            return;
        uint32_t eyeW = 0, eyeH = 0;
        const bool haveEye = ComputeOffscreenEyeSize(eyeW, eyeH);
        const char* state = "world RTs match the eyes";
        if (!g_WorldEyeSizeOptIn)
            state = "WorldRenderAtEyeSize is off";
        else if (!g_TryOffscreenHmd)
            state = "offscreen eyes disabled (hmd_offscreen in bmvr_skip.txt or a crash flag)";
        else if (!g_TryOffscreenWorldGrow)
            state = "world RT grow disabled (hmd_world)";
        else if (!g_GameplayWorldRts)
            state = "not a gameplay map yet";
        else if (!haveEye)
            state = "eye size unknown";
        else if (!OffscreenWorldMatchesEyes())
            state = "world RTs were created at another size than the eyes";
        snprintf(buf, size, "%s: FullFrame %ux%u G-buffer %ux%u eye %ux%u (recommended %ux%u RenderScale %.2f)",
            state, g_FullFrameActualWidth, g_FullFrameActualHeight, g_GbActualWidth, g_GbActualHeight,
            eyeW, eyeH, g_RecommendedEyeWidth, g_RecommendedEyeHeight, g_RenderScale);
    }

    void SetOpenXrHelperSession(bool active)
    {
        (void)active;
        // Session flag used to bypass gbmatch; that froze 2480-tall views
        // into a 1440 G-buffer (2026-08-30). Keep the hook for logs.
    }

    bool UseGbMatchViewLock()
    {
        // When FullFrame+G-buffer+eyes match, stereo views must be that size
        // so flashlight apply hits the deferred buffers. Mismatch (GB 3728 /
        // view 2560) was the 2026-08-26 flashlight/ghost failure.
        // Do not bypass this on OpenXR: CViewSetup height 2480 into a 1440
        // G-buffer froze the frame with last-scanline smear (2026-08-30).
        return g_TryFlashlightGbMatch && !OffscreenWorldMatchesEyes();
    }

    bool HaveHmdFramebufferSize(uint32_t& width, uint32_t& height)
    {
        if (!g_TryHmdFramebuffer || g_FramebufferWidth < 640 || g_FramebufferHeight < 360)
            return false;
        // Size is latched at CreateDevice. Do not refit to the live HWND:
        // spawn Reset made GetClientRect 1920x1080 while eyes were 1584x1440,
        // EnsureStereoEyeSurfaces rebuilt 1200x1072 mid-frame and Present
        // died (2026-08-18).
        width = g_FramebufferWidth;
        height = g_FramebufferHeight;
        return true;
    }

    float MenuBackgroundScale()
    {
        static const float kScale[] = { 0.f, 1.5f, 2.f, 3.f };
        const int i = static_cast<int>(g_MenuBackgroundSize + 0.5f);
        return (i >= 1 && i <= 3) ? kScale[i] : 0.f;
    }
}
