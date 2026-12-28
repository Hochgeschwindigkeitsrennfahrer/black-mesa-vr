#include "d3d9_device.h"

#include "d3d9_annotation.h"
#include "d3d9_common_texture.h"
#include "d3d9_interface.h"
#include "d3d9_swapchain.h"
#include "d3d9_caps.h"
#include "d3d9_util.h"
#include "d3d9_texture.h"
#include "d3d9_buffer.h"
#include "d3d9_vertex_declaration.h"
#include "d3d9_shader.h"
#include "d3d9_query.h"
#include "d3d9_stateblock.h"
#include "d3d9_monitor.h"
#include "d3d9_spec_constants.h"
#include "d3d9_names.h"
#include "d3d9_format_helpers.h"

#include "../dxvk/dxvk_adapter.h"
#include "../dxvk/dxvk_instance.h"

#include "../util/util_bit.h"
#include "../util/util_math.h"

#include "d3d9_initializer.h"

#include "L4D2VR/game.h"
#include "L4D2VR/vr.h"
#include "L4D2VR/sdk/sdk.h"
#include "d3d9_vr.h"
#include <intrin.h>
#include "bmvr_flags.h"
#include "vr_xen_fog.h"
#include "vr_sprite_face.h"
#include "vr_godrays.h"
#include "bmvr_prof.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#ifdef MSC_VER
#pragma fenv_access (on)
#endif

namespace {

    D3DMULTISAMPLE_TYPE MapToMultisampleType(int numSamples) {
        switch (numSamples) {
        case 16: return D3DMULTISAMPLE_16_SAMPLES;
        case 8:  return D3DMULTISAMPLE_8_SAMPLES;
        case 4:  return D3DMULTISAMPLE_4_SAMPLES;
        case 2:  return D3DMULTISAMPLE_2_SAMPLES;
        default: return D3DMULTISAMPLE_NONE;
        }
    }


}

// BMVR diagnostic: set by hooks.cpp while a pass trace is inside BM's
// deferred-light pass (_rt_gblightdiff); every draw is logged.
extern "C" volatile int g_BmvrD3dDrawTrace;
extern "C" volatile int g_BmvrFlashlightMatrixFix;
namespace bmvr { void Log(const char* fmt, ...); }


namespace {
  // Eye MSAA cost counters (per second): full resolves when a multisampled
  // texture is sampled, StretchRect resolves (same size) and MS blits (scaled).
  struct BmvrMsaaStats {
    uint32_t sampleResolves = 0, rectResolves = 0, rectBlits = 0, cachedCopies = 0, dirtyMarks = 0, retiredCopies = 0, retires = 0, depthStandIns = 0, depthResolves = 0, standInClears = 0, bindResolves = 0, rectCopies = 0, lastRate = 0, directScaled = 0;
    uint64_t pixels = 0;
    DWORD last = 0;
  } g_bmvrMsaaStats;

  void BmvrMsaaStatsTick() {
    const DWORD now = GetTickCount();
    if (!g_bmvrMsaaStats.last) { g_bmvrMsaaStats.last = now; return; }
    if (now - g_bmvrMsaaStats.last < 1000) return;
    auto& s = g_bmvrMsaaStats;
    const uint32_t rate = s.sampleResolves + s.cachedCopies;
    if (s.sampleResolves || s.rectResolves || s.rectBlits || s.cachedCopies || s.depthStandIns || s.standInClears)
      bmvr::Log("Eye MSAA cost/s: resolves=%u (Mpix=%llu) [eye copies %u, scaled from samples %u, sampled-as-texture resolves %u] copies from resolved=%u (from 1x post=%u) new writes=%u post switches=%u (depth resolved %u) 1x depth stand-ins=%u (clears %u) direct ms resolves=%u direct ms blits=%u",
        s.sampleResolves, (unsigned long long)(s.pixels / 1000000ull), s.rectCopies, s.directScaled, s.bindResolves, s.cachedCopies, s.retiredCopies, s.dirtyMarks, s.retires, s.depthResolves, s.depthStandIns, s.standInClears, s.rectResolves, s.rectBlits);
    s = BmvrMsaaStats{};
    s.last = now;
    s.lastRate = rate;
  }
}

namespace dxvk {


    namespace {

        struct VrAimLineOverlayVertex {
            float x;
            float y;
            float z;
            float rhw;
            D3DCOLOR color;
        };

        static bool VrAimLineColorVisible(uint32_t color) {
            return ((color >> 24) & 0xFFu) != 0u;
        }


        static bool BmvrFormatsCompatible(D3DFORMAT a, D3DFORMAT b)
        {
            if (a == b)
                return true;
            if (a == D3DFMT_UNKNOWN || b == D3DFMT_UNKNOWN)
                return true;
            if ((a == D3DFMT_A8R8G8B8 && b == D3DFMT_X8R8G8B8)
                || (a == D3DFMT_X8R8G8B8 && b == D3DFMT_A8R8G8B8))
                return true;
            return false;
        }

        // Keep D3D windowed. Do not write Windowed back into the game's
        // D3DPRESENT_PARAMETERS — Source copies that struct and will Reset
        // forever if it sees Windowed=TRUE while video settings say fullscreen.
        static bool BmvrShouldSkipIdenticalWindowedReset(
            D3D9SwapChainEx* swap,
            const D3DPRESENT_PARAMETERS* next)
        {
            if (!swap || !next || !next->Windowed)
                return false;
            const D3DPRESENT_PARAMETERS* cur = swap->GetPresentParams();
            if (!cur || !cur->Windowed)
                return false;
            if (cur->BackBufferWidth < 640 || next->BackBufferWidth < 640)
                return false;
            if (cur->BackBufferWidth != next->BackBufferWidth
                || cur->BackBufferHeight != next->BackBufferHeight)
                return false;
            if (cur->EnableAutoDepthStencil != next->EnableAutoDepthStencil)
                return false;
            if (cur->MultiSampleType != next->MultiSampleType)
                return false;
            if (!BmvrFormatsCompatible(cur->BackBufferFormat, next->BackBufferFormat))
                return false;
            return true;
        }

        static bool BmvrShouldSkipWindowedSizeReset(
            D3D9SwapChainEx* swap,
            const D3DPRESENT_PARAMETERS* next)
        {
            if (!swap || !next || !next->Windowed)
                return false;
            const D3DPRESENT_PARAMETERS* cur = swap->GetPresentParams();
            if (!cur || !cur->Windowed)
                return false;
            if (cur->BackBufferWidth < 640 || cur->BackBufferHeight < 360)
                return false;
            if (cur->BackBufferWidth == next->BackBufferWidth
                && cur->BackBufferHeight == next->BackBufferHeight)
                return false;
            static int s_log;
            if (s_log < 8)
            {
                Logger::info(str::format(
                    "BMVR keeping windowed swapchain ",
                    cur->BackBufferWidth, "x", cur->BackBufferHeight,
                    " (skip size Reset ",
                    next->BackBufferWidth, "x", next->BackBufferHeight, ")"));
                ++s_log;
            }
            return true;
        }

        static void BmvrKeepDesktopWindowed(D3DPRESENT_PARAMETERS* params)
        {
            if (!params)
                return;
            if (params->Windowed)
                return;
            static int s_log;
            if (s_log < 4)
            {
                Logger::info(str::format(
                    "BMVR refusing exclusive fullscreen Reset ",
                    params->BackBufferWidth, "x", params->BackBufferHeight,
                    " — keeping Windowed=TRUE (SteamVR + ChangeDisplaySettings loop)"));
                ++s_log;
            }
            params->Windowed = TRUE;
        }

        static void BmvrStripSwapchainMsaa(D3DPRESENT_PARAMETERS* params)
        {
            if (!params)
                return;
            if (params->MultiSampleType == D3DMULTISAMPLE_NONE && params->MultiSampleQuality == 0)
                return;
            static int s_log;
            if (s_log < 4)
            {
                Logger::info(str::format(
                    "BMVR stripping swapchain MSAA ",
                    static_cast<int>(params->MultiSampleType),
                    " q=", params->MultiSampleQuality,
                    " (scene MSAA is HL2VR-scoped, not the backbuffer)"));
                ++s_log;
            }
            params->MultiSampleType = D3DMULTISAMPLE_NONE;
            params->MultiSampleQuality = 0;
        }

        static void VrAimLineDrawQuad(
            D3D9DeviceEx* device,
            const VrAimLineOverlayVertex& a,
            const VrAimLineOverlayVertex& b,
            const VrAimLineOverlayVertex& c,
            const VrAimLineOverlayVertex& d) {
            VrAimLineOverlayVertex vertices[6] = {
                a, b, c,
                a, c, d,
            };
            device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, vertices, sizeof(VrAimLineOverlayVertex));
        }

        static void VrAimLineDrawRect(
            D3D9DeviceEx* device,
            float x0,
            float y0,
            float x1,
            float y1,
            uint32_t color) {
            if (!VrAimLineColorVisible(color))
                return;

            const D3DCOLOR d3dColor = static_cast<D3DCOLOR>(color);
            const VrAimLineOverlayVertex a{ x0, y0, 0.0f, 1.0f, d3dColor };
            const VrAimLineOverlayVertex b{ x1, y0, 0.0f, 1.0f, d3dColor };
            const VrAimLineOverlayVertex c{ x1, y1, 0.0f, 1.0f, d3dColor };
            const VrAimLineOverlayVertex d{ x0, y1, 0.0f, 1.0f, d3dColor };
            VrAimLineDrawQuad(device, a, b, c, d);
        }

        static void VrAimLineDrawDisc(
            D3D9DeviceEx* device,
            float cx,
            float cy,
            float radius,
            uint32_t color) {
            if (!VrAimLineColorVisible(color) || radius <= 0.0f)
                return;

            constexpr int kSegments = 24;
            constexpr float kPi = 3.14159265358979323846f;
            const D3DCOLOR d3dColor = static_cast<D3DCOLOR>(color);
            VrAimLineOverlayVertex vertices[kSegments * 3]{};

            for (int i = 0; i < kSegments; ++i) {
                const float a0 = (static_cast<float>(i) / static_cast<float>(kSegments)) * (kPi * 2.0f);
                const float a1 = (static_cast<float>(i + 1) / static_cast<float>(kSegments)) * (kPi * 2.0f);
                vertices[i * 3 + 0] = { cx, cy, 0.0f, 1.0f, d3dColor };
                vertices[i * 3 + 1] = { cx + std::cos(a0) * radius, cy + std::sin(a0) * radius, 0.0f, 1.0f, d3dColor };
                vertices[i * 3 + 2] = { cx + std::cos(a1) * radius, cy + std::sin(a1) * radius, 0.0f, 1.0f, d3dColor };
            }

            device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, kSegments, vertices, sizeof(VrAimLineOverlayVertex));
        }

        static void VrAimLineDrawLine(
            D3D9DeviceEx* device,
            float x0,
            float y0,
            float x1,
            float y1,
            float width,
            uint32_t color) {
            if (!VrAimLineColorVisible(color) || width <= 0.0f)
                return;

            const float dx = x1 - x0;
            const float dy = y1 - y0;
            const float len = std::sqrt(dx * dx + dy * dy);
            if (!std::isfinite(len) || len <= 0.001f)
                return;

            const float halfWidth = width * 0.5f;
            const float nx = (-dy / len) * halfWidth;
            const float ny = (dx / len) * halfWidth;
            const D3DCOLOR d3dColor = static_cast<D3DCOLOR>(color);

            const VrAimLineOverlayVertex a{ x0 + nx, y0 + ny, 0.0f, 1.0f, d3dColor };
            const VrAimLineOverlayVertex b{ x1 + nx, y1 + ny, 0.0f, 1.0f, d3dColor };
            const VrAimLineOverlayVertex c{ x1 - nx, y1 - ny, 0.0f, 1.0f, d3dColor };
            const VrAimLineOverlayVertex d{ x0 - nx, y0 - ny, 0.0f, 1.0f, d3dColor };
            VrAimLineDrawQuad(device, a, b, c, d);
        }

        static void VrAimLineReleaseBackup(VR* vr, int eyeIndex) {
            if (!vr || eyeIndex < 0 || eyeIndex >= static_cast<int>(vr->m_D3DAimLineOverlayBackupSurfaces.size()))
                return;

            IDirect3DSurface9*& backup = vr->m_D3DAimLineOverlayBackupSurfaces[eyeIndex];
            if (backup) {
                backup->Release();
                backup = nullptr;
            }
            vr->m_D3DAimLineOverlayBackupValid[eyeIndex] = false;
        }

        static bool VrAimLineEnsureBackupSurface(
            D3D9DeviceEx* device,
            VR* vr,
            int eyeIndex,
            const D3DSURFACE_DESC& desc) {
            if (!device || !vr || eyeIndex < 0 || eyeIndex >= static_cast<int>(vr->m_D3DAimLineOverlayBackupSurfaces.size()))
                return false;

            IDirect3DSurface9*& backup = vr->m_D3DAimLineOverlayBackupSurfaces[eyeIndex];
            if (backup) {
                D3DSURFACE_DESC backupDesc{};
                if (FAILED(backup->GetDesc(&backupDesc))
                    || backupDesc.Width != desc.Width
                    || backupDesc.Height != desc.Height
                    || backupDesc.Format != desc.Format
                    || backupDesc.MultiSampleType != desc.MultiSampleType
                    || backupDesc.MultiSampleQuality != desc.MultiSampleQuality) {
                    VrAimLineReleaseBackup(vr, eyeIndex);
                }
            }

            if (!backup) {
                if (FAILED(device->CreateRenderTarget(
                    desc.Width,
                    desc.Height,
                    desc.Format,
                    desc.MultiSampleType,
                    desc.MultiSampleQuality,
                    FALSE,
                    &backup,
                    nullptr))) {
                    backup = nullptr;
                    return false;
                }
            }

            return true;
        }

        static bool VrAimLineBackupTarget(
            D3D9DeviceEx* device,
            VR* vr,
            int eyeIndex,
            IDirect3DSurface9* target,
            const D3DSURFACE_DESC& desc) {
            if (!device || !vr || !target)
                return false;

            vr->m_D3DAimLineOverlayBackupValid[eyeIndex] = false;
            if (!VrAimLineEnsureBackupSurface(device, vr, eyeIndex, desc))
                return false;

            IDirect3DSurface9* backup = vr->m_D3DAimLineOverlayBackupSurfaces[eyeIndex];
            if (!backup)
                return false;

            if (FAILED(device->StretchRect(target, nullptr, backup, nullptr, D3DTEXF_NONE)))
                return false;

            vr->m_D3DAimLineOverlayBackupValid[eyeIndex] = true;
            return true;
        }

        static void VrAimLineRestoreOverlayBackups(D3D9DeviceEx* device, VR* vr) {
            if (!device || !vr)
                return;

            for (int eyeIndex = 0; eyeIndex < 2; ++eyeIndex) {
                if (!vr->m_D3DAimLineOverlayBackupValid[eyeIndex])
                    continue;

                IDirect3DSurface9* target = (eyeIndex == 0) ? vr->m_D9LeftEyeSurface : vr->m_D9RightEyeSurface;
                IDirect3DSurface9* backup = vr->m_D3DAimLineOverlayBackupSurfaces[eyeIndex];
                if (target && backup)
                    device->StretchRect(backup, nullptr, target, nullptr, D3DTEXF_NONE);

                vr->m_D3DAimLineOverlayBackupValid[eyeIndex] = false;
            }
        }

        static void VrAimLineDrawOverlayToSurface(
            D3D9DeviceEx* device,
            VR* vr,
            int eyeIndex,
            IDirect3DSurface9* target,
            bool backupTarget,
            bool manageScene = true) {
            if (!device || !vr || !target)
                return;

            D3DAimLineOverlayEyeState line{};
            if (!vr->GetD3DAimLineOverlayEye(eyeIndex, line))
                return;

            D3DSURFACE_DESC desc{};
            if (FAILED(target->GetDesc(&desc)) || desc.Width == 0 || desc.Height == 0)
                return;

            if (backupTarget && !VrAimLineBackupTarget(device, vr, eyeIndex, target, desc))
                return;

            if (manageScene && FAILED(device->BeginScene()))
                return;

            IDirect3DStateBlock9* stateBlock = nullptr;
            if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &stateBlock))) {
                if (manageScene)
                    device->EndScene();
                return;
            }

            IDirect3DSurface9* oldRenderTarget = nullptr;
            device->GetRenderTarget(0, &oldRenderTarget);

            D3DVIEWPORT9 oldViewport{};
            const bool hasOldViewport = SUCCEEDED(device->GetViewport(&oldViewport));

            D3DVIEWPORT9 viewport{};
            viewport.X = 0;
            viewport.Y = 0;
            viewport.Width = desc.Width;
            viewport.Height = desc.Height;
            viewport.MinZ = 0.0f;
            viewport.MaxZ = 1.0f;

            device->SetRenderTarget(0, target);
            device->SetViewport(&viewport);
            device->SetVertexShader(nullptr);
            device->SetPixelShader(nullptr);
            device->SetTexture(0, nullptr);
            device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
            device->SetRenderState(D3DRS_LIGHTING, FALSE);
            device->SetRenderState(D3DRS_FOGENABLE, FALSE);
            device->SetRenderState(D3DRS_ZENABLE, FALSE);
            device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
            device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
            device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
            device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
            device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);

            const float outlineWidth = std::max(0.0f, line.outlinePixels);
            if (outlineWidth > 0.0f && VrAimLineColorVisible(line.outlineColor))
                VrAimLineDrawLine(device, line.x0, line.y0, line.x1, line.y1, line.widthPixels + outlineWidth * 2.0f, line.outlineColor);

            VrAimLineDrawLine(device, line.x0, line.y0, line.x1, line.y1, line.widthPixels, line.color);

            const float endpoint = std::max(0.0f, line.endpointPixels);
            if (endpoint > 0.0f)
            {
                if (outlineWidth > 0.0f && VrAimLineColorVisible(line.outlineColor))
                {
                    const float r = endpoint + outlineWidth;
                    VrAimLineDrawDisc(device, line.x1, line.y1, r, line.outlineColor);
                }

                VrAimLineDrawDisc(device, line.x1, line.y1, endpoint, line.color);
            }

            if (stateBlock)
            {
                stateBlock->Apply();
                stateBlock->Release();
            }

            if (oldRenderTarget)
            {
                device->SetRenderTarget(0, oldRenderTarget);
                oldRenderTarget->Release();
            }

            if (hasOldViewport)
                device->SetViewport(&oldViewport);

            if (manageScene)
                device->EndScene();
        }


        static void VrAimLineDrawOverlaysToEyeSurfaces(D3D9DeviceEx* device, VR* vr, bool backupTarget) {
            if (!device || !vr || !vr->m_D3DAimLineOverlayEnabled)
                return;

            if (vr->m_D9LeftEyeSurface)
                VrAimLineDrawOverlayToSurface(device, vr, 0, vr->m_D9LeftEyeSurface, backupTarget);
            if (vr->m_D9RightEyeSurface)
                VrAimLineDrawOverlayToSurface(device, vr, 1, vr->m_D9RightEyeSurface, backupTarget);
        }

        static void VrAimLineDrawOverlaysToSubmitTargets(D3D9DeviceEx* device, VR* vr, bool manageScene = true) {
            if (!device || !vr || !vr->m_D3DAimLineOverlayEnabled)
                return;

            IDirect3DSurface9* leftTarget = vr->m_D9LeftEyeSubmitSurface ? vr->m_D9LeftEyeSubmitSurface : vr->m_D9LeftEyeSurface;
            IDirect3DSurface9* rightTarget = vr->m_D9RightEyeSubmitSurface ? vr->m_D9RightEyeSubmitSurface : vr->m_D9RightEyeSurface;


            if (leftTarget)
                VrAimLineDrawOverlayToSurface(device, vr, 0, leftTarget, false, manageScene);
            if (rightTarget)
                VrAimLineDrawOverlayToSurface(device, vr, 1, rightTarget, false, manageScene);
        }

        static void VrItemModelLabelDrawOverlaysToSubmitTargets(D3D9DeviceEx* device, VR* vr, bool manageScene = true) {
            if (!device || !vr || !vr->m_ItemModelLabelEnabled)
                return;

            IDirect3DSurface9* leftTarget = vr->m_D9LeftEyeSubmitSurface ? vr->m_D9LeftEyeSubmitSurface : vr->m_D9LeftEyeSurface;
            IDirect3DSurface9* rightTarget = vr->m_D9RightEyeSubmitSurface ? vr->m_D9RightEyeSubmitSurface : vr->m_D9RightEyeSurface;

            if (leftTarget)
                vr->DrawQueuedProjectedItemLabelsToSurface(device, 0, leftTarget, manageScene);
            if (rightTarget)
                vr->DrawQueuedProjectedItemLabelsToSurface(device, 1, rightTarget, manageScene);
        }

        static void VrResolveSurfaceToSubmit(
            D3D9DeviceEx* device,
            IDirect3DSurface9* source,
            IDirect3DSurface9* submitTarget) {
            if (!device || !source || !submitTarget || source == submitTarget)
                return;

            HRESULT resolveResult = device->StretchRect(
                source, nullptr, submitTarget, nullptr, D3DTEXF_NONE);
            if (FAILED(resolveResult))
                Logger::warn(str::format("VR eye resolve to submit texture failed: 0x", std::hex, resolveResult));
        }

        static void VrResolveEyeSurfacesToSubmit(D3D9DeviceEx* device, VR* vrState) {
            if (!device || !vrState)
                return;

            if (vrState->m_D9LeftEyeSubmitSurface)
                VrResolveSurfaceToSubmit(device, vrState->m_D9LeftEyeSurface, vrState->m_D9LeftEyeSubmitSurface);
            if (vrState->m_D9RightEyeSubmitSurface)
                VrResolveSurfaceToSubmit(device, vrState->m_D9RightEyeSurface, vrState->m_D9RightEyeSubmitSurface);
        }

        static bool VrGetPositiveRectSize(const RECT* rect, UINT& width, UINT& height) {
            if (!rect || rect->right <= rect->left || rect->bottom <= rect->top)
                return false;

            width = static_cast<UINT>(rect->right - rect->left);
            height = static_cast<UINT>(rect->bottom - rect->top);
            return width > 0 && height > 0;
        }

        static bool VrGetClientRectSize(HWND window, UINT& width, UINT& height) {
            if (!window)
                return false;

            RECT clientRect{};
            if (!GetClientRect(window, &clientRect))
                return false;

            return VrGetPositiveRectSize(&clientRect, width, height);
        }

        static void VrGetDesktopMirrorOutputSize(
            D3D9DeviceEx* device,
            const RECT* presentDestRect,
            HWND presentWindowOverride,
            const D3DSURFACE_DESC& backBufferDesc,
            UINT& outputWidth,
            UINT& outputHeight) {
            outputWidth = backBufferDesc.Width;
            outputHeight = backBufferDesc.Height;

            // Reset() forces the swapchain backbuffer to the VR eye render size.
            // Present() then stretches that VR-sized backbuffer into the desktop
            // window. Mirror cover must therefore target the final displayed
            // window/destination aspect, not the intermediate backbuffer aspect.
            if (VrGetPositiveRectSize(presentDestRect, outputWidth, outputHeight))
                return;

            HWND window = presentWindowOverride ? presentWindowOverride : nullptr;
            if (!window && device)
                window = device->GetWindow();

            if (VrGetClientRectSize(window, outputWidth, outputHeight))
                return;

            outputWidth = backBufferDesc.Width;
            outputHeight = backBufferDesc.Height;
        }

        static RECT VrComputeDesktopMirrorSourceRect(
            const D3DSURFACE_DESC& sourceDesc,
            UINT outputWidth,
            UINT outputHeight,
            bool keepAspect) {
            RECT src{};
            src.left = 0;
            src.top = 0;
            src.right = static_cast<LONG>(sourceDesc.Width);
            src.bottom = static_cast<LONG>(sourceDesc.Height);

            if (!keepAspect || sourceDesc.Width == 0 || sourceDesc.Height == 0 ||
                outputWidth == 0 || outputHeight == 0)
                return src;

            const double srcAspect = static_cast<double>(sourceDesc.Width) / static_cast<double>(sourceDesc.Height);
            const double outputAspect = static_cast<double>(outputWidth) / static_cast<double>(outputHeight);
            if (!std::isfinite(srcAspect) || !std::isfinite(outputAspect) || srcAspect <= 0.0 || outputAspect <= 0.0)
                return src;

            // Cover mode: crop the eye to the final desktop/window aspect and
            // stretch that crop into the full VR-sized backbuffer. The final
            // Present() stretch then cancels the intermediate aspect mismatch.
            if (srcAspect > outputAspect) {
                const LONG cropWidth = std::clamp(
                    static_cast<LONG>(std::lround(static_cast<double>(sourceDesc.Height) * outputAspect)),
                    1L,
                    static_cast<LONG>(sourceDesc.Width));
                src.left = (static_cast<LONG>(sourceDesc.Width) - cropWidth) / 2;
                src.right = src.left + cropWidth;
            }
            else if (srcAspect < outputAspect) {
                const LONG cropHeight = std::clamp(
                    static_cast<LONG>(std::lround(static_cast<double>(sourceDesc.Width) / outputAspect)),
                    1L,
                    static_cast<LONG>(sourceDesc.Height));
                src.top = (static_cast<LONG>(sourceDesc.Height) - cropHeight) / 2;
                src.bottom = src.top + cropHeight;
            }

            return src;
        }


        struct VrDesktopHudVertex {
            float x;
            float y;
            float z;
            float rhw;
            float u;
            float v;
        };

        static void VrDrawNativeHudToDesktopBackBuffer(
            D3D9DeviceEx* device,
            IDirect3DSurface9* backBuffer,
            IDirect3DSurface9* hudSurface,
            const D3DSURFACE_DESC& backBufferDesc,
            bool focusedInGameVgui) {
            if (!device || !backBuffer || !hudSurface || backBufferDesc.Width == 0 || backBufferDesc.Height == 0)
                return;

            D3DSURFACE_DESC hudDesc{};
            if (FAILED(hudSurface->GetDesc(&hudDesc)) || hudDesc.Width == 0 || hudDesc.Height == 0)
                return;

            IDirect3DTexture9* hudTexture = nullptr;
            if (FAILED(hudSurface->GetContainer(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&hudTexture))) || !hudTexture)
                return;

            if (FAILED(device->BeginScene())) {
                hudTexture->Release();
                return;
            }

            IDirect3DStateBlock9* stateBlock = nullptr;
            if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &stateBlock))) {
                device->EndScene();
                hudTexture->Release();
                return;
            }

            IDirect3DSurface9* oldRenderTarget = nullptr;
            device->GetRenderTarget(0, &oldRenderTarget);

            D3DVIEWPORT9 oldViewport{};
            const bool hasOldViewport = SUCCEEDED(device->GetViewport(&oldViewport));

            D3DVIEWPORT9 viewport{};
            viewport.X = 0;
            viewport.Y = 0;
            viewport.Width = backBufferDesc.Width;
            viewport.Height = backBufferDesc.Height;
            viewport.MinZ = 0.0f;
            viewport.MaxZ = 1.0f;

            device->SetRenderTarget(0, backBuffer);
            device->SetViewport(&viewport);
            device->SetVertexShader(nullptr);
            device->SetPixelShader(nullptr);
            device->SetTexture(0, hudTexture);
            device->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
            device->SetRenderState(D3DRS_LIGHTING, FALSE);
            device->SetRenderState(D3DRS_FOGENABLE, FALSE);
            device->SetRenderState(D3DRS_ZENABLE, FALSE);
            device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
            device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            if (focusedInGameVgui) {
                device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
                device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            } else {
                // Gameplay VGUI may leave alpha at the transparent clear value while
                // still writing HUD RGB. Keep black clear pixels harmless, but do not
                // make valid gameplay HUD pixels disappear on the desktop mirror.
                device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
                device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            }
            device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
            device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
            device->SetRenderState(D3DRS_COLORWRITEENABLE,
                D3DCOLORWRITEENABLE_RED |
                D3DCOLORWRITEENABLE_GREEN |
                D3DCOLORWRITEENABLE_BLUE |
                D3DCOLORWRITEENABLE_ALPHA);
            device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
            device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
            device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
            device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
            device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
            device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
            device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

            // Keep the native Source/VGUI HUD in desktop coordinates.  The eye mirror may
            // use letterboxing, but the HUD texture was rendered as a 2D desktop panel.
            const float left = 0.0f;
            const float top = 0.0f;
            const float right = static_cast<float>(backBufferDesc.Width);
            const float bottom = static_cast<float>(backBufferDesc.Height);

            const VrDesktopHudVertex vertices[4] = {
                { left,  top,    0.0f, 1.0f, 0.0f, 0.0f },
                { right, top,    0.0f, 1.0f, 1.0f, 0.0f },
                { left,  bottom, 0.0f, 1.0f, 0.0f, 1.0f },
                { right, bottom, 0.0f, 1.0f, 1.0f, 1.0f },
            };
            device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(VrDesktopHudVertex));

            if (stateBlock) {
                stateBlock->Apply();
                stateBlock->Release();
            }

            if (oldRenderTarget) {
                device->SetRenderTarget(0, oldRenderTarget);
                oldRenderTarget->Release();
            }

            if (hasOldViewport)
                device->SetViewport(&oldViewport);

            device->EndScene();
            hudTexture->Release();
        }

        static bool VrShouldCompositeNativeHudToDesktop(const VR* vr) {
            if (!vr || !vr->m_Game || !vr->m_Game->m_EngineClient)
                return false;

            if (!vr->m_Game->m_EngineClient->IsInGame())
                return false;

            const bool paused = vr->m_Game->m_EngineClient->IsPaused();
            const bool cursorVisible = vr->m_Game->m_VguiSurface && vr->m_Game->m_VguiSurface->IsCursorVisible();
            const bool gameplayHudRequested = vr->IsGameplayHudRequested();
            if (!paused && !cursorVisible && !gameplayHudRequested)
                return false;

            // The HUD texture is persistent. If Present composites it unconditionally,
            // stale pause/chat pixels get redrawn onto the desktop mirror forever after
            // the focused VGUI closes. Only composite a freshly captured in-game HUD.
            const bool queued = vr->m_Game->GetMatQueueMode() != 0;
            return vr->m_RenderedHud.load(std::memory_order_acquire) ||
                (queued && vr->IsQueuedHudFresh());
        }

        static bool VrIsFocusedInGameVgui(const VR* vr) {
            if (!vr || !vr->m_Game)
                return false;

            return (vr->m_Game->m_EngineClient && vr->m_Game->m_EngineClient->IsPaused()) ||
                (vr->m_Game->m_VguiSurface && vr->m_Game->m_VguiSurface->IsCursorVisible());
        }

        static void VrCompositeNativeHudToDesktopBackBuffer(
            D3D9DeviceEx* device,
            VR* vr) {
            if (!device || !vr || !vr->m_D9HUDSurface || !VrShouldCompositeNativeHudToDesktop(vr))
                return;

            D3D9DeviceLock queuedDesktopTransaction;
            if (vr->m_Game && vr->m_Game->GetMatQueueMode() != 0)
                queuedDesktopTransaction = device->LockDeviceExclusive();

            if (vr->m_NativeDesktopHudPainted.exchange(false, std::memory_order_acq_rel))
                return;

            IDirect3DSurface9* backBuffer = nullptr;
            HRESULT hr = device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuffer);
            if (FAILED(hr) || !backBuffer)
                return;

            D3DSURFACE_DESC backBufferDesc{};
            if (SUCCEEDED(backBuffer->GetDesc(&backBufferDesc)))
                VrDrawNativeHudToDesktopBackBuffer(
                    device,
                    backBuffer,
                    vr->m_D9HUDSurface,
                    backBufferDesc,
                    VrIsFocusedInGameVgui(vr));

            backBuffer->Release();
        }

        static void VrMirrorEyeToDesktopBackBuffer(
            D3D9DeviceEx* device,
            VR* vr,
            const RECT* presentDestRect,
            HWND presentWindowOverride) {
            if (!device || !vr || !vr->m_DesktopMirrorEnabled)
                return;

            D3D9DeviceLock queuedDesktopTransaction;
            if (vr->m_Game && vr->m_Game->GetMatQueueMode() != 0)
                queuedDesktopTransaction = device->LockDeviceExclusive();

            IDirect3DSurface9* source = nullptr;
            const bool useQueuedPreOverlaySnapshot =
                vr->m_Game &&
                vr->m_Game->GetMatQueueMode() != 0 &&
                vr->m_DesktopMirrorHidePluginOverlaysRequested &&
                vr->m_QueuedDesktopMirrorPreOverlayReady.load(std::memory_order_acquire);
            if ((vr->m_DesktopMirrorHidePluginOverlays || useQueuedPreOverlaySnapshot) &&
                vr->m_D9DesktopMirrorSurface)
                source = vr->m_D9DesktopMirrorSurface;
            else if (vr->m_DesktopMirrorEye == 0)
                source = vr->m_D9LeftEyeSubmitSurface ? vr->m_D9LeftEyeSubmitSurface : vr->m_D9LeftEyeSurface;
            else
                source = vr->m_D9RightEyeSubmitSurface ? vr->m_D9RightEyeSubmitSurface : vr->m_D9RightEyeSurface;

            if (!source)
                return;

            IDirect3DSurface9* backBuffer = nullptr;
            HRESULT hr = device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuffer);
            if (FAILED(hr) || !backBuffer)
                return;

            D3DSURFACE_DESC sourceDesc{};
            D3DSURFACE_DESC backBufferDesc{};
            const bool haveSourceDesc = SUCCEEDED(source->GetDesc(&sourceDesc));
            const bool haveBackBufferDesc = SUCCEEDED(backBuffer->GetDesc(&backBufferDesc));

            UINT outputWidth = backBufferDesc.Width;
            UINT outputHeight = backBufferDesc.Height;
            if (haveBackBufferDesc)
                VrGetDesktopMirrorOutputSize(device, presentDestRect, presentWindowOverride, backBufferDesc, outputWidth, outputHeight);

            const RECT srcRect = (haveSourceDesc && haveBackBufferDesc)
                ? VrComputeDesktopMirrorSourceRect(sourceDesc, outputWidth, outputHeight, vr->m_DesktopMirrorKeepAspect)
                : RECT{ 0, 0, 0, 0 };
            const RECT dstRect = haveBackBufferDesc
                ? RECT{ 0, 0, static_cast<LONG>(backBufferDesc.Width), static_cast<LONG>(backBufferDesc.Height) }
            : RECT{ 0, 0, 0, 0 };

            const RECT* srcRectPtr = (srcRect.right > srcRect.left && srcRect.bottom > srcRect.top) ? &srcRect : nullptr;
            const RECT* dstRectPtr = (dstRect.right > dstRect.left && dstRect.bottom > dstRect.top) ? &dstRect : nullptr;
            const D3DTEXTUREFILTERTYPE filter = vr->m_DesktopMirrorLinearFilter ? D3DTEXF_LINEAR : D3DTEXF_NONE;
            hr = device->StretchRect(source, srcRectPtr, backBuffer, dstRectPtr, filter);
            if (FAILED(hr) && filter != D3DTEXF_NONE)
                hr = device->StretchRect(source, srcRectPtr, backBuffer, dstRectPtr, D3DTEXF_NONE);

            if (FAILED(hr))
                Logger::warn(str::format("VR desktop mirror StretchRect failed: 0x", std::hex, hr));
            else
            {
                vr->m_NativeDesktopHudPainted.store(false, std::memory_order_release);
                if (haveBackBufferDesc && vr->m_D9HUDSurface && VrShouldCompositeNativeHudToDesktop(vr))
                    VrDrawNativeHudToDesktopBackBuffer(
                        device,
                        backBuffer,
                        vr->m_D9HUDSurface,
                        backBufferDesc,
                        VrIsFocusedInGameVgui(vr));
            }

            backBuffer->Release();
        }

    }

    void D3D9DeviceEx::DrawQueuedEyeSubmitOverlays(VR* vr) {
        if (!vr)
            return;

        // A Source completion functor normally runs inside the engine's active D3D9
        // scene. Draw inline in that case; nested BeginScene would fail and silently
        // drop both overlays. Outside a scene, preserve the legacy self-managed path.
        const bool manageScene = !m_inScene;
        VrItemModelLabelDrawOverlaysToSubmitTargets(this, vr, manageScene);
        VrAimLineDrawOverlaysToSubmitTargets(this, vr, manageScene);
    }

  D3D9DeviceEx::D3D9DeviceEx(
          D3D9InterfaceEx*       pParent,
          D3D9Adapter*           pAdapter,
          D3DDEVTYPE             DeviceType,
          HWND                   hFocusWindow,
          DWORD                  BehaviorFlags,
          Rc<DxvkDevice>         dxvkDevice)
    : m_parent             ( pParent )
    , m_deviceType         ( DeviceType )
    , m_window             ( hFocusWindow )
    , m_behaviorFlags      ( BehaviorFlags )
    , m_adapter            ( pAdapter )
    , m_dxvkDevice         ( dxvkDevice )
    , m_memoryAllocator    ( )
    , m_shaderAllocator    ( )
    , m_shaderModules      ( new D3D9ShaderModuleSet )
    , m_stagingBuffer      ( dxvkDevice, StagingBufferSize )
    , m_stagingBufferFence ( new sync::Fence() )
    , m_d3d9Options        ( dxvkDevice, pParent->GetInstance()->config() )
    , m_multithread        ( BehaviorFlags & D3DCREATE_MULTITHREADED )
    , m_isSWVP             ( (BehaviorFlags & D3DCREATE_SOFTWARE_VERTEXPROCESSING) != 0 )
    , m_isD3D8Compatible   ( pParent->IsD3D8Compatible() )
    , m_csThread           ( dxvkDevice, dxvkDevice->createContext() )
    , m_csChunk            ( AllocCsChunk() )
    , m_submissionFence    ( new sync::Fence() )
    , m_flushTracker       ( GetMaxFlushType() )
    , m_d3d9Interop        ( this )
    , m_d3d9On12Args       ( pAdapter->Get9On12Args() )
    , m_d3d9On12           ( this )
    , m_d3d8Bridge         ( this ) {

    // If we can SWVP, then we use an extended constant set
    // as SWVP has many more slots available than HWVP.
    bool canSWVP = CanSWVP();
    DetermineConstantLayouts(canSWVP);

    if (canSWVP)
      Logger::info("D3D9DeviceEx: Using extended constant set for software vertex processing.");

    if (m_dxvkDevice->debugFlags().test(DxvkDebugFlag::Markers))
      m_annotation = new D3D9UserDefinedAnnotation(this);

    m_initializer      = new D3D9Initializer(this);
    m_converter        = new D3D9FormatHelper(m_dxvkDevice);

    EmitCs([
      cDevice = m_dxvkDevice
    ] (DxvkContext* ctx) {
      ctx->beginRecording(cDevice->createCommandList());

      // Disable logic op once and for all.
      DxvkLogicOpState loState = { };
      ctx->setLogicOpState(loState);
    });

    SynchronizeCsThread(DxvkCsThread::SynchronizeAll);

    if (!(BehaviorFlags & D3DCREATE_FPU_PRESERVE))
      SetupFPU();

    m_dxsoOptions = DxsoOptions(this, m_d3d9Options);

    // Check if VK_EXT_robustness2 is supported, so we can optimize the number of constants we need to copy.
    // Also check the required alignments.
    const bool supportsRobustness2 = m_dxvkDevice->features().extRobustness2.robustBufferAccess2;
    bool useRobustConstantAccess = supportsRobustness2;
    D3D9ConstantSets& vsConstSet = m_consts[DxsoProgramType::VertexShader];
    D3D9ConstantSets& psConstSet = m_consts[DxsoProgramType::PixelShader];
    if (useRobustConstantAccess) {
      m_robustSSBOAlignment = m_dxvkDevice->properties().extRobustness2.robustStorageBufferAccessSizeAlignment;
      m_robustUBOAlignment  = m_dxvkDevice->properties().extRobustness2.robustUniformBufferAccessSizeAlignment;
      if (canSWVP) {
        const uint32_t floatBufferAlignment = m_dxsoOptions.vertexFloatConstantBufferAsSSBO ? m_robustSSBOAlignment : m_robustUBOAlignment;

        useRobustConstantAccess &= vsConstSet.layout.floatSize() % floatBufferAlignment == 0;
        useRobustConstantAccess &= vsConstSet.layout.intSize() % m_robustUBOAlignment == 0;
        useRobustConstantAccess &= vsConstSet.layout.bitmaskSize() % m_robustUBOAlignment == 0;
      } else {
        useRobustConstantAccess &= vsConstSet.layout.totalSize() % m_robustUBOAlignment == 0;
      }
      useRobustConstantAccess &= psConstSet.layout.totalSize() % m_robustUBOAlignment == 0;
    }

    if (!useRobustConstantAccess) {
      // Disable optimized constant copies, we always have to copy all constants.
      vsConstSet.maxChangedConstF = vsConstSet.layout.floatCount;
      vsConstSet.maxChangedConstI = vsConstSet.layout.intCount;
      vsConstSet.maxChangedConstB = vsConstSet.layout.boolCount;
      psConstSet.maxChangedConstF = psConstSet.layout.floatCount;

      if (supportsRobustness2) {
        Logger::warn("Disabling robust constant buffer access because of alignment.");
      }
    }

    // Check for VK_EXT_graphics_pipeline_libraries
    m_usingGraphicsPipelines = dxvkDevice->features().extGraphicsPipelineLibrary.graphicsPipelineLibrary;

    // Check for VK_EXT_depth_bias_control and set up initial state
    m_depthBiasRepresentation = { VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORMAT_EXT, false };
    if (dxvkDevice->features().extDepthBiasControl.depthBiasControl) {
      if (dxvkDevice->features().extDepthBiasControl.depthBiasExact)
        m_depthBiasRepresentation.depthBiasExact = true;

      if (dxvkDevice->features().extDepthBiasControl.floatRepresentation) {
        m_depthBiasRepresentation.depthBiasRepresentation = VK_DEPTH_BIAS_REPRESENTATION_FLOAT_EXT;
        m_depthBiasScale = 1.0f;
      }
      else if (dxvkDevice->features().extDepthBiasControl.leastRepresentableValueForceUnormRepresentation)
        m_depthBiasRepresentation.depthBiasRepresentation = VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORCE_UNORM_EXT;
    }

    EmitCs([
      cRepresentation = m_depthBiasRepresentation
    ] (DxvkContext* ctx) {
      ctx->setDepthBiasRepresentation(cRepresentation);
    });

    CreateConstantBuffers();

    m_availableMemory = DetermineInitialTextureMemory();

    m_hazardLayout = dxvkDevice->features().extAttachmentFeedbackLoopLayout.attachmentFeedbackLoopLayout
      ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
      : VK_IMAGE_LAYOUT_GENERAL;

    // Initially set all the dirty flags so we
    // always end up giving the backend *something* to work with.
    m_dirty.set(D3D9DeviceDirtyFlag::Framebuffer);
    m_dirty.set(D3D9DeviceDirtyFlag::ClipPlanes);
    m_dirty.set(D3D9DeviceDirtyFlag::DepthStencilState);
    m_dirty.set(D3D9DeviceDirtyFlag::BlendState);
    m_dirty.set(D3D9DeviceDirtyFlag::RasterizerState);
    m_dirty.set(D3D9DeviceDirtyFlag::DepthBias);
    m_dirty.set(D3D9DeviceDirtyFlag::AlphaTestState);
    m_dirty.set(D3D9DeviceDirtyFlag::InputLayout);
    m_dirty.set(D3D9DeviceDirtyFlag::ViewportScissor);
    m_dirty.set(D3D9DeviceDirtyFlag::MultiSampleState);

    m_dirty.set(D3D9DeviceDirtyFlag::FogState);
    m_dirty.set(D3D9DeviceDirtyFlag::FogColor);
    m_dirty.set(D3D9DeviceDirtyFlag::FogDensity);
    m_dirty.set(D3D9DeviceDirtyFlag::FogScale);
    m_dirty.set(D3D9DeviceDirtyFlag::FogEnd);

    m_dirty.set(D3D9DeviceDirtyFlag::FFVertexData);
    m_dirty.set(D3D9DeviceDirtyFlag::FFVertexBlend);
    m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);
    m_dirty.set(D3D9DeviceDirtyFlag::FFPixelShader);
    m_dirty.set(D3D9DeviceDirtyFlag::FFViewport);
    m_dirty.set(D3D9DeviceDirtyFlag::FFPixelData);
    m_dirty.set(D3D9DeviceDirtyFlag::ProgVertexShader);
    m_dirty.set(D3D9DeviceDirtyFlag::SharedPixelShaderData);
    m_dirty.set(D3D9DeviceDirtyFlag::DepthBounds);
    m_dirty.set(D3D9DeviceDirtyFlag::PointScale);

    m_dirty.set(D3D9DeviceDirtyFlag::SpecializationEntries);

    m_specInfo.set<SpecDrefScaling, uint32_t>(m_d3d9Options.drefScaling);

    m_unlockAdditionalFormats = m_parent->HasFormatsUnlocked();
  }


  D3D9DeviceEx::~D3D9DeviceEx() {
    // Avoids hanging when in this state, see comment
    // in DxvkDevice::~DxvkDevice.
    if (this_thread::isInModuleDetachment())
      return;

    Flush();
    SynchronizeCsThread(DxvkCsThread::SynchronizeAll);

    if (m_annotation)
      delete m_annotation;

    delete m_initializer;
    delete m_converter;

    m_dxvkDevice->waitForIdle(); // Sync Device
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr)
      return E_POINTER;

    *ppvObject = nullptr;

    bool extended = m_parent->IsExtended()
                 && riid == __uuidof(IDirect3DDevice9Ex);

    if (riid == __uuidof(IUnknown)
     || riid == __uuidof(IDirect3DDevice9)
     || extended) {
      *ppvObject = ref(this);
      return S_OK;
    }

    if (riid == __uuidof(IDxvkD3D8Bridge)) {
      *ppvObject = ref(&m_d3d8Bridge);
      return S_OK;
    }

    if (riid == __uuidof(ID3D9VkInteropDevice)) {
      *ppvObject = ref(&m_d3d9Interop);
      return S_OK;
    }

    if (riid == __uuidof(IDirect3DDevice9On12)) {
      if (m_d3d9On12Args.Enable9On12) {
        *ppvObject = ref(&m_d3d9On12);
        return S_OK;
      } else if (logQueryInterfaceError(__uuidof(IDirect3DDevice9), riid)) {
        Logger::warn("D3D9DeviceEx::QueryInterface: IDirect3DDevice9On12 queried, but 9On12 not enabled for device");
        return E_NOINTERFACE;
      }
    }

    // We want to ignore this if the extended device is queried and we weren't made extended.
    if (riid == __uuidof(IDirect3DDevice9Ex))
      return E_NOINTERFACE;

    if (logQueryInterfaceError(__uuidof(IDirect3DDevice9), riid)) {
      Logger::warn("D3D9DeviceEx::QueryInterface: Unknown interface query");
      Logger::warn(str::format(riid));
    }

    return E_NOINTERFACE;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::TestCooperativeLevel() {
    D3D9DeviceLock lock = LockDevice();

    // Equivelant of D3D11/DXGI present tests. We can always present.
    if (likely(m_deviceLostState == D3D9DeviceLostState::Ok)) {
      return D3D_OK;
    } else if (m_deviceLostState == D3D9DeviceLostState::NotReset) {
      return D3DERR_DEVICENOTRESET;
    } else {
      return D3DERR_DEVICELOST;
    }
  }


  UINT    STDMETHODCALLTYPE D3D9DeviceEx::GetAvailableTextureMem() {
    // This is not meant to be accurate.
    // The values are also wildly incorrect in d3d9... But some games rely
    // on this inaccurate value...

    // Clamp to megabyte range, as per spec.
    constexpr UINT range = 0xfff00000;

    // Can't have negative memory!
    // Ensure the maximum is returned if available memory overflows the u32
    int64_t memory = std::min(std::max<int64_t>(m_availableMemory.load(), 0), static_cast<int64_t>(range));

    return UINT(memory) & range;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::EvictManagedResources() {
    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetDirect3D(IDirect3D9** ppD3D9) {
    if (ppD3D9 == nullptr)
      return D3DERR_INVALIDCALL;

    *ppD3D9 = m_parent.ref();
    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetDeviceCaps(D3DCAPS9* pCaps) {
    if (pCaps == nullptr)
      return D3DERR_INVALIDCALL;

    m_adapter->GetDeviceCaps(m_deviceType, pCaps);

    // When in SWVP mode, 256 matrices can be used for indexed vertex blending
    pCaps->MaxVertexBlendMatrixIndex = m_isSWVP ? 255 : 8;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetDisplayMode(UINT iSwapChain, D3DDISPLAYMODE* pMode) {
    if (unlikely(iSwapChain != 0))
      return D3DERR_INVALIDCALL;

    return m_implicitSwapchain->GetDisplayMode(pMode);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS *pParameters) {
    if (pParameters == nullptr)
      return D3DERR_INVALIDCALL;

    pParameters->AdapterOrdinal = m_adapter->GetOrdinal();
    pParameters->BehaviorFlags  = m_behaviorFlags;
    pParameters->DeviceType     = m_deviceType;
    pParameters->hFocusWindow   = m_window;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetCursorProperties(
          UINT               XHotSpot,
          UINT               YHotSpot,
          IDirect3DSurface9* pCursorBitmap) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pCursorBitmap == nullptr))
      return D3DERR_INVALIDCALL;

    auto* cursorTex = GetCommonTexture(pCursorBitmap);
    if (unlikely(cursorTex->Desc()->Format != D3D9Format::A8R8G8B8))
      return D3DERR_INVALIDCALL;

    const uint32_t inputWidth  = cursorTex->Desc()->Width;
    const uint32_t inputHeight = cursorTex->Desc()->Height;

    // Check if surface dimensions are powers of two.
    if (unlikely((inputWidth  && (inputWidth  & (inputWidth  - 1)))
              || (inputHeight && (inputHeight & (inputHeight - 1)))))
      return D3DERR_INVALIDCALL;

    // It makes no sense to have a hotspot outside of the bitmap.
    if (unlikely((inputWidth  && (XHotSpot > inputWidth  - 1))
              || (inputHeight && (YHotSpot > inputHeight - 1))))
      return D3DERR_INVALIDCALL;

    // For some reason the cursor bitmap size validation is done
    // against the display mode dimensions (which makes for an
    // interesting situation on windowed swapchains...)
    D3DDISPLAYMODEEX mode = { };
    mode.Size = sizeof(D3DDISPLAYMODEEX);
    m_adapter->GetAdapterDisplayModeEx(&mode, nullptr);

    if (unlikely(inputWidth  > mode.Width
              || inputHeight > mode.Height))
      return D3DERR_INVALIDCALL;

    D3DPRESENT_PARAMETERS params;
    m_implicitSwapchain->GetPresentParameters(&params);

    // Use a hardware cursor if w/h == 32 px or when windowed.
    const bool hwCursor = (inputWidth  == HardwareCursorWidth &&
                           inputHeight == HardwareCursorHeight)
                          || params.Windowed;

    D3DLOCKED_BOX lockedBox;
    HRESULT hr = LockImage(cursorTex, 0, 0, &lockedBox, nullptr, D3DLOCK_READONLY);
    if (unlikely(FAILED(hr)))
      return hr;

    const uint8_t* data = reinterpret_cast<const uint8_t*>(lockedBox.pBits);

    if (hwCursor) {
      CursorBitmap bitmap = { 0 };
      // We need to consider applications that might misbehave in
      // windowed mode, setting a cursor smaller or larger than 32 x 32 px.
      const size_t copyPitch = std::min<size_t>(
        HardwareCursorPitch,
        inputWidth * HardwareCursorFormatSize);
      const size_t copyHeight = std::min<size_t>(
        HardwareCursorHeight,
        inputHeight);

      // Windows works with a stride of 128, let's respect that.
      for (uint32_t h = 0; h < copyHeight; h++)
        std::memcpy(&bitmap[h * HardwareCursorPitch], &data[h * lockedBox.RowPitch], copyPitch);

      hr = UnlockImage(cursorTex, 0, 0);
      if (unlikely(FAILED(hr)))
        return hr;

      m_cursor.SetHardwareCursor(XHotSpot, YHotSpot, bitmap);
    } else {
      const size_t copyPitch = inputWidth * HardwareCursorFormatSize;
      std::vector<uint8_t> bitmap(inputHeight * copyPitch, 0);

      for (uint32_t h = 0; h < inputHeight; h++)
        std::memcpy(&bitmap[h * copyPitch], &data[h * lockedBox.RowPitch], copyPitch);

      hr = UnlockImage(cursorTex, 0, 0);
      if (unlikely(FAILED(hr)))
        return hr;

      m_implicitSwapchain->SetCursorTexture(inputWidth, inputHeight, &bitmap[0]);

      m_cursor.SetSoftwareCursor(XHotSpot, YHotSpot, inputWidth, inputHeight);
    }

    return D3D_OK;
  }


  void    STDMETHODCALLTYPE D3D9DeviceEx::SetCursorPosition(int X, int Y, DWORD Flags) {
    D3D9DeviceLock lock = LockDevice();

    // I was not able to find an instance
    // where the cursor update was not immediate.

    // Fullscreen + Windowed seem to have the same
    // behaviour here.

    // Hence we ignore the flag D3DCURSOR_IMMEDIATE_UPDATE.

    m_cursor.UpdateCursor(X, Y);
  }


  BOOL    STDMETHODCALLTYPE D3D9DeviceEx::ShowCursor(BOOL bShow) {
    D3D9DeviceLock lock = LockDevice();

    return m_cursor.ShowCursor(bShow);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateAdditionalSwapChain(
          D3DPRESENT_PARAMETERS* pPresentationParameters,
          IDirect3DSwapChain9**  ppSwapChain) {
    return CreateAdditionalSwapChainEx(pPresentationParameters, nullptr, ppSwapChain);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetSwapChain(UINT iSwapChain, IDirect3DSwapChain9** pSwapChain) {
    D3D9DeviceLock lock = LockDevice();

    InitReturnPtr(pSwapChain);

    if (unlikely(pSwapChain == nullptr))
      return D3DERR_INVALIDCALL;

    // This only returns the implicit swapchain...

    if (unlikely(iSwapChain != 0))
      return D3DERR_INVALIDCALL;

    *pSwapChain = static_cast<IDirect3DSwapChain9*>(m_implicitSwapchain.ref());

    return D3D_OK;
  }


  UINT    STDMETHODCALLTYPE D3D9DeviceEx::GetNumberOfSwapChains() {
    // This only counts the implicit swapchain...

    return 1;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::Reset(D3DPRESENT_PARAMETERS* pPresentationParameters) {
    // Source applies video settings through IDirect3DDevice9::Reset.
    // Black Mesa's saved mode is exclusive fullscreen; mutating the
    // caller's Windowed flag made it Reset every frame. Keep a local
    // windowed copy and skip identical Resets.
    if (unlikely(pPresentationParameters == nullptr))
      return D3DERR_INVALIDCALL;

    {
      D3D9DeviceLock lock = LockDevice();
      BmvrPayCopyDebt("Reset");
      BmvrWaterTestReset();
    }

    D3DPRESENT_PARAMETERS local = *pPresentationParameters;
    BmvrStripSwapchainMsaa(&local);
    BmvrKeepDesktopWindowed(&local);
    if (BmvrShouldSkipIdenticalWindowedReset(m_implicitSwapchain.ptr(), &local)
     || BmvrShouldSkipWindowedSizeReset(m_implicitSwapchain.ptr(), &local)) {
      static int s_skipLog;
      if (s_skipLog < 4) {
        Logger::info(str::format(
          "BMVR skipping identical windowed Reset ",
          local.BackBufferWidth, "x", local.BackBufferHeight));
        ++s_skipLog;
      }
      m_deviceLostState = D3D9DeviceLostState::Ok;
      return D3D_OK;
    }

    pPresentationParameters = &local;

    VR* vr = (g_Game != nullptr) ? g_Game->m_VR : nullptr;
    if (vr) {
      vr->ReleaseVRRenderTargetsForDeviceReset();
    }

    D3D9DeviceLock lock = LockDevice();

    Logger::info("Device reset");
    m_deviceLostState = D3D9DeviceLostState::Ok;

    HRESULT hr;
    // Black Desert creates a D3DDEVTYPE_NULLREF device and
    // expects reset to work despite passing invalid parameters.
    if (likely(m_deviceType != D3DDEVTYPE_NULLREF)) {
      hr = m_parent->ValidatePresentationParameters(pPresentationParameters);

      if (unlikely(FAILED(hr)))
        return hr;
    }

    if (!IsExtended()) {
      // The internal references are always cleared, regardless of whether the Reset call succeeds.
      ResetState(pPresentationParameters);
      m_implicitSwapchain->DestroyBackBuffers();
      m_autoDepthStencil = nullptr;

      // Unbind all buffers that were still bound to the backend to avoid leaks.
      EmitCs([] (DxvkContext* ctx) {
        ctx->bindIndexBuffer(DxvkBufferSlice(), VK_INDEX_TYPE_UINT32);

        for (uint32_t i = 0; i < caps::MaxStreams; i++)
          ctx->bindVertexBuffer(i, DxvkBufferSlice(), 0);

      });

      // Tests show that regular D3D9 ends the scene in Reset
      // while D3D9Ex doesn't.
      // Observed in Empires: Dawn of the Modern World (D3D8)
      // and the OSU compatibility mode (D3D9Ex).
      m_inScene = false;
    } else {
      // Extended devices will not reset the MinZ/MaxZ viewport values
      const float MinZ = m_state.viewport.MinZ;
      const float MaxZ = m_state.viewport.MaxZ;

      // Extended devices only reset the bound render targets
      for (uint32_t i = 0; i < caps::MaxSimultaneousRenderTargets; i++) {
        SetRenderTargetInternal(i, nullptr);
      }

      // Previous MinZ/MaxZ values (saved above) need to be restored
      m_state.viewport.MinZ = MinZ;
      m_state.viewport.MaxZ = MaxZ;

      SetDepthStencilSurface(nullptr);
    }

    m_cursor.ResetCursor();

    /*
      * Before calling the IDirect3DDevice9::Reset method for a device,
      * an application should release any explicit render targets,
      * depth stencil surfaces, additional swap chains, state blocks,
      * and D3DPOOL_DEFAULT resources associated with the device.
      *
      * We have to check after ResetState clears the references held by SetTexture, etc.
      * This matches what Windows D3D9 does.
    */
    if (unlikely(m_losableResourceCounter.load() != 0 && !IsExtended() && m_d3d9Options.countLosableResources)) {
      const uint32_t remainingLosableResources = m_losableResourceCounter.load();
      if (g_Game && g_Game->m_VR) {
        Logger::warn(str::format(
          "Device reset continuing after L4D2VR texture cleanup despite remaining losable resources: ",
          remainingLosableResources));
      } else {
        Logger::warn(str::format("Device reset failed because device still has alive losable resources: Device not reset. Remaining resources: ", remainingLosableResources));
        m_deviceLostState = D3D9DeviceLostState::NotReset;
        // D3D8 returns D3DERR_DEVICELOST here, whereas D3D9 returns D3DERR_INVALIDCALL.
        return m_isD3D8Compatible ? D3DERR_DEVICELOST : D3DERR_INVALIDCALL;
      }
    }

    hr = ResetSwapChain(pPresentationParameters, nullptr);
    if (unlikely(FAILED(hr))) {
      if (!IsExtended()) {
        Logger::warn("Device reset failed: Device not reset");
        m_deviceLostState = D3D9DeviceLostState::NotReset;
      }
      return hr;
    }

    Flush();
    SynchronizeCsThread(DxvkCsThread::SynchronizeAll);

    if (m_d3d9Options.deferSurfaceCreation)
      m_resetCtr++;

    // RefreshBackBufferTexture takes the VR texture mutex and re-enters D3D9.
    lock = D3D9DeviceLock();
    if (g_Game && g_Game->m_VR)
      g_Game->m_VR->RefreshBackBufferTexture(true);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::Present(
    const RECT*    pSourceRect,
    const RECT*    pDestRect,
          HWND     hDestWindowOverride,
    const RGNDATA* pDirtyRegion) {
    BMVR_PROF("d3d9 Present");
    return PresentEx(
      pSourceRect,
      pDestRect,
      hDestWindowOverride,
      pDirtyRegion,
      0);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetBackBuffer(
          UINT                iSwapChain,
          UINT                iBackBuffer,
          D3DBACKBUFFER_TYPE  Type,
          IDirect3DSurface9** ppBackBuffer) {
    InitReturnPtr(ppBackBuffer);

    if (unlikely(iSwapChain != 0))
      return D3DERR_INVALIDCALL;

    return m_implicitSwapchain->GetBackBuffer(iBackBuffer, Type, ppBackBuffer);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetRasterStatus(UINT iSwapChain, D3DRASTER_STATUS* pRasterStatus) {
    if (unlikely(iSwapChain != 0))
      return D3DERR_INVALIDCALL;

    return m_implicitSwapchain->GetRasterStatus(pRasterStatus);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetDialogBoxMode(BOOL bEnableDialogs) {
    return m_implicitSwapchain->SetDialogBoxMode(bEnableDialogs);
  }


  void    STDMETHODCALLTYPE D3D9DeviceEx::SetGammaRamp(
          UINT          iSwapChain,
          DWORD         Flags,
    const D3DGAMMARAMP* pRamp) {
    if (unlikely(iSwapChain != 0))
      return;

    m_implicitSwapchain->SetGammaRamp(Flags, pRamp);
  }


  void    STDMETHODCALLTYPE D3D9DeviceEx::GetGammaRamp(UINT iSwapChain, D3DGAMMARAMP* pRamp) {
    if (unlikely(iSwapChain != 0))
      return;

    m_implicitSwapchain->GetGammaRamp(pRamp);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateTexture(
          UINT                Width,
          UINT                Height,
          UINT                Levels,
          DWORD               Usage,
          D3DFORMAT           Format,
          D3DPOOL             Pool,
          IDirect3DTexture9** ppTexture,
          HANDLE*             pSharedHandle) {
    InitReturnPtr(ppTexture);

    if (unlikely(ppTexture == nullptr))
      return D3DERR_INVALIDCALL;

    D3D9_COMMON_TEXTURE_DESC desc;
    desc.Width              = Width;
    desc.Height             = Height;
    desc.Depth              = 1;
    desc.ArraySize          = 1;
    desc.MipLevels          = Levels;
    desc.Usage              = Usage;
    desc.Format             = EnumerateFormat(Format);
    desc.Pool               = Pool;
    desc.Discard            = FALSE;
    desc.MultiSample        = D3DMULTISAMPLE_NONE;
    desc.MultisampleQuality = 0;
    desc.IsBackBuffer       = FALSE;
    desc.IsAttachmentOnly   = FALSE;
    // Docs:
    // Textures placed in the D3DPOOL_DEFAULT pool cannot be locked
    // unless they are dynamic textures or they are private, FOURCC, driver formats.
    desc.IsLockable         = Pool != D3DPOOL_DEFAULT
                            || (Usage & D3DUSAGE_DYNAMIC)
                            || IsVendorFormat(EnumerateFormat(Format));

    BmvrApplyHl2vrMsaa(desc);

    if (FAILED(D3D9CommonTexture::NormalizeTextureProperties(this, D3DRTYPE_TEXTURE, &desc)))
      return D3DERR_INVALIDCALL;

    try {
      void* initialData = nullptr;

      // On Windows Vista (so most likely D3D9Ex), pSharedHandle can be used to pass initial data
      // for a texture, but only for a very specific type of texture.
      if (unlikely(pSharedHandle != nullptr && Pool == D3DPOOL_SYSTEMMEM && Levels == 1)) {
        initialData = *(reinterpret_cast<void**>(pSharedHandle));
        pSharedHandle = nullptr;
      }

      // Shared textures have to be in POOL_DEFAULT
      if (unlikely(pSharedHandle != nullptr && Pool != D3DPOOL_DEFAULT))
        return D3DERR_INVALIDCALL;

      HANDLE openXrSharedHandle = nullptr;
      HANDLE* effectiveSharedHandle = pSharedHandle;
      const bool bmvrSharedOpen = pSharedHandle != nullptr && *pSharedHandle != nullptr;
      if (pSharedHandle == nullptr && Pool == D3DPOOL_DEFAULT && g_Game && g_Game->m_VR)
      {
        const VR::TextureID texID = g_Game->m_VR->m_CreatingTextureID;
        const uint32_t submitSampleCount = desc.MultiSample == D3DMULTISAMPLE_NONE ? 1u : 0u;
        if (g_Game->m_VR->ShouldExportOpenXrEyeTexture(texID, submitSampleCount))
          effectiveSharedHandle = &openXrSharedHandle;
      }

      const Com<D3D9Texture2D> texture = new D3D9Texture2D(this, &desc, IsExtended(), effectiveSharedHandle);

      m_initializer->InitTexture(texture->GetCommonTexture(), initialData);
      *ppTexture = texture.ref();

      if (unlikely(pSharedHandle != nullptr)) {
        texture->GetCommonTexture()->m_bmvrShared = true;
        ++m_bmvrSharedTextures;
        Com<IDirect3DSurface9> level0;
        texture->GetSurfaceLevel(0, &level0);
        bmvr::NoteSharedResource(this, *ppTexture, level0.ptr(), "texture", bmvrSharedOpen, *pSharedHandle);
      }

      if (g_Game && g_Game->m_VR && g_Game->m_VR->m_CreatingTextureID != VR::Texture_None && g_D3DVR9) {
        SharedTextureHolder* textureTarget = nullptr;
        D3D9_TEXTURE_VR_DESC texDesc = { };
        VR::TextureID texID = g_Game->m_VR->m_CreatingTextureID;
        HRESULT vrDescResult = D3DERR_INVALIDCALL;

        // texture->, not texture.ref()->: Com::ref() adds a reference, so every
        // VR texture created here was leaked (eye MSAA panel switches filled VRAM).
        if (texID == VR::Texture_LeftEye) {
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9LeftEyeSurface);
          if (desc.MultiSample == D3DMULTISAMPLE_NONE) {
            textureTarget = &g_Game->m_VR->m_VKLeftEye;
            vrDescResult = g_D3DVR9->GetVRDesc(g_Game->m_VR->m_D9LeftEyeSurface, &texDesc);
          }
        }
        else if (texID == VR::Texture_RightEye) {
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9RightEyeSurface);
          if (desc.MultiSample == D3DMULTISAMPLE_NONE) {
            textureTarget = &g_Game->m_VR->m_VKRightEye;
            vrDescResult = g_D3DVR9->GetVRDesc(g_Game->m_VR->m_D9RightEyeSurface, &texDesc);
          }
        }
        else if (texID == VR::Texture_LeftEyeSubmit) {
          textureTarget = &g_Game->m_VR->m_VKLeftEye;
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9LeftEyeSubmitSurface);
          vrDescResult = g_D3DVR9->GetVRDesc(g_Game->m_VR->m_D9LeftEyeSubmitSurface, &texDesc);
        }
        else if (texID == VR::Texture_RightEyeSubmit) {
          textureTarget = &g_Game->m_VR->m_VKRightEye;
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9RightEyeSubmitSurface);
          vrDescResult = g_D3DVR9->GetVRDesc(g_Game->m_VR->m_D9RightEyeSubmitSurface, &texDesc);
        }
        else if (texID == VR::Texture_NekoPostLinearInput) {
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9NekoPostLinearInputSurface);
        }
        else if (texID == VR::Texture_NekoPostSmallInput) {
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9NekoPostSmallInputSurface);
        }
        else if (texID == VR::Texture_HUD) {
          textureTarget = &g_Game->m_VR->m_VKHUD;
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9HUDSurface);
          vrDescResult = g_D3DVR9->GetVRDesc(g_Game->m_VR->m_D9HUDSurface, &texDesc);
        }
        else if (texID == VR::Texture_Scope) {
          textureTarget = &g_Game->m_VR->m_VKScope;
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9ScopeSurface);
          vrDescResult = g_D3DVR9->GetVRDesc(g_Game->m_VR->m_D9ScopeSurface, &texDesc);
        }
        else if (texID == VR::Texture_RearMirror) {
          textureTarget = &g_Game->m_VR->m_VKRearMirror;
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9RearMirrorSurface);
          vrDescResult = g_D3DVR9->GetVRDesc(g_Game->m_VR->m_D9RearMirrorSurface, &texDesc);
        }
        else if (texID == VR::Texture_DesktopMirror) {
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9DesktopMirrorSurface);
        }
        else if (texID == VR::Texture_Blank) {
          textureTarget = &g_Game->m_VR->m_VKBlankTexture;
          texture->GetSurfaceLevel(0, &g_Game->m_VR->m_D9BlankSurface);
          vrDescResult = g_D3DVR9->GetVRDesc(g_Game->m_VR->m_D9BlankSurface, &texDesc);
        }

        if (textureTarget != nullptr && SUCCEEDED(vrDescResult)) {
          std::memcpy(&textureTarget->m_VulkanData, &texDesc, sizeof(vr::VRVulkanTextureData_t));
          textureTarget->m_VRTexture.handle = &textureTarget->m_VulkanData;
          textureTarget->m_VRTexture.eColorSpace = vr::ColorSpace_Auto;
          textureTarget->m_VRTexture.eType = vr::TextureType_Vulkan;
          textureTarget->m_SharedHandle = texDesc.SharedHandle;
          textureTarget->m_SharedHandleType = texDesc.SharedHandleType;
          textureTarget->m_SharedHandleValid = texDesc.SharedHandleValid;
          g_Game->m_VR->PublishOpenXrEyeTexture(texID, texDesc);
        }
      }

      if (desc.Pool == D3DPOOL_DEFAULT)
        m_losableResourceCounter++;

      return D3D_OK;
    }
    catch (const DxvkError& e) {
      Logger::err(e.message());
      return D3DERR_OUTOFVIDEOMEMORY;
    }
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateVolumeTexture(
          UINT                      Width,
          UINT                      Height,
          UINT                      Depth,
          UINT                      Levels,
          DWORD                     Usage,
          D3DFORMAT                 Format,
          D3DPOOL                   Pool,
          IDirect3DVolumeTexture9** ppVolumeTexture,
          HANDLE*                   pSharedHandle) {
    InitReturnPtr(ppVolumeTexture);

    if (unlikely(ppVolumeTexture == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(pSharedHandle != nullptr && Pool != D3DPOOL_DEFAULT))
      return D3DERR_INVALIDCALL;

    if (unlikely(pSharedHandle))
        Logger::err("CreateVolumeTexture: Shared volume textures not supported");

    D3D9_COMMON_TEXTURE_DESC desc;
    desc.Width              = Width;
    desc.Height             = Height;
    desc.Depth              = Depth;
    desc.ArraySize          = 1;
    desc.MipLevels          = Levels;
    desc.Usage              = Usage;
    desc.Format             = EnumerateFormat(Format);
    desc.Pool               = Pool;
    desc.Discard            = FALSE;
    desc.MultiSample        = D3DMULTISAMPLE_NONE;
    desc.MultisampleQuality = 0;
    desc.IsBackBuffer       = FALSE;
    desc.IsAttachmentOnly   = FALSE;
    // Docs:
    // Textures placed in the D3DPOOL_DEFAULT pool cannot be locked
    // unless they are dynamic textures. Volume textures do not
    // exempt private, FOURCC, driver formats from these checks.
    desc.IsLockable         = Pool != D3DPOOL_DEFAULT
                            || (Usage & D3DUSAGE_DYNAMIC);

    if (FAILED(D3D9CommonTexture::NormalizeTextureProperties(this, D3DRTYPE_VOLUMETEXTURE, &desc)))
      return D3DERR_INVALIDCALL;

    try {
      const Com<D3D9Texture3D> texture = new D3D9Texture3D(this, &desc, IsExtended());
      m_initializer->InitTexture(texture->GetCommonTexture());
      *ppVolumeTexture = texture.ref();

      // The device cannot be reset if there's any remaining default resources
      if (desc.Pool == D3DPOOL_DEFAULT)
        m_losableResourceCounter++;

      return D3D_OK;
    }
    catch (const DxvkError& e) {
      Logger::err(e.message());
      return D3DERR_OUTOFVIDEOMEMORY;
    }
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateCubeTexture(
          UINT                    EdgeLength,
          UINT                    Levels,
          DWORD                   Usage,
          D3DFORMAT               Format,
          D3DPOOL                 Pool,
          IDirect3DCubeTexture9** ppCubeTexture,
          HANDLE*                 pSharedHandle) {
    InitReturnPtr(ppCubeTexture);

    if (unlikely(ppCubeTexture == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(pSharedHandle != nullptr && Pool != D3DPOOL_DEFAULT))
      return D3DERR_INVALIDCALL;

    if (unlikely(pSharedHandle))
        Logger::err("CreateCubeTexture: Shared cube textures not supported");

    D3D9_COMMON_TEXTURE_DESC desc;
    desc.Width              = EdgeLength;
    desc.Height             = EdgeLength;
    desc.Depth              = 1;
    desc.ArraySize          = 6; // A cube has 6 faces, wowwie!
    desc.MipLevels          = Levels;
    desc.Usage              = Usage;
    desc.Format             = EnumerateFormat(Format);
    desc.Pool               = Pool;
    desc.Discard            = FALSE;
    desc.MultiSample        = D3DMULTISAMPLE_NONE;
    desc.MultisampleQuality = 0;
    desc.IsBackBuffer       = FALSE;
    desc.IsAttachmentOnly   = FALSE;
    // Docs:
    // Textures placed in the D3DPOOL_DEFAULT pool cannot be locked
    // unless they are dynamic textures or they are private, FOURCC, driver formats.
    desc.IsLockable         = Pool != D3DPOOL_DEFAULT
                            || (Usage & D3DUSAGE_DYNAMIC)
                            || IsVendorFormat(EnumerateFormat(Format));

    if (FAILED(D3D9CommonTexture::NormalizeTextureProperties(this, D3DRTYPE_CUBETEXTURE, &desc)))
      return D3DERR_INVALIDCALL;

    try {
      const Com<D3D9TextureCube> texture = new D3D9TextureCube(this, &desc, IsExtended());
      m_initializer->InitTexture(texture->GetCommonTexture());
      *ppCubeTexture = texture.ref();

      // The device cannot be reset if there's any remaining default resources
      if (desc.Pool == D3DPOOL_DEFAULT)
        m_losableResourceCounter++;

      return D3D_OK;
    }
    catch (const DxvkError& e) {
      Logger::err(e.message());
      return D3DERR_OUTOFVIDEOMEMORY;
    }
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateVertexBuffer(
          UINT                     Length,
          DWORD                    Usage,
          DWORD                    FVF,
          D3DPOOL                  Pool,
          IDirect3DVertexBuffer9** ppVertexBuffer,
          HANDLE*                  pSharedHandle) {
    InitReturnPtr(ppVertexBuffer);

    if (unlikely(ppVertexBuffer == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(pSharedHandle != nullptr && Pool != D3DPOOL_DEFAULT))
      return D3DERR_NOTAVAILABLE;

    if (unlikely(pSharedHandle))
        Logger::err("CreateVertexBuffer: Shared vertex buffers not supported");

    D3D9_BUFFER_DESC desc;
    desc.Format = D3D9Format::VERTEXDATA;
    desc.FVF    = FVF;
    desc.Pool   = Pool;
    desc.Size   = Length;
    desc.Type   = D3DRTYPE_VERTEXBUFFER;
    desc.Usage  = Usage;

    if (FAILED(D3D9CommonBuffer::ValidateBufferProperties(&desc, IsExtended())))
      return D3DERR_INVALIDCALL;

    try {
      const Com<D3D9VertexBuffer> buffer = new D3D9VertexBuffer(this, &desc, IsExtended());
      m_initializer->InitBuffer(buffer->GetCommonBuffer());
      *ppVertexBuffer = buffer.ref();

      // The device cannot be reset if there's any remaining default resources
      if (desc.Pool == D3DPOOL_DEFAULT)
        m_losableResourceCounter++;

      return D3D_OK;
    }
    catch (const DxvkError & e) {
      Logger::err(e.message());
      return D3DERR_INVALIDCALL;
    }
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateIndexBuffer(
          UINT                    Length,
          DWORD                   Usage,
          D3DFORMAT               Format,
          D3DPOOL                 Pool,
          IDirect3DIndexBuffer9** ppIndexBuffer,
          HANDLE*                 pSharedHandle) {
    InitReturnPtr(ppIndexBuffer);

    if (unlikely(ppIndexBuffer == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(pSharedHandle != nullptr && Pool != D3DPOOL_DEFAULT))
      return D3DERR_NOTAVAILABLE;

    if (unlikely(pSharedHandle))
        Logger::err("CreateIndexBuffer: Shared index buffers not supported");

    D3D9_BUFFER_DESC desc;
    desc.Format = EnumerateFormat(Format);
    desc.Pool   = Pool;
    desc.Size   = Length;
    desc.Type   = D3DRTYPE_INDEXBUFFER;
    desc.Usage  = Usage;

    if (FAILED(D3D9CommonBuffer::ValidateBufferProperties(&desc, IsExtended())))
      return D3DERR_INVALIDCALL;

    try {
      const Com<D3D9IndexBuffer> buffer = new D3D9IndexBuffer(this, &desc, IsExtended());
      m_initializer->InitBuffer(buffer->GetCommonBuffer());
      *ppIndexBuffer = buffer.ref();

      // The device cannot be reset if there's any remaining default resources
      if (desc.Pool == D3DPOOL_DEFAULT)
        m_losableResourceCounter++;

      return D3D_OK;
    }
    catch (const DxvkError & e) {
      Logger::err(e.message());
      return D3DERR_INVALIDCALL;
    }
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateRenderTarget(
          UINT                Width,
          UINT                Height,
          D3DFORMAT           Format,
          D3DMULTISAMPLE_TYPE MultiSample,
          DWORD               MultisampleQuality,
          BOOL                Lockable,
          IDirect3DSurface9** ppSurface,
          HANDLE*             pSharedHandle) {
    return CreateRenderTargetEx(
      Width,
      Height,
      Format,
      MultiSample,
      MultisampleQuality,
      Lockable,
      ppSurface,
      pSharedHandle,
      0);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateDepthStencilSurface(
          UINT                Width,
          UINT                Height,
          D3DFORMAT           Format,
          D3DMULTISAMPLE_TYPE MultiSample,
          DWORD               MultisampleQuality,
          BOOL                Discard,
          IDirect3DSurface9** ppSurface,
          HANDLE*             pSharedHandle) {
    return CreateDepthStencilSurfaceEx(
      Width,
      Height,
      Format,
      MultiSample,
      MultisampleQuality,
      Discard,
      ppSurface,
      pSharedHandle,
      0);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::UpdateSurface(
          IDirect3DSurface9* pSourceSurface,
    const RECT*              pSourceRect,
          IDirect3DSurface9* pDestinationSurface,
    const POINT*             pDestPoint) {
    BMVR_PROF("d3d9 UpdateSurface");
    D3D9DeviceLock lock = LockDevice();
    BmvrPayCopyDebt("UpdateSurface");

    D3D9Surface* src = static_cast<D3D9Surface*>(pSourceSurface);
    D3D9Surface* dst = static_cast<D3D9Surface*>(pDestinationSurface);

    if (unlikely(src == nullptr || dst == nullptr))
      return D3DERR_INVALIDCALL;

    D3D9CommonTexture* srcTextureInfo = src->GetCommonTexture();
    D3D9CommonTexture* dstTextureInfo = dst->GetCommonTexture();

    if (unlikely(srcTextureInfo->Desc()->Pool != D3DPOOL_SYSTEMMEM || dstTextureInfo->Desc()->Pool != D3DPOOL_DEFAULT))
      return D3DERR_INVALIDCALL;

    if (unlikely(srcTextureInfo->Desc()->Format != dstTextureInfo->Desc()->Format))
      return D3DERR_INVALIDCALL;

    if (unlikely(srcTextureInfo->Desc()->MultiSample != D3DMULTISAMPLE_NONE))
      return D3DERR_INVALIDCALL;

    if (unlikely(dstTextureInfo->Desc()->MultiSample != D3DMULTISAMPLE_NONE))
      return D3DERR_INVALIDCALL;

    const DxvkFormatInfo* formatInfo = lookupFormatInfo(dstTextureInfo->GetFormatMapping().FormatColor);

    VkOffset3D srcOffset = { 0u, 0u, 0u };
    VkOffset3D dstOffset = { 0u, 0u, 0u };
    VkExtent3D texLevelExtent = srcTextureInfo->GetExtentMip(src->GetSubresource());
    VkExtent3D extent = texLevelExtent;

    if (pSourceRect != nullptr) {
      srcOffset = { pSourceRect->left,
                    pSourceRect->top,
                    0u };

      extent = { uint32_t(pSourceRect->right - pSourceRect->left), uint32_t(pSourceRect->bottom - pSourceRect->top), 1 };

      const bool extentAligned = extent.width % formatInfo->blockSize.width == 0
        && extent.height % formatInfo->blockSize.height == 0;

      if (pSourceRect->left < 0
        || pSourceRect->top < 0
        || pSourceRect->right <= pSourceRect->left
        || pSourceRect->bottom <= pSourceRect->top
        || pSourceRect->left % formatInfo->blockSize.width != 0
        || pSourceRect->top % formatInfo->blockSize.height != 0
        || (extent != texLevelExtent && !extentAligned))
        return D3DERR_INVALIDCALL;
    }

    if (pDestPoint != nullptr) {
      if (pDestPoint->x % formatInfo->blockSize.width != 0
        || pDestPoint->y % formatInfo->blockSize.height != 0
        || pDestPoint->x < 0
        || pDestPoint->y < 0)
        return D3DERR_INVALIDCALL;

      dstOffset = { pDestPoint->x,
                    pDestPoint->y,
                    0u };
    }

    // The source surface must be in D3DPOOL_SYSTEMMEM so we just treat it as just another texture upload except with a different source.
    UpdateTextureFromBuffer(dstTextureInfo, srcTextureInfo, dst->GetSubresource(), src->GetSubresource(), srcOffset, extent, dstOffset);

    // The contents of the mapping no longer match the image.
    dstTextureInfo->SetNeedsReadback(dst->GetSubresource(), true);

    if (dstTextureInfo->IsAutomaticMip())
      MarkTextureMipsDirty(dstTextureInfo);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::UpdateTexture(
          IDirect3DBaseTexture9* pSourceTexture,
          IDirect3DBaseTexture9* pDestinationTexture) {
    BMVR_PROF("d3d9 UpdateTexture");
    D3D9DeviceLock lock = LockDevice();
    BmvrPayCopyDebt("UpdateTexture");

    if (!pDestinationTexture || !pSourceTexture)
      return D3DERR_INVALIDCALL;

    D3D9CommonTexture* dstTexInfo = GetCommonTexture(pDestinationTexture);
    D3D9CommonTexture* srcTexInfo = GetCommonTexture(pSourceTexture);

    if (unlikely(srcTexInfo->Desc()->Pool != D3DPOOL_SYSTEMMEM || dstTexInfo->Desc()->Pool != D3DPOOL_DEFAULT))
      return D3DERR_INVALIDCALL;

    if (unlikely(srcTexInfo->Desc()->MipLevels < dstTexInfo->Desc()->MipLevels && !dstTexInfo->IsAutomaticMip()))
      return D3DERR_INVALIDCALL;

    if (unlikely(dstTexInfo->Desc()->Format != srcTexInfo->Desc()->Format))
      return D3DERR_INVALIDCALL;

    if (unlikely(srcTexInfo->IsAutomaticMip() && !dstTexInfo->IsAutomaticMip()))
      return D3DERR_INVALIDCALL;

    const Rc<DxvkImage> dstImage  = dstTexInfo->GetImage();
    uint32_t srcMipLevels = srcTexInfo->IsAutomaticMip() ? 1 : srcTexInfo->Desc()->MipLevels;
    uint32_t dstMipLevels = dstTexInfo->IsAutomaticMip() ? 1 : dstTexInfo->Desc()->MipLevels;
    uint32_t arraySlices = std::min(srcTexInfo->Desc()->ArraySize, dstTexInfo->Desc()->ArraySize);

    uint32_t srcMipOffset = 0;
    VkExtent3D srcFirstMipExtent = srcTexInfo->GetExtent();
    VkExtent3D dstFirstMipExtent = dstTexInfo->GetExtent();

    if (srcMipLevels > 1 || dstMipLevels > 1) {
      // UpdateTexture does not validate dimensions for textures with only one mip
      if (srcFirstMipExtent != dstFirstMipExtent) {
        // UpdateTexture can be used with textures that have different mip lengths.
        // It will either match the the top mips or the bottom ones.
        // If the largest mip maps don't match in size, we try to take the smallest ones
        // of the source.

        srcMipOffset = srcTexInfo->Desc()->MipLevels - dstMipLevels;
        srcFirstMipExtent = util::computeMipLevelExtent(srcTexInfo->GetExtent(), srcMipOffset);
        dstFirstMipExtent = dstTexInfo->GetExtent();
      }

      if (srcFirstMipExtent != dstFirstMipExtent)
        return D3DERR_INVALIDCALL;
    } else {
      if (unlikely(srcFirstMipExtent.width  > dstFirstMipExtent.width
                || srcFirstMipExtent.height > dstFirstMipExtent.height
                || srcFirstMipExtent.depth  > dstFirstMipExtent.depth))
        Logger::warn("D3D9DeviceEx::UpdateTexture: Source dimensions exceed the destination");
    }

    for (uint32_t a = 0; a < arraySlices; a++) {
      // The docs claim that the dirty box is just a performance optimization, however in practice games rely on it.
      const D3DBOX& box = srcTexInfo->GetDirtyBox(a);
      if (box.Left >= box.Right || box.Top >= box.Bottom || box.Front >= box.Back)
        continue;

      // The dirty box is only tracked for mip level 0
      VkExtent3D mip0Extent = {
        uint32_t(box.Right - box.Left),
        uint32_t(box.Bottom - box.Top),
        uint32_t(box.Back - box.Front)
      };
      VkOffset3D mip0Offset = { int32_t(box.Left), int32_t(box.Top), int32_t(box.Front) };

      for (uint32_t dstMip = 0; dstMip < dstMipLevels; dstMip++) {
        // Scale the dirty box for the respective mip level
        uint32_t srcMip = dstMip + srcMipOffset;
        uint32_t srcSubresource = srcTexInfo->CalcSubresource(a, srcMip);
        uint32_t dstSubresource = dstTexInfo->CalcSubresource(a, dstMip);
        VkExtent3D extent = util::computeMipLevelExtent(mip0Extent, srcMip);
        VkOffset3D offset = util::computeMipLevelOffset(mip0Offset, srcMip);

        // The source surface must be in D3DPOOL_SYSTEMMEM so we just treat it as just another texture upload except with a different source.
        UpdateTextureFromBuffer(dstTexInfo, srcTexInfo, dstSubresource, srcSubresource, offset, extent, offset);

        // The contents of the mapping no longer match the image.
        dstTexInfo->SetNeedsReadback(dstSubresource, true);
      }
    }

    srcTexInfo->ClearDirtyBoxes();
    if (dstTexInfo->IsAutomaticMip() && dstMipLevels != dstTexInfo->Desc()->MipLevels)
      MarkTextureMipsDirty(dstTexInfo);

    ConsiderFlush(GpuFlushType::ImplicitWeakHint);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetRenderTargetData(
          IDirect3DSurface9* pRenderTarget,
          IDirect3DSurface9* pDestSurface) {
    BMVR_PROF("d3d9 GetRenderTargetData");
    D3D9DeviceLock lock = LockDevice();
    BmvrPayCopyDebt("GetRenderTargetData");

    if (unlikely(IsDeviceLost())) {
      return D3DERR_DEVICELOST;
    }

    D3D9Surface* src = static_cast<D3D9Surface*>(pRenderTarget);
    D3D9Surface* dst = static_cast<D3D9Surface*>(pDestSurface);

    if (unlikely(src == nullptr || dst == nullptr))
      return D3DERR_INVALIDCALL;

    if (pRenderTarget == pDestSurface)
      return D3D_OK;

    D3D9CommonTexture* dstTexInfo = GetCommonTexture(dst);
    D3D9CommonTexture* srcTexInfo = GetCommonTexture(src);

    if (srcTexInfo->Desc()->Format != dstTexInfo->Desc()->Format)
      return D3DERR_INVALIDCALL;

    if (src->GetSurfaceExtent() != dst->GetSurfaceExtent())
      return D3DERR_INVALIDCALL;

    if (dstTexInfo->Desc()->Pool == D3DPOOL_DEFAULT)
      return this->StretchRect(pRenderTarget, nullptr, pDestSurface, nullptr, D3DTEXF_NONE);

    VkExtent3D dstTexExtent = dstTexInfo->GetExtentMip(dst->GetMipLevel());
    VkExtent3D srcTexExtent = srcTexInfo->GetExtentMip(src->GetMipLevel());

    const bool clearDst = dstTexInfo->Desc()->MipLevels > 1
                       || dstTexExtent.width > srcTexExtent.width
                       || dstTexExtent.height > srcTexExtent.height;

    dstTexInfo->CreateBuffer(clearDst, dstTexInfo->GetTotalSize());
    DxvkBufferSlice dstBufferSlice      = dstTexInfo->GetBufferSlice(dst->GetSubresource());
    Rc<DxvkImage> srcImage              = srcTexInfo->GetImage();
    const DxvkFormatInfo* srcFormatInfo = lookupFormatInfo(srcImage->info().format);

    const VkImageSubresource srcSubresource = srcTexInfo->GetSubresourceFromIndex(srcFormatInfo->aspectMask, src->GetSubresource());
    VkImageSubresourceLayers srcSubresourceLayers = {
      srcSubresource.aspectMask,
      srcSubresource.mipLevel,
      srcSubresource.arrayLayer, 1 };

    EmitCs([
      cBufferSlice  = std::move(dstBufferSlice),
      cImage        = srcImage,
      cSubresources = srcSubresourceLayers,
      cLevelExtent  = srcTexExtent
    ] (DxvkContext* ctx) {
      ctx->copyImageToBuffer(cBufferSlice.buffer(), cBufferSlice.offset(),
        4, 0, VK_FORMAT_UNDEFINED, cImage, cSubresources,
        VkOffset3D { 0, 0, 0 }, cLevelExtent);
    });

    dstTexInfo->SetNeedsReadback(dst->GetSubresource(), true);
    TrackTextureMappingBufferSequenceNumber(dstTexInfo, dst->GetSubresource());

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetFrontBufferData(UINT iSwapChain, IDirect3DSurface9* pDestSurface) {
    if (unlikely(iSwapChain != 0))
      return D3DERR_INVALIDCALL;

    D3D9DeviceLock lock = LockDevice();

    // In windowed mode, GetFrontBufferData takes a screenshot of the entire screen.
    // We use the last used swapchain as a workaround.
    // Total War: Medieval 2 relies on this.
    return m_mostRecentlyUsedSwapchain->GetFrontBufferData(pDestSurface);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::StretchRect(
          IDirect3DSurface9*   pSourceSurface,
    const RECT*                pSourceRect,
          IDirect3DSurface9*   pDestSurface,
    const RECT*                pDestRect,
          D3DTEXTUREFILTERTYPE Filter) {
    BMVR_PROF("d3d9 StretchRect");
    D3D9DeviceLock lock = LockDevice();

    if (pDestSurface != nullptr && g_Game && g_Game->m_VR)
      g_Game->m_VR->EyeRtNoteWrite(this, pDestSurface, false);

    D3D9Surface* dst = static_cast<D3D9Surface*>(pDestSurface);
    D3D9Surface* src = static_cast<D3D9Surface*>(pSourceSurface);

    if (unlikely(src == nullptr || dst == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(src == dst))
      return D3DERR_INVALIDCALL;

    bool fastPath = true;

    D3D9CommonTexture* dstTextureInfo = dst->GetCommonTexture();
    D3D9CommonTexture* srcTextureInfo = src->GetCommonTexture();


    if (unlikely(dstTextureInfo->Desc()->Pool != D3DPOOL_DEFAULT ||
                 srcTextureInfo->Desc()->Pool != D3DPOOL_DEFAULT))
      return D3DERR_INVALIDCALL;

    Rc<DxvkImage> dstImage = dstTextureInfo->BmvrActiveImage();
    Rc<DxvkImage> srcImage = srcTextureInfo->GetImage();

    if (dstImage == nullptr || srcImage == nullptr)
        return D3DERR_INVALIDCALL;

    if (unlikely(m_bmvrDebtEye != nullptr)
     && (BmvrCopyDebtTouches(srcTextureInfo) || BmvrCopyDebtTouches(dstTextureInfo)))
      BmvrPayCopyDebt("StretchRect");

    if (unlikely(bmvr::g_PostSwapArmThread != 0)
     && BmvrTrySwapCopy(src, dst, pSourceRect, pDestRect))
      return D3D_OK;

    // Eye MSAA: every copy out of a multisampled eye (refraction / FullFrame
    // copies, OpenXR ring, desktop mirror) used to resolve all 4 samples again,
    // ~10 full-eye resolves per frame. Resolve once per written version into
    // the texture's 1x resolve image and copy from that.
    // A scaled copy of a freshly written eye (the engine's refraction copy into
    // _rt_PowerOfTwoFB, once per refractive object: up to ~50 per eye per frame
    // behind train windows) blits straight from the samples: no full-size
    // resolve + second copy. Unscaled or already-resolved copies use the 1x image.
    const LONG bmvrSrcW = pSourceRect ? pSourceRect->right - pSourceRect->left : LONG(srcImage->info().extent.width);
    const LONG bmvrSrcH = pSourceRect ? pSourceRect->bottom - pSourceRect->top : LONG(srcImage->info().extent.height);
    const LONG bmvrDstW = pDestRect ? pDestRect->right - pDestRect->left : LONG(dstImage->info().extent.width);
    const LONG bmvrDstH = pDestRect ? pDestRect->bottom - pDestRect->top : LONG(dstImage->info().extent.height);
    const bool bmvrScaled = bmvrSrcW != bmvrDstW || bmvrSrcH != bmvrDstH;
    const bool bmvrDirectMsBlit = bmvrScaled && srcTextureInfo->MsaaNeedsResolve();
    if (bmvrDirectMsBlit)
      ++g_bmvrMsaaStats.directScaled;
    if (!bmvrDirectMsBlit
        && srcImage->info().sampleCount != VK_SAMPLE_COUNT_1_BIT
        && srcTextureInfo->Desc()->MultiSample != D3DMULTISAMPLE_NONE
        && !srcTextureInfo->IsDepthStencil()
        && dstImage->info().sampleCount == VK_SAMPLE_COUNT_1_BIT) {
      ++g_bmvrMsaaStats.rectCopies;
      if (!srcTextureInfo->MsaaNeedsResolve())
        ++g_bmvrMsaaStats.cachedCopies;
      if (srcTextureInfo->BmvrRetired())
        ++g_bmvrMsaaStats.retiredCopies;
      BmvrResolveMsaaForSample(srcTextureInfo);
      srcImage = srcTextureInfo->GetResolveImage();
      if (srcImage == nullptr)
        return D3DERR_INVALIDCALL;
    }

    const DxvkFormatInfo* dstFormatInfo = lookupFormatInfo(dstImage->info().format);
    const DxvkFormatInfo* srcFormatInfo = lookupFormatInfo(srcImage->info().format);

    const VkImageSubresource dstSubresource = dstTextureInfo->GetSubresourceFromIndex(dstFormatInfo->aspectMask, dst->GetSubresource());
    const VkImageSubresource srcSubresource = srcTextureInfo->GetSubresourceFromIndex(srcFormatInfo->aspectMask, src->GetSubresource());

    if (unlikely(Filter != D3DTEXF_NONE && Filter != D3DTEXF_LINEAR && Filter != D3DTEXF_POINT))
      return D3DERR_INVALIDCALL;

    VkExtent3D srcExtent = srcImage->mipLevelExtent(srcSubresource.mipLevel);
    VkExtent3D dstExtent = dstImage->mipLevelExtent(dstSubresource.mipLevel);

    D3D9Format srcFormat = srcTextureInfo->Desc()->Format;
    D3D9Format dstFormat = dstTextureInfo->Desc()->Format;

    // We may only fast path copy non identicals one way!
    // We don't know what garbage could be in the X8 data.
    bool similar = AreFormatsSimilar(srcFormat, dstFormat);

    // Copies are only supported on similar formats.
    fastPath &= similar;

    // Copies are only supported if the sample count matches,
    // otherwise we need to resolve.
    auto needsResolve = false;
    if (srcImage->info().sampleCount != dstImage->info().sampleCount) {
      needsResolve = srcImage->info().sampleCount != VK_SAMPLE_COUNT_1_BIT;
      auto fbBlit = dstImage->info().sampleCount != VK_SAMPLE_COUNT_1_BIT;
      fastPath &= !fbBlit;
    }

    // Copies would only work if we are block aligned.
    if (pSourceRect != nullptr) {
      fastPath       &=  (pSourceRect->left   % srcFormatInfo->blockSize.width  == 0);
      fastPath       &=  (pSourceRect->right  % srcFormatInfo->blockSize.width  == 0);
      fastPath       &=  (pSourceRect->top    % srcFormatInfo->blockSize.height == 0);
      fastPath       &=  (pSourceRect->bottom % srcFormatInfo->blockSize.height == 0);
    }

    if (pDestRect != nullptr) {
      fastPath       &=  (pDestRect->left     % dstFormatInfo->blockSize.width  == 0);
      fastPath       &=  (pDestRect->top      % dstFormatInfo->blockSize.height == 0);
    }

    VkImageSubresourceLayers dstSubresourceLayers = {
      dstSubresource.aspectMask,
      dstSubresource.mipLevel,
      dstSubresource.arrayLayer, 1 };

    VkImageSubresourceLayers srcSubresourceLayers = {
      srcSubresource.aspectMask,
      srcSubresource.mipLevel,
      srcSubresource.arrayLayer, 1 };

    VkImageBlit blitInfo;
    blitInfo.dstSubresource = dstSubresourceLayers;
    blitInfo.srcSubresource = srcSubresourceLayers;

    blitInfo.dstOffsets[0] = pDestRect != nullptr
      ? VkOffset3D{ int32_t(pDestRect->left), int32_t(pDestRect->top), 0 }
      : VkOffset3D{ 0,                        0,                       0 };

    blitInfo.dstOffsets[1] = pDestRect != nullptr
      ? VkOffset3D{ int32_t(pDestRect->right), int32_t(pDestRect->bottom), 1 }
      : VkOffset3D{ int32_t(dstExtent.width),  int32_t(dstExtent.height),  1 };

    blitInfo.srcOffsets[0] = pSourceRect != nullptr
      ? VkOffset3D{ int32_t(pSourceRect->left), int32_t(pSourceRect->top), 0 }
      : VkOffset3D{ 0,                          0,                         0 };

    blitInfo.srcOffsets[1] = pSourceRect != nullptr
      ? VkOffset3D{ int32_t(pSourceRect->right), int32_t(pSourceRect->bottom), 1 }
      : VkOffset3D{ int32_t(srcExtent.width),    int32_t(srcExtent.height),    1 };

    if (unlikely(IsBlitRegionInvalid(blitInfo.srcOffsets, srcExtent)))
      return D3DERR_INVALIDCALL;

    if (unlikely(IsBlitRegionInvalid(blitInfo.dstOffsets, dstExtent)))
      return D3DERR_INVALIDCALL;

    VkExtent3D srcCopyExtent =
    { uint32_t(blitInfo.srcOffsets[1].x - blitInfo.srcOffsets[0].x),
      uint32_t(blitInfo.srcOffsets[1].y - blitInfo.srcOffsets[0].y),
      uint32_t(blitInfo.srcOffsets[1].z - blitInfo.srcOffsets[0].z) };

    VkExtent3D dstCopyExtent =
    { uint32_t(blitInfo.dstOffsets[1].x - blitInfo.dstOffsets[0].x),
      uint32_t(blitInfo.dstOffsets[1].y - blitInfo.dstOffsets[0].y),
      uint32_t(blitInfo.dstOffsets[1].z - blitInfo.dstOffsets[0].z) };

    bool srcIsDS = IsDepthStencilFormat(srcFormat);
    bool dstIsDS = IsDepthStencilFormat(dstFormat);
    if (unlikely(srcIsDS || dstIsDS)) {
      if (unlikely(!srcIsDS || !dstIsDS))
        return D3DERR_INVALIDCALL;

      if (unlikely(srcTextureInfo->Desc()->Discard || dstTextureInfo->Desc()->Discard))
        return D3DERR_INVALIDCALL;

      if (unlikely(srcCopyExtent.width != srcExtent.width || srcCopyExtent.height != srcExtent.height))
        return D3DERR_INVALIDCALL;

      if (unlikely(m_inScene))
        return D3DERR_INVALIDCALL;
    }

    // Copies would only work if the extents match. (ie. no stretching)
    bool stretch = srcCopyExtent != dstCopyExtent;

    bool dstHasAttachmentUsage = (dstTextureInfo->Desc()->Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0;
    bool dstIsSurface = dstTextureInfo->GetType() == D3DRTYPE_SURFACE;
    if (stretch) {
      if (unlikely(pSourceSurface == pDestSurface))
        return D3DERR_INVALIDCALL;

      if (unlikely(dstIsDS))
        return D3DERR_INVALIDCALL;

      // The docs say that stretching is only allowed if the destination is either a render target surface or a render target texture.
      // However in practice, using an offscreen plain surface in D3DPOOL_DEFAULT as the destination works fine.
      // Using a texture without USAGE_RENDERTARGET as destination however does not.
      if (unlikely(!dstIsSurface && !dstHasAttachmentUsage))
        return D3DERR_INVALIDCALL;
    } else {
      bool srcIsSurface = srcTextureInfo->GetType() == D3DRTYPE_SURFACE;
      bool srcHasAttachmentUsage = (srcTextureInfo->Desc()->Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0;

      // D3D9Ex allows StretchRect to regular (non-RT) textures if it is a simple copy.
      bool isCopy = IsExtended()
        && pSourceRect == nullptr && pDestRect == nullptr // Yes, the rects have to be null. Even passing a rect that is the same size as the texture is invalid.
        && srcTextureInfo->Desc()->Pool == D3DPOOL_DEFAULT
        && dstTextureInfo->Desc()->Pool == D3DPOOL_DEFAULT
        && srcTextureInfo->Desc()->Format == dstTextureInfo->Desc()->Format;

      // Non-stretching copies are only allowed if:
      // - the destination is either a render target surface or a render target texture
      // - both destination and source are depth stencil surfaces
      // - both destination and source are offscreen plain surfaces.
      // The only way to get a surface with resource type D3DRTYPE_SURFACE without USAGE_RT or USAGE_DS is CreateOffscreenPlainSurface.
      if (unlikely((!dstHasAttachmentUsage && (!dstIsSurface || !srcIsSurface || srcHasAttachmentUsage)) && !m_isD3D8Compatible && !isCopy))
        return D3DERR_INVALIDCALL;
    }

    fastPath &= !stretch;

    if (!fastPath || needsResolve) {
      // Compressed destination formats are forbidden for blits.
      if (dstFormatInfo->flags.test(DxvkFormatFlag::BlockCompressed))
        return D3DERR_INVALIDCALL;
    }

    if (srcImage->info().sampleCount != VK_SAMPLE_COUNT_1_BIT) {
      if (fastPath) ++g_bmvrMsaaStats.rectResolves; else ++g_bmvrMsaaStats.rectBlits;
      g_bmvrMsaaStats.pixels += uint64_t(srcCopyExtent.width) * srcCopyExtent.height;
      BmvrMsaaStatsTick();
    }

    if (fastPath) {
      if (needsResolve) {
        VkImageResolve region;
        region.srcSubresource = blitInfo.srcSubresource;
        region.srcOffset      = blitInfo.srcOffsets[0];
        region.dstSubresource = blitInfo.dstSubresource;
        region.dstOffset      = blitInfo.dstOffsets[0];
        region.extent         = srcCopyExtent;

        EmitCs([
          cDstImage    = dstImage,
          cSrcImage    = srcImage,
          cRegion      = region
        ] (DxvkContext* ctx) {
          // Deliberately use AVERAGE even for depth resolves here
          ctx->resolveImage(cDstImage, cSrcImage, cRegion, cSrcImage->info().format,
            VK_RESOLVE_MODE_AVERAGE_BIT, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT);
        });
      } else {
        EmitCs([
          cDstImage  = dstImage,
          cSrcImage  = srcImage,
          cDstLayers = blitInfo.dstSubresource,
          cSrcLayers = blitInfo.srcSubresource,
          cDstOffset = blitInfo.dstOffsets[0],
          cSrcOffset = blitInfo.srcOffsets[0],
          cExtent    = srcCopyExtent
        ] (DxvkContext* ctx) {
          ctx->copyImage(
            cDstImage, cDstLayers, cDstOffset,
            cSrcImage, cSrcLayers, cSrcOffset,
            cExtent);
        });
      }
    }
    else {
      DxvkImageViewKey dstViewInfo;
      dstViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
      dstViewInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      dstViewInfo.format = dstImage->info().format;
      dstViewInfo.aspects = blitInfo.dstSubresource.aspectMask;
      dstViewInfo.mipIndex = blitInfo.dstSubresource.mipLevel;
      dstViewInfo.mipCount = 1;
      dstViewInfo.layerIndex = blitInfo.dstSubresource.baseArrayLayer;
      dstViewInfo.layerCount = blitInfo.dstSubresource.layerCount;
      dstViewInfo.packedSwizzle = DxvkImageViewKey::packSwizzle(dstTextureInfo->GetMapping().Swizzle);

      DxvkImageViewKey srcViewInfo;
      srcViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
      srcViewInfo.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
      srcViewInfo.format = srcImage->info().format;
      srcViewInfo.aspects = blitInfo.srcSubresource.aspectMask;
      srcViewInfo.mipIndex = blitInfo.srcSubresource.mipLevel;
      srcViewInfo.mipCount = 1;
      srcViewInfo.layerIndex = blitInfo.srcSubresource.baseArrayLayer;
      srcViewInfo.layerCount = blitInfo.srcSubresource.layerCount;
      srcViewInfo.packedSwizzle = DxvkImageViewKey::packSwizzle(srcTextureInfo->GetMapping().Swizzle);

      EmitCs([
        cDstView  = dstImage->createView(dstViewInfo),
        cSrcView  = srcImage->createView(srcViewInfo),
        cBlitInfo = blitInfo,
        cFilter   = stretch ? DecodeFilter(Filter) : VK_FILTER_NEAREST
      ] (DxvkContext* ctx) {
        ctx->blitImageView(
          cDstView, cBlitInfo.dstOffsets,
          cSrcView, cBlitInfo.srcOffsets,
          cFilter);
      });
    }

    dstTextureInfo->SetNeedsReadback(dst->GetSubresource(), true);

    if (dstTextureInfo->IsAutomaticMip())
      MarkTextureMipsDirty(dstTextureInfo);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::ColorFill(
          IDirect3DSurface9* pSurface,
    const RECT*              pRect,
          D3DCOLOR           Color) {
    D3D9DeviceLock lock = LockDevice();
    BmvrPayCopyDebt("ColorFill");

    D3D9Surface* dst = static_cast<D3D9Surface*>(pSurface);

    if (unlikely(dst == nullptr))
      return D3DERR_INVALIDCALL;

    D3D9CommonTexture* dstTextureInfo = dst->GetCommonTexture();

    if (dstTextureInfo->IsNull())
      return D3D_OK;

    if (unlikely(dstTextureInfo->Desc()->Pool != D3DPOOL_DEFAULT))
      return D3DERR_INVALIDCALL;

    VkExtent3D mipExtent = dstTextureInfo->GetExtentMip(dst->GetSubresource());

    VkOffset3D offset = VkOffset3D{ 0u, 0u, 0u };
    VkExtent3D extent = mipExtent;

    if (pRect != nullptr)
      ConvertRect(*pRect, offset, extent);

    VkClearValue clearValue = { };
    DecodeD3DCOLOR(Color, clearValue.color.float32);

    Rc<DxvkImage> image = dstTextureInfo->BmvrActiveImage();

    if (image->formatInfo()->aspectMask != VK_IMAGE_ASPECT_COLOR_BIT)
      return D3DERR_INVALIDCALL;

    VkImageSubresourceLayers subresource = { };
    subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    subresource.mipLevel = dst->GetMipLevel();

    if (dst->GetFace() == D3D9CommonTexture::AllLayers) {
      subresource.baseArrayLayer = 0u;
      subresource.layerCount = image->info().numLayers;
    } else {
      subresource.baseArrayLayer = dst->GetFace();
      subresource.layerCount = 1u;
    }

    if (image->formatInfo()->flags.test(DxvkFormatFlag::BlockCompressed)) {
      EmitCs([
        cImage      = std::move(image),
        cSubresource = subresource,
        cOffset     = offset,
        cExtent     = extent,
        cClearValue = clearValue
      ] (DxvkContext* ctx) {
        auto formatInfo = cImage->formatInfo();

        VkFormat blockFormat = formatInfo->elementSize == 16u
          ? VK_FORMAT_R32G32B32A32_UINT
          : VK_FORMAT_R32G32_UINT;

        DxvkImageUsageInfo usage = { };
        usage.usage = VK_IMAGE_USAGE_STORAGE_BIT;
        usage.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT
                    | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT
                    | VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
        usage.viewFormatCount = 1;
        usage.viewFormats = &blockFormat;
        usage.layout = VK_IMAGE_LAYOUT_GENERAL;

        ctx->ensureImageCompatibility(cImage, usage);

        DxvkImageViewKey viewKey = { };
        viewKey.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        viewKey.format = blockFormat;
        viewKey.usage = VK_IMAGE_USAGE_STORAGE_BIT;
        viewKey.aspects = cSubresource.aspectMask;
        viewKey.mipIndex = cSubresource.mipLevel;
        viewKey.mipCount = 1u;
        viewKey.layerIndex = cSubresource.baseArrayLayer;
        viewKey.layerCount = cSubresource.layerCount;

        Rc<DxvkImageView> view = cImage->createView(viewKey);

        VkClearValue clearBlock = { };
        clearBlock.color = util::encodeClearBlockValue(cImage->info().format, cClearValue.color);

        VkOffset3D offset = util::computeBlockOffset(cOffset, formatInfo->blockSize);
        VkExtent3D extent = util::computeBlockExtent(cExtent, formatInfo->blockSize);

        ctx->clearImageView(view, offset, extent,
          VK_IMAGE_ASPECT_COLOR_BIT, clearBlock);
      });
    } else {
      EmitCs([
        cImage      = std::move(image),
        cSubresource = subresource,
        cOffset     = offset,
        cExtent     = extent,
        cClearValue = clearValue
      ] (DxvkContext* ctx) {
        DxvkImageUsageInfo usage = { };
        usage.usage  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        usage.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        usage.access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        ctx->ensureImageCompatibility(cImage, usage);

        DxvkImageViewKey viewKey = { };
        viewKey.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        viewKey.format = cImage->info().format;
        viewKey.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        viewKey.aspects = cSubresource.aspectMask;
        viewKey.mipIndex = cSubresource.mipLevel;
        viewKey.mipCount = 1u;
        viewKey.layerIndex = cSubresource.baseArrayLayer;
        viewKey.layerCount = cSubresource.layerCount;

        Rc<DxvkImageView> view = cImage->createView(viewKey);

        if (cOffset == VkOffset3D() && cExtent == cImage->mipLevelExtent(viewKey.mipIndex)) {
          ctx->clearRenderTarget(view, cSubresource.aspectMask, cClearValue, 0u);
        } else {
          ctx->clearImageView(view, cOffset, cExtent,
            cSubresource.aspectMask, cClearValue);
        }
      });
    }

    dstTextureInfo->SetNeedsReadback(dst->GetSubresource(), true);

    if (dstTextureInfo->IsAutomaticMip())
      MarkTextureMipsDirty(dstTextureInfo);

    if (dstTextureInfo->Desc()->MultiSample != D3DMULTISAMPLE_NONE)
      dstTextureInfo->MarkMsaaDirty();

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateOffscreenPlainSurface(
    UINT Width,
    UINT Height,
    D3DFORMAT Format,
    D3DPOOL Pool,
    IDirect3DSurface9** ppSurface,
    HANDLE* pSharedHandle) {
    return CreateOffscreenPlainSurfaceEx(
      Width,     Height,
      Format,    Pool,
      ppSurface, pSharedHandle,
      0);
  }

  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetRenderTarget(
          DWORD              RenderTargetIndex,
          IDirect3DSurface9* pRenderTarget) {
    BMVR_PROF("d3d9 SetRenderTarget");
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pRenderTarget == nullptr && RenderTargetIndex == 0))
      return D3DERR_INVALIDCALL;

    // We need to make sure the render target was created using this device.
    D3D9Surface* rt = static_cast<D3D9Surface*>(pRenderTarget);
    if (unlikely(rt != nullptr && rt->GetDevice() != this))
      return D3DERR_INVALIDCALL;

    if (pRenderTarget != nullptr && g_Game && g_Game->m_VR)
      g_Game->m_VR->EyeRtNoteWrite(this, pRenderTarget, true);

    return SetRenderTargetInternal(RenderTargetIndex, pRenderTarget);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetRenderTargetInternal(
          DWORD              RenderTargetIndex,
          IDirect3DSurface9* pRenderTarget) {
    if (unlikely(RenderTargetIndex >= caps::MaxSimultaneousRenderTargets))
      return D3DERR_INVALIDCALL;

    D3D9Surface* rt = static_cast<D3D9Surface*>(pRenderTarget);
    D3D9CommonTexture* texInfo = rt != nullptr
      ? rt->GetCommonTexture()
      : nullptr;

    if (unlikely(rt != nullptr && !(texInfo->Desc()->Usage & D3DUSAGE_RENDERTARGET)))
      return D3DERR_INVALIDCALL;

    if (RenderTargetIndex == 0) {
      // Setting Render target 0 changes viewport & scissor
      // even if it gets changed to the one that's already bound.
      D3DVIEWPORT9 viewport;
      viewport.X       = 0;
      viewport.Y       = 0;
      viewport.MinZ    = 0.0f;
      viewport.MaxZ    = 1.0f;

      RECT scissorRect;
      scissorRect.left    = 0;
      scissorRect.top     = 0;

      if (likely(rt != nullptr)) {
        auto rtSize = rt->GetSurfaceExtent();
        viewport.Width  = rtSize.width;
        viewport.Height = rtSize.height;
        scissorRect.right  = rtSize.width;
        scissorRect.bottom = rtSize.height;
      } else {
        viewport.Width  = 0;
        viewport.Height = 0;
        scissorRect.right  = 0;
        scissorRect.bottom = 0;
      }

      if (m_state.viewport != viewport) {
        m_dirty.set(D3D9DeviceDirtyFlag::FFViewport);
        m_dirty.set(D3D9DeviceDirtyFlag::PointScale);
        m_dirty.set(D3D9DeviceDirtyFlag::ViewportScissor);
        m_state.viewport = viewport;
      }

      if (m_state.scissorRect != scissorRect) {
        m_dirty.set(D3D9DeviceDirtyFlag::ViewportScissor);
        m_state.scissorRect = scissorRect;
      }
    }

    if (m_state.renderTargets[RenderTargetIndex] == rt)
      return D3D_OK;

    m_state.renderTargets[RenderTargetIndex] = rt;

    // Do a strong flush if the first render target is changed.
    ConsiderFlush(RenderTargetIndex == 0
      ? GpuFlushType::ImplicitStrongHint
      : GpuFlushType::ImplicitWeakHint);

    m_dirty.set(D3D9DeviceDirtyFlag::Framebuffer);

    // Update tracking bitmasks
    uint32_t oldAlphaSwizzleRTs = m_rtSlotTracking.hasAlphaSwizzle;
    const uint32_t bit = 1u << RenderTargetIndex;
    m_rtSlotTracking.canBeSampled    &= ~bit;
    m_rtSlotTracking.hasAlphaSwizzle &= ~bit;

    if (texInfo != nullptr) {
      // Update render target sampling usage bitmask for hazard tracking
      m_rtSlotTracking.canBeSampled |= uint8_t(HasRenderTargetBound(RenderTargetIndex) &&
        rt->GetBaseTexture() != nullptr) << RenderTargetIndex;

      // Update render target alpha swizzle bitmask if we need to fix up the alpha channel
      // for XRGB formats
      m_rtSlotTracking.hasAlphaSwizzle |= uint8_t(texInfo->GetMapping().Swizzle.a == VK_COMPONENT_SWIZZLE_ONE) << RenderTargetIndex;

      if (texInfo->IsAutomaticMip())
        texInfo->SetNeedsMipGen(true);
    }

    // Update hazards now that the RT has changed
    UpdateActiveHazardsRT(std::numeric_limits<uint32_t>::max());

    // The blend factors need to get adjusted to the swizzle.
    if (oldAlphaSwizzleRTs != m_rtSlotTracking.hasAlphaSwizzle)
      m_dirty.set(D3D9DeviceDirtyFlag::BlendState);

    if (RenderTargetIndex == 0) {
      // Changing RT0 can disable ATOC and
      // potentially enable alpha test, so we
      // need to keep track of the state.
      UpdateAlphaToCoverangeAndAlphaTest();

      if (likely(texInfo != nullptr)) {
        // We need to recalculate the alpha test precision for the potentially changed RT format.
        // Updating the precision is cheap, so there's no need to compare the previous format to the new one.
        if (m_alphaTestEnabled)
          m_dirty.set(D3D9DeviceDirtyFlag::AlphaTestState);

        bool oldValidSampleMask = m_validSampleMask;
        m_validSampleMask = texInfo->Desc()->MultiSample > D3DMULTISAMPLE_NONMASKABLE;
        // We need to update the multisample state to account for the changed sample mask.
        if (m_validSampleMask != oldValidSampleMask)
          m_dirty.set(D3D9DeviceDirtyFlag::MultiSampleState);
      } else {
        m_validSampleMask = false;
        m_dirty.set(D3D9DeviceDirtyFlag::MultiSampleState);
        m_dirty.set(D3D9DeviceDirtyFlag::AlphaTestState);
      }
    }

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetRenderTarget(
          DWORD               RenderTargetIndex,
          IDirect3DSurface9** ppRenderTarget) {
    D3D9DeviceLock lock = LockDevice();

    InitReturnPtr(ppRenderTarget);

    if (unlikely(ppRenderTarget == nullptr || RenderTargetIndex > caps::MaxSimultaneousRenderTargets))
      return D3DERR_INVALIDCALL;

    if (m_state.renderTargets[RenderTargetIndex] == nullptr)
      return D3DERR_NOTFOUND;

    *ppRenderTarget = m_state.renderTargets[RenderTargetIndex].ref();

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetDepthStencilSurface(IDirect3DSurface9* pNewZStencil) {
    D3D9DeviceLock lock = LockDevice();

    D3D9Surface* ds = static_cast<D3D9Surface*>(pNewZStencil);

    if (unlikely(ds && !(ds->GetCommonTexture()->Desc()->Usage & D3DUSAGE_DEPTHSTENCIL)))
      return D3DERR_INVALIDCALL;

    if (m_state.depthStencil == ds)
      return D3D_OK;

    ConsiderFlush(GpuFlushType::ImplicitWeakHint);
    m_dirty.set(D3D9DeviceDirtyFlag::Framebuffer);

    // Update depth bias if necessary
    if (ds != nullptr && m_depthBiasRepresentation.depthBiasRepresentation != VK_DEPTH_BIAS_REPRESENTATION_FLOAT_EXT) {
      const int32_t vendorId = m_dxvkDevice->adapter()->deviceProperties().vendorID;
      const bool exact = m_depthBiasRepresentation.depthBiasExact;
      const bool forceUnorm = m_depthBiasRepresentation.depthBiasRepresentation == VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORCE_UNORM_EXT;
      const float rValue = GetDepthBufferRValue(ds->GetCommonTexture()->GetFormatMapping().FormatColor, vendorId, exact, forceUnorm);
      if (m_depthBiasScale != rValue) {
        m_depthBiasScale = rValue;
        m_dirty.set(D3D9DeviceDirtyFlag::DepthBias);
      }
    }

    m_state.depthStencil = ds;

    UpdateActiveHazardsDS(std::numeric_limits<uint32_t>::max());

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetDepthStencilSurface(IDirect3DSurface9** ppZStencilSurface) {
    D3D9DeviceLock lock = LockDevice();

    InitReturnPtr(ppZStencilSurface);

    if (unlikely(ppZStencilSurface == nullptr))
      return D3DERR_INVALIDCALL;

    if (m_state.depthStencil == nullptr)
      return D3DERR_NOTFOUND;

    *ppZStencilSurface = m_state.depthStencil.ref();

    return D3D_OK;
  }

  // The Begin/EndScene functions actually do nothing.
  // Some games don't even call them.

  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::BeginScene() {
    BMVR_PROF("d3d9 BeginScene");
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(m_inScene))
      return D3DERR_INVALIDCALL;

    m_inScene = true;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::EndScene() {
    BMVR_PROF("d3d9 EndScene");
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(!m_inScene))
      return D3DERR_INVALIDCALL;

    ConsiderFlush(GpuFlushType::ImplicitStrongHint);

    m_inScene = false;

    // D3D9 resets the internally bound vertex buffers and index buffer in EndScene if they were unbound in the meantime.
    // We have to ignore unbinding those buffers because of Operation Flashpoint Red River,
    // so we should also clear the bindings here, to avoid leaks.
    if (m_state.indices == nullptr) {
      EmitCs([](DxvkContext* ctx) {
        ctx->bindIndexBuffer(DxvkBufferSlice(), VK_INDEX_TYPE_UINT32);
      });
    }

    for (uint32_t i : bit::BitMask(~static_cast<uint32_t>(m_vbSlotTracking.bound) & ((1 << 16) - 1))) {
      if (m_state.vertexBuffers[i].vertexBuffer == nullptr) {
        EmitCs([cIndex = i](DxvkContext* ctx) {
          ctx->bindVertexBuffer(cIndex, DxvkBufferSlice(), 0);
        });
      }
    }

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::Clear(
          DWORD    Count,
    const D3DRECT* pRects,
          DWORD    Flags,
          D3DCOLOR Color,
          float    Z,
          DWORD    Stencil) {
    BMVR_PROF("d3d9 Clear");
    if (unlikely(!Count && pRects))
      return D3D_OK;

    D3D9DeviceLock lock = LockDevice();


    if (unlikely(m_bmvrDebtEye != nullptr))
      BmvrCopyDebtCheckClear(Flags);

    // D3DCLEAR_ZBUFFER and D3DCLEAR_STENCIL are invalid flags
    // if there is no currently bound DS (which can be the autoDS)
    if (unlikely(m_state.depthStencil == nullptr
            && (Flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL))))
      return D3DERR_INVALIDCALL;

    BmvrNoteDepthClear(Flags);

    const auto& vp = m_state.viewport;
    const auto& sc = m_state.scissorRect;

    bool srgb      = m_state.renderStates[D3DRS_SRGBWRITEENABLE];
    bool scissor   = m_state.renderStates[D3DRS_SCISSORTESTENABLE];

    VkOffset3D offset = { int32_t(vp.X),    int32_t(vp.Y),      0  };
    VkExtent3D extent = {         vp.Width,         vp.Height,  1u };

    if (scissor) {
      offset.x = std::max<int32_t> (offset.x, sc.left);
      offset.y = std::max<int32_t> (offset.y, sc.top);

      extent.width  = std::min<uint32_t>(extent.width,  sc.right  - offset.x);
      extent.height = std::min<uint32_t>(extent.height, sc.bottom - offset.y);
    }

    // This becomes pretty unreadable in one singular if statement...
    if (Count) {
      // If pRects is null, or our first rect encompasses the viewport:
      if (!pRects)
        Count = 0;
      else if (pRects[0].x1 <= offset.x                         && pRects[0].y1 <= offset.y
            && pRects[0].x2 >= offset.x + int32_t(extent.width) && pRects[0].y2 >= offset.y + int32_t(extent.height))
        Count = 0;
    }

    // Here, Count of 0 will denote whether or not to care about user rects.
    VkClearValue clearValueDepth;
    clearValueDepth.depthStencil.depth   = Z;
    clearValueDepth.depthStencil.stencil = Stencil;

    VkClearValue clearValueColor;
    DecodeD3DCOLOR(Color, clearValueColor.color.float32);

    VkImageAspectFlags depthAspectMask = 0;
    if (m_state.depthStencil != nullptr) {
      if (Flags & D3DCLEAR_ZBUFFER)
        depthAspectMask |= VK_IMAGE_ASPECT_DEPTH_BIT;

      if (Flags & D3DCLEAR_STENCIL)
        depthAspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;

      depthAspectMask &= lookupFormatInfo(m_state.depthStencil->GetCommonTexture()->GetFormatMapping().FormatColor)->aspectMask;
    }

    auto ClearImageView = [this](
      uint32_t                 alignment,
      VkOffset3D               offset,
      VkExtent3D               extent,
      const Rc<DxvkImageView>& imageView,
      VkImageAspectFlags       aspectMask,
      VkClearValue             clearValue) {

      VkExtent3D imageExtent = imageView->mipLevelExtent(0);
      extent.width = std::min(imageExtent.width, extent.width);
      extent.height = std::min(imageExtent.height, extent.height);

      if (unlikely(uint32_t(offset.x) >= imageExtent.width || uint32_t(offset.y) >= imageExtent.height))
        return;

      const bool fullClear = align(extent.width, alignment) == align(imageExtent.width, alignment)
        && align(extent.height, alignment) == align(imageExtent.height, alignment)
        && offset.x == 0
        && offset.y == 0;

      if (fullClear) {
        EmitCs([
          cClearValue = clearValue,
          cAspectMask = aspectMask,
          cImageView  = imageView
        ] (DxvkContext* ctx) {
          ctx->clearRenderTarget(cImageView,
            cAspectMask, cClearValue, 0u);
        });
      }
      else {
        EmitCs([
          cClearValue = clearValue,
          cAspectMask = aspectMask,
          cImageView  = imageView,
          cOffset     = offset,
          cExtent     = extent
        ] (DxvkContext* ctx) {
          ctx->clearImageView(
            cImageView,
            cOffset, cExtent,
            cAspectMask,
            cClearValue);
        });
      }
    };

    auto ClearViewRect = [&](
      uint32_t           alignment,
      VkOffset3D         offset,
      VkExtent3D         extent) {
      // Clear depth if we need to.
      if (depthAspectMask != 0) {
        BmvrResolvePendingDepth();
        // Eye MSAA: a 1x pass (water reflection / refraction) with the 4x eye
        // depth bound draws with the eye's 1x stand-in depth (BindFramebuffer),
        // so its depth clear must land there too, not on the 4x depth.
        D3D9CommonTexture* dsTex = m_state.depthStencil->GetCommonTexture();
        D3D9CommonTexture* rt0Tex = GetCommonTexture(m_state.renderTargets[0].ptr());
        const bool standIn = dsTex && dsTex->Desc()->MultiSample != D3DMULTISAMPLE_NONE && !dsTex->BmvrRetired()
          && rt0Tex && !rt0Tex->IsNull() && rt0Tex->BmvrActiveImage()->info().sampleCount == VK_SAMPLE_COUNT_1_BIT;
        if (standIn) {
          const Rc<DxvkImageView>& dsv = m_state.depthStencil->GetResolveDepthStencilView(true);
          if (dsTex->BmvrStandInClear()) {
            dsTex->BmvrSetStandInClear(false);
            VkClearValue cv = { };
            cv.depthStencil = { 1.0f, 0u };
            const VkImageAspectFlags aspects = dsv->formatInfo()->aspectMask;
            EmitCs([cView = dsv, cAspects = aspects, cValue = cv] (DxvkContext* ctx) {
              ctx->clearRenderTarget(cView, cAspects, cValue, 0u);
            });
          }
          ++g_bmvrMsaaStats.standInClears;
          ClearImageView(alignment, offset, extent, dsv, depthAspectMask, clearValueDepth);
        } else {
          ClearImageView(alignment, offset, extent, m_state.depthStencil->GetActiveDepthStencilView(true), depthAspectMask, clearValueDepth);
        }
      }

      // Clear render targets if we need to.
      if (Flags & D3DCLEAR_TARGET) {
        for (uint32_t rt = 0u; rt < m_state.renderTargets.size(); rt++) {
          if (!HasRenderTargetBound(rt))
            continue;
          const auto& rts = m_state.renderTargets[rt];
          const auto& rtv = rts->GetActiveRenderTargetView(srgb);

          if (likely(rtv != nullptr)) {
            ClearImageView(alignment, offset, extent, rtv, VK_IMAGE_ASPECT_COLOR_BIT, clearValueColor);

            D3D9CommonTexture* dstTexture = rts->GetCommonTexture();

            if (dstTexture->IsAutomaticMip())
              MarkTextureMipsDirty(dstTexture);
          }
        }
      }
    };

    // A Hat in Time and other UE3 games only gets partial clears here
    // because of an oversized rt height due to their weird alignment...
    // This works around that.
    uint32_t alignment = m_d3d9Options.lenientClear ? 8 : 1;

    if (extent.width == 0 || extent.height == 0) {
      return D3D_OK;
    }

    if (!Count) {
      // Clear our viewport & scissor minified region in this rendertarget.
      ClearViewRect(alignment, offset, extent);
    }
    else {
      // Clear the application provided rects.
      for (uint32_t i = 0; i < Count; i++) {
        VkOffset3D rectOffset = {
          std::max<int32_t>(pRects[i].x1, offset.x),
          std::max<int32_t>(pRects[i].y1, offset.y),
          0
        };

        if (std::min<int32_t>(pRects[i].x2, offset.x + extent.width) <= rectOffset.x
          || std::min<int32_t>(pRects[i].y2, offset.y + extent.height) <= rectOffset.y) {
          continue;
        }

        VkExtent3D rectExtent = {
          std::min<uint32_t>(pRects[i].x2, offset.x + extent.width)  - rectOffset.x,
          std::min<uint32_t>(pRects[i].y2, offset.y + extent.height) - rectOffset.y,
          1u
        };

        ClearViewRect(alignment, rectOffset, rectExtent);
      }
    }

    BmvrNoteMsaaAttachmentsWritten();
    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetTransform(D3DTRANSFORMSTATETYPE State, const D3DMATRIX* pMatrix) {
    return SetStateTransform(GetTransformIndex(State), pMatrix);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetTransform(D3DTRANSFORMSTATETYPE State, D3DMATRIX* pMatrix) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pMatrix == nullptr))
      return D3DERR_INVALIDCALL;

    *pMatrix = bit::cast<D3DMATRIX>(m_state.transforms[GetTransformIndex(State)]);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::MultiplyTransform(D3DTRANSFORMSTATETYPE TransformState, const D3DMATRIX* pMatrix) {
    D3D9DeviceLock lock = LockDevice();

    const uint32_t idx = GetTransformIndex(TransformState);

    m_state.transforms[idx] = m_state.transforms[idx] * ConvertMatrix(pMatrix);

    m_dirty.set(D3D9DeviceDirtyFlag::FFVertexData);

    if (idx == GetTransformIndex(D3DTS_VIEW) || idx >= GetTransformIndex(D3DTS_WORLD))
      m_dirty.set(D3D9DeviceDirtyFlag::FFVertexBlend);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetViewport(const D3DVIEWPORT9* pViewport) {
    D3D9DeviceLock lock = LockDevice();

    // Outright crashes on native, but let's be
    // somewhat more elegant about it.
    if (unlikely(pViewport == nullptr))
      return D3DERR_INVALIDCALL;

    D3DVIEWPORT9 effectiveViewport = *pViewport;

    // Do not call IEngineClient or IMaterialSystem from SetViewport.
    // Only rewrite when RT0 is one of our private eye/HUD surfaces.
    if (g_Game && g_Game->m_VR && m_state.renderTargets[0] != nullptr) {
      VR* vr = g_Game->m_VR;
      IDirect3DSurface9* currentRt =
        static_cast<IDirect3DSurface9*>(m_state.renderTargets[0].ptr());
      const bool forceVrViewport =
          currentRt == vr->m_D9HUDSurface ||
          currentRt == vr->m_D9LeftEyeSurface ||
          currentRt == vr->m_D9RightEyeSurface ||
          currentRt == vr->m_D9LeftEyeSubmitSurface ||
          currentRt == vr->m_D9RightEyeSubmitSurface ||
          currentRt == vr->m_D9DesktopMirrorSurface ||
          currentRt == vr->m_D9BlankSurface;

      if (forceVrViewport) {
        uint32_t width = vr->m_RenderWidth;
        uint32_t height = vr->m_RenderHeight;
        const VkExtent2D rtSize = m_state.renderTargets[0]->GetSurfaceExtent();
        if (rtSize.width != 0 && rtSize.height != 0) {
          width = rtSize.width;
          height = rtSize.height;
        }
        effectiveViewport.X = 0;
        effectiveViewport.Y = 0;
        effectiveViewport.Width = width;
        effectiveViewport.Height = height;
      }

      // Source DrawViewModels uses DepthRange 0..0.1 so the gun always wins
      // against world Z. Gloves use the world range, so a hand in front of
      // the weapon still lost. Keep the full 0..1 range in stereo.
      // Not the glow queries' "pixels possible" draw (0..0.01, must pass the
      // depth test; see IsGlowCountDepthRange in hooks.cpp).
      const bool glowCountRange = bmvr::g_GlowCountDepthFix
          && effectiveViewport.MinZ == 0.0f
          && effectiveViewport.MaxZ > 0.0099f
          && effectiveViewport.MaxZ < 0.0101f;
      if (vr->m_StereoEye != 0
          && !glowCountRange
          && effectiveViewport.MaxZ > 0.0f
          && effectiveViewport.MaxZ <= 0.15f) {
        static int s_vmZLog = 0;
        if (s_vmZLog < 4) {
          Game::logMsg("Stereo viewmodel DepthRange MaxZ=%.3f -> 1.0",
            effectiveViewport.MaxZ);
          ++s_vmZLog;
        }
        effectiveViewport.MaxZ = 1.0f;
      }
    }

    if (unlikely(ShouldRecord()))
      return m_recorder->SetViewport(&effectiveViewport);

    if (m_state.viewport == effectiveViewport)
      return D3D_OK;

    m_state.viewport.X = effectiveViewport.X;
    m_state.viewport.Y = effectiveViewport.Y;
    m_state.viewport.Width = effectiveViewport.Width;
    m_state.viewport.Height = effectiveViewport.Height;
    m_state.viewport.MinZ = effectiveViewport.MinZ;
    m_state.viewport.MaxZ = effectiveViewport.MinZ < effectiveViewport.MaxZ
      ? effectiveViewport.MaxZ
      : effectiveViewport.MinZ + 0.001f;

    m_dirty.set(D3D9DeviceDirtyFlag::ViewportScissor);
    m_dirty.set(D3D9DeviceDirtyFlag::FFViewport);
    m_dirty.set(D3D9DeviceDirtyFlag::PointScale);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetViewport(D3DVIEWPORT9* pViewport) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pViewport == nullptr))
      return D3DERR_INVALIDCALL;

    *pViewport = m_state.viewport;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetMaterial(const D3DMATERIAL9* pMaterial) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pMaterial == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(ShouldRecord()))
      return m_recorder->SetMaterial(pMaterial);

    m_state.material = *pMaterial;
    m_dirty.set(D3D9DeviceDirtyFlag::FFVertexData);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetMaterial(D3DMATERIAL9* pMaterial) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pMaterial == nullptr))
      return D3DERR_INVALIDCALL;

    *pMaterial = m_state.material;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetLight(DWORD Index, const D3DLIGHT9* pLight) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pLight == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(ShouldRecord())) {
      m_recorder->SetLight(Index, pLight);
      return D3D_OK;
    }

    if (Index >= m_state.lights.size())
      m_state.lights.resize(Index + 1);

    auto& light = m_state.lights[Index];
    light.isValid = true;
    light.light = *pLight;

    if (light.isEnabled)
      m_dirty.set(D3D9DeviceDirtyFlag::FFVertexData);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetLight(DWORD Index, D3DLIGHT9* pLight) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pLight == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(Index >= m_state.lights.size()))
      return D3DERR_INVALIDCALL;

    auto& light = m_state.lights[Index];

    if (unlikely(!light.isValid))
      return D3DERR_INVALIDCALL;

    *pLight = m_state.lights[Index].light;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::LightEnable(DWORD Index, BOOL Enable) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(ShouldRecord())) {
      m_recorder->LightEnable(Index, Enable);
      return D3D_OK;
    }

    if (unlikely(Index >= m_state.lights.size()))
      m_state.lights.resize(Index + 1);

    auto& light = m_state.lights[Index];

    if (light.isEnabled == bool(Enable))
      return D3D_OK;

    light.isValid = true;
    light.isEnabled = bool(Enable);

    m_dirty.set(D3D9DeviceDirtyFlag::FFVertexData,
                D3D9DeviceDirtyFlag::FFVertexShader);
    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetLightEnable(DWORD Index, BOOL* pEnable) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pEnable == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(Index >= m_state.lights.size()))
      return D3DERR_INVALIDCALL;

    auto& light = m_state.lights[Index];

    if (unlikely(!light.isValid))
      return D3DERR_INVALIDCALL;

    *pEnable = light.isEnabled ? 128 : 0; // Weird quirk but OK.
    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetClipPlane(DWORD Index, const float* pPlane) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(!pPlane))
      return D3DERR_INVALIDCALL;

    // Higher indexes will be capped to the last valid index
    if (unlikely(Index >= caps::MaxClipPlanes))
      Index = caps::MaxClipPlanes - 1;

    if (unlikely(ShouldRecord()))
      return m_recorder->SetClipPlane(Index, pPlane);

    bool dirty = false;

    for (uint32_t i = 0; i < 4; i++) {
      dirty |= m_state.clipPlanes[Index].coeff[i] != pPlane[i];
      m_state.clipPlanes[Index].coeff[i] = pPlane[i];
    }

    bool enabled = m_state.renderStates[D3DRS_CLIPPLANEENABLE] & (1u << Index);
    dirty &= enabled;

    if (dirty)
      m_dirty.set(D3D9DeviceDirtyFlag::ClipPlanes);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetClipPlane(DWORD Index, float* pPlane) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(!pPlane))
      return D3DERR_INVALIDCALL;

    // Higher indexes will be capped to the last valid index
    if (unlikely(Index >= caps::MaxClipPlanes))
      Index = caps::MaxClipPlanes - 1;

    for (uint32_t i = 0; i < 4; i++)
      pPlane[i] = m_state.clipPlanes[Index].coeff[i];

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetRenderState(D3DRENDERSTATETYPE State, DWORD Value) {
    D3D9DeviceLock lock = LockDevice();

    // D3D9 only allows reading for values 0 and 7-255 so we don't need to do anything but return OK
    if (unlikely(State > 255 || (State < D3DRS_ZENABLE && State != 0))) {
      return D3D_OK;
    }

    if (unlikely(ShouldRecord()))
      return m_recorder->SetRenderState(State, Value);

    auto& states         = m_state.renderStates;
    const DWORD oldValue = states[State];

    if (likely(Value != oldValue)) {
      constexpr uint32_t nvidiaVendorId = uint32_t(DxvkGpuVendor::Nvidia);
      constexpr uint32_t amdVendorId    = uint32_t(DxvkGpuVendor::Amd);
      constexpr uint32_t intelVendorId  = uint32_t(DxvkGpuVendor::Intel);

      states[State] = Value;

      switch (State) {
        case D3DRS_SEPARATEALPHABLENDENABLE:
        case D3DRS_ALPHABLENDENABLE:
        case D3DRS_BLENDOP:
        case D3DRS_BLENDOPALPHA:
        case D3DRS_DESTBLEND:
        case D3DRS_DESTBLENDALPHA:
        case D3DRS_SRCBLEND:
        case D3DRS_SRCBLENDALPHA:
          m_dirty.set(D3D9DeviceDirtyFlag::BlendState);
          if (State == D3DRS_ALPHABLENDENABLE && bmvr::g_AlphaToCoverage)
            UpdateAlphaToCoverangeAndAlphaTest();   // BMVR alpha to coverage skips blended draws
          break;

        case D3DRS_COLORWRITEENABLE:
          if (likely(!Value != !oldValue))
            UpdateAnyColorWrites<0>();
          m_dirty.set(D3D9DeviceDirtyFlag::BlendState);
          break;
        case D3DRS_COLORWRITEENABLE1:
          if (likely(!Value != !oldValue))
            UpdateAnyColorWrites<1>();
          m_dirty.set(D3D9DeviceDirtyFlag::BlendState);
          break;
        case D3DRS_COLORWRITEENABLE2:
          if (likely(!Value != !oldValue))
            UpdateAnyColorWrites<2>();
          m_dirty.set(D3D9DeviceDirtyFlag::BlendState);
          break;
        case D3DRS_COLORWRITEENABLE3:
          if (likely(!Value != !oldValue))
            UpdateAnyColorWrites<3>();
          m_dirty.set(D3D9DeviceDirtyFlag::BlendState);
          break;

        case D3DRS_ALPHATESTENABLE: {
          UpdateAlphaToCoverangeAndAlphaTest();
          break;
        }

        case D3DRS_ALPHAFUNC:
          m_dirty.set(D3D9DeviceDirtyFlag::AlphaTestState);
          break;

        case D3DRS_BLENDFACTOR:
          BindBlendFactor();
          break;

        case D3DRS_MULTISAMPLEMASK:
          if (m_validSampleMask)
            m_dirty.set(D3D9DeviceDirtyFlag::MultiSampleState);
          break;

        case D3DRS_ZWRITEENABLE:
          if (likely(!Value != !oldValue)) {
            if (likely(m_state.depthStencil != nullptr
              && m_state.renderStates[D3DRS_ZENABLE])) {
              // Whether we write the depth has been changed => check for hazards
              UpdateActiveHazardsDS(std::numeric_limits<uint32_t>::max());
            }

            m_dirty.set(D3D9DeviceDirtyFlag::DepthStencilState);
          }
          break;
        case D3DRS_STENCILENABLE:
          if (likely(!Value != !oldValue)) {
            m_dirty.set(D3D9DeviceDirtyFlag::DepthStencilState);
          }
          break;
        case D3DRS_ZENABLE:
          if (likely(!Value != !oldValue)) {
            if (likely(m_state.depthStencil != nullptr)) {
              // The depth test has been enabled or disabled => check for hazards
              UpdateActiveHazardsDS(std::numeric_limits<uint32_t>::max());
            }

            m_dirty.set(D3D9DeviceDirtyFlag::DepthStencilState);
          }
          break;

        case D3DRS_ZFUNC:
        case D3DRS_TWOSIDEDSTENCILMODE:
        case D3DRS_STENCILFAIL:
        case D3DRS_STENCILZFAIL:
        case D3DRS_STENCILPASS:
        case D3DRS_STENCILFUNC:
        case D3DRS_CCW_STENCILFAIL:
        case D3DRS_CCW_STENCILZFAIL:
        case D3DRS_CCW_STENCILPASS:
        case D3DRS_CCW_STENCILFUNC:
        case D3DRS_STENCILMASK:
        case D3DRS_STENCILWRITEMASK:
          m_dirty.set(D3D9DeviceDirtyFlag::DepthStencilState);
          break;

        case D3DRS_STENCILREF:
          BindDepthStencilReference();
          break;

        case D3DRS_SCISSORTESTENABLE:
          m_dirty.set(D3D9DeviceDirtyFlag::ViewportScissor);
          break;

        case D3DRS_SRGBWRITEENABLE:
          m_dirty.set(D3D9DeviceDirtyFlag::Framebuffer);
          break;

        case D3DRS_DEPTHBIAS:
        case D3DRS_SLOPESCALEDEPTHBIAS:
          m_dirty.set(D3D9DeviceDirtyFlag::DepthBias);
          break;

        case D3DRS_CULLMODE:
        case D3DRS_FILLMODE:
        case D3DRS_MULTISAMPLEANTIALIAS:
          m_dirty.set(D3D9DeviceDirtyFlag::RasterizerState);
          break;

        case D3DRS_CLIPPLANEENABLE:
          if (!Value != !oldValue)
            m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);

          m_dirty.set(D3D9DeviceDirtyFlag::ClipPlanes);
          break;

        case D3DRS_ALPHAREF:
          UpdatePushConstant<D3D9RenderStateItem::AlphaRef>();
          break;

        case D3DRS_TEXTUREFACTOR:
          m_dirty.set(D3D9DeviceDirtyFlag::FFPixelData);
          break;

        case D3DRS_DIFFUSEMATERIALSOURCE:
        case D3DRS_AMBIENTMATERIALSOURCE:
        case D3DRS_SPECULARMATERIALSOURCE:
        case D3DRS_EMISSIVEMATERIALSOURCE:
        case D3DRS_COLORVERTEX:
        case D3DRS_LIGHTING:
        case D3DRS_NORMALIZENORMALS:
        case D3DRS_LOCALVIEWER:
          m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);
          break;

        case D3DRS_AMBIENT:
          m_dirty.set(D3D9DeviceDirtyFlag::FFVertexData);
          break;

        case D3DRS_SPECULARENABLE:
          m_dirty.set(D3D9DeviceDirtyFlag::FFPixelShader);
          break;

        case D3DRS_FOGENABLE:
        case D3DRS_FOGVERTEXMODE:
        case D3DRS_FOGTABLEMODE:
          m_dirty.set(D3D9DeviceDirtyFlag::FogState);
          break;

        case D3DRS_RANGEFOGENABLE:
          m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);
          break;

        case D3DRS_FOGCOLOR:
          m_dirty.set(D3D9DeviceDirtyFlag::FogColor);
          break;

        case D3DRS_FOGSTART:
          m_dirty.set(D3D9DeviceDirtyFlag::FogScale);
          break;

        case D3DRS_FOGEND:
          m_dirty.set(D3D9DeviceDirtyFlag::FogScale);
          m_dirty.set(D3D9DeviceDirtyFlag::FogEnd);
          break;

        case D3DRS_FOGDENSITY:
          m_dirty.set(D3D9DeviceDirtyFlag::FogDensity);
          break;

        case D3DRS_POINTSIZE: {
          const uint32_t vendorId = m_adapter->GetVendorId();

          // AMD's driver hack for ATOC, RESZ, INST and CENT (also supported on Nvidia)
          if (likely(vendorId != intelVendorId)) {
            // ATOC (AMD specific)
            constexpr uint32_t AlphaToCoverageEnable  = uint32_t(D3D9Format::A2M1);
            constexpr uint32_t AlphaToCoverageDisable = uint32_t(D3D9Format::A2M0);

            if ((Value == AlphaToCoverageEnable
              || Value == AlphaToCoverageDisable) &&
                 vendorId == amdVendorId &&
                 !m_isD3D8Compatible) {
              UpdateAlphaToCoverangeAndAlphaTest();
              break;
            }

            // RESZ (AMD specific, also advertised and exposed
            // in D3D8 - once supported by Intel as well,
            // however modern drivers do not expose it)
            constexpr uint32_t RESZ = 0x7fa05000;
            if (unlikely(Value == RESZ && vendorId == amdVendorId)) {
              ResolveZ();
              break;
            }

            // INST (AMD specific)
            if (unlikely(Value == uint32_t(D3D9Format::INST) &&
                         vendorId == amdVendorId &&
                         !m_isD3D8Compatible)) {
              // Geometry instancing is supported by SM3, but ATI/AMD
              // exposed this hack to retroactively enable it on their
              // SM2-capable hardware. It's esentially a no-op.
              break;
            }

            // CENT (AMD & Nvidia)
            if (unlikely(Value == uint32_t(D3D9Format::CENT) &&
                         !m_isD3D8Compatible)) {
              // Centroid (alternate pixel center) hack.
              // Taken into account anyway, so yet another no-op.
              break;
            }
          }

          UpdatePushConstant<D3D9RenderStateItem::PointSize>();
          break;
        }

        case D3DRS_POINTSIZE_MIN:
          UpdatePushConstant<D3D9RenderStateItem::PointSizeMin>();
          break;

        case D3DRS_POINTSIZE_MAX:
          UpdatePushConstant<D3D9RenderStateItem::PointSizeMax>();
          break;

        case D3DRS_POINTSCALE_A:
        case D3DRS_POINTSCALE_B:
        case D3DRS_POINTSCALE_C:
          m_dirty.set(D3D9DeviceDirtyFlag::PointScale);
          break;

        case D3DRS_POINTSCALEENABLE:
        case D3DRS_POINTSPRITEENABLE:
          // Nothing to do here!
          // This is handled in UpdatePointMode.
          break;

        case D3DRS_SHADEMODE:
          m_dirty.set(D3D9DeviceDirtyFlag::RasterizerState);
          break;

        case D3DRS_TWEENFACTOR:
          m_dirty.set(D3D9DeviceDirtyFlag::FFVertexData);
          break;

        case D3DRS_VERTEXBLEND:
          m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);
          break;

        case D3DRS_INDEXEDVERTEXBLENDENABLE:
          if (CanSWVP() && Value)
            m_dirty.set(D3D9DeviceDirtyFlag::FFVertexBlend);

          m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);
          break;

        case D3DRS_ADAPTIVETESS_Y: {
          const uint32_t vendorId = m_adapter->GetVendorId();

          // Nvidia's driver hack for ATOC (also supported on Intel), COPM and SSAA
          if (likely(vendorId != amdVendorId && !m_isD3D8Compatible)) {
            // ATOC (Nvidia & Intel)
            constexpr uint32_t AlphaToCoverageEnable  = uint32_t(D3D9Format::ATOC);
            // Disabling both ATOC and SSAA is done using D3DFMT_UNKNOWN (0)
            constexpr uint32_t AlphaToCoverageDisable = 0;

            if (Value == AlphaToCoverageEnable
             || Value == AlphaToCoverageDisable) {
              UpdateAlphaToCoverangeAndAlphaTest();
              break;
            }

            // COPM (Nvidia specific)
            if (unlikely(Value == uint32_t(D3D9Format::COPM) &&
                         vendorId == nvidiaVendorId)) {
              // UE3 calls this MinimalNVIDIADriverShaderOptimization
              Logger::info("D3D9DeviceEx::SetRenderState: MinimalNVIDIADriverShaderOptimization is unsupported");
              break;
            }

            // SSAA (Nvidia specific)
            if (unlikely(Value == uint32_t(D3D9Format::SSAA) &&
                         vendorId == nvidiaVendorId)) {
              Logger::warn("D3D9DeviceEx::SetRenderState: Transparency supersampling (SSAA) is unsupported");
              break;
            }
          }
          break;
        }

        case D3DRS_ADAPTIVETESS_X:
        case D3DRS_ADAPTIVETESS_Z:
        case D3DRS_ADAPTIVETESS_W: {
          const uint32_t vendorId = m_adapter->GetVendorId();

          const bool nvdbEnabled = vendorId == nvidiaVendorId && IsNVDepthBoundsTestEnabled();

          if (nvdbEnabled || m_nvdbEnabled) {
            m_dirty.set(D3D9DeviceDirtyFlag::DepthBounds);

            if (likely(IsZTestEnabled()))
              m_dirty.set(D3D9DeviceDirtyFlag::Framebuffer);

            // NVDB state changes happen on D3DRS_ADAPTIVETESS_X,
            // whereas D3DRS_ADAPTIVETESS_Z and D3DRS_ADAPTIVETESS_W
            // are used to set the values for the depth bounds test
            if (State == D3DRS_ADAPTIVETESS_X && nvdbEnabled != m_nvdbEnabled)
              m_nvdbEnabled = nvdbEnabled;
          }
          break;
        }

        default:
          static bool s_errorShown[256];

          if (!std::exchange(s_errorShown[State], true))
            Logger::warn(str::format("D3D9DeviceEx::SetRenderState: Unhandled render state ", State));
          break;
      }
    }

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetRenderState(D3DRENDERSTATETYPE State, DWORD* pValue) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pValue == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(State > 255 || (State < D3DRS_ZENABLE && State != 0))) {
      return D3DERR_INVALIDCALL;
    }

    if (State < D3DRS_ZENABLE || State > D3DRS_BLENDOPALPHA)
      *pValue = 0;
    else
      *pValue = m_state.renderStates[State];

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateStateBlock(
          D3DSTATEBLOCKTYPE      Type,
          IDirect3DStateBlock9** ppSB) {
    D3D9DeviceLock lock = LockDevice();

    // A state block can not be created while another is being recorded.
    if (unlikely(ShouldRecord()))
      return D3DERR_INVALIDCALL;

    InitReturnPtr(ppSB);

    if (unlikely(ppSB == nullptr))
      return D3DERR_INVALIDCALL;

    D3D9StateBlockType stateBlockType = ConvertStateBlockType(Type);

    if (unlikely(stateBlockType == D3D9StateBlockType::Unknown)) {
      Logger::warn(str::format("D3D9DeviceEx::CreateStateBlock: Invalid state block type: ", Type));
      return D3DERR_INVALIDCALL;
    }

    try {
      const Com<D3D9StateBlock> sb = new D3D9StateBlock(this, stateBlockType);
      *ppSB = sb.ref();
      if (!m_isD3D8Compatible)
        m_losableResourceCounter++;

      return D3D_OK;
    }
    catch (const DxvkError & e) {
      Logger::err(e.message());
      return D3DERR_INVALIDCALL;
    }
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::BeginStateBlock() {
    D3D9DeviceLock lock = LockDevice();

    // Only one state block can be recorded at a given time.
    if (unlikely(ShouldRecord()))
      return D3DERR_INVALIDCALL;

    m_recorder = new D3D9StateBlock(this, D3D9StateBlockType::None);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::EndStateBlock(IDirect3DStateBlock9** ppSB) {
    D3D9DeviceLock lock = LockDevice();

    // Recording a state block can't end if recording hasn't been started.
    if (unlikely(ppSB == nullptr || !ShouldRecord()))
      return D3DERR_INVALIDCALL;

    InitReturnPtr(ppSB);

    *ppSB = m_recorder.ref();
    if (!m_isD3D8Compatible)
      m_losableResourceCounter++;
    m_recorder = nullptr;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetClipStatus(const D3DCLIPSTATUS9* pClipStatus) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pClipStatus == nullptr))
      return D3DERR_INVALIDCALL;

    m_state.clipStatus = *pClipStatus;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetClipStatus(D3DCLIPSTATUS9* pClipStatus) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pClipStatus == nullptr))
      return D3DERR_INVALIDCALL;

    *pClipStatus = m_state.clipStatus;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetTexture(DWORD Stage, IDirect3DBaseTexture9** ppTexture) {
    D3D9DeviceLock lock = LockDevice();

    if (ppTexture == nullptr)
      return D3DERR_INVALIDCALL;

    *ppTexture = nullptr;

    if (unlikely(InvalidSampler(Stage)))
      return D3D_OK;

    DWORD stateSampler = RemapSamplerState(Stage);

    *ppTexture = ref(m_state.textures[stateSampler]);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetTexture(DWORD Stage, IDirect3DBaseTexture9* pTexture) {
    BMVR_PROF("d3d9 SetTexture");
    if (unlikely(InvalidSampler(Stage)))
      return D3D_OK;

    if (pTexture != nullptr && Stage >= 1 && Stage <= 4
        && g_Game && g_Game->m_VR
        && pTexture->GetType() == D3DRTYPE_CUBETEXTURE)
      g_Game->m_VR->NoteSceneCubemap(pTexture);

    if (pTexture != nullptr && g_Game && g_Game->m_VR)
      pTexture = g_Game->m_VR->EyeRtSubstitute(pTexture);

    // The water shader has its reflection in sampler 2 (0 = refraction; the underside of the water has only that).
    if (Stage == 2)
      m_bmvrReflectionBound = pTexture != nullptr && g_Game && g_Game->m_VR && g_Game->m_VR->EyeRtIsWaterView(pTexture);

    if (unlikely(m_bmvrSharedTextures != 0 && pTexture != nullptr)) {
      D3D9CommonTexture* common = GetCommonTexture(pTexture);
      if (common != nullptr && common->m_bmvrShared)
        bmvr::NoteSharedTextureBound(this, pTexture);
    }

    DWORD stateSampler = RemapSamplerState(Stage);

    return SetStateTexture(stateSampler, pTexture);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetTextureStageState(
          DWORD                    Stage,
          D3DTEXTURESTAGESTATETYPE Type,
          DWORD*                   pValue) {
    auto dxvkType = RemapTextureStageStateType(Type);

    if (unlikely(pValue == nullptr))
      return D3DERR_INVALIDCALL;

    Stage = std::min(Stage, DWORD(caps::TextureStageCount - 1));
    dxvkType = std::min(dxvkType, D3D9TextureStageStateTypes(DXVK_TSS_COUNT - 1));

    *pValue = m_state.textureStages[Stage][dxvkType];

    return D3D_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetTextureStageState(
          DWORD                    Stage,
          D3DTEXTURESTAGESTATETYPE Type,
          DWORD                    Value) {
    return SetStateTextureStageState(Stage, RemapTextureStageStateType(Type), Value);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetSamplerState(
          DWORD               Sampler,
          D3DSAMPLERSTATETYPE Type,
          DWORD*              pValue) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pValue == nullptr))
      return D3DERR_INVALIDCALL;

    *pValue = 0;

    if (unlikely(InvalidSampler(Sampler)))
      return D3D_OK;

    Sampler = RemapSamplerState(Sampler);

    *pValue = m_state.samplerStates[Sampler][Type];

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetSamplerState(
          DWORD               Sampler,
          D3DSAMPLERSTATETYPE Type,
          DWORD               Value) {
    if (unlikely(InvalidSampler(Sampler)))
      return D3D_OK;

    uint32_t stateSampler = RemapSamplerState(Sampler);

    return SetStateSamplerState(stateSampler, Type, Value);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::ValidateDevice(DWORD* pNumPasses) {
    D3D9DeviceLock lock = LockDevice();

    if (pNumPasses != nullptr)
      *pNumPasses = 1;

    return IsDeviceLost() ? D3DERR_DEVICELOST : D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetPaletteEntries(UINT PaletteNumber, const PALETTEENTRY* pEntries) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pEntries == nullptr))
      return D3DERR_INVALIDCALL;

    auto texturePalettesIter = m_state.texturePalettes.find(PaletteNumber);

    // if the palette doesn't already exist (likely), create a new element
    if (likely(texturePalettesIter == m_state.texturePalettes.end())) {
      // D3D9 documentation: "IDirect3DDevice9::SetPaletteEntries updates all of a palette's
      // 256 entries. Each entry is a PALETTEENTRY structure of the format D3DFMT_A8R8G8B8."
      std::array<PALETTEENTRY, PaletteEntryCount> paletteEntry;
      memcpy(&paletteEntry[0], pEntries, sizeof(PALETTEENTRY) * PaletteEntryCount);

      m_state.texturePalettes.emplace(std::piecewise_construct,
                                      std::forward_as_tuple(PaletteNumber),
                                      std::forward_as_tuple(paletteEntry));
    // if the pallete already exists, update the palette entry array
    } else {
      memcpy(&texturePalettesIter->second[0], pEntries, sizeof(PALETTEENTRY) * PaletteEntryCount);
    }

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetPaletteEntries(UINT PaletteNumber, PALETTEENTRY* pEntries) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pEntries == nullptr))
      return D3DERR_INVALIDCALL;

    auto texturePalettesIter = m_state.texturePalettes.find(PaletteNumber);

    if (unlikely(texturePalettesIter == m_state.texturePalettes.end())) {
      Logger::warn(str::format("D3D9DeviceEx::GetPaletteEntries: Invalid PaletteNumber: ", PaletteNumber));
      return D3DERR_INVALIDCALL;
    }

    memcpy(pEntries, &texturePalettesIter->second[0], sizeof(PALETTEENTRY) * PaletteEntryCount);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetCurrentTexturePalette(UINT PaletteNumber) {
    D3D9DeviceLock lock = LockDevice();

    // TODO: Use the PaletteNumber and coresponding texture palette entries
    // to translate all paletted textures for all active texture stages.
    // See: https://learn.microsoft.com/en-us/windows/win32/direct3d9/texture-palettes
    m_state.texturePaletteNumber = PaletteNumber;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetCurrentTexturePalette(UINT *PaletteNumber) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(PaletteNumber == nullptr))
      return D3DERR_INVALIDCALL;

    *PaletteNumber = m_state.texturePaletteNumber;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetScissorRect(const RECT* pRect) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pRect == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(ShouldRecord()))
      return m_recorder->SetScissorRect(pRect);

    if (m_state.scissorRect == *pRect)
      return D3D_OK;

    m_state.scissorRect = *pRect;

    m_dirty.set(D3D9DeviceDirtyFlag::ViewportScissor);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetScissorRect(RECT* pRect) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pRect == nullptr))
      return D3DERR_INVALIDCALL;

    *pRect = m_state.scissorRect;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetSoftwareVertexProcessing(BOOL bSoftware) {
    D3D9DeviceLock lock = LockDevice();

    if (bSoftware && !CanSWVP())
      return D3DERR_INVALIDCALL;

    if (!bSoftware && (m_behaviorFlags & D3DCREATE_SOFTWARE_VERTEXPROCESSING))
      return D3DERR_INVALIDCALL;

    m_isSWVP = bSoftware;

    return D3D_OK;
  }


  BOOL    STDMETHODCALLTYPE D3D9DeviceEx::GetSoftwareVertexProcessing() {
    D3D9DeviceLock lock = LockDevice();

    return m_isSWVP;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetNPatchMode(float nSegments) {
    D3D9DeviceLock lock = LockDevice();

    m_state.nPatchSegments = nSegments;

    return D3D_OK;
  }


  float   STDMETHODCALLTYPE D3D9DeviceEx::GetNPatchMode() {
    D3D9DeviceLock lock = LockDevice();

    return m_state.nPatchSegments;
  }


  // Black Mesa's deferred flashlight light draw gets the light position (ps c8, w = range
  // 1000), its direction (c11) and the world-to-shadow matrix twice (c14-c17 = c18-c21).
  // In stereo the first-drawn eye gets the matrix of the previous frame while position,
  // direction and the shadow map are current, so its shadow trails the light while the
  // flashlight moves (2026-10-30, left eye). Rebuild the matrix from c8/c11, keeping the
  // projection scale and depth terms of the matrix the game set (roll 0, square frustum).
  void D3D9DeviceEx::BmvrFixFlashlightShadowMatrix() {
    if (!g_BmvrFlashlightMatrixFix)
      return;
    const auto& c = m_state.psConsts->fConsts;
    const float* P = c[8].data;
    const float* F = c[11].data;
    if (P[3] != 1000.0f)
      return;
    for (uint32_t r = 14; r < 18; r++)
      for (uint32_t k = 0; k < 4; k++)
        if (c[r].data[k] != c[r + 4].data[k])
          return;
    const float* oR = c[14].data;
    const float* oU = c[15].data;
    const float* oD = c[16].data;
    const float* oF = c[17].data;
    auto dot3 = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const float lenF = std::sqrt(dot3(F, F));
    const float lenOF = std::sqrt(dot3(oF, oF));
    const float cot = std::sqrt(dot3(oR, oR));
    if (std::fabs(lenF - 1.0f) > 0.02f || std::fabs(lenOF - 1.0f) > 0.02f || cot < 0.3f || cot > 5.0f)
      return;
    if (std::fabs(oR[2]) > 0.01f * cot || dot3(F, oF) < 0.9f)
      return;
    if (std::fabs(-dot3(oF, P) - oF[3]) > 20.0f)
      return;
    // Right = forward x world up (roll 0), up = right x forward; signs as in the game's matrix.
    float R[3] = { F[1], -F[0], 0.0f };
    const float lenR = std::sqrt(R[0] * R[0] + R[1] * R[1]);
    if (lenR < 0.05f)
      return;
    R[0] /= lenR; R[1] /= lenR;
    if (dot3(R, oR) < 0.0f) { R[0] = -R[0]; R[1] = -R[1]; }
    float U[3] = { R[1] * F[2] - R[2] * F[1], R[2] * F[0] - R[0] * F[2], R[0] * F[1] - R[1] * F[0] };
    if (dot3(U, oU) < 0.0f) { U[0] = -U[0]; U[1] = -U[1]; U[2] = -U[2]; }
    const float depthScale = std::sqrt(dot3(oD, oD)) / lenOF;
    const float depthBias = oD[3] - depthScale * oF[3];
    const float fw = -dot3(F, P);
    const float rows[8][4] = {
      { cot * R[0], cot * R[1], cot * R[2], -cot * dot3(R, P) },
      { cot * U[0], cot * U[1], cot * U[2], -cot * dot3(U, P) },
      { depthScale * F[0], depthScale * F[1], depthScale * F[2], depthScale * fw + depthBias },
      { F[0], F[1], F[2], fw },
      { cot * R[0], cot * R[1], cot * R[2], -cot * dot3(R, P) },
      { cot * U[0], cot * U[1], cot * U[2], -cot * dot3(U, P) },
      { depthScale * F[0], depthScale * F[1], depthScale * F[2], depthScale * fw + depthBias },
      { F[0], F[1], F[2], fw },
    };
    if (g_BmvrD3dDrawTrace)
      bmvr::Log("trace: d3d flashlight matrix c16 %.4f %.4f %.4f %.2f -> %.4f %.4f %.4f %.2f",
        oD[0], oD[1], oD[2], oD[3], rows[2][0], rows[2][1], rows[2][2], rows[2][3]);
    SetShaderConstants<DxsoProgramTypes::PixelShader, D3D9ConstantType::Float>(14, &rows[0][0], 8);
  }


  // Off-centre eyes (OffCenterEyes) put the projection's m02/m12 terms into
  // cViewProj rows 0/1 (c8/c9): row0 = m00 * right + m02 * forward. Black
  // Mesa's rope g-buffer shader (cable) turns its tangent frame into view space
  // with dp3 against those rows, so the normal it writes gets m02 * its forward
  // component added sideways: about 24 degrees on the PS VR2, opposite per eye.
  // The deferred spotlight's normal-offset shadow bias then moved one eye's
  // rope samples into the rope's own shadow (left eye: ropes dark over a lit
  // wall, right eye lit). Such shaders read c253-c255 instead of c8-c10 for
  // those dp3s; per draw they get the rows without their forward part, which
  // is exactly c8-c10 on a centred projection.
  namespace {
    constexpr uint32_t kBmvrVpnReg = 253;

    uint32_t BmvrRegType(uint32_t tok) {
      return ((tok >> 28) & 0x7u) | ((tok >> 8) & 0x18u);
    }

    // Returns the patched copy, or an empty vector when the shader has no
    // "dp3 oN, x, c8|c9|c10" or already uses c253-c255.
    std::vector<DWORD> BmvrPatchViewProjNormals(const DWORD* code, uint32_t& patched) {
      patched = 0;
      std::vector<DWORD> out;
      if (!code || (code[0] & 0xFFFF0000u) != 0xFFFE0000u || ((code[0] >> 8) & 0xFFu) < 3)
        return out;
      constexpr uint32_t kConst = 2, kOutput = 6;  // D3DSPR_CONST, D3DSPR_OUTPUT (vs_3_0)
      // Pass 1: find dp3s to patch; give up if c253-c255 are already in use.
      std::vector<size_t> sites;
      size_t i = 1;
      for (int guard = 0; guard < 65536; ++guard) {
        const DWORD tok = code[i];
        if (tok == 0x0000FFFFu)
          break;
        const uint32_t op = tok & 0xFFFFu;
        if (op == 0xFFFEu) {  // comment
          i += 1 + ((tok >> 16) & 0x7FFFu);
          continue;
        }
        const uint32_t len = (tok >> 24) & 0xFu;
        // def/defi/defb: only the destination is a register token, the rest are values.
        const uint32_t regTokens = (op == 0x51 || op == 0x30 || op == 0x2F) ? (len ? 1u : 0u) : len;
        for (uint32_t k = 1; k <= regTokens; ++k) {
          const DWORD t = code[i + k];
          if ((t & 0x80000000u) && BmvrRegType(t) == kConst && (t & 0x7FFu) >= kBmvrVpnReg && (t & 0x7FFu) <= kBmvrVpnReg + 2)
            return out;
        }
        if (op == 8 /* dp3 */ && len == 3) {
          const DWORD dst = code[i + 1];
          if (BmvrRegType(dst) == kOutput && !(dst & (1u << 13))) {
            for (uint32_t k = 2; k <= 3; ++k) {
              const DWORD t = code[i + k];
              const uint32_t reg = t & 0x7FFu;
              if (BmvrRegType(t) == kConst && !(t & (1u << 13)) && reg >= 8 && reg <= 10)
                sites.push_back(i + k);
            }
          }
        }
        i += 1 + len;
      }
      if (sites.empty())
        return out;
      out.assign(code, code + i + 1);
      for (size_t at : sites)
        out[at] = (out[at] & ~0x7FFu) | (kBmvrVpnReg + ((out[at] & 0x7FFu) - 8));
      patched = uint32_t(sites.size());
      return out;
    }
  }

  bool D3D9DeviceEx::BmvrViewProjNormalsBegin(float saved[12]) {
    auto* vs = m_state.vertexShader.ptr();
    if (likely(!vs || !vs->bmvrViewProjNormals))
      return false;
    const auto& c = m_state.vsConsts->fConsts;
    for (uint32_t r = 0; r < 3; r++)
      for (uint32_t k = 0; k < 4; k++)
        saved[r * 4 + k] = c[kBmvrVpnReg + r].data[k];
    float rows[3][4] = {};
    for (uint32_t r = 0; r < 3; r++)
      for (uint32_t k = 0; k < 4; k++)
        rows[r][k] = c[8 + r].data[k];
    const float* f = c[11].data;
    const float ff = f[0] * f[0] + f[1] * f[1] + f[2] * f[2];
    if (bmvr::g_ViewProjNormalFix && ff > 1e-6f) {
      for (uint32_t r = 0; r < 2; r++) {
        const float d = (rows[r][0] * f[0] + rows[r][1] * f[1] + rows[r][2] * f[2]) / ff;
        for (uint32_t k = 0; k < 3; k++)
          rows[r][k] -= d * f[k];
      }
    }
    SetShaderConstants<DxsoProgramTypes::VertexShader, D3D9ConstantType::Float>(kBmvrVpnReg, &rows[0][0], 3);
    return true;
  }

  void D3D9DeviceEx::BmvrViewProjNormalsEnd(const float saved[12]) {
    SetShaderConstants<DxsoProgramTypes::VertexShader, D3D9ConstantType::Float>(kBmvrVpnReg, saved, 3);
  }

  // Screen-aligned particles (Source spritecard, ORIENTATION 0: smoke, fog,
  // steam) add their corner offsets in view space: viewPos = mul4x3(pos,
  // cModelView); viewPos.xy += corner; projPos = mul(viewPos, cProj). In a
  // headset the view rolls with the head, so the sprites rolled with it.
  // Per draw, cModelView gets the view turned about its forward axis until
  // world up is straight up in it, and cProj the opposite turn: every particle
  // centre lands where it did, only the corner offsets are turned so the
  // sprite's up follows world up. They still turn with head yaw (billboards).
  // One angle per draw (world up through the image centre); fades out looking
  // straight up or down, where the horizon has no direction.
  namespace {
    // CTAB register (first index) of a float constant, or -1.
    int BmvrCtabFloatReg(const DWORD* code, const char* name, uint32_t minCount) {
      size_t i = 1;
      for (int guard = 0; guard < 65536; ++guard) {
        const DWORD tok = code[i];
        if (tok == 0x0000FFFFu)
          return -1;
        if ((tok & 0xFFFFu) != 0xFFFEu)
          return -1;  // the constant table comes before the first instruction
        const uint32_t words = (tok >> 16) & 0x7FFFu;
        if (words >= 7 && code[i + 1] == 0x42415443u /* 'CTAB' */) {
          const auto* base = reinterpret_cast<const uint8_t*>(&code[i + 2]);
          const uint32_t bytes = (words - 1) * 4;
          const auto* hdr = reinterpret_cast<const uint32_t*>(base);
          const uint32_t count = hdr[3], info = hdr[4];
          if (info >= bytes || count > 4096 || info + count * 20ull > bytes)
            return -1;
          for (uint32_t c = 0; c < count; ++c) {
            const uint8_t* e = base + info + c * 20;
            uint32_t nameOff;
            uint16_t set, reg, regCount;
            std::memcpy(&nameOff, e, 4);
            std::memcpy(&set, e + 4, 2);
            std::memcpy(&reg, e + 6, 2);
            std::memcpy(&regCount, e + 8, 2);
            if (nameOff >= bytes)
              continue;
            const char* n = reinterpret_cast<const char*>(base + nameOff);
            if (strnlen(n, bytes - nameOff) < bytes - nameOff && std::strcmp(n, name) == 0)
              return (set == 2 /* D3DXRS_FLOAT4 */ && regCount >= minCount) ? int(reg) : -1;
          }
          return -1;
        }
        i += 1 + words;
      }
      return -1;
    }

    // True when every instruction that reads c[mv..mv+2] or c[proj..proj+3]
    // is a dp4 (the column layout the per-draw turn assumes).
    bool BmvrParticleRegsDp4Only(const DWORD* code, int mv, int proj) {
      constexpr uint32_t kConst = 2;
      size_t i = 1;
      bool seenMv = false, seenProj = false;
      for (int guard = 0; guard < 65536; ++guard) {
        const DWORD tok = code[i];
        if (tok == 0x0000FFFFu)
          break;
        const uint32_t op = tok & 0xFFFFu;
        if (op == 0xFFFEu) {
          i += 1 + ((tok >> 16) & 0x7FFFu);
          continue;
        }
        const uint32_t len = (tok >> 24) & 0xFu;
        if (op == 0x51 || op == 0x30 || op == 0x2F) {  // def/defi/defb
          const DWORD t = code[i + 1];
          const int reg = int(t & 0x7FFu);
          if (BmvrRegType(t) == kConst && ((reg >= mv && reg < mv + 3) || (reg >= proj && reg < proj + 4)))
            return false;
          i += 1 + len;
          continue;
        }
        for (uint32_t k = 2; k <= len; ++k) {
          const DWORD t = code[i + k];
          if (!(t & 0x80000000u) || BmvrRegType(t) != kConst)
            continue;
          const int reg = int(t & 0x7FFu);
          const bool inMv = reg >= mv && reg < mv + 3;
          const bool inProj = reg >= proj && reg < proj + 4;
          if (!inMv && !inProj)
            continue;
          if (op != 9 /* dp4 */ || (t & (1u << 13)) /* relative */)
            return false;
          seenMv |= inMv;
          seenProj |= inProj;
        }
        i += 1 + len;
      }
      return seenMv && seenProj;
    }
  }

  bool D3D9DeviceEx::BmvrSpriteFaceBegin(float saved[16], bool& facing) {
    facing = false;
    auto* vs = m_state.vertexShader.ptr();
    if (likely(!vs || !vs->bmvrSpriteFace))
      return false;
    const auto& c = m_state.vsConsts->fConsts;
    std::memcpy(saved, c[bmvr::kSpriteFaceConstReg].data, 16 * sizeof(float));
    float k[16];
    if (bmvr::g_SpriteFace && g_Game && g_Game->m_VR && g_Game->m_VR->m_IsVREnabled) {
      bool eye = false;
      const bmvr::SpriteFaceView view = bmvr::SpriteFaceViewFor(c[vs->bmvrParticleModelView].data, &eye);
      bmvr::SpriteFaceConstants(&view, k);
      facing = true;
      static std::atomic<int> s_log[2];
      if (s_log[eye].fetch_add(1) < 4)
        bmvr::Log("SpriteFace: VS %p %s, player point in view (%.2f, %.2f, %.2f)", (void*)vs,
          eye ? "eye view" : "other view (faces its own camera)", view.player[0], view.player[1], view.player[2]);
    } else {
      bmvr::SpriteFaceConstants(nullptr, k);
    }
    SetShaderConstants<DxsoProgramTypes::VertexShader, D3D9ConstantType::Float>(bmvr::kSpriteFaceConstReg, k, bmvr::kSpriteFaceConstCount);
    return true;
  }

  void D3D9DeviceEx::BmvrSpriteFaceEnd(const float saved[16]) {
    SetShaderConstants<DxsoProgramTypes::VertexShader, D3D9ConstantType::Float>(bmvr::kSpriteFaceConstReg, saved, bmvr::kSpriteFaceConstCount);
  }

  bool D3D9DeviceEx::BmvrParticleLevelBegin(float saved[28]) {
    auto* vs = m_state.vertexShader.ptr();
    if (likely(!vs || vs->bmvrParticleModelView < 0))
      return false;
    if (!bmvr::g_ParticleLevel || !g_Game || !g_Game->m_VR || !g_Game->m_VR->m_IsVREnabled)
      return false;
    const uint32_t mv = uint32_t(vs->bmvrParticleModelView);
    const uint32_t pr = uint32_t(vs->bmvrParticleProj);
    const auto& c = m_state.vsConsts->fConsts;
    // World up in view space = the z column of the view rotation.
    const float ux = c[mv].data[2], uy = c[mv + 1].data[2];
    const float n = std::sqrt(ux * ux + uy * uy);
    if (n < 1e-4f)
      return false;
    // Turn that maps the view's up (0,1) onto world up's direction (ux,uy).
    float phi = std::atan2(-ux, uy);
    // Looking almost straight up/down: no horizon, ease back to stock.
    const float fullFrom = 0.2f;
    const float len = std::sqrt(ux * ux + uy * uy + c[mv + 2].data[2] * c[mv + 2].data[2]);
    if (len > 1e-6f && n / len < fullFrom)
      phi *= (n / len) / fullFrom;
    if (std::fabs(phi) < 1e-4f)
      return false;
    const float cs = std::cos(phi), sn = std::sin(phi);
    for (uint32_t k = 0; k < 4; k++) {
      saved[k] = c[mv].data[k];
      saved[4 + k] = c[mv + 1].data[k];
    }
    for (uint32_t r = 0; r < 4; r++)
      for (uint32_t k = 0; k < 4; k++)
        saved[12 + r * 4 + k] = c[pr + r].data[k];
    // View position in the levelled view: v' = Rz(-phi) v.
    float rows[2][4];
    for (uint32_t k = 0; k < 4; k++) {
      rows[0][k] = cs * saved[k] + sn * saved[4 + k];
      rows[1][k] = -sn * saved[k] + cs * saved[4 + k];
    }
    // Projection of Rz(phi) v': each output's x/y coefficients turned by Rz(phi)^T.
    float proj[4][4];
    for (uint32_t r = 0; r < 4; r++) {
      const float* p = &saved[12 + r * 4];
      proj[r][0] = cs * p[0] + sn * p[1];
      proj[r][1] = -sn * p[0] + cs * p[1];
      proj[r][2] = p[2];
      proj[r][3] = p[3];
    }
    SetShaderConstants<DxsoProgramTypes::VertexShader, D3D9ConstantType::Float>(mv, &rows[0][0], 2);
    SetShaderConstants<DxsoProgramTypes::VertexShader, D3D9ConstantType::Float>(pr, &proj[0][0], 4);
    static std::atomic<int> s_log{0};
    if (s_log.fetch_add(1) < 4)
      bmvr::Log("ParticleLevel: VS %p turned %.1f deg (eye %d)", (void*)vs, phi * 57.2958f, g_Game->m_VR->m_StereoEye);
    return true;
  }

  void D3D9DeviceEx::BmvrParticleLevelEnd(const float saved[28]) {
    auto* vs = m_state.vertexShader.ptr();
    SetShaderConstants<DxsoProgramTypes::VertexShader, D3D9ConstantType::Float>(uint32_t(vs->bmvrParticleModelView), saved, 2);
    SetShaderConstants<DxsoProgramTypes::VertexShader, D3D9ConstantType::Float>(uint32_t(vs->bmvrParticleProj), saved + 12, 4);
  }

  D3D9Texture2D* D3D9DeviceEx::BmvrGodRaySmallBlur(D3D9CommonTexture* full, bool create) {
    const int scale = bmvr::GodRayBlurDivisor();
    if (full == nullptr || scale <= 1)
      return nullptr;
    const auto* fd = full->Desc();
    const UINT w = std::max<UINT>(1u, (fd->Width + scale - 1) / scale);
    const UINT h = std::max<UINT>(1u, (fd->Height + scale - 1) / scale);
    auto it = m_bmvrGrSmall.find(full);
    if (it != m_bmvrGrSmall.end()) {
      const auto* sd = it->second->GetCommonTexture()->Desc();
      if (sd->Width == w && sd->Height == h && sd->Format == fd->Format)
        return it->second.ptr();
      if (!create)
        return nullptr;
      m_bmvrGrSmall.erase(it);
    }
    if (!create)
      return nullptr;
    if (m_bmvrGrSmall.size() >= 8)
      m_bmvrGrSmall.clear();   // stale entries (map changes)
    IDirect3DTexture9* t = nullptr;
    if (FAILED(CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFORMAT(fd->Format), D3DPOOL_DEFAULT, &t, nullptr)) || !t) {
      bmvr::Log("God rays: blur stand-in %ux%u could not be created, full size kept", w, h);
      return nullptr;
    }
    Com<D3D9Texture2D, false> smallTex = static_cast<D3D9Texture2D*>(t);
    t->Release();
    if (!m_bmvrGrSmallLogged) {
      m_bmvrGrSmallLogged = true;
      bmvr::Log("God rays: blur at 1/%d size (%ux%u instead of %ux%u)", scale, w, h, fd->Width, fd->Height);
    }
    D3D9Texture2D* ptr = smallTex.ptr();
    m_bmvrGrSmall.emplace(full, std::move(smallTex));
    return ptr;
  }

  // The eye + inverse view-projection of the current draw (vr_godrays.h GodRayView).
  bool D3D9DeviceEx::BmvrGodRayDrawView(int eye, float view[20]) {
    float vp[16];
    for (uint32_t r = 0; r < 4; r++)
      std::memcpy(vp + r * 4, m_state.vsConsts->fConsts[8 + r].data, sizeof(float) * 4);
    const bool ok = bmvr::GodRayView(vp, view);
    if (!ok && !m_bmvrGrViewLogged) {
      m_bmvrGrViewLogged = true;
      bmvr::Log("God rays: no view in the draw's constants (eye %d), stock sun and mask", eye);
    }
    if (bmvr::g_GodRayLog >= 1.f) {
      const float* e = m_state.psConsts->fConsts[51].data;
      bmvr::Log("God rays trace: draw view ok %d eye %d at (%.2f %.2f %.2f), light/fog pass constants at (%.2f %.2f %.2f)",
        int(ok), eye, view[0], view[1], view[2], e[0], e[1], e[2]);
    }
    return ok;
  }

  bool D3D9DeviceEx::BmvrGodRayBegin(BmvrGodRaySaved& saved) {
    auto* vs = m_state.vertexShader.ptr();
    auto* ps = m_state.pixelShader.ptr();
    if (likely((!vs || !vs->bmvrGrMask) && (!ps || (!ps->bmvrGrBlur && !ps->bmvrGrFinal))))
      return false;
    const int eye = bmvr::CurrentDrawEye();
    static std::atomic<int> s_seen{0};
    if (s_seen.fetch_add(1) < 6)
      bmvr::Log("God rays: %s draw, eye %d, light depth %.6f",
        (ps && ps->bmvrGrBlur) ? "blur" : (ps && ps->bmvrGrFinal) ? "final" : "mask", eye,
        m_state.vsConsts->fConsts[27].data[2]);
    bool any = false;
    if (ps && (ps->bmvrGrBlur || ps->bmvrGrFinal)) {
      if (ps->bmvrGrBlur)
        bmvr::GodRayNoteBlur(eye, m_state.psConsts->fConsts[10].data);
      // GodRayDiscWorld / GodRayFadeWorld: the final pass measures the sun disc / glow fade on a
      // level plane facing the light (vr_godrays.h GodRaySunPatchPs).
      if (ps->bmvrGrFinal && (bmvr::g_GodRayDiscWorld || bmvr::g_GodRayFadeWorld) && !ps->bmvrGrSunFailed && !ps->bmvrGrSunCode.empty()) {
        const auto& pc = m_state.psConsts->fConsts;
        if (bmvr::g_GodRayLog >= 1.f)
          bmvr::Log("God rays trace: final eye %d c10 %.3f %.3f %.4f %.3f c11.w %.3f c14 %.3f %.3f %.3f %.3f c15 %.3f %.3f %.3f %.3f gTime %.2f",
            eye, pc[10].data[0], pc[10].data[1], pc[10].data[2], pc[10].data[3], pc[11].data[3],
            pc[14].data[0], pc[14].data[1], pc[14].data[2], pc[14].data[3],
            pc[15].data[0], pc[15].data[1], pc[15].data[2], pc[15].data[3], pc[17].data[0]);
        float view[20] = {}, c[20];
        if (BmvrGodRayDrawView(eye, view) && bmvr::GodRaySunConstants(eye, pc[10].data, view, view + 4, c)) {
          if (ps->bmvrGrSunPs == nullptr) {
            IDirect3DPixelShader9* created = nullptr;
            if (FAILED(CreatePixelShader(reinterpret_cast<const DWORD*>(ps->bmvrGrSunCode.data()), &created)) || !created) {
              ps->bmvrGrSunFailed = true;
              bmvr::Log("God rays: sun-plane final shader rejected, game's final pass kept");
            } else {
              ps->bmvrGrSunPs = static_cast<D3D9PixelShader*>(created);
              created->Release();
              bmvr::Log("God rays: sun-plane final pass on (%u tokens)", unsigned(ps->bmvrGrSunCode.size()));
            }
          }
          if (ps->bmvrGrSunPs != nullptr) {
            saved.ps = ps;
            saved.psSwapped = true;
            SetPixelShader(ps->bmvrGrSunPs.ptr());
            SetShaderConstants<DxsoProgramTypes::PixelShader, D3D9ConstantType::Float>(
              bmvr::kGodRaySunConstReg, c, 5);
            any = true;
          }
        }
      }
      // GodRayJitter: the blur's taps start at a per-pixel offset.
      if (ps->bmvrGrBlur && bmvr::g_GodRayJitter && !ps->bmvrGrJitterFailed && !ps->bmvrGrJitterCode.empty()) {
        if (ps->bmvrGrJitterPs == nullptr) {
          IDirect3DPixelShader9* created = nullptr;
          if (FAILED(CreatePixelShader(reinterpret_cast<const DWORD*>(ps->bmvrGrJitterCode.data()), &created)) || !created) {
            ps->bmvrGrJitterFailed = true;
            bmvr::Log("God rays: jittered blur shader rejected, game's blur kept");
          } else {
            ps->bmvrGrJitterPs = static_cast<D3D9PixelShader*>(created);
            created->Release();
          }
        }
        if (ps->bmvrGrJitterPs != nullptr) {
          saved.ps = ps;
          saved.psSwapped = true;
          SetPixelShader(ps->bmvrGrJitterPs.ptr());
          any = true;
        }
      }
      // GodRayBlurScale: the blur writes our smaller target; anything that
      // samples a blur result (final pass, a second blur pass) reads it,
      // filtered linearly.
      if (bmvr::GodRayBlurDivisor() > 1) {
        for (DWORD i = 0; i < 4; i++) {
          IDirect3DBaseTexture9* t = m_state.textures[i];
          if (t == nullptr || t->GetType() != D3DRTYPE_TEXTURE)
            continue;
          D3D9Texture2D* smallTex = BmvrGodRaySmallBlur(GetCommonTexture(t), false);
          if (smallTex == nullptr)
            continue;
          const DWORD st = RemapSamplerState(i);
          saved.tex[i] = t;
          saved.filter[i][0] = m_state.samplerStates[st][D3DSAMP_MINFILTER];
          saved.filter[i][1] = m_state.samplerStates[st][D3DSAMP_MAGFILTER];
          saved.filter[i][2] = m_state.samplerStates[st][D3DSAMP_MIPFILTER];
          saved.texSwapped |= 1u << i;
          SetStateTexture(st, smallTex);
          SetStateSamplerState(st, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
          SetStateSamplerState(st, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
          SetStateSamplerState(st, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
          any = true;
        }
        if (ps->bmvrGrBlur && m_state.renderTargets[0] != nullptr) {
          D3D9Surface* rt = m_state.renderTargets[0].ptr();
          D3D9Texture2D* smallTex = BmvrGodRaySmallBlur(GetCommonTexture(rt), true);
          IDirect3DSurface9* surf = nullptr;
          if (smallTex != nullptr && SUCCEEDED(smallTex->GetSurfaceLevel(0, &surf)) && surf) {
            saved.rt0 = rt;
            saved.viewport = m_state.viewport;
            saved.scissor = m_state.scissorRect;
            saved.rtSwapped = true;
            SetRenderTargetInternal(0, surf);
            surf->Release();
            any = true;
          }
        }
      }
      return any;
    }
    if (!bmvr::g_GodRayRadialMask || m_bmvrGrMaskPsFailed)
      return false;
    // c104-c106 ours, c107-c111 the draw's view.
    float c[32] = {};
    if (!BmvrGodRayDrawView(eye, c + 12))
      return false;
    if (bmvr::g_GodRayLog >= 1.f)
      bmvr::Log("God rays trace: mask state zenable %u zfunc %u zwrite %u vp minz %.4f maxz %.4f clipping %u",
        unsigned(m_state.renderStates[D3DRS_ZENABLE]), unsigned(m_state.renderStates[D3DRS_ZFUNC]),
        unsigned(m_state.renderStates[D3DRS_ZWRITEENABLE]), m_state.viewport.MinZ, m_state.viewport.MaxZ,
        unsigned(m_state.renderStates[D3DRS_CLIPPING]));
    // c106.xy = 1 / target size for the replacement PS (pixel -> NDC).
    c[8] = m_state.viewport.Width ? 1.f / float(m_state.viewport.Width) : 0.f;
    c[9] = m_state.viewport.Height ? 1.f / float(m_state.viewport.Height) : 0.f;
    if (!bmvr::GodRayMaskConstants(eye, m_state.vsConsts->fConsts[27].data[2], c + 12, c + 16, c))
      return false;
    if (m_bmvrGrMaskPs == nullptr) {
      size_t n = 0;
      const uint32_t* code = bmvr::GodRayMaskPs(&n);
      IDirect3DPixelShader9* created = nullptr;
      if (FAILED(CreatePixelShader(reinterpret_cast<const DWORD*>(code), &created)) || !created) {
        m_bmvrGrMaskPsFailed = true;
        bmvr::Log("God rays: radial mask shader (%u tokens) rejected, stock mask kept", unsigned(n));
        return false;
      }
      m_bmvrGrMaskPs = static_cast<D3D9PixelShader*>(created);
      created->Release();
    }
    saved.ps = ps;
    saved.psSwapped = true;
    SetPixelShader(m_bmvrGrMaskPs.ptr());
    SetShaderConstants<DxsoProgramTypes::PixelShader, D3D9ConstantType::Float>(
      bmvr::kGodRayConstReg, c, 8);
    return true;
  }

  void D3D9DeviceEx::BmvrGodRayEnd(BmvrGodRaySaved& saved) {
    if (saved.psSwapped)
      SetPixelShader(saved.ps.ptr());
    if (saved.rtSwapped) {
      SetRenderTargetInternal(0, saved.rt0.ptr());
      SetViewport(&saved.viewport);
      SetScissorRect(&saved.scissor);
    }
    for (DWORD i = 0; i < 4; i++) {
      if (!(saved.texSwapped & (1u << i)))
        continue;
      const DWORD st = RemapSamplerState(i);
      SetStateTexture(st, saved.tex[i]);
      SetStateSamplerState(st, D3DSAMP_MINFILTER, saved.filter[i][0]);
      SetStateSamplerState(st, D3DSAMP_MAGFILTER, saved.filter[i][1]);
      SetStateSamplerState(st, D3DSAMP_MIPFILTER, saved.filter[i][2]);
    }
    saved = BmvrGodRaySaved();
  }

  namespace {
    struct BmvrViewProjNormalScope {
      D3D9DeviceEx* dev;
      bool on;
      bool particle;
      bool spriteFace;
      bool godRay;
      float saved[12];
      float particleSaved[28];
      float faceSaved[16];
      D3D9DeviceEx::BmvrGodRaySaved godRaySaved;
      explicit BmvrViewProjNormalScope(D3D9DeviceEx* d) : dev(d) {
        on = dev->BmvrViewProjNormalsBegin(saved);
        bool facing;
        spriteFace = dev->BmvrSpriteFaceBegin(faceSaved, facing);
        particle = !facing && dev->BmvrParticleLevelBegin(particleSaved);
        godRay = dev->BmvrGodRayBegin(godRaySaved);
      }
      ~BmvrViewProjNormalScope() {
        if (godRay) dev->BmvrGodRayEnd(godRaySaved);
        if (particle) dev->BmvrParticleLevelEnd(particleSaved);
        if (spriteFace) dev->BmvrSpriteFaceEnd(faceSaved);
        if (on) dev->BmvrViewProjNormalsEnd(saved);
      }
    };
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::DrawPrimitive(
          D3DPRIMITIVETYPE PrimitiveType,
          UINT             StartVertex,
          UINT             PrimitiveCount) {
    BMVR_PROF("d3d9 DrawPrimitive");
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(m_state.vertexDecl == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(!PrimitiveCount))
      return D3D_OK;

    if (BmvrDrawsWater())
      BmvrWaterTest({ false, PrimitiveType, 0, 0, 0, StartVertex, PrimitiveCount });

    BmvrViewProjNormalScope bmvrVpn(this);

    if (unlikely(g_BmvrD3dDrawTrace)) {
      const auto& rs = m_state.renderStates;
      const RECT& sc = m_state.scissorRect;
      bmvr::Log("trace: d3d %s prim=%u count=%u scissor=%u (%ld,%ld)-(%ld,%ld) stencil=%u ref=%u func=%u z=%u zfunc=%u zwrite=%u cull=%u blend=%u ps=%p vs=%p",
        "Draw", unsigned(PrimitiveType), unsigned(PrimitiveCount), unsigned(rs[D3DRS_SCISSORTESTENABLE]),
        long(sc.left), long(sc.top), long(sc.right), long(sc.bottom), unsigned(rs[D3DRS_STENCILENABLE]),
        unsigned(rs[D3DRS_STENCILREF]), unsigned(rs[D3DRS_STENCILFUNC]), unsigned(rs[D3DRS_ZENABLE]),
        unsigned(rs[D3DRS_ZFUNC]), unsigned(rs[D3DRS_ZWRITEENABLE]), unsigned(rs[D3DRS_CULLMODE]),
        unsigned(rs[D3DRS_ALPHABLENDENABLE]), (void*)m_state.pixelShader.ptr(), (void*)m_state.vertexShader.ptr());
      for (uint32_t r = 0; r < 64; r++) {
        const float* v = m_state.vsConsts->fConsts[r].data;
        const float* q = m_state.psConsts->fConsts[r < 32 ? r : 0].data;
        if (r < 32)
          bmvr::Log("trace: d3d   c%-2u vs %10.4f %10.4f %10.4f %10.4f | ps %10.4f %10.4f %10.4f %10.4f", r, v[0], v[1], v[2], v[3], q[0], q[1], q[2], q[3]);
        else
          bmvr::Log("trace: d3d   c%-2u vs %10.4f %10.4f %10.4f %10.4f", r, v[0], v[1], v[2], v[3]);
      }
    }

    bool dynamicSysmemVBOs;
    uint32_t firstIndex     = 0;
    int32_t baseVertexIndex = 0;
    uint32_t vertexCount    = GetVertexCount(PrimitiveType, PrimitiveCount);
    UploadPerDrawData(
      StartVertex,
      vertexCount,
      firstIndex,
      0,
      baseVertexIndex,
      &dynamicSysmemVBOs,
      nullptr
    );

    PrepareDraw(PrimitiveType, !dynamicSysmemVBOs, false);

    EmitCs([this,
      cPrimType    = PrimitiveType,
      cPrimCount   = PrimitiveCount,
      cStartVertex = StartVertex
    ](DxvkContext* ctx) {
      uint32_t vertexCount = GetVertexCount(cPrimType, cPrimCount);

      ApplyPrimitiveType(ctx, cPrimType);

      // Tests on Windows show that D3D9 does not do non-indexed instanced draws.

      VkDrawIndirectCommand draw = { };
      draw.vertexCount   = vertexCount;
      draw.instanceCount = 1u;
      draw.firstVertex   = cStartVertex;

      ctx->draw(1u, &draw);
    });

    BmvrNoteMsaaAttachmentsWritten();
    return D3D_OK;
  }

  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::DrawIndexedPrimitive(
          D3DPRIMITIVETYPE PrimitiveType,
          INT              BaseVertexIndex,
          UINT             MinVertexIndex,
          UINT             NumVertices,
          UINT             StartIndex,
          UINT             PrimitiveCount) {
    BMVR_PROF("d3d9 DrawIndexedPrimitive");
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(m_state.vertexDecl == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(!PrimitiveCount || !NumVertices))
      return D3D_OK;

    if (BmvrDrawsWater())
      BmvrWaterTest({ true, PrimitiveType, BaseVertexIndex, MinVertexIndex, NumVertices, StartIndex, PrimitiveCount });

    BmvrFixFlashlightShadowMatrix();

    BmvrViewProjNormalScope bmvrVpn(this);

    if (unlikely(g_BmvrD3dDrawTrace)) {
      const auto& rs = m_state.renderStates;
      const RECT& sc = m_state.scissorRect;
      bmvr::Log("trace: d3d %s prim=%u count=%u scissor=%u (%ld,%ld)-(%ld,%ld) stencil=%u ref=%u func=%u z=%u zfunc=%u zwrite=%u cull=%u blend=%u ps=%p vs=%p",
        "DrawIndexed", unsigned(PrimitiveType), unsigned(PrimitiveCount), unsigned(rs[D3DRS_SCISSORTESTENABLE]),
        long(sc.left), long(sc.top), long(sc.right), long(sc.bottom), unsigned(rs[D3DRS_STENCILENABLE]),
        unsigned(rs[D3DRS_STENCILREF]), unsigned(rs[D3DRS_STENCILFUNC]), unsigned(rs[D3DRS_ZENABLE]),
        unsigned(rs[D3DRS_ZFUNC]), unsigned(rs[D3DRS_ZWRITEENABLE]), unsigned(rs[D3DRS_CULLMODE]),
        unsigned(rs[D3DRS_ALPHABLENDENABLE]), (void*)m_state.pixelShader.ptr(), (void*)m_state.vertexShader.ptr());
      for (uint32_t r = 0; r < 64; r++) {
        const float* v = m_state.vsConsts->fConsts[r].data;
        const float* q = m_state.psConsts->fConsts[r < 32 ? r : 0].data;
        if (r < 32)
          bmvr::Log("trace: d3d   c%-2u vs %10.4f %10.4f %10.4f %10.4f | ps %10.4f %10.4f %10.4f %10.4f", r, v[0], v[1], v[2], v[3], q[0], q[1], q[2], q[3]);
        else
          bmvr::Log("trace: d3d   c%-2u vs %10.4f %10.4f %10.4f %10.4f", r, v[0], v[1], v[2], v[3]);
      }
    }

    bool dynamicSysmemVBOs;
    bool dynamicSysmemIBO;
    uint32_t indexCount = GetVertexCount(PrimitiveType, PrimitiveCount);
    UploadPerDrawData(
      MinVertexIndex,
      NumVertices,
      StartIndex,
      indexCount,
      BaseVertexIndex,
      &dynamicSysmemVBOs,
      &dynamicSysmemIBO
    );

    PrepareDraw(PrimitiveType, !dynamicSysmemVBOs, !dynamicSysmemIBO);

    EmitCs([this,
      cPrimType        = PrimitiveType,
      cPrimCount       = PrimitiveCount,
      cStartIndex      = StartIndex,
      cBaseVertexIndex = BaseVertexIndex,
      cInstanceCount   = GetInstanceCount()
    ](DxvkContext* ctx) {
      auto drawInfo = GenerateDrawInfo(cPrimType, cPrimCount, cInstanceCount);

      ApplyPrimitiveType(ctx, cPrimType);

      VkDrawIndexedIndirectCommand draw = { };
      draw.indexCount    = drawInfo.vertexCount;
      draw.instanceCount = drawInfo.instanceCount;
      draw.firstIndex    = cStartIndex;
      draw.vertexOffset  = cBaseVertexIndex;

      ctx->drawIndexed(1u, &draw);
    });

    BmvrNoteMsaaAttachmentsWritten();
    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::DrawPrimitiveUP(
          D3DPRIMITIVETYPE PrimitiveType,
          UINT             PrimitiveCount,
    const void*            pVertexStreamZeroData,
          UINT             VertexStreamZeroStride) {
    BMVR_PROF("d3d9 DrawPrimitiveUP");
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(!VertexStreamZeroStride))
      return D3DERR_INVALIDCALL;

    if (unlikely(m_state.vertexDecl == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(!PrimitiveCount))
      return D3D_OK;

    BmvrViewProjNormalScope bmvrVpn(this);

    PrepareDraw(PrimitiveType, false, false);

    uint32_t vertexCount = GetVertexCount(PrimitiveType, PrimitiveCount);

    const uint32_t dataSize = GetUPDataSize(vertexCount, VertexStreamZeroStride);
    const uint32_t bufferSize = GetUPBufferSize(vertexCount, VertexStreamZeroStride);

    auto upSlice = AllocUPBuffer(bufferSize);
    FillUPVertexBuffer(upSlice.mapPtr, pVertexStreamZeroData, dataSize, bufferSize);

    EmitCs([this,
      cBufferSlice  = std::move(upSlice.slice),
      cPrimType     = PrimitiveType,
      cStride       = VertexStreamZeroStride,
      cVertexCount  = vertexCount
    ](DxvkContext* ctx) mutable {
      ApplyPrimitiveType(ctx, cPrimType);

      // Tests on Windows show that D3D9 does not do non-indexed instanced draws.
      VkDrawIndirectCommand draw = { };
      draw.vertexCount = cVertexCount;
      draw.instanceCount = 1u;

      ctx->bindVertexBuffer(0, std::move(cBufferSlice), cStride);
      ctx->draw(1u, &draw);
      ctx->bindVertexBuffer(0, DxvkBufferSlice(), 0);
    });

    m_state.vertexBuffers[0].vertexBuffer = nullptr;
    m_state.vertexBuffers[0].offset       = 0;
    m_state.vertexBuffers[0].length       = 0;
    m_state.vertexBuffers[0].stride       = 0;
    BmvrNoteMsaaAttachmentsWritten();
    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::DrawIndexedPrimitiveUP(
          D3DPRIMITIVETYPE PrimitiveType,
          UINT             MinVertexIndex,
          UINT             NumVertices,
          UINT             PrimitiveCount,
    const void*            pIndexData,
          D3DFORMAT        IndexDataFormat,
    const void*            pVertexStreamZeroData,
          UINT             VertexStreamZeroStride) {
    BMVR_PROF("d3d9 DrawIndexedPrimitiveUP");
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(!VertexStreamZeroStride))
      return D3DERR_INVALIDCALL;

    if (unlikely(m_state.vertexDecl == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(!PrimitiveCount || !NumVertices))
      return D3D_OK;

    BmvrViewProjNormalScope bmvrVpn(this);

    PrepareDraw(PrimitiveType, false, false);

    uint32_t vertexCount = GetVertexCount(PrimitiveType, PrimitiveCount);

    const uint32_t vertexDataSize = GetUPDataSize(MinVertexIndex + NumVertices, VertexStreamZeroStride);
    const uint32_t vertexBufferSize = GetUPBufferSize(MinVertexIndex + NumVertices, VertexStreamZeroStride);

    const uint32_t indexSize = IndexDataFormat == D3DFMT_INDEX16 ? 2 : 4;
    const uint32_t indicesSize = vertexCount * indexSize;

    const uint32_t upSize = vertexBufferSize + indicesSize;

    auto upSlice = AllocUPBuffer(upSize);
    uint8_t* data = reinterpret_cast<uint8_t*>(upSlice.mapPtr);
    FillUPVertexBuffer(data, pVertexStreamZeroData, vertexDataSize, vertexBufferSize);
    std::memcpy(data + vertexBufferSize, pIndexData, indicesSize);

    EmitCs([this,
      cVertexSize   = vertexBufferSize,
      cBufferSlice  = std::move(upSlice.slice),
      cPrimType     = PrimitiveType,
      cPrimCount    = PrimitiveCount,
      cStride       = VertexStreamZeroStride,
      cInstanceCount = GetInstanceCount(),
      cIndexType    = DecodeIndexType(
                        static_cast<D3D9Format>(IndexDataFormat))
    ](DxvkContext* ctx) {
      auto drawInfo = GenerateDrawInfo(cPrimType, cPrimCount, cInstanceCount);

      ApplyPrimitiveType(ctx, cPrimType);

      VkDrawIndexedIndirectCommand draw = { };
      draw.indexCount    = drawInfo.vertexCount;
      draw.instanceCount = drawInfo.instanceCount;

      ctx->bindVertexBuffer(0, cBufferSlice.subSlice(0, cVertexSize), cStride);
      ctx->bindIndexBuffer(cBufferSlice.subSlice(cVertexSize, cBufferSlice.length() - cVertexSize), cIndexType);
      ctx->drawIndexed(1u, &draw);
      ctx->bindVertexBuffer(0, DxvkBufferSlice(), 0);
      ctx->bindIndexBuffer(DxvkBufferSlice(), VK_INDEX_TYPE_UINT32);
    });

    m_state.vertexBuffers[0].vertexBuffer = nullptr;
    m_state.vertexBuffers[0].offset       = 0;
    m_state.vertexBuffers[0].length       = 0;
    m_state.vertexBuffers[0].stride       = 0;

    m_state.indices = nullptr;
    BmvrNoteMsaaAttachmentsWritten();
    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::ProcessVertices(
          UINT                         SrcStartIndex,
          UINT                         DestIndex,
          UINT                         VertexCount,
          IDirect3DVertexBuffer9*      pDestBuffer,
          IDirect3DVertexDeclaration9* pVertexDecl,
          DWORD                        Flags) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pDestBuffer == nullptr))
      return D3DERR_INVALIDCALL;

    // When vertex shader 3.0 or above is set as the current vertex shader,
    // the output vertex declaration must be present.
    if (UseProgrammableVS()) {
      const auto& programInfo = GetCommonShader(m_state.vertexShader)->GetInfo();

      if (unlikely(programInfo.majorVersion() >= 3) && (pVertexDecl == nullptr))
        return D3DERR_INVALIDCALL;
    }

    if (!SupportsSWVP()) {
      static bool s_errorShown = false;

      if (!std::exchange(s_errorShown, true))
        Logger::err("D3D9DeviceEx::ProcessVertices: SWVP emu unsupported (vertexPipelineStoresAndAtomics)");

      return D3D_OK;
    }

    if (unlikely(!VertexCount))
      return D3D_OK;

    D3D9CommonBuffer* dst  = static_cast<D3D9VertexBuffer*>(pDestBuffer)->GetCommonBuffer();
    D3D9VertexDecl*   decl = static_cast<D3D9VertexDecl*>  (pVertexDecl);

    bool dynamicSysmemVBOs;
    uint32_t firstIndex     = 0;
    int32_t baseVertexIndex = 0;
    UploadPerDrawData(
      SrcStartIndex,
      VertexCount,
      firstIndex,
      0,
      baseVertexIndex,
      &dynamicSysmemVBOs,
      nullptr
    );

    PrepareDraw(D3DPT_FORCE_DWORD, !dynamicSysmemVBOs, false);

    if (decl == nullptr) {
      DWORD FVF = dst->Desc()->FVF;

      auto iter = m_fvfTable.find(FVF);

      if (iter == m_fvfTable.end()) {
        decl = new D3D9VertexDecl(this, FVF);
        m_fvfTable.insert(std::make_pair(FVF, decl));
      }
      else
        decl = iter->second.ptr();
    }

    uint32_t offset = DestIndex * decl->GetSize(0);

    D3D9CompactVertexElements elements;
    for (const D3DVERTEXELEMENT9& element : decl->GetElements()) {
      elements.emplace_back(element);
    }

    EmitCs([this,
      cVertexElements = std::move(elements),
      cVertexCount    = VertexCount,
      cStartIndex     = SrcStartIndex,
      cInstanceCount  = GetInstanceCount(),
      cBufferSlice    = dst->GetBufferSlice<D3D9_COMMON_BUFFER_TYPE_REAL>(),
      cBufferOffset   = offset
    ](DxvkContext* ctx) mutable {
      Rc<DxvkShader> shader = m_swvpEmulator.GetShaderModule(this, std::move(cVertexElements));

      auto drawInfo = GenerateDrawInfo(D3DPT_POINTLIST, cVertexCount, cInstanceCount);

      if (drawInfo.instanceCount != 1) {
        drawInfo.instanceCount = 1;

        Logger::warn("D3D9DeviceEx::ProcessVertices: instancing unsupported");
      }

      ApplyPrimitiveType(ctx, D3DPT_POINTLIST);

      // We need to bind the buffer as a view rather than a raw buffer.
      // In order to avoid view bloat, create a format-less view for
      // the entire buffer and pass the offset in via a push constant.
      DxvkBufferViewKey viewKey;
      viewKey.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
      viewKey.offset = cBufferSlice.offset();
      viewKey.size = cBufferSlice.length();

      auto bufferView = cBufferSlice.buffer()->createView(viewKey);

      // Unbind the pixel shader, we aren't drawing
      // to avoid val errors / UB.
      ctx->bindShader<VK_SHADER_STAGE_FRAGMENT_BIT>(nullptr);

      VkDrawIndirectCommand draw = { };
      draw.vertexCount   = drawInfo.vertexCount;
      draw.instanceCount = drawInfo.instanceCount;
      draw.firstVertex   = cStartIndex;

      uint32_t byteOffset = cBufferOffset;

      ctx->bindShader<VK_SHADER_STAGE_GEOMETRY_BIT>(std::move(shader));
      ctx->bindResourceBufferView(VK_SHADER_STAGE_GEOMETRY_BIT, getSWVPBufferSlot(), std::move(bufferView));
      ctx->pushConstants(sizeof(D3D9RenderStateInfo), sizeof(byteOffset), &byteOffset);
      ctx->draw(1u, &draw);
      ctx->bindResourceBufferView(VK_SHADER_STAGE_GEOMETRY_BIT, getSWVPBufferSlot(), nullptr);
      ctx->bindShader<VK_SHADER_STAGE_GEOMETRY_BIT>(nullptr);
    });

    // We unbound the pixel shader before,
    // let's make sure that gets rebound.
    m_dirty.set(D3D9DeviceDirtyFlag::FFPixelShader);

    if (m_state.pixelShader != nullptr) {
      BindShader<DxsoProgramTypes::PixelShader>(
        GetCommonShader(m_state.pixelShader));
    }

    if (unlikely(dst->BmvrStagingDropped()))
      BmvrRestoreBufferStaging(dst);

    if (dst->GetMapMode() == D3D9_COMMON_BUFFER_MAP_MODE_BUFFER) {
      uint32_t copySize = VertexCount * decl->GetSize(0);

      EmitCs([
        cSrcBuffer = dst->GetBuffer<D3D9_COMMON_BUFFER_TYPE_REAL>(),
        cDstBuffer = dst->GetBuffer<D3D9_COMMON_BUFFER_TYPE_MAPPING>(),
        cOffset    = offset,
        cCopySize  = copySize
      ](DxvkContext* ctx) {
        ctx->copyBuffer(cDstBuffer, cOffset, cSrcBuffer, cOffset, cCopySize);
      });
    }

    dst->SetNeedsReadback(true);
    TrackBufferSequenceNumber(dst);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateVertexDeclaration(
    const D3DVERTEXELEMENT9*            pVertexElements,
          IDirect3DVertexDeclaration9** ppDecl) {
    InitReturnPtr(ppDecl);

    if (unlikely(ppDecl == nullptr || pVertexElements == nullptr))
      return D3DERR_INVALIDCALL;

    const D3DVERTEXELEMENT9* counter = pVertexElements;
    while (counter->Stream != 0xFF)
      counter++;

    const uint32_t declCount = uint32_t(counter - pVertexElements);

    try {
      const Com<D3D9VertexDecl> decl = new D3D9VertexDecl(this, pVertexElements, declCount);
      *ppDecl = decl.ref();
      return D3D_OK;
    }
    catch (const DxvkError & e) {
      Logger::err(e.message());
      return D3DERR_INVALIDCALL;
    }
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetVertexDeclaration(IDirect3DVertexDeclaration9* pDecl) {
    D3D9DeviceLock lock = LockDevice();

    D3D9VertexDecl* decl = static_cast<D3D9VertexDecl*>(pDecl);

    if (unlikely(ShouldRecord()))
      return m_recorder->SetVertexDeclaration(decl);

    if (decl == m_state.vertexDecl.ptr())
      return D3D_OK;

    bool dirtyFFShader = decl == nullptr || m_state.vertexDecl == nullptr;
    if (!dirtyFFShader)
      dirtyFFShader |= decl->GetFlags()        != m_state.vertexDecl->GetFlags()
                    || decl->GetTexcoordMask() != m_state.vertexDecl->GetTexcoordMask();

    if (dirtyFFShader)
      m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);

    m_state.vertexDecl = decl;

    m_dirty.set(D3D9DeviceDirtyFlag::InputLayout);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetVertexDeclaration(IDirect3DVertexDeclaration9** ppDecl) {
    D3D9DeviceLock lock = LockDevice();

    InitReturnPtr(ppDecl);

    if (unlikely(ppDecl == nullptr))
      return D3DERR_INVALIDCALL;

    if (m_state.vertexDecl == nullptr)
      return D3D_OK;

    *ppDecl = m_state.vertexDecl.ref();

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetFVF(DWORD FVF) {
    D3D9DeviceLock lock = LockDevice();

    if (FVF == 0)
      return D3D_OK;

    D3D9VertexDecl* decl = nullptr;

    auto iter = m_fvfTable.find(FVF);

    if (iter == m_fvfTable.end()) {
      decl = new D3D9VertexDecl(this, FVF);
      m_fvfTable.insert(std::make_pair(FVF, decl));
    }
    else
      decl = iter->second.ptr();

    return this->SetVertexDeclaration(decl);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetFVF(DWORD* pFVF) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pFVF == nullptr))
      return D3DERR_INVALIDCALL;

    *pFVF = m_state.vertexDecl != nullptr
      ? m_state.vertexDecl->GetFVF()
      : 0;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateVertexShader(
    const DWORD*                   pFunction,
          IDirect3DVertexShader9** ppShader) {
    // CreateVertexShader does not init the
    // return ptr unlike CreatePixelShader

    if (unlikely(ppShader == nullptr))
      return D3DERR_INVALIDCALL;

    DxsoModuleInfo moduleInfo;
    moduleInfo.options = m_dxsoOptions;

    D3D9CommonShader module;
    uint32_t bytecodeLength;

    uint32_t bmvrPatched = 0;
    const std::vector<DWORD> bmvrCode = BmvrPatchViewProjNormals(pFunction, bmvrPatched);
    const DWORD* compileFrom = bmvrCode.empty() ? pFunction : bmvrCode.data();

    // Screen-aligned particle shader: a copy that can turn each sprite to the player.
    std::vector<uint32_t> bmvrFaceCode;
    if (bmvrCode.empty()) {
      const int mv = BmvrCtabFloatReg(pFunction, "cModelView", 3);
      const int pr = mv >= 0 ? BmvrCtabFloatReg(pFunction, "cProj", 4) : -1;
      if (mv >= 0 && pr >= 0 && BmvrParticleRegsDp4Only(pFunction, mv, pr)) {
        const bmvr::SpriteFacePatchInfo info = bmvr::SpriteFacePatchBytecode(
          reinterpret_cast<const uint32_t*>(pFunction), mv, pr, bmvrFaceCode);
        if (!info.patched) {
          bmvr::Log("SpriteFace: particle shader not patched (%s), stays level only", info.why);
          Game::noteMissingOffset("Particle shader (smoke faces you)");
        }
      }
    }

    if (!bmvrFaceCode.empty() && FAILED(this->CreateShaderModule(&module, &bytecodeLength,
          VK_SHADER_STAGE_VERTEX_BIT, reinterpret_cast<const DWORD*>(bmvrFaceCode.data()), &moduleInfo))) {
      bmvr::Log("SpriteFace: patched particle shader rejected, original used");
      Game::noteMissingOffset("Particle shader (smoke faces you)");
      bmvrFaceCode.clear();
    }
    if (bmvrFaceCode.empty() && FAILED(this->CreateShaderModule(&module,
      &bytecodeLength,
      VK_SHADER_STAGE_VERTEX_BIT,
      compileFrom,
      &moduleInfo)))
      return D3DERR_INVALIDCALL;

    // GetFunction keeps returning the game's own bytecode (same length).
    auto* vs = new D3D9VertexShader(this,
      &m_shaderAllocator,
      module,
      pFunction,
      bytecodeLength);
    vs->bmvrGrMask = bmvr::GodRayIsMaskVs(reinterpret_cast<const uint32_t*>(pFunction));
    if (vs->bmvrGrMask)
      bmvr::Log("God rays: mask VS %p (quad at the light's depth)", (void*)vs);
    if (!bmvrCode.empty()) {
      vs->bmvrViewProjNormals = true;
      bmvr::Log("ViewProjNormalFix: VS %p turns normals with cViewProj (%u dp3 sources -> c%u-c%u)",
        (void*)vs, bmvrPatched, kBmvrVpnReg, kBmvrVpnReg + 2);
    }
    {
      const int mv = BmvrCtabFloatReg(pFunction, "cModelView", 3);
      const int pr = mv >= 0 ? BmvrCtabFloatReg(pFunction, "cProj", 4) : -1;
      if (mv >= 0 && pr >= 0) {
        const bool dp4 = BmvrParticleRegsDp4Only(pFunction, mv, pr);
        if (dp4) {
          vs->bmvrParticleModelView = mv;
          vs->bmvrSpriteFace = !bmvrFaceCode.empty();
          vs->bmvrParticleProj = pr;
        }
        static std::atomic<int> s_pl{0};
        if (s_pl.fetch_add(1) < 16)
          bmvr::Log("ParticleLevel: VS %p cModelView c%d cProj c%d %s", (void*)vs, mv, pr,
            !dp4 ? "(not dp4-only, left alone)" : vs->bmvrSpriteFace ? "(screen-aligned particles, can face the player)"
                                                                      : "(screen-aligned particles, levelled only)");
      }
    }
    *ppShader = ref(vs);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetVertexShader(IDirect3DVertexShader9* pShader) {
    D3D9DeviceLock lock = LockDevice();

    D3D9VertexShader* shader = static_cast<D3D9VertexShader*>(pShader);

    if (unlikely(ShouldRecord()))
      return m_recorder->SetVertexShader(shader);

    if (shader == m_state.vertexShader.ptr())
      return D3D_OK;

    auto* oldShader = GetCommonShader(m_state.vertexShader);
    auto* newShader = GetCommonShader(shader);

    bool oldCopies = oldShader && oldShader->GetMeta().needsConstantCopies;
    bool newCopies = newShader && newShader->GetMeta().needsConstantCopies;

    m_consts[DxsoProgramTypes::VertexShader].dirty |= oldCopies || newCopies || !oldShader;
    m_consts[DxsoProgramTypes::VertexShader].meta  = newShader ? newShader->GetMeta() : DxsoShaderMetaInfo();

    if (newShader && oldShader) {
      m_consts[DxsoProgramTypes::VertexShader].dirty
        |= newShader->GetMeta().maxConstIndexF > oldShader->GetMeta().maxConstIndexF
        || newShader->GetMeta().maxConstIndexI > oldShader->GetMeta().maxConstIndexI
        || newShader->GetMeta().maxConstIndexB > oldShader->GetMeta().maxConstIndexB;
    }

    m_state.vertexShader = shader;

    if (shader != nullptr) {
      m_dirty.clr(D3D9DeviceDirtyFlag::ProgVertexShader);
      m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);

      BindShader<DxsoProgramTypes::VertexShader>(GetCommonShader(shader));
      UpdateTextureTypeMismatchesForShader(newShader, VSShaderMasks().samplerMask, FirstVSSamplerSlot);
    }

    m_dirty.set(D3D9DeviceDirtyFlag::InputLayout);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetVertexShader(IDirect3DVertexShader9** ppShader) {
    D3D9DeviceLock lock = LockDevice();

    InitReturnPtr(ppShader);

    if (unlikely(ppShader == nullptr))
      return D3DERR_INVALIDCALL;

    *ppShader = m_state.vertexShader.ref();

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetVertexShaderConstantF(
          UINT   StartRegister,
    const float* pConstantData,
          UINT   Vector4fCount) {
    BMVR_PROF("d3d9 SetVertexShaderConstantF");
    D3D9DeviceLock lock = LockDevice();

    return SetShaderConstants<
      DxsoProgramTypes::VertexShader,
      D3D9ConstantType::Float>(
        StartRegister,
        pConstantData,
        Vector4fCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetVertexShaderConstantF(
          UINT   StartRegister,
          float* pConstantData,
          UINT   Vector4fCount) {
    D3D9DeviceLock lock = LockDevice();

    return GetShaderConstants<
      DxsoProgramTypes::VertexShader,
      D3D9ConstantType::Float>(
        StartRegister,
        pConstantData,
        Vector4fCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetVertexShaderConstantI(
          UINT StartRegister,
    const int* pConstantData,
          UINT Vector4iCount) {
    D3D9DeviceLock lock = LockDevice();

    return SetShaderConstants<
      DxsoProgramTypes::VertexShader,
      D3D9ConstantType::Int>(
        StartRegister,
        pConstantData,
        Vector4iCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetVertexShaderConstantI(
          UINT StartRegister,
          int* pConstantData,
          UINT Vector4iCount) {
    D3D9DeviceLock lock = LockDevice();

    return GetShaderConstants<
      DxsoProgramTypes::VertexShader,
      D3D9ConstantType::Int>(
        StartRegister,
        pConstantData,
        Vector4iCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetVertexShaderConstantB(
          UINT  StartRegister,
    const BOOL* pConstantData,
          UINT  BoolCount) {
    D3D9DeviceLock lock = LockDevice();

    return SetShaderConstants<
      DxsoProgramTypes::VertexShader,
      D3D9ConstantType::Bool>(
        StartRegister,
        pConstantData,
        BoolCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetVertexShaderConstantB(
          UINT  StartRegister,
          BOOL* pConstantData,
          UINT  BoolCount) {
    D3D9DeviceLock lock = LockDevice();

    return GetShaderConstants<
      DxsoProgramTypes::VertexShader,
      D3D9ConstantType::Bool>(
        StartRegister,
        pConstantData,
        BoolCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetStreamSource(
          UINT                    StreamNumber,
          IDirect3DVertexBuffer9* pStreamData,
          UINT                    OffsetInBytes,
          UINT                    Stride) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(StreamNumber >= caps::MaxStreams))
      return D3DERR_INVALIDCALL;

    D3D9VertexBuffer* buffer = static_cast<D3D9VertexBuffer*>(pStreamData);

    if (unlikely(ShouldRecord())) {
      return m_recorder->SetStreamSource(
        StreamNumber, buffer, OffsetInBytes, Stride);
    }

    auto& vbo = m_state.vertexBuffers[StreamNumber];

    if (vbo.vertexBuffer != buffer) {
      const uint32_t bit = 1u << StreamNumber;
      m_vbSlotTracking.uploadPerDraw &= ~bit;
      m_vbSlotTracking.needsUpload &= ~bit;

      if (likely(buffer)) {
        const D3D9CommonBuffer* commonBuffer = GetCommonBuffer(buffer);
        m_vbSlotTracking.bound |= bit;

        if (commonBuffer->DoPerDrawUpload() || CanOnlySWVP())
          m_vbSlotTracking.uploadPerDraw |= bit;

        if (commonBuffer->NeedsUpload())
          m_vbSlotTracking.needsUpload |= bit;

        vbo.vertexBuffer = buffer;
        vbo.length = commonBuffer->Desc()->Size;
        vbo.offset = OffsetInBytes;
        vbo.stride = Stride;

        BindVertexBuffer(StreamNumber, buffer,
          vbo.offset, vbo.length, vbo.stride);
      } else {
        // D3D9 doesn't actually unbind any vertex buffer when passing null.
        // Operation Flashpoint: Red River relies on this behavior.
        m_vbSlotTracking.bound &= ~bit;

        vbo.vertexBuffer = nullptr;
        vbo.offset = 0u;
        vbo.length = 0u;
        vbo.stride = 0u;
      }
    } else if (likely(buffer && (vbo.offset != OffsetInBytes || vbo.stride != Stride))) {
      vbo.offset = OffsetInBytes;
      vbo.stride = Stride;

      BindVertexBufferRange(StreamNumber,
        vbo.offset, vbo.length, vbo.stride);
    }

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetStreamSource(
          UINT                     StreamNumber,
          IDirect3DVertexBuffer9** ppStreamData,
          UINT*                    pOffsetInBytes,
          UINT*                    pStride) {
    D3D9DeviceLock lock = LockDevice();

    InitReturnPtr(ppStreamData);

    if (likely(pOffsetInBytes != nullptr))
      *pOffsetInBytes = 0;

    if (likely(pStride != nullptr))
      *pStride = 0;

    if (unlikely(ppStreamData == nullptr || pOffsetInBytes == nullptr || pStride == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(StreamNumber >= caps::MaxStreams))
      return D3DERR_INVALIDCALL;

    const auto& vbo = m_state.vertexBuffers[StreamNumber];

    *ppStreamData   = vbo.vertexBuffer.ref();
    *pOffsetInBytes = vbo.offset;
    *pStride        = vbo.stride;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetStreamSourceFreq(UINT StreamNumber, UINT Setting) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(StreamNumber >= caps::MaxStreams))
      return D3DERR_INVALIDCALL;

    const bool indexed  = Setting & D3DSTREAMSOURCE_INDEXEDDATA;
    const bool instanced = Setting & D3DSTREAMSOURCE_INSTANCEDATA;

    if (unlikely(StreamNumber == 0 && instanced))
      return D3DERR_INVALIDCALL;

    if (unlikely(instanced && indexed))
      return D3DERR_INVALIDCALL;

    if (unlikely(Setting == 0))
      return D3DERR_INVALIDCALL;

    if (unlikely(ShouldRecord()))
      return m_recorder->SetStreamSourceFreq(StreamNumber, Setting);

    if (m_state.streamFreq[StreamNumber] == Setting)
      return D3D_OK;

    m_state.streamFreq[StreamNumber] = Setting;

    if (instanced)
      m_vbSlotTracking.instanced |=   1u << StreamNumber;
    else
      m_vbSlotTracking.instanced &= ~(1u << StreamNumber);

    m_dirty.set(D3D9DeviceDirtyFlag::InputLayout);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetStreamSourceFreq(UINT StreamNumber, UINT* pSetting) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(StreamNumber >= caps::MaxStreams))
      return D3DERR_INVALIDCALL;

    if (unlikely(pSetting == nullptr))
      return D3DERR_INVALIDCALL;

    *pSetting = m_state.streamFreq[StreamNumber];

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetIndices(IDirect3DIndexBuffer9* pIndexData) {
    D3D9DeviceLock lock = LockDevice();

    D3D9IndexBuffer* buffer = static_cast<D3D9IndexBuffer*>(pIndexData);

    if (unlikely(ShouldRecord()))
      return m_recorder->SetIndices(buffer);

    if (buffer == m_state.indices.ptr())
      return D3D_OK;

    if (likely(m_state.indices != nullptr)) {
      D3D9CommonBuffer* oldBuffer = m_state.indices->GetCommonBuffer();
      oldBuffer->SetBound(0, false);
      if (oldBuffer->GetMapMode() == D3D9_COMMON_BUFFER_MAP_MODE_DIRECT) {
        TrackBufferSequenceNumber(oldBuffer);
      }
    }

    m_state.indices = buffer;

    // Don't unbind the buffer if the game sets a nullptr here.
    // Operation Flashpoint Red River breaks if we do that.
    // EndScene will clean it up if necessary.
    if (buffer != nullptr) {
      buffer->GetCommonBuffer()->SetBound(0, true);
      BindIndices();
    }

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetIndices(IDirect3DIndexBuffer9** ppIndexData) {
    D3D9DeviceLock lock = LockDevice();
    InitReturnPtr(ppIndexData);

    if (unlikely(ppIndexData == nullptr))
      return D3DERR_INVALIDCALL;

    *ppIndexData = m_state.indices.ref();

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreatePixelShader(
    const DWORD*                  pFunction,
          IDirect3DPixelShader9** ppShader) {
    InitReturnPtr(ppShader);

    if (unlikely(ppShader == nullptr))
      return D3DERR_INVALIDCALL;

    DxsoModuleInfo moduleInfo;
    moduleInfo.options = m_dxsoOptions;

    // BMVR: Xen global fog noise from world position (src/vr_xen_fog.cpp).
    std::vector<uint32_t> bmvrPatched;
    const bmvr::XenFogShader bmvrFog = bmvr::XenFogPatchPixelShader(
      reinterpret_cast<const uint32_t*>(pFunction), bmvrPatched);
    bool bmvrUsePatch = bmvrFog == bmvr::XenFogShader::Patched;
    const DWORD* function = bmvrUsePatch
      ? reinterpret_cast<const DWORD*>(bmvrPatched.data()) : pFunction;

    D3D9CommonShader module;
    uint32_t bytecodeLength;

    if (FAILED(this->CreateShaderModule(&module,
      &bytecodeLength,
      VK_SHADER_STAGE_FRAGMENT_BIT,
      function,
      &moduleInfo))) {
      if (!bmvrUsePatch)
        return D3DERR_INVALIDCALL;
      // BMVR: never lose the game's shader over the patch.
      bmvr::XenFogPatchFailed(uint32_t(bmvrPatched.size() * 4));
      bmvrUsePatch = false;
      function = pFunction;
      if (FAILED(this->CreateShaderModule(&module,
        &bytecodeLength,
        VK_SHADER_STAGE_FRAGMENT_BIT,
        function,
        &moduleInfo)))
        return D3DERR_INVALIDCALL;
    }

    auto* shader = new D3D9PixelShader(this,
      &m_shaderAllocator,
      module,
      function,
      bytecodeLength);
    shader->bmvrXenFog = bmvrUsePatch;
    shader->bmvrGrBlur = bmvr::GodRayIsBlurPs(reinterpret_cast<const uint32_t*>(pFunction));
    if (shader->bmvrGrBlur && bmvr::GodRayJitterBlurPs(reinterpret_cast<const uint32_t*>(pFunction), shader->bmvrGrJitterCode)) {
      static std::atomic<int> s_jitterLogs{0};
      if (s_jitterLogs.fetch_add(1) < 4)
        bmvr::Log("God rays: blur PS %p jittered copy ready (%u tokens)", (void*)shader, unsigned(shader->bmvrGrJitterCode.size()));
    }
    shader->bmvrGrFinal = bmvr::GodRayIsFinalPs(reinterpret_cast<const uint32_t*>(pFunction));
    if (shader->bmvrGrFinal) {
      // A sun-plane copy is itself recognised as a final PS; it reads no vM
      // next to c10 any more, so its own patch fails and it gets no copy.
      const bool sun = bmvr::GodRaySunPatchPs(reinterpret_cast<const uint32_t*>(pFunction), shader->bmvrGrSunCode);
      static std::atomic<int> s_finalLogs{0};
      if (s_finalLogs.fetch_add(1) < 8)
        bmvr::Log("God rays: final PS %p recognised (%u bytes)%s", (void*)shader, unsigned(bytecodeLength),
          sun ? ", sun-plane copy ready" : "");
    }
    *ppShader = ref(shader);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetPixelShader(IDirect3DPixelShader9* pShader) {
    D3D9DeviceLock lock = LockDevice();

    D3D9PixelShader* shader = static_cast<D3D9PixelShader*>(pShader);

    if (unlikely(ShouldRecord()))
      return m_recorder->SetPixelShader(shader);

    // BMVR: the patched Xen fog shader reads its noise mode + anchor from c100/c101.
    if (unlikely(shader != nullptr && shader->bmvrXenFog)) {
      float c[8];
      bmvr::XenFogShaderConstant(c);
      SetShaderConstants<DxsoProgramTypes::PixelShader, D3D9ConstantType::Float>(
        bmvr::kXenFogConstReg, c, bmvr::kXenFogConstCount);
      const BOOL world = bmvr::XenFogWorldLookups() ? TRUE : FALSE;
      SetShaderConstants<DxsoProgramTypes::PixelShader, D3D9ConstantType::Bool>(
        bmvr::kXenFogBoolReg, &world, 1);
    }

    if (shader == m_state.pixelShader.ptr())
      return D3D_OK;

    auto* oldShader = GetCommonShader(m_state.pixelShader);
    auto* newShader = GetCommonShader(shader);

    bool oldCopies = oldShader && oldShader->GetMeta().needsConstantCopies;
    bool newCopies = newShader && newShader->GetMeta().needsConstantCopies;

    m_consts[DxsoProgramTypes::PixelShader].dirty |= oldCopies || newCopies || !oldShader;
    m_consts[DxsoProgramTypes::PixelShader].meta  = newShader ? newShader->GetMeta() : DxsoShaderMetaInfo();

    if (newShader && oldShader) {
      m_consts[DxsoProgramTypes::PixelShader].dirty
        |= newShader->GetMeta().maxConstIndexF > oldShader->GetMeta().maxConstIndexF
        || newShader->GetMeta().maxConstIndexI > oldShader->GetMeta().maxConstIndexI
        || newShader->GetMeta().maxConstIndexB > oldShader->GetMeta().maxConstIndexB;
    }

    const D3D9ShaderMasks oldShaderMasks = PSShaderMasks();
    m_state.pixelShader = shader;
    const D3D9ShaderMasks newShaderMasks = PSShaderMasks();

    if (shader != nullptr) {
      m_dirty.set(D3D9DeviceDirtyFlag::FFPixelShader);

      BindShader<DxsoProgramTypes::PixelShader>(newShader);

      UpdateTextureTypeMismatchesForShader(newShader, newShaderMasks.samplerMask, 0);
    }
    else {
      // TODO: What fixed function textures are in use?
      // Currently we are making all 8 of them as in use here.

      // Fixed function always uses spec constants to decide the texture type.
      m_textureSlotTracking.textureDirty |= newShaderMasks.samplerMask & m_textureSlotTracking.mismatchingTextureType;
      m_textureSlotTracking.mismatchingTextureType &= ~newShaderMasks.samplerMask;
    }

    // Check whether the color output mask or the mask of the used samplers
    // forces us to deal with hazards in a different way.
    if (likely(oldShaderMasks.samplerMask != newShaderMasks.samplerMask ||
      oldShaderMasks.rtMask != newShaderMasks.rtMask))
      UpdateActiveHazardsRT(oldShaderMasks.samplerMask | newShaderMasks.samplerMask);

    if (likely(oldShaderMasks.samplerMask != newShaderMasks.samplerMask))
      UpdateActiveHazardsDS(oldShaderMasks.samplerMask | newShaderMasks.samplerMask);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetPixelShader(IDirect3DPixelShader9** ppShader) {
    D3D9DeviceLock lock = LockDevice();

    InitReturnPtr(ppShader);

    if (unlikely(ppShader == nullptr))
      return D3DERR_INVALIDCALL;

    *ppShader = m_state.pixelShader.ref();

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetPixelShaderConstantF(
    UINT   StartRegister,
    const float* pConstantData,
    UINT   Vector4fCount) {
    BMVR_PROF("d3d9 SetPixelShaderConstantF");
    D3D9DeviceLock lock = LockDevice();

    return SetShaderConstants <
      DxsoProgramTypes::PixelShader,
      D3D9ConstantType::Float>(
        StartRegister,
        pConstantData,
        Vector4fCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetPixelShaderConstantF(
    UINT   StartRegister,
    float* pConstantData,
    UINT   Vector4fCount) {
    D3D9DeviceLock lock = LockDevice();

    return GetShaderConstants<
      DxsoProgramTypes::PixelShader,
      D3D9ConstantType::Float>(
        StartRegister,
        pConstantData,
        Vector4fCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetPixelShaderConstantI(
    UINT StartRegister,
    const int* pConstantData,
    UINT Vector4iCount) {
    D3D9DeviceLock lock = LockDevice();

    return SetShaderConstants<
      DxsoProgramTypes::PixelShader,
      D3D9ConstantType::Int>(
        StartRegister,
        pConstantData,
        Vector4iCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetPixelShaderConstantI(
    UINT StartRegister,
    int* pConstantData,
    UINT Vector4iCount) {
    D3D9DeviceLock lock = LockDevice();

    return GetShaderConstants<
      DxsoProgramTypes::PixelShader,
      D3D9ConstantType::Int>(
        StartRegister,
        pConstantData,
        Vector4iCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetPixelShaderConstantB(
    UINT  StartRegister,
    const BOOL* pConstantData,
    UINT  BoolCount) {
    D3D9DeviceLock lock = LockDevice();

    return SetShaderConstants<
      DxsoProgramTypes::PixelShader,
      D3D9ConstantType::Bool>(
        StartRegister,
        pConstantData,
        BoolCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetPixelShaderConstantB(
    UINT  StartRegister,
    BOOL* pConstantData,
    UINT  BoolCount) {
    D3D9DeviceLock lock = LockDevice();

    return GetShaderConstants<
      DxsoProgramTypes::PixelShader,
      D3D9ConstantType::Bool>(
        StartRegister,
        pConstantData,
        BoolCount);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::DrawRectPatch(
          UINT               Handle,
    const float*             pNumSegs,
    const D3DRECTPATCH_INFO* pRectPatchInfo) {
    static bool s_errorShown = false;

    if (!std::exchange(s_errorShown, true))
      Logger::warn("D3D9DeviceEx::DrawRectPatch: Stub");

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::DrawTriPatch(
          UINT              Handle,
    const float*            pNumSegs,
    const D3DTRIPATCH_INFO* pTriPatchInfo) {
    static bool s_errorShown = false;

    if (!std::exchange(s_errorShown, true))
      Logger::warn("D3D9DeviceEx::DrawTriPatch: Stub");

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::DeletePatch(UINT Handle) {
    static bool s_errorShown = false;

    if (!std::exchange(s_errorShown, true))
      Logger::warn("D3D9DeviceEx::DeletePatch: Stub");

    return D3DERR_INVALIDCALL;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateQuery(D3DQUERYTYPE Type, IDirect3DQuery9** ppQuery) {
    HRESULT hr = D3D9Query::QuerySupported(this, Type);

    if (ppQuery == nullptr || hr != D3D_OK)
      return hr;

    try {
      *ppQuery = ref(new D3D9Query(this, Type));
      return D3D_OK;
    }
    catch (const DxvkError & e) {
      Logger::err(e.message());
      return D3DERR_NOTAVAILABLE;
    }
  }


  // Ex Methods


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetConvolutionMonoKernel(
          UINT   width,
          UINT   height,
          float* rows,
          float* columns) {
    // We don't advertise support for this.
    return D3DERR_INVALIDCALL;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::ComposeRects(
          IDirect3DSurface9*      pSrc,
          IDirect3DSurface9*      pDst,
          IDirect3DVertexBuffer9* pSrcRectDescs,
          UINT                    NumRects,
          IDirect3DVertexBuffer9* pDstRectDescs,
          D3DCOMPOSERECTSOP       Operation,
          int                     Xoffset,
          int                     Yoffset) {
    static bool s_errorShown = false;

    if (!std::exchange(s_errorShown, true))
      Logger::warn("D3D9DeviceEx::ComposeRects: Stub");

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetGPUThreadPriority(INT* pPriority) {
    static bool s_errorShown = false;

    if (!std::exchange(s_errorShown, true))
      Logger::warn("D3D9DeviceEx::GetGPUThreadPriority: Stub");

    if (unlikely(pPriority == nullptr))
      return D3DERR_INVALIDCALL;

    *pPriority = 0;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetGPUThreadPriority(INT Priority) {
    static bool s_errorShown = false;

    if (!std::exchange(s_errorShown, true))
      Logger::warn("D3D9DeviceEx::SetGPUThreadPriority: Stub");

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::WaitForVBlank(UINT iSwapChain) {
    if (unlikely(iSwapChain != 0))
      return D3DERR_INVALIDCALL;

    return m_implicitSwapchain->WaitForVBlank();
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CheckResourceResidency(IDirect3DResource9** pResourceArray, UINT32 NumResources) {
    static bool s_errorShown = false;

    if (!std::exchange(s_errorShown, true))
      Logger::warn("D3D9DeviceEx::CheckResourceResidency: Stub");

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::SetMaximumFrameLatency(UINT MaxLatency) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(MaxLatency > 30))
      return D3DERR_INVALIDCALL;

    if (MaxLatency == 0)
      MaxLatency = DefaultFrameLatency;

    if (MaxLatency > MaxFrameLatency)
      MaxLatency = MaxFrameLatency;

    m_frameLatency = MaxLatency;

    m_implicitSwapchain->SyncFrameLatency();

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetMaximumFrameLatency(UINT* pMaxLatency) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(pMaxLatency == nullptr))
      return D3DERR_INVALIDCALL;

    *pMaxLatency = m_frameLatency;

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CheckDeviceState(HWND hDestinationWindow) {
    static bool s_errorShown = false;

    if (!std::exchange(s_errorShown, true))
      Logger::warn("D3D9DeviceEx::CheckDeviceState: Stub");

    return D3D_OK;
  }


    HRESULT STDMETHODCALLTYPE D3D9DeviceEx::PresentEx(
        const RECT* pSourceRect,
        const RECT* pDestRect,
        HWND hDestWindowOverride,
        const RGNDATA* pDirtyRegion,
        DWORD dwFlags) {

        BmvrWaterTestPoll();

        using PresentSpikeClock = std::chrono::steady_clock;
        struct PresentSpikeSample {
            bool valid = false;
            uint64_t cycleUs = 0;
            uint64_t outsideUs = 0;
            uint64_t insideUs = 0;
            uint64_t cursorUs = 0;
            uint64_t preVrUs = 0;
            uint64_t presentLockUs = 0;
            uint64_t swapchainUs = 0;
            uint64_t postStatsUs = 0;
            uint64_t consumerGateUs = 0;
            uint64_t busyCheckUs = 0;
            uint64_t textureWaitUs = 0;
            uint64_t barrierWaitUs = 0;
            uint64_t updateUs = 0;
            uint64_t restoreUs = 0;
            uint64_t otherUs = 0;
            uint64_t preEndFrameUs = 0;
            uint64_t endFrameUs = 0;
            uint64_t postEndFrameUs = 0;
            uint64_t updatePrePoseUs = 0;
            uint64_t updatePosesUs = 0;
            uint64_t updateSettingsUs = 0;
            uint64_t updateSubmitUs = 0;
            uint64_t updatePlayerUs = 0;
            uint64_t updateTrackingUs = 0;
            uint64_t updateInputUs = 0;
            uint64_t updateTailUs = 0;
            uint64_t submitTimingDataUs = 0;
            uint64_t submitTextureLockUs = 0;
            uint64_t submitPrepareUs = 0;
            uint64_t submitQueueLockUs = 0;
            uint64_t submitOverlayBindUs = 0;
            uint64_t submitLeftEyeUs = 0;
            uint64_t submitRightEyeUs = 0;
            uint64_t submitFinishUs = 0;
            uint64_t submitHandHudUs = 0;
            uint64_t submitSlotGateUs = 0;
            uint32_t submitSlotIndex = 0;
            uint32_t submitSlotLast = 0;
            uint32_t submitSlotSkipTotal = 0;
            bool submitSlotSkipped = false;
            bool submitSlotAdvanced = false;
            bool asyncSubmitPending = false;
            uint64_t asyncSubmitTotalUs = 0;
            uint64_t asyncSubmitSlotUs = 0;
            uint64_t asyncSubmitQueueUs = 0;
            uint64_t asyncSubmitEyesUs = 0;
            uint64_t asyncSubmitHandoffUs = 0;
            uint32_t asyncSubmitQueued = 0;
            uint32_t asyncSubmitCompleted = 0;
            uint32_t asyncSubmitErrors = 0;
            uint32_t completed = 0;
            uint32_t submitted = 0;
            uint32_t endFrameThreadId = 0;
            bool queued = false;
            bool sourceBusy = false;
            bool endFrameOnPresentThread = false;
        };

        static thread_local bool s_presentSpikeTimingWasEnabled = false;
        static thread_local PresentSpikeClock::time_point s_lastPresentSpikeExit{};
        static thread_local DWORD s_lastPresentSpikeReportMs = 0;
        static thread_local PresentSpikeSample s_worstPresentSpike{};

        VR* const presentSpikeVr = (g_Game != nullptr) ? g_Game->m_VR : nullptr;
        const bool presentSpikeDiagnostics =
            presentSpikeVr != nullptr && presentSpikeVr->m_PresentSpikeDebugLog;
        const auto presentSpikeEntry = presentSpikeDiagnostics
            ? PresentSpikeClock::now()
            : PresentSpikeClock::time_point{};
        uint64_t presentSpikeOutsideUs = 0;
        uint64_t presentSpikeCursorUs = 0;
        uint64_t presentSpikePreVrUs = 0;
        uint64_t presentSpikeLockUs = 0;
        uint64_t presentSpikeSwapchainUs = 0;
        uint64_t presentSpikePostStatsUs = 0;
        uint64_t presentSpikeConsumerGateUs = 0;
        uint64_t presentSpikeBusyCheckUs = 0;
        uint64_t presentSpikeTextureWaitUs = 0;
        uint64_t presentSpikeBarrierWaitUs = 0;
        uint64_t presentSpikeUpdateUs = 0;
        uint64_t presentSpikeRestoreUs = 0;
        PresentSpikeClock::time_point presentSpikeCursorEnd{};
        PresentSpikeClock::time_point presentSpikePreVrEnd{};
        PresentSpikeClock::time_point presentSpikeSwapchainEnd{};
        bool presentSpikeSourceBusy = false;
        uint64_t presentSpikePreEndFrameUs = 0;
        uint64_t presentSpikeEndFrameUs = 0;
        uint64_t presentSpikePostEndFrameUs = 0;
        uint32_t presentSpikeEndFrameThreadId = 0;
        bool presentSpikeEndFrameOnPresentThread = false;
        const DWORD presentSpikeCurrentThreadId = presentSpikeDiagnostics
            ? ::GetCurrentThreadId()
            : 0;

        if (!presentSpikeDiagnostics) {
            s_presentSpikeTimingWasEnabled = false;
        }
        else {
            if (!s_presentSpikeTimingWasEnabled) {
                s_lastPresentSpikeExit = {};
                s_lastPresentSpikeReportMs = ::GetTickCount();
                s_worstPresentSpike = {};
                s_presentSpikeTimingWasEnabled = true;
            }
            if (s_lastPresentSpikeExit.time_since_epoch().count() != 0) {
                presentSpikeOutsideUs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        presentSpikeEntry - s_lastPresentSpikeExit).count());
            }

            uint64_t endFrameEntryUs = 0;
            uint64_t endFrameExitUs = 0;
            for (int attempt = 0; attempt < 4; ++attempt) {
                const uint32_t seq1 = presentSpikeVr->m_PresentSpikeEndFrameSeq.load(
                    std::memory_order_acquire);
                if ((seq1 & 1u) != 0u)
                    continue;
                endFrameEntryUs = presentSpikeVr->m_PresentSpikeEndFrameEntryUs.load(
                    std::memory_order_relaxed);
                endFrameExitUs = presentSpikeVr->m_PresentSpikeEndFrameExitUs.load(
                    std::memory_order_relaxed);
                presentSpikeEndFrameThreadId =
                    presentSpikeVr->m_PresentSpikeEndFrameThreadId.load(
                        std::memory_order_relaxed);
                const uint32_t seq2 = presentSpikeVr->m_PresentSpikeEndFrameSeq.load(
                    std::memory_order_acquire);
                if (seq1 == seq2 && (seq2 & 1u) == 0u)
                    break;
                endFrameEntryUs = 0;
                endFrameExitUs = 0;
                presentSpikeEndFrameThreadId = 0;
            }

            if (endFrameEntryUs != 0 && endFrameExitUs >= endFrameEntryUs) {
                presentSpikeEndFrameUs = endFrameExitUs - endFrameEntryUs;
                presentSpikeEndFrameOnPresentThread =
                    presentSpikeEndFrameThreadId == presentSpikeCurrentThreadId;
                if (presentSpikeEndFrameOnPresentThread &&
                    s_lastPresentSpikeExit.time_since_epoch().count() != 0) {
                    const uint64_t lastPresentExitUs = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            s_lastPresentSpikeExit.time_since_epoch()).count());
                    const uint64_t currentPresentEntryUs = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            presentSpikeEntry.time_since_epoch()).count());
                    if (endFrameEntryUs >= lastPresentExitUs &&
                        endFrameExitUs <= currentPresentEntryUs) {
                        presentSpikePreEndFrameUs =
                            endFrameEntryUs - lastPresentExitUs;
                        presentSpikePostEndFrameUs =
                            currentPresentEntryUs - endFrameExitUs;
                    }
                }
            }
        }

        if (m_cursor.IsSoftwareCursor()) {
            D3D9_SOFTWARE_CURSOR* pSoftwareCursor = m_cursor.GetSoftwareCursor();

            UINT cursorWidth = pSoftwareCursor->DrawCursor ? pSoftwareCursor->Width : 0;
            UINT cursorHeight = pSoftwareCursor->DrawCursor ? pSoftwareCursor->Height : 0;

            m_implicitSwapchain->SetCursorPosition(pSoftwareCursor->X - pSoftwareCursor->XHotSpot,
                pSoftwareCursor->Y - pSoftwareCursor->YHotSpot,
                cursorWidth, cursorHeight);

            // Once a hardware cursor has been set or the device has been reset,
            // we need to ensure that we render a 0-sized rectangle first, and
            // only then fully clear the software cursor.
            if (unlikely(pSoftwareCursor->ClearCursor)) {
                pSoftwareCursor->Width = 0;
                pSoftwareCursor->Height = 0;
                pSoftwareCursor->XHotSpot = 0;
                pSoftwareCursor->YHotSpot = 0;
                pSoftwareCursor->ClearCursor = false;
            }
        }

        if (presentSpikeDiagnostics) {
            presentSpikeCursorEnd = PresentSpikeClock::now();
            presentSpikeCursorUs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    presentSpikeCursorEnd - presentSpikeEntry).count());
        }

        const DWORD presentThreadId = ::GetCurrentThreadId();
        VR* postPresentVR = nullptr;

        if (g_Game && g_Game->m_VR && g_Game->m_VR->m_CreatedVRTextures &&
            g_Game->m_VR->m_StereoRenderViewActive) {
            VR* vr = g_Game->m_VR;
            const bool inGame = (g_Game->m_EngineClient && g_Game->m_EngineClient->IsInGame());
            const bool queued = (g_Game->GetMatQueueMode() != 0);

            // The desktop swapchain is presented below. Single-threaded rendering can still
            // mirror the current eye before Present so the desktop window is live. Queued
            // rendering must not resolve or mirror mutable eye surfaces here: those
            // StretchRect/backbuffer writes can overlap Source's water/shadow RTT work.
            // Queued eyes are copied into immutable submit snapshots by the Source completion
            // transaction before this Present path consumes them.
            const bool useOriginalQueuedPresentPath =
                inGame && queued && vr->m_ShadowTweaksEnabled && vr->m_DesktopMirrorEnabled;

            if (!inGame) {
                vr->ClearD3DAimLineOverlay();
                vr->ClearQueuedProjectedItemLabels();
            }
            else if (!queued) {
                VrAimLineDrawOverlaysToEyeSurfaces(this, vr, true);
            }

            if (!(inGame && queued))
                VrResolveEyeSurfacesToSubmit(this, vr);

            if (!(inGame && queued)) {
                VrMirrorEyeToDesktopBackBuffer(this, vr, pDestRect, hDestWindowOverride);
            }
            else if (useOriginalQueuedPresentPath) {
                // Never wait behind the completion worker here: that worker may be
                // flushing the just-finished snapshot. A missed desktop copy for one
                // Present is preferable to recreating the VR CPU-frame-time spike.
                std::unique_lock<TextureStateMutex> desktopSnapshotLock(
                    vr->m_TextureMutex,
                    std::try_to_lock);
                bool queuedCleanMirrorReady = false;
                if (desktopSnapshotLock.owns_lock()) {
                    const bool queuedCleanMirrorRequested =
                        vr->m_DesktopMirrorHidePluginOverlaysRequested;
                    queuedCleanMirrorReady =
                        !queuedCleanMirrorRequested ||
                        (vr->m_D9DesktopMirrorSurface &&
                            vr->m_QueuedDesktopMirrorPreOverlayReady.load(std::memory_order_acquire));
                }
                if (desktopSnapshotLock.owns_lock() &&
                    vr->m_QueuedEyeSubmitIsolationReady.load(std::memory_order_acquire) &&
                    queuedCleanMirrorReady) {
                    VrMirrorEyeToDesktopBackBuffer(this, vr, pDestRect, hDestWindowOverride);
                }
                else {
                    VrCompositeNativeHudToDesktopBackBuffer(this, vr);
                }
            }
            else if (vr->m_DesktopMirrorEnabled) {
                VrCompositeNativeHudToDesktopBackBuffer(this, vr);
            }

            if (inGame && queued)
                postPresentVR = vr;

            // Do not wait the DXVK device idle before Present here. With Source
            // mat_queue_mode 2 the material/render worker can still be issuing commands
            // while the desktop Present path is entered. The Source completion marker and
            // consumer gate provide the synchronization point used by VR::Update instead.
        }

        if (presentSpikeDiagnostics) {
            presentSpikePreVrEnd = PresentSpikeClock::now();
            presentSpikePreVrUs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    presentSpikePreVrEnd - presentSpikeCursorEnd).count());
        }

        HRESULT result = D3D_OK;
        {
            D3D9DeviceLock queuedPresentLock;
            if (g_Game && g_Game->m_VR && g_Game->GetMatQueueMode() != 0) {
                // Swapchain Present is outside Source's material call queue. Drain
                // already-active Source calls and isolate only this transaction rather
                // than making every draw in the rendered frame contend on one spinlock.
                VR* const timingVr = g_Game->m_VR;
                if (timingVr->m_RenderPipelineDebugLog || presentSpikeDiagnostics) {
                    const auto lockWaitStart = std::chrono::steady_clock::now();
                    queuedPresentLock = LockDeviceExclusive();
                    const auto lockWaitEnd = std::chrono::steady_clock::now();
                    const uint64_t lockWaitUs = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            lockWaitEnd - lockWaitStart).count());
                    if (presentSpikeDiagnostics)
                        presentSpikeLockUs = lockWaitUs;
                    if (timingVr->m_RenderPipelineDebugLog) {
                        timingVr->m_PresentExclusiveLockWaitUsLast.store(
                            lockWaitUs,
                            std::memory_order_relaxed);
                        uint64_t previousMax =
                            timingVr->m_PresentExclusiveLockWaitUsMax.load(
                                std::memory_order_relaxed);
                        while (lockWaitUs > previousMax &&
                            !timingVr->m_PresentExclusiveLockWaitUsMax.compare_exchange_weak(
                                previousMax,
                                lockWaitUs,
                                std::memory_order_relaxed)) {
                        }
                    }
                }
                else {
                    queuedPresentLock = LockDeviceExclusive();
                }
            }

            const auto presentSpikeSwapchainStart = presentSpikeDiagnostics
                ? PresentSpikeClock::now()
                : PresentSpikeClock::time_point{};
            result = m_implicitSwapchain->Present(
                pSourceRect,
                pDestRect,
                hDestWindowOverride,
                pDirtyRegion,
                dwFlags);
            if (presentSpikeDiagnostics) {
                presentSpikeSwapchainEnd = PresentSpikeClock::now();
                presentSpikeSwapchainUs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        presentSpikeSwapchainEnd - presentSpikeSwapchainStart).count());
            }
        }

        if (g_Game && g_Game->m_VR) {
            VR* const timingVr = g_Game->m_VR;
            static thread_local bool s_presentTimingWasEnabled = false;
            static thread_local std::chrono::steady_clock::time_point
                s_lastPresentCallTime{};
            if (timingVr->m_RenderPipelineDebugLog) {
                const auto presentCallNow = std::chrono::steady_clock::now();
                if (!s_presentTimingWasEnabled)
                    s_lastPresentCallTime = {};

                timingVr->m_PresentCallCount.fetch_add(
                    1,
                    std::memory_order_relaxed);
                if (s_lastPresentCallTime.time_since_epoch().count() != 0) {
                    const uint64_t frameIntervalUs = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            presentCallNow - s_lastPresentCallTime).count());
                    uint64_t previousMax =
                        timingVr->m_PresentFrameIntervalUsMax.load(
                            std::memory_order_relaxed);
                    while (frameIntervalUs > previousMax &&
                        !timingVr->m_PresentFrameIntervalUsMax.compare_exchange_weak(
                            previousMax,
                            frameIntervalUs,
                            std::memory_order_relaxed)) {
                    }
                }
                s_lastPresentCallTime = presentCallNow;
                s_presentTimingWasEnabled = true;
            }
            else {
                s_presentTimingWasEnabled = false;
            }
        }

        if (g_Game && g_Game->m_VR && g_Game->m_VR->m_CreatedVRTextures) {
            VR* vr = g_Game->m_VR;
            const bool inGame = (g_Game->m_EngineClient && g_Game->m_EngineClient->IsInGame());
            const bool queued = (g_Game->GetMatQueueMode() != 0);

            if (vr->m_RenderPipelineDebugLog) {
                static DWORD s_lastRenderPipelinePresentLogMs = 0;
                const DWORD nowMs = ::GetTickCount();
                const float maxHz = vr->m_RenderPipelineDebugLogHz;
                const DWORD minIntervalMs = maxHz > 0.0f
                    ? (DWORD)(1000.0f / std::max(1.0f, maxHz))
                    : 0;

                if (minIntervalMs == 0 || nowMs - s_lastRenderPipelinePresentLogMs >= minIntervalMs) {
                    const DWORD wallClockGapMs = s_lastRenderPipelinePresentLogMs != 0
                        ? nowMs - s_lastRenderPipelinePresentLogMs
                        : 0;
                    s_lastRenderPipelinePresentLogMs = nowMs;
                    const uint32_t completed = vr->m_RenderCompletedFrameId.load(std::memory_order_acquire);
                    const uint32_t submitted = vr->m_LastSubmittedFrameId.load(std::memory_order_acquire);
                    const uint32_t staleStreak = vr->m_QueuedSubmitStaleStreak.load(std::memory_order_acquire);

                    const uint64_t lockWaitUsLast =
                        vr->m_PresentExclusiveLockWaitUsLast.load(
                            std::memory_order_relaxed);
                    const uint64_t lockWaitUsMax =
                        vr->m_PresentExclusiveLockWaitUsMax.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint64_t presentCalls =
                        vr->m_PresentCallCount.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint64_t frameIntervalUsMax =
                        vr->m_PresentFrameIntervalUsMax.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint32_t submitEntries =
                        vr->m_SubmitVRTexturesEntryCount.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint32_t submitInFlightSkips =
                        vr->m_SubmitInFlightSkipCount.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint32_t frameIndexMatches =
                        vr->m_CompositorFrameIndexDedupSkipCount.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint32_t submitCalls =
                        vr->m_ActualCompositorSubmitCount.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint32_t submitNone =
                        vr->m_SubmitEyeNoneCount.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint32_t submitAlready =
                        vr->m_SubmitEyeAlreadySubmittedCount.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint32_t submitOtherError =
                        vr->m_SubmitEyeOtherErrorCount.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint32_t poseWaits =
                        vr->m_PoseWaitCount.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint32_t poseWaitOvershoots =
                        vr->m_PoseWaitOvershootCount.exchange(
                            0,
                            std::memory_order_relaxed);
                    const uint64_t poseWaitOvershootUsMax =
                        vr->m_PoseWaitOvershootUsMax.exchange(
                            0,
                            std::memory_order_relaxed);

                    Game::logMsg("[VR][RenderPipe][Present] tid=%lu q=%d inGame=%d completed=%u submitted=%u renderedNew=%d waitCfg=%d stale=%u result=0x%08lX flags=0x%08lX renderTid=%u lockWaitUsLast=%llu lockWaitUsMax=%llu presentCalls=%llu wallClockGapMs=%lu frameIntervalUsMax=%llu submitEntries=%u inFlightSkips=%u frameIndexMatches=%u submitCalls=%u submitNone=%u submitAlready=%u submitOtherErr=%u poseWaits=%u poseWaitOvershoots=%u poseWaitOvershootUsMax=%llu",
                        presentThreadId, queued ? 1 : 0, inGame ? 1 : 0,
                        completed, submitted,
                        vr->m_RenderedNewFrame.load(std::memory_order_acquire) ? 1 : 0,
                        vr->m_QueuedSubmitWaitMs, staleStreak,
                        static_cast<unsigned long>(result),
                        static_cast<unsigned long>(dwFlags),
                        vr->m_RenderThreadId.load(std::memory_order_acquire),
                        static_cast<unsigned long long>(lockWaitUsLast),
                        static_cast<unsigned long long>(lockWaitUsMax),
                        static_cast<unsigned long long>(presentCalls),
                        static_cast<unsigned long>(wallClockGapMs),
                        static_cast<unsigned long long>(frameIntervalUsMax),
                        submitEntries,
                        submitInFlightSkips,
                        frameIndexMatches,
                        submitCalls,
                        submitNone,
                        submitAlready,
                        submitOtherError,
                        poseWaits,
                        poseWaitOvershoots,
                        static_cast<unsigned long long>(poseWaitOvershootUsMax));
                }
            }
        }

        if (presentSpikeDiagnostics) {
            const auto presentSpikePostStatsEnd = PresentSpikeClock::now();
            presentSpikePostStatsUs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    presentSpikePostStatsEnd - presentSpikeSwapchainEnd).count());
        }

        // Pair Source's producer publication with a final queued-render completion
        // barrier, then release it before VR::Update because pose waits must not hold it.
        std::unique_lock<std::recursive_mutex> sourceRenderConsumerGate;
        bool queuedSourceRenderBusy = false;
        if (postPresentVR) {
            const bool inGame = postPresentVR->m_Game && postPresentVR->m_Game->m_EngineClient &&
                postPresentVR->m_Game->m_EngineClient->IsInGame();
            const bool queued = postPresentVR->m_Game && postPresentVR->m_Game->GetMatQueueMode() != 0;
            const auto presentSpikeConsumerGateStart = presentSpikeDiagnostics
                ? PresentSpikeClock::now()
                : PresentSpikeClock::time_point{};
            if (queued)
                sourceRenderConsumerGate = std::unique_lock<std::recursive_mutex>(postPresentVR->m_SourceRenderConsumerGate);
            if (presentSpikeDiagnostics) {
                const auto presentSpikeConsumerGateEnd = PresentSpikeClock::now();
                presentSpikeConsumerGateUs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        presentSpikeConsumerGateEnd - presentSpikeConsumerGateStart).count());
            }
            const auto presentSpikeBusyCheckStart = presentSpikeDiagnostics
                ? PresentSpikeClock::now()
                : PresentSpikeClock::time_point{};
            queuedSourceRenderBusy = inGame && queued && postPresentVR->IsSourceRenderQueueBusy();
            if (presentSpikeDiagnostics) {
                const auto presentSpikeBusyCheckEnd = PresentSpikeClock::now();
                presentSpikeBusyCheckUs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        presentSpikeBusyCheckEnd - presentSpikeBusyCheckStart).count());
                presentSpikeSourceBusy = queuedSourceRenderBusy;
            }
        }

        // Preserve the normal queued path's final texture-lifecycle/device barrier.
        // It prevents VR::Update from racing a late unbracketed D3D9 call, but performs
        // no post-Present eye resolve or overlay work.
        if (!queuedSourceRenderBusy && postPresentVR &&
            postPresentVR->m_CreatedVRTextures.load(std::memory_order_acquire)) {
            const auto presentSpikeTextureWaitStart = presentSpikeDiagnostics
                ? PresentSpikeClock::now()
                : PresentSpikeClock::time_point{};
            std::lock_guard<TextureStateMutex> textureLifecycleLock(postPresentVR->m_TextureMutex);
            const auto presentSpikeTextureWaitEnd = presentSpikeDiagnostics
                ? PresentSpikeClock::now()
                : PresentSpikeClock::time_point{};
            if (presentSpikeDiagnostics) {
                presentSpikeTextureWaitUs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        presentSpikeTextureWaitEnd - presentSpikeTextureWaitStart).count());
            }
            const auto presentSpikeBarrierWaitStart = presentSpikeDiagnostics
                ? PresentSpikeClock::now()
                : PresentSpikeClock::time_point{};
            D3D9DeviceLock postPresentDeviceBarrier = LockDeviceExclusive();
            if (presentSpikeDiagnostics) {
                const auto presentSpikeBarrierWaitEnd = PresentSpikeClock::now();
                presentSpikeBarrierWaitUs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        presentSpikeBarrierWaitEnd - presentSpikeBarrierWaitStart).count());
            }
        }

        if (sourceRenderConsumerGate.owns_lock())
            sourceRenderConsumerGate.unlock();

        const auto presentSpikeUpdateStart = presentSpikeDiagnostics
            ? PresentSpikeClock::now()
            : PresentSpikeClock::time_point{};
        if (g_Game && g_Game->m_VR)
            g_Game->m_VR->Update();
        if (presentSpikeDiagnostics) {
            const auto presentSpikeUpdateEnd = PresentSpikeClock::now();
            presentSpikeUpdateUs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    presentSpikeUpdateEnd - presentSpikeUpdateStart).count());
        }

        const auto presentSpikeRestoreStart = presentSpikeDiagnostics
            ? PresentSpikeClock::now()
            : PresentSpikeClock::time_point{};
        if (g_Game && g_Game->m_VR && g_Game->GetMatQueueMode() == 0)
            VrAimLineRestoreOverlayBackups(this, g_Game->m_VR);
        if (presentSpikeDiagnostics) {
            const auto presentSpikeRestoreEnd = PresentSpikeClock::now();
            presentSpikeRestoreUs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    presentSpikeRestoreEnd - presentSpikeRestoreStart).count());
        }

        if (presentSpikeDiagnostics) {
            const auto presentSpikeExit = PresentSpikeClock::now();
            const uint64_t presentSpikeInsideUs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    presentSpikeExit - presentSpikeEntry).count());
            const uint64_t presentSpikeCycleUs =
                presentSpikeOutsideUs + presentSpikeInsideUs;
            const uint64_t presentSpikeAccountedUs =
                presentSpikeCursorUs +
                presentSpikePreVrUs +
                presentSpikeLockUs +
                presentSpikeSwapchainUs +
                presentSpikePostStatsUs +
                presentSpikeConsumerGateUs +
                presentSpikeBusyCheckUs +
                presentSpikeTextureWaitUs +
                presentSpikeBarrierWaitUs +
                presentSpikeUpdateUs +
                presentSpikeRestoreUs;
            const uint64_t presentSpikeOtherUs =
                presentSpikeInsideUs > presentSpikeAccountedUs
                    ? presentSpikeInsideUs - presentSpikeAccountedUs
                    : 0;
            const uint64_t presentSpikeThresholdUs = static_cast<uint64_t>(
                presentSpikeVr->m_PresentSpikeThresholdMs * 1000.0f);

            if (presentSpikeCycleUs >= presentSpikeThresholdUs &&
                (!s_worstPresentSpike.valid ||
                    presentSpikeCycleUs > s_worstPresentSpike.cycleUs)) {
                s_worstPresentSpike.valid = true;
                s_worstPresentSpike.cycleUs = presentSpikeCycleUs;
                s_worstPresentSpike.outsideUs = presentSpikeOutsideUs;
                s_worstPresentSpike.insideUs = presentSpikeInsideUs;
                s_worstPresentSpike.cursorUs = presentSpikeCursorUs;
                s_worstPresentSpike.preVrUs = presentSpikePreVrUs;
                s_worstPresentSpike.presentLockUs = presentSpikeLockUs;
                s_worstPresentSpike.swapchainUs = presentSpikeSwapchainUs;
                s_worstPresentSpike.postStatsUs = presentSpikePostStatsUs;
                s_worstPresentSpike.consumerGateUs = presentSpikeConsumerGateUs;
                s_worstPresentSpike.busyCheckUs = presentSpikeBusyCheckUs;
                s_worstPresentSpike.textureWaitUs = presentSpikeTextureWaitUs;
                s_worstPresentSpike.barrierWaitUs = presentSpikeBarrierWaitUs;
                s_worstPresentSpike.updateUs = presentSpikeUpdateUs;
                s_worstPresentSpike.restoreUs = presentSpikeRestoreUs;
                s_worstPresentSpike.otherUs = presentSpikeOtherUs;
                s_worstPresentSpike.preEndFrameUs = presentSpikePreEndFrameUs;
                s_worstPresentSpike.endFrameUs = presentSpikeEndFrameUs;
                s_worstPresentSpike.postEndFrameUs = presentSpikePostEndFrameUs;
                s_worstPresentSpike.updatePrePoseUs =
                    presentSpikeVr->m_PresentSpikeUpdatePrePoseUs;
                s_worstPresentSpike.updatePosesUs =
                    presentSpikeVr->m_PresentSpikeUpdatePosesUs;
                s_worstPresentSpike.updateSettingsUs =
                    presentSpikeVr->m_PresentSpikeUpdateSettingsUs;
                s_worstPresentSpike.updateSubmitUs =
                    presentSpikeVr->m_PresentSpikeUpdateSubmitUs;
                s_worstPresentSpike.updatePlayerUs =
                    presentSpikeVr->m_PresentSpikeUpdatePlayerUs;
                s_worstPresentSpike.updateTrackingUs =
                    presentSpikeVr->m_PresentSpikeUpdateTrackingUs;
                s_worstPresentSpike.updateInputUs =
                    presentSpikeVr->m_PresentSpikeUpdateInputUs;
                s_worstPresentSpike.updateTailUs =
                    presentSpikeVr->m_PresentSpikeUpdateTailUs;
                s_worstPresentSpike.submitTimingDataUs =
                    presentSpikeVr->m_PresentSpikeSubmitTimingDataUs;
                s_worstPresentSpike.submitTextureLockUs =
                    presentSpikeVr->m_PresentSpikeSubmitTextureLockUs;
                s_worstPresentSpike.submitPrepareUs =
                    presentSpikeVr->m_PresentSpikeSubmitPrepareUs;
                s_worstPresentSpike.submitQueueLockUs =
                    presentSpikeVr->m_PresentSpikeSubmitQueueLockUs;
                s_worstPresentSpike.submitOverlayBindUs =
                    presentSpikeVr->m_PresentSpikeSubmitOverlayBindUs;
                s_worstPresentSpike.submitLeftEyeUs =
                    presentSpikeVr->m_PresentSpikeSubmitLeftEyeUs;
                s_worstPresentSpike.submitRightEyeUs =
                    presentSpikeVr->m_PresentSpikeSubmitRightEyeUs;
                s_worstPresentSpike.submitFinishUs =
                    presentSpikeVr->m_PresentSpikeSubmitFinishUs;
                s_worstPresentSpike.submitHandHudUs =
                    presentSpikeVr->m_PresentSpikeSubmitHandHudUs;
                s_worstPresentSpike.submitSlotGateUs =
                    presentSpikeVr->m_PresentSpikeSubmitSlotGateUs;
                s_worstPresentSpike.submitSlotIndex =
                    presentSpikeVr->m_PresentSpikeSubmitSlotIndex;
                s_worstPresentSpike.submitSlotLast =
                    presentSpikeVr->m_PresentSpikeSubmitSlotLast;
                s_worstPresentSpike.submitSlotSkipped =
                    presentSpikeVr->m_PresentSpikeSubmitSlotSkipped;
                s_worstPresentSpike.submitSlotAdvanced =
                    presentSpikeVr->m_PresentSpikeSubmitSlotAdvanced;
                s_worstPresentSpike.submitSlotSkipTotal =
                    presentSpikeVr->m_CompositorFrameIndexDedupSkipCount.load(
                        std::memory_order_relaxed);
                s_worstPresentSpike.asyncSubmitPending =
                    presentSpikeVr->m_QueuedCompositorSubmitPending.load(
                        std::memory_order_acquire);
                s_worstPresentSpike.asyncSubmitTotalUs =
                    presentSpikeVr->m_QueuedCompositorSubmitTotalUsLast.load(
                        std::memory_order_acquire);
                s_worstPresentSpike.asyncSubmitSlotUs =
                    presentSpikeVr->m_QueuedCompositorSubmitSlotUsLast.load(
                        std::memory_order_acquire);
                s_worstPresentSpike.asyncSubmitQueueUs =
                    presentSpikeVr->m_QueuedCompositorSubmitQueueUsLast.load(
                        std::memory_order_acquire);
                s_worstPresentSpike.asyncSubmitEyesUs =
                    presentSpikeVr->m_QueuedCompositorSubmitEyesUsLast.load(
                        std::memory_order_acquire);
                s_worstPresentSpike.asyncSubmitHandoffUs =
                    presentSpikeVr->m_QueuedCompositorSubmitHandoffUsLast.load(
                        std::memory_order_acquire);
                s_worstPresentSpike.asyncSubmitQueued =
                    presentSpikeVr->m_QueuedCompositorSubmitQueuedCount.load(
                        std::memory_order_relaxed);
                s_worstPresentSpike.asyncSubmitCompleted =
                    presentSpikeVr->m_QueuedCompositorSubmitCompletedCount.load(
                        std::memory_order_relaxed);
                s_worstPresentSpike.asyncSubmitErrors =
                    presentSpikeVr->m_QueuedCompositorSubmitErrorCount.load(
                        std::memory_order_relaxed);
                s_worstPresentSpike.completed =
                    presentSpikeVr->m_RenderCompletedFrameId.load(
                        std::memory_order_acquire);
                s_worstPresentSpike.submitted =
                    presentSpikeVr->m_LastSubmittedFrameId.load(
                        std::memory_order_acquire);
                s_worstPresentSpike.queued =
                    g_Game != nullptr && g_Game->GetMatQueueMode() != 0;
                s_worstPresentSpike.sourceBusy = presentSpikeSourceBusy;
                s_worstPresentSpike.endFrameThreadId =
                    presentSpikeEndFrameThreadId;
                s_worstPresentSpike.endFrameOnPresentThread =
                    presentSpikeEndFrameOnPresentThread;
            }

            const DWORD presentSpikeNowMs = ::GetTickCount();
            const DWORD presentSpikeReportIntervalMs = static_cast<DWORD>(
                1000.0f / std::max(0.2f, presentSpikeVr->m_PresentSpikeDebugLogHz));
            bool presentSpikeLogged = false;
            if (presentSpikeNowMs - s_lastPresentSpikeReportMs >=
                presentSpikeReportIntervalMs) {
                if (s_worstPresentSpike.valid) {
                    const PresentSpikeSample& spike = s_worstPresentSpike;
                    Game::logMsg(
                        "[VR][PresentSpike] tid=%lu cycleUs=%llu outsideUs=%llu insideUs=%llu cursorUs=%llu preVrUs=%llu presentLockUs=%llu swapchainUs=%llu postStatsUs=%llu consumerGateUs=%llu busyCheckUs=%llu textureWaitUs=%llu barrierWaitUs=%llu updateUs=%llu restoreUs=%llu otherUs=%llu preEndFrameUs=%llu endFrameUs=%llu postEndFrameUs=%llu endFrameTid=%u endFrameSameTid=%d updPrePoseUs=%llu updPosesUs=%llu updSettingsUs=%llu updSubmitUs=%llu updPlayerUs=%llu updTrackingUs=%llu updInputUs=%llu updTailUs=%llu subTimingUs=%llu subTexLockUs=%llu subPrepareUs=%llu subQueueLockUs=%llu subOverlayUs=%llu subLeftUs=%llu subRightUs=%llu subFinishUs=%llu subHandHudUs=%llu subSlotUs=%llu slotIndex=%u slotLast=%u slotSkip=%d slotAdvance=%d slotSkipTotal=%u asyncPending=%d asyncTotalUs=%llu asyncSlotUs=%llu asyncQueueUs=%llu asyncEyesUs=%llu asyncHandoffUs=%llu asyncQueued=%u asyncCompleted=%u asyncErrors=%u q=%d sourceBusy=%d completed=%u submitted=%u",
                        ::GetCurrentThreadId(),
                        static_cast<unsigned long long>(spike.cycleUs),
                        static_cast<unsigned long long>(spike.outsideUs),
                        static_cast<unsigned long long>(spike.insideUs),
                        static_cast<unsigned long long>(spike.cursorUs),
                        static_cast<unsigned long long>(spike.preVrUs),
                        static_cast<unsigned long long>(spike.presentLockUs),
                        static_cast<unsigned long long>(spike.swapchainUs),
                        static_cast<unsigned long long>(spike.postStatsUs),
                        static_cast<unsigned long long>(spike.consumerGateUs),
                        static_cast<unsigned long long>(spike.busyCheckUs),
                        static_cast<unsigned long long>(spike.textureWaitUs),
                        static_cast<unsigned long long>(spike.barrierWaitUs),
                        static_cast<unsigned long long>(spike.updateUs),
                        static_cast<unsigned long long>(spike.restoreUs),
                        static_cast<unsigned long long>(spike.otherUs),
                        static_cast<unsigned long long>(spike.preEndFrameUs),
                        static_cast<unsigned long long>(spike.endFrameUs),
                        static_cast<unsigned long long>(spike.postEndFrameUs),
                        spike.endFrameThreadId,
                        spike.endFrameOnPresentThread ? 1 : 0,
                        static_cast<unsigned long long>(spike.updatePrePoseUs),
                        static_cast<unsigned long long>(spike.updatePosesUs),
                        static_cast<unsigned long long>(spike.updateSettingsUs),
                        static_cast<unsigned long long>(spike.updateSubmitUs),
                        static_cast<unsigned long long>(spike.updatePlayerUs),
                        static_cast<unsigned long long>(spike.updateTrackingUs),
                        static_cast<unsigned long long>(spike.updateInputUs),
                        static_cast<unsigned long long>(spike.updateTailUs),
                        static_cast<unsigned long long>(spike.submitTimingDataUs),
                        static_cast<unsigned long long>(spike.submitTextureLockUs),
                        static_cast<unsigned long long>(spike.submitPrepareUs),
                        static_cast<unsigned long long>(spike.submitQueueLockUs),
                        static_cast<unsigned long long>(spike.submitOverlayBindUs),
                        static_cast<unsigned long long>(spike.submitLeftEyeUs),
                        static_cast<unsigned long long>(spike.submitRightEyeUs),
                        static_cast<unsigned long long>(spike.submitFinishUs),
                        static_cast<unsigned long long>(spike.submitHandHudUs),
                        static_cast<unsigned long long>(spike.submitSlotGateUs),
                        spike.submitSlotIndex,
                        spike.submitSlotLast,
                        spike.submitSlotSkipped ? 1 : 0,
                        spike.submitSlotAdvanced ? 1 : 0,
                        spike.submitSlotSkipTotal,
                        spike.asyncSubmitPending ? 1 : 0,
                        static_cast<unsigned long long>(spike.asyncSubmitTotalUs),
                        static_cast<unsigned long long>(spike.asyncSubmitSlotUs),
                        static_cast<unsigned long long>(spike.asyncSubmitQueueUs),
                        static_cast<unsigned long long>(spike.asyncSubmitEyesUs),
                        static_cast<unsigned long long>(spike.asyncSubmitHandoffUs),
                        spike.asyncSubmitQueued,
                        spike.asyncSubmitCompleted,
                        spike.asyncSubmitErrors,
                        spike.queued ? 1 : 0,
                        spike.sourceBusy ? 1 : 0,
                        spike.completed,
                        spike.submitted);
                    presentSpikeLogged = true;
                }
                s_worstPresentSpike = {};
                s_lastPresentSpikeReportMs = presentSpikeNowMs;
            }

            // Do not attribute synchronous diagnostic file I/O to the next frame's
            // outside-Present Source work; the probe must not create its own spike.
            s_lastPresentSpikeExit = presentSpikeLogged
                ? PresentSpikeClock::now()
                : presentSpikeExit;
        }

        return result;
    }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateRenderTargetEx(
          UINT                Width,
          UINT                Height,
          D3DFORMAT           Format,
          D3DMULTISAMPLE_TYPE MultiSample,
          DWORD               MultisampleQuality,
          BOOL                Lockable,
          IDirect3DSurface9** ppSurface,
          HANDLE*             pSharedHandle,
          DWORD               Usage) {
    InitReturnPtr(ppSurface);

    if (unlikely(ppSurface == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(MultiSample > D3DMULTISAMPLE_16_SAMPLES))
      return D3DERR_INVALIDCALL;

    // The new Create functions added in 9Ex only accept the new USAGE flags added with 9Ex.
    // Yes, it actually fails when explicitly passing D3DUSAGE_RENDERTARGET.
    if (unlikely(Usage & ~(D3DUSAGE_RESTRICTED_CONTENT | D3DUSAGE_RESTRICT_SHARED_RESOURCE | D3DUSAGE_RESTRICT_SHARED_RESOURCE_DRIVER)))
      return D3DERR_INVALIDCALL;

    if (unlikely((Usage & (D3DUSAGE_RESTRICT_SHARED_RESOURCE | D3DUSAGE_RESTRICT_SHARED_RESOURCE_DRIVER)) != 0
      && pSharedHandle == nullptr))
      return D3DERR_INVALIDCALL;

    // Check if the sample count is valid and supported and
    // specifically return D3DERR_NOTAVAILABLE on failure.
    if (FAILED(DecodeMultiSampleType(m_dxvkDevice, MultiSample, MultisampleQuality, nullptr)))
      return D3DERR_NOTAVAILABLE;

    D3D9_COMMON_TEXTURE_DESC desc;
    desc.Width              = Width;
    desc.Height             = Height;
    desc.Depth              = 1;
    desc.ArraySize          = 1;
    desc.MipLevels          = 1;
    desc.Usage              = Usage | D3DUSAGE_RENDERTARGET;
    desc.Format             = EnumerateFormat(Format);
    desc.Pool               = D3DPOOL_DEFAULT;
    desc.Discard            = FALSE;
    desc.MultiSample        = MultiSample;
    desc.MultisampleQuality = MultisampleQuality;
    desc.IsBackBuffer       = FALSE;
    desc.IsAttachmentOnly   = TRUE;
    desc.IsLockable         = Lockable;
    BmvrApplyHl2vrMsaa(desc);

    // Because they are always lockable, image surfaces / offscreen plain surfaces
    // are restricted to using lockable depth stencil formats.
    if (unlikely(IsDepthStencilFormat(desc.Format) && !IsLockableDepthStencilFormat(desc.Format)))
      return D3DERR_INVALIDCALL;

    if (FAILED(D3D9CommonTexture::NormalizeTextureProperties(this, D3DRTYPE_SURFACE, &desc)))
      return D3DERR_INVALIDCALL;

    try {
      const bool bmvrSharedOpen = pSharedHandle != nullptr && *pSharedHandle != nullptr;
      const Com<D3D9Surface> surface = new D3D9Surface(this, &desc, IsExtended(), nullptr, pSharedHandle);
      m_initializer->InitTexture(surface->GetCommonTexture());
      *ppSurface = surface.ref();
      if (unlikely(pSharedHandle != nullptr))
        bmvr::NoteSharedResource(this, nullptr, *ppSurface, "surface", bmvrSharedOpen, *pSharedHandle);
      m_losableResourceCounter++;

      return D3D_OK;
    }
    catch (const DxvkError& e) {
      Logger::err(e.message());
      return D3DERR_OUTOFVIDEOMEMORY;
    }
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateOffscreenPlainSurfaceEx(
          UINT                Width,
          UINT                Height,
          D3DFORMAT           Format,
          D3DPOOL             Pool,
          IDirect3DSurface9** ppSurface,
          HANDLE*             pSharedHandle,
          DWORD               Usage) {
    InitReturnPtr(ppSurface);

    if (unlikely(ppSurface == nullptr))
      return D3DERR_INVALIDCALL;

    // The new Create functions added in 9Ex only accept the new USAGE flags added with 9Ex.
    if (unlikely(Usage & ~(D3DUSAGE_RESTRICTED_CONTENT | D3DUSAGE_RESTRICT_SHARED_RESOURCE | D3DUSAGE_RESTRICT_SHARED_RESOURCE_DRIVER)))
      return D3DERR_INVALIDCALL;

    if (unlikely((Usage & (D3DUSAGE_RESTRICT_SHARED_RESOURCE | D3DUSAGE_RESTRICT_SHARED_RESOURCE_DRIVER)) != 0
      && pSharedHandle == nullptr))
      return D3DERR_INVALIDCALL;

    D3D9_COMMON_TEXTURE_DESC desc;
    desc.Width              = Width;
    desc.Height             = Height;
    desc.Depth              = 1;
    desc.ArraySize          = 1;
    desc.MipLevels          = 1;
    desc.Usage              = Usage;
    desc.Format             = EnumerateFormat(Format);
    desc.Pool               = Pool;
    desc.Discard            = FALSE;
    desc.MultiSample        = D3DMULTISAMPLE_NONE;
    desc.MultisampleQuality = 0;
    desc.IsBackBuffer       = FALSE;
    desc.IsAttachmentOnly   = TRUE;
    // Docs: Off-screen plain surfaces are always lockable, regardless of their pool types.
    desc.IsLockable         = TRUE;

    if (FAILED(D3D9CommonTexture::NormalizeTextureProperties(this, D3DRTYPE_SURFACE, &desc)))
      return D3DERR_INVALIDCALL;

    try {
      void* initialData = nullptr;

      // On Windows Vista (so most likely D3D9Ex), pSharedHandle can be used to pass initial data
      // for an offscreen plain surface, but only for a very specific type of offscreen plain surface.
      if (unlikely(pSharedHandle != nullptr && Pool == D3DPOOL_SYSTEMMEM)) {
        initialData = *(reinterpret_cast<void**>(pSharedHandle));
        pSharedHandle = nullptr;
      }

      // Shared offscreen plain surfaces have to be in POOL_DEFAULT
      if (unlikely(pSharedHandle != nullptr && Pool != D3DPOOL_DEFAULT))
        return D3DERR_INVALIDCALL;

      const bool bmvrSharedOpen = pSharedHandle != nullptr && *pSharedHandle != nullptr;
      const Com<D3D9Surface> surface = new D3D9Surface(this, &desc, IsExtended(), nullptr, pSharedHandle);
      m_initializer->InitTexture(surface->GetCommonTexture(), initialData);
      *ppSurface = surface.ref();
      if (unlikely(pSharedHandle != nullptr))
        bmvr::NoteSharedResource(this, nullptr, *ppSurface, "surface", bmvrSharedOpen, *pSharedHandle);

      if (desc.Pool == D3DPOOL_DEFAULT)
        m_losableResourceCounter++;

      return D3D_OK;
    }
    catch (const DxvkError& e) {
      Logger::err(e.message());
      return D3DERR_OUTOFVIDEOMEMORY;
    }
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateDepthStencilSurfaceEx(
          UINT                Width,
          UINT                Height,
          D3DFORMAT           Format,
          D3DMULTISAMPLE_TYPE MultiSample,
          DWORD               MultisampleQuality,
          BOOL                Discard,
          IDirect3DSurface9** ppSurface,
          HANDLE*             pSharedHandle,
          DWORD               Usage) {
    InitReturnPtr(ppSurface);

    if (unlikely(ppSurface == nullptr))
      return D3DERR_INVALIDCALL;

    // The new Create functions added in 9Ex only accept the new USAGE flags added with 9Ex.
    // Yes, it actually fails when explicitly passing D3DUSAGE_DEPTHSTENCIL.
    if (unlikely(Usage & ~(D3DUSAGE_RESTRICTED_CONTENT | D3DUSAGE_RESTRICT_SHARED_RESOURCE | D3DUSAGE_RESTRICT_SHARED_RESOURCE_DRIVER)))
      return D3DERR_INVALIDCALL;

    if (unlikely((Usage & (D3DUSAGE_RESTRICT_SHARED_RESOURCE | D3DUSAGE_RESTRICT_SHARED_RESOURCE_DRIVER)) != 0
      && pSharedHandle == nullptr))
      return D3DERR_INVALIDCALL;

    D3D9_COMMON_TEXTURE_DESC desc;
    desc.Width              = Width;
    desc.Height             = Height;
    desc.Depth              = 1;
    desc.ArraySize          = 1;
    desc.MipLevels          = 1;
    desc.Usage              = Usage | D3DUSAGE_DEPTHSTENCIL;
    desc.Format             = EnumerateFormat(Format);
    desc.Pool               = D3DPOOL_DEFAULT;
    desc.Discard            = Discard;
    desc.MultiSample        = MultiSample;
    desc.MultisampleQuality = MultisampleQuality;
    desc.IsBackBuffer       = FALSE;
    desc.IsAttachmentOnly   = TRUE;
    desc.IsLockable         = IsLockableDepthStencilFormat(desc.Format);

    BmvrApplyHl2vrMsaa(desc);

    if (FAILED(D3D9CommonTexture::NormalizeTextureProperties(this, D3DRTYPE_SURFACE, &desc)))
      return D3DERR_INVALIDCALL;

    try {
      const bool bmvrSharedOpen = pSharedHandle != nullptr && *pSharedHandle != nullptr;
      const Com<D3D9Surface> surface = new D3D9Surface(this, &desc, IsExtended(), nullptr, pSharedHandle);
      m_initializer->InitTexture(surface->GetCommonTexture());
      *ppSurface = surface.ref();
      if (unlikely(pSharedHandle != nullptr))
        bmvr::NoteSharedResource(this, nullptr, *ppSurface, "surface", bmvrSharedOpen, *pSharedHandle);
      m_losableResourceCounter++;

      return D3D_OK;
    }
    catch (const DxvkError& e) {
      Logger::err(e.message());
      return D3DERR_OUTOFVIDEOMEMORY;
    }
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::ResetEx(
          D3DPRESENT_PARAMETERS* pPresentationParameters,
          D3DDISPLAYMODEEX*      pFullscreenDisplayMode) {
    if (unlikely(pPresentationParameters == nullptr))
      return D3DERR_INVALIDCALL;

    {
      D3D9DeviceLock lock = LockDevice();
      BmvrPayCopyDebt("Reset");
      BmvrWaterTestReset();
    }

    D3DPRESENT_PARAMETERS local = *pPresentationParameters;
    BmvrStripSwapchainMsaa(&local);
    BmvrKeepDesktopWindowed(&local);
    if (BmvrShouldSkipIdenticalWindowedReset(m_implicitSwapchain.ptr(), &local)
     || BmvrShouldSkipWindowedSizeReset(m_implicitSwapchain.ptr(), &local)) {
      m_deviceLostState = D3D9DeviceLostState::Ok;
      return D3D_OK;
    }
    pPresentationParameters = &local;

    VR* vr = (g_Game != nullptr) ? g_Game->m_VR : nullptr;
    if (vr) {
      vr->ReleaseVRRenderTargetsForDeviceReset();
    }

    D3D9DeviceLock lock = LockDevice();

    HRESULT hr;
    if (likely(m_deviceType != D3DDEVTYPE_NULLREF)) {
      hr = m_parent->ValidatePresentationParametersEx(pPresentationParameters, pFullscreenDisplayMode);

      if (unlikely(FAILED(hr)))
        return hr;
    }

    hr = ResetSwapChain(pPresentationParameters, pFullscreenDisplayMode);
    if (FAILED(hr))
      return hr;

    lock = D3D9DeviceLock();
    if (g_Game && g_Game->m_VR)
      g_Game->m_VR->RefreshBackBufferTexture(true);

    return D3D_OK;
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::GetDisplayModeEx(
          UINT                iSwapChain,
          D3DDISPLAYMODEEX*   pMode,
          D3DDISPLAYROTATION* pRotation) {
    if (unlikely(iSwapChain != 0))
      return D3DERR_INVALIDCALL;

    return m_implicitSwapchain->GetDisplayModeEx(pMode, pRotation);
  }


  HRESULT STDMETHODCALLTYPE D3D9DeviceEx::CreateAdditionalSwapChainEx(
          D3DPRESENT_PARAMETERS* pPresentationParameters,
    const D3DDISPLAYMODEEX*      pFullscreenDisplayMode,
          IDirect3DSwapChain9**  ppSwapChain) {
    D3D9DeviceLock lock = LockDevice();

    InitReturnPtr(ppSwapChain);

    if (ppSwapChain == nullptr || pPresentationParameters == nullptr)
      return D3DERR_INVALIDCALL;

    // Additional fullscreen swapchains are forbidden.
    if (!pPresentationParameters->Windowed)
      return D3DERR_INVALIDCALL;

    // We can't make another swapchain if we are fullscreen.
    if (!m_implicitSwapchain->GetPresentParams()->Windowed)
      return D3DERR_INVALIDCALL;

    if (unlikely(IsDeviceLost())) {
      return D3DERR_DEVICELOST;
    }

    m_implicitSwapchain->Invalidate(pPresentationParameters->hDeviceWindow);

    try {
      auto* swapchain = new D3D9SwapChainEx(this, pPresentationParameters, pFullscreenDisplayMode, false);
      *ppSwapChain = ref(swapchain);
      m_losableResourceCounter++;
    }
    catch (const DxvkError & e) {
      Logger::err(e.message());
      return D3DERR_NOTAVAILABLE;
    }

    return D3D_OK;
  }


  HRESULT D3D9DeviceEx::SetStateSamplerState(
    DWORD               StateSampler,
    D3DSAMPLERSTATETYPE Type,
    DWORD               Value) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(ShouldRecord()))
      return m_recorder->SetStateSamplerState(StateSampler, Type, Value);

    auto& state = m_state.samplerStates;

    if (state[StateSampler][Type] == Value)
      return D3D_OK;

    state[StateSampler][Type] = Value;

    const uint32_t samplerBit = 1u << StateSampler;

    m_textureSlotTracking.samplerStateDirty |= samplerBit;

    if (Type == D3DSAMP_SRGBTEXTURE && (m_textureSlotTracking.bound & samplerBit))
      m_textureSlotTracking.textureDirty |= samplerBit;

    constexpr DWORD Fetch4Enabled  = MAKEFOURCC('G', 'E', 'T', '4');
    constexpr DWORD Fetch4Disabled = MAKEFOURCC('G', 'E', 'T', '1');

    if (unlikely(Type == D3DSAMP_MIPMAPLODBIAS)) {
      if (unlikely(Value == Fetch4Enabled))
        m_textureSlotTracking.fetch4SamplerState |= samplerBit;
      else if (unlikely(Value == Fetch4Disabled))
        m_textureSlotTracking.fetch4SamplerState &= ~samplerBit;

      UpdateActiveFetch4(StateSampler);
    }

    if (unlikely(Type == D3DSAMP_MAGFILTER && (m_textureSlotTracking.fetch4SamplerState & samplerBit)))
      UpdateActiveFetch4(StateSampler);

    return D3D_OK;
  }


  HRESULT D3D9DeviceEx::SetStateTexture(DWORD StateSampler, IDirect3DBaseTexture9* pTexture) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(ShouldRecord()))
      return m_recorder->SetStateTexture(StateSampler, pTexture);

    if (m_state.textures[StateSampler] == pTexture)
      return D3D_OK;

    auto oldTexture = GetCommonTexture(m_state.textures[StateSampler]);
    auto newTexture = GetCommonTexture(pTexture);

    // We need to check our ops and disable respective stages.
    // Given we have transition from a null resource to
    // a valid resource or vice versa.
    const bool isPSSampler = StateSampler < caps::MaxTexturesPS;
    if (isPSSampler) {
      // If we either bind a new texture or unbind the old one,
      // we need to update the fixed function shader
      // because we generate a different shader based on whether each texture is bound.
      if (newTexture == nullptr || oldTexture == nullptr)
        m_dirty.set(D3D9DeviceDirtyFlag::FFPixelShader);
    }

    bool oldTextureIsCube = oldTexture != nullptr && oldTexture->IsCube();
    bool newTextureIsCube = newTexture != nullptr && newTexture->IsCube();
    if (unlikely(oldTextureIsCube != newTextureIsCube)) {
      m_textureSlotTracking.samplerStateDirty |= 1u << StateSampler;
    }

    DWORD oldUsage = oldTexture != nullptr ? oldTexture->Desc()->Usage : 0;
    DWORD newUsage = newTexture != nullptr ? newTexture->Desc()->Usage : 0;
    DWORD combinedUsage = oldUsage | newUsage;
    TextureChangePrivate(m_state.textures[StateSampler], pTexture);
    m_textureSlotTracking.textureDirty |= 1u << StateSampler;
    UpdateTextureBitmasks(StateSampler, combinedUsage);

    // If the texture format changes and the corresponding sampler uses
    // border colors, we may need to update the border color swizzle
    if (!oldTexture || !newTexture || oldTexture->Desc()->Format != newTexture->Desc()->Format) {
      if (SamplerUsesBorderColor(StateSampler))
        m_textureSlotTracking.samplerStateDirty |= 1u << StateSampler;
    }

    return D3D_OK;
  }


  HRESULT D3D9DeviceEx::SetStateTransform(uint32_t idx, const D3DMATRIX* pMatrix) {
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(ShouldRecord()))
      return m_recorder->SetStateTransform(idx, pMatrix);

    m_state.transforms[idx] = ConvertMatrix(pMatrix);

    m_dirty.set(D3D9DeviceDirtyFlag::FFVertexData);

    if (idx == GetTransformIndex(D3DTS_VIEW) || idx >= GetTransformIndex(D3DTS_WORLD))
      m_dirty.set(D3D9DeviceDirtyFlag::FFVertexBlend);

    return D3D_OK;
  }


  HRESULT D3D9DeviceEx::SetStateTextureStageState(
          DWORD                      Stage,
          D3D9TextureStageStateTypes Type,
          DWORD                      Value) {

    // Clamp values instead of checking and returning INVALID_CALL
    // Matches tests + Dawn of Magic 2 relies on it.
    Stage = std::min(Stage, DWORD(caps::TextureStageCount - 1));
    Type = std::min(Type, D3D9TextureStageStateTypes(DXVK_TSS_COUNT - 1));

    D3D9DeviceLock lock = LockDevice();

    if (unlikely(ShouldRecord()))
      return m_recorder->SetStateTextureStageState(Stage, Type, Value);

    if (likely(m_state.textureStages[Stage][Type] != Value)) {
      m_state.textureStages[Stage][Type] = Value;

      switch (Type) {
        case DXVK_TSS_COLOROP:
        case DXVK_TSS_COLORARG0:
        case DXVK_TSS_COLORARG1:
        case DXVK_TSS_COLORARG2:
        case DXVK_TSS_ALPHAOP:
        case DXVK_TSS_ALPHAARG0:
        case DXVK_TSS_ALPHAARG1:
        case DXVK_TSS_ALPHAARG2:
        case DXVK_TSS_RESULTARG:
          m_dirty.set(D3D9DeviceDirtyFlag::FFPixelShader);
          break;

        case DXVK_TSS_TEXCOORDINDEX:
          m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);
          break;

        case DXVK_TSS_TEXTURETRANSFORMFLAGS:
          m_textureSlotTracking.projected &= ~(1 << Stage);
          if (Value & D3DTTFF_PROJECTED)
            m_textureSlotTracking.projected |= 1 << Stage;

          m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);
          m_dirty.set(D3D9DeviceDirtyFlag::FFPixelShader);
          break;

        case DXVK_TSS_BUMPENVMAT00:
        case DXVK_TSS_BUMPENVMAT01:
        case DXVK_TSS_BUMPENVMAT10:
        case DXVK_TSS_BUMPENVMAT11:
        case DXVK_TSS_BUMPENVLSCALE:
        case DXVK_TSS_BUMPENVLOFFSET:
        case DXVK_TSS_CONSTANT:
          m_dirty.set(D3D9DeviceDirtyFlag::SharedPixelShaderData);
          break;

        default: break;
      }
    }

    return D3D_OK;
  }


  bool D3D9DeviceEx::IsExtended() {
    return m_parent->IsExtended();
  }


  bool D3D9DeviceEx::SupportsSWVP() {
    return m_dxvkDevice->features().core.features.vertexPipelineStoresAndAtomics && m_dxvkDevice->features().vk12.shaderInt8;
  }


  bool D3D9DeviceEx::SupportsVCacheQuery() const {
    return m_adapter->GetVendorId() == uint32_t(DxvkGpuVendor::Nvidia);
  }


  HWND D3D9DeviceEx::GetWindow() {
    return m_window;
  }


  DxvkDeviceFeatures D3D9DeviceEx::GetDeviceFeatures(const Rc<DxvkAdapter>& adapter) {
    DxvkDeviceFeatures supported = adapter->features();
    DxvkDeviceFeatures enabled = {};

    // Geometry shaders are used for some meta ops
    enabled.core.features.geometryShader = VK_TRUE;
    enabled.core.features.robustBufferAccess = VK_TRUE;

    enabled.vk12.samplerMirrorClampToEdge = VK_TRUE;

    enabled.vk13.shaderDemoteToHelperInvocation = VK_TRUE;

    enabled.extMemoryPriority.memoryPriority = supported.extMemoryPriority.memoryPriority;

    enabled.extVertexAttributeDivisor.vertexAttributeInstanceRateDivisor = supported.extVertexAttributeDivisor.vertexAttributeInstanceRateDivisor;
    enabled.extVertexAttributeDivisor.vertexAttributeInstanceRateZeroDivisor = supported.extVertexAttributeDivisor.vertexAttributeInstanceRateZeroDivisor;

    // ProcessVertices
    enabled.core.features.vertexPipelineStoresAndAtomics = supported.core.features.vertexPipelineStoresAndAtomics;
    enabled.vk12.shaderInt8 = supported.vk12.shaderInt8;

    // DXVK Meta
    enabled.core.features.imageCubeArray = VK_TRUE;

    // SM1 level hardware
    enabled.core.features.depthClamp = VK_TRUE;
    enabled.core.features.depthBiasClamp = VK_TRUE;
    enabled.core.features.fillModeNonSolid = VK_TRUE;
    enabled.core.features.pipelineStatisticsQuery = supported.core.features.pipelineStatisticsQuery;
    enabled.core.features.sampleRateShading = VK_TRUE;
    enabled.core.features.samplerAnisotropy = supported.core.features.samplerAnisotropy;
    enabled.core.features.shaderClipDistance = VK_TRUE;
    enabled.core.features.shaderCullDistance = VK_TRUE;

    // Ensure we support real BC formats and unofficial vendor ones.
    enabled.core.features.textureCompressionBC = VK_TRUE;

    // SM2 level hardware
    enabled.core.features.occlusionQueryPrecise = VK_TRUE;

    // SM3 level hardware
    enabled.core.features.multiViewport = VK_TRUE;
    enabled.core.features.independentBlend = VK_TRUE;

    // D3D10 level hardware supports this in D3D9 native.
    enabled.core.features.fullDrawIndexUint32 = VK_TRUE;

    // Enable depth bounds test if we support it.
    enabled.core.features.depthBounds = supported.core.features.depthBounds;

    // VK_EXT_border_color_swizzle - enable its features, if respective feature is supported
    enabled.extBorderColorSwizzle.borderColorSwizzle             = supported.extBorderColorSwizzle.borderColorSwizzle;
    enabled.extBorderColorSwizzle.borderColorSwizzleFromImage    = supported.extBorderColorSwizzle.borderColorSwizzleFromImage;

    // VK_EXT_custom_border_color - enable its features unconditionally, if customBorderColorWithoutFormat feature is supported
    if (supported.extCustomBorderColor.customBorderColorWithoutFormat) {
      enabled.extCustomBorderColor.customBorderColors             = VK_TRUE;
      enabled.extCustomBorderColor.customBorderColorWithoutFormat = VK_TRUE;
    }

    // VK_EXT_attachment_feedback_loop_layout - enable its feature unconditionally, if attachmentFeedbackLoopLayout feature is supported
    if (supported.extAttachmentFeedbackLoopLayout.attachmentFeedbackLoopLayout)
      enabled.extAttachmentFeedbackLoopLayout.attachmentFeedbackLoopLayout = VK_TRUE;

    // VK_EXT_dynamic_rendering_unused_attachments - enable its features, if respective feature is supported
    enabled.extDynamicRenderingUnusedAttachments.dynamicRenderingUnusedAttachments = supported.extDynamicRenderingUnusedAttachments.dynamicRenderingUnusedAttachments;

    enabled.extNonSeamlessCubeMap.nonSeamlessCubeMap = supported.extNonSeamlessCubeMap.nonSeamlessCubeMap;

    enabled.extDepthBiasControl.depthBiasControl = supported.extDepthBiasControl.depthBiasControl;
    enabled.extDepthBiasControl.depthBiasExact = supported.extDepthBiasControl.depthBiasExact;
    if (supported.extDepthBiasControl.floatRepresentation)
      enabled.extDepthBiasControl.floatRepresentation = VK_TRUE;
    else if (supported.extDepthBiasControl.leastRepresentableValueForceUnormRepresentation)
      enabled.extDepthBiasControl.leastRepresentableValueForceUnormRepresentation = VK_TRUE;

    return enabled;
  }


  void D3D9DeviceEx::DetermineConstantLayouts(bool canSWVP) {
    D3D9ConstantSets& vsConstSet    = m_consts[DxsoProgramType::VertexShader];
    vsConstSet.layout.floatCount    = canSWVP ? caps::MaxFloatConstantsSoftware : caps::MaxFloatConstantsVS;
    vsConstSet.layout.intCount      = canSWVP ? caps::MaxOtherConstantsSoftware : caps::MaxOtherConstants;
    vsConstSet.layout.boolCount     = canSWVP ? caps::MaxOtherConstantsSoftware : caps::MaxOtherConstants;
    vsConstSet.layout.bitmaskCount  = align(vsConstSet.layout.boolCount, 32) / 32;

    D3D9ConstantSets& psConstSet   = m_consts[DxsoProgramType::PixelShader];
    psConstSet.layout.floatCount   = caps::MaxSM3FloatConstantsPS;
    psConstSet.layout.intCount     = caps::MaxOtherConstants;
    psConstSet.layout.boolCount    = caps::MaxOtherConstants;
    psConstSet.layout.bitmaskCount = align(psConstSet.layout.boolCount, 32) / 32;
  }


  D3D9BufferSlice D3D9DeviceEx::AllocUPBuffer(VkDeviceSize size) {
    constexpr VkDeviceSize UPBufferSize = 1 << 20;

    if (unlikely(m_upBuffer == nullptr || size > UPBufferSize)) {
      VkMemoryPropertyFlags memoryFlags
        = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
        | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
        | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

      DxvkBufferCreateInfo info;
      info.size   = std::max(UPBufferSize, size);
      info.usage  = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                  | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
      info.access = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT
                  | VK_ACCESS_INDEX_READ_BIT;
      info.stages = VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
      info.debugName = "UP buffer";

      Rc<DxvkBuffer> buffer = m_dxvkDevice->createBuffer(info, memoryFlags);
      void* mapPtr = buffer->mapPtr(0);

      if (size <= UPBufferSize) {
        m_upBuffer = std::move(buffer);
        m_upBufferMapPtr = mapPtr;
      } else {
        // Temporary buffer
        D3D9BufferSlice result;
        result.slice = DxvkBufferSlice(std::move(buffer), 0, size);
        result.mapPtr = mapPtr;
        return result;
      }
    }

    VkDeviceSize alignedSize = align(size, CACHE_LINE_SIZE);

    if (unlikely(m_upBufferOffset + alignedSize > UPBufferSize)) {
      auto slice = m_upBuffer->allocateStorage();

      m_upBufferOffset = 0;
      m_upBufferMapPtr = slice->mapPtr();

      EmitCs([
        cBuffer = m_upBuffer,
        cSlice  = std::move(slice)
      ] (DxvkContext* ctx) mutable {
        ctx->invalidateBuffer(cBuffer, std::move(cSlice));
      });
    }

    D3D9BufferSlice result;
    result.slice = DxvkBufferSlice(m_upBuffer, m_upBufferOffset, size);
    result.mapPtr = reinterpret_cast<char*>(m_upBufferMapPtr) + m_upBufferOffset;

    m_upBufferOffset += alignedSize;
    return result;
  }


  D3D9BufferSlice D3D9DeviceEx::AllocStagingBuffer(VkDeviceSize size) {
    D3D9BufferSlice result;
    result.slice = m_stagingBuffer.alloc(size);
    result.mapPtr = result.slice.mapPtr(0);
    return result;
  }


  void D3D9DeviceEx::ThrottleAllocation() {
    // Threshold at which to submit eagerly. This is useful to ensure
    // that staging buffer memory gets recycled relatively soon.
    constexpr VkDeviceSize MaxMemoryPerSubmission = (env::is32BitHostPlatform() ? 10u : 30u) << 20u;

    // Treshold for staging memory in flight. Since the staging buffer granularity
    // is somewhat coars, it is possible for one additional allocation to be in use,
    // but otherwise this is a hard upper bound.
    constexpr VkDeviceSize MaxMemoryInFlight = MaxMemoryPerSubmission * 3u;

        DxvkStagingBufferStats stats = GetStagingMemoryStatistics();

    VkDeviceSize stagingBufferAllocated = stats.allocatedTotal;

    if (stagingBufferAllocated > m_stagingMemorySignaled + MaxMemoryPerSubmission) {
      // Perform submission. If the amount of staging memory allocated since the
      // last submission exceeds the hard limit, we need to submit to guarantee
      // forward progress. Ideally, this should not happen very often.
      GpuFlushType flushType = stagingBufferAllocated <= m_stagingMemorySignaled + MaxMemoryInFlight
        ? GpuFlushType::ImplicitSynchronization
        : GpuFlushType::ExplicitFlush;

      ConsiderFlush(flushType);
    }

    // Wait for staging memory to get recycled.
    if (stagingBufferAllocated > MaxMemoryInFlight)
      m_dxvkDevice->waitForFence(*m_stagingBufferFence, stagingBufferAllocated - MaxMemoryInFlight);
  }


  DxvkStagingBufferStats D3D9DeviceEx::GetStagingMemoryStatistics() const {
    DxvkStagingBufferStats stats = m_stagingBuffer.getStatistics();
    stats.allocatedTotal += m_discardMemoryCounter;
    stats.allocatedSinceLastReset += m_discardMemoryCounter - m_discardMemoryOnFlush;
    return stats;
  }


  D3D9_VK_FORMAT_MAPPING D3D9DeviceEx::LookupFormat(
    D3D9Format            Format) const {
    return m_adapter->GetFormatMapping(Format);
  }


  const DxvkFormatInfo* D3D9DeviceEx::UnsupportedFormatInfo(
    D3D9Format            Format) const {
    return m_adapter->GetUnsupportedFormatInfo(Format);
  }


  bool D3D9DeviceEx::WaitForResource(
    const DxvkPagedResource&                Resource,
          uint64_t                          SequenceNumber,
          DWORD                             MapFlags) {
    BMVR_PROF("dxvk wait WaitForResource");
    // Wait for the any pending D3D9 command to be executed
    // on the CS thread so that we can determine whether the
    // resource is currently in use or not.

    // Determine access type to wait for based on map mode
    DxvkAccess access = (MapFlags & D3DLOCK_READONLY)
      ? DxvkAccess::Write
      : DxvkAccess::Read;

    if (!Resource.isInUse(access))
      SynchronizeCsThread(SequenceNumber);

    if (Resource.isInUse(access)) {
      if (MapFlags & D3DLOCK_DONOTWAIT) {
        // We don't have to wait, but misbehaving games may
        // still try to spin on `Map` until the resource is
        // idle, so we should flush pending commands
        ConsiderFlush(GpuFlushType::ImplicitWeakHint);
        return false;
      }
      else {
        // Make sure pending commands using the resource get
        // executed on the the GPU if we have to wait for it
        Flush();
        SynchronizeCsThread(SequenceNumber);

        m_dxvkDevice->waitForResource(Resource, access);
      }
    }

    return true;
  }


  uint32_t D3D9DeviceEx::CalcImageLockOffset(
            uint32_t                SlicePitch,
            uint32_t                RowPitch,
      const DxvkFormatInfo*         FormatInfo,
      const D3DBOX*                 pBox) {
    if (pBox == nullptr)
      return 0;

    std::array<uint32_t, 3> offsets = { pBox->Front, pBox->Top, pBox->Left };

    uint32_t elementSize = 1;

    if (FormatInfo != nullptr) {
      elementSize = FormatInfo->elementSize;
      VkExtent3D blockSize = FormatInfo->blockSize;
      if (unlikely(FormatInfo->flags.test(DxvkFormatFlag::MultiPlane))) {
        elementSize = FormatInfo->planes[0].elementSize;
        blockSize = { FormatInfo->planes[0].blockSize.width, FormatInfo->planes[0].blockSize.height, 1u };
      }

      offsets[0] = offsets[0] / blockSize.depth;
      offsets[1] = offsets[1] / blockSize.height;
      offsets[2] = offsets[2] / blockSize.width;
    }

    return offsets[0] * SlicePitch +
           offsets[1] * RowPitch   +
           offsets[2] * elementSize;
  }


  HRESULT D3D9DeviceEx::LockImage(
            D3D9CommonTexture*      pResource,
            UINT                    Face,
            UINT                    MipLevel,
            D3DLOCKED_BOX*          pLockedBox,
      const D3DBOX*                 pBox,
            DWORD                   Flags) {
    BMVR_PROF("d3d9 LockImage");
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(BmvrCopyDebtTouches(pResource)))
      BmvrPayCopyDebt("lock");

    UINT Subresource = pResource->CalcSubresource(Face, MipLevel);

    // Don't allow multiple lockings.
    if (unlikely(pResource->GetLocked(Subresource)))
      return D3DERR_INVALIDCALL;

    auto& desc = *(pResource->Desc());

    if (unlikely((Flags & (D3DLOCK_DISCARD | D3DLOCK_READONLY)) == (D3DLOCK_DISCARD | D3DLOCK_READONLY)
               && desc.Pool == D3DPOOL_DEFAULT))
      return D3DERR_INVALIDCALL;

    // We only ever wait for textures that were used with GetRenderTargetData or GetFrontBufferData anyway.
    // Games like Beyond Good and Evil break if this doesn't succeed.
    Flags &= ~D3DLOCK_DONOTWAIT;

    if (unlikely((Flags & (D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE)) == (D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE)))
      Flags &= ~D3DLOCK_DISCARD;

    // Tests show that D3D9 drivers ignore DISCARD when the device is lost.
    if (unlikely(m_deviceLostState != D3D9DeviceLostState::Ok))
      Flags &= ~D3DLOCK_DISCARD;

    if (unlikely(!desc.IsLockable))
      return D3DERR_INVALIDCALL;

    if (unlikely(pBox != nullptr)) {
      D3DRESOURCETYPE type = pResource->GetType();
      D3D9_FORMAT_BLOCK_SIZE blockSize = GetFormatAlignedBlockSize(desc.Format);

      bool isBlockAlignedFormat = blockSize.Width > 0 && blockSize.Height > 0;
      bool isNotLeftAligned   = pBox->Left   && (pBox->Left   & (blockSize.Width  - 1));
      bool isNotTopAligned    = pBox->Top    && (pBox->Top    & (blockSize.Height - 1));
      bool isNotRightAligned  = pBox->Right  && (pBox->Right  & (blockSize.Width  - 1));
      bool isNotBottomAligned = pBox->Bottom && (pBox->Bottom & (blockSize.Height - 1));

      // LockImage calls on D3DPOOL_DEFAULT surfaces and volume textures with formats
      // which need to be block aligned, must be validated for mip level 0.
      if (MipLevel == 0 && isBlockAlignedFormat
        && (type == D3DRTYPE_VOLUMETEXTURE ||
            desc.Pool == D3DPOOL_DEFAULT)
        && (isNotLeftAligned  || isNotTopAligned ||
            isNotRightAligned || isNotBottomAligned))
        return D3DERR_INVALIDCALL;
    }

    auto& formatMapping = pResource->GetFormatMapping();
    const DxvkFormatInfo* formatInfo = formatMapping.IsValid()
      ? lookupFormatInfo(formatMapping.FormatColor) : UnsupportedFormatInfo(pResource->Desc()->Format);

    auto subresource = pResource->GetSubresourceFromIndex(
        formatInfo->aspectMask, Subresource);

    VkExtent3D levelExtent = pResource->GetExtentMip(MipLevel);
    VkExtent3D blockCount  = util::computeBlockCount(levelExtent, formatInfo->blockSize);

    bool fullResource = pBox == nullptr;
    if (unlikely(!fullResource)) {
      // Check whether the box passed as argument matches or exceeds the entire texture.
      VkOffset3D lockOffset;
      VkExtent3D lockExtent;

      ConvertBox(*pBox, lockOffset, lockExtent);

      fullResource = lockOffset == VkOffset3D{ 0, 0, 0 }
                  && lockExtent.width  >= levelExtent.width
                  && lockExtent.height >= levelExtent.height
                  && lockExtent.depth  >= levelExtent.depth;
    }

    // If we are not locking the entire image
    // a partial discard is meant to occur.
    // We can't really implement that, so just ignore discard
    // if we are not locking the full resource.

    // DISCARD is also ignored for MANAGED and SYSTEMEM.
    // DISCARD is not ignored for non-DYNAMIC unlike what the docs say.

    if (!fullResource || desc.Pool != D3DPOOL_DEFAULT)
      Flags &= ~D3DLOCK_DISCARD;

    if (desc.Usage & D3DUSAGE_WRITEONLY)
      Flags &= ~D3DLOCK_READONLY;

    // If we recently wrote to the texture on the gpu,
    // then we need to copy -> buffer
    // We are also always dirty if we are a render target,
    // a depth stencil, or auto generate mipmaps.
    bool renderable = desc.Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL);
    bool needsReadback = pResource->NeedsReadback(Subresource) || renderable;

    // Skip readback if we discard is specified. We can only do this for textures that have an associated Vulkan image.
    // Any other texture might write to the Vulkan staging buffer directly. (GetBackbufferData for example)
    needsReadback &= pResource->GetImage() != nullptr || !(Flags & D3DLOCK_DISCARD);
    pResource->SetNeedsReadback(Subresource, false);

    if (unlikely(pResource->GetMapMode() == D3D9_COMMON_TEXTURE_MAP_MODE_BACKED || needsReadback)) {
      // Create mapping buffer if it doesn't exist yet. (POOL_DEFAULT)
      pResource->CreateBuffer(!needsReadback, pResource->GetTotalSize());
    }

    // Don't use MapTexture here to keep the mapped list small while the resource is still locked.
    void* mapPtr = pResource->GetData(Subresource);

    if (unlikely(needsReadback)) {
      // The texture was written to on the GPU.
      // This can be either the image (for D3DPOOL_DEFAULT)
      // or the buffer directly (for D3DPOOL_SYSTEMMEM).

      DxvkBufferSlice mappedBufferSlice = pResource->GetBufferSlice(Subresource);
      const Rc<DxvkBuffer> mappedBuffer = pResource->GetBuffer();

      if (unlikely(pResource->GetFormatMapping().ConversionFormatInfo.FormatType != D3D9ConversionFormat_None)) {
        Logger::err(str::format("Reading back format", pResource->Desc()->Format, " is not supported. It is uploaded using the fomrat converter."));
      }

      if (pResource->GetImage() != nullptr) {
        Rc<DxvkImage> resourceImage = pResource->GetImage();

        Rc<DxvkImage> mappedImage;
        if (resourceImage->info().sampleCount != 1) {
            mappedImage = pResource->GetResolveImage();
        } else {
            mappedImage = std::move(resourceImage);
        }

        // When using any map mode which requires the image contents
        // to be preserved, and if the GPU has write access to the
        // image, copy the current image contents into the buffer.
        auto subresourceLayers = vk::makeSubresourceLayers(subresource);

        // We need to resolve this, some games
        // lock MSAA render targets even though
        // that's entirely illegal and they explicitly
        // tell us that they do NOT want to lock them...
        //
        // resourceImage is null because the image reference was moved to mappedImage
        // for images that need to be resolved.
        if (resourceImage != nullptr) {
          EmitCs([
            cMainImage    = resourceImage,
            cResolveImage = mappedImage,
            cSubresource  = subresourceLayers
          ] (DxvkContext* ctx) {
            VkFormat format = cMainImage->info().format;

            VkImageResolve region;
            region.srcSubresource = cSubresource;
            region.srcOffset      = VkOffset3D { 0, 0, 0 };
            region.dstSubresource = cSubresource;
            region.dstOffset      = VkOffset3D { 0, 0, 0 };
            region.extent         = cMainImage->mipLevelExtent(cSubresource.mipLevel);

            ctx->resolveImage(cResolveImage, cMainImage, region, format,
              getDefaultResolveMode(format), VK_RESOLVE_MODE_SAMPLE_ZERO_BIT);
          });
        }

        // if packedFormat is VK_FORMAT_UNDEFINED
        // DxvkContext::copyImageToBuffer will automatically take the format from the image
        VkFormat packedFormat = GetPackedDepthStencilFormat(desc.Format);

        EmitCs([
          cImageBufferSlice = std::move(mappedBufferSlice),
          cImage            = std::move(mappedImage),
          cSubresources     = subresourceLayers,
          cLevelExtent      = levelExtent,
          cPackedFormat     = packedFormat
        ] (DxvkContext* ctx) {
          ctx->copyImageToBuffer(cImageBufferSlice.buffer(),
            cImageBufferSlice.offset(), 4, 0, cPackedFormat,
            cImage, cSubresources, VkOffset3D { 0, 0, 0 },
            cLevelExtent);
        });
        TrackTextureMappingBufferSequenceNumber(pResource, Subresource);
      }

      // Wait until the buffer is idle which may include the copy (and resolve) we just issued.
      if (!WaitForResource(*mappedBuffer, pResource->GetMappingBufferSequenceNumber(Subresource), Flags))
        return D3DERR_WASSTILLDRAWING;
    }

    const bool atiHack = desc.Format == D3D9Format::ATI1 || desc.Format == D3D9Format::ATI2;
    // Set up map pointer.
    if (atiHack) {
      // The API didn't treat this as a block compressed format here.
      // So we need to lie here. The game is expected to use this info and do a workaround.
      // It's stupid. I know.
      pLockedBox->RowPitch   = align(std::max(desc.Width >> MipLevel, 1u), 4);
      pLockedBox->SlicePitch = pLockedBox->RowPitch * std::max(desc.Height >> MipLevel, 1u);
    }
    else if (likely(!formatInfo->flags.test(DxvkFormatFlag::MultiPlane))) {
      pLockedBox->RowPitch   = align(formatInfo->elementSize * blockCount.width, 4);
      pLockedBox->SlicePitch = pLockedBox->RowPitch * blockCount.height;
    } else {
      auto plane = &formatInfo->planes[0];
      uint32_t planeElementSize = plane->elementSize;
      VkExtent3D planeBlockSize = { plane->blockSize.width, plane->blockSize.height, 1u };
      VkExtent3D blockCount  = util::computeBlockCount(levelExtent, planeBlockSize);
      pLockedBox->RowPitch   = align(planeElementSize * blockCount.width, 4);
      pLockedBox->SlicePitch = pLockedBox->RowPitch * blockCount.height;
    }

    pResource->SetLocked(Subresource, true);

    // Make sure the amount of mapped texture memory stays below the threshold.
    UnmapTextures();

    const bool readOnly = Flags & D3DLOCK_READONLY;
    const bool noDirtyUpdate = Flags & D3DLOCK_NO_DIRTY_UPDATE;
    if ((desc.Pool == D3DPOOL_DEFAULT || !noDirtyUpdate) && !readOnly) {
      if (pBox && MipLevel != 0) {
        D3DBOX scaledBox = *pBox;
        scaledBox.Left   <<= MipLevel;
        scaledBox.Right    = std::min(scaledBox.Right << MipLevel, pResource->Desc()->Width);
        scaledBox.Top    <<= MipLevel;
        scaledBox.Bottom   = std::min(scaledBox.Bottom << MipLevel, pResource->Desc()->Height);
        scaledBox.Back   <<= MipLevel;
        scaledBox.Front    = std::min(scaledBox.Front << MipLevel, pResource->Desc()->Depth);
        pResource->AddDirtyBox(&scaledBox, Face);
      } else {
        pResource->AddDirtyBox(pBox, Face);
      }
    }

    if (IsPoolManaged(desc.Pool) && !readOnly) {
      // Managed textures are uploaded at draw time.
      pResource->SetNeedsUpload(Subresource, true);

      for (uint32_t i : bit::BitMask(m_textureSlotTracking.bound)) {
        // Guaranteed to not be nullptr...
        auto texInfo = GetCommonTexture(m_state.textures[i]);

        if (texInfo == pResource) {
          m_textureSlotTracking.needsUpload |= 1 << i;
        }
      }
    }

    const uint32_t offset = CalcImageLockOffset(
      pLockedBox->SlicePitch,
      pLockedBox->RowPitch,
      (!atiHack) ? formatInfo : nullptr,
      pBox);

    uint8_t* data = reinterpret_cast<uint8_t*>(mapPtr);
    data += offset;
    pLockedBox->pBits = data;
    return D3D_OK;
  }


  HRESULT D3D9DeviceEx::UnlockImage(
        D3D9CommonTexture*      pResource,
        UINT                    Face,
        UINT                    MipLevel) {
    D3D9DeviceLock lock = LockDevice();

    UINT Subresource = pResource->CalcSubresource(Face, MipLevel);

    // Don't allow multiple unlockings, except for D3DRTYPE_TEXTURE
    if (unlikely(!pResource->GetLocked(Subresource))) {
      if (pResource->GetType() == D3DRTYPE_TEXTURE)
        return D3D_OK;
      else
        return D3DERR_INVALIDCALL;
    }

    MapTexture(pResource, Subresource); // Add it to the list of mapped resources
    pResource->SetLocked(Subresource, false);

    // Flush image contents from staging if we aren't read only
    // and we aren't deferring for managed.
    const D3DBOX& box = pResource->GetDirtyBox(Face);
    bool shouldFlush  = pResource->GetMapMode() == D3D9_COMMON_TEXTURE_MAP_MODE_BACKED;
         shouldFlush &= box.Left < box.Right && box.Top < box.Bottom && box.Front < box.Back;
         shouldFlush &= !pResource->IsManaged();

    if (shouldFlush) {
        this->FlushImage(pResource, Subresource);
        if (!pResource->IsAnySubresourceLocked())
          pResource->ClearDirtyBoxes();
    }

    // Toss our staging buffer if we're not dynamic
    // and we aren't managed (for sysmem copy.)
    bool shouldToss  = pResource->GetMapMode() == D3D9_COMMON_TEXTURE_MAP_MODE_BACKED;
         shouldToss &= !pResource->IsDynamic();
         shouldToss &= !pResource->IsManaged();
         shouldToss &= !pResource->IsAnySubresourceLocked();

    // The texture converter cannot handle converting back. So just keep textures in memory as a workaround.
    shouldToss &= pResource->GetFormatMapping().ConversionFormatInfo.FormatType == D3D9ConversionFormat_None;

    if (shouldToss)
      pResource->DestroyBuffer();

    UnmapTextures();
    return D3D_OK;
  }


  HRESULT D3D9DeviceEx::FlushImage(
        D3D9CommonTexture*      pResource,
        UINT                    Subresource) {

    const Rc<DxvkImage> image = pResource->GetImage();
    auto formatInfo  = lookupFormatInfo(image->info().format);
    auto subresource = pResource->GetSubresourceFromIndex(
      formatInfo->aspectMask, Subresource);

    const D3DBOX& box = pResource->GetDirtyBox(subresource.arrayLayer);

    // The dirty box is only tracked for mip 0. Scale it for the mip level we're gonna upload.
    VkExtent3D mip0Extent = { box.Right - box.Left, box.Bottom - box.Top, box.Back - box.Front };
    VkExtent3D extent = util::computeMipLevelExtent(mip0Extent, subresource.mipLevel);
    VkOffset3D mip0Offset = { int32_t(box.Left), int32_t(box.Top), int32_t(box.Front) };
    VkOffset3D offset = util::computeMipLevelOffset(mip0Offset, subresource.mipLevel);

    UpdateTextureFromBuffer(pResource, pResource, Subresource, Subresource, offset, extent, offset);

    if (pResource->IsAutomaticMip())
      MarkTextureMipsDirty(pResource);

    return D3D_OK;
  }

  void D3D9DeviceEx::UpdateTextureFromBuffer(
    D3D9CommonTexture* pDestTexture,
    D3D9CommonTexture* pSrcTexture,
    UINT DestSubresource,
    UINT SrcSubresource,
    VkOffset3D SrcOffset,
    VkExtent3D SrcExtent,
    VkOffset3D DestOffset) {
    // Wait until the amount of used staging memory is under a certain threshold to avoid using
    // too much memory and even more so to avoid using too much address space.
    ThrottleAllocation();

    const Rc<DxvkImage> image = pDestTexture->GetImage();

    // Now that data has been written into the buffer,
    // we need to copy its contents into the image

    auto formatInfo = lookupFormatInfo(pDestTexture->GetFormatMapping().FormatColor);
    auto srcSubresource = pSrcTexture->GetSubresourceFromIndex(
      formatInfo->aspectMask, SrcSubresource);

    auto dstSubresource = pDestTexture->GetSubresourceFromIndex(
      formatInfo->aspectMask, DestSubresource);
    VkImageSubresourceLayers dstLayers = { dstSubresource.aspectMask, dstSubresource.mipLevel, dstSubresource.arrayLayer, 1 };

    VkExtent3D dstTexLevelExtent = image->mipLevelExtent(dstSubresource.mipLevel);
    VkExtent3D srcTexLevelExtent = util::computeMipLevelExtent(pSrcTexture->GetExtent(), srcSubresource.mipLevel);

    auto convertFormat = pDestTexture->GetFormatMapping().ConversionFormatInfo;

    if (unlikely(pSrcTexture->NeedsReadback(SrcSubresource))) {
      // The src texutre has to be in POOL_SYSTEMEM, so it cannot use AUTOMIPGEN.
      // That means that NeedsReadback is only true if the texture has been used with GetRTData or GetFrontbufferData before.
      // Those functions create a buffer, so the buffer always exists here.
      const Rc<DxvkBuffer>& buffer = pSrcTexture->GetBuffer();
      WaitForResource(*buffer, pSrcTexture->GetMappingBufferSequenceNumber(SrcSubresource), 0);
      pSrcTexture->SetNeedsReadback(SrcSubresource, false);
    }

    if (likely(convertFormat.FormatType == D3D9ConversionFormat_None)) {
      // The texture does not use a format that needs to be converted in a compute shader.
      // So we just need to make sure the passed size and offset are not out of range and properly aligned,
      // copy the data to a staging buffer and then copy that on the GPU to the actual image.
      VkOffset3D alignedDestOffset = {
        int32_t(alignDown(DestOffset.x, formatInfo->blockSize.width)),
        int32_t(alignDown(DestOffset.y, formatInfo->blockSize.height)),
        int32_t(alignDown(DestOffset.z, formatInfo->blockSize.depth))
      };
      VkOffset3D alignedSrcOffset = {
        int32_t(alignDown(SrcOffset.x, formatInfo->blockSize.width)),
        int32_t(alignDown(SrcOffset.y, formatInfo->blockSize.height)),
        int32_t(alignDown(SrcOffset.z, formatInfo->blockSize.depth))
      };
      SrcExtent.width += SrcOffset.x - alignedSrcOffset.x;
      SrcExtent.height += SrcOffset.y - alignedSrcOffset.y;
      SrcExtent.depth += SrcOffset.z - alignedSrcOffset.z;
      VkExtent3D extentBlockCount = util::computeBlockCount(SrcExtent, formatInfo->blockSize);
      VkExtent3D alignedExtent = util::computeBlockExtent(extentBlockCount, formatInfo->blockSize);

      alignedExtent = util::snapExtent3D(alignedDestOffset, alignedExtent, dstTexLevelExtent);
      alignedExtent = util::snapExtent3D(alignedSrcOffset, alignedExtent, srcTexLevelExtent);

      VkOffset3D srcOffsetBlockCount = util::computeBlockOffset(alignedSrcOffset, formatInfo->blockSize);
      VkExtent3D srcTexLevelExtentBlockCount = util::computeBlockCount(srcTexLevelExtent, formatInfo->blockSize);
      VkDeviceSize pitch = align(srcTexLevelExtentBlockCount.width * formatInfo->elementSize, 4);
      VkDeviceSize copySrcOffset = srcOffsetBlockCount.z * srcTexLevelExtentBlockCount.height * pitch
          + srcOffsetBlockCount.y * pitch
          + srcOffsetBlockCount.x * formatInfo->elementSize;

      // Get the mapping pointer from MapTexture to map the texture and keep track of that
      // in case it is unmappable.
      const void* mapPtr = MapTexture(pSrcTexture, SrcSubresource);
      VkDeviceSize dirtySize = extentBlockCount.width * extentBlockCount.height * extentBlockCount.depth * formatInfo->elementSize;
      D3D9BufferSlice slice = AllocStagingBuffer(dirtySize);
      const void* srcData = reinterpret_cast<const uint8_t*>(mapPtr) + copySrcOffset;
      util::packImageData(
        slice.mapPtr, srcData, extentBlockCount, formatInfo->elementSize,
        pitch, pitch * srcTexLevelExtentBlockCount.height);

      VkFormat packedDSFormat = GetPackedDepthStencilFormat(pDestTexture->Desc()->Format);

      EmitCs([
        cSrcSlice       = slice.slice,
        cDstImage       = image,
        cDstLayers      = dstLayers,
        cDstLevelExtent = alignedExtent,
        cOffset         = alignedDestOffset,
        cPackedDSFormat = packedDSFormat
      ] (DxvkContext* ctx) {
        ctx->copyBufferToImage(
          cDstImage,  cDstLayers,
          cOffset, cDstLevelExtent,
          cSrcSlice.buffer(), cSrcSlice.offset(),
          0, 0, cPackedDSFormat);
      });

      TrackTextureMappingBufferSequenceNumber(pSrcTexture, SrcSubresource);
    }
    else {
      // The texture uses a format which gets converted by a compute shader.
      const void* mapPtr = MapTexture(pSrcTexture, SrcSubresource);

      // The compute shader does not support only converting a subrect of the texture
      if (unlikely(SrcOffset.x != 0 || SrcOffset.y != 0 || SrcOffset.z != 0
        || DestOffset.x != 0 || DestOffset.y != 0 || DestOffset.z != 0
        || SrcExtent != srcTexLevelExtent)) {
        Logger::warn("Offset and rect not supported with the texture converter.");
      }

      if (unlikely(srcTexLevelExtent != dstTexLevelExtent)) {
        Logger::err("Different extents are not supported with the texture converter.");
        return;
      }

      uint32_t formatElementSize = formatInfo->elementSize;
      VkExtent3D srcBlockSize = formatInfo->blockSize;
      if (formatInfo->flags.test(DxvkFormatFlag::MultiPlane)) {
        formatElementSize = formatInfo->planes[0].elementSize;
        srcBlockSize = { formatInfo->planes[0].blockSize.width, formatInfo->planes[0].blockSize.height, 1u };
      }
      VkExtent3D srcBlockCount = util::computeBlockCount(srcTexLevelExtent, srcBlockSize);
      srcBlockCount.height *= std::min(pSrcTexture->GetPlaneCount(), 2u);

      // the converter can not handle the 4 aligned pitch so we always repack into a staging buffer
      D3D9BufferSlice slice = AllocStagingBuffer(pSrcTexture->GetMipSize(SrcSubresource));
      VkDeviceSize pitch = align(srcBlockCount.width * formatElementSize, 4);

      const DxvkFormatInfo* convertedFormatInfo = lookupFormatInfo(convertFormat.FormatColor);
      VkImageSubresourceLayers convertedDstLayers = { convertedFormatInfo->aspectMask, dstSubresource.mipLevel, dstSubresource.arrayLayer, 1 };

      util::packImageData(
        slice.mapPtr, mapPtr, srcBlockCount, formatElementSize,
        pitch, std::min(pSrcTexture->GetPlaneCount(), 2u) * pitch * srcBlockCount.height);

      EmitCs([this,
        cConvertFormat    = convertFormat,
        cDstImage         = std::move(image),
        cDstLayers        = convertedDstLayers,
        cSrcSlice         = std::move(slice.slice)
      ] (DxvkContext* ctx) {
        auto contextObjects = ctx->beginExternalRendering();

        m_converter->ConvertFormat(contextObjects,
          cConvertFormat, cDstImage, cDstLayers, cSrcSlice);
      });
    }
    UnmapTextures();
    ConsiderFlush(GpuFlushType::ImplicitWeakHint);
  }

  void D3D9DeviceEx::EmitGenerateMips(
    D3D9CommonTexture* pResource) {
    if (pResource->IsManaged())
      UploadManagedTexture(pResource);

    EmitCs([
      cImageView = pResource->GetSampleView(false),
      cFilter    = pResource->GetMipFilter()
    ] (DxvkContext* ctx) {
      ctx->generateMipmaps(cImageView, DecodeFilter(cFilter));
    });
  }


  HRESULT D3D9DeviceEx::LockBuffer(
          D3D9CommonBuffer*       pResource,
          UINT                    OffsetToLock,
          UINT                    SizeToLock,
          void**                  ppbData,
          DWORD                   Flags) {
    BMVR_PROF("d3d9 LockBuffer");
    D3D9DeviceLock lock = LockDevice();

    if (unlikely(ppbData == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(pResource->BmvrStagingDropped()))
      BmvrRestoreBufferStaging(pResource);

    if (unlikely(!m_d3d9Options.allowDiscard))
      Flags &= ~D3DLOCK_DISCARD;

    auto& desc = *pResource->Desc();

    // Ignore DISCARD if NOOVERWRITE or READONLY is set
    if (unlikely((Flags & (D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE | D3DLOCK_READONLY)) != D3DLOCK_DISCARD))
      Flags &= ~D3DLOCK_DISCARD;

    // Ignore DISCARD and NOOVERWRITE if the buffer is not DEFAULT pool (tests + Halo 2)
    // The docs say DISCARD and NOOVERWRITE are ignored if the buffer is not DYNAMIC
    // but tests say otherwise!
    if (desc.Pool != D3DPOOL_DEFAULT || CanOnlySWVP())
      Flags &= ~(D3DLOCK_DISCARD | D3DLOCK_NOOVERWRITE);

    // Ignore DONOTWAIT if we are DYNAMIC
    // Yes... D3D9 is a good API.
    if (desc.Usage & D3DUSAGE_DYNAMIC)
      Flags &= ~D3DLOCK_DONOTWAIT;

    // Tests show that D3D9 drivers ignore DISCARD when the device is lost.
    if (unlikely(m_deviceLostState != D3D9DeviceLostState::Ok))
      Flags &= ~D3DLOCK_DISCARD;

    // In SWVP mode, we always use the per-draw upload path.
    // So the buffer will never be in use on the device.
    // FVF Buffers are the exception. Those can be used as a destination for ProcessVertices.
    if (unlikely(CanOnlySWVP() && !pResource->NeedsReadback()))
      Flags |= D3DLOCK_NOOVERWRITE;

    // READONLY is ignored for non-managed pools
    if ((Flags & D3DLOCK_READONLY) && !IsPoolManaged(desc.Pool))
      Flags &= ~D3DLOCK_READONLY;

    // We only bounds check for MANAGED.
    // (TODO: Apparently this is meant to happen for DYNAMIC too but I am not sure
    //  how that works given it is meant to be a DIRECT access..?)
    const bool respectUserBounds = !(Flags & D3DLOCK_DISCARD) &&
                                    SizeToLock != 0 &&
                                    !m_d3d9Options.ignoreDefaultBufferLockRange;

    // If we don't respect the bounds, encompass it all in our tests/checks
    // These values may be out of range and don't get clamped.
    uint32_t offset = respectUserBounds ? OffsetToLock : 0;
    uint32_t size   = respectUserBounds ? std::min(SizeToLock, desc.Size - offset) : desc.Size;
    D3D9Range lockRange = D3D9Range(offset, offset + size);

    bool updateDirtyRange = (desc.Pool == D3DPOOL_DEFAULT || !(Flags & D3DLOCK_NO_DIRTY_UPDATE)) && !(Flags & D3DLOCK_READONLY);
    if (updateDirtyRange) {
      pResource->DirtyRange().Conjoin(lockRange);

      for (uint32_t i : bit::BitMask(static_cast<uint32_t>(m_vbSlotTracking.bound))) {
        auto commonBuffer = GetCommonBuffer(m_state.vertexBuffers[i].vertexBuffer);
        if (commonBuffer == pResource) {
          m_vbSlotTracking.needsUpload |= 1 << i;
        }
      }
    }

    const bool directMapping = pResource->GetMapMode() == D3D9_COMMON_BUFFER_MAP_MODE_DIRECT;
    const bool needsReadback = pResource->NeedsReadback();

    uint8_t* data = nullptr;

    if ((Flags & D3DLOCK_DISCARD) && (directMapping || needsReadback)) {
      // If we're not directly mapped and don't need readback,
      // the buffer is not currently getting used anyway
      // so there's no reason to waste memory by discarding.

      m_discardMemoryCounter += desc.Size;
      ThrottleAllocation();

      // Allocate a new backing slice for the buffer and set
      // it as the 'new' mapped slice. This assumes that the
      // only way to invalidate a buffer is by mapping it.
      Rc<DxvkBuffer> mappingBuffer = pResource->GetBuffer<D3D9_COMMON_BUFFER_TYPE_MAPPING>();
      auto bufferSlice = pResource->DiscardMapSlice();
      data = reinterpret_cast<uint8_t*>(bufferSlice->mapPtr());

      EmitCs([
        cBuffer      = std::move(mappingBuffer),
        cBufferSlice = std::move(bufferSlice)
      ] (DxvkContext* ctx) mutable {
        ctx->invalidateBuffer(cBuffer, std::move(cBufferSlice));
      });

      pResource->SetNeedsReadback(false);
    }
    else {
      // The application either didn't specify DISCARD or the buffer is guaranteed to be idle anyway.

      // Use map pointer from previous map operation. This
      // way we don't have to synchronize with the CS thread
      // if the map mode is D3DLOCK_NOOVERWRITE.
      data = reinterpret_cast<uint8_t*>(pResource->GetMappedSlice()->mapPtr());

      const bool readOnly = Flags & D3DLOCK_READONLY;
      // NOOVERWRITE promises that they will not write in a currently used area.
      const bool noOverwrite = Flags & D3DLOCK_NOOVERWRITE;
      const bool directMapping = pResource->GetMapMode() == D3D9_COMMON_BUFFER_MAP_MODE_DIRECT;

      // If we're not directly mapped, we can rely on needsReadback to tell us if a sync is required.
      const bool skipWait = (!needsReadback && (readOnly || !directMapping)) || noOverwrite;

      if (!skipWait) {
        const Rc<DxvkBuffer> mappingBuffer = pResource->GetBuffer<D3D9_COMMON_BUFFER_TYPE_MAPPING>();
        if (!WaitForResource(*mappingBuffer, pResource->GetMappingBufferSequenceNumber(), Flags))
          return D3DERR_WASSTILLDRAWING;

        pResource->SetNeedsReadback(false);
      }
    }

    // The offset/size is not clamped to or affected by the desc size.
    data += OffsetToLock;
    *ppbData = reinterpret_cast<void*>(data);

    DWORD oldFlags = pResource->GetMapFlags();

    // We need to remove the READONLY flags from the map flags
    // if there was ever a non-readonly upload.
    if (!(Flags & D3DLOCK_READONLY))
      oldFlags &= ~D3DLOCK_READONLY;

    pResource->SetMapFlags(Flags | oldFlags);
    pResource->IncrementLockCount();

    // We just mapped a buffer which may have come with an address space cost.
    // Unmap textures if the amount of mapped texture memory is exceeding the threshold.
    UnmapTextures();

    return D3D_OK;
  }


  HRESULT D3D9DeviceEx::FlushBuffer(
        D3D9CommonBuffer*       pResource) {
    // Wait until the amount of used staging memory is under a certain threshold to avoid using
    // too much memory and even more so to avoid using too much address space.
    ThrottleAllocation();

    auto dstBuffer = pResource->GetBufferSlice<D3D9_COMMON_BUFFER_TYPE_REAL>();
    auto srcSlice = pResource->GetMappedSlice();

    D3D9Range& range = pResource->DirtyRange();

    D3D9BufferSlice slice = AllocStagingBuffer(range.max - range.min);
    void* srcData = reinterpret_cast<uint8_t*>(srcSlice->mapPtr()) + range.min;
    memcpy(slice.mapPtr, srcData, range.max - range.min);

    EmitCs([
      cDstSlice  = dstBuffer,
      cSrcSlice  = slice.slice,
      cDstOffset = range.min,
      cLength    = range.max - range.min
    ] (DxvkContext* ctx) {
      ctx->copyBuffer(
        cDstSlice.buffer(),
        cDstSlice.offset() + cDstOffset,
        cSrcSlice.buffer(),
        cSrcSlice.offset(),
        cLength);
    });

    pResource->DirtyRange().Clear();
    TrackBufferSequenceNumber(pResource);

    // BMVR: static buffers keep no mapped copy after their first upload
    // (32-bit address space; restored on a later Lock, see D3D9CommonBuffer).
    if (pResource->BmvrCanDropStaging())
      pResource->BmvrDropStaging();

    UnmapTextures();
    ConsiderFlush(GpuFlushType::ImplicitWeakHint);
    return D3D_OK;
  }


  void D3D9DeviceEx::BmvrRestoreBufferStaging(
        D3D9CommonBuffer*       pResource) {
    // Rare path (a static buffer locked again after its first upload):
    // recreate the mapped copy, fill it from the real buffer (after every
    // queued upload, CS order) and wait for that copy once.
    pResource->BmvrRecreateStaging();

    EmitCs([
      cDst  = pResource->GetBuffer<D3D9_COMMON_BUFFER_TYPE_STAGING>(),
      cSrc  = pResource->GetBuffer<D3D9_COMMON_BUFFER_TYPE_REAL>(),
      cSize = VkDeviceSize(pResource->Desc()->Size)
    ] (DxvkContext* ctx) {
      ctx->copyBuffer(cDst, 0, cSrc, 0, cSize);
    });
    TrackBufferSequenceNumber(pResource);

    WaitForResource(*pResource->GetBuffer<D3D9_COMMON_BUFFER_TYPE_STAGING>(),
      pResource->GetMappingBufferSequenceNumber(), D3DLOCK_READONLY);
  }


  HRESULT D3D9DeviceEx::UnlockBuffer(
        D3D9CommonBuffer*       pResource) {
    D3D9DeviceLock lock = LockDevice();

    if (pResource->DecrementLockCount() != 0)
      return D3D_OK;

    // Nothing else to do for directly mapped buffers. Those were already written.
    if (pResource->GetMapMode() != D3D9_COMMON_BUFFER_MAP_MODE_BUFFER)
      return D3D_OK;

    // There is no part of the buffer that hasn't been uploaded yet.
    // This shouldn't happen.
    if (pResource->DirtyRange().IsDegenerate())
      return D3D_OK;

    pResource->SetMapFlags(0);

    // Only D3DPOOL_DEFAULT buffers get uploaded in UnlockBuffer.
    // D3DPOOL_SYSTEMMEM and D3DPOOL_MANAGED get uploaded at draw time.
    if (pResource->Desc()->Pool != D3DPOOL_DEFAULT || m_d3d9Options.forceDrawTimeBufferUpload)
      return D3D_OK;

    FlushBuffer(pResource);

    return D3D_OK;
  }



  void D3D9DeviceEx::UploadPerDrawData(
          UINT&                   FirstVertexIndex,
          UINT                    NumVertices,
          UINT&                   FirstIndex,
          UINT                    NumIndices,
          INT&                    BaseVertexIndex,
          bool*                   pDynamicVBOs,
          bool*                   pDynamicIBO
  ) {
    const uint32_t usedBuffersMask = (m_state.vertexDecl != nullptr ? m_state.vertexDecl->GetStreamMask() : ~0u) & static_cast<uint32_t>(m_vbSlotTracking.bound);
    bool dynamicSysmemVBOs = usedBuffersMask == m_vbSlotTracking.uploadPerDraw;

    D3D9CommonBuffer* ibo = GetCommonBuffer(m_state.indices);
    bool dynamicSysmemIBO = NumIndices != 0 && ibo != nullptr && (ibo->DoPerDrawUpload() || CanOnlySWVP());

    *pDynamicVBOs = dynamicSysmemVBOs;

    if (unlikely(pDynamicIBO))
      *pDynamicIBO = dynamicSysmemIBO;

    if (likely(!dynamicSysmemVBOs && !dynamicSysmemIBO))
      return;

    uint32_t vertexBuffersToUpload;
    if (likely(dynamicSysmemVBOs))
      vertexBuffersToUpload = m_vbSlotTracking.uploadPerDraw & usedBuffersMask;
    else
      vertexBuffersToUpload = 0;

    // The UP buffer allocator will invalidate,
    // so we can only use 1 UP buffer slice per draw.
    // First we calculate the size of that UP buffer slice
    // and store all sizes and offsets into it.

    struct VBOCopy {
      uint32_t srcOffset;
      uint32_t dstOffset;
      uint32_t copyBufferLength;
      uint32_t copyElementCount;
      uint32_t copyElementSize;
      uint32_t copyElementStride;
    };
    uint32_t totalUpBufferSize = 0;
    std::array<VBOCopy, caps::MaxStreams> vboCopies = {};

    for (uint32_t i : bit::BitMask(vertexBuffersToUpload)) {
      auto* vbo = GetCommonBuffer(m_state.vertexBuffers[i].vertexBuffer);
      if (likely(vbo == nullptr)) {
        continue;
      }

      if (unlikely(vbo->NeedsReadback())) {
        // There's only one way the GPU might write new data to a vertex buffer:
        // - Write to the primary buffer using ProcessVertices which gets copied over to the staging buffer at the end.
        //   So it could end up writing to the buffer on the GPU while the same buffer gets read here on the CPU.
        //   That is why we need to ensure the staging buffer is idle here.
        WaitForResource(*vbo->GetBuffer<D3D9_COMMON_BUFFER_TYPE_STAGING>(), vbo->GetMappingBufferSequenceNumber(), D3DLOCK_READONLY);
      }

      const uint32_t vertexSize = m_state.vertexDecl->GetSize(i);
      const uint32_t vertexStride = m_state.vertexBuffers[i].stride;
      const uint32_t srcStride = vertexStride;
      const uint32_t dstStride = std::min(vertexStride, vertexSize);

      uint32_t elementCount = NumVertices;
      if (m_state.streamFreq[i] & D3DSTREAMSOURCE_INSTANCEDATA) {
        elementCount = GetInstanceCount();
      }
      const uint32_t vboOffset = m_state.vertexBuffers[i].offset;
      const uint32_t vertexOffset = (FirstVertexIndex + BaseVertexIndex) * srcStride;
      const uint32_t vertexBufferSize = vbo->Desc()->Size;
      const uint32_t srcOffset = vboOffset + vertexOffset;

      if (unlikely(srcOffset > vertexBufferSize)) {
        // All vertices are out of bounds
        vboCopies[i].copyBufferLength = 0;
      } else if (unlikely(srcOffset + elementCount * srcStride > vertexBufferSize)) {
        // Some vertices are (partially) out of bounds
        uint32_t boundVertexBufferRange = vertexBufferSize - vboOffset;
        elementCount = boundVertexBufferRange / srcStride;
        // Copy all complete vertices
        vboCopies[i].copyBufferLength = elementCount * dstStride;
        // Copy the remaining partial vertex
        vboCopies[i].copyBufferLength += std::min(dstStride, boundVertexBufferRange % srcStride);
      } else {
        // No vertices are out of bounds
        vboCopies[i].copyBufferLength = elementCount * dstStride;
      }

      vboCopies[i].copyElementCount = elementCount;
      vboCopies[i].copyElementStride = srcStride;
      vboCopies[i].copyElementSize = dstStride;
      vboCopies[i].srcOffset = srcOffset;
      vboCopies[i].dstOffset = totalUpBufferSize;
      totalUpBufferSize += vboCopies[i].copyBufferLength;
    }

    uint32_t iboUPBufferSize = 0;
    uint32_t iboUPBufferOffset = 0;
    if (dynamicSysmemIBO) {
      auto* ibo = GetCommonBuffer(m_state.indices);
      if (likely(ibo != nullptr)) {
        uint32_t indexStride = ibo->Desc()->Format == D3D9Format::INDEX16 ? 2 : 4;
        uint32_t offset = indexStride * FirstIndex;
        uint32_t indexBufferSize = ibo->Desc()->Size;
        if (offset < indexBufferSize) {
          iboUPBufferSize = std::min(NumIndices * indexStride, indexBufferSize - offset);
          iboUPBufferOffset = totalUpBufferSize;
          totalUpBufferSize += iboUPBufferSize;
        }
      }
    }

    if (unlikely(totalUpBufferSize == 0)) {
      *pDynamicVBOs = false;
      if (pDynamicIBO)
        *pDynamicIBO = false;

      return;
    }

    auto upSlice = AllocUPBuffer(totalUpBufferSize);

    // Now copy the actual data and bind it.
    if (dynamicSysmemVBOs) {
      for (uint32_t i : bit::BitMask(vertexBuffersToUpload)) {
        const VBOCopy& copy = vboCopies[i];

        if (likely(copy.copyBufferLength != 0)) {
          const auto* vbo = GetCommonBuffer(m_state.vertexBuffers[i].vertexBuffer);
          uint8_t* data = reinterpret_cast<uint8_t*>(upSlice.mapPtr) + copy.dstOffset;
          const uint8_t* src = reinterpret_cast<uint8_t*>(vbo->GetMappedSlice()->mapPtr()) + copy.srcOffset;

          if (likely(copy.copyElementStride == copy.copyElementSize)) {
            std::memcpy(data, src, copy.copyBufferLength);
          } else {
            for (uint32_t j = 0; j < copy.copyElementCount; j++) {
              std::memcpy(data + j * copy.copyElementSize, src + j * copy.copyElementStride, copy.copyElementSize);
            }
            if (unlikely(copy.copyBufferLength > copy.copyElementCount * copy.copyElementSize)) {
              // Partial vertex at the end
              std::memcpy(
                data + copy.copyElementCount * copy.copyElementSize,
                src + copy.copyElementCount * copy.copyElementStride,
                copy.copyBufferLength - copy.copyElementCount * copy.copyElementSize);
            }
          }
        }

        auto vboSlice = upSlice.slice.subSlice(copy.dstOffset, copy.copyBufferLength);
        EmitCs([
          cStream      = i,
          cBufferSlice = std::move(vboSlice),
          cStride      = copy.copyElementSize
        ](DxvkContext* ctx) mutable {
          ctx->bindVertexBuffer(cStream, std::move(cBufferSlice), cStride);
        });
        m_dirty.set(D3D9DeviceDirtyFlag::VertexBuffers);
      }

      // Change the draw call parameters to reflect the changed vertex buffers
      if (NumIndices != 0) {
        BaseVertexIndex = -FirstVertexIndex;
      } else {
        FirstVertexIndex = 0;
      }
    }

    if (dynamicSysmemIBO) {
      if (unlikely(iboUPBufferSize == 0)) {
        EmitCs([](DxvkContext* ctx) {
          ctx->bindIndexBuffer(DxvkBufferSlice(), VK_INDEX_TYPE_UINT32);
        });
        m_dirty.set(D3D9DeviceDirtyFlag::IndexBuffer);
      } else {
        auto* ibo = GetCommonBuffer(m_state.indices);
        uint32_t indexStride = ibo->Desc()->Format == D3D9Format::INDEX16 ? 2 : 4;
        VkIndexType indexType = DecodeIndexType(ibo->Desc()->Format);
        uint32_t offset = indexStride * FirstIndex;
        uint8_t* data = reinterpret_cast<uint8_t*>(upSlice.mapPtr) + iboUPBufferOffset;
        uint8_t* src = reinterpret_cast<uint8_t*>(ibo->GetMappedSlice()->mapPtr()) + offset;
        std::memcpy(data, src, iboUPBufferSize);

        auto iboSlice = upSlice.slice.subSlice(iboUPBufferOffset, iboUPBufferSize);
        EmitCs([
          cBufferSlice = std::move(iboSlice),
          cIndexType = indexType
        ](DxvkContext* ctx) mutable {
          ctx->bindIndexBuffer(std::move(cBufferSlice), cIndexType);
        });
        m_dirty.set(D3D9DeviceDirtyFlag::IndexBuffer);
      }

      // Change the draw call parameters to reflect the changed index buffer
      FirstIndex = 0;
    }
  }


  void D3D9DeviceEx::InjectCsChunk(
          DxvkCsChunkRef&&            Chunk,
          bool                        Synchronize) {
    m_csThread.injectChunk(DxvkCsQueue::HighPriority, std::move(Chunk), Synchronize);
  }


  void D3D9DeviceEx::EmitCsChunk(DxvkCsChunkRef&& chunk) {
    BMVR_PROF("dxvk wait EmitCsChunk (CS queue)");
    // Flush init commands so that the CS thread
    // can processe them before the first use.
    m_initializer->FlushCsChunk();

    m_csSeqNum = m_csThread.dispatchChunk(std::move(chunk));
  }


  void D3D9DeviceEx::ConsiderFlush(GpuFlushType FlushType) {
    uint64_t chunkId = GetCurrentSequenceNumber();
    uint64_t submissionId = m_submissionFence->value();

    if (m_flushTracker.considerFlush(FlushType, chunkId, submissionId))
      Flush();
  }


  void D3D9DeviceEx::SynchronizeCsThread(uint64_t SequenceNumber) {
    BMVR_PROF("dxvk wait SynchronizeCsThread");
    D3D9DeviceLock lock = LockDevice();

    // Dispatch current chunk so that all commands
    // recorded prior to this function will be run
    if (SequenceNumber > m_csSeqNum)
      FlushCsChunk();

    m_csThread.synchronize(SequenceNumber);
  }


  void D3D9DeviceEx::SetupFPU() {
    // Should match d3d9 float behaviour.

#if defined(_MSC_VER)
    // For MSVC we can use these cross arch and platform funcs to set the FPU.
    // This will work on any platform, x86, x64, ARM, etc.

    // Clear exceptions.
    _clearfp();

    // Disable exceptions
    _controlfp(_MCW_EM, _MCW_EM);

#ifndef _WIN64
    // Use 24 bit precision
    _controlfp(_PC_24, _MCW_PC);
#endif

    // Round to nearest
    _controlfp(_RC_NEAR, _MCW_RC);
#elif (defined(__GNUC__) || defined(__MINGW32__)) && (defined(__i386__) || (defined(__x86_64__) && !defined(__arm64ec__)) || defined(__ia64))
    // For GCC/MinGW we can use inline asm to set it.
    // This only works for x86 and x64 processors however.

    uint16_t control;

    // Get current control word.
    __asm__ __volatile__("fnstcw %0" : "=m" (*&control));

    // Clear existing settings.
    control &= 0xF0C0;

    // Disable exceptions
    // Use 24 bit precision
    // Round to nearest
    control |= 0x003F;

    // Set new control word.
    __asm__ __volatile__("fldcw %0" : : "m" (*&control));
#else
    Logger::warn("D3D9DeviceEx::SetupFPU: not supported on this arch.");
#endif
  }


  int64_t D3D9DeviceEx::DetermineInitialTextureMemory() {
    auto memoryProp = m_adapter->GetDXVKAdapter()->memoryProperties();

    VkDeviceSize availableTextureMemory = 0;

    for (uint32_t i = 0; i < memoryProp.memoryHeapCount; i++)
      availableTextureMemory += memoryProp.memoryHeaps[i].size;

    constexpr VkDeviceSize Megabytes = 1024 * 1024;
    // Windows will typically "reserve" some amount of video memory,
    // presumably for back buffers, which gets subtracted from the
    // reported size, e.g. in case of 4 GB it will report a total of
    // 4286578687 available bytes. The reserved amount varies depending
    // on the number of back buffers and the back buffer resolution,
    // however 8 MB has been generally observed for 1080p.
    constexpr VkDeviceSize ReservedMemory = 8 * Megabytes;

    // The value returned is a 32-bit value, so we need to clamp it.
    VkDeviceSize maxMemory = (VkDeviceSize(m_d3d9Options.maxAvailableMemory) * Megabytes) - 1;
    availableTextureMemory = std::min(availableTextureMemory, maxMemory) - ReservedMemory;

    return int64_t(availableTextureMemory);
  }


  void D3D9DeviceEx::CreateConstantBuffers() {
    constexpr VkDeviceSize DefaultConstantBufferSize  = 1024ull << 10;
    constexpr VkDeviceSize SmallConstantBufferSize    =   64ull << 10;

    m_consts[DxsoProgramTypes::VertexShader].buffer = D3D9ConstantBuffer(this,
      DxsoProgramType::VertexShader,
      DxsoConstantBuffers::VSConstantBuffer,
      DefaultConstantBufferSize);

    m_consts[DxsoProgramTypes::VertexShader].swvp.intBuffer = D3D9ConstantBuffer(this,
      DxsoProgramType::VertexShader,
      DxsoConstantBuffers::VSIntConstantBuffer,
      SmallConstantBufferSize);

    m_consts[DxsoProgramTypes::VertexShader].swvp.boolBuffer = D3D9ConstantBuffer(this,
      DxsoProgramType::VertexShader,
      DxsoConstantBuffers::VSBoolConstantBuffer,
      SmallConstantBufferSize);

    m_consts[DxsoProgramTypes::PixelShader].buffer = D3D9ConstantBuffer(this,
      DxsoProgramType::PixelShader,
      DxsoConstantBuffers::PSConstantBuffer,
      DefaultConstantBufferSize);

    m_vsClipPlanes = D3D9ConstantBuffer(this,
      DxsoProgramType::VertexShader,
      DxsoConstantBuffers::VSClipPlanes,
      caps::MaxClipPlanes * sizeof(D3D9ClipPlane));

    m_vsFixedFunction = D3D9ConstantBuffer(this,
      DxsoProgramType::VertexShader,
      DxsoConstantBuffers::VSFixedFunction,
      sizeof(D3D9FixedFunctionVS));

    m_psFixedFunction = D3D9ConstantBuffer(this,
      DxsoProgramType::PixelShader,
      DxsoConstantBuffers::PSFixedFunction,
      sizeof(D3D9FixedFunctionPS));

    m_psShared = D3D9ConstantBuffer(this,
      DxsoProgramType::PixelShader,
      DxsoConstantBuffers::PSShared,
      sizeof(D3D9SharedPS));

    m_vsVertexBlend = D3D9ConstantBuffer(this,
      DxsoProgramType::VertexShader,
      DxsoConstantBuffers::VSVertexBlendData,
      CanSWVP()
        ? sizeof(D3D9FixedFunctionVertexBlendDataSW)
        : sizeof(D3D9FixedFunctionVertexBlendDataHW));

    // Allocate constant buffer for values that would otherwise get passed as spec constants for fast-linked pipelines to use.
    if (m_usingGraphicsPipelines) {
      m_specBuffer = D3D9ConstantBuffer(this,
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        getSpecConstantBufferSlot(),
        D3D9SpecializationInfo::UBOSize);
    }
  }


  inline void D3D9DeviceEx::UploadSoftwareConstantSet(const D3D9ShaderConstantsVSSoftware& Src, const D3D9ConstantLayout& Layout) {
    /*
     * SWVP raises the amount of constants by a lot.
     * To avoid copying huge amounts of data for every draw call,
     * we track the highest set constant and only use a buffer big enough
     * to fit that. We rely on robustness to return 0 for OOB reads.
    */

    D3D9ConstantSets& constSet = m_consts[DxsoProgramType::VertexShader];

    if (!constSet.dirty)
      return;

    constSet.dirty = false;

    uint32_t floatCount = constSet.maxChangedConstF;
    if (constSet.meta.needsConstantCopies) {
      // If the shader requires us to preserve shader defined constants,
      // we copy those over. We need to adjust the amount of used floats accordingly.
      auto shader = GetCommonShader(m_state.vertexShader);
      floatCount = std::max(floatCount, static_cast<uint32_t>(shader->GetMaxDefinedFloatConstant() + 1));
    }
    // If we statically know which is the last float constant accessed by the shader, we don't need to copy the rest.
    floatCount = std::min(floatCount, constSet.meta.maxConstIndexF);

    // Calculate data sizes for each constant type.
    const uint32_t floatDataSize = floatCount * sizeof(Vector4);
    const uint32_t intDataSize   = std::min(constSet.meta.maxConstIndexI, constSet.maxChangedConstI) * sizeof(Vector4i);
    const uint32_t boolDataSize  = divCeil(std::min(constSet.meta.maxConstIndexB, constSet.maxChangedConstB), 32u) * uint32_t(sizeof(uint32_t));

    // Max copy source size is 8192 * 16 => always aligned to any plausible value
    // => we won't copy out of bounds
    if (likely(constSet.meta.maxConstIndexF != 0)) {
      auto mapPtr = CopySoftwareConstants(constSet.buffer, Src.fConsts, floatDataSize);

      if (constSet.meta.needsConstantCopies) {
        // Copy shader defined constants over so they can be accessed
        // with relative addressing.
        Vector4* data = reinterpret_cast<Vector4*>(mapPtr);

        auto& shaderConsts = GetCommonShader(m_state.vertexShader)->GetConstants();

        for (const auto& constant : shaderConsts) {
          if (constant.uboIdx < constSet.meta.maxConstIndexF)
            data[constant.uboIdx] = *reinterpret_cast<const Vector4*>(constant.float32);
        }
      }
    }

    // Max copy source size is 2048 * 16 => always aligned to any plausible value
    // => we won't copy out of bounds
    if (likely(constSet.meta.maxConstIndexI != 0))
      CopySoftwareConstants(constSet.swvp.intBuffer, Src.iConsts, intDataSize);

    if (likely(constSet.meta.maxConstIndexB != 0))
      CopySoftwareConstants(constSet.swvp.boolBuffer, Src.bConsts, boolDataSize);
  }


  inline void* D3D9DeviceEx::CopySoftwareConstants(D3D9ConstantBuffer& dstBuffer, const void* src, uint32_t size) {
    uint32_t alignment = dstBuffer.GetAlignment();
    size = std::max(size, alignment);
    size = align(size, alignment);

    auto mapPtr = dstBuffer.Alloc(size);
    std::memcpy(mapPtr, src, size);
    return mapPtr;
  }


  template <DxsoProgramType ShaderStage, typename HardwareLayoutType, typename SoftwareLayoutType, typename ShaderType>
  inline void D3D9DeviceEx::UploadConstantSet(const SoftwareLayoutType& Src, const D3D9ConstantLayout& Layout, const ShaderType& Shader) {
    /*
     * We just copy the float constants that have been set by the application and rely on robustness
     * to return 0 on OOB reads.
    */
    D3D9ConstantSets& constSet = m_consts[ShaderStage];

    if (!constSet.dirty)
      return;

    constSet.dirty = false;

    uint32_t floatCount = constSet.maxChangedConstF;
    if (constSet.meta.needsConstantCopies) {
      // If the shader requires us to preserve shader defined constants,
      // we copy those over. We need to adjust the amount of used floats accordingly.
      auto shader = GetCommonShader(Shader);
      floatCount = std::max(floatCount, static_cast<uint32_t>(shader->GetMaxDefinedFloatConstant() + 1));
    }
    // If we statically know which is the last float constant accessed by the shader, we don't need to copy the rest.
    floatCount = std::min(constSet.meta.maxConstIndexF, floatCount);

    // There are very few int constants, so we put those into the same buffer at the start.
    // We always allocate memory for all possible int constants to make sure alignment works out.
    const uint32_t intRange = caps::MaxOtherConstants * sizeof(Vector4i);
    uint32_t floatDataSize = floatCount * sizeof(Vector4);
    // Determine amount of floats and buffer size based on highest used float constant and alignment
    const uint32_t alignment = constSet.buffer.GetAlignment();
    const uint32_t bufferSize = align(std::max(floatDataSize + intRange, alignment), alignment);
    floatDataSize = bufferSize - intRange;

    void* mapPtr = constSet.buffer.Alloc(bufferSize);
    auto* dst = reinterpret_cast<HardwareLayoutType*>(mapPtr);

    const uint32_t intDataSize = constSet.meta.maxConstIndexI * sizeof(Vector4i);
    if (constSet.meta.maxConstIndexI != 0)
      std::memcpy(dst->iConsts, Src.iConsts, intDataSize);
    if (constSet.meta.maxConstIndexF != 0)
      std::memcpy(dst->fConsts, Src.fConsts, floatDataSize);

    if (constSet.meta.needsConstantCopies) {
      // Copy shader defined constants over so they can be accessed
      // with relative addressing.
      Vector4* data = reinterpret_cast<Vector4*>(dst->fConsts);

      auto& shaderConsts = GetCommonShader(Shader)->GetConstants();

      for (const auto& constant : shaderConsts) {
        if (constant.uboIdx < constSet.meta.maxConstIndexF)
          data[constant.uboIdx] = *reinterpret_cast<const Vector4*>(constant.float32);
      }
    }
  }


  template <DxsoProgramType ShaderStage>
  void D3D9DeviceEx::UploadConstants() {
    if constexpr (ShaderStage == DxsoProgramTypes::VertexShader) {
      if (CanSWVP())
        return UploadSoftwareConstantSet(m_state.vsConsts.get(), m_consts[ShaderStage].layout);
      else
        return UploadConstantSet<ShaderStage, D3D9ShaderConstantsVSHardware>(m_state.vsConsts.get(), m_consts[ShaderStage].layout, m_state.vertexShader);
    } else {
      return UploadConstantSet<ShaderStage, D3D9ShaderConstantsPS>(m_state.psConsts.get(), m_consts[ShaderStage].layout, m_state.pixelShader);
    }
  }


  void D3D9DeviceEx::UpdateClipPlanes() {
    m_dirty.clr(D3D9DeviceDirtyFlag::ClipPlanes);

    auto mapPtr = m_vsClipPlanes.AllocSlice();
    auto dst = reinterpret_cast<D3D9ClipPlane*>(mapPtr);

    uint32_t clipPlaneCount = 0u;
    for (uint32_t i = 0; i < caps::MaxClipPlanes; i++) {
      D3D9ClipPlane clipPlane = (m_state.renderStates[D3DRS_CLIPPLANEENABLE] & (1 << i))
        ? m_state.clipPlanes[i]
        : D3D9ClipPlane();

      if (clipPlane != D3D9ClipPlane())
        dst[clipPlaneCount++] = clipPlane;
    }

    // Write the rest to 0 for GPL.
    for (uint32_t i = clipPlaneCount; i < caps::MaxClipPlanes; i++)
      dst[i] = D3D9ClipPlane();

    if (m_specInfo.set<SpecClipPlaneCount>(clipPlaneCount))
      m_dirty.set(D3D9DeviceDirtyFlag::SpecializationEntries);
  }


  template <uint32_t Offset, uint32_t Length>
  void D3D9DeviceEx::UpdatePushConstant(const void* pData) {
    struct ConstantData { uint8_t Data[Length]; };

    const ConstantData* constData = reinterpret_cast<const ConstantData*>(pData);

    EmitCs([
      cData = *constData
    ](DxvkContext* ctx) {
      ctx->pushConstants(Offset, Length, &cData);
    });
  }


  template <D3D9RenderStateItem Item>
  void D3D9DeviceEx::UpdatePushConstant() {
    auto& rs = m_state.renderStates;

    if constexpr (Item == D3D9RenderStateItem::AlphaRef) {
      uint32_t alpha = rs[D3DRS_ALPHAREF] & 0xFF;
      UpdatePushConstant<offsetof(D3D9RenderStateInfo, alphaRef), sizeof(uint32_t)>(&alpha);
    }
    else if constexpr (Item == D3D9RenderStateItem::FogColor) {
      Vector4 color;
      DecodeD3DCOLOR(D3DCOLOR(rs[D3DRS_FOGCOLOR]), color.data);
      UpdatePushConstant<offsetof(D3D9RenderStateInfo, fogColor), sizeof(D3D9RenderStateInfo::fogColor)>(&color);
    }
    else if constexpr (Item == D3D9RenderStateItem::FogDensity) {
      float density = bit::cast<float>(rs[D3DRS_FOGDENSITY]);
      UpdatePushConstant<offsetof(D3D9RenderStateInfo, fogDensity), sizeof(float)>(&density);
    }
    else if constexpr (Item == D3D9RenderStateItem::FogEnd) {
      float end = bit::cast<float>(rs[D3DRS_FOGEND]);
      UpdatePushConstant<offsetof(D3D9RenderStateInfo, fogEnd), sizeof(float)>(&end);
    }
    else if constexpr (Item == D3D9RenderStateItem::FogScale) {
      float end = bit::cast<float>(rs[D3DRS_FOGEND]);
      float start = bit::cast<float>(rs[D3DRS_FOGSTART]);

      float scale = 1.0f / (end - start);
      UpdatePushConstant<offsetof(D3D9RenderStateInfo, fogScale), sizeof(float)>(&scale);
    }
    else if constexpr (Item == D3D9RenderStateItem::PointSize) {
      UpdatePushConstant<offsetof(D3D9RenderStateInfo, pointSize), sizeof(float)>(&rs[D3DRS_POINTSIZE]);
    }
    else if constexpr (Item == D3D9RenderStateItem::PointSizeMin) {
      UpdatePushConstant<offsetof(D3D9RenderStateInfo, pointSizeMin), sizeof(float)>(&rs[D3DRS_POINTSIZE_MIN]);
    }
    else if constexpr (Item == D3D9RenderStateItem::PointSizeMax) {
      UpdatePushConstant<offsetof(D3D9RenderStateInfo, pointSizeMax), sizeof(float)>(&rs[D3DRS_POINTSIZE_MAX]);
    }
    else if constexpr (Item == D3D9RenderStateItem::PointScaleA) {
      float scale = bit::cast<float>(rs[D3DRS_POINTSCALE_A]);
      scale /= float(m_state.viewport.Height * m_state.viewport.Height);

      UpdatePushConstant<offsetof(D3D9RenderStateInfo, pointScaleA), sizeof(float)>(&scale);
    }
    else if constexpr (Item == D3D9RenderStateItem::PointScaleB) {
      float scale = bit::cast<float>(rs[D3DRS_POINTSCALE_B]);
      scale /= float(m_state.viewport.Height * m_state.viewport.Height);

      UpdatePushConstant<offsetof(D3D9RenderStateInfo, pointScaleB), sizeof(float)>(&scale);
    }
    else if constexpr (Item == D3D9RenderStateItem::PointScaleC) {
      float scale = bit::cast<float>(rs[D3DRS_POINTSCALE_C]);
      scale /= float(m_state.viewport.Height * m_state.viewport.Height);

      UpdatePushConstant<offsetof(D3D9RenderStateInfo, pointScaleC), sizeof(float)>(&scale);
    }
    else
      Logger::warn("D3D9: Invalid push constant set to update.");
  }


  template <bool Synchronize9On12>
  void D3D9DeviceEx::ExecuteFlush() {
    D3D9DeviceLock lock = LockDevice();

    if constexpr (Synchronize9On12)
      m_submitStatus.result = VK_NOT_READY;

    // Update signaled staging buffer counter and signal the fence
    m_stagingMemorySignaled = GetStagingMemoryStatistics().allocatedTotal;

    // Reset counter for discarded memory in flight
    m_discardMemoryOnFlush = m_discardMemoryCounter;

    // Add commands to flush the threaded
    // context, then flush the command list
    uint64_t submissionId = ++m_submissionId;

    EmitCs<false>([
      cSubmissionFence  = m_submissionFence,
      cSubmissionId     = submissionId,
      cSubmissionStatus = Synchronize9On12 ? &m_submitStatus : nullptr,
      cStagingBufferFence = m_stagingBufferFence,
      cStagingBufferAllocated = m_stagingMemorySignaled
    ] (DxvkContext* ctx) {
      ctx->signal(cSubmissionFence, cSubmissionId);
      ctx->signal(cStagingBufferFence, cStagingBufferAllocated);
      ctx->flushCommandList(nullptr, cSubmissionStatus);
    });

    FlushCsChunk();

    m_flushSeqNum = m_csSeqNum;
    m_flushTracker.notifyFlush(m_flushSeqNum, submissionId);

    // If necessary, block calling thread until the
    // Vulkan queue submission is performed.
    if constexpr (Synchronize9On12)
      m_dxvkDevice->waitForSubmission(&m_submitStatus);

    // Notify the device that the context has been flushed,
    // this resets some resource initialization heuristics.
    m_initializer->NotifyContextFlush();
  }


  void D3D9DeviceEx::Flush() {
    BMVR_PROF("dxvk Flush (submit)");
    ExecuteFlush<false>();
  }


  void D3D9DeviceEx::FlushAndSync9On12() {
    ExecuteFlush<true>();
  }


  void D3D9DeviceEx::BeginFrame(Rc<DxvkLatencyTracker> LatencyTracker, uint64_t FrameId) {
    D3D9DeviceLock lock = LockDevice();

    EmitCs<false>([
      cTracker = std::move(LatencyTracker),
      cFrameId = FrameId
    ] (DxvkContext* ctx) {
      if (cTracker && cTracker->needsAutoMarkers())
        ctx->beginLatencyTracking(cTracker, cFrameId);
    }, true);
  }


  void D3D9DeviceEx::EndFrame(Rc<DxvkLatencyTracker> LatencyTracker) {
    D3D9DeviceLock lock = LockDevice();

    EmitCs<false>([
      cTracker = std::move(LatencyTracker)
    ] (DxvkContext* ctx) {
      ctx->endFrame();

      if (cTracker && cTracker->needsAutoMarkers())
        ctx->endLatencyTracking(cTracker);
    });
  }


  inline void D3D9DeviceEx::UpdateActiveRTs(uint32_t index) {
    const uint32_t bit = 1 << index;

    m_rtSlotTracking.canBeSampled &= ~bit;

    if (HasRenderTargetBound(index) &&
      m_state.renderTargets[index]->GetBaseTexture() != nullptr)
      m_rtSlotTracking.canBeSampled |= bit;

    UpdateActiveHazardsRT(std::numeric_limits<uint32_t>::max());
  }

  template <uint32_t Index>
  inline void D3D9DeviceEx::UpdateAnyColorWrites() {
    // Writes to a render target have been enabled => check for hazards
    UpdateActiveHazardsRT(std::numeric_limits<uint32_t>::max());

    // Writes to render target 0 have been enabled and the RT might not be bound due to the 1x1 hack.
    if (Index == 0 && m_state.depthStencil != nullptr)
      m_dirty.set(D3D9DeviceDirtyFlag::Framebuffer);
  }


  inline void D3D9DeviceEx::UpdateTextureBitmasks(uint32_t index, DWORD combinedUsage) {
    const uint32_t bit = 1 << index;

    m_textureSlotTracking.rtUsage                &= ~bit;
    m_textureSlotTracking.dsUsage                &= ~bit;
    m_textureSlotTracking.bound                  &= ~bit;
    m_textureSlotTracking.needsUpload            &= ~bit;
    m_textureSlotTracking.needsMipGen            &= ~bit;
    m_textureSlotTracking.mismatchingTextureType &= ~bit;

    auto tex = GetCommonTexture(m_state.textures[index]);

    if (likely(IsPSSampler(index))) {
      const uint32_t textureType = tex != nullptr
        ? uint32_t(tex->GetType() - D3DRTYPE_TEXTURE)
        : 0;
      // There are 3 texture types, so we need 2 bits.
      const uint32_t offset = index * 2;
      const uint32_t textureBitMask = 0b11u       << offset;
      const uint32_t textureBits    = textureType << offset;

      // In fixed function shaders and SM < 2 we put the type mask
      // into a spec constant to select the used sampler type.
      const uint32_t oldTextureTypes = m_textureSlotTracking.textureType;
      m_textureSlotTracking.textureType &= ~textureBitMask;
      m_textureSlotTracking.textureType |=  textureBits;
      if (oldTextureTypes != m_textureSlotTracking.textureType) {
        m_dirty.set(D3D9DeviceDirtyFlag::FFPixelShader);
      }
    }

    if (likely(tex != nullptr)) {
      m_textureSlotTracking.bound |= bit;

      if (unlikely(tex->IsRenderTarget()))
        m_textureSlotTracking.rtUsage |= bit;

      if (unlikely(tex->IsDepthStencil()))
        m_textureSlotTracking.dsUsage |= bit;

      if (unlikely(tex->NeedsAnyUpload()))
        m_textureSlotTracking.needsUpload |= bit;

      if (unlikely(tex->NeedsMipGen()))
        m_textureSlotTracking.needsMipGen |= bit;

      // Update shadow sampler mask
      const bool oldDepth = m_textureSlotTracking.depth & bit;
      const bool newDepth = tex->IsShadow();

      if (oldDepth != newDepth) {
        m_textureSlotTracking.depth ^= bit;
        m_textureSlotTracking.samplerStateDirty |= bit;
      }

      // Update dref clamp mask
      m_textureSlotTracking.drefClamp &= ~bit;
      m_textureSlotTracking.drefClamp |= uint32_t(tex->IsUpgradedToD32f()) << index;

      if (unlikely(m_textureSlotTracking.fetch4SamplerState & bit))
        UpdateActiveFetch4(index);

      UpdateTextureTypeMismatchesForTexture(index);
    } else {
      if (unlikely(m_textureSlotTracking.fetch4 & bit))
        UpdateActiveFetch4(index);
    }

    if (unlikely(combinedUsage & D3DUSAGE_RENDERTARGET)) {
      UpdateActiveHazardsRT(bit);
    } else {
      m_textureSlotTracking.hazardRT             &= ~bit;
      m_textureSlotTracking.unresolvableHazardRT &= ~bit;
    }

    if (unlikely(combinedUsage & D3DUSAGE_DEPTHSTENCIL)) {
      UpdateActiveHazardsDS(bit);
    } else {
      m_textureSlotTracking.hazardDS             &= ~bit;
      m_textureSlotTracking.unresolvableHazardDS &= ~bit;
    }
  }


  inline void D3D9DeviceEx::UpdateActiveHazardsRT(uint32_t texMask) {
    uint32_t oldHazardMask             = m_textureSlotTracking.hazardRT;
    uint32_t oldUnresolvableHazardMask = m_textureSlotTracking.unresolvableHazardRT;
    m_textureSlotTracking.hazardRT             &= ~texMask;
    m_textureSlotTracking.unresolvableHazardRT &= ~texMask;

    auto psMasks = PSShaderMasks();
    uint32_t rtMask = m_rtSlotTracking.canBeSampled;
    texMask &= m_textureSlotTracking.rtUsage;

    for (uint32_t rtIdx : bit::BitMask(rtMask)) {
      bool anyColorWrite = m_state.renderStates[ColorWriteIndex(rtIdx)] != 0;
      bool shaderWritesToRt = (psMasks.rtMask & (1 << rtIdx)) != 0;
      for (uint32_t samplerIdx : bit::BitMask(texMask)) {
        D3D9Surface* rtSurf = m_state.renderTargets[rtIdx].ptr();

        IDirect3DBaseTexture9* rtBase  = rtSurf->GetBaseTexture();
        IDirect3DBaseTexture9* texBase = m_state.textures[samplerIdx];

        // HACK: Don't mark for hazards if we aren't rendering to mip 0!
        // Some games use screenspace passes like this for blurring
        // Sampling from mip 0 (texture) -> mip 1 (rt)
        // and we'd trigger the hazard path otherwise which is unnecessary,
        // and would shove us into GENERAL and emitting readback barriers.
        if (likely(rtSurf->GetMipLevel() != 0 || rtBase != texBase))
          continue;

        const bool sampledInShader = !!(psMasks.samplerMask & (1 << samplerIdx));
        const bool wasHazard = !!(oldHazardMask & (1 << samplerIdx));

        // If the shader doesn't actually use the texture, keep it marked as a hazard
        // to avoid spilling the render pass over and over again because of shader changes.
        if (unlikely(!sampledInShader && ((anyColorWrite && shaderWritesToRt) || !wasHazard)))
          continue;

        // We can resolve the hazard by unbinding the RT.
        m_textureSlotTracking.hazardRT |= 1 << samplerIdx;

        // Don't mark texture as an unresolvable hazard if the shader doesn't actually use it.
        if (unlikely(!sampledInShader))
          continue;

        // The hazard can be resolved by not binding it.
        if (likely(!anyColorWrite || !shaderWritesToRt))
          continue;

        // We have to bind the RT, so we need FEEDBACK_LOOP_LAYOUT.
        m_textureSlotTracking.unresolvableHazardRT |= 1 << samplerIdx;
      }
    }

    // Only dirty the framebuffer if we need to make changes for a new hazard
    if (unlikely(m_textureSlotTracking.hazardRT != oldHazardMask
      || m_textureSlotTracking.unresolvableHazardRT != oldUnresolvableHazardMask)) {
      m_dirty.set(D3D9DeviceDirtyFlag::Framebuffer);
    }
  }


  inline void D3D9DeviceEx::UpdateActiveHazardsDS(uint32_t texMask) {
    uint32_t oldHazardMask             = m_textureSlotTracking.hazardDS;
    uint32_t oldUnresolvableHazardMask = m_textureSlotTracking.unresolvableHazardDS;
    m_textureSlotTracking.hazardDS             &= ~texMask;
    m_textureSlotTracking.unresolvableHazardDS &= ~texMask;

    if (m_state.depthStencil == nullptr ||
        m_state.depthStencil->GetBaseTexture() == nullptr)
      return;

    auto psMasks = PSShaderMasks();
    texMask &= m_textureSlotTracking.dsUsage;

    const bool depthWrite = m_state.renderStates[D3DRS_ZENABLE] && m_state.renderStates[D3DRS_ZWRITEENABLE];

    for (uint32_t samplerIdx : bit::BitMask(texMask)) {
      IDirect3DBaseTexture9* dsBase  = m_state.depthStencil->GetBaseTexture();
      IDirect3DBaseTexture9* texBase = m_state.textures[samplerIdx];

      if (likely(dsBase != texBase))
        continue;

      const bool sampledInShader = !!(psMasks.samplerMask & (1 << samplerIdx));
      const bool wasHazard = !!(oldHazardMask & (1 << samplerIdx));

      // Don't mark it as a hazard if the current shader doesn't actually sample it
      // but we need to render to it.
      // If the shader doesn't actually sample the texture, we don't render to it
      // and it was a hazard before, keep it marked as a hazard to avoid spilling
      // the render pass over and over again because of shader changes.
      if (unlikely(!sampledInShader && (depthWrite || !wasHazard)))
        continue;

      m_textureSlotTracking.hazardDS |= 1 << samplerIdx;

      // Don't mark texture as an unresolvable hazard if the shader doesn't actually use it.
      if (unlikely(!sampledInShader))
        continue;

      // The hazard can be resolved by binding it as READONLY.
      if (unlikely(!depthWrite))
        continue;

      // We have to bind the DS as writable, so we need FEEDBACK_LOOP_LAYOUT.
      m_textureSlotTracking.unresolvableHazardDS |= 1 << samplerIdx;
    }

    // Only dirty the framebuffer if we need to make changes for a new hazard
    if (unlikely(m_textureSlotTracking.hazardDS != oldHazardMask
      || m_textureSlotTracking.unresolvableHazardDS != oldUnresolvableHazardMask)) {
      m_dirty.set(D3D9DeviceDirtyFlag::Framebuffer);
    }
  }


  void D3D9DeviceEx::EmitFeedbackLoopBarriers() {
    struct {
      uint8_t RT : 1;
      uint8_t DS : 1;
    } hazardState;
    hazardState.RT = m_textureSlotTracking.unresolvableHazardRT != 0;
    hazardState.DS = m_textureSlotTracking.unresolvableHazardDS != 0;

    EmitCs([
      cHazardState = hazardState
    ](DxvkContext* ctx) {
      VkPipelineStageFlags srcStages = 0;
      VkAccessFlags srcAccess = 0;

      if (cHazardState.RT != 0) {
        srcStages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        srcAccess |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      }
      if (cHazardState.DS != 0) {
        srcStages |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        srcAccess |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      }

      ctx->emitGraphicsBarrier(
        srcStages,
        srcAccess,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        VK_ACCESS_SHADER_READ_BIT);
    });

    for (uint32_t samplerIdx : bit::BitMask(m_textureSlotTracking.unresolvableHazardRT | m_textureSlotTracking.unresolvableHazardDS)) {
      // Guaranteed to not be nullptr...
      auto tex = GetCommonTexture(m_state.textures[samplerIdx]);
      if (unlikely(!tex->MarkTransitionedToHazardLayout())) {
        TransitionImage(tex, m_hazardLayout);
        m_dirty.set(D3D9DeviceDirtyFlag::Framebuffer);
      }
    }
  }


  void D3D9DeviceEx::UpdateActiveFetch4(uint32_t stateSampler) {
    auto& state = m_state.samplerStates;

    const uint32_t samplerBit = 1u << stateSampler;

    auto texture = GetCommonTexture(m_state.textures[stateSampler]);
    const bool textureSupportsFetch4 = texture != nullptr && texture->SupportsFetch4();

    const bool fetch4Enabled = m_textureSlotTracking.fetch4SamplerState & samplerBit;
    const bool pointSampled  = state[stateSampler][D3DSAMP_MAGFILTER] == D3DTEXF_POINT;
    const bool shouldFetch4  = fetch4Enabled && textureSupportsFetch4 && pointSampled;

    if (unlikely(shouldFetch4 != !!(m_textureSlotTracking.fetch4 & samplerBit))) {
      if (shouldFetch4)
        m_textureSlotTracking.fetch4 |= samplerBit;
      else
        m_textureSlotTracking.fetch4 &= ~samplerBit;
    }
  }


  void D3D9DeviceEx::UploadManagedTexture(D3D9CommonTexture* pResource) {
    for (uint32_t subresource = 0; subresource < pResource->CountSubresources(); subresource++) {
      if (!pResource->NeedsUpload(subresource))
        continue;

      this->FlushImage(pResource, subresource);
    }

    pResource->ClearDirtyBoxes();
    pResource->ClearNeedsUpload();
  }


  void D3D9DeviceEx::UploadManagedTextures(uint32_t mask) {
    // Guaranteed to not be nullptr...
    for (uint32_t texIdx : bit::BitMask(mask))
      UploadManagedTexture(GetCommonTexture(m_state.textures[texIdx]));

    m_textureSlotTracking.needsUpload &= ~mask;
  }


  void D3D9DeviceEx::UpdateTextureTypeMismatchesForShader(const D3D9CommonShader* shader, uint32_t shaderSamplerMask, uint32_t shaderSamplerOffset) {
    const uint32_t stageCorrectedShaderSamplerMask = shaderSamplerMask << shaderSamplerOffset;
    if (unlikely(shader->GetInfo().majorVersion() < 2 || m_d3d9Options.forceSamplerTypeSpecConstants)) {
      // SM 1 shaders don't define the texture type in the shader.
      // We always use spec constants for those.
      m_textureSlotTracking.textureDirty |= stageCorrectedShaderSamplerMask & m_textureSlotTracking.mismatchingTextureType;
      m_textureSlotTracking.mismatchingTextureType &= ~stageCorrectedShaderSamplerMask;
      return;
    }

    for (const uint32_t i : bit::BitMask(stageCorrectedShaderSamplerMask)) {
      const D3D9CommonTexture* texture = GetCommonTexture(m_state.textures[i]);
      if (unlikely(texture == nullptr)) {
        // Unbound textures are not mismatching texture types
        m_textureSlotTracking.textureDirty |= m_textureSlotTracking.mismatchingTextureType & (1 << i);
        m_textureSlotTracking.mismatchingTextureType &= ~(1 << i);
        continue;
      }

      VkImageViewType boundViewType  = D3D9CommonTexture::GetImageViewTypeFromResourceType(texture->GetType(), D3D9CommonTexture::AllLayers);
      VkImageViewType shaderViewType = shader->GetImageViewType(i - shaderSamplerOffset);
      if (unlikely(boundViewType != shaderViewType)) {
        m_textureSlotTracking.textureDirty |= 1 << i;
        m_textureSlotTracking.mismatchingTextureType |= 1 << i;
      } else {
        // The texture type is no longer mismatching, make sure we bind the texture now.
        m_textureSlotTracking.textureDirty |= m_textureSlotTracking.mismatchingTextureType & (1 << i);
        m_textureSlotTracking.mismatchingTextureType &= ~(1 << i);
      }
    }
  }


  void D3D9DeviceEx::UpdateTextureTypeMismatchesForTexture(uint32_t stateSampler) {
    uint32_t shaderTextureIndex;
    const D3D9CommonShader* shader;
    if (likely(IsPSSampler(stateSampler))) {
      shader = GetCommonShader(m_state.pixelShader);
      shaderTextureIndex = stateSampler;
    } else if (unlikely(IsVSSampler(stateSampler))) {
      shader = GetCommonShader(m_state.vertexShader);
      shaderTextureIndex = stateSampler - caps::MaxTexturesPS - 1;
    } else {
      // Do not type check the fixed function displacement map texture.
      return;
    }

    if (unlikely(shader == nullptr || shader->GetInfo().majorVersion() < 2 || m_d3d9Options.forceSamplerTypeSpecConstants)) {
      // This function only gets called by UpdateTextureBitmasks
      // which clears the dirty and mismatching bits for the texture before anyway.
      return;
    }

    const D3D9CommonTexture* tex = GetCommonTexture(m_state.textures[stateSampler]);
    VkImageViewType boundViewType  = D3D9CommonTexture::GetImageViewTypeFromResourceType(tex->GetType(), D3D9CommonTexture::AllLayers);
    VkImageViewType shaderViewType = shader->GetImageViewType(shaderTextureIndex);
    // D3D9 does not have 1D textures. The value of VIEW_TYPE_1D is 0
    // which is the default when there is no declaration for the type.
    bool shaderUsesTexture = shaderViewType != VkImageViewType(0);
    if (unlikely(boundViewType != shaderViewType && shaderUsesTexture)) {
      const uint32_t samplerBit = 1u << stateSampler;
      m_textureSlotTracking.mismatchingTextureType |= samplerBit;
    }
  }


  void D3D9DeviceEx::GenerateTextureMips(uint32_t mask) {
    for (uint32_t texIdx : bit::BitMask(mask)) {
      // Guaranteed to not be nullptr...
      auto texInfo = GetCommonTexture(m_state.textures[texIdx]);

      if (likely(texInfo->NeedsMipGen())) {
        this->EmitGenerateMips(texInfo);
        if (likely(!IsTextureBoundAsAttachment(texInfo))) {
          texInfo->SetNeedsMipGen(false);
        }
      }
    }

    m_textureSlotTracking.needsMipGen &= ~mask;
  }


  void D3D9DeviceEx::MarkTextureMipsDirty(D3D9CommonTexture* pResource) {
    pResource->SetNeedsMipGen(true);

    for (uint32_t i : bit::BitMask(m_textureSlotTracking.bound)) {
      // Guaranteed to not be nullptr...
      auto texInfo = GetCommonTexture(m_state.textures[i]);

      if (texInfo == pResource) {
        m_textureSlotTracking.needsMipGen |= 1 << i;
        // We can early out here, no need to add another index for this.
        break;
      }
    }
  }


  void D3D9DeviceEx::MarkTextureMipsUnDirty(D3D9CommonTexture* pResource) {
    if (likely(!IsTextureBoundAsAttachment(pResource))) {
      // We need to keep the texture marked as needing mipmap generation because we don't set that when rendering.
      pResource->SetNeedsMipGen(false);

      for (uint32_t i : bit::BitMask(m_textureSlotTracking.bound)) {
        // Guaranteed to not be nullptr...
        auto texInfo = GetCommonTexture(m_state.textures[i]);

        if (unlikely(texInfo == pResource)) {
          m_textureSlotTracking.needsMipGen &= ~(1 << i);
        }
      }
    }
  }


  void D3D9DeviceEx::MarkTextureUploaded(D3D9CommonTexture* pResource) {
    for (uint32_t i : bit::BitMask(m_textureSlotTracking.bound)) {
      // Guaranteed to not be nullptr...
      auto texInfo = GetCommonTexture(m_state.textures[i]);

      if (texInfo == pResource)
        m_textureSlotTracking.needsUpload &= ~(1 << i);
    }
  }


  void D3D9DeviceEx::UpdatePointMode(bool pointList) {
    if (!pointList) {
      UpdatePointModeSpec(0);
      return;
    }

    auto& rs = m_state.renderStates;

    const bool scale  = rs[D3DRS_POINTSCALEENABLE] && !UseProgrammableVS();
    const bool sprite = rs[D3DRS_POINTSPRITEENABLE];

    const uint32_t scaleBit  = scale  ? 1u : 0u;
    const uint32_t spriteBit = sprite ? 2u : 0u;

    uint32_t mode = scaleBit | spriteBit;

    if (rs[D3DRS_POINTSCALEENABLE] && m_dirty.test(D3D9DeviceDirtyFlag::PointScale)) {
      m_dirty.clr(D3D9DeviceDirtyFlag::PointScale);

      UpdatePushConstant<D3D9RenderStateItem::PointScaleA>();
      UpdatePushConstant<D3D9RenderStateItem::PointScaleB>();
      UpdatePushConstant<D3D9RenderStateItem::PointScaleC>();
    }

    UpdatePointModeSpec(mode);
  }


  void D3D9DeviceEx::UpdateFog() {
    auto& rs = m_state.renderStates;

    bool fogEnabled = rs[D3DRS_FOGENABLE];

    bool pixelFog   = rs[D3DRS_FOGTABLEMODE]  != D3DFOG_NONE && fogEnabled;
    bool vertexFog  = rs[D3DRS_FOGVERTEXMODE] != D3DFOG_NONE && fogEnabled && !pixelFog;

    auto UpdateFogConstants = [&](D3DFOGMODE FogMode) {
      if (m_dirty.test(D3D9DeviceDirtyFlag::FogColor)) {
        m_dirty.clr(D3D9DeviceDirtyFlag::FogColor);
        UpdatePushConstant<D3D9RenderStateItem::FogColor>();
      }

      if (FogMode == D3DFOG_LINEAR) {
        if (m_dirty.test(D3D9DeviceDirtyFlag::FogScale)) {
          m_dirty.clr(D3D9DeviceDirtyFlag::FogScale);
          UpdatePushConstant<D3D9RenderStateItem::FogScale>();
        }

        if (m_dirty.test(D3D9DeviceDirtyFlag::FogEnd)) {
          m_dirty.clr(D3D9DeviceDirtyFlag::FogEnd);
          UpdatePushConstant<D3D9RenderStateItem::FogEnd>();
        }
      }
      else if (FogMode == D3DFOG_EXP || FogMode == D3DFOG_EXP2) {
        if (m_dirty.test(D3D9DeviceDirtyFlag::FogDensity)) {
          m_dirty.clr(D3D9DeviceDirtyFlag::FogDensity);
          UpdatePushConstant<D3D9RenderStateItem::FogDensity>();
        }
      }
    };

    if (vertexFog) {
      D3DFOGMODE mode = D3DFOGMODE(rs[D3DRS_FOGVERTEXMODE]);

      UpdateFogConstants(mode);

      if (m_dirty.test(D3D9DeviceDirtyFlag::FogState)) {
        m_dirty.clr(D3D9DeviceDirtyFlag::FogState);

        UpdateFogModeSpec(true, mode, D3DFOG_NONE);
      }
    }
    else if (pixelFog) {
      D3DFOGMODE mode = D3DFOGMODE(rs[D3DRS_FOGTABLEMODE]);

      UpdateFogConstants(mode);

      if (m_dirty.test(D3D9DeviceDirtyFlag::FogState)) {
        m_dirty.clr(D3D9DeviceDirtyFlag::FogState);

        UpdateFogModeSpec(true, D3DFOG_NONE, mode);
      }
    }
    else {
      if (fogEnabled)
        UpdateFogConstants(D3DFOG_NONE);

      if (m_dirty.test(D3D9DeviceDirtyFlag::FogState)) {
        m_dirty.clr(D3D9DeviceDirtyFlag::FogState);

        UpdateFogModeSpec(fogEnabled, D3DFOG_NONE, D3DFOG_NONE);
      }
    }
  }


  void D3D9DeviceEx::BindFramebuffer() {

    m_dirty.clr(D3D9DeviceDirtyFlag::Framebuffer);

    DxvkRenderTargets attachments;

    bool srgb = m_state.renderStates[D3DRS_SRGBWRITEENABLE];

    // The extents and sample counts of all render targets need to match.
    // There's a few exceptions for mismatching extents of depth stencil surfaces:
    //   - It is allowed to be larger than RT0.
    //   - It is allowed to be smaller than RT0 IF only one render target is bound, RT0 has the NULL format
    //     or the extents 1x1 and the color write mask for RT0 is 0.

    // Dead Space uses this behavior to render shadow maps if it detects AMD hardware.
    // It detects AMD hardware by checking whether DF texture formats are supported.
    // That's only the case on the AMD D3D9 driver.
    // On AMD hardware Dead Space renders shadow maps by binding a 1x1 RT and setting the color write mask to 0.
    // On Nvidia hardware it uses a render target with the NULL texture format.

    // We also unbind render targets if they aren't used for rendering but get sampled.
    // But we want to minimize frame buffer changes because those break up the current render pass,
    // so we dont unbind for disabled color write masks unless the RT gets sampled.

    const auto& psMasks = PSShaderMasks();

    VkSampleCountFlags sampleCount = VK_SAMPLE_COUNT_1_BIT;
    VkExtent2D renderArea = { 0u, 0u };
    D3D9CommonTexture* rt0 = GetCommonTexture(m_state.renderTargets[0].ptr());
    if (likely(rt0 != nullptr && !rt0->IsNull())) {
      const DxvkImageCreateInfo& rt0Info = rt0->BmvrActiveImage()->info();
      sampleCount = rt0Info.sampleCount;
      renderArea = { rt0Info.extent.width, rt0Info.extent.height };
    }

    if (m_state.depthStencil != nullptr) {
      D3D9CommonTexture* ds = m_state.depthStencil->GetCommonTexture();
      const DxvkImageCreateInfo& dsInfo = ds->BmvrActiveImage()->info();

      uint32_t boundRTCount = 0;
      for (uint32_t i = 0; i < m_state.renderTargets.size(); i++) {
        if (m_state.renderTargets[i] == nullptr) // NULL format textures are counted
          continue;

        boundRTCount++;
      }

      const bool rt0WrittenTo = (psMasks.rtMask & 1u) != 0
          && m_state.renderStates[D3DRS_COLORWRITEENABLE] != 0;

      // D3D9 has a special case for 1x1 textures. (Tested on Windows on the Nvidia D3D9 driver.)
      const bool noRT0Bound = rt0 == nullptr || rt0->IsNull();
      const bool ignoreRT0 = boundRTCount == 1
          && renderArea.width == 1
          && renderArea.height == 1
          && !rt0WrittenTo;

      // The depth stencil surface is allowed to be larger than the RTs.
      const bool mismatch = dsInfo.extent.width < renderArea.width
        || dsInfo.extent.height < renderArea.height
        || dsInfo.sampleCount != sampleCount;
      const bool bindDS = !mismatch || noRT0Bound || ignoreRT0;
      // Eye MSAA: a 1x pass (water reflection / refraction) with the 4x eye
      // depth bound used to lose depth entirely. Give it the eye's 1x depth
      // image instead (cleared at eye start, like the 1x eye depth was).
      const bool msDepthFor1x = !bindDS && !ds->BmvrRetired()
        && dsInfo.sampleCount != VK_SAMPLE_COUNT_1_BIT && sampleCount == VK_SAMPLE_COUNT_1_BIT
        && ds->Desc()->MultiSample != D3DMULTISAMPLE_NONE
        && dsInfo.extent.width >= renderArea.width && dsInfo.extent.height >= renderArea.height;
      if (msDepthFor1x) {
        if (ds->BmvrStandInClear()) {
          ds->BmvrSetStandInClear(false);
          VkClearValue cv = { };
          cv.depthStencil = { 1.0f, 0u };
          const Rc<DxvkImageView>& dsv = m_state.depthStencil->GetResolveDepthStencilView(true);
          const VkImageAspectFlags aspects = dsv->formatInfo()->aspectMask;
          EmitCs([cView = dsv, cAspects = aspects, cValue = cv] (DxvkContext* ctx) {
            ctx->clearRenderTarget(cView, cAspects, cValue, 0u);
          });
        }
        // Always the writable view: a later ZWRITEENABLE=1 does not rebind the
        // framebuffer, and the backend drops depth writes on a read-only view.
        // A pass whose first draw had depth write off (shadow decal) then drew
        // everything in painter's order (water refraction, 2026-11-13).
        attachments.depth.view = m_state.depthStencil->GetResolveDepthStencilView(true);
        ++g_bmvrMsaaStats.depthStandIns;
      }
      // Eye MSAA, the other way round: a draw on the multisampled eye with a
      // 1x depth bound. Black Mesa's Xog fog volume (`__gbxog1`, a full-screen
      // quad at the far plane, ZFUNC LESSEQUAL) tests against the 1x G-buffer
      // depth so it only fogs the sky. Without depth it fogged the whole view
      // ("fog wall", only while no particle had retired the eye to 1x). The
      // eye's own multisampled depth holds the same scene depth at that point.
      bool msEyeDepthFor1xDs = false;
      if (unlikely(!bindDS && !msDepthFor1x && dsInfo.sampleCount == VK_SAMPLE_COUNT_1_BIT
          && sampleCount != VK_SAMPLE_COUNT_1_BIT && rt0 != nullptr && rt0->BmvrEyeDepth() != nullptr)) {
        D3D9Surface* eyeDs = static_cast<D3D9Surface*>(rt0->BmvrEyeDepth());
        D3D9CommonTexture* eyeTex = eyeDs->GetCommonTexture();
        const DxvkImageCreateInfo& eyeInfo = eyeTex->BmvrActiveImage()->info();
        if (eyeInfo.sampleCount == sampleCount
            && eyeInfo.extent.width >= renderArea.width && eyeInfo.extent.height >= renderArea.height) {
          attachments.depth.view = eyeDs->GetActiveDepthStencilView(true);
          msEyeDepthFor1xDs = true;
          static uint32_t s_eyeDs;
          if (s_eyeDs++ < 4)
            bmvr::Log("Eye MSAA: 1x depth on the multisampled eye -> eye depth (%ux%u) #%u",
              dsInfo.extent.width, dsInfo.extent.height, s_eyeDs);
        }
      }
      if (unlikely(!bindDS && !msDepthFor1x && !msEyeDepthFor1xDs && dsInfo.sampleCount != sampleCount)) {
        static uint32_t s_dsDrop;
        if (s_dsDrop++ < 24)
          bmvr::Log("Eye MSAA: depth dropped (samples ds=%u rt0=%u, ds %ux%u rt0 %ux%u) #%u",
            uint32_t(dsInfo.sampleCount), uint32_t(sampleCount),
            dsInfo.extent.width, dsInfo.extent.height, renderArea.width, renderArea.height, s_dsDrop);
      }

      if (likely(bindDS)) {
        if (unlikely(noRT0Bound || ignoreRT0)) {
          renderArea = { dsInfo.extent.width, dsInfo.extent.height };
          sampleCount = dsInfo.sampleCount;
        }

        // If the DS is also bound as a texture for sampling
        // and it's either unused as DS or not written to,
        // use the readonly layout.
        bool readOnly = m_textureSlotTracking.hazardDS != 0;
        readOnly &= !m_state.renderStates[D3DRS_ZENABLE]
          || !m_state.renderStates[D3DRS_ZWRITEENABLE];

        // The layout of the view will be ignored by the backend anyway
        // if it has been transitioned to the feedback loop layout.
        readOnly &= !m_state.depthStencil->GetCommonTexture()->HasBeenTransitionedToHazardLayout();

        attachments.depth.view = m_state.depthStencil->GetActiveDepthStencilView(!readOnly);
      }
    }

    for (uint32_t i = 0u; i < m_state.renderTargets.size(); i++) {
      if (!HasRenderTargetBound(i))
        continue;

      D3D9CommonTexture* rt = m_state.renderTargets[i]->GetCommonTexture();
      const DxvkImageCreateInfo& rtInfo = rt->BmvrActiveImage()->info();
      if (unlikely(rtInfo.extent.width != renderArea.width
          || rtInfo.extent.height != renderArea.height
          || rtInfo.sampleCount != sampleCount)) {
        if (rtInfo.sampleCount != sampleCount) {
          static uint32_t s_rtDrop;
          if (s_rtDrop++ < 24)
            bmvr::Log("Eye MSAA: colour RT%u dropped (samples %u vs rt0 %u) #%u",
              i, uint32_t(rtInfo.sampleCount), uint32_t(sampleCount), s_rtDrop);
        }
        continue;
      }

      // Check if the render target is also bound as a texture for sampling.
      // If that's the case, check whether we can skip binding the render target
      // because writing to it is disabled anyway
      // (using the color write mask or by the current pixel shader).
      bool hasHazard = false;
      for (uint32_t samplerIdx : bit::BitMask(m_textureSlotTracking.hazardRT)) {
        D3D9Surface* rtSurf = m_state.renderTargets[i].ptr();

        IDirect3DBaseTexture9* rtBase  = rtSurf->GetBaseTexture();
        IDirect3DBaseTexture9* texBase = m_state.textures[samplerIdx];

        if (likely(rtSurf->GetMipLevel() == 0 && rtBase == texBase)) {
          hasHazard = true;
          break;
        }
      }

      const uint32_t rtBit = 1u << i;
      const bool writtenTo = (psMasks.rtMask & rtBit) != 0
          && m_state.renderStates[ColorWriteIndex(i)] != 0;

      if (hasHazard && !writtenTo)
        continue;

      attachments.color[i].view = m_state.renderTargets[i]->GetActiveRenderTargetView(srgb);
    }

    // Eye MSAA: the engine sets D3DRS_MULTISAMPLEANTIALIAS=0, and with sample
    // count 1 on a multisampled attachment DXVK rasterises at centred sample
    // positions (= no edge AA). Only the private eyes are multisampled.
    const bool msRaster = sampleCount != VK_SAMPLE_COUNT_1_BIT;
    if (msRaster != m_bmvrMsRaster) {
      m_bmvrMsRaster = msRaster;
      m_dirty.set(D3D9DeviceDirtyFlag::RasterizerState);
    }

    // Work out feedback loop layouts based on bound render targets
    VkImageAspectFlags feedbackLoopAspects = 0u;

    if (m_hazardLayout == VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT) {
      if (m_textureSlotTracking.unresolvableHazardRT != 0)
        feedbackLoopAspects |= VK_IMAGE_ASPECT_COLOR_BIT;
      if (m_textureSlotTracking.unresolvableHazardDS != 0)
        feedbackLoopAspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
    }

    // Create and bind the framebuffer object to the context
    EmitCs([
      cAttachments         = std::move(attachments),
      cFeedbackLoopAspects = feedbackLoopAspects
    ] (DxvkContext* ctx) mutable {
      ctx->bindRenderTargets(std::move(cAttachments), cFeedbackLoopAspects);
    });
  }


  void D3D9DeviceEx::BindViewportAndScissor() {
    m_dirty.clr(D3D9DeviceDirtyFlag::ViewportScissor);

    // D3D9's coordinate system has its origin in the bottom left,
    // but the viewport coordinates are aligned to the top-left
    // corner so we can get away with flipping the viewport.
    const D3DVIEWPORT9& vp = m_state.viewport;

    // Correctness Factor for 1/2 texel offset
    constexpr float cf = 0.5f;

    // How much to bias MinZ by to avoid a depth
    // degenerate viewport.
    // Tests show that the bias is only applied below minZ values of 0.5
    float zBias;
    if (vp.MinZ >= 0.5f) {
      zBias = 0.0f;
    } else {
      zBias = 0.001f;
    }

    DxvkViewport state = { };
    state.viewport = VkViewport{
      float(vp.X)     + cf,    float(vp.Height + vp.Y) + cf,
      float(vp.Width),        -float(vp.Height),
      std::clamp(vp.MinZ,                            0.0f, 1.0f),
      std::clamp(std::max(vp.MaxZ, vp.MinZ + zBias), 0.0f, 1.0f),
    };

    // Scissor rectangles. Vulkan does not provide an easy way
    // to disable the scissor test, so we'll have to set scissor
    // rects that are at least as large as the framebuffer.
    bool enableScissorTest = m_state.renderStates[D3DRS_SCISSORTESTENABLE];

    if (enableScissorTest) {
      RECT sr = m_state.scissorRect;

      VkOffset2D srPosA;
      srPosA.x = std::max<int32_t>(0, sr.left);
      srPosA.x = std::max<int32_t>(vp.X, srPosA.x);
      srPosA.y = std::max<int32_t>(0, sr.top);
      srPosA.y = std::max<int32_t>(vp.Y, srPosA.y);

      VkOffset2D srPosB;
      srPosB.x = std::max<int32_t>(srPosA.x, sr.right);
      srPosB.x = std::min<int32_t>(vp.X + vp.Width, srPosB.x);
      srPosB.y = std::max<int32_t>(srPosA.y, sr.bottom);
      srPosB.y = std::min<int32_t>(vp.Y + vp.Height, srPosB.y);

      VkExtent2D srSize;
      srSize.width  = uint32_t(srPosB.x - srPosA.x);
      srSize.height = uint32_t(srPosB.y - srPosA.y);

      state.scissor = VkRect2D{ srPosA, srSize };
    }
    else {
      state.scissor = VkRect2D{
        VkOffset2D { int32_t(vp.X), int32_t(vp.Y) },
        VkExtent2D { vp.Width,      vp.Height     }};
    }

    EmitCs([
      cViewport = state
    ] (DxvkContext* ctx) {
      ctx->setViewports(1, &cViewport);
    });
  }


  void D3D9DeviceEx::UpdateAlphaToCoverangeAndAlphaTest() {
    if (likely(!m_isD3D8Compatible)) {
      // ATOC is not supported by D3D8
      bool alphaToCoverageEnabled = true;

      // Check render states
      // The AMD ATOC enable state or the Nvidia ATOC enable state with alpha test
      // enabled (also supported by Intel) could potentially enable ATOC overall
      const bool isAMDATOCEnabled = m_state.renderStates[D3DRS_POINTSIZE]      == uint32_t(D3D9Format::A2M1);
      const bool isNVATOCEnabled  = m_state.renderStates[D3DRS_ADAPTIVETESS_Y] == uint32_t(D3D9Format::ATOC)
                                      && m_state.renderStates[D3DRS_ALPHATESTENABLE] != 0;
      const bool isAMD = m_adapter->GetVendorId() == uint32_t(DxvkGpuVendor::Amd);
      // BMVR AlphaToCoverage (VR panel): every alpha-tested draw into the
      // multisampled eye uses alpha to coverage instead (foliage, fences).
      const bool isBmvrATOC = bmvr::g_AlphaToCoverage && m_state.renderStates[D3DRS_ALPHATESTENABLE] != 0
        && m_state.renderStates[D3DRS_ALPHABLENDENABLE] == 0;   // blended draws need their alpha as is
      alphaToCoverageEnabled &= (isAMD && isAMDATOCEnabled) || (!isAMD && isNVATOCEnabled) || isBmvrATOC;

      // Check sample count of RT 0
      const D3D9CommonTexture* rt0 = GetCommonTexture(m_state.renderTargets[0].ptr());
      const bool isMultisampled = rt0 != nullptr && (
        rt0->Desc()->MultiSample >= D3DMULTISAMPLE_2_SAMPLES
        || (rt0->Desc()->MultiSample == D3DMULTISAMPLE_NONMASKABLE && rt0->Desc()->MultisampleQuality > 0)
      )
        // Eye MSAA: a retired eye (post chain) draws into its 1x resolve image.
        && const_cast<D3D9CommonTexture*>(rt0)->BmvrActiveImage()->info().sampleCount != VK_SAMPLE_COUNT_1_BIT;
      alphaToCoverageEnabled &= isMultisampled;

      if (m_atocEnabled != alphaToCoverageEnabled) {
        m_dirty.set(D3D9DeviceDirtyFlag::MultiSampleState);
        m_dirty.set(D3D9DeviceDirtyFlag::AlphaTestState);   // BmvrAlphaSharpen
        m_atocEnabled = alphaToCoverageEnabled;
      }
    }

    // Update alpha test state
    bool alphaTestEnabled = m_state.renderStates[D3DRS_ALPHATESTENABLE] && !m_atocEnabled;
    if (m_alphaTestEnabled != alphaTestEnabled) {
      m_dirty.set(D3D9DeviceDirtyFlag::AlphaTestState);
      m_alphaTestEnabled = alphaTestEnabled;
    }
  }


  void D3D9DeviceEx::BindMultiSampleState() {
    m_dirty.clr(D3D9DeviceDirtyFlag::MultiSampleState);

    DxvkMultisampleState msState = { };
    msState.setSampleMask(m_validSampleMask
      ? uint16_t(m_state.renderStates[D3DRS_MULTISAMPLEMASK])
      : uint16_t(0xffffu));
    msState.setAlphaToCoverage(m_atocEnabled);

    EmitCs([
      cState = msState
    ] (DxvkContext* ctx) {
      ctx->setMultisampleState(cState);
    });
  }


  void D3D9DeviceEx::BindBlendState() {
    m_dirty.clr(D3D9DeviceDirtyFlag::BlendState);

    auto& state = m_state.renderStates;

    DxvkBlendMode mode = { };
    mode.setBlendEnable(state[D3DRS_ALPHABLENDENABLE]);

    D3D9BlendState color = { };

    color.Src = D3DBLEND(state[D3DRS_SRCBLEND]);
    color.Dst = D3DBLEND(state[D3DRS_DESTBLEND]);
    color.Op  = D3DBLENDOP(state[D3DRS_BLENDOP]);
    FixupBlendState(color);

    D3D9BlendState alpha = color;

    if (state[D3DRS_SEPARATEALPHABLENDENABLE]) {
      alpha.Src = D3DBLEND(state[D3DRS_SRCBLENDALPHA]);
      alpha.Dst = D3DBLEND(state[D3DRS_DESTBLENDALPHA]);
      alpha.Op  = D3DBLENDOP(state[D3DRS_BLENDOPALPHA]);
      FixupBlendState(alpha);
    }

    mode.setColorOp(DecodeBlendFactor(color.Src, false),
                    DecodeBlendFactor(color.Dst, false),
                    DecodeBlendOp(color.Op));

    mode.setAlphaOp(DecodeBlendFactor(alpha.Src, true),
                    DecodeBlendFactor(alpha.Dst, true),
                    DecodeBlendOp(alpha.Op));

    uint16_t writeMasks = 0;

    for (uint32_t i = 0; i < 4; i++)
      writeMasks |= (state[ColorWriteIndex(i)] & 0xfu) << (4u * i);

    EmitCs([
      cMode       = mode,
      cWriteMasks = writeMasks,
      cAlphaMasks = m_rtSlotTracking.hasAlphaSwizzle
    ](DxvkContext* ctx) {
      for (uint32_t i = 0; i < 4; i++) {
        DxvkBlendMode mode = cMode;
        mode.setWriteMask(cWriteMasks >> (4u * i));

        // Adjust the blend factor based on the render target alpha swizzle bit mask.
        // Specific formats such as the XRGB ones require a ONE swizzle for alpha
        // which cannot be directly applied with the image view of the attachment.
        if (cAlphaMasks & (1 << i)) {
          auto NormalizeFactor = [] (VkBlendFactor Factor) {
            if (Factor == VK_BLEND_FACTOR_DST_ALPHA)
              return VK_BLEND_FACTOR_ONE;
            else if (Factor == VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA)
              return VK_BLEND_FACTOR_ZERO;
            return Factor;
          };

          mode.setColorOp(NormalizeFactor(mode.colorSrcFactor()),
                          NormalizeFactor(mode.colorDstFactor()), mode.colorBlendOp());
          mode.setAlphaOp(NormalizeFactor(mode.alphaSrcFactor()),
                          NormalizeFactor(mode.alphaDstFactor()), mode.alphaBlendOp());
        }

        mode.normalize();

        ctx->setBlendMode(i, mode);
      }
    });
  }


  void D3D9DeviceEx::BindBlendFactor() {
    DxvkBlendConstants blendConstants;
    DecodeD3DCOLOR(
      D3DCOLOR(m_state.renderStates[D3DRS_BLENDFACTOR]),
      reinterpret_cast<float*>(&blendConstants));

    EmitCs([
      cBlendConstants = blendConstants
    ](DxvkContext* ctx) {
      ctx->setBlendConstants(cBlendConstants);
    });
  }


  void D3D9DeviceEx::BindDepthStencilState() {
    m_dirty.clr(D3D9DeviceDirtyFlag::DepthStencilState);

    auto& rs = m_state.renderStates;

    bool stencil            = rs[D3DRS_STENCILENABLE];
    bool twoSidedStencil    = stencil && rs[D3DRS_TWOSIDEDSTENCILMODE];

    DxvkDepthStencilState state = { };
    state.setDepthTest(rs[D3DRS_ZENABLE]);
    // Black Mesa's occlusion tracker draws the bounding boxes of its objects (engine/occlusionproxy) to count their
    // visible pixels. In most views that material does not write depth, in the shadow map views it does: the boxes
    // stayed in the sun's moving shadow map and cast shadows, on some frames only (sun shadows Low, bm_c2a5a).
    // What a query counts does not depend on this.
    state.setDepthWrite(rs[D3DRS_ZWRITEENABLE] && m_bmvrOcclusionQuery == nullptr);
    state.setStencilTest(stencil);
    state.setDepthCompareOp(DecodeCompareOp(D3DCMPFUNC(rs[D3DRS_ZFUNC])));

    DxvkStencilOp frontOp = { };

    if (stencil) {
      frontOp.setFailOp(DecodeStencilOp(D3DSTENCILOP(rs[D3DRS_STENCILFAIL])));
      frontOp.setPassOp(DecodeStencilOp(D3DSTENCILOP(rs[D3DRS_STENCILPASS])));
      frontOp.setDepthFailOp(DecodeStencilOp(D3DSTENCILOP(rs[D3DRS_STENCILZFAIL])));
      frontOp.setCompareOp(DecodeCompareOp(D3DCMPFUNC(rs[D3DRS_STENCILFUNC])));
      frontOp.setCompareMask(rs[D3DRS_STENCILMASK]);
      frontOp.setWriteMask(rs[D3DRS_STENCILWRITEMASK]);
    }

    DxvkStencilOp backOp = frontOp;

    if (twoSidedStencil) {
      backOp.setFailOp(DecodeStencilOp(D3DSTENCILOP(rs[D3DRS_CCW_STENCILFAIL])));
      backOp.setPassOp(DecodeStencilOp(D3DSTENCILOP(rs[D3DRS_CCW_STENCILPASS])));
      backOp.setDepthFailOp(DecodeStencilOp(D3DSTENCILOP(rs[D3DRS_CCW_STENCILZFAIL])));
      backOp.setCompareOp(DecodeCompareOp(D3DCMPFUNC(rs[D3DRS_CCW_STENCILFUNC])));
      backOp.setCompareMask(rs[D3DRS_STENCILMASK]);
      backOp.setWriteMask(rs[D3DRS_STENCILWRITEMASK]);
    }

    state.setStencilOpFront(frontOp);
    state.setStencilOpBack(backOp);

    EmitCs([
      cState = state
    ] (DxvkContext* ctx) mutable {
      cState.normalize();

      ctx->setDepthStencilState(cState);
    });
  }


  void D3D9DeviceEx::BindRasterizerState() {
    m_dirty.clr(D3D9DeviceDirtyFlag::RasterizerState);

    auto& rs = m_state.renderStates;

    DxvkRasterizerState state = { };
    state.setCullMode(DecodeCullMode(D3DCULL(rs[D3DRS_CULLMODE])));
    state.setDepthClip(true);
    state.setFrontFace(VK_FRONT_FACE_CLOCKWISE);
    state.setPolygonMode(DecodeFillMode(D3DFILLMODE(rs[D3DRS_FILLMODE])));
    state.setFlatShading(m_state.renderStates[D3DRS_SHADEMODE] == D3DSHADE_FLAT);
    state.setSampleCount((m_bmvrMsRaster || m_state.renderStates[D3DRS_MULTISAMPLEANTIALIAS])
      ? VkSampleCountFlags(0u)
      : VkSampleCountFlags(VK_SAMPLE_COUNT_1_BIT));

    EmitCs([
      cState  = state
    ](DxvkContext* ctx) {
      ctx->setRasterizerState(cState);
    });
  }


  void D3D9DeviceEx::BindDepthBias() {
    m_dirty.clr(D3D9DeviceDirtyFlag::DepthBias);

    auto& rs = m_state.renderStates;

    float depthBias            = bit::cast<float>(rs[D3DRS_DEPTHBIAS]) * m_depthBiasScale;
    float slopeScaledDepthBias = bit::cast<float>(rs[D3DRS_SLOPESCALEDEPTHBIAS]);

    DxvkDepthBias biases;
    biases.depthBiasConstant = depthBias;
    biases.depthBiasSlope    = slopeScaledDepthBias;
    biases.depthBiasClamp    = 0.0f;

    EmitCs([
      cBiases = biases
    ](DxvkContext* ctx) {
      ctx->setDepthBias(cBiases);
    });
  }


  uint32_t D3D9DeviceEx::GetAlphaTestPrecision() {
    if (m_state.renderTargets[0] == nullptr)
      return 0;

    D3D9Format format = m_state.renderTargets[0]->GetCommonTexture()->Desc()->Format;

    switch (format) {
      case D3D9Format::A2B10G10R10:
      case D3D9Format::A2R10G10B10:
      case D3D9Format::A2W10V10U10:
      case D3D9Format::A2B10G10R10_XR_BIAS:
        return 0x2; /* 10 bit */

      case D3D9Format::R16F:
      case D3D9Format::G16R16F:
      case D3D9Format::A16B16G16R16F:
        return 0x7; /* 15 bit */

      case D3D9Format::G16R16:
      case D3D9Format::A16B16G16R16:
      case D3D9Format::V16U16:
      case D3D9Format::L16:
      case D3D9Format::Q16W16V16U16:
        return 0x8; /* 16 bit */

      case D3D9Format::R32F:
      case D3D9Format::G32R32F:
      case D3D9Format::A32B32G32R32F:
        return 0xF; /* float */

      default:
        return 0x0; /* 8 bit */
    }
  }


  void D3D9DeviceEx::BindAlphaTestState() {
    m_dirty.clr(D3D9DeviceDirtyFlag::AlphaTestState);

    auto& rs = m_state.renderStates;

    VkCompareOp alphaOp = m_alphaTestEnabled
      ? DecodeCompareOp(D3DCMPFUNC(rs[D3DRS_ALPHAFUNC]))
      : VK_COMPARE_OP_ALWAYS;

    uint32_t precision = alphaOp != VK_COMPARE_OP_ALWAYS
      ? GetAlphaTestPrecision()
      : 0u;

    UpdateAlphaTestSpec(alphaOp, precision);

    // BMVR AlphaToCoverage: the alpha test became coverage. Sharpen the
    // shader's alpha around the reference first (alpha - ref) / fwidth(alpha)
    // + 0.5, so only the cut-out edge gets partial coverage; with the raw
    // texture alpha whole leaves went thin and dithered.
    const bool sharpen = m_atocEnabled && bmvr::g_AlphaToCoverage && rs[D3DRS_ALPHATESTENABLE] != 0;
    if (m_specInfo.set<SpecBmvrAlphaSharpen>(sharpen ? 1u : 0u))
      m_dirty.set(D3D9DeviceDirtyFlag::SpecializationEntries);
  }


  void D3D9DeviceEx::BindDepthStencilReference() {
    auto& rs = m_state.renderStates;

    uint32_t ref = uint32_t(rs[D3DRS_STENCILREF]) & 0xff;

    EmitCs([cRef = ref] (DxvkContext* ctx) {
      ctx->setStencilReference(cRef);
    });
  }


  void D3D9DeviceEx::BindSampler(DWORD Sampler) {
    auto samplerInfo = RemapStateSamplerShader(Sampler);

    const uint32_t slot = computeResourceSlotId(
      samplerInfo.first, DxsoBindingType::Image,
      samplerInfo.second);

    m_samplerBindCount++;

    const D3D9CommonTexture* tex = GetCommonTexture(m_state.textures[Sampler]);

    const bool srgb = m_state.samplerStates[Sampler][D3DSAMP_SRGBTEXTURE] & 0x1;

    Rc<DxvkImageView> imageView;

    if (tex && SamplerUsesBorderColor(Sampler))
      imageView = tex->GetSampleView(srgb);

    EmitCs([this,
      cSlot       = slot,
      cState      = D3D9SamplerInfo(m_state.samplerStates[Sampler]),
      cIsCube     = tex && tex->IsCube(),
      cIsMultiMip = tex && (tex->Desc()->MipLevels > 1u),
      cIsDepth    = bool(m_textureSlotTracking.depth & (1u << Sampler)),
      cView       = std::move(imageView),
      cBindId     = m_samplerBindCount,
      cBmvrBias   = m_bmvrLodBias
    ] (DxvkContext* ctx) {
      DxvkSamplerKey key = { };

      key.setFilter(
        DecodeFilter(cState.minFilter),
        DecodeFilter(cState.magFilter),
        DecodeMipFilter(cState.mipFilter));

      if (cIsCube) {
        key.setAddressModes(
          VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
          VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
          VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);

        key.setLegacyCubeFilter(!m_d3d9Options.seamlessCubes);
      } else {
        key.setAddressModes(
          DecodeAddressMode(cState.addressU),
          DecodeAddressMode(cState.addressV),
          DecodeAddressMode(cState.addressW));
      }

      key.setDepthCompare(cIsDepth, VK_COMPARE_OP_LESS_OR_EQUAL);

      if (cState.mipFilter) {
        // Anisotropic filtering doesn't make any sense with only one mip
        uint32_t anisotropy = cState.maxAnisotropy;

        if (cState.minFilter != D3DTEXF_ANISOTROPIC)
          anisotropy = 0u;

        // Forcing anisotropic filtering doesn't make any sense with only one mip
        if (m_d3d9Options.samplerAnisotropy != -1 && cIsMultiMip && cState.minFilter > D3DTEXF_POINT)
          anisotropy = m_d3d9Options.samplerAnisotropy;

        key.setAniso(anisotropy);

        float lodBias = cState.mipLodBias;
        lodBias += m_d3d9Options.samplerLodBias;
        lodBias += cBmvrBias;   // no effect on single-level textures

        if (m_d3d9Options.clampNegativeLodBias)
          lodBias = std::max(lodBias, 0.0f);

        key.setLodRange(float(cState.maxMipLevel), 16.0f, lodBias);
      }

      if (key.u.p.hasBorder) {
        DecodeD3DCOLOR(cState.borderColor, key.borderColor.float32);

        if (cView)
          key.setViewProperties(cView->info().unpackSwizzle(), cView->info().format);
      }

      VkShaderStageFlags stage = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
      ctx->bindResourceSampler(stage, cSlot, m_dxvkDevice->createSampler(key));

      // Let the main thread know about current sampler stats
      uint64_t liveCount = m_dxvkDevice->getSamplerStats().liveCount;
      m_lastSamplerStats.store(liveCount | (cBindId << SamplerCountBits), std::memory_order_relaxed);
    });
  }


  void D3D9DeviceEx::BmvrApplyHl2vrMsaa(D3D9_COMMON_TEXTURE_DESC& desc) {
    if (!bmvr::g_MsaaAllowed || !bmvr::Hl2vrMsaaScope::Active())
      return;
    const uint32_t samples = bmvr::NormalizeMsaa(static_cast<int>(bmvr::g_Msaa));
    if (samples < 2)
      return;
    const uint32_t wantW = bmvr::Hl2vrMsaaScope::Width();
    const uint32_t wantH = bmvr::Hl2vrMsaaScope::Height();
    if (wantW != 0 && (desc.Width != wantW || desc.Height != wantH))
      return;
    const bool renderable = (desc.Usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0
      || desc.IsAttachmentOnly;
    if (!renderable)
      return;
    if (desc.IsLockable || desc.Pool == D3DPOOL_SYSTEMMEM || desc.Pool == D3DPOOL_SCRATCH)
      return;
    if (desc.MipLevels != 1)
      return;
    const D3DMULTISAMPLE_TYPE ms = MapToMultisampleType(static_cast<int>(samples));
    if (ms == D3DMULTISAMPLE_NONE)
      return;
    VkSampleCountFlagBits sampleCount = VK_SAMPLE_COUNT_1_BIT;
    if (FAILED(DecodeMultiSampleType(m_dxvkDevice, ms, 0, &sampleCount))
        || sampleCount == VK_SAMPLE_COUNT_1_BIT)
      return;
    desc.MultiSample = ms;
    desc.MultisampleQuality = 0;
  }


  void D3D9DeviceEx::BmvrNoteMsaaAttachmentsWritten() {
    auto note = [](D3D9Surface* surf) {
      if (!surf)
        return;
      D3D9CommonTexture* tex = surf->GetCommonTexture();
      if (!tex || tex->Desc()->MultiSample == D3DMULTISAMPLE_NONE || tex->BmvrRetired())
        return;
      if (!tex->MsaaNeedsResolve())
        ++g_bmvrMsaaStats.dirtyMarks;
      tex->MarkMsaaDirty();
    };
    // Only colour targets this draw really writes: glow visibility queries and
    // depth/stencil-only passes into the eye left it "dirty", so every later
    // copy resolved all samples again.
    const auto& psMasks = PSShaderMasks();
    for (uint32_t i = 0; i < m_state.renderTargets.size(); i++) {
      if ((psMasks.rtMask & (1u << i)) == 0 || m_state.renderStates[ColorWriteIndex(i)] == 0)
        continue;
      note(m_state.renderTargets[i].ptr());
    }
    // Depth is only resolved when sampled; keep marking it on every draw.
    if (m_state.depthStencil != nullptr) {
      D3D9CommonTexture* ds = m_state.depthStencil->GetCommonTexture();
      if (ds && ds->Desc()->MultiSample != D3DMULTISAMPLE_NONE)
        ds->MarkMsaaDirty();
    }
  }


  void D3D9DeviceEx::BmvrResolvePendingDepth() {
    D3D9Surface* dsSurf = m_state.depthStencil.ptr();
    D3D9CommonTexture* ds = dsSurf ? dsSurf->GetCommonTexture() : nullptr;
    if (!ds || !ds->BmvrDepthPending())
      return;
    ds->BmvrSetDepthPending(false);
    BmvrResolveMsaaForSample(ds, true);
    ++g_bmvrMsaaStats.depthResolves;
  }


  void D3D9DeviceEx::BmvrResolveMsaaForSample(D3D9CommonTexture* tex, bool force) {
    if (!tex || (!force && !tex->MsaaNeedsResolve()))
      return;
    if (unlikely(BmvrCopyDebtTouches(tex)))
      BmvrPayCopyDebt("MSAA resolve");
    const Rc<DxvkImage>& srcRef = tex->GetImage();
    if (srcRef == nullptr || srcRef->info().sampleCount == VK_SAMPLE_COUNT_1_BIT) {
      tex->MarkMsaaResolved();
      return;
    }
    const Rc<DxvkImage> src = srcRef;
    const Rc<DxvkImage> dst = tex->GetResolveImage();
    const DxvkFormatInfo* fmt = lookupFormatInfo(src->info().format);
    const bool depth = tex->IsDepthStencil();
    VkImageAspectFlags aspects = fmt ? fmt->aspectMask : VK_IMAGE_ASPECT_COLOR_BIT;
    if (!depth)
      aspects &= VK_IMAGE_ASPECT_COLOR_BIT;

    VkImageResolve region = { };
    region.srcSubresource.aspectMask = aspects;
    region.srcSubresource.mipLevel = 0;
    region.srcSubresource.baseArrayLayer = 0;
    region.srcSubresource.layerCount = std::max(src->info().numLayers, 1u);
    region.dstSubresource = region.srcSubresource;
    region.srcOffset = VkOffset3D { 0, 0, 0 };
    region.dstOffset = VkOffset3D { 0, 0, 0 };
    region.extent = src->mipLevelExtent(0);

    const VkFormat format = src->info().format;
    const VkResolveModeFlagBits mode = depth
      ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT
      : VK_RESOLVE_MODE_AVERAGE_BIT;
    EmitCs([
      cDst = dst,
      cSrc = src,
      cRegion = region,
      cFormat = format,
      cMode = mode
    ] (DxvkContext* ctx) {
      ctx->resolveImage(cDst, cSrc, cRegion, cFormat, cMode, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT);
    });
    tex->MarkMsaaResolved();
    ++g_bmvrMsaaStats.sampleResolves;
    g_bmvrMsaaStats.pixels += uint64_t(region.extent.width) * region.extent.height;
    BmvrMsaaStatsTick();
  }


  void D3D9DeviceEx::BindTexture(DWORD StateSampler) {
    auto shaderSampler = RemapStateSamplerShader(StateSampler);

    uint32_t slot = computeResourceSlotId(shaderSampler.first,
      DxsoBindingType::Image, uint32_t(shaderSampler.second));

    const bool srgb =
      m_state.samplerStates[StateSampler][D3DSAMP_SRGBTEXTURE] & 0x1;

    D3D9CommonTexture* commonTex =
      GetCommonTexture(m_state.textures[StateSampler]);

    const bool msaa = commonTex != nullptr
      && commonTex->Desc()->MultiSample != D3DMULTISAMPLE_NONE;
    if (msaa) {
      if (commonTex->MsaaNeedsResolve())
        ++g_bmvrMsaaStats.bindResolves;
      BmvrResolveMsaaForSample(commonTex);
    }

    Rc<DxvkImageView> imageView = msaa
      ? commonTex->GetResolveSampleView(srgb)
      : commonTex->GetSampleView(srgb);

    EmitCs([
      cSlot = slot,
      cImageView = std::move(imageView)
    ](DxvkContext* ctx) mutable {
      VkShaderStageFlags stage = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
      ctx->bindResourceImageView(stage, cSlot, std::move(cImageView));
    });
  }


  void D3D9DeviceEx::UnbindTextures(uint32_t mask) {
    EmitCs([
      cMask = mask
    ](DxvkContext* ctx) {
      for (uint32_t i : bit::BitMask(cMask)) {
        auto shaderSampler = RemapStateSamplerShader(i);

        uint32_t slot = computeResourceSlotId(shaderSampler.first,
          DxsoBindingType::Image, uint32_t(shaderSampler.second));

        VkShaderStageFlags stage = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        ctx->bindResourceImageView(stage, slot, nullptr);
      }
    });
  }


  void D3D9DeviceEx::UndirtySamplers(uint32_t mask) {
    EnsureSamplerLimit();

    for (uint32_t i : bit::BitMask(mask))
      BindSampler(i);

    m_textureSlotTracking.samplerStateDirty &= ~mask;
  }


  void D3D9DeviceEx::UndirtyTextures(uint32_t usedMask) {
    const uint32_t activeMask   = usedMask &  (m_textureSlotTracking.bound & ~m_textureSlotTracking.mismatchingTextureType);
    const uint32_t inactiveMask = usedMask & (~m_textureSlotTracking.bound | m_textureSlotTracking.mismatchingTextureType);

    for (uint32_t i : bit::BitMask(activeMask))
      BindTexture(i);

    if (inactiveMask)
      UnbindTextures(inactiveMask);

    m_textureSlotTracking.textureDirty &= ~usedMask;
  }

  void D3D9DeviceEx::MarkTextureBindingDirty(IDirect3DBaseTexture9* texture) {
    D3D9DeviceLock lock = LockDevice();

    for (uint32_t i : bit::BitMask(m_textureSlotTracking.bound)) {
      if (m_state.textures[i] == texture)
        m_textureSlotTracking.textureDirty |= 1u << i;
    }
  }

  bool D3D9DeviceEx::SamplerUsesBorderColor(DWORD Sampler) const {
    const auto& sampler = m_state.samplerStates[Sampler];

    return sampler[D3DSAMP_ADDRESSU] == D3DTADDRESS_BORDER
        || sampler[D3DSAMP_ADDRESSV] == D3DTADDRESS_BORDER
        || sampler[D3DSAMP_ADDRESSW] == D3DTADDRESS_BORDER;
  }


  D3D9DrawInfo D3D9DeviceEx::GenerateDrawInfo(
          D3DPRIMITIVETYPE PrimitiveType,
          UINT             PrimitiveCount,
          UINT             InstanceCount) {
    D3D9DrawInfo drawInfo;
    drawInfo.vertexCount = GetVertexCount(PrimitiveType, PrimitiveCount);
    drawInfo.instanceCount = (m_iaState.streamsInstanced & m_iaState.streamsUsed)
      ? InstanceCount
      : 1u;
    return drawInfo;
  }


  uint32_t D3D9DeviceEx::GetInstanceCount() const {
    return std::max(m_state.streamFreq[0] & 0x7FFFFFu, 1u);
  }


  void D3D9DeviceEx::PrepareDraw(D3DPRIMITIVETYPE PrimitiveType, bool UploadVBOs, bool UploadIBO) {
    if (unlikely(m_bmvrDebtEye != nullptr))
      BmvrCopyDebtCheckDraw();

    if (unlikely(m_state.depthStencil != nullptr
        && (m_state.renderStates[D3DRS_ZENABLE] || m_state.renderStates[D3DRS_STENCILENABLE])
        && m_state.depthStencil->GetCommonTexture()->BmvrDepthPending()))
      BmvrResolvePendingDepth();

    if (unlikely(m_textureSlotTracking.unresolvableHazardRT != 0 || m_textureSlotTracking.unresolvableHazardDS != 0))
      EmitFeedbackLoopBarriers();

    if (likely(UploadVBOs)) {
      const uint32_t usedBuffersMask = m_state.vertexDecl != nullptr ? m_state.vertexDecl->GetStreamMask() : ~0u;
      const uint32_t buffersToUpload = m_vbSlotTracking.needsUpload & usedBuffersMask;
      for (uint32_t bufferIdx : bit::BitMask(buffersToUpload)) {
        auto* vbo = GetCommonBuffer(m_state.vertexBuffers[bufferIdx].vertexBuffer);
        if (likely(vbo != nullptr && vbo->NeedsUpload()))
          FlushBuffer(vbo);
      }
      m_vbSlotTracking.needsUpload &= ~buffersToUpload;
    }

    const uint32_t usedSamplerMask = PSShaderMasks().samplerMask | VSShaderMasks().samplerMask;
    const uint32_t usedTextureMask = m_textureSlotTracking.bound & usedSamplerMask;

    const uint32_t texturesToUpload = m_textureSlotTracking.needsUpload & usedTextureMask;
    if (unlikely(texturesToUpload != 0))
      UploadManagedTextures(texturesToUpload);

    const uint32_t texturesToGen = m_textureSlotTracking.needsMipGen & usedTextureMask;
    if (unlikely(texturesToGen != 0))
      GenerateTextureMips(texturesToGen);

    auto* ibo = GetCommonBuffer(m_state.indices);
    if (unlikely(UploadIBO && ibo != nullptr && ibo->NeedsUpload()))
      FlushBuffer(ibo);

    UpdateFog();

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::Framebuffer)))
      BindFramebuffer();

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::ViewportScissor)))
      BindViewportAndScissor();

    // BMVR LodBias (VR panel): mipmapped textures sample a little blurrier in
    // the 3D views (eyes, water reflection/refraction: RT0 taller than the
    // 1080 window/HUD), calming texture shimmer. Menus, HUD and the window
    // keep the stock bias. A change rebinds every sampler.
    {
      float bias = 0.0f;
      if (bmvr::g_LodBias != 0.0f) {
        const D3D9CommonTexture* rt0 = GetCommonTexture(m_state.renderTargets[0].ptr());
        if (rt0 != nullptr && rt0->Desc()->Height > 1100u)
          bias = bmvr::g_LodBias;
      }
      if (unlikely(bias != m_bmvrLodBias)) {
        m_bmvrLodBias = bias;
        m_textureSlotTracking.samplerStateDirty = ~0u;
      }
    }

    const uint32_t activeDirtySamplers = m_textureSlotTracking.samplerStateDirty & usedTextureMask;
    if (unlikely(activeDirtySamplers))
      UndirtySamplers(activeDirtySamplers);

    const uint32_t usedDirtyTextures = m_textureSlotTracking.textureDirty & usedSamplerMask;
    if (likely(usedDirtyTextures))
      UndirtyTextures(usedDirtyTextures);

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::BlendState)))
      BindBlendState();

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::DepthStencilState)))
      BindDepthStencilState();

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::RasterizerState)))
      BindRasterizerState();

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::DepthBias)))
      BindDepthBias();

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::MultiSampleState)))
      BindMultiSampleState();

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::AlphaTestState)))
      BindAlphaTestState();

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::ClipPlanes)))
      UpdateClipPlanes();

    UpdatePointMode(PrimitiveType == D3DPT_POINTLIST);

    if (likely(UseProgrammableVS())) {
      if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::ProgVertexShader))) {
        m_dirty.set(D3D9DeviceDirtyFlag::InputLayout);

        BindShader<DxsoProgramType::VertexShader>(
          GetCommonShader(m_state.vertexShader));
      }
      UploadConstants<DxsoProgramTypes::VertexShader>();

      if (likely(!CanSWVP())) {
        UpdateVertexBoolSpec(
          m_state.vsConsts->bConsts[0] &
          m_consts[DxsoProgramType::VertexShader].meta.boolConstantMask);
      } else
        UpdateVertexBoolSpec(0);
    }
    else {
      UpdateVertexBoolSpec(0);
      UpdateFixedFunctionVS();
    }

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::InputLayout)))
      BindInputLayout();

    if (likely(UseProgrammablePS())) {
      UploadConstants<DxsoProgramTypes::PixelShader>();

      const uint32_t psTextureMask = usedTextureMask & ((1u << caps::MaxTexturesPS) - 1u);
      const uint32_t fetch4        = m_textureSlotTracking.fetch4    & psTextureMask;
      const uint32_t projected     = m_textureSlotTracking.projected & psTextureMask;

      const auto& programInfo = GetCommonShader(m_state.pixelShader)->GetInfo();

      if (programInfo.majorVersion() >= 2)
        UpdatePixelShaderSamplerSpec(m_d3d9Options.forceSamplerTypeSpecConstants ? m_textureSlotTracking.textureType : 0u, 0u, fetch4);
      else
        UpdatePixelShaderSamplerSpec(m_textureSlotTracking.textureType, programInfo.minorVersion() >= 4 ? 0u : projected, fetch4); // For implicit samplers...

      UpdatePixelBoolSpec(
        m_state.psConsts->bConsts[0] &
        m_consts[DxsoProgramType::PixelShader].meta.boolConstantMask);
    }
    else {
      UpdatePixelBoolSpec(0);
      UpdatePixelShaderSamplerSpec(0u, 0u, 0u);

      UpdateFixedFunctionPS();
    }

    const uint32_t nullTextureMask = usedSamplerMask & ~usedTextureMask;
    const uint32_t depthTextureMask = m_textureSlotTracking.depth & usedTextureMask;
    const uint32_t drefClampMask = m_textureSlotTracking.drefClamp & depthTextureMask;
    UpdateCommonSamplerSpec(nullTextureMask, depthTextureMask, drefClampMask);

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::SharedPixelShaderData))) {
      m_dirty.clr(D3D9DeviceDirtyFlag::SharedPixelShaderData);

      auto mapPtr = m_psShared.AllocSlice();
      D3D9SharedPS* data = reinterpret_cast<D3D9SharedPS*>(mapPtr);

      for (uint32_t i = 0; i < caps::TextureStageCount; i++) {
        DecodeD3DCOLOR(D3DCOLOR(m_state.textureStages[i][DXVK_TSS_CONSTANT]), data->Stages[i].Constant);

        // Flip major-ness so we can get away with a nice easy
        // dot in the shader without complex access
        data->Stages[i].BumpEnvMat[0][0] = bit::cast<float>(m_state.textureStages[i][DXVK_TSS_BUMPENVMAT00]);
        data->Stages[i].BumpEnvMat[1][0] = bit::cast<float>(m_state.textureStages[i][DXVK_TSS_BUMPENVMAT01]);
        data->Stages[i].BumpEnvMat[0][1] = bit::cast<float>(m_state.textureStages[i][DXVK_TSS_BUMPENVMAT10]);
        data->Stages[i].BumpEnvMat[1][1] = bit::cast<float>(m_state.textureStages[i][DXVK_TSS_BUMPENVMAT11]);

        data->Stages[i].BumpEnvLScale    = bit::cast<float>(m_state.textureStages[i][DXVK_TSS_BUMPENVLSCALE]);
        data->Stages[i].BumpEnvLOffset   = bit::cast<float>(m_state.textureStages[i][DXVK_TSS_BUMPENVLOFFSET]);
      }
    }

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::DepthBounds))) {
      m_dirty.clr(D3D9DeviceDirtyFlag::DepthBounds);

      DxvkDepthBounds db = { };
      db.minDepthBounds = 0.0f;
      db.maxDepthBounds = 1.0f;

      if (m_nvdbEnabled) {
        db.minDepthBounds = std::clamp(bit::cast<float>(m_state.renderStates[D3DRS_ADAPTIVETESS_Z]), 0.0f, 1.0f);
        db.maxDepthBounds = std::clamp(bit::cast<float>(m_state.renderStates[D3DRS_ADAPTIVETESS_W]), 0.0f, 1.0f);

        if (db.maxDepthBounds < db.minDepthBounds) {
          db.minDepthBounds = 0.0f;
          db.maxDepthBounds = 1.0f;
        }
      }

      EmitCs([
        cDepthBounds = db
      ] (DxvkContext* ctx) {
        ctx->setDepthBounds(cDepthBounds);
      });
    }

    BindSpecConstants();

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::VertexBuffers) && UploadVBOs)) {
      for (uint32_t i = 0; i < caps::MaxStreams; i++) {
        const D3D9VBO& vbo = m_state.vertexBuffers[i];
        BindVertexBuffer(i, vbo.vertexBuffer.ptr(),
          vbo.offset, vbo.length, vbo.stride);
      }
      m_dirty.clr(D3D9DeviceDirtyFlag::VertexBuffers);
    }

    if (unlikely(m_dirty.test(D3D9DeviceDirtyFlag::IndexBuffer) && UploadIBO)) {
      BindIndices();
      m_dirty.clr(D3D9DeviceDirtyFlag::IndexBuffer);
    }
  }


  void D3D9DeviceEx::EnsureSamplerLimit() {
    constexpr uint32_t MaxSamplerCount = DxvkSamplerPool::MaxSamplerCount - SamplerCount;

    // Maximum possible number of live samplers we can have
    // since last reading back from the CS thread.
    if (likely(m_lastSamplerLiveCount + m_samplerBindCount - m_lastSamplerBindCount <= MaxSamplerCount))
      return;

    // Update current stats from CS thread and check again. We
    // don't want to do this every time due to potential cache
    // thrashing.
    uint64_t lastStats = m_lastSamplerStats.load(std::memory_order_relaxed);
    m_lastSamplerLiveCount = lastStats & SamplerCountMask;
    m_lastSamplerBindCount = lastStats >> SamplerCountBits;

    if (likely(m_lastSamplerLiveCount + m_samplerBindCount - m_lastSamplerBindCount <= MaxSamplerCount))
      return;

    // If we have a large number of sampler updates in flight, wait for
    // the CS thread to complete some and re-evaluate. We should not hit
    // this path under normal gameplay conditions.
    ConsiderFlush(GpuFlushType::ImplicitSynchronization);

    uint64_t sequenceNumber = m_csThread.lastSequenceNumber();

    while (++sequenceNumber <= GetCurrentSequenceNumber()) {
      SynchronizeCsThread(sequenceNumber);

      uint64_t lastStats = m_lastSamplerStats.load(std::memory_order_relaxed);
      m_lastSamplerLiveCount = lastStats & SamplerCountMask;
      m_lastSamplerBindCount = lastStats >> SamplerCountBits;

      if (m_lastSamplerLiveCount + m_samplerBindCount - m_lastSamplerBindCount <= MaxSamplerCount)
        return;
    }

    // If we end up here, the game somehow managed to queue up so
    // many samplers that we need to wait for the GPU to free some.
    // We should absolutely never hit this path in the real world.
    Logger::warn("Sampler pool exhausted, synchronizing with GPU.");

    Flush();
    SynchronizeCsThread(DxvkCsThread::SynchronizeAll);

    uint64_t submissionId = m_submissionFence->value();

    while (++submissionId <= m_submissionId) {
      m_submissionFence->wait(submissionId);

      // Need to manually update sampler stats here since we
      // might otherwise hit this path again the next time
      auto samplerStats = m_dxvkDevice->getSamplerStats();
      m_lastSamplerStats = samplerStats.liveCount | (m_samplerBindCount << SamplerCountBits);

      if (samplerStats.liveCount <= MaxSamplerCount)
        return;
    }

    // If we end up *here*, good luck.
    Logger::warn("Sampler pool exhausted, cannot create any new samplers.");
  }


  template <DxsoProgramType ShaderStage>
  void D3D9DeviceEx::BindShader(
  const D3D9CommonShader*                 pShaderModule) {
    auto shader = pShaderModule->GetShader();

    if (unlikely(shader->needsLibraryCompile()))
      m_dxvkDevice->requestCompileShader(shader);

    EmitCs([
      cShader = std::move(shader)
    ] (DxvkContext* ctx) mutable {
      constexpr VkShaderStageFlagBits stage = GetShaderStage(ShaderStage);
      ctx->bindShader<stage>(std::move(cShader));
    });
  }


  void D3D9DeviceEx::BindInputLayout() {
    m_dirty.clr(D3D9DeviceDirtyFlag::InputLayout);

    if (m_state.vertexDecl == nullptr) {
      EmitCs([&cIaState = m_iaState] (DxvkContext* ctx) {
        cIaState.streamsUsed = 0;
        ctx->setInputLayout(0, nullptr, 0, nullptr);
      });
    }
    else {
      std::array<uint32_t, caps::MaxStreams> streamFreq;

      for (uint32_t i = 0; i < caps::MaxStreams; i++)
        streamFreq[i] = m_state.streamFreq[i];

      Com<D3D9VertexDecl,   false> vertexDecl = m_state.vertexDecl;
      Com<D3D9VertexShader, false> vertexShader;

      if (UseProgrammableVS())
        vertexShader = m_state.vertexShader;

      EmitCs([
        &cIaState         = m_iaState,
        cVertexDecl       = std::move(vertexDecl),
        cVertexShader     = std::move(vertexShader),
        cStreamsInstanced = m_vbSlotTracking.instanced,
        cStreamFreq       = streamFreq
      ] (DxvkContext* ctx) {
        cIaState.streamsInstanced = cStreamsInstanced;
        cIaState.streamsUsed      = 0;

        const auto& elements = cVertexDecl->GetElements();

        std::array<DxvkVertexInput, 2 * caps::InputRegisterCount> attrList = { };
        std::array<DxvkVertexInput, 2 * caps::InputRegisterCount> bindList = { };
        std::array<uint32_t, 2 * caps::InputRegisterCount> vertexSizes = { };

        uint32_t attrMask = 0;
        uint32_t bindMask = 0;

        const auto& isgn = cVertexShader != nullptr
          ? GetCommonShader(cVertexShader)->GetIsgn()
          : GetFixedFunctionIsgn();

        for (uint32_t i = 0; i < isgn.elemCount; i++) {
          const auto& decl = isgn.elems[i];

          DxvkVertexAttribute attrib = { };
          attrib.location = i;
          attrib.binding  = NullStreamIdx;
          attrib.format   = VK_FORMAT_R32G32B32A32_SFLOAT;
          attrib.offset   = 0;

          for (const auto& element : elements) {
            DxsoSemantic elementSemantic = { static_cast<DxsoUsage>(element.Usage), element.UsageIndex };
            if (elementSemantic.usage == DxsoUsage::PositionT)
              elementSemantic.usage = DxsoUsage::Position;

            if (elementSemantic == decl.semantic) {
              attrib.binding = uint32_t(element.Stream);
              attrib.format  = DecodeDecltype(D3DDECLTYPE(element.Type));
              attrib.offset  = element.Offset;

              cIaState.streamsUsed |= 1u << attrib.binding;
              break;
            }
          }

          attrList[i] = DxvkVertexInput(attrib);

          vertexSizes[attrib.binding] = std::max(vertexSizes[attrib.binding],
            uint32_t(attrib.offset + lookupFormatInfo(attrib.format)->elementSize));

          DxvkVertexBinding binding = { };
          binding.binding = attrib.binding;
          binding.extent = vertexSizes[attrib.binding];

          uint32_t instanceData = cStreamFreq[binding.binding % caps::MaxStreams];
          if (instanceData & D3DSTREAMSOURCE_INSTANCEDATA) {
            binding.divisor = instanceData & 0x7FFFFF; // Remove instance packed-in flags in the data.
            binding.inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;
          }
          else {
            binding.divisor = 0u;
            binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
          }

          bindList[binding.binding] = DxvkVertexInput(binding);

          attrMask |= 1u << i;
          bindMask |= 1u << binding.binding;
        }

        // Compact the attribute and binding lists to filter
        // out attributes and bindings not used by the shader
        uint32_t attrCount = CompactSparseList(attrList.data(), attrMask);
        uint32_t bindCount = CompactSparseList(bindList.data(), bindMask);

        ctx->setInputLayout(
          attrCount, attrList.data(),
          bindCount, bindList.data());
      });
    }
  }


  void D3D9DeviceEx::BindVertexBuffer(
        UINT                              Slot,
        D3D9VertexBuffer*                 pBuffer,
        UINT                              Offset,
        UINT                              Length,
        UINT                              Stride) {
    if (likely(pBuffer)) {
      Offset = std::min(Offset, Length);

      EmitCs([
        cSlotId       = Slot,
        cBuffer       = pBuffer->GetCommonBuffer()->GetBuffer<D3D9_COMMON_BUFFER_TYPE_REAL>(),
        cOffset       = Offset,
        cLength       = Length - Offset,
        cStride       = Stride
      ] (DxvkContext* ctx) mutable {
        DxvkBufferSlice slice(std::move(cBuffer), cOffset, cLength);
        ctx->bindVertexBuffer(cSlotId, std::move(slice), cStride);
      });
    } else {
      EmitCs([cSlotId = Slot] (DxvkContext* ctx) mutable {
        ctx->bindVertexBuffer(cSlotId, DxvkBufferSlice(), 0);
      });
    }
  }


  void D3D9DeviceEx::BindVertexBufferRange(
          UINT                              Slot,
          UINT                              Offset,
          UINT                              Length,
          UINT                              Stride) {
    // Fast path for when only the offset of an already bound
    // buffer changes to avoid ref-counting overhead.
    Offset = std::min(Offset, Length);

    EmitCs([
      cSlotId       = Slot,
      cOffset       = Offset,
      cLength       = Length - Offset,
      cStride       = Stride
    ] (DxvkContext* ctx) {
      ctx->bindVertexBufferRange(cSlotId, cOffset, cLength, cStride);
    });
  }


  void D3D9DeviceEx::BindIndices() {
    if (likely(m_state.indices)) {
      D3D9CommonBuffer* buffer = m_state.indices->GetCommonBuffer();
      VkIndexType indexType = DecodeIndexType(buffer->Desc()->Format);

      EmitCs([
        cBufferSlice = buffer->GetBufferSlice<D3D9_COMMON_BUFFER_TYPE_REAL>(),
        cIndexType   = indexType
      ](DxvkContext* ctx) mutable {
        ctx->bindIndexBuffer(std::move(cBufferSlice), cIndexType);
      });
    } else {
      EmitCs([] (DxvkContext* ctx) {
        ctx->bindIndexBuffer(DxvkBufferSlice(), VK_INDEX_TYPE_UINT32);
      });
    }
  }


  void D3D9DeviceEx::Begin(D3D9Query* pQuery) {
    D3D9DeviceLock lock = LockDevice();

    if (pQuery->GetType() == D3DQUERYTYPE_OCCLUSION)
      BmvrSetOcclusionQuery(pQuery);

    EmitCs([cQuery = Com<D3D9Query, false>(pQuery)](DxvkContext* ctx) {
      cQuery->Begin(ctx);
    });
  }


  void D3D9DeviceEx::BmvrSetOcclusionQuery(const D3D9Query* pQuery) {
    m_bmvrOcclusionQuery = pQuery;
    if (m_state.renderStates[D3DRS_ZWRITEENABLE])
      m_dirty.set(D3D9DeviceDirtyFlag::DepthStencilState);
  }


  // BMVR hidden water (HiddenWaterNoReflection). The game draws the water first, into an empty eye depth, so a query
  // round that draw counts water behind rocks too. The eye's G-buffer is complete by then and has the whole world's
  // depth: the same draw is repeated against it without writing anything, inside an occlusion query. Water of the 3D
  // skybox is drawn before the G-buffer of its eye: that draw is kept and repeated when the G-buffer is done, at the
  // far plane, so it counts where no world is in front. (Not against the other eye's G-buffer: the eyes' projections
  // differ.) Things missing from the G-buffer only make more water count as seen, never less.
  void D3D9DeviceEx::BmvrNoteDepthClear(DWORD flags) {
    if (likely(!(flags & D3DCLEAR_ZBUFFER)) || m_state.renderTargets[0] == nullptr || m_state.depthStencil == nullptr
     || !g_Game || !g_Game->m_VR)
      return;
    const int eye = g_Game->m_VR->PlaybackEye();
    const VkExtent2D size = m_state.renderTargets[0]->GetSurfaceExtent();
    if (eye == 0 || VR::IsWaterViewSize(size.width, size.height))   // the water views have a G-buffer of their own
      return;
    // The G-buffer is the only 1x pass that clears depth with two or more targets bound.
    if (m_state.renderTargets[1] != nullptr
     && m_state.depthStencil->GetCommonTexture()->Desc()->MultiSample == D3DMULTISAMPLE_NONE) {
      m_bmvrEyeGBuffer.rt = m_state.renderTargets[0].ptr();
      m_bmvrEyeGBuffer.ds = m_state.depthStencil.ptr();
      m_bmvrEyeGBuffer.eye = eye;
      return;
    }
    // The next pass of the same eye starts: its G-buffer is complete.
    if (m_bmvrSkyWaterCount != 0 && m_bmvrSkyWaterEye == eye && m_bmvrEyeGBuffer.eye == eye
     && m_state.depthStencil.ptr() != m_bmvrEyeGBuffer.ds.ptr())
      BmvrSkyWaterTests();
  }


  void D3D9DeviceEx::BmvrWaterTestReset() {
    m_bmvrEyeGBuffer = BmvrGBuffer();
    for (auto& w : m_bmvrSkyWater)
      w.state = nullptr;
    m_bmvrSkyWaterRestore = nullptr;
    m_bmvrSkyWaterCount = 0;
  }


  void D3D9DeviceEx::BmvrWaterTest(const BmvrWaterDraw& draw) {
    if (!bmvr::g_HiddenWaterNoReflection || !g_Game || !g_Game->m_VR || ShouldRecord())
      return;
    const int eye = g_Game->m_VR->PlaybackEye();
    if (eye == 0 || m_state.renderTargets[0] == nullptr || m_state.depthStencil == nullptr
     || m_bmvrEyeGBuffer.rt == nullptr || !m_state.renderStates[D3DRS_ZENABLE])
      return;   // no answer: the reflection stays on
    const VkExtent2D size = m_state.renderTargets[0]->GetSurfaceExtent();
    const VkExtent2D want = m_bmvrEyeGBuffer.rt->GetSurfaceExtent();
    if (size.width != want.width || size.height != want.height)
      return;   // water seen in a water view

    BmvrWaterTestPoll();
    if (m_bmvrEyeGBuffer.eye == eye) {
      BmvrWaterTestRun(draw, eye, false);
      return;
    }
    if (m_bmvrSkyWaterEye != eye) {
      m_bmvrSkyWaterEye = eye;
      m_bmvrSkyWaterCount = 0;
    }
    if (m_bmvrSkyWaterCount == m_bmvrSkyWater.size()) {
      bmvr::NoteWaterTest(bmvr::WaterTest::Untested, eye, 0);
      return;
    }
    BmvrSkyWater& kept = m_bmvrSkyWater[m_bmvrSkyWaterCount++];
    if (kept.state == nullptr) {
      m_losableResourceCounter++;
      kept.state = new D3D9StateBlock(this, D3D9StateBlockType::All);
    } else {
      kept.state->Capture();
    }
    kept.draw = draw;
  }


  void D3D9DeviceEx::BmvrSkyWaterTests() {
    if (ShouldRecord())
      return;
    if (m_bmvrSkyWaterRestore == nullptr) {
      m_losableResourceCounter++;
      m_bmvrSkyWaterRestore = new D3D9StateBlock(this, D3D9StateBlockType::All);
    } else {
      m_bmvrSkyWaterRestore->Capture();
    }
    const D3DVIEWPORT9 viewport = m_state.viewport;
    const RECT scissor = m_state.scissorRect;
    const bool reflectionBound = m_bmvrReflectionBound;
    for (uint32_t i = 0; i < m_bmvrSkyWaterCount; i++) {
      m_bmvrSkyWater[i].state->Apply();
      BmvrWaterTestRun(m_bmvrSkyWater[i].draw, m_bmvrSkyWaterEye, true);
    }
    m_bmvrSkyWaterCount = 0;
    m_bmvrSkyWaterRestore->Apply();
    m_bmvrReflectionBound = reflectionBound;
    m_state.viewport = viewport;   // SetViewport may have changed the depth range
    m_state.scissorRect = scissor;
    m_dirty.set(D3D9DeviceDirtyFlag::FFViewport);
    m_dirty.set(D3D9DeviceDirtyFlag::ViewportScissor);
  }


  void D3D9DeviceEx::BmvrWaterTestRun(const BmvrWaterDraw& draw, int eye, bool sky) {
    BmvrWaterQuery* slot = nullptr;
    for (auto& q : m_bmvrWaterQueries) {
      if (!q.pending) {
        slot = &q;
        break;
      }
    }
    if (slot == nullptr || m_bmvrOcclusionQuery != nullptr) {
      bmvr::NoteWaterTest(bmvr::WaterTest::Untested, eye, 0);
      return;
    }
    if (slot->query == nullptr)
      slot->query = new D3D9Query(this, D3DQUERYTYPE_OCCLUSION);
    slot->eye = eye;
    slot->sky = sky;

    BmvrWaterTestSaved saved;
    saved.rt = m_state.renderTargets[0].ptr();
    saved.ds = m_state.depthStencil.ptr();
    saved.viewport = m_state.viewport;
    saved.scissor = m_state.scissorRect;
    saved.colorWrite = m_state.renderStates[D3DRS_COLORWRITEENABLE];
    saved.zWrite = m_state.renderStates[D3DRS_ZWRITEENABLE];

    m_bmvrInWaterTest = true;
    SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    SetRenderTargetInternal(0, m_bmvrEyeGBuffer.rt.ptr());
    SetDepthStencilSurface(m_bmvrEyeGBuffer.ds.ptr());
    m_state.viewport = saved.viewport;
    if (sky)
      m_state.viewport.MinZ = m_state.viewport.MaxZ = 1.0f;
    m_state.scissorRect = saved.scissor;
    m_dirty.set(D3D9DeviceDirtyFlag::FFViewport);
    m_dirty.set(D3D9DeviceDirtyFlag::ViewportScissor);

    slot->query->Issue(D3DISSUE_BEGIN);
    if (draw.indexed)
      DrawIndexedPrimitive(draw.type, draw.baseVertex, draw.minVertex, draw.numVertices, draw.start, draw.count);
    else
      DrawPrimitive(draw.type, draw.start, draw.count);
    slot->query->Issue(D3DISSUE_END);
    slot->pending = true;

    SetRenderTargetInternal(0, saved.rt.ptr());
    SetDepthStencilSurface(saved.ds.ptr());
    m_state.viewport = saved.viewport;
    m_state.scissorRect = saved.scissor;
    m_dirty.set(D3D9DeviceDirtyFlag::FFViewport);
    m_dirty.set(D3D9DeviceDirtyFlag::ViewportScissor);
    SetRenderState(D3DRS_ZWRITEENABLE, saved.zWrite);
    SetRenderState(D3DRS_COLORWRITEENABLE, saved.colorWrite);
    m_bmvrInWaterTest = false;
  }


  void D3D9DeviceEx::BmvrWaterTestPoll() {
    for (auto& q : m_bmvrWaterQueries) {
      DWORD pixels = 0;
      if (q.pending && q.query->GetData(&pixels, sizeof(pixels), 0) == D3D_OK) {
        q.pending = false;
        bmvr::NoteWaterTest(q.sky ? bmvr::WaterTest::Sky : bmvr::WaterTest::World, q.eye, pixels);
      }
    }
  }


  void D3D9DeviceEx::End(D3D9Query* pQuery) {
    D3D9DeviceLock lock = LockDevice();

    if (m_bmvrOcclusionQuery == pQuery)
      BmvrSetOcclusionQuery(nullptr);

    EmitCs([cQuery = Com<D3D9Query, false>(pQuery)](DxvkContext* ctx) {
      cQuery->End(ctx);
    });

    pQuery->NotifyEnd();
    if (unlikely(pQuery->IsEvent())) {
      pQuery->IsStalling()
        ? Flush()
        : ConsiderFlush(GpuFlushType::ImplicitStrongHint);
    } else if (pQuery->IsStalling()) {
      ConsiderFlush(GpuFlushType::ImplicitWeakHint);
    }
  }


  void D3D9DeviceEx::SetVertexBoolBitfield(uint32_t idx, uint32_t mask, uint32_t bits) {
    m_state.vsConsts->bConsts[idx] &= ~mask;
    m_state.vsConsts->bConsts[idx] |= bits & mask;

    m_consts[DxsoProgramTypes::VertexShader].dirty = true;
  }


  void D3D9DeviceEx::SetPixelBoolBitfield(uint32_t idx, uint32_t mask, uint32_t bits) {
    m_state.psConsts->bConsts[idx] &= ~mask;
    m_state.psConsts->bConsts[idx] |= bits & mask;

    m_consts[DxsoProgramTypes::PixelShader].dirty = true;
  }


  HRESULT D3D9DeviceEx::CreateShaderModule(
        D3D9CommonShader*     pShaderModule,
        uint32_t*             pLength,
        VkShaderStageFlagBits ShaderStage,
  const DWORD*                pShaderBytecode,
  const DxsoModuleInfo*       pModuleInfo) {
    try {
      m_shaderModules->GetShaderModule(this, pShaderModule,
        pLength, ShaderStage, pModuleInfo, pShaderBytecode);

      return D3D_OK;
    }
    catch (const DxvkError& e) {
      Logger::err(e.message());
      return D3DERR_INVALIDCALL;
    }
  }


  template <
    DxsoProgramType  ProgramType,
    D3D9ConstantType ConstantType,
    typename         T>
    HRESULT D3D9DeviceEx::SetShaderConstants(
            UINT  StartRegister,
      const T*    pConstantData,
            UINT  Count) {
    const     uint32_t regCountHardware = DetermineHardwareRegCount<ProgramType, ConstantType>();
    constexpr uint32_t regCountSoftware = DetermineSoftwareRegCount<ProgramType, ConstantType>();

    // Error out in case of StartRegister + Count overflow
    if (unlikely(StartRegister > std::numeric_limits<uint32_t>::max() - Count))
      return D3DERR_INVALIDCALL;

    if (unlikely(StartRegister + Count > regCountSoftware))
      return D3DERR_INVALIDCALL;

    Count = UINT(
      std::max<INT>(
        std::clamp<INT>(Count + StartRegister, 0, regCountHardware) - INT(StartRegister),
        0));

    if (unlikely(Count == 0))
      return D3D_OK;

    if (unlikely(pConstantData == nullptr))
      return D3DERR_INVALIDCALL;

    if (unlikely(ShouldRecord()))
      return m_recorder->SetShaderConstants<ProgramType, ConstantType, T>(
        StartRegister,
        pConstantData,
        Count);

    D3D9ConstantSets& constSet = m_consts[ProgramType];

    if constexpr (ConstantType == D3D9ConstantType::Float) {
      constSet.maxChangedConstF = std::max(constSet.maxChangedConstF, StartRegister + Count);
    } else if constexpr (ConstantType == D3D9ConstantType::Int && ProgramType == DxsoProgramType::VertexShader) {
      // We only track changed int constants for vertex shaders (and it's only used when the device uses the SWVP UBO layout).
      // Pixel shaders (and vertex shaders on HWVP devices) always copy all int constants into the same UBO as the float constants
      constSet.maxChangedConstI = std::max(constSet.maxChangedConstI, StartRegister + Count);
    } else  if constexpr (ConstantType == D3D9ConstantType::Bool && ProgramType == DxsoProgramType::VertexShader) {
      // We only track changed bool constants for vertex shaders (and it's only used when the device uses the SWVP UBO layout).
      // Pixel shaders (and vertex shaders on HWVP devices) always put all bool constants into a single spec constant.
      constSet.maxChangedConstB = std::max(constSet.maxChangedConstB, StartRegister + Count);
    }

    if constexpr (ConstantType != D3D9ConstantType::Bool) {
      uint32_t maxCount = ConstantType == D3D9ConstantType::Float
        ? constSet.meta.maxConstIndexF
        : constSet.meta.maxConstIndexI;

      constSet.dirty |= StartRegister < maxCount;
    } else if constexpr (ProgramType == DxsoProgramType::VertexShader) {
      if (unlikely(CanSWVP())) {
        constSet.dirty |= StartRegister < constSet.meta.maxConstIndexB;
      }
    }

    UpdateStateConstants<ProgramType, ConstantType, T>(
      &m_state,
      StartRegister,
      pConstantData,
      Count,
      m_d3d9Options.d3d9FloatEmulation == D3D9FloatEmulation::Enabled);

    return D3D_OK;
  }


  void D3D9DeviceEx::UpdateFixedFunctionVS() {
    // Shader...
    bool hasPositionT = m_state.vertexDecl != nullptr && m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasPositionT);
    bool hasBlendWeight    = m_state.vertexDecl != nullptr && m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasBlendWeight);
    bool hasBlendIndices   = m_state.vertexDecl != nullptr && m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasBlendIndices);

    bool indexedVertexBlend = hasBlendIndices && m_state.renderStates[D3DRS_INDEXEDVERTEXBLENDENABLE];

    D3D9FF_VertexBlendMode vertexBlendMode = D3D9FF_VertexBlendMode_Disabled;

    if (m_state.renderStates[D3DRS_VERTEXBLEND] != D3DVBF_DISABLE && !hasPositionT) {
      vertexBlendMode = m_state.renderStates[D3DRS_VERTEXBLEND] == D3DVBF_TWEENING
        ? D3D9FF_VertexBlendMode_Tween
        : D3D9FF_VertexBlendMode_Normal;

      if (m_state.renderStates[D3DRS_VERTEXBLEND] != D3DVBF_0WEIGHTS) {
        if (!hasBlendWeight)
          vertexBlendMode = D3D9FF_VertexBlendMode_Disabled;
      }
      else if (!indexedVertexBlend)
        vertexBlendMode = D3D9FF_VertexBlendMode_Disabled;
    }

    if (unlikely(hasPositionT && m_state.vertexShader != nullptr && !m_dirty.test(D3D9DeviceDirtyFlag::ProgVertexShader))) {
      m_dirty.set(D3D9DeviceDirtyFlag::InputLayout);
      m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);
      m_dirty.set(D3D9DeviceDirtyFlag::ProgVertexShader);
    }

    if (m_dirty.test(D3D9DeviceDirtyFlag::FFVertexShader)) {
      m_dirty.clr(D3D9DeviceDirtyFlag::FFVertexShader);

      D3D9FFShaderKeyVS key;
      key.Data.Contents.VertexHasPositionT = hasPositionT;
      key.Data.Contents.VertexHasColor0    = m_state.vertexDecl != nullptr && m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasColor0);
      key.Data.Contents.VertexHasColor1    = m_state.vertexDecl != nullptr && m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasColor1);
      key.Data.Contents.VertexHasPointSize = m_state.vertexDecl != nullptr && m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasPointSize);
      key.Data.Contents.VertexHasFog       = m_state.vertexDecl != nullptr && m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasFog);

      bool lighting    = m_state.renderStates[D3DRS_LIGHTING] != 0 && !key.Data.Contents.VertexHasPositionT;
      bool colorVertex = m_state.renderStates[D3DRS_COLORVERTEX] != 0;
      uint32_t mask    = (lighting && colorVertex)
                       ? (key.Data.Contents.VertexHasColor0 ? D3DMCS_COLOR1 : D3DMCS_MATERIAL)
                       | (key.Data.Contents.VertexHasColor1 ? D3DMCS_COLOR2 : D3DMCS_MATERIAL)
                       : 0;

      key.Data.Contents.UseLighting      = lighting;
      key.Data.Contents.NormalizeNormals = m_state.renderStates[D3DRS_NORMALIZENORMALS];
      key.Data.Contents.LocalViewer      = m_state.renderStates[D3DRS_LOCALVIEWER] && lighting;

      key.Data.Contents.RangeFog         = m_state.renderStates[D3DRS_RANGEFOGENABLE];

      key.Data.Contents.DiffuseSource    = m_state.renderStates[D3DRS_DIFFUSEMATERIALSOURCE]  & mask;
      key.Data.Contents.AmbientSource    = m_state.renderStates[D3DRS_AMBIENTMATERIALSOURCE]  & mask;
      key.Data.Contents.SpecularSource   = m_state.renderStates[D3DRS_SPECULARMATERIALSOURCE] & mask;
      key.Data.Contents.EmissiveSource   = m_state.renderStates[D3DRS_EMISSIVEMATERIALSOURCE] & mask;

      uint32_t lightCount = 0;

      if (key.Data.Contents.UseLighting) {
        for (auto& light : m_state.lights) {
          if (light.isEnabled)
            lightCount++;
        }
      }

      key.Data.Contents.LightCount = lightCount;

      for (uint32_t i = 0; i < caps::MaxTextureBlendStages; i++) {
        uint32_t transformFlags = m_state.textureStages[i][DXVK_TSS_TEXTURETRANSFORMFLAGS] & ~(D3DTTFF_PROJECTED);
        uint32_t index          = m_state.textureStages[i][DXVK_TSS_TEXCOORDINDEX];
        uint32_t indexFlags     = (index & TCIMask) >> TCIOffset;

        transformFlags &= 0b111;
        index          &= 0b111;

        key.Data.Contents.TransformFlags  |= transformFlags << (i * 3);
        key.Data.Contents.TexcoordFlags   |= indexFlags     << (i * 3);
        key.Data.Contents.TexcoordIndices |= index          << (i * 3);
        key.Data.Contents.Projected       |= ((m_state.textureStages[i][DXVK_TSS_TEXTURETRANSFORMFLAGS] & D3DTTFF_PROJECTED) == D3DTTFF_PROJECTED) << i;
      }

      key.Data.Contents.TexcoordDeclMask = m_state.vertexDecl != nullptr ? m_state.vertexDecl->GetTexcoordMask() : 0;

      key.Data.Contents.VertexBlendMode    = uint32_t(vertexBlendMode);

      if (vertexBlendMode == D3D9FF_VertexBlendMode_Normal) {
        key.Data.Contents.VertexBlendIndexed = indexedVertexBlend;
        key.Data.Contents.VertexBlendCount   = m_state.renderStates[D3DRS_VERTEXBLEND] & 0xff;
      }

      key.Data.Contents.VertexClipping = m_state.renderStates[D3DRS_CLIPPLANEENABLE] != 0;

      EmitCs([
        this,
        cKey     = key,
       &cShaders = m_ffModules
      ](DxvkContext* ctx) {
        auto shader = cShaders.GetShaderModule(this, cKey);
        ctx->bindShader<VK_SHADER_STAGE_VERTEX_BIT>(shader.GetShader());
      });
    }

    if (hasPositionT && (m_dirty.test(D3D9DeviceDirtyFlag::FFViewport) || m_ffZTest != IsZTestEnabled())) {
      m_dirty.clr(D3D9DeviceDirtyFlag::FFViewport);
      m_dirty.set(D3D9DeviceDirtyFlag::FFVertexData);

      const auto& vp = m_state.viewport;
      // For us to account for the Vulkan viewport rules
      // when translating Window Coords -> Real Coords:
      // We need to negate the inverse extent we multiply by,
      // this follows through to the offset when that gets
      // timesed by it.
      // The 1.0f additional offset however does not,
      // so we account for that there manually.

      m_ffZTest = IsZTestEnabled();

      m_viewportInfo.inverseExtent = Vector4(
         2.0f / float(vp.Width),
        -2.0f / float(vp.Height),
        m_ffZTest ? 1.0f : 0.0f,
        1.0f);

      m_viewportInfo.inverseOffset = Vector4(
        -float(vp.X), -float(vp.Y),
         0.0f,         0.0f);

      m_viewportInfo.inverseOffset = m_viewportInfo.inverseOffset * m_viewportInfo.inverseExtent;

      m_viewportInfo.inverseOffset = m_viewportInfo.inverseOffset + Vector4(-1.0f, 1.0f, 0.0f, 0.0f);
    }

    // Constants...
    if (m_dirty.test(D3D9DeviceDirtyFlag::FFVertexData)) {
      m_dirty.clr(D3D9DeviceDirtyFlag::FFVertexData);

      auto mapPtr = m_vsFixedFunction.AllocSlice();

      auto WorldView    = m_state.transforms[GetTransformIndex(D3DTS_VIEW)] * m_state.transforms[GetTransformIndex(D3DTS_WORLD)];
      auto NormalMatrix = tryInverse(WorldView).value_or(Matrix4(1.0f));

      D3D9FixedFunctionVS* data = reinterpret_cast<D3D9FixedFunctionVS*>(mapPtr);
      data->WorldView    = WorldView;
      data->NormalMatrix = NormalMatrix;
      data->InverseView  = transpose(inverse(m_state.transforms[GetTransformIndex(D3DTS_VIEW)]));
      data->Projection   = m_state.transforms[GetTransformIndex(D3DTS_PROJECTION)];

      for (uint32_t i = 0; i < data->TexcoordMatrices.size(); i++)
        data->TexcoordMatrices[i] = m_state.transforms[GetTransformIndex(D3DTS_TEXTURE0) + i];

      data->ViewportInfo = m_viewportInfo;

      DecodeD3DCOLOR(m_state.renderStates[D3DRS_AMBIENT], data->GlobalAmbient.data);

      uint32_t lightIdx = 0;

      for (auto& light : m_state.lights) {
        if (!light.isEnabled)
          continue;

        data->Lights[lightIdx++] = D3D9Light(light.light, m_state.transforms[GetTransformIndex(D3DTS_VIEW)]);

        if (lightIdx == caps::MaxEnabledLights)
          break;
      }

      data->Material = m_state.material;
      data->TweenFactor = bit::cast<float>(m_state.renderStates[D3DRS_TWEENFACTOR]);
    }

    if (m_dirty.test(D3D9DeviceDirtyFlag::FFVertexBlend) && vertexBlendMode == D3D9FF_VertexBlendMode_Normal) {
      m_dirty.clr(D3D9DeviceDirtyFlag::FFVertexBlend);

      auto mapPtr = m_vsVertexBlend.AllocSlice();
      auto UploadVertexBlendData = [&](auto data) {
        for (uint32_t i = 0; i < std::size(data->WorldView); i++)
          data->WorldView[i] = m_state.transforms[GetTransformIndex(D3DTS_VIEW)] * m_state.transforms[GetTransformIndex(D3DTS_WORLDMATRIX(i))];
      };

      (m_isSWVP && indexedVertexBlend)
        ? UploadVertexBlendData(reinterpret_cast<D3D9FixedFunctionVertexBlendDataSW*>(mapPtr))
        : UploadVertexBlendData(reinterpret_cast<D3D9FixedFunctionVertexBlendDataHW*>(mapPtr));
    }
  }


  void D3D9DeviceEx::UpdateFixedFunctionPS() {
    // Shader...
    if (m_dirty.test(D3D9DeviceDirtyFlag::FFPixelShader)) {
      m_dirty.clr(D3D9DeviceDirtyFlag::FFPixelShader);

      // Used args for a given operation.
      auto ArgsMask = [](DWORD Op) {
        switch (Op) {
          case D3DTOP_DISABLE:
            return 0b000u; // No Args
          case D3DTOP_SELECTARG1:
          case D3DTOP_PREMODULATE:
            return 0b010u; // Arg 1
          case D3DTOP_SELECTARG2:
            return 0b100u; // Arg 2
          case D3DTOP_MULTIPLYADD:
          case D3DTOP_LERP:
            return 0b111u; // Arg 0, 1, 2
          default:
            return 0b110u; // Arg 1, 2
        }
      };

      D3D9FFShaderKeyFS key;

      uint32_t idx;
      for (idx = 0; idx < caps::TextureStageCount; idx++) {
        auto& stage = key.Stages[idx].Contents;
        auto& data  = m_state.textureStages[idx];

        // Subsequent stages do not occur if this is true.
        if (data[DXVK_TSS_COLOROP] == D3DTOP_DISABLE)
          break;

        // If the stage is invalid (ie. no texture bound),
        // this and all subsequent stages get disabled.
        if (m_state.textures[idx] == nullptr) {
          if (((data[DXVK_TSS_COLORARG0] & D3DTA_SELECTMASK) == D3DTA_TEXTURE && (ArgsMask(data[DXVK_TSS_COLOROP]) & (1 << 0u)))
           || ((data[DXVK_TSS_COLORARG1] & D3DTA_SELECTMASK) == D3DTA_TEXTURE && (ArgsMask(data[DXVK_TSS_COLOROP]) & (1 << 1u)))
           || ((data[DXVK_TSS_COLORARG2] & D3DTA_SELECTMASK) == D3DTA_TEXTURE && (ArgsMask(data[DXVK_TSS_COLOROP]) & (1 << 2u))))
            break;
        }

        stage.TextureBound = m_state.textures[idx] != nullptr ? 1 : 0;

        stage.ColorOp = data[DXVK_TSS_COLOROP];
        stage.AlphaOp = data[DXVK_TSS_ALPHAOP];

        stage.ColorArg0 = data[DXVK_TSS_COLORARG0];
        stage.ColorArg1 = data[DXVK_TSS_COLORARG1];
        stage.ColorArg2 = data[DXVK_TSS_COLORARG2];

        stage.AlphaArg0 = data[DXVK_TSS_ALPHAARG0];
        stage.AlphaArg1 = data[DXVK_TSS_ALPHAARG1];
        stage.AlphaArg2 = data[DXVK_TSS_ALPHAARG2];

        const uint32_t samplerOffset = idx * 2;
        stage.Type         = (m_textureSlotTracking.textureType >> samplerOffset) & 0xffu;
        stage.ResultIsTemp = data[DXVK_TSS_RESULTARG] == D3DTA_TEMP;

        uint32_t ttff  = data[DXVK_TSS_TEXTURETRANSFORMFLAGS];
        uint32_t count = ttff & ~D3DTTFF_PROJECTED;

        stage.Projected      = (ttff & D3DTTFF_PROJECTED) ? 1      : 0;
        stage.ProjectedCount = (ttff & D3DTTFF_PROJECTED) ? count  : 0;

        stage.SampleDref = (m_textureSlotTracking.depth & (1 << idx)) != 0;
      }

      auto& stage0 = key.Stages[0].Contents;

      if (stage0.ResultIsTemp &&
          stage0.ColorOp != D3DTOP_DISABLE &&
          stage0.AlphaOp == D3DTOP_DISABLE) {
        stage0.AlphaOp   = D3DTOP_SELECTARG1;
        stage0.AlphaArg1 = D3DTA_DIFFUSE;
      }

      stage0.GlobalSpecularEnable = m_state.renderStates[D3DRS_SPECULARENABLE];

      // The last stage *always* writes to current.
      if (idx >= 1)
        key.Stages[idx - 1].Contents.ResultIsTemp = false;

      EmitCs([
        this,
        cKey     = key,
       &cShaders = m_ffModules
      ](DxvkContext* ctx) {
        auto shader = cShaders.GetShaderModule(this, cKey);
        ctx->bindShader<VK_SHADER_STAGE_FRAGMENT_BIT>(shader.GetShader());
      });
    }

    // Constants

    if (m_dirty.test(D3D9DeviceDirtyFlag::FFPixelData)) {
      m_dirty.clr(D3D9DeviceDirtyFlag::FFPixelData);

      auto mapPtr = m_psFixedFunction.AllocSlice();
      auto& rs = m_state.renderStates;

      D3D9FixedFunctionPS* data = reinterpret_cast<D3D9FixedFunctionPS*>(mapPtr);
      DecodeD3DCOLOR((D3DCOLOR)rs[D3DRS_TEXTUREFACTOR], data->textureFactor.data);
    }
  }


  bool D3D9DeviceEx::UseProgrammableVS() {
    return m_state.vertexShader != nullptr
      && m_state.vertexDecl != nullptr
      && !m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasPositionT);
  }


  bool D3D9DeviceEx::UseProgrammablePS() {
    return m_state.pixelShader != nullptr;
  }


  void D3D9DeviceEx::ApplyPrimitiveType(
    DxvkContext*      pContext,
    D3DPRIMITIVETYPE  PrimType) {
    if (m_iaState.primitiveType != PrimType) {
      m_iaState.primitiveType = PrimType;

      auto iaState = DecodeInputAssemblyState(PrimType);
      pContext->setInputAssemblyState(iaState);
    }
  }


  void D3D9DeviceEx::ResolveZ() {
    D3D9Surface*           src = m_state.depthStencil.ptr();
    IDirect3DBaseTexture9* dst = m_state.textures[0];

    if (unlikely(!src || !dst))
      return;

    D3D9CommonTexture* srcTextureInfo = GetCommonTexture(src);
    D3D9CommonTexture* dstTextureInfo = GetCommonTexture(dst);

    const D3D9_COMMON_TEXTURE_DESC* srcDesc = srcTextureInfo->Desc();
    const D3D9_COMMON_TEXTURE_DESC* dstDesc = dstTextureInfo->Desc();

    VkSampleCountFlagBits dstSampleCount;
    DecodeMultiSampleType(m_dxvkDevice, dstDesc->MultiSample, dstDesc->MultisampleQuality, &dstSampleCount);

    if (unlikely(dstSampleCount != VK_SAMPLE_COUNT_1_BIT)) {
      Logger::warn("D3D9DeviceEx::ResolveZ: dstSampleCount != 1. Discarding.");
      return;
    }

    const D3D9_VK_FORMAT_MAPPING srcFormatInfo = LookupFormat(srcDesc->Format);
    const D3D9_VK_FORMAT_MAPPING dstFormatInfo = LookupFormat(dstDesc->Format);

    VkImageSubresource dstSubresource =
      dstTextureInfo->GetSubresourceFromIndex(
        dstFormatInfo.Aspect, 0);

    VkImageSubresource srcSubresource =
      srcTextureInfo->GetSubresourceFromIndex(
        srcFormatInfo.Aspect, src->GetSubresource());

    if ((dstSubresource.aspectMask & srcSubresource.aspectMask) != 0) {
      // for depthStencil -> depth or depthStencil -> stencil copies, only copy the aspect that both images support
      dstSubresource.aspectMask = dstSubresource.aspectMask & srcSubresource.aspectMask;
      srcSubresource.aspectMask = dstSubresource.aspectMask & srcSubresource.aspectMask;
    } else if (unlikely(dstSubresource.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT && srcSubresource.aspectMask != VK_IMAGE_ASPECT_COLOR_BIT)) {
      Logger::err(str::format("D3D9DeviceEx::ResolveZ: Trying to blit from ",
        srcFormatInfo.FormatColor, " (aspect ", srcSubresource.aspectMask, ")", " to ",
        dstFormatInfo.FormatColor, " (aspect ", dstSubresource.aspectMask, ")"
      ));
      return;
    }

    const VkImageSubresourceLayers dstSubresourceLayers = {
      dstSubresource.aspectMask,
      dstSubresource.mipLevel,
      dstSubresource.arrayLayer, 1 };

    const VkImageSubresourceLayers srcSubresourceLayers = {
      srcSubresource.aspectMask,
      srcSubresource.mipLevel,
      srcSubresource.arrayLayer, 1 };

    VkSampleCountFlagBits srcSampleCount;
    DecodeMultiSampleType(m_dxvkDevice, srcDesc->MultiSample, srcDesc->MultisampleQuality, &srcSampleCount);

    if (srcSampleCount == VK_SAMPLE_COUNT_1_BIT) {
      EmitCs([
        cDstImage  = dstTextureInfo->GetImage(),
        cSrcImage  = srcTextureInfo->GetImage(),
        cDstLayers = dstSubresourceLayers,
        cSrcLayers = srcSubresourceLayers
      ] (DxvkContext* ctx) {
        ctx->copyImage(
          cDstImage, cDstLayers, VkOffset3D { 0, 0, 0 },
          cSrcImage, cSrcLayers, VkOffset3D { 0, 0, 0 },
          cDstImage->mipLevelExtent(cDstLayers.mipLevel));
      });
    } else {
      EmitCs([
        cDstImage  = dstTextureInfo->GetImage(),
        cSrcImage  = srcTextureInfo->GetImage(),
        cDstSubres = dstSubresourceLayers,
        cSrcSubres = srcSubresourceLayers
      ] (DxvkContext* ctx) {
        // We should resolve using the first sample according to
        // http://amd-dev.wpengine.netdna-cdn.com/wordpress/media/2012/10/Advanced-DX9-Capabilities-for-ATI-Radeon-Cards_v2.pdf
        // "The resolve operation copies the depth value from the *first sample only* into the resolved depth stencil texture."
        VkImageResolve region;
        region.srcSubresource = cSrcSubres;
        region.srcOffset      = VkOffset3D { 0, 0, 0 };
        region.dstSubresource = cDstSubres;
        region.dstOffset      = VkOffset3D { 0, 0, 0 };
        region.extent         = cDstImage->mipLevelExtent(cDstSubres.mipLevel);

        ctx->resolveImage(cDstImage, cSrcImage, region, cSrcImage->info().format,
          VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT);
      });
    }

    dstTextureInfo->MarkAllNeedReadback();
  }


  void D3D9DeviceEx::TransitionImage(D3D9CommonTexture* pResource, VkImageLayout NewLayout) {
    EmitCs([
      cImage        = pResource->GetImage(),
      cNewLayout    = NewLayout
    ] (DxvkContext* ctx) {
      ctx->changeImageLayout(
        cImage, cNewLayout);
    });
  }


  void D3D9DeviceEx::TransformImage(
          D3D9CommonTexture*       pResource,
    const VkImageSubresourceRange* pSubresources,
          VkImageLayout            OldLayout,
          VkImageLayout            NewLayout) {
    EmitCs([
      cImage        = pResource->GetImage(),
      cSubresources = *pSubresources,
      cOldLayout    = OldLayout,
      cNewLayout    = NewLayout
    ] (DxvkContext* ctx) {
      ctx->transformImage(
        cImage, cSubresources,
        cOldLayout, cNewLayout);
    });
  }


  void D3D9DeviceEx::ResetState(D3DPRESENT_PARAMETERS* pPresentationParameters) {
    m_bmvrOcclusionQuery = nullptr;
    SetDepthStencilSurface(nullptr);

    for (uint32_t i = 0; i < caps::MaxSimultaneousRenderTargets; i++)
      SetRenderTargetInternal(i, nullptr);

    auto& rs = m_state.renderStates;

    rs[D3DRS_SEPARATEALPHABLENDENABLE] = FALSE;
    rs[D3DRS_ALPHABLENDENABLE]         = FALSE;
    rs[D3DRS_BLENDOP]                  = D3DBLENDOP_ADD;
    rs[D3DRS_BLENDOPALPHA]             = D3DBLENDOP_ADD;
    rs[D3DRS_DESTBLEND]                = D3DBLEND_ZERO;
    rs[D3DRS_DESTBLENDALPHA]           = D3DBLEND_ZERO;
    rs[D3DRS_COLORWRITEENABLE]         = 0x0000000f;
    rs[D3DRS_COLORWRITEENABLE1]        = 0x0000000f;
    rs[D3DRS_COLORWRITEENABLE2]        = 0x0000000f;
    rs[D3DRS_COLORWRITEENABLE3]        = 0x0000000f;
    rs[D3DRS_SRCBLEND]                 = D3DBLEND_ONE;
    rs[D3DRS_SRCBLENDALPHA]            = D3DBLEND_ONE;
    BindBlendState();

    rs[D3DRS_BLENDFACTOR]              = 0xffffffff;
    BindBlendFactor();

    rs[D3DRS_ZENABLE]                  = pPresentationParameters->EnableAutoDepthStencil
                                       ? D3DZB_TRUE
                                       : D3DZB_FALSE;
    rs[D3DRS_ZFUNC]                    = D3DCMP_LESSEQUAL;
    rs[D3DRS_TWOSIDEDSTENCILMODE]      = FALSE;
    rs[D3DRS_ZWRITEENABLE]             = TRUE;
    rs[D3DRS_STENCILENABLE]            = FALSE;
    rs[D3DRS_STENCILFAIL]              = D3DSTENCILOP_KEEP;
    rs[D3DRS_STENCILZFAIL]             = D3DSTENCILOP_KEEP;
    rs[D3DRS_STENCILPASS]              = D3DSTENCILOP_KEEP;
    rs[D3DRS_STENCILFUNC]              = D3DCMP_ALWAYS;
    rs[D3DRS_CCW_STENCILFAIL]          = D3DSTENCILOP_KEEP;
    rs[D3DRS_CCW_STENCILZFAIL]         = D3DSTENCILOP_KEEP;
    rs[D3DRS_CCW_STENCILPASS]          = D3DSTENCILOP_KEEP;
    rs[D3DRS_CCW_STENCILFUNC]          = D3DCMP_ALWAYS;
    rs[D3DRS_STENCILMASK]              = 0xFFFFFFFF;
    rs[D3DRS_STENCILWRITEMASK]         = 0xFFFFFFFF;
    BindDepthStencilState();

    rs[D3DRS_STENCILREF] = 0;
    BindDepthStencilReference();

    rs[D3DRS_FILLMODE]            = D3DFILL_SOLID;
    rs[D3DRS_CULLMODE]            = D3DCULL_CCW;
    rs[D3DRS_DEPTHBIAS]           = bit::cast<DWORD>(0.0f);
    rs[D3DRS_SLOPESCALEDEPTHBIAS] = bit::cast<DWORD>(0.0f);
    BindRasterizerState();
    BindDepthBias();

    rs[D3DRS_SCISSORTESTENABLE]   = FALSE;

    rs[D3DRS_ALPHATESTENABLE]     = FALSE;
    rs[D3DRS_ALPHAFUNC]           = D3DCMP_ALWAYS;
    BindAlphaTestState();
    rs[D3DRS_ALPHAREF]            = 0;
    UpdatePushConstant<D3D9RenderStateItem::AlphaRef>();

    rs[D3DRS_MULTISAMPLEMASK]     = 0xffffffff;
    BindMultiSampleState();

    rs[D3DRS_TEXTUREFACTOR]       = 0xffffffff;
    m_dirty.set(D3D9DeviceDirtyFlag::FFPixelData);

    rs[D3DRS_DIFFUSEMATERIALSOURCE]  = D3DMCS_COLOR1;
    rs[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
    rs[D3DRS_AMBIENTMATERIALSOURCE]  = D3DMCS_MATERIAL;
    rs[D3DRS_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
    rs[D3DRS_LIGHTING]               = TRUE;
    rs[D3DRS_COLORVERTEX]            = TRUE;
    rs[D3DRS_LOCALVIEWER]            = TRUE;
    rs[D3DRS_RANGEFOGENABLE]         = FALSE;
    rs[D3DRS_NORMALIZENORMALS]       = FALSE;
    m_dirty.set(D3D9DeviceDirtyFlag::FFVertexShader);

    // PS
    rs[D3DRS_SPECULARENABLE] = FALSE;

    rs[D3DRS_AMBIENT]                = 0;
    m_dirty.set(D3D9DeviceDirtyFlag::FFVertexData);

    rs[D3DRS_FOGENABLE]                  = FALSE;
    rs[D3DRS_FOGCOLOR]                   = 0;
    rs[D3DRS_FOGTABLEMODE]               = D3DFOG_NONE;
    rs[D3DRS_FOGSTART]                   = bit::cast<DWORD>(0.0f);
    rs[D3DRS_FOGEND]                     = bit::cast<DWORD>(1.0f);
    rs[D3DRS_FOGDENSITY]                 = bit::cast<DWORD>(1.0f);
    rs[D3DRS_FOGVERTEXMODE]              = D3DFOG_NONE;
    m_dirty.set(D3D9DeviceDirtyFlag::FogColor);
    m_dirty.set(D3D9DeviceDirtyFlag::FogDensity);
    m_dirty.set(D3D9DeviceDirtyFlag::FogEnd);
    m_dirty.set(D3D9DeviceDirtyFlag::FogScale);
    m_dirty.set(D3D9DeviceDirtyFlag::FogState);

    rs[D3DRS_CLIPPLANEENABLE] = 0;
    m_dirty.set(D3D9DeviceDirtyFlag::ClipPlanes);

    const VkPhysicalDeviceLimits& limits = m_dxvkDevice->adapter()->deviceProperties().limits;

    rs[D3DRS_POINTSPRITEENABLE]          = FALSE;
    rs[D3DRS_POINTSCALEENABLE]           = FALSE;
    rs[D3DRS_POINTSCALE_A]               = bit::cast<DWORD>(1.0f);
    rs[D3DRS_POINTSCALE_B]               = bit::cast<DWORD>(0.0f);
    rs[D3DRS_POINTSCALE_C]               = bit::cast<DWORD>(0.0f);
    rs[D3DRS_POINTSIZE]                  = bit::cast<DWORD>(1.0f);
    rs[D3DRS_POINTSIZE_MIN]              = m_isD3D8Compatible ? bit::cast<DWORD>(0.0f) : bit::cast<DWORD>(1.0f);
    rs[D3DRS_POINTSIZE_MAX]              = bit::cast<DWORD>(limits.pointSizeRange[1]);
    UpdatePushConstant<D3D9RenderStateItem::PointSize>();
    UpdatePushConstant<D3D9RenderStateItem::PointSizeMin>();
    UpdatePushConstant<D3D9RenderStateItem::PointSizeMax>();
    m_dirty.set(D3D9DeviceDirtyFlag::PointScale);
    UpdatePointMode(false);

    rs[D3DRS_SRGBWRITEENABLE]            = 0;

    rs[D3DRS_SHADEMODE]                  = D3DSHADE_GOURAUD;

    rs[D3DRS_VERTEXBLEND]                = D3DVBF_DISABLE;
    rs[D3DRS_INDEXEDVERTEXBLENDENABLE]   = FALSE;
    rs[D3DRS_TWEENFACTOR]                = bit::cast<DWORD>(0.0f);
    m_dirty.set(D3D9DeviceDirtyFlag::FFVertexBlend);

    // Render States not implemented beyond this point.
    rs[D3DRS_LASTPIXEL]                  = TRUE;
    rs[D3DRS_DITHERENABLE]               = FALSE;
    rs[D3DRS_WRAP0]                      = 0;
    rs[D3DRS_WRAP1]                      = 0;
    rs[D3DRS_WRAP2]                      = 0;
    rs[D3DRS_WRAP3]                      = 0;
    rs[D3DRS_WRAP4]                      = 0;
    rs[D3DRS_WRAP5]                      = 0;
    rs[D3DRS_WRAP6]                      = 0;
    rs[D3DRS_WRAP7]                      = 0;
    rs[D3DRS_CLIPPING]                   = TRUE;
    rs[D3DRS_MULTISAMPLEANTIALIAS]       = TRUE;
    rs[D3DRS_PATCHEDGESTYLE]             = D3DPATCHEDGE_DISCRETE;
    rs[D3DRS_DEBUGMONITORTOKEN]          = D3DDMT_ENABLE;
    rs[D3DRS_POSITIONDEGREE]             = D3DDEGREE_CUBIC;
    rs[D3DRS_NORMALDEGREE]               = D3DDEGREE_LINEAR;
    rs[D3DRS_ANTIALIASEDLINEENABLE]      = FALSE;
    rs[D3DRS_MINTESSELLATIONLEVEL]       = bit::cast<DWORD>(1.0f);
    rs[D3DRS_MAXTESSELLATIONLEVEL]       = bit::cast<DWORD>(1.0f);
    rs[D3DRS_ADAPTIVETESS_X]             = bit::cast<DWORD>(0.0f);
    rs[D3DRS_ADAPTIVETESS_Y]             = bit::cast<DWORD>(0.0f);
    rs[D3DRS_ADAPTIVETESS_Z]             = bit::cast<DWORD>(1.0f);
    rs[D3DRS_ADAPTIVETESS_W]             = bit::cast<DWORD>(0.0f);
    rs[D3DRS_ENABLEADAPTIVETESSELLATION] = FALSE;
    rs[D3DRS_WRAP8]                      = 0;
    rs[D3DRS_WRAP9]                      = 0;
    rs[D3DRS_WRAP10]                     = 0;
    rs[D3DRS_WRAP11]                     = 0;
    rs[D3DRS_WRAP12]                     = 0;
    rs[D3DRS_WRAP13]                     = 0;
    rs[D3DRS_WRAP14]                     = 0;
    rs[D3DRS_WRAP15]                     = 0;
    // End Unimplemented Render States

    for (uint32_t i = 0; i < caps::TextureStageCount; i++) {
      auto& stage = m_state.textureStages[i];

      stage[DXVK_TSS_COLOROP]               = i == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE;
      stage[DXVK_TSS_COLORARG1]             = D3DTA_TEXTURE;
      stage[DXVK_TSS_COLORARG2]             = D3DTA_CURRENT;
      stage[DXVK_TSS_ALPHAOP]               = i == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
      stage[DXVK_TSS_ALPHAARG1]             = D3DTA_TEXTURE;
      stage[DXVK_TSS_ALPHAARG2]             = D3DTA_CURRENT;
      stage[DXVK_TSS_BUMPENVMAT00]          = bit::cast<DWORD>(0.0f);
      stage[DXVK_TSS_BUMPENVMAT01]          = bit::cast<DWORD>(0.0f);
      stage[DXVK_TSS_BUMPENVMAT10]          = bit::cast<DWORD>(0.0f);
      stage[DXVK_TSS_BUMPENVMAT11]          = bit::cast<DWORD>(0.0f);
      stage[DXVK_TSS_TEXCOORDINDEX]         = i;
      stage[DXVK_TSS_BUMPENVLSCALE]         = bit::cast<DWORD>(0.0f);
      stage[DXVK_TSS_BUMPENVLOFFSET]        = bit::cast<DWORD>(0.0f);
      stage[DXVK_TSS_TEXTURETRANSFORMFLAGS] = D3DTTFF_DISABLE;
      stage[DXVK_TSS_COLORARG0]             = D3DTA_CURRENT;
      stage[DXVK_TSS_ALPHAARG0]             = D3DTA_CURRENT;
      stage[DXVK_TSS_RESULTARG]             = D3DTA_CURRENT;
      stage[DXVK_TSS_CONSTANT]              = 0x00000000;
    }

    // Projected is set based on DXVK_TSS_TEXTURETRANSFORMFLAGS
    m_textureSlotTracking.projected = 0;

    m_dirty.set(D3D9DeviceDirtyFlag::SharedPixelShaderData);
    m_dirty.set(D3D9DeviceDirtyFlag::FFPixelShader);

    for (uint32_t i = 0; i < caps::MaxStreams; i++)
      m_state.streamFreq[i] = 1;

    for (uint32_t i = 0; i < m_state.textures->size(); i++) {
      SetStateTexture(i, nullptr);
    }

    EmitCs([
      cSize = m_state.textures->size()
    ](DxvkContext* ctx) {
      VkShaderStageFlags stage = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

      for (uint32_t i = 0; i < cSize; i++) {
        auto samplerInfo = RemapStateSamplerShader(DWORD(i));
        uint32_t slot = computeResourceSlotId(samplerInfo.first, DxsoBindingType::Image, uint32_t(samplerInfo.second));
        ctx->bindResourceImageView(stage, slot, nullptr);
      }
    });

    m_textureSlotTracking.textureDirty = 0;
    m_textureSlotTracking.depth = 0;

    auto& ss = m_state.samplerStates.get();
    for (uint32_t i = 0; i < ss.size(); i++) {
      auto& state = ss[i];
      state[D3DSAMP_ADDRESSU]      = D3DTADDRESS_WRAP;
      state[D3DSAMP_ADDRESSV]      = D3DTADDRESS_WRAP;
      state[D3DSAMP_ADDRESSW]      = D3DTADDRESS_WRAP;
      state[D3DSAMP_BORDERCOLOR]   = 0x00000000;
      state[D3DSAMP_MAGFILTER]     = D3DTEXF_POINT;
      state[D3DSAMP_MINFILTER]     = D3DTEXF_POINT;
      state[D3DSAMP_MIPFILTER]     = D3DTEXF_NONE;
      state[D3DSAMP_MIPMAPLODBIAS] = bit::cast<DWORD>(0.0f);
      state[D3DSAMP_MAXMIPLEVEL]   = 0;
      state[D3DSAMP_MAXANISOTROPY] = 1;
      state[D3DSAMP_SRGBTEXTURE]   = 0;
      state[D3DSAMP_ELEMENTINDEX]  = 0;
      state[D3DSAMP_DMAPOFFSET]    = 0;

      BindSampler(i);
    }

    m_textureSlotTracking.samplerStateDirty = 0;

    for (uint32_t i = 0; i < caps::MaxClipPlanes; i++) {
      float plane[4] = { 0, 0, 0, 0 };
      SetClipPlane(i, plane);
    }

    // We should do this...
    m_dirty.set(D3D9DeviceDirtyFlag::InputLayout);

    UpdatePixelShaderSamplerSpec(0u, 0u, 0u);
    UpdateVertexBoolSpec(0u);
    UpdatePixelBoolSpec(0u);
    UpdateCommonSamplerSpec(0u, 0u, 0u);

    UpdateAnyColorWrites<0>();
    UpdateAnyColorWrites<1>();
    UpdateAnyColorWrites<2>();
    UpdateAnyColorWrites<3>();

    SetIndices(nullptr);
    for (uint32_t i = 0; i < caps::MaxStreams; i++) {
      SetStreamSource(i, nullptr, 0, 0);
    }

    // In D3D8, this represents the value of D3DRS_PATCHSEGMENTS.
    // It defaults to 1.0f and is reset as any other render state.
    if (m_isD3D8Compatible)
      m_state.nPatchSegments = 1.0f;

    m_alphaTestEnabled = false;
    m_atocEnabled      = false;
    m_nvdbEnabled      = false;
  }


  HRESULT D3D9DeviceEx::ResetSwapChain(D3DPRESENT_PARAMETERS* pPresentationParameters, D3DDISPLAYMODEEX* pFullscreenDisplayMode) {
    D3D9Format backBufferFmt = EnumerateFormat(pPresentationParameters->BackBufferFormat);
    bool unlockedFormats = m_parent->HasFormatsUnlocked();

    Logger::info(str::format(
      "D3D9DeviceEx::ResetSwapChain:\n",
      "  Requested Presentation Parameters\n",
      "    - Width:              ", pPresentationParameters->BackBufferWidth, "\n",
      "    - Height:             ", pPresentationParameters->BackBufferHeight, "\n",
      "    - Format:             ", backBufferFmt, "\n"
      "    - Auto Depth Stencil: ", pPresentationParameters->EnableAutoDepthStencil ? "true" : "false", "\n",
      "                ^ Format: ", EnumerateFormat(pPresentationParameters->AutoDepthStencilFormat), "\n",
      "    - Windowed:           ", pPresentationParameters->Windowed ? "true" : "false", "\n",
      "    - Swap effect:        ", pPresentationParameters->SwapEffect, "\n"));

    // Black Desert creates a D3DDEVTYPE_NULLREF device and
    // expects this validation to not prevent a swapchain reset.
    if (likely(m_deviceType != D3DDEVTYPE_NULLREF) &&
        unlikely(!pPresentationParameters->Windowed &&
                 (pPresentationParameters->BackBufferWidth  == 0
               || pPresentationParameters->BackBufferHeight == 0))) {
      return D3DERR_INVALIDCALL;
    }

    if (backBufferFmt != D3D9Format::Unknown && !unlockedFormats) {
      if (!IsSupportedBackBufferFormat(backBufferFmt)) {
        Logger::err(str::format("D3D9DeviceEx::ResetSwapChain: Unsupported backbuffer format: ",
          EnumerateFormat(pPresentationParameters->BackBufferFormat)));
        return D3DERR_INVALIDCALL;
      }
    }

    if (m_implicitSwapchain != nullptr) {
      HRESULT hr = m_implicitSwapchain->Reset(pPresentationParameters, pFullscreenDisplayMode);
      if (FAILED(hr))
        return hr;
    }
    else {
      m_implicitSwapchain = new D3D9SwapChainEx(this, pPresentationParameters, pFullscreenDisplayMode, true);
      m_mostRecentlyUsedSwapchain = m_implicitSwapchain.ptr();
    }

    if (pPresentationParameters->EnableAutoDepthStencil) {
      D3D9_COMMON_TEXTURE_DESC desc;
      desc.Width              = pPresentationParameters->BackBufferWidth;
      desc.Height             = pPresentationParameters->BackBufferHeight;
      desc.Depth              = 1;
      desc.ArraySize          = 1;
      desc.MipLevels          = 1;
      desc.Usage              = D3DUSAGE_DEPTHSTENCIL;
      desc.Format             = EnumerateFormat(pPresentationParameters->AutoDepthStencilFormat);
      desc.Pool               = D3DPOOL_DEFAULT;
      desc.Discard            = (pPresentationParameters->Flags & D3DPRESENTFLAG_DISCARD_DEPTHSTENCIL) != 0;
      desc.MultiSample        = pPresentationParameters->MultiSampleType;
      desc.MultisampleQuality = pPresentationParameters->MultiSampleQuality;
      desc.IsBackBuffer       = FALSE;
      desc.IsAttachmentOnly   = TRUE;
      desc.IsLockable         = IsLockableDepthStencilFormat(desc.Format);

      if (FAILED(D3D9CommonTexture::NormalizeTextureProperties(this, D3DRTYPE_SURFACE, &desc)))
        return D3DERR_NOTAVAILABLE;

      m_autoDepthStencil = new D3D9Surface(this, &desc, IsExtended(), nullptr, nullptr);
      m_initializer->InitTexture(m_autoDepthStencil->GetCommonTexture());
      SetDepthStencilSurface(m_autoDepthStencil.ptr());
      m_losableResourceCounter++;
    }

    if (!IsExtended()) {
      SetRenderTarget(0, m_implicitSwapchain->GetBackBuffer(0));
    } else {
      // Extended devices will not reset the MinZ/MaxZ viewport values
      const float MinZ = m_state.viewport.MinZ;
      const float MaxZ = m_state.viewport.MaxZ;

      SetRenderTarget(0, m_implicitSwapchain->GetBackBuffer(0));

      // Previous MinZ/MaxZ values (saved above) need to be restored
      m_state.viewport.MinZ = MinZ;
      m_state.viewport.MaxZ = MaxZ;
    }

    // Force this if we end up binding the same RT to make scissor change go into effect.
    BindViewportAndScissor();

    return D3D_OK;
  }


  HRESULT D3D9DeviceEx::InitialReset(D3DPRESENT_PARAMETERS* pPresentationParameters, D3DDISPLAYMODEEX* pFullscreenDisplayMode) {
    ResetState(pPresentationParameters);

    HRESULT hr = ResetSwapChain(pPresentationParameters, pFullscreenDisplayMode);
    if (FAILED(hr))
      return hr;

    Flush();
    SynchronizeCsThread(DxvkCsThread::SynchronizeAll);

    return D3D_OK;
  }

  void D3D9DeviceEx::TrackBufferSequenceNumber(
        D3D9CommonBuffer* pResource) {
    uint64_t sequenceNumber = GetCurrentSequenceNumber();
    pResource->TrackBufferSequenceNumber(sequenceNumber);
  }

  void D3D9DeviceEx::TrackTextureMappingBufferSequenceNumber(
      D3D9CommonTexture* pResource,
      UINT Subresource) {
    uint64_t sequenceNumber = GetCurrentSequenceNumber();
    pResource->TrackMappingBufferSequenceNumber(Subresource, sequenceNumber);
  }

  uint64_t D3D9DeviceEx::GetCurrentSequenceNumber() {
    // We do not flush empty chunks, so if we are tracking a resource
    // immediately after a flush, we need to use the sequence number
    // of the previously submitted chunk to prevent deadlocks.
    return m_csChunk->empty() ? m_csSeqNum : m_csSeqNum + 1;
  }


  void* D3D9DeviceEx::MapTexture(D3D9CommonTexture* pTexture, UINT Subresource) {
    // Will only be called inside the device lock
    void *ptr = pTexture->GetData(Subresource);

#ifdef DXVK_USE_UNMAPPABLE_MEMORY
    if (likely(pTexture->GetMapMode() == D3D9_COMMON_TEXTURE_MAP_MODE_UNMAPPABLE)) {
      m_mappedTextures.insert(pTexture);
    }
#endif

    return ptr;
  }

  void D3D9DeviceEx::TouchMappedTexture(D3D9CommonTexture* pTexture) {
#ifdef DXVK_USE_UNMAPPABLE_MEMORY
    if (pTexture->GetMapMode() != D3D9_COMMON_TEXTURE_MAP_MODE_UNMAPPABLE)
      return;

    D3D9DeviceLock lock = LockDevice();
    m_mappedTextures.touch(pTexture);
#endif
  }

  void D3D9DeviceEx::RemoveMappedTexture(D3D9CommonTexture* pTexture) {
#ifdef DXVK_USE_UNMAPPABLE_MEMORY
    if (pTexture->GetMapMode() != D3D9_COMMON_TEXTURE_MAP_MODE_UNMAPPABLE)
      return;

    D3D9DeviceLock lock = LockDevice();
    m_mappedTextures.remove(pTexture);
#endif
  }

  void D3D9DeviceEx::UnmapTextures() {
    // Will only be called inside the device lock

#ifdef DXVK_USE_UNMAPPABLE_MEMORY
    uint32_t mappedMemory = m_memoryAllocator.getStats().memoryMapped;
    if (likely(mappedMemory < uint32_t(m_d3d9Options.textureMemory)))
      return;

    uint32_t threshold = (m_d3d9Options.textureMemory / 4) * 3;

    auto iter = m_mappedTextures.leastRecentlyUsedIter();
    while (m_memoryAllocator.getStats().memoryMapped >= threshold && iter != m_mappedTextures.leastRecentlyUsedEndIter()) {
      if (unlikely((*iter)->IsAnySubresourceLocked() != 0)) {
        iter++;
        continue;
      }
      (*iter)->UnmapData();

      iter = m_mappedTextures.remove(iter);
    }
#endif
  }

  ////////////////////////////////////
  // D3D9 Device Lost
  ////////////////////////////////////

  void D3D9DeviceEx::NotifyFullscreen(HWND window, bool fullscreen) {
    D3D9DeviceLock lock = LockDevice();

    if (fullscreen) {
      if (unlikely(window != m_fullscreenWindow && m_fullscreenWindow != NULL)) {
        Logger::warn("Multiple fullscreen windows detected.");
      }
      m_fullscreenWindow = window;
    } else {
      if (unlikely(m_fullscreenWindow != window)) {
        Logger::warn("Window was not fullscreen in the first place.");
      } else {
        m_fullscreenWindow = 0;
      }
    }
  }

  void D3D9DeviceEx::NotifyWindowActivated(HWND window, bool activated) {
    D3D9DeviceLock lock = LockDevice();

    if (g_Game && g_Game->m_VR && g_Game->m_VR->m_IsVREnabled)
      return;

    if (likely(!m_d3d9Options.deviceLossOnFocusLoss || IsExtended()))
      return;

    if (activated && m_deviceLostState == D3D9DeviceLostState::Lost) {
      Logger::info("Device not reset");
      m_deviceLostState = D3D9DeviceLostState::NotReset;
    } else if (!activated && m_deviceLostState != D3D9DeviceLostState::Lost && m_fullscreenWindow == window) {
      Logger::info("Device lost");
      m_deviceLostState = D3D9DeviceLostState::Lost;
      m_fullscreenWindow = NULL;
    }
  }

  ////////////////////////////////////
  // D3D9 Device Specialization State
  ////////////////////////////////////

  void D3D9DeviceEx::UpdateAlphaTestSpec(VkCompareOp alphaOp, uint32_t precision) {
    bool dirty  = m_specInfo.set<SpecAlphaCompareOp>(uint32_t(alphaOp));
         dirty |= m_specInfo.set<SpecAlphaPrecisionBits>(precision);

    if (dirty)
      m_dirty.set(D3D9DeviceDirtyFlag::SpecializationEntries);
  }


  void D3D9DeviceEx::UpdateVertexBoolSpec(uint32_t value) {
    if (m_specInfo.set<SpecVertexShaderBools>(value))
      m_dirty.set(D3D9DeviceDirtyFlag::SpecializationEntries);
  }


  void D3D9DeviceEx::UpdatePixelBoolSpec(uint32_t value) {
    if (m_specInfo.set<SpecPixelShaderBools>(value))
      m_dirty.set(D3D9DeviceDirtyFlag::SpecializationEntries);
  }


  void D3D9DeviceEx::UpdatePixelShaderSamplerSpec(uint32_t types, uint32_t projections, uint32_t fetch4) {
    bool dirty  = m_specInfo.set<SpecSamplerType>(types);
         dirty |= m_specInfo.set<SpecSamplerProjected>(projections);
         dirty |= m_specInfo.set<SpecSamplerFetch4>(fetch4);

    if (dirty)
      m_dirty.set(D3D9DeviceDirtyFlag::SpecializationEntries);
  }


  void D3D9DeviceEx::UpdateCommonSamplerSpec(uint32_t nullMask, uint32_t depthMask, uint32_t drefMask) {
    bool dirty  = m_specInfo.set<SpecSamplerDepthMode>(depthMask);
         dirty |= m_specInfo.set<SpecSamplerNull>(nullMask);
         dirty |= m_specInfo.set<SpecSamplerDrefClamp>(drefMask);

    if (dirty)
      m_dirty.set(D3D9DeviceDirtyFlag::SpecializationEntries);
  }


  void D3D9DeviceEx::UpdatePointModeSpec(uint32_t mode) {
    if (m_specInfo.set<SpecPointMode>(mode))
      m_dirty.set(D3D9DeviceDirtyFlag::SpecializationEntries);
  }


  void D3D9DeviceEx::UpdateFogModeSpec(bool fogEnabled, D3DFOGMODE vertexFogMode, D3DFOGMODE pixelFogMode) {
    bool dirty  = m_specInfo.set<SpecFogEnabled>(fogEnabled);
         dirty |= m_specInfo.set<SpecVertexFogMode>(vertexFogMode);
         dirty |= m_specInfo.set<SpecPixelFogMode>(pixelFogMode);

    if (dirty)
      m_dirty.set(D3D9DeviceDirtyFlag::SpecializationEntries);
  }


  void D3D9DeviceEx::BindSpecConstants() {
    if (!m_dirty.test(D3D9DeviceDirtyFlag::SpecializationEntries))
      return;

    EmitCs([cSpecInfo = m_specInfo](DxvkContext* ctx) {
      for (size_t i = 0; i < cSpecInfo.data.size(); i++)
        ctx->setSpecConstant(VK_PIPELINE_BIND_POINT_GRAPHICS, i, cSpecInfo.data[i]);
    });

    // Write spec constants into buffer for fast-linked pipelines to use it.
    if (m_usingGraphicsPipelines) {
      // TODO: Make uploading specialization information less naive.
      auto mapPtr = m_specBuffer.AllocSlice();
      memcpy(mapPtr, m_specInfo.data.data(), D3D9SpecializationInfo::UBOSize);
    }

    m_dirty.clr(D3D9DeviceDirtyFlag::SpecializationEntries);
  }


  GpuFlushType D3D9DeviceEx::GetMaxFlushType() const {
    if (m_d3d9Options.reproducibleCommandStream)
      return GpuFlushType::ExplicitFlush;
    else if (m_dxvkDevice->perfHints().preferRenderPassOps)
      return GpuFlushType::ImplicitStrongHint;
    else
      return GpuFlushType::ImplicitWeakHint;
  }

}


namespace dxvk {
  // BMVR foveated rendering (fixed, around the lens centre). Shading rate
  // image per eye: one R8_UINT texel per m_bmvrFovTexel pixels, rings by
  // distance from the centre in units of half the eye height:
  //   < r1 1x1, r1..r2 2x1 / 1x2 (coarse along the axis pointing away from
  //   the centre), r2..r3 2x2, > r3 4x4 (clamped by the driver to its
  //   largest supported rate, 2x2 on RDNA4).
  // soft > 0: each edge becomes a band of that width centred on the radius;
  // a texel in it goes coarser when its noise value is below its position
  // across the band (0 inner side .. 1 outer side). One noise value per texel
  // for all edges keeps the rings nested. The noise is fixed per texel
  // (interleaved gradient noise), so a moving centre does not re-roll it.
  // Ring layout adapted from HL2VR (OpenVRDirectMode.cpp, VRS map).
  void D3D9DeviceEx::BmvrFoveationBuild(BmvrFovMap& map, int eyeIndex, uint32_t eyeW, uint32_t eyeH,
      int32_t cx, int32_t cy, const float r[3], float soft, uint32_t level) {
    const VkExtent2D texel = m_bmvrFovTexel;
    const uint32_t tw = (eyeW + texel.width - 1u) / texel.width;
    const uint32_t th = (eyeH + texel.height - 1u) / texel.height;

    // Rebuilt when the eye-tracked centre moves (a few times a second), on
    // the D3D thread: squared distances, no per-texel sqrt.
    std::vector<uint8_t> data(size_t(tw) * th);
    const float halfH = 0.5f * float(eyeH);
    const float r1 = r[0] * halfH, r2 = r[1] * halfH, r3 = r[2] * halfH;
    const float r1s = r1 * r1, r2s = r2 * r2, r3s = r3 * r3;
    const float band = soft * halfH;
    // Squared distances where the outermost band ends: inside r1 - band/2 all
    // texels are 1x1 without the sqrt.
    const float hb = 0.5f * band;
    const float sharpS = band > 0.f && r1 > hb ? (r1 - hb) * (r1 - hb) : (band > 0.f ? 0.f : r1s);
    const float centreX = (float(cx) + 0.5f) * float(texel.width);
    const float centreY = (float(cy) + 0.5f) * float(texel.height);
    uint32_t counts[4] = { };

    for (uint32_t y = 0; y < th; y++) {
      const float dy = (float(y) + 0.5f) * float(texel.height) - centreY;
      const float dy2 = dy * dy;
      uint8_t* row = &data[size_t(y) * tw];
      for (uint32_t x = 0; x < tw; x++) {
        const float dx = (float(x) + 0.5f) * float(texel.width) - centreX;
        const float d2 = dx * dx + dy2;
        // Rate texel value: (log2(width) << 2) | log2(height)
        uint8_t v;
        int ring;
        if (band > 0.f && d2 >= sharpS) {
          // Interleaved gradient noise (Jimenez 2014): even spread, no clumps
          float n = 0.06711056f * float(x) + 0.00583715f * float(y);
          n = 52.9829189f * (n - std::floor(n));
          n -= std::floor(n);
          const float d = std::sqrt(d2);
          ring = 0;
          const float rr[3] = { r1, r2, r3 };
          for (int k = 0; k < 3; k++) {
            const float t = std::clamp((d - (rr[k] - hb)) / band, 0.f, 1.f);
            if (n < t)
              ring = k + 1;
            else
              break;
          }
        } else {
          ring = d2 < r1s ? 0 : d2 < r2s ? 1 : d2 < r3s ? 2 : 3;
        }
        static const uint8_t kRate[4] = { 0u, 0u, 5u, 10u };
        v = ring == 1 ? (dx * dx >= dy2 ? 4u : 1u) : kRate[ring];
        row[x] = v;
        counts[ring]++;
      }
    }

    DxvkBufferCreateInfo bufInfo;
    bufInfo.size   = data.size();
    bufInfo.usage  = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bufInfo.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
    bufInfo.access = VK_ACCESS_TRANSFER_READ_BIT;
    bufInfo.debugName = "BMVR foveation staging";
    Rc<DxvkBuffer> staging = m_dxvkDevice->createBuffer(bufInfo,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    std::memcpy(staging->mapPtr(0), data.data(), data.size());

    // Same size: upload into the existing image. The copy is ordered after
    // the GPU's earlier reads of it by DXVK's barriers (the image's stages
    // include the shading rate stage), so passes already recorded keep the
    // old map and later ones get the new one.
    const bool reuse = map.view != nullptr
      && map.view->image()->info().extent.width == tw
      && map.view->image()->info().extent.height == th;

    if (reuse) {
      // Ring/soft/level changes (panel) are always logged; gaze-only moves are not
      const bool settingsChanged = map.r[0] != r[0] || map.r[1] != r[1] || map.r[2] != r[2]
        || map.soft != soft || map.level != level;
      if (settingsChanged)
        bmvr::Log("Foveation map %c settings: rings %.2f/%.2f/%.2f soft %.2f level %u",
          eyeIndex == 0 ? 'L' : 'R', r[0], r[1], r[2], soft, level);

      EmitCs([
        cImage   = map.view->image(),
        cStaging = std::move(staging),
        cExtent  = VkExtent3D { tw, th, 1u }
      ] (DxvkContext* ctx) {
        VkImageSubresourceLayers layers = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u };
        ctx->copyBufferToImage(cImage, layers, VkOffset3D { 0, 0, 0 }, cExtent,
          cStaging, 0, 0, 0, VK_FORMAT_R8_UINT);
      });

      map.cx = cx;
      map.cy = cy;
      map.r[0] = r[0];
      map.r[1] = r[1];
      map.r[2] = r[2];
      map.soft = soft;
      map.level = level;
      map.uploads++;

      // Log the first few moves, then only a count (eye-tracked: many)
      if (map.uploads <= 3u || (map.uploads % 500u) == 0u)
        bmvr::Log("Foveation map %c re-upload #%u: centre px %.0f,%.0f, rings %.2f/%.2f/%.2f soft %.2f",
          eyeIndex == 0 ? 'L' : 'R', map.uploads, centreX, centreY, r[0], r[1], r[2], soft);
      return;
    }

    DxvkImageCreateInfo imgInfo;
    imgInfo.type        = VK_IMAGE_TYPE_2D;
    imgInfo.format      = VK_FORMAT_R8_UINT;
    imgInfo.sampleCount = VK_SAMPLE_COUNT_1_BIT;
    imgInfo.extent      = { tw, th, 1u };
    imgInfo.numLayers   = 1u;
    imgInfo.mipLevels   = 1u;
    imgInfo.usage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT
                        | VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
    imgInfo.stages      = VK_PIPELINE_STAGE_TRANSFER_BIT
                        | VK_PIPELINE_STAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
    imgInfo.access      = VK_ACCESS_TRANSFER_WRITE_BIT
                        | VK_ACCESS_FRAGMENT_SHADING_RATE_ATTACHMENT_READ_BIT_KHR;
    imgInfo.tiling      = VK_IMAGE_TILING_OPTIMAL;
    imgInfo.layout      = VK_IMAGE_LAYOUT_GENERAL;
    imgInfo.debugName   = eyeIndex == 0 ? "BMVR foveation L" : "BMVR foveation R";
    Rc<DxvkImage> image = m_dxvkDevice->createImage(imgInfo, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

    DxvkImageViewKey viewKey;
    viewKey.viewType   = VK_IMAGE_VIEW_TYPE_2D;
    viewKey.format     = VK_FORMAT_R8_UINT;
    viewKey.usage      = VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
    viewKey.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
    viewKey.mipIndex   = 0u;
    viewKey.mipCount   = 1u;
    viewKey.layerIndex = 0u;
    viewKey.layerCount = 1u;
    Rc<DxvkImageView> view = image->createView(viewKey);

    EmitCs([
      cImage   = image,
      cStaging = std::move(staging),
      cExtent  = VkExtent3D { tw, th, 1u }
    ] (DxvkContext* ctx) {
      VkImageSubresourceLayers layers = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u };
      ctx->copyBufferToImage(cImage, layers, VkOffset3D { 0, 0, 0 }, cExtent,
        cStaging, 0, 0, 0, VK_FORMAT_R8_UINT);
    });

    map.view  = std::move(view);
    map.w     = eyeW;
    map.h     = eyeH;
    map.cx    = cx;
    map.cy    = cy;
    map.r[0]  = r[0];
    map.r[1]  = r[1];
    map.r[2]  = r[2];
    map.soft  = soft;
    map.level = level;

    const float n = float(tw * th) / 100.f;
    bmvr::Log("Foveation map %c: eye %ux%u texel %ux%u -> %ux%u, centre px %.0f,%.0f, rings %.2f/%.2f/%.2f soft %.2f, "
      "1x1 %.0f%% 2x1/1x2 %.0f%% 2x2 %.0f%% 4x4 %.0f%%",
      eyeIndex == 0 ? 'L' : 'R', eyeW, eyeH, texel.width, texel.height, tw, th, centreX, centreY,
      r[0], r[1], r[2], soft, counts[0] / n, counts[1] / n, counts[2] / n, counts[3] / n);
  }


  void D3D9DeviceEx::BmvrFoveationSelect(int stereoEye, uint32_t eyeW, uint32_t eyeH, float centreU, float centreV) {
    D3D9DeviceLock lock = LockDevice();

    const auto& fsrFeatures = m_dxvkDevice->features().khrFragmentShadingRate;
    Rc<DxvkImageView> want;

    const uint32_t level = bmvr::g_Foveated > 0 ? uint32_t(bmvr::g_Foveated) : 0u;

    if (fsrFeatures.attachmentFragmentShadingRate && level
     && stereoEye >= 1 && stereoEye <= 3 && eyeW >= 64u && eyeH >= 64u) {
      if (!m_bmvrFovTexel.width) {
        // Texel size: 16 px (HL2VR's choice), clamped to the device range
        const auto& props = m_dxvkDevice->properties().khrFragmentShadingRate;
        const VkExtent2D lo = props.minFragmentShadingRateAttachmentTexelSize;
        const VkExtent2D hi = props.maxFragmentShadingRateAttachmentTexelSize;
        m_bmvrFovTexel.width  = std::clamp(16u, std::max(lo.width, 1u),  std::max(hi.width, 1u));
        m_bmvrFovTexel.height = std::clamp(16u, std::max(lo.height, 1u), std::max(hi.height, 1u));
        bmvr::Log("Foveation: texel %ux%u (device %ux%u..%ux%u), max fragment %ux%u, MSAA with rates %d",
          m_bmvrFovTexel.width, m_bmvrFovTexel.height, lo.width, lo.height, hi.width, hi.height,
          props.maxFragmentSize.width, props.maxFragmentSize.height,
          int(props.fragmentShadingRateWithCustomSampleLocations));
      }

      // Radii are tuned on the PS VR2; the scale keeps them the same angle on other headsets.
      const float ringScale = std::clamp(bmvr::g_FoveatedRingScale, 0.25f, 4.0f);
      // Map 3 = scope picture: all 2x2 (ScopePipCoarse 1) or all 4x4.
      const bool scope = stereoEye == 3;
      const float scopeHalf = bmvr::g_ScopePipCoarse < 1.5f ? 100.f : 0.f;
      const float r[3] = {
        scope ? 0.f : std::clamp(bmvr::g_FoveatedInner, 0.05f, 2.0f) * ringScale,
        scope ? 0.f : std::clamp(std::max(bmvr::g_FoveatedMid, bmvr::g_FoveatedInner), 0.05f, 3.0f) * ringScale,
        scope ? scopeHalf : std::clamp(std::max(bmvr::g_FoveatedOuter, bmvr::g_FoveatedMid), 0.05f, 4.0f) * ringScale };

      const int32_t cx = int32_t(std::floor(std::clamp(centreU, 0.f, 1.f) * float(eyeW) / float(m_bmvrFovTexel.width)));
      const int32_t cy = int32_t(std::floor(std::clamp(centreV, 0.f, 1.f) * float(eyeH) / float(m_bmvrFovTexel.height)));

      const float soft = scope ? 0.f : std::clamp(bmvr::g_FoveatedSoftEdge, 0.0f, 0.3f) * ringScale;

      BmvrFovMap& map = m_bmvrFovMap[stereoEye - 1];
      if (map.view == nullptr || map.w != eyeW || map.h != eyeH || map.cx != cx || map.cy != cy
       || map.r[0] != r[0] || map.r[1] != r[1] || map.r[2] != r[2] || map.soft != soft || map.level != level)
        BmvrFoveationBuild(map, stereoEye - 1, eyeW, eyeH, cx, cy, r, soft, level);

      want = map.view;
    }

    if (m_bmvrFovBoundValid && want == m_bmvrFovBound)
      return;

    m_bmvrFovBound = want;
    m_bmvrFovBoundValid = true;

    if (!fsrFeatures.attachmentFragmentShadingRate)
      return;

    EmitCs([
      cView  = std::move(want),
      cTexel = m_bmvrFovTexel
    ] (DxvkContext* ctx) {
      ctx->bmvrSetShadingRateImage(cView, cTexel);
    });
  }
}


namespace bmvr {
  // Eye MSAA post switch (see D3D9CommonTexture::BmvrRetired). Retire: resolve
  // the eye colour (if written) and depth (sample 0) once, then the rest of the
  // eye's frame runs at 1x. Begin: back to the multisampled images for the
  // next scene (the caller clears them right after).
  static void MsaaEyeSet(IDirect3DDevice9* device, IDirect3DSurface9* color, IDirect3DSurface9* depth, bool retire) {
    if (!device)
      return;
    auto* dev = static_cast<dxvk::D3D9DeviceEx*>(device);
    dev->BmvrSetMsaaEyeRetired(color, depth, retire);
  }
  void FoveationSelect(IDirect3DDevice9* device, int stereoEye, uint32_t eyeW, uint32_t eyeH, float centreU, float centreV) {
    if (!device)
      return;
    static_cast<dxvk::D3D9DeviceEx*>(device)->BmvrFoveationSelect(stereoEye, eyeW, eyeH, centreU, centreV);
  }
  bool FoveationAvailable(IDirect3DDevice9* device) {
    if (!device)
      return false;
    return static_cast<dxvk::D3D9DeviceEx*>(device)->GetDXVKDevice()->features().khrFragmentShadingRate.attachmentFragmentShadingRate;
  }
  void MsaaEyeRetire(IDirect3DDevice9* device, IDirect3DSurface9* color, IDirect3DSurface9* depth) {
    MsaaEyeSet(device, color, depth, true);
  }
  void MsaaEyeBegin(IDirect3DDevice9* device, IDirect3DSurface9* color, IDirect3DSurface9* depth) {
    MsaaEyeSet(device, color, depth, false);
  }
  void MsaaDepthStateText(IDirect3DSurface9* depth, char* out, size_t outSize) {
    if (!out || !outSize)
      return;
    out[0] = 0;
    if (!depth)
      return;
    dxvk::D3D9CommonTexture* tex = static_cast<dxvk::D3D9Surface*>(depth)->GetCommonTexture();
    if (!tex || tex->Desc()->MultiSample == D3DMULTISAMPLE_NONE)
      return;
    std::snprintf(out, outSize, " ms=%u ret=%d pend=%d sic=%d", uint32_t(tex->Desc()->MultiSample),
      tex->BmvrRetired() ? 1 : 0, tex->BmvrDepthPending() ? 1 : 0, tex->BmvrStandInClear() ? 1 : 0);
  }
}

namespace dxvk {
  void D3D9DeviceEx::BmvrWaitPipelines(bool wait) {
    D3D9DeviceLock lock = LockDevice();
    EmitCs([cWait = wait] (DxvkContext* ctx) {
      ctx->bmvrWaitPipelines(cWait);
    });
  }


  void D3D9DeviceEx::BmvrSetMsaaEyeRetired(IDirect3DSurface9* color, IDirect3DSurface9* depth, bool retire) {
    D3D9DeviceLock lock = LockDevice();
    bool changed = false;
    if (color && depth) {
      D3D9CommonTexture* ctex = static_cast<D3D9Surface*>(color)->GetCommonTexture();
      D3D9CommonTexture* dtex = static_cast<D3D9Surface*>(depth)->GetCommonTexture();
      if (ctex && dtex && ctex->Desc()->MultiSample != D3DMULTISAMPLE_NONE
          && dtex->Desc()->MultiSample == ctex->Desc()->MultiSample && dtex->IsDepthStencil())
        ctex->BmvrSetEyeDepth(depth);
    }
    for (IDirect3DSurface9* s : { color, depth }) {
      if (!s)
        continue;
      D3D9CommonTexture* tex = static_cast<D3D9Surface*>(s)->GetCommonTexture();
      if (!tex || tex->Desc()->MultiSample == D3DMULTISAMPLE_NONE)
        continue;
      if (tex->BmvrRetired() == retire && (retire || !tex->IsDepthStencil()))
        continue;
      if (BmvrCopyDebtTouches(tex))
        BmvrPayCopyDebt("eye MSAA retire/unretire");
      if (retire) {
        // Colour: resolve now. Depth (sample 0): only when a later draw tests
        // or writes depth (see PrepareDraw); otherwise never.
        if (tex->IsDepthStencil())
          tex->BmvrSetDepthPending(true);
        else
          BmvrResolveMsaaForSample(tex);
        ++g_bmvrMsaaStats.retires;
      }
      if (tex->BmvrRetired() != retire)
        changed = true;
      tex->BmvrSetRetired(retire);
      if (!retire && tex->IsDepthStencil()) {
        // The 1x depth doubles as the stand-in for this eye's 1x passes: they
        // start from a cleared buffer, as with the 1x eye depth (cleared in
        // BindFramebuffer on first use, usually never).
        tex->BmvrSetDepthPending(false);
        tex->BmvrSetStandInClear(true);
      }
    }
    if (changed) {
      m_dirty.set(D3D9DeviceDirtyFlag::Framebuffer);
      // RT0's active sample count changed: alpha to coverage may switch.
      UpdateAlphaToCoverangeAndAlphaTest();
    }
  }
}

// BMVR PostCopySwap (see d3d9_device.h). The engine's post chain copies the
// eye into _rt_FullFrameFB twice per eye (start of post, after
// engine_post_nxtgen), and each copy is followed by a full-screen opaque draw
// on the eye. Swapping the storage moves the content without a copy; the eye's
// old content is only needed if something reads the eye (or writes the FB)
// before that draw, and then the original copy runs at that point.
namespace {
  struct BmvrCopySwapStats {
    uint32_t swaps = 0, overwritten = 0, paid = 0, refused = 0;
    const char* lastPay = "";
    const char* lastRefuse = "";
    const char* lastKeep = "";
    uint64_t t0 = 0;
  } g_bmvrSwapStats;
  int g_bmvrSwapLog = 0;
}

namespace dxvk {
  static bool BmvrSameImageInfo(const Rc<DxvkImage>& a, const Rc<DxvkImage>& b) {
    const DxvkImageCreateInfo& x = a->info();
    const DxvkImageCreateInfo& y = b->info();
    if (x.type != y.type || x.format != y.format || x.flags != y.flags || x.sampleCount != y.sampleCount
     || x.extent.width != y.extent.width || x.extent.height != y.extent.height || x.extent.depth != y.extent.depth
     || x.numLayers != y.numLayers || x.mipLevels != y.mipLevels || x.usage != y.usage
     || x.stages != y.stages || x.access != y.access || x.tiling != y.tiling || x.layout != y.layout
     || x.shared || y.shared || x.transient != y.transient
     || x.sharing.mode != DxvkSharedHandleMode::None || y.sharing.mode != DxvkSharedHandleMode::None
     || x.viewFormatCount != y.viewFormatCount || a->memFlags() != b->memFlags())
      return false;
    for (uint32_t i = 0; i < x.viewFormatCount; i++)
      if (x.viewFormats[i] != y.viewFormats[i])
        return false;
    return x.mipLevels == 1u && x.numLayers == 1u && x.sampleCount == VK_SAMPLE_COUNT_1_BIT;
  }

  void D3D9DeviceEx::BmvrCopyDebtStatsTick() {
    BmvrCopySwapStats& s = g_bmvrSwapStats;
    const uint64_t now = GetTickCount64();
    if (!s.t0)
      s.t0 = now;
    // A mode change (panel / cvar A/B) flushes the stats and logs the next decisions again.
    static int s_mode = -1;
    const int mode = (bmvr::g_PostCopySwap ? 1 : 0) + 2 * int(bmvr::g_PostCopySwapAlpha + 0.5f);
    const bool modeChanged = s_mode >= 0 && mode != s_mode;
    s_mode = mode;
    if (modeChanged) {
      g_bmvrSwapLog = 0;
      bmvr::Log("PostCopySwap: mode now on=%d alpha=%d", mode & 1, mode >> 1);
    }
    if (now - s.t0 < 10000 && !modeChanged)
      return;
    if (s.swaps || s.refused)
      bmvr::Log("PostCopySwap (10 s): swaps %u, overwritten (no copy) %u, paid back (copy) %u [last: %s], refused %u [last: %s], kept debt at a draw [last: %s]",
        s.swaps, s.overwritten, s.paid, s.lastPay, s.refused, s.lastRefuse, s.lastKeep);
    s = BmvrCopySwapStats{};
    s.t0 = now;
  }

  bool D3D9DeviceEx::BmvrTrySwapCopy(D3D9Surface* src, D3D9Surface* dst, const RECT* srcRect, const RECT* dstRect) {
    if (!bmvr::g_PostCopySwap || bmvr::g_PostSwapArmThread != GetCurrentThreadId())
      return false;
    bmvr::g_PostSwapArmThread = 0;   // one copy per arm
    auto refuse = [&](const char* why) {
      ++g_bmvrSwapStats.refused;
      g_bmvrSwapStats.lastRefuse = why;
      if (g_bmvrSwapLog < 24) {
        bmvr::Log("PostCopySwap: copy not swapped (%s)", why);
        ++g_bmvrSwapLog;
      }
      BmvrCopyDebtStatsTick();
      return false;
    };
    D3D9CommonTexture* s = src->GetCommonTexture();
    D3D9CommonTexture* d = dst->GetCommonTexture();
    if (!s || !d || s == d || s->IsNull() || d->IsNull())
      return refuse("textures");
    if (src->GetSubresource() != 0 || dst->GetSubresource() != 0)
      return refuse("subresource");
    if (s->IsDepthStencil() || d->IsDepthStencil())
      return refuse("depth");
    if (s->Desc()->MultiSample != D3DMULTISAMPLE_NONE && !s->BmvrRetired())
      return refuse("source multisampled, not retired");
    if (d->Desc()->MultiSample != D3DMULTISAMPLE_NONE)
      return refuse("dest multisampled");
    if (s->Desc()->Format != d->Desc()->Format)
      return refuse("format");
    if (s->IsAutomaticMip() || d->IsAutomaticMip() || s->Desc()->Discard || d->Desc()->Discard)
      return refuse("mips/discard");
    Rc<DxvkImage> si = s->BmvrActiveImage();
    Rc<DxvkImage> di = d->GetImage();
    if (si == nullptr || di == nullptr || si == di)
      return refuse("images");
    if (!BmvrSameImageInfo(si, di)) {
      if (g_bmvrSwapLog < 24) {
        const DxvkImageCreateInfo& x = si->info();
        const DxvkImageCreateInfo& y = di->info();
        bmvr::Log("PostCopySwap: info eye/FB: fmt %d/%d flags 0x%x/0x%x samples %d/%d %ux%u/%ux%u layers %u/%u mips %u/%u usage 0x%x/0x%x stages 0x%x/0x%x access 0x%x/0x%x tiling %d/%d layout %d/%d shared %d/%d views %u/%u mem 0x%x/0x%x",
          int(x.format), int(y.format), x.flags, y.flags, int(x.sampleCount), int(y.sampleCount),
          x.extent.width, x.extent.height, y.extent.width, y.extent.height, x.numLayers, y.numLayers,
          x.mipLevels, y.mipLevels, x.usage, y.usage, x.stages, y.stages, x.access, y.access,
          int(x.tiling), int(y.tiling), int(x.layout), int(y.layout), int(x.shared), int(y.shared),
          x.viewFormatCount, y.viewFormatCount, si->memFlags(), di->memFlags());
      }
      return refuse("image create info differs");
    }
    const VkExtent3D e = si->info().extent;
    auto full = [&](const RECT* r) {
      return !r || (r->left == 0 && r->top == 0 && r->right == LONG(e.width) && r->bottom == LONG(e.height));
    };
    if (!full(srcRect) || !full(dstRect))
      return refuse("not a full copy");

    if (m_bmvrDebtEye != nullptr)
      BmvrPayCopyDebt("new swap");

    const int alphaTest = int(bmvr::g_PostCopySwapAlpha + 0.5f);
    Rc<DxvkImageView> clearView;
    if (alphaTest >= 2) {
      DxvkImageViewKey key;
      key.viewType = VK_IMAGE_VIEW_TYPE_2D;
      key.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      key.format = si->info().format;
      key.aspects = VK_IMAGE_ASPECT_COLOR_BIT;
      key.mipIndex = 0;
      key.mipCount = 1;
      key.layerIndex = 0;
      key.layerCount = 1;
      clearView = si->createView(key);
    }
    EmitCs([cA = si, cB = di, cView = clearView, cAlpha = alphaTest == 3 ? 1.0f : 0.0f] (DxvkContext* ctx) {
      ctx->bmvrSwapImageStorage(cA, cB);
      if (cView != nullptr) {
        // Test: the eye's owed content becomes a solid colour, so any later
        // use of the eye's old alpha shows in the image.
        VkClearValue v = { };
        v.color.float32[3] = cAlpha;
        ctx->clearImageView(cView, VkOffset3D { 0, 0, 0 }, cA->info().extent, VK_IMAGE_ASPECT_COLOR_BIT, v);
      }
    });
    m_bmvrDebtEye = src;
    m_bmvrDebtFb = dst;
    m_bmvrDebtEyeImage = si;
    m_bmvrDebtFbImage = di;
    s->SetNeedsReadback(0, true);
    d->SetNeedsReadback(0, true);
    ++g_bmvrSwapStats.swaps;
    if (g_bmvrSwapLog < 24) {
      bmvr::Log("PostCopySwap: swapped %ux%u fmt %d (eye %s)", e.width, e.height, int(si->info().format),
        s->BmvrRetired() ? "1x resolve" : "1x");
      ++g_bmvrSwapLog;
    }
    BmvrCopyDebtStatsTick();
    return true;
  }

  void D3D9DeviceEx::BmvrPayCopyDebt(const char* reason) {
    if (m_bmvrDebtEye == nullptr)
      return;
    D3D9CommonTexture* eye = m_bmvrDebtEye->GetCommonTexture();
    if (eye->BmvrActiveImage() != m_bmvrDebtEyeImage && g_bmvrSwapLog < 24) {
      bmvr::Log("PostCopySwap: eye image changed before the pay-back (%s)", reason);
      ++g_bmvrSwapLog;
    }
    const VkExtent3D e = m_bmvrDebtEyeImage->info().extent;
    const VkImageSubresourceLayers layers = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u };
    EmitCs([
      cDst = m_bmvrDebtEyeImage,
      cSrc = m_bmvrDebtFbImage,
      cLayers = layers,
      cExtent = e
    ] (DxvkContext* ctx) {
      ctx->copyImage(cDst, cLayers, VkOffset3D { 0, 0, 0 },
        cSrc, cLayers, VkOffset3D { 0, 0, 0 }, cExtent);
    });
    eye->SetNeedsReadback(0, true);
    m_bmvrDebtEye = nullptr;
    m_bmvrDebtFb = nullptr;
    m_bmvrDebtEyeImage = nullptr;
    m_bmvrDebtFbImage = nullptr;
    ++g_bmvrSwapStats.paid;
    g_bmvrSwapStats.lastPay = reason;
    if (g_bmvrSwapLog < 24) {
      bmvr::Log("PostCopySwap: paid back with a copy (%s)", reason);
      ++g_bmvrSwapLog;
    }
    BmvrCopyDebtStatsTick();
  }

  // The armed draw must write every pixel of RT0 without reading it.
  bool D3D9DeviceEx::BmvrFullOverwriteState(const char** why) {
    const auto& rs = m_state.renderStates;
    D3D9Surface* rt0 = m_state.renderTargets[0].ptr();
    if (!rt0) { *why = "no RT0"; return false; }
    if (rs[D3DRS_ALPHABLENDENABLE]) { *why = "blend on"; return false; }
    if (rs[D3DRS_ALPHATESTENABLE]) { *why = "alpha test"; return false; }
    // Source passes keep alpha writes off: RGB-only is a full overwrite when
    // the eye's alpha is not needed (PostCopySwapAlpha test, see bmvr_flags.h).
    const DWORD needMask = bmvr::g_PostCopySwapAlpha >= 0.5f ? 0x7u : 0xFu;
    if ((rs[ColorWriteIndex(0)] & needMask) != needMask) {
      *why = (rs[ColorWriteIndex(0)] & 0xFu) == 0x7u ? "colour write mask RGB only" : "colour write mask";
      return false;
    }
    if (m_state.depthStencil != nullptr && rs[D3DRS_ZENABLE] && rs[D3DRS_ZFUNC] != D3DCMP_ALWAYS) { *why = "depth test"; return false; }
    if (m_state.depthStencil != nullptr && rs[D3DRS_STENCILENABLE]) { *why = "stencil test"; return false; }
    if (rs[D3DRS_CLIPPLANEENABLE]) { *why = "clip planes"; return false; }
    const VkExtent2D ext = rt0->GetSurfaceExtent();
    const D3DVIEWPORT9& vp = m_state.viewport;
    if (vp.X != 0 || vp.Y != 0 || vp.Width < ext.width || vp.Height < ext.height) { *why = "viewport"; return false; }
    if (rs[D3DRS_SCISSORTESTENABLE]) {
      const RECT& sc = m_state.scissorRect;
      if (sc.left > 0 || sc.top > 0 || sc.right < LONG(ext.width) || sc.bottom < LONG(ext.height)) { *why = "scissor"; return false; }
    }
    const D3D9CommonShader* ps = GetCommonShader(m_state.pixelShader);
    if (ps && ps->BmvrUsesKill()) { *why = "pixel shader discards"; return false; }
    return true;
  }

  void D3D9DeviceEx::BmvrCopyDebtCheckDraw() {
    D3D9CommonTexture* eye = m_bmvrDebtEye->GetCommonTexture();
    D3D9CommonTexture* fb = m_bmvrDebtFb->GetCommonTexture();
    const auto& psMasks = PSShaderMasks();
    int eyeSlot = -1;
    for (uint32_t i = 0; i < m_state.renderTargets.size(); i++) {
      D3D9CommonTexture* tex = GetCommonTexture(m_state.renderTargets[i].ptr());
      if (!tex)
        continue;
      if (tex == fb)
        return BmvrPayCopyDebt("FB is a render target");
      const bool writes = (psMasks.rtMask & (1u << i)) && m_state.renderStates[ColorWriteIndex(i)] != 0;
      if (tex == eye && writes && eyeSlot < 0)
        eyeSlot = int(i);
    }
    for (uint32_t i = 0; i < m_state.textures->size(); i++) {
      if (m_state.textures[i] != nullptr && GetCommonTexture(m_state.textures[i]) == eye)
        return BmvrPayCopyDebt("eye sampled");
    }
    if (eyeSlot < 0) {
      // Draws that do not write the eye's colour (luminance queries) keep the debt.
      g_bmvrSwapStats.lastKeep = "draw without eye colour writes";
      return;
    }
    const bool armed = bmvr::g_FullOverwriteArmThread == GetCurrentThreadId();
    const char* why = armed ? "" : "eye drawn (not a marked full-screen pass)";
    if (armed && eyeSlot == 0 && BmvrFullOverwriteState(&why)) {
      bmvr::g_FullOverwriteArmThread = 0;
      m_bmvrDebtEye = nullptr;
      m_bmvrDebtFb = nullptr;
      m_bmvrDebtEyeImage = nullptr;
      m_bmvrDebtFbImage = nullptr;
      ++g_bmvrSwapStats.overwritten;
      if (g_bmvrSwapLog < 24) {
        bmvr::Log("PostCopySwap: eye fully overwritten, no copy needed");
        ++g_bmvrSwapLog;
      }
      BmvrCopyDebtStatsTick();
      return;
    }
    if (armed && eyeSlot != 0)
      why = "eye drawn as RT1-3";
    BmvrPayCopyDebt(why);
  }

  void D3D9DeviceEx::BmvrCopyDebtCheckClear(DWORD Flags) {
    if (!(Flags & D3DCLEAR_TARGET))
      return;
    for (uint32_t i = 0; i < m_state.renderTargets.size(); i++) {
      D3D9CommonTexture* tex = GetCommonTexture(m_state.renderTargets[i].ptr());
      if (BmvrCopyDebtTouches(tex))
        return BmvrPayCopyDebt("clear");
    }
  }
}

// The held weapon's draws (VR::QueueViewmodelDraws): on the thread that issues
// them, before and after the viewmodel list.
void BmvrSetWaitPipelines(IDirect3DDevice9* device, bool wait) {
  if (device)
    static_cast<dxvk::D3D9DeviceEx*>(device)->BmvrWaitPipelines(wait);
}
