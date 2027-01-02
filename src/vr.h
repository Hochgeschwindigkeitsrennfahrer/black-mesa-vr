#pragma once
#include "hevr_math.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include "vr_virtual_stock.h"
#include "vr_gun_pivot.h"
#include "vr_near_clip.h"
#include "vr_engine_offhand.h"
#include "openvr.h"
#include "vector.h"
#include "openxr_bridge_protocol.h"
#include "vr_runtime_backend.h"
#include "vr_button_map.h"
#include "vr_reload_ghost.h"
#include "vr_world_hints.h"
#include "vr_haptics.h"
#include "vr_lever_chain.h"
#include "vr_prop_grip.h"
#include "vr_prop_weight.h"
#include "vr_hand_glide.h"
#include "vr_menu_pointer.h"
#include <cstdint>
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <cstring>
#include <chrono>
#include <d3d9.h>

struct D3D9_TEXTURE_VR_DESC;
struct ModelRenderInfo_t;
class Game;
class C_BaseEntity;
class IHandleEntity;
class ITexture;
class IMaterial;
class IMatRenderContext;
class ICallQueue;

namespace bmvr
{
    // IMaterialSystem::GetRenderContext / IMatRenderContext::Release through
    // their checked vtable slots, fault-guarded. The only copies (vr.cpp);
    // hooks.cpp calls these too.
    IMatRenderContext* SehGetRenderContext(void* matsys);
    void SehReleaseMatContext(IMatRenderContext* ctx);
}
class CFunctor;
class CViewSetup;
class CUserCmd;
class CGameTrace;
class Hl2vrAwaitFrameFunctor;
class McPauseHudFunctor;

struct IDirect3DDevice9;
struct IDirect3DTexture9;
struct IDirect3DSurface9;
struct IDirect3DPixelShader9;

using TextureStateMutex = std::recursive_mutex;

struct SharedTextureHolder
{
    vr::VRVulkanTextureData_t m_VulkanData{};
    vr::Texture_t m_VRTexture{};
    uint64_t m_SharedHandle = 0;
    uint32_t m_SharedHandleType = 0;
    uint32_t m_SharedHandleValid = 0;
};

struct D3DAimLineOverlayEyeState
{
    bool valid = false;
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float widthPixels = 0.0f;
    float outlinePixels = 0.0f;
    float endpointPixels = 0.0f;
    uint32_t color = 0;
    uint32_t outlineColor = 0;
};

// Title HUD panels: HudCredits, HudMessage, CHudIntroCredits, then the HEV
// suit and long jump boot-up sequences (kBootHudFirst..kBootHudEnd-1), then
// the closed caption / subtitle panel (kCaptionHud, issue #18).
constexpr int kTitleHudCount = 6;
constexpr int kBootHudFirst = 3;
constexpr int kBootHudEnd = 5;
constexpr int kCaptionHud = 5;

// Boot-up parts for the layer move: x, y, w, h on the boot panel, dx.
constexpr int kBootHudMaxRects = 32;
struct BootHudRects
{
    int panelW = 0, panelH = 0, count = 0;
    bool boot = false;   // a boot-up panel (HEV suit / long jump) is showing
    bool noGlow = false; // boot-up, or captions without logo/message/names
    bool capMask = false; // glow on, but not over the caption box (uv rect)
    float capRect[4] = {}; // u0, v0, u1, v1
    int rects[kBootHudMaxRects][5] = {};
};
void PublishBootHudRects(const BootHudRects& r);

// Lever grip tuning per handle model (vr_valves.cpp, DEBUG rows).
namespace lever_tune
{
    // The hand slides round the handle bar like a rung (user 2026-12-08).
    // The bar line (where the fist centre sits) is in the handle's frame and
    // turns with the throw: barOut = along the handle arm, away from the
    // pivot; barAcross = across the arm (bar x arm, the model's own sign);
    // along = along the bar. out / toward shift the fist in its own frame.
    struct Grip
    {
        float out = 0.f;      // cm, fist toward its knuckles (hand frame)
        float toward = 0.f;   // cm, fist toward the wrist (hand frame)
        float along = 0.f;    // cm, along the bar
        float roll = 0.f;     // deg, fist turned round the handle (on top of the controller's roll)
        float tilt = 0.f;     // deg, knuckle line tilted off the handle's line
        float curl = -1.f;    // fingers, < 0 = g_LadderGripCurl
        float thumb = -1.f;   // thumb, < 0 = as the fingers
        float thumbSwing = 0.f;   // deg, thumb in toward the palm (+) / out
        float barOut = 0.f;       // cm, bar line toward the handle's end (handle frame)
        float barAcross = 0.f;    // cm, bar line across the handle arm (handle frame)
        float barTilt = 0.f;      // deg, bar line direction tipped toward the handle's end (handle frame)
        float barTurn = 0.f;      // deg, bar line direction turned across the handle (handle frame)
    };
    Grip For(int model);
    void NoteHeld(int model);
}

struct Ray_t;
class CTraceFilter;
namespace HeavyProps { struct InHand; }
namespace FingerFit { struct Handle; }

class VR
{
public:
    Game* m_Game = nullptr;

    VrRuntimeBackend m_RuntimeBackend = VrRuntimeBackend::OpenXR;
    VrRuntimeBackend m_RequestedRuntimeBackend = VrRuntimeBackend::OpenXR;
    bool m_OpenXrLoaderAvailable = false;
    bool m_OpenXrHelperBridgeActive = false;
    DWORD m_OpenXrHelperRestartMs = 0;
    int m_OpenXrHelperRestartCount = 0;
    bool m_OpenXrSwapGameEyeOrigins = false;
    L4D2VROpenXrPoseDesc m_OpenXrLastHmdPose{};
    uint32_t m_OpenXrLastHmdPoseGeneration = 0;
    // Pose actually used for the stereo RenderView pair. Published with the
    // eye textures so OpenXR xrEndFrame does not pair a fresh locate with a
    // late image (head-turn jitter). SteamVR "motion smoothing" does not
    // apply on this OpenXR helper path.
    L4D2VROpenXrPoseDesc m_OpenXrStereoRenderPose{};
    bool m_OpenXrStereoRenderPoseValid = false;
    L4D2VROpenXrInputStateDesc m_OpenXrLastInputState{};
    uint32_t m_OpenXrLastInputStateGeneration = 0;
    uint32_t m_ControllerFamily = L4D2VR_OPENXR_CONTROLLER_FAMILY_UNKNOWN;
    L4D2VROpenXrSharedTextureDesc m_OpenXrSharedEyeTextures[L4D2VR_OPENXR_EYE_COUNT]{};
    std::atomic<uint32_t> m_OpenXrSharedEyeTextureReadyMask{ 0 };
    // Dedicated publish copies. Without these the helper blits straight out of
    // the live engine eye RT, which the next RenderView overwrites mid-copy at
    // ~200 stereo pairs/s, so its swapchain image mixes several game frames
    // (ghost edges while the head turns, 2026-08-30). Rotating slots let the
    // game keep writing while the helper still reads the previous image.
    // 4: visible + helper-blitting (may differ when the helper lags a frame)
    // + one pending GPU copy + one free to write. 3 forced a throttle whenever
    // the helper held a superseded slot (bridge v14 consumed-frame gate).
    static constexpr uint32_t kOpenXrPublishSlots = 4;
    IDirect3DTexture9* m_D9OpenXrPublishTexture[L4D2VR_OPENXR_EYE_COUNT][kOpenXrPublishSlots]{};
    IDirect3DSurface9* m_D9OpenXrPublishSurface[L4D2VR_OPENXR_EYE_COUNT][kOpenXrPublishSlots]{};
    L4D2VROpenXrSharedTextureDesc m_OpenXrPublishDesc[L4D2VR_OPENXR_EYE_COUNT][kOpenXrPublishSlots]{};
    uint32_t m_OpenXrPublishSlot = 0;
    uint32_t m_OpenXrPublishWidth = 0;
    uint32_t m_OpenXrPublishHeight = 0;
    bool m_OpenXrPublishReady = false;
    bool m_OpenXrPublishActive = false;
    double m_OpenXrLastPublishMs = 0.0;
    std::atomic<uint32_t> m_OpenXrLastPublishedSharedTextureFrameId{ 0 };
    std::atomic<uint32_t> m_OpenXrSubmitFrameId{ 1 };
    // Deferred publish (OpenXrDeferredPublish=true). The eye copy
    // into a slot is followed by a D3DQUERYTYPE_EVENT; the slot is handed to
    // the helper on a later Present once the GPU signalled it, instead of
    // vkDeviceWaitIdle on every publish (that serialised CPU and GPU: frame
    // time = CPU + GPU). The helper has no GPU fence to us, so a descriptor
    // may only go out after the copy is complete; the event is that proof.
    // The pose the pair was rendered with travels with it. Slot states:
    // visible (helper may read), pending (GPU copy in flight), free.
    // See docs/openxr-eye-publish.md.
    struct OpenXrPendingPublish
    {
        uint32_t slot = 0;
        bool havePose = false;
        bool panel2d = false;
        L4D2VROpenXrPoseDesc pose{};
        double issuedMs = 0.0;
    };
    static constexpr uint32_t kOpenXrNoSlot = 0xffffffffu;
    static constexpr uint32_t kOpenXrMaxPending = kOpenXrPublishSlots - 1;
    OpenXrPendingPublish m_OpenXrPending[kOpenXrMaxPending]{};
    uint32_t m_OpenXrPendingCount = 0;
    IDirect3DQuery9* m_OpenXrPublishQuery[kOpenXrPublishSlots]{};
    // Slot the helper was last told about; it may be reading it any time
    // until a newer pair is published.
    uint32_t m_OpenXrVisibleSlot = kOpenXrNoSlot;
    // QPC ms at which each slot last stopped being visible (safety margin,
    // OpenXrSlotCoolingMs).
    double m_OpenXrSlotFreedMs[kOpenXrPublishSlots]{};
    // Frame id last published from each slot (0 = never). The helper reports
    // the frame id whose blit finished (helperConsumedFrameId); a slot is
    // writable only once that is >= its frame id. Before this gate the reuse
    // window was a 4 ms timer, and the helper's blit queue sits behind the
    // game's GPU work when GPU-bound, so the game overwrote slots mid-blit:
    // tearing while turning in low-fps areas (2026-09-06).
    uint32_t m_OpenXrSlotFrameId[kOpenXrPublishSlots]{};
    uint32_t m_OpenXrHelperConsumedFrameId = 0;
    uint32_t m_OpenXrHelperConsumedCount = 0;
    double m_OpenXrHelperConsumedChangedMs = 0.0;
    bool m_OpenXrHelperFeedbackLive = false;
    uint32_t m_OpenXrDeferredPublishes = 0;
    uint32_t m_OpenXrDeferredThrottles = 0;
    uint32_t m_OpenXrDeferredHelperHolds = 0;
    uint32_t m_OpenXrDeferredDropped = 0;
    uint32_t m_OpenXrDeferredMaxPending = 0;
    uint32_t m_OpenXrPaceWaits = 0;
    double m_OpenXrPaceWaitMs = 0.0;
    double m_OpenXrPaceWaitMaxMs = 0.0;
    // Latest helper pose latched at stereo start. Do not block the game
    // thread on helper consume / a new displayTime (HMD 2026-09-20).
    int64_t m_OpenXrLatchedDisplayTime = 0;
    uint32_t m_OpenXrLatchedPoseGeneration = 0;
    int64_t m_OpenXrPublishedDisplayTime = 0;
    uint32_t m_OpenXrPublishedPoseGeneration = 0;
    uint32_t m_OpenXrAwaitFrames = 0;
    uint32_t m_OpenXrAwaitHandoffs = 0;
    double m_OpenXrAwaitPoseMs = 0.0;
    double m_OpenXrAwaitPoseMaxMs = 0.0;
    uint32_t m_OpenXrHelperSubmittedLast = 0;
    uint32_t m_OpenXrSkipSameVsync = 0;
    uint32_t m_OpenXrSkipStereoNoPose = 0;
    // Rate-log counters: synchronous copy wait, stereo pairs begun.
    uint32_t m_OpenXrCopyWaits = 0;
    double m_OpenXrCopyWaitMs = 0.0;
    double m_OpenXrCopyWaitMaxMs = 0.0;
    uint32_t m_OpenXrCopyThread = 0;
    uint32_t m_OpenXrPairThread = 0;
    uint32_t m_OpenXrStereoPairs = 0;
    // MulticoreMode eye copy per publish-rate window: functor queued on the
    // material thread, queue unavailable, copied there, Present fallback.
    uint32_t m_McCopyQueuedCount = 0;
    uint32_t m_McCopyQueueFailCount = 0;
    uint32_t m_McCopyMatDoneCount = 0;
    uint32_t m_McPresentFallbackCount = 0;
    // Presents that found the flags already reset by the main thread's next
    // pair while the material-thread copy is live: nothing new to publish.
    uint32_t m_McPresentDupSkipCount = 0;
    // Publish every pending slot whose copy the GPU has completed (newest
    // wins; older completed ones are dropped as stale).
    void PollOpenXrDeferredPublish();
    // Frame handoff thread (bmvr::g_HandoffThread): publishes each pending
    // pair as soon as its GPU copy is done. Kicked when a copy is queued.
    std::condition_variable m_HandoffCv;
    std::atomic<bool> m_HandoffThreadStarted{ false };
    void KickHandoffThread();
    void HandoffThreadMain();
    // Wait for the helper's next xrWaitFrame pose (HL2VR WaitGetPoses).
    // Does not wait for slot consume. Returns true if displayTime/gen changed.
    bool AwaitOpenXrCompositorFrame();
    // Block until the oldest pending copy's event signals (bounded GPU
    // run-ahead, OpenXrMaxPending). Never WaitDeviceIdle: that is
    // vkDeviceWaitIdle with no timeout and hangs the process.
    void WaitOldestOpenXrPending();
    void RefreshOpenXrHelperConsumed(double nowMs);
    uint32_t PickFreeOpenXrPublishSlot(double nowMs) const;
    void ResetOpenXrDeferredPublish();
    // Pose -> pair -> frame id, in that order (helper samples in the same
    // order). slot == kOpenXrNoSlot publishes the live eye RTs.
    void PublishOpenXrPair(uint32_t slot, const OpenXrPendingPublish& pend);
    // Test aid: when <VR dir>\dump.txt exists, writes the eye pair being
    // published and the HUD/menu overlay surface to <VR dir>\<name>-*.bmp
    // (name = first word of dump.txt) and deletes dump.txt.
    void MaybeDebugDumpPublished(uint32_t slot, const L4D2VROpenXrPoseDesc* pose);
    // Gesture screenshot: the right eye (16:9 crop) into Steam's library.
    void TakeSteamScreenshot(IDirect3DDevice9* dev, uint32_t slot);
    // Debug capture restore (VR/<capture>-state.txt etc., tools/headless/bm-restore):
    // render-thread part (raw OpenXR poses, view state), game-thread part
    // (engine view, settings, the capture save), and the headless restore
    // (fake runtime only: turn offset + recenter point set exactly, player
    // moved until the engine eye matches the captured one).
    void WriteCaptureState(const std::string& name, const L4D2VROpenXrPoseDesc* pose);
    void FlushCaptureEngineState();
    bool HandleRestoreCommand(const char* cmd);
    void TickTestSession();   // vr_test_session.cpp (developer)
    bool HandleSessionCommand(const char* cmd);
    bool HandleAimCommand(const char* cmd);   // bmvr_face / bmvr_where (headless)
    bool HandleDoorCommand(const char* cmd);  // bmvr_door (headless)
    bool HandlePropWatchCommand(const char* cmd);   // bmvr_propwatch (headless)
    void TickPropWatch();
    void TickRestoreView();
    std::mutex m_CaptureMutex;
    std::string m_CaptureEngineName;          // set by the render thread, written by the game thread
    std::string m_CaptureLogName;             // game thread: capture whose logs are copied at m_CaptureLogAt
    DWORD m_CaptureLogAt = 0;
    Vector m_SetupVelPrev{};
    DWORD m_SetupVelPrevMs = 0;
    Vector m_SetupVelocity{};
    bool m_RestoreActive = false;
    Vector m_RestoreTarget{};
    Vector m_RestoreSent{};
    bool m_RestoreHaveSent = false;
    int m_RestoreSteps = 0;
    DWORD m_RestoreNextMs = 0;


    // Eye / G-buffer size. L4D2VR uses OpenVR recommended size. Named RTs at
    // that size died on BM, so the blit path matches G-buffer to recommended
    // (hmd_native) or fits HMD aspect in the window if that crash-stickies.
    uint32_t m_RenderWidth = 0;
    uint32_t m_RenderHeight = 0;
    // Eye MSAA sample count (from bmvr::g_Msaa, 0 = off). Only the private eye
    // colour + depth surfaces are multisampled; 1x submit textures carry the
    // Vulkan desc.
    uint32_t m_AntiAliasing = 0;
    bool UseVrMsaa() const
    {
        return m_AntiAliasing == 2 || m_AntiAliasing == 4
            || m_AntiAliasing == 8 || m_AntiAliasing == 16;
    }
    float m_Aspect = 1.f;
    // OffCenterEyes: the union frustum is fov=m_Fov, aspect=m_OffCenterAspect
    // (tanX/tanY over both eyes); each eye renders the sub-rectangle
    // m_OffCenterFrac[eye] = {left, right, bottom, top} (0..1 of the union).
    bool m_OffCenterActive = false;
    float m_OffCenterAspect = 1.f;
    float m_OffCenterFrac[2][4]{};
    // Runtime per-eye tangents {left, right, down, up} (both modes).
    float m_EyeTan[2][4]{};
    bool m_EyeTanValid = false;
    // Per-eye rendered rectangle in tangent space {L, R, D, U}, unscoped
    // (stereoEye 1 = left, 2 = right): the runtime eye with OffCenterEyes,
    // else the symmetric frustum (tan(m_Fov / 2), vertical from rtAspect, 0 =
    // the eye RT's aspect). The left eye's right edge is pushed out by
    // LeftEyeCullPad so its culling also covers the right eye's view.
    bool EyeRenderRect(int stereoEye, float rect[4], float rtAspect = 0.f) const;
    // True when the eye's rectangle is not the symmetric frustum (render it
    // off-centre, submit its explicit FOV).
    bool EyeRenderIsCustom(int stereoEye) const;
    float LeftEyeCullPadTan() const;
    float EyeRtAspect() const;
    // CViewSetup for a custom eye: centred fov/aspect holding the rectangle
    // (scope-aware) and the 0..1 sub-rectangle {left, right, bottom, top}.
    bool EyeOffCenterView(int stereoEye, float& fovDeg, float& aspect, float frac[4]) const;
    // Horizontal fov / aspect the engine renders this eye with.
    float EyeRenderFov(int stereoEye) const;
    bool EyeRenderAspect(int stereoEye, float& aspect) const;
    // Overlay reference-frustum NDC -> this eye's NDC: ndc' = ndc * s + o.
    bool OffCenterNdc(int stereoEye, float& sx, float& ox, float& sy, float& oy) const;
    // Game units -> pixels of the eye image (w x h) an overlay is drawn into: the union frustum plus this eye's
    // off-centre remap. The one place that decides fov and aspect for everything the mod draws over the eyes.
    struct EyeProjection
    {
        Vector eye, fwd, right, up;
        float w = 0.f, h = 0.f, aspect = 1.f, fov = 0.f, tanHalf = 1.f;
        float sx = 1.f, ox = 0.f, sy = 1.f, oy = 0.f;   // OffCenterNdc

        // False nearer than minZ units (or behind the eye).
        bool Project(const Vector& world, float& px, float& py, float& rhw, float minZ = 0.5f) const
        {
            const Vector d = world - eye;
            const float z = d.Dot(fwd);
            if (z < minZ)
                return false;
            rhw = 1.f / z;
            const float ndcX = (d.Dot(right) * rhw) / tanHalf * sx + ox;
            const float ndcY = ((d.Dot(up) * rhw) * aspect) / tanHalf * sy + oy;
            px = (ndcX * 0.5f + 0.5f) * w;
            py = (-ndcY * 0.5f + 0.5f) * h;
            return true;
        }
        // Also false more than `margin` pixels outside the image.
        bool ProjectVisible(const Vector& world, float& px, float& py, float margin) const
        {
            float rhw;
            return Project(world, px, py, rhw, 4.f) && px > -margin && py > -margin && px < w + margin && py < h + margin;
        }
        // For vertex shaders that take eye space (vr_holo_look.h kQuadVs): x, y = scale (right, up), z, w = off-centre offset.
        void ShaderScale(float out[4]) const
        {
            out[0] = sx / tanHalf;
            out[1] = sy * aspect / tanHalf;
            out[2] = ox;
            out[3] = oy;
        }
    };
    // False when there is no usable field of view (draw nothing).
    bool MakeEyeProjection(int stereoEye, UINT w, UINT h, const Vector& eyeOrig, const Vector& fwd,
        const Vector& right, const Vector& up, EyeProjection& out) const;
    // Fixed-function state of a textured overlay quad (screen-space vertices, texture x vertex colour).
    static void SetLinearClampSampler(IDirect3DDevice9* device);
    static void BindOverlayTexture(IDirect3DDevice9* device, IDirect3DTexture9* tex);
    // Seconds (wraps at 600), one value per presented frame so both eyes animate alike. Eye overlay code only.
    float OverlaySeconds() const;
    bool AnyEyeOffCenter() const { return EyeRenderIsCustom(1) || EyeRenderIsCustom(2); }
    // l/r/d/u = tangents of each eye's left/right/down/up half-angles.
    void SetupOffCenter(const float leftEye[4], const float rightEye[4]);
    float m_Fov = 90.f;
    // Per-eye CalcFovFromProjection (widest of the four raw half-angles).
    float m_FovLeft = 90.f;
    float m_FovRight = 90.f;
    float m_VRScale = 39.37f;
    float m_Ipd = 0.063f;
    float m_IpdScale = 1.0f;
    float m_EyeZ = 0.0f;

    Vector m_HmdForward{};
    Vector m_HmdRight{};
    Vector m_HmdUp{};
    Vector m_HmdPosAbs{};
    Vector m_HmdPosAbsZero{};
    bool m_HmdOriginLatched = false;
    QAngle m_HmdAngAbs{};
    QAngle m_HmdAngAbsZero{};
    // Right-hand tracking in the same Source space as m_HmdPosAbs (sd805 / Portal 2).
    bool m_ControllerPoseValid = false;
    Vector m_RightControllerPosAbs{};
    QAngle m_RightControllerAngAbs{};
    Vector m_RightControllerForward{};
    Vector m_RightControllerRight{};
    Vector m_RightControllerUp{};
    float m_RightControllerSpeedMs = 0.f;
    Vector m_RightControllerRelVel{};
    Vector m_HmdTrackForward{};
    vr::HmdMatrix34_t m_RightControllerTracking{};
    bool m_RightControllerTrackingValid = false;
    // Physical left/right (not gameplay-swapped). Gun still uses m_RightController*
    // filled from AimControllerRole(). Independent hand meshes use these.
    Vector m_LeftControllerPosAbs{};
    QAngle m_LeftControllerAngAbs{};
    // Per physical hand (0 = left): the grip pose's x, y, z axes in the frame of the hand's angles (forward, right,
    // up), which are the aim pose's on some controllers.
    Vector m_CtrlGripAxes[2][3]{};
    vr::HmdMatrix34_t m_LeftControllerTracking{};
    vr::TrackedDeviceIndex_t m_LeftControllerDevice = vr::k_unTrackedDeviceIndexInvalid;
    bool m_LeftControllerTrackingValid = false;
    Vector m_PhysicalRightPosAbs{};
    QAngle m_PhysicalRightAngAbs{};
    vr::HmdMatrix34_t m_PhysicalRightTracking{};
    vr::TrackedDeviceIndex_t m_PhysicalRightDevice = vr::k_unTrackedDeviceIndexInvalid;
    bool m_PhysicalRightTrackingValid = false;
    Vector m_ViewmodelForward{};
    Vector m_ViewmodelRight{};
    Vector m_ViewmodelUp{};
    mutable std::recursive_mutex m_ControllerMutex;
    std::string m_LastViewmodelModel;
    // Everything derived from m_LastViewmodelModel by substring matching,
    // computed once in NoteViewmodelModel when the model changes. The pose /
    // scale / two-hand / numpad lookups used to lowercase-copy the model path
    // (heap allocation) and run 20-40 strstr per call, several calls per
    // DrawModelExecute and per attachment query. Guarded by m_ControllerMutex.
    struct ViewmodelClass
    {
        std::string numpadKey;      // vm_numpad key ("" = no model)
        float ox = 0.f, oy = 0.f, oz = 0.f;   // built-in pose table (Source units)
        float ax = 0.f, ay = 0.f, az = 0.f;   // built-in angle table (degrees)
        float fixedScale = 0.f;     // >0: use this instead of g_ViewmodelScale
        float scaleMul = 1.f;       // multiplier on top of the base scale
        // This game's own model has hand-tuned pose values (no auto pose).
        bool poseTunedForGame = false;
        // Auto pose (vm_autopose) not measured yet for this model: classify
        // again once NoteViewmodelIdlePose has it.
        bool autoPosePending = false;
        bool shotgun = false;
        bool crowbar = false;
        bool scoped = false;
        bool rpg = false;
        bool gluon = false;
        bool mp5 = false;
        bool glock = false;
        bool crossbow = false;
        bool revolver = false;
        // Long guns / pistols: off-hand can wrap the model. Table is meters
        // from the rear grip along F/R/U. L_Wrist is used only when
        // offhandUseBone is set (MP5 magwell / pistol monitor pose are wrong).
        bool twoHand = false;
        bool offhandUseBone = false;
        bool offhandPistol = false;
        float offhandMetersX = 0.f;
        float offhandMetersY = 0.f;
        float offhandMetersZ = 0.f;
        // Extra grab length along +F from the point, so a pump/handguard is a
        // rail instead of a single rear bone.
        float offhandRailMeters = 0.f;
        // Radius around the rail within which a squeeze grabs (long guns).
        float offhandEnterMeters = 0.05f;
    };
    ViewmodelClass m_VmClass;
    int m_VmClassAutoPoseMode = -1;   // g_GunAutoPose the class was built with
    static void ClassifyViewmodel(const char* modelName, ViewmodelClass& out);
    // Lock-free-ish mirror of the class flags for hot hooks (sprite quads,
    // beam FX) that must not take m_ControllerMutex per call.
    std::atomic<uint32_t> m_VmClassFlags{ 0 };
    enum : uint32_t
    {
        kVmFlagShotgun = 1u << 0,
        kVmFlagCrowbar = 1u << 1,
        kVmFlagScoped = 1u << 2,
        kVmFlagRpg = 1u << 3,
        kVmFlagGluon = 1u << 4,
        kVmFlagMp5 = 1u << 5,
        kVmFlagGlock = 1u << 6,
        kVmFlagCrossbow = 1u << 7,
        kVmFlag357 = 1u << 8,
        kVmFlagSnark = 1u << 9,
        kVmFlagSatchel = 1u << 10,
        kVmFlagSideHandle = 1u << 11,   // tau / gluon: support hand on the side handle
        kVmFlagTau = 1u << 12,          // haptics: the shot per gun
        kVmFlagHivehand = 1u << 13,
    };
    // Manual MP5 magazine (VrMagReload): eject / hip grab / seat, game thread.
    void UpdateMagReload(uint32_t& buttons);
    void UpdateGrenadePin(uint32_t& buttons);
    // Snark hand throw (VrHandThrow): trigger held = nothing, let go = the
    // game's throw (pulsed), from the hand at the hand's speed (server hooks).
    void UpdateSnarkThrow(uint32_t& buttons);
    // GetTickCount until which a snark throw of the local player is a hand
    // throw (set at the trigger release).
    static constexpr unsigned kHandThrowWindowMs = 1500;   // the release counts for this long
    std::atomic<unsigned> m_SnarkHandThrowUntil{ 0 };
    std::atomic<bool> m_ThrowFromLeft{ false }; // satchel: throw samples from the left hand
    int MagReloadWeaponNow(bool holstered = false) const;
    // Which of the guns of MagReload::Def the viewmodel is (kWeaponNone: another), whatever the reload setting.
    int MagReloadWeaponKind() const;
    // The carried RPG's client entity (in hand or not), null if none.
    C_BaseEntity* CarriedRpgEntity();
    // Counts up each time the hands finish a manual reload (the mod stops
    // blocking the trigger); hooks.cpp ApplyFastFire. Crowbar: counts up at
    // each motion hit (its game wait cut with CrowbarFastRefire).
    unsigned ManualReadySeq() const { return m_ManualReadySeq.load(std::memory_order_acquire); }
    unsigned MeleeHitSeq() const { return m_MeleeHitSeq.load(std::memory_order_acquire); }
    // Left controller world pose for the viewmodel draw (render thread).
    bool OffhandWorldPoseForDraw(Vector& pos, QAngle& ang) const;
    // The physical left (false) / right (true) controller's world pose, from
    // the same sample as the gloves and the gun.
    bool HandWorldPoseForDraw(bool rightPhysical, Vector& pos, QAngle& ang, bool wanted = false) const;
    bool ViewmodelIsShotgun() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagShotgun) != 0; }
    bool ViewmodelIsCrossbow() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagCrossbow) != 0; }
    bool ViewmodelIs357() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlag357) != 0; }
    bool ViewmodelIsSnark() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagSnark) != 0; }
    bool ViewmodelIsSatchel() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagSatchel) != 0; }
    // Satchel drawn with VrSatchelHands: bag in the left hand, detonator in the right.
    bool SatchelHandsActive() const;
    bool ViewmodelIsGlock() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagGlock) != 0; }
    bool ViewmodelIsMp5() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagMp5) != 0; }
    // Viewmodel sequence is a reload/draw/holster/pump-style action: the
    // gun moves away from the aim, so the laser beam is hidden.
    void NoteViewmodelBeamHidden(bool hide) { m_ViewmodelBeamHidden.store(hide, std::memory_order_relaxed); }
    // Muzzle in the gun frame, from the bones as drawn (viewmodel DME).
    void NoteDrawnMuzzleLocal(const Vector& local);
    // Left-handed mode: normal of the plane the gun is reflected across, in
    // the gun's own frame (forward, right, up) = the aim's right vector.
    // Not the gun's right: the per-weapon pose angles turn the gun off the
    // aim, and a reflection across the gun's own plane doubled that turn.
    Vector GunMirrorNormalLocal() const;
    // Viewmodel clip state (game thread, weapon's own viewmodel header):
    // idle / lowered (idletolow, lowidle, lowtoidle) / other. The stock
    // off-hand finger sample waits for a settled idle.
    enum : int { kVmLowerIdle = 0, kVmLowerLowered = 1, kVmLowerOther = 2 };
    void NoteViewmodelLowerState(int state, const void* studioHdr);
    bool ViewmodelIsRpg() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagRpg) != 0; }
    bool ViewmodelIsGluon() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagGluon) != 0; }
    bool ViewmodelHasSideHandle() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagSideHandle) != 0; }
    bool ViewmodelIsScoped() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagScoped) != 0; }
    bool ViewmodelIsCrowbar() const { return (m_VmClassFlags.load(std::memory_order_relaxed) & kVmFlagCrowbar) != 0; }
    bool m_HasViewmodelBake = false;
    float m_ViewmodelBakeOx = 0.f;
    float m_ViewmodelBakeOy = 0.f;
    float m_ViewmodelBakeOz = 0.f;
    bool m_FirstAttackLogged = false;
    uint32_t m_FirstAttackPresentTick = 0;
    int m_FirstAttackSpikeLogs = 0;
    std::mutex m_PoseMutex;
    vr::TrackedDevicePose_t m_WaitedPoses[vr::k_unMaxTrackedDeviceCount]{};
    vr::HmdMatrix34_t m_HmdTrackingPose{};
    vr::HmdMatrix34_t m_StereoFrameTrackingPose{};
    bool m_StereoFrameTrackingPoseValid = false;
    std::atomic<DWORD> m_WaitedPoseTick{ 0 };
    int m_Hl2vrCallQueueSlot = -1;
    bool m_Hl2vrCallQueueProbed = false;
    // Source slot 146 can return a non-null non-queue on BM. Remember it so
    // ProbeCallQueue does not latch 146 after QueueFunctorInternal SEH-fails.
    int m_McCallQueueFailedSlot = -1;
    // Queued: set on the main thread when this pair's eye copy is queued, Done:
    // set on the material thread when it ran; both reset by the main thread at
    // the start of each pair and read by Present on the material thread, hence
    // atomic.
    std::atomic<bool> m_McEyeCopyQueued{ false };
    std::atomic<bool> m_McEyeCopyDone{ false };
    // GetTickCount of the last material-thread eye copy (McCompositeEyesToRing),
    // 0 = none since the pipeline reset. Written and read on the material
    // thread (it also runs Present in MulticoreMode).
    std::atomic<DWORD> m_McCompositeTick{ 0 };
    // False from a loading phase until the next multicore pair is drawn: the
    // eyes still hold the pair from before the load, never published again.
    std::atomic<bool> m_McPairSinceLoad{ true };
    DWORD m_FirstPairWaitTick = 0;   // first Present after the pass-through warmup without a stereo pair (0 = none)
    DWORD m_McAfterLoadTick = 0;     // first Present back in gameplay after a load (0 = not yet)
    // Eye copies that failed to queue (main thread counts up). Present compares
    // it with the count it saw last (m_McQueueFailSeen, material thread only):
    // a new failure means the eyes hold a pair nobody published, so the
    // duplicate skip must not apply and the Present fallback sends it.
    std::atomic<uint32_t> m_McQueueFailSeq{ 0 };
    uint32_t m_McQueueFailSeen = 0;
    Vector m_SetupOrigin{};
    Vector m_SetupOriginToHMD{};
    float m_StereoZNear = 7.f;
    float m_StereoZFar = 28377.f;
    Vector m_FlashlightOrigin{};
    Vector m_FlashlightForward{};
    bool m_FlashlightLive = false;
    bool m_VrGlovesDrawnIntoScene = false;
    IDirect3DBaseTexture9* m_SceneCubemap = nullptr;

    vr::VRTextureBounds_t m_TextureBounds[2]{};

    enum TextureID
    {
        Texture_None = -1,
        Texture_LeftEye,
        Texture_RightEye,
        Texture_LeftEyeSubmit,
        Texture_RightEyeSubmit,
        Texture_NekoPostLinearInput,
        Texture_NekoPostSmallInput,
        Texture_HUD,
        Texture_Scope,
        Texture_RearMirror,
        Texture_DesktopMirror,
        Texture_Blank,
        // Rotating OpenXR publish copies. Deliberately has no branch in the
        // DXVK CreateTexture post-create chain: it must only make the texture
        // exportable, never bind itself to m_D9*EyeSurface / m_VK*.
        Texture_OpenXrPublish,
        // GMod vrmod 2W x 3H shared ring. Exportable so the helper can UV-crop
        // band (M-2) without a game-thread StretchRect.
        Texture_McRing
    };

    TextureID m_CreatingTextureID = Texture_None;

    ITexture* m_LeftEyeTexture = nullptr;
    ITexture* m_RightEyeTexture = nullptr;
    ITexture* m_LeftEyeSubmitTexture = nullptr;
    ITexture* m_RightEyeSubmitTexture = nullptr;
    ITexture* m_NekoPostLinearInputTexture = nullptr;
    ITexture* m_NekoPostSmallInputTexture = nullptr;
    ITexture* m_HUDTexture = nullptr;
    ITexture* m_ScopeTexture = nullptr;
    ITexture* m_RearMirrorTexture = nullptr;
    ITexture* m_DesktopMirrorTexture = nullptr;
    ITexture* m_BlankTexture = nullptr;

    IDirect3DSurface9* m_D9LeftEyeSurface = nullptr;
    IDirect3DSurface9* m_D9RightEyeSurface = nullptr;
    IDirect3DSurface9* m_D9LeftEyeDepthSurface = nullptr;
    IDirect3DSurface9* m_D9RightEyeDepthSurface = nullptr;
    IDirect3DSurface9* m_D9LeftEyeSubmitSurface = nullptr;
    IDirect3DSurface9* m_D9RightEyeSubmitSurface = nullptr;
    IDirect3DSurface9* m_D9NekoPostLinearInputSurface = nullptr;
    IDirect3DSurface9* m_D9NekoPostSmallInputSurface = nullptr;
    IDirect3DPixelShader9* m_D9NekoPostOutputTransferPixelShader = nullptr;
    IDirect3DDevice9* m_D9NekoPostOutputTransferShaderDevice = nullptr;
    IDirect3DTexture9* m_D9HUDTexture = nullptr;
    IDirect3DSurface9* m_D9HUDSurface = nullptr;
    // What the helper reads (m_VKHUD): a copy of m_D9HUDSurface made when a
    // paint is complete. The helper copies the shared image at its own time;
    // reading the RT VGUI clears and repaints every frame showed half-painted
    // or empty layers (title text / pause menu flicker, 2026-11-17).
    IDirect3DTexture9* m_D9HUDPublishTexture = nullptr;
    IDirect3DSurface9* m_D9HUDPublishSurface = nullptr;
    IDirect3DSurface9* m_D9ScopeSurface = nullptr;
    IDirect3DTexture9* m_D9ScopeTexture = nullptr;   // m_D9ScopeSurface is its level 0
    IDirect3DTexture9* m_D9ScopeLensScratchTexture = nullptr;
    IDirect3DSurface9* m_D9ScopeLensScratchSurface = nullptr;
    IDirect3DTexture9* m_D9ScopeLensTexture = nullptr;
    IDirect3DSurface9* m_D9ScopeLensSurface = nullptr;
    IDirect3DSurface9* m_D9RearMirrorSurface = nullptr;
    IDirect3DTexture9* m_D9DesktopMirrorTexture = nullptr;
    IDirect3DSurface9* m_D9DesktopMirrorSurface = nullptr;
    IDirect3DSurface9* m_D9BlankSurface = nullptr;
    IDirect3DSurface9* m_D9FrameColorSurface = nullptr;
    IDirect3DTexture9* m_D9LeftEyeTexture = nullptr;
    IDirect3DTexture9* m_D9RightEyeTexture = nullptr;
    IDirect3DTexture9* m_D9LeftEyeSubmitTexture = nullptr;
    IDirect3DTexture9* m_D9RightEyeSubmitTexture = nullptr;
    IDirect3DTexture9* m_D9FrameColorTexture = nullptr;

    SharedTextureHolder m_VKLeftEye;
    SharedTextureHolder m_VKRightEye;
    SharedTextureHolder m_VKBackBuffer;
    SharedTextureHolder m_VKHUD;
    SharedTextureHolder m_VKScope;
    SharedTextureHolder m_VKScopeLens;
    SharedTextureHolder m_VKRearMirror;
    SharedTextureHolder m_VKBlankTexture;
    SharedTextureHolder m_VKMcRing;
    bool m_BackBufferTextureValid = false;

    mutable TextureStateMutex m_TextureMutex;

    bool m_IsVREnabled = false;
    bool m_IsInitialized = false;
    std::atomic<bool> m_RenderedNewFrame{ false };
    std::atomic<bool> m_RenderedHud{ false };
    std::atomic<bool> m_NativeDesktopHudPainted{ false };
    bool m_MenuBlankSubmitted = false;
    std::atomic<bool> m_HasSubmittedSceneFrame{ false };
    std::atomic<uint32_t> m_SubmitPoseToken{ 0 };
    std::atomic<uint32_t> m_LastSubmittedPoseToken{ 0 };
    std::atomic<bool> m_SubmitInFlight{ false };
    std::atomic<uint32_t> m_LastSubmittedCompositorFrameIndex{ 0 };
    std::atomic<bool> m_CreatedVRTextures{ false };
    bool m_SkipBlockingPoseWait = false;
    std::atomic<int> m_LastPoseWaitError{ static_cast<int>(vr::VRCompositorError_None) };
    std::atomic<uint32_t> m_RenderCompletedFrameId{ 0 };
    std::atomic<uint32_t> m_LastSubmittedFrameId{ 0 };
    std::atomic<uint32_t> m_QueuedSubmitStaleStreak{ 0 };
    std::atomic<uint64_t> m_PresentExclusiveLockWaitUsLast{ 0 };
    std::atomic<uint64_t> m_PresentExclusiveLockWaitUsMax{ 0 };
    std::atomic<uint32_t> m_PresentCallCount{ 0 };
    std::atomic<uint64_t> m_PresentFrameIntervalUsMax{ 0 };
    std::atomic<uint32_t> m_SubmitVRTexturesEntryCount{ 0 };
    std::atomic<uint32_t> m_SubmitInFlightSkipCount{ 0 };
    std::atomic<uint32_t> m_CompositorFrameIndexDedupSkipCount{ 0 };
    std::atomic<uint32_t> m_ActualCompositorSubmitCount{ 0 };  // stats line in d3d9_device.cpp; 0 since OpenVR left
    std::atomic<uint32_t> m_SubmitEyeNoneCount{ 0 };
    std::atomic<uint32_t> m_SubmitEyeAlreadySubmittedCount{ 0 };
    std::atomic<uint32_t> m_SubmitEyeOtherErrorCount{ 0 };
    std::atomic<uint32_t> m_PoseWaitCount{ 0 };
    std::atomic<uint32_t> m_PoseWaitOvershootCount{ 0 };
    std::atomic<uint64_t> m_PoseWaitOvershootUsMax{ 0 };
    std::atomic<uint32_t> m_RenderThreadId{ 0 };
    std::atomic<bool> m_QueuedDesktopMirrorPreOverlayReady{ false };
    std::atomic<bool> m_QueuedEyeSubmitIsolationReady{ false };

    int m_QueuedSubmitWaitMs = 0;
    bool m_RenderPipelineDebugLog = false;
    float m_RenderPipelineDebugLogHz = 1.0f;
    bool m_ShadowTweaksEnabled = false;
    std::atomic<bool> m_DesktopMirrorHasImage{ false };
    bool m_DesktopMirrorEnabled = false;
    int m_DesktopMirrorEye = 1;
    bool m_DesktopMirrorKeepAspect = true;
    bool m_DesktopMirrorLinearFilter = true;
    bool m_DesktopMirrorHidePluginOverlaysRequested = false;
    bool m_DesktopMirrorHidePluginOverlays = false;
    bool m_ItemModelLabelEnabled = false;
    bool m_D3DAimLineOverlayEnabled = false;
    std::array<IDirect3DSurface9*, 2> m_D3DAimLineOverlayBackupSurfaces{};
    std::array<bool, 2> m_D3DAimLineOverlayBackupValid{};

    // Fields required by L4D2VR's d3d9_device.cpp Present path. Defaults keep
    // the queued/overlay/spike branches inactive.
    mutable std::recursive_mutex m_SourceRenderConsumerGate;
    std::atomic<uint32_t> m_SourceRenderQueueBuildCount{ 0 };
    std::atomic<uint32_t> m_SourceRenderQueueAuxPendingCount{ 0 };
    std::atomic<bool> m_SourceRenderQueueOwnershipUncertain{ false };
    std::atomic<uint32_t> m_SourceRenderQueueMarkerQueuedId{ 0 };
    std::atomic<uint32_t> m_SourceRenderQueueMarkerCompletedId{ 0 };
    inline bool IsSourceRenderQueueBusy() const
    {
        if (m_SourceRenderQueueBuildCount.load(std::memory_order_acquire) != 0)
            return true;
        if (m_SourceRenderQueueAuxPendingCount.load(std::memory_order_acquire) != 0)
            return true;
        if (m_SourceRenderQueueOwnershipUncertain.load(std::memory_order_acquire))
            return true;
        return m_SourceRenderQueueMarkerQueuedId.load(std::memory_order_acquire) !=
            m_SourceRenderQueueMarkerCompletedId.load(std::memory_order_acquire);
    }

    bool m_PresentSpikeDebugLog = false;
    float m_PresentSpikeThresholdMs = 32.0f;
    float m_PresentSpikeDebugLogHz = 1.0f;
    uint64_t m_PresentSpikeUpdatePrePoseUs = 0;
    uint64_t m_PresentSpikeUpdatePosesUs = 0;
    uint64_t m_PresentSpikeUpdateSettingsUs = 0;
    uint64_t m_PresentSpikeUpdateSubmitUs = 0;
    uint64_t m_PresentSpikeUpdatePlayerUs = 0;
    uint64_t m_PresentSpikeUpdateTrackingUs = 0;
    uint64_t m_PresentSpikeUpdateInputUs = 0;
    uint64_t m_PresentSpikeUpdateTailUs = 0;
    uint64_t m_PresentSpikeSubmitTimingDataUs = 0;
    uint64_t m_PresentSpikeSubmitTextureLockUs = 0;
    uint64_t m_PresentSpikeSubmitPrepareUs = 0;
    uint64_t m_PresentSpikeSubmitQueueLockUs = 0;
    uint64_t m_PresentSpikeSubmitOverlayBindUs = 0;
    uint64_t m_PresentSpikeSubmitLeftEyeUs = 0;
    uint64_t m_PresentSpikeSubmitRightEyeUs = 0;
    uint64_t m_PresentSpikeSubmitFinishUs = 0;
    uint64_t m_PresentSpikeSubmitHandHudUs = 0;
    uint64_t m_PresentSpikeSubmitSlotGateUs = 0;
    int m_PresentSpikeSubmitSlotIndex = 0;
    uint32_t m_PresentSpikeSubmitSlotLast = 0;
    bool m_PresentSpikeSubmitSlotSkipped = false;
    bool m_PresentSpikeSubmitSlotAdvanced = false;
    std::atomic<uint32_t> m_PresentSpikeEndFrameSeq{ 0 };
    std::atomic<uint64_t> m_PresentSpikeEndFrameEntryUs{ 0 };
    std::atomic<uint64_t> m_PresentSpikeEndFrameExitUs{ 0 };
    std::atomic<uint32_t> m_PresentSpikeEndFrameThreadId{ 0 };

    std::atomic<bool> m_QueuedCompositorSubmitPending{ false };
    std::atomic<uint64_t> m_QueuedCompositorSubmitTotalUsLast{ 0 };
    std::atomic<uint64_t> m_QueuedCompositorSubmitSlotUsLast{ 0 };
    std::atomic<uint64_t> m_QueuedCompositorSubmitQueueUsLast{ 0 };
    std::atomic<uint64_t> m_QueuedCompositorSubmitEyesUsLast{ 0 };
    std::atomic<uint64_t> m_QueuedCompositorSubmitHandoffUsLast{ 0 };
    std::atomic<uint32_t> m_QueuedCompositorSubmitQueuedCount{ 0 };
    std::atomic<uint32_t> m_QueuedCompositorSubmitCompletedCount{ 0 };
    std::atomic<uint32_t> m_QueuedCompositorSubmitErrorCount{ 0 };

    bool m_HmdPoseValid = false;
    bool m_SafeLookActive = false;
    bool m_LookApplyEnabled = false;
    float m_PrevAppliedHmdYaw = 0.f;
    float m_PrevAppliedHmdPitch = 0.f;
    bool m_SoftPitchLook = false;
    bool m_ProcessInputEnabled = false;
    std::atomic<bool> m_ActionsReady{ false };
    vr::VRActionHandle_t m_ActionJump = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionPrimaryAttack = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionSecondaryAttack = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionReload = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionUse = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionWalk = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionTurn = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionBooleanTurnLeft = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionBooleanTurnRight = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionNextItem = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionPrevItem = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionResetPosition = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionCrouch = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionCrouchToggle = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionFlashlight = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionInventoryGripLeft = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionScoreboard = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionPause = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionSprint = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionMenuSelect = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionMenuBack = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionMenuUp = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionMenuDown = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionMenuLeft = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionMenuRight = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionWeaponMenu = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionInventoryQuickSwitch = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionSkeletonLeft = vr::k_ulInvalidActionHandle;
    vr::VRActionHandle_t m_ActionSkeletonRight = vr::k_ulInvalidActionHandle;
    uint32_t m_CompositorHandoffSlowCount = 0;
    std::atomic<float> m_WalkForward{ 0.f };
    std::atomic<float> m_WalkSide{ 0.f };
    std::atomic<uint32_t> m_HeldButtons{ 0 };
    std::atomic<float> m_RotationOffsetY{ 0.f };
    std::atomic<uint32_t> m_PendingImpulse{ 0 };
    std::atomic<int> m_PendingInvDelta{ 0 };
    std::atomic<int> m_PendingWeaponSelect{ 0 };
    std::atomic<bool> m_PendingQuickSave{ false };
    std::atomic<bool> m_PendingQuickLoad{ false };
    // Button mapping (OpenXR helper, protocol 18): while active, the mappable
    // OpenXR action slots come from m_MappedDigital instead of the helper's
    // fixed bindings (GetDigitalActionData). Menus / the VR panel use the
    // fixed layout; a legacy slot still held at that switch reads released
    // until it is let go (m_LegacyMask).
    bmvr::ButtonMapper m_ButtonMapper;
    bool m_ButtonMapActive = false;
    bool m_MappedOverride[L4D2VR_OPENXR_ACTION_COUNT] = {};
    L4D2VROpenXrDigitalActionDesc m_MappedDigital[L4D2VR_OPENXR_ACTION_COUNT] = {};
    mutable bool m_LegacyMask[L4D2VR_OPENXR_ACTION_COUNT] = {};
    // VR recoil (g_VrRecoil): current upward kick in degrees, decays; added
    // to the aim and the viewmodel basis.
    std::atomic<float> m_RecoilKickDeg{ 0.f };
    void* m_RecoilWeapon = nullptr;
    int m_RecoilClip = -1;
    DWORD m_RecoilLastMs = 0;
    DWORD m_RecoilAttackMs = 0;
    // Rapid-fire climb (g_RecoilClimb*): heat in shots (cools ~4/s), climb up (deg) and
    // sideways (deg, + = left), added to the aim and the viewmodel basis like the kick.
    float m_RecoilHeat = 0.f;
    std::atomic<float> m_RecoilClimbDeg{ 0.f };
    std::atomic<float> m_RecoilClimbYawDeg{ 0.f };
    uint32_t m_RecoilRng = 0x9E3779B9u;
    void UpdateVrRecoil();
    // Gun weight (g_GunWeight, A/B 2026-12-11): the drawn gun's turn follows
    // the basis the hands ask for through an angular spring-damper about the
    // gun hand (ApplyGunWeight), simulated in tracking space (stick turns do
    // not swing it). m_GunWeightFrom -> m_GunWeightTo = the basis asked for ->
    // the drawn one (world), for GetAimAngles' one-hand path.
    Vector m_GunWeightBasis[3]{};
    Vector m_GunWeightAngVel{};       // rad/s, tracking space
    long long m_GunWeightLastUs = 0;
    std::string m_GunWeightKey;
    bool m_GunWeightSim = false;
    Vector m_GunWeightFrom[3]{};
    Vector m_GunWeightTo[3]{};
    bool m_GunWeightAimValid = false;
    std::atomic<bool> m_GunWeightLive{ false };
    // Recoil through the spring (always while gun weight is on): muzzle-up kick in
    // degrees queued by UpdateVrRecoil, taken by the next ApplyGunWeight.
    std::atomic<float> m_GunWeightKickDeg{ 0.f };
    // Heavy lift (g_GunWeightLift): two-hand -> one-hand edge, time of the last release.
    bool m_GunWeightWasTwoHand = false;
    long long m_GunWeightReleaseUs = 0;
    // Release hold (g_GunWeightReleaseHold): turn (axis * rad, tracking space) from the
    // gun hand's aim to where the gun is held after letting go; its size at release,
    // fade progress 0..1, and the gun hand's aim last frame (wrist turns take it up).
    Vector m_GunWeightHold{};
    float m_GunWeightHoldStart = 0.f;
    float m_GunWeightHoldT = 0.f;
    Vector m_GunWeightPrevAim[3]{};
    bool m_GunWeightPrevAimValid = false;
    void ApplyGunWeight();
    // Gun HUD turn (TwoHandGunHudAngles): from the one-hand basis to the drawn one.
    void SetGunHudTurn(const Vector from[3], const Vector to[3], const Vector& gunTracking);
    bool m_AmmoGrabReady = false;     // UpdateMagReload: a grip at the ammo zone would take ammo now
    bool m_GestureZoneLeft = false;   // last frame: left hand in one of its gesture zones
    bool m_GestureZoneRight = false;  // last frame: right hand in a shoulder/hip zone (or just left one)
    // Saves keep the player's view angles, and gameplay usercmds carry the
    // controller aim, so a load faced where the gun pointed. Before a quick
    // save or a pause (saves from the pause menu) a few usercmds send the head's
    // angles instead; the action waits until the server has had them.
    static constexpr int kHeadAimCmds = 3;
    static constexpr ULONGLONG kHeadAimWaitMs = 300;
    bool m_HeadAimWanted = false;
    int m_HeadAimSent = 0;
    ULONGLONG m_HeadAimGiveUpMs = 0;
    // Main thread. True when the action may run now; otherwise starts or
    // continues the head-aim hold.
    bool HeadAimReadyForSave();
    bool TakeHeadAimCmd();
    std::atomic<int> m_PendingPauseCmd{ 0 };   // 1 setpause, 2 unpause
    bool m_SettingsPausedGame = false;
    std::atomic<uint32_t> m_PendingWeaponSounds{ 0 };
    std::atomic<int> m_PendingWeaponSoundKind{ 0 };
    std::atomic<int> m_PendingWeaponSoundEntity{ 0 };
    std::atomic<uint32_t> m_PendingFireHaptic{ 0 };
    std::atomic<int> m_PendingGameUi{ 0 };
    std::atomic<int> m_PendingQuit{ 0 };
    bool m_GameUiVisible = false;
    std::atomic<bool> m_AppActivated{ true };
    DWORD m_GameUiActivateMs = 0;
    DWORD m_MenuLastVisibleMs = 0;
    int m_MenuPointerHand = 1;
    // Last time the right hand's ray hit the menu panel (right has priority).
    DWORD m_MenuRightHitMs = 0;
    void* m_EngineVGuiFromPaint = nullptr;
    void* m_VguiPanel = nullptr; // vgui2.dll VGUI_Panel009
    unsigned int m_TitleHudPanels[kTitleHudCount] = {};
    int m_TitleHudSearches = 0;
    // Panels resized to the HUD RT for the title paint, with their own sizes.
    unsigned int m_TitleFitPanels[16] = {};
    int m_TitleFitSizes[16][2] = {};
    int m_TitleFitCount = 0;
    unsigned long long m_TitleHudNextSearchMs = 0;
    bool m_TitleHudActive = false;
    // A suit boot-up sequence is on the title layer (head-locked).
    bool m_BootHudActive = false;
    // Captions (HudCloseCaption) are on the title layer (head-locked).
    bool m_CaptionHudActive = false;
    bool m_CaptionOnly = false;          // captions are the only title panel up
    float m_CaptionCentreY = 0.717f;     // caption box centre, fraction of the screen height
    // The HUD RT paint in flight is the title layer (no menu cursor / colour
    // fix). Read on the material thread for the queued end.
    std::atomic<bool> m_HudPaintTitle{ false };
    bool m_PressedTurn = false;
    bool m_StereoEyesDrawnThisFrame = false;
    // 0 = mono, 1 = left, 2 = right. Matches Source StereoEye_t.
    int m_StereoEye = 0;
    bool m_HasStereoBodyOrigin = false;
    Vector m_StereoBodyOrigin{};
    // The body (pre-HMD camera) origin hands, gun, HUD and traces are placed
    // from: the stereo frame's copy while one is set, else this frame's setup
    // origin. Use this, never the members directly (the choice was written
    // out ~35 times, in three slightly different variants). The real head =
    // GetViewOrigin(BodyOrigin()); physical crouch keeps m_SetupOrigin at
    // standing height, so never trace "from the eye" with it.
    Vector BodyOrigin() const
    {
        return (m_HasStereoBodyOrigin && m_StereoBodyOrigin.LengthSqr() > 1.f) ? m_StereoBodyOrigin : m_SetupOrigin;
    }
    bool m_StereoCopyOffset = false;
    bool m_SeenGameplay = false;
    // Loading a save (or a level change) restores the player's angles in the
    // engine, but the view is head yaw + turn offset, so the saved direction
    // was lost: after a load the player faced wherever the current offset
    // pointed, sometimes the other way. CreateMove (client mode) is entered with
    // the engine's angles, which are what the previous tick wrote unless the
    // engine set them; for a while after a load such a change re-aims the
    // turn offset once. A load is a gap in usercmds (the LevelInit hook is not
    // installed on BM, and reloading the same map does not change its name).
    int m_YawSyncTicks = 0;
    // Yaw of the last usercmd sent in gameplay: the turn sync's reference.
    // Commands outside gameplay (the new game UI's loading/menu phase, menu
    // background maps) pass the engine's angles through and must not move it.
    float m_LastGameplayCmdYaw = 0.f;
    bool m_LastGameplayCmdYawValid = false;
    ULONGLONG m_LastCmdMs = 0;
    bool m_LastCmdYawValid = false;
    // Headless harness only (fake VR runtime): it starts straight into a save
    // (+load on the command line), so there is no earlier command to compare
    // with and the engine yaw of the first command is the restored view.
    // Real sessions load from the menu map and use the jump check instead.
    bool m_FirstCmdYawPending = false;
    float m_FirstCmdYaw = 0.f;
    float m_LastCmdYaw = 0.f;
    // True when it set the turn offset on this command (a restored view).
    bool SyncTurnToRestoredYaw(float engineYaw);
    void FollowRideYaw(float engineYaw);
    // Ride turn not yet in the turn offset (RideYawSmoothSec); added on the game
    // thread (CreateMove), drained per frame (DrainRideYaw).
    std::atomic<float> m_RideYawPending{ 0.f };
    void DrainRideYaw(float deltaMs);
    float m_LastCmdPitch = 0.f;
    void NoteCmdAngles(float pitch, float yaw)
    {
        m_LastCmdPitch = pitch;
        m_LastCmdYaw = yaw;
        m_LastCmdYawValid = true;
        if (m_GameplayEligible && !m_MenuWorld)
        {
            m_LastGameplayCmdYaw = yaw;
            m_LastGameplayCmdYawValid = true;
        }
    }
    // Scripted camera (FollowScriptedCamera / bmvr_follow_scripted_camera):
    // in normal play the engine's view angles are the ones the mod sent with
    // the last usercmd; a cutscene camera (point_viewcontrol, the drag scene,
    // the tram) replaces them. While it does, the view takes the camera's
    // orientation and the head turns relative to it (head yaw measured from
    // where it pointed when the camera took over).
    bool m_ScriptedCamActive = false;
    // This frame's engine angles differ from the last usercmd. The camera view
    // is only used on such frames: once control returns the engine angles are
    // the usercmd's (already head-driven), and camera x head would apply the
    // head twice (lying on the floor at the end of the drag scene: pitch doubled).
    bool m_ScriptedCamDiffersNow = false;
    int m_ScriptedCamFrames = 0;
    float m_ScriptedCamHmdYaw0 = 0.f;
    QAngle m_ScriptedCamAngles{};
    void UpdateScriptedCamera(const Vector& engineAngles);
    // Mirror camera (vr_mirror_camera.cpp): a camera on a moving tram that
    // copies the player's eyes from a fixed copy of it. The view is the normal
    // head view; m_MirrorCamYaw is the turn from the copy (usercmds, the
    // player's body) to the tram (view, hands), m_MirrorCamDz the height.
    bool m_MirrorCamActive = false;
    float m_MirrorCamYaw = 0.f;
    float m_MirrorCamDz = 0.f;
    void ScanMapForMirrorCameras(const std::string& lump);
    void UpdateMirrorCamera();
    bool ScriptedCameraActive() const;
    // Camera x head orientation for the eyes (pitch, yaw, roll), and its right vector.
    bool ScriptedCameraView(Vector& angles, Vector& right) const;
    // Any camera x head (head yaw measured from hmdYaw0), as ScriptedCameraView.
    bool CameraHeadView(const QAngle& camAngles, float hmdYaw0, Vector& angles, Vector& right) const;
    // script_intro (C_ScriptIntro, the bm_c5a1a ending): the client's intro
    // render replaces the eye origin + angles with its camera's, so the scene
    // stuck to the head. Hooks::dRenderView writes camera x head per eye into
    // the intro data instead; the head reference is taken when it starts.
    bool m_IntroCamActive = false;
    float m_IntroCamHmdYaw0 = 0.f;
    void UpdateIntroCamera(bool active, const Vector& camOrigin, const QAngle& camAngles);
    // Save thumbnails: Black Mesa grabs whatever render target is bound at the
    // end of the frame render, which in VR is not a picture of the game (black
    // behind the pause menu; a corner of the eye in gameplay). So every save
    // takes the left eye, scaled down once on the Present thread: when the pause
    // starts, or on request for a gameplay save. FillSaveThumbnail cuts it to the
    // shape of the game's grab around straight ahead.
    static constexpr int kSaveThumbCaptureWidth = 1024;
    static constexpr ULONGLONG kSaveThumbWaitMs = 500;
    enum class SaveThumbState { Waiting, Ready, Failed };
    std::mutex m_SaveThumbMutex;
    std::vector<unsigned char> m_SaveThumbBgr;   // m_SaveThumbW x H, BGR, top row first
    int m_SaveThumbW = 0;
    int m_SaveThumbH = 0;
    bool m_SaveThumbReady = false;
    bool m_SaveThumbPending = false;   // a gameplay save waits for its capture
    ULONGLONG m_SaveThumbGiveUpMs = 0;
    void UpdateSaveThumbnailCapture();  // Present thread
    void CaptureSaveThumbnail();
    bool WantsSaveThumbnail() const;
    SaveThumbState PollSaveThumbnail();
    void EndSaveThumbnail();
    // Fills w x h RGB rows, top row first (the game's ReadPixels layout).
    bool FillSaveThumbnail(unsigned char* rgb, int w, int h);
    bool m_GameplayEligible = false;
    // Main menu in its map (MenuInMap): the background map runs as an eligible map with
    // the menu as the pause overlay. No input reaches the player; the camera is the map's.
    bool m_MenuWorld = false;
    bool m_MenuWorldAnchored = false;
    uint32_t m_MenuWorldAnchorEpoch = 0;
    unsigned int m_MenuWorldCamera = 0;       // view entity the map set
    int m_MenuWorldCameraFrames = 0;
    Vector m_MenuWorldShift{};                // view moved off the map's camera spot (MenuWorldRoomFor)
    unsigned int m_MenuWorldShiftCamera = 0;
    bool m_MenuWorldShiftValid = false;
    Vector MenuWorldRoomFor(const Vector& camera, float yaw) const;
    DWORD m_MenuWorldSinceMs = 0;
    float m_MenuPanelTrackYaw = 0.f;          // the menu panel in tracking space, at its latch
    Vector m_MenuPanelTrackPos{};
    uint32_t m_MenuPanelTrackEpoch = 0;
    bool MenuWorldActive() const { return m_MenuWorld; }
    const Vector& MenuWorldShift() const { return m_MenuWorldShift; }
    void AnchorMenuWorld(const QAngle& cameraAngles);
    void AllowMenuWorldMulticore();
    bool m_MenuWorldQueueAllowed = false;   // game thread, this menu map
    int m_GameplayFrames = 0;
    uint32_t m_PresentTick = 0;
    uint32_t m_EligiblePresents = 0;
    uint32_t m_PassThroughMainViews = 0;
    bool m_AppliedVrPerfCvars = false;
    std::string m_CurrentMapName;
    std::string m_ScreenFxMap;
    std::string m_BareOverlayMap;              // UpdateBareOverlays
    unsigned long long m_BareOverlayAgainMs = 0;
    IMaterial* m_ScreenFxMaterials[4] = {};   // [3] = Xen global fog __gbxog0 (XenGlobalFogOff)
    bool m_ScreenFxNoDraw[4] = {};
    int m_ScreenFxMaterialCount = -1;
    struct EnvmapTintEntry
    {
        float orig[3];
        float written[3];
    };
    std::unordered_map<IMaterial*, EnvmapTintEntry> m_EnvmapTints;
    // Every material the last walks visited, so a count change (new gibs,
    // decals, effects mid-map) only looks at the new ones.
    std::unordered_set<IMaterial*> m_EnvmapKnown;
    std::string m_EnvmapMap;
    int m_EnvmapMaterialCount = -1;
    float m_EnvmapAppliedWorld = 1.f;
    float m_EnvmapAppliedModels = 1.f;
    float m_EnvmapAppliedHandMetal = 0.f;
    // The game's HEV glove materials (UpdateEnvmapScale walk): v_hand gets
    // v_hand_m's highlight settings while VR is on (ApplyHandPhong).
    IMaterial* m_HandMatPlain = nullptr;
    IMaterial* m_HandMatMetal = nullptr;
    float m_HandPhongOrig[5]{};      // $phongboost, $phongexponent, $phongfresnelranges
    float m_HandPhongWritten[5]{};
    bool m_HandPhongSet = false;
    void ApplyHandPhong(bool on);
    unsigned long long m_EnvmapNextWalkMs = 0;
    bool m_FrameCopyLatched = false;
    uint32_t m_FrameCopyWidth = 0;
    uint32_t m_FrameCopyHeight = 0;
    bool m_D3DHooksInstalled = false;
    int m_SubmitCount = 0;
    std::string m_CaptureSrc = "auto";
    std::string m_CaptureSrcLocked;
    int m_StereoOffsetPx = 0;
    bool m_CaptureReentry = false;
    bool m_LoggedFirstSubmit = false;
    bool m_LookApplyWanted = true;
    bool m_DirectEyeSubmit = false;
    bool m_UsedNamedRenderTargets = false;
    bool m_StereoRenderViewActive = false;
    bool m_StereoFramePoseActive = false;
    QAngle m_StereoFrameAngles{};
    Vector m_StereoFrameHmdPosAbs{};
    // What the gun hand shows, published as one value (RefreshHeldWeaponState) and latched per pair.
    enum : uint8_t { kHandEmpty = 1, kHandNoGun = 2 };   // empty hands; no gun to see (also: none held, put away for a carry)
    std::atomic<uint8_t> m_GunHandState{ kHandNoGun };
    uint8_t m_StereoFrameGunHand = kHandNoGun;
    unsigned m_StereoFrameEmptySinceMs = 0;
    bool m_StereoFrameLeftCtrlValid = false;
    bool m_StereoFrameRightCtrlValid = false;
    QAngle m_StereoFrameLeftCtrlAng{};
    QAngle m_StereoFrameRightCtrlAng{};
    Vector m_StereoFrameLeftCtrlPos{};
    Vector m_StereoFrameRightCtrlPos{};
    // Turn, recenter point, height offset and IPD as of BeginStereoFramePose.
    // MulticoreMode turns on the render thread (VR::Update after Present)
    // while the main thread draws the pair: both eyes must use one value.
    float m_StereoFrameYaw = 0.f;
    // Sync probe: tracking update count at the pair latch, and the turn yaw
    // the last UpdateControllerTracking built the gun axes with.
    uint32_t m_StereoFrameSeq = 0;
    // Turn yaw the published controller poses and viewmodel axes were built
    // with (UpdateControllerTracking, under m_ControllerMutex). The pair
    // latches it as its yaw, so a turn step from the other thread between that
    // update and the latch cannot rotate gun vs view/HUD (stick-turn jitter).
    float m_CtrlYawUsed = 0.f;
    bool m_CtrlYawSet = false;
    Vector m_StereoFrameGunPos{};
    QAngle m_StereoFrameGunAng{};
    Vector m_StereoFrameVmF{}, m_StereoFrameVmR{}, m_StereoFrameVmU{};
    Vector m_StereoFrameGunLowerAxis{};
    float m_StereoFrameGunLowerDeg = 0.f;
    Vector m_StereoFrameGunLowerShift{};
    Vector m_StereoFrameZero{};
    bool m_StereoFrameOriginLatched = false;
    float m_StereoFrameHeightUnits = 0.f;
    float m_StereoFrameIpd = 0.f;
    float PairYaw() const;
    const Vector& PairZero() const;
    bool PairOriginLatched() const;
    float PairHeightUnits() const;
    bool m_PosesWaitedThisFrame = false;
    uint32_t m_OpenXrLastSeenHelperSubmitted = 0;
    uint32_t m_OpenXrSubmitAttempts = 0;
    uint32_t m_OpenXrPublishes = 0;
    // Frame evenness: interval between published frames, in 90 Hz-tick
    // buckets (helper rate), plus how often the bucket changes frame to frame
    // (an uneven 1-2-1-2 pattern judders more than a steady 2-2-2).
    struct PublishEvenness
    {
        double lastMs = 0, sum = 0, sumSq = 0, minMs = 1e9, maxMs = 0;
        uint32_t n = 0, ticks[5] = {}, changes = 0;
        int lastBucket = -1;
    };
    PublishEvenness m_PublishEven;
    void NotePublishEvenness();
    std::atomic<int> m_HeadsetNominalHz{ 0 };
    // Headset smoothing (bmvr::g_HeadsetSmoothing) is allowed: the game waits
    // for poses, i.e. live 3D, no pause menu. Main thread -> publish thread.
    std::atomic<bool> m_HeadsetSmoothingLive{ false };
    // The per-frame options word for the helper, with each published pair.
    void PublishHelperFrameOptions();
    uint32_t m_OpenXrSkippedNoNewFrame = 0;
    uint32_t m_OpenXrSkippedHelperBusy = 0;
    uint32_t m_OpenXrPublishRateTick = 0;
    bool m_NamedCreateFailed = false;
    uint32_t m_NamedRtReadyPresent = 0;

    VR() = default;
    explicit VR(Game* game);

    void Update();
    void CreateVRTextures();
    void SubmitVRTextures();
    void WaitPosesForStereoFrame(bool allowQueued = true);
    // body = this frame's engine view origin (the body the eyes hang on);
    // roomscale measures how far it moved since the last pair.
    void BeginStereoFramePose(const Vector* body = nullptr);
    void EndStereoFramePose();
    void LogOpenXrPublishRate();
    void ApplyFrameCap(int nominalHz, float sourceHz, const char* source);
    int m_FrameCapApplied = 0;
    void TickOpenXrHelperWatchdog();
    void LogOpenXrPublishSetupFailure(const char* stage, uint32_t eye, uint32_t slot, unsigned hr);
    bool EnsureOpenXrPublishTextures(IDirect3DDevice9* device, UINT w, UINT h);
    void ReleaseOpenXrPublishTextures();
    Vector GetViewAngle() const;
    void UpdateScopeZoomSmooth();
    void UpdateScopeAimOffset();
    // Which motion smoothing filters the controllers now: 0 none, 1 general
    // MotionSmoothing, 2 the crossbow's own (ScopeMotionSmoothing); its strength.
    int ControllerSmoothing(float* strength) const;
    bool UpdateScopeRaise(bool allowed);
    Vector GetViewOrigin(const Vector& setupOrigin) const;
    void GetViewBasis(Vector* forward, Vector* right, Vector* up) const;
    Vector GetViewOriginLeft(const Vector& setupOrigin) const;
    Vector GetViewOriginRight(const Vector& setupOrigin) const;
    // Pair state ControllerTrackingToWorld converts with (head, recenter point,
    // turn, height). The MulticoreMode render thread draws the hand overlay of
    // the pair before the one the game thread is latching now, so it passes the
    // frame its HandDrawSnap captured instead of reading the live pair state
    // (that turned the HUD/gloves with the next pair's yaw while stick turning).
    struct TrackFrame
    {
        bool valid = false;
        Vector hmdPos{}, zero{};
        bool originLatched = false;
        float yaw = 0.f, heightUnits = 0.f;
    };
    TrackFrame CurrentTrackFrame() const;
    Vector ControllerTrackingToWorld(const Vector& setupOrigin, const Vector& trackingPos,
        const TrackFrame* frame = nullptr) const;
    // Gun-hand aim pose and viewmodel axes as of the stereo pair latch while a
    // pair is drawn (live otherwise): the gun's draw-time bone re-target, the
    // laser start and the shot direction use the same tracking sample as the
    // HUD and gloves, also when the render thread updates tracking mid-pair.
    // WeaponCollision: the gun is lowered (UpdateGunWallBlock) just far enough
    // to keep it out of walls: turned muzzle-down about the controller's aim
    // point (GunTrackPosRaw), then shifted (both hands down, pulled in toward
    // the chest, held on this side of a railing the hand reached through).
    // GunTrackPos / GunTrackAng / GunBasis include it, so gun, laser, shot,
    // gloves on it and the ammo panel move as one; *Raw = the controller.
    const Vector& GunTrackPosRaw() const { return m_StereoFramePoseActive ? m_StereoFrameGunPos : m_RightControllerPosAbs; }
    Vector GunLowerShift() const { return m_StereoFramePoseActive ? m_StereoFrameGunLowerShift : m_GunLowerShift; }
    Vector GunTrackPos() const { return GunTrackPosRaw() + GunLowerShift(); }
    const QAngle& GunTrackAngRaw() const { return m_StereoFramePoseActive ? m_StereoFrameGunAng : m_RightControllerAngAbs; }
    QAngle GunTrackAng() const;
    // The gun hand's grip point (where the empty hand is drawn from) from its aim point (where a gun is), along the gun's
    // own axes forward / right / up, right mirrored in the left-handed mode. The two are 10 cm apart on a PSVR2 controller.
    Vector GripFromAim(const Vector& body) const;
    // Self-check of the turn about the grip (vr_gun_pivot.h), long guns in two hands: the drawn fist from the real grip and
    // the ammo panel on the gun, each as the range over 2 s and the biggest step between two draws. Both should hold still.
    void NoteGunPivotFist(const Vector& fistWorld);
    void NoteGunPivotPanel(const Vector& panelWorld);
    void GunBasisRaw(Vector& f, Vector& r, Vector& u) const
    {
        f = m_StereoFramePoseActive ? m_StereoFrameVmF : m_ViewmodelForward;
        r = m_StereoFramePoseActive ? m_StereoFrameVmR : m_ViewmodelRight;
        u = m_StereoFramePoseActive ? m_StereoFrameVmU : m_ViewmodelUp;
    }
    void GunBasis(Vector& f, Vector& r, Vector& u) const;
    // The lowering turn now (latched while a pair is drawn): world axis
    // through GunTrackPosRaw and degrees. False = no turn. Under m_ControllerMutex.
    bool GunLowerNow(Vector& axisWorld, float& deg) const;
    // Turns a tracking-space hand pose with the lowered gun (gloves on it).
    void ApplyGunLowerToHandPose(Vector& trackingPos, QAngle& ang) const;
    // The gun-hand / offhand-on-gun draw poses, turned with the lowered gun.
    void ApplyGunLowerToHandPoses(Vector& leftPos, QAngle& leftAng, Vector& rightPos, QAngle& rightAng) const;
    // Self-check while lowered: the gun-hand draw pose must keep the same
    // pose relative to the gun (basis + aim angles) as unlowered. Logs drift.
    void CheckGunLowerLock(const Vector& rawPos, const QAngle& rawAng, const Vector& lowPos, const QAngle& lowAng) const;
    Vector GetRightControllerAbsPos(const Vector& eyePosition) const;
    // The gun hand's own point for what the hand itself does (Use reach,
    // the flashlight from the hand, the glove's light, mounted-gun handles):
    // the grip pose its glove is drawn at while the hand is empty or holds
    // the satchel detonator, the aim pose (the gun's pivot) while it holds a
    // gun. On aim-pose controllers (Touch family, PSVR2 as SteamVR reports
    // it) the aim origin is cm ahead of the grip (user 2026-12-14).
    Vector GunHandPointAbs(const Vector& body) const;
    // The hand that uses and carries, by the real hand (m_GrabHandLeft): the right one is the off hand when left-handed.
    Vector UseHandPointAbs(bool left, const Vector& body) const;
    QAngle UseHandAngle(bool left) const;
    bool UseHandTracked(bool left) const;
    // Use on the right controller and Fire on the left one (the Left-handed preset).
    bool UseFireSwapped() const;
    QAngle GetRightControllerAbsAngle() const;
    Vector GetLeftControllerAbsPos(const Vector& eyePosition) const;
    QAngle GetLeftControllerAbsAngle() const;
    QAngle GetAimAngles() const;
    QAngle GetUseAimAngles() const;
    // Angles from the engine eye (m_SetupOrigin, where the server's +use
    // trace starts) to the point the use hand's ray hits within reach. The
    // hand's own angles from the eye miss a button the hand points at from
    // hip height by the eye-hand offset.
    QAngle GetUseAimAnglesFromEye() const;
    // True on a ladder (MOVETYPE_LADDER; onLadder) or with the stick
    // deflected within 48 units of a func_useableladder's mount line. moveBits = IN_FORWARD/BACK/
    // MOVELEFT/MOVERIGHT from the stick at 0.2 deflection (head frame):
    // LadderMove climbs only on those bits, which gameplay sets past 0.5, so
    // a gentle walk-in mounted the ladder and then hung there.
    // mountYaw (optional): set to the flat yaw towards the nearest ladder when
    // the player is within the engine's 32-unit auto-mount range and the
    // stick points roughly at the ladder (mount assist, see vr.cpp); NaN
    // otherwise.
    bool LadderMode(int& moveBits, bool& onLadder, float* mountYaw = nullptr) const;
    // Physical ladders (PhysicalLadders): a grip squeezed with the hand on a
    // ladder mounts it (one IN_USE with the view at the ladder) and then the
    // player moves opposite to that hand's height change, so the hand stays
    // on the rung. Called once per CreateMove; false = not involved (stick
    // ladder mode as before). dir: +1 climb up this tick, -1 down, 0 hold.
    struct PhysicalLadderCmd
    {
        bool onLadder = false;
        bool useEdge = false;   // send IN_USE this tick (mount)
        bool mountPush = false; // mounting: walk toward the ladder (yaw) this tick
        bool mountRise = false; // mounting below the ladder's bottom end: swim up
        bool drop = false;      // let go of the ladder (IN_USE on it, view straight down)
        bool topExit = false;   // step off at the top end (IN_USE on it, level head view)
        bool stickTop = false;  // near the top with the stick moved: stick ladder mode this tick
        bool pullOver = false;  // LadderPullOver: pulled past the top end: climb forward, level view (auto-dismount)
        bool jumpOff = false;   // top exit fallback: no dismount taken at the top end, jump off towards yaw
        float yaw = 0.f;        // view yaw towards the ladder while mounting; jumpOff: the jump's yaw
        int dir = 0;
        // LadderTrace (diagnostics): the climb step's numbers this tick.
        int climbHand = -1;     // -1 none, 0 left, 1 right
        bool climbed = false;   // reached the climb step (on the ladder with a climb hand)
        float handZ = 0.f, anchorHandZ = 0.f, headZ = 0.f;   // tracking space
        float want = 0.f, sent = 0.f, actual = 0.f, k = 0.f;
    };
    bool PhysicalLadderStep(PhysicalLadderCmd& out);
    // RenderView: height to add to the main view while climbing by hand
    // (PhysicalLadderSmooth). LadderMove moves 0 or 200 u/s per tick, so
    // the body moves in bursts; the view instead follows the climb hand
    // every frame, at most a few units ahead of / behind the body.
    float PhysicalLadderViewOffset(float renderZ);
    // RenderView: horizontal view shift towards / away from the ladder so the
    // real hands reach the rungs they hold (arms pulled in = closer to the
    // ladder, stretched = further). LadderBodyFollowsArms; +-8 units (more
    // where the rungs stand further out than 24 units, up to 24).
    Vector PhysicalLadderViewShift(const Vector& body);
    // LadderCentreHead (called from PhysicalLadderViewShift): at the start
    // of a hand climb the head is slid sideways onto the ladder's middle.
    void PhysicalLadderCentreHead(const Vector& body, ULONGLONG now, float dt);
    struct LadderViewState
    {
        bool active = false;     // climbing by hand (set by PhysicalLadderStep)
        bool rebase = false;     // new anchor: keep the view continuous
        int hand = -1;
        float anchorHandZ = 0.f; // tracking z of the climb hand at its grab
        float visAnchorZ = 0.f;  // view z belonging to anchorHandZ
        float offset = 0.f;      // last offset sent
        Vector shift{};          // last horizontal shift sent (PhysicalLadderViewShift)
        float limit = 8.f;
        ULONGLONG lastMs = 0;
        // LadderCentreHead: sideways recentre at the start of a climb.
        ULONGLONG lastActiveMs = 0;   // last frame climbing by hand
        ULONGLONG centreStartMs = 0;  // centring window start (0 = none)
        float centreFrom = 0.f;       // head's sideways offset when it started
        float centred = 0.f;          // moved so far this climb (units)
        bool centreOnLine = false;    // target = the ladder's line (else the body)
        Vector centreLine{};          // that line's bottom (only x/y used)
    } m_LadderView;
    // Physical crouching (PhysicalCrouch). ProcessInput: head this far below
    // the recenter height holds IN_DUCK (hysteresis). RenderView: while the
    // duck is a physical one, the engine's crouch eye drop is added back so
    // the view stays at the real head (frozen in the air: a duck there lifts
    // the origin instead).
    void UpdatePhysicalCrouch(uint32_t& buttons);
    // Drop the recenter latch (level change, pause closed): a physical crouch
    // keeps its standing height through the re-latch. Explicit recenters
    // (Recenter) reset it.
    void ReleaseHmdOriginKeepCrouch();
    float PhysicalCrouchViewOffset(float eyeZ);
    struct CrouchViewState
    {
        bool active = false;      // head below the threshold (holds IN_DUCK)
        bool otherDuck = false;   // stick/button crouch this tick
        bool owned = false;       // the duck is ours: compensate the view
        bool duckEyeLearned = false;
        float duckEye = 28.f; // Source fallback, refined from observed duck eye
        float standEye = 64.f;    // eye above the origin standing (learnt)
        float offset = 0.f;       // last offset sent
        ULONGLONG lastMs = 0;
        // Released while physically crouched (ReleaseHmdOriginKeepCrouch):
        // the re-latch keeps this standing height instead of the crouched head.
        bool carryZero = false;
        float carryZeroZ = 0.f;
    } m_CrouchView;
    // Roomscale (bmvr::g_Roomscale). CreateMove: world-space horizontal
    // velocity (units/s) that walks the body toward the real head, false =
    // nothing to send (off, paused, stick in use, head inside the deadzone).
    // onLadder: the caller's ladder mode (mounting or climbing) = paused.
    bool RoomscaleWish(Vector& wish, bool onLadder = false);
    // Stereo pair latch (main thread, before the zero is latched): the part
    // of the body's move since the last pair that went toward the head is
    // taken out of the head offset (zero shifts), so the view stays where
    // the real head is; then the head offset is held within deadzone + 10 cm.
    void RoomscaleFollow(const Vector& viewOrigin);
    void RoomscaleFollowBody(const Vector& viewOrigin);
    bool RoomscaleGamePaused() const;
    // Around RoomscaleFollowBody, m_ControllerMutex held by neither.
    void RoomscalePauseBegin(bool paused);
    void RoomscalePauseEnd();
    // Turn around the head instead of the recenter point (roomscale on):
    // rebases the zero for a turn offset change before -> after. Caller
    // holds m_ControllerMutex.
    void RoomscaleTurnPivot(float yawBefore, float yawAfter);
    struct RoomscaleState
    {
        bool haveBody = false;
        Vector lastBody{0.f, 0.f, 0.f};
        LONGLONG lastQpc = 0;       // time of lastBody (QPC), for velocity x dt
        float carriedUnits = 0.f;   // body moves not from its own velocity (since the last summary)
        ULONGLONG wishUntilMs = 0;  // absorb body moves until (wish + settle)
        bool paused = true;         // last RoomscaleWish verdict, for the log
        // Game paused (menu, settings panel): the player may walk about; on the way back they stand where they paused.
        std::atomic<bool> pauseSeen{ false };   // paused since the last RoomscaleFollow (ProcessInput)
        bool inPause = false;
        bool haveLast = false;      // lastZero / lastOffset are set
        Vector lastZero{0.f, 0.f, 0.f};    // recenter point after the last RoomscaleFollow: another value now = a recenter
        Vector lastOffset{0.f, 0.f, 0.f};  // head from that point then (tracking frame, flat)
        Vector pauseOffset{0.f, 0.f, 0.f}; // ... as it was when the pause began
        Vector pauseShift{0.f, 0.f, 0.f};  // how far the view hold moved the recenter point during the pause
        const char* pauseWhy = "";
        float followedUnits = 0.f;  // since the last summary line
        float clampedUnits = 0.f;
        ULONGLONG lastLogMs = 0;
        float wishSpeed = 0.f;      // last wish speed sent (u/s), 0 = none
        ULONGLONG lastWishMs = 0;   // when it was sent
        ULONGLONG blockedSinceMs = 0;  // body slower than asked since (0 = moving freely)
        float holdLen = 0.f;        // current view limit (units), shrinks toward the base limit
        float leanUnits = 0.f;      // furthest lean past the hold limit since the last summary (RoomscaleLean)
        bool leanBlocked = false;   // ... and whether a head trace cut one short
        Vector viewHeld{0.f, 0.f, 0.f};    // recenter moves that only held or slid the view, added up (world, for the HEVR body)
        Vector stickWish{0.f, 0.f, 0.f};   // the stick's wish velocity in the world (last CreateMove)
        Vector closer{0.f, 0.f, 0.f};      // head offset added by RoomscaleCloser (tracking frame)
        LONGLONG closerQpc = 0;            // its last step
        bool closerOn = false;             // gliding toward something now (log)
        float closerSpeed = 0.f;           // the view's speed toward it (u/s): carries on at the walking speed
        float closerBack = 0.f;            // speed the added offset is taken back with (u/s), ramps up
    } m_Roomscale;
    // RoomscaleLean: how far (units, <= want) the head may go from above the
    // body along dir before a head-sized box hits something solid.
    float RoomscaleLeanFree(const Vector& headWorld, const Vector& h, float want);
    void UpdateScreenShake(const Vector& view);
    bool HandleShakeCommand(const char* cmd);
    void NoteStickWish(const Vector& wish) { m_Roomscale.stickWish = wish; }
    // RoomscaleCloser: the change to the head offset (world) this frame: toward a low obstacle the stick pushes
    // at, or back while walking away. h = the head offset now, vel = the body's velocity.
    Vector RoomscaleCloserStep(const Vector& body, const Vector& viewOrigin, const Vector& h, const Vector& vel, bool haveVel, float yaw);
    // ProcessInput: grip state per hand (0 left, 1 right) for PhysicalLadderStep.
    void UpdateLadderGrips();
    std::atomic<bool> m_LadderGrip[2]{};
    // Last CreateMove: hand within reach of a ladder. Its grip is a grab
    // there, not the mapped action (flashlight on the right grip).
    std::atomic<bool> m_LadderTouch[2]{};
    // Last CreateMove: on a ladder, climbing by hand or mounting one.
    std::atomic<bool> m_LadderActive{ false };
    // Player within reach of a ladder (PhysicalLadderStep, every tick it
    // runs; ms of the last time): a right-grip flashlight press waits a
    // moment there in case it is a ladder grab.
    std::atomic<unsigned long long> m_LadderNearMs{ 0 };
    // Ladder trace (hooks.cpp CreateMove, wet ladders only): ms of the last
    // fresh grip with a hand near a ladder line, rung or not; starts a
    // per-tick log window.
    std::atomic<unsigned long long> m_LadderGrabMs{ 0 };
    // Hand climbing: the rung each hand took hold of (world), from the
    // map's ladder props (vr_ladder_rungs). The glove is drawn there.
    struct LadderPin
    {
        bool valid = false;
        Vector world{};   // where the controller is drawn (rung + LadderHandBack toward the player)
        Vector rung{};    // the point on the rung itself
        Vector axis{};    // along the rung, toward the thumb of an overhand grip (inward)
        bool hasAxis = false;
        int model = -1;   // ladder model of the rung (per-model grip tuning)
        Vector face{};    // player -> rung, flat, unit (grip tuning "out" = against it)
        Vector out{};     // the rung's own front or back (bmvr::ladders::Rung::out)
        // Hand -> pin (world) when a hand mount finished: a side mount slides
        // the body (and the hand with it) onto the ladder's centre, so the
        // hand is far off its rung without having moved. Counts as on it.
        Vector slack{};
    };
    LadderPin m_LadderPin[2];
    LadderPin m_BarPin[2];   // the hand round the jammed crowbar (JammedCrowbarStep); rung + axis = its shaft
    // Physical valves and levers (PhysicalValves, vr_valves.cpp): a grip on
    // a momentary_rot_button wheel or a lever handle holds it; turning the
    // hand round its axis turns it (HL2VR CMomentaryRotButton::HandMoveThink
    // maths). CreateMove: grab / release / angle per hand. The server side
    // (also called from CreateMove) drives the wheel through its SetPosition input.
    void PhysicalValveStep();
    void PhysicalValveServerTick(void* player);
    // Server ObjectCaps hooks: a wheel / lever button the mod turns by hand
    // loses its Use bits (impulse / continuous / on-off) unless
    // ValvesBy / LeversBy is not 0, so the Use button no longer works them (the
    // mod's own Use goes through AcceptInput, which does not ask).
    static int ValveObjectCaps(const void* ent, int caps);
    // The same for doors the hands open, unless DoorsBy is not 0. A door the
    // hands are not offered now (moving, closes by itself) keeps Use.
    static int DoorObjectCaps(void* ent, int caps);
    // ... and for buttons a hand can press. Others keep Use.
    static int ButtonObjectCaps(const void* ent, int caps);
    // A free hand this close to a physical valve's rim / a lever's grip
    // (or holding one): no wall collision for it (the handle sits in a
    // recess the hand box could not enter).
    bool HandAtPhysicalValve(int hand, const Vector& world) const;
    // Push buttons by finger (PhysicalSmallButtons) and palm on chargers (always),
    // vr_valves.cpp: CreateMove,
    // client half (which free hand points, fingertip in a button's box =
    // press + buzz) and server half (usable func_buttons near the player,
    // the press sent as the button's Use input).
    void PhysicalButtonStep();
    // Entity index of a button / lever / valve / charger / tram lever ahead of the body (feet position) toward dir
    // (unit, level) within range units, 0 = none (RoomscaleCloserStep). dist: how far, level.
    int UsableAhead(const Vector& body, const Vector& dir, float range, float& dist) const;
    // A water surface between a (above it) and b: how far along, and its height.
    bool WaterOnTheWay(const Vector& a, const Vector& b, float& at, float& z) const;
    // A blasting plunger walked at (within ~37 deg of dir, 48 u): to = the flat way to its middle.
    bool PlungerAhead(const Vector& body, const Vector& dir, Vector& to) const;
    // ... and the body touches its machine: the stick walks no further (it slid off the turned box's corner).
    bool StoppedAtPlunger(const Vector& wish) const;
    void PhysicalButtonServerTick(void* player);
    void JammedCrowbarStep(void* player);   // bm_c1a1b: pulled out of the door handles by hand
    // Its highlight (UpdatePickupTargets draws it), [0] = left hand: the prop, and how far that hand still has to go
    // (0 = a grab takes it, 1 = the edge of kLightHu). 0 = not lit.
    std::atomic<int> m_BarGlow[2]{};
    std::atomic<float> m_BarGlowFar[2]{};
    // The held gun or a bare hand struck hard into a window or glass pane breaks it (vr_glass_smash.cpp). CreateMove.
    void GlassSmashStep(void* player);
    // This hand holds something or is on a ladder, valve or lever: no presses, no blows (0 = physical left).
    bool HandTaken(int hand) const;
    // Both controllers as tracked, 0 = physical left (tracking space, ControllerTrackingToWorld for the world).
    void TrackedHands(bool (&valid)[2], Vector (&pos)[2], QAngle (&ang)[2]) const;
    // Glove index-finger point for that physical hand, 0 (off) .. 1 (pointing).
    // A push-bar door's bar in reach (m_DoorBarPalm) counts too: the charger's flat hand.
    float ButtonPointAmount(bool physicalLeft) const
    {
        const int h = physicalLeft ? 0 : 1;
        return std::max(m_ButtonPoint[h].load(std::memory_order_relaxed), m_DoorBarPalm[h].load(std::memory_order_relaxed));
    }
    std::atomic<float> m_ButtonPoint[2]{};
    std::atomic<float> m_DoorBarPalm[2]{};   // flat hand toward a door's push bar, 0..1 (vr_valves.cpp, PhysicalValveStep)
    // The button in reach is a big one (flat hand + palm press instead of the finger), or a door's push bar.
    bool ButtonFlatHand(bool physicalLeft) const
    {
        const int h = physicalLeft ? 0 : 1;
        return m_ButtonFlat[h].load(std::memory_order_relaxed) || m_DoorBarPalm[h].load(std::memory_order_relaxed) > m_ButtonPoint[h].load(std::memory_order_relaxed);
    }
    std::atomic<bool> m_ButtonFlat[2]{};
    // ... and that big one is knocked on: a fist instead of the flat hand (buttonmodels fist).
    bool ButtonFist(bool physicalLeft) const
    {
        const int h = physicalLeft ? 0 : 1;
        return m_ButtonFist[h].load(std::memory_order_relaxed) && m_DoorBarPalm[h].load(std::memory_order_relaxed) <= m_ButtonPoint[h].load(std::memory_order_relaxed);
    }
    std::atomic<bool> m_ButtonFist[2]{};
    // The pointing finger at a button in a recess (buttonmodels recess; PhysicalButtonStep, m_ControllerMutex):
    // no wall collision for that hand (UpdateFreeHandsSolid), its fingertip stops at the button's front face.
    struct FingerRecess
    {
        ULONGLONG ms = 0;                  // written then; 0 = not at one
        Vector face{}, normal{}, tipLocal{};   // a point on the face, its normal (world), fingertip in the controller frame
    } m_FingerRecess[2];
    // The fingertip / palm at a drawn button (buttonmodels zone; PhysicalButtonStep, m_ControllerMutex): the hand
    // passes the button's Use box, and most button models have no collision, so the drawn hand went into them.
    // How far it is moved back out this step (world), added after the wall check (UpdateFreeHandsSolid).
    struct ButtonStop
    {
        ULONGLONG ms = 0;                  // written then; 0 = not at one
        Vector face{}, normal{}, tipLocal{};   // as FingerRecess; tipLocal = the fingertip, or the palm's skin
        bool sunk = false;                 // drawn behind the collision: no wall check for that hand
        // A palm on a button's own top: the palm lies along these from tipLocal (controller frame), the top is this big round centre.
        Vector along{}, across{}, centre{};
        float radius = 0.f;                // 0 = the one point only
    } m_ButtonStop[2];
    // The flat hand at a health / HEV charger (PhysicalButtonStep, m_ControllerMutex): the drawn hand stays in front of the
    // panel as it is seen (vr_charger_front.h). Only those two; buttons have m_ButtonStop.
    struct ChargerStop
    {
        ULONGLONG ms = 0;                  // written then; 0 = not at one
        Vector origin{}, f{}, r{}, u{};    // the charger's place and axes (world)
        bool hev = false;
        Vector skin{}, along{}, across{};  // the palm's skin, its directions to the knuckles and sideways (controller frame)
    } m_ChargerStop[2];
    // Charger (server = client entity index) this physical hand's palm rests on, 0 = none (charger haptics).
    std::atomic<int> m_ChargerPalm[2]{};
    // What the hands hold (vr_carry.cpp): one hold per hand, `which` 0 left, 1 right, 2 a lying gun held to pull its magazine.
    bool CarryTake(bool left, int index, bool tell, bool gun = false);
    bool CarryPastGameLimit(void* serverProp);  // too heavy in the map for the game's pickup, not for the hands
    bool CarryFromGame(void* serverProp);       // the game's pickup begins: the mod takes it (vr_carry_weapon.cpp)
    void CarryNewLevel();                       // a save keeps "in the player's hands" on a prop nobody holds now
    void CarryTick(void* player, int which);
    float HeldPropMass(void* phys) const;       // kg, 0 = not in a hand
    void CarryLetGo(void* player, int which, const Vector* speed, const char* why);
    void PhysicalCarryServerTick(void* player); // CreateMove: all of them, groups back, thrown crates, the player's watch
    bool CarryDrawPoseOf(int which, int& index, Vector& origin, QAngle& angles) const;   // at the hand now (per eye)
    // The prop the mod's physical carry holds (client entity, nullptr when
    // none): hand and gun collision traces skip it (the carrying hand was
    // pushed out of its own prop, the other hand bumped into it).
    C_BaseEntity* CarriedPropClientEntity() const;
    // The carried prop or one of its solid children (a plug's model, a
    // crystal's fan): hand / arm traces skip them all (user 2026-12-14:
    // the hand inside a carried prop's model was held at it).
    // Also the prop just let go while it is still in a hand (row "Let-go prop
    // passes the hands"; user 2026-12-20: a dropped flare was pushed up off
    // the palm, floating and jittering): LetGoPropIndex (0 = none, age since
    // the let-go), cleared by RefreshNearbyEntities once both hands are clear.
    bool IsCarriedPart(IHandleEntity* ent) const;
    int LetGoPropIndex(int which, double& ageSec) const;   // which: as CarryTick
    void ClearLetGoProp(int index);
    // Invisible pivot / Use box of a lever the hands own (vr_valves.cpp): no wall for hands and guns.
    bool IsLeverBox(const void* clientEnt) const;
    // A door a hand holds by its handle (vr_valves.cpp): the gun and the other hand stop at it as at a prop (no
    // lowering), the arm lines pass it.
    bool IsHeldDoor(const void* clientEnt) const;
    // Use box of a small push button the finger presses (vr_valves.cpp): no wall
    // for hands and guns; nearly all are invisible brushes over the drawn panel.
    bool IsButtonBox(const void* clientEnt) const;
    // The free hand within kHandOverReach of what the other one holds takes it over with a press (user 2026-12-14).
    bool PhysicalCarryHandNear(bool left) const;
    void PhysicalCarryHandOver(bool left, const FingerFit::M34* as = nullptr, const PropGrip::Eased* fit = nullptr);
    // ent is the carried prop or parented to it (free-hand Use skips it: a
    // Use on the plug's model started a second pickup of the plug).
    bool CarryOwnsServerEntity(void* ent) const;
    // The hands' input for what they hold (vr_second_prop.cpp), before UpdateHeavyProps: spent presses taken out.
    void UpdateHeldProps(bool& leftUse, bool& rightUse);
    void UpdateHeldProp(int h, bool pressed);
    void HeldFromGame(int h, int index);        // CarryFromGame took it
    void HeldSlotMoved(int to);                 // PhysicalCarryHandOver
    void ThrowHeldAhead();                      // alt-fire
    int HeldItemHand() const;                   // with an item on its way to its place on the body: 0 left, 1 right, -1 none
    bool HandMayTakeSecond(int h) const;        // the other hand holds one, this one is free
    const void* SecondPropClientEntity() const;
    bool HandVelocity(int h, Vector& out) const;   // world u/s, the last 66 ms; false = no steady poses
    void NoteHandPose(int h, const Vector& trackingPos, int64_t poseTimeNs);   // m_ControllerMutex held
    int HeldGun(bool& left) const;   // a lying gun held to pull its magazine: its entity, 0 = none
    // A health kit (a ragdoll) in the hand: what takes its bones to the hand's pose.
    bool HeldIsKit(int which, int entityIndex) const;
    bool HeldKitMove(int entityIndex, const void* boneToWorld, float out[12]) const;
    // Heavy and big props want both hands, and what is carried has a weight (vr_heavy_props.cpp, vr_prop_weight.h).
    // Input, before the game's Use: the hands on a heavy prop, their presses taken out (true = the game's Use grab is this
    // prop's: no UpdateUseGrab).
    bool UpdateHeavyProps(bool& leftUse, bool& rightUse);
    // CreateMove, before PhysicalCarryServerTick: the Use that lifts it, one hand's pull.
    void HeavyPropServerTick(void* player);
    bool HeavyPropMayBeCarried(int index, int& h);
    void HeavyPropFrameStart();                 // where a gripped prop is drawn this frame
    int HeavyPropGripped() const;               // entity a hand grips (0 = none), lifted or not
    // What each hand has now ([0] left). Held: vr_carry.cpp; Gun: a lying gun held to unload it; Grip: a side of a prop for
    // both hands, or the second hand on what the other one holds.
    struct InHands
    {
        enum class By { Nothing, Held, Gun, Grip };
        int index[2] = {};
        By by[2] = {};
        bool Full(int h) const { return by[h] != By::Nothing; }
        bool Has(int entity) const { return entity > 0 && (index[0] == entity || index[1] == entity); }
        int IndexOf(By b) const { return by[0] == b ? index[0] : by[1] == b ? index[1] : 0; }
    };
    InHands HandsNow() const;
    bool HeavyPropInHand(bool physLeft) const;
    // Gripped by the other hand only, not lifted: for this one and its weapon a prop like those lying around.
    bool HeavyPropSolidFor(bool physLeft) const;
    bool HeavyPropPose(int index, Vector& origin, QAngle& angles, bool drawn) const;   // lifted by both hands: where it is
    // Once per controller pose update (m_ControllerMutex held): the weight's play.
    void StepPropWeight();
    // The two props held, one in each hand, stop at each other (vr_held_touch.cpp). True: body.to of both was changed.
    bool HeldPropsMeet(HeavyProps::InHand prop[2], float dt);
    // The drawn hand with what it holds: on the heavy prop it grips, or behind the controller by the weight. Tracking
    // position, world angles; m_ControllerMutex held.
    void LoadedHandPose(bool physLeft, const Vector& body, Vector& trackingPos, QAngle& ang, bool wanted = false) const;
    bool HeavyHandRoom(int h, FingerFit::M34& room) const;
    FingerFit::M34 HeavyToWorld(const FingerFit::M34& room) const;
    FingerFit::M34 HeavyToRoom(const FingerFit::M34& world, const FingerFit::M34& near_) const;   // near_: a place in it
    int HeavyPropAtHand(int h, bool& at);
    void HeavyGrip(int h, const FingerFit::M34* drawn = nullptr);   // drawn: the prop, when not where the server has it
    // A carried prop in one hand that the other may hold too (PropSecondHand).
    bool PropTakesSecondHand(int h) const;
    void UpdatePropSecondHand(const bool pressed[2], const bool press[2], bool& leftUse, bool& rightUse);
    void PropBackToOneHand(int keep);
    void HeavyLetGo(int h, bool mute);
    void HeavyHint(int h, bool miss = true, bool tooFar = false);
    // That hand holds a prop, or its side of a heavy one.
    bool HandHoldsProp(bool physLeft) const { return CarryPropInHand(physLeft); }
    // The grip takes what the hand is at, as the trigger does (vr_second_prop.cpp). Physical hands, [0] left.
    void UpdateGripGrab(bool& leftUse, bool& rightUse, bool handsOwned);
    bool PropAtHand(int h);              // something in reach of the hand itself, not only pointed at
    bool HeldPropAtHand(int h, float reach) const;    // a prop the other hand has (heavy or carried)
    std::atomic<bool> m_GripAtProp[2]{};   // its grip is a grab there, not the mapped action
    bool m_GripGrab[2]{};                  // the grip took something and is still closed
    bool m_ZoneTakesGrip[2]{};             // by role ([0] off hand): in a gesture zone whose grip does something now
    // A weapon in the gun hand, to be seen and used. A prop in the other hand leaves it out (vr_carry_weapon.h); the gun
    // hand takes props with empty hands only.
    bool GunInHand() const { return m_HasHeldWeapon && !GunOutOfSight() && !FreeBarAway(); }
    // The gun hand's aim is the command's while the other hand carries: nothing of the carry goes by those angles.
    bool CarryLeavesAimToGun() const;
    std::atomic<bool> m_OffGripSpent{ false };   // the off hand's grip closed round a prop: no grip on the gun until let go
    // A flare's throw uses the grenade estimator (TryGetThrowVelocity)
    // on the carrying hand: Begin at the grab (samples that hand, pin pulled),
    // Release at the grip open, End after the throw.
    static float ThrowSpeedScale();
    void CarryThrowBegin(bool left);
    void CarryThrowRelease();
    void CarryThrowEnd();
    std::atomic<int> m_CarryThrowHand{ -1 };   // -1 none, 0 right, 1 left (physical)
    bool CarryHandPose(bool left, Vector& origin, QAngle& angles, bool wanted = false) const;   // wanted: as the prop is to follow it, not held up by what that is against
    // Any other prop carried in that hand (the glove closes round it, vr_prop_grip_game.h).
    bool CarryPropInHand(bool physicalLeft) const;
    // Game thread, once a frame: the prop's shape for the glove, while a new carry waits for it.
    void CarryCollectGrip(void (*invalidateBones)(void* clientEnt));
    struct ValvePin
    {
        bool valid = false;
        int index = 0;        // server = client entity index
        Vector offset{};      // hand - wheel origin at the grab (world)
        float grabDeg = 0.f;  // wheel angle about its axis at the grab
        Vector prevDir{};     // last in-plane direction origin -> hand
        Vector rim{};         // held point on the rim's centre line (turns with the wheel)
        Vector world{};       // controller drawn here (rim + LadderHandBack toward the player)
        Vector tangent{};     // along the rim at the pin (sign: WrapGloveOnRung picks by the knuckles)
        Vector wheelAxis{};   // wheel: its turning axis (the glove turns with the rim); lever: zero (door handles: LadderRungGrip gives the face normal)
        Vector hub{};         // wheel: disc centre (valve grip tuning: rim out)
        Vector front{};       // wheel: its axis signed toward the player (valve grip tuning: toward you)
        float hapticDeg = 0.f;
        float handDeg = 0.f;  // wheel: hand's own turn round the axis since the grab (past the limit too)
        float wheelDeg = 0.f; // wheel: turn applied to the wheel while this hand held it
        bool atLimit = false; // wheel: hand at its turn limit (ValveHandTurnDeg), buzzed once
        float slideFrom = 0.f, slideAt = 0.f;   // a handle pushed straight (HandCtl): the hand along its way at 0, how far it is now (u)
        bool knob = false;    // wheel: a dial knob, turned by the wrist's roll about its axis (vr_valves.cpp)
        int twistRef = 0;     // knob: the controller axis whose turn is read (0 up, 1 right, 2 forward)
        Vector twistPrev{};   // knob: that axis in the knob's plane last step (unit)
        float maxOff = 0.f;   // largest hand -> pin distance this grab (log)
        bool lever = false;   // a lever handle (vr_valves.cpp), not a wheel
        bool stick = false;   // lever: a stick handle (the axis runs along it)
        int model = -1;       // lever: handle model (lever_tune)
        bool twist = false;   // knob: a twist console's bail handle (HandCtl), held by a fist, not pinched
        float barSide = 1.f;  // lever both hands hold: this one goes this way along the bar (+1 = along the lever's bar)
        float barShift = 1.f; // ... how far that way now (0 = one hand, in the middle; +-1 = both, side by side)
        double barShiftT = 0.0;
        Vector pivot{};       // lever: pivot origin
        Vector hF{}, hR{}, hU{};   // lever: the handle prop's own axes at the server's last tick
        float rimLine = 0.f;  // wheel of a known model: the rim's centre line, how far it goes out from it, half its thickness
        float rimOut = 0.f, rimHalf = 0.f;
        Vector leverOut0{}, leverBar0{};   // lever: handle arm (pivot -> grip, unit) and bar direction at the grab
        float leverOutLocal[3]{}, leverBarLocal[3]{};   // lever: the same in the handle prop's own axes
        Vector leverOut{}, leverBar{};     // lever: the same now (turned with the throw; lever_tune frame)
        bool door = false;    // a door handle (PhysicalDoors; lever is set too: the glove holds its bar)
        int doorSide = 0;     // door: which face's handle (0 = model +y, 1 = -y)
        float doorHandOff = 0.f;   // door: hand's angle about the handle's rose at the grab, less the handle's turn then
        float doorHandle = 0.f;    // door: handle turn the hand asks for (deg down, 0..the model's handleMax())
        bool doorLatchFree = false; // door: pressed free in this hold, until the handle is nearly up again (DoorModel::latchFree)
        // Door, client-side: the yaw off shut the hand holds it at (the server
        // is sent this; the door and glove are drawn from it + the hand's turn
        // since this tick, HeldDoorNow), the door's frame and range.
        float doorRel = 0.f;
        float doorHandYaw = 0.f;   // the hand's yaw about the hinge at this tick
        float doorClosedYaw = 0.f, doorLo = 0.f, doorHi = 0.f, doorPitch = 0.f, doorRoll = 0.f;
        bool doorStuck = false;    // moving by itself / locked at the grab: the hand holds only
        // Lever, client-side as a door: drawn at the hand (HeldLeverNow), the server is sent the angle.
        bool leverDraw = false;
        LeverChain chain;          // its handle on the pivot, from the server's last tick
        float leverAng = 0.f;      // the pivot angle the hand holds it at, at this tick
        float leverAlong = 0.f;    // Xen stick: held this far along the stick from its grip point (units, + = to the tip)
        float leverLag = 0.f;      // log: the most the server's angle was behind that
        Vector leverAxis{}, leverLine{};   // world axis of the turn; the line the fist closes round now
        bool tram = false;         // a rail tram's speed lever (vr_tram.cpp; lever is set too): drawn from the tram as drawn
        bool gun = false;          // a mounted gun's handle (vr_mounted_gun.cpp; lever is set too): drawn from the gun as drawn
        bool cart = false;         // a handlebar of the sample cart (vr_cart.cpp; lever is set too): drawn from the cart as drawn
        int cartBar = -1;          // ... PushCart::Pose::handle index
        int gunHandle = -1;        // gun: MountedGun::Pose::handle index, -1 = held where it was taken (no handles on the model)
        Vector gunLocal{};         // gun, no handle: that point in the gun's frame
        bool gunMounted = false;   // gun: the game had the player on it during this hold
        ULONGLONG gunOffMs = 0;    // gun: ... and since when no more
    };
    // A held door drawn at the hand's pose now (client prediction, vr_valves.cpp).
    struct HeldDoorPose
    {
        int index = 0;
        Vector hinge{};
        QAngle ang{};
        float handleDeg = 0.f;
        float cycle = 0.f;             // the door model's handle sequence cycle for that press
        Vector grip{}, out{}, bar{};   // the held handle's grip point, face normal, bar
        Vector line{};                 // lever: the line the fist closes round (a stick's runs along `out`, not `bar`)
    };
    // The same for a lever's handle: at the hand's turn about the pivot since the tick.
    bool HeldLeverNow(int h, const Vector& hand, HeldDoorPose& p) const;
    // h = 0 left, 1 right; hand = that hand's world point now.
    bool HeldDoorNow(int h, const Vector& hand, HeldDoorPose& p) const;
    // Any hand on a door: its index and the drawn pose (from the stored
    // controller poses; hooks.cpp snaps the client entity to it).
    bool HeldDoorDrawPose(HeldDoorPose& p, int fromHand = 0) const;
    // A hand's world point for drawing: the stereo frame's latched controller pose while
    // one is up (as the gloves use), else the live one. Door and glove both go by it, so
    // a fast hand does not put the glove in the handle (user 2026-12-22).
    bool DrawHandWorld(int h, Vector& out) const;
    // The handle hand h holds, as drawn now (DrawHandWorld + HeldDoorNow): grip point and an
    // orthonormal frame (bar, face normal, their cross). The game-drawn glove is anchored to it
    // (EngineOffHand::kDoorHandle), so its wrap goes with the handle of this draw, not with the
    // controller of the last one (user 2026-12-22: fast moves put the hand through the handle).
    bool HeldDoorHandFrame(int h, Vector& o, Vector& f, Vector& r, Vector& u) const;
    // The held door's pose for hand h as this draw shows it: from the frame's hand snapshot on
    // the render thread (multicore draws frame N while the game thread is on N+1), else now.
    bool HeldDoorForDraw(int h, HeldDoorPose& p) const;
    // The rail tram's handle as it is now, whether or not the hand (h) still holds it.
    bool TramHandleNow(int h, int index, HeldDoorPose& p) const;
    static bool HandleFrame(const HeldDoorPose& p, Vector& o, Vector& f, Vector& r, Vector& u);
    // Both hands on one lever: how far along its bar (world) this one is held off the middle (FingerFit::PairOffset).
    Vector LeverPairShift(int h, const HeldDoorPose* now, float* side = nullptr, const Vector* ez = nullptr) const;
    bool GloveHandle(bool physicalLeft, FingerFit::Handle& out) const;
    // A hinged leaf held by a fixed handle (locker, fridge, stall door, fence gate): its face toward that hand.
    bool HeldLeafFace(bool physicalLeft, Vector& face, Vector* edge = nullptr) const;
    bool HoldsDoorLever(bool physicalLeft) const;   // a door's lever handle (lying bar): held palm down
    // Doors drawn by the mod this frame (hooks.cpp SnapHeldDoor): the held one at the hand,
    // and one the hands moved, swinging on or pushed by the body, at the server's live
    // angle smoothed (not the game's interpolation ~0.1 s behind: let go, the door jumped
    // back that far; user 2026-12-22). frameStart advances the smoothing; the eye views
    // reuse it. Returns the count.
    struct DoorDrawPose
    {
        int index = 0;
        Vector hinge{};
        QAngle ang{};
        int handle = 0;          // lever: the prop on this pivot, `hinge` its place in the pivot's frame, `ang` the pivot's local angles
        int leaf = 0;            // brush door: the prop on it, which goes with it
        int bones = 0;           // trapped garage door: the leaf is bones of this prop (hooks.cpp TrapDoorBones), at `rel` off shut
        float rel = 0.f;
        bool hasCycle = false;   // held: the handle frame too
        float cycle = 0.f;
        float handleDeg = 0.f;
    };
    int DoorDrawPoses(bool frameStart, DoorDrawPose* out, int max);
    // The same for levers, by turning the pivot (the handle prop is parented to it): at the
    // hand while held, then at the server's angle, smoothed, until it is still.
    int LeverDrawPoses(bool frameStart, DoorDrawPose* out, int max);
    // A rail tram's speed lever (vr_tram.cpp) this frame: the hands against the tram as drawn,
    // then the lever at the hand. Returns the tram when its bones need rebuilding.
    C_BaseEntity* TramLeverFrame(bool newPoses);
    // The held door's face normal toward `at` (flat): the way a gun it swings into is pushed.
    bool HeldDoorFaceToward(const Vector& at, Vector& normal) const;
    ValvePin m_ValvePin[2];
    // What the hand holds, for drawing: the drawn frame's (HandDrawSnap), not the live pin a frame ahead. Mixed, a hand
    // was drawn in the new pose at the old spot for a frame, on the grab and on letting go (user 2026-12-24).
    const ValvePin& ValvePinForDraw(int h) const;
    const LadderPin& LadderPinForDraw(int h) const;
    const LadderPin& BarPinForDraw(int h) const;
    // Hand at / on a valve: its grip is a grab there, not the mapped action.
    std::atomic<bool> m_ValveTouch[2]{};
    // ... and what it is at / holds takes the trigger too (no Use of its own: TriggerGrabs, vr_valves.cpp).
    std::atomic<bool> m_HandleTrigger[2]{};
    // That hand's Use button (the trigger; not one that fires), and when it was read: it holds handles as the grip does.
    std::atomic<bool> m_HandTrigger[2]{};
    std::atomic<uint64_t> m_HandTriggerMs{0};
    bool TryGetLadderPinDrawPos(bool physicalLeft, const Vector& body, Vector& trackingPos) const;
    // The drawn hand's spot: rung / valve pin, then the solid free hand
    // shift. Returns whether it is pinned; shift = what both moved it.
    bool PinnedHandDrawPos(bool physicalLeft, const Vector& body, Vector& trackingPos, Vector* shift) const;
    // LadderHandWrap: the glove holding a rung is turned so its fist closes
    // round the rung (vr_hands.cpp). Point on the rung + axis (thumb side).
    // curl: the finger curl for that ladder model (DEBUG ladder grip tuning).
    // rollDeg / tiltDeg (levers, lever_tune): the fist turned about the
    // rung axis / its knuckle line tilted off it, after the wrap.
    // shiftKnuckles / shiftWrist (levers): the fist moved in its own frame (units).
    bool LadderRungGrip(bool physicalLeft, Vector& point, Vector& axis, float* curl = nullptr, bool* eitherWay = nullptr,
        float* rollDeg = nullptr, float* tiltDeg = nullptr, float* thumbCurl = nullptr, float* thumbSwingDeg = nullptr, Vector* wheelAxis = nullptr,
        float* shiftKnuckles = nullptr, float* shiftWrist = nullptr) const;
    // DEBUG "LADDER GRIP TUNING" rows <-> VR/ladder_grip.txt for the ladder
    // model last held (game thread).
    void SyncLadderGripRows();
    void SyncLeverGripRows();   // vr_valves.cpp
    void SyncAmmoHudRows();
    bool UseFollowsLeftHand() const { return m_GrabLatched && m_GrabHandLeft; }
    bool UseGrabActive() const { return m_GrabLatched; }
    // Weapon fire, shoot origin, and flashlight must not follow a leftover
    // left-hand Use latch. Only a live physics hold redirects those.
    bool UseGrabRedirectsFire() const { return m_GrabLatched && m_GrabUseEntityHeld; }
    // Mounted gun (func_50cal / func_tow): the player's use entity while
    // standing at one. Gripped by its handles, a trigger fires. Letting go
    // with both hands gets off, and the barrel swings around its mount
    // opposite to the hands (MountedGunAim).
    bool OnMountedGun() const { return m_OnGun; }
    bool HoldsMountedGun() const { return m_OnGun && m_GunPins.load(std::memory_order_acquire) != 0; }   // by its handles
    // Free-hand Use (VR::UpdateUseGrab): the hand that is not the latched Use
    // hand, its target (UpdateFreeHandUseTarget, client entity index = server
    // index, 0 = none) and a press counter for impulse Use (Hooks::dPlayerUse).
    std::atomic<bool> m_FreeUseHeld{false};
    std::atomic<bool> m_FreeUseLeft{false};
    std::atomic<uint32_t> m_FreeUsePressSeq{0};
    std::atomic<int> m_FreeUseEntIndex{0};
    void UpdateFreeHandUseTarget();
    int HandAimEntityIndex(bool left, C_BaseEntity** outEnt);
    // Ticks the hand on a health/HEV charger while it actually charges (CreateMove).
    void UpdateChargerHaptics();
    void UpdateHeartbeat();          // vr_heartbeat.h
    float HeartGlow() const;
    // Alt-fire while carrying a prop: the game's throw (fire press) is due.
    void UpdateMountedGun();
    bool HandAtMountedGun(int hand);
    void MountedGunFrame();   // each frame, before the hands: the near gun's handles as it is drawn
    // Usercmd angles that turn the gun's barrel where the hands push it:
    // hands right = barrel left, hands up = barrel down, relative to where
    // the barrel pointed when the hands took hold. The game aims the barrel at
    // what the eye sees along these angles, so they point from the engine eye
    // at the point the wanted barrel line hits. False when not on a gun.
    bool MountedGunAim(QAngle& out);
    // The game's +use trace (eye along the usercmd angles) runs on the press
    // tick, so the angles follow the pressing hand for the first 0.3 s of a
    // press; otherwise the left trigger picks up what the gun points at and
    // holds it in the left hand. For the whole hold, since chargers re-trace
    // the use entity every tick (the 0.3 s limit dropped L2 off a charger),
    // except while firing: Use held on train controls turned the gun's shots
    // to the left hand.
    bool UseAimFollowsGrabHand() const
    {
        return UseGrabRedirectsFire()
            || (m_GrabLatched && m_UseWasHeld
                && (GetTickCount64() - m_UsePressTick < 300 || (!m_UseFireHeld && !CarryLeavesAimToGun())));
    }
    // The server grab controller sets its target every tick while the player
    // carries something (Hooks::dGrabSetTarget). The client's m_hUseEntity
    // read never sees BM pickups, so this is what tells a carried prop (drop
    // it with a second Use on release) from train controls, buttons and
    // chargers (leave them alone).
    void NoteGrabControllerActive() { m_GrabControllerSeenTick.store(GetTickCount64(), std::memory_order_release); }
    bool GrabControllerRecentlyActive() const
    {
        const uint64_t t = m_GrabControllerSeenTick.load(std::memory_order_acquire);
        return t != 0 && GetTickCount64() - t < 250;
    }
    // Still carrying after time t. The 250 ms window above looks back past a
    // press that already dropped the prop, so release decisions use this.
    bool GrabControllerActiveAfter(uint64_t t) const
    {
        return m_GrabControllerSeenTick.load(std::memory_order_acquire) > t;
    }
    bool GrabHandTrackingValid() const
    {
        if (!m_GrabLatched)
            return false;
        return UseHandTracked(m_GrabHandLeft);
    }
    bool TryGetVrUseOrigin(Vector& origin) const;
    // carryRadius: the game's own hold clearance (prop extent + player hull,
    // from CGrabController::UpdateObject), 0 when unknown.
    bool TryGetVrGrabTarget(Vector& origin, float carryRadius = 0.f) const;
    void UpdateUseGrab(uint32_t& buttons, bool leftUse, bool rightUse);
    void ClearUseGrab();
    // Last aim written to cmd->viewangles. GetShootAngles must use this, not
    // the player's EyeAngles (those stay on the HMD for the camera).
    void RememberFireAim(const QAngle& aim);
    bool TryGetFireAim(QAngle& out) const;
    Vector GetRecommendedViewmodelAbsPos(const Vector& eyePosition) const;
    QAngle GetRecommendedViewmodelAbsAngle() const;
    float HorizontalFovForAspect(float targetAspect) const;
    // HMD union FOV, or a narrower frustum while the crossbow scope is up.
    // Stereo CViewSetup must use this (not the engine ~106 desktop FOV):
    // 106 into a ~98.5 GetProjectionRaw crop warps on head motion (2026-09-05).
    float WorldRenderFov() const;
    // Same union frustum as WorldRenderFov (per-eye Source FOV swam the gun).
    float WorldRenderFovForEye(bool left) const;
    // Incoming engine CViewSetup.fov before we overwrite it. Turns VR zoom
    // off when the engine is clearly unscoped, so a stuck latch cannot keep
    // the picture magnified.
    void NoteEngineScopeFov(float engineFov);
    void NoteStereoClipPlanes(float zNear, float zFar);
    void NoteFlashlightState(const Vector& origin, const Vector& forward);
    bool CopyFlashlightState(Vector& origin, Vector& forward) const;
    bool VrGlovesDrawnIntoScene() const { return m_VrGlovesDrawnIntoScene; }
    void CaptureFrameBeforePresent();
    bool BlitCurrentGameColorTo(IDirect3DSurface9* dst, bool flushGpu = false);
    bool BlitHmdViewFromBackbuffer(IDirect3DSurface9* dst, bool flushGpu = false);
    void FlushStereoBlitGpu();
    IDirect3DSurface9* ColorTargetForStereoEye(int stereoEye) const;
    // Eye MSAA: post chain of the eye this thread is drawing runs on its 1x resolve.
    void RetireMsaaEyeForPost();
    // "MSAA skips particles": the main view's translucent pass is done and held-back particles
    // follow (game thread); the eye being drawn switches to its 1x resolve at that point of the draw stream.
    void NoteTranslucentPassStart();
    void RetireMsaaEyeIfBound();
    // RefractOncePerEye: main view translucents done (game thread); later refract copies run again.
    void NoteWorldTranslucentsDone();
    void MsaaEyesTo1x(IDirect3DDevice9* device);
    // Eye surface the calling thread is drawing (multicore TLS or the stereo blit).
    IDirect3DSurface9* ThreadEyeSurface() const;
    IDirect3DSurface9* m_RefractEyeDone = nullptr;   // RefractOncePerEye: eye already copied
    int m_RefractEyeCopies = 0;                      // copies run for m_RefractEyeDone (reset with it)
    uint32_t m_RefractCopiesSkipped = 0;
    void BeginStereoEyeBlit(IDirect3DSurface9* dst);
    void ClearStereoEyeSurfaces();
    bool EndStereoEyeBlit();
    bool StereoUnbindMatchesEye() const;
    void CaptureGameColorOnUnbind(IDirect3DSurface9* oldRt, uint32_t vpX, uint32_t vpY, uint32_t vpW, uint32_t vpH);
    void MirrorStereoToDesktopWindow();
    void BlitDesktopMirrorToBackbuffer();
    bool EnsureDesktopMirrorSurface(IDirect3DDevice9* device, UINT w, UINT h);
    void ReleaseVRRenderTargetsForDeviceReset();
    bool RefreshBackBufferTexture(bool forceRefresh = false);
    void EnsureOpticsRTTTextures() {}
    void HandleMissingRenderContext(const char* location);
    void LogVAS(const char*) {}
    void ClearD3DAimLineOverlay() {}
    void ClearD3DAimLineOverlayEye(int) {}
    bool GetD3DAimLineOverlayEye(int, D3DAimLineOverlayEyeState& out) const { out = {}; return false; }
    void ClearQueuedProjectedItemLabels() {}
    void DrawQueuedProjectedItemLabelsToSurface(IDirect3DDevice9*, int, IDirect3DSurface9*, bool = true) {}
    bool IsGameplayHudRequested() const { return false; }
    bool IsQueuedHudFresh() const { return false; }
    void OnLevelInit(const char* newmap);
    void OnLevelShutdown();
    void LogFullFrameSizeIfReady();
    bool IsGameplayEligible() const { return m_GameplayEligible; }
    bool HasEngineMap() const { return !m_CurrentMapName.empty(); }
    bool ShouldCompositorSubmit() const;
    bool StereoEyeBlitActive() const { return m_StereoEyeBlitActive; }
    // GMod: queued material system writes band M of a 2W x 3H ring; helper
    // copies band (M-2). False keeps the verified single-core 1x-eye path.
    // Brackets the held weapon's draws: they wait for a pipeline that is not
    // compiled yet (new light count, 1x/2x eye) instead of being skipped.
    void QueueViewmodelDraws(bool begin);
    void QueueHeldWaterLift();   // vr_held_water.h: before the eye's gun draws
    void LiftHeldWaterNow(int eye, const struct HeldWaterFrame& frame);
    bool HeldThingUnderWater(const Vector& eye, float& z) const;
    bool McPipelineEnabled() const;
    // One log line when the gameplay render path changes (best / fallback + why).
    void LogRenderPathIfChanged();
    bool McEyesSmallerThanWindow() const;
    // One HWND-sized RenderView + squash-blit both eyes. Not fused.
    // True when FullFrame/G-buffer stayed window-sized and either gbmatch
    // lock is on or the recommended eyes fit inside the HWND. WMR grows
    // world RTs (worldMatch=1) so this stays false and double RV still runs.
    bool ShouldHwndBlitStereo() const;
    // True only while *this thread* is in a stereo world pass. Shared
    // StereoEyeBlitActive / McPipelineEnabled stay on during pause VGUI and
    // must not steal GameUI onto the 1x eyes or lie GetScreenSize to HMD.
    bool StereoWorldPassActive() const;
    // The player body drawn by the game (Hooks, DrawGameBody): its input for this stereo pair, and that it was drawn.
    bool CaptureGameBody(hevr::Input& out);
    void NoteGameBodyDrawn(int pair) { m_GameBodyPair = pair; }
    bool McRingReady() const { return m_McRingReady; }
    uint32_t McWriteBand() const { return m_McFrame % 3u; }
    // HWND leftover is always D3D 16:9 @0,0. World+lighting draw to 1x eyes
    // (WorldRenderAtEyeSize); the ring is only the helper submit atlas.
    // Gutter keeps leftover 16:9 @0,0 off the left submit slice if anything
    // still stamps the ring.
    static constexpr int kMcGutter = 16;
    int McLeftOriginX() const { return kMcGutter; }
    int McRightOriginX() const { return kMcGutter + static_cast<int>(m_RenderWidth); }
    UINT McRingWidth() const
    {
        return static_cast<UINT>(McRightOriginX() + static_cast<int>(m_RenderWidth));
    }
    UINT McRingHeight() const { return m_RenderHeight * 3u; }
    bool McOriginIsRingBand(int x, int y) const;
    bool McClipAmbiguousWindowVp(int inX, int inY, int inW, int inH, int& x, int& y, int& w, int& h) const;
    // Where a window- or eye-sized rect lands in the current eye: the one rule
    // for the D3D / IMat rect hooks (viewport, scissor, clear, StretchRect,
    // PushRT, DSSR, CopyRT). onRing = the caller's test that the target is
    // the multicore ring (it differs per API, so the caller decides).
    //   Eye:  eye-sized rect at x/y (ring: the eye's ring origin; else 0,0).
    //   Clip: 1x1 at 0,0 (an HWND-sized leftover pass, McClipAmbiguousWindowVp).
    //   None: on the ring, no eye origin known; the caller keeps its fallback.
    // Resolve-then-clip and clip-then-resolve give the same answer (the clip
    // only takes a non-eye-sized rect at 0,0 off the record thread, which
    // McResolveRingEyeOrigin refuses), so every hook can use this one order.
    enum class EyeRect { None, Eye, Clip };
    EyeRect MapRectToEye(bool onRing, int inX, int inY, int inW, int inH, int& x, int& y, int& w, int& h) const;
    // Ring dest origin for a window or eye rect. Recording (game thread) uses
    // m_StereoEye + write band. Playback (material thread) must not: queue 2
    // overlaps the next pair, so McWriteBand/m_StereoEye are the *next* frame
    // (log: functor y=0 then D3D @0,3104 / @3168,3104). Playback keeps a
    // baked band origin or the last-known eye rect on this thread.
    bool McResolveRingEyeOrigin(int inX, int inY, int inW, int inH, int& outX, int& outY) const;
    void McNoteRingEyeViewport(int x, int y, int w, int h);
    bool McLastRingEyeOrigin(int& x, int& y) const;
    bool QueueMcEyeBind(int stereoEye, bool flushGpu);
    // Scope picture (ScopePip): true on the game thread while its view is
    // recorded; the eye index stays 1 (left eye's targets).
    bool m_ScopePipPass = false;
    const void* m_ScopePipLightView = nullptr;   // CViewSetup the scope pass tests the lights against (the left eye's)
    unsigned m_ScopePipFrame = 0;     // frames since its last picture, 0 = a new one now
    bool m_ScopePipOn = false;      // this frame's lens shows the picture (else the model's own glass)
    float m_ScopePipBlend = 0.f;    // its strength over that glass (mode 1 fades with the distance)
    bool m_ScopeNearClip = false;   // scope fade almost done: eye near plane down to 1 unit
    Vector m_ScopePipBody{};        // setup origin of the previous UpdateScopePip
    void UpdateScopePip(const Vector& setupOrigin);
    // Adaptive near clip (vr_near_clip.h). NoteDrawnGunPoints: where the gun was drawn, bones as drawn, o/f/r/u = its frame
    // (GunFrameNow). UpdateNearClip: once per stereo pair, before the eye views are set up.
    float m_NearClipNow = 0.f;      // 0 = off
    DWORD m_NearClipMs = 0;
    std::mutex m_NearGunMutex;
    std::vector<Vector> m_NearGun;  // in the gun's frame, units as drawn
    std::string m_NearGunModel;
    DWORD m_NearGunMs = 0;
    void NoteDrawnGunPoints(const Vector& o, const Vector& f, const Vector& r, const Vector& u, const float* bones, int nBones,
        const std::vector<NearClip::Point>& points, const char* model);
    void UpdateNearClip(const Vector& setupOrigin);
    bool ScopePipWanted();
    bool ScopePipView(const Vector& setupOrigin, Vector& origin, QAngle& angles) const;
    bool QueueScopePipBind();
    bool QueueScopePipCopy();
    void McBindScopePip();
    void McCopyScopePip();
    // The picture on the crossbow's lens, depth-tested against this eye's scene.
    void DrawScopeLens(IDirect3DDevice9* device, int stereoEye, const float bone[12], const Vector eyes[3], const Vector& fwd,
        const Vector& right, const Vector& up, const float ndc[6], float zNear, float zFar, float blend, UINT w, UINT h);
    bool QueueMcCompositeToRing(uint32_t band);
    bool QueueMcPauseHudBegin();
    bool QueueMcPauseHudEnd();
    void McBindPlaybackEye(int stereoEye, bool flushGpu);
    // MulticoreMode: what the hand/laser overlay of one stereo frame needs, taken on the game thread when the
    // frame's composite is queued, so both eyes are drawn from that frame's state. Reading live members on the
    // render thread raced the next frame's updates: one eye without hand or laser, or the laser from the wrong
    // place for a frame (2026-11-13, heavy scenes).
    struct HandDrawSnap
    {
        bool valid = false;
        hevr::Input nativeBody{};
        bool leftOk = false, rightOk = false;
        QAngle leftAng{}, rightAng{};
        Vector leftPos{}, rightPos{}, body{};
        // Per physical hand (0 left): on a rung / valve, and the tracking
        // shift PinnedHandDrawPos gave it.
        bool pinned[2] = { false, false };
        Vector pinShift[2]{};
        // Per physical hand: the door handle it holds as the eyes drew it (HeldDoorNow at capture).
        bool doorOk[2] = { false, false };
        HeldDoorPose door[2]{};
        // ... and what it holds: the glove's wrap goes by the same moment as its spot above.
        ValvePin valvePin[2]{};
        LadderPin ladderPin[2]{};
        LadderPin barPin[2]{};
        Vector fwd{}, right{}, up{};
        Vector eyeOrig[3]{};
        Vector viewAngles{};
        bool havePoints = false;
        Vector beamA{}, beamB{}, dot{};
        bool aimBeamValid = false, aimBeamHit = false, aimCrosshairValid = false;
        int aimStage = 0;
        Vector aimCrosshairWorld{};
        // Gun's own right wrist as drawn in this frame (cuff cap), from
        // MagReload::g_GunWrist when the snapshot was taken.
        bool scopeBoneOk = false;   // MagReload::g_ScopeBone, as gunWrist
        float scopeBone[12]{};
        bool scopePicOn = false;    // m_ScopePipOn
        float scopePicBlend = 0.f;  // m_ScopePipBlend
        // This frame's eye clip planes: the near one moves with the crossbow
        // at the face (m_ScopeNearClip).
        float zNear = 7.f, zFar = 30000.f;
        bool gunWristOk = false;
        float gunWrist[12]{};
        unsigned gunArmMask = 0;   // + the right arm bones (arm caps)
        float gunArm[5][12]{};
        // Gun's own left hand when it is drawn (support lock / bolt snap).
        bool gunWristLOk = false;
        float gunWristL[12]{};
        unsigned gunArmMaskL = 0;
        float gunArmL[5][12]{};
        // The usage hint in the world (vr_world_hints.cpp).
        WorldHints::Frame worldHint{};
        // Reload guide of this frame (ReloadGhost::ReadLatest at capture).
        bool ghostOk = false;
        ReloadGhost::GhostFrame ghost{};
        // Turn offset of this frame: world-latched menus (weapon menu, VR
        // panel) rebuild their pose from body + turn at draw time.
        float rotationOffsetY = 0.f;
        // HUD numbers (health, armor, clip, reserve, secondary, air) read on
        // the game thread with the frame: the render thread reading them live
        // caught the next frame's network update before prediction re-applied
        // a reload, so the reserve flicked back to its old value.
        bool hudOk = false;
        int hud[6] = { -1, -1, -1, -1, -1, -1 };
        int hudHazards = 0;   // Game::RecentHazardMask with the frame
        // Gun-hand angles for the ammo panel: turned with the two-hand aim
        // while a long gun is held with both hands (TwoHandGunHudAngles).
        bool gunHudTwoHand = false;
        QAngle gunHudAng{};
        Vector gunHudShift{};
        // Sync probe: pair counter + tracking seq at capture.
        uint32_t pairId = 0, seq = 0;
        // Who drew the hands in this pair, and whether the gun hand is the glove's (WantsRightGloveVisible).
        bool handsOk = false;
        EngineOffHand::PairHands hands{};
        bool rightGlove = false;
        // Pair frame toWorld uses on the render thread (CurrentTrackFrame at capture).
        TrackFrame track{};
        // VR panel pointer: the gun-hand controller ray (UpdateSettingsPanel's)
        // from this frame's body, so both eyes draw the dot where this frame's
        // panel and hand are.
        bool panelRayOk = false;
        Vector panelRayStart{}, panelRayDir{};
        // Weapon menu: the menu hand (WeaponMenuHandPosAbs) from this frame's
        // body, for the cursor drawn with this frame's wheel.
        bool menuHandOk = false;
        Vector menuHand{};
    };
    void CaptureHandDrawSnap(HandDrawSnap& s, bool forGameBody = false);
    int m_GameBodyPair = -1;   // the stereo pair (g_StereoPairSeq) whose body the game drew
    // HandSyncLog (bmvr::g_HandSyncLog). CalcViewModelView: the gun-hand
    // controller pose the viewmodel is placed from; CaptureHandDrawSnap:
    // compared with the pose the HUD/gloves draw with; StereoCostLog: the
    // pair's viewmodel draws per eye.
    void NoteViewmodelPoseForSync();
    // bmvr_sync_probe: one line per gun placement (where = cvmv / pair).
    void SyncProbePlacement(const char* where, const Vector& base, const Vector& org, const QAngle& ang) const;
    void CheckHandSync(const HandDrawSnap& s);
    void NoteViewmodelDrawsForSync(int vmLeft, int vmRight, double pairMs);
    struct HandSyncState
    {
        bool have = false;
        Vector pos{ 0.f, 0.f, 0.f };
        QAngle ang{ 0.f, 0.f, 0.f };
        uint32_t trackSeq = 0;
        double qpcMs = 0.0;
        int vmCalls = 0;            // CalcViewModelView calls since the last pair
        // 10 s summary
        int pairs = 0, off = 0, noCall = 0, eyeMissing = 0, lines = 0, missLines = 0;
        float maxCm = 0.f, maxDeg = 0.f, sumCm = 0.f;
        int seqDiff[3] = { 0, 0, 0 }; // tracking updates between: 0, 1, 2+
        ULONGLONG nextLogMs = 0;
    } m_HandSync;
    std::atomic<uint32_t> m_TrackingUpdateSeq{ 0 };
    // HUD values for drawing: the drawing frame's snapshot while one is drawn
    // (MC), else read live.
    bool HudValuesForDraw(int& health, int& armor, int& clip, int& reserve, int& secondary, int& air) const;
    // Hazard icons for the health panel (Game::HazardBit flags) of the frame being drawn.
    int HudHazardsForDraw() const;
    // Body origin + turn offset for drawing world-latched menus: the drawing
    // frame's snapshot while one is drawn (MC), else the live values.
    void MenuDrawBody(Vector& body, float& rotationOffsetY) const;
    // The VR panel pointer ray to draw the dot with: the frame snapshot's
    // (MC: both eyes the same) or the live controller from MenuDrawBody's body.
    bool PanelPointerRayForDraw(Vector& start, Vector& dir) const;
    // Weapon menu cursor on the wheel's plane (right, up from its centre) for
    // the hand at `hand` with the body and turn the wheel is placed from.
    // One mapping for the hover (game thread, live) and the drawn cursor
    // (WeaponMenuCursorForDraw: the frame snapshot under MC).
    void WeaponMenuPlaneXY(const Vector& hand, const Vector& body, float rotationOffsetY, float& x, float& y) const;
    bool WeaponMenuCursorForDraw(float& x, float& y) const;
    // The head (centre eye) for head-locked overlays, from the same snapshot
    // as the eyes they are drawn into (see MenuDrawBody).
    Vector HeadDrawOrigin() const;
    // Right wrist of the gun's own hands for the cuff cap: the drawing
    // frame's snapshot while one is drawn (MC), else the latest published
    // (within 100 ms). False = no cap.
    bool GunCapWristForDraw(float out[12]) const;
    // Arm bones of the same drawn gun (MagReload::g_GunArmBones), side 0 =
    // the gun's own left hand (only while it is drawn); bit j of the return
    // = bone j valid, 0 = none.
    unsigned GunArmBonesForDraw(int side, float out[5][12]) const;
    // The gun's own left wrist as drawn, only while that hand is drawn.
    bool GunLeftWristForDraw(float out[12]) const;
    // Reload guide to draw: the drawing frame's snapshot while one is drawn
    // (MC), else the latest fresh publish. False = none.
    bool ReloadGhostForDraw(ReloadGhost::GhostFrame& out) const;
    void McCompositeEyesToRing(uint32_t band, const L4D2VROpenXrPoseDesc* pose, const HandDrawSnap* hands = nullptr);
    bool CopyEyesToOpenXrPublishSlot(IDirect3DSurface9* left, IDirect3DSurface9* right,
        const OpenXrPendingPublish& pend);
    IDirect3DSurface9* McPlaybackEyeSurface() const;
    IDirect3DSurface9* McPlaybackEyeDepth() const;
    void NoteMcRecordThread();
    bool McOnRecordThread() const;
    bool SurfaceIsMcRing(IDirect3DSurface9* s) const;
    bool D3dRt0IsMcRing() const;
    IDirect3DSurface9* McRingSurface() const { return m_D9McRingSurface; }
    IDirect3DSurface9* McRingDepth() const { return m_D9McRingDepth; }
    void FinishMcStereoPair();
    void ResetMcPipeline();
    bool HudPaintActive() const;
    void SetHudPaintActive(bool active);
    bool ShouldRedirectHudRt() const { return false; }
    void SetRedirectHudRt(bool) {}
    void SetVguiPaintActive(bool active) { m_VguiPaintActive = active; }
    void NoteEngineHudRtPush(const char* name, int w, int h);
    bool EngineHudRtPushed() const { return m_EngineHudRtPushed; }
    void BlitEngineHudRtToOverlay();
    bool ComputeHudInset(int fbW, int fbH, int& x, int& y, int& w, int& h) const;
    bool StereoRedirectedToEye() const { return m_StereoRedirectedToEye; }
    IDirect3DSurface9* StereoEyeBlitDest() const { return m_StereoEyeBlitDest; }
    // True when D3D RT0 is an eye-sized world/eye surface. Lighting apply
    // Viewport(2560) often happens while a flashlight RT is still the
    // material-system stack top — IMat must still advertise HMD size.
    bool D3dRt0IsEyeSized() const;
    bool CachedRt0MatchesEyes() const;
    void NoteCachedRt0Size(UINT w, UINT h);
    void NoteStereoRedirectedToEye() { m_StereoRedirectedToEye = true; }
    // First gameplay RenderViews stay single-threaded. SetThreadMode(2) on
    // the first in-game Present (2026-08-18) ran during spawn Reset to
    // 2384x2160 and Present died after pass-through 2/8.
    static constexpr uint32_t kPassThroughViewsBeforeQueued = 8;
    bool PassThroughWarmupDone() const
    {
        return m_PassThroughMainViews >= kPassThroughViewsBeforeQueued;
    }
    void InstallDeviceHooks(IDirect3DDevice9* device);
    bool ShouldExportOpenXrEyeTexture(TextureID texID, uint32_t sampleCount) const;
    void PublishOpenXrEyeTexture(TextureID texID, const D3D9_TEXTURE_VR_DESC& desc);
    void PublishOpenXrResolvedEyeTextures(uint32_t frameId, bool panel2d);
    bool EnsureNamedEyeTextures();
    void PrepareNamedStereoFromPresent();
    bool NamedStereoReady() const;
    bool EnsureStereoEyeSurfaces();
    bool StereoEyesReady() const;
    void ClearUnusedDesktopBackbuffer();
    void ProcessInput();
    void UpdateButtonMap();
    void ApplyMenuCursor();
    // Game thread only. World vgui_screen (bm_c2a5i mortar, etc.): hover is
    // C_VGuiScreen::ClientThink from EyeAngles, but clicks need VGUI
    // InternalMousePressed(MOUSE_LEFT=0). Trigger is otherwise only IN_ATTACK.
    void ApplyWorldVguiTriggerClick(CUserCmd* cmd);
    bool WorldVguiSuppressAttack() const { return m_WorldVguiSuppressAttack; }
    // VR pointer in screen coordinates while it hit a menu in the last
    // 250 ms (Hooks::dGetCursorPos).
    bool TryGetMenuCursorScreen(POINT& out) const;
    // The pointer hit the menu panel in the last 250 ms.
    bool MenuPointerLive() const;
    // Menu / settings-panel trigger click: full pull to click, half release
    // to re-arm (a resting finger reads 0.6-0.7 on the PS VR2 Sense).
    static constexpr float kMenuTriggerPress = 0.9f;
    static constexpr float kMenuTriggerRearm = 0.5f;
    bool MenuTriggerClickHeld(bool& latch) const;
    // The trigger that clicks in menus (0..1): the fire trigger, and in the
    // left-handed mode the left trigger too. False = no analog value.
    bool MenuTriggerValue(float& value) const;
    // Menu confirm / back buttons (A / B; left-handed mode with mirrored
    // controls also the left controller's X / Y).
    bool MenuSelectHeld() const;
    bool MenuBackHeld() const;
    void DrawMenuCursorOnSurface(IDirect3DDevice9* device, IDirect3DSurface9* surf);
    // "VR SETTINGS" button stamped on the in-game pause menu (top right):
    // a click closes the pause menu and opens the VR settings panel.
    bool PauseVrButtonShown() const;
    static bool PauseVrButtonRect(int w, int h, RECT& r);
    void DrawPauseVrButtonOnSurface(IDirect3DDevice9* device, IDirect3DSurface9* surf);
    void OpenPanelFromPauseButtonStep();
    void ApplyMenuNavigation();
    void QueueEscapeKey();
    void QueueVirtualKey(int vk);
    void QueueGameUiToggle(bool currentlyPaused);
    void FlushPendingGameUi();
    void TickLoadEnd();
    void WarmHandsBehindMenu();
    void SyncLadderUseOnly();
    void FlushPanelEngineCommands();
    void RestoreGodRaySamples();   // Debug "God rays samples": game value back (level shutdown, quit)
    void FlushPendingQuit();
    void NoteEngineVGui(void* engineVgui);
    // Intro logo (env_credits -> HudCredits) and env_message / game_text
    // (HudMessage): client HUD panels the eyes never get (DRAWHUD is stripped
    // there). While one is visible in gameplay it is painted alone onto the
    // pause HUD RT and shown on the HUD layer.
    void UpdateTitleHud();
    bool WantTitleHudOverlay() const;
    bool WantHudLayer() const { return WantPauseWorldOverlay() || WantTitleHudOverlay(); }
    // Hide every visible panel that is not a visible title panel or one of its
    // ancestors; returns how many were hidden into `hidden`.
    bool TitleHudPanelShowing(int i) const;
    int IsolateTitleHudPanels(unsigned int* hidden, int cap);
    void LogBootHudChildren();
    void RestoreTitleHudPanels(const unsigned int* hidden, int count);
    void UpdateScreenEffectNoDraw();
    void UpdateEnvmapScale();
    void UpdateBareOverlays();
    void SetHudPaintTitle(bool title) { m_HudPaintTitle.store(title, std::memory_order_release); }
    bool GameUiVisible() const { return m_GameUiVisible; }
    // WM_ACTIVATEAPP. Default true so the first frames publish before any
    // activate message. Alt-tab sets false.
    void NoteAppActivated(bool activated);
    // Game thread, once per RenderView. Logs foreground changes of the game
    // window and releases +attack/+attack2 after it comes back: the click
    // that refocuses the window could latch the engine's mouse1 bind
    // (fire held until restart, 2026-11-17).
    void TickWindowFocus();
    bool AppActivated() const { return m_AppActivated.load(std::memory_order_relaxed); }
    // Called from the window proc before the engine's own handler, and once
    // per RenderView. No-op unless a focus transition left sound stuck.
    void NoteAudioFocusTransition(bool activated);
    void TickAudioFocusRecover();
    // HL2VR IsMenuUp: GameUI is actually up (engine IsGameUIVisible).
    bool IsMenuUp() const;
    // HL2VR ProcessInput: gameplay booleans stay off while GameUI is up and
    // for 0.5s after hide.
    bool MenuGameplayBlocked() const;
    // True when the pause/GameUI overlay should exist. Extra VGui_Paint of
    // PAINT_UIPANELS during gameplay is GameUI glass, not HEV HUD.
    bool PauseUiActive() const;
    // HL2VR pause overlay: GameUI while the engine is actually paused in a
    // loaded map. Loading is GameUI && !paused — that stays a 2D panel.
    bool WantPauseWorldOverlay() const;
    bool EngineGameUiVisible() const;
    void SyncGameUiFromEngine();
    // GameUI went away (engine hide or our gameui_hide): AutoRecenterOnResume.
    void NoteGameUiDismissed();
    bool Want2dMenuPanel() const;
    bool WantMenuPanelLatch() const;
    void GetMenuOverlayMetrics(float& distM, float& widthM, float& yOffM) const;
    void LatchMenuPanelIfNeeded();
    void BlitPauseMenuToHudOverlay();
    // Pause GameUI extra-paint dest (window-sized D3D A8R8G8B8). Named
    // MaterialSystem RTs fail after startup on this DLL.
    bool HudOverlayPixelSize(UINT& w, UINT& h) const;
    bool ForceHudOverlayViewport(int& x, int& y, int& w, int& h) const;
    bool BindPauseHudForExtraPaint();
    void UnbindPauseHudAfterExtraPaint();
    // Shared texture of the bound pause HUD. D3D bind/clear is BindPauseHudForExtraPaint.
    void PreparePauseHudForVgui();
    void StampPauseOverlayCursor();
    // Laser-style click at window coordinates (new UI Back, test clicks).
    void StartSyntheticMenuClick(int x, int y);
    void TickSyntheticMenuClick();
    int m_SynthClickX = -1;
    int m_SynthClickY = -1;
    DWORD m_SynthClickAtMs = 0;
    // New game UI pause: no VGUI extra paint (the QML layer is the menu).
    void SetPauseHudSkipVgui(bool skip) { m_PauseHudSkipVgui.store(skip, std::memory_order_release); }
    std::atomic<bool> m_PauseHudSkipVgui{ false };
    IDirect3DTexture9* NewUiLayerTexture();
    // maxDarkAlpha < 1: the translucent menu backdrop (alpha ~0.74) shown at that
    // opacity; opaque pixels unchanged.
    bool DrawNewUiLayerTo(IDirect3DDevice9* device, IDirect3DSurface9* dst, float maxDarkAlpha = 1.f);
    // Main menu background on its own quad (MenuBackgroundSize, new game UI):
    // the scale the helper gets (0 = off), the backbuffer grabbed when the
    // game binds its UI layer (= the background map before the UI goes over
    // it), and the eye copies at publish (left = UI with alpha, right = map).
    float MenuBackgroundSplitScale() const;
    void NoteNewUiLayerBound(IDirect3DDevice9* device);
    bool CopyMenuBackgroundSplit(IDirect3DDevice9* device, bool& leftOk, bool& rightOk);
    std::atomic<uint32_t> m_MenuBgGrabPresent{ 0 };   // m_MenuBgPresentSeq of the last grab
    std::atomic<uint32_t> m_MenuBgPresentSeq{ 1 };
    bool m_MenuBgHaveGrab = false;
    float m_MenuBgPublishedScale = 0.f;   // what the eyes hold now (sent with the menu quad)
    bool IntersectMenuPanelUv(const L4D2VROpenXrInputStateDesc& input, float& u, float& v);
    // Paint complete: copy the HUD RT to the publish surface, then flag it.
    void NoteHudPainted();
    // Pending painted HUD frame for the layer about to publish (kind 0 = pause
    // menu, 1 = title texts). A paint of the other kind is dropped, and a
    // switch of kind drops the last image (2026-11-17: the map-start pause
    // screen's paint was published as the first frame of the credits layer).
    bool TakeHudPaintFor(int kind);
    bool HudPaintedThisFrame() const { return m_HudPaintedThisFrame.load(std::memory_order_acquire); }
    void UpdateCrowbarMelee();
    // A weapon switch goes out in this CUserCmd: drop a running crowbar hit
    // pulse (IN_ATTACK for 180 ms) and hold off new hits until the viewmodel
    // has changed, so the pulse cannot fire the weapon just drawn.
    void CancelMeleeForWeaponSwitch();
    // Gun vs walls (vr_gun_collision.cpp, input thread): barrel trace from the
    // controller's grip to the muzzle; contact pulses the gun hand
    // and lowers the gun until it clears (WeaponCollision)
    // (m_GunLowerAxis / m_GunLowerDeg / m_GunLowerShift).
    void UpdateGunWallBlock();
    // Crowbar vs walls (same rigid transform as the gun lowering): the bar
    // turns about the hand so it stays on this side of walls, also on swings
    // that would pass a wall between two frames. Called by UpdateGunWallBlock.
    void UpdateCrowbarWallBlock(float dt);
    // The crowbar held by both hands or by the off hand (StepFreeBar): solid the same way, pushes props the same way.
    void UpdateFreeBarWallBlock(float dt);
    // Grenade / tripmine / satchel / snark in the gun hand: the hand box
    // only, out as the gun shift. Called by UpdateGunWallBlock.
    void UpdateThrowableHandBlock(const Vector& body, float dt);
    // Tripmine (bmvr_tripmine_face_aim): the wall point in front of the hand
    // (out of the mine's back), and the aim from the game's own eye onto it,
    // which GetAimAngles hands the game: it traces from its eye, so the mine
    // goes where the hand is (user 2026-12-13: it went on the wall above the
    // hand). Per frame; invalid without a wall in reach.
    void UpdateTripmineAim(const Vector& body);
    void GunHandContactHaptics(bool touching, float depth, const Vector& grip, float dt, float strain = 0.f, unsigned hands = 0);   // hands: bits, physical; 0 = the gun hand
    // Hands and weapons vs physics props (vr_prop_push.cpp, after HL2VR's
    // physical hands: a hand driven to the controller that shoves what it
    // meets, slowed by heavy things). Hands, guns and the crowbar stop at
    // props as at walls (the drawn hand / weapon stays on the surface and
    // slides; user 2026-12-13: guns that passed props got them stuck and
    // spinning), and the controller's motion past the surface pushes the
    // prop with at most an arm's force, so light things move with the hand
    // and heavy ones creep. Guns do not lower at props up to a mass (user
    // 2026-12-13: they pointed down at every crate). Needs "Weapons collide
    // with world". Game thread (UpdateHandTraces); the list is read by the
    // trace filters.
    void RefreshNearbyEntities(const Vector& body);
    const void* LetGoPropInHand(int which);
    // A moveable prop near the player that hands and guns push.
    bool IsPushableProp(const void* clientEnt) const;
    // One the gun's lowering ignores (the solid pose holds the gun at its
    // surface instead). Traces in m_HandTracePropsSolid mode: none.
    bool IsGunPassProp(const void* clientEnt) const;
    // The hand / weapon traces treat every prop as solid while set (the solid
    // weapon pose, the free hands, the grenade hand): PropsSolidScope.
    bool m_HandTracePropsSolid = false;
    // A creature or person near the player (server class CAI_BaseNPC; not
    // tanks, scripted furniture or turrets that are physics props). Any thread.
    bool IsNearbyNpc(const void* clientEnt) const;
    // The gun's traces pass NPCs while set (NpcsPassScope, UpdateGunWallBlock).
    bool m_HandTraceNpcsPass = false;
    bool m_HandTraceNpcBodies = false;   // a hand: characters are their hitboxes (vr_npc_touch.h), not their upright box
    // A carried prop is solid for the other hand and the weapon in it, and gives way to them (row "Held props are solid",
    // vr_held_touch.cpp). Set while the traces of such a hand run (HeldPropScope): the hand that holds it passes it.
    bool m_HandTraceHeldProp = false;
    bool m_HandTraceHeavyProp = false;   // ... the heavy one the other hand only grips (HeavyPropSolidFor)
    bool HeldPropSolidFor(bool physLeft) const;
    bool NoteHeldProp(const C_BaseEntity* carried);   // once a frame, before the traces
    bool HeldPropSwept(const Vector* a, const Vector* b, const float* half, int n) const;   // its move since then went through these boxes
    bool HeldPropIn(const Vector* at, const float* half, int n, float deep) const;   // further than that in one of these boxes
    Vector MoveWithHeldProp(Vector& p, Vector* dir) const;   // the way out of it there
    struct WeaponSweepShape;
    // Caught behind it, this far from the controller, which is in the clear: true when it is time to go through it.
    template <class Clear> bool PastHeldProp(float offM, DWORD& since, Clear&& clear) const;
    bool HeldPropTouched() const;   // the other hand or its weapon was at it just now
    void SolidPoseWithHeldProp(const Vector& rawDir, const WeaponSweepShape& shape);
    void TouchHeldProp(const Vector& contact, Vector into, const Vector& v, float depth, bool inside, vr::ETrackedControllerRole role);
    std::vector<const void*> m_NearbyNpcs;  // client entities, under m_PushPropsMutex
    // One part of a weapon, a box of half size along a..b now and a0..b0 the
    // frame before (world), not held by anything: only a part inside a prop
    // (it came into the weapon) or a swing past a small one pushes it.
    // role: the hand to buzz.
    void PushPropsWithPart(const Vector& a, const Vector& b, const Vector& a0, const Vector& b0, float half,
        vr::ETrackedControllerRole role);
    // A hand held at surfaces: drawn at proxy, the controller has it at
    // target (inside the prop it stopped at). key 0 / 1 free hands, 2 the
    // grenade hand.
    struct HandShape;
    // moved: the same parts for their speed, when the hand is not held as it is drawn (FingersForPush).
    void PushPropsWithHandProxy(int key, const Vector& proxy, const Vector& target, const HandShape& hand,
        vr::ETrackedControllerRole role, const HandShape* moved = nullptr);
    // The push at one contact: a part moving at v (world) meets prop ent at
    // contact; into = into the prop (inside: none, the part started in it);
    // depth = how far the controller is past the surface. claw: the claw is
    // hooked behind it, this far behind the controller: the prop follows it.
    void PushPropContact(const void* ent, const Vector& contact, Vector into, const Vector& v, float depth,
        bool inside, vr::ETrackedControllerRole role, const Vector* claw = nullptr);
    struct PushProp
    {
        const void* client = nullptr;
        int index = 0;
        void* server = nullptr;
        void* phys = nullptr;
        float mass = 0.f;
        bool gunPass = false;
        bool ragdoll = false;   // CRagdollProp (dropped health kits): client traces miss it, TraceRayProps
        bool held = false;      // carried: only for the other hand (m_HandTraceHeldProp), pushed in the hand (TouchHeldProp)
        Vector origin{};
        Vector centre{};    // of its collision box (world): where pushes act, so they do not tip it over
        Vector lead{};      // server minus client origin: the prop is this far ahead of where it is drawn and traced
    };
    // The engine's client trace, plus the ragdoll props near the player (health
    // kits: CItem_HealthKitRagdoll), whose shape only the server's trace tests.
    // Same filter (asked with the client entity) and result (client entity).
    // Game thread.
    // The parts of a hand (bit = part) with anything the trace finds near them, a finger at a time.
    template <class Touches> static unsigned HandPartsNear(const HandShape& hand, const Vector* before, const Vector& from,
        const Vector& to, float margin, Touches&& touches);
    bool TracePushProps(const Vector& from, const Vector& to, float half, CGameTrace& tr) const;
    void TraceRayProps(const Ray_t& ray, unsigned int mask, CTraceFilter* filter, CGameTrace* tr) const;
    std::atomic<int> m_RagdollPropCount{ 0 };
    DWORD m_PushThreadId = 0;
    mutable std::mutex m_PushPropsMutex;
    std::vector<PushProp> m_PushProps;      // under m_PushPropsMutex
    std::vector<int> m_PushedThisFrame;     // entity indexes pushed this frame (game thread)
    float m_PushDt = 0.f;                   // s since the last hand update (0 = no previous)
    float m_PushPrevYaw = 0.f;
    LARGE_INTEGER m_PushPrevQpc{};
    Vector m_PushBody{};
    int m_PushGroundIndex = -1;             // what the player stands on (0 world / air, -1 unknown)
    float m_PushFeetZ = 0.f;
    bool m_PushFeetValid = false;
    // Gun parts and hands as they were last frame (world), for their speed.
    Vector m_PushGunPrevA[20]{}, m_PushGunPrevB[20]{};   // WeaponSweepShape::kMax
    Vector m_PushGunVelA[20]{}, m_PushGunVelB[20]{};     // their speeds, smoothed
    int m_PushGunPrevN = 0;
    bool m_PushGunPrevValid = false;
    struct HandPushPrev { int n = 0; Vector at[28]{}; };   // HandShape::kMax; n 0 = none
    HandPushPrev m_PushHandPrev[3];
    DWORD m_PushLastMs[2]{};                // last push by each hand (haptic on a new contact)
    // Items in reach (vr_pickup.cpp): a hand that can pick up points at an
    // ammo box / health kit / battery / weapon lying around; it glows as the
    // reload guides do and Use takes it (the item's own touch, as walking over
    // it). PickupMode row. Game thread; the glow is read by the draw.
    struct PickupCand
    {
        const void* client = nullptr;
        int index = 0;
        void* server = nullptr;
        Vector centre{};
        float radius = 0.f;
        // A physics prop the game carries on Use (row "Highlight props you
        // can carry"): lit within the carry reach, and the Use press goes to
        // the game with this prop as its target (PointedCarryBegin).
        bool carry = false;
    };
    std::vector<PickupCand> m_PickupCands;  // game thread
    // The list is from the last scan: its entity can be gone since (removed, or the whole map: a new map's first touches
    // come before its first scan). True = `server` is still what lives at that index.
    bool CandLives(const PickupCand& c) const;
    // The touch that takes an item (offsets.h), as walking over it: the
    // item's own PickupTouch, or for the health kit an NPC drops (a ragdoll
    // linked to a hidden kit) the ragdoll's touch. fn(self, player); item =
    // the CBasePickup whose state says it was taken. touchOff: m_pfnTouch in
    // the entity's datamap.
    struct PickupTaker
    {
        uintptr_t fn = 0;
        void* self = nullptr;
        void* item = nullptr;
    };
    bool FindPickupTaker(void* server, int touchOff, PickupTaker& out) const;
    // Pickup reach from the hand (u): 2 m (user 2026-12-13).
    float PickupReach() const;
    void UpdatePickupTargets(const Vector& body);
    bool PlayerDead() const;   // the local player, by the server's health
    // Use pressed on that hand (UpdateUseGrab): true = it took the press for
    // the item it points at (the hand's Use stays off until released).
    bool PickupOnUsePress(bool left);
    void PickupServerTick(void* player);
    void SatchelReleaseServerTick(void* player);   // vr_satchel_release.cpp
    // As many rounds as the player can carry for the gun in hand, 0 = not known (server tick; the wrist HUD's outer arcs).
    std::atomic<int> m_AmmoMost{ 0 };
    struct PickupGlow
    {
        bool active = false;
        int index = 0;
        char model[128]{};
        float world[12]{};          // entity to world, 3x4 rows
        // Bone to world (3x4 rows) as the game draws it (Game::ClientSetupBones);
        // bones = 0: unknown, the mesh is placed with world.
        static constexpr int kBones = 64;   // BmHands::kPickupMaxBones
        int bones = 0;
        float bone[kBones][12]{};
        // The end of a cable in an unseen box (PropGrip::CableIn): only the bone with that end is lit, not the whole cable
        // (user 2026-12-28).
        bool end = false;
        int onlyBone = -1;          // only this bone's triangles: the crowbar without the arms of its model
        float toBox[12]{};          // world to box, 3x4 rows
        float boxLo[3]{}, boxHi[3]{};
        float nearness = 0.f;
        bool carry = false;         // a carriable prop (drawn still), not an item (pulses)
        bool refused = false;       // an item the player has no room or need for now: red (user 2026-12-26: dark looked like a bug)
        bool bothHands = false;     // a prop that is lifted with both hands: orange (user 2026-12-27)
        float tooFar = 0.f;         // ... the hand has to get to it first, 1 = far .. 0 = there: a dim outline (user 2026-12-29)
        DWORD sinceMs = 0;          // lit since (fade in)
        DWORD offMs = 0;            // let go at (fade out where it was), 0 = lit
    };
    bool PickupGlowForDraw(PickupGlow out[2]) const;
    // The item the hand called flies to it, then its touch runs (user 2026-12-23). Only what is drawn moves: the
    // entity stays where it lies until it is taken, so a level change or a refusal on the way loses nothing.
    struct PickupFlight
    {
        enum State { kNone, kOut, kArrived, kBack };
        int state = kNone;
        int index = 0;
        bool refused = false;                // red: it comes and goes back
        double startMs = 0.0, durMs = 0.0;   // of this state
        Vector from{}, to{};                 // the item's centre where it lies, the palm
        float move[12]{};                    // world to world, 3x4 rows: from there to where it is drawn
    };
    void UpdatePickupFlight(int s, bool handValid, const Vector& palm);
    // The matrix for a flying item's bones; false for everything else. Any thread.
    bool PickupFlightMove(int entityIndex, float out[12]) const;
    PickupFlight m_PickupFlight[2];           // written by the game thread under m_PickupMutex
    std::atomic<int> m_PickupFlightEnt[2]{};  // 0 = none
    // Items put away by hand (bmvr::StashOn; vr_pickup.cpp). An item is held as the second prop is
    // (vr_second_prop.cpp); brought to its place on the body its own touch runs, let go anywhere else it drops.
    enum class StashPlace { None, Pouch, Chest };
    StashPlace ItemStashPlace(int index) const;               // None = taken at once as before
    bool HandAtStashPlace(int h, StashPlace place, bool well = false) const;   // h: 0 left, 1 right; well: 4 cm inside
    void StashPlaceHaptic(int h, int index);
    bool ItemWanted(int index) const;                         // the player has room for it
    bool TakeItemInHand(int h, int index);
    bool ItemInOtherHand(int h) const;                        // the item the other hand holds is at this one, which may take it
    // The off hand has a magazine of its kind: it is the reload's now. rounds: its own, 0 = empty, -1 = a full one.
    bool TakeHeldMagazineForGun(int weapon, int* rounds = nullptr);
    unsigned HeldMagTaken(unsigned seen, float bone[12]) const;   // 0 = none since `seen`; where it was last drawn
    int CreditDroppedMagazine(void* player, void* item);      // its rounds to the reserve, once; 0: not one that was dropped
    bool MagazineWentInGun(int entityIndex) const;            // ... and its item is not drawn any more (any thread)
    std::atomic<int> m_MagInGun{ 0 };
    std::atomic<DWORD> m_MagInGunMs{ 0 };
    float m_MagTakenAt[12]{};                                 // under m_GunMagLock
    std::atomic<unsigned> m_MagTaken{ 0 };
    bool HandAtGunMagazine(int h) const;                      // of the gun in the other hand
    void UpdateHeldGun(bool (&use)[2], const bool (&pressed)[2], const bool (&was)[2]);
    bool m_AtGunMag = false;
    bool GunByItsGrip(Vector& pos, float (&axes)[9]) const;
    void NoteGunMesh(int entityIndex, const Vector& origin, const QAngle& angles, const float mesh[12]);
    void NoteHeldGunPull(int gun);                            // the same for a gun whose magazine is not drawn apart (game thread)
    void NoteGunMagazine(int entityIndex, const Vector& at);  // where it is drawn (render thread)
    bool GunMagazineAt(int gun, Vector& at) const;            // false: not drawn yet
    mutable std::mutex m_GunMagLock;
    float m_GunMeshInEntity[12]{};                            // the lying MP5's, from its drawn bones
    bool m_GunMeshKnown = false;
    int m_GunMagIndex = 0;
    Vector m_GunMagAt{};
    bool StashOnUsePress(int h);                              // true: that press is an item's
    void StashPutAway(int h, int index);
    void StashServerTick(void* player);
    bool IsPulledMagazine(int entityIndex) const              // out of a dropped gun, or picked up (any thread)
    {
        for (const PulledMagItem& m : m_PulledMags)
            if (entityIndex > 0 && m.index.load(std::memory_order_relaxed) == entityIndex)
                return true;
        return false;
    }
    bool DroppedGunEmptied(int entityIndex) const;            // its magazine was pulled (any thread)
    bool IsStashItem(void* server) const;                     // in the hand, or just let go
    struct PulledMagItem { std::atomic<int> index{ 0 }; void* server = nullptr; float drawn[12]{}; int rounds = -1, shells = 0, part = 0; float itemSize = 0.f; bool seen = false; float lying = 1.f, lyingT = 0.f; float item[12]{}; bool itemSeen = false; } m_PulledMags[24];   // out of guns; an MP5 one is drawn and held as the gun's own, shells (> 0) as loose ones
    int m_PulledMagNext = 0;
    void NotePulledMag(int index, void* server, int rounds = -1);
    int PulledRounds(int index) const;
    // Dropped with nothing in it (render thread). A magazine off the map's floor has no known rounds: not one of these.
    void NotePulledMagDrawn(int index, const float bone[12], int shells, float itemSize, int part);  // where the gun's magazine is drawn for it (render thread)
    bool PulledMagDrawn(int index, float bone[12], int& shells, float* itemSize = nullptr, int* part = nullptr) const;     // false: drawn as the item itself
    void NotePulledItemDrawn(int index, const float bone[12]);  // drawn as the item itself: its one bone (render thread)
    bool PulledItemDrawn(int index, float bone[12]) const;
    float PulledMagLying(int index);                          // 0 in the hand .. 1 let go for a moment (render thread)
    // What the player let go of, as an ammo item with its rounds (player row "Ammo in dropped magazines: Pick it up"; vr_pickup.cpp).
    bool DropsAmmoItems(int weapon) const;                    // for this gun (vr_ammo_item.h)
    // It left the gun or the hand at g_DropTick. `rounds` are out of the gun already, `fromReserve` are taken here, as many
    // as there are. False: nothing in it; with orEmpty it lies there all the same (an empty magazine).
    bool DropAmmoItem(int weapon, int rounds, int fromReserve, unsigned dropTick, bool fromHand, bool orEmpty);
    // Its falling drawing (hooks.cpp): free now, bone matrix and speed; and whether the item is drawn in its place.
    void NoteMagFree(unsigned dropTick, const float bone[12], const Vector& vel, const Vector& body);
    // That drawing goes on until the item, which follows the same path, has hit something (the client shows it ~0.1 s late).
    void NoteMagFallDrawn(unsigned dropTick);
    bool DropHasItem(unsigned dropTick) const { return dropTick && m_DropItemTick.load(std::memory_order_acquire) == dropTick; }
    bool DroppedMagStillFalls(int entityIndex);               // the item is not drawn yet
    bool DroppedMagIsItem(unsigned dropTick) const { return dropTick && m_DropDrawnTick.load(std::memory_order_acquire) == dropTick; }
    void AmmoDropServerTick(void* player);
    void* SpawnAmmoItem(void* player, const char* cls, float drawn, float length, int rounds, const Vector& at, const QAngle& ang,
        const Vector& vel, int& index, const char*& why);
    bool IsEmptyMagazine(int index) const;                    // lies there or is held, but nothing takes it
    bool DroppedMagWaits(void* item) const;                   // walking over it does not take it (yet)
    // Round the touch of an item with rounds of its own: the game gives a full magazine.
    struct MagTouch { void* player = nullptr; int type = -1, rounds = 0, before = 0, most = 0; };
    MagTouch BeginMagTouch(void* item, void* other) const;
    void EndMagTouch(const MagTouch& t) const;
    struct AmmoDrop { int weapon = 0, rounds = 0, type = -1; unsigned tick = 0, epoch = 0; double asked = 0.0; Vector at{}; };
    std::vector<AmmoDrop> m_AmmoDrops;                        // game thread
    struct MagFree { unsigned tick = 0; float bone[12]{}; Vector vel{}, body{}; double t = 0.0; } m_MagFree[4];   // under m_GunMagLock
    int m_MagFreeNext = 0;
    struct DroppedMag { int index = 0; void* server = nullptr; bool away = false; double t = 0.0; Vector v{}; bool moving = false; double heldT = 0.0, soundT = 0.0; unsigned tick = 0; Vector v0{}, body{}; double freeT = 0.0; bool hit = false; } m_DroppedMags[20];   // the oldest goes when full
    unsigned m_DroppedMagEpoch = 0;
    double m_MagMarkT = 0.0, m_MagFallT = 0.0;
    void StepDroppedMags(double now);                         // how they fall, and their sound on the floor
    std::atomic<int> m_DropItemIndex{ 0 };
    std::atomic<unsigned> m_DropItemTick{ 0 }, m_DropDrawnTick{ 0 };
    std::atomic<unsigned> m_DropLandMs{ 0 };                  // the item of m_DropItemTick hit something, 0 = still falling
    std::atomic<unsigned> m_FallDrawnTick{ 0 }, m_FallDrawnMs{ 0 };
    std::atomic<unsigned> m_DropSeenTick{ 0 };                // the client has the item of that drop
    bool EjectedMagOnItsWay() const;                          // out of the gun, not an item to be seen yet: it needs the reload's drawing
    int m_StashPull = 0, m_StashPullHand = 0;                 // asked for: that gun's magazine into that hand
    int m_StashWait = 0;                                      // the new magazine, to be taken as soon as it is there
    double m_StashPullT = 0.0;
    int m_StashPut[2]{};                                      // let go at its place: per hand
    void* m_StashHeld[2][2]{};                                // by hand: the entity and the item it stands for
    double m_StashHeldT[2]{};
    void* m_StashGun = nullptr;                               // the gun in the hand, or just let go
    double m_StashGunT = 0.0;
    struct EmptiedGun { std::atomic<int> index{ 0 }; void* server = nullptr; } m_EmptiedGuns[16];
    // The magazine or shells in the hand out of a gun the MAP placed. Only a stand-in: the gun keeps its rounds until they are put
    // away, then its own touch gives them (its amount, its map outputs, its removal). Let go elsewhere the stand-in goes.
    struct StandIn { std::atomic<int> gun{ 0 }; int item = 0; void* gunEnt = nullptr; void* itemEnt = nullptr; double heldT = 0.0; bool spent = false; } m_StandIns[4];
    unsigned m_StandInEpoch = 0;
    const StandIn* StandInOf(const void* item) const;         // nullptr: none, or from before a load
    bool GunHasStandIn(const void* gun) const;
    void StandInServerTick(void* player, double now);
    void EndStandIn(StandIn& s, void* player, const char* why);
    int m_EmptiedNext = 0;
    void NoteEmptiedGun(int index, void* server);
    // False when the game would leave it lying now (full health, full ammo, switched off).
    bool PickupWouldTake(void* server, int touchOff) const;
    // The gun on Blue Shift's armory counter: a prop to the game, its button gives it (vr_valves.cpp). The button while `server`
    // is that prop and can be taken, else nullptr.
    void* CounterGunButton(void* server) const;
    bool TakeCounterGun(void* server, void* player);
    // The gun in use has its magazine out and the game's reload has not paid for the next one yet (it waits for a round left
    // in the chamber): the rounds it will take from the reserve count as room for ammo. As in the flat game, where Reload
    // takes them at once (user 2026-12-26, crossbow: full reserve, no magazine picked up until the next one was in).
    std::atomic<uint32_t> m_MagOutGun{ 0 };   // its handle, 0 = none (UpdateMagReload)
    std::atomic<int> m_MagOutMax{ 0 };        // rounds in its magazine
    int MagOutRounds(int type) const;
    int AmmoRoomNow(void* player, int type) const;   // -1 = not known
    // Walking over it while the row says grabbing (Hooks::dPickupTouch).
    bool BlockWalkOverPickup(void* item, void* other) const;
    // A weapon the player did not have, picked up with an empty gun hand: into that hand ("Switch to picked-up weapon").
    // Both touch hooks compare the inventory before and after; NewWeaponStep draws it once the client has it too.
    struct WeaponTouch
    {
        bool watch = false;
        std::uint32_t had[48]{};
    };
    void BeginWeaponTouch(WeaponTouch& t, void* item, void* other) const;
    void EndWeaponTouch(const WeaponTouch& t, void* player);
    bool GunHandFree() const;   // no weapon out, nothing held or gripped
    void NewWeaponStep();
    int m_NewWeapon = 0;                      // server entity index, 0 = none
    unsigned long m_NewWeaponMs = 0;
    bool m_OffTriggerSpent = false;           // it was down when the weapon came: no satchel throw until let go
    // Has the player left the spot where the map (a load, a teleport) put them? Maps lay the starting guns there.
    void NotePickupWalk(const Vector& body);
    Vector m_PickupStart{}, m_PickupBody{};
    float m_PickupClock = 0.f;
    bool m_PickupWalked = false;
    mutable std::mutex m_PickupMutex;
    PickupGlow m_PickupGlow[2];             // [0] off hand, [1] gun hand; under m_PickupMutex
    int m_PickupRefused[2]{};               // pointed at, cannot be taken now; no target
    std::atomic<int> m_PickupRefusedAt[2]{};   // the same by itself per hand: also what the other hand's outline stands for
    int RefusedForPress(int h);             // the red item a press of that hand (0 left) is meant for, 0 = none
    std::atomic<int> m_PickupTooFar[2]{};   // a prop for both hands pointed at from too far away; no target
    std::atomic<int> m_PickupTarget[2]{};   // entity index per hand ([0] off, [1] gun hand)
    std::atomic<bool> m_PickupTargetCarry[2]{};   // that target is a carriable prop
    // Taken with Use: that one is not lit again for a moment and its glow ends
    // at once, not fading where it was (user 2026-12-13: the glow stayed in
    // the old place for a split second).
    std::atomic<int> m_PickupSuppressIndex{ 0 };
    std::atomic<DWORD> m_PickupSuppressMs{ 0 };
    void EndPickupGlowNow(int hand);
    std::atomic<int> m_PickupRequest[2]{};    // an item that arrived at that hand: the server's to take, 0 = none
    std::atomic<int> m_PickupResult[2]{};     // 0 waiting, 1 taken, 2 left
    void TakePickup(void* player, int index, int s);
    // The last item the game left lying, and the player's health / armour / ammo then: not lit until those change.
    int m_PickupLeftIndex = 0;
    uint32_t m_PickupLeftPlayer = 0;
    // A Use press on a lit carriable prop: the server's PlayerUse on that
    // press Uses this prop instead of what it finds itself (Hooks::dPlayerUse).
    std::atomic<int> m_CarryRequestIndex{ 0 };
    std::atomic<uint32_t> m_CarryRequestSeq{ 0 };
    std::atomic<DWORD> m_CarryRequestMs{ 0 };
    uint32_t m_CarryDoneSeq = 0;
    // Server tick, before PlayerUse: the lit prop to Use on this press (or
    // nullptr), with the press taken out of m_afButtonPressed for the
    // game's own pass (put back by PointedCarryEnd).
    void* PointedCarryBegin(void* player, int& pressedOff, int& pressed);
    void PointedCarryEnd(void* player, int pressedOff, int pressed, void* prop, bool used);
    // A server entity's ObjectCaps (vtable kServerEntity_ObjectCapsVtOff, as
    // PlayerUse calls it); false if it faults. PlayerUse Uses what it found on
    // a press only with FCAP_IMPULSE_USE 0x10 or FCAP_ONOFF_USE 0x40 (`test
    // al, 0x50` at server+0x12DE51, stable 26768221), with useType toggle (3)
    // unless ONOFF (`test al, 0x40` at +0x12DE6E). A carriable prop: impulse
    // only (kUseCapsCarry), so the pointed Use sends toggle as the game does.
    static bool ServerUseCaps(void* serverEnt, int& caps);
    struct PropBox { Vector origin{}, mins{}, maxs{}; QAngle angles{}; void* phys = nullptr; };
    static void SendEntityInput(void* server, const char* input, float value, void* player);
    static bool SendEntityInput(void* server, const char* input, void* player);   // a map input with no value; false: it has none of that name
    static bool KitBox(void* serverEnt, PropBox& box);   // a health kit's own pose and box (its entity's say nothing)
    static bool ServerPropBox(void* serverEnt, PropBox& out);   // false: no physics prop (or a thrown grenade)
    static bool MovesForHand(void* serverEnt, void* phys);   // it moves, or the game frees it as it is picked up
    bool IsHeavyProp(int index, PropBox& box, PropWeight::What& what) const;
    // What a hand can do with a prop, for the highlight, the grip, the trigger and the hints alike.
    // Unread: no box or mass to go by, the game decides.
    enum class PropHands { None, Unread, One, Both };
    PropHands PropHandsFor(int index, PropBox& box) const;
    // Whether hand h takes it now, from where it is.
    enum class PropAsk { Lit, StaysLit, Grip, Second };   // the highlight; one already lit; the grip; a second prop
    bool HandTakesProp(int h, int index, PropAsk ask) const;
    float HeavyPropTooFar(int h, int index, float most) const;   // a prop for both hands: 0 = that hand lights it, 1 = `most` away
    bool HandOnHeldProp(int h, float reach) const;   // touching what the other hand carries
    bool PropMayBeUsed(int h, int index) const;   // only what is lit is picked up
    static constexpr int kUseCapsCarry = 0x10;
    Vector m_CrowbarWallPrevDir{};     // bar direction as drawn last frame (world)
    // Weapon hand proxy (world): follows the controller's aim point but
    // sweeps from where it was and slides along surfaces, so the drawn hand
    // never passes a railing or wall until the real hand goes around it.
    // True = held off the controller (normal = last surface). Input thread.
    // A hand as the collision has it: small boxes along its drawn fingers and
    // over the palm (user 2026-12-22: it was one cube around the controller),
    // or one box (what decides when a gun is lowered; no fresh finger pose).
    struct HandShape
    {
        static constexpr int kMax = 28;
        int n = 0;
        Vector at[kMax]{};       // from the hand's reference point (the controller), world axes
        float half[kMax]{};      // with CollisionBoxScale
        // [0] is the middle of the palm: the arm ends there, and it is never let through a surface.
        void Add(const Vector& p, float h)
        {
            if (n < kMax)
            {
                at[n] = p;
                half[n++] = h;
            }
        }
    };
    struct HandProxy
    {
        Vector p{};              // the hand's reference point as drawn (world)
        bool valid = false;
        DWORD armSince = 0;      // kept back because its arm crosses something since (0 = not)
        DWORD pastSince = 0;     // caught behind a prop the other hand holds since (PastHeldProp)
        DWORD insideSince = 0;   // the palm is inside something since
        DWORD throughSince = 0;  // ... on its way through it to the controller
        int n = 0;               // its boxes as of the last step
        int last = 0;            // the box that stopped it last: asked first, nothing else
        Vector at[HandShape::kMax]{};
        Vector Palm() const { return n > 0 ? p + at[0] : p; }
    };
    bool StepHandProxy(const Vector& target, const HandShape& hand, const Vector& chest, float scale, Vector& normal, HandProxy& proxy);
    // The same for a hand that may meet a prop the other hand holds (vr_held_touch.cpp).
    bool StepHandAtHeldProp(const Vector& target, const HandShape& hand, const Vector& chest, float scale, Vector& normal, HandProxy& proxy);
    // The hand's boxes from the glove itself, where the game draws no hand of it (left-handed mode).
    bool HandShapeFromGlove(int hnd, const Vector& f, const Vector& r, const Vector& u, HandShape& out) const;
    // Fingers that lie on what the hand touches (vr_finger_touch_game.cpp, row "Fingers react to surfaces"). The boxes of the
    // fingers that give way go out of the hand's shape; stiff: those that do not (bits, thumb first). False: none does.
    // ... and back in as they lie, for pushing props; moved: as the player holds them (how fast they go: a finger that folds
    // back from a prop does not pull at it).
    void FingersForPush(int hnd, const Vector& f, const Vector& r, const Vector& u, unsigned stiff, HandShape& at, HandShape& moved) const;
    bool FingersGiveWay(int hnd, HandShape& hand, unsigned& stiff) const;
    // ... then, with the hand's reference point at `at`: how they lie there. trace(from, to, lo, hi, tr): true = hit something.
    // Returns how far they move the hand (world); touching: a finger is bent by something.
    Vector SettleFingers(int hnd, const Vector& at, const Vector& f, const Vector& r, const Vector& u, unsigned stiff,
        const std::function<bool(const Vector&, const Vector&, const Vector&, const Vector&, CGameTrace&)>& trace, bool& touching);
    float PushablePropMass(const void* clientEnt) const;   // kg, < 0 = not one
    // The hand of the game's 16 hand joints (EngineOffHand's order), relative to the reference point; false: no hand.
    static bool HandShapeFromJoints(const Vector* joints, HandShape& out);
    // A hand that holds no weapon (the off hand, both with empty hands): it
    // collides and slides like the gun hand's proxy; the drawn hand
    // (glove, game-drawn hand, wrist HUD) is moved by the difference
    // (ApplyFreeHandSolid, next to every TryGetLadderPinDrawPos).
    void UpdateFreeHandsSolid();
    // Crowbar melee, gun wall block and solid free hands: every engine trace
    // of the hand update. A client trace first moves every entity that moved
    // since the last trace, and one attached to an NPC's attachment sets up
    // that NPC's bones; on the render thread that raced the game thread's own
    // bone setup (client.dll IK crash, 2026-12-07 dump). So they run on the
    // game thread only: ProcessInput when Present is there, else
    // TickMatQueueFromRenderView.
    void UpdateHandTraces(bool paused);
    bool OnGameThread() const;
    std::atomic<DWORD> m_GameThreadId{ 0 };
    std::atomic<bool> m_HandTracesOnRenderView{ false };
    // The arm as a straight line (a thin box) from the chest to a hand box of
    // half size handHalf: true when something is in the way (not when the
    // chest itself starts inside something).
    bool ArmBlocked(const Vector& chest, const Vector& hand, float handHalf) const;
    // Where the arm line starts: that hand's shoulder (eye - 25 cm, 18 cm to
    // its side along the view's yaw). Was the chest centre (user 2026-12-04:
    // the arm check "doesn't do anything").
    Vector ShoulderPoint(const Vector& body, bool physicalLeft, float scale) const;
    mutable int m_ArmHolds = 0;   // steps the arm refused (snapshot / log)
    // What the last StepHandProxy ran into, for the log only (null = nothing / the arm line).
    const void* m_HandProxyHit = nullptr;
    int m_HandProxyHitBox = 0;    // static props: the world entity, hitbox = prop number + 1
    // Since when the solid pose has been kept back because its arm crosses
    // something (0 = not); after kArmGiveUpMs it follows again.
    DWORD m_SolidPoseArmSince = 0;
    mutable Vector m_ShoulderSide{};   // smoothed body-right vector for ShoulderPoint
    mutable DWORD m_ShoulderSideMs = 0;
    void ApplyFreeHandSolid(bool physicalLeft, Vector& trackingPos) const;
    struct FreeHandDebug
    {
        DWORD ms = 0;
        Vector target{}, proxy{}, chest{};   // body-relative: the controller, where it is drawn, the shoulder
        HandShape shape;
        bool armBlocked = false;             // shoulder -> controller hand crosses something
        int armHolds = 0;                    // steps the arm refused, last second
        int traces = 0;                      // engine traces and time of this hand's step
        float us = 0.f;
    };
    FreeHandDebug m_FreeHandDbg[2];          // m_CollisionDbgMutex
    HandProxy m_FreeHandProxy[2];
    HandGlide m_FreeHandGlide[2];   // ... as drawn
    Vector m_FreeHandShift[2]{};             // tracking space, m_ControllerMutex
    bool m_FreeHandShiftValid[2]{};
    // Off hand vs the held gun + the gun hand's fist (OffhandGunCollision):
    // the hand's last clear point in the drawn gun hand's frame (controller
    // axes, game units), and whether it started inside the gun (then it may
    // move freely until it is out: no pop when a grab / reload lets go).
    Vector m_OffGunLocal[2]{};
    bool m_OffGunValid[2]{};
    bool m_OffGunInside[2]{};
    Vector m_OffGunWorld[2]{};      // m_OffGunLocal in the world, last time
    Vector m_OffGunCarried[2]{};    // how far that spot on the gun went since (HandGlide)
    // Moves the free off hand's proxy (world) so it does not enter the gun;
    // true = held at the gun this frame.
    bool StepOffhandAgainstGun(int hnd, const Vector& body, const HandShape& hand, Vector& proxy, bool ammoInHand);
    HandProxy m_HandProxy;
    // The held weapon for the wall check: capsules (a..b, radius = half),
    // relative to the controller's aim point for the raw (unlowered) pose.
    // Traced as world-axis cubes of that half size swept a -> b, which
    // contain the capsule at any gun angle. Guns: Black Mesa's model outline
    // (kGunShapes, tools/gun_collision_shape.py); crowbar / unknown guns: one
    // bar.
    // Debug tab "Show collision shapes" + debug capture: what the gun/crowbar
    // wall check traced this frame (UpdateGunWallBlock / UpdateCrowbarWallBlock),
    // drawn by DrawIndependentHandMarkers. Positions relative to the body origin.
    // Engine hull traces are world-axis boxes, so a sweep = box half size `half`
    // moved from s to e (it does not turn with the gun).
    struct CollisionDebug
    {
        // Arm: chest -> hand line (half 0). Lower: the 2-part gun outline that lowers the gun at a wall (shown
        // only while it touches). Push / Drag: a prop being pushed / dragged by the claw, contact -> direction.
        enum Kind : int { Clear, Hit, StartSolid, Drawn, HandTracked, HandProxy, Arm, Lower, Push, Drag };
        struct Sweep
        {
            Vector s{}, e{};          // sweep start / end (box centres)
            Vector hitPos{}, hitNormal{};   // Hit: box centre where it stopped, surface normal
            float half = 0.f;
            int kind = Clear;
        };
        DWORD ms = 0;                 // GetTickCount of the update; 0 = none
        bool crowbar = false;
        bool block = false;           // WeaponCollision on
        bool held = false;            // solid pose held at a surface
        float lower = 0.f;            // gun: lowered amount 0..1
        float turnDeg = 0.f;          // drawn pose turn vs the controller
        int count = 0;
        static constexpr int kMaxSweeps = 96;
        Sweep sweeps[kMaxSweeps]{};
        int traces = 0;               // engine traces in this update
        float us = 0.f;               // time of this update, microseconds
        char model[64]{};
        Vector palmLocal{};     // drawn palm vs controller, fwd/right/up (units)
    };
    mutable int m_WallTraceCount = 0;   // engine traces of the wall check, per update
    struct WeaponSweepShape
    {
        static constexpr int kMax = 20;
        int n = 0;
        Vector a[kMax]{}, b[kMax]{};
        float half[kMax]{};
        bool fromModel = false;
        unsigned hookMask = 0;        // parts of the crowbar's claw (bit = part)
        // The drawn palm relative to the hand point (the controller), turned
        // with the parts: the "hand in a surface" test and the hand box sit
        // here, not on the controller's tracking point.
        Vector palm{};
    };
    // The held gun's or crowbar's parts as the wall check built them (UpdateGunWallBlock,
    // UpdateCrowbarWallBlock; relative to pivot = the raw gun controller, world) and when: vent
    // smashing (vr_valves.cpp, PhysicalButtonStep) tests them against vents.
    struct GunSmashParts
    {
        ULONGLONG ms = 0;
        Vector pivot{};
        WeaponSweepShape shape;
    };
    mutable std::mutex m_GunSmashLock;
    GunSmashParts m_GunSmashParts;
    // The weapon as the solid pose drew it held at a surface (SolidPoseStep):
    // at p, turned by deg about axis from the controller's pose, at the
    // surface with normal n; target = where the controller wanted it.
    struct HeldWeaponPose
    {
        Vector p{}, axis{}, n{}, target{};
        float deg = 0.f;
        Vector targetAxis{};      // how the wanted pose is turned (a lowered gun); crowbar: not
        float targetDeg = 0.f;
    };
    // Where a held weapon presses on a prop (HeldPropContacts).
    struct PropContact
    {
        const void* ent = nullptr;
        Vector at{}, into{};      // on the prop's surface; into it (against its surface normal)
        Vector spring{};          // drawn part -> where the controller has that part
        Vector v{};               // the controller's speed at that part
        int part = -1;
        bool hook = false;        // by the claw, sideways: it drags
        float score = 0.f;
    };
    bool PropsNearParts(const Vector* a, const Vector* b, const Vector* a0, const Vector* b0, const float* half, int n) const;
    int HeldPropContacts(const WeaponSweepShape& shape, const HeldWeaponPose& held, const Vector* a, const Vector* b,
        bool prev, PropContact* out, int max);
    // What the prop pushes of this frame did, for "Show collision shapes".
    struct PushMark { Vector at{}, dir{}; bool drag = false; };
    std::vector<PushMark> m_PushMarks;      // game thread
    void AddPushMarks(CollisionDebug& dbg) const;
    // Prop pushes (vr_prop_push.cpp) by the gun / crowbar parts (relative to
    // pivot, the controller's pose, as the wall check has them). held: the
    // props the drawn weapon rests on get the controller's push past them;
    // none: PushPropsWithPart. kind: which shape (a change drops last frame's
    // parts: no speed).
    void PushPropsWithShape(const WeaponSweepShape& shape, const Vector& pivot, int kind, vr::ETrackedControllerRole role,
        const HeldWeaponPose* held);
    int m_PushGunPrevKind = 0;
    // Panel "Collision box scale" for every wall-check box (0.1..2).
    static float CollisionBoxScale();
    // Gun parts on this frame's drawn gun (GunFrameNow, ViewmodelVisualScale),
    // relative to the drawn controller point and turned back through the
    // current lowering, like the muzzle. Unknown gun: one bar to muzzleRel.
    void BuildGunSweepShape(const Vector& muzzleRel, const Vector& drawnCtrl, bool lowered, const Vector& lowerAxis,
        float lowerDeg, WeaponSweepShape& out) const;
    // 0 clear, 1 hit (depth along that part, surface normal), 2 the hand
    // itself inside a surface. The shape turned by deg about axis, at hand.
    // dbg: one sweep per part (full test, no early out).
    // mask: only these parts (bit = part; what WeaponPartsNear found).
    // first: set to the bit of the part that hit; no box around them all first.
    int WeaponShapeHit(const WeaponSweepShape& s, const Vector& hand, const Vector& axis, float deg,
        float* depth, Vector* normal, CollisionDebug* dbg, int dbgKind = -1, unsigned mask = ~0u, unsigned* first = nullptr) const;
    // The parts with anything solid near them on the way from one pose to the other (a direction each, turned from
    // rawDir as SolidPoseStep does), margin units around: the only ones a step between them has to test.
    // Whole: one box around all of them, all or none. Grouped: neighbours together first (kPartGroups).
    enum class PartsTest { Each, Grouped, Whole };
    unsigned WeaponPartsNear(const WeaponSweepShape& s, const Vector& rawDir, const Vector& p0, const Vector& d0,
        const Vector& p1, const Vector& d1, float margin, unsigned among = ~0u, PartsTest test = PartsTest::Each) const;
    // The surface a weapon meets between a clear pose and one it hits in: the parts that hit, swept the way they
    // moved (a trace along the bar answers with the side the bar's end-on box runs into, not the face it came down on).
    bool WeaponContactNormal(const WeaponSweepShape& s, const Vector& rawDir, const Vector& p0, const Vector& d0,
        const Vector& p1, const Vector& d1, unsigned mask, Vector& normal) const;
    // Solid weapon pose (world hand position + bar/barrel direction): moves
    // from last frame's drawn pose toward the wanted one and stops before the
    // first contact of the shape (given for rawDir), then slides the rest of
    // the hand motion along the surface. True = held.
    // The quicker search's time limit (g_CollisionSearchMs x share), from its start; not before it did `least` traces.
    void StartSearchClock(float share, int least);
    bool SearchLate();
    LONGLONG m_SearchEnd = 0;
    int m_SearchFrom = 0, m_SearchLeast = 0;
    bool m_SearchLate = false;
    int m_SearchLateCount = 0;            // for the log
    unsigned m_SolidPoseHitPart = 0;      // the part (bit) that hit last: asked first, nothing else
    bool SolidPoseStep(const Vector& rawDir, const WeaponSweepShape& shape, const Vector& targetP,
        const Vector& targetD, const Vector& chest, float scale, Vector& outP, Vector& outD, Vector& normal);
    Vector m_SolidPoseP{}, m_SolidPoseD{};
    Vector m_SolidPoseN{};  // last contact normal (recovery direction)
    bool m_SolidPoseValid = false;
    bool m_SolidPoseHeld = false;     // held at a surface last step
    bool m_SolidPoseHooked = false;   // held: the crowbar is behind something that does not move, pulled against it
    DWORD m_SolidPosePastMs = 0;      // caught behind a prop the other hand holds since (PastHeldProp)
    bool m_SolidPoseLetGo = false;    // this step the caught crowbar let go (kCaughtPullM)
    DWORD m_SolidPoseCaughtMs = 0;    // caught, the hand well away from it, since (0 = not)
    Vector m_SolidPoseBehindN{}, m_SolidPoseBesideN{};   // while held: the surface it is behind, and another it rests on
    Vector m_SolidPoseCaughtP{};      // where
    float m_SolidPoseCaughtReach = 0.f;   // the shoulder's least distance to the held bar's hand
    // The prop the solid pose rests on (PushPropsWithShape): the contact in
    // the prop's frame, so the next frame's pose moves with the prop before
    // SolidPoseStep (CarrySolidPoseWithProp; user 2026-12-13: pulling a prop
    // in with the crowbar's claw, the prop moved into the bar's old pose and
    // the bar stuck, jumped or snapped back). Set each frame, used once.
    const void* m_SolidPoseProp = nullptr;
    DWORD m_SolidPoseStuckMs = 0;   // the claw is stuck inside that prop since (0 = not)
    Vector m_SolidPoseHookN{};   // the claw pulls a prop: that surface's normal (it grips there, SolidPoseStep)
    Vector m_SolidPosePropLocal{}, m_SolidPosePropContact{};
    void CarrySolidPoseWithProp();
    // Last time the pose rested on a pushable prop, and the glide back to the
    // controller after it lets go of one (SolidPoseStep; user 2026-12-13:
    // pulling a crate in with the claw, a failed pull teleported the bar
    // back to the hand): 0 none, 1 swept (still solid), 2 through the prop.
    DWORD m_SolidPosePropMs = 0;
    int m_SolidPoseGlide = 0;
    DWORD m_SolidPoseGlideMs = 0;   // when the glide started
    bool m_CrowbarWallPrevValid = false;
    // Hand throw: sampled every input frame; read by the server grenade hooks.
    void SampleThrowHand();
    void RecordThrowPose(const Vector& trackingPos, int64_t poseTimeNs);
    // atRelease (physical carry): the hand's velocity at the grip opening (fit
    // ending just after it) instead of the strongest stretch before it, so a
    // gentle let-go after a small lift does not fling the prop (user 2026-12-15).
    bool TryGetThrowVelocity(Vector& out, bool atRelease = false);
    bool TryGetThrowOrigin(Vector& out);
    void LogLastThrow() const;
    int ThrowNumber() const;
    // Log only: where the player looked for a throw, and where it went (vr_throw_gaze.cpp).
    void SampleThrowLook(const Vector& body);
    void NoteThrowLook(void* grenade, const Vector& from, const Vector& vel, int number);
    // HL2VR physical crowbar (vr_crowbar.mdl on the hand, tip-velocity hits).
    static bool IsCrowbarWeaponModel(const char* model);
    bool IsCrowbarEquipped() const;
    bool PhysicalCrowbarModelReady() const { return m_PhysicalCrowbarModel != nullptr; }
    bool ComputePhysicalCrowbarPose(Vector& origin, QAngle& angles, Vector& topPos, Vector& topFwd, Vector& shaftStart) const;
    bool CrowbarClawWorld(Vector& base, Vector& tip) const;
    bool DrawPhysicalCrowbar(void* modelRender, const ModelRenderInfo_t& vmInfo);
    void EnsurePhysicalCrowbarModel();
    void GetRightHandAttach(Vector& posMeters, Vector& rotDeg) const;
    bool GetRightHandAttachCurls(float curls[5]) const;
    bool RightHandAttachActive() const;
    // Crowbar HEV fist (thumb..pinky, 0-1). Other weapons do not pose the glove.
    bool GetDefaultRightHandWeaponCurls(float curls[5]) const;
    // Traces the firing ray on the game thread and caches where it lands, so
    // the per-eye overlay only has to project a point. Engine traces are not
    // safe from the render thread.
    void UpdateAimCrosshair();
    bool AimStopsAtSolidLooking(const Vector& origin, const Vector& dir, CTraceFilter* filter, float maxDist, Vector& hitPos) const;
    // Cleared by UpdateAimCrosshair when the reticle is off or the ray missed.
    // Also true while only the laser beam is to be drawn.
    bool AimCrosshairVisible() const { return m_AimCrosshairValid || m_AimBeamValid; }
    bool TryGetAimCrosshairWorld(Vector& out) const;
    // Controller position + aim basis right now (render thread safe).
    bool AimFrameNow(Vector& pivot, Vector& f, Vector& r, Vector& u) const;
    // AimHitLog: one log line per trigger press about what the shot ray hit.
    void LogAimHit(const std::string& weaponKey, const Vector& origin, const Vector& dir, const CGameTrace& tr, void* player);
    // Beam ends and marker from the current pose and the last trace.
    bool AimOverlayPointsNow(Vector& beamStart, Vector& beamEnd, Vector& dot) const;
    // Red dot as a world glow sprite (bmvr_aim_dot_world, hooks.cpp DrawWorldAimDot): its point and
    // core sprite half size (hu) for a view at viewOrigin, sized as the overlay dot; false = no dot now.
    bool AimDotWorldSprite(const Vector& viewOrigin, Vector& dot, float& halfSize) const;
    // Game thread: the world dot was drawn (tick). The overlay disc steps aside while it is fresh,
    // and comes back on its own if the sprite path stops (missing hook, material not found).
    std::atomic<DWORD> m_AimDotWorldDrawnMs{ 0 };
    // Laser beam in the world (bmvr_beam_world, hooks.cpp DrawWorldBeam): its ends, whether it ends on a surface,
    // and the angle of one eye pixel (radians); false = no beam now.
    bool AimBeamWorld(Vector& start, Vector& end, bool& hit, float& pixelAngle) const;
    // As m_AimDotWorldDrawnMs, for the beam: the overlay strip steps aside while it is fresh.
    std::atomic<DWORD> m_AimBeamWorldDrawnMs{ 0 };
    // The game's underwater distortion was drawn (tick): it bends the finished picture, the world dot in it too.
    std::atomic<DWORD> m_UnderwaterWarpMs{ 0 };
    // The line from an eye to the dot goes through the crossbow's scope lens (halfAngle = the glow's, radians).
    bool AimDotBehindScopeLens(const Vector& eye, const Vector& dot, float halfAngle) const;
    // AimDebug: the world dot's last point per eye (1 left, 2 right), for the overlay's lag log.
    Vector m_AimDotWorldLast[3]{};
    // Per eye: the overlay's disc goes on top of the world glow. The world's own disc is dimmed by the game's
    // exposure and colour correction; the overlay is drawn after them. False behind the scope's lens.
    std::atomic<bool> m_AimDotWorldDisc[3]{};
    bool GunFrameNow(Vector& origin, Vector& f, Vector& r, Vector& u) const;
    // AimDebug=true (config.txt): compare what the server fires with the
    // reticle ray. Called from the shoot-origin/-angle hooks on the game thread.
    void AimDebugShootOrigin(bool server, void* player, bool rewrote, const Vector& before, const Vector& after);
    void AimDebugShootAngles(bool server, void* player, bool rewrote, const QAngle& before, const QAngle& after);
    // Gordon has no gloves before the HEV suit (intro tram). Sampled on the
    // game thread; defaults true so a failed netvar scan cannot hide the hands.
    // Combined with VrHideHandsWithoutSuit — false hides HEV gloves and the
    // wrist HUD. Bare-hand GLBs still draw when HasBareHands() is true.
    bool HasHevSuit() const { return m_HasHevSuit; }
    // Raw m_bWearingSuit sample. False on the intro tram; true after EquipSuit.
    bool WearingHevSuit() const { return m_WearingHevSuit; }
    // True only while a scoped weapon is actually zoomed. Aim then comes from
    // the headset, because the scope picture is centred on the view.
    bool ScopeZoomActive() const { return m_ScopeZoomActive; }
    // Half the render IPD in world units (eye = head centre +- this along
    // right); 0 while ScopeMonoZoom holds both eyes at the head centre.
    float RenderHalfIpd() const;
    static bool IsScopedWeaponModel(const char* model);
    static bool IsRpgWeaponModel(const char* model);
    static bool IsGluonWeaponModel(const char* model);
    bool RpgLaserLatched() const { return m_RpgLaserLatched; }
    void SetRpgLaserActive(bool on) { m_RpgLaserActive = on; }
    // Off with empty hands too: the game still has the RPG active there (holstering is the mod's), laser on, and
    // its dot stayed in the world where the laser last pointed (user 2026-12-21).
    bool RpgLaserActive() const { return (m_RpgLaserActive || m_RpgLaserLatched) && !GunOutOfSight(); }
    void UpdateRpgLaserPoint();
    void NoteRpgLaserWorld(const Vector& world);
    bool TryGetRpgLaserWorld(Vector& out) const;
    bool RpgLaserVisible() const { return m_RpgLaserPointValid; }
    bool RpgLockRingVisible() const { return m_RpgLockRing && m_RpgLaserPointValid; }
    bool WeaponMenuOpen() const { return m_WeaponMenuOpen; }
    bool WeaponMenuClickHeld() const { return m_WeaponMenuClickHeld; }
    bool WeaponMenuStickHeld() const;
    bool EmptyHands() const { return m_EmptyHands; }
    // No gun to show in the gun hand: empty hands, or the game holstered it
    // for a carry. Gun visuals (laser, ammo panel, gun-hand glove) follow
    // this; input follows m_EmptyHands.
    bool GunOutOfSight() const { return m_EmptyHands || m_GunHolsteredForCarry; }
    // Empty hands for drawing: one answer for the whole stereo pair (BeginStereoFramePose). With MulticoreMode the switch
    // comes from the render thread, in the middle of the pair the game thread is recording.
    bool EmptyHandsForDraw() const;
    bool JustEmptied() const;   // ... since less than 250 ms
    // The glove pass: did the game draw this hand (glove role) in the frame being drawn, and did the gun's own left hand?
    bool HandDrawnByGame(int side, int stereoEye) const;
    bool LeftHandFromGun(int stereoEye) const;
    void TraceHandOwners(int stereoEye, bool leftGlove, bool rightGlove) const;
    bool OnTrainControls() const { return m_OnTrainControls; }
    void UpdateWeaponMenu(bool stickClickHeld, float deltaMs);
    // In-VR settings panel (vr_settings_panel.cpp), opened from the weapon
    // menu's gear slot. Render thread only.
    bool SettingsPanelOpen() const { return m_SettingsOpen; }
    void OpenSettingsPanel();
    void CloseSettingsPanel(const char* why);
    // Map or save load: god / notarget rows back to off (server flags, not read back).
    void ResetDevCheatRows();
    // Short head-locked message (quick save); detail = optional smaller second line.
    void ShowToast(const char* text, DWORD ms = kToastMs, const char* detail = nullptr);
    // Usage hint, a hologram in the world by the hand it is about (vr_world_hints.h), up until its step is done;
    // each id at most maxPerStart times per playthrough; VrUsageHints off = never.
    // Only what the gun itself does not show: where a magazine goes, the slide, the pump and the handles have their
    // reload guide (vr_reload_ghost.h), no hint (user 2026-12-25).
    enum class UsageHint : uint8_t
    {
        FlickClose, TiltDump,                       // .357
        MountedFire,                                // mounted guns
        GrabMag, GrabShell, GrabRocket, GrabLoader, // where the ammo pouch is
        EjectMag, GrenadeThrow,                     // first steps (pistol, grenade)
        BothHands,                                  // a prop too heavy for one hand
        StashAmmo, StashHealth, PullMagazine,                     // where a held item goes
        Count
    };
    // Forget which usage hints were shown (a new game).
    void ResetUsageHints(const char* why);
    // True when it showed (not over its count this playthrough, hints on). detail = optional smaller second line.
    bool ShowUsageHint(UsageHint id, const char* text, int maxPerStart = 2, const char* detail = nullptr);
    bool StartWorldHint(UsageHint id, const char* text, const char* detail, bool test);
    bool UsageHintDone(UsageHint id, int weapon, float age, bool& pressed) const;
    void UpdateWorldHint();
    bool WorldHintVisible() const;
    void CaptureWorldHint(WorldHints::Frame& out) const;
    // The physical hands as drawn this frame (0 = left), and what turns tracking space into the world for them.
    struct HintHands
    {
        bool ok[2];
        Vector pos[2];
        QAngle ang[2];
        Vector body;
        const TrackFrame* track;
    };
    // Last thing drawn over an eye. eyeDepth = its depth buffer (may be null; written to, nothing reads it after).
    void DrawWorldHint(IDirect3DDevice9* device, const EyeProjection& ep, const WorldHints::Frame& f, const HintHands& hands,
        IDirect3DSurface9* eyeDepth, const D3DVIEWPORT9& eyeVp);
    static void ReleaseWorldHintGpu();
    // "LEFT HIP" etc.: the first grab zone set to Ammo for the off hand
    // (nullptr = none).
    const char* AmmoZoneName() const;
    // "<what> AT <zone>" usage hint for the ammo pouch (nothing without a zone).
    bool ShowAmmoZoneHint(UsageHint id, const char* what);
    // The button the player has set to action `a` on the detected controller
    // (press slot first unless holdFirst; the default layout while mapping is
    // off). False = none bound. which = the input itself.
    bool FindBoundButton(bmvr::BindAction a, bool holdFirst, const char*& label, int& hand, bool& hold,
        bmvr::BindInput* which = nullptr) const;
    // Hint text "<BUTTON> = <what>", e.g. "CIRCLE = THROW", "HOLD B = THROW",
    // "RIGHT GRIP = FIRE" (hand named when the other hand has the same button);
    // "<fallback> = <what>" and false when the action is not bound.
    bool BoundButtonHint(bmvr::BindAction a, const char* fallback, const char* what, char* out, size_t n) const;
    // "PRESS <BUTTON> TO <what>" ("HOLD ..." for a hold slot).
    bool BoundButtonPhrase(bmvr::BindAction a, const char* fallback, const char* what, char* out, size_t n) const;
    bool ToastVisible() const;
    void DrawToast(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h,
        const Vector& eyeOrig, const Vector& fwd, const Vector& right, const Vector& up);
    // LOADING in the usage hints' text (vr_world_hints.cpp).
    bool DrawLoadingText(IDirect3DDevice9* device, const EyeProjection& ep);
    // Window-blit fallback: the hand renderer (which draws toasts) does not run
    // there, so draw a visible toast straight onto an eye surface.
    void DrawToastOnEyeSurface(IDirect3DSurface9* eyeSurf, int stereoEye);
    static constexpr DWORD kToastMs = 2500;
    char m_ToastText[64]{};
    char m_ToastDetail[128]{};
    DWORD m_ToastUntilMs = 0;
    int m_MissingOffsetsWarned = 0;   // Game::missingOffsetCount() at the last "out of date" toast
    bool m_VrConfigsExecuted = false; // bmvr.cfg / bmvr_local.cfg run once per game start
    void ExecVrConfigsOnce();
    void UpdateSettingsPanel();
    void SwitchSettingsTab(int t);
    void NoteTuneTargets();
    void DrawSettingsPanel(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h,
        const Vector& eyeOrig, const Vector& fwd, const Vector& right, const Vector& up);
    void SettingsPanelFrame(Vector& origin, Vector& fwd, Vector& right, Vector& up) const;
    static IDirect3DTexture9* SettingsGearTexture(IDirect3DDevice9* device);
    static IDirect3DTexture9* PauseVrButtonTexture(IDirect3DDevice9* device, bool hover);
    bool m_SettingsOpen = false;
    void LatchSettingsPanel();
    void SaveSettingsPanel();
    // First start: once per map until it was finished or skipped, the VR panel
    // opens as a setup wizard (WelcomeStep, vr_settings_panel.cpp). General >
    // "Run setup again" opens it later. Players past the setup get only the choices
    // added since (OpenNewChoices), once.
    void WelcomeStep(bool paused);
    void OpenSetupWizard(const char* why);
    bool OpenNewChoices();
    void OpenWizardAt(int page);
    void ShowSetupWizardPage(int page);
    void ClickSetupWizard(int elem);
    bool m_WelcomeTriedThisMap = false;
    DWORD m_WelcomeGameplaySinceMs = 0;
    // Set by the game thread, cleared by the render thread before it paints:
    // a change during a paint stays set and is painted next frame.
    std::atomic<bool> m_SettingsDirty{ false };
    // Only the hover row/zone changed: the render thread repaints just the
    // old and new hover rects (full repaint if it cannot).
    std::atomic<bool> m_SettingsHoverDirty{ false };
    bool m_SettingsChanged = false;
    bool m_SettingsClickHeld = false;
    bool m_SettingsBackHeld = false;
    bool m_SettingsHitValid = false;
    int m_SettingsHover = -1;
    int m_SettingsHoverZone = -1;
    float m_SettingsHitX = 0.f;
    float m_SettingsHitY = 0.f;
    float m_SettingsLatchYaw = 0.f;
    Vector m_SettingsLatchDelta{};
    Vector m_SettingsLatchFwd{};
    Vector m_SettingsLatchRight{};
    void ApplyWeaponMenuWorldPose();
    void DrawWeaponMenu(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h,
        const Vector& eyeOrig, const Vector& fwd, const Vector& right, const Vector& up);
    bool UpdateWeaponFireHaptics();
    void AfterCreateMoveFireHaptics();
    bool TryGetVrMuzzleWorld(Vector& origin) const;
    bool TryGetRawMuzzleWorld(Vector& origin, bool attachmentOnly = false) const;
    // The drawn viewmodel has a muzzle attachment (a gun, not fists/melee/grenade).
    bool ViewmodelHasMuzzle() const { Vector o{}; return TryGetRawMuzzleWorld(o, true); }
    void UpdateMuzzleLocal(const std::string& weaponKey);
    bool TryGetVrShootOrigin(Vector& origin) const;
    // The muzzle in or past an NPC: the shot starts at the gun hand, on the
    // same line, so it hits the NPC the barrel is pushed into.
    void ShootOriginBackToHand(Vector& origin) const;
    bool TryGetScopeShootOrigin(Vector& origin) const;
    // Visual beam/laser segment: muzzle start, aim-ray impact end.
    // Cached per frame so tau/gluon hooks get the same result.
    bool TryGetVrBeamSegment(Vector& start, Vector& end, Vector* outNormal = nullptr) const;
    mutable Vector m_CachedBeamStart{};
    mutable Vector m_CachedBeamEnd{};
    mutable Vector m_CachedBeamNormal{};
    mutable int m_CachedBeamFrame = -1;
    bool ScaleViewmodelRenderableAttachment(void* renderable, Vector& origin) const;
    void FlushPendingWeaponSounds();
    void QueueWeaponMenuSound(uint32_t bit, int kind = 0, int entityIndex = 0);
    const char* WeaponMenuDrawSoundName(int kind) const;
    float ViewmodelVisualScale() const;
    void ApplyViewmodelVisualScale(Vector& world) const;
    bool IsPerformingMelee() const { return m_PerformingMelee; }
    bool TryGetMeleeBladeViewAngles(QAngle& out) const;
    bool TryGetMeleeTraceOrigin(Vector& origin) const;
    // Drawn v_crowbar bar (hand end projected on the bar, far end), in the
    // right controller's forward/right/up, noted by the viewmodel draw.
    // startLocal = the controller projected on the bar (melee sweep start, so
    // it does not run through the hand); buttLocal = the bar's own near end
    // past the fist (CrowbarWallBlock collides the whole bar).
    // joints: that hand's 16 (EngineOffHand's order).
    void NoteDrawnPalm(const Vector& local, const Vector* joints);
    // m_DrawnPalmLocal on a controller basis; zero when no fresh sample.
    Vector PalmRel(const Vector& cf, const Vector& cr, const Vector& cu) const;
    // The drawn fist as one more part of the shape (wrist to the middle
    // knuckles, as thick as the hand); false when no fresh sample.
    bool DrawnHandJoints(const Vector& cf, const Vector& cr, const Vector& cu, Vector* out) const;   // 16, on that basis
    bool AddHandPart(const Vector& cf, const Vector& cr, const Vector& cu, struct WeaponSweepShape& shape, bool fist = false) const;
    bool PoseFreeBar(float* bones, int count, int bar);
    bool FreeBarInHand(int h) const { return (m_FreeBarMask.load() & (1u << h)) != 0; }
    bool FreeBarActive() const { return m_FreeBarMask.load() != 0; }
    bool FreeCrowbarOn() const;    // the setting, for this controller
    bool FreeBarAway() const;      // the crowbar is out, but not in the gun hand: lying somewhere or in the other hand
    bool GunHandBare() const { return m_EmptyHands || !m_HasHeldWeapon || FreeBarAway(); }
    void TakeBarOnTrigger(bool& leftUse, bool& rightUse);
    void NoteDrawnCrowbarBar(const Vector& startLocal, const Vector& tipLocal, const Vector& buttLocal,
        const Vector& hookBaseLocal, const Vector& hookTipLocal);
    void NoteDrawnCrowbarBone(const Vector (&bone)[4]);
    // Visible crowbar strike point and blade axis while a VR swing is live, so
    // the engine's melee trace runs along the bar the player can see.
    bool TryGetMeleeAim(Vector& origin, QAngle& angles) const;
    // The crowbar's last contact while its attack is pressed (vr_crowbar_hit.cpp).
    struct MeleeContact
    {
        Vector at{}, into{}, swing{};   // where, into the surface, the way the bar went
        float reach = 0.f;              // how far past `at` the thing can begin
    };
    bool TryGetMeleeContact(MeleeContact& out) const;
    // True while VR should keep fire/reload/equip sequences running.
    bool WantsWeaponActionAnim() const;
    void GetRightGlovePalmOffsetMeters(Vector& meters) const;
    bool WantsRightGloveVisible() const;
    bool WantsRightGloveWeaponGripCurl() const;
    bool WantsOffhandGloveWeaponGripCurl() const;
    // Support hand on the gun: tuned offset along the gun's own axes.
    Vector GunGripHandOffset(bool rightHand, const QAngle& gunAngles) const;
    // True while a G-Man is in front of the player (see UpdateGmanGesture).
    // Written on the game thread, read by the glove draw.
    bool GmanGestureActive() const { return m_GmanGestureActive.load(std::memory_order_relaxed); }
    // Blue Shift first-person scenes (door knock, shooting range, keycard...)
    // draw the game's own arms. While they do, the VR hands, held weapon, wrist
    // HUD and aim aid are not drawn, or there would be a third arm. Only while
    // a scene camera is active: the same arms props stand in the world outside
    // their scene (bs_c1m0a shooting range / equipment, 2026-12-04 headset).
    bool OnBlueShiftMap() const { return m_BlueShiftMap.load(std::memory_order_relaxed); }
    void NoteGameArmsDrawn(float viewDist)
    {
        m_GameArmsViewDist.store(viewDist, std::memory_order_relaxed);
        m_GameArmsDrawnMs.store(GetTickCount64(), std::memory_order_relaxed);
    }
    bool GameArmsShown() const { return m_GameArmsShown.load(std::memory_order_relaxed); }
    void UpdateGameArms();
    bool TwoHandGripActive() const { return m_TwoHandActive; }
    // ... by a squeeze: a hand that only rests on a pistol's grip (g_PistolAutoGrip) is free to take something else.
    bool TwoHandGripSqueezed() const { return m_TwoHandActive && !m_TwoHandResting; }
    bool TwoHandGripResting() const { return m_TwoHandActive && m_TwoHandResting; }
    // The support hand while it holds the gun (two-hand grip), else Invalid:
    // shots and wall contact are felt through both hands.
    vr::ETrackedControllerRole SupportHandRole() const
    {
        if (!m_TwoHandActive)
            return vr::TrackedControllerRole_Invalid;
        return GunHandRole() == vr::TrackedControllerRole_LeftHand
            ? vr::TrackedControllerRole_RightHand : vr::TrackedControllerRole_LeftHand;
    }
    // VrStockHandPose: the drawn gun's stock left-hand finger joints in idle,
    // relative to L_Wrist (thumb..pinky x 3 segments, 3x4 rows, game units).
    // Viewmodel draw -> glove draw. Get is false for another gun's pose.
    void NoteStockOffhandFingers(const void* studioHdr, const float rel[15][12]);
    bool GetStockOffhandFingers(float rel[15][12]) const;
    bool StockOffhandFingersIdleSettled() const;
    // Live L_Wrist (or L_Hand) world origin from DrawModelExecute bone matrices.
    void NoteViewmodelOffhandWorld(const Vector& worldOrigin, bool sideHandle = false);
    bool TryGetTwoHandOffhandDrawPose(bool physicalLeft, Vector& trackingPos, QAngle& trackingAng) const;
    // Two-handed long gun: gunCtrlAng turned from the one-hand gun basis to the
    // two-hand aim basis, so the ammo panel stays on the gun, not the hand.
    // shift: move the gun-hand controller position by it (the gun pivots on
    // the aim pose, the panel hangs off the grip pose).
    bool TwoHandGunHudAngles(const QAngle& gunCtrlAng, QAngle& out, Vector& shift) const;
    // The gun-hand controller pose (ctrlPos / ctrlAng, as the ammo panel is
    // placed from) moved the way the held gun's grip controller offset
    // (VR/hand_poses.txt "grip controller move / turn") moves the gun, so the
    // per-weapon ammo panel stays where it was tuned on the gun. False (out =
    // in) without an offset.
    bool GunGripHudPose(const Vector& ctrlPos, const QAngle& ctrlAng, Vector& pos, QAngle& ang) const;
    // The grip controller move (world, in the gun hand's controller frame)
    // turned the way the drawn gun turned away from that frame (two-hand aim,
    // gun weight: m_TwoHandHudFrom -> To), so gun, ammo panel and support
    // glove move as one. Unchanged when the gun keeps the controller's turn.
    Vector GunGripMoveDrawn(const Vector& move) const;
    bool HudOverlayReady() const { return m_HudOverlayReady; }
    void EnsureHudOverlay();
    void ClearHudSurface(bool opaque);
    void TickMatQueueFromRenderView();
    // HL2VR hlvr_msaa from VR/config.txt. Scene targets pick it up on the
    // next map load. Advanced Video is not hooked.
    void UpdateHl2vrMsaa();
    // IN_JUMP is masked while m_LadderJumpLatch is set: a hand mount that
    // caught with jump (stick up = swim up) held does not jump straight off
    // the ladder; cleared once jump is let go (hooks.cpp CreateMove).
    uint32_t HeldButtons() const
    {
        const uint32_t b = m_HeldButtons.load(std::memory_order_acquire);
        constexpr uint32_t kInJump = 1u << 1;   // IN_JUMP (in_buttons.h)
        return m_LadderJumpLatch.load(std::memory_order_relaxed) ? (b & ~kInJump) : b;
    }
    uint32_t RawHeldButtons() const { return m_HeldButtons.load(std::memory_order_acquire); }
    std::atomic<bool> m_LadderJumpLatch{ false };
    // A hand mount is running: HL2's walk-on auto-mount is allowed meanwhile
    // (SyncLadderUseOnly), so the mount needs only one use press.
    std::atomic<bool> m_LadderMountActive{ false };
    static constexpr uint32_t kWeaponSoundHover = 1u;
    static constexpr uint32_t kWeaponSoundSelect = 2u;
    void NoteViewmodelModel(const char* modelName);
    // Measures a viewmodel's idle pose from its studio header once per model
    // (vm_autopose); ClassifyViewmodel corrects mod guns from it.
    void NoteViewmodelIdlePose(const char* modelName, const unsigned char* hdr);
    void NoteViewmodelWeaponBake(const char* modelName, const char* boneName, float restX, float restY, float restZ);
    vr::ETrackedControllerRole AimControllerRole() const;
    // Hand roles (left-handed mode, bmvr::g_LeftHanded): the gun hand is the
    // aim controller, the off hand the other one. Physical poses (not the
    // aim pose): m_LeftControllerPosAbs / m_PhysicalRightPosAbs by role.
    vr::ETrackedControllerRole GunHandRole() const { return AimControllerRole(); }
    vr::ETrackedControllerRole OffHandRole() const;
    bool GunHandIsLeft() const;
    // The weapon wheel's hand (physical): the controller its button is
    // mapped on (bind layout), the gun hand when that is unclear.
    bool WeaponMenuHandLeft() const;
    const Vector& WeaponMenuHandPosAbs() const;
    vr::ETrackedControllerRole WeaponMenuHandRole() const;
    bool OffHandTrackingValid() const;
    const Vector& OffHandPosAbs() const;
    bool GunHandPhysTrackingValid() const;
    const Vector& GunHandPhysPosAbs() const;
    // Grip squeeze of a physical hand (0 left, 1 right): raw when the helper
    // sends it (the action slots may carry mapped actions), else the fixed
    // grip actions.
    float PhysicalGripValue(int hand) const;
    bool DrawIndependentHandMarkers(IDirect3DSurface9* eyeSurf, int stereoEye, bool drawOverlays = true, bool drawGloves = true);
    bool DrawVrGlovesIntoBlitSource(int stereoEye);
    void DrawIndependentHandsOnDesktop();
    // Last cubemap the engine bound (weapon $envmap). Gloves sample this.
    void NoteSceneCubemap(IDirect3DBaseTexture9* texture);
    // Per-eye copies of reflection-sized RTs (SkyWaterPerEye), called by the d3d9 device in playback order.
    void EyeRtNoteWrite(IDirect3DDevice9* device, IDirect3DSurface9* target, bool rendered);
    bool EyeRtIsWaterView(IDirect3DBaseTexture9* texture) const;   // a reflection / refraction picture, or our per-eye copy of one
    static bool IsWaterViewSize(uint32_t w, uint32_t h);
    int PlaybackEye();                                             // eye of the draw being played back (0 = none)
    IDirect3DBaseTexture9* EyeRtSubstitute(IDirect3DBaseTexture9* texture);
    IDirect3DBaseTexture9* SceneCubemap() const { return m_SceneCubemap; }
    bool GetFingerCurls(vr::VRActionHandle_t skeletonAction, float outCurls[5]) const;

private:
    friend class McPauseHudFunctor;
    ICallQueue* ProbeCallQueue();
    Vector GetViewOriginUnshifted(const Vector& setupOrigin) const;
    bool GetDigitalActionData(vr::VRActionHandle_t handle, vr::InputDigitalActionData_t& out) const;
    bool GetAnalogActionData(vr::VRActionHandle_t handle, vr::InputAnalogActionData_t& out) const;
    bool PressedDigitalAction(vr::VRActionHandle_t handle, bool onChanged = false) const;
    void ApplyTurnStick(float stickX, float deltaMs);
    static bool IsGameplayMapName(const char* map);
    void PollMapFromEngine();
    // One explicit phase for what the headset should show (docs: steam repo
    // docs/plans/bmvr-loading-mode.md). Step 1: computed + logged only.
    enum class VrPhase : uint8_t { Unknown, Menu2D, Loading, Gameplay, Pause };
    static const char* VrPhaseName(VrPhase p);
    bool EngineDrawingLoadingImage();
    void UpdateVrPhase(bool inGame);
    VrPhase m_VrPhase = VrPhase::Unknown;
    unsigned m_LoadEpoch = 0;   // +1 each time the Loading phase starts (map change, save load, death reload)
    DWORD m_VrPhaseSinceMs = 0;
    // A load started and gameplay has not come back yet: a pause phase now is the
    // loading screen closing, not the pause menu (PauseVrButtonShown).
    bool m_LoadNotPlayedYet = false;
    bool m_PauseFromLoading = false;   // this pause phase came straight from loading (load end)
    // Black Mesa's own video options that are too heavy for VR: logged on
    // change, one headset warning (vr_settings_panel.cpp, GRAPHICS tab).
    void CheckGameVideoOptions();
    bool m_GameVideoToastShown = false;
    // In-game load without the game's loading dialog (trigger changelevel,
    // reload after death): a LOADING card painted onto the held eye pair,
    // as flat Black Mesa shows its small LOADING box. Painted on the eyes
    // published during the load's forced Presents; cleared when it ends.
    bool m_LoadingCardShown = false;
    bool m_LoadingCardForcePublish = false;
    // engine scr_drawloading byte, from IVEngineClient slot 29
    // (IsDrawingLoadingImage = mov al,[abs]; ret). nullptr = not found yet,
    // m_LoadingFlagProbed stops re-probing after a failed check.
    const volatile uint8_t* m_LoadingFlagAddr = nullptr;
    bool m_LoadingFlagProbed = false;
    bool m_PhaseDumpBackbuffer = false;
    DWORD m_PhaseDumpAtMs = 0;
    void TickPhaseDump();
    DWORD m_PoseDiagUntilMs = 0;
    void TickPoseDiag();
    bool InitOpenXR();
    bool ConsumeOpenXrTracking();
    // Copies the eyes into a free publish slot and either queues the slot
    // behind a GPU event (deferred) or publishes it right away after a device
    // idle (fallback). Returns false when nothing was consumed this Present.
    bool PrepareOpenXrEyeSurfacesForRead(const OpenXrPendingPublish& pend);
    bool EnsureMcRing(IDirect3DDevice9* device);
    void ReleaseMcRing();
    bool PublishMcRingBand(const OpenXrPendingPublish& pend);
    bool QueueMcMatFunctor(CFunctor* functor, const char* failTag);
    void McPauseHudBeginOnMatThread();
    void McPauseHudEndOnMatThread();
    void BindOpenXrActionHandles();
    bool PublishOpenXrHudOverlay(uint32_t frameId);
    void HideOpenXrHudOverlay();
    void UpdateTracking();
    void ChooseEyeRenderSize();
    bool EnsurePrivateEyeSurfaces(IDirect3DDevice9* device);
    bool EnsureFrameCopySurface(IDirect3DDevice9* device, uint32_t width, uint32_t height);
    bool FillSharedTexture(IDirect3DSurface9* surface, SharedTextureHolder& holder);
    // DEBUG "Capture next pause": from the Pause press, the next published
    // eye pairs and menu-layer images go to VR/pausecap-*.bmp.
    std::atomic<int> m_PauseCapEyes{ 0 };
    std::atomic<int> m_PauseCapHud{ 0 };
    DWORD m_PauseCapStartMs = 0;
    IDirect3DSurface9* SubmitSurfaceForEye(IDirect3DSurface9* eye) const;
    void NoteMsaaEyeScene(IDirect3DSurface9* dst, bool copied);
    void ResolveMsaaEyesToSubmit(IDirect3DDevice9* device);
    void ApplyVulkanYFlip(vr::VRTextureBounds_t& bounds);
    void UpdateControllerTracking(const vr::TrackedDevicePose_t& hmdPose);
    void UpdateAutoMatQueueMode();
    void ApplyVrQualityOfLifeCvars();
    // Controller buzzes (src/vr_haptics.{h,cpp}): every call site names an event of the
    // one table; Buzz scales it (speed-scaled contacts, ramps), BuzzLater queues a second
    // tick, PumpHaptics sends due ones (game + ProcessInput threads both call it).
    void Buzz(bmvr::haptics::Ev ev, vr::ETrackedControllerRole hand, float ampScale = 1.f, float msScale = 1.f, float hzOverride = 0.f);
    void BuzzLater(DWORD delayMs, bmvr::haptics::Ev ev, vr::ETrackedControllerRole hand, float ampScale = 1.f, float msScale = 1.f);
    void PumpHaptics();
    // The gun in the hand's shot, on the gun hand + the support hand on the gun.
    void BuzzShot(float ampScale = 1.f);
    bmvr::haptics::Ev ShotEvent() const;
    // Last-shot / empty-trigger buzz patterns (LastShotHaptic, DryFireHaptic).
    void StartLastShotHaptic();
    void StartDryFireHaptic();
    // Weapon wheel: the hovered weapon has no ammo at all (the game would
    // refuse the switch). Two short pulses on the wheel hand.
    void StartDenyHaptic();
    void RefuseHaptic(vr::ETrackedControllerRole hand);   // "no": an item there is no room for
    // Reload feel (user, 2026-11-18: "doable by touch"): distinct patterns,
    // felt in both hands where the gun takes something in.
    enum class ReloadFeel { Seat, ShellIn, Chamber, PinTaken, PinPulled, Pump, Slap };
    void ReloadHaptic(ReloadFeel feel);
    // Debug tab HAPTIC TEST (user 2026-12-14): what does the PSVR2 through SteamVR do with
    // frequency, short lengths and amplitude? kind: 0 buzz once, 1 your buzz then a
    // shotgun shot (from the table), 2 strength steps, 3 length steps, 4 frequency steps.
    // Sends straight to the helper (outside the gameplay limits, no menu check); steps logged.
    void StartHapticTest(int kind);
    void PumpHapticTest();
    void UpdateViewmodelNumpadAdjust(bool paused);
    void SyncHeldWeaponAngleRows();
    void ResolveWeaponViewmodelPose(float& ox, float& oy, float& oz, float& ax, float& ay, float& az) const;
    void ApplyViewmodelNumpadExtras(float& ox, float& oy, float& oz, float& ax, float& ay, float& az) const;
    void DrawHandHud(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h,
        bool leftOk, const Vector& leftOrigin, const QAngle& leftAng,
        bool rightOk, const Vector& rightOrigin, const QAngle& rightAng,
        const Vector& eyeOrig, const Vector& fwd, const Vector& right, const Vector& up, bool showHealth, bool showAmmo);
    // The HUD inside the wrists (vr_wrist_hud.cpp), behind what is nearer in the eye's scene depth (null: over everything).
    // Out: which parts it took over.
    void DrawWristHud(IDirect3DDevice9* device, const EyeProjection& ep, IDirect3DSurface9* sceneDepth, float zNear, float zFar, bool& healthDrawn, bool& ammoDrawn);
    static void ReleaseWristHudGpu();
    // Red eye-edge flash when health/armor drop (the flat HUD's damage
    // indicator is never drawn in the eyes). Sampled once per frame on eye 1.
    void UpdateDamageFlash(int stereoEye);
    void DrawDamageFlash(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h);
    int m_DmgLastHealth = -1;
    int m_DmgLastArmor = -1;
    float m_DmgFlashLevel = 0.f;
    double m_DmgFlashStartMs = 0.0;
    bool m_DmgMapLoaded = false;        // LevelInit since the last gameplay sample: longer settle
    double m_DmgLoadSettleUntilMs = 0.0; // after a map load; kept over the map-start pause
    double m_DmgSettleUntilMs = 0.0;   // drops before this only move the baseline (just back in gameplay)
    void RefreshActiveWeaponModel();
    void ToggleEmptyHands();
    // Hands empty with the active weapon kept (the right-stick tap / wheel holster state); the
    // active weapon is remembered for going back.
    void EnterEmptyHands(const char* why);
    // AutoSwitchEmpty off: a throwable the game wanted to switch away from (out of ammo,
    // Hooks::s_EmptySwitchRefusedTick) goes to empty hands; the RPG stays in the hand.
    void UpdateEmptyAutoSwitch();
    // Every weapon switch the mod queues for CreateMove goes through these two: the server holds
    // the old weapon until that command ran, and UpdateEmptyAutoSwitch waits for it meanwhile.
    void DrawWeapon(int entityIndex);
    void UpdateDrawWait();
    void QueueWeaponSelect(int entityIndex);
public:
    // Frag, satchel, tripmine or snark in the player's inventory (entity index).
    bool IsThrowableEntity(int entityIndex);
private:
    void QueueWeaponCycle(int dir);
    void Recenter(const char* why);
    // Numbered mark in bmvr_log.txt (developer gesture "Mark log"), plus debug history dumps.
    // verdict (Mark yes / Mark no gestures): "YES" / "NO", tagged on the mark line and toast.
    void MarkLog(const char* why, const char* verdict = nullptr);
    // Head position only (turn direction kept): AutoRecenterOnResume.
    void RecenterPosition(const char* why);
    void RefreshHeldWeaponState();
    void ApplyViewmodelBasisOffsets();
    void ApplyTwoHandWeaponAim();
    float LeftSupportGripValue() const;
    // The off hand's Use button takes gun parts as its grip does (user 2026-12-28). True: this press is the gun's, not the game's Use.
    bool UseTakesGunPart(bool pressed);
    // The off hand's trigger, 0..1 (raw OpenXR, else its action).
    float OffHandTriggerValue() const;
    bool UpdateShoulderGestures(bool paused);
    // Body frame for the grab zones (shoulders, hips, ammo pouch): a body yaw
    // that only follows the head on sustained or large turns, and a point
    // where the eyes would be with the head straight over the neck. With
    // g_GestureBodyFrame off: the headset itself (the old head-locked zones).
    // Boxes, per hand: HipCrossLeft = right hand above the left hip, HipAmmo =
    // left hand at the left hip, HipCrossRight = left hand above the right hip.
    enum class GestureZone { ShoulderLeft, ShoulderRight, HipRight, HipCrossLeft, HipAmmo, HipCrossRight, AmmoWideLeft, AmmoWideRight };
    void UpdateBodyFrame();
    // Walk direction "Body" (bmvr::g_WalkDirection 1): estimated body yaw, tracking space.
    void UpdateWalkBodyYaw();
public:
    // Yaw stick forward walks along (bmvr::g_WalkDirection), world degrees; headYaw = GetViewAngle().y.
    float WalkYaw(float headYaw) const;
private:
    std::atomic<float> m_WalkBodyYawDeg{ 0.f };
    // Walk direction "Turn only": head yaw (tracking space) at the first latch,
    // at each explicit Recenter and when a load re-aims the view (ResetWalkTurnRef);
    // pause-close / level re-latches keep it.
    float m_WalkTurnRefYawDeg = 0.f;
    bool m_WalkTurnRefPending = true;
    void ResetWalkTurnRef(float headYaw);
    bool HandInGestureZone(const Vector& hand, GestureZone zone, float growM = 0.f) const;
    // A grab box in metres: side (-1 left, +1 right), along (back..front),
    // height (lo..hi) and lateral toward its side (latLo..latHi), with the
    // hip height and the slot's dragged offset applied.
    struct GestureBox { float side, back, front, lo, hi, latLo, latHi; };
    GestureBox GestureBoxMeters(GestureZone zone) const;
    static int GestureZoneSlot(GestureZone zone);
    bool SlotGestureZone(int zone, bool offHand, GestureZone& out) const;
    bool ForeheadFrame(Vector& origin, Vector& fwd, Vector& right) const;
    GestureBox ForeheadBoxMeters() const;
    bool PointInSlotZone(const Vector& pos, int zone, bool offHand, float growM = 0.f) const;
    // Signed metres from pos to that hand's box of the slot (outside: the
    // distance; inside: minus the depth to the nearest wall). False = no box.
    bool SlotZoneDistance(const Vector& pos, int zone, bool offHand, float& dist) const;
    // That hand has something set in the slot (the off hand's Ammo only
    // with manual reloads on).
    static bool SlotAssigned(int zone, bool offHand);
    // GESTURES tab: grab a zone with either grip and move it (user 2026-11-30).
    struct ZoneDrag
    {
        int hand = -1;          // physical hand dragging (0 left, 1 right), -1 none
        int zone = -1;          // bmvr::GestureZoneId
        bool offHand = true;    // whose box was taken (the off hand's or the gun hand's)
        Vector startPos{};      // tracking space
        Vector fwd{ 1.f, 0.f, 0.f }, right{ 0.f, -1.f, 0.f };   // forehead frame at the grab
        float startCm[3]{};
        bool gripDown[2]{ true, true };   // a grip held when the tab opens must be let go first
    };
    ZoneDrag m_ZoneDrag;
    void UpdateGestureZoneDrag(bool tabShown);
    // The grab zones as orange holograms around the body (GESTURES tab).
    void DrawGestureZoneHolograms(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h,
        const Vector& eyeOrig, const Vector& fwd, const Vector& right, const Vector& up);
    // Hand in that slot's zone (bmvr::GestureZoneId); the left hand's forehead
    // zone is head-framed. No setting / tracking checks.
    bool LeftHandInSlotZone(int zone, float growM = 0.f) const;
    bool RightHandInSlotZone(int zone, float growM = 0.f) const;
    // Left hand in a zone whose left-hand slot is Ammo (manual-reload pouch).
    bool LeftHandInAmmoZone() const;
    void ZoneCoords(const Vector& hand, float& along, float& lateral, float& height) const;
    bool m_BodyFrameValid = false;
    float m_BodyYawDeg = 0.f;          // tracking space, degrees (atan2 of Source y, x)
    float m_BodyHeadYawDeg = 0.f;      // head yaw from the looking-down-safe estimate
    Vector m_ZoneOrigin{};             // tracking space, Source units
    Vector m_ZoneFwd{ 1.f, 0.f, 0.f };
    Vector m_ZoneRight{ 0.f, -1.f, 0.f };
    bool ResolveOffhandGripLocal(float& gx, float& gy, float& gz) const;
    bool m_TwoHandActive = false;
    Vector m_TwoHandRestF{}, m_TwoHandRestU{};   // the gun in the hand's frame as it came to rest
    bool m_TwoHandResting = false;   // m_TwoHandActive without a squeeze (g_PistolAutoGrip)
    // Debug tab "Show grip zones": the support-hand grab zones as boxes in
    // tracking space (8 corners each), written by ApplyTwoHandWeaponAim, drawn
    // by DrawIndependentHandMarkers. Box 1 = pistol under-grip spot.
    struct GripZoneDebug
    {
        bool valid = false;
        int count = 0;
        Vector corners[2][8]{};
        bool inZone = false;    // support hand inside a grab zone
        bool held = false;      // two-hand grip active
    };
    GripZoneDebug m_GripZoneDbg;
    mutable std::mutex m_GripZoneDbgMutex;
    CollisionDebug m_CollisionDbg;
    mutable std::mutex m_CollisionDbgMutex;
    void StoreCollisionDebug(const CollisionDebug& d, const Vector& body);
    // Its extra traces: every frame only while something shows them, else a few times a second (snapshots, captures).
    bool CollisionDebugDue(DWORD& lastMs) const;
    DWORD m_CollisionDbgDueMs[3]{};   // gun / crowbar, free left, free right hand
    std::string CollisionDebugText() const;   // "collision ..." + "collision_sweep ..." lines of the newest update
    static void LogCollisionLines(const std::string& prefix, const std::string& text);
    std::atomic<bool> m_UseGripsGun{ false };      // the off hand's Use button is down on a gun part (UseTakesGunPart)
    std::atomic<bool> m_SqueezeTakesGrip{ false }; // a squeeze now takes the support grip (ApplyTwoHandWeaponAim)
    bool m_SqueezeTakesPart = false;               // or the slide / handle / seated magazine (UpdateMagReload, as Use: game thread)
    std::atomic<bool> m_SupportNearGun{ false };   // support hand at the gun (ApplyTwoHandWeaponAim)
    bool m_TwoHandGripWasDown = false;   // TwoHandGripToggle press edge
    bool m_OffhandGripBoneValid = false;
    float m_OffhandGripGx = 0.f;
    float m_OffhandGripGy = 0.f;
    float m_OffhandGripGz = 0.f;
    float m_TwoHandGrabGx = 0.f;
    float m_TwoHandGrabGy = 0.f;
    float m_TwoHandGrabGz = 0.f;
    Vector m_TwoHandDrawPos{};
    QAngle m_TwoHandDrawAng{};
    bool m_TwoHandDrawValid = false;
    bool m_TwoHandDrawPhysicalLeft = true;
    // The glove's grip spot in the gun's frame (finishDraw), so ApplyGunWeight
    // can put it back on the drawn gun; false while it still travels onto it.
    Vector m_TwoHandDrawLocal{};
    bool m_TwoHandDrawLatched = false;
    // The gun hand's grip as the point the gun turns about (vr_gun_pivot.h). World axes, set by ApplyViewmodelBasisOffsets:
    // the grip from the aim point (zero = row off, or a controller whose grip is the aim point), the gun's basis as the
    // controller alone gives it, and the move that is in m_RightControllerPosAbs already (tracking space).
    Vector m_GunPivotGrip{};
    Vector m_GunPivotFrom[3]{};
    Vector m_GunPivotShift{};
    Vector GunPivotShiftWorld(const Vector& f, const Vector& r, const Vector& u) const
    {
        const Vector to[3] = { f, r, u };
        return bmvr::gunpivot::Shift(m_GunPivotGrip, m_GunPivotFrom, to);
    }
    bmvr::stock::Filter<Vector> m_Stock;      // virtual stock, tracking space (vr_virtual_stock.h)
    long long m_StockLastUs = 0;
    Vector m_TwoHandSmoothF{};
    Vector m_TwoHandSmoothU{};
    bool m_TwoHandSmoothValid = false;
    // ApplyTwoHandWeaponAim (long guns): gun basis before / after the two-hand
    // aim, for TwoHandGunHudAngles.
    Vector m_TwoHandHudFrom[3]{};
    Vector m_TwoHandHudTo[3]{};
    Vector m_TwoHandHudShift{};   // world, added to the gun-hand controller position
    bool m_TwoHandHudValid = false;
    // Viewmodel clip state (NoteViewmodelLowerState) + stock off-hand fingers.
    std::atomic<int> m_VmLowerState{ kVmLowerOther };
    std::atomic<const void*> m_VmLowerHdr{ nullptr };
    std::atomic<ULONGLONG> m_VmLowerIdleSinceMs{ 0 };
    mutable std::mutex m_StockFingersMutex;
    float m_StockFingers[15][12]{};
    const void* m_StockFingersHdr = nullptr;
    int m_AutoMatQueueModeLastRequested = -999;
    std::chrono::steady_clock::time_point m_AutoMatQueueModeLastCmdTime{};
    bool m_VrCvarsApplied = false;
    bool m_Hl2vrMsaaCvarReady = false;
    bool m_LastCanRenderScene = true;
    DWORD m_EyeResizeSettleMs = 0;
    DWORD m_LastCompositorReclaimMs = 0;
    uint32_t m_MatQueueOkPresents = 0;
    IDirect3DQuery9* m_BlitEventQuery = nullptr;
    // Persistent D3DSBT_ALL block for DrawIndependentHandMarkers (was a
    // CreateStateBlock + Capture + Apply + Release per eye per frame).
    IDirect3DStateBlock9* m_HandEngineStateBlock = nullptr;
    UINT KnownWindowWidth() const;
    UINT KnownWindowHeight() const;
    static bool ResolveSurfaceSize(IDirect3DSurface9* surf, UINT& w, UINT& h, D3DSURFACE_DESC* outDesc = nullptr);

    IDirect3DTexture9* m_D9McRingTexture = nullptr;
    IDirect3DSurface9* m_D9McRingSurface = nullptr;
    IDirect3DSurface9* m_D9McRingDepth = nullptr;
    L4D2VROpenXrSharedTextureDesc m_OpenXrMcRingDesc{};
    L4D2VROpenXrPoseDesc m_McPoses[3]{};
    uint32_t m_McFrame = 0;
    std::atomic<DWORD> m_McRecordThreadId{ 0 };
    bool m_McRingReady = false;
    std::mutex m_OpenXrPublishMutex;
    IDirect3DSurface9* m_StereoEyeBlitDest = nullptr;
    bool m_StereoEyeBlitActive = false;
    bool m_EyeMsaaAllocFailed = false;
    bool m_LeftEyeMsaaHasScene = false;
    bool m_RightEyeMsaaHasScene = false;
    bool m_StereoRedirectedToEye = false;
    bool m_EngineHudRtPushed = false;
    bool m_VguiPaintActive = false;
    bool m_RedirectHudRt = false;
    mutable int m_HudInsetX = 0;
    mutable int m_HudInsetY = 0;
    mutable int m_HudInsetW = 0;
    mutable int m_HudInsetH = 0;
    Vector m_PrevControllerPosAbs{};
    QAngle m_PrevControllerAngAbs{};
    DWORD m_PrevControllerTick = 0;
    DWORD m_MeleeAttackUntilMs = 0;
    DWORD m_MeleeNextSwingMs = 0;
    DWORD m_PrevMeleeSampleMs = 0;
    bool m_PerformingMelee = false;
    bool m_MeleeNewSwing = true;
    void* m_MeleeHitEntity = nullptr;
    Vector m_MeleeTraceOrigin{};
    std::atomic<unsigned> m_FreeBarMask{0};   // bit 2 equipped, bits 0/1 hands
    struct FreeBar {
        unsigned epoch = 0;
        // active: simulated here. Otherwise the crowbar is drawn in the gun hand as the game's own weapon.
        bool active = false, down[2]{}, held[2]{};
        bool sticky[2]{};          // held with an open hand
        bool gripped = false;      // not active: the gun hand's grip was squeezed since the crowbar is in it
        DWORD partMs = 0;          // one of two hands opened then: the other one opening with it drops the bar
        int lead = 1, bone = -1;
        float at[2]{};
        Vector off[2]{};           // from the hand to its place on the bar, in the hand's frame
        int fly = -1;              // on its way to that hand
        DWORD flyMs = 0, flyDur = 0, stowMs = 0, sinceMs = 0, movedMs = 0, cameMs = 0;
        Vector flyCentre{}, flyAxis{}, flyFace{};
        Vector centre{}, axis{}, face{}, localAxis{}, localFace{}, velocity{};   // centre, axis, face: as drawn
        // Where the hands have it, past what it is held at (UpdateFreeBarWallBlock): hits, doors and pushes go by this one,
        // as the drawn weapon's go by the controller.
        Vector wantCentre{}, wantAxis{}, wantFace{};
        bool regrip = true;        // other hands on it since the last solid step
        DWORD tick = 0;
        LadderPin pin[2]{};
    } m_FreeBar;
    // The crowbar as the gun hand holds it when drawn, in that hand's frame (forward, right, up): the last settled one seen,
    // and before that one measured in the headset log (2026-12-31).
    struct BarHold { Vector centre{ 4.15f, -0.1f, 2.f }, axis{ 0.405f, -0.106f, 0.908f }, face{ 0.9f, 0.f, -0.4f }; } m_BarHold;
    std::atomic<bool> m_BarLit[2]{};       // by role, as m_PickupTarget: the lying crowbar is what the trigger takes
    std::atomic<bool> m_ItemAtHand[2]{};   // by role: an item or prop nearer to the hand than the crowbar, the grip takes that
    std::atomic<bool> m_BarNear[2]{};      // by physical hand: the crowbar is what the grip takes
    std::atomic<DWORD> m_BarLitMs[2]{};
    std::atomic<int> m_BarPull{ 0 };       // physical hand + 1 that called it
    std::atomic<int> m_BarStow{ 0 };       // zone + 1 it was let go of in
    std::atomic<bool> m_BarRecall{ false };
    int BarSlotAt(const Vector& pos) const;
    bool BarGrabFree(int h) const;   // that hand's squeeze may go to the crowbar
    bool BarInSight(const Vector& from, const Vector& to) const;
    // Which hand the crowbar is for (score of what else it is at, 1e9 = nothing): true = the crowbar, not that. Aimed at it goes
    // first like an item, but not before a prop (prop): one lying on or next to the crowbar could not be pointed at.
    bool BarWins(int h, const Vector& pos, const Vector& aim, const Vector& sight, float other, bool prop, bool& lit, float& nearness, float& gap);
    void StepFreeBar(const Vector& body);
    void DrawFreeBarAt(const Vector& centre, const Vector& axis, const Vector& face);
    bool m_SolidPoseFreeBar = false;   // m_SolidPose* is the free crowbar's (about its hold, not the controller)
    void BarBone(float* m) const;
    const LadderPin& CurrentBarPin(int h) const { return m_FreeBar.active ? m_FreeBar.pin[h] : m_BarPin[h]; }
    MeleeContact m_MeleeContact{};
    Vector m_DrawnCrowbarStartLocal{};
    Vector m_DrawnCrowbarTipLocal{};
    Vector m_DrawnCrowbarButtLocal{};
    // The claw at the head (bone z +10.5..13.5 sticks out to y -3.1, the bar
    // runs at y ~1.5): base on the bar, end at the claw tip.
    // The drawn right palm (R_Wrist + R_Middle1-3 average) relative to the
    // controller point, controller forward/right/up (NoteDrawnPalm).
    Vector m_DrawnPalmLocal{};
    Vector m_DrawnHandJoints[16]{};
    DWORD m_DrawnPalmMs = 0;
    Vector m_DrawnCrowbarHookBaseLocal{};
    Vector m_DrawnCrowbarHookTipLocal{};
    // The drawn bar's bone (crowbar_new) against the controller, in its forward/right/up: the bone's x y z axes
    // (with the drawn scale) and its origin. The collision parts (kCrowbarParts) are in that bone's frame.
    Vector m_DrawnCrowbarBone[4]{};
    DWORD m_DrawnCrowbarMs = 0;
    QAngle m_MeleeBladeAngles{};
    bool m_MeleeBladeAnglesValid = false;
    Vector m_CrowbarPrevTipLocal{};
    // Strike points at the last motion sample (UpdateCrowbarMelee), body/yaw
    // local like m_CrowbarPrevTipLocal: bar tip, bar middle, claw end.
    Vector m_CrowbarPrevStrikeLocal[3]{};
    bool m_CrowbarPrevStrikeValid = false;
    // Hand throw (vr_crowbar.cpp): one sample per new controller pose of the
    // weapon hand's grip, in tracking space (Source units, before the
    // stick-turn yaw), so walking and turning add nothing. poseT is the
    // runtime's pose time (velocity is differenced on it, not on when the
    // game happened to read the pose); t is the arrival time on the
    // steady clock, which the trigger release is compared against.
    struct ThrowSample { double t; double poseT; Vector local; };
    // 90-120 poses/s: 512 is over 4 s.
    static constexpr int kThrowSamples = 512;
    double m_ThrowReleaseT = 0.0;               // trigger let go (IN_ATTACK 1 -> 0)
    // Snark: the real trigger release, set by UpdateSnarkThrow; the pulsed
    // IN_ATTACK that follows must not move it (until this steady-clock time).
    double m_ThrowReleaseLockUntil = 0.0;
    double m_ThrowPressT = 0.0;                 // pin pulled (IN_ATTACK 0 -> 1)
    bool m_ThrowAttackHeld = false;
    ThrowSample m_ThrowSamples[kThrowSamples]{};
    int m_ThrowSampleNext = 0;
    int64_t m_ThrowLastPoseNs = 0;
    int m_ThrowSampleHand = -1;                  // physical hand of the samples (1 = left); a switch clears them
    Vector m_ThrowLastLocal{};
    Vector m_ThrowHandWorld{};
    Vector m_ThrowBodyWorld{};
    Vector m_ThrowReleaseOffset{};               // hand - body at the trigger release
    bool m_ThrowHandValid = false;
    DWORD m_CrowbarLastMotionCheckMs = 0;
    DWORD m_CrowbarNextAttackMs = 0;
    std::atomic<unsigned> m_ManualReadySeq{ 0 };
    std::atomic<unsigned> m_MeleeHitSeq{ 0 };
    DWORD m_CrowbarNextSwingSoundMs = 0;
    void* m_PhysicalCrowbarModel = nullptr;
    int m_PhysicalCrowbarLoadTries = 0;
    // Gun lowering turn, read under m_ControllerMutex: axis in the raw gun
    // basis (forward, right, up), so a body turn between the update and the
    // draw cannot tilt it; degrees about it.
    Vector m_GunLowerAxis{};
    float m_GunLowerDeg = 0.f;
    float m_CrowbarTravel[2]{};   // bmvr_propwatch: way the tip went since its last line: controller, drawn
    Vector m_GunLowerShift{};      // tracking space, after the turn
    float m_GunLowerAmount = 0.f;  // 0 = raw .. 1 = fully lowered (eased, input thread)
    bool m_GunWallTouching = false;
    bool m_TripmineAimValid = false; // UpdateTripmineAim, under m_ControllerMutex
    QAngle m_TripmineAim{};
    float m_GunWallLastPulseDepth = 0.f;
    DWORD m_GunWallLastPulseMs = 0;
    DWORD m_GunWallClearSinceMs = 0;
    Vector m_GunWallPrevGrip{};
    DWORD m_GunWallPrevMs = 0;
    Vector m_AimCrosshairWorld{};
    bool m_AimCrosshairValid = false;
    bool m_AimBeamValid = false;
    int m_AimUpdateStage = 0;   // UpdateAimCrosshair: last stage reached (laser dropout log)
    bool m_AimBeamHit = false;
    bool m_AimHiddenByScope = false;   // UpdateAimCrosshair: the scope picture is up
    Vector m_AimBeamLocal{};          // muzzle in the gun model frame (fwd, right, up)
    bool m_AimBeamLocalValid = false;
    std::string m_AimBeamLocalKey;
    std::atomic<bool> m_ViewmodelBeamHidden{ false };
    Vector m_DrawnMuzzleLocal{};
    bool m_DrawnMuzzleLocalValid = false;
    std::string m_DrawnMuzzleLocalKey;
    float m_AimShootAlong = 0.f;      // shot origin along the aim from the controller
    float m_AimHitDist = 0.f;         // shot origin -> marker
    bool m_HasHevSuit = true;
    bool m_WearingHevSuit = true;
    bool m_ScopeZoomActive = false;
    bool m_CrossbowZoomLatched = false;
    float m_ZoomSmoothPitch = 0.f;
    float m_ZoomSmoothYaw = 0.f;
    float m_ZoomSmoothRoll = 0.f;
    bool m_ZoomSmoothValid = false;
    double m_ZoomSmoothMs = 0.0;
    // Laser direction at zoom start, in head-local coordinates (forward,
    // right, up). While zoomed the view keeps this offset from the head, so
    // the scope opens on the spot the laser marked and the head still steers.
    Vector m_ScopeAimLocal{ 1.f, 0.f, 0.f };
    bool m_ScopeAimLocalValid = false;
    // ScopeFollowsGun: smoothed world-space aim direction the zoomed view
    // looks along (updated with UpdateScopeAimOffset).
    Vector m_ScopeGunDir{ 1.f, 0.f, 0.f };
    bool m_ScopeGunDirValid = false;
    // ScopeRaiseToZoom: crossbow raised to the face (with hysteresis); alt-fire
    // is held while it is.
    bool m_ScopeRaised = false;
    double m_ScopeGunDirMs = 0.0;
    float m_EngineViewFov = 0.f;
    float m_EngineRestFov = 0.f;
    bool m_EngineZoomOutRamp = false;
    int m_EngineFovRiseFrames = 0;
    float m_EngineFovStableValue = 0.f;
    ULONGLONG m_EngineFovStableSinceMs = 0;
    bool m_SawEngineZoomFov = false;
    // Last tick alt-fire was held (NoteEngineScopeFov's zoom-on gate).
    ULONGLONG m_EngineZoomAltFireMs = 0;
    bool m_RpgLaserLatched = false;
    bool m_RpgLaserActive = false;
    Vector m_RpgLaserWorld{};
    bool m_RpgLaserPointValid = false;
    // Game's m_bLaserOn for the held RPG: flat draws rotating red lines
    // around the crosshair while it is set; VR draws them at the laser point.
    bool m_RpgLockRing = false;
    QAngle m_LastFireAim{};
    bool m_HasLastFireAim = false;
    void DrawAimCrosshair(IDirect3DDevice9* device, float sx, float sy, UINT h) const;
    // depth: z-buffer value (0 = in front of everything).
    void DrawAimDot(IDirect3DDevice9* device, float sx, float sy, float radiusPx, float depth = 0.f, bool rim = true) const;
    void DrawRpgLockRing(IDirect3DDevice9* device, float sx, float sy, UINT h) const;
    DWORD m_WeaponActionAnimUntilMs = 0;
    int m_LatchedViewmodelIdleSeq = -1;
    bool m_CrouchToggled = false;
    bool m_SprintLatched = false;
    bool m_SprintMapToggle = true;   // button map: last sprint action pressed was "Sprint toggle"
    bool m_HudOverlayReady = false;
    bool m_HudOverlayCreateAttempted = false;
    IDirect3DSurface9* m_PauseHudPrevRt = nullptr;
    IDirect3DSurface9* m_PauseHudPrevDs = nullptr;
    D3DVIEWPORT9 m_PauseHudPrevVp{};
    DWORD m_PauseHudPrevColorWrite = 0xF;
    bool m_PauseHudColorWriteSaved = false;
    bool m_PauseHudRtSaved = false;
    bool m_HudOverlayHasImage = false;
    std::atomic<int> m_HudPaintedKind{ 0 };
    int m_HudPublishedKind = -1;
    bool m_OpenXrHudOverlayPublished = false;
    std::atomic<bool> m_HudPaintedThisFrame{ false };
    bool m_MenuTriggerWasDown = false;
    bool m_MenuTriggerLatch = false;   // MenuTriggerClickHeld state, menu and gameplay
    bool m_MenuCursorValid = false;
    bool m_MenuCursorSmoothValid = false;
    MenuPointerClock m_MenuPointerClock;
    float m_MenuCursorSmoothX = 0.f;
    float m_MenuCursorSmoothY = 0.f;
    int m_MenuCursorX = 0;
    int m_MenuCursorY = 0;
    DWORD m_PauseButtonOpenMs = 0;   // pause menu's VR button clicked: open the panel once the menu is gone
    double m_MenuCursorSmoothMs = 0.0;
    bool m_MenuPointerLastValid = false;
    // Pointer moving (last change past the dead zone < 0.2 s ago): no dead zone.
    double m_MenuPointerMoveMs = 0.0;
    float m_MenuPointerLastPos[3]{};
    float m_MenuPointerLastDir[3]{};
    bool m_MenuPanelPoseValid = false;
    uint32_t m_MenuOverlayEpoch = 0;
    L4D2VROpenXrPoseDesc m_MenuPanelPose{};
    Vector m_MenuPanelFwd{};
    // Menu re-anchor while open: head moved away from the latch point / turned
    // > 90 deg off the panel since this tick (0 = not pending).
    DWORD m_MenuPanelMovedSinceMs = 0;
    DWORD m_MenuPanelHeightSinceMs = 0;   // eye height off the panel's by > 12 cm since
    DWORD m_MenuPanelTurnedSinceMs = 0;
    bool m_MenuPanelRoomFront = false;
    Vector m_MenuPanelRight{};
    Vector m_MenuPanelUp{};
    HWND m_MenuCursorHwnd = nullptr;
public:
    // dGetCursorPos answers with the VR pointer / the real cursor (click log).
    std::atomic<long> m_CursorHookHits{ 0 };
    std::atomic<long> m_CursorHookPass{ 0 };
    std::atomic<long> m_CursorHookHitsSec{ 0 };
    std::atomic<long> m_CursorHookPassSec{ 0 };
    std::atomic<bool> m_MenuPanelUpForCursor{ false };
private:
    DWORD m_MenuCursorLiveMs = 0;   // last frame the VR pointer hit the menu
    // Click point (after the rewind) the GetCursorPos hook reports until
    // m_MenuClickHoldUntilMs, so VGUI's press/release see where we clicked.
    static constexpr DWORD kMenuClickHoldMs = 150;
    std::atomic<DWORD> m_MenuClickHoldUntilMs{ 0 };
    // Screen points for the GetCursorPos hook, packed x/y so one atomic load
    // never mixes two frames.
    std::atomic<uint64_t> m_MenuCursorScreen{ 0 };
    std::atomic<uint64_t> m_MenuClickHoldScreen{ 0 };
    static uint64_t PackScreenPoint(const POINT& p)
    {
        return (static_cast<uint64_t>(static_cast<uint32_t>(p.x)) << 32) | static_cast<uint32_t>(p.y);
    }
    static POINT UnpackScreenPoint(uint64_t v)
    {
        return POINT{ static_cast<LONG>(static_cast<int32_t>(v >> 32)), static_cast<LONG>(static_cast<int32_t>(v & 0xffffffffu)) };
    }
    bool m_WorldVguiTriggerWasDown = false;
    bool m_WorldVguiSuppressAttack = false;
    bool m_WeaponMenuOpen = false;
    bool m_WeaponMenuClickHeld = false;
    bool m_WeaponMenuOpenedThisHold = false;
    bool m_WeaponMenuLatched = false;
    bool m_EmptyHands = false;
    unsigned long m_DrawWaitMs = 0;       // DrawWeapon: hands still empty until the new gun is there (GetTickCount, 0 = no)
    C_BaseEntity* m_DrawWaitFrom = nullptr;
    std::string m_DrawWaitModel;
    int m_SwitchTarget = 0;               // last queued switch: entity index, -1 = next / previous
    unsigned long m_SwitchQueuedTick = 0; // GetTickCount of it
    // Pickup stays on the hand that pressed Use until drop. Vanilla is a
    // Use-toggle, so release has to pulse a second press to drop.
    // Local player has FL_ONTRAIN (driving a func_tracktrain from its controls).
    // The game lets go of the controls on a second Use, any IN_MOVELEFT/RIGHT
    // or leaving the ground, so the mod must not send a drop pulse or a
    // sideways bit from a slightly tilted stick meanwhile.
    bool m_OnTrainControls = false;
    bool m_GrabLatched = false;
    bool m_GrabHandLeft = false;
    bool m_LastGrabHandLeft = true;
    bool m_GrabHoldingPhysics = false;
    bool m_GrabUseEntityHeld = false;
    // G-Man gesture: the map's G-Man model indexes are looked up a few
    // times right after map start; maps without one never scan entities.
    // On his maps the entity list is rescanned at most once a second and
    // only the cached entities are checked per frame.
    void UpdateGmanGesture();
    void ScanMapForGman(std::string lump, int rc);   // rc: ReadMapEntityLump result
    int m_GmanModelIndex[2] = { -1, -1 };
    int m_GmanMapState = 0;            // 0 unknown, 1 has a G-Man, 2 none
    int m_GmanMapChecks = 0;
    // From the map's entity lump at LevelInit: 1 lists an npc_gman (placed or
    // a template spawned later), 0 does not, -1 not read (old 10-try check).
    int m_GmanMapListed = -1;
    DWORD m_GmanMapCheckMs = 0;
    DWORD m_GmanScanMs = 0;
    int m_GmanEntities[4] = {};
    int m_GmanEntityCount = 0;
    unsigned m_GmanLoadEpoch = 0;      // m_LoadEpoch the model indexes belong to
    std::atomic<bool> m_GmanGestureActive{ false };
    std::atomic<bool> m_BlueShiftMap{ false };
    std::atomic<bool> m_GameArmsShown{ false };
    std::atomic<ULONGLONG> m_GameArmsDrawnMs{ 0 };
    std::atomic<float> m_GameArmsViewDist{ -1.f }; // arms origin to the drawing pass's view, -1 unknown
    bool m_GameArmsNoCamera = false; // drawn without a scene camera (logged, VR hands kept)
    bool m_OnGun = false;
    int m_GunPropIndex = 0;
    // Hands gripping a mounted gun's handles (bit 0 left, 1 right, physical controllers; PhysicalValveStep).
    std::atomic<int> m_GunPins{0};
    bool m_GunAimBaseValid = false;
    int m_GunAimHands = 0;
    QAngle m_GunHandBase{};
    QAngle m_GunBarrelBase{};
    QAngle m_GunLastAim{};
    bool m_UseWasHeld = false;
    double m_UseDropGapUntilMs = 0.0;
    double m_UseDropPulseUntilMs = 0.0;
    double m_UseHeldSinceMs = 0.0;
    uint64_t m_UsePressTick = 0;
    std::atomic<uint64_t> m_GrabControllerSeenTick{ 0 };
    double m_UseDropClassifyUntilMs = 0.0;
    double m_UseDropSettleUntilMs = 0.0;
    int m_UseDropRetries = 0;
    // Use release / end of the last drop pulse (GetTickCount64).
    uint64_t m_UseReleaseTick = 0;
    bool m_UseFireHeld = false;
    uint64_t m_UseDropPulseEndTick = 0;
    // True while inventory has a weapon and empty-hands is not selected.
    // Sampled on the game thread for right-glove visibility.
    bool m_HasHeldWeapon = false;
    // The game holstered the active weapon for a Use pickup
    // (CPlayerPickupController::Init: the weapon entity is EF_NODRAW until
    // the drop deploys it again; the viewmodel is not drawn meanwhile). The
    // gun's own hand goes with it, so the right glove draws instead (user
    // 2026-12-07: carrying with the left hand made the right hand vanish).
    // Game thread, with m_HasHeldWeapon.
    bool m_GunHolsteredForCarry = false;
    DWORD m_WeaponMenuClickStartMs = 0;
    int m_WeaponMenuHover = -1;
    uint32_t m_PrevHeldButtons = 0;
    std::atomic<bool> m_TriggerBeforeMagFilter{ false };
    bool m_PrevTriggerBeforeMagFilter = false;
    int m_WeaponMenuCount = 0;
    Vector m_WeaponMenuOrigin{};
    Vector m_WeaponMenuFwd{};
    Vector m_WeaponMenuRight{};
    Vector m_WeaponMenuUp{};
    Vector m_WeaponMenuLatchBody{};
    Vector m_WeaponMenuLatchWorld{};
    Vector m_WeaponMenuLatchDelta{};
    Vector m_WeaponMenuLatchHandDelta{};
    Vector m_WeaponMenuLatchFwd{};
    Vector m_WeaponMenuLatchRight{};
    Vector m_WeaponMenuLatchUp{};
    Vector m_WeaponMenuLatchBillboardFwd{};
    Vector m_WeaponMenuLatchBillboardRight{};
    Vector m_WeaponMenuLatchBillboardUp{};
    float m_WeaponMenuLatchYaw = 0.f;
    float m_WeaponMenuHandX = 0.f;
    float m_WeaponMenuHandY = 0.f;
    int m_WeaponMenuPrevEntity = 0;
    int m_WeaponMenuPrevKind = 0;
    struct WeaponMenuSlot
    {
        int entityIndex = 0;
        int kind = 0;
        int hudSlot = 0;
        int hudPos = 0;
        float planeX = 0.f;
        float planeY = 0.f;
        Vector center{};
        char label[16]{};
        bool equipped = false;
        bool emptyHand = false;
        bool dry = false;
        bool throwable = false;
        bool settingsGear = false;   // opens the VR settings panel on release
    };
    WeaponMenuSlot m_WeaponMenuSlots[20]{};
    int m_LastMuzzleFlashParity = -1;
    int m_LastFireClip = -1;
    unsigned long m_LastShotHapticMs = 0;   // GetTickCount of the last-shot pattern
    DWORD m_CrowbarHitHapticMs = 0;         // last crowbar hit buzz (the wall knock skips it)
    // One pulse to the helper with the safety limits (vr_haptics.h); a weaker pulse in the
    // same frame as a stronger one on that hand is dropped (one request slot per hand).
    void SendHaptic(vr::ETrackedControllerRole hand, float amp, float hz, float ms, const char* what, bool background = false);   // background: only while nothing else is felt, and it gives way at once
    void* m_LastFireWeapon = nullptr;
    bool m_StereoEyeBlitOk = false;
    int m_StereoEyeBlitRank = 0;
    uint32_t m_LastStereoBlitWidth = 0;
    uint32_t m_LastStereoBlitHeight = 0;
    bool m_LastEyeBlitWasWindowCrop = false;
};
