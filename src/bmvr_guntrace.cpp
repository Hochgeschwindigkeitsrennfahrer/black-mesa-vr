// TEMP guntrace (gun flicker hunt, 2026-12-15): remove before the next release.
#include "bmvr_guntrace.h"
#include "bmvr_flags.h"
#include "game.h"

#include <Windows.h>
#include <d3d9.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bmvr::guntrace
{
    namespace
    {
        constexpr int kMaxProbes = 80;
        constexpr int kWorldFrames = 24, kMaxWorld = 3000, kMaxSuspects = 400;   // suspects per frame
        constexpr int kFrames = 360;     // ~4 s at 90 Hz
        constexpr int kMaxPasses = 16;   // both eyes
        constexpr int kMaxDraws = 96;
        constexpr int kMaxEvents = 192;
        constexpr DWORD kPending = 0xFFFFFFFFu;
        constexpr DWORD kNoQuery = 0xFFFFFFFEu;

        struct Pass
        {
            uint8_t eye, queuedEye, ended, memChecked;
            uint32_t seqBegin, seqEnd;
            char memChanged[kMaxMem + 1];
        };
        struct Ev
        {
            uint32_t seq;
            uint8_t eye;
            const char* what;    // string literal
            const void *a, *b;
            uint32_t v0, v1;
        };
        struct Probe
        {
            uint32_t seq;
            uint8_t eye, kind, samples, pass;
            float v;
            DWORD px;
        };
        struct Frame
        {
            uint32_t index, pairSeq;
            double ms;
            int passes, draws, events, lostDraws, lostEvents;
            Pass pass[kMaxPasses];
            Draw draw[kMaxDraws];
            Ev ev[kMaxEvents];
            int probes;
            Probe probe[kMaxProbes];
        };
        struct WorldFrame
        {
            uint32_t index = 0xFFFFFFFFu;
            int count = 0, lost = 0, suspects = 0;
            std::vector<World> w;
            int consts = 0;
            std::vector<Consts> c;
        };
        struct GlowNote
        {
            double ms;
            int eye;
            float pos[3], size, aspect, dist;
            bool screen;
        };
        struct PendingQuery
        {
            IDirect3DQuery9* q;
            uint32_t frame;
            int kind;   // 0 gun draw, 1 probe, 2 world draw
            int index;
        };

        // Playback thread only.
        std::unique_ptr<Frame> g_Cur;
        std::atomic<DWORD> g_Tid{ 0 };
        bool g_InFrame = false, g_InPass = false;
        int g_Eye = 0;
        uint32_t g_Seq = 0;
        uint32_t g_Index = 0;
        const void* g_EyeDs = nullptr;   // depth of the eye being played back
        bool g_GunDone = false, g_CkptDue = false, g_Probing = false, g_OwnQuery = false;
        int g_PlainDraws = 0, g_GameQueries = 0;
        const void* g_Material = nullptr;
        struct OpenQ { IDirect3DQuery9* q; int kind, index; };
        std::vector<OpenQ> g_Open;
        std::vector<IDirect3DQuery9*> g_FreeQueries;
        std::vector<PendingQuery> g_PendingQueries;
        uint32_t g_Checked = 0;          // frames compared so far

        // Shared with the dump.
        std::mutex g_Mutex;
        std::vector<Frame> g_Ring;       // kFrames, slot = index % kFrames
        WorldFrame g_World[kWorldFrames];   // written by the playback thread only, under g_Mutex when read
        std::mutex g_GlowMutex;
        GlowNote g_Glow[1024];
        uint32_t g_GlowCount = 0;
        std::atomic<int> g_DropFiles{ 0 };
        std::vector<std::pair<const void*, std::vector<uint8_t>>> g_Shaders;   // under g_Mutex

        double NowMs()
        {
            static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
            LARGE_INTEGER c;
            QueryPerformanceCounter(&c);
            return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
        }

        // Caller holds g_Mutex.
        Frame* RingFrame(uint32_t index)
        {
            if (g_Ring.empty())
                return nullptr;
            Frame& f = g_Ring[index % kFrames];
            return f.index == index ? &f : nullptr;
        }

        // Sum of the pass' own draws (the probes are not part of it).
        DWORD PassPixels(const Frame& f, int pass)
        {
            DWORD sum = 0;
            for (int d = 0; d < f.draws; ++d)
            {
                if (f.draw[d].pass != pass)
                    continue;
                if (f.draw[d].px >= kNoQuery)
                    return f.draw[d].px;
                sum += f.draw[d].px;
            }
            return sum;
        }

        bool EyePixels(const Frame& f, int eye, uint64_t& sum, int& passes)
        {
            sum = 0;
            passes = 0;
            for (int i = 0; i < f.passes; ++i)
            {
                if (f.pass[i].eye != eye)
                    continue;
                ++passes;
                const DWORD px = PassPixels(f, i);
                if (px >= kNoQuery)
                    return false;
                sum += px;
            }
            return true;
        }

        std::string PassText(const Frame& f, int eye)
        {
            std::string s;
            char b[96];
            for (int i = 0; i < f.passes; ++i)
            {
                const Pass& p = f.pass[i];
                if (p.eye != eye)
                    continue;
                int draws = 0;
                for (int d = 0; d < f.draws; ++d)
                    draws += f.draw[d].pass == i;
                const DWORD px = PassPixels(f, i);
                if (px == kPending)
                    std::snprintf(b, sizeof(b), " p%d ?px/%dd", i, draws);
                else if (px == kNoQuery)
                    std::snprintf(b, sizeof(b), " p%d noquery/%dd", i, draws);
                else
                    std::snprintf(b, sizeof(b), " p%d %lupx/%dd", i, px, draws);
                s += b;
                if (!p.ended)
                    s += " NOT-ENDED";
                if (p.memChanged[0])
                {
                    s += " MEM-CHANGED:";
                    s += p.memChanged;
                }
            }
            return s;
        }

        const char* KindName(int k)
        {
            static const char* const n[] = { "near", "again", "no-stencil", "z-always", "z-always-no-stencil",
                "no-pixel-shader", "at-depth" };
            return k >= 0 && k <= kAtDepth ? n[k] : "?";
        }

        std::string PxText(DWORD px)
        {
            return px == kPending ? "?" : px == kNoQuery ? "noquery" : std::to_string(px);
        }

        std::string ProbeText(const Frame& f, int eye, bool checkpoints)
        {
            std::string s;
            char b[96];
            for (int i = 0; i < f.probes; ++i)
            {
                const Probe& p = f.probe[i];
                if (p.eye != eye || (p.kind == kNear) != checkpoints)
                    continue;
                if (p.kind == kNear)
                    std::snprintf(b, sizeof(b), " @%u<%.2f:%s", p.seq, p.v, PxText(p.px).c_str());
                else if (p.kind == kAtDepth)
                    std::snprintf(b, sizeof(b), " depth>=%.3f:%s", p.v, PxText(p.px).c_str());
                else
                    std::snprintf(b, sizeof(b), " %s:%s", KindName(p.kind), PxText(p.px).c_str());
                s += b;
            }
            return s;
        }

        // What the probes of a lost pass say, in words.
        std::string Verdict(const Frame& f, int eye, DWORD expected)
        {
            DWORD k[kAtDepth + 1];
            for (DWORD& x : k)
                x = kNoQuery;
            for (int i = 0; i < f.probes; ++i)
                if (f.probe[i].eye == eye && f.probe[i].kind != kNear && f.probe[i].kind != kAtDepth)
                    k[f.probe[i].kind] = f.probe[i].px;
            auto ok = [&](int i) { return k[i] < kNoQuery && k[i] > expected / 4; };
            if (k[kAgain] >= kNoQuery)
                return "no probe result";
            if (ok(kAgain))
                return "the same draw repeated is accepted: the first one ran with other state on the GPU";
            if (ok(kNoStencil))
                return "STENCIL rejects the gun";
            if (ok(kZAlways))
                return "DEPTH rejects the gun (see the near checkpoints for when it appeared)";
            if (ok(kZAlwaysNoSt))
                return "DEPTH and STENCIL both reject the gun";
            if (ok(kNoPs))
                return "the PIXEL SHADER discards the gun";
            return "the GEOMETRY never reaches the screen (vertices, bones, culling, scissor)";
        }

        void WriteDrop(uint32_t index, int eye, const std::string& verdict);

        // Same frame test: the first pass has the gun, the final pass has not.
        void CheckFinalPass(Frame& f)
        {
            static int s_lines;
            for (int eye = 1; eye <= 2; ++eye)
            {
                int first = -1, last = -1;
                for (int i = 0; i < f.passes; ++i)
                    if (f.pass[i].eye == eye)
                    {
                        if (first < 0)
                            first = i;
                        last = i;
                    }
                if (first < 0 || first == last)
                    continue;
                const DWORD a = PassPixels(f, first), b = PassPixels(f, last);
                if (a >= kNoQuery || b >= kNoQuery || a < 20000 || b > a / 4 || s_lines >= 100)
                    continue;
                ++s_lines;
                const std::string v = Verdict(f, eye, a);
                Game::logMsg("guntrace LOST pair #%u eye %d: first pass %lu px, final pass %lu px -> %s", f.pairSeq, eye, a, b, v.c_str());
                Game::logMsg("guntrace LOST pair #%u probes:%s | near checkpoints:%s", f.pairSeq,
                    ProbeText(f, eye, false).c_str(), ProbeText(f, eye, true).c_str());
                WriteDrop(f.index, eye, v);
            }
        }

        // A frame whose neighbours are both known: did one eye lose its gun?
        void CheckFrame(uint32_t index)
        {
            static int s_lines;
            Frame *a = RingFrame(index - 1), *f = RingFrame(index), *c = RingFrame(index + 1);
            if (!a || !f || !c)
                return;
            CheckFinalPass(*f);
            for (int eye = 1; eye <= 2; ++eye)
            {
                uint64_t pa = 0, pf = 0, pc = 0;
                int na = 0, nf = 0, nc = 0;
                const bool known = EyePixels(*a, eye, pa, na) & EyePixels(*f, eye, pf, nf) & EyePixels(*c, eye, pc, nc);
                const bool passes = na == nc && na > 0 && nf != na;
                const bool pixels = known && pa > 20000 && pc > 20000 && pf * 2 < (pa < pc ? pa : pc);
                if ((passes || pixels) && s_lines < 200)
                {
                    ++s_lines;
                    Game::logMsg("guntrace DROP pair #%u eye %d (%s): before%s | here%s | after%s", f->pairSeq, eye,
                        passes ? "pass count" : "pixels", PassText(*a, eye).c_str(), PassText(*f, eye).c_str(),
                        PassText(*c, eye).c_str());
                }
            }
            static int s_mem;
            for (int i = 0; i < f->passes; ++i)
                if (f->pass[i].memChanged[0] && s_mem < 100)
                {
                    ++s_mem;
                    Game::logMsg("guntrace MEM pair #%u eye %d pass %d: queued draw data changed before it was played back (%s)",
                        f->pairSeq, f->pass[i].eye, i, f->pass[i].memChanged);
                }
        }

        void PollQueries()
        {
            size_t keep = 0;
            for (PendingQuery& p : g_PendingQueries)
            {
                DWORD px = 0;
                const HRESULT hr = g_Index - p.frame < 3 ? S_FALSE : p.q->GetData(&px, sizeof(px), 0);
                if (hr == S_FALSE && g_Index - p.frame < 8)
                {
                    g_PendingQueries[keep++] = p;
                    continue;
                }
                std::lock_guard<std::mutex> lock(g_Mutex);
                const DWORD value = hr == S_OK ? px : kNoQuery;
                if (p.kind == 2)
                {
                    WorldFrame& w = g_World[p.frame % kWorldFrames];
                    if (w.index == p.frame && p.index < w.count)
                        w.w[p.index].px = value;
                }
                else if (Frame* f = RingFrame(p.frame))
                {
                    if (p.kind == 0)
                        f->draw[p.index].px = value;
                    else
                        f->probe[p.index].px = value;
                }
                g_FreeQueries.push_back(p.q);
            }
            g_PendingQueries.resize(keep);
        }

        void WriteFrame(FILE* out, const Frame& f, double nowMs)
        {
            std::fprintf(out, "\nprobes #%u L:%s | near:%s\nprobes #%u R:%s | near:%s", f.pairSeq, ProbeText(f, 1, false).c_str(),
                ProbeText(f, 1, true).c_str(), f.pairSeq, ProbeText(f, 2, false).c_str(), ProbeText(f, 2, true).c_str());
            std::fprintf(out, "\n=== pair #%u (frame %u, %+.1f ms) L:%s | R:%s%s\n", f.pairSeq, f.index, f.ms - nowMs,
                PassText(f, 1).c_str(), PassText(f, 2).c_str(), f.lostDraws || f.lostEvents ? " [records full]" : "");
            int d = 0, e = 0;
            const Draw* prev = nullptr;
            while (d < f.draws || e < f.events)
            {
                if (e < f.events && (d >= f.draws || f.ev[e].seq < f.draw[d].seq))
                {
                    const Ev& v = f.ev[e++];
                    std::fprintf(out, "  %4u e%u %s %p %p %u %u\n", v.seq, v.eye, v.what, v.a, v.b, v.v0, v.v1);
                    continue;
                }
                const Draw& r = f.draw[d++];
                const Pass& p = f.pass[r.pass];
                // Where bone 0's matrix puts the model origin in this view.
                const float* m = r.bone0;
                const float w3[4] = { m[3], m[7], m[11], 1.f };
                float clip[4] = {};
                for (int i = 0; i < 4; ++i)
                    for (int k = 0; k < 4; ++k)
                        clip[i] += r.viewProj[i * 4 + k] * w3[k];
                const float iw = std::fabs(clip[3]) > 1e-6f ? 1.f / clip[3] : 0.f;
                std::fprintf(out, "  %4u e%u p%u draw prims=%u rt=%p %ux%u s%u%s ds=%p %ux%u s%u%s%s vp=%u,%u %ux%u z%.3f-%.3f"
                    " sc=%u(%ld,%ld-%ld,%ld) z=%u/f%u/w%u st=%u/f%u/r%u/m%x/wm%x/p%u cw=%x cull=%u blend=%u at=%u clip=%x"
                    " vs=%p ps=%p t0=%p bone0=(%.2f %.2f %.2f) ndc=(%.3f %.3f %.4f) w=%.2f bh=%08x bad=%u px=%s vsh=%08x psh=%08x vb=%p+%u ib=%p dsimg=%p\n",
                    r.seq, p.eye, r.pass, r.prims, r.rt, r.rtW, r.rtH, r.rtSamples, r.rtRetired ? "(retired)" : "",
                    r.ds, r.dsW, r.dsH, r.dsSamples, r.dsRetired ? "(retired)" : "", r.dsPending ? "(pending)" : "",
                    r.vpX, r.vpY, r.vpW, r.vpH, r.minZ, r.maxZ, r.scissor, r.sc[0], r.sc[1], r.sc[2], r.sc[3],
                    r.z, r.zFunc, r.zWrite, r.st, r.stFunc, r.stRef, r.stMask, r.stWriteMask, r.stPass, r.colorWrite,
                    r.cull, r.blend, r.alphaTest, r.clip, r.vs, r.ps, r.tex0, w3[0], w3[1], w3[2],
                    clip[0] * iw, clip[1] * iw, clip[2] * iw, clip[3], r.boneHash, r.badFloats,
                    PxText(r.px).c_str(), r.vsHash, r.psHash, r.vb0, r.vb0Offset, r.ib, r.dsImage);
                if (!prev || std::memcmp(prev->viewProj, r.viewProj, sizeof(r.viewProj)) != 0)
                {
                    std::fprintf(out, "         viewproj");
                    for (float x : r.viewProj)
                        std::fprintf(out, " %.4f", x);
                    std::fprintf(out, "\n");
                }
                prev = &r;
            }
        }
    }

    namespace
    {
        // Caller holds g_Mutex. The lost frame and its neighbours with every depth-writing draw.
        void WriteDrop(uint32_t index, int eye, const std::string& verdict)
        {
            static uint32_t s_lastIndex;
            if (index == s_lastIndex || g_DropFiles.load() >= 25)
                return;
            s_lastIndex = index;
            const int n = ++g_DropFiles;
            auto frames = std::make_shared<std::vector<Frame>>();
            auto world = std::make_shared<std::vector<WorldFrame>>();
            for (uint32_t i = index - 1; i != index + 2; ++i)
            {
                if (const Frame* f = RingFrame(i))
                    frames->push_back(*f);
                if (g_World[i % kWorldFrames].index == i)
                    world->push_back(g_World[i % kWorldFrames]);
            }
            auto glows = std::make_shared<std::vector<GlowNote>>();
            {
                std::lock_guard<std::mutex> lock(g_GlowMutex);
                const uint32_t have = (std::min)(g_GlowCount, 1024u);
                for (uint32_t i = g_GlowCount - have; i != g_GlowCount; ++i)
                    glows->push_back(g_Glow[i % 1024]);
            }
            // Names now: the materials are alive while their map is.
            auto names = std::make_shared<std::vector<std::pair<const void*, std::string>>>();
            for (const WorldFrame& w : *world)
                for (int i = 0; i < w.count; ++i)
                {
                    const void* m = w.w[i].mat;
                    if (std::none_of(names->begin(), names->end(), [m](const auto& x) { return x.first == m; }))
                    {
                        const char* t = MaterialName(m);
                        names->emplace_back(m, t ? t : "?");
                    }
                }
            SYSTEMTIME t;
            GetLocalTime(&t);
            char name[96];
            std::snprintf(name, sizeof(name), "guntrace-lost%02d-%04u%02u%02u-%02u%02u%02u.txt", n, t.wYear, t.wMonth,
                t.wDay, t.wHour, t.wMinute, t.wSecond);
            const std::string path = bmvr::VrFilePath(name);
            auto shaders = std::make_shared<std::vector<std::pair<const void*, std::vector<uint8_t>>>>(g_Shaders);
            std::thread([=] {
                FILE* out = nullptr;
                if (fopen_s(&out, (path + ".consts").c_str(), "w") == 0 && out)
                {
                    for (const WorldFrame& w : *world)
                        for (int n = 0; n < w.consts; ++n)
                        {
                            const Consts& c = w.c[n];
                            std::fprintf(out, "=== frame %u seq %u e%u p%u vs=%p b=%08x\n", w.index, c.seq, c.eye, c.pass, c.vs, c.b);
                            for (int r = 0; r < 256; ++r)
                                std::fprintf(out, "c%d %.9g %.9g %.9g %.9g\n", r, c.c[r][0], c.c[r][1], c.c[r][2], c.c[r][3]);
                            for (int r = 0; r < 16; ++r)
                                std::fprintf(out, "i%d %d %d %d %d\n", r, c.i[r][0], c.i[r][1], c.i[r][2], c.i[r][3]);
                        }
                    for (const auto& s : *shaders)
                    {
                        std::fprintf(out, "=== shader %p ", s.first);
                        for (uint8_t x : s.second)
                            std::fprintf(out, "%02x", x);
                        std::fprintf(out, "\n");
                    }
                    std::fclose(out);
                }
                out = nullptr;
                if (fopen_s(&out, path.c_str(), "w") != 0 || !out)
                    return;
                double at = 0;
                for (const Frame& f : *frames)
                    if (f.index == index)
                        at = f.ms;
                std::fprintf(out, "guntrace lost gun, frame %u eye %d: %s\n", index, eye, verdict.c_str());
                for (const Frame& f : *frames)
                    WriteFrame(out, f, at);
                auto line = [&](const World& w) {
                    const char* nm = "?";
                    for (const auto& x : *names)
                        if (x.first == w.mat)
                            nm = x.second.c_str();
                    std::fprintf(out, "  %4u e%u %s prims=%u z%.4f-%.4f zf=%u cw=%x blend=%u st=%u at=%u s%u%s rt=%p vs=%p ps=%p%s%s\n",
                        w.seq, w.eye, nm, w.prims, w.minZ, w.maxZ, w.zFunc, w.colorWrite, w.blend, w.stencil, w.alphaTest,
                        w.samples,
                        w.route == 1 ? "(1x stand-in)" : w.route == 2 ? "(eye depth, other bound)" : w.route == 3 ? "(dropped)" : "", w.rt, w.vs, w.ps, w.suspect ? " SUSPECT px=" : "", w.suspect ? PxText(w.px).c_str() : "");
                };
                for (const WorldFrame& f : *world)
                {
                    std::fprintf(out, "\n=== depth writers, frame %u%s: %d draws, %d suspects, %d not recorded\n", f.index,
                        f.index == index ? " (LOST)" : "", f.count, f.suspects, f.lost);
                    for (int i = 0; i < f.count; ++i)
                        if (f.w[i].suspect)
                            line(f.w[i]);
                    std::fprintf(out, "  --- all:\n");
                    for (int i = 0; i < f.count; ++i)
                        line(f.w[i]);
                }
                std::fprintf(out, "\n=== glow tests near or large for an eye (ms relative to the lost frame's end)\n");
                for (const GlowNote& g : *glows)
                    if (g.ms > at - 150 && g.ms < at + 50)
                        std::fprintf(out, "  %+.1f e%d pos=(%.1f %.1f %.1f) size=%.3f aspect=%.2f screen=%d dist=%.1f\n", g.ms - at,
                            g.eye, g.pos[0], g.pos[1], g.pos[2], g.size, g.aspect, g.screen ? 1 : 0, g.dist);
                std::fclose(out);
                Game::logMsg("guntrace: lost gun written to %s", path.c_str());
            }).detach();
        }

        bool OpenQueryFor(IDirect3DDevice9* device, int kind, int index)
        {
            IDirect3DQuery9* q = nullptr;
            if (!g_FreeQueries.empty())
            {
                q = g_FreeQueries.back();
                g_FreeQueries.pop_back();
            }
            else if (g_PendingQueries.size() >= 6000 || FAILED(device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &q)) || !q)
                return false;
            g_OwnQuery = true;
            q->Issue(D3DISSUE_BEGIN);
            g_OwnQuery = false;
            g_Open.push_back({ q, kind, index });
            return true;
        }
    }

    bool Probing() { return g_Probing; }
    void SetProbing(bool on) { g_Probing = on; }
    bool EyePassPending(const void* ds) { return InFrame() && !g_Probing && !g_GunDone && ds && ds == g_EyeDs; }
    bool IsFinalPass(const void* ds) { return InPass() && ds && ds == g_EyeDs; }
    void RequestCheckpoint() { g_CkptDue = true; }
    void GunDrawn() { g_GunDone = true; }
    int LastDraw() { return g_Cur ? g_Cur->draws - 1 : -1; }

    void NoteClear(const void* ds, uint32_t flags, float z, uint32_t w, uint32_t h)
    {
        if (!InFrame())
            return;
        if (!g_EyeDs)
            g_EyeDs = ds;   // the first clear after eye-begin is the eye's own
        if (ds != g_EyeDs)
            return;
        Event("  ^ eye depth clear z x 1e6, size w<<16|h", ds, nullptr, static_cast<uint32_t>(z * 1e6f), (w << 16) | h);
        if (flags & D3DCLEAR_ZBUFFER)
            g_CkptDue = true;
    }

    bool CheckpointDue(bool plainDraw)
    {
        if (!plainDraw || g_GameQueries > 0 || (g_Index & 3) == 3)   // every 4th frame runs without checkpoints
            return false;
        if (++g_PlainDraws < 120 && !g_CkptDue)
            return false;
        g_PlainDraws = 0;
        g_CkptDue = false;
        return true;
    }

    bool WantInject()
    {
        static const bool on = [] {
            char v[4] = {};
            return GetEnvironmentVariableA("BMVR_GUNTRACE_TEST", v, sizeof(v)) && v[0] == '1';
        }();
        static uint32_t s_done;
        if (!on || g_Eye != 1 || g_Index % 400 != 200 || s_done == g_Index || g_InPass || g_Cur->draws == 0)
            return false;
        s_done = g_Index;
        return true;
    }

    void QueryBegin(IDirect3DDevice9* device, Kind kind, float v, uint32_t samples)
    {
        Frame& f = *g_Cur;
        if (f.probes >= kMaxProbes)
            return;
        const int i = f.probes;
        if (!OpenQueryFor(device, 1, i))
            return;
        ++f.probes;
        f.probe[i] = Probe{ g_Seq++, static_cast<uint8_t>(g_Eye), kind, static_cast<uint8_t>(samples),
            static_cast<uint8_t>(f.passes ? f.passes - 1 : 0), v, kPending };
    }

    void DrawQueryBegin(IDirect3DDevice9* device, bool world, int index)
    {
        if (index < 0)
            return;
        if (OpenQueryFor(device, world ? 2 : 0, index))
            (world ? g_World[g_Index % kWorldFrames].w[index].px : reinterpret_cast<uint32_t&>(g_Cur->draw[index].px)) = kPending;
    }

    void QueryEnd()
    {
        if (g_Open.empty())
            return;
        const OpenQ o = g_Open.back();
        g_Open.pop_back();
        g_OwnQuery = true;
        o.q->Issue(D3DISSUE_END);
        g_OwnQuery = false;
        g_PendingQueries.push_back({ o.q, g_Index, o.kind, o.index });
    }

    static WorldFrame& CurWorld()
    {
        WorldFrame& f = g_World[g_Index % kWorldFrames];
        if (f.index != g_Index)
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            f.index = g_Index;
            f.count = f.lost = f.suspects = f.consts = 0;
            f.w.resize(kMaxWorld);
            f.c.resize(32);
        }
        return f;
    }

    Consts* AddConsts()
    {
        WorldFrame& f = CurWorld();
        if (f.consts >= static_cast<int>(f.c.size()))
            return nullptr;
        Consts& c = f.c[f.consts++];
        c.seq = g_Seq;   // the draw recorded next
        c.eye = static_cast<uint8_t>(g_Eye);
        c.pass = static_cast<uint8_t>(g_Cur->passes - 1);
        return &c;
    }

    bool ShaderKnown(const void* vs)
    {
        for (const auto& s : g_Shaders)
            if (s.first == vs)
                return true;
        return g_Shaders.size() >= 64;
    }

    void NoteShader(const void* vs, const void* code, uint32_t bytes)
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        const auto* p = static_cast<const uint8_t*>(code);
        g_Shaders.emplace_back(vs, std::vector<uint8_t>(p, p + bytes));
    }

    int AddWorld(World& w)
    {
        WorldFrame& f = CurWorld();
        if (f.count >= kMaxWorld)
        {
            ++f.lost;
            return -1;
        }
        w.seq = g_Seq++;
        w.eye = static_cast<uint8_t>(g_Eye);
        w.mat = g_Material;
        w.px = kNoQuery;
        f.w[f.count] = w;
        const bool count = w.suspect && f.suspects++ < kMaxSuspects;
        ++f.count;
        return count ? f.count - 1 : -1;
    }

    void NoteGameQuery(bool begin)
    {
        if (g_OwnQuery || !InFrame())
            return;
        g_GameQueries = begin ? g_GameQueries + 1 : (std::max)(0, g_GameQueries - 1);
    }

    void NoteMaterial(const void* material)
    {
        if (InFrame())
            g_Material = material;
    }

    void NoteGlow(int eye, const float* pos, float size, float aspect, bool screen, const float* o)
    {
        float d = 0.f;
        for (int i = 0; i < 3; ++i)
            d += (pos[i] - o[i]) * (pos[i] - o[i]);
        d = std::sqrt(d);
        if (!(d < 128.f) && !(screen ? size > 0.3f : size > d * 0.3f))
            return;
        std::lock_guard<std::mutex> lock(g_GlowMutex);
        g_Glow[g_GlowCount++ % 1024] = GlowNote{ NowMs(), eye, { pos[0], pos[1], pos[2] }, size, aspect, d, screen };
    }

    uint32_t Hash(const void* p, uint32_t bytes)
    {
        uint32_t h = 2166136261u;
        const auto* w = static_cast<const unsigned char*>(p);
        for (uint32_t i = 0; i + 4 <= bytes; i += 4)
        {
            uint32_t v;
            std::memcpy(&v, w + i, 4);
            h = (h ^ v) * 16777619u;
            h ^= h >> 15;
        }
        return h;
    }

    bool InFrame() { return g_Tid.load(std::memory_order_relaxed) == GetCurrentThreadId() && g_InFrame; }
    bool InPass() { return g_Tid.load(std::memory_order_relaxed) == GetCurrentThreadId() && g_InPass; }

    void EyeBegin(int eye)
    {
        g_Tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
        if (!g_Cur)
        {
            g_Cur = std::make_unique<Frame>();
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Ring.resize(kFrames);
            for (Frame& f : g_Ring)
                f.index = 0xFFFFFFFFu;
            g_Index = 1;
        }
        if (eye == 1 || !g_InFrame)
        {
            Frame& f = *g_Cur;
            f.index = g_Index;
            f.pairSeq = 0;
            f.passes = f.draws = f.events = f.lostDraws = f.lostEvents = 0;
            f.probes = 0;
            g_Seq = 0;
        }
        g_Eye = eye;
        g_EyeDs = nullptr;
        g_GunDone = g_CkptDue = g_Probing = false;
        g_PlainDraws = g_GameQueries = 0;
        g_InFrame = true;
        g_InPass = false;
        Event("eye-begin", nullptr, nullptr, static_cast<uint32_t>(eye), 0);
    }

    void PassBegin(IDirect3DDevice9* device, int queuedEye)
    {
        if (!InFrame() || g_InPass)
            return;
        Frame& f = *g_Cur;
        if (f.passes >= kMaxPasses)
            return;
        Pass& p = f.pass[f.passes++];
        p = Pass{};
        p.eye = static_cast<uint8_t>(g_Eye);
        p.queuedEye = static_cast<uint8_t>(queuedEye);
        p.seqBegin = g_Seq++;
        g_InPass = true;
        g_CkptDue = true;
    }

    void PassEnd(IDirect3DDevice9*, const MemRef* refs, int count)
    {
        if (!InPass())
            return;
        g_InPass = false;
        Frame& f = *g_Cur;
        const int index = f.passes - 1;
        Pass& p = f.pass[index];
        p.ended = 1;
        if (f.draws > 0 && f.draw[f.draws - 1].pass == index && f.draw[f.draws - 1].ds == g_EyeDs)
            g_GunDone = true;   // a small gun: no probes, but the eye is past its gun
        p.seqEnd = g_Seq++;
        int n = 0;
        for (int i = 0; i < count && i < kMaxMem; ++i)
            if (refs[i].p && Hash(refs[i].p, refs[i].bytes) != refs[i].hash)
                p.memChanged[n++] = refs[i].tag;
        p.memChanged[n] = 0;
    }

    void AddDraw(Draw& d)
    {
        Frame& f = *g_Cur;
        if (f.draws >= kMaxDraws)
        {
            ++f.lostDraws;
            d.seq = 0;
            return;
        }
        d.seq = g_Seq++;
        d.pass = static_cast<uint8_t>(f.passes - 1);
        d.px = kNoQuery;
        f.draw[f.draws++] = d;
    }

    void Event(const char* what, const void* a, const void* b, uint32_t v0, uint32_t v1)
    {
        if (!InFrame())
            return;
        Frame& f = *g_Cur;
        if (f.events >= kMaxEvents)
        {
            ++f.lostEvents;
            return;
        }
        f.ev[f.events++] = Ev{ g_Seq++, static_cast<uint8_t>(g_Eye), what, a, b, v0, v1 };
    }

    void FrameEnd(uint32_t pairSeq)
    {
        if (!InFrame())
            return;
        if (g_InPass)   // the end marker never came: close the query, keep the pass marked
        {
            PassEnd(nullptr, nullptr, 0);
            g_Cur->pass[g_Cur->passes - 1].ended = 0;
        }
        while (!g_Open.empty())
            QueryEnd();
        g_InFrame = false;
        g_Cur->pairSeq = pairSeq;
        g_Cur->ms = NowMs();
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_Ring[g_Index % kFrames] = *g_Cur;
        }
        ++g_Index;
        PollQueries();
        // Compare once the neighbours' counts are in (8 frames later).
        if (g_Index > 12)
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            CheckFrame(g_Index - 9);
        }
        ++g_Checked;
        static DWORD s_next;
        const DWORD now = GetTickCount();
        if (s_next == 0 || static_cast<int>(now - s_next) >= 0)
        {
            s_next = now + 10000;
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (const Frame* f = RingFrame(g_Index - 9))
                Game::logMsg("guntrace (10 s): %u frames traced, sample pair #%u L:%s | R:%s", g_Checked, f->pairSeq,
                    PassText(*f, 1).c_str(), PassText(*f, 2).c_str());
            if (const Frame* f = RingFrame(g_Index - 9))
            {
                const WorldFrame& w = g_World[f->index % kWorldFrames];
                Game::logMsg("guntrace (10 s) probes L:%s | near:%s | depth writers %d, suspects %d", ProbeText(*f, 1, false).c_str(),
                    ProbeText(*f, 1, true).c_str(), w.count, w.suspects);
            }
            g_Checked = 0;
        }
    }

    void Dump(int mark)
    {
        auto copy = std::make_shared<std::vector<Frame>>();
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (g_Ring.empty())
            {
                Game::logMsg("guntrace: nothing recorded (multicore off?)");
                return;
            }
            *copy = g_Ring;
        }
        SYSTEMTIME t;
        GetLocalTime(&t);
        char name[96];
        std::snprintf(name, sizeof(name), "guntrace-mark%d-%04u%02u%02u-%02u%02u%02u.txt", mark, t.wYear, t.wMonth, t.wDay,
            t.wHour, t.wMinute, t.wSecond);
        const std::string path = bmvr::VrFilePath(name);
        const double now = NowMs();
        std::thread([copy, path, now, mark] {
            FILE* out = nullptr;
            if (fopen_s(&out, path.c_str(), "w") != 0 || !out)
            {
                Game::logMsg("guntrace: cannot write %s", path.c_str());
                return;
            }
            std::vector<const Frame*> order;
            for (const Frame& f : *copy)
                if (f.index != 0xFFFFFFFFu)
                    order.push_back(&f);
            std::sort(order.begin(), order.end(), [](const Frame* a, const Frame* b) { return a->index < b->index; });
            std::fprintf(out, "guntrace mark %d: %u frames. px = samples accepted, d = draws. Pair #N = pubtrace img=#N.\n",
                mark, static_cast<unsigned>(order.size()));
            for (const Frame* f : order)
                std::fprintf(out, "#%u %+.1f L:%s | R:%s\n", f->pairSeq, f->ms - now, PassText(*f, 1).c_str(), PassText(*f, 2).c_str());
            for (const Frame* f : order)
                WriteFrame(out, *f, now);
            std::fclose(out);
            Game::logMsg("guntrace: mark %d written to %s", mark, path.c_str());
        }).detach();
    }
}
