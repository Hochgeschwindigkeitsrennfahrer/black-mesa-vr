// TEMP pubtrace (stale-frame hunt, 2026-12-11): remove before the next release.
#include "bmvr_pubtrace.h"
#include "game.h"

#include <Windows.h>
#include <atomic>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <mutex>

namespace bmvr::pubtrace
{
    namespace
    {
        constexpr int kRing = 2048;   // ~10 s at up to ~200 handoffs/s
        Event g_Ring[kRing];
        int g_Head = 0;               // next write index
        int g_Count = 0;
        std::mutex g_Mutex;

        std::atomic<uint32_t> g_EyeSeq{ 0 };
        std::atomic<double> g_EyeMs{ 0.0 };
        std::atomic<uint32_t> g_SubmitSeq{ 0 };
        std::atomic<double> g_SubmitMs{ 0.0 };

        // Last published (handed to the helper) image, for ordering checks.
        uint32_t g_LastPubSeq = 0;
        // 10 s window counters.
        uint32_t g_NDirect = 0, g_NFallback = 0, g_NTimeout = 0, g_NOlder = 0, g_NOld = 0, g_NRefused = 0;
        uint32_t g_NTotal = 0;
        double g_MaxAgeMs = 0.0;
        // Rate limits for anomaly output.
        int g_AnomalyLines = 0;
        int g_ContextDumps = 0;
        double g_LastDumpMs = 0.0;

        double NowMs()
        {
            static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
            LARGE_INTEGER c;
            QueryPerformanceCounter(&c);
            return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
        }

        void FormatEvent(const Event& e, double nowMs, char* buf, size_t n)
        {
            const double age = (e.contentSeq && e.contentMs > 0.0) ? e.ms - e.contentMs : -1.0;
            const double subAge = e.submitMs > 0.0 ? e.ms - e.submitMs : -1.0;
            char where[96] = "";
            if (e.haveOrigin)
            {
                const float dx = e.nowAt[0] - e.drawnAt[0], dy = e.nowAt[1] - e.drawnAt[1], dz = e.nowAt[2] - e.drawnAt[2];
                _snprintf(where, sizeof(where) - 1, " at=(%.0f %.0f %.0f) behind=%.1fu",
                    e.drawnAt[0], e.drawnAt[1], e.drawnAt[2], std::sqrt(dx * dx + dy * dy + dz * dz));
            }
            _snprintf(buf, n - 1,
                "pubtrace %+8.1fms path=%c hand=%c%s%s slot=%d id=%u img=#%u age=%.0fms latest=#%u "
                "submit=#%u (%.0fms old) pend=%u vis=%d consumed=%u%s",
                e.ms - nowMs, e.path, e.hand, e.panel2d ? " 2d" : "", e.timedOut ? " TIMEOUT" : "",
                e.slot, e.frameId, e.contentSeq, age, e.latestSeq, e.submitSeq, subAge,
                e.pending, e.visibleSlot, e.consumed, where);
            buf[n - 1] = 0;
        }

        // Caller holds g_Mutex.
        void DumpLocked(double seconds, const char* title)
        {
            const double now = NowMs();
            int n = 0;
            for (int i = 0; i < g_Count; ++i)
            {
                const Event& e = g_Ring[(g_Head - 1 - i + kRing) % kRing];
                if (now - e.ms > seconds * 1000.0)
                    break;
                ++n;
            }
            Game::logMsg("pubtrace dump: %s (%d handoffs in the last %.1f s, oldest first; latest drawn pair #%u, "
                "submit textures #%u written %.0f ms ago)",
                title, n, seconds, g_EyeSeq.load(), g_SubmitSeq.load(),
                g_SubmitMs.load() > 0.0 ? now - g_SubmitMs.load() : -1.0);
            char line[400];
            for (int i = n - 1; i >= 0; --i)
            {
                FormatEvent(g_Ring[(g_Head - 1 - i + kRing) % kRing], now, line, sizeof(line));
                Game::logMsg("%s", line);
            }
            Game::logMsg("pubtrace dump end");
        }

        // Caller holds g_Mutex.
        void AnomalyLocked(bool context, const char* text)
        {
            if (g_AnomalyLines >= 400)
                return;
            ++g_AnomalyLines;
            Game::logMsg("pubtrace ANOMALY: %s%s", text, g_AnomalyLines == 400 ? " (last anomaly line this session)" : "");
            const double now = NowMs();
            if (context && g_ContextDumps < 40 && now - g_LastDumpMs > 1000.0)
            {
                ++g_ContextDumps;
                g_LastDumpMs = now;
                DumpLocked(0.5, "context");
            }
        }
    }

    uint32_t NoteEyePairDrawn()
    {
        const uint32_t s = g_EyeSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
        g_EyeMs.store(NowMs(), std::memory_order_release);
        return s;
    }
    uint32_t LatestEyeSeq() { return g_EyeSeq.load(std::memory_order_acquire); }
    double LatestEyeMs() { return g_EyeMs.load(std::memory_order_acquire); }
    void NoteSubmitResolved()
    {
        g_SubmitSeq.store(g_EyeSeq.load(std::memory_order_acquire), std::memory_order_release);
        g_SubmitMs.store(NowMs(), std::memory_order_release);
    }
    uint32_t SubmitSeq() { return g_SubmitSeq.load(std::memory_order_acquire); }
    double SubmitMs() { return g_SubmitMs.load(std::memory_order_acquire); }

    void Record(const Event& in)
    {
        Event e = in;
        if (e.ms <= 0.0)
            e.ms = NowMs();
        e.latestSeq = g_EyeSeq.load(std::memory_order_acquire);
        e.submitSeq = g_SubmitSeq.load(std::memory_order_acquire);
        e.submitMs = g_SubmitMs.load(std::memory_order_acquire);

        std::lock_guard<std::mutex> lock(g_Mutex);
        g_Ring[g_Head] = e;
        g_Head = (g_Head + 1) % kRing;
        if (g_Count < kRing)
            ++g_Count;
        ++g_NTotal;

        const bool handed = e.hand == kHandSlot || e.hand == kHandDirect;
        if (!handed)
        {
            ++g_NRefused;
            return;
        }
        char text[320];
        if (e.path == kPathMcFallback)
            ++g_NFallback;
        if (e.timedOut)
        {
            ++g_NTimeout;
            _snprintf(text, sizeof(text) - 1, "slot %d handed over after the 250 ms wait, its copy may be unfinished "
                "(frame %u, path %c)", e.slot, e.frameId, e.path);
            text[sizeof(text) - 1] = 0;
            AnomalyLocked(true, text);
        }
        if (e.hand == kHandDirect && !e.panel2d)
        {
            // The suspect: helper reads the shared submit textures.
            ++g_NDirect;
            const double subAge = e.submitMs > 0.0 ? e.ms - e.submitMs : -1.0;
            _snprintf(text, sizeof(text) - 1, "helper pointed at the shared eye/submit textures, not a slot "
                "(frame %u, path %c, slot %d): they hold pair #%u from %.0f ms ago, newest pair #%u",
                e.frameId, e.path, e.slot, e.submitSeq, subAge, e.latestSeq);
            text[sizeof(text) - 1] = 0;
            AnomalyLocked(true, text);
        }
        if (e.contentSeq && !e.panel2d)
        {
            const double age = e.contentMs > 0.0 ? e.ms - e.contentMs : 0.0;
            if (age > g_MaxAgeMs)
                g_MaxAgeMs = age;
            if (g_LastPubSeq && e.contentSeq < g_LastPubSeq)
            {
                ++g_NOlder;
                _snprintf(text, sizeof(text) - 1, "older image after a newer one: pair #%u after #%u (frame %u, path %c, age %.0f ms)",
                    e.contentSeq, g_LastPubSeq, e.frameId, e.path, age);
                text[sizeof(text) - 1] = 0;
                AnomalyLocked(true, text);
            }
            else if (age > 150.0)
            {
                ++g_NOld;
                _snprintf(text, sizeof(text) - 1, "old image handed over: pair #%u is %.0f ms old (frame %u, path %c, newest #%u)",
                    e.contentSeq, age, e.frameId, e.path, e.latestSeq);
                text[sizeof(text) - 1] = 0;
                AnomalyLocked(true, text);
            }
            if (e.haveOrigin)
            {
                const float dx = e.nowAt[0] - e.drawnAt[0], dy = e.nowAt[1] - e.drawnAt[1], dz = e.nowAt[2] - e.drawnAt[2];
                const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
                // ~190 u/s walking: one frame is ~2 u. 24 u = a ~1/8 s lag
                // (teleports / loads excluded: those jump far, > 512 u).
                if (d > 24.f && d < 512.f)
                {
                    _snprintf(text, sizeof(text) - 1, "image drawn %.0f u from where the body is now: pair #%u, %.0f ms old (frame %u, path %c)",
                        d, e.contentSeq, age, e.frameId, e.path);
                    text[sizeof(text) - 1] = 0;
                    AnomalyLocked(true, text);
                }
            }
            if (e.contentSeq > g_LastPubSeq)
                g_LastPubSeq = e.contentSeq;
        }
    }

    void Anomaly(bool context, const char* fmt, ...)
    {
        char text[320];
        va_list ap;
        va_start(ap, fmt);
        _vsnprintf(text, sizeof(text) - 1, fmt, ap);
        va_end(ap);
        text[sizeof(text) - 1] = 0;
        std::lock_guard<std::mutex> lock(g_Mutex);
        AnomalyLocked(context, text);
    }

    void Dump(double seconds, const char* title)
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        DumpLocked(seconds, title);
    }

    void LogSummary()
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        Game::logMsg("pubtrace (TEMP): %u handoffs, %u refused, fallback %u, DIRECT %u, timeout %u, older %u, "
            ">150ms %u, max image age %.0f ms",
            g_NTotal, g_NRefused, g_NFallback, g_NDirect, g_NTimeout, g_NOlder, g_NOld, g_MaxAgeMs);
        g_NTotal = g_NRefused = g_NFallback = g_NDirect = g_NTimeout = g_NOlder = g_NOld = 0;
        g_MaxAgeMs = 0.0;
    }
}
