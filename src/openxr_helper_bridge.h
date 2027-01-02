#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "openxr_bridge_protocol.h"

struct OpenXrHelperLaunchConfig
{
    bool enabled = true;  // the helper is the only VR path; OpenXRHelper= in old configs is ignored
    // -1 auto (Oculus/Meta OpenXR), 0 off, 1 on.
    int swapProjectionEyes = -1;
    bool swapProjectionViewOrder = false;
    bool mirrorProjectionHorizontal = false;
    bool swapGameEyeOrigins = false;
    bool disableQuadOverlays = false;
    uint32_t handTracking = 1;   // 0 never, 1 Index and Steam Frame, 2 every controller
    bool disableProjectionLayer = false;
    bool useSymmetricProjectionFov = false;
    bool gameRendersRuntimeFov = false;
    // Eye swapchains at the game eye size (1:1 copy, only the runtime
    // resamples) when the game supplies the FOV. false = recommended size.
    bool swapchainAtSourceSize = true;
    // OpenXRHelperDownsample=box: the helper box-filters the eye down to the
    // recommended swapchain size (wins over swapchainAtSourceSize). off = default.
    bool downsampleBox = false;
    bool useGameRenderPoseForProjection = true;
    int forceMonoProjectionEye = -1;
    int forceMonoProjectionView = -1;
    // -1 auto, 0 off (default — SteamVR was inverted with auto-on), 1 on.
    int flipSubmitY = 0;
    // 0 = run until the game process exits (L4D2VR config default after
    // 2026-06-24). A positive count is a helper self-test that then quits.
    uint32_t submitTestFrames = 0;
    uint32_t waitReadySeconds = 45;
};

OpenXrHelperLaunchConfig L4D2VR_ReadOpenXrHelperLaunchConfig();
bool L4D2VR_StartOpenXrHelper(const OpenXrHelperLaunchConfig& config);
bool L4D2VR_OpenXrHelperBridgeIsStarted();
bool L4D2VR_OpenXrHelperHasSubmittedFrame();
bool L4D2VR_ReadOpenXrHelperSubmittedFrames(uint32_t& submittedFrames);
// Helper blit progress (bridge v14): frame id being blitted and the last one
// whose blit finished on the GPU, plus a count of finished blits. False when
// the bridge is not mapped.
bool L4D2VR_ReadOpenXrHelperConsumedFrame(uint32_t& consuming, uint32_t& consumed, uint32_t& consumedCount);
bool L4D2VR_ReadOpenXrHmdPose(L4D2VROpenXrPoseDesc& pose, uint32_t* generation = nullptr);
// Room (STAGE) origin in the LOCAL app space (bridge v19). False when the
// helper has not published one or the runtime has no STAGE space.
bool L4D2VR_ReadOpenXrStagePose(L4D2VROpenXrPoseDesc& pose);
// The --log file the game started the helper with (empty before the start).
std::wstring L4D2VR_OpenXrHelperLogPath();
bool L4D2VR_ReadOpenXrRuntimeViewConfig(L4D2VROpenXrRuntimeViewConfigDesc& config, uint32_t* generation = nullptr);
bool L4D2VR_PeekOpenXrVisibilityMaskGeneration(uint32_t* generation);
bool L4D2VR_ReadOpenXrVisibilityMask(L4D2VROpenXrVisibilityMaskDesc& mask, uint32_t* generation = nullptr);
bool L4D2VR_ReadOpenXrInputState(L4D2VROpenXrInputStateDesc& inputState, uint32_t* generation = nullptr);
// Only the eye gaze block of the input state (cheap; any thread).
bool L4D2VR_ReadOpenXrEyeGaze(L4D2VROpenXrEyeGazeDesc& gaze);
void L4D2VR_PublishOpenXrGameRenderPose(const L4D2VROpenXrPoseDesc& pose);
void L4D2VR_PublishOpenXrHapticRequest(uint32_t handIndex, float durationSeconds, float frequency, float amplitude);
void L4D2VR_PublishOpenXrSharedTexture(uint32_t eyeIndex, const L4D2VROpenXrSharedTextureDesc& texture);
void L4D2VR_PublishOpenXrSharedTexturePair(
    const L4D2VROpenXrSharedTextureDesc& left,
    const L4D2VROpenXrSharedTextureDesc& right);
void L4D2VR_PublishOpenXrSharedTextureFrame(uint32_t frameId);
// "Mark log": the helper dumps its submit history into its own log.
void L4D2VR_RequestOpenXrHelperDebugMark(uint32_t seq);
// "Save last frames": the helper writes its ring of recent images to files.
void L4D2VR_RequestOpenXrHelperSaveFrames();
// Cap for the helper's wait for a pair landing just after its read (us, 0 = off).
// smoothingMode: headset smoothing, 0 off, 1 when slow, 2 always.
void L4D2VR_PublishOpenXrHelperReadWait(uint32_t capUs, bool stopBeforePickup, uint32_t phaseMode, uint32_t smoothingMode);
// The helper's side of it: every Nth refresh submitted, time between poses. False = off (or an old helper).
bool L4D2VR_ReadOpenXrHelperSmoothing(uint32_t& divisor, double& poseStepMs);
// The helper's floating LOADING letters: whether it has them, and show / hide.
bool L4D2VR_OpenXrHelperHasLoadingLetters();
void L4D2VR_SetOpenXrHelperLoading(bool on);
void L4D2VR_PublishOpenXrOverlay(uint32_t overlayIndex, const L4D2VROpenXrOverlayDesc& overlay);
void L4D2VR_PublishOpenXrOverlayFrame(uint32_t frameId);
void L4D2VR_PublishOpenXrMenuQuad(const L4D2VROpenXrMenuQuadDesc& menu);

// VRRuntimeBackend=fake (vr_fake_helper.cpp): runs the helper's side of the
// bridge in-process, and hands console commands from VR\cmd.txt to the game.
void L4D2VR_StartFakeOpenXrHelper(L4D2VROpenXrBridgeState* state, bool gameRendersRuntimeFov);
bool L4D2VR_FakeHelperPopCommand(char* out, size_t outSize);
// True once the fake VR runtime (headless harness only) has been started.
bool L4D2VR_FakeHelperActive();
