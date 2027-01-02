#ifndef NOMINMAX
#define NOMINMAX
#endif
#define VK_USE_PLATFORM_WIN32_KHR
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#define XR_USE_GRAPHICS_API_VULKAN

#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include "../third_party/l4d2vr/dxvk_new/include/vulkan/include/vulkan/vulkan.h"
#include "../third_party/openxr/include/openxr/openxr.h"
#include "../third_party/openxr/include/openxr/openxr_platform.h"
#include "loading_letters.h"
#include "../src/openxr_bridge_protocol.h"
#include "frame_smoother.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cstring>
#include <share.h>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dxgi.lib")

namespace
{
    using Microsoft::WRL::ComPtr;

    constexpr uint32_t kDefaultTargetFrames = 180;
    constexpr uint32_t kDefaultWaitReadySeconds = 45;
    constexpr uint32_t kBlitDescriptorSetCount = L4D2VR_OPENXR_EYE_COUNT + L4D2VR_OPENXR_OVERLAY_COUNT;
    constexpr uint32_t kMaxOpenXrHudCurveSegments = 12;
    constexpr uint32_t kMaxOpenXrOverlayLayers = L4D2VR_OPENXR_OVERLAY_COUNT + kMaxOpenXrHudCurveSegments - 1;
    constexpr float kPi = 3.141592654f;

    double QpcNowMs()
    {
        static double s_toMs = 0.0;
        if (s_toMs == 0.0)
        {
            LARGE_INTEGER freq{};
            QueryPerformanceFrequency(&freq);
            s_toMs = freq.QuadPart ? 1000.0 / static_cast<double>(freq.QuadPart) : 0.0;
        }
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        return static_cast<double>(now.QuadPart) * s_toMs;
    }

    HANDLE OpenParentProcessHandle(DWORD parentPid)
    {
        if (parentPid == 0)
            return nullptr;
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, parentPid);
        if (process)
            return process;
        return OpenProcess(SYNCHRONIZE, FALSE, parentPid);
    }

    bool ParentProcessStillAlive(HANDLE parentProcess, DWORD* outWait = nullptr, DWORD* outExitCode = nullptr)
    {
        if (!parentProcess)
            return true;

        DWORD exitCode = 0;
        if (GetExitCodeProcess(parentProcess, &exitCode))
        {
            if (outExitCode)
                *outExitCode = exitCode;
            return exitCode == STILL_ACTIVE;
        }

        const DWORD wait = WaitForSingleObject(parentProcess, 0);
        if (outWait)
            *outWait = wait;
        // WAIT_FAILED used to be treated as "parent dead", which killed the
        // helper during CreateDevice and made the game wait 45s then quit.
        if (wait == WAIT_FAILED)
            return true;
        return wait == WAIT_TIMEOUT;
    }

    const char* EyeName(uint32_t eyeIndex)
    {
        switch (eyeIndex)
        {
        case L4D2VR_OPENXR_EYE_LEFT: return "left";
        case L4D2VR_OPENXR_EYE_RIGHT: return "right";
        default: return "unknown";
        }
    }

    const char* OverlayName(uint32_t overlayIndex)
    {
        switch (overlayIndex)
        {
        case L4D2VR_OPENXR_OVERLAY_MAIN_MENU: return "main_menu";
        case L4D2VR_OPENXR_OVERLAY_HUD: return "hud";
        default: return "unknown";
        }
    }

    struct Options
    {
        std::wstring logPath;
        std::wstring mappingName;
        uint32_t targetFrames = kDefaultTargetFrames;
        uint32_t waitReadySeconds = kDefaultWaitReadySeconds;
        // -1 auto (Oculus/Meta OpenXR), 0 off, 1 on.
        int swapProjectionEyes = -1;
        bool swapProjectionViewOrder = false;
        bool mirrorProjectionHorizontal = false;
        bool disableQuadOverlays = false;
        bool enableHandTracking = false;
        bool disableProjectionLayer = false;
        bool useSymmetricProjectionFov = false;
        // The game rendered each eye at exactly the runtime's per-eye FOV
        // (off-centre CViewSetup): submit that FOV, never crop.
        bool gameRendersRuntimeFov = false;
        // Eye swapchains at the game eye size (1:1 copy) when the game
        // supplies the FOV. false = runtime recommended size (resampled).
        bool swapchainAtSourceSize = true;
        // Eye blit does a box-filtered downscale to the recommended swapchain
        // size (wins over swapchainAtSourceSize). Default off (A/B).
        bool downsampleBox = false;
        bool useGameRenderPoseForProjection = false;
        int forceMonoProjectionEye = -1;
        int forceMonoProjectionView = -1;
        // -1 auto, 0 off (default — SteamVR was inverted with auto-on), 1 on.
        int flipSubmitY = 0;
        DWORD parentPid = 0;
    };

    class Logger
    {
    public:
        bool Open(const std::wstring& path)
        {
            if (path.empty())
                return true;

            m_File = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
            return m_File != nullptr;
        }

        ~Logger()
        {
            if (m_File)
                std::fclose(m_File);
        }

        void Print(const char* fmt, ...)
        {
            SYSTEMTIME st{};
            GetLocalTime(&st);

            char message[2048] = {};
            va_list args;
            va_start(args, fmt);
            std::vsnprintf(message, sizeof(message), fmt, args);
            va_end(args);

            char line[2300] = {};
            std::snprintf(
                line,
                sizeof(line),
                "[%04u-%02u-%02u %02u:%02u:%02u] %s\n",
                st.wYear,
                st.wMonth,
                st.wDay,
                st.wHour,
                st.wMinute,
                st.wSecond,
                message);

            OutputDebugStringA(line);
            std::fputs(line, stdout);
            std::fflush(stdout);

            if (m_File)
            {
                std::fputs(line, m_File);
                std::fflush(m_File);
            }
        }

    private:
        FILE* m_File = nullptr;
    };

    // Read wait (2026-12-14, phase drift; game Debug row "Wait for a late
    // frame", HelperReadWaitMs). The phase trace showed the game's handoffs
    // drifting onto this read in heavy scenes (render + copy ~ one frame):
    // a pair landing just after the read shows a frame late = one repeat +
    // one skip. When no new pair has come since the previous read, wait up
    // to the game's cap for one. Not while the game is idle (no pair for
    // 25 ms: menus, loads) and not when it keeps timing out (game below the
    // headset rate, e.g. half rate): 6 of the last 8 waits timed out = pause
    // 2 s. 10 s summary as [ReadWait].
    class ReadWait
    {
    public:
        // Returns the wait cap in ms for this read, 0 = do not wait.
        double Begin(double nowMs, uint32_t capWord, bool newPair)
        {
            m_CapUs = (capWord & 0x80000000u) ? (capWord & 0xFFFFu) : 0u;
            if (m_SummaryMs == 0.0)
                m_SummaryMs = nowMs;
            if (newPair)
            {
                m_LastNewMs = nowMs;
                ++m_OnTime;
                return 0.0;
            }
            if (m_CapUs == 0)
                return 0.0;
            if (nowMs - m_LastNewMs > 25.0)
            {
                ++m_Idle;
                return 0.0;
            }
            if (nowMs < m_PauseUntilMs)
            {
                ++m_Paused;
                return 0.0;
            }
            return m_CapUs / 1000.0;
        }

        // shortened = the pick-up point cut this wait: a timeout then says
        // nothing about the game's rate, so it does not count for a pause.
        void End(Logger& log, double nowMs, double waitedMs, bool caught, bool shortened)
        {
            ++m_Waits;
            if (caught || !shortened)
                m_History = (m_History << 1) | (caught ? 0u : 1u);
            if (caught)
            {
                m_LastNewMs = nowMs;
                ++m_Caught;
                m_SumCaughtMs += waitedMs;
                if (waitedMs > m_MaxCaughtMs)
                    m_MaxCaughtMs = waitedMs;
            }
            else
            {
                ++m_TimedOut;
                int fails = 0;
                for (uint32_t b = m_History & 0xFFu; b; b &= b - 1)
                    ++fails;
                if (fails >= 6)
                {
                    m_PauseUntilMs = nowMs + 2000.0;
                    m_History = 0;
                    ++m_Pauses;
                }
            }
        }

        void Summary(Logger& log, double nowMs)
        {
            if (m_SummaryMs == 0.0 || nowMs - m_SummaryMs < 10000.0)
                return;
            log.Print("[ReadWait] 10 s: cap %.2f ms; new pair at the read %u; waited %u: caught %u (avg %.2f max %.2f ms), "
                "timed out %u; no wait: game idle %u, paused %u (pauses %u)",
                m_CapUs / 1000.0, m_OnTime, m_Waits, m_Caught,
                m_Caught ? m_SumCaughtMs / m_Caught : 0.0, m_MaxCaughtMs, m_TimedOut, m_Idle, m_Paused, m_Pauses);
            m_SummaryMs = nowMs;
            m_OnTime = m_Waits = m_Caught = m_TimedOut = m_Idle = m_Paused = m_Pauses = 0;
            m_SumCaughtMs = m_MaxCaughtMs = 0.0;
        }

    private:
        uint32_t m_CapUs = 0, m_History = 0;
        double m_SummaryMs = 0.0, m_LastNewMs = 0.0, m_PauseUntilMs = 0.0, m_SumCaughtMs = 0.0, m_MaxCaughtMs = 0.0;
        uint32_t m_OnTime = 0, m_Waits = 0, m_Caught = 0, m_TimedOut = 0, m_Idle = 0, m_Paused = 0, m_Pauses = 0;
    };

    // Pick-up phase (2026-12-15; game Debug rows, Keep fast by default). SteamVR picks frames up at one point per display
    // period (xrEndFrame returns there). Submitting just past it makes
    // xrEndFrame wait for the next one, after which every frame is late: a
    // stable late state. Two game Debug rows: end the read wait before that
    // point; leave the late state (or enter it on purpose, for comparison).
    // XrTime and QPC share a clock here (SteamVR/Proton); checked per frame,
    // everything is off when they do not.
    class PickupPhase
    {
    public:
        enum Mode { kOff = 0, kKeepFast = 1, kForceLate = 2 };

        void SetWord(Logger& log, uint32_t word)
        {
            const bool game = (word & 0x80000000u) != 0;
            const bool shorten = game && (word & 0x10000u) != 0;
            const int mode = game ? static_cast<int>((word >> 17) & 3u) : kOff;
            if (shorten == m_Shorten && mode == m_Mode)
                return;
            m_Shorten = shorten;
            m_Mode = mode;
            m_LateRun = m_FastRun = 0;
            m_Tries = 0;
            m_NextTryMs = 0.0;
            m_CheckMs = 0.0;
            log.Print("[Phase] rows: stop waiting before the pick-up %s, mode %s; now %s", shorten ? "on" : "off",
                mode == kKeepFast ? "keep fast" : mode == kForceLate ? "force blocked" : "off", m_Late ? "BLOCKED" : "fast");
        }

        // Before xrWaitFrame: late for half a second -> start this one frame
        // later, so the runtime schedules the next one afresh. The submit
        // still makes the next pick-up.
        void BeforeWaitFrame(Logger& log)
        {
            const double now = QpcNowMs();
            if (m_CheckMs != 0.0 && now >= m_CheckMs)
            {
                m_CheckMs = 0.0;
                const bool ok = m_Late == (m_Mode == kForceLate);
                log.Print("[Phase] try %u: %s (now %s, xrWaitFrame %.2f ms, xrEndFrame returns %.2f ms before display)",
                    m_Tries, ok ? "worked" : "no effect", m_Late ? "BLOCKED" : "fast", m_WaitFrameMs, m_ReturnBefore);
                if (ok)
                    m_Tries = 0;
            }
            if (m_Mode != kKeepFast || !m_ClockOk || m_LateRun < 45 || now < m_NextTryMs)
                return;
            const double delayMs = 4.0 + 2.0 * (m_Tries % 3u);
            StartTry(now);
            log.Print("[Phase] try %u: blocked, starting one frame %.1f ms later", m_Tries, delayMs);
            SleepUntil(now + delayMs);
        }

        void WaitFrameDone(double waitFrameMs, int64_t displayTime, int64_t periodNs)
        {
            m_WaitFrameMs = waitFrameMs;
            m_DoneMs = QpcNowMs();
            m_DisplayMs = displayTime / 1.0e6;
            m_PeriodMs = periodNs > 0 ? periodNs / 1.0e6 : 11.11;
            const double horizon = m_DisplayMs - m_DoneMs;
            m_ClockOk = horizon > 0.0 && horizon < 6.0 * m_PeriodMs;
        }

        // Read wait cap that still leaves time to submit before the pick-up.
        double LimitWait(double capMs, double nowMs, bool& shortened)
        {
            shortened = false;
            if (!m_Shorten || !m_ClockOk || !m_HavePoint || capMs <= 0.0)
                return capMs;
            double point = m_DisplayMs - m_PointBefore;
            if (m_WaitFrameMs < 0.2 && point - m_DoneMs < 2.0)
                point += m_PeriodMs;   // late state: that one is gone, the next counts
            // Read -> xrEndFrame call takes ~0.2-0.5 ms; a new image submitted
            // 0.3 ms before the point was already too late.
            const double left = point - 1.2 - nowMs;
            if (left >= capMs)
                return capMs;
            shortened = true;
            ++m_Shortened;
            return left > 0.0 ? left : 0.0;
        }

        // Force blocked: hand this frame over just past the pick-up.
        void BeforeEndFrame(Logger& log)
        {
            const double now = QpcNowMs();
            if (m_Mode != kForceLate || !m_ClockOk || !m_HavePoint || m_FastRun < 45 || now < m_NextTryMs)
                return;
            const double until = m_DisplayMs - m_PointBefore + 0.7;
            if (until - now > m_PeriodMs)
                return;
            StartTry(now);
            log.Print("[Phase] try %u: fast, handing one frame over past the pick-up (%.2f ms later)", m_Tries, until > now ? until - now : 0.0);
            SleepUntil(until);
        }

        void EndFrameDone(Logger& log)
        {
            const double now = QpcNowMs();
            const double toEnd = now - m_DoneMs;
            m_ReturnBefore = m_DisplayMs - now;
            if (m_ClockOk)
            {
                const bool waited = m_WaitFrameMs > 0.3;
                if (waited && toEnd < m_PeriodMs * 0.9)
                {
                    m_PointBefore = m_HavePoint ? m_PointBefore + (m_ReturnBefore - m_PointBefore) * 0.05 : m_ReturnBefore;
                    m_HavePoint = true;
                    m_Late = false;
                    ++m_FastRun;
                    m_LateRun = 0;
                }
                else if (!waited && toEnd > m_PeriodMs * 0.8
                    && m_ReturnBefore < (m_HavePoint ? m_PointBefore : 17.0) - m_PeriodMs * 0.5)
                {
                    m_Late = true;
                    ++m_LateRun;
                    m_FastRun = 0;
                }
                else
                    m_LateRun = m_FastRun = 0;
            }
            if (m_SummaryMs == 0.0)
                m_SummaryMs = now;
            if (now - m_SummaryMs >= 10000.0)
            {
                m_SummaryMs = now;
                log.Print("[Phase] 10 s: now %s, clock %s, pick-up %.2f ms before display (%s), read waits shortened %u, tries %u",
                    m_Late ? "BLOCKED" : "fast", m_ClockOk ? "ok" : "NOT COMPARABLE", m_PointBefore, m_HavePoint ? "measured" : "unknown", m_Shortened, m_SumTries);
                m_Shortened = m_SumTries = 0;
            }
        }

    private:
        void StartTry(double now)
        {
            ++m_Tries;
            ++m_SumTries;
            m_CheckMs = now + 400.0;
            // Three quick tries (4, 6, 8 ms), then one a minute.
            m_NextTryMs = now + (m_Tries < 3u ? 2000.0 : 60000.0);
            m_LateRun = m_FastRun = 0;
        }
        static void SleepUntil(double untilMs)
        {
            while (QpcNowMs() < untilMs)
                SwitchToThread();
        }

        bool m_Shorten = false, m_ClockOk = false, m_HavePoint = false, m_Late = false;
        int m_Mode = kOff;
        uint32_t m_LateRun = 0, m_FastRun = 0, m_Tries = 0, m_SumTries = 0, m_Shortened = 0;
        double m_WaitFrameMs = 0.0, m_DoneMs = 0.0, m_DisplayMs = 0.0, m_PeriodMs = 11.11, m_PointBefore = 0.0,
            m_ReturnBefore = 0.0, m_NextTryMs = 0.0, m_CheckMs = 0.0, m_SummaryMs = 0.0;
    };
    PickupPhase g_PickupPhase;

    // About half a millisecond without burning a core; plain yield where the
    // high resolution timer does not exist (older Windows, some Wine versions).
    void ShortWait()
    {
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
        static const HANDLE s_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        LARGE_INTEGER due;
        due.QuadPart = -5000;
        if (s_timer && SetWaitableTimer(s_timer, &due, 0, nullptr, nullptr, FALSE))
            WaitForSingleObject(s_timer, 5);
        else
            SwitchToThread();
    }

    FrameSmoother g_Smoother;   // headset smoothing, off unless the player turned it on

    void LogSmoother(Logger& log, FrameSmoother::Event e)
    {
        const char* what = nullptr;
        switch (e)
        {
        case FrameSmoother::Event::On: what = "on"; break;
        case FrameSmoother::Event::Slower: what = "one step slower"; break;
        case FrameSmoother::Event::Faster: what = "one step faster"; break;
        case FrameSmoother::Event::FullRate: what = "full rate again"; break;
        case FrameSmoother::Event::TryFailed: what = "faster try failed"; break;
        case FrameSmoother::Event::Stopped: what = "stopped (menu, load or setting)"; break;
        case FrameSmoother::Event::None: break;
        }
        static double s_nextMs = 0.0;
        const double now = QpcNowMs();
        if (!what && (g_Smoother.CurrentMode() == FrameSmoother::kOff || now < s_nextMs))
            return;
        s_nextMs = now + 10000.0;
        log.Print("[Smoothing] %s: mode %d, submitting every %d. refresh (%.2f ms each); last window: %.0f %% new pictures, "
            "%.2f ms per submit, pose to picture %.1f ms, hold moved %+.1f ms",
            what ? what : "10 s", g_Smoother.CurrentMode(), g_Smoother.Divisor(), g_Smoother.PeriodMs(), g_Smoother.WindowHits() * 100.0,
            g_Smoother.WindowTickMs(), g_Smoother.LatencyMs(), g_Smoother.ShiftMs());
    }

    std::wstring ExeDirectory()
    {
        wchar_t path[MAX_PATH] = {};
        const DWORD len = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
        if (len == 0 || len >= ARRAYSIZE(path))
            return L".";

        wchar_t* slash = std::wcsrchr(path, L'\\');
        if (!slash)
            return L".";

        *slash = L'\0';
        return path;
    }

    std::wstring DefaultLogPath()
    {
        return ExeDirectory() + L"\\openxr_helper64.log";
    }

    bool OpenXrExtensionAvailable(
        const std::vector<XrExtensionProperties>& extensions,
        const char* name)
    {
        if (!name || !name[0])
            return false;
        for (const XrExtensionProperties& extension : extensions)
        {
            if (std::strcmp(extension.extensionName, name) == 0)
                return true;
        }
        return false;
    }

    void AppendOpenXrExtensionIfSupported(
        const std::vector<XrExtensionProperties>& available,
        std::vector<const char*>& enabled,
        const char* name,
        Logger& log)
    {
        if (!OpenXrExtensionAvailable(available, name))
            return;
        for (const char* already : enabled)
        {
            if (already && std::strcmp(already, name) == 0)
                return;
        }
        enabled.push_back(name);
        log.Print("Enabling OpenXR extension %s", name);
    }

    // Quest 3 / Touch Plus, Touch Pro, Pico, Cosmos, Focus 3, G2 and Steam Frame profiles
    // are extension-gated. Suggesting them without the extension returns
    // XR_ERROR_PATH_UNSUPPORTED for the whole profile, so Pause never binds.
    void AppendInteractionProfileExtensions(
        const std::vector<XrExtensionProperties>& available,
        std::vector<const char*>& enabled,
        Logger& log)
    {
        static const char* kOptional[] = {
            XR_META_TOUCH_CONTROLLER_PLUS_EXTENSION_NAME,
            XR_FB_TOUCH_CONTROLLER_PRO_EXTENSION_NAME,
            XR_BD_CONTROLLER_INTERACTION_EXTENSION_NAME,
            XR_HTC_VIVE_COSMOS_CONTROLLER_INTERACTION_EXTENSION_NAME,
            XR_HTC_VIVE_FOCUS3_CONTROLLER_INTERACTION_EXTENSION_NAME,
            XR_EXT_HP_MIXED_REALITY_CONTROLLER_EXTENSION_NAME,
            // Steam Frame controllers (SteamVR; not in the OpenXR 1.1.60 headers).
            "XR_VALVE_frame_controller_interaction",
        };
        for (const char* name : kOptional)
            AppendOpenXrExtensionIfSupported(available, enabled, name, log);
    }

    bool ParseUintArg(const wchar_t* value, uint32_t& out)
    {
        if (!value || !*value)
            return false;

        wchar_t* end = nullptr;
        const unsigned long parsed = std::wcstoul(value, &end, 10);
        if (!end || *end != L'\0')
            return false;

        out = static_cast<uint32_t>(parsed);
        return true;
    }

    bool ParseProjectionEyeArg(const wchar_t* value, int& out)
    {
        if (!value || !*value)
            return false;

        if (_wcsicmp(value, L"none") == 0 ||
            _wcsicmp(value, L"off") == 0 ||
            _wcsicmp(value, L"disabled") == 0 ||
            std::wcscmp(value, L"-1") == 0)
        {
            out = -1;
            return true;
        }

        if (_wcsicmp(value, L"left") == 0 || _wcsicmp(value, L"l") == 0)
        {
            out = static_cast<int>(L4D2VR_OPENXR_EYE_LEFT);
            return true;
        }

        if (_wcsicmp(value, L"right") == 0 || _wcsicmp(value, L"r") == 0)
        {
            out = static_cast<int>(L4D2VR_OPENXR_EYE_RIGHT);
            return true;
        }

        uint32_t parsed = 0;
        if (ParseUintArg(value, parsed) && parsed <= L4D2VR_OPENXR_EYE_RIGHT)
        {
            out = static_cast<int>(parsed);
            return true;
        }

        return false;
    }

    bool ParseFlipSubmitYArg(const wchar_t* value, int& out)
    {
        if (!value || !*value)
            return false;

        if (_wcsicmp(value, L"auto") == 0 || std::wcscmp(value, L"-1") == 0)
        {
            out = -1;
            return true;
        }
        if (_wcsicmp(value, L"on") == 0 ||
            _wcsicmp(value, L"true") == 0 ||
            _wcsicmp(value, L"yes") == 0 ||
            std::wcscmp(value, L"1") == 0)
        {
            out = 1;
            return true;
        }
        if (_wcsicmp(value, L"off") == 0 ||
            _wcsicmp(value, L"false") == 0 ||
            _wcsicmp(value, L"no") == 0 ||
            std::wcscmp(value, L"0") == 0)
        {
            out = 0;
            return true;
        }
        return false;
    }

    const char* FlipSubmitYOptionName(int option)
    {
        if (option > 0)
            return "on";
        if (option == 0)
            return "off";
        return "auto";
    }

    std::string ReadTextFileNarrow(const std::wstring& path)
    {
        FILE* file = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
        if (!file)
            return {};
        std::fseek(file, 0, SEEK_END);
        const long size = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);
        if (size <= 0 || size > 4 * 1024 * 1024)
        {
            std::fclose(file);
            return {};
        }
        std::string text(static_cast<size_t>(size), '\0');
        const size_t read = std::fread(text.data(), 1, static_cast<size_t>(size), file);
        std::fclose(file);
        text.resize(read);
        return text;
    }

    bool ExtractJsonValueAfterKeyI(const std::string& text, const char* key, std::string& out)
    {
        if (text.empty() || !key || !*key)
            return false;

        auto toLower = [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); };
        std::string lower = text;
        std::transform(lower.begin(), lower.end(), lower.begin(), toLower);
        std::string keyLower = key;
        std::transform(keyLower.begin(), keyLower.end(), keyLower.begin(), toLower);

        const std::string quoted = std::string("\"") + keyLower + "\"";
        const size_t keyPos = lower.find(quoted);
        if (keyPos == std::string::npos)
            return false;

        size_t i = keyPos + quoted.size();
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])))
            ++i;
        if (i >= text.size() || text[i] != ':')
            return false;
        ++i;
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])))
            ++i;
        if (i >= text.size())
            return false;

        if (text[i] == '"' || text[i] == '\'')
        {
            const char quote = text[i++];
            const size_t start = i;
            while (i < text.size() && text[i] != quote)
                ++i;
            out = text.substr(start, i - start);
            return true;
        }

        const size_t start = i;
        while (i < text.size() && text[i] != ',' && text[i] != '}' && text[i] != '\r' && text[i] != '\n')
            ++i;
        out = text.substr(start, i - start);
        while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back())))
            out.pop_back();
        return !out.empty();
    }

    int ClassifyVirtualDesktopOpenXrChoice(const std::string& value)
    {
        if (value.empty())
            return -1;
        if (L4D2VR_TextContainsI(value.c_str(), "VDXR") ||
            L4D2VR_TextContainsI(value.c_str(), "VirtualDesktop") ||
            L4D2VR_TextContainsI(value.c_str(), "Virtual Desktop"))
            return 0;
        if (L4D2VR_TextContainsI(value.c_str(), "SteamVR"))
            return 1;
        return -1;
    }

    int ReadVirtualDesktopOpenXrChoice(std::string& detail)
    {
        wchar_t appData[MAX_PATH]{};
        wchar_t localAppData[MAX_PATH]{};
        GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
        GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);

        std::vector<std::wstring> paths;
        auto add = [&](const wchar_t* root, const wchar_t* rel)
        {
            if (!root || !root[0])
                return;
            paths.push_back(std::wstring(root) + rel);
        };
        add(appData, L"\\VirtualDesktop\\Settings.json");
        add(appData, L"\\Virtual Desktop\\Settings.json");
        add(appData, L"\\Virtual Desktop, Inc\\Virtual Desktop Streamer\\Settings.json");
        add(appData, L"\\Virtual Desktop, Inc\\Virtual Desktop Streamer\\settings.json");
        add(localAppData, L"\\VirtualDesktop\\Settings.json");
        add(localAppData, L"\\Virtual Desktop\\Settings.json");

        const char* keys[] = {
            "OpenXRRuntime",
            "OpenXrRuntime",
            "openXRRuntime",
            "PreferredOpenXRRuntime",
            "XRRuntime"
        };

        for (const std::wstring& path : paths)
        {
            const std::string text = ReadTextFileNarrow(path);
            if (text.empty())
                continue;
            for (const char* key : keys)
            {
                std::string value;
                if (!ExtractJsonValueAfterKeyI(text, key, value))
                    continue;
                const int choice = ClassifyVirtualDesktopOpenXrChoice(value);
                if (choice < 0)
                    continue;
                char pathNarrow[MAX_PATH]{};
                WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, pathNarrow, MAX_PATH, nullptr, nullptr);
                detail = std::string(key) + "=" + value + " file=" + pathNarrow;
                return choice;
            }
        }

        const wchar_t* regPaths[] = {
            L"Software\\Virtual Desktop, Inc\\Virtual Desktop Streamer",
            L"Software\\Virtual Desktop, Inc\\VirtualDesktop",
            L"Software\\Guy Godin\\Virtual Desktop"
        };
        const wchar_t* regNames[] = {
            L"OpenXRRuntime",
            L"OpenXrRuntime",
            L"XRRuntime"
        };
        for (const wchar_t* subkey : regPaths)
        {
            HKEY key = nullptr;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
                continue;
            for (const wchar_t* name : regNames)
            {
                wchar_t value[256]{};
                DWORD size = sizeof(value);
                DWORD type = 0;
                if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(value), &size) != ERROR_SUCCESS)
                    continue;
                if (type != REG_SZ && type != REG_EXPAND_SZ)
                    continue;
                char narrow[256]{};
                WideCharToMultiByte(CP_UTF8, 0, value, -1, narrow, sizeof(narrow), nullptr, nullptr);
                const int choice = ClassifyVirtualDesktopOpenXrChoice(narrow);
                if (choice < 0)
                    continue;
                char keyNarrow[128]{};
                WideCharToMultiByte(CP_UTF8, 0, name, -1, keyNarrow, sizeof(keyNarrow), nullptr, nullptr);
                detail = std::string("registry ") + keyNarrow + "=" + narrow;
                RegCloseKey(key);
                return choice;
            }
            RegCloseKey(key);
        }

        detail = "Virtual Desktop OpenXR choice not found";
        return -1;
    }

    bool ReadWindowsOpenXrActiveRuntime(std::string& pathOut)
    {
        pathOut.clear();
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", 0, KEY_READ, &key) != ERROR_SUCCESS)
            return false;
        wchar_t value[MAX_PATH]{};
        DWORD size = sizeof(value);
        DWORD type = 0;
        const LONG rc = RegQueryValueExW(
            key,
            L"ActiveRuntime",
            nullptr,
            &type,
            reinterpret_cast<LPBYTE>(value),
            &size);
        RegCloseKey(key);
        if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || !value[0])
            return false;
        char narrow[MAX_PATH]{};
        if (WideCharToMultiByte(CP_UTF8, 0, value, -1, narrow, sizeof(narrow), nullptr, nullptr) <= 0)
            return false;
        pathOut = narrow;
        return true;
    }

    bool RuntimeNameLooksLikeSteamVR(const char* runtimeName)
    {
        return runtimeName &&
            (L4D2VR_TextContainsI(runtimeName, "SteamVR") ||
                L4D2VR_TextContainsI(runtimeName, "steamxr"));
    }

    bool RuntimeNameLooksLikeVirtualDesktop(const char* runtimeName)
    {
        return runtimeName &&
            (L4D2VR_TextContainsI(runtimeName, "VirtualDesktop") ||
                L4D2VR_TextContainsI(runtimeName, "Virtual Desktop") ||
                L4D2VR_TextContainsI(runtimeName, "VDXR"));
    }

    bool RuntimeNameLooksLikeOculus(const char* runtimeName)
    {
        if (!runtimeName || !*runtimeName)
            return false;
        if (RuntimeNameLooksLikeSteamVR(runtimeName) || RuntimeNameLooksLikeVirtualDesktop(runtimeName))
            return false;
        return L4D2VR_TextContainsI(runtimeName, "Oculus") ||
            L4D2VR_TextContainsI(runtimeName, "Meta");
    }

    bool RuntimeNameLooksLikeSteamVrMetaCompatibility(const char* runtimeName)
    {
        // Steam Link on Quest: xrGetInstanceProperties reports
        // "SteamVR/OpenXR in Meta compatibility mode". That compositor uses
        // Meta's image Y, not the inverted SteamVR+Touch path.
        return RuntimeNameLooksLikeSteamVR(runtimeName) &&
            runtimeName &&
            L4D2VR_TextContainsI(runtimeName, "Meta compatibility");
    }

    bool ShouldAutoFlipSubmitY(const char* runtimeName, uint32_t controllerFamily, std::string& reason)
    {
        // 2026-09-08: auto-on SteamVR+Touch inverted the HMD. Default and
        // auto are no submit Y-flip. OpenXRHelperFlipSubmitY=true to force
        // the vertex NDC Y-flip. Steam Link Meta-compat and Oculus/VDXR/WMR
        // stay unflipped. Negative viewport Y-flip on G2 made yellow bands.
        if (RuntimeNameLooksLikeSteamVrMetaCompatibility(runtimeName))
        {
            reason = "SteamVR/OpenXR Meta compatibility (Steam Link); no submit Y-flip";
            return false;
        }

        const bool steamVrConvention = RuntimeNameLooksLikeSteamVR(runtimeName);
        bool vdForwardsSteamVr = false;
        if (RuntimeNameLooksLikeVirtualDesktop(runtimeName))
        {
            std::string detail;
            const int choice = ReadVirtualDesktopOpenXrChoice(detail);
            if (choice == 1)
            {
                vdForwardsSteamVr = true;
                reason = std::string("Virtual Desktop forwards to SteamVR (") + detail + ")";
            }
            else if (choice == 0)
            {
                reason = std::string("Virtual Desktop VDXR (") + detail + ")";
                return false;
            }
            else
            {
                reason = "Virtual Desktop runtime; VDXR assumed (no SteamVR setting found)";
                return false;
            }
        }

        if (!steamVrConvention && !vdForwardsSteamVr)
        {
            if (RuntimeNameLooksLikeOculus(runtimeName))
            {
                reason = "Oculus/Meta OpenXR; no submit Y-flip";
                return false;
            }
            reason = "runtime does not need a submit Y-flip";
            return false;
        }

        if (controllerFamily == L4D2VR_OPENXR_CONTROLLER_FAMILY_TOUCH)
        {
            // 2026-09-08: auto-on inverted SteamVR. false is the working default.
            reason = steamVrConvention
                ? "SteamVR + Touch; no submit Y-flip (OpenXRHelperFlipSubmitY=false)"
                : (reason + "; Touch; no submit Y-flip");
            return false;
        }

        reason = steamVrConvention
            ? "SteamVR without Touch (G2 stays unflipped; negative viewport banned)"
            : (reason + "; waiting for Touch family");
        return false;
    }

    bool ShouldAutoSwapProjectionEyes(const char* runtimeName, std::string& reason)
    {
        (void)runtimeName;
        // SteamVR Quest fused without an image swap (only inverted). Link still
        // duplicated with swap auto-on, so swapping images is not the fix.
        reason = "do not swap projection images (Link duplication is not L/R swap)";
        return false;
    }

    // L4D2VR / OpenVR GetProjectionRaw UV crop: the game renders a symmetric
    // oversized FOV, then each eye submits only the visible frustum. Match
    // src/vr.cpp InitOpenXrHelperSceneBackend.
    bool ComputeProjectionCropUv(
        const XrFovf& leftFov,
        const XrFovf& rightFov,
        uint32_t eyeIndex,
        float& uMin,
        float& vMin,
        float& uMax,
        float& vMax)
    {
        const float lLeft = std::tan(leftFov.angleLeft);
        const float lRight = std::tan(leftFov.angleRight);
        const float lDown = std::tan(leftFov.angleDown);
        const float lUp = std::tan(leftFov.angleUp);
        const float rLeft = std::tan(rightFov.angleLeft);
        const float rRight = std::tan(rightFov.angleRight);
        const float rDown = std::tan(rightFov.angleDown);
        const float rUp = std::tan(rightFov.angleUp);
        if (!(std::isfinite(lLeft) && std::isfinite(lRight) && std::isfinite(lDown) && std::isfinite(lUp) &&
            std::isfinite(rLeft) && std::isfinite(rRight) && std::isfinite(rDown) && std::isfinite(rUp)))
        {
            return false;
        }
        const float tanHalfFovX = std::max({ -lLeft, lRight, -rLeft, rRight });
        const float tanHalfFovY = std::max({ -lDown, lUp, -rDown, rUp });
        if (!(tanHalfFovX > 0.001f && tanHalfFovY > 0.001f))
            return false;
        const XrFovf& fov = (eyeIndex == L4D2VR_OPENXR_EYE_RIGHT) ? rightFov : leftFov;
        const float left = std::tan(fov.angleLeft);
        const float right = std::tan(fov.angleRight);
        const float down = std::tan(fov.angleDown);
        const float up = std::tan(fov.angleUp);
        uMin = std::clamp(0.5f + 0.5f * left / tanHalfFovX, 0.0f, 1.0f);
        uMax = std::clamp(0.5f + 0.5f * right / tanHalfFovX, 0.0f, 1.0f);
        vMin = std::clamp(0.5f - 0.5f * up / tanHalfFovY, 0.0f, 1.0f);
        vMax = std::clamp(0.5f - 0.5f * down / tanHalfFovY, 0.0f, 1.0f);
        return uMax > uMin + 0.05f && vMax > vMin + 0.05f;
    }

    const char* ForceMonoProjectionEyeName(int eye)
    {
        if (eye == static_cast<int>(L4D2VR_OPENXR_EYE_LEFT))
            return "left";
        if (eye == static_cast<int>(L4D2VR_OPENXR_EYE_RIGHT))
            return "right";
        return "none";
    }

    uint32_t SelectProjectionImageEye(const Options& options, uint32_t viewEye)
    {
        if (options.forceMonoProjectionEye == static_cast<int>(L4D2VR_OPENXR_EYE_LEFT) ||
            options.forceMonoProjectionEye == static_cast<int>(L4D2VR_OPENXR_EYE_RIGHT))
        {
            return static_cast<uint32_t>(options.forceMonoProjectionEye);
        }

        return options.swapProjectionEyes > 0 ? (viewEye ^ 1u) : viewEye;
    }

    uint32_t SelectProjectionViewEye(const Options& options, uint32_t viewEye)
    {
        if (options.forceMonoProjectionView == static_cast<int>(L4D2VR_OPENXR_EYE_LEFT) ||
            options.forceMonoProjectionView == static_cast<int>(L4D2VR_OPENXR_EYE_RIGHT))
        {
            return static_cast<uint32_t>(options.forceMonoProjectionView);
        }

        return viewEye;
    }

    Options ParseOptions(int argc, wchar_t** argv)
    {
        Options options{};
        options.logPath = DefaultLogPath();

        for (int i = 1; i < argc; ++i)
        {
            const wchar_t* arg = argv[i];
            if (!arg)
                continue;

            auto needsValue = [&](const wchar_t* name) -> const wchar_t*
                {
                    if (_wcsicmp(arg, name) != 0 || i + 1 >= argc)
                        return nullptr;
                    return argv[++i];
                };

            if (const wchar_t* value = needsValue(L"--log"))
            {
                options.logPath = value;
            }
            else if (const wchar_t* value = needsValue(L"--mapping"))
            {
                options.mappingName = value;
            }
            else if (const wchar_t* value = needsValue(L"--frames"))
            {
                ParseUintArg(value, options.targetFrames);
            }
            else if (const wchar_t* value = needsValue(L"--wait-ready-sec"))
            {
                ParseUintArg(value, options.waitReadySeconds);
            }
            else if (const wchar_t* value = needsValue(L"--swap-projection-eyes"))
            {
                ParseFlipSubmitYArg(value, options.swapProjectionEyes);
            }
            else if (const wchar_t* value = needsValue(L"--swap-projection-view-order"))
            {
                uint32_t enabled = 0;
                if (ParseUintArg(value, enabled))
                    options.swapProjectionViewOrder = enabled != 0;
            }
            else if (const wchar_t* value = needsValue(L"--mirror-projection-horizontal"))
            {
                uint32_t enabled = 0;
                if (ParseUintArg(value, enabled))
                    options.mirrorProjectionHorizontal = enabled != 0;
            }
            else if (const wchar_t* value = needsValue(L"--disable-quad-overlays"))
            {
                uint32_t enabled = 0;
                if (ParseUintArg(value, enabled))
                    options.disableQuadOverlays = enabled != 0;
            }
            else if (const wchar_t* value = needsValue(L"--enable-hand-tracking"))
            {
                uint32_t enabled = 0;
                if (ParseUintArg(value, enabled))
                    options.enableHandTracking = enabled != 0;
            }
            else if (const wchar_t* value = needsValue(L"--disable-projection-layer"))
            {
                uint32_t enabled = 0;
                if (ParseUintArg(value, enabled))
                    options.disableProjectionLayer = enabled != 0;
            }
            else if (const wchar_t* value = needsValue(L"--use-symmetric-projection-fov"))
            {
                uint32_t enabled = 0;
                if (ParseUintArg(value, enabled))
                    options.useSymmetricProjectionFov = enabled != 0;
            }
            else if (const wchar_t* value = needsValue(L"--game-renders-runtime-fov"))
            {
                uint32_t enabled = 0;
                if (ParseUintArg(value, enabled))
                    options.gameRendersRuntimeFov = enabled != 0;
            }
            else if (const wchar_t* value = needsValue(L"--downsample"))
            {
                options.downsampleBox = _wcsicmp(value, L"box") == 0 || _wcsicmp(value, L"1") == 0;
            }
            else if (const wchar_t* value = needsValue(L"--swapchain-at-source-size"))
            {
                uint32_t enabled = 0;
                if (ParseUintArg(value, enabled))
                    options.swapchainAtSourceSize = enabled != 0;
            }
            else if (const wchar_t* value = needsValue(L"--use-game-render-pose-for-projection"))
            {
                uint32_t enabled = 0;
                if (ParseUintArg(value, enabled))
                    options.useGameRenderPoseForProjection = enabled != 0;
            }
            else if (const wchar_t* value = needsValue(L"--force-mono-projection-eye"))
            {
                ParseProjectionEyeArg(value, options.forceMonoProjectionEye);
            }
            else if (const wchar_t* value = needsValue(L"--force-mono-projection-view"))
            {
                ParseProjectionEyeArg(value, options.forceMonoProjectionView);
            }
            else if (const wchar_t* value = needsValue(L"--flip-submit-y"))
            {
                ParseFlipSubmitYArg(value, options.flipSubmitY);
            }
            else if (const wchar_t* value = needsValue(L"--parent"))
            {
                uint32_t pid = 0;
                if (ParseUintArg(value, pid))
                    options.parentPid = static_cast<DWORD>(pid);
            }
        }

        return options;
    }

    const char* XrResultName(XrResult result)
    {
        switch (result)
        {
        case XR_SUCCESS: return "XR_SUCCESS";
        case XR_TIMEOUT_EXPIRED: return "XR_TIMEOUT_EXPIRED";
        case XR_SESSION_LOSS_PENDING: return "XR_SESSION_LOSS_PENDING";
        case XR_EVENT_UNAVAILABLE: return "XR_EVENT_UNAVAILABLE";
        case XR_SPACE_BOUNDS_UNAVAILABLE: return "XR_SPACE_BOUNDS_UNAVAILABLE";
        case XR_SESSION_NOT_FOCUSED: return "XR_SESSION_NOT_FOCUSED";
        case XR_FRAME_DISCARDED: return "XR_FRAME_DISCARDED";
        case XR_ERROR_VALIDATION_FAILURE: return "XR_ERROR_VALIDATION_FAILURE";
        case XR_ERROR_RUNTIME_FAILURE: return "XR_ERROR_RUNTIME_FAILURE";
        case XR_ERROR_OUT_OF_MEMORY: return "XR_ERROR_OUT_OF_MEMORY";
        case XR_ERROR_API_VERSION_UNSUPPORTED: return "XR_ERROR_API_VERSION_UNSUPPORTED";
        case XR_ERROR_INITIALIZATION_FAILED: return "XR_ERROR_INITIALIZATION_FAILED";
        case XR_ERROR_FUNCTION_UNSUPPORTED: return "XR_ERROR_FUNCTION_UNSUPPORTED";
        case XR_ERROR_FEATURE_UNSUPPORTED: return "XR_ERROR_FEATURE_UNSUPPORTED";
        case XR_ERROR_EXTENSION_NOT_PRESENT: return "XR_ERROR_EXTENSION_NOT_PRESENT";
        case XR_ERROR_LIMIT_REACHED: return "XR_ERROR_LIMIT_REACHED";
        case XR_ERROR_SIZE_INSUFFICIENT: return "XR_ERROR_SIZE_INSUFFICIENT";
        case XR_ERROR_HANDLE_INVALID: return "XR_ERROR_HANDLE_INVALID";
        case XR_ERROR_INSTANCE_LOST: return "XR_ERROR_INSTANCE_LOST";
        case XR_ERROR_SESSION_RUNNING: return "XR_ERROR_SESSION_RUNNING";
        case XR_ERROR_SESSION_NOT_RUNNING: return "XR_ERROR_SESSION_NOT_RUNNING";
        case XR_ERROR_SESSION_LOST: return "XR_ERROR_SESSION_LOST";
        case XR_ERROR_SYSTEM_INVALID: return "XR_ERROR_SYSTEM_INVALID";
        case XR_ERROR_PATH_INVALID: return "XR_ERROR_PATH_INVALID";
        case XR_ERROR_PATH_COUNT_EXCEEDED: return "XR_ERROR_PATH_COUNT_EXCEEDED";
        case XR_ERROR_PATH_FORMAT_INVALID: return "XR_ERROR_PATH_FORMAT_INVALID";
        case XR_ERROR_PATH_UNSUPPORTED: return "XR_ERROR_PATH_UNSUPPORTED";
        case XR_ERROR_LAYER_INVALID: return "XR_ERROR_LAYER_INVALID";
        case XR_ERROR_LAYER_LIMIT_EXCEEDED: return "XR_ERROR_LAYER_LIMIT_EXCEEDED";
        case XR_ERROR_SWAPCHAIN_RECT_INVALID: return "XR_ERROR_SWAPCHAIN_RECT_INVALID";
        case XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED: return "XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED";
        case XR_ERROR_ACTION_TYPE_MISMATCH: return "XR_ERROR_ACTION_TYPE_MISMATCH";
        case XR_ERROR_SESSION_NOT_READY: return "XR_ERROR_SESSION_NOT_READY";
        case XR_ERROR_SESSION_NOT_STOPPING: return "XR_ERROR_SESSION_NOT_STOPPING";
        case XR_ERROR_TIME_INVALID: return "XR_ERROR_TIME_INVALID";
        case XR_ERROR_REFERENCE_SPACE_UNSUPPORTED: return "XR_ERROR_REFERENCE_SPACE_UNSUPPORTED";
        case XR_ERROR_FILE_ACCESS_ERROR: return "XR_ERROR_FILE_ACCESS_ERROR";
        case XR_ERROR_FILE_CONTENTS_INVALID: return "XR_ERROR_FILE_CONTENTS_INVALID";
        case XR_ERROR_FORM_FACTOR_UNSUPPORTED: return "XR_ERROR_FORM_FACTOR_UNSUPPORTED";
        case XR_ERROR_FORM_FACTOR_UNAVAILABLE: return "XR_ERROR_FORM_FACTOR_UNAVAILABLE";
        case XR_ERROR_API_LAYER_NOT_PRESENT: return "XR_ERROR_API_LAYER_NOT_PRESENT";
        case XR_ERROR_CALL_ORDER_INVALID: return "XR_ERROR_CALL_ORDER_INVALID";
        case XR_ERROR_GRAPHICS_DEVICE_INVALID: return "XR_ERROR_GRAPHICS_DEVICE_INVALID";
        case XR_ERROR_POSE_INVALID: return "XR_ERROR_POSE_INVALID";
        case XR_ERROR_INDEX_OUT_OF_RANGE: return "XR_ERROR_INDEX_OUT_OF_RANGE";
        case XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED: return "XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED";
        case XR_ERROR_ENVIRONMENT_BLEND_MODE_UNSUPPORTED: return "XR_ERROR_ENVIRONMENT_BLEND_MODE_UNSUPPORTED";
        case XR_ERROR_NAME_DUPLICATED: return "XR_ERROR_NAME_DUPLICATED";
        case XR_ERROR_NAME_INVALID: return "XR_ERROR_NAME_INVALID";
        case XR_ERROR_ACTIONSET_NOT_ATTACHED: return "XR_ERROR_ACTIONSET_NOT_ATTACHED";
        case XR_ERROR_ACTIONSETS_ALREADY_ATTACHED: return "XR_ERROR_ACTIONSETS_ALREADY_ATTACHED";
        case XR_ERROR_LOCALIZED_NAME_DUPLICATED: return "XR_ERROR_LOCALIZED_NAME_DUPLICATED";
        case XR_ERROR_LOCALIZED_NAME_INVALID: return "XR_ERROR_LOCALIZED_NAME_INVALID";
        case XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING: return "XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING";
        case XR_ERROR_RUNTIME_UNAVAILABLE: return "XR_ERROR_RUNTIME_UNAVAILABLE";
        default: return "XR_UNKNOWN_RESULT";
        }
    }

    bool Succeeded(Logger& log, const char* action, XrResult result)
    {
        if (XR_SUCCEEDED(result))
            return true;

        log.Print("%s failed: %s (%d)", action, XrResultName(result), static_cast<int>(result));
        return false;
    }

    bool IsValidRuntimeFov(const XrFovf& fov)
    {
        return std::isfinite(fov.angleLeft) &&
            std::isfinite(fov.angleRight) &&
            std::isfinite(fov.angleUp) &&
            std::isfinite(fov.angleDown) &&
            fov.angleLeft < -0.001f &&
            fov.angleRight > 0.001f &&
            fov.angleUp > 0.001f &&
            fov.angleDown < -0.001f;
    }

    struct ContainBlitRect
    {
        int32_t x = 0;
        int32_t y = 0;
        int32_t w = 0;
        int32_t h = 0;
    };

    // Copy the game eye into the swapchain without stretching a short image
    // into a taller HMD buffer (that repeated the last scanline and froze the
    // picture). Scale is at most 1.0; leftover dest pixels stay black.
    ContainBlitRect ComputeContainBlitRect(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH)
    {
        ContainBlitRect rect{ 0, 0, static_cast<int32_t>(dstW), static_cast<int32_t>(dstH) };
        if (srcW == 0 || srcH == 0 || dstW == 0 || dstH == 0)
            return rect;
        const double scale = std::min(1.0,
            std::min(static_cast<double>(dstW) / static_cast<double>(srcW),
                     static_cast<double>(dstH) / static_cast<double>(srcH)));
        rect.w = std::max(1, static_cast<int32_t>(static_cast<double>(srcW) * scale + 0.5));
        rect.h = std::max(1, static_cast<int32_t>(static_cast<double>(srcH) * scale + 0.5));
        if (rect.w > static_cast<int32_t>(dstW))
            rect.w = static_cast<int32_t>(dstW);
        if (rect.h > static_cast<int32_t>(dstH))
            rect.h = static_cast<int32_t>(dstH);
        rect.x = (static_cast<int32_t>(dstW) - rect.w) / 2;
        rect.y = (static_cast<int32_t>(dstH) - rect.h) / 2;
        if (rect.x < 0)
            rect.x = 0;
        if (rect.y < 0)
            rect.y = 0;
        return rect;
    }

    // Largest centered sub-rect of `width`×`height` with aspect aspectW:aspectH.
    // Used to crop a 16:9 menu out of a portrait HMD swapchain.
    XrRect2Di AspectFitImageRect(uint32_t width, uint32_t height, uint32_t aspectW, uint32_t aspectH)
    {
        XrRect2Di rect{};
        rect.extent.width = 1;
        rect.extent.height = 1;
        if (width == 0 || height == 0 || aspectW == 0 || aspectH == 0)
            return rect;
        const int32_t w = static_cast<int32_t>(width);
        const int32_t h = static_cast<int32_t>(height);
        if (static_cast<int64_t>(w) * static_cast<int64_t>(aspectH) <=
            static_cast<int64_t>(h) * static_cast<int64_t>(aspectW))
        {
            rect.extent.width = w;
            rect.extent.height = std::max(1, static_cast<int32_t>(
                (static_cast<int64_t>(w) * static_cast<int64_t>(aspectH)) / static_cast<int64_t>(aspectW)));
            rect.offset.x = 0;
            rect.offset.y = (h - rect.extent.height) / 2;
        }
        else
        {
            rect.extent.height = h;
            rect.extent.width = std::max(1, static_cast<int32_t>(
                (static_cast<int64_t>(h) * static_cast<int64_t>(aspectW)) / static_cast<int64_t>(aspectH)));
            rect.offset.y = 0;
            rect.offset.x = (w - rect.extent.width) / 2;
        }
        return rect;
    }

    void BoundedSourcePixels(uint32_t texW, uint32_t texH, float uMin, float vMin, float uMax, float vMax,
        uint32_t& outW, uint32_t& outH)
    {
        const float du = std::fabs(uMax - uMin);
        const float dv = std::fabs(vMax - vMin);
        outW = static_cast<uint32_t>(static_cast<float>(texW) * std::clamp(du, 0.0f, 1.0f) + 0.5f);
        outH = static_cast<uint32_t>(static_cast<float>(texH) * std::clamp(dv, 0.0f, 1.0f) + 0.5f);
        if (outW < 1)
            outW = texW;
        if (outH < 1)
            outH = texH;
    }

    void ChooseOpenXrSwapchainExtent(const XrViewConfigurationView& view, uint32_t& width, uint32_t& height)
    {
        // Use the runtime recommended size (SteamVR SS slider). Scaling to
        // maxImageRect (often 4096x4096) made a 2560x1440 game image stretch
        // into a huge square swapchain and ATW ghosted on head motion.
        width = view.recommendedImageRectWidth;
        height = view.recommendedImageRectHeight;
        if (width > 4096)
            width = 4096;
        if (height > 4096)
            height = 4096;
        if (width < 640)
            width = view.recommendedImageRectWidth;
        if (height < 360)
            height = view.recommendedImageRectHeight;
    }

    L4D2VROpenXrRuntimeViewConfigDesc BuildRuntimeViewConfig(
        const std::vector<XrViewConfigurationView>& viewConfigs,
        const std::vector<XrView>& locatedViews,
        uint32_t locatedCount)
    {
        L4D2VROpenXrRuntimeViewConfigDesc config{};
        if (viewConfigs.size() < L4D2VR_OPENXR_EYE_COUNT ||
            locatedViews.size() < L4D2VR_OPENXR_EYE_COUNT ||
            locatedCount < L4D2VR_OPENXR_EYE_COUNT)
        {
            return config;
        }

        config.viewCount = L4D2VR_OPENXR_EYE_COUNT;
        for (uint32_t eye = 0; eye < L4D2VR_OPENXR_EYE_COUNT; ++eye)
        {
            const XrViewConfigurationView& viewConfig = viewConfigs[eye];
            const XrView& locatedView = locatedViews[eye];
            L4D2VROpenXrRuntimeViewDesc& out = config.views[eye];
            ChooseOpenXrSwapchainExtent(viewConfig, out.width, out.height);
            out.recommendedSampleCount = viewConfig.recommendedSwapchainSampleCount;
            out.angleLeft = locatedView.fov.angleLeft;
            out.angleRight = locatedView.fov.angleRight;
            out.angleUp = locatedView.fov.angleUp;
            out.angleDown = locatedView.fov.angleDown;
            out.valid =
                out.width > 0 &&
                out.height > 0 &&
                IsValidRuntimeFov(locatedView.fov)
                    ? 1u
                    : 0u;
        }

        config.reserved0 = L4D2VR_OPENXR_RUNTIME_VIEW_FOV_LOCATED;
        config.valid =
            config.views[L4D2VR_OPENXR_EYE_LEFT].valid &&
            config.views[L4D2VR_OPENXR_EYE_RIGHT].valid
                ? 1u
                : 0u;
        return config;
    }

    // CreateDevice only needs recommended width/height. Do not put a fake FOV
    // in this config — InitOpenXR latches texture bounds from it, and a
    // placeholder made both eyes identical (broken fusion).
    L4D2VROpenXrRuntimeViewConfigDesc BuildRecommendedRuntimeViewConfig(
        const std::vector<XrViewConfigurationView>& viewConfigs)
    {
        L4D2VROpenXrRuntimeViewConfigDesc config{};
        if (viewConfigs.size() < L4D2VR_OPENXR_EYE_COUNT)
            return config;

        config.viewCount = L4D2VR_OPENXR_EYE_COUNT;
        config.reserved0 = L4D2VR_OPENXR_RUNTIME_VIEW_SIZE_ONLY;
        for (uint32_t eye = 0; eye < L4D2VR_OPENXR_EYE_COUNT; ++eye)
        {
            const XrViewConfigurationView& viewConfig = viewConfigs[eye];
            L4D2VROpenXrRuntimeViewDesc& out = config.views[eye];
            ChooseOpenXrSwapchainExtent(viewConfig, out.width, out.height);
            out.recommendedSampleCount = viewConfig.recommendedSwapchainSampleCount;
            out.valid = (out.width > 0 && out.height > 0) ? 1u : 0u;
        }
        config.valid =
            config.views[L4D2VR_OPENXR_EYE_LEFT].valid &&
            config.views[L4D2VR_OPENXR_EYE_RIGHT].valid
                ? 1u
                : 0u;
        return config;
    }

    bool SameLuid(const LUID& a, const LUID& b)
    {
        return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
    }

    std::string Narrow(const std::wstring& value)
    {
        if (value.empty())
            return std::string();

        const int len = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (len <= 1)
            return std::string();

        std::string out(static_cast<size_t>(len - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, out.data(), len, nullptr, nullptr);
        return out;
    }

    template <typename T>
    bool LoadXrFunction(PFN_xrGetInstanceProcAddr getInstanceProcAddr, XrInstance instance, const char* name, T& out, Logger& log)
    {
        PFN_xrVoidFunction function = nullptr;
        const XrResult result = getInstanceProcAddr(instance, name, &function);
        if (XR_FAILED(result) || !function)
        {
            log.Print("xrGetInstanceProcAddr(%s) failed: %s (%d)", name, XrResultName(result), static_cast<int>(result));
            return false;
        }

        out = reinterpret_cast<T>(function);
        return true;
    }

    struct XrDispatch
    {
        PFN_xrGetInstanceProcAddr xrGetInstanceProcAddr = nullptr;
        PFN_xrEnumerateInstanceExtensionProperties xrEnumerateInstanceExtensionProperties = nullptr;
        PFN_xrCreateInstance xrCreateInstance = nullptr;
        PFN_xrDestroyInstance xrDestroyInstance = nullptr;
        PFN_xrGetInstanceProperties xrGetInstanceProperties = nullptr;
        PFN_xrGetSystem xrGetSystem = nullptr;
        PFN_xrEnumerateViewConfigurationViews xrEnumerateViewConfigurationViews = nullptr;
        PFN_xrEnumerateEnvironmentBlendModes xrEnumerateEnvironmentBlendModes = nullptr;
        PFN_xrCreateSession xrCreateSession = nullptr;
        PFN_xrDestroySession xrDestroySession = nullptr;
        PFN_xrStringToPath xrStringToPath = nullptr;
        PFN_xrPathToString xrPathToString = nullptr;
        PFN_xrCreateActionSet xrCreateActionSet = nullptr;
        PFN_xrDestroyActionSet xrDestroyActionSet = nullptr;
        PFN_xrCreateAction xrCreateAction = nullptr;
        PFN_xrDestroyAction xrDestroyAction = nullptr;
        PFN_xrSuggestInteractionProfileBindings xrSuggestInteractionProfileBindings = nullptr;
        PFN_xrGetCurrentInteractionProfile xrGetCurrentInteractionProfile = nullptr;
        PFN_xrAttachSessionActionSets xrAttachSessionActionSets = nullptr;
        PFN_xrGetActionStateBoolean xrGetActionStateBoolean = nullptr;
        PFN_xrGetActionStateFloat xrGetActionStateFloat = nullptr;
        PFN_xrGetActionStateVector2f xrGetActionStateVector2f = nullptr;
        PFN_xrGetActionStatePose xrGetActionStatePose = nullptr;
        PFN_xrSyncActions xrSyncActions = nullptr;
        PFN_xrApplyHapticFeedback xrApplyHapticFeedback = nullptr;
        PFN_xrStopHapticFeedback xrStopHapticFeedback = nullptr;
        PFN_xrCreateReferenceSpace xrCreateReferenceSpace = nullptr;
        PFN_xrDestroySpace xrDestroySpace = nullptr;
        PFN_xrCreateActionSpace xrCreateActionSpace = nullptr;
        PFN_xrLocateSpace xrLocateSpace = nullptr;
        PFN_xrEnumerateSwapchainFormats xrEnumerateSwapchainFormats = nullptr;
        PFN_xrCreateSwapchain xrCreateSwapchain = nullptr;
        PFN_xrDestroySwapchain xrDestroySwapchain = nullptr;
        PFN_xrEnumerateSwapchainImages xrEnumerateSwapchainImages = nullptr;
        PFN_xrAcquireSwapchainImage xrAcquireSwapchainImage = nullptr;
        PFN_xrWaitSwapchainImage xrWaitSwapchainImage = nullptr;
        PFN_xrReleaseSwapchainImage xrReleaseSwapchainImage = nullptr;
        PFN_xrPollEvent xrPollEvent = nullptr;
        PFN_xrBeginSession xrBeginSession = nullptr;
        PFN_xrEndSession xrEndSession = nullptr;
        PFN_xrWaitFrame xrWaitFrame = nullptr;
        PFN_xrBeginFrame xrBeginFrame = nullptr;
        PFN_xrEndFrame xrEndFrame = nullptr;
        PFN_xrLocateViews xrLocateViews = nullptr;
        PFN_xrGetD3D11GraphicsRequirementsKHR xrGetD3D11GraphicsRequirementsKHR = nullptr;
        PFN_xrGetVulkanInstanceExtensionsKHR xrGetVulkanInstanceExtensionsKHR = nullptr;
        PFN_xrGetVulkanDeviceExtensionsKHR xrGetVulkanDeviceExtensionsKHR = nullptr;
        PFN_xrGetVulkanGraphicsDeviceKHR xrGetVulkanGraphicsDeviceKHR = nullptr;
        PFN_xrGetVulkanGraphicsRequirementsKHR xrGetVulkanGraphicsRequirementsKHR = nullptr;
        PFN_xrCreateHandTrackerEXT xrCreateHandTrackerEXT = nullptr;
        PFN_xrDestroyHandTrackerEXT xrDestroyHandTrackerEXT = nullptr;
        PFN_xrLocateHandJointsEXT xrLocateHandJointsEXT = nullptr;
        PFN_xrGetVisibilityMaskKHR xrGetVisibilityMaskKHR = nullptr;
    };

    struct EyeSwapchain
    {
        XrSwapchain handle = XR_NULL_HANDLE;
        uint32_t width = 0;
        uint32_t height = 0;
        int64_t format = DXGI_FORMAT_UNKNOWN;
        std::vector<XrSwapchainImageD3D11KHR> images;
        std::vector<ComPtr<ID3D11RenderTargetView>> renderTargetViews;
    };

    struct GameEyeTexture
    {
        uint32_t generation = 0;
        uint64_t kmtHandle = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t format = 0;
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> shaderResourceView;
    };

    const char* VkResultName(VkResult result)
    {
        switch (result)
        {
        case VK_SUCCESS: return "VK_SUCCESS";
        case VK_NOT_READY: return "VK_NOT_READY";
        case VK_TIMEOUT: return "VK_TIMEOUT";
        case VK_EVENT_SET: return "VK_EVENT_SET";
        case VK_EVENT_RESET: return "VK_EVENT_RESET";
        case VK_INCOMPLETE: return "VK_INCOMPLETE";
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
        case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
        case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
        case VK_ERROR_FRAGMENTED_POOL: return "VK_ERROR_FRAGMENTED_POOL";
        case VK_ERROR_UNKNOWN: return "VK_ERROR_UNKNOWN";
        default: return "VK_UNKNOWN_RESULT";
        }
    }

    std::vector<std::string> SplitExtensionString(const std::string& extensions)
    {
        std::vector<std::string> result;
        std::istringstream stream(extensions);
        std::string item;
        while (stream >> item)
            result.push_back(item);
        return result;
    }

    bool HasName(const std::vector<std::string>& values, const char* name)
    {
        return std::find(values.begin(), values.end(), name) != values.end();
    }

    void AddUniqueName(std::vector<std::string>& values, const char* name)
    {
        if (name && *name && !HasName(values, name))
            values.emplace_back(name);
    }

    std::vector<const char*> MakeNamePointers(const std::vector<std::string>& values)
    {
        std::vector<const char*> pointers;
        pointers.reserve(values.size());
        for (const std::string& value : values)
            pointers.push_back(value.c_str());
        return pointers;
    }

    int Base64Value(char ch)
    {
        if (ch >= 'A' && ch <= 'Z')
            return ch - 'A';
        if (ch >= 'a' && ch <= 'z')
            return ch - 'a' + 26;
        if (ch >= '0' && ch <= '9')
            return ch - '0' + 52;
        if (ch == '+')
            return 62;
        if (ch == '/')
            return 63;
        return -1;
    }

    std::vector<uint32_t> DecodeBase64Spirv(const char* text)
    {
        std::vector<uint8_t> bytes;
        int value = 0;
        int valueBits = -8;
        for (const char* p = text; p && *p; ++p)
        {
            if (*p == '=')
                break;
            const int digit = Base64Value(*p);
            if (digit < 0)
                continue;
            value = (value << 6) | digit;
            valueBits += 6;
            if (valueBits >= 0)
            {
                bytes.push_back(static_cast<uint8_t>((value >> valueBits) & 0xFF));
                valueBits -= 8;
            }
        }

        if (bytes.empty() || (bytes.size() % sizeof(uint32_t)) != 0)
            return {};

        std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
        std::memcpy(words.data(), bytes.data(), bytes.size());
        return words;
    }

    bool IsSrgbVkFormat(VkFormat format)
    {
        switch (format)
        {
        case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_B8G8R8A8_SRGB:
            return true;
        default:
            return false;
        }
    }

    constexpr char kOpenXrBlitVertFlipSpvBase64[] =
        "AwIjBwAAAQALAAgAOgAAAAAAAAARAAIAAQAAAAsABgABAAAAR0xTTC5zdGQuNDUwAAAAAA4AAwAAAAAAAQAAAA8ACAAAAAAABAAAAG1haW4AAAAAFQAAACUAAAAwAAAAAwADAAIAAADCAQAABQAEAAQAAABtYWluAAAAAAUAAwAJAAAAcAAAAAUABgAVAAAAZ2xfVmVydGV4SW5kZXgAAAUABQAYAAAAaW5kZXhhYmxlAAAABQAGACMAAABnbF9QZXJWZXJ0ZXgAAAAABgAGACMAAAAAAAAAZ2xfUG9zaXRpb24ABgAHACMAAAABAAAAZ2xfUG9pbnRTaXplAAAAAAYABwAjAAAAAgAAAGdsX0NsaXBEaXN0YW5jZQAGAAcAIwAAAAMAAABnbF9DdWxsRGlzdGFuY2UABQADACUAAAAAAAAABQADADAAAAB2VXYABQAFADcAAABpbmRleGFibGUAAABHAAQAFQAAAAsAAAAqAAAARwADACMAAAACAAAASAAFACMAAAAAAAAACwAAAAAAAABIAAUAIwAAAAEAAAALAAAAAQAAAEgABQAjAAAAAgAAAAsAAAADAAAASAAFACMAAAADAAAACwAAAAQAAABHAAQAMAAAAB4AAAAAAAAAEwACAAIAAAAhAAMAAwAAAAIAAAAWAAMABgAAACAAAAAXAAQABwAAAAYAAAACAAAAIAAEAAgAAAAHAAAABwAAABUABAAKAAAAIAAAAAAAAAArAAQACgAAAAsAAAADAAAAHAAEAAwAAAAHAAAACwAAACsABAAGAAAADQAAAAAAgL8sAAUABwAAAA4AAAANAAAADQAAACsABAAGAAAADwAAAAAAQEAsAAUABwAAABAAAAAPAAAADQAAACwABQAHAAAAEQAAAA0AAAAPAAAALAAGAAwAAAASAAAADgAAABAAAAARAAAAFQAEABMAAAAgAAAAAQAAACAABAAUAAAAAQAAABMAAAA7AAQAFAAAABUAAAABAAAAIAAEABcAAAAHAAAADAAAACsABAAKAAAAGwAAAAEAAAAgAAQAHAAAAAcAAAAGAAAAFwAEACEAAAAGAAAABAAAABwABAAiAAAABgAAABsAAAAeAAYAIwAAACEAAAAGAAAAIgAAACIAAAAgAAQAJAAAAAMAAAAjAAAAOwAEACQAAAAlAAAAAwAAACsABAATAAAAJgAAAAAAAAArAAQABgAAACgAAAAAAAAAKwAEAAYAAAApAAAAAACAPyAABAAtAAAAAwAAACEAAAAgAAQALwAAAAMAAAAHAAAAOwAEAC8AAAAwAAAAAwAAACwABQAHAAAAMQAAACgAAAAoAAAAKwAEAAYAAAAyAAAAAAAAQCwABQAHAAAAMwAAADIAAAAoAAAALAAFAAcAAAA0AAAAKAAAADIAAAAsAAYADAAAADUAAAAxAAAAMwAAADQAAAA2AAUAAgAAAAQAAAAAAAAAAwAAAPgAAgAFAAAAOwAEAAgAAAAJAAAABwAAADsABAAXAAAAGAAAAAcAAAA7AAQAFwAAADcAAAAHAAAAPQAEABMAAAAWAAAAFQAAAD4AAwAYAAAAEgAAAEEABQAIAAAAGQAAABgAAAAWAAAAPQAEAAcAAAAaAAAAGQAAAD4AAwAJAAAAGgAAAEEABQAcAAAAHQAAAAkAAAAbAAAAPQAEAAYAAAAeAAAAHQAAAH8ABAAGAAAAHwAAAB4AAABBAAUAHAAAACAAAAAJAAAAGwAAAD4AAwAgAAAAHwAAAD0ABAAHAAAAJwAAAAkAAABRAAUABgAAACoAAAAnAAAAAAAAAFEABQAGAAAAKwAAACcAAAABAAAAUAAHACEAAAAsAAAAKgAAACsAAAAoAAAAKQAAAEEABQAtAAAALgAAACUAAAAmAAAAPgADAC4AAAAsAAAAPQAEABMAAAA2AAAAFQAAAD4AAwA3AAAANQAAAEEABQAIAAAAOAAAADcAAAA2AAAAPQAEAAcAAAA5AAAAOAAAAD4AAwAwAAAAOQAAAP0AAQA4AAEA";

    constexpr char kOpenXrBlitVertSpvBase64[] =
        "AwIjBwAAAQALAAgAMwAAAAAAAAARAAIAAQAAAAsABgABAAAAR0xTTC5zdGQuNDUwAAAAAA4AAwAAAAAAAQAAAA8ACAAAAAAABAAAAG1haW4AAAAAHwAAACMAAAAvAAAAAwADAAIAAADCAQAABQAEAAQAAABtYWluAAAAAAUAAwAMAAAAcG9zAAUAAwATAAAAdXYAAAUABgAdAAAAZ2xfUGVyVmVydGV4AAAAAAYABgAdAAAAAAAAAGdsX1Bvc2l0aW9uAAYABwAdAAAAAQAAAGdsX1BvaW50U2l6ZQAAAAAGAAcAHQAAAAIAAABnbF9DbGlwRGlzdGFuY2UABgAHAB0AAAADAAAAZ2xfQ3VsbERpc3RhbmNlAAUAAwAfAAAAAAAAAAUABgAjAAAAZ2xfVmVydGV4SW5kZXgAAAUAAwAvAAAAdlV2AEcAAwAdAAAAAgAAAEgABQAdAAAAAAAAAAsAAAAAAAAASAAFAB0AAAABAAAACwAAAAEAAABIAAUAHQAAAAIAAAALAAAAAwAAAEgABQAdAAAAAwAAAAsAAAAEAAAARwAEACMAAAALAAAAKgAAAEcABAAvAAAAHgAAAAAAAAATAAIAAgAAACEAAwADAAAAAgAAABYAAwAGAAAAIAAAABcABAAHAAAABgAAAAIAAAAVAAQACAAAACAAAAAAAAAAKwAEAAgAAAAJAAAAAwAAABwABAAKAAAABwAAAAkAAAAgAAQACwAAAAcAAAAKAAAAKwAEAAYAAAANAAAAAACAvywABQAHAAAADgAAAA0AAAANAAAAKwAEAAYAAAAPAAAAAABAQCwABQAHAAAAEAAAAA8AAAANAAAALAAFAAcAAAARAAAADQAAAA8AAAAsAAYACgAAABIAAAAOAAAAEAAAABEAAAArAAQABgAAABQAAAAAAAAALAAFAAcAAAAVAAAAFAAAABQAAAArAAQABgAAABYAAAAAAABALAAFAAcAAAAXAAAAFgAAABQAAAAsAAUABwAAABgAAAAUAAAAFgAAACwABgAKAAAAGQAAABUAAAAXAAAAGAAAABcABAAaAAAABgAAAAQAAAArAAQACAAAABsAAAABAAAAHAAEABwAAAAGAAAAGwAAAB4ABgAdAAAAGgAAAAYAAAAcAAAAHAAAACAABAAeAAAAAwAAAB0AAAA7AAQAHgAAAB8AAAADAAAAFQAEACAAAAAgAAAAAQAAACsABAAgAAAAIQAAAAAAAAAgAAQAIgAAAAEAAAAgAAAAOwAEACIAAAAjAAAAAQAAACAABAAlAAAABwAAAAcAAAArAAQABgAAACgAAAAAAIA/IAAEACwAAAADAAAAGgAAACAABAAuAAAAAwAAAAcAAAA7AAQALgAAAC8AAAADAAAANgAFAAIAAAAEAAAAAAAAAAMAAAD4AAIABQAAADsABAALAAAADAAAAAcAAAA7AAQACwAAABMAAAAHAAAAPgADAAwAAAASAAAAPgADABMAAAAZAAAAPQAEACAAAAAkAAAAIwAAAEEABQAlAAAAJgAAAAwAAAAkAAAAPQAEAAcAAAAnAAAAJgAAAFEABQAGAAAAKQAAACcAAAAAAAAAUQAFAAYAAAAqAAAAJwAAAAEAAABQAAcAGgAAACsAAAApAAAAKgAAABQAAAAoAAAAQQAFACwAAAAtAAAAHwAAACEAAAA+AAMALQAAACsAAAA9AAQAIAAAADAAAAAjAAAAQQAFACUAAAAxAAAAEwAAADAAAAA9AAQABwAAADIAAAAxAAAAPgADAC8AAAAyAAAA/QABADgAAQA=";

    constexpr char kOpenXrBlitFragSpvBase64[] =
        "AwIjBwAAAQALAAgAXwAAAAAAAAARAAIAAQAAAAsABgABAAAAR0xTTC5zdGQuNDUwAAAAAA4AAwAAAAAAAQAAAA8ABwAEAAAABAAAAG1haW4AAAAAPAAAAE4AAAAQAAMABAAAAAcAAAADAAMAAgAAAMIBAAAFAAQABAAAAG1haW4AAAAABQAHAAsAAABzcmdiVG9MaW5lYXIodmYzOwAAAAUAAwAKAAAAYwAAAAUABAAQAAAAY3V0b2ZmAAAFAAMAFQAAAGxvdwAFAAQAGgAAAGhpZ2gAAAAABQADAC0AAAB1dgAABQAGAC8AAABQdXNoQ29uc3RhbnRzAAAABgAFAC8AAAAAAAAAYm91bmRzAAAFAAMAMQAAAHBjAAAFAAMAPAAAAHZVdgAFAAMARQAAAGMAAAAFAAQASQAAAHNyY1RleAAABQAFAE4AAABvdXRDb2xvcgAAAAAFAAQAVAAAAHBhcmFtAAAARwADAC8AAAACAAAASAAFAC8AAAAAAAAAIwAAAAAAAABHAAQAPAAAAB4AAAAAAAAARwAEAEkAAAAhAAAAAAAAAEcABABJAAAAIgAAAAAAAABHAAQATgAAAB4AAAAAAAAAEwACAAIAAAAhAAMAAwAAAAIAAAAWAAMABgAAACAAAAAXAAQABwAAAAYAAAADAAAAIAAEAAgAAAAHAAAABwAAACEABAAJAAAABwAAAAgAAAAUAAIADQAAABcABAAOAAAADQAAAAMAAAAgAAQADwAAAAcAAAAOAAAAKwAEAAYAAAASAAAA5q4lPSwABgAHAAAAEwAAABIAAAASAAAAEgAAACsABAAGAAAAFwAAAFK4TkErAAQABgAAABwAAACuR2E9KwAEAAYAAAAfAAAAPQqHPysABAAGAAAAIgAAAJqZGUAsAAYABwAAACMAAAAiAAAAIgAAACIAAAAXAAQAKwAAAAYAAAACAAAAIAAEACwAAAAHAAAAKwAAABcABAAuAAAABgAAAAQAAAAeAAMALwAAAC4AAAAgAAQAMAAAAAkAAAAvAAAAOwAEADAAAAAxAAAACQAAABUABAAyAAAAIAAAAAEAAAArAAQAMgAAADMAAAAAAAAAIAAEADQAAAAJAAAALgAAACAABAA7AAAAAQAAACsAAAA7AAQAOwAAADwAAAABAAAAKwAEAAYAAAA+AAAAAAAAACwABQArAAAAPwAAAD4AAAA+AAAAKwAEAAYAAABAAAAAAACAPywABQArAAAAQQAAAEAAAABAAAAAIAAEAEQAAAAHAAAALgAAABkACQBGAAAABgAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAABsAAwBHAAAARgAAACAABABIAAAAAAAAAEcAAAA7AAQASAAAAEkAAAAAAAAAIAAEAE0AAAADAAAALgAAADsABABNAAAATgAAAAMAAAAsAAYABwAAAFEAAAA+AAAAPgAAAD4AAAAsAAYABwAAAFIAAABAAAAAQAAAAEAAAAAVAAQAVgAAACAAAAAAAAAAKwAEAFYAAABXAAAAAwAAACAABABYAAAABwAAAAYAAAA2AAUAAgAAAAQAAAAAAAAAAwAAAPgAAgAFAAAAOwAEACwAAAAtAAAABwAAADsABABEAAAARQAAAAcAAAA7AAQACAAAAFQAAAAHAAAAQQAFADQAAAA1AAAAMQAAADMAAAA9AAQALgAAADYAAAA1AAAATwAHACsAAAA3AAAANgAAADYAAAAAAAAAAQAAAEEABQA0AAAAOAAAADEAAAAzAAAAPQAEAC4AAAA5AAAAOAAAAE8ABwArAAAAOgAAADkAAAA5AAAAAgAAAAMAAAA9AAQAKwAAAD0AAAA8AAAADAAIACsAAABCAAAAAQAAACsAAAA9AAAAPwAAAEEAAAAMAAgAKwAAAEMAAAABAAAALgAAADcAAAA6AAAAQgAAAD4AAwAtAAAAQwAAAD0ABABHAAAASgAAAEkAAAA9AAQAKwAAAEsAAAAtAAAAVwAFAC4AAABMAAAASgAAAEsAAAA+AAMARQAAAEwAAAA9AAQALgAAAE8AAABFAAAATwAIAAcAAABQAAAATwAAAE8AAAAAAAAAAQAAAAIAAAAMAAgABwAAAFMAAAABAAAAKwAAAFAAAABRAAAAUgAAAD4AAwBUAAAAUwAAADkABQAHAAAAVQAAAAsAAABUAAAAQQAFAFgAAABZAAAARQAAAFcAAAA9AAQABgAAAFoAAABZAAAAUQAFAAYAAABbAAAAVQAAAAAAAABRAAUABgAAAFwAAABVAAAAAQAAAFEABQAGAAAAXQAAAFUAAAACAAAAUAAHAC4AAABeAAAAWwAAAFwAAABdAAAAWgAAAD4AAwBOAAAAXgAAAP0AAQA4AAEANgAFAAcAAAALAAAAAAAAAAkAAAA3AAMACAAAAAoAAAD4AAIADAAAADsABAAPAAAAEAAAAAcAAAA7AAQACAAAABUAAAAHAAAAOwAEAAgAAAAaAAAABwAAAD0ABAAHAAAAEQAAAAoAAAC8AAUADgAAABQAAAARAAAAEwAAAD4AAwAQAAAAFAAAAD0ABAAHAAAAFgAAAAoAAABQAAYABwAAABgAAAAXAAAAFwAAABcAAACIAAUABwAAABkAAAAWAAAAGAAAAD4AAwAVAAAAGQAAAD0ABAAHAAAAGwAAAAoAAABQAAYABwAAAB0AAAAcAAAAHAAAABwAAACBAAUABwAAAB4AAAAbAAAAHQAAAFAABgAHAAAAIAAAAB8AAAAfAAAAHwAAAIgABQAHAAAAIQAAAB4AAAAgAAAADAAHAAcAAAAkAAAAAQAAABoAAAAhAAAAIwAAAD4AAwAaAAAAJAAAAD0ABAAHAAAAJQAAABoAAAA9AAQABwAAACYAAAAVAAAAPQAEAA4AAAAnAAAAEAAAAKkABgAHAAAAKAAAACcAAAAmAAAAJQAAAP4AAgAoAAAAOAABAA==";
    // shaders/blit_box.frag (glslangValidator -V): filtered downscale for
    // OpenXRHelperDownsample=box. Same descriptor / push-constant interface.
    constexpr char kOpenXrBlitBoxFragSpvBase64[] =
        "AwIjBwAAAQALAAgAxQAAAAAAAAARAAIAAQAAABEAAgAyAAAACwAGAAEAAABHTFNMLnN0ZC40NTAAAAAADgADAAAAAAABAAAADwAHAAQAAAAEAAAAbWFpbgAAAAA8AAAAuQAAABAAAwAEAAAABwAAAAMAAwACAAAAwgEAAAUABAAEAAAAbWFpbgAAAAAFAAcACwAAAHNyZ2JUb0xpbmVhcih2ZjM7AAAABQADAAoAAABjAAAABQAEABAAAABjdXRvZmYAAAUAAwAVAAAAbG93AAUABAAaAAAAaGlnaAAAAAAFAAMALQAAAHV2AAAFAAYALwAAAFB1c2hDb25zdGFudHMAAAAGAAUALwAAAAAAAABib3VuZHMAAAUAAwAxAAAAcGMAAAUAAwA8AAAAdlV2AAUABABEAAAAdGV4U2l6ZQAFAAQASAAAAHNyY1RleAAABQAFAE4AAABmb290cHJpbnQAAAAFAAQAYAAAAHRhcHMAAAAABQAFAGkAAABmb290cHJpbnRVdgAFAAQAbQAAAHN0ZXBVdgAABQAEAHIAAABzdGFydAAAAAUAAwB7AAAAc3VtAAUABAB9AAAAYWxwaGEAAAAFAAMAfwAAAHkAAAAFAAMAiQAAAHgAAAAFAAMAlAAAAGMAAAAFAAQApAAAAHBhcmFtAAAABQADALEAAABuAAAABQAFALkAAABvdXRDb2xvcgAAAABHAAMALwAAAAIAAABIAAUALwAAAAAAAAAjAAAAAAAAAEcABAA8AAAAHgAAAAAAAABHAAQASAAAACEAAAAAAAAARwAEAEgAAAAiAAAAAAAAAEcABAC5AAAAHgAAAAAAAAATAAIAAgAAACEAAwADAAAAAgAAABYAAwAGAAAAIAAAABcABAAHAAAABgAAAAMAAAAgAAQACAAAAAcAAAAHAAAAIQAEAAkAAAAHAAAACAAAABQAAgANAAAAFwAEAA4AAAANAAAAAwAAACAABAAPAAAABwAAAA4AAAArAAQABgAAABIAAADmriU9LAAGAAcAAAATAAAAEgAAABIAAAASAAAAKwAEAAYAAAAXAAAAUrhOQSsABAAGAAAAHAAAAK5HYT0rAAQABgAAAB8AAAA9Coc/KwAEAAYAAAAiAAAAmpkZQCwABgAHAAAAIwAAACIAAAAiAAAAIgAAABcABAArAAAABgAAAAIAAAAgAAQALAAAAAcAAAArAAAAFwAEAC4AAAAGAAAABAAAAB4AAwAvAAAALgAAACAABAAwAAAACQAAAC8AAAA7AAQAMAAAADEAAAAJAAAAFQAEADIAAAAgAAAAAQAAACsABAAyAAAAMwAAAAAAAAAgAAQANAAAAAkAAAAuAAAAIAAEADsAAAABAAAAKwAAADsABAA7AAAAPAAAAAEAAAArAAQABgAAAD4AAAAAAAAALAAFACsAAAA/AAAAPgAAAD4AAAArAAQABgAAAEAAAAAAAIA/LAAFACsAAABBAAAAQAAAAEAAAAAZAAkARQAAAAYAAAABAAAAAAAAAAAAAAAAAAAAAQAAAAAAAAAbAAMARgAAAEUAAAAgAAQARwAAAAAAAABGAAAAOwAEAEcAAABIAAAAAAAAABcABABLAAAAMgAAAAIAAAAVAAQATwAAACAAAAAAAAAAKwAEAE8AAABQAAAAAAAAACAABABRAAAABwAAAAYAAAArAAQATwAAAFYAAAABAAAAIAAEAF8AAAAHAAAASwAAACsABAAyAAAAZAAAAAEAAAAsAAUASwAAAGUAAABkAAAAZAAAACsABAAyAAAAZgAAAAgAAAAsAAUASwAAAGcAAABmAAAAZgAAACsABAAGAAAAdAAAAAAAAD8sAAYABwAAAHwAAAA+AAAAPgAAAD4AAAAgAAQAfgAAAAcAAAAyAAAAIAAEAJMAAAAHAAAALgAAACwABgAHAAAAogAAAEAAAABAAAAAQAAAACsABABPAAAAqAAAAAMAAAAgAAQAuAAAAAMAAAAuAAAAOwAEALgAAAC5AAAAAwAAADYABQACAAAABAAAAAAAAAADAAAA+AACAAUAAAA7AAQALAAAAC0AAAAHAAAAOwAEACwAAABEAAAABwAAADsABAAsAAAATgAAAAcAAAA7AAQAXwAAAGAAAAAHAAAAOwAEACwAAABpAAAABwAAADsABAAsAAAAbQAAAAcAAAA7AAQALAAAAHIAAAAHAAAAOwAEAAgAAAB7AAAABwAAADsABABRAAAAfQAAAAcAAAA7AAQAfgAAAH8AAAAHAAAAOwAEAH4AAACJAAAABwAAADsABACTAAAAlAAAAAcAAAA7AAQACAAAAKQAAAAHAAAAOwAEAFEAAACxAAAABwAAAEEABQA0AAAANQAAADEAAAAzAAAAPQAEAC4AAAA2AAAANQAAAE8ABwArAAAANwAAADYAAAA2AAAAAAAAAAEAAABBAAUANAAAADgAAAAxAAAAMwAAAD0ABAAuAAAAOQAAADgAAABPAAcAKwAAADoAAAA5AAAAOQAAAAIAAAADAAAAPQAEACsAAAA9AAAAPAAAAAwACAArAAAAQgAAAAEAAAArAAAAPQAAAD8AAABBAAAADAAIACsAAABDAAAAAQAAAC4AAAA3AAAAOgAAAEIAAAA+AAMALQAAAEMAAAA9AAQARgAAAEkAAABIAAAAZAAEAEUAAABKAAAASQAAAGcABQBLAAAATAAAAEoAAAAzAAAAbwAEACsAAABNAAAATAAAAD4AAwBEAAAATQAAAEEABQBRAAAAUgAAAC0AAABQAAAAPQAEAAYAAABTAAAAUgAAAM8ABAAGAAAAVAAAAFMAAAAMAAYABgAAAFUAAAABAAAABAAAAFQAAABBAAUAUQAAAFcAAAAtAAAAVgAAAD0ABAAGAAAAWAAAAFcAAADQAAQABgAAAFkAAABYAAAADAAGAAYAAABaAAAAAQAAAAQAAABZAAAAUAAFACsAAABbAAAAVQAAAFoAAAA9AAQAKwAAAFwAAABEAAAAhQAFACsAAABdAAAAWwAAAFwAAAAMAAcAKwAAAF4AAAABAAAAKAAAAF0AAABBAAAAPgADAE4AAABeAAAAPQAEACsAAABhAAAATgAAAAwABgArAAAAYgAAAAEAAAAJAAAAYQAAAG4ABABLAAAAYwAAAGIAAAAMAAgASwAAAGgAAAABAAAALQAAAGMAAABlAAAAZwAAAD4AAwBgAAAAaAAAAD0ABAArAAAAagAAAE4AAAA9AAQAKwAAAGsAAABEAAAAiAAFACsAAABsAAAAagAAAGsAAAA+AAMAaQAAAGwAAAA9AAQAKwAAAG4AAABpAAAAPQAEAEsAAABvAAAAYAAAAG8ABAArAAAAcAAAAG8AAACIAAUAKwAAAHEAAABuAAAAcAAAAD4AAwBtAAAAcQAAAD0ABAArAAAAcwAAAC0AAAA9AAQAKwAAAHUAAABpAAAAjgAFACsAAAB2AAAAdQAAAHQAAACDAAUAKwAAAHcAAABzAAAAdgAAAD0ABAArAAAAeAAAAG0AAACOAAUAKwAAAHkAAAB4AAAAdAAAAIEABQArAAAAegAAAHcAAAB5AAAAPgADAHIAAAB6AAAAPgADAHsAAAB8AAAAPgADAH0AAAA+AAAAPgADAH8AAAAzAAAA+QACAIAAAAD4AAIAgAAAAPYABACCAAAAgwAAAAAAAAD5AAIAhAAAAPgAAgCEAAAAPQAEADIAAACFAAAAfwAAAEEABQB+AAAAhgAAAGAAAABWAAAAPQAEADIAAACHAAAAhgAAALEABQANAAAAiAAAAIUAAACHAAAA+gAEAIgAAACBAAAAggAAAPgAAgCBAAAAPgADAIkAAAAzAAAA+QACAIoAAAD4AAIAigAAAPYABACMAAAAjQAAAAAAAAD5AAIAjgAAAPgAAgCOAAAAPQAEADIAAACPAAAAiQAAAEEABQB+AAAAkAAAAGAAAABQAAAAPQAEADIAAACRAAAAkAAAALEABQANAAAAkgAAAI8AAACRAAAA+gAEAJIAAACLAAAAjAAAAPgAAgCLAAAAPQAEAEYAAACVAAAASAAAAD0ABAArAAAAlgAAAHIAAAA9AAQAMgAAAJcAAACJAAAAbwAEAAYAAACYAAAAlwAAAD0ABAAyAAAAmQAAAH8AAABvAAQABgAAAJoAAACZAAAAUAAFACsAAACbAAAAmAAAAJoAAAA9AAQAKwAAAJwAAABtAAAAhQAFACsAAACdAAAAmwAAAJwAAACBAAUAKwAAAJ4AAACWAAAAnQAAAFcABQAuAAAAnwAAAJUAAACeAAAAPgADAJQAAACfAAAAPQAEAC4AAACgAAAAlAAAAE8ACAAHAAAAoQAAAKAAAACgAAAAAAAAAAEAAAACAAAADAAIAAcAAACjAAAAAQAAACsAAAChAAAAfAAAAKIAAAA+AAMApAAAAKMAAAA5AAUABwAAAKUAAAALAAAApAAAAD0ABAAHAAAApgAAAHsAAACBAAUABwAAAKcAAACmAAAApQAAAD4AAwB7AAAApwAAAEEABQBRAAAAqQAAAJQAAACoAAAAPQAEAAYAAACqAAAAqQAAAD0ABAAGAAAAqwAAAH0AAACBAAUABgAAAKwAAACrAAAAqgAAAD4AAwB9AAAArAAAAPkAAgCNAAAA+AACAI0AAAA9AAQAMgAAAK0AAACJAAAAgAAFADIAAACuAAAArQAAAGQAAAA+AAMAiQAAAK4AAAD5AAIAigAAAPgAAgCMAAAA+QACAIMAAAD4AAIAgwAAAD0ABAAyAAAArwAAAH8AAACAAAUAMgAAALAAAACvAAAAZAAAAD4AAwB/AAAAsAAAAPkAAgCAAAAA+AACAIIAAABBAAUAfgAAALIAAABgAAAAUAAAAD0ABAAyAAAAswAAALIAAABBAAUAfgAAALQAAABgAAAAVgAAAD0ABAAyAAAAtQAAALQAAACEAAUAMgAAALYAAACzAAAAtQAAAG8ABAAGAAAAtwAAALYAAAA+AAMAsQAAALcAAAA9AAQABwAAALoAAAB7AAAAPQAEAAYAAAC7AAAAsQAAAFAABgAHAAAAvAAAALsAAAC7AAAAuwAAAIgABQAHAAAAvQAAALoAAAC8AAAAPQAEAAYAAAC+AAAAfQAAAD0ABAAGAAAAvwAAALEAAACIAAUABgAAAMAAAAC+AAAAvwAAAFEABQAGAAAAwQAAAL0AAAAAAAAAUQAFAAYAAADCAAAAvQAAAAEAAABRAAUABgAAAMMAAAC9AAAAAgAAAFAABwAuAAAAxAAAAMEAAADCAAAAwwAAAMAAAAA+AAMAuQAAAMQAAAD9AAEAOAABADYABQAHAAAACwAAAAAAAAAJAAAANwADAAgAAAAKAAAA+AACAAwAAAA7AAQADwAAABAAAAAHAAAAOwAEAAgAAAAVAAAABwAAADsABAAIAAAAGgAAAAcAAAA9AAQABwAAABEAAAAKAAAAvAAFAA4AAAAUAAAAEQAAABMAAAA+AAMAEAAAABQAAAA9AAQABwAAABYAAAAKAAAAUAAGAAcAAAAYAAAAFwAAABcAAAAXAAAAiAAFAAcAAAAZAAAAFgAAABgAAAA+AAMAFQAAABkAAAA9AAQABwAAABsAAAAKAAAAUAAGAAcAAAAdAAAAHAAAABwAAAAcAAAAgQAFAAcAAAAeAAAAGwAAAB0AAABQAAYABwAAACAAAAAfAAAAHwAAAB8AAACIAAUABwAAACEAAAAeAAAAIAAAAAwABwAHAAAAJAAAAAEAAAAaAAAAIQAAACMAAAA+AAMAGgAAACQAAAA9AAQABwAAACUAAAAaAAAAPQAEAAcAAAAmAAAAFQAAAD0ABAAOAAAAJwAAABAAAACpAAYABwAAACgAAAAnAAAAJgAAACUAAAD+AAIAKAAAADgAAQA=";

    struct VulkanDispatch
    {
        PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
        PFN_vkCreateInstance vkCreateInstance = nullptr;
        PFN_vkEnumerateInstanceExtensionProperties vkEnumerateInstanceExtensionProperties = nullptr;
        PFN_vkDestroyInstance vkDestroyInstance = nullptr;
        PFN_vkGetInstanceProcAddr vkGetInstanceProcAddrInstance = nullptr;
        PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr = nullptr;
        PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties = nullptr;
        PFN_vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceQueueFamilyProperties = nullptr;
        PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties = nullptr;
        PFN_vkEnumerateDeviceExtensionProperties vkEnumerateDeviceExtensionProperties = nullptr;
        PFN_vkCreateDevice vkCreateDevice = nullptr;
        PFN_vkDestroyDevice vkDestroyDevice = nullptr;
        PFN_vkGetDeviceQueue vkGetDeviceQueue = nullptr;
        PFN_vkDeviceWaitIdle vkDeviceWaitIdle = nullptr;
        PFN_vkCreateCommandPool vkCreateCommandPool = nullptr;
        PFN_vkDestroyCommandPool vkDestroyCommandPool = nullptr;
        PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers = nullptr;
        PFN_vkResetCommandBuffer vkResetCommandBuffer = nullptr;
        PFN_vkBeginCommandBuffer vkBeginCommandBuffer = nullptr;
        PFN_vkEndCommandBuffer vkEndCommandBuffer = nullptr;
        PFN_vkQueueSubmit vkQueueSubmit = nullptr;
        PFN_vkQueueWaitIdle vkQueueWaitIdle = nullptr;
        PFN_vkCreateFence vkCreateFence = nullptr;
        PFN_vkDestroyFence vkDestroyFence = nullptr;
        PFN_vkWaitForFences vkWaitForFences = nullptr;
        PFN_vkResetFences vkResetFences = nullptr;
        PFN_vkCreateImage vkCreateImage = nullptr;
        PFN_vkDestroyImage vkDestroyImage = nullptr;
        PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements = nullptr;
        PFN_vkCreateBuffer vkCreateBuffer = nullptr;
        PFN_vkDestroyBuffer vkDestroyBuffer = nullptr;
        PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements = nullptr;
        PFN_vkAllocateMemory vkAllocateMemory = nullptr;
        PFN_vkFreeMemory vkFreeMemory = nullptr;
        PFN_vkBindImageMemory vkBindImageMemory = nullptr;
        PFN_vkBindBufferMemory vkBindBufferMemory = nullptr;
        PFN_vkMapMemory vkMapMemory = nullptr;
        PFN_vkUnmapMemory vkUnmapMemory = nullptr;
        PFN_vkGetMemoryWin32HandlePropertiesKHR vkGetMemoryWin32HandlePropertiesKHR = nullptr;
        PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier = nullptr;
        PFN_vkCmdBlitImage vkCmdBlitImage = nullptr;
        PFN_vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer = nullptr;
        PFN_vkCmdClearColorImage vkCmdClearColorImage = nullptr;
        PFN_vkCreateImageView vkCreateImageView = nullptr;
        PFN_vkDestroyImageView vkDestroyImageView = nullptr;
        PFN_vkCreateSampler vkCreateSampler = nullptr;
        PFN_vkDestroySampler vkDestroySampler = nullptr;
        PFN_vkCreateShaderModule vkCreateShaderModule = nullptr;
        PFN_vkDestroyShaderModule vkDestroyShaderModule = nullptr;
        PFN_vkCreateRenderPass vkCreateRenderPass = nullptr;
        PFN_vkDestroyRenderPass vkDestroyRenderPass = nullptr;
        PFN_vkCreateFramebuffer vkCreateFramebuffer = nullptr;
        PFN_vkDestroyFramebuffer vkDestroyFramebuffer = nullptr;
        PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout = nullptr;
        PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout = nullptr;
        PFN_vkCreateDescriptorPool vkCreateDescriptorPool = nullptr;
        PFN_vkDestroyDescriptorPool vkDestroyDescriptorPool = nullptr;
        PFN_vkAllocateDescriptorSets vkAllocateDescriptorSets = nullptr;
        PFN_vkUpdateDescriptorSets vkUpdateDescriptorSets = nullptr;
        PFN_vkCreatePipelineLayout vkCreatePipelineLayout = nullptr;
        PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout = nullptr;
        PFN_vkCreateGraphicsPipelines vkCreateGraphicsPipelines = nullptr;
        PFN_vkDestroyPipeline vkDestroyPipeline = nullptr;
        PFN_vkCmdBeginRenderPass vkCmdBeginRenderPass = nullptr;
        PFN_vkCmdEndRenderPass vkCmdEndRenderPass = nullptr;
        PFN_vkCmdBindPipeline vkCmdBindPipeline = nullptr;
        PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets = nullptr;
        PFN_vkCmdPushConstants vkCmdPushConstants = nullptr;
        PFN_vkCmdSetViewport vkCmdSetViewport = nullptr;
        PFN_vkCmdSetScissor vkCmdSetScissor = nullptr;
        PFN_vkCmdDraw vkCmdDraw = nullptr;
    };

    struct VulkanEyeSwapchain
    {
        XrSwapchain handle = XR_NULL_HANDLE;
        uint32_t width = 0;
        uint32_t height = 0;
        VkFormat format = VK_FORMAT_UNDEFINED;
        bool supportsTransferSrc = false;
        std::vector<XrSwapchainImageVulkanKHR> images;
        std::vector<VkImageLayout> layouts;
        std::vector<VkImageView> imageViews;
        std::vector<VkFramebuffer> framebuffers;
    };

    struct VulkanGameEyeTexture
    {
        uint32_t generation = 0;
        uint64_t kmtHandle = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
        float uMin = 0.0f;
        float vMin = 0.0f;
        float uMax = 1.0f;
        float vMax = 1.0f;
        float renderFovXDeg = 90.0f;
        float renderAspect = 1.0f;
        // Explicit rendered frustum (bridge v15); valid only when all four set.
        bool haveExplicitFov = false;
        XrFovf explicitFov{};
        bool ownsImport = true;
    };

    void ApplyExplicitFov(VulkanGameEyeTexture& eye, const L4D2VROpenXrSharedTextureDesc& desc)
    {
        const bool ok = std::isfinite(desc.tanLeft) && std::isfinite(desc.tanRight)
            && std::isfinite(desc.tanDown) && std::isfinite(desc.tanUp)
            && desc.tanLeft < desc.tanRight - 0.001f && desc.tanDown < desc.tanUp - 0.001f
            && std::fabs(desc.tanLeft) < 20.0f && std::fabs(desc.tanRight) < 20.0f
            && std::fabs(desc.tanDown) < 20.0f && std::fabs(desc.tanUp) < 20.0f;
        eye.haveExplicitFov = ok;
        if (ok)
        {
            eye.explicitFov.angleLeft = std::atan(desc.tanLeft);
            eye.explicitFov.angleRight = std::atan(desc.tanRight);
            eye.explicitFov.angleDown = std::atan(desc.tanDown);
            eye.explicitFov.angleUp = std::atan(desc.tanUp);
        }
    }

    class BridgeWriter
    {
    public:
        bool Open(const std::wstring& mappingName, Logger& log)
        {
            if (mappingName.empty())
                return true;

            m_Mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mappingName.c_str());
            if (!m_Mapping)
            {
                log.Print("OpenFileMapping failed for bridge mapping (GetLastError=%lu)", GetLastError());
                return false;
            }

            m_State = static_cast<L4D2VROpenXrBridgeState*>(
                MapViewOfFile(m_Mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(L4D2VROpenXrBridgeState)));
            if (!m_State)
            {
                log.Print("MapViewOfFile failed for bridge mapping (GetLastError=%lu)", GetLastError());
                CloseHandle(m_Mapping);
                m_Mapping = nullptr;
                return false;
            }

            if (m_State->magic != L4D2VR_OPENXR_BRIDGE_MAGIC ||
                m_State->version != L4D2VR_OPENXR_BRIDGE_VERSION ||
                m_State->size != sizeof(L4D2VROpenXrBridgeState))
            {
                log.Print("Bridge mapping has incompatible header");
                return false;
            }

            m_State->helperPid = GetCurrentProcessId();
            Update(L4D2VROpenXrBridgeStatus::Starting, 0, 0, "helper started");
            return true;
        }

        ~BridgeWriter()
        {
            if (m_State)
            {
                UnmapViewOfFile(m_State);
                m_State = nullptr;
            }
            if (m_Mapping)
            {
                CloseHandle(m_Mapping);
                m_Mapping = nullptr;
            }
        }

        void Update(L4D2VROpenXrBridgeStatus status, int32_t exitCode, uint32_t submittedFrames, const char* detail)
        {
            if (!m_State)
                return;

            m_State->status = static_cast<uint32_t>(status);
            m_State->exitCode = exitCode;
            m_State->submittedFrames = submittedFrames;
            m_State->heartbeatTickMs = GetTickCount64();
            if (detail)
            {
                std::snprintf(m_State->detail, sizeof(m_State->detail), "%s", detail);
            }
        }

        bool HasState() const
        {
            return m_State != nullptr;
        }

        bool SharedTexturesReady() const
        {
            return m_State &&
                (m_State->sharedTexturesReadyMask & L4D2VR_OPENXR_EYES_READY_MASK) == L4D2VR_OPENXR_EYES_READY_MASK;
        }

        uint32_t SharedTextureGeneration() const
        {
            return m_State ? m_State->sharedTextureGeneration : 0;
        }

        L4D2VROpenXrSharedTextureDesc SharedTexture(uint32_t eyeIndex) const
        {
            if (!m_State || eyeIndex >= L4D2VR_OPENXR_EYE_COUNT)
                return {};
            return m_State->eyeTextures[eyeIndex];
        }

        // Seqlock read of both eyes. The game rotates publish textures now, so a
        // torn read puts each eye on a different game frame.
        bool ReadSharedTexturePair(
            L4D2VROpenXrSharedTextureDesc& left,
            L4D2VROpenXrSharedTextureDesc& right,
            uint32_t& generation) const
        {
            if (!m_State)
                return false;

            for (int attempt = 0; attempt < 64; ++attempt)
            {
                const uint32_t before = m_State->sharedTextureGeneration;
                if (before == 0 || (before & 1u) != 0)
                {
                    // Odd generation = the game is mid-write. Yielding lets it
                    // finish; spinning 8 times used to miss and kill the helper.
                    if (attempt >= 4)
                        SwitchToThread();
                    continue;
                }
                L4D2VR_SeqlockAcquire();
                left = m_State->eyeTextures[L4D2VR_OPENXR_EYE_LEFT];
                right = m_State->eyeTextures[L4D2VR_OPENXR_EYE_RIGHT];
                L4D2VR_SeqlockAcquire();
                if (m_State->sharedTextureGeneration == before)
                {
                    generation = before;
                    return true;
                }
            }
            return false;
        }

        uint32_t OverlayGeneration() const
        {
            return m_State ? m_State->overlayGeneration : 0;
        }

        L4D2VROpenXrOverlayDesc Overlay(uint32_t overlayIndex) const
        {
            if (!m_State || overlayIndex >= L4D2VR_OPENXR_OVERLAY_COUNT)
                return {};
            return m_State->overlays[overlayIndex];
        }

        // Seqlock copy. Overlay() alone can tear a shared-handle descriptor
        // while the game republishes the HUD quad.
        bool ReadOverlay(uint32_t overlayIndex, L4D2VROpenXrOverlayDesc& out, uint32_t& generation) const
        {
            if (!m_State || overlayIndex >= L4D2VR_OPENXR_OVERLAY_COUNT)
                return false;

            for (int attempt = 0; attempt < 8; ++attempt)
            {
                const uint32_t gen0 = m_State->overlayGeneration;
                if (gen0 == 0 || (gen0 & 1u))
                    continue;

                L4D2VR_SeqlockAcquire();
                const L4D2VROpenXrOverlayDesc snapshot = m_State->overlays[overlayIndex];
                L4D2VR_SeqlockAcquire();
                const uint32_t gen1 = m_State->overlayGeneration;
                if (gen0 == gen1 && !(gen1 & 1u))
                {
                    out = snapshot;
                    generation = gen1;
                    return true;
                }
            }
            return false;
        }

        bool ReadOverlayFrame(uint32_t& frameId, uint32_t* generation = nullptr) const
        {
            if (!m_State)
                return false;

            for (int attempt = 0; attempt < 3; ++attempt)
            {
                const uint32_t gen0 = m_State->overlayFrameGeneration;
                if (gen0 == 0 || (gen0 & 1u))
                    continue;

                L4D2VR_SeqlockAcquire();
                const uint32_t snapshotFrameId = m_State->overlayFrameId;
                L4D2VR_SeqlockAcquire();
                const uint32_t gen1 = m_State->overlayFrameGeneration;
                if (gen0 == gen1 && !(gen1 & 1u) && snapshotFrameId != 0)
                {
                    frameId = snapshotFrameId;
                    if (generation)
                        *generation = gen1;
                    return true;
                }
            }

            return false;
        }

        bool ReadSharedTextureFrame(uint32_t& frameId, uint32_t* generation = nullptr) const
        {
            if (!m_State)
                return false;

            for (int attempt = 0; attempt < 3; ++attempt)
            {
                const uint32_t gen0 = m_State->sharedTextureFrameGeneration;
                if (gen0 == 0 || (gen0 & 1u))
                    continue;

                L4D2VR_SeqlockAcquire();
                const uint32_t snapshotFrameId = m_State->sharedTextureFrameId;
                L4D2VR_SeqlockAcquire();
                const uint32_t gen1 = m_State->sharedTextureFrameGeneration;
                if (gen0 == gen1 && !(gen1 & 1u) && snapshotFrameId != 0)
                {
                    frameId = snapshotFrameId;
                    if (generation)
                        *generation = gen1;
                    return true;
                }
            }

            return false;
        }

        bool ReadMenuQuad(L4D2VROpenXrMenuQuadDesc& menu) const
        {
            if (!m_State)
                return false;
            for (int attempt = 0; attempt < 3; ++attempt)
            {
                const uint32_t gen0 = m_State->menuQuadGeneration;
                if (gen0 == 0 || (gen0 & 1u))
                    continue;
                L4D2VR_SeqlockAcquire();
                L4D2VROpenXrMenuQuadDesc snapshot = m_State->menuQuad;
                L4D2VR_SeqlockAcquire();
                if (m_State->menuQuadGeneration == gen0)
                {
                    menu = snapshot;
                    return true;
                }
            }
            return false;
        }

        bool ReadGameRenderPose(L4D2VROpenXrPoseDesc& pose, uint32_t* generation = nullptr) const
        {
            if (!m_State)
                return false;

            for (int attempt = 0; attempt < 3; ++attempt)
            {
                const uint32_t gen0 = m_State->gameRenderPoseGeneration;
                if (gen0 == 0 || (gen0 & 1u))
                    continue;

                L4D2VR_SeqlockAcquire();
                L4D2VROpenXrPoseDesc snapshot = m_State->gameRenderPose;
                L4D2VR_SeqlockAcquire();
                const uint32_t gen1 = m_State->gameRenderPoseGeneration;
                if (gen0 == gen1 && !(gen1 & 1u) && snapshot.valid)
                {
                    pose = snapshot;
                    if (generation)
                        *generation = gen1;
                    return true;
                }
            }

            return false;
        }

        void PublishHmdPose(const L4D2VROpenXrPoseDesc& pose)
        {
            if (!m_State || !pose.valid)
                return;

            L4D2VR_SeqlockBegin(m_State->trackingPoseGeneration);
            m_State->hmdPose = pose;
            L4D2VR_SeqlockEnd(m_State->trackingPoseGeneration);
            m_State->heartbeatTickMs = GetTickCount64();
        }

        void PublishStagePose(const L4D2VROpenXrPoseDesc& pose)
        {
            if (!m_State)
                return;

            L4D2VR_SeqlockBegin(m_State->stagePoseGeneration);
            m_State->stagePose = pose;
            L4D2VR_SeqlockEnd(m_State->stagePoseGeneration);
        }

        void PublishRuntimeViewConfig(const L4D2VROpenXrRuntimeViewConfigDesc& config)
        {
            if (!m_State || !config.valid)
                return;

            L4D2VR_SeqlockBegin(m_State->runtimeViewConfigGeneration);
            m_State->runtimeViewConfig = config;
            L4D2VR_SeqlockEnd(m_State->runtimeViewConfigGeneration);
            m_State->heartbeatTickMs = GetTickCount64();
        }

        void PublishVisibilityMask(const L4D2VROpenXrVisibilityMaskDesc& mask)
        {
            if (!m_State)
                return;

            L4D2VR_SeqlockBegin(m_State->visibilityMaskGeneration);
            m_State->visibilityMask = mask;
            L4D2VR_SeqlockEnd(m_State->visibilityMaskGeneration);
            m_State->heartbeatTickMs = GetTickCount64();
        }

        void PublishInputState(const L4D2VROpenXrInputStateDesc& inputState)
        {
            if (!m_State || !inputState.valid)
                return;

            L4D2VR_SeqlockBegin(m_State->inputStateGeneration);
            m_State->inputState = inputState;
            L4D2VR_SeqlockEnd(m_State->inputStateGeneration);
            m_State->heartbeatTickMs = GetTickCount64();
        }

        // Blit progress for the game's publish-slot reuse. The game must not
        // overwrite a slot until the blit out of it has finished on the GPU;
        // a timer on its side cannot know that when our queue is stuck behind
        // the game's own work (tearing in GPU-bound areas, 2026-09-06).
        uint32_t ReadHelperReadWaitWord() const
        {
            if (!m_State)
                return 0;
            const uint32_t v = m_State->helperReadWaitUs;
            std::atomic_thread_fence(std::memory_order_acquire);
            return v;
        }

        void PublishSmoothing(uint32_t word)
        {
            if (!m_State || m_State->helperSmoothing == word)
                return;
            m_State->helperSmoothing = word;
            std::atomic_thread_fence(std::memory_order_release);
        }

        uint32_t ReadDebugMarkSeq() const
        {
            if (!m_State)
                return 0;
            const uint32_t v = m_State->debugMarkSeq;
            std::atomic_thread_fence(std::memory_order_acquire);
            return v;
        }

        void NoteConsumingFrame(uint32_t frameId)
        {
            if (!m_State)
                return;
            m_State->helperConsumingFrameId = frameId;
            std::atomic_thread_fence(std::memory_order_release);
        }

        void NoteConsumedFrame(uint32_t frameId)
        {
            if (!m_State)
                return;
            // Frame id, then release, then the count flag. The game loads
            // count first and only then the frame id, so a new count cannot
            // pair with the previous id.
            m_State->helperConsumedFrameId = frameId;
            std::atomic_thread_fence(std::memory_order_release);
            ++m_State->helperConsumedCount;
        }

        bool ReadHapticRequest(uint32_t handIndex, L4D2VROpenXrHapticRequestDesc& request) const
        {
            if (!m_State || handIndex >= L4D2VR_OPENXR_HAND_COUNT)
                return false;

            const L4D2VROpenXrHapticRequestDesc& sharedRequest = m_State->hapticRequests[handIndex];
            for (int attempt = 0; attempt < 3; ++attempt)
            {
                const uint32_t seq0 = sharedRequest.sequence;
                if (seq0 == 0 || (seq0 & 1u))
                    continue;

                L4D2VROpenXrHapticRequestDesc snapshot = sharedRequest;
                const uint32_t seq1 = sharedRequest.sequence;
                if (seq0 == seq1 && !(seq1 & 1u) && snapshot.valid)
                {
                    request = snapshot;
                    return true;
                }
            }

            return false;
        }

    private:
        HANDLE m_Mapping = nullptr;
        L4D2VROpenXrBridgeState* m_State = nullptr;
    };

    L4D2VROpenXrPoseDesc BuildHmdPoseFromLocatedViews(
        const std::vector<XrView>& views,
        uint32_t locatedCount,
        XrViewStateFlags viewStateFlags,
        XrTime displayTime)
    {
        L4D2VROpenXrPoseDesc pose{};
        if (locatedCount == 0 || views.empty())
            return pose;

        const bool orientationValid = (viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0;
        const bool positionValid = (viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0;
        if (!orientationValid)
            return pose;

        const uint32_t count = std::min<uint32_t>(locatedCount, static_cast<uint32_t>(views.size()));
        pose.valid = 1;
        pose.viewStateFlags = static_cast<uint32_t>(viewStateFlags);
        pose.displayTime = static_cast<int64_t>(displayTime);
        pose.orientation[0] = views[0].pose.orientation.x;
        pose.orientation[1] = views[0].pose.orientation.y;
        pose.orientation[2] = views[0].pose.orientation.z;
        pose.orientation[3] = views[0].pose.orientation.w;

        if (positionValid)
        {
            for (uint32_t i = 0; i < count; ++i)
            {
                pose.position[0] += views[i].pose.position.x;
                pose.position[1] += views[i].pose.position.y;
                pose.position[2] += views[i].pose.position.z;
            }
            const float invCount = 1.0f / static_cast<float>(count);
            pose.position[0] *= invCount;
            pose.position[1] *= invCount;
            pose.position[2] *= invCount;
        }
        if (count >= 2)
        {
            const XrVector3f& left = views[0].pose.position;
            const XrVector3f& right = views[1].pose.position;
            const float dx = right.x - left.x;
            const float dy = right.y - left.y;
            const float dz = right.z - left.z;
            float ipd = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!(std::isfinite(ipd) && ipd > 0.01f && ipd < 0.20f))
                ipd = 0.063f;
            uint32_t ipdBits = 0;
            std::memcpy(&ipdBits, &ipd, sizeof(ipdBits));
            pose.reserved0 = ipdBits;
        }
        return pose;
    }

    float ExtractOpenXrYaw(const XrQuaternionf& orientation)
    {
        float x = orientation.x;
        float y = orientation.y;
        float z = orientation.z;
        float w = orientation.w;
        const float lenSq = x * x + y * y + z * z + w * w;
        if (lenSq > 0.000001f)
        {
            const float invLen = 1.0f / std::sqrt(lenSq);
            x *= invLen;
            y *= invLen;
            z *= invLen;
            w *= invLen;
        }
        else
        {
            x = 0.0f;
            y = 0.0f;
            z = 0.0f;
            w = 1.0f;
        }

        return std::atan2(
            2.0f * (w * y + x * z),
            1.0f - 2.0f * (y * y + z * z));
    }

    XrQuaternionf MakeOpenXrYawQuaternion(float yaw)
    {
        const float half = yaw * 0.5f;
        return XrQuaternionf{ 0.0f, std::sin(half), 0.0f, std::cos(half) };
    }

    XrQuaternionf NormalizeOpenXrQuaternion(const float orientation[4])
    {
        XrQuaternionf q{
            orientation[0],
            orientation[1],
            orientation[2],
            orientation[3]
        };
        const float lenSq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
        if (lenSq > 0.000001f)
        {
            const float invLen = 1.0f / std::sqrt(lenSq);
            q.x *= invLen;
            q.y *= invLen;
            q.z *= invLen;
            q.w *= invLen;
        }
        else
        {
            q = XrQuaternionf{ 0.0f, 0.0f, 0.0f, 1.0f };
        }
        return q;
    }

    XrVector3f RotateOpenXrVector(const XrQuaternionf& q, const XrVector3f& v)
    {
        const float tx = 2.0f * (q.y * v.z - q.z * v.y);
        const float ty = 2.0f * (q.z * v.x - q.x * v.z);
        const float tz = 2.0f * (q.x * v.y - q.y * v.x);
        return XrVector3f{
            v.x + q.w * tx + (q.y * tz - q.z * ty),
            v.y + q.w * ty + (q.z * tx - q.x * tz),
            v.z + q.w * tz + (q.x * ty - q.y * tx)
        };
    }

    float GetLocatedViewIpd(const std::vector<XrView>& views, uint32_t locatedCount)
    {
        if (locatedCount < 2 || views.size() < 2)
            return 0.063f;

        const XrVector3f& left = views[L4D2VR_OPENXR_EYE_LEFT].pose.position;
        const XrVector3f& right = views[L4D2VR_OPENXR_EYE_RIGHT].pose.position;
        const float dx = right.x - left.x;
        const float dy = right.y - left.y;
        const float dz = right.z - left.z;
        const float ipd = std::sqrt(dx * dx + dy * dy + dz * dz);
        return (std::isfinite(ipd) && ipd > 0.01f && ipd < 0.20f) ? ipd : 0.063f;
    }

    bool TryBuildSymmetricProjectionFov(float renderFovXDeg, float renderAspect, XrFovf& outFov)
    {
        if (!std::isfinite(renderFovXDeg) || renderFovXDeg <= 1.0f || renderFovXDeg >= 179.0f ||
            !std::isfinite(renderAspect) || renderAspect <= 0.1f || renderAspect >= 10.0f)
            return false;

        const float halfFovX = 0.5f * renderFovXDeg * (kPi / 180.0f);
        const float tanHalfFovX = std::tan(halfFovX);
        const float tanHalfFovY = tanHalfFovX / renderAspect;
        if (!std::isfinite(tanHalfFovX) || tanHalfFovX <= 0.0f ||
            !std::isfinite(tanHalfFovY) || tanHalfFovY <= 0.0f)
            return false;

        const float halfFovY = std::atan(tanHalfFovY);
        outFov.angleLeft = -halfFovX;
        outFov.angleRight = halfFovX;
        outFov.angleUp = halfFovY;
        outFov.angleDown = -halfFovY;
        return true;
    }

    XrPosef BuildProjectionPoseFromGameRenderPose(
        const L4D2VROpenXrPoseDesc& renderPose,
        const std::vector<XrView>& locatedViews,
        uint32_t locatedCount,
        uint32_t eyeIndex,
        float* outYaw = nullptr,
        float* outIpd = nullptr)
    {
        XrPosef pose{};
        pose.orientation = NormalizeOpenXrQuaternion(renderPose.orientation);
        pose.position = XrVector3f{
            renderPose.position[0],
            renderPose.position[1],
            renderPose.position[2]
        };

        if (renderPose.reserved1 & L4D2VR_OPENXR_POSE_FLAG_MONO)
        {
            if (outYaw)
                *outYaw = ExtractOpenXrYaw(pose.orientation);
            if (outIpd)
                *outIpd = 0.0f;
            return pose;
        }

        float ipd = GetLocatedViewIpd(locatedViews, locatedCount);
        if (renderPose.reserved0 != 0)
        {
            float renderIpd = 0.f;
            std::memcpy(&renderIpd, &renderPose.reserved0, sizeof(renderIpd));
            if (std::isfinite(renderIpd) && renderIpd >= 0.04f && renderIpd <= 0.10f)
                ipd = renderIpd;
        }
        XrVector3f right = RotateOpenXrVector(pose.orientation, XrVector3f{ 1.0f, 0.0f, 0.0f });
        const float rightLen = std::sqrt(right.x * right.x + right.y * right.y + right.z * right.z);
        if (rightLen > 0.0001f)
        {
            const float invLen = 1.0f / rightLen;
            right.x *= invLen;
            right.y *= invLen;
            right.z *= invLen;
        }
        else
        {
            right = XrVector3f{ 1.0f, 0.0f, 0.0f };
        }

        const float side = (eyeIndex == L4D2VR_OPENXR_EYE_LEFT) ? -0.5f : 0.5f;
        pose.position.x += right.x * ipd * side;
        pose.position.y += right.y * ipd * side;
        pose.position.z += right.z * ipd * side;

        if (outYaw)
            *outYaw = ExtractOpenXrYaw(pose.orientation);
        if (outIpd)
            *outIpd = ipd;
        return pose;
    }

    XrPosef BuildProjectionPose(
        const std::vector<XrView>& views,
        uint32_t locatedCount,
        uint32_t eyeIndex,
        float* outYaw = nullptr,
        float* outIpd = nullptr)
    {
        if (views.empty() || eyeIndex >= views.size())
            return XrPosef{ XrQuaternionf{ 0.0f, 0.0f, 0.0f, 1.0f }, XrVector3f{ 0.0f, 0.0f, 0.0f } };

        XrPosef pose = views[eyeIndex].pose;
        const float yaw = ExtractOpenXrYaw(views[0].pose.orientation);

        if (locatedCount >= 2 && views.size() >= 2)
        {
            const XrVector3f& left = views[L4D2VR_OPENXR_EYE_LEFT].pose.position;
            const XrVector3f& right = views[L4D2VR_OPENXR_EYE_RIGHT].pose.position;
            const float dx = right.x - left.x;
            const float dy = right.y - left.y;
            const float dz = right.z - left.z;
            const float ipd = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (outIpd)
                *outIpd = ipd;
        }

        if (outYaw)
            *outYaw = yaw;
        return pose;
    }

    bool RuntimeViewConfigIsReady(XrSessionState sessionState)
    {
        return sessionState == XR_SESSION_STATE_READY ||
            sessionState == XR_SESSION_STATE_SYNCHRONIZED ||
            sessionState == XR_SESSION_STATE_VISIBLE ||
            sessionState == XR_SESSION_STATE_FOCUSED;
    }

    void LogRuntimeViewConfig(Logger& log, const char* renderer, const L4D2VROpenXrRuntimeViewConfigDesc& config)
    {
        if (!config.valid)
            return;

        const L4D2VROpenXrRuntimeViewDesc& left = config.views[L4D2VR_OPENXR_EYE_LEFT];
        const L4D2VROpenXrRuntimeViewDesc& right = config.views[L4D2VR_OPENXR_EYE_RIGHT];
        log.Print(
            "%s publishing focused runtime view config L(%ux%u fov=%.4f %.4f %.4f %.4f) R(%ux%u fov=%.4f %.4f %.4f %.4f)",
            renderer,
            left.width,
            left.height,
            left.angleLeft,
            left.angleRight,
            left.angleUp,
            left.angleDown,
            right.width,
            right.height,
            right.angleLeft,
            right.angleRight,
            right.angleUp,
            right.angleDown);
    }

    template <typename T>
    bool TryLoadXrFunction(PFN_xrGetInstanceProcAddr getInstanceProcAddr, XrInstance instance, const char* name, T& out)
    {
        PFN_xrVoidFunction function = nullptr;
        const XrResult result = getInstanceProcAddr(instance, name, &function);
        if (XR_FAILED(result) || !function)
            return false;

        out = reinterpret_cast<T>(function);
        return true;
    }

    bool LoadOpenXrInputFunctions(XrDispatch& xr, XrInstance instance, Logger& log)
    {
        return
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrStringToPath", xr.xrStringToPath, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrPathToString", xr.xrPathToString, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrCreateActionSet", xr.xrCreateActionSet, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrDestroyActionSet", xr.xrDestroyActionSet, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrCreateAction", xr.xrCreateAction, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrDestroyAction", xr.xrDestroyAction, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrSuggestInteractionProfileBindings", xr.xrSuggestInteractionProfileBindings, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrGetCurrentInteractionProfile", xr.xrGetCurrentInteractionProfile, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrAttachSessionActionSets", xr.xrAttachSessionActionSets, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrGetActionStateBoolean", xr.xrGetActionStateBoolean, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrGetActionStateFloat", xr.xrGetActionStateFloat, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrGetActionStateVector2f", xr.xrGetActionStateVector2f, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrGetActionStatePose", xr.xrGetActionStatePose, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrSyncActions", xr.xrSyncActions, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrCreateActionSpace", xr.xrCreateActionSpace, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrLocateSpace", xr.xrLocateSpace, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrApplyHapticFeedback", xr.xrApplyHapticFeedback, log) &&
            LoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrStopHapticFeedback", xr.xrStopHapticFeedback, log);
    }

    void LoadOpenXrOptionalHandTrackingFunctions(XrDispatch& xr, XrInstance instance, Logger& log, bool handTrackingEnabled)
    {
        if (!handTrackingEnabled)
            return;

        const bool loaded =
            TryLoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrCreateHandTrackerEXT", xr.xrCreateHandTrackerEXT) &&
            TryLoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrDestroyHandTrackerEXT", xr.xrDestroyHandTrackerEXT) &&
            TryLoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrLocateHandJointsEXT", xr.xrLocateHandJointsEXT);
        if (!loaded)
        {
            xr.xrCreateHandTrackerEXT = nullptr;
            xr.xrDestroyHandTrackerEXT = nullptr;
            xr.xrLocateHandJointsEXT = nullptr;
            log.Print("XR_EXT_hand_tracking enabled but extension entry points were unavailable");
        }
    }

    void LoadOpenXrOptionalVisibilityMaskFunctions(XrDispatch& xr, XrInstance instance, Logger& log, bool visibilityMaskEnabled)
    {
        if (!visibilityMaskEnabled)
            return;

        if (!TryLoadXrFunction(xr.xrGetInstanceProcAddr, instance, "xrGetVisibilityMaskKHR", xr.xrGetVisibilityMaskKHR))
        {
            xr.xrGetVisibilityMaskKHR = nullptr;
            log.Print("XR_KHR_visibility_mask enabled but xrGetVisibilityMaskKHR was unavailable");
        }
    }

    bool FetchHiddenVisibilityMaskEye(
        XrDispatch& xr,
        XrSession session,
        uint32_t viewIndex,
        L4D2VROpenXrVisibilityMaskEyeDesc& out,
        Logger& log)
    {
        out = {};
        if (!xr.xrGetVisibilityMaskKHR || session == XR_NULL_HANDLE)
            return false;

        XrVisibilityMaskKHR mask{ XR_TYPE_VISIBILITY_MASK_KHR };
        XrResult result = xr.xrGetVisibilityMaskKHR(
            session,
            XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
            viewIndex,
            XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR,
            &mask);
        if (XR_FAILED(result))
        {
            log.Print(
                "xrGetVisibilityMaskKHR(view=%u count) failed: %s (%d)",
                viewIndex,
                XrResultName(result),
                static_cast<int>(result));
            return false;
        }
        if (mask.vertexCountOutput == 0)
            return false;

        std::vector<XrVector2f> vertices(mask.vertexCountOutput);
        std::vector<uint32_t> indices(mask.indexCountOutput);
        mask.vertexCapacityInput = mask.vertexCountOutput;
        mask.indexCapacityInput = mask.indexCountOutput;
        mask.vertices = vertices.data();
        mask.indices = indices.empty() ? nullptr : indices.data();

        result = xr.xrGetVisibilityMaskKHR(
            session,
            XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
            viewIndex,
            XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR,
            &mask);
        if (XR_FAILED(result))
        {
            log.Print(
                "xrGetVisibilityMaskKHR(view=%u data) failed: %s (%d)",
                viewIndex,
                XrResultName(result),
                static_cast<int>(result));
            return false;
        }

        uint32_t outCount = 0;
        const auto appendVert = [&](const XrVector2f& v)
        {
            if (outCount >= L4D2VR_OPENXR_VIS_MASK_MAX_VERTS)
                return false;
            out.xy[outCount * 2] = v.x;
            out.xy[outCount * 2 + 1] = v.y;
            ++outCount;
            return true;
        };

        if (mask.indexCountOutput >= 3 && !indices.empty())
        {
            const uint32_t triCount = mask.indexCountOutput / 3u;
            for (uint32_t t = 0; t < triCount; ++t)
            {
                const uint32_t i0 = indices[t * 3u];
                const uint32_t i1 = indices[t * 3u + 1u];
                const uint32_t i2 = indices[t * 3u + 2u];
                if (i0 >= mask.vertexCountOutput || i1 >= mask.vertexCountOutput || i2 >= mask.vertexCountOutput)
                    continue;
                if (outCount + 3u > L4D2VR_OPENXR_VIS_MASK_MAX_VERTS)
                    break;
                appendVert(vertices[i0]);
                appendVert(vertices[i1]);
                appendVert(vertices[i2]);
            }
        }
        else
        {
            const uint32_t usable = mask.vertexCountOutput - (mask.vertexCountOutput % 3u);
            for (uint32_t i = 0; i < usable; ++i)
            {
                if (!appendVert(vertices[i]))
                    break;
            }
        }

        out.vertexCount = outCount - (outCount % 3u);
        out.valid = out.vertexCount >= 3u ? 1u : 0u;
        log.Print(
            "XR_KHR_visibility_mask view=%u vertsIn=%u idx=%u published=%u",
            viewIndex,
            mask.vertexCountOutput,
            mask.indexCountOutput,
            out.vertexCount);
        return out.valid != 0;
    }

    bool FetchHiddenVisibilityMask(
        XrDispatch& xr,
        XrSession session,
        L4D2VROpenXrVisibilityMaskDesc& out,
        Logger& log)
    {
        out = {};
        out.eyeCount = L4D2VR_OPENXR_EYE_COUNT;
        bool any = false;
        for (uint32_t view = 0; view < L4D2VR_OPENXR_EYE_COUNT; ++view)
            any |= FetchHiddenVisibilityMaskEye(xr, session, view, out.eyes[view], log);
        out.valid = any ? 1u : 0u;
        return any;
    }

    class OpenXrInputBridge
    {
    public:
        bool InitializeInstance(XrDispatch& xr, XrInstance instance, Logger& log);
        bool InitializeSession(XrSession session, XrSpace appSpace, bool handTrackingEnabled, Logger& log);
        // XR_EXT_eye_gaze_interaction (PS VR2 via PSVR2Toolkit). Published in
        // the input state (eyeGaze) for eye-tracked foveated rendering; also
        // logged once a second.
        void SetEyeGazeEnabled(bool enabled) { m_EyeGazeEnabled = enabled; }
        // XrSystemProperties.systemName, published with the input state so the
        // DLL can name buttons (PS VR2 Sense reports the Touch profile).
        void SetSystemName(const char* name) { std::snprintf(m_SystemName, sizeof(m_SystemName), "%s", name ? name : ""); }
        void Shutdown();
        void UpdateFrame(XrTime displayTime, BridgeWriter& bridge, Logger& log);
        uint32_t CurrentControllerFamily() const;
        void AddFeature(uint32_t flag) { m_FeatureFlags |= flag; }

    private:
        struct BooleanActionDef
        {
            L4D2VROpenXrActionId id;
            const char* name;
            const char* localizedName;
        };

        struct FloatDigitalActionDef
        {
            L4D2VROpenXrActionId id;
            const char* name;
            const char* localizedName;
            float threshold;
        };

        struct AnalogActionDef
        {
            L4D2VROpenXrActionId id;
            const char* name;
            const char* localizedName;
        };

        struct Vec3
        {
            float x = 0.0f;
            float y = 0.0f;
            float z = 0.0f;
        };

        static constexpr size_t Index(L4D2VROpenXrActionId id)
        {
            return static_cast<size_t>(id);
        }

        static const std::array<BooleanActionDef, 30>& BooleanDefs();
        static const std::array<BooleanActionDef, 4>& ExtraBooleanDefs();
        static const std::array<FloatDigitalActionDef, 5>& FloatDigitalDefs();
        static const std::array<AnalogActionDef, 2>& AnalogDefs();

        bool Path(const char* text, XrPath& out, Logger& log);
        bool TryPath(const char* text, XrPath& out);
        bool CreateAction(XrActionSet set, XrActionType type, const char* name, const char* localizedName, XrAction& out, Logger& log);
        bool CreateSubactionAction(XrActionSet set, XrActionType type, const char* name, const char* localizedName, XrAction& out, Logger& log);
        bool CreatePoseAction(Logger& log);
        bool CreateHapticAction(Logger& log);
        bool CreateBooleanActions(Logger& log);
        bool CreateFloatDigitalActions(Logger& log);
        bool CreateAnalogActions(Logger& log);
        bool CreateRawActions(Logger& log);
        void AddRawBindings(std::vector<XrActionSuggestedBinding>& bindings, const char* profilePath);
        void ReadRawHands(L4D2VROpenXrInputStateDesc& outState);
        uint32_t RawPresentBits(uint32_t hand) const;
        void AddBinding(std::vector<XrActionSuggestedBinding>& bindings, XrAction action, const char* bindingPath);
        XrResult SuggestProfileOnce(XrPath profile, const std::vector<XrActionSuggestedBinding>& bindings);
        void SuggestProfile(Logger& log, const char* profilePath, const std::vector<XrActionSuggestedBinding>& bindings);
        void AddPoseAndHapticBindings(std::vector<XrActionSuggestedBinding>& bindings);
        void AddStickAndTriggerBindings(std::vector<XrActionSuggestedBinding>& bindings, const char* stickName);
        void AddGripValueBindings(std::vector<XrActionSuggestedBinding>& bindings, const char* gripValueName);
        void AddTouchFaceButtonBindings(std::vector<XrActionSuggestedBinding>& bindings);
        void AddIndexFaceButtonBindings(std::vector<XrActionSuggestedBinding>& bindings);
        void AddFrameFaceButtonBindings(std::vector<XrActionSuggestedBinding>& bindings);
        void AddMenuButtonBindings(std::vector<XrActionSuggestedBinding>& bindings);
        void SuggestBindings(Logger& log);
        std::string PathToString(XrPath path) const;
        void LogCurrentInteractionProfiles(Logger& log);
        void ReadBooleanActions(L4D2VROpenXrInputStateDesc& outState);
        void ReadFloatDigitalActions(L4D2VROpenXrInputStateDesc& outState);
        void ReadAnalogActions(L4D2VROpenXrInputStateDesc& outState);
        void SetDerivedDigital(L4D2VROpenXrInputStateDesc& outState, L4D2VROpenXrActionId id, bool down);
        void PublishDerivedDpadActions(L4D2VROpenXrInputStateDesc& outState);
        void SynthesizeControllerFingerCurls(L4D2VROpenXrInputStateDesc& outState);
        void LocateControllerPoses(XrTime displayTime, L4D2VROpenXrInputStateDesc& outState, Logger& log);
        static Vec3 JointPos(const XrHandJointLocationEXT& joint);
        static Vec3 Sub(Vec3 a, Vec3 b);
        static float Dot(Vec3 a, Vec3 b);
        static float Length(Vec3 value);
        static float Angle(Vec3 a, Vec3 b);
        static bool JointPositionValid(const XrHandJointLocationEXT& joint);
        static float ComputeCurl(
            const std::array<XrHandJointLocationEXT, XR_HAND_JOINT_COUNT_EXT>& joints,
            XrHandJointEXT j0,
            XrHandJointEXT j1,
            XrHandJointEXT j2,
            XrHandJointEXT j3,
            XrHandJointEXT j4);
        void LocateHandTracking(XrTime displayTime, L4D2VROpenXrInputStateDesc& outState);
        void PumpHaptics(BridgeWriter& bridge, Logger& log);
        void DestroyAction(XrAction& action);

        XrDispatch* m_Xr = nullptr;
        XrInstance m_Instance = XR_NULL_HANDLE;
        XrSession m_Session = XR_NULL_HANDLE;
        XrSpace m_AppSpace = XR_NULL_HANDLE;
        XrActionSet m_MainActionSet = XR_NULL_HANDLE;
        XrActionSet m_BaseActionSet = XR_NULL_HANDLE;
        XrAction m_HandPoseAction = XR_NULL_HANDLE;
        XrAction m_AimPoseAction = XR_NULL_HANDLE;
        XrAction m_HapticAction = XR_NULL_HANDLE;
        // Physical inputs per hand (subaction paths left/right), read for the
        // DLL's button mapping. Optional: a failure leaves rawHands invalid
        // and the DLL keeps the legacy action layout.
        XrAction m_RawTrigger = XR_NULL_HANDLE;
        XrAction m_RawGrip = XR_NULL_HANDLE;
        XrAction m_RawStick = XR_NULL_HANDLE;
        XrAction m_RawFace1 = XR_NULL_HANDLE;
        XrAction m_RawFace2 = XR_NULL_HANDLE;
        XrAction m_RawStickClick = XR_NULL_HANDLE;
        XrAction m_RawMenu = XR_NULL_HANDLE;
        XrAction m_RawFace3 = XR_NULL_HANDLE;   // Steam Frame only (see L4D2VR_RAW_BUTTON_FACE3)
        XrAction m_RawFace4 = XR_NULL_HANDLE;
        XrAction m_RawBumper = XR_NULL_HANDLE;
        bool m_RawReady = false;
        char m_SystemName[64] = {};
        bool m_EyeGazeEnabled = false;
        XrAction m_EyeGazeAction = XR_NULL_HANDLE;
        XrSpace m_EyeGazeSpace = XR_NULL_HANDLE;
        XrSpace m_ViewSpace = XR_NULL_HANDLE;
        void ReadEyeGaze(XrTime displayTime, bool focused, L4D2VROpenXrEyeGazeDesc& gaze, Logger& log);
        std::array<XrPath, L4D2VR_OPENXR_HAND_COUNT> m_HandPaths{};
        std::array<XrSpace, L4D2VR_OPENXR_HAND_COUNT> m_HandSpaces{};
        std::array<XrSpace, L4D2VR_OPENXR_HAND_COUNT> m_AimSpaces{};
        std::array<XrHandTrackerEXT, L4D2VR_OPENXR_HAND_COUNT> m_HandTrackers{};
        std::array<XrAction, L4D2VR_OPENXR_ACTION_COUNT> m_BooleanActions{};
        std::array<XrAction, L4D2VR_OPENXR_ACTION_COUNT> m_FloatDigitalActions{};
        std::array<XrAction, L4D2VR_OPENXR_ACTION_COUNT> m_AnalogActions{};
        std::array<bool, L4D2VR_OPENXR_ACTION_COUNT> m_FloatDigitalDown{};
        std::array<bool, L4D2VR_OPENXR_ACTION_COUNT> m_FloatDigitalInitialized{};
        std::array<bool, L4D2VR_OPENXR_ACTION_COUNT> m_FloatDigitalActive{};
        std::array<float, L4D2VR_OPENXR_ACTION_COUNT> m_FloatDigitalValues{};
        std::array<bool, L4D2VR_OPENXR_ACTION_COUNT> m_DerivedDigitalDown{};
        std::array<bool, L4D2VR_OPENXR_ACTION_COUNT> m_DerivedDigitalInitialized{};
        std::array<XrPath, L4D2VR_OPENXR_HAND_COUNT> m_LastInteractionProfiles{};
        std::array<bool, L4D2VR_OPENXR_HAND_COUNT> m_PoseInactiveLogged{};
        std::array<bool, L4D2VR_OPENXR_HAND_COUNT> m_AimPoseInactiveLogged{};
        std::array<uint32_t, L4D2VR_OPENXR_HAND_COUNT> m_LastHapticSequences{};
        uint32_t m_FeatureFlags = 0;
        bool m_SessionInitialized = false;
        bool m_SyncFailureLogged = false;
        bool m_HapticFailureLogged = false;
    };

#if 0
    class OpenXrSubmitProbe
    {
    public:
        explicit OpenXrSubmitProbe(Logger& log)
            : m_Log(log)
        {
        }

        int Run(const Options& options)
        {
            m_Bridge.Open(options.mappingName, m_Log);
            m_ParentProcess = OpenParentProcess(options.parentPid);

            if (!LoadLoader())
                return Fail(10, "OpenXR loader load failed");
            if (!LoadGlobalFunctions())
                return Fail(11, "OpenXR global function load failed");
            if (!CreateInstance())
                return Fail(12, "OpenXR instance creation failed");
            if (!LoadInstanceFunctions())
                return Fail(13, "OpenXR instance function load failed");
            if (!CreateSystemAndDevice())
                return Fail(14, "OpenXR D3D11 device creation failed");
            if (!CreateSessionObjects())
                return Fail(15, "OpenXR session creation failed");
            if (!CreateSwapchains())
                return Fail(16, "OpenXR swapchain creation failed");

            const int exitCode = FrameLoop(options);
            if (exitCode != 0)
                m_Bridge.Update(L4D2VROpenXrBridgeStatus::Failed, exitCode, 0, "OpenXR frame loop failed");
            return exitCode;
        }

        ~OpenXrSubmitProbe()
        {
            Shutdown();
        }

    private:
        int Fail(int code, const char* detail)
        {
            m_Bridge.Update(L4D2VROpenXrBridgeStatus::Failed, code, 0, detail);
            return code;
        }

        bool LoadLoader()
        {
            const std::wstring loaderPath = ExeDirectory() + L"\\openxr_loader.dll";
            m_Loader = LoadLibraryW(loaderPath.c_str());
            if (!m_Loader)
            {
                m_Log.Print("LoadLibrary failed for %s (GetLastError=%lu)", Narrow(loaderPath).c_str(), GetLastError());
                return false;
            }

            m_Xr.xrGetInstanceProcAddr = reinterpret_cast<PFN_xrGetInstanceProcAddr>(
                GetProcAddress(m_Loader, "xrGetInstanceProcAddr"));
            if (!m_Xr.xrGetInstanceProcAddr)
            {
                m_Log.Print("openxr_loader.dll does not export xrGetInstanceProcAddr");
                return false;
            }

            m_Log.Print("Loaded OpenXR loader: %s", Narrow(loaderPath).c_str());
            m_Bridge.Update(L4D2VROpenXrBridgeStatus::LoaderLoaded, 0, 0, "OpenXR loader loaded");
            return true;
        }

        bool LoadGlobalFunctions()
        {
            return LoadXrFunction(
                m_Xr.xrGetInstanceProcAddr,
                XR_NULL_HANDLE,
                "xrEnumerateInstanceExtensionProperties",
                m_Xr.xrEnumerateInstanceExtensionProperties,
                m_Log) &&
                LoadXrFunction(
                    m_Xr.xrGetInstanceProcAddr,
                    XR_NULL_HANDLE,
                    "xrCreateInstance",
                    m_Xr.xrCreateInstance,
                    m_Log);
        }

        bool CreateInstance()
        {
            uint32_t extensionCount = 0;
            XrResult result = m_Xr.xrEnumerateInstanceExtensionProperties(nullptr, 0, &extensionCount, nullptr);
            if (!Succeeded(m_Log, "xrEnumerateInstanceExtensionProperties(count)", result))
                return false;

            std::vector<XrExtensionProperties> extensions(extensionCount);
            for (XrExtensionProperties& extension : extensions)
                extension.type = XR_TYPE_EXTENSION_PROPERTIES;

            result = m_Xr.xrEnumerateInstanceExtensionProperties(nullptr, extensionCount, &extensionCount, extensions.data());
            if (!Succeeded(m_Log, "xrEnumerateInstanceExtensionProperties(data)", result))
                return false;

            bool hasD3D11 = false;
            for (const XrExtensionProperties& extension : extensions)
            {
                if (std::strcmp(extension.extensionName, XR_KHR_D3D11_ENABLE_EXTENSION_NAME) == 0)
                    hasD3D11 = true;
            }

            if (!hasD3D11)
            {
                m_Log.Print("%s is not supported by the active runtime", XR_KHR_D3D11_ENABLE_EXTENSION_NAME);
                return false;
            }

            const char* enabledExtensions[] = { XR_KHR_D3D11_ENABLE_EXTENSION_NAME };

            XrInstanceCreateInfo createInfo{ XR_TYPE_INSTANCE_CREATE_INFO };
            std::snprintf(createInfo.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "Black Mesa VR");
            createInfo.applicationInfo.applicationVersion = 1;
            std::snprintf(createInfo.applicationInfo.engineName, XR_MAX_ENGINE_NAME_SIZE, "Black Mesa");
            createInfo.applicationInfo.engineVersion = 1;
            createInfo.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
            createInfo.enabledExtensionCount = ARRAYSIZE(enabledExtensions);
            createInfo.enabledExtensionNames = enabledExtensions;

            result = m_Xr.xrCreateInstance(&createInfo, &m_Instance);
            if (!Succeeded(m_Log, "xrCreateInstance", result) || m_Instance == XR_NULL_HANDLE)
                return false;

            m_Log.Print("Created OpenXR instance with %s", XR_KHR_D3D11_ENABLE_EXTENSION_NAME);
            m_Bridge.Update(L4D2VROpenXrBridgeStatus::InstanceCreated, 0, 0, "OpenXR instance created");
            return true;
        }

        bool LoadInstanceFunctions()
        {
            return
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrDestroyInstance", m_Xr.xrDestroyInstance, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrGetInstanceProperties", m_Xr.xrGetInstanceProperties, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrGetSystem", m_Xr.xrGetSystem, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEnumerateViewConfigurationViews", m_Xr.xrEnumerateViewConfigurationViews, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEnumerateEnvironmentBlendModes", m_Xr.xrEnumerateEnvironmentBlendModes, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrCreateSession", m_Xr.xrCreateSession, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrDestroySession", m_Xr.xrDestroySession, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrCreateReferenceSpace", m_Xr.xrCreateReferenceSpace, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrDestroySpace", m_Xr.xrDestroySpace, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEnumerateSwapchainFormats", m_Xr.xrEnumerateSwapchainFormats, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrCreateSwapchain", m_Xr.xrCreateSwapchain, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrDestroySwapchain", m_Xr.xrDestroySwapchain, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEnumerateSwapchainImages", m_Xr.xrEnumerateSwapchainImages, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrAcquireSwapchainImage", m_Xr.xrAcquireSwapchainImage, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrWaitSwapchainImage", m_Xr.xrWaitSwapchainImage, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrReleaseSwapchainImage", m_Xr.xrReleaseSwapchainImage, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrPollEvent", m_Xr.xrPollEvent, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrBeginSession", m_Xr.xrBeginSession, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEndSession", m_Xr.xrEndSession, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrWaitFrame", m_Xr.xrWaitFrame, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrBeginFrame", m_Xr.xrBeginFrame, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEndFrame", m_Xr.xrEndFrame, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrLocateViews", m_Xr.xrLocateViews, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrGetD3D11GraphicsRequirementsKHR", m_Xr.xrGetD3D11GraphicsRequirementsKHR, m_Log);
        }

        bool CreateSystemAndDevice()
        {
            XrInstanceProperties instanceProperties{ XR_TYPE_INSTANCE_PROPERTIES };
            XrResult result = m_Xr.xrGetInstanceProperties(m_Instance, &instanceProperties);
            if (XR_SUCCEEDED(result))
            {
                m_Log.Print(
                    "Runtime: %s %llu.%llu.%llu",
                    instanceProperties.runtimeName,
                    static_cast<unsigned long long>(XR_VERSION_MAJOR(instanceProperties.runtimeVersion)),
                    static_cast<unsigned long long>(XR_VERSION_MINOR(instanceProperties.runtimeVersion)),
                    static_cast<unsigned long long>(XR_VERSION_PATCH(instanceProperties.runtimeVersion)));
            }

            XrSystemGetInfo systemInfo{ XR_TYPE_SYSTEM_GET_INFO };
            systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
            result = m_Xr.xrGetSystem(m_Instance, &systemInfo, &m_SystemId);
            if (!Succeeded(m_Log, "xrGetSystem(HMD)", result) || m_SystemId == XR_NULL_SYSTEM_ID)
                return false;

            XrGraphicsRequirementsD3D11KHR requirements{ XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR };
            result = m_Xr.xrGetD3D11GraphicsRequirementsKHR(m_Instance, m_SystemId, &requirements);
            if (!Succeeded(m_Log, "xrGetD3D11GraphicsRequirementsKHR", result))
                return false;

            m_Log.Print(
                "D3D11 requirements: adapterLuid=%ld:%lu minFeatureLevel=0x%X",
                requirements.adapterLuid.HighPart,
                requirements.adapterLuid.LowPart,
                static_cast<unsigned int>(requirements.minFeatureLevel));

            ComPtr<IDXGIFactory1> factory;
            HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(factory.GetAddressOf()));
            if (FAILED(hr))
            {
                m_Log.Print("CreateDXGIFactory1 failed: 0x%08X", static_cast<unsigned int>(hr));
                return false;
            }

            ComPtr<IDXGIAdapter1> selectedAdapter;
            for (UINT index = 0;; ++index)
            {
                ComPtr<IDXGIAdapter1> adapter;
                if (factory->EnumAdapters1(index, adapter.GetAddressOf()) == DXGI_ERROR_NOT_FOUND)
                    break;

                DXGI_ADAPTER_DESC1 desc{};
                if (SUCCEEDED(adapter->GetDesc1(&desc)) && SameLuid(desc.AdapterLuid, requirements.adapterLuid))
                {
                    selectedAdapter = adapter;
                    m_Log.Print("Selected adapter: %ls", desc.Description);
                    break;
                }
            }

            if (!selectedAdapter)
            {
                m_Log.Print("No DXGI adapter matched the OpenXR LUID");
                return false;
            }

            const D3D_FEATURE_LEVEL levels[] = {
                D3D_FEATURE_LEVEL_11_1,
                D3D_FEATURE_LEVEL_11_0,
                D3D_FEATURE_LEVEL_10_1,
                D3D_FEATURE_LEVEL_10_0
            };
            D3D_FEATURE_LEVEL createdLevel = D3D_FEATURE_LEVEL_9_1;

            hr = D3D11CreateDevice(
                selectedAdapter.Get(),
                D3D_DRIVER_TYPE_UNKNOWN,
                nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                levels,
                ARRAYSIZE(levels),
                D3D11_SDK_VERSION,
                m_Device.GetAddressOf(),
                &createdLevel,
                m_Context.GetAddressOf());
            if (FAILED(hr))
            {
                m_Log.Print("D3D11CreateDevice failed: 0x%08X", static_cast<unsigned int>(hr));
                return false;
            }

            if (createdLevel < requirements.minFeatureLevel)
            {
                m_Log.Print(
                    "Created D3D11 feature level 0x%X is below OpenXR minimum 0x%X",
                    static_cast<unsigned int>(createdLevel),
                    static_cast<unsigned int>(requirements.minFeatureLevel));
                return false;
            }

            m_Log.Print("Created D3D11 device featureLevel=0x%X", static_cast<unsigned int>(createdLevel));
            return true;
        }

        bool CreateSessionObjects()
        {
            uint32_t viewCount = 0;
            XrResult result = m_Xr.xrEnumerateViewConfigurationViews(
                m_Instance,
                m_SystemId,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                0,
                &viewCount,
                nullptr);
            if (!Succeeded(m_Log, "xrEnumerateViewConfigurationViews(count)", result) || viewCount < 2)
                return false;

            m_ViewConfigs.assign(viewCount, XrViewConfigurationView{ XR_TYPE_VIEW_CONFIGURATION_VIEW });
            result = m_Xr.xrEnumerateViewConfigurationViews(
                m_Instance,
                m_SystemId,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                viewCount,
                &viewCount,
                m_ViewConfigs.data());
            if (!Succeeded(m_Log, "xrEnumerateViewConfigurationViews(data)", result) || viewCount < 2)
                return false;
            m_ViewConfigs.resize(viewCount);

            m_Log.Print(
                "Stereo views=%u recommendedEye=%ux%u samples=%u",
                viewCount,
                m_ViewConfigs[0].recommendedImageRectWidth,
                m_ViewConfigs[0].recommendedImageRectHeight,
                m_ViewConfigs[0].recommendedSwapchainSampleCount);
            {
                const L4D2VROpenXrRuntimeViewConfigDesc recommended =
                    BuildRecommendedRuntimeViewConfig(m_ViewConfigs);
                if (recommended.valid)
                {
                    m_Bridge.PublishRuntimeViewConfig(recommended);
                    m_Log.Print(
                        "Published recommended runtime view size %ux%u (FOV not located yet)",
                        recommended.views[0].width,
                        recommended.views[0].height);
                }
            }

            uint32_t blendCount = 0;
            result = m_Xr.xrEnumerateEnvironmentBlendModes(
                m_Instance,
                m_SystemId,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                0,
                &blendCount,
                nullptr);
            if (!Succeeded(m_Log, "xrEnumerateEnvironmentBlendModes(count)", result) || blendCount == 0)
                return false;

            std::vector<XrEnvironmentBlendMode> blendModes(blendCount);
            result = m_Xr.xrEnumerateEnvironmentBlendModes(
                m_Instance,
                m_SystemId,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                blendCount,
                &blendCount,
                blendModes.data());
            if (!Succeeded(m_Log, "xrEnumerateEnvironmentBlendModes(data)", result) || blendCount == 0)
                return false;

            m_BlendMode = blendModes[0];
            for (XrEnvironmentBlendMode mode : blendModes)
            {
                if (mode == XR_ENVIRONMENT_BLEND_MODE_OPAQUE)
                    m_BlendMode = mode;
            }

            XrGraphicsBindingD3D11KHR graphicsBinding{ XR_TYPE_GRAPHICS_BINDING_D3D11_KHR };
            graphicsBinding.device = m_Device.Get();

            XrSessionCreateInfo sessionInfo{ XR_TYPE_SESSION_CREATE_INFO };
            sessionInfo.next = &graphicsBinding;
            sessionInfo.systemId = m_SystemId;

            result = m_Xr.xrCreateSession(m_Instance, &sessionInfo, &m_Session);
            if (!Succeeded(m_Log, "xrCreateSession", result) || m_Session == XR_NULL_HANDLE)
                return false;

            XrReferenceSpaceCreateInfo spaceInfo{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
            spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
            spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;

            result = m_Xr.xrCreateReferenceSpace(m_Session, &spaceInfo, &m_AppSpace);
            if (!Succeeded(m_Log, "xrCreateReferenceSpace(LOCAL)", result) || m_AppSpace == XR_NULL_HANDLE)
                return false;

            m_Log.Print("Created OpenXR session and LOCAL reference space");
            m_Bridge.Update(L4D2VROpenXrBridgeStatus::SessionCreated, 0, 0, "OpenXR session created");
            return true;
        }

        bool CreateSwapchains()
        {
            uint32_t formatCount = 0;
            XrResult result = m_Xr.xrEnumerateSwapchainFormats(m_Session, 0, &formatCount, nullptr);
            if (!Succeeded(m_Log, "xrEnumerateSwapchainFormats(count)", result) || formatCount == 0)
                return false;

            std::vector<int64_t> formats(formatCount);
            result = m_Xr.xrEnumerateSwapchainFormats(m_Session, formatCount, &formatCount, formats.data());
            if (!Succeeded(m_Log, "xrEnumerateSwapchainFormats(data)", result) || formatCount == 0)
                return false;

            const std::array<int64_t, 4> preferredFormats = {
                DXGI_FORMAT_R8G8B8A8_UNORM,
                DXGI_FORMAT_B8G8R8A8_UNORM,
                DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
            };

            int64_t selectedFormat = formats[0];
            for (int64_t preferred : preferredFormats)
            {
                if (std::find(formats.begin(), formats.end(), preferred) != formats.end())
                {
                    selectedFormat = preferred;
                    break;
                }
            }

            m_Log.Print("Selected swapchain DXGI_FORMAT=%lld", static_cast<long long>(selectedFormat));

            m_Eyes.resize(2);
            for (size_t eye = 0; eye < m_Eyes.size(); ++eye)
            {
                EyeSwapchain& swapchain = m_Eyes[eye];
                const XrViewConfigurationView& view = m_ViewConfigs[eye];
                ChooseOpenXrSwapchainExtent(view, swapchain.width, swapchain.height);
                swapchain.format = selectedFormat;

                XrSwapchainCreateInfo createInfo{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
                createInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
                createInfo.format = selectedFormat;
                createInfo.sampleCount = std::max(1u, view.recommendedSwapchainSampleCount);
                createInfo.width = swapchain.width;
                createInfo.height = swapchain.height;
                createInfo.faceCount = 1;
                createInfo.arraySize = 1;
                createInfo.mipCount = 1;

                result = m_Xr.xrCreateSwapchain(m_Session, &createInfo, &swapchain.handle);
                if (!Succeeded(m_Log, "xrCreateSwapchain", result) || swapchain.handle == XR_NULL_HANDLE)
                    return false;

                uint32_t imageCount = 0;
                result = m_Xr.xrEnumerateSwapchainImages(swapchain.handle, 0, &imageCount, nullptr);
                if (!Succeeded(m_Log, "xrEnumerateSwapchainImages(count)", result) || imageCount == 0)
                    return false;

                swapchain.images.assign(imageCount, XrSwapchainImageD3D11KHR{ XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR });
                result = m_Xr.xrEnumerateSwapchainImages(
                    swapchain.handle,
                    imageCount,
                    &imageCount,
                    reinterpret_cast<XrSwapchainImageBaseHeader*>(swapchain.images.data()));
                if (!Succeeded(m_Log, "xrEnumerateSwapchainImages(data)", result) || imageCount == 0)
                    return false;

                swapchain.images.resize(imageCount);
                swapchain.renderTargetViews.resize(imageCount);

                for (uint32_t image = 0; image < imageCount; ++image)
                {
                    D3D11_TEXTURE2D_DESC textureDesc{};
                    swapchain.images[image].texture->GetDesc(&textureDesc);

                    D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
                    rtvDesc.Format = static_cast<DXGI_FORMAT>(selectedFormat);
                    rtvDesc.ViewDimension = textureDesc.SampleDesc.Count > 1
                        ? D3D11_RTV_DIMENSION_TEXTURE2DMS
                        : D3D11_RTV_DIMENSION_TEXTURE2D;

                    HRESULT hr = m_Device->CreateRenderTargetView(
                        swapchain.images[image].texture,
                        &rtvDesc,
                        swapchain.renderTargetViews[image].GetAddressOf());
                    if (FAILED(hr))
                    {
                        m_Log.Print(
                            "CreateRenderTargetView eye=%zu image=%u failed: 0x%08X textureFormat=%u selectedFormat=%lld bind=0x%X samples=%u array=%u",
                            eye,
                            image,
                            static_cast<unsigned int>(hr),
                            static_cast<unsigned int>(textureDesc.Format),
                            static_cast<long long>(selectedFormat),
                            static_cast<unsigned int>(textureDesc.BindFlags),
                            static_cast<unsigned int>(textureDesc.SampleDesc.Count),
                            static_cast<unsigned int>(textureDesc.ArraySize));
                        return false;
                    }
                }

                m_Log.Print(
                    "Created eye %zu swapchain %ux%u images=%u",
                    eye,
                    swapchain.width,
                    swapchain.height,
                    imageCount);
            }

            return true;
        }

        bool PollEvents(bool& shouldExit)
        {
            XrEventDataBuffer event{ XR_TYPE_EVENT_DATA_BUFFER };
            while (true)
            {
                event = XrEventDataBuffer{ XR_TYPE_EVENT_DATA_BUFFER };
                const XrResult result = m_Xr.xrPollEvent(m_Instance, &event);
                if (result == XR_EVENT_UNAVAILABLE)
                    return true;
                if (!Succeeded(m_Log, "xrPollEvent", result))
                    return false;

                switch (event.type)
                {
                case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
                    m_Log.Print("OpenXR instance loss pending");
                    shouldExit = true;
                    return true;

                case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED:
                {
                    const auto& changed = *reinterpret_cast<const XrEventDataSessionStateChanged*>(&event);
                    m_SessionState = changed.state;
                    m_Log.Print("Session state changed: %d", static_cast<int>(m_SessionState));

                    if (m_SessionState == XR_SESSION_STATE_READY && !m_SessionRunning)
                    {
                        XrSessionBeginInfo beginInfo{ XR_TYPE_SESSION_BEGIN_INFO };
                        beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                        if (!Succeeded(m_Log, "xrBeginSession", m_Xr.xrBeginSession(m_Session, &beginInfo)))
                            return false;
                        m_SessionRunning = true;
                        m_Log.Print("OpenXR session running");
                        m_Bridge.Update(L4D2VROpenXrBridgeStatus::SessionRunning, 0, 0, "OpenXR session running");
                    }
                    else if (m_SessionState == XR_SESSION_STATE_STOPPING && m_SessionRunning)
                    {
                        if (!Succeeded(m_Log, "xrEndSession", m_Xr.xrEndSession(m_Session)))
                            return false;
                        m_SessionRunning = false;
                        m_Log.Print("OpenXR session stopped");
                    }
                    else if (m_SessionState == XR_SESSION_STATE_EXITING ||
                        m_SessionState == XR_SESSION_STATE_LOSS_PENDING)
                    {
                        shouldExit = true;
                    }
                    break;
                }

                default:
                    break;
                }
            }
        }

        bool ParentStillAlive() const
        {
            return ParentProcessStillAlive(m_ParentProcess);
        }

        void DestroyImportedGameEye(VulkanGameEyeTexture& eye)
        {
            if (eye.view != VK_NULL_HANDLE && m_Vk.vkDestroyImageView)
                m_Vk.vkDestroyImageView(m_VkDevice, eye.view, nullptr);
            if (eye.image != VK_NULL_HANDLE && m_Vk.vkDestroyImage)
                m_Vk.vkDestroyImage(m_VkDevice, eye.image, nullptr);
            if (eye.memory != VK_NULL_HANDLE && m_Vk.vkFreeMemory)
                m_Vk.vkFreeMemory(m_VkDevice, eye.memory, nullptr);
            eye = VulkanGameEyeTexture{};
        }

        bool FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags preferred, uint32_t& outIndex) const
        {
            for (uint32_t i = 0; i < m_MemoryProperties.memoryTypeCount; ++i)
            {
                if ((typeBits & (1u << i)) &&
                    (m_MemoryProperties.memoryTypes[i].propertyFlags & preferred) == preferred)
                {
                    outIndex = i;
                    return true;
                }
            }

            for (uint32_t i = 0; i < m_MemoryProperties.memoryTypeCount; ++i)
            {
                if (typeBits & (1u << i))
                {
                    outIndex = i;
                    return true;
                }
            }

            return false;
        }

        uint32_t BuildMutableViewFormats(VkFormat format, std::array<VkFormat, 2>& formats) const
        {
            switch (format)
            {
            case VK_FORMAT_B8G8R8A8_UNORM:
                formats[0] = VK_FORMAT_B8G8R8A8_UNORM;
                formats[1] = VK_FORMAT_B8G8R8A8_SRGB;
                return 2;
            case VK_FORMAT_R8G8B8A8_UNORM:
                formats[0] = VK_FORMAT_R8G8B8A8_UNORM;
                formats[1] = VK_FORMAT_R8G8B8A8_SRGB;
                return 2;
            default:
                formats[0] = format;
                return 1;
            }
        }

        VkSampleCountFlagBits SampleCountFromDesc(uint32_t sampleCount) const
        {
            switch (sampleCount)
            {
            case 1: return VK_SAMPLE_COUNT_1_BIT;
            case 2: return VK_SAMPLE_COUNT_2_BIT;
            case 4: return VK_SAMPLE_COUNT_4_BIT;
            case 8: return VK_SAMPLE_COUNT_8_BIT;
            case 16: return VK_SAMPLE_COUNT_16_BIT;
            default: return VK_SAMPLE_COUNT_1_BIT;
            }
        }

        bool ImportGameEyeTexture(uint32_t eyeIndex, const L4D2VROpenXrSharedTextureDesc& desc, uint32_t generation)
        {
            VulkanGameEyeTexture& eye = m_GameEyes[eyeIndex];
            if (eye.generation == generation &&
                eye.kmtHandle == desc.kmtHandle &&
                eye.image != VK_NULL_HANDLE)
            {
                return true;
            }

            DestroyImportedGameEye(eye);

            if (!desc.valid || desc.kmtHandle == 0 || desc.width == 0 || desc.height == 0)
            {
                m_Log.Print("Shared texture eye=%u is invalid for Vulkan import", eyeIndex);
                return false;
            }

            const VkExternalMemoryHandleTypeFlagBits handleType = desc.handleType != 0
                ? static_cast<VkExternalMemoryHandleTypeFlagBits>(desc.handleType)
                : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
            const VkFormat format = static_cast<VkFormat>(desc.format);
            const HANDLE handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(desc.kmtHandle));

            std::array<VkFormat, 2> viewFormats = {};
            const uint32_t viewFormatCount = BuildMutableViewFormats(format, viewFormats);

            VkImageFormatListCreateInfo formatList{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
            formatList.viewFormatCount = viewFormatCount;
            formatList.pViewFormats = viewFormats.data();

            VkExternalMemoryImageCreateInfo externalInfo{ VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
            externalInfo.pNext = viewFormatCount > 1 ? &formatList : nullptr;
            externalInfo.handleTypes = handleType;

            VkImageCreateInfo imageInfo{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            imageInfo.pNext = &externalInfo;
            imageInfo.flags = viewFormatCount > 1 ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = format;
            imageInfo.extent = { desc.width, desc.height, 1 };
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = SampleCountFromDesc(desc.sampleCount);
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

            VkImage importedImage = VK_NULL_HANDLE;
            VkResult result = m_Vk.vkCreateImage(m_VkDevice, &imageInfo, nullptr, &importedImage);
            if (result != VK_SUCCESS && imageInfo.flags != 0)
            {
                imageInfo.flags = 0;
                externalInfo.pNext = nullptr;
                result = m_Vk.vkCreateImage(m_VkDevice, &imageInfo, nullptr, &importedImage);
            }

            if (result != VK_SUCCESS || importedImage == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateImage import eye=%u handle=0x%llX format=%u size=%ux%u failed: %s (%d)",
                    eyeIndex, static_cast<unsigned long long>(desc.kmtHandle), desc.format, desc.width, desc.height,
                    VkResultName(result), static_cast<int>(result));
                return false;
            }

            VkMemoryRequirements memoryRequirements{};
            m_Vk.vkGetImageMemoryRequirements(m_VkDevice, importedImage, &memoryRequirements);

            VkMemoryWin32HandlePropertiesKHR handleProperties{ VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR };
            result = m_Vk.vkGetMemoryWin32HandlePropertiesKHR(m_VkDevice, handleType, handle, &handleProperties);
            if (result != VK_SUCCESS)
            {
                m_Log.Print("vkGetMemoryWin32HandlePropertiesKHR eye=%u handle=0x%llX type=0x%X failed: %s (%d)",
                    eyeIndex, static_cast<unsigned long long>(desc.kmtHandle), desc.handleType,
                    VkResultName(result), static_cast<int>(result));
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            uint32_t memoryTypeIndex = 0;
            const uint32_t typeBits = memoryRequirements.memoryTypeBits & handleProperties.memoryTypeBits;
            if (!FindMemoryType(typeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memoryTypeIndex))
            {
                m_Log.Print("No compatible memory type for imported eye=%u memBits=0x%X handleBits=0x%X",
                    eyeIndex, memoryRequirements.memoryTypeBits, handleProperties.memoryTypeBits);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            VkImportMemoryWin32HandleInfoKHR importInfo{ VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR };
            importInfo.handleType = handleType;
            importInfo.handle = handle;

            VkMemoryDedicatedAllocateInfo dedicatedInfo{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
            dedicatedInfo.pNext = &importInfo;
            dedicatedInfo.image = importedImage;

            VkMemoryAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            allocInfo.pNext = &dedicatedInfo;
            allocInfo.allocationSize = memoryRequirements.size;
            allocInfo.memoryTypeIndex = memoryTypeIndex;

            VkDeviceMemory importedMemory = VK_NULL_HANDLE;
            result = m_Vk.vkAllocateMemory(m_VkDevice, &allocInfo, nullptr, &importedMemory);
            if (result != VK_SUCCESS || importedMemory == VK_NULL_HANDLE)
            {
                m_Log.Print("vkAllocateMemory import eye=%u handle=0x%llX size=%llu type=%u failed: %s (%d)",
                    eyeIndex, static_cast<unsigned long long>(desc.kmtHandle),
                    static_cast<unsigned long long>(memoryRequirements.size), memoryTypeIndex,
                    VkResultName(result), static_cast<int>(result));
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            result = m_Vk.vkBindImageMemory(m_VkDevice, importedImage, importedMemory, 0);
            if (result != VK_SUCCESS)
            {
                m_Log.Print("vkBindImageMemory import eye=%u handle=0x%llX failed: %s (%d)",
                    eyeIndex, static_cast<unsigned long long>(desc.kmtHandle), VkResultName(result), static_cast<int>(result));
                m_Vk.vkFreeMemory(m_VkDevice, importedMemory, nullptr);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            eye.generation = generation;
            eye.kmtHandle = desc.kmtHandle;
            eye.width = desc.width;
            eye.height = desc.height;
            eye.format = format;
            eye.image = importedImage;
            eye.memory = importedMemory;
            eye.layout = VK_IMAGE_LAYOUT_GENERAL;
            eye.uMin = std::clamp(desc.uMin, 0.0f, 1.0f);
            eye.vMin = std::clamp(desc.vMin, 0.0f, 1.0f);
            eye.uMax = std::clamp(desc.uMax, 0.0f, 1.0f);
            eye.vMax = std::clamp(desc.vMax, 0.0f, 1.0f);
            eye.renderFovXDeg = (std::isfinite(desc.renderFovXDeg) && desc.renderFovXDeg > 1.0f && desc.renderFovXDeg < 179.0f)
                ? desc.renderFovXDeg
                : 90.0f;
            eye.renderAspect = (std::isfinite(desc.renderAspect) && desc.renderAspect > 0.1f && desc.renderAspect < 10.0f)
                ? desc.renderAspect
                : ((desc.height > 0) ? (static_cast<float>(desc.width) / static_cast<float>(desc.height)) : 1.0f);
            ApplyExplicitFov(eye, desc);
            if (eye.uMax <= eye.uMin)
            {
                eye.uMin = 0.0f;
                eye.uMax = 1.0f;
            }
            if (eye.vMax <= eye.vMin)
            {
                eye.vMin = 0.0f;
                eye.vMax = 1.0f;
            }

            m_Log.Print("Imported Vulkan shared eye texture eye=%u gen=%u handle=0x%llX image=0x%llX size=%ux%u format=%u bounds=(%.3f %.3f %.3f %.3f) projection=(fovX=%.2f aspect=%.4f) memorySize=%llu",
                eyeIndex, generation, static_cast<unsigned long long>(desc.kmtHandle),
                static_cast<unsigned long long>(desc.image), desc.width, desc.height, desc.format,
                eye.uMin, eye.vMin, eye.uMax, eye.vMax,
                eye.renderFovXDeg, eye.renderAspect,
                static_cast<unsigned long long>(memoryRequirements.size));
            return true;
        }

        bool ImportSharedGameTexturesIfNeeded()
        {
            const uint32_t generation = m_Bridge.SharedTextureGeneration();
            if (generation == 0)
                return false;

            for (uint32_t eyeIndex = 0; eyeIndex < L4D2VR_OPENXR_EYE_COUNT; ++eyeIndex)
            {
                const L4D2VROpenXrSharedTextureDesc desc = m_Bridge.SharedTexture(eyeIndex);
                if (!ImportGameEyeTexture(eyeIndex, desc, generation))
                    return false;
            }

            return true;
        }

        void DestroyImportedGameEye(VulkanGameEyeTexture& eye)
        {
            if (eye.view != VK_NULL_HANDLE && m_Vk.vkDestroyImageView)
                m_Vk.vkDestroyImageView(m_VkDevice, eye.view, nullptr);
            if (eye.image != VK_NULL_HANDLE && m_Vk.vkDestroyImage)
                m_Vk.vkDestroyImage(m_VkDevice, eye.image, nullptr);
            if (eye.memory != VK_NULL_HANDLE && m_Vk.vkFreeMemory)
                m_Vk.vkFreeMemory(m_VkDevice, eye.memory, nullptr);
            eye = VulkanGameEyeTexture{};
        }

        bool FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags preferred, uint32_t& outIndex) const
        {
            for (uint32_t i = 0; i < m_MemoryProperties.memoryTypeCount; ++i)
            {
                if ((typeBits & (1u << i)) &&
                    (m_MemoryProperties.memoryTypes[i].propertyFlags & preferred) == preferred)
                {
                    outIndex = i;
                    return true;
                }
            }

            for (uint32_t i = 0; i < m_MemoryProperties.memoryTypeCount; ++i)
            {
                if (typeBits & (1u << i))
                {
                    outIndex = i;
                    return true;
                }
            }

            return false;
        }

        uint32_t BuildMutableViewFormats(VkFormat format, std::array<VkFormat, 2>& formats) const
        {
            switch (format)
            {
            case VK_FORMAT_B8G8R8A8_UNORM:
                formats[0] = VK_FORMAT_B8G8R8A8_UNORM;
                formats[1] = VK_FORMAT_B8G8R8A8_SRGB;
                return 2;
            case VK_FORMAT_R8G8B8A8_UNORM:
                formats[0] = VK_FORMAT_R8G8B8A8_UNORM;
                formats[1] = VK_FORMAT_R8G8B8A8_SRGB;
                return 2;
            default:
                formats[0] = format;
                return 1;
            }
        }

        VkSampleCountFlagBits SampleCountFromDesc(uint32_t sampleCount) const
        {
            switch (sampleCount)
            {
            case 1: return VK_SAMPLE_COUNT_1_BIT;
            case 2: return VK_SAMPLE_COUNT_2_BIT;
            case 4: return VK_SAMPLE_COUNT_4_BIT;
            case 8: return VK_SAMPLE_COUNT_8_BIT;
            case 16: return VK_SAMPLE_COUNT_16_BIT;
            default: return VK_SAMPLE_COUNT_1_BIT;
            }
        }

        bool ImportGameEyeTexture(uint32_t eyeIndex, const L4D2VROpenXrSharedTextureDesc& desc, uint32_t generation)
        {
            VulkanGameEyeTexture& eye = m_GameEyes[eyeIndex];
            if (eye.generation == generation &&
                eye.kmtHandle == desc.kmtHandle &&
                eye.image != VK_NULL_HANDLE)
            {
                return true;
            }

            DestroyImportedGameEye(eye);

            if (!desc.valid || desc.kmtHandle == 0 || desc.width == 0 || desc.height == 0)
            {
                m_Log.Print("Shared texture eye=%u is invalid for Vulkan import", eyeIndex);
                return false;
            }

            const VkExternalMemoryHandleTypeFlagBits handleType = desc.handleType != 0
                ? static_cast<VkExternalMemoryHandleTypeFlagBits>(desc.handleType)
                : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
            const VkFormat format = static_cast<VkFormat>(desc.format);
            const HANDLE handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(desc.kmtHandle));

            std::array<VkFormat, 2> viewFormats = {};
            const uint32_t viewFormatCount = BuildMutableViewFormats(format, viewFormats);

            VkImageFormatListCreateInfo formatList{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
            formatList.viewFormatCount = viewFormatCount;
            formatList.pViewFormats = viewFormats.data();

            VkExternalMemoryImageCreateInfo externalInfo{ VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
            externalInfo.pNext = viewFormatCount > 1 ? &formatList : nullptr;
            externalInfo.handleTypes = handleType;

            VkImageCreateInfo imageInfo{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            imageInfo.pNext = &externalInfo;
            imageInfo.flags = viewFormatCount > 1 ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = format;
            imageInfo.extent = { desc.width, desc.height, 1 };
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = SampleCountFromDesc(desc.sampleCount);
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

            VkImage importedImage = VK_NULL_HANDLE;
            VkResult result = m_Vk.vkCreateImage(m_VkDevice, &imageInfo, nullptr, &importedImage);
            if (result != VK_SUCCESS && imageInfo.flags != 0)
            {
                imageInfo.flags = 0;
                externalInfo.pNext = nullptr;
                result = m_Vk.vkCreateImage(m_VkDevice, &imageInfo, nullptr, &importedImage);
            }

            if (result != VK_SUCCESS || importedImage == VK_NULL_HANDLE)
            {
                m_Log.Print(
                    "vkCreateImage import eye=%u handle=0x%llX format=%u size=%ux%u failed: %s (%d)",
                    eyeIndex,
                    static_cast<unsigned long long>(desc.kmtHandle),
                    desc.format,
                    desc.width,
                    desc.height,
                    VkResultName(result),
                    static_cast<int>(result));
                return false;
            }

            VkMemoryRequirements memoryRequirements{};
            m_Vk.vkGetImageMemoryRequirements(m_VkDevice, importedImage, &memoryRequirements);

            VkMemoryWin32HandlePropertiesKHR handleProperties{ VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR };
            result = m_Vk.vkGetMemoryWin32HandlePropertiesKHR(m_VkDevice, handleType, handle, &handleProperties);
            if (result != VK_SUCCESS)
            {
                m_Log.Print(
                    "vkGetMemoryWin32HandlePropertiesKHR eye=%u handle=0x%llX type=0x%X failed: %s (%d)",
                    eyeIndex,
                    static_cast<unsigned long long>(desc.kmtHandle),
                    desc.handleType,
                    VkResultName(result),
                    static_cast<int>(result));
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            uint32_t memoryTypeIndex = 0;
            const uint32_t typeBits = memoryRequirements.memoryTypeBits & handleProperties.memoryTypeBits;
            if (!FindMemoryType(typeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memoryTypeIndex))
            {
                m_Log.Print(
                    "No compatible memory type for imported eye=%u memBits=0x%X handleBits=0x%X",
                    eyeIndex,
                    memoryRequirements.memoryTypeBits,
                    handleProperties.memoryTypeBits);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            VkImportMemoryWin32HandleInfoKHR importInfo{ VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR };
            importInfo.handleType = handleType;
            importInfo.handle = handle;

            VkMemoryDedicatedAllocateInfo dedicatedInfo{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
            dedicatedInfo.pNext = &importInfo;
            dedicatedInfo.image = importedImage;

            VkMemoryAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            allocInfo.pNext = &dedicatedInfo;
            allocInfo.allocationSize = memoryRequirements.size;
            allocInfo.memoryTypeIndex = memoryTypeIndex;

            VkDeviceMemory importedMemory = VK_NULL_HANDLE;
            result = m_Vk.vkAllocateMemory(m_VkDevice, &allocInfo, nullptr, &importedMemory);
            if (result != VK_SUCCESS || importedMemory == VK_NULL_HANDLE)
            {
                m_Log.Print(
                    "vkAllocateMemory import eye=%u handle=0x%llX size=%llu type=%u failed: %s (%d)",
                    eyeIndex,
                    static_cast<unsigned long long>(desc.kmtHandle),
                    static_cast<unsigned long long>(memoryRequirements.size),
                    memoryTypeIndex,
                    VkResultName(result),
                    static_cast<int>(result));
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            result = m_Vk.vkBindImageMemory(m_VkDevice, importedImage, importedMemory, 0);
            if (result != VK_SUCCESS)
            {
                m_Log.Print(
                    "vkBindImageMemory import eye=%u handle=0x%llX failed: %s (%d)",
                    eyeIndex,
                    static_cast<unsigned long long>(desc.kmtHandle),
                    VkResultName(result),
                    static_cast<int>(result));
                m_Vk.vkFreeMemory(m_VkDevice, importedMemory, nullptr);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            eye.generation = generation;
            eye.kmtHandle = desc.kmtHandle;
            eye.width = desc.width;
            eye.height = desc.height;
            eye.format = format;
            eye.image = importedImage;
            eye.memory = importedMemory;
            eye.layout = VK_IMAGE_LAYOUT_GENERAL;

            m_Log.Print(
                "Imported Vulkan shared eye texture eye=%u gen=%u handle=0x%llX image=0x%llX size=%ux%u format=%u memorySize=%llu",
                eyeIndex,
                generation,
                static_cast<unsigned long long>(desc.kmtHandle),
                static_cast<unsigned long long>(desc.image),
                desc.width,
                desc.height,
                desc.format,
                static_cast<unsigned long long>(memoryRequirements.size));
            return true;
        }

        bool ImportSharedGameTexturesIfNeeded()
        {
            const uint32_t generation = m_Bridge.SharedTextureGeneration();
            if (generation == 0)
                return false;

            for (uint32_t eyeIndex = 0; eyeIndex < L4D2VR_OPENXR_EYE_COUNT; ++eyeIndex)
            {
                const L4D2VROpenXrSharedTextureDesc desc = m_Bridge.SharedTexture(eyeIndex);
                if (!ImportGameEyeTexture(eyeIndex, desc, generation))
                    return false;
            }

            return true;
        }

        void CmdTransitionImage(
            VkImage image,
            VkImageLayout oldLayout,
            VkImageLayout newLayout,
            VkAccessFlags srcAccess,
            VkAccessFlags dstAccess,
            VkPipelineStageFlags srcStage,
            VkPipelineStageFlags dstStage)
        {
            VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            barrier.srcAccessMask = srcAccess;
            barrier.dstAccessMask = dstAccess;
            barrier.oldLayout = oldLayout;
            barrier.newLayout = newLayout;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            barrier.subresourceRange.baseMipLevel = 0;
            barrier.subresourceRange.levelCount = 1;
            barrier.subresourceRange.baseArrayLayer = 0;
            barrier.subresourceRange.layerCount = 1;

            m_Vk.vkCmdPipelineBarrier(
                m_CommandBuffer,
                srcStage,
                dstStage,
                0,
                0,
                nullptr,
                0,
                nullptr,
                1,
                &barrier);
        }

        bool RenderEye(uint32_t eyeIndex, uint32_t frameIndex)
        {
            VulkanEyeSwapchain& eye = m_Eyes[eyeIndex];

            XrSwapchainImageAcquireInfo acquireInfo{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
            uint32_t imageIndex = 0;
            XrResult xrResult = m_Xr.xrAcquireSwapchainImage(eye.handle, &acquireInfo, &imageIndex);
            if (!Succeeded(m_Log, "xrAcquireSwapchainImage", xrResult))
                return false;

            XrSwapchainImageWaitInfo waitInfo{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
            waitInfo.timeout = XR_INFINITE_DURATION;
            xrResult = m_Xr.xrWaitSwapchainImage(eye.handle, &waitInfo);
            if (!Succeeded(m_Log, "xrWaitSwapchainImage", xrResult))
                return false;

            const VkImage dstImage = eye.images[imageIndex].image;
            if (dstImage == VK_NULL_HANDLE)
            {
                m_Log.Print("OpenXR swapchain image eye=%u index=%u is null", eyeIndex, imageIndex);
                return false;
            }

            VkResult vkResult = m_Vk.vkResetCommandBuffer(m_CommandBuffer, 0);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkResetCommandBuffer failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkResult = m_Vk.vkBeginCommandBuffer(m_CommandBuffer, &beginInfo);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkBeginCommandBuffer failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            CmdTransitionImage(
                dstImage,
                eye.layouts[imageIndex],
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                0,
                VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);

            if (m_Bridge.HasState())
            {
                const VulkanGameEyeTexture& source = m_GameEyes[eyeIndex];
                if (source.image == VK_NULL_HANDLE)
                    return false;

                VkImageBlit blit{};
                blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                blit.srcSubresource.mipLevel = 0;
                blit.srcSubresource.baseArrayLayer = 0;
                blit.srcSubresource.layerCount = 1;
                blit.srcOffsets[0] = { 0, 0, 0 };
                blit.srcOffsets[1] = {
                    static_cast<int32_t>(source.width),
                    static_cast<int32_t>(source.height),
                    1
                };
                blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                blit.dstSubresource.mipLevel = 0;
                blit.dstSubresource.baseArrayLayer = 0;
                blit.dstSubresource.layerCount = 1;
                blit.dstOffsets[0] = { 0, 0, 0 };
                blit.dstOffsets[1] = {
                    static_cast<int32_t>(eye.width),
                    static_cast<int32_t>(eye.height),
                    1
                };

                m_Vk.vkCmdBlitImage(
                    m_CommandBuffer,
                    source.image,
                    source.layout,
                    dstImage,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    1,
                    &blit,
                    VK_FILTER_LINEAR);
            }
            else
            {
                const float pulse = static_cast<float>((frameIndex % 180) / 179.0);
                const VkClearColorValue leftColor = { { 0.02f + 0.20f * pulse, 0.05f, 0.85f, 1.0f } };
                const VkClearColorValue rightColor = { { 0.85f, 0.05f + 0.20f * pulse, 0.02f, 1.0f } };
                const VkClearColorValue color = eyeIndex == 0 ? leftColor : rightColor;

                VkImageSubresourceRange range{};
                range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                range.baseMipLevel = 0;
                range.levelCount = 1;
                range.baseArrayLayer = 0;
                range.layerCount = 1;
                m_Vk.vkCmdClearColorImage(
                    m_CommandBuffer,
                    dstImage,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    &color,
                    1,
                    &range);
            }

            CmdTransitionImage(
                dstImage,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            eye.layouts[imageIndex] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

            vkResult = m_Vk.vkEndCommandBuffer(m_CommandBuffer);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkEndCommandBuffer failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            VkSubmitInfo submitInfo{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            submitInfo.commandBufferCount = 1;
            submitInfo.pCommandBuffers = &m_CommandBuffer;
            vkResult = m_Vk.vkQueueSubmit(m_GraphicsQueue, 1, &submitInfo, VK_NULL_HANDLE);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkQueueSubmit failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            vkResult = m_Vk.vkQueueWaitIdle(m_GraphicsQueue);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkQueueWaitIdle failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            XrSwapchainImageReleaseInfo releaseInfo{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
            xrResult = m_Xr.xrReleaseSwapchainImage(eye.handle, &releaseInfo);
            if (!Succeeded(m_Log, "xrReleaseSwapchainImage", xrResult))
                return false;

            return true;
        }

        void DestroyImportedGameEye(VulkanGameEyeTexture& eye)
        {
            if (eye.image != VK_NULL_HANDLE && m_Vk.vkDestroyImage)
            {
                m_Vk.vkDestroyImage(m_VkDevice, eye.image, nullptr);
                eye.image = VK_NULL_HANDLE;
            }
            if (eye.memory != VK_NULL_HANDLE && m_Vk.vkFreeMemory)
            {
                m_Vk.vkFreeMemory(m_VkDevice, eye.memory, nullptr);
                eye.memory = VK_NULL_HANDLE;
            }
            eye = VulkanGameEyeTexture{};
        }

        bool FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags preferred, uint32_t& outIndex) const
        {
            for (uint32_t i = 0; i < m_MemoryProperties.memoryTypeCount; ++i)
            {
                if ((typeBits & (1u << i)) &&
                    (m_MemoryProperties.memoryTypes[i].propertyFlags & preferred) == preferred)
                {
                    outIndex = i;
                    return true;
                }
            }

            for (uint32_t i = 0; i < m_MemoryProperties.memoryTypeCount; ++i)
            {
                if (typeBits & (1u << i))
                {
                    outIndex = i;
                    return true;
                }
            }

            return false;
        }

        uint32_t BuildMutableViewFormats(VkFormat format, std::array<VkFormat, 2>& formats) const
        {
            switch (format)
            {
            case VK_FORMAT_B8G8R8A8_UNORM:
                formats[0] = VK_FORMAT_B8G8R8A8_UNORM;
                formats[1] = VK_FORMAT_B8G8R8A8_SRGB;
                return 2;
            case VK_FORMAT_R8G8B8A8_UNORM:
                formats[0] = VK_FORMAT_R8G8B8A8_UNORM;
                formats[1] = VK_FORMAT_R8G8B8A8_SRGB;
                return 2;
            default:
                formats[0] = format;
                return 1;
            }
        }

        VkSampleCountFlagBits SampleCountFromDesc(uint32_t sampleCount) const
        {
            switch (sampleCount)
            {
            case 1: return VK_SAMPLE_COUNT_1_BIT;
            case 2: return VK_SAMPLE_COUNT_2_BIT;
            case 4: return VK_SAMPLE_COUNT_4_BIT;
            case 8: return VK_SAMPLE_COUNT_8_BIT;
            case 16: return VK_SAMPLE_COUNT_16_BIT;
            default: return VK_SAMPLE_COUNT_1_BIT;
            }
        }

        bool ImportGameEyeTexture(uint32_t eyeIndex, const L4D2VROpenXrSharedTextureDesc& desc, uint32_t generation)
        {
            VulkanGameEyeTexture& eye = m_GameEyes[eyeIndex];
            if (eye.generation == generation &&
                eye.kmtHandle == desc.kmtHandle &&
                eye.image != VK_NULL_HANDLE)
            {
                return true;
            }

            DestroyImportedGameEye(eye);

            if (!desc.valid || desc.kmtHandle == 0 || desc.width == 0 || desc.height == 0)
            {
                m_Log.Print("Shared texture eye=%u is invalid for Vulkan import", eyeIndex);
                return false;
            }

            const VkExternalMemoryHandleTypeFlagBits handleType = desc.handleType != 0
                ? static_cast<VkExternalMemoryHandleTypeFlagBits>(desc.handleType)
                : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
            const VkFormat format = static_cast<VkFormat>(desc.format);
            const HANDLE handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(desc.kmtHandle));

            std::array<VkFormat, 2> viewFormats = {};
            const uint32_t viewFormatCount = BuildMutableViewFormats(format, viewFormats);

            VkImageFormatListCreateInfo formatList{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
            formatList.viewFormatCount = viewFormatCount;
            formatList.pViewFormats = viewFormats.data();

            VkExternalMemoryImageCreateInfo externalInfo{ VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
            externalInfo.pNext = viewFormatCount > 1 ? &formatList : nullptr;
            externalInfo.handleTypes = handleType;

            VkImageCreateInfo imageInfo{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            imageInfo.pNext = &externalInfo;
            imageInfo.flags = viewFormatCount > 1 ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = format;
            imageInfo.extent = { desc.width, desc.height, 1 };
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = SampleCountFromDesc(desc.sampleCount);
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

            VkImage importedImage = VK_NULL_HANDLE;
            VkResult result = m_Vk.vkCreateImage(m_VkDevice, &imageInfo, nullptr, &importedImage);
            if (result != VK_SUCCESS && imageInfo.flags != 0)
            {
                imageInfo.flags = 0;
                externalInfo.pNext = nullptr;
                result = m_Vk.vkCreateImage(m_VkDevice, &imageInfo, nullptr, &importedImage);
            }

            if (result != VK_SUCCESS || importedImage == VK_NULL_HANDLE)
            {
                m_Log.Print(
                    "vkCreateImage import eye=%u handle=0x%llX format=%u size=%ux%u failed: %s (%d)",
                    eyeIndex,
                    static_cast<unsigned long long>(desc.kmtHandle),
                    desc.format,
                    desc.width,
                    desc.height,
                    VkResultName(result),
                    static_cast<int>(result));
                return false;
            }

            VkMemoryRequirements memoryRequirements{};
            m_Vk.vkGetImageMemoryRequirements(m_VkDevice, importedImage, &memoryRequirements);

            VkMemoryWin32HandlePropertiesKHR handleProperties{ VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR };
            result = m_Vk.vkGetMemoryWin32HandlePropertiesKHR(m_VkDevice, handleType, handle, &handleProperties);
            if (result != VK_SUCCESS)
            {
                m_Log.Print(
                    "vkGetMemoryWin32HandlePropertiesKHR eye=%u handle=0x%llX type=0x%X failed: %s (%d)",
                    eyeIndex,
                    static_cast<unsigned long long>(desc.kmtHandle),
                    desc.handleType,
                    VkResultName(result),
                    static_cast<int>(result));
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            uint32_t memoryTypeIndex = 0;
            const uint32_t typeBits = memoryRequirements.memoryTypeBits & handleProperties.memoryTypeBits;
            if (!FindMemoryType(typeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memoryTypeIndex))
            {
                m_Log.Print(
                    "No compatible memory type for imported eye=%u memBits=0x%X handleBits=0x%X",
                    eyeIndex,
                    memoryRequirements.memoryTypeBits,
                    handleProperties.memoryTypeBits);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            VkImportMemoryWin32HandleInfoKHR importInfo{ VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR };
            importInfo.handleType = handleType;
            importInfo.handle = handle;

            VkMemoryDedicatedAllocateInfo dedicatedInfo{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
            dedicatedInfo.pNext = &importInfo;
            dedicatedInfo.image = importedImage;

            VkMemoryAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            allocInfo.pNext = &dedicatedInfo;
            allocInfo.allocationSize = memoryRequirements.size;
            allocInfo.memoryTypeIndex = memoryTypeIndex;

            VkDeviceMemory importedMemory = VK_NULL_HANDLE;
            result = m_Vk.vkAllocateMemory(m_VkDevice, &allocInfo, nullptr, &importedMemory);
            if (result != VK_SUCCESS || importedMemory == VK_NULL_HANDLE)
            {
                m_Log.Print(
                    "vkAllocateMemory import eye=%u handle=0x%llX size=%llu type=%u failed: %s (%d)",
                    eyeIndex,
                    static_cast<unsigned long long>(desc.kmtHandle),
                    static_cast<unsigned long long>(memoryRequirements.size),
                    memoryTypeIndex,
                    VkResultName(result),
                    static_cast<int>(result));
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            result = m_Vk.vkBindImageMemory(m_VkDevice, importedImage, importedMemory, 0);
            if (result != VK_SUCCESS)
            {
                m_Log.Print(
                    "vkBindImageMemory import eye=%u handle=0x%llX failed: %s (%d)",
                    eyeIndex,
                    static_cast<unsigned long long>(desc.kmtHandle),
                    VkResultName(result),
                    static_cast<int>(result));
                m_Vk.vkFreeMemory(m_VkDevice, importedMemory, nullptr);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            eye.generation = generation;
            eye.kmtHandle = desc.kmtHandle;
            eye.width = desc.width;
            eye.height = desc.height;
            eye.format = format;
            eye.image = importedImage;
            eye.memory = importedMemory;
            eye.layout = VK_IMAGE_LAYOUT_GENERAL;

            m_Log.Print(
                "Imported Vulkan shared eye texture eye=%u gen=%u handle=0x%llX image=0x%llX size=%ux%u format=%u memorySize=%llu",
                eyeIndex,
                generation,
                static_cast<unsigned long long>(desc.kmtHandle),
                static_cast<unsigned long long>(desc.image),
                desc.width,
                desc.height,
                desc.format,
                static_cast<unsigned long long>(memoryRequirements.size));
            return true;
        }

        bool ImportSharedGameTexturesIfNeeded()
        {
            const uint32_t generation = m_Bridge.SharedTextureGeneration();
            if (generation == 0)
                return false;

            for (uint32_t eyeIndex = 0; eyeIndex < L4D2VR_OPENXR_EYE_COUNT; ++eyeIndex)
            {
                const L4D2VROpenXrSharedTextureDesc desc = m_Bridge.SharedTexture(eyeIndex);
                if (!ImportGameEyeTexture(eyeIndex, desc, generation))
                    return false;
            }

            return true;
        }

        void CmdTransitionImage(
            VkImage image,
            VkImageLayout oldLayout,
            VkImageLayout newLayout,
            VkAccessFlags srcAccess,
            VkAccessFlags dstAccess,
            VkPipelineStageFlags srcStage,
            VkPipelineStageFlags dstStage)
        {
            VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            barrier.srcAccessMask = srcAccess;
            barrier.dstAccessMask = dstAccess;
            barrier.oldLayout = oldLayout;
            barrier.newLayout = newLayout;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            barrier.subresourceRange.baseMipLevel = 0;
            barrier.subresourceRange.levelCount = 1;
            barrier.subresourceRange.baseArrayLayer = 0;
            barrier.subresourceRange.layerCount = 1;

            m_Vk.vkCmdPipelineBarrier(
                m_CommandBuffer,
                srcStage,
                dstStage,
                0,
                0,
                nullptr,
                0,
                nullptr,
                1,
                &barrier);
        }

        bool RenderEye(uint32_t eyeIndex, uint32_t frameIndex)
        {
            VulkanEyeSwapchain& eye = m_Eyes[eyeIndex];

            XrSwapchainImageAcquireInfo acquireInfo{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
            uint32_t imageIndex = 0;
            XrResult xrResult = m_Xr.xrAcquireSwapchainImage(eye.handle, &acquireInfo, &imageIndex);
            if (!Succeeded(m_Log, "xrAcquireSwapchainImage", xrResult))
                return false;

            XrSwapchainImageWaitInfo waitInfo{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
            waitInfo.timeout = XR_INFINITE_DURATION;
            xrResult = m_Xr.xrWaitSwapchainImage(eye.handle, &waitInfo);
            if (!Succeeded(m_Log, "xrWaitSwapchainImage", xrResult))
                return false;

            const VkImage dstImage = eye.images[imageIndex].image;
            if (dstImage == VK_NULL_HANDLE)
            {
                m_Log.Print("OpenXR swapchain image eye=%u index=%u is null", eyeIndex, imageIndex);
                return false;
            }

            VkResult vkResult = m_Vk.vkResetCommandBuffer(m_CommandBuffer, 0);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkResetCommandBuffer failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkResult = m_Vk.vkBeginCommandBuffer(m_CommandBuffer, &beginInfo);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkBeginCommandBuffer failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            CmdTransitionImage(
                dstImage,
                eye.layouts[imageIndex],
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                0,
                VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);

            if (m_Bridge.HasState())
            {
                if (!ImportSharedGameTexturesIfNeeded())
                    return false;

                const VulkanGameEyeTexture& source = m_GameEyes[eyeIndex];
                if (source.image == VK_NULL_HANDLE)
                    return false;

                VkImageBlit blit{};
                blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                blit.srcSubresource.mipLevel = 0;
                blit.srcSubresource.baseArrayLayer = 0;
                blit.srcSubresource.layerCount = 1;
                blit.srcOffsets[0] = { 0, 0, 0 };
                blit.srcOffsets[1] = {
                    static_cast<int32_t>(source.width),
                    static_cast<int32_t>(source.height),
                    1
                };
                blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                blit.dstSubresource.mipLevel = 0;
                blit.dstSubresource.baseArrayLayer = 0;
                blit.dstSubresource.layerCount = 1;
                blit.dstOffsets[0] = { 0, 0, 0 };
                blit.dstOffsets[1] = {
                    static_cast<int32_t>(eye.width),
                    static_cast<int32_t>(eye.height),
                    1
                };

                m_Vk.vkCmdBlitImage(
                    m_CommandBuffer,
                    source.image,
                    source.layout,
                    dstImage,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    1,
                    &blit,
                    VK_FILTER_LINEAR);
            }
            else
            {
                const float pulse = static_cast<float>((frameIndex % 180) / 179.0);
                const VkClearColorValue leftColor = { { 0.02f + 0.20f * pulse, 0.05f, 0.85f, 1.0f } };
                const VkClearColorValue rightColor = { { 0.85f, 0.05f + 0.20f * pulse, 0.02f, 1.0f } };
                const VkClearColorValue color = eyeIndex == 0 ? leftColor : rightColor;

                VkImageSubresourceRange range{};
                range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                range.baseMipLevel = 0;
                range.levelCount = 1;
                range.baseArrayLayer = 0;
                range.layerCount = 1;
                m_Vk.vkCmdClearColorImage(
                    m_CommandBuffer,
                    dstImage,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    &color,
                    1,
                    &range);
            }

            CmdTransitionImage(
                dstImage,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            eye.layouts[imageIndex] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

            vkResult = m_Vk.vkEndCommandBuffer(m_CommandBuffer);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkEndCommandBuffer failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            VkSubmitInfo submitInfo{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            submitInfo.commandBufferCount = 1;
            submitInfo.pCommandBuffers = &m_CommandBuffer;
            vkResult = m_Vk.vkQueueSubmit(m_GraphicsQueue, 1, &submitInfo, VK_NULL_HANDLE);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkQueueSubmit failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            vkResult = m_Vk.vkQueueWaitIdle(m_GraphicsQueue);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkQueueWaitIdle failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            XrSwapchainImageReleaseInfo releaseInfo{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
            xrResult = m_Xr.xrReleaseSwapchainImage(eye.handle, &releaseInfo);
            if (!Succeeded(m_Log, "xrReleaseSwapchainImage", xrResult))
                return false;

            return true;
        }


        int FrameLoop(const Options& options)
        {
            const ULONGLONG startTicks = GetTickCount64();
            uint32_t submittedFrames = 0;
            bool shouldExit = false;
            const bool requireSharedTextures = m_Bridge.HasState();
            uint32_t lastLoggedSharedTextureGeneration = 0;
            ULONGLONG lastWaitingTextureLog = 0;

            m_Log.Print(
                "Entering frame loop targetFrames=%u waitReadySeconds=%u parentPid=%lu requireSharedTextures=%u",
                options.targetFrames,
                options.waitReadySeconds,
                static_cast<unsigned long>(options.parentPid),
                requireSharedTextures ? 1u : 0u);

            while (!shouldExit)
            {
                if (!ParentStillAlive())
                {
                    m_Log.Print("Parent process exited");
                    shouldExit = true;
                    break;
                }

                if (!PollEvents(shouldExit))
                    return 20;
                if (shouldExit)
                    break;

                if (!m_SessionRunning)
                {
                    if (submittedFrames > 0)
                    {
                        Sleep(10);
                        continue;
                    }
                    const ULONGLONG elapsedMs = GetTickCount64() - startTicks;
                    if (options.waitReadySeconds > 0 && elapsedMs > static_cast<ULONGLONG>(options.waitReadySeconds) * 1000ull)
                    {
                        m_Log.Print("Timed out waiting for XR_SESSION_STATE_READY");
                        return 21;
                    }

                    Sleep(10);
                    continue;
                }

                const bool sharedTexturesReady = !requireSharedTextures || m_Bridge.SharedTexturesReady();
                if (requireSharedTextures && !sharedTexturesReady)
                {
                    const ULONGLONG now = GetTickCount64();
                    if (now - lastWaitingTextureLog > 1000ull)
                    {
                        m_Log.Print("Waiting for shared game eye textures");
                        m_Bridge.Update(L4D2VROpenXrBridgeStatus::WaitingForSharedTextures, 0, submittedFrames, "waiting for shared game eye textures");
                        lastWaitingTextureLog = now;
                    }

                }

                if (sharedTexturesReady)
                {
                    const uint32_t sharedTextureGeneration = m_Bridge.SharedTextureGeneration();
                    if (requireSharedTextures && sharedTextureGeneration != lastLoggedSharedTextureGeneration)
                    {
                        const auto left = m_Bridge.SharedTexture(L4D2VR_OPENXR_EYE_LEFT);
                        const auto right = m_Bridge.SharedTexture(L4D2VR_OPENXR_EYE_RIGHT);
                        m_Log.Print(
                            "Shared game eye textures ready gen=%u L(handle=0x%llX image=0x%llX %ux%u fmt=%u) R(handle=0x%llX image=0x%llX %ux%u fmt=%u)",
                            sharedTextureGeneration,
                            static_cast<unsigned long long>(left.kmtHandle),
                            static_cast<unsigned long long>(left.image),
                            left.width,
                            left.height,
                            left.format,
                            static_cast<unsigned long long>(right.kmtHandle),
                            static_cast<unsigned long long>(right.image),
                            right.width,
                            right.height,
                            right.format);
                        lastLoggedSharedTextureGeneration = sharedTextureGeneration;
                    }

                    if (requireSharedTextures && (!EnsureBlitPipeline() || !OpenSharedGameTexturesIfNeeded()))
                    {
                        if (submittedFrames == 0)
                            return 28;
                        static ULONGLONG s_lastImportMissLogMs = 0;
                        const ULONGLONG nowMs = GetTickCount64();
                        if (s_lastImportMissLogMs == 0 || nowMs - s_lastImportMissLogMs >= 1000ull)
                        {
                            s_lastImportMissLogMs = nowMs;
                            m_Log.Print("Shared game eye import miss after submit; keeping last textures");
                        }
                    }
                }

                XrFrameWaitInfo waitInfo{ XR_TYPE_FRAME_WAIT_INFO };
                XrFrameState frameState{ XR_TYPE_FRAME_STATE };
                XrResult result = m_Xr.xrWaitFrame(m_Session, &waitInfo, &frameState);
                if (!Succeeded(m_Log, "xrWaitFrame", result))
                    return 22;

                XrFrameBeginInfo beginInfo{ XR_TYPE_FRAME_BEGIN_INFO };
                result = m_Xr.xrBeginFrame(m_Session, &beginInfo);
                if (!Succeeded(m_Log, "xrBeginFrame", result))
                    return 23;

                m_InputBridge.UpdateFrame(frameState.predictedDisplayTime, m_Bridge, m_Log);

                bool layerReady = false;
                std::array<XrCompositionLayerProjectionView, 2> projectionViews{};
                std::vector<XrView> locatedViews(m_ViewConfigs.size(), XrView{ XR_TYPE_VIEW });

                if (frameState.shouldRender)
                {
                    XrViewState viewState{ XR_TYPE_VIEW_STATE };
                    uint32_t locatedCount = 0;
                    XrViewLocateInfo locateInfo{ XR_TYPE_VIEW_LOCATE_INFO };
                    locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    locateInfo.displayTime = frameState.predictedDisplayTime;
                    locateInfo.space = m_AppSpace;

                    result = m_Xr.xrLocateViews(
                        m_Session,
                        &locateInfo,
                        &viewState,
                        static_cast<uint32_t>(locatedViews.size()),
                        &locatedCount,
                        locatedViews.data());
                    if (!Succeeded(m_Log, "xrLocateViews", result))
                        return 24;

                    static bool s_loggedRuntimeViewConfig = false;
                    if (locatedCount >= 2 && RuntimeViewConfigIsReady(m_SessionState))
                    {
                        const L4D2VROpenXrRuntimeViewConfigDesc runtimeViewConfig =
                            BuildRuntimeViewConfig(m_ViewConfigs, locatedViews, locatedCount);
                        if (!s_loggedRuntimeViewConfig && runtimeViewConfig.valid)
                        {
                            s_loggedRuntimeViewConfig = true;
                            LogRuntimeViewConfig(m_Log, "D3D11", runtimeViewConfig);
                        }
                        m_Bridge.PublishRuntimeViewConfig(runtimeViewConfig);
                    }

                    const bool poseValid =
                        (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0 &&
                        locatedCount >= 2;

                    if (poseValid)
                    {
                        if (sharedTexturesReady)
                        {
                            for (uint32_t eye = 0; eye < 2; ++eye)
                            {
                                if (!RenderEye(eye, submittedFrames))
                                    return 25;

                                projectionViews[eye] = XrCompositionLayerProjectionView{ XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW };
                                const uint32_t imageEye = SelectProjectionImageEye(options, eye);
                                const uint32_t projectionViewEye = SelectProjectionViewEye(options, eye);
                                projectionViews[eye].pose = BuildProjectionPose(locatedViews, locatedCount, projectionViewEye);
                                projectionViews[eye].fov = locatedViews[projectionViewEye].fov;
                                if (options.mirrorProjectionHorizontal)
                                    projectionViews[eye].fov = MirrorProjectionFovHorizontal(projectionViews[eye].fov);
                                projectionViews[eye].subImage.swapchain = m_Eyes[imageEye].handle;
                                projectionViews[eye].subImage.imageRect.offset = { 0, 0 };
                                projectionViews[eye].subImage.imageRect.extent = {
                                    static_cast<int32_t>(m_Eyes[imageEye].width),
                                    static_cast<int32_t>(m_Eyes[imageEye].height)
                                };
                            }

                            if (options.swapProjectionViewOrder)
                            {
                                std::swap(projectionViews[0], projectionViews[1]);
                                static bool s_loggedProjectionViewOrderSwap = false;
                                if (!s_loggedProjectionViewOrderSwap)
                                {
                                    s_loggedProjectionViewOrderSwap = true;
                                    m_Log.Print(
                                        "OpenXR projection view-order swap active: projectionViews[0] and projectionViews[1] are swapped immediately before xrEndFrame");
                                }
                            }

                            layerReady = true;
                        }
                    }
                }

                XrCompositionLayerProjection layer{ XR_TYPE_COMPOSITION_LAYER_PROJECTION };
                layer.space = m_AppSpace;
                layer.viewCount = 2;
                layer.views = projectionViews.data();

                const XrCompositionLayerBaseHeader* layers[] = {
                    reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer)
                };
                const bool submitProjectionLayer = layerReady && !options.disableProjectionLayer;
                if (layerReady && options.disableProjectionLayer)
                {
                    static bool s_loggedProjectionLayerDisabled = false;
                    if (!s_loggedProjectionLayerDisabled)
                    {
                        s_loggedProjectionLayerDisabled = true;
                        m_Log.Print("[OpenXR][ProjectionLayer] disabled by option; xrEndFrame will submit no projection layer in test path");
                    }
                }

                XrFrameEndInfo endInfo{ XR_TYPE_FRAME_END_INFO };
                endInfo.displayTime = frameState.predictedDisplayTime;
                endInfo.environmentBlendMode = m_BlendMode;
                endInfo.layerCount = submitProjectionLayer ? 1u : 0u;
                endInfo.layers = submitProjectionLayer ? layers : nullptr;

                result = m_Xr.xrEndFrame(m_Session, &endInfo);
                if (!Succeeded(m_Log, "xrEndFrame", result))
                    return 26;

                if (submitProjectionLayer)
                {
                    ++submittedFrames;
                    m_Bridge.Update(L4D2VROpenXrBridgeStatus::SubmittedFrame, 0, submittedFrames, "OpenXR projection frame submitted");
                    if (submittedFrames == 1 || (submittedFrames % 60) == 0)
                        m_Log.Print("Submitted OpenXR projection frame %u", submittedFrames);
                }

                if (options.targetFrames > 0 && submittedFrames >= options.targetFrames)
                {
                    m_Log.Print("Completed target OpenXR submitted frames: %u", submittedFrames);
                    m_Bridge.Update(L4D2VROpenXrBridgeStatus::Completed, 0, submittedFrames, "target OpenXR frames completed");
                    break;
                }
            }

            if (submittedFrames > 0)
            {
                m_Bridge.Update(L4D2VROpenXrBridgeStatus::Completed, 0, submittedFrames, "OpenXR submit loop completed");
                return 0;
            }

            m_Bridge.Update(L4D2VROpenXrBridgeStatus::Failed, 27, submittedFrames, "no OpenXR frames submitted");
            return 27;
        }

        bool EnsureBlitPipeline()
        {
            if (m_CopyVertexShader && m_CopyPixelShader && m_CopySampler)
                return true;

            const char* vertexShaderSource = R"(
struct VSOut
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOut main(uint vertexId : SV_VertexID)
{
    float2 positions[3] = {
        float2(-1.0, -1.0),
        float2(-1.0,  3.0),
        float2( 3.0, -1.0)
    };
    float2 uvs[3] = {
        float2(0.0, 1.0),
        float2(0.0, -1.0),
        float2(2.0, 1.0)
    };

    VSOut output;
    output.position = float4(positions[vertexId], 0.0, 1.0);
    output.uv = uvs[vertexId];
    return output;
}
)";

            const char* pixelShaderSource = R"(
Texture2D sourceTexture : register(t0);
SamplerState sourceSampler : register(s0);

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return sourceTexture.Sample(sourceSampler, uv);
}
)";

            auto compileShader = [&](const char* source, const char* target, ComPtr<ID3DBlob>& outBlob) -> bool
                {
                    ComPtr<ID3DBlob> errorBlob;
                    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
                    const HRESULT hr = D3DCompile(
                        source,
                        std::strlen(source),
                        nullptr,
                        nullptr,
                        nullptr,
                        "main",
                        target,
                        flags,
                        0,
                        outBlob.GetAddressOf(),
                        errorBlob.GetAddressOf());
                    if (FAILED(hr))
                    {
                        m_Log.Print(
                            "D3DCompile %s failed: 0x%08X %s",
                            target,
                            static_cast<unsigned int>(hr),
                            errorBlob ? static_cast<const char*>(errorBlob->GetBufferPointer()) : "");
                        return false;
                    }
                    return true;
                };

            ComPtr<ID3DBlob> vertexBlob;
            ComPtr<ID3DBlob> pixelBlob;
            if (!compileShader(vertexShaderSource, "vs_5_0", vertexBlob) ||
                !compileShader(pixelShaderSource, "ps_5_0", pixelBlob))
                return false;

            HRESULT hr = m_Device->CreateVertexShader(
                vertexBlob->GetBufferPointer(),
                vertexBlob->GetBufferSize(),
                nullptr,
                m_CopyVertexShader.GetAddressOf());
            if (FAILED(hr))
            {
                m_Log.Print("CreateVertexShader failed: 0x%08X", static_cast<unsigned int>(hr));
                return false;
            }

            hr = m_Device->CreatePixelShader(
                pixelBlob->GetBufferPointer(),
                pixelBlob->GetBufferSize(),
                nullptr,
                m_CopyPixelShader.GetAddressOf());
            if (FAILED(hr))
            {
                m_Log.Print("CreatePixelShader failed: 0x%08X", static_cast<unsigned int>(hr));
                return false;
            }

            D3D11_SAMPLER_DESC samplerDesc{};
            samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
            samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
            samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
            samplerDesc.MinLOD = 0.0f;
            samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
            hr = m_Device->CreateSamplerState(&samplerDesc, m_CopySampler.GetAddressOf());
            if (FAILED(hr))
            {
                m_Log.Print("CreateSamplerState failed: 0x%08X", static_cast<unsigned int>(hr));
                return false;
            }

            m_Log.Print("Created D3D11 shared-texture blit pipeline");
            return true;
        }

        bool OpenSharedGameTexturesIfNeeded()
        {
            const uint32_t generation = m_Bridge.SharedTextureGeneration();
            if (generation == 0)
                return false;

            for (uint32_t eyeIndex = 0; eyeIndex < L4D2VR_OPENXR_EYE_COUNT; ++eyeIndex)
            {
                const L4D2VROpenXrSharedTextureDesc desc = m_Bridge.SharedTexture(eyeIndex);
                if (!desc.valid || desc.kmtHandle == 0)
                {
                    m_Log.Print("Shared texture eye=%u is not valid", eyeIndex);
                    return false;
                }

                GameEyeTexture& eye = m_GameEyes[eyeIndex];
                if (eye.generation == generation &&
                    eye.kmtHandle == desc.kmtHandle &&
                    eye.shaderResourceView)
                {
                    continue;
                }

                eye = GameEyeTexture{};

                ComPtr<ID3D11Texture2D> sharedTexture;
                HANDLE handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(desc.kmtHandle));
                HRESULT hr = m_Device->OpenSharedResource(
                    handle,
                    __uuidof(ID3D11Texture2D),
                    reinterpret_cast<void**>(sharedTexture.GetAddressOf()));
                if (FAILED(hr))
                {
                    m_Log.Print(
                        "OpenSharedResource eye=%u handle=0x%llX type=0x%X image=0x%llX size=%ux%u format=%u failed: 0x%08X",
                        eyeIndex,
                        static_cast<unsigned long long>(desc.kmtHandle),
                        desc.handleType,
                        static_cast<unsigned long long>(desc.image),
                        desc.width,
                        desc.height,
                        desc.format,
                        static_cast<unsigned int>(hr));
                    return false;
                }

                D3D11_TEXTURE2D_DESC textureDesc{};
                sharedTexture->GetDesc(&textureDesc);

                ComPtr<ID3D11ShaderResourceView> shaderResourceView;
                hr = m_Device->CreateShaderResourceView(sharedTexture.Get(), nullptr, shaderResourceView.GetAddressOf());
                if (FAILED(hr))
                {
                    m_Log.Print(
                        "CreateShaderResourceView eye=%u nativeFormat=%u bind=0x%X misc=0x%X failed: 0x%08X",
                        eyeIndex,
                        static_cast<unsigned int>(textureDesc.Format),
                        static_cast<unsigned int>(textureDesc.BindFlags),
                        static_cast<unsigned int>(textureDesc.MiscFlags),
                        static_cast<unsigned int>(hr));
                    return false;
                }

                eye.generation = generation;
                eye.kmtHandle = desc.kmtHandle;
                eye.width = textureDesc.Width;
                eye.height = textureDesc.Height;
                eye.format = static_cast<uint32_t>(textureDesc.Format);
                eye.texture = sharedTexture;
                eye.shaderResourceView = shaderResourceView;

                m_Log.Print(
                    "Opened shared game eye texture eye=%u gen=%u handle=0x%llX native=%ux%u format=%u bind=0x%X misc=0x%X",
                    eyeIndex,
                    generation,
                    static_cast<unsigned long long>(desc.kmtHandle),
                    textureDesc.Width,
                    textureDesc.Height,
                    static_cast<unsigned int>(textureDesc.Format),
                    static_cast<unsigned int>(textureDesc.BindFlags),
                    static_cast<unsigned int>(textureDesc.MiscFlags));
            }

            return true;
        }

        bool RenderSharedEye(uint32_t eyeIndex, ID3D11RenderTargetView* renderTargetView, uint32_t width, uint32_t height)
        {
            if (!EnsureBlitPipeline() || !OpenSharedGameTexturesIfNeeded())
                return false;

            ID3D11ShaderResourceView* sourceView = m_GameEyes[eyeIndex].shaderResourceView.Get();
            if (!sourceView)
                return false;

            const float clearColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            m_Context->ClearRenderTargetView(renderTargetView, clearColor);

            D3D11_VIEWPORT viewport{};
            viewport.TopLeftX = 0.0f;
            viewport.TopLeftY = 0.0f;
            viewport.Width = static_cast<float>(width);
            viewport.Height = static_cast<float>(height);
            viewport.MinDepth = 0.0f;
            viewport.MaxDepth = 1.0f;

            ID3D11RenderTargetView* targets[] = { renderTargetView };
            ID3D11ShaderResourceView* sourceViews[] = { sourceView };
            ID3D11SamplerState* samplers[] = { m_CopySampler.Get() };

            m_Context->OMSetRenderTargets(1, targets, nullptr);
            m_Context->RSSetViewports(1, &viewport);
            m_Context->IASetInputLayout(nullptr);
            m_Context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_Context->VSSetShader(m_CopyVertexShader.Get(), nullptr, 0);
            m_Context->PSSetShader(m_CopyPixelShader.Get(), nullptr, 0);
            m_Context->PSSetShaderResources(0, 1, sourceViews);
            m_Context->PSSetSamplers(0, 1, samplers);
            m_Context->Draw(3, 0);

            ID3D11ShaderResourceView* nullSourceViews[] = { nullptr };
            ID3D11RenderTargetView* nullTargets[] = { nullptr };
            m_Context->PSSetShaderResources(0, 1, nullSourceViews);
            m_Context->OMSetRenderTargets(1, nullTargets, nullptr);
            return true;
        }

        bool RenderEye(uint32_t eyeIndex, uint32_t frameIndex)
        {
            EyeSwapchain& eye = m_Eyes[eyeIndex];

            XrSwapchainImageAcquireInfo acquireInfo{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
            uint32_t imageIndex = 0;
            XrResult result = m_Xr.xrAcquireSwapchainImage(eye.handle, &acquireInfo, &imageIndex);
            if (!Succeeded(m_Log, "xrAcquireSwapchainImage", result))
                return false;

            XrSwapchainImageWaitInfo waitInfo{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
            waitInfo.timeout = XR_INFINITE_DURATION;
            result = m_Xr.xrWaitSwapchainImage(eye.handle, &waitInfo);
            if (!Succeeded(m_Log, "xrWaitSwapchainImage", result))
                return false;

            bool renderSucceeded = false;
            if (m_Bridge.HasState())
            {
                renderSucceeded = RenderSharedEye(
                    eyeIndex,
                    eye.renderTargetViews[imageIndex].Get(),
                    eye.width,
                    eye.height);
            }
            else
            {
                const float pulse = static_cast<float>((frameIndex % 180) / 179.0);
                const float leftColor[4] = { 0.02f + 0.20f * pulse, 0.05f, 0.85f, 1.0f };
                const float rightColor[4] = { 0.85f, 0.05f + 0.20f * pulse, 0.02f, 1.0f };
                const float* color = (eyeIndex == 0) ? leftColor : rightColor;

                m_Context->ClearRenderTargetView(eye.renderTargetViews[imageIndex].Get(), color);
                renderSucceeded = true;
            }
            m_Context->Flush();

            XrSwapchainImageReleaseInfo releaseInfo{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
            result = m_Xr.xrReleaseSwapchainImage(eye.handle, &releaseInfo);
            if (!Succeeded(m_Log, "xrReleaseSwapchainImage", result))
                return false;

            return renderSucceeded;
        }

        static HANDLE OpenParentProcess(DWORD parentPid)
        {
            return OpenParentProcessHandle(parentPid);
        }

        void Shutdown()
        {
            for (EyeSwapchain& eye : m_Eyes)
            {
                eye.renderTargetViews.clear();
                eye.images.clear();
                if (eye.handle != XR_NULL_HANDLE && m_Xr.xrDestroySwapchain)
                {
                    m_Xr.xrDestroySwapchain(eye.handle);
                    eye.handle = XR_NULL_HANDLE;
                }
            }

            if (m_AppSpace != XR_NULL_HANDLE && m_Xr.xrDestroySpace)
            {
                m_Xr.xrDestroySpace(m_AppSpace);
                m_AppSpace = XR_NULL_HANDLE;
            }

            if (m_Session != XR_NULL_HANDLE && m_Xr.xrDestroySession)
            {
                m_Xr.xrDestroySession(m_Session);
                m_Session = XR_NULL_HANDLE;
            }

            for (GameEyeTexture& eye : m_GameEyes)
                eye = GameEyeTexture{};
            m_CopySampler.Reset();
            m_CopyPixelShader.Reset();
            m_CopyVertexShader.Reset();
            m_Context.Reset();
            m_Device.Reset();

            if (m_Instance != XR_NULL_HANDLE && m_Xr.xrDestroyInstance)
            {
                m_Xr.xrDestroyInstance(m_Instance);
                m_Instance = XR_NULL_HANDLE;
            }

            if (m_Loader)
            {
                FreeLibrary(m_Loader);
                m_Loader = nullptr;
            }

            if (m_ParentProcess)
            {
                CloseHandle(m_ParentProcess);
                m_ParentProcess = nullptr;
            }
        }

        Logger& m_Log;
        BridgeWriter m_Bridge;
        HMODULE m_Loader = nullptr;
        XrDispatch m_Xr{};
        XrInstance m_Instance = XR_NULL_HANDLE;
        XrSystemId m_SystemId = XR_NULL_SYSTEM_ID;
        XrSession m_Session = XR_NULL_HANDLE;
        XrSpace m_AppSpace = XR_NULL_HANDLE;
        XrSessionState m_SessionState = XR_SESSION_STATE_UNKNOWN;
        XrEnvironmentBlendMode m_BlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        bool m_SessionRunning = false;
        ComPtr<ID3D11Device> m_Device;
        ComPtr<ID3D11DeviceContext> m_Context;
        ComPtr<ID3D11VertexShader> m_CopyVertexShader;
        ComPtr<ID3D11PixelShader> m_CopyPixelShader;
        ComPtr<ID3D11SamplerState> m_CopySampler;
        HANDLE m_ParentProcess = nullptr;
        std::vector<XrViewConfigurationView> m_ViewConfigs;
        std::vector<EyeSwapchain> m_Eyes;
        std::array<GameEyeTexture, L4D2VR_OPENXR_EYE_COUNT> m_GameEyes;
    };

#endif
    const std::array<OpenXrInputBridge::BooleanActionDef, 30>& OpenXrInputBridge::BooleanDefs()
    {
        static const std::array<BooleanActionDef, 30> defs =
        {{
            { L4D2VROpenXrActionId::ActivateVR, "activate_vr", "Activate VR" },
            { L4D2VROpenXrActionId::Jump, "jump", "Jump" },
            { L4D2VROpenXrActionId::SecondaryAttack, "secondary_attack", "Secondary Attack" },
            { L4D2VROpenXrActionId::Teleport, "teleport", "Teleport" },
            { L4D2VROpenXrActionId::NextItem, "next_item", "Next Item" },
            { L4D2VROpenXrActionId::PrevItem, "prev_item", "Previous Item" },
            { L4D2VROpenXrActionId::ResetPosition, "reset_position", "Reset Position" },
            { L4D2VROpenXrActionId::Flashlight, "flashlight", "Flashlight" },
            { L4D2VROpenXrActionId::InventoryGripRight, "inventory_grip_right", "Inventory Grip Right" },
            { L4D2VROpenXrActionId::InventoryQuickSwitch, "inventory_quick_switch", "Inventory Quick Switch" },
            { L4D2VROpenXrActionId::SpecialInfectedAutoAimToggle, "special_infected_auto_aim", "Special Infected Auto Aim" },
            { L4D2VROpenXrActionId::SpecialInfectedDodgeToggle, "special_infected_dodge", "Special Infected Dodge" },
            { L4D2VROpenXrActionId::LedgeGuardToggle, "ledge_guard", "Ledge Guard" },
            { L4D2VROpenXrActionId::EffectiveAttackRangeAutoFireToggle, "effective_range_auto_fire", "Effective Range Auto Fire" },
            { L4D2VROpenXrActionId::SpeechToText, "speech_to_text", "Speech To Text" },
            { L4D2VROpenXrActionId::MenuSelect, "menu_select", "Menu Select" },
            { L4D2VROpenXrActionId::MenuBack, "menu_back", "Menu Back" },
            { L4D2VROpenXrActionId::MenuUp, "menu_up", "Menu Up" },
            { L4D2VROpenXrActionId::MenuDown, "menu_down", "Menu Down" },
            { L4D2VROpenXrActionId::MenuLeft, "menu_left", "Menu Left" },
            { L4D2VROpenXrActionId::MenuRight, "menu_right", "Menu Right" },
            { L4D2VROpenXrActionId::Spray, "spray", "Spray" },
            { L4D2VROpenXrActionId::Scoreboard, "scoreboard", "Scoreboard" },
            { L4D2VROpenXrActionId::ShowHUD, "show_hud", "Show HUD" },
            { L4D2VROpenXrActionId::Pause, "pause", "Pause" },
            { L4D2VROpenXrActionId::NonVRServerMovementAngleToggle, "nonvr_server_movement_angle", "Non-VR Server Movement Angle" },
            { L4D2VROpenXrActionId::ScopeToggle, "scope_toggle", "Scope Toggle" },
            { L4D2VROpenXrActionId::FriendlyFireBlockToggle, "friendly_fire_block", "Friendly Fire Block" },
            { L4D2VROpenXrActionId::CustomAction1, "custom_action_1", "Custom Action 1" },
            { L4D2VROpenXrActionId::CustomAction2, "custom_action_2", "Custom Action 2" },
        }};
        return defs;
    }

    const std::array<OpenXrInputBridge::BooleanActionDef, 4>& OpenXrInputBridge::ExtraBooleanDefs()
    {
        static const std::array<BooleanActionDef, 4> defs =
        {{
            { L4D2VROpenXrActionId::CustomAction3, "custom_action_3", "Custom Action 3" },
            { L4D2VROpenXrActionId::CustomAction4, "custom_action_4", "Custom Action 4" },
            { L4D2VROpenXrActionId::CustomAction5, "custom_action_5", "Custom Action 5" },
            // Face-button reload (A). Left grip is not Reload.
            { L4D2VROpenXrActionId::Reload, "reload_button", "Reload Button" },
        }};
        return defs;
    }

    const std::array<OpenXrInputBridge::FloatDigitalActionDef, 5>& OpenXrInputBridge::FloatDigitalDefs()
    {
        static const std::array<FloatDigitalActionDef, 5> defs =
        {{
            { L4D2VROpenXrActionId::PrimaryAttack, "primary_attack", "Primary Attack", 0.45f },
            { L4D2VROpenXrActionId::Use, "use", "Use", 0.45f },
            { L4D2VROpenXrActionId::Reload, "reload", "Reload", 0.45f },
            { L4D2VROpenXrActionId::Flashlight, "flashlight_value", "Flashlight Grip", 0.55f },
            { L4D2VROpenXrActionId::InventoryGripLeft, "inventory_grip_left", "Inventory Grip Left", 0.35f },
        }};
        return defs;
    }

    const std::array<OpenXrInputBridge::AnalogActionDef, 2>& OpenXrInputBridge::AnalogDefs()
    {
        static const std::array<AnalogActionDef, 2> defs =
        {{
            { L4D2VROpenXrActionId::Walk, "walk", "Walk" },
            { L4D2VROpenXrActionId::Turn, "turn", "Turn" },
        }};
        return defs;
    }

    bool OpenXrInputBridge::Path(const char* text, XrPath& out, Logger& log)
    {
        const XrResult result = m_Xr->xrStringToPath(m_Instance, text, &out);
        if (XR_FAILED(result))
        {
            log.Print("xrStringToPath(%s) failed: %s (%d)", text, XrResultName(result), static_cast<int>(result));
            out = XR_NULL_PATH;
            return false;
        }
        return true;
    }

    bool OpenXrInputBridge::TryPath(const char* text, XrPath& out)
    {
        const XrResult result = m_Xr->xrStringToPath(m_Instance, text, &out);
        if (XR_FAILED(result))
        {
            out = XR_NULL_PATH;
            return false;
        }
        return true;
    }

    std::string OpenXrInputBridge::PathToString(XrPath path) const
    {
        if (path == XR_NULL_PATH)
            return "<none>";
        if (!m_Xr || !m_Xr->xrPathToString)
            return "<path-to-string-unavailable>";

        char buffer[XR_MAX_PATH_LENGTH] = {};
        uint32_t count = 0;
        const XrResult result = m_Xr->xrPathToString(m_Instance, path, ARRAYSIZE(buffer), &count, buffer);
        if (XR_FAILED(result))
        {
            char fallback[64] = {};
            std::snprintf(fallback, sizeof(fallback), "<path 0x%llX>", static_cast<unsigned long long>(path));
            return fallback;
        }
        return buffer;
    }

    uint32_t OpenXrInputBridge::CurrentControllerFamily() const
    {
        uint32_t family = L4D2VR_OPENXR_CONTROLLER_FAMILY_UNKNOWN;
        for (uint32_t hand = 0; hand < L4D2VR_OPENXR_HAND_COUNT; ++hand)
        {
            const XrPath path = m_LastInteractionProfiles[hand];
            if (path == XR_NULL_PATH || path == static_cast<XrPath>(~0ull))
                continue;
            const uint32_t classified = L4D2VR_ClassifyOpenXrInteractionProfile(PathToString(path).c_str());
            if (classified != L4D2VR_OPENXR_CONTROLLER_FAMILY_UNKNOWN)
                family = classified;
        }
        return family;
    }

    bool OpenXrInputBridge::CreateAction(XrActionSet set, XrActionType type, const char* name, const char* localizedName, XrAction& out, Logger& log)
    {
        XrActionCreateInfo createInfo{ XR_TYPE_ACTION_CREATE_INFO };
        std::snprintf(createInfo.actionName, XR_MAX_ACTION_NAME_SIZE, "%s", name);
        createInfo.actionType = type;
        std::snprintf(createInfo.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "%s", localizedName);
        const XrResult result = m_Xr->xrCreateAction(set, &createInfo, &out);
        if (XR_FAILED(result) || out == XR_NULL_HANDLE)
        {
            log.Print("xrCreateAction(%s) failed: %s (%d)", name, XrResultName(result), static_cast<int>(result));
            return false;
        }
        return true;
    }

    bool OpenXrInputBridge::CreateSubactionAction(XrActionSet set, XrActionType type, const char* name, const char* localizedName, XrAction& out, Logger& log)
    {
        XrActionCreateInfo createInfo{ XR_TYPE_ACTION_CREATE_INFO };
        std::snprintf(createInfo.actionName, XR_MAX_ACTION_NAME_SIZE, "%s", name);
        createInfo.actionType = type;
        createInfo.countSubactionPaths = static_cast<uint32_t>(m_HandPaths.size());
        createInfo.subactionPaths = m_HandPaths.data();
        std::snprintf(createInfo.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "%s", localizedName);
        const XrResult result = m_Xr->xrCreateAction(set, &createInfo, &out);
        if (XR_FAILED(result) || out == XR_NULL_HANDLE)
        {
            log.Print("xrCreateAction(%s) failed: %s (%d)", name, XrResultName(result), static_cast<int>(result));
            return false;
        }
        return true;
    }

    bool OpenXrInputBridge::CreatePoseAction(Logger& log)
    {
        return
            CreateSubactionAction(m_BaseActionSet, XR_ACTION_TYPE_POSE_INPUT, "hand_pose", "Hand Pose", m_HandPoseAction, log) &&
            CreateSubactionAction(m_BaseActionSet, XR_ACTION_TYPE_POSE_INPUT, "aim_pose", "Aim Pose", m_AimPoseAction, log);
    }

    bool OpenXrInputBridge::CreateHapticAction(Logger& log)
    {
        return CreateSubactionAction(m_BaseActionSet, XR_ACTION_TYPE_VIBRATION_OUTPUT, "haptic", "Haptic", m_HapticAction, log);
    }

    bool OpenXrInputBridge::CreateBooleanActions(Logger& log)
    {
        for (const BooleanActionDef& def : BooleanDefs())
        {
            if (!CreateAction(m_MainActionSet, XR_ACTION_TYPE_BOOLEAN_INPUT, def.name, def.localizedName, m_BooleanActions[Index(def.id)], log))
                return false;
        }
        for (const BooleanActionDef& def : ExtraBooleanDefs())
        {
            if (!CreateAction(m_MainActionSet, XR_ACTION_TYPE_BOOLEAN_INPUT, def.name, def.localizedName, m_BooleanActions[Index(def.id)], log))
                return false;
        }
        return true;
    }

    bool OpenXrInputBridge::CreateFloatDigitalActions(Logger& log)
    {
        for (const FloatDigitalActionDef& def : FloatDigitalDefs())
        {
            if (!CreateAction(m_MainActionSet, XR_ACTION_TYPE_FLOAT_INPUT, def.name, def.localizedName, m_FloatDigitalActions[Index(def.id)], log))
                return false;
        }
        return true;
    }

    bool OpenXrInputBridge::CreateAnalogActions(Logger& log)
    {
        for (const AnalogActionDef& def : AnalogDefs())
        {
            if (!CreateAction(m_MainActionSet, XR_ACTION_TYPE_VECTOR2F_INPUT, def.name, def.localizedName, m_AnalogActions[Index(def.id)], log))
                return false;
        }
        return true;
    }

    bool OpenXrInputBridge::CreateRawActions(Logger& log)
    {
        return
            CreateSubactionAction(m_MainActionSet, XR_ACTION_TYPE_FLOAT_INPUT, "raw_trigger", "Raw Trigger", m_RawTrigger, log) &&
            CreateSubactionAction(m_MainActionSet, XR_ACTION_TYPE_FLOAT_INPUT, "raw_grip", "Raw Grip", m_RawGrip, log) &&
            CreateSubactionAction(m_MainActionSet, XR_ACTION_TYPE_VECTOR2F_INPUT, "raw_stick", "Raw Stick", m_RawStick, log) &&
            CreateSubactionAction(m_MainActionSet, XR_ACTION_TYPE_BOOLEAN_INPUT, "raw_face1", "Raw Lower Face Button", m_RawFace1, log) &&
            CreateSubactionAction(m_MainActionSet, XR_ACTION_TYPE_BOOLEAN_INPUT, "raw_face2", "Raw Upper Face Button", m_RawFace2, log) &&
            CreateSubactionAction(m_MainActionSet, XR_ACTION_TYPE_BOOLEAN_INPUT, "raw_stick_click", "Raw Stick Click", m_RawStickClick, log) &&
            CreateSubactionAction(m_MainActionSet, XR_ACTION_TYPE_BOOLEAN_INPUT, "raw_menu", "Raw Menu Button", m_RawMenu, log) &&
            CreateSubactionAction(m_MainActionSet, XR_ACTION_TYPE_BOOLEAN_INPUT, "raw_face3", "Raw Third Face Button", m_RawFace3, log) &&
            CreateSubactionAction(m_MainActionSet, XR_ACTION_TYPE_BOOLEAN_INPUT, "raw_face4", "Raw Fourth Face Button", m_RawFace4, log) &&
            CreateSubactionAction(m_MainActionSet, XR_ACTION_TYPE_BOOLEAN_INPUT, "raw_bumper", "Raw Bumper", m_RawBumper, log);
    }

    namespace
    {
        // Physical layout per interaction profile, for the raw button actions.
        struct RawProfileLayout
        {
            const char* profile;
            const char* stick;      // component name under /input/
            const char* grip;       // squeeze/value, squeeze/click or nullptr
            const char* faceLeft1;  // lower face button, left hand
            const char* faceLeft2;
            const char* faceRight1;
            const char* faceRight2;
            const char* menuLeft;
            const char* menuRight;
            // Steam Frame only: third/fourth face button per hand, bumper.
            const char* faceLeft3 = nullptr;
            const char* faceLeft4 = nullptr;
            const char* faceRight3 = nullptr;
            const char* faceRight4 = nullptr;
            const char* bumper = nullptr;
            const char* gripAlt = nullptr; // second grip name tried (one of the two is dropped)
        };

        const RawProfileLayout kRawProfileLayouts[] =
        {
            { "/interaction_profiles/oculus/touch_controller", "thumbstick", "squeeze/value", "x", "y", "a", "b", "menu", nullptr },
            { "/interaction_profiles/facebook/touch_controller_pro", "thumbstick", "squeeze/value", "x", "y", "a", "b", "menu", nullptr },
            { "/interaction_profiles/meta/touch_controller_plus", "thumbstick", "squeeze/value", "x", "y", "a", "b", "menu", nullptr },
            { "/interaction_profiles/bytedance/pico4_controller", "thumbstick", "squeeze/value", "x", "y", "a", "b", "menu", nullptr },
            { "/interaction_profiles/hp/mixed_reality_controller", "thumbstick", "squeeze/value", "x", "y", "a", "b", "menu", "menu" },
            { "/interaction_profiles/valve/index_controller", "thumbstick", "squeeze/value", "a", "b", "a", "b", "system", "system" },
            { "/interaction_profiles/htc/vive_cosmos_controller", "joystick", "squeeze/click", "x", "y", "a", "b", "menu", nullptr },
            { "/interaction_profiles/htc/vive_focus3_controller", "thumbstick", "squeeze/click", "x", "y", "a", "b", "menu", nullptr },
            { "/interaction_profiles/microsoft/motion_controller", "thumbstick", "squeeze/click", nullptr, nullptr, nullptr, nullptr, "menu", "menu" },
            { "/interaction_profiles/htc/vive_controller", "trackpad", "squeeze/click", nullptr, nullptr, nullptr, nullptr, "menu", "menu" },
            // Steam Frame: left D-pad down/right/left/up mirrors right A/B/X/Y
            // (SteamVR frame_controller_profile.json mirror_mappings); View = left menu.
            // The extension is not in the public registry yet: component names
            // follow SteamVR's paths, SuggestProfile drops any it rejects.
            { "/interaction_profiles/valve/frame_controller", "thumbstick", "squeeze/value",
              "dpad_down", "dpad_right", "a", "b", "view", "menu",
              "dpad_left", "dpad_up", "x", "y", "bumper", "grip/value" },
        };

        const RawProfileLayout* FindRawProfileLayout(const char* profilePath)
        {
            if (!profilePath)
                return nullptr;
            for (const RawProfileLayout& l : kRawProfileLayouts)
                if (std::strcmp(l.profile, profilePath) == 0)
                    return &l;
            return nullptr;
        }
    }

    void OpenXrInputBridge::AddRawBindings(std::vector<XrActionSuggestedBinding>& b, const char* profilePath)
    {
        if (!m_RawReady)
            return;
        const RawProfileLayout* l = FindRawProfileLayout(profilePath);
        if (!l)
            return;
        const char* hands[2] = { "/user/hand/left/input/", "/user/hand/right/input/" };
        for (int h = 0; h < 2; ++h)
        {
            const std::string base = hands[h];
            AddBinding(b, m_RawTrigger, (base + "trigger/value").c_str());
            if (l->grip)
                AddBinding(b, m_RawGrip, (base + l->grip).c_str());
            if (l->gripAlt)
                AddBinding(b, m_RawGrip, (base + l->gripAlt).c_str());
            AddBinding(b, m_RawStick, (base + l->stick).c_str());
            AddBinding(b, m_RawStickClick, (base + l->stick + "/click").c_str());
            const char* f1 = h == 0 ? l->faceLeft1 : l->faceRight1;
            const char* f2 = h == 0 ? l->faceLeft2 : l->faceRight2;
            const char* menu = h == 0 ? l->menuLeft : l->menuRight;
            if (f1)
                AddBinding(b, m_RawFace1, (base + f1 + "/click").c_str());
            if (f2)
                AddBinding(b, m_RawFace2, (base + f2 + "/click").c_str());
            if (menu)
                AddBinding(b, m_RawMenu, (base + menu + "/click").c_str());
            const char* f3 = h == 0 ? l->faceLeft3 : l->faceRight3;
            const char* f4 = h == 0 ? l->faceLeft4 : l->faceRight4;
            if (f3)
                AddBinding(b, m_RawFace3, (base + f3 + "/click").c_str());
            if (f4)
                AddBinding(b, m_RawFace4, (base + f4 + "/click").c_str());
            if (l->bumper)
                AddBinding(b, m_RawBumper, (base + l->bumper + "/click").c_str());
        }
    }

    uint32_t OpenXrInputBridge::RawPresentBits(uint32_t hand) const
    {
        const XrPath path = m_LastInteractionProfiles[hand];
        if (path == XR_NULL_PATH || path == static_cast<XrPath>(~0ull))
            return 0;
        const RawProfileLayout* l = FindRawProfileLayout(PathToString(path).c_str());
        if (!l)
            return 0;
        uint32_t bits = L4D2VR_RAW_BUTTON_STICK_CLICK_PRESENT;
        if (l->grip)
            bits |= L4D2VR_RAW_BUTTON_GRIP_PRESENT;
        if (hand == L4D2VR_OPENXR_HAND_LEFT ? l->faceLeft1 != nullptr : l->faceRight1 != nullptr)
            bits |= L4D2VR_RAW_BUTTON_FACE1_PRESENT;
        if (hand == L4D2VR_OPENXR_HAND_LEFT ? l->faceLeft2 != nullptr : l->faceRight2 != nullptr)
            bits |= L4D2VR_RAW_BUTTON_FACE2_PRESENT;
        if (hand == L4D2VR_OPENXR_HAND_LEFT ? l->faceLeft3 != nullptr : l->faceRight3 != nullptr)
            bits |= L4D2VR_RAW_BUTTON_FACE3_PRESENT;
        if (hand == L4D2VR_OPENXR_HAND_LEFT ? l->faceLeft4 != nullptr : l->faceRight4 != nullptr)
            bits |= L4D2VR_RAW_BUTTON_FACE4_PRESENT;
        if (l->bumper)
            bits |= L4D2VR_RAW_BUTTON_BUMPER_PRESENT;
        return bits;
    }

    void OpenXrInputBridge::ReadRawHands(L4D2VROpenXrInputStateDesc& outState)
    {
        std::snprintf(outState.systemName, sizeof(outState.systemName), "%s", m_SystemName);
        if (!m_RawReady)
            return;
        for (uint32_t hand = 0; hand < L4D2VR_OPENXR_HAND_COUNT; ++hand)
        {
            L4D2VROpenXrRawHandDesc& raw = outState.rawHands[hand];
            XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
            getInfo.subactionPath = m_HandPaths[hand];
            bool any = false;
            auto readFloat = [&](XrAction a, float& out)
            {
                getInfo.action = a;
                XrActionStateFloat st{ XR_TYPE_ACTION_STATE_FLOAT };
                if (XR_SUCCEEDED(m_Xr->xrGetActionStateFloat(m_Session, &getInfo, &st)) && st.isActive)
                {
                    out = std::clamp(st.currentState, 0.0f, 1.0f);
                    any = true;
                }
            };
            auto readBool = [&](XrAction a, uint32_t bit)
            {
                getInfo.action = a;
                XrActionStateBoolean st{ XR_TYPE_ACTION_STATE_BOOLEAN };
                if (XR_SUCCEEDED(m_Xr->xrGetActionStateBoolean(m_Session, &getInfo, &st)) && st.isActive)
                {
                    any = true;
                    if (st.currentState)
                        raw.buttons |= bit;
                }
            };
            readFloat(m_RawTrigger, raw.trigger);
            readFloat(m_RawGrip, raw.grip);
            {
                getInfo.action = m_RawStick;
                XrActionStateVector2f st{ XR_TYPE_ACTION_STATE_VECTOR2F };
                if (XR_SUCCEEDED(m_Xr->xrGetActionStateVector2f(m_Session, &getInfo, &st)) && st.isActive)
                {
                    raw.stick[0] = st.currentState.x;
                    raw.stick[1] = st.currentState.y;
                    any = true;
                }
            }
            readBool(m_RawFace1, L4D2VR_RAW_BUTTON_FACE1);
            readBool(m_RawFace2, L4D2VR_RAW_BUTTON_FACE2);
            readBool(m_RawStickClick, L4D2VR_RAW_BUTTON_STICK_CLICK);
            readBool(m_RawMenu, L4D2VR_RAW_BUTTON_MENU);
            readBool(m_RawFace3, L4D2VR_RAW_BUTTON_FACE3);
            readBool(m_RawFace4, L4D2VR_RAW_BUTTON_FACE4);
            readBool(m_RawBumper, L4D2VR_RAW_BUTTON_BUMPER);
            raw.buttons |= RawPresentBits(hand);
            raw.valid = any ? 1u : 0u;
        }
    }

    bool OpenXrInputBridge::InitializeInstance(XrDispatch& xr, XrInstance instance, Logger& log)
    {
        m_Xr = &xr;
        m_Instance = instance;

        if (!Path("/user/hand/left", m_HandPaths[L4D2VR_OPENXR_HAND_LEFT], log) ||
            !Path("/user/hand/right", m_HandPaths[L4D2VR_OPENXR_HAND_RIGHT], log))
        {
            return false;
        }

        XrActionSetCreateInfo mainSetInfo{ XR_TYPE_ACTION_SET_CREATE_INFO };
        std::snprintf(mainSetInfo.actionSetName, XR_MAX_ACTION_SET_NAME_SIZE, "main");
        std::snprintf(mainSetInfo.localizedActionSetName, XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE, "Main");
        mainSetInfo.priority = 0;
        if (!Succeeded(log, "xrCreateActionSet(main)", xr.xrCreateActionSet(instance, &mainSetInfo, &m_MainActionSet)))
            return false;

        XrActionSetCreateInfo baseSetInfo{ XR_TYPE_ACTION_SET_CREATE_INFO };
        std::snprintf(baseSetInfo.actionSetName, XR_MAX_ACTION_SET_NAME_SIZE, "base");
        std::snprintf(baseSetInfo.localizedActionSetName, XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE, "Base");
        baseSetInfo.priority = 1;
        if (!Succeeded(log, "xrCreateActionSet(base)", xr.xrCreateActionSet(instance, &baseSetInfo, &m_BaseActionSet)))
            return false;

        if (!CreatePoseAction(log) ||
            !CreateHapticAction(log) ||
            !CreateBooleanActions(log) ||
            !CreateFloatDigitalActions(log) ||
            !CreateAnalogActions(log))
        {
            return false;
        }
        m_RawReady = CreateRawActions(log);
        log.Print("Raw button actions %s", m_RawReady ? "ready" : "unavailable (legacy layout only)");

        SuggestBindings(log);
        if (m_EyeGazeEnabled)
        {
            XrActionCreateInfo gazeInfo{ XR_TYPE_ACTION_CREATE_INFO };
            std::snprintf(gazeInfo.actionName, XR_MAX_ACTION_NAME_SIZE, "eye_gaze");
            gazeInfo.actionType = XR_ACTION_TYPE_POSE_INPUT;
            std::snprintf(gazeInfo.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "Eye Gaze");
            if (Succeeded(log, "xrCreateAction(eye_gaze)", xr.xrCreateAction(m_BaseActionSet, &gazeInfo, &m_EyeGazeAction)))
            {
                std::vector<XrActionSuggestedBinding> b;
                AddBinding(b, m_EyeGazeAction, "/user/eyes_ext/input/gaze_ext/pose");
                XrPath profile = XR_NULL_PATH;
                if (TryPath("/interaction_profiles/ext/eye_gaze_interaction", profile))
                {
                    const XrResult r = SuggestProfileOnce(profile, b);
                    log.Print("gaze: suggest eye_gaze_interaction binding %s (%d)", XrResultName(r), static_cast<int>(r));
                }
            }
        }
        return true;
    }

    void OpenXrInputBridge::AddBinding(std::vector<XrActionSuggestedBinding>& bindings, XrAction action, const char* bindingPath)
    {
        if (action == XR_NULL_HANDLE || !bindingPath || !bindingPath[0])
            return;

        XrPath path = XR_NULL_PATH;
        if (TryPath(bindingPath, path))
            bindings.push_back(XrActionSuggestedBinding{ action, path });
    }

    XrResult OpenXrInputBridge::SuggestProfileOnce(
        XrPath profile,
        const std::vector<XrActionSuggestedBinding>& bindings)
    {
        if (bindings.empty())
            return XR_ERROR_VALIDATION_FAILURE;

        XrInteractionProfileSuggestedBinding suggested{ XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
        suggested.interactionProfile = profile;
        suggested.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
        suggested.suggestedBindings = bindings.data();
        return m_Xr->xrSuggestInteractionProfileBindings(m_Instance, &suggested);
    }

    void OpenXrInputBridge::SuggestProfile(Logger& log, const char* profilePath, const std::vector<XrActionSuggestedBinding>& legacyBindings)
    {
        if (legacyBindings.empty())
            return;
        // Every suggest for a profile replaces the previous one, so the raw
        // button bindings go into each call.
        std::vector<XrActionSuggestedBinding> bindings = legacyBindings;
        AddRawBindings(bindings, profilePath);

        XrPath profile = XR_NULL_PATH;
        if (!TryPath(profilePath, profile))
            return;

        XrResult result = SuggestProfileOnce(profile, bindings);
        if (!XR_FAILED(result))
        {
            log.Print(
                "xrSuggestInteractionProfileBindings(%s) ok count=%u",
                profilePath,
                static_cast<uint32_t>(bindings.size()));
            return;
        }

        log.Print(
            "xrSuggestInteractionProfileBindings(%s) failed/nonfatal: %s (%d); retrying without unsupported paths",
            profilePath,
            XrResultName(result),
            static_cast<int>(result));

        // One invalid component (Quest menu, Pico squeeze, etc.) fails the
        // whole suggest. Rebuild a valid subset so Pause on Y still applies.
        std::vector<XrActionSuggestedBinding> accepted;
        accepted.reserve(bindings.size());
        uint32_t dropped = 0;
        for (const XrActionSuggestedBinding& binding : bindings)
        {
            std::vector<XrActionSuggestedBinding> trial = accepted;
            trial.push_back(binding);
            result = SuggestProfileOnce(profile, trial);
            if (XR_FAILED(result))
            {
                ++dropped;
                if (accepted.empty())
                {
                    log.Print(
                        "xrSuggestInteractionProfileBindings(%s) profile unsupported; skip",
                        profilePath);
                    return;
                }
                continue;
            }
            accepted.swap(trial);
        }

        if (accepted.empty())
        {
            log.Print("xrSuggestInteractionProfileBindings(%s) no valid paths", profilePath);
            return;
        }

        log.Print(
            "xrSuggestInteractionProfileBindings(%s) ok count=%u dropped=%u",
            profilePath,
            static_cast<uint32_t>(accepted.size()),
            dropped);
    }

    void OpenXrInputBridge::AddPoseAndHapticBindings(std::vector<XrActionSuggestedBinding>& b)
    {
        AddBinding(b, m_HandPoseAction, "/user/hand/left/input/grip/pose");
        AddBinding(b, m_HandPoseAction, "/user/hand/right/input/grip/pose");
        AddBinding(b, m_AimPoseAction, "/user/hand/left/input/aim/pose");
        AddBinding(b, m_AimPoseAction, "/user/hand/right/input/aim/pose");
        AddBinding(b, m_HapticAction, "/user/hand/left/output/haptic");
        AddBinding(b, m_HapticAction, "/user/hand/right/output/haptic");
    }

    void OpenXrInputBridge::AddStickAndTriggerBindings(
        std::vector<XrActionSuggestedBinding>& b,
        const char* stickName)
    {
        const std::string leftStick = std::string("/user/hand/left/input/") + stickName;
        const std::string rightStick = std::string("/user/hand/right/input/") + stickName;

        AddBinding(b, m_AnalogActions[Index(L4D2VROpenXrActionId::Walk)], leftStick.c_str());
        AddBinding(b, m_AnalogActions[Index(L4D2VROpenXrActionId::Turn)], rightStick.c_str());
        // Black Mesa G2/Touch (bindings_hpmotioncontroller.json), not L4D2VR's
        // left-click recenter / right-click flashlight.
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::CustomAction1)], (leftStick + "/click").c_str());
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::ResetPosition)], (rightStick + "/click").c_str());
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::InventoryQuickSwitch)], (rightStick + "/click").c_str());

        AddBinding(b, m_FloatDigitalActions[Index(L4D2VROpenXrActionId::PrimaryAttack)], "/user/hand/right/input/trigger/value");
        AddBinding(b, m_FloatDigitalActions[Index(L4D2VROpenXrActionId::Use)], "/user/hand/left/input/trigger/value");
    }

    void OpenXrInputBridge::AddGripValueBindings(
        std::vector<XrActionSuggestedBinding>& b,
        const char* gripValueName)
    {
        const std::string leftGripValue = std::string("/user/hand/left/input/") + gripValueName;
        const std::string rightGripValue = std::string("/user/hand/right/input/") + gripValueName;
        AddBinding(b, m_FloatDigitalActions[Index(L4D2VROpenXrActionId::InventoryGripLeft)], leftGripValue.c_str());
        AddBinding(b, m_FloatDigitalActions[Index(L4D2VROpenXrActionId::Flashlight)], rightGripValue.c_str());
    }

    void OpenXrInputBridge::AddTouchFaceButtonBindings(std::vector<XrActionSuggestedBinding>& b)
    {
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::SecondaryAttack)], "/user/hand/right/input/b/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Reload)], "/user/hand/right/input/a/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::MenuSelect)], "/user/hand/right/input/a/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::MenuBack)], "/user/hand/right/input/b/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::PrevItem)], "/user/hand/left/input/x/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Pause)], "/user/hand/left/input/y/click");
        // Quest OS often swallows menu. Pico uses system. Keep both as extras;
        // SuggestProfile drops any path the active profile does not expose.
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Pause)], "/user/hand/left/input/system/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Pause)], "/user/hand/left/input/menu/click");
    }

    void OpenXrInputBridge::AddIndexFaceButtonBindings(std::vector<XrActionSuggestedBinding>& b)
    {
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::SecondaryAttack)], "/user/hand/right/input/b/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Reload)], "/user/hand/right/input/a/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::MenuSelect)], "/user/hand/right/input/a/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::MenuBack)], "/user/hand/right/input/b/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Scoreboard)], "/user/hand/left/input/a/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Pause)], "/user/hand/left/input/b/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Pause)], "/user/hand/left/input/system/click");
    }

    void OpenXrInputBridge::AddFrameFaceButtonBindings(std::vector<XrActionSuggestedBinding>& b)
    {
        // Touch layout on the Frame's diamonds: right A/B as on Touch, left
        // D-pad down / up where Touch has X / Y, View = Pause. Bumpers, right
        // X/Y and D-pad left/right stay free for the CONTROLS tab (raw inputs).
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::SecondaryAttack)], "/user/hand/right/input/b/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Reload)], "/user/hand/right/input/a/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::MenuSelect)], "/user/hand/right/input/a/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::MenuBack)], "/user/hand/right/input/b/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::PrevItem)], "/user/hand/left/input/dpad_down/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Pause)], "/user/hand/left/input/dpad_up/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Pause)], "/user/hand/left/input/view/click");
    }

    void OpenXrInputBridge::AddMenuButtonBindings(std::vector<XrActionSuggestedBinding>& b)
    {
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::ActivateVR)], "/user/hand/right/input/menu/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::MenuSelect)], "/user/hand/right/input/menu/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::MenuBack)], "/user/hand/left/input/menu/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Pause)], "/user/hand/left/input/y/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Pause)], "/user/hand/left/input/system/click");
        AddBinding(b, m_BooleanActions[Index(L4D2VROpenXrActionId::Pause)], "/user/hand/left/input/menu/click");
    }

    void OpenXrInputBridge::SuggestBindings(Logger& log)
    {
        const char* poseProfiles[] =
        {
            "/interaction_profiles/oculus/touch_controller",
            "/interaction_profiles/facebook/touch_controller_pro",
            "/interaction_profiles/meta/touch_controller_plus",
            "/interaction_profiles/valve/index_controller",
            "/interaction_profiles/microsoft/motion_controller",
            "/interaction_profiles/hp/mixed_reality_controller",
            "/interaction_profiles/htc/vive_cosmos_controller",
            "/interaction_profiles/htc/vive_focus3_controller",
            "/interaction_profiles/htc/vive_controller",
            "/interaction_profiles/bytedance/pico4_controller",
            "/interaction_profiles/valve/frame_controller",
            "/interaction_profiles/khr/simple_controller",
        };

        for (const char* profile : poseProfiles)
        {
            std::vector<XrActionSuggestedBinding> b;
            AddPoseAndHapticBindings(b);
            SuggestProfile(log, profile, b);
        }

        const char* touchLikeProfiles[] =
        {
            "/interaction_profiles/oculus/touch_controller",
            "/interaction_profiles/facebook/touch_controller_pro",
            "/interaction_profiles/meta/touch_controller_plus",
            "/interaction_profiles/bytedance/pico4_controller",
            "/interaction_profiles/hp/mixed_reality_controller",
        };
        for (const char* profile : touchLikeProfiles)
        {
            std::vector<XrActionSuggestedBinding> b;
            AddPoseAndHapticBindings(b);
            AddStickAndTriggerBindings(b, "thumbstick");
            AddGripValueBindings(b, "squeeze/value");
            AddTouchFaceButtonBindings(b);
            SuggestProfile(log, profile, b);
        }

        {
            std::vector<XrActionSuggestedBinding> b;
            AddPoseAndHapticBindings(b);
            AddStickAndTriggerBindings(b, "thumbstick");
            AddGripValueBindings(b, "squeeze/value");
            AddIndexFaceButtonBindings(b);
            SuggestProfile(log, "/interaction_profiles/valve/index_controller", b);
        }
        {
            // Native Steam Frame profile: without it SteamVR falls back to its
            // Touch emulation, which folds bumper into trigger, right X/Y into B
            // and the whole D-pad into X/Y (upstream issue #20).
            std::vector<XrActionSuggestedBinding> b;
            AddPoseAndHapticBindings(b);
            AddStickAndTriggerBindings(b, "thumbstick");
            AddGripValueBindings(b, "squeeze/value");
            AddGripValueBindings(b, "grip/value");
            AddFrameFaceButtonBindings(b);
            SuggestProfile(log, "/interaction_profiles/valve/frame_controller", b);
        }
        {
            std::vector<XrActionSuggestedBinding> b;
            AddPoseAndHapticBindings(b);
            AddStickAndTriggerBindings(b, "thumbstick");
            // microsoft/motion_controller has squeeze/click, not squeeze/value.
            // Adding squeeze/value fails the whole profile with PATH_UNSUPPORTED.
            AddMenuButtonBindings(b);
            SuggestProfile(log, "/interaction_profiles/microsoft/motion_controller", b);
        }
        {
            std::vector<XrActionSuggestedBinding> b;
            AddPoseAndHapticBindings(b);
            AddStickAndTriggerBindings(b, "joystick");
            AddGripValueBindings(b, "grip/value");
            AddMenuButtonBindings(b);
            SuggestProfile(log, "/interaction_profiles/htc/vive_cosmos_controller", b);
            SuggestProfile(log, "/interaction_profiles/htc/vive_focus3_controller", b);
        }
        {
            std::vector<XrActionSuggestedBinding> b;
            AddPoseAndHapticBindings(b);
            AddStickAndTriggerBindings(b, "trackpad");
            AddMenuButtonBindings(b);
            SuggestProfile(log, "/interaction_profiles/htc/vive_controller", b);
        }
        {
            std::vector<XrActionSuggestedBinding> b;
            AddPoseAndHapticBindings(b);
            AddMenuButtonBindings(b);
            SuggestProfile(log, "/interaction_profiles/khr/simple_controller", b);
        }
    }

    void OpenXrInputBridge::LogCurrentInteractionProfiles(Logger& log)
    {
        if (!m_Xr || !m_Xr->xrGetCurrentInteractionProfile || m_Session == XR_NULL_HANDLE)
            return;

        for (uint32_t hand = 0; hand < L4D2VR_OPENXR_HAND_COUNT; ++hand)
        {
            XrInteractionProfileState state{ XR_TYPE_INTERACTION_PROFILE_STATE };
            const XrResult result = m_Xr->xrGetCurrentInteractionProfile(m_Session, m_HandPaths[hand], &state);
            if (XR_FAILED(result))
                continue;

            if (state.interactionProfile != m_LastInteractionProfiles[hand])
            {
                m_LastInteractionProfiles[hand] = state.interactionProfile;
                log.Print(
                    "OpenXR current interaction profile %s: %s",
                    hand == L4D2VR_OPENXR_HAND_LEFT ? "left" : "right",
                    PathToString(state.interactionProfile).c_str());
            }
        }
    }

    bool OpenXrInputBridge::InitializeSession(XrSession session, XrSpace appSpace, bool handTrackingEnabled, Logger& log)
    {
        if (!m_Xr || session == XR_NULL_HANDLE || appSpace == XR_NULL_HANDLE)
            return false;

        m_Session = session;
        m_AppSpace = appSpace;
        m_LastInteractionProfiles.fill(static_cast<XrPath>(~0ull));
        m_PoseInactiveLogged.fill(false);
        m_AimPoseInactiveLogged.fill(false);

        for (uint32_t hand = 0; hand < L4D2VR_OPENXR_HAND_COUNT; ++hand)
        {
            XrActionSpaceCreateInfo spaceInfo{ XR_TYPE_ACTION_SPACE_CREATE_INFO };
            spaceInfo.action = m_HandPoseAction;
            spaceInfo.subactionPath = m_HandPaths[hand];
            spaceInfo.poseInActionSpace.orientation.w = 1.0f;
            if (!Succeeded(log, "xrCreateActionSpace(hand_pose)", m_Xr->xrCreateActionSpace(session, &spaceInfo, &m_HandSpaces[hand])))
                return false;

            spaceInfo.action = m_AimPoseAction;
            if (!Succeeded(log, "xrCreateActionSpace(aim_pose)", m_Xr->xrCreateActionSpace(session, &spaceInfo, &m_AimSpaces[hand])))
                return false;
        }

        if (m_EyeGazeAction != XR_NULL_HANDLE)
        {
            XrActionSpaceCreateInfo gazeSpaceInfo{ XR_TYPE_ACTION_SPACE_CREATE_INFO };
            gazeSpaceInfo.action = m_EyeGazeAction;
            gazeSpaceInfo.poseInActionSpace.orientation.w = 1.0f;
            Succeeded(log, "xrCreateActionSpace(eye_gaze)", m_Xr->xrCreateActionSpace(session, &gazeSpaceInfo, &m_EyeGazeSpace));
            XrReferenceSpaceCreateInfo viewInfo{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
            viewInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
            viewInfo.poseInReferenceSpace.orientation.w = 1.0f;
            if (m_Xr->xrCreateReferenceSpace)
                Succeeded(log, "xrCreateReferenceSpace(VIEW, gaze)", m_Xr->xrCreateReferenceSpace(session, &viewInfo, &m_ViewSpace));
        }

        const XrActionSet actionSets[] = { m_MainActionSet, m_BaseActionSet };
        XrSessionActionSetsAttachInfo attachInfo{ XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
        attachInfo.countActionSets = ARRAYSIZE(actionSets);
        attachInfo.actionSets = actionSets;
        if (!Succeeded(log, "xrAttachSessionActionSets", m_Xr->xrAttachSessionActionSets(session, &attachInfo)))
            return false;

        m_FeatureFlags = L4D2VR_OPENXR_INPUT_FEATURE_CONTROLLERS | L4D2VR_OPENXR_INPUT_FEATURE_HAPTICS;
        if (handTrackingEnabled && m_Xr->xrCreateHandTrackerEXT && m_Xr->xrLocateHandJointsEXT)
        {
            for (uint32_t hand = 0; hand < L4D2VR_OPENXR_HAND_COUNT; ++hand)
            {
                XrHandTrackerCreateInfoEXT createInfo{ XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT };
                createInfo.hand = (hand == L4D2VR_OPENXR_HAND_LEFT) ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
                createInfo.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
                const XrResult result = m_Xr->xrCreateHandTrackerEXT(session, &createInfo, &m_HandTrackers[hand]);
                if (XR_FAILED(result))
                {
                    m_HandTrackers[hand] = XR_NULL_HANDLE;
                    log.Print("xrCreateHandTrackerEXT(%s) failed: %s (%d)",
                        hand == L4D2VR_OPENXR_HAND_LEFT ? "left" : "right",
                        XrResultName(result),
                        static_cast<int>(result));
                }
            }

            if (m_HandTrackers[L4D2VR_OPENXR_HAND_LEFT] != XR_NULL_HANDLE ||
                m_HandTrackers[L4D2VR_OPENXR_HAND_RIGHT] != XR_NULL_HANDLE)
            {
                m_FeatureFlags |= L4D2VR_OPENXR_INPUT_FEATURE_HAND_TRACKING;
            }
        }

        m_SessionInitialized = true;
        log.Print("OpenXR input initialized features=0x%X", m_FeatureFlags);
        return true;
    }

    void OpenXrInputBridge::Shutdown()
    {
        if (m_Xr)
        {
            for (XrHandTrackerEXT& tracker : m_HandTrackers)
            {
                if (tracker != XR_NULL_HANDLE && m_Xr->xrDestroyHandTrackerEXT)
                {
                    m_Xr->xrDestroyHandTrackerEXT(tracker);
                    tracker = XR_NULL_HANDLE;
                }
            }
            for (XrSpace& space : m_HandSpaces)
            {
                if (space != XR_NULL_HANDLE && m_Xr->xrDestroySpace)
                {
                    m_Xr->xrDestroySpace(space);
                    space = XR_NULL_HANDLE;
                }
            }
            for (XrSpace& space : m_AimSpaces)
            {
                if (space != XR_NULL_HANDLE && m_Xr->xrDestroySpace)
                {
                    m_Xr->xrDestroySpace(space);
                    space = XR_NULL_HANDLE;
                }
            }
            DestroyAction(m_HandPoseAction);
            DestroyAction(m_AimPoseAction);
            DestroyAction(m_HapticAction);
            DestroyAction(m_RawTrigger);
            DestroyAction(m_RawGrip);
            DestroyAction(m_RawStick);
            DestroyAction(m_RawFace1);
            DestroyAction(m_RawFace2);
            DestroyAction(m_RawStickClick);
            DestroyAction(m_RawMenu);
            DestroyAction(m_RawFace3);
            DestroyAction(m_RawFace4);
            DestroyAction(m_RawBumper);
            m_RawReady = false;
            for (XrAction& action : m_BooleanActions)
                DestroyAction(action);
            for (XrAction& action : m_FloatDigitalActions)
                DestroyAction(action);
            for (XrAction& action : m_AnalogActions)
                DestroyAction(action);
            if (m_BaseActionSet != XR_NULL_HANDLE && m_Xr->xrDestroyActionSet)
            {
                m_Xr->xrDestroyActionSet(m_BaseActionSet);
                m_BaseActionSet = XR_NULL_HANDLE;
            }
            if (m_MainActionSet != XR_NULL_HANDLE && m_Xr->xrDestroyActionSet)
            {
                m_Xr->xrDestroyActionSet(m_MainActionSet);
                m_MainActionSet = XR_NULL_HANDLE;
            }
        }

        m_SessionInitialized = false;
        m_Xr = nullptr;
        m_Instance = XR_NULL_HANDLE;
        m_Session = XR_NULL_HANDLE;
        m_AppSpace = XR_NULL_HANDLE;
        m_LastInteractionProfiles.fill(XR_NULL_PATH);
        m_PoseInactiveLogged.fill(false);
    }

    void OpenXrInputBridge::DestroyAction(XrAction& action)
    {
        if (action != XR_NULL_HANDLE && m_Xr && m_Xr->xrDestroyAction)
        {
            m_Xr->xrDestroyAction(action);
            action = XR_NULL_HANDLE;
        }
    }

    void OpenXrInputBridge::ReadEyeGaze(XrTime displayTime, bool focused, L4D2VROpenXrEyeGazeDesc& gaze, Logger& log)
    {
        gaze = {};
        gaze.publishTickMs = GetTickCount64();
        gaze.focused = focused ? 1u : 0u;
        if (m_EyeGazeSpace == XR_NULL_HANDLE || m_ViewSpace == XR_NULL_HANDLE)
            return;
        static ULONGLONG s_lastMs;
        static uint32_t s_frames, s_tracked;
        ++s_frames;
        XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
        getInfo.action = m_EyeGazeAction;
        XrActionStatePose poseState{ XR_TYPE_ACTION_STATE_POSE };
        const XrResult stateResult = m_Xr->xrGetActionStatePose(m_Session, &getInfo, &poseState);
        XrEyeGazeSampleTimeEXT sampleTime{ XR_TYPE_EYE_GAZE_SAMPLE_TIME_EXT };
        XrSpaceLocation location{ XR_TYPE_SPACE_LOCATION };
        location.next = &sampleTime;
        const XrResult locResult = (XR_SUCCEEDED(stateResult) && poseState.isActive)
            ? m_Xr->xrLocateSpace(m_EyeGazeSpace, m_ViewSpace, displayTime, &location) : XR_ERROR_VALIDATION_FAILURE;
        const bool tracked = XR_SUCCEEDED(locResult)
            && (location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT) != 0;
        if (tracked)
            ++s_tracked;
        // Gaze forward is -Z of the gaze pose (view space: x right, y up).
        const XrQuaternionf& q = location.pose.orientation;
        const float fx = -(2.f * (q.x * q.z + q.w * q.y));
        const float fy = -(2.f * (q.y * q.z - q.w * q.x));
        const float fz = -(1.f - 2.f * (q.x * q.x + q.y * q.y));
        gaze.valid = (XR_SUCCEEDED(stateResult) && poseState.isActive) ? 1u : 0u;
        gaze.tracked = tracked ? 1u : 0u;
        gaze.sampleTime = static_cast<int64_t>(sampleTime.time);
        gaze.dir[0] = fx;
        gaze.dir[1] = fy;
        gaze.dir[2] = fz;
        const ULONGLONG now = GetTickCount64();
        if (now - s_lastMs < 1000)
            return;
        s_lastMs = now;
        // Log as yaw/pitch relative to the head view (right/up positive).
        const float yaw = std::atan2(fx, -fz) * 57.29578f;
        const float pitch = std::atan2(fy, std::sqrt(fx * fx + fz * fz)) * 57.29578f;
        log.Print("gaze: active=%u tracked=%u/%u frames flags=0x%llx yaw=%+.1f pitch=%+.1f sampleTime=%lld state=%s loc=%s",
            poseState.isActive ? 1u : 0u, s_tracked, s_frames,
            static_cast<unsigned long long>(location.locationFlags), yaw, pitch,
            static_cast<long long>(sampleTime.time), XrResultName(stateResult), XrResultName(locResult));
        s_frames = s_tracked = 0;
    }

    void OpenXrInputBridge::UpdateFrame(XrTime displayTime, BridgeWriter& bridge, Logger& log)
    {
        if (!m_SessionInitialized || !m_Xr)
            return;

        XrActiveActionSet activeSets[] =
        {
            { m_MainActionSet, XR_NULL_PATH },
            { m_BaseActionSet, XR_NULL_PATH }
        };
        XrActionsSyncInfo syncInfo{ XR_TYPE_ACTIONS_SYNC_INFO };
        syncInfo.countActiveActionSets = ARRAYSIZE(activeSets);
        syncInfo.activeActionSets = activeSets;
        const XrResult syncResult = m_Xr->xrSyncActions(m_Session, &syncInfo);
        if (XR_FAILED(syncResult))
        {
            if (!m_SyncFailureLogged)
            {
                m_SyncFailureLogged = true;
                log.Print("xrSyncActions failed: %s (%d)", XrResultName(syncResult), static_cast<int>(syncResult));
            }
            return;
        }

        LogCurrentInteractionProfiles(log);

        L4D2VROpenXrInputStateDesc state{};
        state.valid = 1;
        state.featureFlags = m_FeatureFlags;
        state.actionCount = L4D2VR_OPENXR_ACTION_COUNT;

        ReadBooleanActions(state);
        ReadFloatDigitalActions(state);
        ReadAnalogActions(state);
        PublishDerivedDpadActions(state);
        SynthesizeControllerFingerCurls(state);
        LocateControllerPoses(displayTime, state, log);
        LocateHandTracking(displayTime, state);
        ReadEyeGaze(displayTime, syncResult == XR_SUCCESS, state.eyeGaze, log);
        ReadRawHands(state);
        state.reserved0 = CurrentControllerFamily();
        static uint32_t s_loggedFamily = ~0u;
        if (state.reserved0 != s_loggedFamily)
        {
            s_loggedFamily = state.reserved0;
            log.Print(
                "OpenXR controller family=%s (%u)",
                L4D2VR_ControllerFamilyName(state.reserved0),
                state.reserved0);
        }
        bridge.PublishInputState(state);
        PumpHaptics(bridge, log);
    }

    void OpenXrInputBridge::ReadBooleanActions(L4D2VROpenXrInputStateDesc& outState)
    {
        for (size_t i = 0; i < m_BooleanActions.size(); ++i)
        {
            XrAction action = m_BooleanActions[i];
            if (action == XR_NULL_HANDLE)
                continue;

            XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
            getInfo.action = action;
            XrActionStateBoolean state{ XR_TYPE_ACTION_STATE_BOOLEAN };
            if (XR_SUCCEEDED(m_Xr->xrGetActionStateBoolean(m_Session, &getInfo, &state)) && state.isActive)
            {
                outState.digitalActions[i].active = 1;
                outState.digitalActions[i].state = state.currentState ? 1u : 0u;
                outState.digitalActions[i].changed = state.changedSinceLastSync ? 1u : 0u;
                outState.digitalActions[i].lastChangeTime = static_cast<int64_t>(state.lastChangeTime);
            }
        }
    }

    void OpenXrInputBridge::ReadFloatDigitalActions(L4D2VROpenXrInputStateDesc& outState)
    {
        m_FloatDigitalActive.fill(false);
        m_FloatDigitalValues.fill(0.0f);

        for (const FloatDigitalActionDef& def : FloatDigitalDefs())
        {
            const size_t i = Index(def.id);
            XrAction action = m_FloatDigitalActions[i];
            if (action == XR_NULL_HANDLE)
                continue;

            XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
            getInfo.action = action;
            XrActionStateFloat state{ XR_TYPE_ACTION_STATE_FLOAT };
            if (XR_SUCCEEDED(m_Xr->xrGetActionStateFloat(m_Session, &getInfo, &state)) && state.isActive)
            {
                const float value = std::clamp(state.currentState, 0.0f, 1.0f);
                const bool down = value >= def.threshold;
                L4D2VROpenXrDigitalActionDesc& digital = outState.digitalActions[i];
                const bool prevDown = digital.active && digital.state != 0;
                const bool combined = prevDown || down;
                digital.active = 1;
                digital.state = combined ? 1u : 0u;
                digital.changed =
                    ((m_FloatDigitalInitialized[i] && m_FloatDigitalDown[i] != combined) ||
                        state.changedSinceLastSync || prevDown != combined) ? 1u : 0u;
                digital.lastChangeTime = static_cast<int64_t>(state.lastChangeTime);
                // Also expose the undigitised value. Only Walk and Turn are
                // declared analog, so these slots were unused, and the game
                // needs the continuous trigger/grip pull to animate fingers:
                // OpenXR has no equivalent of SteamVR's skeletal summary.
                outState.analogActions[i].active = 1;
                outState.analogActions[i].changed = state.changedSinceLastSync ? 1u : 0u;
                outState.analogActions[i].lastChangeTime = static_cast<int64_t>(state.lastChangeTime);
                outState.analogActions[i].x = value;
                outState.analogActions[i].y = 0.0f;
                m_FloatDigitalActive[i] = true;
                m_FloatDigitalValues[i] = value;
                m_FloatDigitalDown[i] = combined;
                m_FloatDigitalInitialized[i] = true;
            }
        }
    }

    void OpenXrInputBridge::ReadAnalogActions(L4D2VROpenXrInputStateDesc& outState)
    {
        for (const AnalogActionDef& def : AnalogDefs())
        {
            const size_t i = Index(def.id);
            XrAction action = m_AnalogActions[i];
            if (action == XR_NULL_HANDLE)
                continue;

            XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
            getInfo.action = action;
            XrActionStateVector2f state{ XR_TYPE_ACTION_STATE_VECTOR2F };
            if (XR_SUCCEEDED(m_Xr->xrGetActionStateVector2f(m_Session, &getInfo, &state)) && state.isActive)
            {
                outState.analogActions[i].active = 1;
                outState.analogActions[i].changed = state.changedSinceLastSync ? 1u : 0u;
                outState.analogActions[i].lastChangeTime = static_cast<int64_t>(state.lastChangeTime);
                outState.analogActions[i].x = state.currentState.x;
                outState.analogActions[i].y = state.currentState.y;
            }
        }
    }

    void OpenXrInputBridge::SetDerivedDigital(L4D2VROpenXrInputStateDesc& outState, L4D2VROpenXrActionId id, bool down)
    {
        const size_t i = Index(id);
        L4D2VROpenXrDigitalActionDesc& action = outState.digitalActions[i];
        if (action.active)
            return;

        action.active = 1;
        action.state = down ? 1u : 0u;
        action.changed = (m_DerivedDigitalInitialized[i] && m_DerivedDigitalDown[i] != down) ? 1u : 0u;
        m_DerivedDigitalDown[i] = down;
        m_DerivedDigitalInitialized[i] = true;
    }

    void OpenXrInputBridge::PublishDerivedDpadActions(L4D2VROpenXrInputStateDesc& outState)
    {
        constexpr float kPress = 0.70f;
        // Turn stick up = jump is decided in the DLL (distance + angle cone +
        // turn block). A derived Jump here (turn.y > 0.7) fired on diagonal
        // turns up to ~45 deg off vertical, so none is published.

        const L4D2VROpenXrAnalogActionDesc& walk = outState.analogActions[Index(L4D2VROpenXrActionId::Walk)];
        if (walk.active)
        {
            SetDerivedDigital(outState, L4D2VROpenXrActionId::MenuUp, walk.y > kPress);
            SetDerivedDigital(outState, L4D2VROpenXrActionId::MenuDown, walk.y < -kPress);
            SetDerivedDigital(outState, L4D2VROpenXrActionId::MenuRight, walk.x > kPress);
            SetDerivedDigital(outState, L4D2VROpenXrActionId::MenuLeft, walk.x < -kPress);
        }
    }

    void OpenXrInputBridge::SynthesizeControllerFingerCurls(L4D2VROpenXrInputStateDesc& outState)
    {
        const auto floatValue = [&](L4D2VROpenXrActionId id) -> float
        {
            const size_t i = Index(id);
            if (i >= m_FloatDigitalValues.size() || !m_FloatDigitalActive[i])
                return 0.0f;
            return std::clamp(m_FloatDigitalValues[i], 0.0f, 1.0f);
        };

        const auto synthesizeHand = [&](uint32_t hand, L4D2VROpenXrActionId triggerId, L4D2VROpenXrActionId gripId)
        {
            if (hand >= L4D2VR_OPENXR_HAND_COUNT)
                return;

            const float trigger = floatValue(triggerId);
            const float grip = floatValue(gripId);
            if (trigger <= 0.001f && grip <= 0.001f)
                return;

            L4D2VROpenXrHandTrackingDesc& out = outState.handTracking[hand];
            if (out.valid && out.active && out.jointCount > 0)
                return;

            out.valid = 1;
            out.active = 1;
            out.jointCount = 0;
            out.fingerCurls[0] = std::max(trigger * 0.15f, grip * 0.10f);
            out.fingerCurls[1] = std::max(trigger, grip * 0.35f);
            out.fingerCurls[2] = grip;
            out.fingerCurls[3] = grip;
            out.fingerCurls[4] = grip;
        };

        synthesizeHand(
            L4D2VR_OPENXR_HAND_LEFT,
            L4D2VROpenXrActionId::Use,
            L4D2VROpenXrActionId::InventoryGripLeft);
        synthesizeHand(
            L4D2VR_OPENXR_HAND_RIGHT,
            L4D2VROpenXrActionId::PrimaryAttack,
            L4D2VROpenXrActionId::Flashlight);
    }

    void OpenXrInputBridge::LocateControllerPoses(XrTime displayTime, L4D2VROpenXrInputStateDesc& outState, Logger& log)
    {
        for (uint32_t hand = 0; hand < L4D2VR_OPENXR_HAND_COUNT; ++hand)
        {
            const auto locatePose = [&](XrAction action, XrSpace space, const char* name, bool& inactiveLogged, L4D2VROpenXrControllerPoseDesc& out)
            {
                if (action == XR_NULL_HANDLE || space == XR_NULL_HANDLE)
                    return;

                XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
                getInfo.action = action;
                getInfo.subactionPath = m_HandPaths[hand];
                XrActionStatePose poseState{ XR_TYPE_ACTION_STATE_POSE };
                const XrResult poseResult = m_Xr->xrGetActionStatePose(m_Session, &getInfo, &poseState);
                if (XR_FAILED(poseResult) || !poseState.isActive)
                {
                    if (!inactiveLogged)
                    {
                        inactiveLogged = true;
                        log.Print(
                            "OpenXR %s inactive %s: result=%s (%d) active=%u profile=%s",
                            name,
                            hand == L4D2VR_OPENXR_HAND_LEFT ? "left" : "right",
                            XrResultName(poseResult),
                            static_cast<int>(poseResult),
                            poseState.isActive ? 1u : 0u,
                            PathToString(m_LastInteractionProfiles[hand]).c_str());
                    }
                    return;
                }
                inactiveLogged = false;

                XrSpaceLocation location{ XR_TYPE_SPACE_LOCATION };
                if (XR_FAILED(m_Xr->xrLocateSpace(space, m_AppSpace, displayTime, &location)))
                    return;

                const bool orientationValid = (location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0;
                const bool positionValid = (location.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
                if (!orientationValid && !positionValid)
                    return;

                out.valid = 1;
                out.active = 1;
                out.locationFlags = static_cast<uint64_t>(location.locationFlags);
                out.displayTime = static_cast<int64_t>(displayTime);
                out.position[0] = location.pose.position.x;
                out.position[1] = location.pose.position.y;
                out.position[2] = location.pose.position.z;
                out.orientation[0] = location.pose.orientation.x;
                out.orientation[1] = location.pose.orientation.y;
                out.orientation[2] = location.pose.orientation.z;
                out.orientation[3] = location.pose.orientation.w;
            };

            locatePose(m_HandPoseAction, m_HandSpaces[hand], "hand_pose", m_PoseInactiveLogged[hand], outState.controllerPoses[hand]);
            locatePose(m_AimPoseAction, m_AimSpaces[hand], "aim_pose", m_AimPoseInactiveLogged[hand], outState.controllerAimPoses[hand]);
        }
    }

    OpenXrInputBridge::Vec3 OpenXrInputBridge::JointPos(const XrHandJointLocationEXT& joint)
    {
        return Vec3{ joint.pose.position.x, joint.pose.position.y, joint.pose.position.z };
    }

    OpenXrInputBridge::Vec3 OpenXrInputBridge::Sub(Vec3 a, Vec3 b)
    {
        return Vec3{ a.x - b.x, a.y - b.y, a.z - b.z };
    }

    float OpenXrInputBridge::Dot(Vec3 a, Vec3 b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    float OpenXrInputBridge::Length(Vec3 value)
    {
        return std::sqrt(Dot(value, value));
    }

    float OpenXrInputBridge::Angle(Vec3 a, Vec3 b)
    {
        const float denom = Length(a) * Length(b);
        if (denom <= 0.000001f)
            return 0.0f;
        return std::acos(std::clamp(Dot(a, b) / denom, -1.0f, 1.0f));
    }

    bool OpenXrInputBridge::JointPositionValid(const XrHandJointLocationEXT& joint)
    {
        return (joint.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
    }

    float OpenXrInputBridge::ComputeCurl(
        const std::array<XrHandJointLocationEXT, XR_HAND_JOINT_COUNT_EXT>& joints,
        XrHandJointEXT j0,
        XrHandJointEXT j1,
        XrHandJointEXT j2,
        XrHandJointEXT j3,
        XrHandJointEXT j4)
    {
        const XrHandJointLocationEXT& a = joints[static_cast<size_t>(j0)];
        const XrHandJointLocationEXT& b = joints[static_cast<size_t>(j1)];
        const XrHandJointLocationEXT& c = joints[static_cast<size_t>(j2)];
        const XrHandJointLocationEXT& d = joints[static_cast<size_t>(j3)];
        const XrHandJointLocationEXT& e = joints[static_cast<size_t>(j4)];
        if (!JointPositionValid(a) || !JointPositionValid(b) || !JointPositionValid(c) ||
            !JointPositionValid(d) || !JointPositionValid(e))
        {
            return 0.0f;
        }

        const float curl =
            Angle(Sub(JointPos(c), JointPos(b)), Sub(JointPos(b), JointPos(a))) +
            Angle(Sub(JointPos(d), JointPos(c)), Sub(JointPos(c), JointPos(b))) +
            Angle(Sub(JointPos(e), JointPos(d)), Sub(JointPos(d), JointPos(c)));
        return std::clamp(curl / 3.20f, 0.0f, 1.0f);
    }

    void OpenXrInputBridge::LocateHandTracking(XrTime displayTime, L4D2VROpenXrInputStateDesc& outState)
    {
        if ((m_FeatureFlags & L4D2VR_OPENXR_INPUT_FEATURE_HAND_TRACKING) == 0 || !m_Xr->xrLocateHandJointsEXT)
            return;

        for (uint32_t hand = 0; hand < L4D2VR_OPENXR_HAND_COUNT; ++hand)
        {
            if (m_HandTrackers[hand] == XR_NULL_HANDLE)
                continue;

            std::array<XrHandJointLocationEXT, XR_HAND_JOINT_COUNT_EXT> joints{};
            XrHandJointLocationsEXT locations{ XR_TYPE_HAND_JOINT_LOCATIONS_EXT };
            locations.jointCount = XR_HAND_JOINT_COUNT_EXT;
            locations.jointLocations = joints.data();

            XrHandJointsLocateInfoEXT locateInfo{ XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT };
            locateInfo.baseSpace = m_AppSpace;
            locateInfo.time = displayTime;
            if (XR_FAILED(m_Xr->xrLocateHandJointsEXT(m_HandTrackers[hand], &locateInfo, &locations)) || !locations.isActive)
                continue;

            L4D2VROpenXrHandTrackingDesc& out = outState.handTracking[hand];
            out.valid = 1;
            out.active = 1;
            out.jointCount = std::min<uint32_t>(locations.jointCount, L4D2VR_OPENXR_HAND_JOINT_COUNT);
            for (uint32_t i = 0; i < out.jointCount; ++i)
            {
                out.joints[i].locationFlags = static_cast<uint64_t>(joints[i].locationFlags);
                out.joints[i].radius = joints[i].radius;
                out.joints[i].position[0] = joints[i].pose.position.x;
                out.joints[i].position[1] = joints[i].pose.position.y;
                out.joints[i].position[2] = joints[i].pose.position.z;
                out.joints[i].orientation[0] = joints[i].pose.orientation.x;
                out.joints[i].orientation[1] = joints[i].pose.orientation.y;
                out.joints[i].orientation[2] = joints[i].pose.orientation.z;
                out.joints[i].orientation[3] = joints[i].pose.orientation.w;
            }

            out.fingerCurls[0] = ComputeCurl(joints,
                XR_HAND_JOINT_THUMB_METACARPAL_EXT,
                XR_HAND_JOINT_THUMB_PROXIMAL_EXT,
                XR_HAND_JOINT_THUMB_DISTAL_EXT,
                XR_HAND_JOINT_THUMB_TIP_EXT,
                XR_HAND_JOINT_THUMB_TIP_EXT);
            out.fingerCurls[1] = ComputeCurl(joints,
                XR_HAND_JOINT_INDEX_METACARPAL_EXT,
                XR_HAND_JOINT_INDEX_PROXIMAL_EXT,
                XR_HAND_JOINT_INDEX_INTERMEDIATE_EXT,
                XR_HAND_JOINT_INDEX_DISTAL_EXT,
                XR_HAND_JOINT_INDEX_TIP_EXT);
            out.fingerCurls[2] = ComputeCurl(joints,
                XR_HAND_JOINT_MIDDLE_METACARPAL_EXT,
                XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT,
                XR_HAND_JOINT_MIDDLE_INTERMEDIATE_EXT,
                XR_HAND_JOINT_MIDDLE_DISTAL_EXT,
                XR_HAND_JOINT_MIDDLE_TIP_EXT);
            out.fingerCurls[3] = ComputeCurl(joints,
                XR_HAND_JOINT_RING_METACARPAL_EXT,
                XR_HAND_JOINT_RING_PROXIMAL_EXT,
                XR_HAND_JOINT_RING_INTERMEDIATE_EXT,
                XR_HAND_JOINT_RING_DISTAL_EXT,
                XR_HAND_JOINT_RING_TIP_EXT);
            out.fingerCurls[4] = ComputeCurl(joints,
                XR_HAND_JOINT_LITTLE_METACARPAL_EXT,
                XR_HAND_JOINT_LITTLE_PROXIMAL_EXT,
                XR_HAND_JOINT_LITTLE_INTERMEDIATE_EXT,
                XR_HAND_JOINT_LITTLE_DISTAL_EXT,
                XR_HAND_JOINT_LITTLE_TIP_EXT);
        }
    }

    void OpenXrInputBridge::PumpHaptics(BridgeWriter& bridge, Logger& log)
    {
        if (m_HapticAction == XR_NULL_HANDLE || !m_Xr->xrApplyHapticFeedback)
            return;

        for (uint32_t hand = 0; hand < L4D2VR_OPENXR_HAND_COUNT; ++hand)
        {
            L4D2VROpenXrHapticRequestDesc request{};
            if (!bridge.ReadHapticRequest(hand, request) ||
                request.sequence == m_LastHapticSequences[hand] ||
                request.durationSeconds <= 0.0f ||
                request.amplitude <= 0.0f)
            {
                continue;
            }

            m_LastHapticSequences[hand] = request.sequence;
            XrHapticVibration vibration{ XR_TYPE_HAPTIC_VIBRATION };
            // No floor here (was 45 ms): the DLL keeps it for gameplay pulses, the haptic
            // test sends shorter ones. Frequency 0 = XR_FREQUENCY_UNSPECIFIED (runtime default).
            const float seconds = std::max(0.001f, request.durationSeconds);
            vibration.duration = static_cast<XrDuration>(seconds * 1000000000.0);
            vibration.frequency = (request.frequency > 0.0f) ? request.frequency : XR_FREQUENCY_UNSPECIFIED;
            vibration.amplitude = std::clamp(request.amplitude, 0.0f, 1.0f);

            XrHapticActionInfo info{ XR_TYPE_HAPTIC_ACTION_INFO };
            info.action = m_HapticAction;
            info.subactionPath = m_HandPaths[hand];
            const XrResult result = m_Xr->xrApplyHapticFeedback(
                m_Session,
                &info,
                reinterpret_cast<const XrHapticBaseHeader*>(&vibration));
            static int s_hapticOkLog;
            if (XR_SUCCEEDED(result) && s_hapticOkLog < 6)
            {
                log.Print("xrApplyHapticFeedback ok hand=%u durNs=%lld amp=%.2f freq=%.1f",
                    hand, static_cast<long long>(vibration.duration),
                    vibration.amplitude, vibration.frequency);
                ++s_hapticOkLog;
            }
            if (XR_FAILED(result) && !m_HapticFailureLogged)
            {
                m_HapticFailureLogged = true;
                log.Print("xrApplyHapticFeedback failed: %s (%d)", XrResultName(result), static_cast<int>(result));
            }
        }
    }

    // The game's texture handle, ready to import. KMT handles are valid in every process. NT handles
    // (OPAQUE_WIN32, only sent when the driver refuses KMT: Intel Arc, issue #44) belong to the game:
    // copy it here and close the copy after the import. Their upper 32 bits are a serial, see
    // D3D9CommonTexture::CreateNtSharedImage.
    struct GameTextureHandle
    {
        HANDLE value = nullptr;
        bool copied = false;

        GameTextureHandle(const L4D2VROpenXrSharedTextureDesc& desc, VkExternalMemoryHandleTypeFlagBits type,
            DWORD gamePid, Logger& log)
        {
            if (type != VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT)
            {
                value = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(desc.kmtHandle));
                return;
            }
            const HANDLE source = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(static_cast<uint32_t>(desc.kmtHandle)));
            const HANDLE game = OpenProcess(PROCESS_DUP_HANDLE, FALSE, gamePid);
            copied = game && DuplicateHandle(game, source, GetCurrentProcess(), &value, 0, FALSE, DUPLICATE_SAME_ACCESS);
            const DWORD error = copied ? 0 : GetLastError();
            if (game)
                CloseHandle(game);
            if (!copied)
            {
                value = nullptr;
                log.Print("Copying the game's texture handle 0x%llX failed (pid=%lu open=%d err=%lu)",
                    static_cast<unsigned long long>(desc.kmtHandle), static_cast<unsigned long>(gamePid),
                    game ? 1 : 0, static_cast<unsigned long>(error));
            }
        }

        ~GameTextureHandle()
        {
            if (copied)
                CloseHandle(value);
        }

        GameTextureHandle(const GameTextureHandle&) = delete;
        GameTextureHandle& operator=(const GameTextureHandle&) = delete;
    };

    class OpenXrVulkanSubmitProbe
    {
    public:
        explicit OpenXrVulkanSubmitProbe(Logger& log)
            : m_Log(log)
        {
        }

        int Run(const Options& options)
        {
            m_FlipSubmitYOption = options.flipSubmitY;
            m_SwapProjectionEyesOption = options.swapProjectionEyes;
            m_WantHandTracking = options.enableHandTracking;
            m_Bridge.Open(options.mappingName, m_Log);
            m_ParentPid = options.parentPid;
            m_ParentProcess = OpenParentProcess(options.parentPid);

            if (!LoadOpenXrLoader())
                return Fail(10, "OpenXR loader load failed");
            if (!LoadOpenXrGlobalFunctions())
                return Fail(11, "OpenXR global function load failed");
            if (!CreateOpenXrInstance())
                return Fail(12, "OpenXR Vulkan instance creation failed");
            if (!LoadOpenXrInstanceFunctions())
                return Fail(13, "OpenXR Vulkan function load failed");
            if (!m_InputBridge.InitializeInstance(m_Xr, m_Instance, m_Log))
                return Fail(14, "OpenXR input action creation failed");
            if (!CreateOpenXrSystem())
                return Fail(15, "OpenXR system creation failed");
            if (!LoadVulkanLibrary())
                return Fail(16, "Vulkan loader load failed");
            if (!CreateVulkanObjects())
                return Fail(17, "Vulkan graphics binding creation failed");
            if (!CreateSessionObjects())
                return Fail(18, "OpenXR Vulkan session creation failed");
            if (!CreateSwapchains())
                return Fail(19, "OpenXR Vulkan swapchain creation failed");
            if (CreateLoadingLetters())
                m_InputBridge.AddFeature(L4D2VR_OPENXR_INPUT_FEATURE_LOADING_LETTERS);
            else   // not worth failing for: the game then paints the word on its own picture
                m_Log.Print("[Loading] no floating letters");

            Options runtimeOptions = options;
            runtimeOptions.swapProjectionEyes = m_SwapProjectionEyes ? 1 : 0;
            runtimeOptions.flipSubmitY = m_FlipSubmitY ? 1 : 0;
            const int exitCode = FrameLoop(runtimeOptions);
            if (exitCode != 0)
                m_Bridge.Update(L4D2VROpenXrBridgeStatus::Failed, exitCode, 0, "OpenXR Vulkan frame loop failed");
            return exitCode;
        }

        ~OpenXrVulkanSubmitProbe()
        {
            Shutdown();
        }

    private:
        int Fail(int code, const char* detail)
        {
            m_Bridge.Update(L4D2VROpenXrBridgeStatus::Failed, code, 0, detail);
            return code;
        }

        template <typename T>
        bool LoadVkGlobal(const char* name, T& out)
        {
            out = reinterpret_cast<T>(m_Vk.vkGetInstanceProcAddr(VK_NULL_HANDLE, name));
            if (!out)
            {
                m_Log.Print("vkGetInstanceProcAddr(global, %s) returned null", name);
                return false;
            }
            return true;
        }

        template <typename T>
        bool LoadVkInstance(const char* name, T& out)
        {
            out = reinterpret_cast<T>(m_Vk.vkGetInstanceProcAddr(m_VkInstance, name));
            if (!out)
            {
                m_Log.Print("vkGetInstanceProcAddr(instance, %s) returned null", name);
                return false;
            }
            return true;
        }

        template <typename T>
        bool LoadVkDevice(const char* name, T& out)
        {
            out = reinterpret_cast<T>(m_Vk.vkGetDeviceProcAddr(m_VkDevice, name));
            if (!out)
            {
                m_Log.Print("vkGetDeviceProcAddr(%s) returned null", name);
                return false;
            }
            return true;
        }

        bool LoadOpenXrLoader()
        {
            const std::wstring loaderPath = ExeDirectory() + L"\\openxr_loader.dll";
            m_OpenXrLoader = LoadLibraryW(loaderPath.c_str());
            if (!m_OpenXrLoader)
            {
                m_Log.Print("LoadLibrary failed for %s (GetLastError=%lu)", Narrow(loaderPath).c_str(), GetLastError());
                return false;
            }

            m_Xr.xrGetInstanceProcAddr = reinterpret_cast<PFN_xrGetInstanceProcAddr>(
                GetProcAddress(m_OpenXrLoader, "xrGetInstanceProcAddr"));
            if (!m_Xr.xrGetInstanceProcAddr)
            {
                m_Log.Print("openxr_loader.dll does not export xrGetInstanceProcAddr");
                return false;
            }

            m_Log.Print("Loaded OpenXR loader: %s", Narrow(loaderPath).c_str());
            m_Bridge.Update(L4D2VROpenXrBridgeStatus::LoaderLoaded, 0, 0, "OpenXR loader loaded");
            return true;
        }

        bool LoadOpenXrGlobalFunctions()
        {
            return LoadXrFunction(
                m_Xr.xrGetInstanceProcAddr,
                XR_NULL_HANDLE,
                "xrEnumerateInstanceExtensionProperties",
                m_Xr.xrEnumerateInstanceExtensionProperties,
                m_Log) &&
                LoadXrFunction(
                    m_Xr.xrGetInstanceProcAddr,
                    XR_NULL_HANDLE,
                    "xrCreateInstance",
                    m_Xr.xrCreateInstance,
                    m_Log);
        }

        bool CreateOpenXrInstance()
        {
            uint32_t extensionCount = 0;
            XrResult result = m_Xr.xrEnumerateInstanceExtensionProperties(nullptr, 0, &extensionCount, nullptr);
            if (!Succeeded(m_Log, "xrEnumerateInstanceExtensionProperties(count)", result))
                return false;

            std::vector<XrExtensionProperties> extensions(extensionCount);
            for (XrExtensionProperties& extension : extensions)
                extension.type = XR_TYPE_EXTENSION_PROPERTIES;

            result = m_Xr.xrEnumerateInstanceExtensionProperties(nullptr, extensionCount, &extensionCount, extensions.data());
            if (!Succeeded(m_Log, "xrEnumerateInstanceExtensionProperties(data)", result))
                return false;

            bool hasVulkan = false;
            bool hasHandTracking = false;
            bool hasVisibilityMask = false;
            bool hasEyeGaze = false;
            for (const XrExtensionProperties& extension : extensions)
            {
                if (std::strcmp(extension.extensionName, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME) == 0)
                    hasEyeGaze = true;
                if (std::strcmp(extension.extensionName, XR_KHR_VULKAN_ENABLE_EXTENSION_NAME) == 0)
                    hasVulkan = true;
                if (std::strcmp(extension.extensionName, XR_EXT_HAND_TRACKING_EXTENSION_NAME) == 0)
                    hasHandTracking = true;
                if (std::strcmp(extension.extensionName, XR_KHR_VISIBILITY_MASK_EXTENSION_NAME) == 0)
                    hasVisibilityMask = true;
            }

            if (!hasVulkan)
            {
                m_Log.Print("%s is not supported by the active runtime", XR_KHR_VULKAN_ENABLE_EXTENSION_NAME);
                return false;
            }

            std::vector<const char*> enabledExtensions;
            enabledExtensions.push_back(XR_KHR_VULKAN_ENABLE_EXTENSION_NAME);
            if (hasHandTracking && m_WantHandTracking)
            {
                enabledExtensions.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
                m_HandTrackingExtensionEnabled = true;
            }
            else if (hasHandTracking)
            {
                m_Log.Print("OpenXR hand tracking extension present but disabled (OpenXRHelperHandTracking=false)");
            }
            if (hasVisibilityMask)
            {
                enabledExtensions.push_back(XR_KHR_VISIBILITY_MASK_EXTENSION_NAME);
                m_VisibilityMaskExtensionEnabled = true;
            }
            else
            {
                m_Log.Print("%s is not supported by the active runtime", XR_KHR_VISIBILITY_MASK_EXTENSION_NAME);
            }
            AppendInteractionProfileExtensions(extensions, enabledExtensions, m_Log);
            if (hasEyeGaze)
                enabledExtensions.push_back(XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME);
            m_InputBridge.SetEyeGazeEnabled(hasEyeGaze);
            m_Log.Print("gaze: %s %s by the runtime", XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME,
                hasEyeGaze ? "offered (enabled)" : "not offered");

            XrInstanceCreateInfo createInfo{ XR_TYPE_INSTANCE_CREATE_INFO };
            std::snprintf(createInfo.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "Black Mesa VR");
            createInfo.applicationInfo.applicationVersion = 1;
            std::snprintf(createInfo.applicationInfo.engineName, XR_MAX_ENGINE_NAME_SIZE, "Black Mesa");
            createInfo.applicationInfo.engineVersion = 1;
            createInfo.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
            createInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExtensions.size());
            createInfo.enabledExtensionNames = enabledExtensions.data();

            result = m_Xr.xrCreateInstance(&createInfo, &m_Instance);
            if (!Succeeded(m_Log, "xrCreateInstance(Vulkan)", result) || m_Instance == XR_NULL_HANDLE)
                return false;

            m_Log.Print("Created OpenXR instance with %s handTracking=%u visibilityMask=%u extensions=%u",
                XR_KHR_VULKAN_ENABLE_EXTENSION_NAME,
                m_HandTrackingExtensionEnabled ? 1u : 0u,
                m_VisibilityMaskExtensionEnabled ? 1u : 0u,
                static_cast<uint32_t>(enabledExtensions.size()));
            m_Bridge.Update(L4D2VROpenXrBridgeStatus::InstanceCreated, 0, 0, "OpenXR instance created");
            return true;
        }

        bool LoadOpenXrInstanceFunctions()
        {
            const bool loaded =
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrDestroyInstance", m_Xr.xrDestroyInstance, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrGetInstanceProperties", m_Xr.xrGetInstanceProperties, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrGetSystem", m_Xr.xrGetSystem, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEnumerateViewConfigurationViews", m_Xr.xrEnumerateViewConfigurationViews, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEnumerateEnvironmentBlendModes", m_Xr.xrEnumerateEnvironmentBlendModes, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrCreateSession", m_Xr.xrCreateSession, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrDestroySession", m_Xr.xrDestroySession, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrCreateReferenceSpace", m_Xr.xrCreateReferenceSpace, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrDestroySpace", m_Xr.xrDestroySpace, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEnumerateSwapchainFormats", m_Xr.xrEnumerateSwapchainFormats, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrCreateSwapchain", m_Xr.xrCreateSwapchain, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrDestroySwapchain", m_Xr.xrDestroySwapchain, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEnumerateSwapchainImages", m_Xr.xrEnumerateSwapchainImages, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrAcquireSwapchainImage", m_Xr.xrAcquireSwapchainImage, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrWaitSwapchainImage", m_Xr.xrWaitSwapchainImage, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrReleaseSwapchainImage", m_Xr.xrReleaseSwapchainImage, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrPollEvent", m_Xr.xrPollEvent, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrBeginSession", m_Xr.xrBeginSession, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEndSession", m_Xr.xrEndSession, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrWaitFrame", m_Xr.xrWaitFrame, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrBeginFrame", m_Xr.xrBeginFrame, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrEndFrame", m_Xr.xrEndFrame, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrLocateViews", m_Xr.xrLocateViews, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrGetVulkanInstanceExtensionsKHR", m_Xr.xrGetVulkanInstanceExtensionsKHR, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrGetVulkanDeviceExtensionsKHR", m_Xr.xrGetVulkanDeviceExtensionsKHR, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrGetVulkanGraphicsDeviceKHR", m_Xr.xrGetVulkanGraphicsDeviceKHR, m_Log) &&
                LoadXrFunction(m_Xr.xrGetInstanceProcAddr, m_Instance, "xrGetVulkanGraphicsRequirementsKHR", m_Xr.xrGetVulkanGraphicsRequirementsKHR, m_Log) &&
                LoadOpenXrInputFunctions(m_Xr, m_Instance, m_Log);
            if (loaded)
            {
                LoadOpenXrOptionalHandTrackingFunctions(m_Xr, m_Instance, m_Log, m_HandTrackingExtensionEnabled);
                LoadOpenXrOptionalVisibilityMaskFunctions(m_Xr, m_Instance, m_Log, m_VisibilityMaskExtensionEnabled);
            }
            return loaded;
        }

        void ResolveFlipSubmitY(const char* runtimeName)
        {
            if (runtimeName && runtimeName[0])
                std::snprintf(m_RuntimeName, sizeof(m_RuntimeName), "%s", runtimeName);
            else
                m_RuntimeName[0] = '\0';

            std::string reason;
            if (m_FlipSubmitYOption > 0)
            {
                m_FlipSubmitY = true;
                reason = "config on";
            }
            else if (m_FlipSubmitYOption == 0)
            {
                m_FlipSubmitY = false;
                reason = "config off";
            }
            else
            {
                m_FlipSubmitY = ShouldAutoFlipSubmitY(
                    m_RuntimeName, L4D2VR_OPENXR_CONTROLLER_FAMILY_UNKNOWN, reason);
            }

            m_UseRuntimeProjectionFov = RuntimeNameLooksLikeOculus(m_RuntimeName);

            std::string activeRuntime;
            if (ReadWindowsOpenXrActiveRuntime(activeRuntime))
                m_Log.Print("Windows OpenXR ActiveRuntime: %s", activeRuntime.c_str());

            m_Log.Print(
                "OpenXR submit Y-flip: %s (%s) runtime=%s option=%s method=vertex-ndc-y-flip",
                m_FlipSubmitY ? "on" : "off",
                reason.c_str(),
                m_RuntimeName[0] ? m_RuntimeName : "<unknown>",
                FlipSubmitYOptionName(m_FlipSubmitYOption));
            m_Log.Print(
                "OpenXR projection FOV source: %s",
                m_UseRuntimeProjectionFov ? "runtime (Oculus/Meta)" : "game-when-full-bounds");
        }

        void RefreshFlipSubmitY()
        {
            if (m_FlipSubmitYOption >= 0)
                return;
            std::string reason;
            const uint32_t family = m_InputBridge.CurrentControllerFamily();
            const bool want = ShouldAutoFlipSubmitY(m_RuntimeName, family, reason);
            if (want == m_FlipSubmitY && family == m_FlipSubmitYFamily)
                return;
            m_FlipSubmitY = want;
            m_FlipSubmitYFamily = family;
            m_Log.Print(
                "OpenXR submit Y-flip: %s (%s) family=%s(%u) method=vertex-ndc-y-flip",
                m_FlipSubmitY ? "on" : "off",
                reason.c_str(),
                L4D2VR_ControllerFamilyName(family),
                family);
        }

        void ResolveSwapProjectionEyes(const char* runtimeName)
        {
            if (runtimeName && runtimeName[0] && !m_RuntimeName[0])
                std::snprintf(m_RuntimeName, sizeof(m_RuntimeName), "%s", runtimeName);

            std::string reason;
            if (m_SwapProjectionEyesOption > 0)
            {
                m_SwapProjectionEyes = true;
                reason = "config on";
            }
            else if (m_SwapProjectionEyesOption == 0)
            {
                m_SwapProjectionEyes = false;
                reason = "config off";
            }
            else
            {
                m_SwapProjectionEyes = ShouldAutoSwapProjectionEyes(m_RuntimeName, reason);
            }

            m_Log.Print(
                "OpenXR projection eye swap: %s (%s) runtime=%s option=%s",
                m_SwapProjectionEyes ? "on" : "off",
                reason.c_str(),
                m_RuntimeName[0] ? m_RuntimeName : "<unknown>",
                FlipSubmitYOptionName(m_SwapProjectionEyesOption));
        }

        void ApplyEyeSubmitYFlip(VkImageBlit& blit) const
        {
            // NVIDIA treats blit offsets as min/max, so swapping dst Y is a
            // no-op (Quest SteamVR stayed inverted, 2026-09-01). Shader UV
            // swap is the real flip. Keep this only for the transfer fallback.
            if (!m_FlipSubmitY)
                return;
            std::swap(blit.dstOffsets[0].y, blit.dstOffsets[1].y);
        }

        bool CreateOpenXrSystem()
        {
            XrInstanceProperties instanceProperties{ XR_TYPE_INSTANCE_PROPERTIES };
            XrResult result = m_Xr.xrGetInstanceProperties(m_Instance, &instanceProperties);
            if (XR_SUCCEEDED(result))
            {
                m_Log.Print(
                    "Runtime: %s %llu.%llu.%llu",
                    instanceProperties.runtimeName,
                    static_cast<unsigned long long>(XR_VERSION_MAJOR(instanceProperties.runtimeVersion)),
                    static_cast<unsigned long long>(XR_VERSION_MINOR(instanceProperties.runtimeVersion)),
                    static_cast<unsigned long long>(XR_VERSION_PATCH(instanceProperties.runtimeVersion)));
                if (std::strstr(instanceProperties.runtimeName, "Simulator"))
                {
                    wchar_t timeline[8]{};
                    const DWORD n = GetEnvironmentVariableW(L"SIMXR_VK_NO_TIMELINE", timeline, 8);
                    m_Log.Print(
                        "OpenXR Simulator Vulkan compositor is D3D12-shared; SIMXR_VK_NO_TIMELINE=%s",
                        (n > 0 && timeline[0] == L'1') ? "1" : "unset");
                }
                ResolveFlipSubmitY(instanceProperties.runtimeName);
                ResolveSwapProjectionEyes(instanceProperties.runtimeName);
            }
            else
            {
                ResolveFlipSubmitY("");
                ResolveSwapProjectionEyes("");
            }

            XrSystemGetInfo systemInfo{ XR_TYPE_SYSTEM_GET_INFO };
            systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
            result = m_Xr.xrGetSystem(m_Instance, &systemInfo, &m_SystemId);
            if (!Succeeded(m_Log, "xrGetSystem(HMD)", result) || m_SystemId == XR_NULL_SYSTEM_ID)
                return false;
            {
                // System name for the DLL's button labels (optional).
                PFN_xrGetSystemProperties getProps = nullptr;
                if (XR_SUCCEEDED(m_Xr.xrGetInstanceProcAddr(m_Instance, "xrGetSystemProperties",
                        reinterpret_cast<PFN_xrVoidFunction*>(&getProps))) && getProps)
                {
                    XrSystemProperties props{ XR_TYPE_SYSTEM_PROPERTIES };
                    if (XR_SUCCEEDED(getProps(m_Instance, m_SystemId, &props)))
                    {
                        m_Log.Print("System: %s (vendor 0x%X)", props.systemName, props.vendorId);
                        m_InputBridge.SetSystemName(props.systemName);
                    }
                }
            }

            uint32_t viewCount = 0;
            result = m_Xr.xrEnumerateViewConfigurationViews(
                m_Instance,
                m_SystemId,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                0,
                &viewCount,
                nullptr);
            if (!Succeeded(m_Log, "xrEnumerateViewConfigurationViews(count)", result) || viewCount < 2)
                return false;

            m_ViewConfigs.assign(viewCount, XrViewConfigurationView{ XR_TYPE_VIEW_CONFIGURATION_VIEW });
            result = m_Xr.xrEnumerateViewConfigurationViews(
                m_Instance,
                m_SystemId,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                viewCount,
                &viewCount,
                m_ViewConfigs.data());
            if (!Succeeded(m_Log, "xrEnumerateViewConfigurationViews(data)", result) || viewCount < 2)
                return false;
            m_ViewConfigs.resize(viewCount);

            m_Log.Print(
                "Stereo views=%u recommendedEye=%ux%u samples=%u",
                viewCount,
                m_ViewConfigs[0].recommendedImageRectWidth,
                m_ViewConfigs[0].recommendedImageRectHeight,
                m_ViewConfigs[0].recommendedSwapchainSampleCount);
            {
                const L4D2VROpenXrRuntimeViewConfigDesc recommended =
                    BuildRecommendedRuntimeViewConfig(m_ViewConfigs);
                if (recommended.valid)
                {
                    m_Bridge.PublishRuntimeViewConfig(recommended);
                    m_Log.Print(
                        "Published recommended runtime view size %ux%u (FOV not located yet)",
                        recommended.views[0].width,
                        recommended.views[0].height);
                }
            }

            uint32_t blendCount = 0;
            result = m_Xr.xrEnumerateEnvironmentBlendModes(
                m_Instance,
                m_SystemId,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                0,
                &blendCount,
                nullptr);
            if (!Succeeded(m_Log, "xrEnumerateEnvironmentBlendModes(count)", result) || blendCount == 0)
                return false;

            std::vector<XrEnvironmentBlendMode> blendModes(blendCount);
            result = m_Xr.xrEnumerateEnvironmentBlendModes(
                m_Instance,
                m_SystemId,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                blendCount,
                &blendCount,
                blendModes.data());
            if (!Succeeded(m_Log, "xrEnumerateEnvironmentBlendModes(data)", result) || blendCount == 0)
                return false;

            m_BlendMode = blendModes[0];
            for (XrEnvironmentBlendMode mode : blendModes)
            {
                if (mode == XR_ENVIRONMENT_BLEND_MODE_OPAQUE)
                    m_BlendMode = mode;
            }

            return true;
        }

        bool LoadVulkanLibrary()
        {
            m_VulkanLoader = LoadLibraryW(L"vulkan-1.dll");
            if (!m_VulkanLoader)
            {
                m_Log.Print("LoadLibrary(vulkan-1.dll) failed GetLastError=%lu", GetLastError());
                return false;
            }

            m_Vk.vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                GetProcAddress(m_VulkanLoader, "vkGetInstanceProcAddr"));
            if (!m_Vk.vkGetInstanceProcAddr)
            {
                m_Log.Print("vulkan-1.dll does not export vkGetInstanceProcAddr");
                return false;
            }

            return LoadVkGlobal("vkCreateInstance", m_Vk.vkCreateInstance) &&
                LoadVkGlobal("vkEnumerateInstanceExtensionProperties", m_Vk.vkEnumerateInstanceExtensionProperties);
        }

        bool QueryXrVulkanExtensionString(
            const char* action,
            XrResult (XRAPI_PTR *queryFn)(XrInstance, XrSystemId, uint32_t, uint32_t*, char*),
            std::string& out)
        {
            uint32_t count = 0;
            XrResult result = queryFn(m_Instance, m_SystemId, 0, &count, nullptr);
            if (!Succeeded(m_Log, action, result))
                return false;

            if (count == 0)
            {
                out.clear();
                return true;
            }

            std::vector<char> buffer(count + 1, '\0');
            result = queryFn(m_Instance, m_SystemId, count, &count, buffer.data());
            if (!Succeeded(m_Log, action, result))
                return false;

            buffer[count] = '\0';
            out.assign(buffer.data());
            return true;
        }

        bool EnumerateInstanceExtensions(std::vector<std::string>& out)
        {
            uint32_t count = 0;
            VkResult result = m_Vk.vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
            if (result != VK_SUCCESS)
            {
                m_Log.Print("vkEnumerateInstanceExtensionProperties(count) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                return false;
            }

            std::vector<VkExtensionProperties> properties(count);
            result = m_Vk.vkEnumerateInstanceExtensionProperties(nullptr, &count, properties.data());
            if (result != VK_SUCCESS)
            {
                m_Log.Print("vkEnumerateInstanceExtensionProperties(data) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                return false;
            }

            out.clear();
            for (const VkExtensionProperties& property : properties)
                out.emplace_back(property.extensionName);
            return true;
        }

        bool EnumerateDeviceExtensions(std::vector<std::string>& out)
        {
            uint32_t count = 0;
            VkResult result = m_Vk.vkEnumerateDeviceExtensionProperties(m_PhysicalDevice, nullptr, &count, nullptr);
            if (result != VK_SUCCESS)
            {
                m_Log.Print("vkEnumerateDeviceExtensionProperties(count) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                return false;
            }

            std::vector<VkExtensionProperties> properties(count);
            result = m_Vk.vkEnumerateDeviceExtensionProperties(m_PhysicalDevice, nullptr, &count, properties.data());
            if (result != VK_SUCCESS)
            {
                m_Log.Print("vkEnumerateDeviceExtensionProperties(data) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                return false;
            }

            out.clear();
            for (const VkExtensionProperties& property : properties)
                out.emplace_back(property.extensionName);
            return true;
        }

        bool AddRequiredDeviceExtension(
            const std::vector<std::string>& availableExtensions,
            std::vector<std::string>& enabledExtensions,
            const char* extensionName)
        {
            if (HasName(enabledExtensions, extensionName))
                return true;

            if (!HasName(availableExtensions, extensionName))
            {
                m_Log.Print("Required Vulkan device extension missing: %s", extensionName);
                return false;
            }

            enabledExtensions.emplace_back(extensionName);
            return true;
        }

        bool CreateVulkanObjects()
        {
            XrGraphicsRequirementsVulkanKHR requirements{ XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR };
            XrResult xrResult = m_Xr.xrGetVulkanGraphicsRequirementsKHR(m_Instance, m_SystemId, &requirements);
            if (!Succeeded(m_Log, "xrGetVulkanGraphicsRequirementsKHR", xrResult))
                return false;

            m_Log.Print(
                "Vulkan requirements min=%llu.%llu.%llu max=%llu.%llu.%llu",
                static_cast<unsigned long long>(XR_VERSION_MAJOR(requirements.minApiVersionSupported)),
                static_cast<unsigned long long>(XR_VERSION_MINOR(requirements.minApiVersionSupported)),
                static_cast<unsigned long long>(XR_VERSION_PATCH(requirements.minApiVersionSupported)),
                static_cast<unsigned long long>(XR_VERSION_MAJOR(requirements.maxApiVersionSupported)),
                static_cast<unsigned long long>(XR_VERSION_MINOR(requirements.maxApiVersionSupported)),
                static_cast<unsigned long long>(XR_VERSION_PATCH(requirements.maxApiVersionSupported)));

            std::string xrInstanceExtensions;
            if (!QueryXrVulkanExtensionString(
                "xrGetVulkanInstanceExtensionsKHR",
                m_Xr.xrGetVulkanInstanceExtensionsKHR,
                xrInstanceExtensions))
            {
                return false;
            }

            std::vector<std::string> availableInstanceExtensions;
            if (!EnumerateInstanceExtensions(availableInstanceExtensions))
                return false;

            std::vector<std::string> enabledInstanceExtensions = SplitExtensionString(xrInstanceExtensions);
            for (const std::string& extension : enabledInstanceExtensions)
            {
                if (!HasName(availableInstanceExtensions, extension.c_str()))
                {
                    m_Log.Print("OpenXR required Vulkan instance extension is unavailable: %s", extension.c_str());
                    return false;
                }
            }

            if (HasName(availableInstanceExtensions, VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME))
                AddUniqueName(enabledInstanceExtensions, VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME);
            if (HasName(availableInstanceExtensions, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
                AddUniqueName(enabledInstanceExtensions, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);

            const std::vector<const char*> instanceExtensionNames = MakeNamePointers(enabledInstanceExtensions);

            VkApplicationInfo appInfo{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
            appInfo.pApplicationName = "L4D2VR OpenXR Vulkan Helper";
            appInfo.applicationVersion = 1;
            appInfo.pEngineName = "L4D2VR";
            appInfo.engineVersion = 1;
            appInfo.apiVersion = VK_API_VERSION_1_1;

            VkInstanceCreateInfo instanceInfo{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
            instanceInfo.pApplicationInfo = &appInfo;
            instanceInfo.enabledExtensionCount = static_cast<uint32_t>(instanceExtensionNames.size());
            instanceInfo.ppEnabledExtensionNames = instanceExtensionNames.empty() ? nullptr : instanceExtensionNames.data();

            VkResult vkResult = m_Vk.vkCreateInstance(&instanceInfo, nullptr, &m_VkInstance);
            if (vkResult != VK_SUCCESS || m_VkInstance == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateInstance failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            if (!LoadVkInstance("vkDestroyInstance", m_Vk.vkDestroyInstance) ||
                !LoadVkInstance("vkGetDeviceProcAddr", m_Vk.vkGetDeviceProcAddr) ||
                !LoadVkInstance("vkGetPhysicalDeviceProperties", m_Vk.vkGetPhysicalDeviceProperties) ||
                !LoadVkInstance("vkGetPhysicalDeviceQueueFamilyProperties", m_Vk.vkGetPhysicalDeviceQueueFamilyProperties) ||
                !LoadVkInstance("vkGetPhysicalDeviceMemoryProperties", m_Vk.vkGetPhysicalDeviceMemoryProperties) ||
                !LoadVkInstance("vkEnumerateDeviceExtensionProperties", m_Vk.vkEnumerateDeviceExtensionProperties) ||
                !LoadVkInstance("vkCreateDevice", m_Vk.vkCreateDevice))
            {
                return false;
            }

            xrResult = m_Xr.xrGetVulkanGraphicsDeviceKHR(m_Instance, m_SystemId, m_VkInstance, &m_PhysicalDevice);
            if (!Succeeded(m_Log, "xrGetVulkanGraphicsDeviceKHR", xrResult) || m_PhysicalDevice == VK_NULL_HANDLE)
                return false;

            VkPhysicalDeviceProperties deviceProperties{};
            m_Vk.vkGetPhysicalDeviceProperties(m_PhysicalDevice, &deviceProperties);
            m_Log.Print(
                "Selected Vulkan physical device: %s api=%u.%u.%u",
                deviceProperties.deviceName,
                VK_VERSION_MAJOR(deviceProperties.apiVersion),
                VK_VERSION_MINOR(deviceProperties.apiVersion),
                VK_VERSION_PATCH(deviceProperties.apiVersion));

            uint32_t queueFamilyCount = 0;
            m_Vk.vkGetPhysicalDeviceQueueFamilyProperties(m_PhysicalDevice, &queueFamilyCount, nullptr);
            std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
            m_Vk.vkGetPhysicalDeviceQueueFamilyProperties(m_PhysicalDevice, &queueFamilyCount, queueFamilies.data());

            m_GraphicsQueueFamily = UINT32_MAX;
            for (uint32_t index = 0; index < queueFamilyCount; ++index)
            {
                if (queueFamilies[index].queueFlags & VK_QUEUE_GRAPHICS_BIT)
                {
                    m_GraphicsQueueFamily = index;
                    break;
                }
            }

            if (m_GraphicsQueueFamily == UINT32_MAX)
            {
                m_Log.Print("No Vulkan graphics queue family found");
                return false;
            }

            std::string xrDeviceExtensions;
            if (!QueryXrVulkanExtensionString(
                "xrGetVulkanDeviceExtensionsKHR",
                m_Xr.xrGetVulkanDeviceExtensionsKHR,
                xrDeviceExtensions))
            {
                return false;
            }

            std::vector<std::string> availableDeviceExtensions;
            if (!EnumerateDeviceExtensions(availableDeviceExtensions))
                return false;

            std::vector<std::string> enabledDeviceExtensions = SplitExtensionString(xrDeviceExtensions);
            for (const std::string& extension : enabledDeviceExtensions)
            {
                if (!HasName(availableDeviceExtensions, extension.c_str()))
                {
                    m_Log.Print("OpenXR required Vulkan device extension is unavailable: %s", extension.c_str());
                    return false;
                }
            }

            if (!AddRequiredDeviceExtension(availableDeviceExtensions, enabledDeviceExtensions, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME))
                return false;
            if (HasName(availableDeviceExtensions, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME))
                AddUniqueName(enabledDeviceExtensions, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
            if (HasName(availableDeviceExtensions, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME))
                AddUniqueName(enabledDeviceExtensions, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME);
            if (HasName(availableDeviceExtensions, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME))
                AddUniqueName(enabledDeviceExtensions, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME);
            if (HasName(availableDeviceExtensions, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME))
                AddUniqueName(enabledDeviceExtensions, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME);
            // Our two eye blits per display frame share the GPU with the game's
            // queue. Without a priority they execute behind whatever the game
            // has queued (one to two frames when GPU-bound), so the blit lands
            // late for xrEndFrame and the game cannot reuse the slot in time.
            // HIGH does not need admin rights (REALTIME would). KHR and EXT
            // share the sType / enum values.
            const char* globalPriorityExt = nullptr;
            if (HasName(availableDeviceExtensions, VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME))
                globalPriorityExt = VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME;
            else if (HasName(availableDeviceExtensions, VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME))
                globalPriorityExt = VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME;
            if (globalPriorityExt)
                AddUniqueName(enabledDeviceExtensions, globalPriorityExt);

            const std::vector<const char*> deviceExtensionNames = MakeNamePointers(enabledDeviceExtensions);
            const float queuePriority = 1.0f;

            VkDeviceQueueGlobalPriorityCreateInfoKHR globalPriorityInfo{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR };
            globalPriorityInfo.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR;

            VkDeviceQueueCreateInfo queueInfo{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
            queueInfo.queueFamilyIndex = m_GraphicsQueueFamily;
            queueInfo.queueCount = 1;
            queueInfo.pQueuePriorities = &queuePriority;
            queueInfo.pNext = globalPriorityExt ? &globalPriorityInfo : nullptr;

            VkDeviceCreateInfo deviceInfo{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
            deviceInfo.queueCreateInfoCount = 1;
            deviceInfo.pQueueCreateInfos = &queueInfo;
            deviceInfo.enabledExtensionCount = static_cast<uint32_t>(deviceExtensionNames.size());
            deviceInfo.ppEnabledExtensionNames = deviceExtensionNames.empty() ? nullptr : deviceExtensionNames.data();

            vkResult = m_Vk.vkCreateDevice(m_PhysicalDevice, &deviceInfo, nullptr, &m_VkDevice);
            bool highPriorityQueue = globalPriorityExt != nullptr;
            if (globalPriorityExt && (vkResult != VK_SUCCESS || m_VkDevice == VK_NULL_HANDLE))
            {
                // VK_ERROR_NOT_PERMITTED (or a driver that rejects the chain):
                // fall back to a normal-priority queue rather than no device.
                m_Log.Print("vkCreateDevice with %s HIGH failed: %s (%d); retrying without queue priority",
                    globalPriorityExt, VkResultName(vkResult), static_cast<int>(vkResult));
                m_VkDevice = VK_NULL_HANDLE;
                queueInfo.pNext = nullptr;
                highPriorityQueue = false;
                vkResult = m_Vk.vkCreateDevice(m_PhysicalDevice, &deviceInfo, nullptr, &m_VkDevice);
            }
            if (vkResult != VK_SUCCESS || m_VkDevice == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateDevice failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }
            m_Log.Print("Vulkan graphics queue global priority: %s",
                highPriorityQueue ? "HIGH" : (globalPriorityExt ? "default (HIGH rejected)" : "default (extension unavailable)"));

            if (!LoadVkDevice("vkDestroyDevice", m_Vk.vkDestroyDevice) ||
                !LoadVkDevice("vkGetDeviceQueue", m_Vk.vkGetDeviceQueue) ||
                !LoadVkDevice("vkDeviceWaitIdle", m_Vk.vkDeviceWaitIdle) ||
                !LoadVkDevice("vkCreateCommandPool", m_Vk.vkCreateCommandPool) ||
                !LoadVkDevice("vkDestroyCommandPool", m_Vk.vkDestroyCommandPool) ||
                !LoadVkDevice("vkAllocateCommandBuffers", m_Vk.vkAllocateCommandBuffers) ||
                !LoadVkDevice("vkResetCommandBuffer", m_Vk.vkResetCommandBuffer) ||
                !LoadVkDevice("vkBeginCommandBuffer", m_Vk.vkBeginCommandBuffer) ||
                !LoadVkDevice("vkEndCommandBuffer", m_Vk.vkEndCommandBuffer) ||
                !LoadVkDevice("vkQueueSubmit", m_Vk.vkQueueSubmit) ||
                !LoadVkDevice("vkQueueWaitIdle", m_Vk.vkQueueWaitIdle) ||
                !LoadVkDevice("vkCreateFence", m_Vk.vkCreateFence) ||
                !LoadVkDevice("vkDestroyFence", m_Vk.vkDestroyFence) ||
                !LoadVkDevice("vkWaitForFences", m_Vk.vkWaitForFences) ||
                !LoadVkDevice("vkResetFences", m_Vk.vkResetFences) ||
                !LoadVkDevice("vkCreateImage", m_Vk.vkCreateImage) ||
                !LoadVkDevice("vkDestroyImage", m_Vk.vkDestroyImage) ||
                !LoadVkDevice("vkGetImageMemoryRequirements", m_Vk.vkGetImageMemoryRequirements) ||
                !LoadVkDevice("vkCreateBuffer", m_Vk.vkCreateBuffer) ||
                !LoadVkDevice("vkDestroyBuffer", m_Vk.vkDestroyBuffer) ||
                !LoadVkDevice("vkGetBufferMemoryRequirements", m_Vk.vkGetBufferMemoryRequirements) ||
                !LoadVkDevice("vkAllocateMemory", m_Vk.vkAllocateMemory) ||
                !LoadVkDevice("vkFreeMemory", m_Vk.vkFreeMemory) ||
                !LoadVkDevice("vkBindImageMemory", m_Vk.vkBindImageMemory) ||
                !LoadVkDevice("vkBindBufferMemory", m_Vk.vkBindBufferMemory) ||
                !LoadVkDevice("vkMapMemory", m_Vk.vkMapMemory) ||
                !LoadVkDevice("vkUnmapMemory", m_Vk.vkUnmapMemory) ||
                !LoadVkDevice("vkGetMemoryWin32HandlePropertiesKHR", m_Vk.vkGetMemoryWin32HandlePropertiesKHR) ||
                !LoadVkDevice("vkCmdPipelineBarrier", m_Vk.vkCmdPipelineBarrier) ||
                !LoadVkDevice("vkCmdBlitImage", m_Vk.vkCmdBlitImage) ||
                !LoadVkDevice("vkCmdCopyImageToBuffer", m_Vk.vkCmdCopyImageToBuffer) ||
                !LoadVkDevice("vkCmdClearColorImage", m_Vk.vkCmdClearColorImage) ||
                !LoadVkDevice("vkCreateImageView", m_Vk.vkCreateImageView) ||
                !LoadVkDevice("vkDestroyImageView", m_Vk.vkDestroyImageView) ||
                !LoadVkDevice("vkCreateSampler", m_Vk.vkCreateSampler) ||
                !LoadVkDevice("vkDestroySampler", m_Vk.vkDestroySampler) ||
                !LoadVkDevice("vkCreateShaderModule", m_Vk.vkCreateShaderModule) ||
                !LoadVkDevice("vkDestroyShaderModule", m_Vk.vkDestroyShaderModule) ||
                !LoadVkDevice("vkCreateRenderPass", m_Vk.vkCreateRenderPass) ||
                !LoadVkDevice("vkDestroyRenderPass", m_Vk.vkDestroyRenderPass) ||
                !LoadVkDevice("vkCreateFramebuffer", m_Vk.vkCreateFramebuffer) ||
                !LoadVkDevice("vkDestroyFramebuffer", m_Vk.vkDestroyFramebuffer) ||
                !LoadVkDevice("vkCreateDescriptorSetLayout", m_Vk.vkCreateDescriptorSetLayout) ||
                !LoadVkDevice("vkDestroyDescriptorSetLayout", m_Vk.vkDestroyDescriptorSetLayout) ||
                !LoadVkDevice("vkCreateDescriptorPool", m_Vk.vkCreateDescriptorPool) ||
                !LoadVkDevice("vkDestroyDescriptorPool", m_Vk.vkDestroyDescriptorPool) ||
                !LoadVkDevice("vkAllocateDescriptorSets", m_Vk.vkAllocateDescriptorSets) ||
                !LoadVkDevice("vkUpdateDescriptorSets", m_Vk.vkUpdateDescriptorSets) ||
                !LoadVkDevice("vkCreatePipelineLayout", m_Vk.vkCreatePipelineLayout) ||
                !LoadVkDevice("vkDestroyPipelineLayout", m_Vk.vkDestroyPipelineLayout) ||
                !LoadVkDevice("vkCreateGraphicsPipelines", m_Vk.vkCreateGraphicsPipelines) ||
                !LoadVkDevice("vkDestroyPipeline", m_Vk.vkDestroyPipeline) ||
                !LoadVkDevice("vkCmdBeginRenderPass", m_Vk.vkCmdBeginRenderPass) ||
                !LoadVkDevice("vkCmdEndRenderPass", m_Vk.vkCmdEndRenderPass) ||
                !LoadVkDevice("vkCmdBindPipeline", m_Vk.vkCmdBindPipeline) ||
                !LoadVkDevice("vkCmdBindDescriptorSets", m_Vk.vkCmdBindDescriptorSets) ||
                !LoadVkDevice("vkCmdPushConstants", m_Vk.vkCmdPushConstants) ||
                !LoadVkDevice("vkCmdSetViewport", m_Vk.vkCmdSetViewport) ||
                !LoadVkDevice("vkCmdSetScissor", m_Vk.vkCmdSetScissor) ||
                !LoadVkDevice("vkCmdDraw", m_Vk.vkCmdDraw))
            {
                return false;
            }

            m_Vk.vkGetDeviceQueue(m_VkDevice, m_GraphicsQueueFamily, 0, &m_GraphicsQueue);
            if (m_GraphicsQueue == VK_NULL_HANDLE)
            {
                m_Log.Print("vkGetDeviceQueue returned null graphics queue");
                return false;
            }

            m_Vk.vkGetPhysicalDeviceMemoryProperties(m_PhysicalDevice, &m_MemoryProperties);

            VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
            poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            poolInfo.queueFamilyIndex = m_GraphicsQueueFamily;
            vkResult = m_Vk.vkCreateCommandPool(m_VkDevice, &poolInfo, nullptr, &m_CommandPool);
            if (vkResult != VK_SUCCESS || m_CommandPool == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateCommandPool failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            VkCommandBufferAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            allocInfo.commandPool = m_CommandPool;
            allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocInfo.commandBufferCount = kHelperCommandBufferCount;
            vkResult = m_Vk.vkAllocateCommandBuffers(m_VkDevice, &allocInfo, m_CommandBuffers);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkAllocateCommandBuffers failed: %s (%d)", VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }
            m_CommandBuffer = m_CommandBuffers[0];

            VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
            uint32_t fencesCreated = 0;
            for (uint32_t i = 0; i < kHelperBlitSets; ++i)
            {
                vkResult = m_Vk.vkCreateFence(m_VkDevice, &fenceInfo, nullptr, &m_BlitFence[i]);
                if (vkResult != VK_SUCCESS || m_BlitFence[i] == VK_NULL_HANDLE)
                {
                    m_Log.Print("vkCreateFence set=%u failed: %s (%d)", i, VkResultName(vkResult), static_cast<int>(vkResult));
                    m_BlitFence[i] = VK_NULL_HANDLE;
                    break;
                }
                ++fencesCreated;
            }
            if (fencesCreated != kHelperBlitSets)
            {
                m_Log.Print("vkCreateFence: helper will WaitIdle before xrEndFrame");
                for (uint32_t i = 0; i < kHelperBlitSets; ++i)
                {
                    if (m_BlitFence[i] != VK_NULL_HANDLE && m_Vk.vkDestroyFence)
                        m_Vk.vkDestroyFence(m_VkDevice, m_BlitFence[i], nullptr);
                    m_BlitFence[i] = VK_NULL_HANDLE;
                }
            }

            m_Log.Print(
                "Created Vulkan device queueFamily=%u extensions=%zu commandBuffers=%u blitSets=%u blitFence=%u",
                m_GraphicsQueueFamily,
                enabledDeviceExtensions.size(),
                kHelperCommandBufferCount,
                kHelperBlitSets,
                fencesCreated);
            return true;
        }

        bool CreateSessionObjects()
        {
            XrGraphicsBindingVulkanKHR graphicsBinding{ XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR };
            graphicsBinding.instance = m_VkInstance;
            graphicsBinding.physicalDevice = m_PhysicalDevice;
            graphicsBinding.device = m_VkDevice;
            graphicsBinding.queueFamilyIndex = m_GraphicsQueueFamily;
            graphicsBinding.queueIndex = 0;

            XrSessionCreateInfo sessionInfo{ XR_TYPE_SESSION_CREATE_INFO };
            sessionInfo.next = &graphicsBinding;
            sessionInfo.systemId = m_SystemId;

            XrResult result = m_Xr.xrCreateSession(m_Instance, &sessionInfo, &m_Session);
            if (!Succeeded(m_Log, "xrCreateSession(Vulkan)", result) || m_Session == XR_NULL_HANDLE)
                return false;

            XrReferenceSpaceCreateInfo spaceInfo{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
            spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
            spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;

            result = m_Xr.xrCreateReferenceSpace(m_Session, &spaceInfo, &m_AppSpace);
            if (!Succeeded(m_Log, "xrCreateReferenceSpace(LOCAL)", result) || m_AppSpace == XR_NULL_HANDLE)
                return false;

            if (!m_InputBridge.InitializeSession(m_Session, m_AppSpace, m_HandTrackingExtensionEnabled, m_Log))
                return false;

            // Head-locked overlays (title texts): a quad in VIEW space stays fixed
            // to the display, with no per-frame pose prediction error.
            XrReferenceSpaceCreateInfo viewInfo{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
            viewInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
            viewInfo.poseInReferenceSpace.orientation.w = 1.0f;
            if (!Succeeded(m_Log, "xrCreateReferenceSpace(VIEW, head-locked overlays)",
                    m_Xr.xrCreateReferenceSpace(m_Session, &viewInfo, &m_OverlayViewSpace)))
                m_OverlayViewSpace = XR_NULL_HANDLE;

            // Room front for menus: the STAGE origin located in LOCAL gives the
            // play area's forward. Optional; without it menus face the head.
            XrReferenceSpaceCreateInfo stageInfo{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
            stageInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
            stageInfo.poseInReferenceSpace.orientation.w = 1.0f;
            if (!Succeeded(m_Log, "xrCreateReferenceSpace(STAGE, room front for menus)",
                    m_Xr.xrCreateReferenceSpace(m_Session, &stageInfo, &m_StageSpace)))
                m_StageSpace = XR_NULL_HANDLE;

            m_Log.Print("Created OpenXR Vulkan session and LOCAL reference space");
            m_Bridge.Update(L4D2VROpenXrBridgeStatus::SessionCreated, 0, 0, "OpenXR Vulkan session created");
            return true;
        }

        VkShaderModule CreateShaderModuleFromBase64(const char* base64, const char* name)
        {
            const std::vector<uint32_t> code = DecodeBase64Spirv(base64);
            if (code.empty())
            {
                m_Log.Print("Failed to decode %s SPIR-V", name);
                return VK_NULL_HANDLE;
            }

            VkShaderModuleCreateInfo createInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
            createInfo.codeSize = code.size() * sizeof(uint32_t);
            createInfo.pCode = code.data();

            VkShaderModule module = VK_NULL_HANDLE;
            VkResult result = m_Vk.vkCreateShaderModule(m_VkDevice, &createInfo, nullptr, &module);
            if (result != VK_SUCCESS || module == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateShaderModule(%s) failed: %s (%d)", name, VkResultName(result), static_cast<int>(result));
                return VK_NULL_HANDLE;
            }
            return module;
        }

        bool CreateShaderBlitPipeline(VkFormat colorFormat)
        {
            VkDescriptorSetLayoutBinding textureBinding{};
            textureBinding.binding = 0;
            textureBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            textureBinding.descriptorCount = 1;
            textureBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

            VkDescriptorSetLayoutCreateInfo descriptorLayoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
            descriptorLayoutInfo.bindingCount = 1;
            descriptorLayoutInfo.pBindings = &textureBinding;

            VkResult result = m_Vk.vkCreateDescriptorSetLayout(m_VkDevice, &descriptorLayoutInfo, nullptr, &m_BlitDescriptorSetLayout);
            if (result != VK_SUCCESS || m_BlitDescriptorSetLayout == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateDescriptorSetLayout(blit) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                return false;
            }

            VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
            samplerInfo.magFilter = VK_FILTER_LINEAR;
            samplerInfo.minFilter = VK_FILTER_LINEAR;
            samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            samplerInfo.minLod = 0.0f;
            samplerInfo.maxLod = 1.0f;

            result = m_Vk.vkCreateSampler(m_VkDevice, &samplerInfo, nullptr, &m_BlitSampler);
            if (result != VK_SUCCESS || m_BlitSampler == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateSampler(blit) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                return false;
            }

            VkDescriptorPoolSize poolSize{};
            poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            poolSize.descriptorCount = kBlitDescriptorSetCount;

            VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            poolInfo.maxSets = kBlitDescriptorSetCount;
            poolInfo.poolSizeCount = 1;
            poolInfo.pPoolSizes = &poolSize;

            result = m_Vk.vkCreateDescriptorPool(m_VkDevice, &poolInfo, nullptr, &m_BlitDescriptorPool);
            if (result != VK_SUCCESS || m_BlitDescriptorPool == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateDescriptorPool(blit) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                return false;
            }

            std::array<VkDescriptorSetLayout, kBlitDescriptorSetCount> descriptorLayouts{};
            descriptorLayouts.fill(m_BlitDescriptorSetLayout);
            VkDescriptorSetAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            allocInfo.descriptorPool = m_BlitDescriptorPool;
            allocInfo.descriptorSetCount = static_cast<uint32_t>(descriptorLayouts.size());
            allocInfo.pSetLayouts = descriptorLayouts.data();

            result = m_Vk.vkAllocateDescriptorSets(m_VkDevice, &allocInfo, m_BlitDescriptorSets.data());
            if (result != VK_SUCCESS)
            {
                m_Log.Print("vkAllocateDescriptorSets(blit) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                return false;
            }

            VkAttachmentDescription colorAttachment{};
            colorAttachment.format = colorFormat;
            colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
            colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            colorAttachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            colorAttachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

            VkAttachmentReference colorRef{};
            colorRef.attachment = 0;
            colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &colorRef;

            VkRenderPassCreateInfo renderPassInfo{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
            renderPassInfo.attachmentCount = 1;
            renderPassInfo.pAttachments = &colorAttachment;
            renderPassInfo.subpassCount = 1;
            renderPassInfo.pSubpasses = &subpass;

            result = m_Vk.vkCreateRenderPass(m_VkDevice, &renderPassInfo, nullptr, &m_BlitRenderPass);
            if (result != VK_SUCCESS || m_BlitRenderPass == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateRenderPass(blit) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                return false;
            }

            VkPushConstantRange pushRange{};
            pushRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            pushRange.size = sizeof(float) * 4;

            VkPipelineLayoutCreateInfo pipelineLayoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
            pipelineLayoutInfo.setLayoutCount = 1;
            pipelineLayoutInfo.pSetLayouts = &m_BlitDescriptorSetLayout;
            pipelineLayoutInfo.pushConstantRangeCount = 1;
            pipelineLayoutInfo.pPushConstantRanges = &pushRange;

            result = m_Vk.vkCreatePipelineLayout(m_VkDevice, &pipelineLayoutInfo, nullptr, &m_BlitPipelineLayout);
            if (result != VK_SUCCESS || m_BlitPipelineLayout == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreatePipelineLayout(blit) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                return false;
            }

            VkShaderModule vertexShader = CreateShaderModuleFromBase64(kOpenXrBlitVertSpvBase64, "blit vertex");
            VkShaderModule vertexFlipShader = CreateShaderModuleFromBase64(kOpenXrBlitVertFlipSpvBase64, "blit vertex Y-flip");
            VkShaderModule fragmentShader = CreateShaderModuleFromBase64(kOpenXrBlitFragSpvBase64, "blit fragment");
            if (vertexShader == VK_NULL_HANDLE || vertexFlipShader == VK_NULL_HANDLE || fragmentShader == VK_NULL_HANDLE)
            {
                if (vertexShader != VK_NULL_HANDLE)
                    m_Vk.vkDestroyShaderModule(m_VkDevice, vertexShader, nullptr);
                if (vertexFlipShader != VK_NULL_HANDLE)
                    m_Vk.vkDestroyShaderModule(m_VkDevice, vertexFlipShader, nullptr);
                if (fragmentShader != VK_NULL_HANDLE)
                    m_Vk.vkDestroyShaderModule(m_VkDevice, fragmentShader, nullptr);
                return false;
            }

            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vertexShader;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = fragmentShader;
            stages[1].pName = "main";

            VkPipelineVertexInputStateCreateInfo vertexInput{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
            VkPipelineInputAssemblyStateCreateInfo inputAssembly{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
            inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

            VkPipelineViewportStateCreateInfo viewportState{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
            viewportState.viewportCount = 1;
            viewportState.scissorCount = 1;

            VkPipelineRasterizationStateCreateInfo rasterizer{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
            rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
            rasterizer.cullMode = VK_CULL_MODE_NONE;
            rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rasterizer.lineWidth = 1.0f;

            VkPipelineMultisampleStateCreateInfo multisample{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
            multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

            VkPipelineColorBlendAttachmentState colorBlendAttachment{};
            colorBlendAttachment.colorWriteMask =
                VK_COLOR_COMPONENT_R_BIT |
                VK_COLOR_COMPONENT_G_BIT |
                VK_COLOR_COMPONENT_B_BIT |
                VK_COLOR_COMPONENT_A_BIT;

            VkPipelineColorBlendStateCreateInfo colorBlend{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
            colorBlend.attachmentCount = 1;
            colorBlend.pAttachments = &colorBlendAttachment;

            VkDynamicState dynamicStates[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
            VkPipelineDynamicStateCreateInfo dynamicState{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
            dynamicState.dynamicStateCount = ARRAYSIZE(dynamicStates);
            dynamicState.pDynamicStates = dynamicStates;

            VkGraphicsPipelineCreateInfo pipelineInfo{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
            pipelineInfo.stageCount = ARRAYSIZE(stages);
            pipelineInfo.pStages = stages;
            pipelineInfo.pVertexInputState = &vertexInput;
            pipelineInfo.pInputAssemblyState = &inputAssembly;
            pipelineInfo.pViewportState = &viewportState;
            pipelineInfo.pRasterizationState = &rasterizer;
            pipelineInfo.pMultisampleState = &multisample;
            pipelineInfo.pColorBlendState = &colorBlend;
            pipelineInfo.pDynamicState = &dynamicState;
            pipelineInfo.layout = m_BlitPipelineLayout;
            pipelineInfo.renderPass = m_BlitRenderPass;
            pipelineInfo.subpass = 0;

            result = m_Vk.vkCreateGraphicsPipelines(m_VkDevice, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_BlitPipeline);
            stages[0].module = vertexFlipShader;
            const VkResult flipResult = m_Vk.vkCreateGraphicsPipelines(
                m_VkDevice, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_BlitPipelineFlipY);

            // Box-downsample variants (eye blits with OpenXRHelperDownsample=box).
            // Optional: on failure the eye blit keeps the plain pipeline.
            VkShaderModule boxShader = CreateShaderModuleFromBase64(kOpenXrBlitBoxFragSpvBase64, "blit box fragment");
            if (boxShader != VK_NULL_HANDLE)
            {
                stages[1].module = boxShader;
                stages[0].module = vertexShader;
                if (m_Vk.vkCreateGraphicsPipelines(m_VkDevice, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_BlitPipelineBox) != VK_SUCCESS)
                    m_BlitPipelineBox = VK_NULL_HANDLE;
                stages[0].module = vertexFlipShader;
                if (m_Vk.vkCreateGraphicsPipelines(m_VkDevice, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_BlitPipelineBoxFlipY) != VK_SUCCESS)
                    m_BlitPipelineBoxFlipY = VK_NULL_HANDLE;
                m_Vk.vkDestroyShaderModule(m_VkDevice, boxShader, nullptr);
            }
            m_Log.Print("Box downsample blit pipeline=%u flipPipeline=%u",
                m_BlitPipelineBox != VK_NULL_HANDLE ? 1u : 0u,
                m_BlitPipelineBoxFlipY != VK_NULL_HANDLE ? 1u : 0u);

            m_Vk.vkDestroyShaderModule(m_VkDevice, fragmentShader, nullptr);
            m_Vk.vkDestroyShaderModule(m_VkDevice, vertexFlipShader, nullptr);
            m_Vk.vkDestroyShaderModule(m_VkDevice, vertexShader, nullptr);

            if (result != VK_SUCCESS || m_BlitPipeline == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateGraphicsPipelines(blit) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                if (m_BlitPipelineFlipY != VK_NULL_HANDLE && m_Vk.vkDestroyPipeline)
                {
                    m_Vk.vkDestroyPipeline(m_VkDevice, m_BlitPipelineFlipY, nullptr);
                    m_BlitPipelineFlipY = VK_NULL_HANDLE;
                }
                return false;
            }
            if (flipResult != VK_SUCCESS || m_BlitPipelineFlipY == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateGraphicsPipelines(blit Y-flip) failed: %s (%d)", VkResultName(flipResult), static_cast<int>(flipResult));
                m_BlitPipelineFlipY = VK_NULL_HANDLE;
            }

            m_Log.Print("Created sRGB-correct Vulkan blit pipeline for swapchain format=%u flipPipeline=%u",
                static_cast<unsigned int>(colorFormat),
                m_BlitPipelineFlipY != VK_NULL_HANDLE ? 1u : 0u);
            return true;
        }

        void DestroySwapchainRenderTargets(VulkanEyeSwapchain& swapchain)
        {
            for (VkFramebuffer framebuffer : swapchain.framebuffers)
            {
                if (framebuffer != VK_NULL_HANDLE && m_Vk.vkDestroyFramebuffer)
                    m_Vk.vkDestroyFramebuffer(m_VkDevice, framebuffer, nullptr);
            }
            swapchain.framebuffers.clear();

            for (VkImageView view : swapchain.imageViews)
            {
                if (view != VK_NULL_HANDLE && m_Vk.vkDestroyImageView)
                    m_Vk.vkDestroyImageView(m_VkDevice, view, nullptr);
            }
            swapchain.imageViews.clear();
        }

        bool CreateSwapchainRenderTargets(VulkanEyeSwapchain& swapchain)
        {
            if (!m_UseShaderBlit)
                return true;

            swapchain.imageViews.assign(swapchain.images.size(), VK_NULL_HANDLE);
            swapchain.framebuffers.assign(swapchain.images.size(), VK_NULL_HANDLE);

            for (size_t i = 0; i < swapchain.images.size(); ++i)
            {
                VkImageViewCreateInfo viewInfo{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
                viewInfo.image = swapchain.images[i].image;
                viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
                viewInfo.format = swapchain.format;
                viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                viewInfo.subresourceRange.levelCount = 1;
                viewInfo.subresourceRange.layerCount = 1;

                VkResult result = m_Vk.vkCreateImageView(m_VkDevice, &viewInfo, nullptr, &swapchain.imageViews[i]);
                if (result != VK_SUCCESS || swapchain.imageViews[i] == VK_NULL_HANDLE)
                {
                    m_Log.Print("vkCreateImageView(swapchain) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                    return false;
                }

                VkFramebufferCreateInfo framebufferInfo{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
                framebufferInfo.renderPass = m_BlitRenderPass;
                framebufferInfo.attachmentCount = 1;
                framebufferInfo.pAttachments = &swapchain.imageViews[i];
                framebufferInfo.width = swapchain.width;
                framebufferInfo.height = swapchain.height;
                framebufferInfo.layers = 1;

                result = m_Vk.vkCreateFramebuffer(m_VkDevice, &framebufferInfo, nullptr, &swapchain.framebuffers[i]);
                if (result != VK_SUCCESS || swapchain.framebuffers[i] == VK_NULL_HANDLE)
                {
                    m_Log.Print("vkCreateFramebuffer(swapchain) failed: %s (%d)", VkResultName(result), static_cast<int>(result));
                    return false;
                }
            }

            return true;
        }

        bool CreateSwapchains()
        {
            uint32_t formatCount = 0;
            XrResult result = m_Xr.xrEnumerateSwapchainFormats(m_Session, 0, &formatCount, nullptr);
            if (!Succeeded(m_Log, "xrEnumerateSwapchainFormats(count)", result) || formatCount == 0)
                return false;

            std::vector<int64_t> formats(formatCount);
            result = m_Xr.xrEnumerateSwapchainFormats(m_Session, formatCount, &formatCount, formats.data());
            if (!Succeeded(m_Log, "xrEnumerateSwapchainFormats(data)", result) || formatCount == 0)
                return false;

            std::ostringstream formatList;
            for (size_t i = 0; i < formats.size(); ++i)
            {
                if (i != 0)
                    formatList << ",";
                formatList << formats[i];
            }
            m_Log.Print("Runtime swapchain VkFormats=%s", formatList.str().c_str());

            // Game eye textures are UNORM but hold sRGB-encoded D3D9 color. Blit
            // through the shader (srgbToLinear sample -> sRGB attachment) so the
            // compositor matches desktop gamma. UNORM swapchain + transfer blit
            // looked too bright on WMR OpenXR.
            const std::array<VkFormat, 4> preferredFormats = {
                VK_FORMAT_B8G8R8A8_SRGB,
                VK_FORMAT_R8G8B8A8_SRGB,
                VK_FORMAT_B8G8R8A8_UNORM,
                VK_FORMAT_R8G8B8A8_UNORM
            };

            VkFormat selectedFormat = static_cast<VkFormat>(formats[0]);
            for (VkFormat preferred : preferredFormats)
            {
                if (std::find(formats.begin(), formats.end(), static_cast<int64_t>(preferred)) != formats.end())
                {
                    selectedFormat = preferred;
                    break;
                }
            }

            m_Log.Print("Selected swapchain VkFormat=%u", static_cast<unsigned int>(selectedFormat));
            m_SelectedSwapchainFormat = selectedFormat;
            m_UseShaderBlit = IsSrgbVkFormat(selectedFormat);
            if (m_UseShaderBlit && !CreateShaderBlitPipeline(selectedFormat))
                return false;

            m_Eyes.resize(2);
            for (size_t eye = 0; eye < m_Eyes.size(); ++eye)
            {
                uint32_t width = 0;
                uint32_t height = 0;
                ChooseOpenXrSwapchainExtent(m_ViewConfigs[eye], width, height);
                if (!CreateEyeSwapchain(eye, width, height))
                    return false;
            }

            return true;
        }

        // One eye swapchain at width x height in the format CreateSwapchains
        // selected (render targets for the sRGB shader blit included).
        bool CreateEyeSwapchain(size_t eye, uint32_t width, uint32_t height)
        {
            if (eye >= m_Eyes.size() || eye >= m_ViewConfigs.size())
                return false;
            const VkFormat selectedFormat = m_SelectedSwapchainFormat;
            VulkanEyeSwapchain& swapchain = m_Eyes[eye];
            const XrViewConfigurationView& view = m_ViewConfigs[eye];
            XrResult result = XR_SUCCESS;
            swapchain.width = width;
            swapchain.height = height;
            swapchain.format = selectedFormat;

            XrSwapchainCreateInfo createInfo{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
            createInfo.usageFlags =
                XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
                XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT |
                XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
            createInfo.format = static_cast<int64_t>(selectedFormat);
            createInfo.sampleCount = std::max(1u, view.recommendedSwapchainSampleCount);
            createInfo.width = swapchain.width;
            createInfo.height = swapchain.height;
            createInfo.faceCount = 1;
            createInfo.arraySize = 1;
            createInfo.mipCount = 1;

            result = m_Xr.xrCreateSwapchain(m_Session, &createInfo, &swapchain.handle);
            swapchain.supportsTransferSrc = XR_SUCCEEDED(result) && swapchain.handle != XR_NULL_HANDLE;
            if (!swapchain.supportsTransferSrc)
            {
                m_Log.Print("xrCreateSwapchain(Vulkan transfer-src) failed result=%d; retrying without readback usage",
                    static_cast<int>(result));
                swapchain.handle = XR_NULL_HANDLE;
                createInfo.usageFlags =
                    XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
                    XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
                result = m_Xr.xrCreateSwapchain(m_Session, &createInfo, &swapchain.handle);
            }
            if (!Succeeded(m_Log, "xrCreateSwapchain(Vulkan)", result) || swapchain.handle == XR_NULL_HANDLE)
                return false;

            uint32_t imageCount = 0;
            result = m_Xr.xrEnumerateSwapchainImages(swapchain.handle, 0, &imageCount, nullptr);
            if (!Succeeded(m_Log, "xrEnumerateSwapchainImages(count)", result) || imageCount == 0)
                return false;

            swapchain.images.assign(imageCount, XrSwapchainImageVulkanKHR{ XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR });
            result = m_Xr.xrEnumerateSwapchainImages(
                swapchain.handle,
                imageCount,
                &imageCount,
                reinterpret_cast<XrSwapchainImageBaseHeader*>(swapchain.images.data()));
            if (!Succeeded(m_Log, "xrEnumerateSwapchainImages(data)", result) || imageCount == 0)
                return false;

            swapchain.images.resize(imageCount);
            swapchain.layouts.assign(imageCount, VK_IMAGE_LAYOUT_UNDEFINED);
            if (!CreateSwapchainRenderTargets(swapchain))
                return false;

            m_Log.Print(
                "Created Vulkan eye %zu swapchain %ux%u images=%u transferSrc=%u",
                eye,
                swapchain.width,
                swapchain.height,
                imageCount,
                swapchain.supportsTransferSrc ? 1u : 0u);
            return true;
        }

        void DestroyEyeSwapchain(VulkanEyeSwapchain& swapchain)
        {
            DestroySwapchainRenderTargets(swapchain);
            swapchain.images.clear();
            swapchain.layouts.clear();
            if (swapchain.handle != XR_NULL_HANDLE && m_Xr.xrDestroySwapchain)
                m_Xr.xrDestroySwapchain(swapchain.handle);
            swapchain.handle = XR_NULL_HANDLE;
        }

        void RefreshVisibilityMask()
        {
            if (!m_VisibilityMaskExtensionEnabled || !m_Xr.xrGetVisibilityMaskKHR
                || m_Session == XR_NULL_HANDLE || !m_SessionRunning)
            {
                if (!m_VisibilityMaskLogged)
                {
                    m_VisibilityMaskLogged = true;
                    m_Log.Print("XR_KHR_visibility_mask not available; hidden-area mesh will not be published");
                }
                return;
            }

            L4D2VROpenXrVisibilityMaskDesc desc{};
            FetchHiddenVisibilityMask(m_Xr, m_Session, desc, m_Log);
            desc.valid = 1u;
            m_Bridge.PublishVisibilityMask(desc);
            m_Log.Print(
                "XR_KHR_visibility_mask published Lverts=%u Rverts=%u",
                desc.eyes[L4D2VR_OPENXR_EYE_LEFT].vertexCount,
                desc.eyes[L4D2VR_OPENXR_EYE_RIGHT].vertexCount);
        }

        bool PollEvents(bool& shouldExit)
        {
            XrEventDataBuffer event{ XR_TYPE_EVENT_DATA_BUFFER };
            while (true)
            {
                event = XrEventDataBuffer{ XR_TYPE_EVENT_DATA_BUFFER };
                const XrResult result = m_Xr.xrPollEvent(m_Instance, &event);
                if (result == XR_EVENT_UNAVAILABLE)
                    return true;
                if (!Succeeded(m_Log, "xrPollEvent", result))
                    return false;

                switch (event.type)
                {
                case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
                    m_Log.Print("OpenXR instance loss pending");
                    shouldExit = true;
                    return true;

                case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED:
                {
                    const auto& changed = *reinterpret_cast<const XrEventDataSessionStateChanged*>(&event);
                    m_SessionState = changed.state;
                    m_Log.Print("Session state changed: %d", static_cast<int>(m_SessionState));

                    if (m_SessionState == XR_SESSION_STATE_READY && !m_SessionRunning)
                    {
                        XrSessionBeginInfo beginInfo{ XR_TYPE_SESSION_BEGIN_INFO };
                        beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                        if (!Succeeded(m_Log, "xrBeginSession", m_Xr.xrBeginSession(m_Session, &beginInfo)))
                            return false;
                        m_SessionRunning = true;
                        if (m_VisibilityMaskExtensionEnabled)
                            m_VisibilityMaskDirty = true;
                        m_Log.Print("OpenXR Vulkan session running");
                        m_Bridge.Update(L4D2VROpenXrBridgeStatus::SessionRunning, 0, 0, "OpenXR Vulkan session running");
                    }
                    else if (m_SessionState == XR_SESSION_STATE_STOPPING && m_SessionRunning)
                    {
                        if (!Succeeded(m_Log, "xrEndSession", m_Xr.xrEndSession(m_Session)))
                            return false;
                        m_SessionRunning = false;
                        m_Log.Print("OpenXR Vulkan session stopped");
                    }
                    else if (m_SessionState == XR_SESSION_STATE_EXITING ||
                        m_SessionState == XR_SESSION_STATE_LOSS_PENDING)
                    {
                        shouldExit = true;
                    }
                    break;
                }

                case XR_TYPE_EVENT_DATA_VISIBILITY_MASK_CHANGED_KHR:
                    m_Log.Print("OpenXR visibility mask changed");
                    m_VisibilityMaskDirty = true;
                    break;

                default:
                    break;
                }
            }
        }

        bool ParentStillAlive() const
        {
            return ParentProcessStillAlive(m_ParentProcess);
        }

        void DestroyImportedGameEye(VulkanGameEyeTexture& eye)
        {
            if (eye.ownsImport)
            {
                if (eye.view != VK_NULL_HANDLE && m_Vk.vkDestroyImageView)
                    m_Vk.vkDestroyImageView(m_VkDevice, eye.view, nullptr);
                if (eye.image != VK_NULL_HANDLE && m_Vk.vkDestroyImage)
                    m_Vk.vkDestroyImage(m_VkDevice, eye.image, nullptr);
                if (eye.memory != VK_NULL_HANDLE && m_Vk.vkFreeMemory)
                    m_Vk.vkFreeMemory(m_VkDevice, eye.memory, nullptr);
            }
            eye = VulkanGameEyeTexture{};
        }

        bool FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags preferred, uint32_t& outIndex) const
        {
            for (uint32_t i = 0; i < m_MemoryProperties.memoryTypeCount; ++i)
            {
                if ((typeBits & (1u << i)) &&
                    (m_MemoryProperties.memoryTypes[i].propertyFlags & preferred) == preferred)
                {
                    outIndex = i;
                    return true;
                }
            }
            for (uint32_t i = 0; i < m_MemoryProperties.memoryTypeCount; ++i)
            {
                if (typeBits & (1u << i))
                {
                    outIndex = i;
                    return true;
                }
            }
            return false;
        }

        struct VulkanImageDumpTarget
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkDeviceSize size = 0;
            uint32_t width = 0;
            uint32_t height = 0;
            VkFormat format = VK_FORMAT_UNDEFINED;
            std::string path;
            std::string label;
        };

        uint32_t DebugVkFormatBytesPerPixel(VkFormat format) const
        {
            switch (format)
            {
            case VK_FORMAT_B8G8R8A8_UNORM:
            case VK_FORMAT_B8G8R8A8_SRGB:
            case VK_FORMAT_R8G8B8A8_UNORM:
            case VK_FORMAT_R8G8B8A8_SRGB:
                return 4;
            default:
                return 0;
            }
        }

        bool FindExactMemoryType(uint32_t typeBits, VkMemoryPropertyFlags required, uint32_t& outIndex) const
        {
            for (uint32_t i = 0; i < m_MemoryProperties.memoryTypeCount; ++i)
            {
                if ((typeBits & (1u << i)) &&
                    (m_MemoryProperties.memoryTypes[i].propertyFlags & required) == required)
                {
                    outIndex = i;
                    return true;
                }
            }
            return false;
        }

        void DestroyImageDumpTarget(VulkanImageDumpTarget& target)
        {
            if (target.buffer != VK_NULL_HANDLE && m_Vk.vkDestroyBuffer)
                m_Vk.vkDestroyBuffer(m_VkDevice, target.buffer, nullptr);
            if (target.memory != VK_NULL_HANDLE && m_Vk.vkFreeMemory)
                m_Vk.vkFreeMemory(m_VkDevice, target.memory, nullptr);
            target = VulkanImageDumpTarget{};
        }

        bool CreateImageDumpTarget(
            const char* label,
            uint32_t eyeIndex,
            uint32_t frameIndex,
            uint32_t width,
            uint32_t height,
            VkFormat format,
            VulkanImageDumpTarget& target)
        {
            if (!label || width == 0 || height == 0 || DebugVkFormatBytesPerPixel(format) == 0)
            {
                m_Log.Print("[OpenXR][ImageDump] skip label=%s unsupported format=%u size=%ux%u",
                    label ? label : "?", static_cast<unsigned int>(format), width, height);
                return false;
            }

            ::CreateDirectoryA("openxr_eye_debug", nullptr);
            char path[MAX_PATH] = {};
            std::snprintf(
                path,
                sizeof(path),
                "openxr_eye_debug\\openxr_%08u_helper_%s_%s.bmp",
                frameIndex,
                EyeName(eyeIndex),
                label);

            target.width = width;
            target.height = height;
            target.format = format;
            target.size = static_cast<VkDeviceSize>(width) * static_cast<VkDeviceSize>(height) * 4ull;
            target.path = path;
            target.label = label;

            VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
            bufferInfo.size = target.size;
            bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            VkResult result = m_Vk.vkCreateBuffer(m_VkDevice, &bufferInfo, nullptr, &target.buffer);
            if (result != VK_SUCCESS || target.buffer == VK_NULL_HANDLE)
            {
                m_Log.Print("[OpenXR][ImageDump] vkCreateBuffer label=%s failed: %s (%d)",
                    label, VkResultName(result), static_cast<int>(result));
                target = VulkanImageDumpTarget{};
                return false;
            }

            VkMemoryRequirements memoryRequirements{};
            m_Vk.vkGetBufferMemoryRequirements(m_VkDevice, target.buffer, &memoryRequirements);
            uint32_t memoryTypeIndex = 0;
            if (!FindExactMemoryType(
                memoryRequirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                memoryTypeIndex))
            {
                m_Log.Print("[OpenXR][ImageDump] no host-coherent staging memory label=%s memBits=0x%X",
                    label, memoryRequirements.memoryTypeBits);
                DestroyImageDumpTarget(target);
                return false;
            }

            VkMemoryAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            allocInfo.allocationSize = memoryRequirements.size;
            allocInfo.memoryTypeIndex = memoryTypeIndex;
            result = m_Vk.vkAllocateMemory(m_VkDevice, &allocInfo, nullptr, &target.memory);
            if (result != VK_SUCCESS || target.memory == VK_NULL_HANDLE)
            {
                m_Log.Print("[OpenXR][ImageDump] vkAllocateMemory label=%s failed: %s (%d)",
                    label, VkResultName(result), static_cast<int>(result));
                DestroyImageDumpTarget(target);
                return false;
            }

            result = m_Vk.vkBindBufferMemory(m_VkDevice, target.buffer, target.memory, 0);
            if (result != VK_SUCCESS)
            {
                m_Log.Print("[OpenXR][ImageDump] vkBindBufferMemory label=%s failed: %s (%d)",
                    label, VkResultName(result), static_cast<int>(result));
                DestroyImageDumpTarget(target);
                return false;
            }

            return true;
        }

        void CmdCopyImageToDumpTarget(
            VkImage image,
            VkImageLayout oldLayout,
            VkImageLayout restoreLayout,
            VulkanImageDumpTarget& target)
        {
            if (image == VK_NULL_HANDLE || target.buffer == VK_NULL_HANDLE)
                return;

            CmdTransitionImage(
                image,
                oldLayout,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                0,
                VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);

            VkBufferImageCopy copyRegion{};
            copyRegion.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            copyRegion.imageSubresource.layerCount = 1;
            copyRegion.imageExtent = { target.width, target.height, 1 };
            m_Vk.vkCmdCopyImageToBuffer(
                m_CommandBuffer,
                image,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                target.buffer,
                1,
                &copyRegion);

            CmdTransitionImage(
                image,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                restoreLayout,
                VK_ACCESS_TRANSFER_READ_BIT,
                0,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        }

        static bool DebugVkConvertPixelToBgra(
            const uint8_t* src,
            VkFormat format,
            uint8_t& b,
            uint8_t& g,
            uint8_t& r,
            uint8_t& a)
        {
            switch (format)
            {
            case VK_FORMAT_B8G8R8A8_UNORM:
            case VK_FORMAT_B8G8R8A8_SRGB:
                b = src[0];
                g = src[1];
                r = src[2];
                a = src[3];
                return true;
            case VK_FORMAT_R8G8B8A8_UNORM:
            case VK_FORMAT_R8G8B8A8_SRGB:
                r = src[0];
                g = src[1];
                b = src[2];
                a = src[3];
                return true;
            default:
                return false;
            }
        }

        static bool WriteImageDumpBmp(
            const std::string& path,
            uint32_t width,
            uint32_t height,
            VkFormat format,
            const void* pixels)
        {
            if (!pixels || width == 0 || height == 0)
                return false;

            FILE* file = nullptr;
            if (fopen_s(&file, path.c_str(), "wb") != 0 || !file)
                return false;

            auto writeLe16 = [](uint8_t* dst, uint16_t value)
                {
                    dst[0] = static_cast<uint8_t>(value & 0xFFu);
                    dst[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
                };
            auto writeLe32 = [](uint8_t* dst, uint32_t value)
                {
                    dst[0] = static_cast<uint8_t>(value & 0xFFu);
                    dst[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
                    dst[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
                    dst[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
                };

            const uint32_t outPitch = width * 4u;
            const uint32_t pixelBytes = outPitch * height;
            const uint32_t fileBytes = 54u + pixelBytes;
            uint8_t header[54] = {};
            header[0] = 'B';
            header[1] = 'M';
            writeLe32(header + 2, fileBytes);
            writeLe32(header + 10, 54u);
            writeLe32(header + 14, 40u);
            writeLe32(header + 18, width);
            writeLe32(header + 22, static_cast<uint32_t>(-static_cast<int32_t>(height)));
            writeLe16(header + 26, 1u);
            writeLe16(header + 28, 32u);
            writeLe32(header + 34, pixelBytes);
            fwrite(header, 1, sizeof(header), file);

            const uint8_t* srcBase = static_cast<const uint8_t*>(pixels);
            std::vector<uint8_t> row(outPitch);
            for (uint32_t y = 0; y < height; ++y)
            {
                const uint8_t* srcRow = srcBase + static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
                for (uint32_t x = 0; x < width; ++x)
                {
                    uint8_t b = 0, g = 0, r = 0, a = 0xFF;
                    if (!DebugVkConvertPixelToBgra(srcRow + static_cast<size_t>(x) * 4u, format, b, g, r, a))
                    {
                        fclose(file);
                        return false;
                    }
                    uint8_t* dst = row.data() + static_cast<size_t>(x) * 4u;
                    dst[0] = b;
                    dst[1] = g;
                    dst[2] = r;
                    dst[3] = a;
                }
                fwrite(row.data(), 1, row.size(), file);
            }

            fclose(file);
            return true;
        }

        void CompleteImageDumpTarget(VulkanImageDumpTarget& target)
        {
            if (target.buffer == VK_NULL_HANDLE || target.memory == VK_NULL_HANDLE)
                return;

            void* mapped = nullptr;
            VkResult result = m_Vk.vkMapMemory(m_VkDevice, target.memory, 0, target.size, 0, &mapped);
            if (result != VK_SUCCESS || !mapped)
            {
                m_Log.Print("[OpenXR][ImageDump] vkMapMemory label=%s failed: %s (%d)",
                    target.label.c_str(), VkResultName(result), static_cast<int>(result));
                DestroyImageDumpTarget(target);
                return;
            }

            std::vector<uint8_t> pixels;
            try
            {
                pixels.resize(static_cast<size_t>(target.size));
                std::memcpy(pixels.data(), mapped, static_cast<size_t>(target.size));
            }
            catch (...)
            {
                m_Vk.vkUnmapMemory(m_VkDevice, target.memory);
                m_Log.Print("[OpenXR][ImageDump] failed to stage async write label=%s bytes=%llu",
                    target.label.c_str(), static_cast<unsigned long long>(target.size));
                DestroyImageDumpTarget(target);
                return;
            }

            m_Vk.vkUnmapMemory(m_VkDevice, target.memory);

            const std::string path = target.path;
            const std::string label = target.label;
            const uint32_t width = target.width;
            const uint32_t height = target.height;
            const VkFormat format = target.format;
            m_Log.Print("[OpenXR][ImageDump] queued async write %s label=%s size=%ux%u format=%u bytes=%llu",
                path.c_str(), label.c_str(), width, height, static_cast<unsigned int>(format),
                static_cast<unsigned long long>(target.size));
            DestroyImageDumpTarget(target);

            std::thread(
                [path, label, width, height, format, pixels = std::move(pixels)]() mutable
                {
                    const bool wrote = OpenXrVulkanSubmitProbe::WriteImageDumpBmp(
                        path,
                        width,
                        height,
                        format,
                        pixels.data());
                    if (!wrote)
                    {
                        char line[512] = {};
                        std::snprintf(
                            line,
                            sizeof(line),
                            "[OpenXR][ImageDump] async write failed path=%s label=%s\n",
                            path.c_str(),
                            label.c_str());
                        OutputDebugStringA(line);
                    }
                }).detach();
        }

        bool IsSyntheticOpenXrSharedFrame(uint32_t frameId) const
        {
            return frameId == 0 || (frameId & 0x80000000u) != 0;
        }

        static bool DebugImageDumpEnabled()
        {
            static const bool enabled = []() {
                char env[16] = {};
                const DWORD n = GetEnvironmentVariableA("L4D2VR_DUMP_OPENXR_EYES", env, sizeof(env));
                return n > 0 && n < sizeof(env) &&
                    (env[0] == '1' || env[0] == 't' || env[0] == 'T' || env[0] == 'y' || env[0] == 'Y');
            }();
            return enabled;
        }

        bool ShouldDumpOpenXrDebugImages(uint32_t eyeIndex, uint32_t frameIndex, uint32_t sharedFrameId)
        {
            // Off by default. Each dump writes four uncompressed HMD BMPs (~24MB
            // each) into VR\openxr_helper64\openxr_eye_debug and never deletes
            // them, so helper restarts accumulated ~16GB on the install.
            // Set L4D2VR_DUMP_OPENXR_EYES=1 to capture one left/right
            // source+swapchain pair after 30s of real game frames.
            if (!DebugImageDumpEnabled())
                return false;

            if (m_DebugImageDumpCompleted)
                return false;

            const ULONGLONG now = GetTickCount64();
            if (IsSyntheticOpenXrSharedFrame(sharedFrameId))
            {
                if (m_DebugImageDumpStartMs != 0)
                {
                    m_Log.Print("[OpenXR][ImageDump] reset helper dump timer after synthetic/pre-game shared frame=%u",
                        sharedFrameId);
                    m_DebugImageDumpStartMs = 0;
                    m_DebugImageDumpStartSharedFrameId = 0;
                    m_DebugImageDumpEyeMask = 0;
                }
                if (m_DebugImageDumpWaitingGameFrameLogMs == 0 ||
                    now - m_DebugImageDumpWaitingGameFrameLogMs >= 5000ull)
                {
                    m_DebugImageDumpWaitingGameFrameLogMs = now;
                    m_Log.Print("[OpenXR][ImageDump] waiting for real game shared frame before helper dump currentSharedFrame=%u helperFrame=%u",
                        sharedFrameId, frameIndex);
                }
                return false;
            }

            if (m_DebugImageDumpStartMs == 0)
            {
                m_DebugImageDumpStartMs = now;
                m_DebugImageDumpStartSharedFrameId = sharedFrameId;
                m_Log.Print("[OpenXR][ImageDump] armed; dumping helper source/swapchain images once after 30s of real game shared frames startSharedFrame=%u helperFrame=%u",
                    sharedFrameId, frameIndex);
                return false;
            }

            if (now - m_DebugImageDumpStartMs < 30000ull)
                return false;

            const uint32_t bit = 1u << eyeIndex;
            if ((m_DebugImageDumpEyeMask & bit) != 0)
                return false;

            m_DebugImageDumpEyeMask |= bit;
            if ((m_DebugImageDumpEyeMask & L4D2VR_OPENXR_EYES_READY_MASK) == L4D2VR_OPENXR_EYES_READY_MASK)
                m_DebugImageDumpCompleted = true;

            m_Log.Print("[OpenXR][ImageDump] dumping helper images eye=%s(%u) helperFrame=%u sharedFrame=%u startSharedFrame=%u eyeMask=0x%X elapsedMs=%llu",
                EyeName(eyeIndex),
                eyeIndex,
                frameIndex,
                sharedFrameId,
                m_DebugImageDumpStartSharedFrameId,
                m_DebugImageDumpEyeMask,
                static_cast<unsigned long long>(now - m_DebugImageDumpStartMs));
            return true;
        }

        uint32_t BuildMutableViewFormats(VkFormat format, std::array<VkFormat, 2>& formats) const
        {
            switch (format)
            {
            case VK_FORMAT_B8G8R8A8_UNORM:
                formats[0] = VK_FORMAT_B8G8R8A8_UNORM;
                formats[1] = VK_FORMAT_B8G8R8A8_SRGB;
                return 2;
            case VK_FORMAT_R8G8B8A8_UNORM:
                formats[0] = VK_FORMAT_R8G8B8A8_UNORM;
                formats[1] = VK_FORMAT_R8G8B8A8_SRGB;
                return 2;
            default:
                formats[0] = format;
                return 1;
            }
        }

        VkSampleCountFlagBits SampleCountFromDesc(uint32_t sampleCount) const
        {
            switch (sampleCount)
            {
            case 1: return VK_SAMPLE_COUNT_1_BIT;
            case 2: return VK_SAMPLE_COUNT_2_BIT;
            case 4: return VK_SAMPLE_COUNT_4_BIT;
            case 8: return VK_SAMPLE_COUNT_8_BIT;
            case 16: return VK_SAMPLE_COUNT_16_BIT;
            default: return VK_SAMPLE_COUNT_1_BIT;
            }
        }

        void ApplyGameEyeSourceBounds(VulkanGameEyeTexture& eye, const L4D2VROpenXrSharedTextureDesc& desc, uint32_t generation)
        {
            eye.generation = generation;
            eye.uMin = std::clamp(desc.uMin, 0.0f, 1.0f);
            eye.vMin = std::clamp(desc.vMin, 0.0f, 1.0f);
            eye.uMax = std::clamp(desc.uMax, 0.0f, 1.0f);
            eye.vMax = std::clamp(desc.vMax, 0.0f, 1.0f);
            eye.renderFovXDeg = (std::isfinite(desc.renderFovXDeg) && desc.renderFovXDeg > 1.0f && desc.renderFovXDeg < 179.0f)
                ? desc.renderFovXDeg
                : 90.0f;
            eye.renderAspect = (std::isfinite(desc.renderAspect) && desc.renderAspect > 0.1f && desc.renderAspect < 10.0f)
                ? desc.renderAspect
                : ((desc.height > 0) ? (static_cast<float>(desc.width) / static_cast<float>(desc.height)) : 1.0f);
            ApplyExplicitFov(eye, desc);
            if (eye.uMax <= eye.uMin)
            {
                eye.uMin = 0.0f;
                eye.uMax = 1.0f;
            }
            if (eye.vMax <= eye.vMin)
            {
                eye.vMin = 0.0f;
                eye.vMax = 1.0f;
            }
        }

        bool GameEyeMatchesDesc(const VulkanGameEyeTexture& eye, const L4D2VROpenXrSharedTextureDesc& desc) const
        {
            return eye.image != VK_NULL_HANDLE &&
                eye.kmtHandle == desc.kmtHandle &&
                eye.width == desc.width &&
                eye.height == desc.height &&
                eye.format == static_cast<VkFormat>(desc.format);
        }

        // The game rotates through several publish textures so it can keep
        // rendering while we still read the previous image. Park imports we are
        // not using instead of destroying them: re-importing external memory
        // every frame stalls the driver.
        bool SwapInCachedGameEye(uint32_t eyeIndex, const L4D2VROpenXrSharedTextureDesc& desc, uint32_t generation)
        {
            for (VulkanGameEyeTexture& cached : m_GameEyeCache[eyeIndex])
            {
                if (!GameEyeMatchesDesc(cached, desc))
                    continue;
                std::swap(m_GameEyes[eyeIndex], cached);
                ApplyGameEyeSourceBounds(m_GameEyes[eyeIndex], desc, generation);
                return UpdateBlitDescriptorSet(eyeIndex);
            }
            return false;
        }

        void ParkCurrentGameEye(uint32_t eyeIndex)
        {
            VulkanGameEyeTexture& eye = m_GameEyes[eyeIndex];
            if (!eye.ownsImport)
            {
                eye = VulkanGameEyeTexture{};
                return;
            }
            if (eye.image == VK_NULL_HANDLE)
                return;
            for (VulkanGameEyeTexture& cached : m_GameEyeCache[eyeIndex])
            {
                if (cached.image == VK_NULL_HANDLE)
                {
                    std::swap(eye, cached);
                    return;
                }
            }
            DestroyImportedGameEye(m_GameEyeCache[eyeIndex][0]);
            std::swap(eye, m_GameEyeCache[eyeIndex][0]);
        }

        bool ImportGameEyeTexture(uint32_t eyeIndex, const L4D2VROpenXrSharedTextureDesc& desc, uint32_t generation)
        {
            if (eyeIndex >= L4D2VR_OPENXR_EYE_COUNT)
                return false;
            VulkanGameEyeTexture& eye = m_GameEyes[eyeIndex];
            if (eyeIndex == L4D2VR_OPENXR_EYE_RIGHT
                && GameEyeMatchesDesc(m_GameEyes[L4D2VR_OPENXR_EYE_LEFT], desc))
            {
                if (!(GameEyeMatchesDesc(eye, desc) && !eye.ownsImport))
                {
                    if (eye.ownsImport)
                        ParkCurrentGameEye(eyeIndex);
                    else
                        eye = VulkanGameEyeTexture{};
                    eye = m_GameEyes[L4D2VR_OPENXR_EYE_LEFT];
                    eye.ownsImport = false;
                }
                ApplyGameEyeSourceBounds(eye, desc, generation);
                if (!UpdateBlitDescriptorSet(eyeIndex))
                    m_Log.Print("UpdateBlitDescriptorSet failed aliasing right onto left");
                return eye.image != VK_NULL_HANDLE;
            }
            if (GameEyeMatchesDesc(eye, desc))
            {
                ApplyGameEyeSourceBounds(eye, desc, generation);
                return true;
            }

            if (!desc.valid || desc.kmtHandle == 0 || desc.width == 0 || desc.height == 0)
            {
                m_Log.Print("Shared texture eye=%u is invalid for Vulkan import", eyeIndex);
                return false;
            }

            if (SwapInCachedGameEye(eyeIndex, desc, generation))
                return true;

            const VkExternalMemoryHandleTypeFlagBits handleType = desc.handleType != 0
                ? static_cast<VkExternalMemoryHandleTypeFlagBits>(desc.handleType)
                : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
            const VkFormat format = static_cast<VkFormat>(desc.format);
            const GameTextureHandle gameHandle(desc, handleType, m_ParentPid, m_Log);
            const HANDLE handle = gameHandle.value;
            if (!handle)
                return false;

            std::array<VkFormat, 2> viewFormats = {};
            const uint32_t viewFormatCount = BuildMutableViewFormats(format, viewFormats);

            VkImageFormatListCreateInfo formatList{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
            formatList.viewFormatCount = viewFormatCount;
            formatList.pViewFormats = viewFormats.data();

            VkExternalMemoryImageCreateInfo externalInfo{ VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
            externalInfo.pNext = viewFormatCount > 1 ? &formatList : nullptr;
            externalInfo.handleTypes = handleType;

            VkImageCreateInfo imageInfo{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            imageInfo.pNext = &externalInfo;
            imageInfo.flags = viewFormatCount > 1 ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = format;
            imageInfo.extent = { desc.width, desc.height, 1 };
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = SampleCountFromDesc(desc.sampleCount);
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

            VkImage importedImage = VK_NULL_HANDLE;
            VkResult vkResult = m_Vk.vkCreateImage(m_VkDevice, &imageInfo, nullptr, &importedImage);
            if (vkResult != VK_SUCCESS && imageInfo.flags != 0)
            {
                imageInfo.flags = 0;
                externalInfo.pNext = nullptr;
                vkResult = m_Vk.vkCreateImage(m_VkDevice, &imageInfo, nullptr, &importedImage);
            }
            if (vkResult != VK_SUCCESS || importedImage == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateImage import eye=%u handle=0x%llX format=%u size=%ux%u failed: %s (%d)",
                    eyeIndex, static_cast<unsigned long long>(desc.kmtHandle), desc.format, desc.width, desc.height,
                    VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            VkMemoryRequirements memoryRequirements{};
            m_Vk.vkGetImageMemoryRequirements(m_VkDevice, importedImage, &memoryRequirements);

            uint32_t memoryTypeIndex = 0;
            uint32_t typeBits = memoryRequirements.memoryTypeBits;
            // The properties query is not allowed for opaque handles (KMT or NT).
            if (handleType != VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT &&
                handleType != VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT)
            {
                VkMemoryWin32HandlePropertiesKHR handleProperties{ VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR };
                vkResult = m_Vk.vkGetMemoryWin32HandlePropertiesKHR(m_VkDevice, handleType, handle, &handleProperties);
                if (vkResult != VK_SUCCESS)
                {
                    m_Log.Print("vkGetMemoryWin32HandlePropertiesKHR eye=%u handle=0x%llX type=0x%X failed: %s (%d)",
                        eyeIndex, static_cast<unsigned long long>(desc.kmtHandle), desc.handleType,
                        VkResultName(vkResult), static_cast<int>(vkResult));
                    m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                    return false;
                }
                typeBits &= handleProperties.memoryTypeBits;
            }
            else
            {
                m_Log.Print("Skipping memory handle properties query for opaque handle eye=%u; using image memoryTypeBits=0x%X",
                    eyeIndex, memoryRequirements.memoryTypeBits);
            }
            if (!FindMemoryType(typeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memoryTypeIndex))
            {
                m_Log.Print("No compatible memory type for imported eye=%u typeBits=0x%X imageMemBits=0x%X",
                    eyeIndex, typeBits, memoryRequirements.memoryTypeBits);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            VkImportMemoryWin32HandleInfoKHR importInfo{ VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR };
            importInfo.handleType = handleType;
            importInfo.handle = handle;
            VkMemoryDedicatedAllocateInfo dedicatedInfo{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
            dedicatedInfo.pNext = &importInfo;
            dedicatedInfo.image = importedImage;
            VkMemoryAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            allocInfo.pNext = &dedicatedInfo;
            allocInfo.allocationSize = memoryRequirements.size;
            allocInfo.memoryTypeIndex = memoryTypeIndex;

            VkDeviceMemory importedMemory = VK_NULL_HANDLE;
            vkResult = m_Vk.vkAllocateMemory(m_VkDevice, &allocInfo, nullptr, &importedMemory);
            if (vkResult != VK_SUCCESS || importedMemory == VK_NULL_HANDLE)
            {
                m_Log.Print("vkAllocateMemory import eye=%u handle=0x%llX size=%llu type=%u failed: %s (%d)",
                    eyeIndex, static_cast<unsigned long long>(desc.kmtHandle),
                    static_cast<unsigned long long>(memoryRequirements.size), memoryTypeIndex,
                    VkResultName(vkResult), static_cast<int>(vkResult));
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            vkResult = m_Vk.vkBindImageMemory(m_VkDevice, importedImage, importedMemory, 0);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkBindImageMemory import eye=%u handle=0x%llX failed: %s (%d)",
                    eyeIndex, static_cast<unsigned long long>(desc.kmtHandle), VkResultName(vkResult), static_cast<int>(vkResult));
                m_Vk.vkFreeMemory(m_VkDevice, importedMemory, nullptr);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            VkImageView importedView = VK_NULL_HANDLE;
            VkImageViewCreateInfo viewInfo{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
            viewInfo.image = importedImage;
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = format;
            viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            viewInfo.subresourceRange.levelCount = 1;
            viewInfo.subresourceRange.layerCount = 1;
            vkResult = m_Vk.vkCreateImageView(m_VkDevice, &viewInfo, nullptr, &importedView);
            if (vkResult != VK_SUCCESS || importedView == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateImageView import eye=%u failed: %s (%d)",
                    eyeIndex, VkResultName(vkResult), static_cast<int>(vkResult));
                m_Vk.vkFreeMemory(m_VkDevice, importedMemory, nullptr);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            ParkCurrentGameEye(eyeIndex);
            DestroyImportedGameEye(eye);

            eye.generation = generation;
            eye.kmtHandle = desc.kmtHandle;
            eye.width = desc.width;
            eye.height = desc.height;
            eye.format = format;
            eye.image = importedImage;
            eye.view = importedView;
            eye.memory = importedMemory;
            eye.ownsImport = true;
            eye.layout = VK_IMAGE_LAYOUT_GENERAL;
            eye.uMin = std::clamp(desc.uMin, 0.0f, 1.0f);
            eye.vMin = std::clamp(desc.vMin, 0.0f, 1.0f);
            eye.uMax = std::clamp(desc.uMax, 0.0f, 1.0f);
            eye.vMax = std::clamp(desc.vMax, 0.0f, 1.0f);
            eye.renderFovXDeg = (std::isfinite(desc.renderFovXDeg) && desc.renderFovXDeg > 1.0f && desc.renderFovXDeg < 179.0f)
                ? desc.renderFovXDeg
                : 90.0f;
            eye.renderAspect = (std::isfinite(desc.renderAspect) && desc.renderAspect > 0.1f && desc.renderAspect < 10.0f)
                ? desc.renderAspect
                : ((desc.height > 0) ? (static_cast<float>(desc.width) / static_cast<float>(desc.height)) : 1.0f);
            ApplyExplicitFov(eye, desc);
            if (eye.uMax <= eye.uMin)
            {
                eye.uMin = 0.0f;
                eye.uMax = 1.0f;
            }
            if (eye.vMax <= eye.vMin)
            {
                eye.vMin = 0.0f;
                eye.vMax = 1.0f;
            }

            if (!UpdateBlitDescriptorSet(eyeIndex))
            {
                m_Log.Print("UpdateBlitDescriptorSet failed after import eye=%u; keeping imported image", eyeIndex);
            }

            m_Log.Print("Imported Vulkan shared eye texture eye=%s(%u) gen=%u handle=0x%llX image=0x%llX size=%ux%u format=%u layout=%u bounds=(%.3f %.3f %.3f %.3f) projection=(fovX=%.2f aspect=%.4f) memorySize=%llu",
                EyeName(eyeIndex), eyeIndex, generation, static_cast<unsigned long long>(desc.kmtHandle),
                static_cast<unsigned long long>(desc.image), desc.width, desc.height, desc.format,
                static_cast<unsigned int>(eye.layout),
                eye.uMin, eye.vMin, eye.uMax, eye.vMax,
                eye.renderFovXDeg, eye.renderAspect,
                static_cast<unsigned long long>(memoryRequirements.size));
            return true;
        }

        uint32_t OverlayBlitDescriptorIndex(uint32_t overlayIndex) const
        {
            return L4D2VR_OPENXR_EYE_COUNT + overlayIndex;
        }

        bool UpdateBlitDescriptorSet(VkDescriptorSet descriptorSet, const VulkanGameEyeTexture& texture)
        {
            if (!m_UseShaderBlit)
                return true;
            if (texture.view == VK_NULL_HANDLE || descriptorSet == VK_NULL_HANDLE)
                return false;

            VkDescriptorImageInfo imageInfo{};
            imageInfo.sampler = m_BlitSampler;
            imageInfo.imageView = texture.view;
            imageInfo.imageLayout = texture.layout;

            VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            write.dstSet = descriptorSet;
            write.dstBinding = 0;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &imageInfo;
            m_Vk.vkUpdateDescriptorSets(m_VkDevice, 1, &write, 0, nullptr);
            return true;
        }

        bool UpdateBlitDescriptorSet(uint32_t eyeIndex)
        {
            if (!m_UseShaderBlit)
                return true;
            if (eyeIndex >= L4D2VR_OPENXR_EYE_COUNT)
                return false;
            return UpdateBlitDescriptorSet(m_BlitDescriptorSets[eyeIndex], m_GameEyes[eyeIndex]);
        }

        bool UpdateOverlayBlitDescriptorSet(uint32_t overlayIndex)
        {
            if (!m_UseShaderBlit)
                return true;
            const uint32_t descriptorIndex = OverlayBlitDescriptorIndex(overlayIndex);
            if (overlayIndex >= L4D2VR_OPENXR_OVERLAY_COUNT || descriptorIndex >= m_BlitDescriptorSets.size())
                return false;
            return UpdateBlitDescriptorSet(m_BlitDescriptorSets[descriptorIndex], m_OverlayTextures[overlayIndex]);
        }

        bool ImportSharedGameTexturesIfNeeded()
        {
            const bool haveEyes =
                m_GameEyes[L4D2VR_OPENXR_EYE_LEFT].image != VK_NULL_HANDLE &&
                m_GameEyes[L4D2VR_OPENXR_EYE_RIGHT].image != VK_NULL_HANDLE;
            L4D2VROpenXrSharedTextureDesc eyes[L4D2VR_OPENXR_EYE_COUNT]{};
            uint32_t generation = 0;
            if (!m_Bridge.ReadSharedTexturePair(
                    eyes[L4D2VR_OPENXR_EYE_LEFT], eyes[L4D2VR_OPENXR_EYE_RIGHT], generation))
            {
                static ULONGLONG s_lastSeqlockLogMs = 0;
                const ULONGLONG nowMs = GetTickCount64();
                if (s_lastSeqlockLogMs == 0 || nowMs - s_lastSeqlockLogMs >= 1000ull)
                {
                    s_lastSeqlockLogMs = nowMs;
                    m_Log.Print("Shared texture seqlock missed%s",
                        haveEyes ? "; keeping last imported eyes" : "");
                }
                return haveEyes;
            }
            for (uint32_t eyeIndex = 0; eyeIndex < L4D2VR_OPENXR_EYE_COUNT; ++eyeIndex)
            {
                if (!ImportGameEyeTexture(eyeIndex, eyes[eyeIndex], generation)
                    || !GameEyeMatchesDesc(m_GameEyes[eyeIndex], eyes[eyeIndex]))
                {
                    m_Log.Print("ImportGameEyeTexture eye=%u failed%s",
                        eyeIndex, haveEyes ? "; keeping last swapchain pair" : "");
                    return false;
                }
            }
            return true;
        }

        bool ImportOverlayTexture(uint32_t overlayIndex, const L4D2VROpenXrOverlayDesc& overlay, uint32_t generation)
        {
            if (overlayIndex >= L4D2VR_OPENXR_OVERLAY_COUNT)
                return false;

            const L4D2VROpenXrSharedTextureDesc& desc = overlay.texture;
            VulkanGameEyeTexture& texture = m_OverlayTextures[overlayIndex];
            if (texture.image != VK_NULL_HANDLE &&
                texture.kmtHandle == desc.kmtHandle &&
                texture.width == desc.width &&
                texture.height == desc.height &&
                texture.format == static_cast<VkFormat>(desc.format))
            {
                texture.generation = generation;
                texture.uMin = std::clamp(desc.uMin, 0.0f, 1.0f);
                texture.vMin = std::clamp(desc.vMin, 0.0f, 1.0f);
                texture.uMax = std::clamp(desc.uMax, 0.0f, 1.0f);
                texture.vMax = std::clamp(desc.vMax, 0.0f, 1.0f);
                if (texture.uMax <= texture.uMin)
                {
                    texture.uMin = 0.0f;
                    texture.uMax = 1.0f;
                }
                if (texture.vMax <= texture.vMin)
                {
                    texture.vMin = 0.0f;
                    texture.vMax = 1.0f;
                }
                return true;
            }

            DestroyImportedGameEye(texture);
            if (!overlay.valid || !overlay.visible || !desc.valid || desc.kmtHandle == 0 || desc.width == 0 || desc.height == 0)
                return false;

            const VkExternalMemoryHandleTypeFlagBits handleType = desc.handleType != 0
                ? static_cast<VkExternalMemoryHandleTypeFlagBits>(desc.handleType)
                : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
            const VkFormat format = static_cast<VkFormat>(desc.format);
            const GameTextureHandle gameHandle(desc, handleType, m_ParentPid, m_Log);
            const HANDLE handle = gameHandle.value;
            if (!handle)
                return false;

            std::array<VkFormat, 2> viewFormats = {};
            const uint32_t viewFormatCount = BuildMutableViewFormats(format, viewFormats);

            VkImageFormatListCreateInfo formatList{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
            formatList.viewFormatCount = viewFormatCount;
            formatList.pViewFormats = viewFormats.data();

            VkExternalMemoryImageCreateInfo externalInfo{ VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
            externalInfo.pNext = viewFormatCount > 1 ? &formatList : nullptr;
            externalInfo.handleTypes = handleType;

            VkImageCreateInfo imageInfo{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            imageInfo.pNext = &externalInfo;
            imageInfo.flags = viewFormatCount > 1 ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = format;
            imageInfo.extent = { desc.width, desc.height, 1 };
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = SampleCountFromDesc(desc.sampleCount);
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

            VkImage importedImage = VK_NULL_HANDLE;
            VkResult vkResult = m_Vk.vkCreateImage(m_VkDevice, &imageInfo, nullptr, &importedImage);
            if (vkResult != VK_SUCCESS && imageInfo.flags != 0)
            {
                imageInfo.flags = 0;
                externalInfo.pNext = nullptr;
                vkResult = m_Vk.vkCreateImage(m_VkDevice, &imageInfo, nullptr, &importedImage);
            }
            if (vkResult != VK_SUCCESS || importedImage == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateImage import overlay=%u handle=0x%llX format=%u size=%ux%u failed: %s (%d)",
                    overlayIndex, static_cast<unsigned long long>(desc.kmtHandle), desc.format, desc.width, desc.height,
                    VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }

            VkMemoryRequirements memoryRequirements{};
            m_Vk.vkGetImageMemoryRequirements(m_VkDevice, importedImage, &memoryRequirements);

            uint32_t memoryTypeIndex = 0;
            uint32_t typeBits = memoryRequirements.memoryTypeBits;
            // The properties query is not allowed for opaque handles (KMT or NT).
            if (handleType != VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT &&
                handleType != VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT)
            {
                VkMemoryWin32HandlePropertiesKHR handleProperties{ VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR };
                vkResult = m_Vk.vkGetMemoryWin32HandlePropertiesKHR(m_VkDevice, handleType, handle, &handleProperties);
                if (vkResult != VK_SUCCESS)
                {
                    m_Log.Print("vkGetMemoryWin32HandlePropertiesKHR overlay=%u handle=0x%llX type=0x%X failed: %s (%d)",
                        overlayIndex, static_cast<unsigned long long>(desc.kmtHandle), desc.handleType,
                        VkResultName(vkResult), static_cast<int>(vkResult));
                    m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                    return false;
                }
                typeBits &= handleProperties.memoryTypeBits;
            }

            if (!FindMemoryType(typeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memoryTypeIndex))
            {
                m_Log.Print("No compatible memory type for imported overlay=%u typeBits=0x%X imageMemBits=0x%X",
                    overlayIndex, typeBits, memoryRequirements.memoryTypeBits);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            VkImportMemoryWin32HandleInfoKHR importInfo{ VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR };
            importInfo.handleType = handleType;
            importInfo.handle = handle;
            VkMemoryDedicatedAllocateInfo dedicatedInfo{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
            dedicatedInfo.pNext = &importInfo;
            dedicatedInfo.image = importedImage;
            VkMemoryAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            allocInfo.pNext = &dedicatedInfo;
            allocInfo.allocationSize = memoryRequirements.size;
            allocInfo.memoryTypeIndex = memoryTypeIndex;

            VkDeviceMemory importedMemory = VK_NULL_HANDLE;
            vkResult = m_Vk.vkAllocateMemory(m_VkDevice, &allocInfo, nullptr, &importedMemory);
            if (vkResult != VK_SUCCESS || importedMemory == VK_NULL_HANDLE)
            {
                m_Log.Print("vkAllocateMemory import overlay=%u handle=0x%llX size=%llu type=%u failed: %s (%d)",
                    overlayIndex, static_cast<unsigned long long>(desc.kmtHandle),
                    static_cast<unsigned long long>(memoryRequirements.size), memoryTypeIndex,
                    VkResultName(vkResult), static_cast<int>(vkResult));
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            vkResult = m_Vk.vkBindImageMemory(m_VkDevice, importedImage, importedMemory, 0);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkBindImageMemory import overlay=%u handle=0x%llX failed: %s (%d)",
                    overlayIndex, static_cast<unsigned long long>(desc.kmtHandle), VkResultName(vkResult), static_cast<int>(vkResult));
                m_Vk.vkFreeMemory(m_VkDevice, importedMemory, nullptr);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            VkImageView importedView = VK_NULL_HANDLE;
            VkImageViewCreateInfo viewInfo{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
            viewInfo.image = importedImage;
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = format;
            viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            viewInfo.subresourceRange.levelCount = 1;
            viewInfo.subresourceRange.layerCount = 1;
            vkResult = m_Vk.vkCreateImageView(m_VkDevice, &viewInfo, nullptr, &importedView);
            if (vkResult != VK_SUCCESS || importedView == VK_NULL_HANDLE)
            {
                m_Log.Print("vkCreateImageView import overlay=%u failed: %s (%d)",
                    overlayIndex, VkResultName(vkResult), static_cast<int>(vkResult));
                m_Vk.vkFreeMemory(m_VkDevice, importedMemory, nullptr);
                m_Vk.vkDestroyImage(m_VkDevice, importedImage, nullptr);
                return false;
            }

            texture.generation = generation;
            texture.kmtHandle = desc.kmtHandle;
            texture.width = desc.width;
            texture.height = desc.height;
            texture.format = format;
            texture.image = importedImage;
            texture.view = importedView;
            texture.memory = importedMemory;
            texture.layout = VK_IMAGE_LAYOUT_GENERAL;
            texture.uMin = std::clamp(desc.uMin, 0.0f, 1.0f);
            texture.vMin = std::clamp(desc.vMin, 0.0f, 1.0f);
            texture.uMax = std::clamp(desc.uMax, 0.0f, 1.0f);
            texture.vMax = std::clamp(desc.vMax, 0.0f, 1.0f);
            if (texture.uMax <= texture.uMin)
            {
                texture.uMin = 0.0f;
                texture.uMax = 1.0f;
            }
            if (texture.vMax <= texture.vMin)
            {
                texture.vMin = 0.0f;
                texture.vMax = 1.0f;
            }

            return true;
        }

        void DestroyOverlaySwapchain(VulkanEyeSwapchain& swapchain)
        {
            DestroySwapchainRenderTargets(swapchain);
            if (swapchain.handle != XR_NULL_HANDLE && m_Xr.xrDestroySwapchain)
                m_Xr.xrDestroySwapchain(swapchain.handle);
            swapchain = VulkanEyeSwapchain{};
        }

        bool EnsureOverlaySwapchain(uint32_t overlayIndex, const L4D2VROpenXrOverlayDesc& overlay)
        {
            if (overlayIndex >= L4D2VR_OPENXR_OVERLAY_COUNT)
                return false;
            if (!overlay.valid || !overlay.visible || !overlay.texture.valid)
                return false;

            VulkanEyeSwapchain& swapchain = m_OverlaySwapchains[overlayIndex];
            const uint32_t width = std::clamp(overlay.texture.width, 64u, 4096u);
            const uint32_t height = std::clamp(overlay.texture.height, 64u, 4096u);
            const VkFormat format = m_SelectedSwapchainFormat != VK_FORMAT_UNDEFINED
                ? m_SelectedSwapchainFormat
                : (!m_Eyes.empty() ? m_Eyes[0].format : VK_FORMAT_B8G8R8A8_UNORM);

            if (swapchain.handle != XR_NULL_HANDLE &&
                swapchain.width == width &&
                swapchain.height == height &&
                swapchain.format == format)
            {
                return true;
            }

            DestroyOverlaySwapchain(swapchain);

            swapchain.width = width;
            swapchain.height = height;
            swapchain.format = format;

            XrSwapchainCreateInfo createInfo{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
            createInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
            createInfo.format = static_cast<int64_t>(format);
            createInfo.sampleCount = 1;
            createInfo.width = swapchain.width;
            createInfo.height = swapchain.height;
            createInfo.faceCount = 1;
            createInfo.arraySize = 1;
            createInfo.mipCount = 1;

            XrResult xrResult = m_Xr.xrCreateSwapchain(m_Session, &createInfo, &swapchain.handle);
            if (!Succeeded(m_Log, "xrCreateSwapchain(Vulkan overlay)", xrResult) || swapchain.handle == XR_NULL_HANDLE)
                return false;

            uint32_t imageCount = 0;
            xrResult = m_Xr.xrEnumerateSwapchainImages(swapchain.handle, 0, &imageCount, nullptr);
            if (!Succeeded(m_Log, "xrEnumerateSwapchainImages(overlay count)", xrResult) || imageCount == 0)
                return false;

            swapchain.images.assign(imageCount, XrSwapchainImageVulkanKHR{ XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR });
            xrResult = m_Xr.xrEnumerateSwapchainImages(
                swapchain.handle,
                imageCount,
                &imageCount,
                reinterpret_cast<XrSwapchainImageBaseHeader*>(swapchain.images.data()));
            if (!Succeeded(m_Log, "xrEnumerateSwapchainImages(overlay data)", xrResult) || imageCount == 0)
                return false;

            swapchain.images.resize(imageCount);
            swapchain.layouts.assign(imageCount, VK_IMAGE_LAYOUT_UNDEFINED);
            if (!CreateSwapchainRenderTargets(swapchain))
                return false;

            return true;
        }

        bool RenderOverlaySwapchain(uint32_t overlayIndex, const L4D2VROpenXrOverlayDesc& overlay, uint32_t overlayGeneration)
        {
            if (overlayIndex >= L4D2VR_OPENXR_OVERLAY_COUNT)
                return false;
            if (!ImportOverlayTexture(overlayIndex, overlay, overlayGeneration))
                return false;
            if (!EnsureOverlaySwapchain(overlayIndex, overlay))
                return false;

            VulkanEyeSwapchain& swapchain = m_OverlaySwapchains[overlayIndex];
            VulkanGameEyeTexture& source = m_OverlayTextures[overlayIndex];
            if (m_UseShaderBlit && !UpdateOverlayBlitDescriptorSet(overlayIndex))
                return false;

            m_CommandBuffer = BlitCommandBuffer(2);

            XrSwapchainImageAcquireInfo acquireInfo{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
            uint32_t imageIndex = 0;
            XrResult xrResult = m_Xr.xrAcquireSwapchainImage(swapchain.handle, &acquireInfo, &imageIndex);
            if (!Succeeded(m_Log, "xrAcquireSwapchainImage(overlay)", xrResult))
                return false;

            XrSwapchainImageWaitInfo waitInfo{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
            waitInfo.timeout = XR_INFINITE_DURATION;
            xrResult = m_Xr.xrWaitSwapchainImage(swapchain.handle, &waitInfo);
            if (!Succeeded(m_Log, "xrWaitSwapchainImage(overlay)", xrResult))
                return false;

            const VkImage dstImage = swapchain.images[imageIndex].image;
            VkResult vkResult = m_Vk.vkResetCommandBuffer(m_CommandBuffer, 0);
            if (vkResult != VK_SUCCESS)
                return false;

            VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkResult = m_Vk.vkBeginCommandBuffer(m_CommandBuffer, &beginInfo);
            if (vkResult != VK_SUCCESS)
                return false;

            if (m_UseShaderBlit)
            {
                CmdTransitionImage(dstImage, swapchain.layouts[imageIndex], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                if (!CmdRenderOverlayShaderBlit(overlayIndex, swapchain, imageIndex, source))
                    return false;
                swapchain.layouts[imageIndex] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            }
            else
            {
                CmdTransitionImage(dstImage, swapchain.layouts[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    0, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

                const int32_t srcX0 = static_cast<int32_t>(std::floor(source.uMin * static_cast<float>(source.width)));
                const int32_t srcY0 = static_cast<int32_t>(std::floor(source.vMin * static_cast<float>(source.height)));
                const int32_t srcX1 = static_cast<int32_t>(std::ceil(source.uMax * static_cast<float>(source.width)));
                const int32_t srcY1 = static_cast<int32_t>(std::ceil(source.vMax * static_cast<float>(source.height)));
                const int32_t srcMinX = std::clamp(srcX0, 0, static_cast<int32_t>(source.width) - 1);
                const int32_t srcMinY = std::clamp(srcY0, 0, static_cast<int32_t>(source.height) - 1);
                const int32_t srcMaxX = std::clamp(srcX1, srcMinX + 1, static_cast<int32_t>(source.width));
                const int32_t srcMaxY = std::clamp(srcY1, srcMinY + 1, static_cast<int32_t>(source.height));

                VkImageBlit blit{};
                blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                blit.srcSubresource.layerCount = 1;
                blit.srcOffsets[0] = { srcMinX, srcMinY, 0 };
                blit.srcOffsets[1] = { srcMaxX, srcMaxY, 1 };
                blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                blit.dstSubresource.layerCount = 1;
                blit.dstOffsets[1] = { static_cast<int32_t>(swapchain.width), static_cast<int32_t>(swapchain.height), 1 };
                m_Vk.vkCmdBlitImage(m_CommandBuffer, source.image, source.layout,
                    dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

                CmdTransitionImage(dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                swapchain.layouts[imageIndex] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            }

            vkResult = m_Vk.vkEndCommandBuffer(m_CommandBuffer);
            if (vkResult != VK_SUCCESS)
                return false;

            VkSubmitInfo submitInfo{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            submitInfo.commandBufferCount = 1;
            submitInfo.pCommandBuffers = &m_CommandBuffer;
            vkResult = m_Vk.vkQueueSubmit(m_GraphicsQueue, 1, &submitInfo, VK_NULL_HANDLE);
            if (vkResult != VK_SUCCESS)
                return false;

            XrSwapchainImageReleaseInfo releaseInfo{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
            xrResult = m_Xr.xrReleaseSwapchainImage(swapchain.handle, &releaseInfo);
            return Succeeded(m_Log, "xrReleaseSwapchainImage(overlay)", xrResult);
        }

        // One image with the LOADING letters in each colour of their stack (loading_letters.h), filled once.
        bool CreateLoadingLetters()
        {
            namespace ll = loading_letters;
            const VkFormat format = m_SelectedSwapchainFormat;
            const bool rgba = format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_R8G8B8A8_UNORM;
            if (!rgba && format != VK_FORMAT_B8G8R8A8_SRGB && format != VK_FORMAT_B8G8R8A8_UNORM)
                return false;
            std::vector<uint8_t> pixels;
            PFN_vkCmdCopyBufferToImage copy = nullptr;
            if (!ll::Paint(pixels, rgba) || !LoadVkDevice("vkCmdCopyBufferToImage", copy))
                return false;

            VulkanEyeSwapchain& sc = m_LoadingLetters;
            sc.width = ll::kTexW;
            sc.height = ll::kRowH * ll::kRows;
            sc.format = format;
            XrSwapchainCreateInfo info{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
            info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
            info.format = static_cast<int64_t>(format);
            info.sampleCount = info.faceCount = info.arraySize = info.mipCount = 1;
            info.width = sc.width;
            info.height = sc.height;
            if (!Succeeded(m_Log, "xrCreateSwapchain(loading letters)", m_Xr.xrCreateSwapchain(m_Session, &info, &sc.handle)))
            {
                sc.handle = XR_NULL_HANDLE;
                return false;
            }
            uint32_t count = 0;
            bool ok = XR_SUCCEEDED(m_Xr.xrEnumerateSwapchainImages(sc.handle, 0, &count, nullptr)) && count > 0;
            if (ok)
            {
                sc.images.assign(count, XrSwapchainImageVulkanKHR{ XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR });
                ok = XR_SUCCEEDED(m_Xr.xrEnumerateSwapchainImages(sc.handle, count, &count,
                    reinterpret_cast<XrSwapchainImageBaseHeader*>(sc.images.data())));
            }

            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkCommandBuffer commands = VK_NULL_HANDLE;
            if (ok)
            {
                VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
                bufferInfo.size = pixels.size();
                bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
                bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                ok = m_Vk.vkCreateBuffer(m_VkDevice, &bufferInfo, nullptr, &buffer) == VK_SUCCESS;
            }
            if (ok)
            {
                VkMemoryRequirements need{};
                m_Vk.vkGetBufferMemoryRequirements(m_VkDevice, buffer, &need);
                VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
                alloc.allocationSize = need.size;
                void* to = nullptr;
                ok = FindExactMemoryType(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, alloc.memoryTypeIndex)
                    && m_Vk.vkAllocateMemory(m_VkDevice, &alloc, nullptr, &memory) == VK_SUCCESS
                    && m_Vk.vkBindBufferMemory(m_VkDevice, buffer, memory, 0) == VK_SUCCESS
                    && m_Vk.vkMapMemory(m_VkDevice, memory, 0, VK_WHOLE_SIZE, 0, &to) == VK_SUCCESS && to;
                if (ok)
                {
                    std::memcpy(to, pixels.data(), pixels.size());
                    m_Vk.vkUnmapMemory(m_VkDevice, memory);
                }
            }
            if (ok)
            {
                VkCommandBufferAllocateInfo alloc{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
                alloc.commandPool = m_CommandPool;
                alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                alloc.commandBufferCount = 1;
                ok = m_Vk.vkAllocateCommandBuffers(m_VkDevice, &alloc, &commands) == VK_SUCCESS;
            }
            uint32_t index = 0;
            XrSwapchainImageAcquireInfo acquire{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
            XrSwapchainImageWaitInfo wait{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
            wait.timeout = 2000000000ll;
            if (ok && Succeeded(m_Log, "xrAcquireSwapchainImage(loading letters)", m_Xr.xrAcquireSwapchainImage(sc.handle, &acquire, &index)))
            {
                ok = index < sc.images.size() && m_Xr.xrWaitSwapchainImage(sc.handle, &wait) == XR_SUCCESS;
                const VkCommandBuffer before = m_CommandBuffer;
                m_CommandBuffer = commands;
                VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
                begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                ok = ok && m_Vk.vkBeginCommandBuffer(commands, &begin) == VK_SUCCESS;
                if (ok)
                {
                    const VkImage image = sc.images[index].image;
                    CmdTransitionImage(image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                    VkBufferImageCopy region{};
                    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    region.imageSubresource.layerCount = 1;
                    region.imageExtent = { sc.width, sc.height, 1 };
                    copy(commands, buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                    CmdTransitionImage(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                    VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
                    submit.commandBufferCount = 1;
                    submit.pCommandBuffers = &commands;
                    ok = m_Vk.vkEndCommandBuffer(commands) == VK_SUCCESS
                        && m_Vk.vkQueueSubmit(m_GraphicsQueue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS && WaitGraphicsQueueIdle();
                }
                m_CommandBuffer = before;
                XrSwapchainImageReleaseInfo release{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
                ok = Succeeded(m_Log, "xrReleaseSwapchainImage(loading letters)", m_Xr.xrReleaseSwapchainImage(sc.handle, &release)) && ok;
            }
            else
                ok = false;
            if (buffer != VK_NULL_HANDLE)
                m_Vk.vkDestroyBuffer(m_VkDevice, buffer, nullptr);
            if (memory != VK_NULL_HANDLE)
                m_Vk.vkFreeMemory(m_VkDevice, memory, nullptr);
            if (!ok)
                DestroyEyeSwapchain(sc);
            m_Log.Print("[Loading] floating letters %s", ok ? "ready" : "failed");
            return ok;
        }

        // While the game says it loads, and after that until its first new picture is here.
        bool WantLoadingLetters(uint32_t frameGeneration)
        {
            if (m_LoadingLetters.handle == XR_NULL_HANDLE)
                return false;
            const ULONGLONG now = GetTickCount64();
            const uint32_t word = m_Bridge.ReadHelperReadWaitWord();
            if ((word & 0xC0000000u) == 0xC0000000u)
            {
                m_LoadingUntilMs = now + 1500;
                m_LoadingGeneration = frameGeneration;
                return true;
            }
            if (m_LoadingUntilMs != 0 && (now >= m_LoadingUntilMs || frameGeneration != m_LoadingGeneration))
                m_LoadingUntilMs = 0;
            return m_LoadingUntilMs != 0;
        }

        struct OverlayAnchor
        {
            float yaw = 0.0f;
            XrQuaternionf yawOrientation{ 0.0f, 0.0f, 0.0f, 1.0f };
            XrVector3f center{ 0.0f, 0.0f, -3.0f };
            XrVector3f forward{ 0.0f, 0.0f, -1.0f };
            XrVector3f right{ 1.0f, 0.0f, 0.0f };
            XrVector3f up{ 0.0f, 1.0f, 0.0f };
        };

        struct OverlaySpatialLock
        {
            bool valid = false;
            uint32_t epoch = 0;
            XrPosef pose{ XrQuaternionf{ 0.0f, 0.0f, 0.0f, 1.0f }, XrVector3f{ 0.0f, 0.0f, -3.0f } };
        };

        bool OverlayUsesSpatialLock(uint32_t overlayIndex) const
        {
            return overlayIndex == L4D2VR_OPENXR_OVERLAY_MAIN_MENU
                || overlayIndex == L4D2VR_OPENXR_OVERLAY_HUD;
        }

        void ResetOverlaySpatialLock(uint32_t overlayIndex, const char* reason)
        {
            if (overlayIndex >= m_OverlaySpatialLocks.size() || !OverlayUsesSpatialLock(overlayIndex))
                return;

            OverlaySpatialLock& lock = m_OverlaySpatialLocks[overlayIndex];
            if (lock.valid)
            {
                m_Log.Print(
                    "[OpenXR][OverlayLayer] cleared spatial lock overlay=%s reason=%s",
                    OverlayName(overlayIndex),
                    reason ? reason : "unknown");
            }
            lock = OverlaySpatialLock{};
        }

        OverlayAnchor BuildOverlayAnchor(
            const L4D2VROpenXrOverlayDesc& overlay,
            const std::vector<XrView>& locatedViews,
            uint32_t locatedCount,
            const XrPosef* gameRenderCenterPose = nullptr)
        {
            OverlayAnchor anchor{};
            const bool givenAnchor = (overlay.reserved1 & L4D2VR_OPENXR_OVERLAY_FLAG_ANCHOR_POSE) != 0;
            if (!givenAnchor && !gameRenderCenterPose && locatedViews.empty())
                return anchor;

            XrVector3f hmdPosition{};
            XrQuaternionf hmdOrientation{};
            if (givenAnchor)
            {
                // The game's latched menu panel pose (room front, eye height).
                hmdPosition = XrVector3f{ overlay.anchorPosition[0], overlay.anchorPosition[1], overlay.anchorPosition[2] };
                hmdOrientation = NormalizeOpenXrQuaternion(overlay.orientation);
            }
            else if (gameRenderCenterPose)
            {
                hmdPosition = gameRenderCenterPose->position;
                hmdOrientation = gameRenderCenterPose->orientation;
            }
            else
            {
                hmdPosition = locatedViews[0].pose.position;
                hmdOrientation = locatedViews[0].pose.orientation;
                if (locatedCount >= 2 && locatedViews.size() >= 2)
                {
                    hmdPosition.x = (locatedViews[0].pose.position.x + locatedViews[1].pose.position.x) * 0.5f;
                    hmdPosition.y = (locatedViews[0].pose.position.y + locatedViews[1].pose.position.y) * 0.5f;
                    hmdPosition.z = (locatedViews[0].pose.position.z + locatedViews[1].pose.position.z) * 0.5f;
                }
            }

            anchor.yaw = ExtractOpenXrYaw(hmdOrientation);
            anchor.yawOrientation = MakeOpenXrYawQuaternion(anchor.yaw);
            anchor.forward = RotateOpenXrVector(anchor.yawOrientation, XrVector3f{ 0.0f, 0.0f, -1.0f });
            anchor.right = RotateOpenXrVector(anchor.yawOrientation, XrVector3f{ 1.0f, 0.0f, 0.0f });
            anchor.up = XrVector3f{ 0.0f, 1.0f, 0.0f };
            const float distance = (std::isfinite(overlay.distanceMeters) && overlay.distanceMeters > 0.1f && overlay.distanceMeters < 10.0f)
                ? overlay.distanceMeters
                : 3.0f;

            anchor.center.x = hmdPosition.x + anchor.forward.x * distance + anchor.right.x * overlay.offsetMeters[0] + anchor.up.x * overlay.offsetMeters[1] + anchor.forward.x * overlay.offsetMeters[2];
            anchor.center.y = hmdPosition.y + anchor.forward.y * distance + anchor.right.y * overlay.offsetMeters[0] + anchor.up.y * overlay.offsetMeters[1] + anchor.forward.y * overlay.offsetMeters[2];
            anchor.center.z = hmdPosition.z + anchor.forward.z * distance + anchor.right.z * overlay.offsetMeters[0] + anchor.up.z * overlay.offsetMeters[1] + anchor.forward.z * overlay.offsetMeters[2];
            return anchor;
        }

        XrPosef BuildOverlayPose(
            const L4D2VROpenXrOverlayDesc& overlay,
            const std::vector<XrView>& locatedViews,
            uint32_t locatedCount,
            const XrPosef* gameRenderCenterPose = nullptr)
        {
            const OverlayAnchor anchor = BuildOverlayAnchor(overlay, locatedViews, locatedCount, gameRenderCenterPose);
            XrPosef pose{ anchor.yawOrientation, anchor.center };
            return pose;
        }

        // In front of the head at this frame's located pose (the projection
        // layers' time), turning and tilting with it.
        XrPosef BuildHeadLockedOverlayPose(
            const L4D2VROpenXrOverlayDesc& overlay,
            const std::vector<XrView>& locatedViews,
            uint32_t locatedCount,
            const XrPosef* gameRenderCenterPose)
        {
            XrPosef head{};
            if (!locatedViews.empty())
            {
                head = locatedViews[0].pose;
                if (locatedCount >= 2 && locatedViews.size() >= 2)
                {
                    head.position.x = (locatedViews[0].pose.position.x + locatedViews[1].pose.position.x) * 0.5f;
                    head.position.y = (locatedViews[0].pose.position.y + locatedViews[1].pose.position.y) * 0.5f;
                    head.position.z = (locatedViews[0].pose.position.z + locatedViews[1].pose.position.z) * 0.5f;
                }
            }
            else
                head = *gameRenderCenterPose;
            const float distance = (std::isfinite(overlay.distanceMeters) && overlay.distanceMeters > 0.1f && overlay.distanceMeters < 10.0f)
                ? overlay.distanceMeters
                : 3.0f;
            const XrVector3f local{
                overlay.offsetMeters[0],
                overlay.offsetMeters[1],
                overlay.offsetMeters[2] - distance };
            const XrVector3f offset = RotateOpenXrVector(head.orientation, local);
            XrPosef pose{};
            pose.orientation = head.orientation;
            pose.position = XrVector3f{
                head.position.x + offset.x,
                head.position.y + offset.y,
                head.position.z + offset.z };
            return pose;
        }

        XrPosef BuildOverlaySubmitPose(
            uint32_t overlayIndex,
            const L4D2VROpenXrOverlayDesc& overlay,
            const std::vector<XrView>& locatedViews,
            uint32_t locatedCount,
            const XrPosef* gameRenderCenterPose = nullptr)
        {
            if ((overlay.reserved1 & L4D2VR_OPENXR_OVERLAY_FLAG_HEAD_LOCKED) != 0
                && (!locatedViews.empty() || gameRenderCenterPose))
                return BuildHeadLockedOverlayPose(overlay, locatedViews, locatedCount, gameRenderCenterPose);
            const XrPosef pose = BuildOverlayPose(overlay, locatedViews, locatedCount, gameRenderCenterPose);
            if (overlayIndex >= m_OverlaySpatialLocks.size() || !OverlayUsesSpatialLock(overlayIndex))
                return pose;

            OverlaySpatialLock& lock = m_OverlaySpatialLocks[overlayIndex];
            if (!lock.valid || lock.epoch != overlay.reserved0)
            {
                lock.valid = true;
                lock.epoch = overlay.reserved0;
                lock.pose = pose;
                m_Log.Print(
                    "[OpenXR][OverlayLayer] captured spatial lock overlay=%s epoch=%u posePos=(%.4f %.4f %.4f) poseQuat=(%.4f %.4f %.4f %.4f)",
                    OverlayName(overlayIndex),
                    overlay.reserved0,
                    pose.position.x,
                    pose.position.y,
                    pose.position.z,
                    pose.orientation.x,
                    pose.orientation.y,
                    pose.orientation.z,
                    pose.orientation.w);
            }

            return lock.pose;
        }

        XrPosef BuildCurvedOverlaySlicePose(
            const L4D2VROpenXrOverlayDesc& overlay,
            const std::vector<XrView>& locatedViews,
            uint32_t locatedCount,
            float sliceAngle,
            float radiusMeters,
            const XrPosef* gameRenderCenterPose = nullptr)
        {
            const OverlayAnchor anchor = BuildOverlayAnchor(overlay, locatedViews, locatedCount, gameRenderCenterPose);
            const float sideOffset = radiusMeters * std::sin(sliceAngle);
            const float viewerOffset = radiusMeters * (1.0f - std::cos(sliceAngle));

            XrPosef pose{};
            pose.orientation = MakeOpenXrYawQuaternion(anchor.yaw - sliceAngle);
            pose.position.x = anchor.center.x + anchor.right.x * sideOffset - anchor.forward.x * viewerOffset;
            pose.position.y = anchor.center.y + anchor.right.y * sideOffset - anchor.forward.y * viewerOffset;
            pose.position.z = anchor.center.z + anchor.right.z * sideOffset - anchor.forward.z * viewerOffset;
            return pose;
        }

        void CmdTransitionImage(VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout,
            VkAccessFlags srcAccess, VkAccessFlags dstAccess,
            VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage)
        {
            VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            barrier.srcAccessMask = srcAccess;
            barrier.dstAccessMask = dstAccess;
            barrier.oldLayout = oldLayout;
            barrier.newLayout = newLayout;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            barrier.subresourceRange.levelCount = 1;
            barrier.subresourceRange.layerCount = 1;
            m_Vk.vkCmdPipelineBarrier(m_CommandBuffer, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        }

        bool CmdRenderShaderBlitWithDescriptor(VulkanEyeSwapchain& target, uint32_t imageIndex, const VulkanGameEyeTexture& source, VkDescriptorSet descriptorSet, bool containFit, bool flipY,
            bool box = false)
        {
            if (!m_UseShaderBlit ||
                imageIndex >= target.framebuffers.size() ||
                source.view == VK_NULL_HANDLE ||
                m_BlitPipeline == VK_NULL_HANDLE ||
                m_BlitPipelineLayout == VK_NULL_HANDLE ||
                descriptorSet == VK_NULL_HANDLE)
            {
                return false;
            }

            ContainBlitRect dest{ 0, 0, static_cast<int32_t>(target.width), static_cast<int32_t>(target.height) };
            if (containFit)
            {
                uint32_t srcW = 0;
                uint32_t srcH = 0;
                BoundedSourcePixels(source.width, source.height, source.uMin, source.vMin, source.uMax, source.vMax, srcW, srcH);
                dest = ComputeContainBlitRect(srcW, srcH, target.width, target.height);
            }

            VkClearValue clear{};
            VkRenderPassBeginInfo beginInfo{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
            beginInfo.renderPass = m_BlitRenderPass;
            beginInfo.framebuffer = target.framebuffers[imageIndex];
            beginInfo.renderArea.extent = { target.width, target.height };
            beginInfo.clearValueCount = 1;
            beginInfo.pClearValues = &clear;

            m_Vk.vkCmdBeginRenderPass(m_CommandBuffer, &beginInfo, VK_SUBPASS_CONTENTS_INLINE);

            VkViewport viewport{};
            viewport.x = static_cast<float>(dest.x);
            viewport.y = static_cast<float>(dest.y);
            viewport.width = static_cast<float>(dest.w);
            viewport.height = static_cast<float>(dest.h);
            viewport.minDepth = 0.0f;
            viewport.maxDepth = 1.0f;
            m_Vk.vkCmdSetViewport(m_CommandBuffer, 0, 1, &viewport);

            VkRect2D scissor{};
            scissor.offset = { dest.x, dest.y };
            scissor.extent = { static_cast<uint32_t>(dest.w), static_cast<uint32_t>(dest.h) };
            m_Vk.vkCmdSetScissor(m_CommandBuffer, 0, 1, &scissor);

            VkPipeline pipeline = (flipY && m_BlitPipelineFlipY != VK_NULL_HANDLE) ? m_BlitPipelineFlipY : m_BlitPipeline;
            if (box && m_BlitPipelineBox != VK_NULL_HANDLE)
                pipeline = (flipY && m_BlitPipelineBoxFlipY != VK_NULL_HANDLE) ? m_BlitPipelineBoxFlipY : m_BlitPipelineBox;
            m_Vk.vkCmdBindPipeline(m_CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            m_Vk.vkCmdBindDescriptorSets(
                m_CommandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                m_BlitPipelineLayout,
                0,
                1,
                &descriptorSet,
                0,
                nullptr);

            // Sample the bounded source. Do not swap vMin/vMax: mix(0,1,t) vs
            // mix(1,0,t) did not change the Quest SteamVR image (2026-09-01).
            // Do not use a negative viewport: G2/SteamVR got yellow/white bands.
            // SteamVR+Touch binds a VS that negates NDC Y. Overlays pass flipY=false.
            const float bounds[4] = { source.uMin, source.vMin, source.uMax, source.vMax };
            m_Vk.vkCmdPushConstants(
                m_CommandBuffer,
                m_BlitPipelineLayout,
                VK_SHADER_STAGE_FRAGMENT_BIT,
                0,
                sizeof(bounds),
                bounds);

            m_Vk.vkCmdDraw(m_CommandBuffer, 3, 1, 0, 0);
            m_Vk.vkCmdEndRenderPass(m_CommandBuffer);
            return true;
        }

        bool CmdRenderShaderBlit(uint32_t eyeIndex, VulkanEyeSwapchain& eye, uint32_t imageIndex, const VulkanGameEyeTexture& source, bool containFit)
        {
            if (eyeIndex >= L4D2VR_OPENXR_EYE_COUNT)
                return false;
            return CmdRenderShaderBlitWithDescriptor(eye, imageIndex, source, m_BlitDescriptorSets[eyeIndex], containFit, m_FlipSubmitY,
                m_DownsampleBox);
        }

        bool CmdRenderOverlayShaderBlit(uint32_t overlayIndex, VulkanEyeSwapchain& swapchain, uint32_t imageIndex, const VulkanGameEyeTexture& source)
        {
            const uint32_t descriptorIndex = OverlayBlitDescriptorIndex(overlayIndex);
            if (overlayIndex >= L4D2VR_OPENXR_OVERLAY_COUNT || descriptorIndex >= m_BlitDescriptorSets.size())
                return false;
            return CmdRenderShaderBlitWithDescriptor(swapchain, imageIndex, source, m_BlitDescriptorSets[descriptorIndex], false, false);
        }

        VkCommandBuffer BlitCommandBuffer(uint32_t index) const
        {
            return m_CommandBuffers[m_BlitSet * kHelperCommandBuffersPerSet + index];
        }

        uint32_t OutstandingBlitFences() const
        {
            uint32_t n = 0;
            for (uint32_t i = 0; i < kHelperBlitSets; ++i)
            {
                if (m_BlitFenceOutstanding[i])
                    ++n;
            }
            return n;
        }

        bool PollBlitFenceSet(uint32_t set, uint64_t timeoutNs)
        {
            if (set >= kHelperBlitSets || !m_BlitFenceOutstanding[set])
                return true;
            if (m_BlitFence[set] == VK_NULL_HANDLE || !m_Vk.vkWaitForFences)
            {
                m_BlitFenceOutstanding[set] = false;
                return true;
            }
            const VkResult vkResult = m_Vk.vkWaitForFences(m_VkDevice, 1, &m_BlitFence[set], VK_TRUE, timeoutNs);
            if (vkResult == VK_TIMEOUT)
                return false;
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkWaitForFences set=%u failed: %s (%d)", set, VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }
            if (m_Vk.vkResetFences)
                m_Vk.vkResetFences(m_VkDevice, 1, &m_BlitFence[set]);
            m_BlitFenceOutstanding[set] = false;
            if (m_BlitFenceFrameId[set] != 0)
            {
                m_Bridge.NoteConsumedFrame(m_BlitFenceFrameId[set]);
                m_BlitFenceFrameId[set] = 0;
            }
            return true;
        }

        void PollBlitFences(uint64_t timeoutNs = 0)
        {
            for (uint32_t i = 0; i < kHelperBlitSets; ++i)
                PollBlitFenceSet(i, timeoutNs);
        }

        bool SelectBlitSet()
        {
            PollBlitFences(0);
            const uint32_t next = m_BlitSet ^ 1u;
            if (!m_BlitFenceOutstanding[next])
            {
                m_BlitSet = next;
                return true;
            }
            return !m_BlitFenceOutstanding[m_BlitSet];
        }

        bool SignalBlitFence(uint32_t consumedFrameId)
        {
            const uint32_t set = m_BlitSet;
            if (set >= kHelperBlitSets || m_BlitFence[set] == VK_NULL_HANDLE || !m_Vk.vkQueueSubmit)
            {
                if (m_Vk.vkQueueWaitIdle)
                    m_Vk.vkQueueWaitIdle(m_GraphicsQueue);
                if (consumedFrameId != 0)
                    m_Bridge.NoteConsumedFrame(consumedFrameId);
                return true;
            }
            VkSubmitInfo submitInfo{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            const VkResult vkResult = m_Vk.vkQueueSubmit(m_GraphicsQueue, 1, &submitInfo, m_BlitFence[set]);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkQueueSubmit(blit fence) set=%u failed: %s (%d)", set, VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }
            m_BlitFenceOutstanding[set] = true;
            m_BlitFenceFrameId[set] = consumedFrameId;
            return true;
        }

        bool ReleaseEyeSwapchain(uint32_t eyeIndex)
        {
            if (eyeIndex >= L4D2VR_OPENXR_EYE_COUNT || !m_EyeSwapchainAcquired[eyeIndex])
                return true;
            m_EyeSwapchainAcquired[eyeIndex] = false;
            if (eyeIndex >= m_Eyes.size() || m_Eyes[eyeIndex].handle == XR_NULL_HANDLE
                || !m_Xr.xrReleaseSwapchainImage)
                return false;
            XrSwapchainImageReleaseInfo releaseInfo{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
            return Succeeded(m_Log, "xrReleaseSwapchainImage",
                m_Xr.xrReleaseSwapchainImage(m_Eyes[eyeIndex].handle, &releaseInfo));
        }

        void ReleaseAllAcquiredEyeSwapchains()
        {
            for (uint32_t eye = 0; eye < L4D2VR_OPENXR_EYE_COUNT; ++eye)
                ReleaseEyeSwapchain(eye);
        }

        bool WaitGraphicsQueueIdle()
        {
            if (!m_Vk.vkQueueWaitIdle || m_GraphicsQueue == VK_NULL_HANDLE)
                return true;
            const VkResult vkResult = m_Vk.vkQueueWaitIdle(m_GraphicsQueue);
            if (vkResult != VK_SUCCESS)
            {
                m_Log.Print("vkQueueWaitIdle(stereo pair) failed: %s (%d)",
                    VkResultName(vkResult), static_cast<int>(vkResult));
                return false;
            }
            return true;
        }

        // Eye swapchain at the game eye's size, so the eye blit is a 1:1 copy
        // and only the runtime resamples (lens warp), like a game that renders
        // into the swapchain. The recommended size made the helper resample
        // 4096x4096 -> 3824x3904 with a single-mip bilinear shader before the
        // runtime resampled again (PSVR2, 2026-10-30). Only when the game
        // supplies the FOV for the whole image (fill blit); within
        // maxImageRect. A size the runtime refuses is not retried; the
        // recommended size comes back.
        void MatchEyeSwapchainToSource(uint32_t eyeIndex)
        {
            // Box downsample keeps the recommended size: the helper does the
            // filtered downscale, the runtime's distortion pass stays ~1:1.
            if (m_DownsampleBox || !m_SwapchainAtSourceSize || !m_Bridge.HasState() || eyeIndex >= m_Eyes.size()
                || eyeIndex >= m_ViewConfigs.size() || m_EyeSwapchainAcquired[eyeIndex])
                return;
            const VulkanGameEyeTexture& source = m_GameEyes[eyeIndex];
            if (source.image == VK_NULL_HANDLE || !(source.haveExplicitFov || m_GameRendersRuntimeFov))
                return;
            uint32_t width = 0;
            uint32_t height = 0;
            BoundedSourcePixels(source.width, source.height, source.uMin, source.vMin, source.uMax, source.vMax, width, height);
            VulkanEyeSwapchain& eye = m_Eyes[eyeIndex];
            if (eye.width == width && eye.height == height)
                return;
            if (m_EyeSourceSizeFailedW[eyeIndex] == width && m_EyeSourceSizeFailedH[eyeIndex] == height)
                return;
            const XrViewConfigurationView& view = m_ViewConfigs[eyeIndex];
            const uint32_t maxW = view.maxImageRectWidth ? view.maxImageRectWidth : 4096u;
            const uint32_t maxH = view.maxImageRectHeight ? view.maxImageRectHeight : 4096u;
            if (width < 640 || height < 360 || width > maxW || height > maxH)
            {
                m_EyeSourceSizeFailedW[eyeIndex] = width;
                m_EyeSourceSizeFailedH[eyeIndex] = height;
                m_Log.Print("Eye %u swapchain stays %ux%u: source %ux%u outside 640x360..%ux%u (maxImageRect)",
                    eyeIndex, eye.width, eye.height, width, height, maxW, maxH);
                return;
            }
            // The old swapchain's images may still be read by queued blits.
            WaitGraphicsQueueIdle();
            const uint32_t oldW = eye.width;
            const uint32_t oldH = eye.height;
            DestroyEyeSwapchain(eye);
            if (CreateEyeSwapchain(eyeIndex, width, height))
            {
                m_Log.Print("Eye %u swapchain %ux%u -> %ux%u (game eye size; 1:1 copy, only the runtime resamples)",
                    eyeIndex, oldW, oldH, width, height);
                return;
            }
            m_EyeSourceSizeFailedW[eyeIndex] = width;
            m_EyeSourceSizeFailedH[eyeIndex] = height;
            DestroyEyeSwapchain(eye);
            uint32_t recW = 0;
            uint32_t recH = 0;
            ChooseOpenXrSwapchainExtent(view, recW, recH);
            const bool restored = CreateEyeSwapchain(eyeIndex, recW, recH);
            m_Log.Print("Eye %u swapchain at source size %ux%u failed; recommended %ux%u restored=%u",
                eyeIndex, width, height, recW, recH, restored ? 1u : 0u);
        }

        bool EnsureFrameCapture()
        {
            if (m_CapImage != VK_NULL_HANDLE)
                return true;
            if (m_CapFailed || m_VkDevice == VK_NULL_HANDLE || m_CommandPool == VK_NULL_HANDLE)
                return false;
            m_CapFailed = true;   // until everything below worked
            VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            info.imageType = VK_IMAGE_TYPE_2D;
            info.format = VK_FORMAT_B8G8R8A8_UNORM;
            info.extent = { kCapW, kCapH, 1 };
            info.mipLevels = 1;
            info.arrayLayers = kCapLayers;
            info.samples = VK_SAMPLE_COUNT_1_BIT;
            info.tiling = VK_IMAGE_TILING_OPTIMAL;
            info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (m_Vk.vkCreateImage(m_VkDevice, &info, nullptr, &m_CapImage) != VK_SUCCESS)
            {
                m_CapImage = VK_NULL_HANDLE;
                m_Log.Print("[FrameCapture] vkCreateImage failed; capture off");
                return false;
            }
            VkMemoryRequirements req{};
            m_Vk.vkGetImageMemoryRequirements(m_VkDevice, m_CapImage, &req);
            uint32_t type = 0;
            FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, type);
            VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            alloc.allocationSize = req.size;
            alloc.memoryTypeIndex = type;
            VkCommandBufferAllocateInfo cbInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            cbInfo.commandPool = m_CommandPool;
            cbInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cbInfo.commandBufferCount = 1;
            if (m_Vk.vkAllocateMemory(m_VkDevice, &alloc, nullptr, &m_CapMemory) != VK_SUCCESS
                || m_Vk.vkBindImageMemory(m_VkDevice, m_CapImage, m_CapMemory, 0) != VK_SUCCESS
                || (m_CapCommandBuffer == VK_NULL_HANDLE
                    && m_Vk.vkAllocateCommandBuffers(m_VkDevice, &cbInfo, &m_CapCommandBuffer) != VK_SUCCESS))
            {
                m_Log.Print("[FrameCapture] memory/command buffer failed; capture off");
                DestroyFrameCapture();
                return false;
            }
            m_CapFailed = false;
            m_Log.Print("[FrameCapture] on: %u frames of %ux%u (both eyes), %.0f MB; the \"Save last frames\" gesture writes the last 4 s",
                kCapLayers, kCapW, kCapH, static_cast<double>(req.size) / (1024.0 * 1024.0));
            return true;
        }

        void DestroyFrameCapture()
        {
            // m_CapCommandBuffer stays for the next time; freed with the pool.
            if (m_CapImage != VK_NULL_HANDLE)
                m_Vk.vkDestroyImage(m_VkDevice, m_CapImage, nullptr);
            if (m_CapMemory != VK_NULL_HANDLE)
                m_Vk.vkFreeMemory(m_VkDevice, m_CapMemory, nullptr);
            m_CapImage = VK_NULL_HANDLE;
            m_CapMemory = VK_NULL_HANDLE;
            m_CapLayoutReady = false;
            m_CapHead = m_CapCount = 0;
        }

        // Into m_CommandBuffer, after this eye's blit: the same game image,
        // scaled into this eye's half of the ring's head layer.
        void CmdCaptureEye(uint32_t eyeIndex, const VulkanGameEyeTexture& src)
        {
            if (!m_CapWanted || eyeIndex > 1 || src.image == VK_NULL_HANDLE || !EnsureFrameCapture())
                return;
            if (!m_CapLayoutReady)
            {
                VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
                b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = m_CapImage;
                b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, kCapLayers };
                b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                m_Vk.vkCmdPipelineBarrier(m_CommandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    0, 0, nullptr, 0, nullptr, 1, &b);
                m_CapLayoutReady = true;
            }
            VkImageBlit blit{};
            blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            blit.srcOffsets[0] = { 0, 0, 0 };
            blit.srcOffsets[1] = { static_cast<int32_t>(src.width), static_cast<int32_t>(src.height), 1 };
            blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, m_CapHead, 1 };
            const int32_t x0 = eyeIndex == 0 ? 0 : static_cast<int32_t>(kCapW / 2);
            blit.dstOffsets[0] = { x0, 0, 0 };
            blit.dstOffsets[1] = { x0 + static_cast<int32_t>(kCapW / 2), static_cast<int32_t>(kCapH), 1 };
            m_Vk.vkCmdBlitImage(m_CommandBuffer, src.image, src.layout, m_CapImage, VK_IMAGE_LAYOUT_GENERAL,
                1, &blit, VK_FILTER_LINEAR);
        }

        void CaptureFrameDone(uint32_t frameId)
        {
            if (m_CapImage == VK_NULL_HANDLE)
                return;
            m_CapFrameId[m_CapHead] = frameId;
            m_CapMs[m_CapHead] = QpcNowMs();
            m_CapHead = (m_CapHead + 1) % kCapLayers;
            if (m_CapCount < kCapLayers)
                ++m_CapCount;
        }

        std::string CaptureSubmitsText(double now) const
        {
            std::string text = "ms before the mark, game frame, new/held picture, layer (stereo/flat), flat flag of the pose, "
                "pose gen, overlays, then per eye: position, orientation, fov L R U D (rad)\n";
            const uint32_t n = std::min(m_CapSubmitCount, kCapSubmits);
            for (uint32_t i = m_CapSubmitCount - n; i != m_CapSubmitCount; ++i)
            {
                const CapSubmit& s = m_CapSubmits[i % kCapSubmits];
                if (now - s.ms > 4000.0)
                    continue;
                char line[512];
                int len = std::snprintf(line, sizeof(line), "%7.1f f%u %s %s mono=%u gen=%u ov=%u", now - s.ms, s.frameId,
                    s.fresh ? "new " : "held", s.stereo ? "stereo" : s.flat ? "flat  " : "none  ", s.monoFlag ? 1u : 0u,
                    s.poseGen, s.overlays);
                for (uint32_t e = 0; e < 2 && len > 0 && len < static_cast<int>(sizeof(line)); ++e)
                    len += std::snprintf(line + len, sizeof(line) - len,
                        " | %.4f %.4f %.4f  %.4f %.4f %.4f %.4f  %.4f %.4f %.4f %.4f",
                        s.pose[e].position.x, s.pose[e].position.y, s.pose[e].position.z,
                        s.pose[e].orientation.x, s.pose[e].orientation.y, s.pose[e].orientation.z, s.pose[e].orientation.w,
                        s.fov[e].angleLeft, s.fov[e].angleRight, s.fov[e].angleUp, s.fov[e].angleDown);
                text += line;
                text += '\n';
            }
            return text;
        }

        // Once per frame, outside command buffer recording: the game's word
        // (bit 19 = keep the ring, bits 20-27 = save request counter).
        void UpdateFrameCapture(uint32_t word)
        {
            if ((word & 0x80000000u) == 0)
                return;
            const bool want = (word & 0x80000u) != 0;
            const uint32_t seq = (word >> 20) & 0xFFu;
            if (want)
                CheckFrameCaptureMark(seq);
            else
                m_CapMarkSeen = seq;
            if (m_CapWanted && !want && m_CapImage != VK_NULL_HANDLE)
            {
                WaitGraphicsQueueIdle();
                DestroyFrameCapture();
                m_Log.Print("[FrameCapture] off");
            }
            m_CapWanted = want;
        }

        void CheckFrameCaptureMark(uint32_t markSeq)
        {
            if (markSeq == m_CapMarkSeen)
                return;
            m_CapMarkSeen = markSeq;
            if (markSeq == 0 || m_CapImage == VK_NULL_HANDLE || m_CapCount == 0 || m_CapCommandBuffer == VK_NULL_HANDLE)
                return;
            const double now = QpcNowMs();
            uint32_t n = 0;   // newest first, within 4 s
            while (n < m_CapCount && now - m_CapMs[(m_CapHead + kCapLayers - 1 - n) % kCapLayers] <= 4000.0)
                ++n;
            if (n == 0)
                return;
            const VkDeviceSize layerBytes = static_cast<VkDeviceSize>(kCapW) * kCapH * 4u;
            VulkanImageDumpTarget buf{};
            VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
            bi.size = layerBytes * n;
            bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (m_Vk.vkCreateBuffer(m_VkDevice, &bi, nullptr, &buf.buffer) != VK_SUCCESS)
            {
                m_Log.Print("[FrameCapture] mark #%u: vkCreateBuffer failed", markSeq);
                return;
            }
            VkMemoryRequirements req{};
            m_Vk.vkGetBufferMemoryRequirements(m_VkDevice, buf.buffer, &req);
            uint32_t type = 0;
            VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            alloc.allocationSize = req.size;
            if (!FindExactMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, type)
                || (alloc.memoryTypeIndex = type, m_Vk.vkAllocateMemory(m_VkDevice, &alloc, nullptr, &buf.memory)) != VK_SUCCESS
                || m_Vk.vkBindBufferMemory(m_VkDevice, buf.buffer, buf.memory, 0) != VK_SUCCESS)
            {
                m_Log.Print("[FrameCapture] mark #%u: staging memory failed", markSeq);
                DestroyImageDumpTarget(buf);
                return;
            }
            WaitGraphicsQueueIdle();
            m_Vk.vkResetCommandBuffer(m_CapCommandBuffer, 0);
            VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            m_Vk.vkBeginCommandBuffer(m_CapCommandBuffer, &begin);
            VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            m_Vk.vkCmdPipelineBarrier(m_CapCommandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 1, &mb, 0, nullptr, 0, nullptr);
            std::vector<uint32_t> order(n);   // oldest first
            for (uint32_t i = 0; i < n; ++i)
            {
                const uint32_t layer = (m_CapHead + kCapLayers - n + i) % kCapLayers;
                order[i] = layer;
                VkBufferImageCopy c{};
                c.bufferOffset = layerBytes * i;
                c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1 };
                c.imageExtent = { kCapW, kCapH, 1 };
                m_Vk.vkCmdCopyImageToBuffer(m_CapCommandBuffer, m_CapImage, VK_IMAGE_LAYOUT_GENERAL, buf.buffer, 1, &c);
            }
            m_Vk.vkEndCommandBuffer(m_CapCommandBuffer);
            VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &m_CapCommandBuffer;
            const double t0 = QpcNowMs();
            if (m_Vk.vkQueueSubmit(m_GraphicsQueue, 1, &submit, VK_NULL_HANDLE) != VK_SUCCESS)
            {
                m_Log.Print("[FrameCapture] mark #%u: submit failed", markSeq);
                DestroyImageDumpTarget(buf);
                return;
            }
            WaitGraphicsQueueIdle();
            auto pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(layerBytes * n));
            void* mapped = nullptr;
            if (m_Vk.vkMapMemory(m_VkDevice, buf.memory, 0, layerBytes * n, 0, &mapped) == VK_SUCCESS && mapped)
            {
                std::memcpy(pixels->data(), mapped, pixels->size());
                m_Vk.vkUnmapMemory(m_VkDevice, buf.memory);
            }
            DestroyImageDumpTarget(buf);
            char dir[64];
            SYSTEMTIME st{};
            ::GetLocalTime(&st);
            std::snprintf(dir, sizeof(dir), "frame_capture_%04u%02u%02u-%02u%02u%02u", unsigned(st.wYear), unsigned(st.wMonth),
                unsigned(st.wDay), unsigned(st.wHour), unsigned(st.wMinute), unsigned(st.wSecond));
            ::CreateDirectoryA(dir, nullptr);
            char full[MAX_PATH] = {};
            ::GetFullPathNameA(dir, MAX_PATH, full, nullptr);
            m_Log.Print("[FrameCapture] mark #%u: %u frames (%.0f ms back) -> %s (copy %.0f ms; files f<game frame>_<ms before the mark>.bmp)",
                markSeq, n, now - m_CapMs[order[0]], full, QpcNowMs() - t0);
            auto names = std::make_shared<std::vector<std::string>>();
            for (uint32_t i = 0; i < n; ++i)
            {
                char path[160];
                std::snprintf(path, sizeof(path), "%s\\%03u_f%u_%04.0fms.bmp", dir, i, m_CapFrameId[order[i]], now - m_CapMs[order[i]]);
                names->push_back(path);
            }
            const std::string submits = CaptureSubmitsText(now);
            const std::string submitsPath = std::string(dir) + "\\submits.txt";
            std::thread([pixels, names, layerBytes, submits, submitsPath]() {
                if (FILE* f = std::fopen(submitsPath.c_str(), "wb"))
                {
                    std::fwrite(submits.data(), 1, submits.size(), f);
                    std::fclose(f);
                }
                for (size_t i = 0; i < names->size(); ++i)
                    WriteImageDumpBmp((*names)[i], kCapW, kCapH, VK_FORMAT_B8G8R8A8_UNORM, pixels->data() + layerBytes * i);
            }).detach();
        }

        bool RenderEye(uint32_t eyeIndex, uint32_t frameIndex, uint32_t sharedFrameId,
            bool waitForQueueIdle = true, bool releaseSwapchain = true)
        {
            if (eyeIndex >= L4D2VR_OPENXR_EYE_COUNT)
                return false;
            MatchEyeSwapchainToSource(eyeIndex);
            if (eyeIndex >= m_Eyes.size() || m_Eyes[eyeIndex].handle == XR_NULL_HANDLE)
                return false;
            m_CommandBuffer = BlitCommandBuffer(eyeIndex);
            VulkanEyeSwapchain& eye = m_Eyes[eyeIndex];
            XrSwapchainImageAcquireInfo acquireInfo{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
            uint32_t imageIndex = 0;
            XrResult xrResult = m_Xr.xrAcquireSwapchainImage(eye.handle, &acquireInfo, &imageIndex);
            if (!Succeeded(m_Log, "xrAcquireSwapchainImage", xrResult))
                return false;
            m_EyeSwapchainAcquired[eyeIndex] = true;
            XrSwapchainImageWaitInfo waitInfo{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
            waitInfo.timeout = XR_INFINITE_DURATION;
            xrResult = m_Xr.xrWaitSwapchainImage(eye.handle, &waitInfo);
            if (!Succeeded(m_Log, "xrWaitSwapchainImage", xrResult))
            {
                ReleaseEyeSwapchain(eyeIndex);
                return false;
            }

            const VkImage dstImage = eye.images[imageIndex].image;
            VkResult vkResult = m_Vk.vkResetCommandBuffer(m_CommandBuffer, 0);
            if (vkResult != VK_SUCCESS)
            {
                ReleaseEyeSwapchain(eyeIndex);
                return false;
            }
            VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkResult = m_Vk.vkBeginCommandBuffer(m_CommandBuffer, &beginInfo);
            if (vkResult != VK_SUCCESS)
            {
                ReleaseEyeSwapchain(eyeIndex);
                return false;
            }

            VulkanImageDumpTarget sourceDump;
            VulkanImageDumpTarget swapchainDump;
            if (m_Bridge.HasState())
            {
                const VulkanGameEyeTexture& source = m_GameEyes[eyeIndex];
                if (source.image == VK_NULL_HANDLE)
                {
                    ReleaseEyeSwapchain(eyeIndex);
                    return false;
                }
                VulkanGameEyeTexture blitSource = source;
                L4D2VROpenXrPoseDesc cropPose{};
                const bool poseMono =
                    m_Bridge.ReadGameRenderPose(cropPose) &&
                    (cropPose.reserved1 & L4D2VR_OPENXR_POSE_FLAG_MONO) != 0;
                const bool explicitUv =
                    source.uMin > 0.001f || source.vMin > 0.001f
                    || source.uMax < 0.999f || source.vMax < 0.999f;
                const bool cropProjection = !m_GameRendersRuntimeFov && !source.haveExplicitFov
                    && m_UseRuntimeProjectionFov && m_HaveLocatedFov
                    && !poseMono && !explicitUv;
                if (cropProjection)
                {
                    float uMin = 0.0f, vMin = 0.0f, uMax = 1.0f, vMax = 1.0f;
                    if (ComputeProjectionCropUv(
                        m_LocatedFov[L4D2VR_OPENXR_EYE_LEFT],
                        m_LocatedFov[L4D2VR_OPENXR_EYE_RIGHT],
                        eyeIndex,
                        uMin, vMin, uMax, vMax))
                    {
                        blitSource.uMin = uMin;
                        blitSource.vMin = vMin;
                        blitSource.uMax = uMax;
                        blitSource.vMax = vMax;
                    }
                    static bool s_loggedProjectionCrop = false;
                    if (!s_loggedProjectionCrop && eyeIndex == 0)
                    {
                        s_loggedProjectionCrop = true;
                        float rU0 = 0.0f, rV0 = 0.0f, rU1 = 1.0f, rV1 = 1.0f;
                        ComputeProjectionCropUv(
                            m_LocatedFov[L4D2VR_OPENXR_EYE_LEFT],
                            m_LocatedFov[L4D2VR_OPENXR_EYE_RIGHT],
                            L4D2VR_OPENXR_EYE_RIGHT,
                            rU0, rV0, rU1, rV1);
                        m_Log.Print(
                            "OpenXR projection UV crop: on (Oculus/Meta hidden-area) L=(%.4f %.4f %.4f %.4f) R=(%.4f %.4f %.4f %.4f)",
                            blitSource.uMin, blitSource.vMin, blitSource.uMax, blitSource.vMax,
                            rU0, rV0, rU1, rV1);
                    }
                }
                // Shader mix(vMin,vMax) UV swap did not change the Quest
                // SteamVR image (2026-09-01). Transfer dstOffsets swap is a
                // no-op on NVIDIA. Negative viewport made yellow bands on G2.
                // SteamVR+Touch uses a second blit VS that negates NDC Y.
                const bool flipY = m_FlipSubmitY;
                const bool useShaderBlit = m_UseShaderBlit;
                // When the game supplies the frustum (explicit FOV, or it
                // renders the runtime FOV) that FOV is submitted for the whole
                // imageRect, so the image must fill it. Contain fit kept the
                // source aspect and never scaled up: 4096x4096 into 3824x3904
                // left 40 px bars and squeezed the picture ~2 % vertically
                // (PSVR2, 2026-10-30), and RenderScale < 1 drew a shrunken
                // picture. Contain fit stays for images without a matching FOV
                // (window-sized eyes, where stretching repeated the last row).
                const bool gameSuppliesFov = source.haveExplicitFov || m_GameRendersRuntimeFov;
                const bool containFit = !cropProjection && !gameSuppliesFov;
                static int s_loggedBlitKey = -1;
                const int blitKey = (flipY ? 1 : 0) | (cropProjection ? 2 : 0) | (useShaderBlit ? 4 : 0)
                    | (containFit ? 8 : 0);
                if (eyeIndex == 0 && s_loggedBlitKey != blitKey)
                {
                    s_loggedBlitKey = blitKey;
                    m_Log.Print("Using %s Vulkan eye blit path for swapchain format=%u flipY=%u crop=%u ndcYFlip=%u fit=%s",
                        useShaderBlit ? "sRGB shader" : "transfer",
                        static_cast<unsigned int>(eye.format),
                        flipY ? 1u : 0u,
                        cropProjection ? 1u : 0u,
                        (flipY && useShaderBlit && m_BlitPipelineFlipY != VK_NULL_HANDLE) ? 1u : 0u,
                        containFit ? "contain" : "fill");
                }
                {
                    // Which scaling path this eye uses, logged on every change:
                    // box downsample to the recommended size, 1:1 at the game
                    // eye size, or a plain single-tap resample.
                    uint32_t srcW = 0;
                    uint32_t srcH = 0;
                    BoundedSourcePixels(blitSource.width, blitSource.height, blitSource.uMin, blitSource.vMin, blitSource.uMax, blitSource.vMax, srcW, srcH);
                    const bool boxActive = m_DownsampleBox && useShaderBlit && m_BlitPipelineBox != VK_NULL_HANDLE;
                    const char* path = boxActive ? "box downsample"
                        : (srcW == eye.width && srcH == eye.height) ? "1:1 copy"
                        : "single-tap resample";
                    static uint32_t s_pathKey[L4D2VR_OPENXR_EYE_COUNT][5] = {};
                    const uint32_t key[5] = { srcW, srcH, eye.width, eye.height, boxActive ? 2u : 1u };
                    if (eyeIndex < L4D2VR_OPENXR_EYE_COUNT && std::memcmp(s_pathKey[eyeIndex], key, sizeof(key)) != 0)
                    {
                        std::memcpy(s_pathKey[eyeIndex], key, sizeof(key));
                        m_Log.Print("Eye %u scale path: %s source %ux%u -> swapchain %ux%u%s",
                            eyeIndex, path, srcW, srcH, eye.width, eye.height,
                            (m_DownsampleBox && !boxActive) ? " (box requested but needs the sRGB shader path / pipeline)" : "");
                    }
                }
                {
                    static uint32_t s_eyeBlitLogBudget = 48;
                    if (s_eyeBlitLogBudget > 0)
                    {
                        --s_eyeBlitLogBudget;
                        uint32_t srcW = 0;
                        uint32_t srcH = 0;
                        BoundedSourcePixels(blitSource.width, blitSource.height, blitSource.uMin, blitSource.vMin, blitSource.uMax, blitSource.vMax, srcW, srcH);
                        const ContainBlitRect dest = containFit
                            ? ComputeContainBlitRect(srcW, srcH, eye.width, eye.height)
                            : ContainBlitRect{ 0, 0, static_cast<int32_t>(eye.width), static_cast<int32_t>(eye.height) };
                        m_Log.Print(
                            "[OpenXR][EyeBlit] eye=%s(%u) frame=%u sourceGen=%u sourceHandle=0x%llX sourceImage=0x%llX sourceSize=%ux%u sourceFormat=%u sourceBounds=(%.4f %.4f %.4f %.4f) dstSwapchain=0x%llX dstImage=0x%llX dstImageIndex=%u dstSize=%ux%u containBlit=(%d,%d %dx%d) path=%s crop=%u",
                            EyeName(eyeIndex),
                            eyeIndex,
                            frameIndex,
                            blitSource.generation,
                            static_cast<unsigned long long>(blitSource.kmtHandle),
                            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(blitSource.image)),
                            blitSource.width,
                            blitSource.height,
                            static_cast<unsigned int>(blitSource.format),
                            blitSource.uMin,
                            blitSource.vMin,
                            blitSource.uMax,
                            blitSource.vMax,
                            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(eye.handle)),
                            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(dstImage)),
                            imageIndex,
                            eye.width,
                            eye.height,
                            dest.x,
                            dest.y,
                            dest.w,
                            dest.h,
                            useShaderBlit ? "shader" : "transfer",
                            cropProjection ? 1u : 0u);
                    }
                }
                if (useShaderBlit)
                {
                    CmdTransitionImage(dstImage, eye.layouts[imageIndex], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                    if (!CmdRenderShaderBlit(eyeIndex, eye, imageIndex, blitSource, containFit))
                    {
                        ReleaseEyeSwapchain(eyeIndex);
                        return false;
                    }
                    eye.layouts[imageIndex] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                }
                else
                {
                    CmdTransitionImage(dstImage, eye.layouts[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        0, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

                    const VkClearColorValue black{ { 0.0f, 0.0f, 0.0f, 1.0f } };
                    VkImageSubresourceRange clearRange{};
                    clearRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    clearRange.levelCount = 1;
                    clearRange.layerCount = 1;
                    m_Vk.vkCmdClearColorImage(m_CommandBuffer, dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &clearRange);

                    const int32_t srcX0 = static_cast<int32_t>(std::floor(blitSource.uMin * static_cast<float>(blitSource.width)));
                    const int32_t srcY0 = static_cast<int32_t>(std::floor(blitSource.vMin * static_cast<float>(blitSource.height)));
                    const int32_t srcX1 = static_cast<int32_t>(std::ceil(blitSource.uMax * static_cast<float>(blitSource.width)));
                    const int32_t srcY1 = static_cast<int32_t>(std::ceil(blitSource.vMax * static_cast<float>(blitSource.height)));
                    const int32_t srcMinX = std::clamp(srcX0, 0, static_cast<int32_t>(blitSource.width) - 1);
                    const int32_t srcMinY = std::clamp(srcY0, 0, static_cast<int32_t>(blitSource.height) - 1);
                    const int32_t srcMaxX = std::clamp(srcX1, srcMinX + 1, static_cast<int32_t>(blitSource.width));
                    const int32_t srcMaxY = std::clamp(srcY1, srcMinY + 1, static_cast<int32_t>(blitSource.height));
                    uint32_t srcW = 0;
                    uint32_t srcH = 0;
                    BoundedSourcePixels(blitSource.width, blitSource.height, blitSource.uMin, blitSource.vMin, blitSource.uMax, blitSource.vMax, srcW, srcH);
                    const ContainBlitRect dest = containFit
                        ? ComputeContainBlitRect(srcW, srcH, eye.width, eye.height)
                        : ContainBlitRect{ 0, 0, static_cast<int32_t>(eye.width), static_cast<int32_t>(eye.height) };
                    VkImageBlit blit{};
                    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    blit.srcSubresource.layerCount = 1;
                    blit.srcOffsets[0] = { srcMinX, srcMinY, 0 };
                    blit.srcOffsets[1] = { srcMaxX, srcMaxY, 1 };
                    blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    blit.dstSubresource.layerCount = 1;
                    blit.dstOffsets[0] = { dest.x, dest.y, 0 };
                    blit.dstOffsets[1] = { dest.x + dest.w, dest.y + dest.h, 1 };
                    ApplyEyeSubmitYFlip(blit);
                    m_Vk.vkCmdBlitImage(m_CommandBuffer, blitSource.image, blitSource.layout,
                        dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

                    CmdTransitionImage(dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                    eye.layouts[imageIndex] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                }
                CmdCaptureEye(eyeIndex, blitSource);

                if (ShouldDumpOpenXrDebugImages(eyeIndex, frameIndex, sharedFrameId))
                {
                    const uint32_t dumpFrameId = IsSyntheticOpenXrSharedFrame(sharedFrameId)
                        ? frameIndex
                        : sharedFrameId;
                    if (CreateImageDumpTarget(
                        "source",
                        eyeIndex,
                        dumpFrameId,
                        source.width,
                        source.height,
                        source.format,
                        sourceDump))
                    {
                        CmdCopyImageToDumpTarget(source.image, source.layout, source.layout, sourceDump);
                    }
                    if (eye.supportsTransferSrc && CreateImageDumpTarget(
                        "swapchain",
                        eyeIndex,
                        dumpFrameId,
                        eye.width,
                        eye.height,
                        eye.format,
                        swapchainDump))
                    {
                        CmdCopyImageToDumpTarget(dstImage, eye.layouts[imageIndex], eye.layouts[imageIndex], swapchainDump);
                    }
                    else if (!eye.supportsTransferSrc)
                    {
                        m_Log.Print("[OpenXR][ImageDump] skip swapchain eye=%s(%u); runtime swapchain lacks transfer-src usage",
                            EyeName(eyeIndex), eyeIndex);
                    }
                }
            }
            else
            {
                CmdTransitionImage(dstImage, eye.layouts[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    0, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

                const float pulse = static_cast<float>((frameIndex % 180) / 179.0);
                const VkClearColorValue color = eyeIndex == 0
                    ? VkClearColorValue{ { 0.02f + 0.20f * pulse, 0.05f, 0.85f, 1.0f } }
                    : VkClearColorValue{ { 0.85f, 0.05f + 0.20f * pulse, 0.02f, 1.0f } };
                VkImageSubresourceRange range{};
                range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                range.levelCount = 1;
                range.layerCount = 1;
                m_Vk.vkCmdClearColorImage(m_CommandBuffer, dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);

                CmdTransitionImage(dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                eye.layouts[imageIndex] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            }

            vkResult = m_Vk.vkEndCommandBuffer(m_CommandBuffer);
            if (vkResult != VK_SUCCESS)
            {
                DestroyImageDumpTarget(sourceDump);
                DestroyImageDumpTarget(swapchainDump);
                ReleaseEyeSwapchain(eyeIndex);
                return false;
            }
            VkSubmitInfo submitInfo{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            submitInfo.commandBufferCount = 1;
            submitInfo.pCommandBuffers = &m_CommandBuffer;
            vkResult = m_Vk.vkQueueSubmit(m_GraphicsQueue, 1, &submitInfo, VK_NULL_HANDLE);
            if (vkResult != VK_SUCCESS)
            {
                DestroyImageDumpTarget(sourceDump);
                DestroyImageDumpTarget(swapchainDump);
                ReleaseEyeSwapchain(eyeIndex);
                return false;
            }
            if (waitForQueueIdle || sourceDump.buffer != VK_NULL_HANDLE || swapchainDump.buffer != VK_NULL_HANDLE)
            {
                vkResult = m_Vk.vkQueueWaitIdle(m_GraphicsQueue);
                if (vkResult != VK_SUCCESS)
                {
                    DestroyImageDumpTarget(sourceDump);
                    DestroyImageDumpTarget(swapchainDump);
                    ReleaseEyeSwapchain(eyeIndex);
                    return false;
                }
            }
            CompleteImageDumpTarget(sourceDump);
            CompleteImageDumpTarget(swapchainDump);

            if (releaseSwapchain)
            {
                if (!ReleaseEyeSwapchain(eyeIndex))
                    return false;
            }
            return true;
        }

        XrRect2Di BuildProjectionImageRect(const VulkanGameEyeTexture& source, const VulkanEyeSwapchain& eye)
        {
            const float u0 = std::clamp(std::min(source.uMin, source.uMax), 0.0f, 1.0f);
            const float u1 = std::clamp(std::max(source.uMin, source.uMax), 0.0f, 1.0f);
            const float v0 = std::clamp(std::min(source.vMin, source.vMax), 0.0f, 1.0f);
            const float v1 = std::clamp(std::max(source.vMin, source.vMax), 0.0f, 1.0f);

            const int32_t width = static_cast<int32_t>(eye.width);
            const int32_t height = static_cast<int32_t>(eye.height);
            if (width <= 0 || height <= 0)
                return XrRect2Di{ { 0, 0 }, { width, height } };

            const int32_t x0 = std::clamp(static_cast<int32_t>(std::floor(u0 * static_cast<float>(width) + 0.5f)), 0, width - 1);
            const int32_t y0 = std::clamp(static_cast<int32_t>(std::floor(v0 * static_cast<float>(height) + 0.5f)), 0, height - 1);
            const int32_t x1 = std::clamp(static_cast<int32_t>(std::floor(u1 * static_cast<float>(width) + 0.5f)), x0 + 1, width);
            const int32_t y1 = std::clamp(static_cast<int32_t>(std::floor(v1 * static_cast<float>(height) + 0.5f)), y0 + 1, height);
            return XrRect2Di{ { x0, y0 }, { x1 - x0, y1 - y0 } };
        }

        XrFovf MirrorProjectionFovHorizontal(const XrFovf& fov) const
        {
            XrFovf mirrored = fov;
            mirrored.angleLeft = -fov.angleRight;
            mirrored.angleRight = -fov.angleLeft;
            return mirrored;
        }

        bool IsFullSourceBounds(const VulkanGameEyeTexture& source) const
        {
            constexpr float kEpsilon = 0.0005f;
            return std::fabs(source.uMin) <= kEpsilon &&
                std::fabs(source.vMin) <= kEpsilon &&
                std::fabs(source.uMax - 1.0f) <= kEpsilon &&
                std::fabs(source.vMax - 1.0f) <= kEpsilon;
        }

        XrFovf BuildGameProjectionFov(
            const VulkanGameEyeTexture& source,
            const XrFovf& runtimeFov,
            uint32_t eyeIndex,
            bool useSymmetricProjectionFov)
        {
            // The game said exactly which frustum this image covers.
            if (m_Bridge.HasState() && source.haveExplicitFov)
            {
                static bool s_loggedExplicit[2] = {};
                if (eyeIndex < 2 && !s_loggedExplicit[eyeIndex])
                {
                    s_loggedExplicit[eyeIndex] = true;
                    m_Log.Print("Using explicit game projection FOV eye=%u (L=%.4f R=%.4f U=%.4f D=%.4f) runtime=(L=%.4f R=%.4f U=%.4f D=%.4f)",
                        eyeIndex,
                        source.explicitFov.angleLeft, source.explicitFov.angleRight,
                        source.explicitFov.angleUp, source.explicitFov.angleDown,
                        runtimeFov.angleLeft, runtimeFov.angleRight, runtimeFov.angleUp, runtimeFov.angleDown);
                }
                return source.explicitFov;
            }
            XrFovf gameFov{};
            const bool haveGameFov =
                m_Bridge.HasState() &&
                TryBuildSymmetricProjectionFov(source.renderFovXDeg, source.renderAspect, gameFov);
            const bool fullSourceBounds = IsFullSourceBounds(source);
            const bool useGameProjectionFov =
                haveGameFov &&
                !m_GameRendersRuntimeFov &&
                !m_UseRuntimeProjectionFov &&
                (useSymmetricProjectionFov || fullSourceBounds);

            static bool s_loggedProjection = false;
            if (!s_loggedProjection && eyeIndex == 0)
            {
                s_loggedProjection = true;
                const char* submitFovMode =
                    useGameProjectionFov
                        ? (useSymmetricProjectionFov ? "symmetric-game" : "auto-full-source-game")
                        : "runtime";
                m_Log.Print(
                    "Using OpenXR projection FOV; sourceBounds=(%.4f %.4f %.4f %.4f) fullSourceBounds=%u useSymmetricProjectionFov=%u autoFullSourceGameFov=%u gameProjectionValid=%u submitFov=%s gameProjection=(fovX=%.2f aspect=%.4f L=%.4f R=%.4f U=%.4f D=%.4f) runtimeLeftEyeFov=(L=%.4f R=%.4f U=%.4f D=%.4f)",
                    source.uMin,
                    source.vMin,
                    source.uMax,
                    source.vMax,
                    fullSourceBounds ? 1u : 0u,
                    useSymmetricProjectionFov ? 1u : 0u,
                    (fullSourceBounds && haveGameFov && !useSymmetricProjectionFov) ? 1u : 0u,
                    haveGameFov ? 1u : 0u,
                    submitFovMode,
                    source.renderFovXDeg,
                    source.renderAspect,
                    gameFov.angleLeft,
                    gameFov.angleRight,
                    gameFov.angleUp,
                    gameFov.angleDown,
                    runtimeFov.angleLeft,
                    runtimeFov.angleRight,
                    runtimeFov.angleUp,
                    runtimeFov.angleDown);
            }

            if (useGameProjectionFov)
                return gameFov;
            return runtimeFov;
        }

        int FrameLoop(const Options& options)
        {
            m_GameRendersRuntimeFov = options.gameRendersRuntimeFov;
            m_SwapchainAtSourceSize = options.swapchainAtSourceSize;
            m_DownsampleBox = options.downsampleBox;
            const ULONGLONG startTicks = GetTickCount64();
            uint32_t submittedFrames = 0;
            bool shouldExit = false;
            const bool requireSharedTextures = m_Bridge.HasState();
            uint32_t lastLoggedSharedTextureGeneration = 0;
            uint32_t lastSubmittedSharedTextureFrameGeneration = 0;
            uint32_t lastSubmittedOverlayFrameGeneration = 0;
            L4D2VROpenXrPoseDesc lastGameRenderPose{};
            uint32_t lastGameRenderPoseGeneration = 0;
            bool eyeSwapchainsHaveContent = false;
            uint32_t blittedSharedTextureFrameId = 0;
            ULONGLONG lastWaitingTextureLog = 0;
            ULONGLONG lastWaitingFrameLog = 0;
            uint32_t compositorFrames = 0;
            uint32_t fenceBusyFrames = 0;
            double waitFrameDtMsSum = 0.0;
            double lastWaitFrameMs = 0.0;
            double waitFrameWindow[64]{};
            double waitFrameWindowSum = 0.0;
            uint32_t waitFrameWindowCount = 0;
            uint32_t waitFrameWindowI = 0;
            double waitFrameLastMs = 0.0;
            m_Log.Print("Entering Vulkan frame loop targetFrames=%u waitReadySeconds=%u parentPid=%lu requireSharedTextures=%u",
                options.targetFrames, options.waitReadySeconds, static_cast<unsigned long>(options.parentPid), requireSharedTextures ? 1u : 0u);

            while (!shouldExit)
            {
                DWORD parentWait = 0;
                DWORD parentExitCode = 0;
                if (!ParentProcessStillAlive(m_ParentProcess, &parentWait, &parentExitCode))
                {
                    m_Log.Print(
                        "Parent process exited wait=0x%08lX exitCode=%lu submitted=%u compositor=%u",
                        static_cast<unsigned long>(parentWait),
                        static_cast<unsigned long>(parentExitCode),
                        submittedFrames,
                        compositorFrames);
                    break;
                }
                if (!PollEvents(shouldExit))
                    return 20;
                if (shouldExit)
                    break;
                if (!m_SessionRunning)
                {
                    // After a live session, SteamVR can STOPPING -> IDLE -> READY.
                    // The old timer was from FrameLoop start, so any STOPPING after
                    // waitReadySeconds (45s) immediately exited and dropped Home.
                    if (submittedFrames > 0 || compositorFrames > 0)
                    {
                        Sleep(10);
                        continue;
                    }
                    const ULONGLONG elapsedMs = GetTickCount64() - startTicks;
                    if (options.waitReadySeconds > 0 && elapsedMs > static_cast<ULONGLONG>(options.waitReadySeconds) * 1000ull)
                    {
                        m_Log.Print("Timed out waiting for XR_SESSION_STATE_READY");
                        return 21;
                    }
                    Sleep(10);
                    continue;
                }
                if (m_VisibilityMaskDirty)
                {
                    RefreshVisibilityMask();
                    m_VisibilityMaskDirty = false;
                }
                const bool sharedTexturesReady = !requireSharedTextures || m_Bridge.SharedTexturesReady();
                if (requireSharedTextures && !sharedTexturesReady)
                {
                    const ULONGLONG now = GetTickCount64();
                    if (now - lastWaitingTextureLog > 1000ull)
                    {
                        m_Log.Print("Waiting for shared game eye textures");
                        m_Bridge.Update(L4D2VROpenXrBridgeStatus::WaitingForSharedTextures, 0, submittedFrames, "waiting for shared game eye textures");
                        lastWaitingTextureLog = now;
                    }
                }
                if (sharedTexturesReady)
                {
                    const uint32_t generation = m_Bridge.SharedTextureGeneration();
                    // Gate on the eye layout, not the generation. The game rotates
                    // publish textures every frame, so a generation gate logs to
                    // disk inside the frame loop at the publish rate.
                    const auto logLeft = m_Bridge.SharedTexture(L4D2VR_OPENXR_EYE_LEFT);
                    const auto logRight = m_Bridge.SharedTexture(L4D2VR_OPENXR_EYE_RIGHT);
                    const uint32_t sharedTextureLayout =
                        (logLeft.width * 31u + logLeft.height) * 31u + logLeft.format;
                    if (requireSharedTextures && sharedTextureLayout != lastLoggedSharedTextureGeneration)
                    {
                        const auto& left = logLeft;
                        const auto& right = logRight;
                        m_Log.Print("Shared game eye textures ready gen=%u L(handle=0x%llX image=0x%llX %ux%u fmt=%u type=0x%X q=%u) R(handle=0x%llX image=0x%llX %ux%u fmt=%u type=0x%X q=%u)",
                            generation, static_cast<unsigned long long>(left.kmtHandle), static_cast<unsigned long long>(left.image),
                            left.width, left.height, left.format, left.handleType, left.queueFamilyIndex,
                            static_cast<unsigned long long>(right.kmtHandle), static_cast<unsigned long long>(right.image),
                            right.width, right.height, right.format, right.handleType, right.queueFamilyIndex);
                        lastLoggedSharedTextureGeneration = sharedTextureLayout;
                    }
                    if (requireSharedTextures && !ImportSharedGameTexturesIfNeeded())
                    {
                        if (submittedFrames == 0 && compositorFrames == 0)
                            return 28;
                        static ULONGLONG s_lastKeepLogMs = 0;
                        const ULONGLONG nowMs = GetTickCount64();
                        if (s_lastKeepLogMs == 0 || nowMs - s_lastKeepLogMs >= 1000ull)
                        {
                            s_lastKeepLogMs = nowMs;
                            m_Log.Print("Shared eye import miss after live session; keeping last swapchain");
                        }
                    }
                }

                uint32_t sharedTextureFrameId = 0;
                uint32_t sharedTextureFrameGeneration = 0;
                bool sharedTextureFrameReady =
                    !requireSharedTextures ||
                    m_Bridge.ReadSharedTextureFrame(sharedTextureFrameId, &sharedTextureFrameGeneration);
                uint32_t overlayFrameId = 0;
                uint32_t overlayFrameGeneration = 0;
                const bool overlayFrameReady =
                    m_Bridge.ReadOverlayFrame(overlayFrameId, &overlayFrameGeneration);
                if (requireSharedTextures && sharedTexturesReady && !sharedTextureFrameReady)
                {
                    const ULONGLONG now = GetTickCount64();
                    if (now - lastWaitingFrameLog > 1000ull)
                    {
                        m_Log.Print("Waiting for resolved shared eye frame");
                        lastWaitingFrameLog = now;
                    }
                }

                XrFrameWaitInfo waitInfo{ XR_TYPE_FRAME_WAIT_INFO };
                XrFrameState frameState{ XR_TYPE_FRAME_STATE };
                g_PickupPhase.SetWord(m_Log, m_Bridge.ReadHelperReadWaitWord());
                {
                    const uint32_t word = m_Bridge.ReadHelperReadWaitWord();
                    LogSmoother(m_Log, g_Smoother.SetMode((word & 0x80000000u) ? static_cast<int>((word >> 28) & 3u) : 0));
                }
                // Skipped refreshes would look like the late state to it.
                if (g_Smoother.Divisor() == 1)
                    g_PickupPhase.BeforeWaitFrame(m_Log);
                const double waitFrameStartMs = QpcNowMs();
                XrResult result = m_Xr.xrWaitFrame(m_Session, &waitInfo, &frameState);
                if (!Succeeded(m_Log, "xrWaitFrame", result))
                    return 22;
                g_PickupPhase.WaitFrameDone(QpcNowMs() - waitFrameStartMs, static_cast<int64_t>(frameState.predictedDisplayTime),
                    static_cast<int64_t>(frameState.predictedDisplayPeriod));
                g_Smoother.TickStart(QpcNowMs(), static_cast<double>(frameState.predictedDisplayPeriod) / 1.0e6);
                // Set below; one value for this whole frame.
                bool smoothingFrame = false;
                {
                    const double waitFrameMs = QpcNowMs();
                    if (lastWaitFrameMs > 0.0)
                    {
                        const double dt = waitFrameMs - lastWaitFrameMs;
                        waitFrameDtMsSum += dt;
                        waitFrameLastMs = dt;
                        waitFrameWindowSum -= waitFrameWindow[waitFrameWindowI];
                        waitFrameWindow[waitFrameWindowI] = dt;
                        waitFrameWindowSum += dt;
                        waitFrameWindowI = (waitFrameWindowI + 1u) % 64u;
                        if (waitFrameWindowCount < 64u)
                            ++waitFrameWindowCount;
                    }
                    lastWaitFrameMs = waitFrameMs;
                }
                XrFrameBeginInfo beginInfo{ XR_TYPE_FRAME_BEGIN_INFO };
                result = m_Xr.xrBeginFrame(m_Session, &beginInfo);
                if (!Succeeded(m_Log, "xrBeginFrame", result))
                    return 23;

                m_InputBridge.UpdateFrame(frameState.predictedDisplayTime, m_Bridge, m_Log);
                RefreshFlipSubmitY();
                blittedSharedTextureFrameId = 0;
                bool blittedGpuWork = false;
                bool blitSetReady = false;
                PollBlitFences(0);
                if (OutstandingBlitFences() == kHelperBlitSets)
                    ++fenceBusyFrames;

                bool layerReady = false;
                bool poseMono2d = false;
                bool addedMono2dQuad = false;
                // Default is this WaitFrame. Overwritten with the pose time
                // the eyes were drawn for once that pose is latched.
                XrTime submitDisplayTime = frameState.predictedDisplayTime;
                uint32_t overlayLayerCount = 0;
                std::array<XrCompositionLayerProjectionView, 2> projectionViews{};
                std::array<XrCompositionLayerQuad, kMaxOpenXrOverlayLayers> overlayLayers{};
                for (XrCompositionLayerQuad& overlayLayer : overlayLayers)
                    overlayLayer.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
                std::vector<XrView> locatedViews(m_ViewConfigs.size(), XrView{ XR_TYPE_VIEW });
                if (frameState.shouldRender)
                {
                    XrViewState viewState{ XR_TYPE_VIEW_STATE };
                    uint32_t locatedCount = 0;
                    XrViewLocateInfo locateInfo{ XR_TYPE_VIEW_LOCATE_INFO };
                    locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    locateInfo.displayTime = frameState.predictedDisplayTime;
                    locateInfo.space = m_AppSpace;
                    result = m_Xr.xrLocateViews(m_Session, &locateInfo, &viewState,
                        static_cast<uint32_t>(locatedViews.size()), &locatedCount, locatedViews.data());
                    if (!Succeeded(m_Log, "xrLocateViews", result))
                        return 24;
                    if (locatedCount >= 2)
                    {
                        m_LocatedFov[L4D2VR_OPENXR_EYE_LEFT] = locatedViews[L4D2VR_OPENXR_EYE_LEFT].fov;
                        m_LocatedFov[L4D2VR_OPENXR_EYE_RIGHT] = locatedViews[L4D2VR_OPENXR_EYE_RIGHT].fov;
                        m_HaveLocatedFov = true;
                    }
                    const L4D2VROpenXrPoseDesc hmdPose = BuildHmdPoseFromLocatedViews(
                        locatedViews,
                        locatedCount,
                        viewState.viewStateFlags,
                        frameState.predictedDisplayTime);
                    m_Bridge.PublishSmoothing(g_Smoother.StatusWord());
                    m_Bridge.PublishHmdPose(hmdPose);
                    g_Smoother.NotePose(static_cast<int64_t>(hmdPose.displayTime), QpcNowMs());
                    WatchHeadTracking(static_cast<uint32_t>(viewState.viewStateFlags), hmdPose);
                    // Room front: the STAGE origin moves only on a room
                    // re-setup / recenter, so ~4 Hz is plenty.
                    if (m_StageSpace != XR_NULL_HANDLE && (m_StageLocateFrame++ % 30u) == 0u)
                    {
                        XrSpaceLocation stageLoc{ XR_TYPE_SPACE_LOCATION };
                        L4D2VROpenXrPoseDesc stage{};
                        if (XR_SUCCEEDED(m_Xr.xrLocateSpace(m_StageSpace, m_AppSpace,
                                frameState.predictedDisplayTime, &stageLoc))
                            && (stageLoc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
                        {
                            stage.valid = 1;
                            stage.viewStateFlags = static_cast<uint32_t>(stageLoc.locationFlags);
                            stage.displayTime = frameState.predictedDisplayTime;
                            stage.position[0] = stageLoc.pose.position.x;
                            stage.position[1] = stageLoc.pose.position.y;
                            stage.position[2] = stageLoc.pose.position.z;
                            stage.orientation[0] = stageLoc.pose.orientation.x;
                            stage.orientation[1] = stageLoc.pose.orientation.y;
                            stage.orientation[2] = stageLoc.pose.orientation.z;
                            stage.orientation[3] = stageLoc.pose.orientation.w;
                        }
                        m_Bridge.PublishStagePose(stage);
                        if (static_cast<int>(stage.valid) != m_StageLoggedValid)
                        {
                            m_StageLoggedValid = static_cast<int>(stage.valid);
                            m_Log.Print("STAGE space in LOCAL: %s pos=(%.2f, %.2f, %.2f) rot=(%.3f, %.3f, %.3f, %.3f)",
                                stage.valid ? "valid" : "not located",
                                stage.position[0], stage.position[1], stage.position[2],
                                stage.orientation[0], stage.orientation[1], stage.orientation[2], stage.orientation[3]);
                        }
                    }
                    // HMD 2026-09-20: polling here for a pair tagged with
                    // this predictedDisplayTime timed out almost every
                    // frame (matchHit=2/N, matchWaitAvg=9.01ms) and made
                    // xrEndFrame late — same class as the old 8 ms Sleep
                    // after xrWaitFrame. Blit the latest published pair
                    // immediately. Slot consume is the GPU fence below,
                    // not a CPU wait.
                    if (requireSharedTextures)
                    {
                        sharedTextureFrameReady = m_Bridge.ReadSharedTextureFrame(
                            sharedTextureFrameId, &sharedTextureFrameGeneration);
                        // Read wait: no new pair since the previous read ->
                        // wait (capped) for one landing just after this read.
                        static ReadWait s_readWait;
                        static uint32_t s_prevReadGeneration = 0;
                        const double readMs = QpcNowMs();
                        bool waitShortened = false;
                        // Headset smoothing at a slower rate: this frame goes out past the
                        // refresh it skips, with a new pair, and never later than the cap.
                        smoothingFrame = g_Smoother.Divisor() > 1;
                        while (smoothingFrame)
                        {
                            sharedTextureFrameReady = m_Bridge.ReadSharedTextureFrame(
                                sharedTextureFrameId, &sharedTextureFrameGeneration);
                            const double now = QpcNowMs();
                            const bool fresh = sharedTextureFrameReady && sharedTextureFrameGeneration != s_prevReadGeneration;
                            static uint32_t s_notedGeneration = 0;
                            if (fresh && s_notedGeneration != sharedTextureFrameGeneration)
                            {
                                s_notedGeneration = sharedTextureFrameGeneration;
                                L4D2VROpenXrPoseDesc drawnFor{};
                                if (m_Bridge.ReadGameRenderPose(drawnFor, nullptr))
                                    g_Smoother.NotePair(static_cast<int64_t>(drawnFor.displayTime), now);
                            }
                            if ((fresh && now >= g_Smoother.HoldUntil()) || now >= g_Smoother.CapUntil())
                                break;
                            ShortWait();
                        }
                        const double capMs = smoothingFrame ? 0.0 : g_PickupPhase.LimitWait(s_readWait.Begin(readMs, m_Bridge.ReadHelperReadWaitWord(),
                            sharedTextureFrameReady && sharedTextureFrameGeneration != s_prevReadGeneration), readMs, waitShortened);
                        if (capMs > 0.0 && s_prevReadGeneration != 0)
                        {
                            bool caught = false;
                            double nowMs = readMs;
                            while (nowMs - readMs < capMs)
                            {
                                SwitchToThread();
                                uint32_t id = 0, gen = 0;
                                if (m_Bridge.ReadSharedTextureFrame(id, &gen) && gen != s_prevReadGeneration)
                                {
                                    sharedTextureFrameReady = true;
                                    sharedTextureFrameId = id;
                                    sharedTextureFrameGeneration = gen;
                                    caught = true;
                                    nowMs = QpcNowMs();
                                    break;
                                }
                                nowMs = QpcNowMs();
                            }
                            s_readWait.End(m_Log, nowMs, nowMs - readMs, caught, waitShortened);
                        }
                        s_readWait.Summary(m_Log, QpcNowMs());
                        if (g_Smoother.CurrentMode() != FrameSmoother::kOff)
                        {
                            // Only real 3D pairs count; menus are one flat picture.
                            L4D2VROpenXrPoseDesc drawnFor{};
                            const bool newPair = sharedTextureFrameReady && sharedTextureFrameGeneration != s_prevReadGeneration
                                && m_Bridge.ReadGameRenderPose(drawnFor, nullptr)
                                && (drawnFor.reserved1 & L4D2VR_OPENXR_POSE_FLAG_MONO) == 0;
                            LogSmoother(m_Log, g_Smoother.TickEnd(QpcNowMs(), newPair));
                        }
                        if (sharedTextureFrameReady)
                            s_prevReadGeneration = sharedTextureFrameGeneration;
                    }
                    static bool s_loggedRuntimeViewConfig = false;
                    if (locatedCount >= 2 && RuntimeViewConfigIsReady(m_SessionState))
                    {
                        const L4D2VROpenXrRuntimeViewConfigDesc runtimeViewConfig =
                            BuildRuntimeViewConfig(m_ViewConfigs, locatedViews, locatedCount);
                        if (!s_loggedRuntimeViewConfig && runtimeViewConfig.valid)
                        {
                            s_loggedRuntimeViewConfig = true;
                            LogRuntimeViewConfig(m_Log, "Vulkan", runtimeViewConfig);
                        }
                        m_Bridge.PublishRuntimeViewConfig(runtimeViewConfig);
                    }
                    L4D2VROpenXrPoseDesc gameRenderPose{};
                    uint32_t gameRenderPoseGeneration = 0;
                    const bool readGameRenderPose =
                        m_Bridge.ReadGameRenderPose(gameRenderPose, &gameRenderPoseGeneration);
                    if ((viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0 && locatedCount >= 2)
                    {
                        const bool haveNewResolvedSharedFrame =
                            !requireSharedTextures ||
                            (sharedTextureFrameReady &&
                                sharedTextureFrameGeneration != lastSubmittedSharedTextureFrameGeneration);

                        if (sharedTexturesReady && haveNewResolvedSharedFrame)
                        {
                            if (!blitSetReady)
                                blitSetReady = SelectBlitSet();
                            if (!blitSetReady)
                                ++m_BlitSkips;
                            else
                            {
                            // Re-read the eye descriptors here, not only before
                            // xrWaitFrame. That earlier snapshot is up to a whole
                            // display frame old, and the game now rotates publish
                            // textures, so a stale descriptor pins both blits to an
                            // already-superseded slot and the image drags behind the
                            // head (2026-08-31). Both eyes still resolve to the same
                            // published slot, so they stay the same game frame.
                            const bool importedPair = !requireSharedTextures
                                || ImportSharedGameTexturesIfNeeded();
                            if (requireSharedTextures && !importedPair)
                            {
                                if (submittedFrames == 0 && compositorFrames == 0)
                                    return 28;
                                // Keep the last left/right swapchain pair. Do not
                                // blit a new left onto an old right.
                            }
                            else
                            {
                            m_Bridge.NoteConsumingFrame(sharedTextureFrameId);
                            for (uint32_t eye = 0; eye < 2; ++eye)
                            {
                                if (!RenderEye(eye, submittedFrames, sharedTextureFrameId, false))
                                    return 25;
                            }
                            blittedSharedTextureFrameId = sharedTextureFrameId;
                            CaptureFrameDone(sharedTextureFrameId);
                            blittedGpuWork = true;

                            eyeSwapchainsHaveContent = true;
                            if (requireSharedTextures)
                                lastSubmittedSharedTextureFrameGeneration = sharedTextureFrameGeneration;
                            // Latch pose with the image we just copied. Do not
                            // pick up a newer game pose on compositor re-submits.
                            if (readGameRenderPose && gameRenderPose.valid)
                            {
                                lastGameRenderPose = gameRenderPose;
                                lastGameRenderPoseGeneration = gameRenderPoseGeneration;
                            }
                            }
                            }
                        }

                        const bool haveGameRenderPose = lastGameRenderPose.valid != 0;
                        const L4D2VROpenXrPoseDesc& projectionRenderPose =
                            haveGameRenderPose ? lastGameRenderPose : gameRenderPose;
                        const uint32_t projectionRenderPoseGeneration =
                            haveGameRenderPose ? lastGameRenderPoseGeneration : 0;
                        // Always pair the submitted layer with the pose the game
                        // drew. Switching to xrLocateViews when displayTime was
                        // "close enough" used per-eye IMU poses on a same-orientation
                        // stereo image and twitched even with a still head.
                        const bool useGameRenderPoseForProjection =
                            options.useGameRenderPoseForProjection && haveGameRenderPose;
                        const char* projectionPoseSource = useGameRenderPoseForProjection
                            ? ((readGameRenderPose && haveNewResolvedSharedFrame)
                                ? "game render"
                                : "cached game render")
                            : "runtime located";
                        // xrEndFrame keeps this frame's predicted display
                        // time: SteamVR rejects any other value with
                        // XR_ERROR_TIME_INVALID (helper exits, no picture).
                        // Timewarp already uses the render pose stored in
                        // each projection view.

                        if (sharedTexturesReady && eyeSwapchainsHaveContent)
                        {
                            for (uint32_t eye = 0; eye < 2; ++eye)
                            {
                                projectionViews[eye] = XrCompositionLayerProjectionView{ XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW };
                                const uint32_t imageEye = SelectProjectionImageEye(options, eye);
                                const uint32_t projectionViewEye = SelectProjectionViewEye(options, eye);
                                float renderYaw = 0.0f;
                                float renderIpd = 0.0f;
                                projectionViews[eye].pose = useGameRenderPoseForProjection
                                    ? BuildProjectionPoseFromGameRenderPose(
                                        projectionRenderPose,
                                        locatedViews,
                                        locatedCount,
                                        projectionViewEye,
                                        &renderYaw,
                                        &renderIpd)
                                    : BuildProjectionPose(
                                        locatedViews,
                                        locatedCount,
                                        projectionViewEye,
                                        &renderYaw,
                                        &renderIpd);
                                projectionViews[eye].fov = BuildGameProjectionFov(
                                    m_GameEyes[imageEye],
                                    locatedViews[projectionViewEye].fov,
                                    projectionViewEye,
                                    options.useSymmetricProjectionFov);
                                if (options.mirrorProjectionHorizontal)
                                    projectionViews[eye].fov = MirrorProjectionFovHorizontal(projectionViews[eye].fov);
                                projectionViews[eye].subImage.swapchain = m_Eyes[imageEye].handle;
                                projectionViews[eye].subImage.imageRect.offset = { 0, 0 };
                                projectionViews[eye].subImage.imageRect.extent = {
                                    static_cast<int32_t>(m_Eyes[imageEye].width),
                                    static_cast<int32_t>(m_Eyes[imageEye].height)
                                };
                                static bool s_loggedProjectionPose = false;
                                if (!s_loggedProjectionPose && eye == 0)
                                {
                                    s_loggedProjectionPose = true;
                                    const XrPosef& pose = projectionViews[eye].pose;
                                    m_Log.Print(
                                        "Using %s OpenXR projection pose for submit gameRenderGen=%u yawDeg=%.2f ipd=%.4f eye0Pos=(%.4f %.4f %.4f) eye0Quat=(%.4f %.4f %.4f %.4f)",
                                        projectionPoseSource,
                                        projectionRenderPoseGeneration,
                                        renderYaw * (180.0f / 3.141592654f),
                                        renderIpd,
                                        pose.position.x,
                                        pose.position.y,
                                        pose.position.z,
                                        pose.orientation.x,
                                        pose.orientation.y,
                                        pose.orientation.z,
                                        pose.orientation.w);
                                }
                                static bool s_loggedImageRect = false;
                                if (!s_loggedImageRect && eye == 0)
                                {
                                    s_loggedImageRect = true;
                                    const XrRect2Di& rect = projectionViews[eye].subImage.imageRect;
                                    m_Log.Print(
                                        "Using OpenXR submit source bounds viewEye=%s(%u) projectionViewEye=%s(%u) imageEye=%s(%u) swapProjectionEyes=%u swapProjectionViewOrder=%u mirrorProjectionHorizontal=%u useSymmetricProjectionFov=%u useGameRenderPoseForProjection=%u forceMonoProjectionEye=%s(%d) forceMonoProjectionView=%s(%d) bounds=(%.4f %.4f %.4f %.4f) imageRect=(%d,%d %dx%d) swapchain=%ux%u",
                                        EyeName(eye),
                                        eye,
                                        EyeName(projectionViewEye),
                                        projectionViewEye,
                                        EyeName(imageEye),
                                        imageEye,
                                        options.swapProjectionEyes ? 1u : 0u,
                                        options.swapProjectionViewOrder ? 1u : 0u,
                                        options.mirrorProjectionHorizontal ? 1u : 0u,
                                        options.useSymmetricProjectionFov ? 1u : 0u,
                                        options.useGameRenderPoseForProjection ? 1u : 0u,
                                        ForceMonoProjectionEyeName(options.forceMonoProjectionEye),
                                        options.forceMonoProjectionEye,
                                        ForceMonoProjectionEyeName(options.forceMonoProjectionView),
                                        options.forceMonoProjectionView,
                                        m_GameEyes[imageEye].uMin,
                                        m_GameEyes[imageEye].vMin,
                                        m_GameEyes[imageEye].uMax,
                                        m_GameEyes[imageEye].vMax,
                                        rect.offset.x,
                                        rect.offset.y,
                                        rect.extent.width,
                                        rect.extent.height,
                                        m_Eyes[imageEye].width,
                                        m_Eyes[imageEye].height);
                                }
                                {
                                    static uint32_t s_projectionViewSyntheticLogBudget = 48;
                                    static uint32_t s_projectionViewRealLogBudget = 96;
                                    static ULONGLONG s_lastProjectionViewPeriodicLogMs = 0;
                                    static uint32_t s_projectionViewPeriodicEyesLeft = 0;
                                    const bool realSharedFrame =
                                        sharedTextureFrameId != 0 &&
                                        !IsSyntheticOpenXrSharedFrame(sharedTextureFrameId);
                                    uint32_t& projectionViewLogBudget =
                                        realSharedFrame ? s_projectionViewRealLogBudget : s_projectionViewSyntheticLogBudget;
                                    if (realSharedFrame)
                                    {
                                        const ULONGLONG nowMs = GetTickCount64();
                                        if (eye == 0 &&
                                            (s_lastProjectionViewPeriodicLogMs == 0 ||
                                                nowMs - s_lastProjectionViewPeriodicLogMs >= 30000ull))
                                        {
                                            s_lastProjectionViewPeriodicLogMs = nowMs;
                                            s_projectionViewPeriodicEyesLeft = 2;
                                        }
                                    }
                                    const bool periodicProjectionViewLog =
                                        realSharedFrame && s_projectionViewPeriodicEyesLeft > 0;
                                    if (projectionViewLogBudget > 0 || periodicProjectionViewLog)
                                    {
                                        const bool budgetProjectionViewLog = projectionViewLogBudget > 0;
                                        if (budgetProjectionViewLog)
                                            --projectionViewLogBudget;
                                        if (periodicProjectionViewLog)
                                            --s_projectionViewPeriodicEyesLeft;
                                        const XrPosef& pose = projectionViews[eye].pose;
                                        const XrFovf& fov = projectionViews[eye].fov;
                                        const XrRect2Di& rect = projectionViews[eye].subImage.imageRect;
                                        const VulkanGameEyeTexture& source = m_GameEyes[imageEye];
                                        XrPosef gamePoseCandidate{
                                            XrQuaternionf{ 0.0f, 0.0f, 0.0f, 1.0f },
                                            XrVector3f{ 0.0f, 0.0f, 0.0f }
                                        };
                                        float gamePoseYaw = 0.0f;
                                        float gamePoseIpd = 0.0f;
                                        if (haveGameRenderPose)
                                        {
                                            gamePoseCandidate = BuildProjectionPoseFromGameRenderPose(
                                                projectionRenderPose,
                                                locatedViews,
                                                locatedCount,
                                                projectionViewEye,
                                                &gamePoseYaw,
                                                &gamePoseIpd);
                                        }
                                        const float gamePoseDeltaX = haveGameRenderPose ? (gamePoseCandidate.position.x - pose.position.x) : 0.0f;
                                        const float gamePoseDeltaY = haveGameRenderPose ? (gamePoseCandidate.position.y - pose.position.y) : 0.0f;
                                        const float gamePoseDeltaZ = haveGameRenderPose ? (gamePoseCandidate.position.z - pose.position.z) : 0.0f;
                                        m_Log.Print(
                                            "[OpenXR][ProjectionView] log=%s viewEye=%s(%u) projectionViewEye=%s(%u) imageEye=%s(%u) swapProjectionEyes=%u swapProjectionViewOrder=%u mirrorProjectionHorizontal=%u useSymmetricProjectionFov=%u useGameRenderPoseForProjection=%u forceMonoProjectionEye=%s(%d) forceMonoProjectionView=%s(%d) submittedFrames=%u sharedFrame=%u sharedFrameGen=%u sourceGen=%u sourceHandle=0x%llX sourceImage=0x%llX swapchain=0x%llX imageRect=(%d,%d %dx%d) swapchainSize=%ux%u fov=(L=%.4f R=%.4f U=%.4f D=%.4f) posePos=(%.4f %.4f %.4f) poseQuat=(%.4f %.4f %.4f %.4f) poseSource=%s renderPoseGen=%u gamePoseValid=%u gamePosePos=(%.4f %.4f %.4f) gamePoseDelta=(%.4f %.4f %.4f) gamePoseYawDeg=%.2f gamePoseIpd=%.4f",
                                            periodicProjectionViewLog && !budgetProjectionViewLog ? "periodic" : "budget",
                                            EyeName(eye),
                                            eye,
                                            EyeName(projectionViewEye),
                                            projectionViewEye,
                                            EyeName(imageEye),
                                            imageEye,
                                            options.swapProjectionEyes ? 1u : 0u,
                                            options.swapProjectionViewOrder ? 1u : 0u,
                                            options.mirrorProjectionHorizontal ? 1u : 0u,
                                            options.useSymmetricProjectionFov ? 1u : 0u,
                                            options.useGameRenderPoseForProjection ? 1u : 0u,
                                            ForceMonoProjectionEyeName(options.forceMonoProjectionEye),
                                            options.forceMonoProjectionEye,
                                            ForceMonoProjectionEyeName(options.forceMonoProjectionView),
                                            options.forceMonoProjectionView,
                                            submittedFrames,
                                            sharedTextureFrameId,
                                            sharedTextureFrameGeneration,
                                            source.generation,
                                            static_cast<unsigned long long>(source.kmtHandle),
                                            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(source.image)),
                                            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(projectionViews[eye].subImage.swapchain)),
                                            rect.offset.x,
                                            rect.offset.y,
                                            rect.extent.width,
                                            rect.extent.height,
                                            m_Eyes[imageEye].width,
                                            m_Eyes[imageEye].height,
                                            fov.angleLeft,
                                            fov.angleRight,
                                            fov.angleUp,
                                            fov.angleDown,
                                            pose.position.x,
                                            pose.position.y,
                                            pose.position.z,
                                            pose.orientation.x,
                                            pose.orientation.y,
                                            pose.orientation.z,
                                            pose.orientation.w,
                                            projectionPoseSource,
                                            projectionRenderPoseGeneration,
                                            haveGameRenderPose ? 1u : 0u,
                                            gamePoseCandidate.position.x,
                                            gamePoseCandidate.position.y,
                                            gamePoseCandidate.position.z,
                                            gamePoseDeltaX,
                                            gamePoseDeltaY,
                                            gamePoseDeltaZ,
                                            gamePoseYaw * (180.0f / 3.141592654f),
                                            gamePoseIpd);
                                    }
                                }
                            }
                            // 2D GameUI is the same letterboxed HWND in both eyes.
                            // Matching pose+FOV on a stereo projection layer still
                            // diploped on Oculus 1.207 (Horizon Link, 2026-09-03).
                            // Submit that frame as one both-eyes quad instead.
                            poseMono2d = haveGameRenderPose &&
                                (projectionRenderPose.reserved1 & L4D2VR_OPENXR_POSE_FLAG_MONO) != 0;
                            if (options.swapProjectionViewOrder)
                            {
                                std::swap(projectionViews[0], projectionViews[1]);
                                static bool s_loggedProjectionViewOrderSwap = false;
                                if (!s_loggedProjectionViewOrderSwap)
                                {
                                    s_loggedProjectionViewOrderSwap = true;
                                    m_Log.Print(
                                        "OpenXR projection view-order swap active: projectionViews[0] and projectionViews[1] are swapped immediately before xrEndFrame");
                                }
                            }
                            layerReady = true;
                        }

                        bool blittedAnyOverlayFrame = false;
                        if (options.disableQuadOverlays)
                        {
                            static ULONGLONG s_lastOverlayDisabledLogMs = 0;
                            const ULONGLONG nowMs = GetTickCount64();
                            if (s_lastOverlayDisabledLogMs == 0 || nowMs - s_lastOverlayDisabledLogMs >= 30000ull)
                            {
                                s_lastOverlayDisabledLogMs = nowMs;
                                m_Log.Print(
                                    "[OpenXR][Overlay] disableQuadOverlays=1 skipping quad overlays overlayFrameReady=%u overlayFrame=%u overlayFrameGen=%u lastSubmittedOverlayGen=%u",
                                    overlayFrameReady ? 1u : 0u,
                                    overlayFrameId,
                                    overlayFrameGeneration,
                                    lastSubmittedOverlayFrameGeneration);
                            }
                        }
                        else
                        {
                            static uint32_t s_overlayLayerLogBudget = 96;
                            static ULONGLONG s_lastOverlayLayerPeriodicLogMs = 0;
                            uint32_t overlayLayerPeriodicLogBudget = 0;
                            const ULONGLONG overlayLogNowMs = GetTickCount64();
                            if (s_lastOverlayLayerPeriodicLogMs == 0 || overlayLogNowMs - s_lastOverlayLayerPeriodicLogMs >= 30000ull)
                            {
                                s_lastOverlayLayerPeriodicLogMs = overlayLogNowMs;
                                overlayLayerPeriodicLogBudget = static_cast<uint32_t>(overlayLayers.size());
                            }

                            for (uint32_t overlayIndex = 0; overlayIndex < L4D2VR_OPENXR_OVERLAY_COUNT; ++overlayIndex)
                            {
                                L4D2VROpenXrOverlayDesc overlay{};
                                uint32_t overlayGeneration = 0;
                                if (!m_Bridge.ReadOverlay(overlayIndex, overlay, overlayGeneration))
                                    continue;
                                if (!overlay.valid || !overlay.visible || !overlay.texture.valid)
                                {
                                    ResetOverlaySpatialLock(overlayIndex, "hidden");
                                    m_OverlayBlittedSinceShown[overlayIndex] = false;
                                    continue;
                                }

                                VulkanEyeSwapchain& overlaySwapchain = m_OverlaySwapchains[overlayIndex];
                                const bool overlayNeedsBlit =
                                    overlayFrameReady &&
                                    (overlayFrameGeneration != lastSubmittedOverlayFrameGeneration ||
                                        m_OverlayTextures[overlayIndex].generation != overlayGeneration ||
                                        overlaySwapchain.handle == XR_NULL_HANDLE);

                                bool overlayReadyForSubmit = overlaySwapchain.handle != XR_NULL_HANDLE;
                                if (overlayNeedsBlit)
                                {
                                    if (!blitSetReady)
                                        blitSetReady = SelectBlitSet();
                                    if (blitSetReady)
                                    {
                                        overlayReadyForSubmit = RenderOverlaySwapchain(overlayIndex, overlay, overlayGeneration);
                                        if (overlayReadyForSubmit)
                                        {
                                            blittedAnyOverlayFrame = true;
                                            blittedGpuWork = true;
                                            m_OverlayBlittedSinceShown[overlayIndex] = true;
                                        }
                                    }
                                }
                                if (!m_OverlayBlittedSinceShown[overlayIndex])
                                    overlayReadyForSubmit = false;

                                if (overlayReadyForSubmit && overlaySwapchain.handle != XR_NULL_HANDLE)
                                {
                                    const float widthMeters = (std::isfinite(overlay.widthMeters) && overlay.widthMeters > 0.05f)
                                        ? overlay.widthMeters
                                        : 1.5f;
                                    const float heightMeters = (std::isfinite(overlay.heightMeters) && overlay.heightMeters > 0.05f)
                                        ? overlay.heightMeters
                                        : widthMeters * (static_cast<float>((std::max)(1u, overlay.texture.height)) /
                                            static_cast<float>((std::max)(1u, overlay.texture.width)));

                                    const float curvature = std::clamp(overlay.curvature, 0.0f, 1.0f);
                                    const bool curvedHud =
                                        overlayIndex == L4D2VR_OPENXR_OVERLAY_HUD &&
                                        curvature > 0.001f &&
                                        overlaySwapchain.width >= kMaxOpenXrHudCurveSegments;
                                    const uint32_t segmentCount = curvedHud
                                        ? std::clamp(static_cast<uint32_t>(std::ceil(4.0f + curvature * 8.0f)), 4u, kMaxOpenXrHudCurveSegments)
                                        : 1u;
                                    const float totalArc = curvedHud
                                        ? std::clamp(curvature * (0.75f * kPi), 0.01f, 0.85f * kPi)
                                        : 0.0f;
                                    const float radiusMeters = curvedHud ? (widthMeters / totalArc) : 0.0f;
                                    XrPosef hudGameRenderCenterPose{};
                                    const XrPosef* overlayGameRenderCenterPose = nullptr;
                                    constexpr bool kUseGameRenderPoseForHudOverlay = false;
                                    if (overlayIndex == L4D2VR_OPENXR_OVERLAY_HUD &&
                                        kUseGameRenderPoseForHudOverlay &&
                                        haveGameRenderPose)
                                    {
                                        hudGameRenderCenterPose.orientation = NormalizeOpenXrQuaternion(projectionRenderPose.orientation);
                                        hudGameRenderCenterPose.position = XrVector3f{
                                            projectionRenderPose.position[0],
                                            projectionRenderPose.position[1],
                                            projectionRenderPose.position[2]
                                        };
                                        overlayGameRenderCenterPose = &hudGameRenderCenterPose;
                                    }

                                    const auto appendOverlayLayer = [&](uint32_t segmentIndex)
                                    {
                                        if (overlayLayerCount >= overlayLayers.size())
                                            return false;

                                        const float segmentU0 = static_cast<float>(segmentIndex) / static_cast<float>(segmentCount);
                                        const float segmentU1 = static_cast<float>(segmentIndex + 1u) / static_cast<float>(segmentCount);
                                        const uint32_t srcX0 = curvedHud
                                            ? static_cast<uint32_t>(std::floor(segmentU0 * static_cast<float>(overlaySwapchain.width)))
                                            : 0u;
                                        const uint32_t srcX1 = curvedHud
                                            ? static_cast<uint32_t>(std::floor(segmentU1 * static_cast<float>(overlaySwapchain.width)))
                                            : overlaySwapchain.width;
                                        const uint32_t clampedSrcX0 = std::min(srcX0, overlaySwapchain.width - 1u);
                                        const uint32_t clampedSrcX1 = std::clamp(srcX1, clampedSrcX0 + 1u, overlaySwapchain.width);

                                        const uint32_t composedOverlayLayerIndex = overlayLayerCount;
                                        XrCompositionLayerQuad& overlayLayer = overlayLayers[overlayLayerCount++];
                                        overlayLayer.layerFlags =
                                            (overlayIndex == L4D2VR_OPENXR_OVERLAY_HUD)
                                                ? (XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT
                                                    | ((overlay.reserved1 & L4D2VR_OPENXR_OVERLAY_FLAG_PREMULTIPLIED) != 0
                                                        ? 0 : XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT))
                                                : 0;
                                        overlayLayer.space = m_AppSpace;
                                        overlayLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                                        overlayLayer.subImage.swapchain = overlaySwapchain.handle;
                                        overlayLayer.subImage.imageRect.offset = {
                                            static_cast<int32_t>(clampedSrcX0),
                                            0
                                        };
                                        overlayLayer.subImage.imageRect.extent = {
                                            static_cast<int32_t>(clampedSrcX1 - clampedSrcX0),
                                            static_cast<int32_t>(overlaySwapchain.height)
                                        };

                                        if (curvedHud)
                                        {
                                            const float theta0 = -totalArc * 0.5f + totalArc * segmentU0;
                                            const float theta1 = -totalArc * 0.5f + totalArc * segmentU1;
                                            const float thetaCenter = (theta0 + theta1) * 0.5f;
                                            overlayLayer.pose = BuildCurvedOverlaySlicePose(
                                                overlay,
                                                locatedViews,
                                                locatedCount,
                                                thetaCenter,
                                                radiusMeters,
                                                overlayGameRenderCenterPose);
                                            overlayLayer.size = XrExtent2Df{
                                                2.0f * radiusMeters * std::sin((theta1 - theta0) * 0.5f),
                                                heightMeters
                                            };
                                        }
                                        else
                                        {
                                            if ((overlay.reserved1 & L4D2VR_OPENXR_OVERLAY_FLAG_HEAD_LOCKED) != 0
                                                && m_OverlayViewSpace != XR_NULL_HANDLE)
                                            {
                                                const float distance = (std::isfinite(overlay.distanceMeters) && overlay.distanceMeters > 0.1f && overlay.distanceMeters < 10.0f)
                                                    ? overlay.distanceMeters
                                                    : 3.0f;
                                                overlayLayer.space = m_OverlayViewSpace;
                                                overlayLayer.pose.orientation = XrQuaternionf{ 0.0f, 0.0f, 0.0f, 1.0f };
                                                overlayLayer.pose.position = XrVector3f{
                                                    overlay.offsetMeters[0],
                                                    overlay.offsetMeters[1],
                                                    overlay.offsetMeters[2] - distance };
                                            }
                                            else
                                                overlayLayer.pose = BuildOverlaySubmitPose(overlayIndex, overlay, locatedViews, locatedCount, overlayGameRenderCenterPose);
                                            overlayLayer.size = XrExtent2Df{ widthMeters, heightMeters };
                                        }

                                        const bool budgetOverlayLog = s_overlayLayerLogBudget > 0;
                                        const bool periodicOverlayLog = overlayLayerPeriodicLogBudget > 0;
                                        if (budgetOverlayLog || periodicOverlayLog)
                                        {
                                            if (budgetOverlayLog)
                                                --s_overlayLayerLogBudget;
                                            if (periodicOverlayLog)
                                                --overlayLayerPeriodicLogBudget;
                                            const XrRect2Di& rect = overlayLayer.subImage.imageRect;
                                            const XrPosef& pose = overlayLayer.pose;
                                            m_Log.Print(
                                                "[OpenXR][OverlayLayer] log=%s submittedFrames=%u overlayFrame=%u overlayFrameGen=%u overlayGen=%u layerIndex=%u overlayIndex=%u overlay=%s segment=%u/%u curved=%u needsBlit=%u blittedThisFrame=%u swapchain=0x%llX imageRect=(%d,%d %dx%d) swapchainSize=%ux%u textureHandle=0x%llX textureImage=0x%llX textureSize=%ux%u textureFmt=%u layerFlags=0x%llX eyeVisibility=%u size=(%.4f %.4f) sourceMeters=(%.4f %.4f dist=%.4f curvature=%.4f offset=%.4f,%.4f,%.4f) posePos=(%.4f %.4f %.4f) poseQuat=(%.4f %.4f %.4f %.4f)",
                                                periodicOverlayLog && !budgetOverlayLog ? "periodic" : "budget",
                                                submittedFrames,
                                                overlayFrameId,
                                                overlayFrameGeneration,
                                                overlayGeneration,
                                                composedOverlayLayerIndex,
                                                overlayIndex,
                                                OverlayName(overlayIndex),
                                                segmentIndex,
                                                segmentCount,
                                                curvedHud ? 1u : 0u,
                                                overlayNeedsBlit ? 1u : 0u,
                                                blittedAnyOverlayFrame ? 1u : 0u,
                                                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(overlayLayer.subImage.swapchain)),
                                                rect.offset.x,
                                                rect.offset.y,
                                                rect.extent.width,
                                                rect.extent.height,
                                                overlaySwapchain.width,
                                                overlaySwapchain.height,
                                                static_cast<unsigned long long>(overlay.texture.kmtHandle),
                                                static_cast<unsigned long long>(overlay.texture.image),
                                                overlay.texture.width,
                                                overlay.texture.height,
                                                overlay.texture.format,
                                                static_cast<unsigned long long>(overlayLayer.layerFlags),
                                                static_cast<unsigned int>(overlayLayer.eyeVisibility),
                                                overlayLayer.size.width,
                                                overlayLayer.size.height,
                                                overlay.widthMeters,
                                                overlay.heightMeters,
                                                overlay.distanceMeters,
                                                overlay.curvature,
                                                overlay.offsetMeters[0],
                                                overlay.offsetMeters[1],
                                                overlay.offsetMeters[2],
                                                pose.position.x,
                                                pose.position.y,
                                                pose.position.z,
                                                pose.orientation.x,
                                                pose.orientation.y,
                                                pose.orientation.z,
                                                pose.orientation.w);
                                        }
                                        return true;
                                    };

                                    for (uint32_t segmentIndex = 0; segmentIndex < segmentCount; ++segmentIndex)
                                        appendOverlayLayer(segmentIndex);

                                }
                            }
                        }
                        // HUD overlays stay hidden during 2D (game-side). The
                        // menu picture itself must not be a stereo projection.
                        if (poseMono2d &&
                            overlayLayerCount < overlayLayers.size() &&
                            !m_Eyes.empty() &&
                            m_Eyes[0].handle != XR_NULL_HANDLE)
                        {
                            // Pause-HUD 1.15m × 1.35m plus a 16:9 crop of the
                            // portrait swapchain left the 0.70 letterbox at
                            // ~43° and 1.15m (too far vs the old projection).
                            // Crop to that letterbox and sit it ~arm's length
                            // at ~78° so it reads like MenuPanelScale=0.70.
                            // Defaults; the game publishes its MenuForwardMeters /
                            // MenuWidthMeters / MenuHeightOffsetMeters / MenuPanelScale
                            // (bridge v16) so the picture matches its pointer ray.
                            float menuDistanceM = 1.4f;
                            float menuWidthM = 1.6f;
                            float menuOffsetYM = -0.02f;
                            float menuContentScale = 0.70f;
                            float menuBackgroundScale = 0.0f;
                            {
                                L4D2VROpenXrMenuQuadDesc mq{};
                                if (m_Bridge.ReadMenuQuad(mq))
                                {
                                    if (std::isfinite(mq.distanceMeters) && mq.distanceMeters > 0.1f && mq.distanceMeters < 10.0f)
                                        menuDistanceM = mq.distanceMeters;
                                    if (std::isfinite(mq.widthMeters) && mq.widthMeters > 0.1f && mq.widthMeters < 10.0f)
                                        menuWidthM = mq.widthMeters;
                                    if (std::isfinite(mq.offsetYMeters) && std::fabs(mq.offsetYMeters) <= 1.0f)
                                        menuOffsetYM = mq.offsetYMeters;
                                    if (std::isfinite(mq.contentScale) && mq.contentScale >= 0.2f && mq.contentScale <= 1.0f)
                                        menuContentScale = mq.contentScale;
                                    if (std::isfinite(mq.backgroundScale) && mq.backgroundScale > 1.0f && mq.backgroundScale <= 4.0f)
                                        menuBackgroundScale = mq.backgroundScale;
                                }
                            }
                            L4D2VROpenXrOverlayDesc menu{};
                            menu.distanceMeters = menuDistanceM;
                            menu.widthMeters = menuWidthM;
                            menu.heightMeters = menu.widthMeters * 9.0f / 16.0f;
                            menu.offsetMeters[1] = menuOffsetYM;

                            XrPosef menuCenter{};
                            menuCenter.orientation = XrQuaternionf{ 0.0f, 0.0f, 0.0f, 1.0f };
                            const bool haveMenuCenter = lastGameRenderPose.valid != 0;
                            if (haveMenuCenter)
                            {
                                menuCenter.orientation = NormalizeOpenXrQuaternion(lastGameRenderPose.orientation);
                                menuCenter.position = XrVector3f{
                                    lastGameRenderPose.position[0],
                                    lastGameRenderPose.position[1],
                                    lastGameRenderPose.position[2]
                                };
                            }

                            XrRect2Di crop = AspectFitImageRect(m_Eyes[0].width, m_Eyes[0].height, 16u, 9u);
                            {
                                const int32_t cw = std::max(1, static_cast<int32_t>(
                                    static_cast<float>(crop.extent.width) * menuContentScale + 0.5f));
                                const int32_t ch = std::max(1, static_cast<int32_t>(
                                    static_cast<float>(crop.extent.height) * menuContentScale + 0.5f));
                                crop.offset.x += (crop.extent.width - cw) / 2;
                                crop.offset.y += (crop.extent.height - ch) / 2;
                                crop.extent.width = cw;
                                crop.extent.height = ch;
                            }
                            // Main menu background split (bridge v20): the right
                            // eye holds the background map alone, the left eye the
                            // menu with alpha. The map goes on its own quad first
                            // (behind), twice as far and backgroundScale times the
                            // menu's angular size; the menu blends over it.
                            const bool menuBackgroundSplit = menuBackgroundScale > 1.0f
                                && m_Eyes.size() > 1 && m_Eyes[1].handle != XR_NULL_HANDLE
                                && overlayLayerCount + 1 < overlayLayers.size();
                            if (menuBackgroundSplit)
                            {
                                L4D2VROpenXrOverlayDesc bg = menu;
                                bg.distanceMeters = menu.distanceMeters * 2.0f;
                                bg.widthMeters = menu.widthMeters * 2.0f * menuBackgroundScale;
                                bg.heightMeters = bg.widthMeters * 9.0f / 16.0f;
                                bg.offsetMeters[1] = menu.offsetMeters[1] * 2.0f;
                                XrCompositionLayerQuad& bgQuad = overlayLayers[overlayLayerCount++];
                                bgQuad.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
                                bgQuad.next = nullptr;
                                bgQuad.layerFlags = 0;
                                bgQuad.space = m_AppSpace;
                                bgQuad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                                bgQuad.subImage.swapchain = m_Eyes[1].handle;
                                bgQuad.subImage.imageArrayIndex = 0;
                                bgQuad.subImage.imageRect = crop;
                                bgQuad.pose = BuildOverlayPose(
                                    bg,
                                    locatedViews,
                                    locatedCount,
                                    haveMenuCenter ? &menuCenter : nullptr);
                                bgQuad.size.width = bg.widthMeters;
                                bgQuad.size.height = bg.heightMeters;
                            }
                            static float s_loggedMenuBackground = -1.0f;
                            const float menuBackgroundShown = menuBackgroundSplit ? menuBackgroundScale : 0.0f;
                            if (s_loggedMenuBackground != menuBackgroundShown)
                            {
                                s_loggedMenuBackground = menuBackgroundShown;
                                m_Log.Print("OpenXR 2D menu: background map quad %s (scale %.1f)",
                                    menuBackgroundSplit ? "on, behind the menu" : "off", menuBackgroundShown);
                            }
                            XrCompositionLayerQuad& quad = overlayLayers[overlayLayerCount++];
                            quad.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
                            quad.next = nullptr;
                            // The menu over the map: the UI layer's own alpha
                            // (straight, like the pause menu's QML layer).
                            quad.layerFlags = menuBackgroundSplit
                                ? (XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT
                                    | XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT)
                                : 0;
                            quad.space = m_AppSpace;
                            quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                            quad.subImage.swapchain = m_Eyes[0].handle;
                            quad.subImage.imageArrayIndex = 0;
                            quad.subImage.imageRect = crop;
                            quad.pose = BuildOverlayPose(
                                menu,
                                locatedViews,
                                locatedCount,
                                haveMenuCenter ? &menuCenter : nullptr);
                            quad.size.width = menu.widthMeters;
                            quad.size.height = menu.heightMeters;
                            addedMono2dQuad = true;
                            // Logged again when the game changes the placement.
                            static float s_loggedMenuQuad[3] = { -1.0f, -1.0f, -1.0f };
                            if (s_loggedMenuQuad[0] != menu.distanceMeters || s_loggedMenuQuad[1] != menu.widthMeters
                                || s_loggedMenuQuad[2] != menuContentScale)
                            {
                                s_loggedMenuQuad[0] = menu.distanceMeters;
                                s_loggedMenuQuad[1] = menu.widthMeters;
                                s_loggedMenuQuad[2] = menuContentScale;
                                m_Log.Print(
                                    "OpenXR 2D menu/pause: quad layer both-eyes crop=%d,%d %dx%d size=%.2fx%.2fm dist=%.2fm; stereo projection skipped",
                                    crop.offset.x,
                                    crop.offset.y,
                                    crop.extent.width,
                                    crop.extent.height,
                                    menu.widthMeters,
                                    menu.heightMeters,
                                    menu.distanceMeters);
                            }
                        }
                        if (blittedAnyOverlayFrame)
                            lastSubmittedOverlayFrameGeneration = overlayFrameGeneration;
                    }
                }

                // In-game load: the letters in place of whatever panels there were. Not over a flat menu picture.
                if (const bool want = WantLoadingLetters(lastSubmittedSharedTextureFrameGeneration);
                    want && frameState.shouldRender && layerReady && !addedMono2dQuad && locatedViews.size() >= 2)
                {
                    namespace ll = loading_letters;
                    const double nowMs = QpcNowMs();
                    const XrVector3f& a = locatedViews[0].pose.position;
                    const XrVector3f& b = locatedViews[1].pose.position;
                    if (!m_LoadingPlace.shown)
                        m_Log.Print("[Loading] letters shown");
                    m_LoadingPlace.Update({ (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, (a.z + b.z) * 0.5f },
                        locatedViews[0].pose.orientation, static_cast<float>((nowMs - m_LoadingPlaceMs) * 0.001));
                    m_LoadingPlaceMs = nowMs;
                    static_assert(ll::kSlices <= kMaxOpenXrOverlayLayers, "room for the letters");
                    for (uint32_t i = 0; i < ll::kSlices; ++i)
                    {
                        XrCompositionLayerQuad& q = overlayLayers[i];
                        q = XrCompositionLayerQuad{ XR_TYPE_COMPOSITION_LAYER_QUAD };
                        q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT | XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
                        q.space = m_AppSpace;
                        q.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                        q.subImage.swapchain = m_LoadingLetters.handle;
                        q.subImage.imageRect.offset = { 0, static_cast<int32_t>(ll::Place::Row(i) * ll::kRowH) };
                        q.subImage.imageRect.extent = { static_cast<int32_t>(ll::kTexW), static_cast<int32_t>(ll::kRowH) };
                        q.pose = m_LoadingPlace.Slice(i);
                        q.size = { ll::kWidthM, ll::kHeightM };
                    }
                    overlayLayerCount = ll::kSlices;
                }
                else if (!want && m_LoadingPlace.shown)
                {
                    m_LoadingPlace = {};
                    m_Log.Print("[Loading] letters gone");
                }

                XrCompositionLayerProjection layer{ XR_TYPE_COMPOSITION_LAYER_PROJECTION };
                layer.space = m_AppSpace;
                layer.viewCount = 2;
                layer.views = projectionViews.data();
                std::array<const XrCompositionLayerBaseHeader*, 1 + kMaxOpenXrOverlayLayers> layers{};
                uint32_t layerCount = 0;
                const bool submitProjectionLayer =
                    layerReady && !options.disableProjectionLayer && !addedMono2dQuad;
                if (layerReady && options.disableProjectionLayer)
                {
                    static ULONGLONG s_lastProjectionLayerDisabledLogMs = 0;
                    const ULONGLONG nowMs = GetTickCount64();
                    if (s_lastProjectionLayerDisabledLogMs == 0 || nowMs - s_lastProjectionLayerDisabledLogMs >= 30000ull)
                    {
                        s_lastProjectionLayerDisabledLogMs = nowMs;
                        m_Log.Print("[OpenXR][ProjectionLayer] disabled by option; skipping projection layer, overlays=%u", overlayLayerCount);
                    }
                }
                if (submitProjectionLayer)
                    layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
                for (uint32_t overlayLayerIndex = 0; overlayLayerIndex < overlayLayerCount; ++overlayLayerIndex)
                    layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&overlayLayers[overlayLayerIndex]);
                // Do not vkQueueWaitIdle before xrEndFrame (that missed
                // vsync). Signal a fence after the blit submits; the next
                // WaitFrame polls it and then NoteConsumed so the game
                // will not reuse a slot still on the GPU.
                if (blittedGpuWork)
                    SignalBlitFence(blittedSharedTextureFrameId);
                XrFrameEndInfo endInfo{ XR_TYPE_FRAME_END_INFO };
                endInfo.displayTime = submitDisplayTime;
                if (submitDisplayTime != frameState.predictedDisplayTime)
                {
                    static bool s_loggedRenderPoseTime = false;
                    if (!s_loggedRenderPoseTime)
                    {
                        s_loggedRenderPoseTime = true;
                        const double skewMs = static_cast<double>(
                            static_cast<int64_t>(frameState.predictedDisplayTime) -
                            static_cast<int64_t>(submitDisplayTime)) / 1.0e6;
                        m_Log.Print(
                            "OpenXR EndFrame displayTime is the render pose time (%.2f ms before this WaitFrame) so the runtime timewarps that motion",
                            skewMs);
                    }
                }
                endInfo.environmentBlendMode = m_BlendMode;
                endInfo.layerCount = layerCount;
                endInfo.layers = layerCount ? layers.data() : nullptr;
                if (layerReady)
                {
                    static ULONGLONG s_lastEndFrameSubmitLogMs = 0;
                    const ULONGLONG nowMs = GetTickCount64();
                    if (s_lastEndFrameSubmitLogMs == 0 || nowMs - s_lastEndFrameSubmitLogMs >= 30000ull)
                    {
                        s_lastEndFrameSubmitLogMs = nowMs;
                        const XrRect2Di& leftRect = projectionViews[0].subImage.imageRect;
                        const XrRect2Di& rightRect = projectionViews[1].subImage.imageRect;
                        m_Log.Print(
                            "[OpenXR][EndFrameSubmit] layerCount=%u projection=%u projectionReady=%u overlays=%u mono2dQuad=%u displayTime=%lld envBlend=%u disableProjectionLayer=%u swapProjectionEyes=%u swapProjectionViewOrder=%u mirrorProjectionHorizontal=%u useSymmetricProjectionFov=%u useGameRenderPoseForProjection=%u forceMonoProjectionEye=%s(%d) forceMonoProjectionView=%s(%d) slot0Swapchain=0x%llX slot0Rect=(%d,%d %dx%d) slot1Swapchain=0x%llX slot1Rect=(%d,%d %dx%d) note=after_this_xrEndFrame_hands_layers_to_runtime_compositor_no_app_readback_image_available",
                            layerCount,
                            submitProjectionLayer ? 1u : 0u,
                            layerReady ? 1u : 0u,
                            overlayLayerCount,
                            addedMono2dQuad ? 1u : 0u,
                            static_cast<long long>(endInfo.displayTime),
                            static_cast<unsigned int>(endInfo.environmentBlendMode),
                            options.disableProjectionLayer ? 1u : 0u,
                            options.swapProjectionEyes ? 1u : 0u,
                            options.swapProjectionViewOrder ? 1u : 0u,
                            options.mirrorProjectionHorizontal ? 1u : 0u,
                            options.useSymmetricProjectionFov ? 1u : 0u,
                            options.useGameRenderPoseForProjection ? 1u : 0u,
                            ForceMonoProjectionEyeName(options.forceMonoProjectionEye),
                            options.forceMonoProjectionEye,
                            ForceMonoProjectionEyeName(options.forceMonoProjectionView),
                            options.forceMonoProjectionView,
                            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(projectionViews[0].subImage.swapchain)),
                            leftRect.offset.x,
                            leftRect.offset.y,
                            leftRect.extent.width,
                            leftRect.extent.height,
                            static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(projectionViews[1].subImage.swapchain)),
                            rightRect.offset.x,
                            rightRect.offset.y,
                            rightRect.extent.width,
                            rightRect.extent.height);
                    }
                }
                if (!smoothingFrame)
                    g_PickupPhase.BeforeEndFrame(m_Log);
                result = m_Xr.xrEndFrame(m_Session, &endInfo);
                if (!Succeeded(m_Log, "xrEndFrame", result))
                    return 26;
                if (!smoothingFrame)
                    g_PickupPhase.EndFrameDone(m_Log);
                ++compositorFrames;
                if (m_CapWanted)
                {
                    static uint32_t s_shownFrame = 0;
                    if (blittedSharedTextureFrameId != 0)
                        s_shownFrame = blittedSharedTextureFrameId;
                    CapSubmit& s = m_CapSubmits[m_CapSubmitCount++ % kCapSubmits];
                    s.ms = QpcNowMs();
                    s.frameId = s_shownFrame;
                    s.fresh = blittedSharedTextureFrameId != 0;
                    s.stereo = submitProjectionLayer;
                    s.flat = addedMono2dQuad;
                    s.monoFlag = poseMono2d;
                    s.poseGen = lastGameRenderPoseGeneration;
                    s.overlays = overlayLayerCount;
                    for (uint32_t e = 0; e < 2; ++e)
                    {
                        s.pose[e] = projectionViews[e].pose;
                        s.fov[e] = projectionViews[e].fov;
                    }
                }
                {
                    // "Mark log" gesture: the same mark in this log.
                    static uint32_t s_markSeen = 0;
                    const uint32_t mark = m_Bridge.ReadDebugMarkSeq();
                    if (mark != s_markSeen)
                    {
                        s_markSeen = mark;
                        if (mark != 0)
                            m_Log.Print("========== LOG MARK #%u (from the game) ==========", mark);
                    }
                    UpdateFrameCapture(m_Bridge.ReadHelperReadWaitWord());
                }
                if (layerCount != 0)
                {
                    ++submittedFrames;
                    m_Bridge.Update(L4D2VROpenXrBridgeStatus::SubmittedFrame, 0, submittedFrames,
                        submitProjectionLayer
                        ? (overlayLayerCount ? "OpenXR Vulkan projection/quad frame submitted" : "OpenXR Vulkan projection frame submitted")
                        : (addedMono2dQuad
                            ? "OpenXR Vulkan 2D menu quad submitted"
                            : "OpenXR Vulkan frame submitted without projection layer"));
                    if (submittedFrames == 1 || (submittedFrames % 60) == 0)
                    {
                        const double poseSkewMs = static_cast<double>(
                            static_cast<int64_t>(frameState.predictedDisplayTime) -
                            static_cast<int64_t>(submitDisplayTime)) / 1.0e6;
                        m_Log.Print("Submitted OpenXR Vulkan frame %u layers=%u projection=%u overlays=%u mono2dQuad=%u blitSkip=%u fenceBusy=%u "
                            "waitFrameAvg=%.2fms waitFrameWin=%.2fms waitFrameLast=%.2fms fenceBusyFrames=%u poseSkewMs=%.2f",
                            submittedFrames, layerCount, submitProjectionLayer ? 1u : 0u, overlayLayerCount,
                            addedMono2dQuad ? 1u : 0u, m_BlitSkips, OutstandingBlitFences(),
                            compositorFrames ? waitFrameDtMsSum / compositorFrames : 0.0,
                            waitFrameWindowCount ? waitFrameWindowSum / waitFrameWindowCount : 0.0,
                            waitFrameLastMs,
                            fenceBusyFrames,
                            poseSkewMs);
                    }
                }
                if (options.targetFrames > 0 && submittedFrames >= options.targetFrames)
                    break;
            }

            m_Log.Print(
                "Leaving Vulkan frame loop submitted=%u compositor=%u shouldExit=%u sessionState=%d",
                submittedFrames,
                compositorFrames,
                shouldExit ? 1u : 0u,
                static_cast<int>(m_SessionState));
            if (submittedFrames > 0)
            {
                m_Bridge.Update(L4D2VROpenXrBridgeStatus::Completed, 0, submittedFrames, "OpenXR Vulkan submit loop completed");
                return 0;
            }
            if (compositorFrames > 0)
            {
                // Keep this a clean exit so CreateDevice does not treat wait-frame
                // pumping as a crash and immediately spawn a second helper.
                m_Bridge.Update(L4D2VROpenXrBridgeStatus::Completed, 0, compositorFrames,
                    "OpenXR Vulkan session ended before game eye submit");
                return 0;
            }
            m_Bridge.Update(L4D2VROpenXrBridgeStatus::Failed, 27, submittedFrames, "no OpenXR Vulkan frames submitted");
            return 27;
        }

        static HANDLE OpenParentProcess(DWORD parentPid)
        {
            return OpenParentProcessHandle(parentPid);
        }

        void Shutdown()
        {
            if (m_VkDevice != VK_NULL_HANDLE && m_Vk.vkDeviceWaitIdle)
                m_Vk.vkDeviceWaitIdle(m_VkDevice);
            m_InputBridge.Shutdown();
            for (VulkanGameEyeTexture& eye : m_GameEyes)
                DestroyImportedGameEye(eye);
            for (VulkanGameEyeTexture& overlay : m_OverlayTextures)
                DestroyImportedGameEye(overlay);
            for (VulkanEyeSwapchain& overlaySwapchain : m_OverlaySwapchains)
                DestroyOverlaySwapchain(overlaySwapchain);
            DestroyEyeSwapchain(m_LoadingLetters);
            for (VulkanEyeSwapchain& eye : m_Eyes)
            {
                DestroySwapchainRenderTargets(eye);
                eye.images.clear();
                eye.layouts.clear();
                if (eye.handle != XR_NULL_HANDLE && m_Xr.xrDestroySwapchain)
                    m_Xr.xrDestroySwapchain(eye.handle);
            }
            if (m_BlitPipeline != VK_NULL_HANDLE && m_Vk.vkDestroyPipeline)
                m_Vk.vkDestroyPipeline(m_VkDevice, m_BlitPipeline, nullptr);
            if (m_BlitPipelineBox != VK_NULL_HANDLE && m_Vk.vkDestroyPipeline)
                m_Vk.vkDestroyPipeline(m_VkDevice, m_BlitPipelineBox, nullptr);
            if (m_BlitPipelineBoxFlipY != VK_NULL_HANDLE && m_Vk.vkDestroyPipeline)
                m_Vk.vkDestroyPipeline(m_VkDevice, m_BlitPipelineBoxFlipY, nullptr);
            if (m_BlitPipelineFlipY != VK_NULL_HANDLE && m_Vk.vkDestroyPipeline)
                m_Vk.vkDestroyPipeline(m_VkDevice, m_BlitPipelineFlipY, nullptr);
            if (m_BlitPipelineLayout != VK_NULL_HANDLE && m_Vk.vkDestroyPipelineLayout)
                m_Vk.vkDestroyPipelineLayout(m_VkDevice, m_BlitPipelineLayout, nullptr);
            if (m_BlitRenderPass != VK_NULL_HANDLE && m_Vk.vkDestroyRenderPass)
                m_Vk.vkDestroyRenderPass(m_VkDevice, m_BlitRenderPass, nullptr);
            if (m_BlitDescriptorPool != VK_NULL_HANDLE && m_Vk.vkDestroyDescriptorPool)
                m_Vk.vkDestroyDescriptorPool(m_VkDevice, m_BlitDescriptorPool, nullptr);
            if (m_BlitSampler != VK_NULL_HANDLE && m_Vk.vkDestroySampler)
                m_Vk.vkDestroySampler(m_VkDevice, m_BlitSampler, nullptr);
            if (m_BlitDescriptorSetLayout != VK_NULL_HANDLE && m_Vk.vkDestroyDescriptorSetLayout)
                m_Vk.vkDestroyDescriptorSetLayout(m_VkDevice, m_BlitDescriptorSetLayout, nullptr);
            for (uint32_t i = 0; i < kHelperBlitSets; ++i)
            {
                if (m_BlitFence[i] != VK_NULL_HANDLE && m_Vk.vkDestroyFence)
                    m_Vk.vkDestroyFence(m_VkDevice, m_BlitFence[i], nullptr);
            }
            DestroyFrameCapture();
            if (m_CommandPool != VK_NULL_HANDLE && m_Vk.vkDestroyCommandPool)
                m_Vk.vkDestroyCommandPool(m_VkDevice, m_CommandPool, nullptr);
            if (m_StageSpace != XR_NULL_HANDLE && m_Xr.xrDestroySpace)
                m_Xr.xrDestroySpace(m_StageSpace);
            if (m_OverlayViewSpace != XR_NULL_HANDLE && m_Xr.xrDestroySpace)
                m_Xr.xrDestroySpace(m_OverlayViewSpace);
            if (m_AppSpace != XR_NULL_HANDLE && m_Xr.xrDestroySpace)
                m_Xr.xrDestroySpace(m_AppSpace);
            if (m_Session != XR_NULL_HANDLE && m_Xr.xrDestroySession)
                m_Xr.xrDestroySession(m_Session);
            if (m_VkDevice != VK_NULL_HANDLE && m_Vk.vkDestroyDevice)
                m_Vk.vkDestroyDevice(m_VkDevice, nullptr);
            if (m_VkInstance != VK_NULL_HANDLE && m_Vk.vkDestroyInstance)
                m_Vk.vkDestroyInstance(m_VkInstance, nullptr);
            if (m_Instance != XR_NULL_HANDLE && m_Xr.xrDestroyInstance)
                m_Xr.xrDestroyInstance(m_Instance);
            if (m_VulkanLoader)
                FreeLibrary(m_VulkanLoader);
            if (m_OpenXrLoader)
                FreeLibrary(m_OpenXrLoader);
            if (m_ParentProcess)
                CloseHandle(m_ParentProcess);
        }

        Logger& m_Log;
        BridgeWriter m_Bridge;
        HMODULE m_OpenXrLoader = nullptr;
        HMODULE m_VulkanLoader = nullptr;
        XrDispatch m_Xr{};
        VulkanDispatch m_Vk{};
        XrInstance m_Instance = XR_NULL_HANDLE;
        XrSystemId m_SystemId = XR_NULL_SYSTEM_ID;
        XrSession m_Session = XR_NULL_HANDLE;
        XrSpace m_AppSpace = XR_NULL_HANDLE;
        XrSpace m_OverlayViewSpace = XR_NULL_HANDLE;
        VulkanEyeSwapchain m_LoadingLetters{};
        loading_letters::Place m_LoadingPlace{};
        double m_LoadingPlaceMs = 0.0;
        ULONGLONG m_LoadingUntilMs = 0;
        uint32_t m_LoadingGeneration = 0;
        XrSpace m_StageSpace = XR_NULL_HANDLE;
        uint32_t m_StageLocateFrame = 0;
        int m_StageLoggedValid = -1;
        // Head tracking watch (2026-12-11): stale-frame marks fell inside
        // PSVR2 tracking loss (driver "force 3DoF"), seen only in SteamVR's
        // vrserver.txt. Log it here so a mark shows it in our logs.
        uint32_t m_HeadFlagsLogged = 0xFFFFFFFFu;
        double m_HeadFlagsSinceMs = 0.0;
        bool m_HeadHavePrevPos = false;
        float m_HeadPrevPos[3] = {};
        float m_HeadPrevRot[4] = {};
        double m_HeadPrevMs = 0.0;
        double m_HeadJumpWindowMs = 0.0;
        int m_HeadJumpsInWindow = 0;

        void WatchHeadTracking(uint32_t flags, const L4D2VROpenXrPoseDesc& pose)
        {
            const double now = QpcNowMs();
            const uint32_t bits = flags & 0xFu;
            if (bits != m_HeadFlagsLogged)
            {
                const bool first = m_HeadFlagsLogged == 0xFFFFFFFFu;
                const double held = first ? 0.0 : now - m_HeadFlagsSinceMs;
                m_Log.Print("[HeadTracking] view state orientation %s/%s, position %s/%s (flags 0x%X, previous 0x%X held %.0f ms)%s",
                    (bits & XR_VIEW_STATE_ORIENTATION_VALID_BIT) ? "valid" : "INVALID",
                    (bits & XR_VIEW_STATE_ORIENTATION_TRACKED_BIT) ? "tracked" : "UNTRACKED",
                    (bits & XR_VIEW_STATE_POSITION_VALID_BIT) ? "valid" : "INVALID",
                    (bits & XR_VIEW_STATE_POSITION_TRACKED_BIT) ? "tracked" : "UNTRACKED",
                    bits, first ? 0u : m_HeadFlagsLogged, held,
                    (bits == 0xFu) ? "" : " <- head tracking degraded");
                m_HeadFlagsLogged = bits;
                m_HeadFlagsSinceMs = now;
            }

            if (!pose.valid || !(bits & XR_VIEW_STATE_POSITION_VALID_BIT))
            {
                m_HeadHavePrevPos = false;
                return;
            }
            if (m_HeadHavePrevPos)
            {
                const float dx = pose.position[0] - m_HeadPrevPos[0];
                const float dy = pose.position[1] - m_HeadPrevPos[1];
                const float dz = pose.position[2] - m_HeadPrevPos[2];
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                const double dt = std::max(1.0, now - m_HeadPrevMs);
                // A real head does not move 4 cm in one frame (> 3 m/s) or
                // turn 15 deg in one frame (> 1000 deg/s): a tracker spike
                // (relocalisation / filter reset). A spike that returns
                // shows as a jump out and a jump back a frame later.
                const double speed = dist / (dt * 0.001);
                const float dot = std::fabs(
                    pose.orientation[0] * m_HeadPrevRot[0] + pose.orientation[1] * m_HeadPrevRot[1] +
                    pose.orientation[2] * m_HeadPrevRot[2] + pose.orientation[3] * m_HeadPrevRot[3]);
                const float turnDeg = 2.0f * std::acos(std::min(1.0f, dot)) * 180.0f / kPi;
                const double turnRate = turnDeg / (dt * 0.001);
                if ((dist > 0.04f && speed > 3.0) || (turnDeg > 15.0f && turnRate > 1000.0))
                {
                    if (now - m_HeadJumpWindowMs > 10000.0)
                    {
                        m_HeadJumpWindowMs = now;
                        m_HeadJumpsInWindow = 0;
                    }
                    if (++m_HeadJumpsInWindow <= 10)
                        m_Log.Print("[HeadTracking] head pose JUMP %.1f cm, %.1f deg in %.0f ms (%.2f, %.2f, %.2f) -> (%.2f, %.2f, %.2f), flags 0x%X",
                            dist * 100.0f, turnDeg, dt,
                            m_HeadPrevPos[0], m_HeadPrevPos[1], m_HeadPrevPos[2],
                            pose.position[0], pose.position[1], pose.position[2], bits);
                }
            }
            m_HeadPrevPos[0] = pose.position[0];
            m_HeadPrevPos[1] = pose.position[1];
            m_HeadPrevPos[2] = pose.position[2];
            for (int i = 0; i < 4; ++i)
                m_HeadPrevRot[i] = pose.orientation[i];
            m_HeadPrevMs = now;
            m_HeadHavePrevPos = true;
        }
        XrSessionState m_SessionState = XR_SESSION_STATE_UNKNOWN;
        XrEnvironmentBlendMode m_BlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        OpenXrInputBridge m_InputBridge;
        bool m_SessionRunning = false;
        bool m_HandTrackingExtensionEnabled = false;
        bool m_WantHandTracking = false;
        bool m_VisibilityMaskExtensionEnabled = false;
        bool m_VisibilityMaskDirty = false;
        bool m_VisibilityMaskLogged = false;
        VkFormat m_SelectedSwapchainFormat = VK_FORMAT_UNDEFINED;
        VkInstance m_VkInstance = VK_NULL_HANDLE;
        VkPhysicalDevice m_PhysicalDevice = VK_NULL_HANDLE;
        VkDevice m_VkDevice = VK_NULL_HANDLE;
        VkQueue m_GraphicsQueue = VK_NULL_HANDLE;
        uint32_t m_GraphicsQueueFamily = UINT32_MAX;
        VkPhysicalDeviceMemoryProperties m_MemoryProperties{};
        VkCommandPool m_CommandPool = VK_NULL_HANDLE;
        static constexpr uint32_t kHelperBlitSets = 2;
        static constexpr uint32_t kHelperCommandBuffersPerSet = 3;
        static constexpr uint32_t kHelperCommandBufferCount = kHelperBlitSets * kHelperCommandBuffersPerSet;
        VkCommandBuffer m_CommandBuffers[kHelperCommandBufferCount]{};
        VkCommandBuffer m_CommandBuffer = VK_NULL_HANDLE;
        VkFence m_BlitFence[kHelperBlitSets]{};
        bool m_BlitFenceOutstanding[kHelperBlitSets]{};
        uint32_t m_BlitFenceFrameId[kHelperBlitSets]{};
        // Frame capture ("Save last frames" gesture): every new game image, both
        // eyes side by side at kCapW x kCapH, in a ring of kCapLayers (~4 s).
        static constexpr uint32_t kCapW = 768, kCapH = 384, kCapLayers = 360;
        VkImage m_CapImage = VK_NULL_HANDLE;
        VkDeviceMemory m_CapMemory = VK_NULL_HANDLE;
        VkCommandBuffer m_CapCommandBuffer = VK_NULL_HANDLE;
        bool m_CapWanted = false, m_CapFailed = false, m_CapLayoutReady = false;
        uint32_t m_CapHead = 0, m_CapCount = 0, m_CapMarkSeen = 0;
        uint32_t m_CapFrameId[kCapLayers]{};
        double m_CapMs[kCapLayers]{};
        // What went to the runtime with each display frame, held pictures
        // included: the pictures alone do not show a wrong pose, FOV or
        // flat / stereo choice. Written as submits.txt next to them.
        struct CapSubmit
        {
            double ms;
            uint32_t frameId, poseGen, overlays;
            bool fresh, stereo, flat, monoFlag;
            XrPosef pose[2];
            XrFovf fov[2];
        };
        static constexpr uint32_t kCapSubmits = 720;
        CapSubmit m_CapSubmits[kCapSubmits]{};
        uint32_t m_CapSubmitCount = 0;
        uint32_t m_BlitSet = 0;
        uint32_t m_BlitSkips = 0;
        bool m_UseShaderBlit = false;
        int m_FlipSubmitYOption = -1;
        bool m_FlipSubmitY = false;
        uint32_t m_FlipSubmitYFamily = L4D2VR_OPENXR_CONTROLLER_FAMILY_UNKNOWN;
        int m_SwapProjectionEyesOption = -1;
        bool m_SwapProjectionEyes = false;
        bool m_UseRuntimeProjectionFov = false;
        bool m_GameRendersRuntimeFov = false;
        bool m_HaveLocatedFov = false;
        XrFovf m_LocatedFov[L4D2VR_OPENXR_EYE_COUNT]{};
        char m_RuntimeName[XR_MAX_RUNTIME_NAME_SIZE]{};
        VkSampler m_BlitSampler = VK_NULL_HANDLE;
        VkRenderPass m_BlitRenderPass = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_BlitDescriptorSetLayout = VK_NULL_HANDLE;
        VkDescriptorPool m_BlitDescriptorPool = VK_NULL_HANDLE;
        VkPipelineLayout m_BlitPipelineLayout = VK_NULL_HANDLE;
        VkPipeline m_BlitPipeline = VK_NULL_HANDLE;
        VkPipeline m_BlitPipelineFlipY = VK_NULL_HANDLE;
        VkPipeline m_BlitPipelineBox = VK_NULL_HANDLE;
        VkPipeline m_BlitPipelineBoxFlipY = VK_NULL_HANDLE;
        bool m_DownsampleBox = false;
        std::array<VkDescriptorSet, kBlitDescriptorSetCount> m_BlitDescriptorSets{};
        HANDLE m_ParentProcess = nullptr;
        DWORD m_ParentPid = 0;
        std::vector<XrViewConfigurationView> m_ViewConfigs;
        std::vector<VulkanEyeSwapchain> m_Eyes;
        std::array<VulkanGameEyeTexture, L4D2VR_OPENXR_EYE_COUNT> m_GameEyes;
        bool m_EyeSwapchainAcquired[L4D2VR_OPENXR_EYE_COUNT]{};
        bool m_SwapchainAtSourceSize = true;
        uint32_t m_EyeSourceSizeFailedW[L4D2VR_OPENXR_EYE_COUNT]{};
        uint32_t m_EyeSourceSizeFailedH[L4D2VR_OPENXR_EYE_COUNT]{};
        static constexpr uint32_t kGameEyeCacheSlots = 4;
        std::array<std::array<VulkanGameEyeTexture, kGameEyeCacheSlots>, L4D2VR_OPENXR_EYE_COUNT> m_GameEyeCache{};
        std::array<VulkanGameEyeTexture, L4D2VR_OPENXR_OVERLAY_COUNT> m_OverlayTextures;
        std::array<VulkanEyeSwapchain, L4D2VR_OPENXR_OVERLAY_COUNT> m_OverlaySwapchains;
        // The swapchain still holds what the overlay showed before it was last
        // hidden (e.g. a pause-menu load screen). Submitted again before this
        // showing's first blit, that old picture flashed in the view when the
        // "Saved..." title layer appeared.
        std::array<bool, L4D2VR_OPENXR_OVERLAY_COUNT> m_OverlayBlittedSinceShown{};
        std::array<OverlaySpatialLock, L4D2VR_OPENXR_OVERLAY_COUNT> m_OverlaySpatialLocks;
        ULONGLONG m_DebugImageDumpStartMs = 0;
        ULONGLONG m_DebugImageDumpWaitingGameFrameLogMs = 0;
        uint32_t m_DebugImageDumpStartSharedFrameId = 0;
        uint32_t m_DebugImageDumpEyeMask = 0;
        bool m_DebugImageDumpCompleted = false;
    };
}

int wmain(int argc, wchar_t** argv)
{
    const Options options = ParseOptions(argc, argv);

    Logger log;
    if (!log.Open(options.logPath))
        return 2;

    log.Print("L4D2VR OpenXR Helper64 starting");
    log.Print("Log path: %s", Narrow(options.logPath).c_str());
    // OpenXR Simulator's Vulkan swapchains are D3D12 SHARED images + a
    // timeline VkSemaphore. WMR uses XR_APILAYER_MBUCCHIA_vulkan_d3d12_interop
    // instead. Stereo projection after map load killed bms.exe (exitCode=1)
    // on Simulator 1.0.27 while the same DLL ran on WMR. The runtime's own
    // CPU-wait fallback is ignored by other runtimes.
    SetEnvironmentVariableW(L"SIMXR_VK_NO_TIMELINE", L"1");
    log.Print("SIMXR_VK_NO_TIMELINE=1 (OpenXR Simulator Vulkan/D3D12 timeline fallback)");
    log.Print("OpenXR projection eye swap option: %s", FlipSubmitYOptionName(options.swapProjectionEyes));
    log.Print("OpenXR projection view-order swap: %s", options.swapProjectionViewOrder ? "enabled" : "disabled");
    log.Print("OpenXR projection horizontal mirror: %s", options.mirrorProjectionHorizontal ? "enabled" : "disabled");
    log.Print("OpenXR projection layer: %s", options.disableProjectionLayer ? "disabled" : "enabled");
    log.Print("OpenXR symmetric projection FOV submit: %s", options.useSymmetricProjectionFov ? "enabled" : "disabled");
    log.Print("OpenXR game renders runtime per-eye FOV (off-centre): %s", options.gameRendersRuntimeFov ? "yes" : "no");
    log.Print("OpenXR eye swapchain at game eye size: %s", options.swapchainAtSourceSize ? "enabled" : "disabled");
    log.Print("OpenXR eye downsample: %s", options.downsampleBox ? "box (recommended-size swapchain)" : "off");
    log.Print("OpenXR game render pose projection submit: %s", options.useGameRenderPoseForProjection ? "enabled" : "disabled");
    log.Print(
        "OpenXR force mono projection eye: %s(%d)",
        ForceMonoProjectionEyeName(options.forceMonoProjectionEye),
        options.forceMonoProjectionEye);
    log.Print(
        "OpenXR force mono projection view: %s(%d)",
        ForceMonoProjectionEyeName(options.forceMonoProjectionView),
        options.forceMonoProjectionView);
    log.Print("OpenXR quad overlays: %s", options.disableQuadOverlays ? "disabled" : "enabled");
    log.Print("OpenXR EXT_hand_tracking: %s", options.enableHandTracking ? "enabled" : "disabled");
    log.Print("OpenXR submit Y-flip option: %s", FlipSubmitYOptionName(options.flipSubmitY));

    OpenXrVulkanSubmitProbe probe(log);
    const int exitCode = probe.Run(options);

    log.Print("L4D2VR OpenXR Helper64 exiting code=%d", exitCode);
    return exitCode;
}
