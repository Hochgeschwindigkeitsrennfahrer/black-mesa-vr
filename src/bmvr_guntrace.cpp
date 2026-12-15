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
            DWORD pixels;        // samples that passed, kPending / kNoQuery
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
        struct Frame
        {
            uint32_t index, pairSeq;
            double ms;
            int passes, draws, events, lostDraws, lostEvents;
            Pass pass[kMaxPasses];
            Draw draw[kMaxDraws];
            Ev ev[kMaxEvents];
        };
        struct PendingQuery
        {
            IDirect3DQuery9* q;
            uint32_t frame;
            int pass;
        };

        // Playback thread only.
        std::unique_ptr<Frame> g_Cur;
        std::atomic<DWORD> g_Tid{ 0 };
        bool g_InFrame = false, g_InPass = false;
        int g_Eye = 0;
        uint32_t g_Seq = 0;
        uint32_t g_Index = 0;
        IDirect3DQuery9* g_OpenQuery = nullptr;
        std::vector<IDirect3DQuery9*> g_FreeQueries;
        std::vector<PendingQuery> g_PendingQueries;
        uint32_t g_Checked = 0;          // frames compared so far

        // Shared with the dump.
        std::mutex g_Mutex;
        std::vector<Frame> g_Ring;       // kFrames, slot = index % kFrames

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

        bool EyePixels(const Frame& f, int eye, uint64_t& sum, int& passes)
        {
            sum = 0;
            passes = 0;
            for (int i = 0; i < f.passes; ++i)
            {
                if (f.pass[i].eye != eye)
                    continue;
                ++passes;
                if (f.pass[i].pixels >= kNoQuery)
                    return false;
                sum += f.pass[i].pixels;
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
                if (p.pixels == kPending)
                    std::snprintf(b, sizeof(b), " p%d ?px/%dd", i, draws);
                else if (p.pixels == kNoQuery)
                    std::snprintf(b, sizeof(b), " p%d noquery/%dd", i, draws);
                else
                    std::snprintf(b, sizeof(b), " p%d %lupx/%dd", i, p.pixels, draws);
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

        // A frame whose neighbours are both known: did one eye lose its gun?
        void CheckFrame(uint32_t index)
        {
            static int s_lines;
            Frame *a = RingFrame(index - 1), *f = RingFrame(index), *c = RingFrame(index + 1);
            if (!a || !f || !c)
                return;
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
                const HRESULT hr = g_Index - p.frame < 2 ? S_FALSE : p.q->GetData(&px, sizeof(px), 0);
                if (hr == S_FALSE && g_Index - p.frame < 60)
                {
                    g_PendingQueries[keep++] = p;
                    continue;
                }
                std::lock_guard<std::mutex> lock(g_Mutex);
                if (Frame* f = RingFrame(p.frame))
                    f->pass[p.pass].pixels = hr == S_OK ? px : kNoQuery;
                g_FreeQueries.push_back(p.q);
            }
            g_PendingQueries.resize(keep);
        }

        void WriteFrame(FILE* out, const Frame& f, double nowMs)
        {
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
                    " vs=%p ps=%p t0=%p bone0=(%.2f %.2f %.2f) ndc=(%.3f %.3f %.4f) w=%.2f bh=%08x bad=%u\n",
                    r.seq, p.eye, r.pass, r.prims, r.rt, r.rtW, r.rtH, r.rtSamples, r.rtRetired ? "(retired)" : "",
                    r.ds, r.dsW, r.dsH, r.dsSamples, r.dsRetired ? "(retired)" : "", r.dsPending ? "(pending)" : "",
                    r.vpX, r.vpY, r.vpW, r.vpH, r.minZ, r.maxZ, r.scissor, r.sc[0], r.sc[1], r.sc[2], r.sc[3],
                    r.z, r.zFunc, r.zWrite, r.st, r.stFunc, r.stRef, r.stMask, r.stWriteMask, r.stPass, r.colorWrite,
                    r.cull, r.blend, r.alphaTest, r.clip, r.vs, r.ps, r.tex0, w3[0], w3[1], w3[2],
                    clip[0] * iw, clip[1] * iw, clip[2] * iw, clip[3], r.boneHash, r.badFloats);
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
            g_Seq = 0;
        }
        g_Eye = eye;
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
        p.pixels = kNoQuery;
        g_InPass = true;
        g_OpenQuery = nullptr;
        if (!g_FreeQueries.empty())
        {
            g_OpenQuery = g_FreeQueries.back();
            g_FreeQueries.pop_back();
        }
        else if (g_PendingQueries.size() < 512 && device
            && FAILED(device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &g_OpenQuery)))
            g_OpenQuery = nullptr;
        if (g_OpenQuery)
            g_OpenQuery->Issue(D3DISSUE_BEGIN);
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
        p.seqEnd = g_Seq++;
        if (g_OpenQuery)
        {
            g_OpenQuery->Issue(D3DISSUE_END);
            p.pixels = kPending;
            g_PendingQueries.push_back({ g_OpenQuery, f.index, index });
            g_OpenQuery = nullptr;
        }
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
            return;
        }
        d.seq = g_Seq++;
        d.pass = static_cast<uint8_t>(f.passes - 1);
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
