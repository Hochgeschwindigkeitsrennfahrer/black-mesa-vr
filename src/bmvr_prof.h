#pragma once
// PerfLog CPU profiler for the mod layer (logging only; PerfLog=true).
//
//   BMVR_PROF("name");        // times the rest of the enclosing scope
//   BMVR_PROF_COUNT("name");  // counts an event (render target created, ...)
//
// Times are inclusive (a hook's scope includes the game's original call) and
// split by the eye being drawn (Hooks::m_VR->m_StereoEye: 0 none, 1 left,
// 2 right) and by thread. Every ~5 s bmvr_log.txt gets one line per
// (name, thread, eye) with calls and ms per frame, plus the main thread's frame
// interval and the time inside / outside the top-level RenderView. Disabled =
// one load and branch per site.
//
// Own time ("prof own" lines, read by the speed tests): what a step takes itself, without the steps inside it and
// without the game's own function it stands in for (GameFn). Every hook has a BMVR_PROF, tools/check_prof.py says so.
#include <cstdint>

namespace bmvr
{
    extern bool g_PerfLog;
    extern bool g_DeviceLockBias;
    namespace prof
    {
        struct Site
        {
            const char* name;
            int id;  // -1 until registered
        };
        int Register(Site& site);
        // Who the time of this thread goes to from now on (-1 = the game); returns who it was.
        int SwitchOwner(int id, long long now);
        void CountGameCall(int owner);
        long long Now();
        void Add(int id, long long ticks);
        // Idle gaps between top-level d3d9 calls on a thread (sites named
        // "d3d9 ..."): time the thread spent outside d3d9 = engine CPU work
        // or waiting. Gaps >= 0.25 ms are logged per (previous call, next call).
        void GapEnter(int id, long long now);
        void GapLeave(int id, long long now);
        bool IsGapSite(int id);
        // d3d9 device-lock contention (d3d9_multithread.h): kind 0 plain,
        // 1 exclusive, 2 Source frame ownership, +3 = draining in-flight calls.
        void LockWait(int kind, long long ticks, uint32_t ownerTid);
        void LockHold(int kind, long long ticks);
        // DeviceLockBias, once per 1000 Presents: locks by other threads, and how often it was paused for them.
        void NoteLockBias(uint32_t frames, uint32_t foreign, uint32_t pauses);
        void PushSite(int id);
        // Outermost / innermost active BMVR_PROF site of this thread (-1 none)
        // and a site's name.
        void CurrentSites(int& outer, int& inner);
        const char* SiteName(int id);
        void PopSite();
        void Count(int id);
        // Main-thread frame boundary: top-level RenderView enter / leave.
        void FrameRenderViewEnter();
        void FrameRenderViewLeave();

        struct Scope
        {
            int id = -1;
            int owner = -1;
            long long t0 = 0;
            explicit Scope(Site& s)
            {
                if (!g_PerfLog)
                    return;
                id = s.id >= 0 ? s.id : Register(s);
                t0 = Now();
                if (id >= 0)
                {
                    PushSite(id);
                    owner = SwitchOwner(id, t0);
                }
                if (id >= 0 && IsGapSite(id))
                    GapEnter(id, t0);
            }
            ~Scope()
            {
                if (id >= 0)
                {
                    const long long t1 = Now();
                    SwitchOwner(owner, t1);
                    Add(id, t1 - t0);
                    if (IsGapSite(id))
                        GapLeave(id, t1);
                    PopSite();
                }
            }
            Scope(const Scope&) = delete;
            Scope& operator=(const Scope&) = delete;
        };

        // The game's own function behind a hook: its time is not ours.
        struct GameTime
        {
            int owner = -1;
            bool on;
            GameTime() : on(g_PerfLog)
            {
                if (!on)
                    return;
                owner = SwitchOwner(-1, Now());
                CountGameCall(owner);
            }
            ~GameTime()
            {
                if (on)
                    SwitchOwner(owner, Now());
            }
            GameTime(const GameTime&) = delete;
            GameTime& operator=(const GameTime&) = delete;
        };
        // Holds the pointer to it and nothing else (MinHook writes it through a void**).
        template <typename T> struct GameFn;
#define BMVR_GAME_FN(conv)                                                          \
        template <typename R, typename... A> struct GameFn<R(conv*)(A...)>          \
        {                                                                           \
            using Fn = R(conv*)(A...);                                              \
            Fn fn = nullptr;                                                        \
            constexpr GameFn() = default;                                           \
            constexpr GameFn(Fn f) : fn(f) {}                                       \
            operator Fn() const { return fn; }                                      \
            R operator()(A... a) const                                              \
            {                                                                       \
                GameTime time;                                                      \
                return fn(static_cast<A&&>(a)...);                                  \
            }                                                                       \
        };
        BMVR_GAME_FN(__cdecl)
        BMVR_GAME_FN(__thiscall)
        BMVR_GAME_FN(__stdcall)
        BMVR_GAME_FN(__fastcall)
#undef BMVR_GAME_FN
    }
}

#define BMVR_PROF_CAT2(a, b) a##b
#define BMVR_PROF_CAT(a, b) BMVR_PROF_CAT2(a, b)
#define BMVR_PROF(nameLiteral)                                                              \
    static ::bmvr::prof::Site BMVR_PROF_CAT(s_bmvrProfSite_, __LINE__){ nameLiteral, -1 }; \
    ::bmvr::prof::Scope BMVR_PROF_CAT(bmvrProfScope_, __LINE__)(BMVR_PROF_CAT(s_bmvrProfSite_, __LINE__))
#define BMVR_PROF_COUNT(nameLiteral)                                                          \
    do {                                                                                      \
        static ::bmvr::prof::Site s_bmvrProfCount{ nameLiteral, -1 };                         \
        if (::bmvr::g_PerfLog)                                                                \
            ::bmvr::prof::Count(s_bmvrProfCount.id >= 0 ? s_bmvrProfCount.id                  \
                                                        : ::bmvr::prof::Register(s_bmvrProfCount)); \
    } while (0)
