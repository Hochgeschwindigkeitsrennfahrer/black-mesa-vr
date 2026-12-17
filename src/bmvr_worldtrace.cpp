// TEMP worldtrace (world flicker hunt, 2026-12-16): remove before the next release.
#include "bmvr_worldtrace.h"
#include "bmvr_flags.h"
#include "game.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace bmvr::worldtrace
{
    bool g_On = false;   // costs CPU per draw; switch on (Debug tab) to hunt a flicker

    namespace
    {
        constexpr uint32_t kFrames = 16;        // ring; a frame's lines are written kLag frames later
        constexpr uint32_t kLag = 8;
        constexpr uint32_t kSeqBits = 14;       // draws per frame
        constexpr uint32_t kMaxDraws = (1u << kSeqBits) - 1;
        constexpr int kMaxViews = 48;
        constexpr int kMaxLinesPerFrame = 150;
        constexpr uint32_t kHistory = 450;      // frames of draw changes kept for a LOG MARK (~5 s)
        constexpr long long kMaxBytes = 40ll * 1024 * 1024;

        struct Rec
        {
            uint64_t key;
            uint32_t prims, start;
            uint16_t mat, rtW, rtH;
            uint8_t eye, dynamic;
            uint32_t vs, ps, vb, fmt;   // why two keys of one material differ
        };
        struct View   // one run of draws with the same eye position constant
        {
            float pos[3], sx, sy;
            uint16_t rtW, rtH, firstMat;
            uint8_t eye;
            uint32_t draws, prims;
        };
        struct Sum
        {
            uint64_t key;
            uint32_t count, prims, first;   // first = index of the first Rec
        };
        struct Frame
        {
            uint32_t index = 0, publishId = 0;
            double ms = 0.0;
            std::vector<Rec> recs;
            std::vector<View> views;
            std::vector<Sum> sums[2];
        };

        std::mutex g_Mutex;                 // ring contents, names, lines
        Frame g_Ring[kFrames];
        uint32_t g_Index = 1;               // frame being recorded
        // The ring, g_Mat and the name maps are filled without a lock, so only by the
        // thread that began the eye. The game's new menu draws with its own D3D9
        // device on another thread: two threads growing recs freed the same buffer
        // twice and hung the game in the heap at the end of a load (2026-12-17).
        std::atomic<int> g_Eye{ 0 };
        std::atomic<DWORD> g_Owner{ 0 };
        std::atomic<uint32_t> g_Foreign{ 0 };        // draws from other threads, ignored
        std::atomic<uint32_t> g_ForeignBinds{ 0 };   // material binds from other threads, ignored
        bool OwnThread() { return g_Owner.load(std::memory_order_relaxed) == GetCurrentThreadId(); }
        uint16_t g_Mat = 0;
        std::vector<std::string> g_Names{ "(none)" };
        std::unordered_map<std::string, uint16_t> g_NameIds;
        std::unordered_map<const char*, uint16_t> g_ByPointer;   // playback thread

        // Things that change for one frame all the time (particles, sprites, rotating
        // buffers) would bury the rare ones: a material + target over the limit
        // in 10 s goes quiet for the next 10 s and is only counted.
        constexpr uint32_t kNoisy = 40;
        struct Noise { uint32_t now = 0, last = 0; };
        std::unordered_map<uint64_t, Noise> g_Noise;
        bool Quiet(const Rec& r, int kind)
        {
            Noise& n = g_Noise[(uint64_t(r.mat) << 34) | (uint64_t(r.rtW) << 18) | (uint64_t(r.rtH) << 2) | uint32_t(kind)];
            ++n.now;
            return n.now > kNoisy || n.last > kNoisy;
        }

        struct Line { uint32_t frame; std::string text; };
        std::deque<Line> g_Lines;
        std::deque<Line> g_History;         // finished text, written out at a LOG MARK
        bool g_MarkDue = false;
        struct PipeNote { uint32_t tag; double ms; };
        std::vector<PipeNote> g_Pipes;      // written out when their frame is complete
        std::FILE* g_File = nullptr;
        bool g_FileFailed = false;
        long long g_Bytes = 0;
        // Totals since the last summary in bmvr_log.txt.
        uint32_t g_SumFrames = 0, g_SumBlips = 0, g_SumSkips = 0, g_SumWaits = 0, g_SumViews = 0;
        double g_SumWaitMs = 0.0, g_SumSince = 0.0;

        // ---- full recorder (see the header) ----
        // Draws repeat nearly unchanged from frame to frame: each distinct draw is
        // stored once and a frame is a list of 4-byte ids (32-bit game: no room for more).
        #pragma pack(push, 4)
        struct Desc                         // file format, 112 bytes
        {
            uint16_t mat, rtW, rtH, dsW, dsH;
            uint8_t eye, flags;             // flags: 1 dynamic ib, 2 event, 4 model matrix = identity
            uint32_t fmt, vs, ps, vb, ib, start, prims;
            int32_t base;
            uint32_t ds, state, stencil, tex[8], texRest;
            uint32_t pad[5];
        };
        struct RecView                      // file format, 100 bytes: from draw `first` on
        {
            uint32_t first;
            float pos[3], viewProj[16], clip[4];
            uint32_t eye;
        };
        #pragma pack(pop)
        static_assert(sizeof(Desc) == 112 && sizeof(RecView) == 100);
        struct RecFrame
        {
            uint32_t index = 0, publishId = 0;
            double ms = 0.0;
            std::vector<uint32_t> ids;
            std::vector<RecView> views;
        };
        constexpr size_t kMaxDescs = 200000;    // ~22 MB + index; then start over
        constexpr size_t kMaxRecViews = 96;
        RecFrame g_Rec[kHistory];
        std::vector<Desc> g_Descs;
        std::unordered_map<uint64_t, uint32_t> g_DescIds;
        uint32_t g_RecResets = 0;
        int g_MarkNo = 0;

        uint64_t Mix(uint64_t h, uint64_t v);

        void RecAdd(const Desc& d)          // owner thread
        {
            RecFrame& f = g_Rec[g_Index % kHistory];
            if (f.ids.size() >= kMaxDraws)
                return;
            uint64_t w[sizeof(Desc) / 8];
            std::memcpy(w, &d, sizeof(w));
            uint64_t h = 0x51ull;
            for (const uint64_t v : w)
                h = Mix(h, v);
            const auto it = g_DescIds.find(h);
            uint32_t id;
            if (it != g_DescIds.end())
                id = it->second;
            else
            {
                if (g_Descs.size() >= kMaxDescs)
                {
                    g_Descs.clear();
                    g_DescIds.clear();
                    for (RecFrame& r : g_Rec)
                    {
                        r.index = 0;
                        r.ids.clear();
                        r.views.clear();
                    }
                    ++g_RecResets;
                }
                id = static_cast<uint32_t>(g_Descs.size());
                g_Descs.push_back(d);
                g_DescIds.emplace(h, id);
            }
            f.ids.push_back(id);
        }

        void RecDump()                      // owner thread, caller holds g_Mutex
        {
            SYSTEMTIME t;
            GetLocalTime(&t);
            wchar_t name[96];
            _snwprintf_s(name, _TRUNCATE, L"\\VR\\worldrec-%04d%02d%02d-%02d%02d%02d-m%d.bin", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, g_MarkNo);
            wchar_t exe[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            std::wstring path(exe);
            path.erase(path.find_last_of(L"\\/"));
            path += name;
            std::FILE* o = _wfopen(path.c_str(), L"wb");
            if (!o)
            {
                Game::logMsg("worldrec: CANNOT write VR%ls", name + 3);
                return;
            }
            const double t0 = []{ LARGE_INTEGER c, q; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&q); return double(c.QuadPart) * 1000.0 / double(q.QuadPart); }();
            auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, o); };
            std::vector<const RecFrame*> fr;
            for (const RecFrame& r : g_Rec)
                if (r.index && r.index <= g_Index)
                    fr.push_back(&r);
            std::sort(fr.begin(), fr.end(), [](const RecFrame* a, const RecFrame* b) { return a->index < b->index; });
            std::fwrite("BMWREC1\0", 8, 1, o);
            u32(static_cast<uint32_t>(g_Names.size()));
            u32(static_cast<uint32_t>(g_Descs.size()));
            u32(static_cast<uint32_t>(fr.size()));
            u32(static_cast<uint32_t>(g_MarkNo));
            for (const std::string& n : g_Names)
            {
                u32(static_cast<uint32_t>(n.size()));
                std::fwrite(n.data(), 1, n.size(), o);
            }
            std::fwrite(g_Descs.data(), sizeof(Desc), g_Descs.size(), o);
            for (const RecFrame* r : fr)
            {
                u32(r->index);
                u32(r->publishId);
                std::fwrite(&r->ms, 8, 1, o);
                u32(static_cast<uint32_t>(r->ids.size()));
                u32(static_cast<uint32_t>(r->views.size()));
                std::fwrite(r->ids.data(), 4, r->ids.size(), o);
                std::fwrite(r->views.data(), sizeof(RecView), r->views.size(), o);
            }
            const bool bad = std::ferror(o) != 0;
            const long size = std::ftell(o);
            const bool closed = std::fclose(o) == 0;
            LARGE_INTEGER c, q;
            QueryPerformanceCounter(&c);
            QueryPerformanceFrequency(&q);
            Game::logMsg("worldrec: %s VR%ls, %zu frames, %zu distinct draws, %.1f MB, %.0f ms, table resets %u",
                bad || !closed ? "WRITE ERROR" : "wrote", name + 3, fr.size(), g_Descs.size(), double(size) / 1048576.0,
                double(c.QuadPart) * 1000.0 / double(q.QuadPart) - t0, g_RecResets);
        }

        double NowMs()
        {
            static const double s_freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }();
            LARGE_INTEGER c;
            QueryPerformanceCounter(&c);
            return double(c.QuadPart) * 1000.0 / s_freq;
        }

        uint64_t Mix(uint64_t h, uint64_t v)
        {
            h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
            h *= 0xFF51AFD7ED558CCDull;
            return h ^ (h >> 32);
        }

        // Caller holds g_Mutex (all below).
        uint16_t Intern(const char* name)
        {
            const auto it = g_NameIds.find(name);
            if (it != g_NameIds.end())
                return it->second;
            if (g_Names.size() >= 65000)
                return 0;
            const uint16_t id = static_cast<uint16_t>(g_Names.size());
            g_Names.push_back(name);
            g_NameIds.emplace(name, id);
            return id;
        }

        void Add(uint32_t frame, const char* fmt, ...)
        {
            char b[512];
            va_list va;
            va_start(va, fmt);
            std::vsnprintf(b, sizeof(b), fmt, va);
            va_end(va);
            g_Lines.push_back({ frame, b });
        }

        void Summarise(Frame& f)
        {
            for (int e = 0; e < 2; ++e)
            {
                std::vector<Sum>& out = f.sums[e];
                out.clear();
                for (uint32_t i = 0; i < f.recs.size(); ++i)
                    if (f.recs[i].eye == e + 1)
                        out.push_back({ f.recs[i].key, 1, f.recs[i].prims, i });
                std::sort(out.begin(), out.end(), [](const Sum& a, const Sum& b) { return a.key != b.key ? a.key < b.key : a.first < b.first; });
                size_t n = 0;
                for (size_t i = 0; i < out.size(); ++i)
                {
                    if (n && out[n - 1].key == out[i].key)
                    {
                        ++out[n - 1].count;
                        out[n - 1].prims += out[i].prims;
                    }
                    else
                        out[n++] = out[i];
                }
                out.resize(n);
            }
        }

        const Sum* Find(const std::vector<Sum>& v, uint64_t key)
        {
            const auto it = std::lower_bound(v.begin(), v.end(), key, [](const Sum& s, uint64_t k) { return s.key < k; });
            return it != v.end() && it->key == key ? &*it : nullptr;
        }

        void Describe(const Frame& f, const Frame& src, const Sum& s, const char* what, uint32_t na, uint32_t nb, uint32_t nc,
            uint32_t pa, uint32_t pb, uint32_t pc)
        {
            const Rec& r = src.recs[s.first];
            Add(f.index, "e%d %-7s %s | rt %ux%u #%u | draws %u/%u/%u prims %u/%u/%u start %u%s vs %x ps %x vb %x fmt %u", r.eye, what,
                g_Names[r.mat].c_str(), r.rtW, r.rtH, s.first, na, nb, nc, pa, pb, pc, r.start, r.dynamic ? " dyn" : "",
                r.vs, r.ps, r.vb, r.fmt);
        }

        // Steady around frame b (kBefore frames before, kAfter after): the same
        // number of draws with this key. Draws that come and go every other
        // frame (seen at the dam) are not the bug.
        constexpr uint32_t kBefore = 4, kAfter = 2;
        bool Steady(uint32_t b, int e, uint64_t key, uint32_t count)
        {
            for (uint32_t i = b - kBefore; i <= b + kAfter; ++i)
            {
                if (i == b)
                    continue;
                const Frame& f = g_Ring[i % kFrames];
                const Sum* s = f.index == i ? Find(f.sums[e], key) : nullptr;
                if (f.index != i || (s ? s->count : 0) != count)
                    return false;
            }
            return true;
        }

        // b against its neighbours: what is different in b only.
        void Compare(const Frame& a, const Frame& b, const Frame& c)
        {
            int lines = 0, more = 0;
            auto room = [&] { return lines < kMaxLinesPerFrame ? (++lines, true) : (++more, false); };
            for (int e = 0; e < 2; ++e)
            {
                if (a.sums[e].empty() || c.sums[e].empty())
                    continue;
                for (const Sum& sa : a.sums[e])
                {
                    const Sum* sc = Find(c.sums[e], sa.key);
                    if (!sc || sc->count != sa.count)
                        continue;
                    const Sum* quick = Find(b.sums[e], sa.key);
                    if (quick && quick->count == sa.count && quick->prims == sa.prims)
                        continue;
                    if (!Steady(b.index, e, sa.key, sa.count))
                        continue;
                    const Sum* sb = Find(b.sums[e], sa.key);
                    const uint32_t nb = sb ? sb->count : 0, pb = sb ? sb->prims : 0;
                    if (nb < sa.count)
                    {
                        if (!Quiet(a.recs[sa.first], 0) && room())
                            Describe(b, a, sa, "MISSING", sa.count, nb, sc->count, sa.prims, pb, sc->prims);
                    }
                    else if (nb == sa.count)
                    {
                        const double hi = (std::max)(sa.prims, sc->prims), lo = (std::min)(sa.prims, sc->prims);
                        if (hi >= 50 && hi - lo <= hi * 0.03 && (pb < lo * 0.85 || pb > hi * 1.15)
                            && !Quiet(b.recs[sb->first], 1) && room())
                            Describe(b, b, *sb, "SIZE", sa.count, nb, sc->count, sa.prims, pb, sc->prims);
                    }
                }
                for (const Sum& sb : b.sums[e])
                {
                    const Sum* sa = Find(a.sums[e], sb.key);
                    const Sum* sc = Find(c.sums[e], sb.key);
                    const uint32_t na = sa ? sa->count : 0, nc = sc ? sc->count : 0;
                    if (na == nc && sb.count > na && Steady(b.index, e, sb.key, na) && !Quiet(b.recs[sb.first], 2) && room())
                        Describe(b, b, sb, "EXTRA", na, sb.count, nc, sa ? sa->prims : 0, sb.prims, sc ? sc->prims : 0);
                }
            }
            if (more)
                Add(b.index, "... %d more", more);
            if (lines)
                ++g_SumBlips;

            // Views: same list in a and c, b differs.
            auto same = [](const View& x, const View& y) { return x.eye == y.eye && x.rtW == y.rtW && x.rtH == y.rtH && x.firstMat == y.firstMat; };
            bool listAc = a.views.size() == c.views.size();
            for (size_t i = 0; listAc && i < a.views.size(); ++i)
                listAc = same(a.views[i], c.views[i]);
            if (!listAc)
                return;
            bool listB = a.views.size() == b.views.size();
            for (size_t i = 0; listB && i < a.views.size(); ++i)
                listB = same(a.views[i], b.views[i]);
            if (!listB)
            {
                ++g_SumViews;
                for (const Frame* f : { &a, &b })
                {
                    std::string s;
                    char t[160];
                    for (const View& v : f->views)
                    {
                        std::snprintf(t, sizeof(t), " [e%d %ux%u (%.0f %.0f %.0f) %ud]", v.eye, v.rtW, v.rtH, v.pos[0], v.pos[1], v.pos[2], v.draws);
                        if (s.size() < 380)
                            s += t;
                    }
                    Add(b.index, "VIEWLIST %s %zu:%s", f == &a ? "before" : "here  ", f->views.size(), s.c_str());
                }
                return;
            }
            bool counted = false;
            for (size_t i = 0; i < a.views.size(); ++i)
            {
                const View &va = a.views[i], &vb = b.views[i], &vc = c.views[i];
                float dac = 0.f, db = 0.f;
                for (int k = 0; k < 3; ++k)
                {
                    dac += (va.pos[k] - vc.pos[k]) * (va.pos[k] - vc.pos[k]);
                    const float m = (va.pos[k] + vc.pos[k]) * 0.5f - vb.pos[k];
                    db += m * m;
                }
                dac = std::sqrt(dac);
                db = std::sqrt(db);
                const bool jump = db > 0.25f + 2.f * dac;
                auto scale = [](float x, float y, float z) { return std::fabs(x - z) <= 0.002f * std::fabs(x) && std::fabs(y - x) > 0.005f * std::fabs(x); };
                const bool proj = scale(va.sx, vb.sx, vc.sx) || scale(va.sy, vb.sy, vc.sy);
                if (!jump && !proj)
                    continue;
                counted = true;
                Add(b.index, "e%d %s view %zu rt %ux%u %s | pos (%.2f %.2f %.2f) / (%.2f %.2f %.2f) / (%.2f %.2f %.2f) | scale %.4f %.4f / %.4f %.4f / %.4f %.4f",
                    vb.eye, jump ? "VIEWJUMP" : "PROJ", i, vb.rtW, vb.rtH, g_Names[vb.firstMat].c_str(),
                    va.pos[0], va.pos[1], va.pos[2], vb.pos[0], vb.pos[1], vb.pos[2], vc.pos[0], vc.pos[1], vc.pos[2],
                    va.sx, va.sy, vb.sx, vb.sy, vc.sx, vc.sy);
            }
            if (counted)
                ++g_SumViews;
        }

        void Write(const std::string& text)
        {
            if (!g_File && !g_FileFailed)
            {
                SYSTEMTIME t;
                GetLocalTime(&t);
                wchar_t name[96];
                _snwprintf_s(name, _TRUNCATE, L"\\VR\\worldtrace-%04d%02d%02d-%02d%02d%02d.txt", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
                wchar_t exe[MAX_PATH] = {};   // VR\\ sits next to bms.exe
                GetModuleFileNameW(nullptr, exe, MAX_PATH);
                std::wstring path(exe);
                path.erase(path.find_last_of(L"\\/"));
                path += name;
                g_File = _wfopen(path.c_str(), L"wb");
                g_FileFailed = g_File == nullptr;
                Game::logMsg("worldtrace: %s VR%ls", g_File ? "writing" : "CANNOT write", name + 3);
                if (g_File)
                    std::fputs("# f<publish id = capture file name> <trace frame> <local time>: draws before/here/after\n", g_File);
            }
            if (!g_File || g_Bytes > kMaxBytes)
                return;
            std::fputs(text.c_str(), g_File);
            std::fflush(g_File);
            g_Bytes += static_cast<long long>(text.size());
            if (g_Bytes > kMaxBytes)
                std::fputs("# size limit reached\n", g_File);
        }

        void FlushLines(uint32_t upTo)
        {
            std::string out;
            char head[64];
            SYSTEMTIME t;
            GetLocalTime(&t);
            // Lines of one frame come from two threads: keep them in frame order.
            std::stable_sort(g_Lines.begin(), g_Lines.end(), [](const Line& a, const Line& b) { return a.frame < b.frame; });
            while (!g_Lines.empty() && g_Lines.front().frame <= upTo)
            {
                const Line& l = g_Lines.front();
                const Frame& f = g_Ring[l.frame % kFrames];
                std::snprintf(head, sizeof(head), "f%u %u %02d:%02d:%02d ", f.index == l.frame ? f.publishId : 0, l.frame, t.wHour, t.wMinute, t.wSecond);
                const std::string text = head + l.text + "\n";
                const bool mark = l.text.find("LOG MARK") != std::string::npos;
                // Skipped / late pipelines go out at once, draw changes only with a mark.
                if (mark || l.text.find("PIPELINE") != std::string::npos)
                    out += text;
                g_History.push_back({ l.frame, text });
                g_MarkDue = g_MarkDue || mark;
                g_Lines.pop_front();
            }
            while (!g_History.empty() && g_History.front().frame + kHistory < upTo)
                g_History.pop_front();
            if (g_MarkDue)
            {
                g_MarkDue = false;
                RecDump();
                out += "---- the last frames before the mark ----\n";
                for (const Line& l : g_History)
                    out += l.text;
                out += "---- end ----\n";
            }
            if (!out.empty())
                Write(out);
        }
    }

    bool InFrame()
    {
        if (!g_On || g_Eye.load(std::memory_order_acquire) == 0)
            return false;
        if (OwnThread())
            return true;
        if (g_Foreign.fetch_add(1, std::memory_order_relaxed) == 0)
            Game::logMsg("worldtrace: ignoring draws from another thread (tid=%lu) during an eye", GetCurrentThreadId());
        return false;
    }

    void EyeBegin(int eye)
    {
        g_Owner.store(GetCurrentThreadId(), std::memory_order_relaxed);
        g_Eye.store(g_On ? eye : 0, std::memory_order_release);
    }

    void NoteMaterial(const char* name)
    {
        if (!g_On || g_Eye.load(std::memory_order_acquire) == 0)
            return;
        if (!OwnThread())
        {
            g_ForeignBinds.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (!name || !*name)
        {
            g_Mat = 0;
            return;
        }
        // Names live at fixed addresses, but an address is reused after a map change.
        const auto it = g_ByPointer.find(name);
        if (it != g_ByPointer.end() && g_Names[it->second] == name)
        {
            g_Mat = it->second;
            return;
        }
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_Mat = Intern(name);
        g_ByPointer[name] = g_Mat;
    }

    uint32_t Draw(const DrawIn& d)
    {
        Frame& f = g_Ring[g_Index % kFrames];
        if (f.recs.size() >= kMaxDraws)
            return 0;
        Rec r{};
        r.eye = static_cast<uint8_t>(g_Eye);
        r.mat = g_Mat;
        r.rtW = static_cast<uint16_t>(d.rtW);
        r.rtH = static_cast<uint16_t>(d.rtH);
        r.prims = d.prims;
        r.start = d.start;
        r.dynamic = d.ib == nullptr;
        r.vs = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(d.vs));
        r.ps = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(d.ps));
        r.vb = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(d.vb));
        r.fmt = d.rtFormat;
        uint64_t h = Mix(0x1234567ull, (uint64_t(d.rtW) << 40) | (uint64_t(d.rtH) << 16) | g_Mat);
        h = Mix(h, d.rtFormat);
        h = Mix(h, reinterpret_cast<uintptr_t>(d.vs));
        h = Mix(h, reinterpret_cast<uintptr_t>(d.ps));
        h = Mix(h, reinterpret_cast<uintptr_t>(d.vb));
        if (d.ib)
        {
            h = Mix(h, reinterpret_cast<uintptr_t>(d.ib));
            h = Mix(h, (uint64_t(d.start) << 32) | d.prims);
            h = Mix(h, static_cast<uint32_t>(d.base));
        }
        r.key = h;
        f.recs.push_back(r);

        {   // full recorder
            static const float kIdentity[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
            Desc q{};
            q.mat = r.mat;
            q.rtW = r.rtW;
            q.rtH = r.rtH;
            q.dsW = static_cast<uint16_t>(d.dsW);
            q.dsH = static_cast<uint16_t>(d.dsH);
            q.eye = r.eye;
            q.flags = static_cast<uint8_t>((d.ib ? 0 : 1)
                | (d.c && std::memcmp(d.c + 58 * 4, kIdentity, sizeof(kIdentity)) == 0 ? 4 : 0));   // c58..c60 = cModel[0]
            q.fmt = d.rtFormat;
            q.vs = r.vs;
            q.ps = r.ps;
            q.vb = r.vb;
            q.ib = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(d.ib));
            q.prims = d.prims;
            if (d.ib)   // a rotating buffer's offsets are new every frame
            {
                q.start = d.start;
                q.base = d.base;
            }
            q.ds = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(d.ds));
            q.state = d.state;
            q.stencil = d.stencil;
            std::memcpy(q.tex, d.tex, sizeof(q.tex));
            q.texRest = d.texRest;
            RecAdd(q);
            RecFrame& rf = g_Rec[g_Index % kHistory];
            if (d.c && g_Mat != 0 && rf.views.size() < kMaxRecViews)
            {
                RecView v{};
                std::memcpy(v.pos, d.c + 2 * 4, sizeof(v.pos));
                std::memcpy(v.viewProj, d.c + 8 * 4, sizeof(v.viewProj));
                if (d.clip)
                    std::memcpy(v.clip, d.clip, sizeof(v.clip));
                v.eye = r.eye;
                if (rf.views.empty() || std::memcmp(&rf.views.back().pos, &v.pos, sizeof(RecView) - 4) != 0)
                {
                    v.first = static_cast<uint32_t>(rf.ids.size() - 1);
                    rf.views.push_back(v);
                }
            }
        }

        if (d.c && g_Mat != 0)
        {
            const float* p = d.c + 2 * 4;   // c2 = eye position
            if (std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]))
            {
                View* v = f.views.empty() ? nullptr : &f.views.back();
                const bool sameView = v && v->eye == r.eye && v->rtW == r.rtW && v->rtH == r.rtH
                    && v->pos[0] == p[0] && v->pos[1] == p[1] && v->pos[2] == p[2];
                if (!sameView && f.views.size() < kMaxViews)
                {
                    View n{};
                    std::memcpy(n.pos, p, sizeof(n.pos));
                    const float *x = d.c + 8 * 4, *y = d.c + 9 * 4;   // c8/c9: view-projection, length = projection scale
                    n.sx = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
                    n.sy = std::sqrt(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
                    n.rtW = r.rtW;
                    n.rtH = r.rtH;
                    n.eye = r.eye;
                    n.firstMat = r.mat;
                    f.views.push_back(n);
                    v = &f.views.back();
                }
                if (v)
                {
                    ++v->draws;
                    v->prims += r.prims;
                }
            }
        }
        return ((g_Index & ((1u << (32 - kSeqBits)) - 1)) << kSeqBits) | static_cast<uint32_t>(f.recs.size());
    }

    void Event(const char* what, uint32_t a, uint32_t b, uint32_t c)
    {
        if (!InFrame())
            return;
        Frame& f = g_Ring[g_Index % kFrames];
        if (f.recs.size() >= kMaxDraws)
            return;
        static std::unordered_map<const char*, uint16_t> s_ids;
        auto it = s_ids.find(what);
        if (it == s_ids.end())
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            it = s_ids.emplace(what, Intern(what)).first;
        }
        Rec r{};
        r.eye = static_cast<uint8_t>(g_Eye);
        r.mat = it->second;
        r.rtW = static_cast<uint16_t>(a);
        r.rtH = static_cast<uint16_t>(b);
        r.start = c;
        r.key = Mix(Mix(Mix(0x7777ull, it->second), (uint64_t(a) << 32) | b), c);
        f.recs.push_back(r);
        Desc q{};
        q.mat = r.mat;
        q.eye = r.eye;
        q.flags = 2;
        q.vs = a;
        q.ps = b;
        q.start = c;
        RecAdd(q);
    }

    static void ResolvePipe(uint32_t tag, double waitedMs);

    uint32_t FrameEnd()
    {
        const bool was = g_Eye != 0;
        g_Eye = 0;
        if (!g_On || !was)
            return 0;
        std::lock_guard<std::mutex> lock(g_Mutex);
        const uint32_t n = g_Index;
        Frame& f = g_Ring[n % kFrames];
        f.index = n;
        f.ms = NowMs();
        Summarise(f);
        g_Rec[n % kHistory].index = n;
        g_Rec[n % kHistory].ms = f.ms;
        ++g_SumFrames;
        if (n > kBefore + kAfter)
        {
            const uint32_t m = n - kAfter;   // the frame under test
            const Frame &a = g_Ring[(m - 1) % kFrames], &b = g_Ring[m % kFrames], &c = g_Ring[(m + 1) % kFrames];
            if (a.index == m - 1 && b.index == m && c.index == m + 1)
                Compare(a, b, c);
        }
        size_t keep = 0;
        for (const PipeNote& p : g_Pipes)
            if (p.tag && (p.tag >> kSeqBits) == ((n + 1) & ((1u << (32 - kSeqBits)) - 1)))
                g_Pipes[keep++] = p;   // cannot happen before that frame starts; be safe
            else
                ResolvePipe(p.tag, p.ms);
        g_Pipes.resize(keep);
        if (n > kLag)
            FlushLines(n - kLag);
        if (g_SumSince == 0.0)
            g_SumSince = f.ms;
        if (f.ms - g_SumSince >= 10000.0)
        {
            if (g_File)
                std::fflush(g_File);
            Game::logMsg("worldtrace (10 s): %u frames, %u with one-frame draw changes, %u with view changes, pipelines skipped %u, waited %u (%.1f ms), draws now %zu, ignored from other threads: %u draws, %u binds",
                g_SumFrames, g_SumBlips, g_SumViews, g_SumSkips, g_SumWaits, g_SumWaitMs, f.recs.size(), g_Foreign.load(std::memory_order_relaxed), g_ForeignBinds.load(std::memory_order_relaxed));
            uint32_t quiet = 0;
            for (auto it = g_Noise.begin(); it != g_Noise.end();)
            {
                static const char* const kKind[] = { "missing", "size", "extra" };
                Noise& z = it->second;
                if (z.now > kNoisy)
                {
                    if (z.last <= kNoisy)
                        Add(n, "(quiet now: %s %s, rt %ux%u, %u in 10 s)", g_Names[it->first >> 34].c_str(), kKind[it->first & 3],
                            unsigned(it->first >> 18) & 0xFFFFu, unsigned(it->first >> 2) & 0xFFFFu, z.now);
                    ++quiet;
                }
                z.last = z.now;
                z.now = 0;
                it = z.last == 0 ? g_Noise.erase(it) : std::next(it);
            }
            Game::logMsg("worldtrace: %u noisy material/target pairs kept quiet", quiet);
            g_SumFrames = g_SumBlips = g_SumViews = g_SumSkips = g_SumWaits = 0;
            g_SumWaitMs = 0.0;
            g_SumSince = f.ms;
        }
        g_Index = n + 1;
        Frame& next = g_Ring[g_Index % kFrames];
        next.index = 0;
        next.publishId = 0;
        next.recs.clear();
        next.views.clear();
        RecFrame& nextRec = g_Rec[g_Index % kHistory];
        nextRec.index = 0;
        nextRec.publishId = 0;
        nextRec.ids.clear();
        nextRec.views.clear();
        return n;
    }

    void Published(uint32_t frame, uint32_t publishId)
    {
        if (frame == 0)
            return;
        std::lock_guard<std::mutex> lock(g_Mutex);
        Frame& f = g_Ring[frame % kFrames];
        if (f.index == frame)
            f.publishId = publishId;
        RecFrame& r = g_Rec[frame % kHistory];
        if (r.index == frame)
            r.publishId = publishId;
    }

    void Pipeline(uint32_t tag, double waitedMs)
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (waitedMs < 0.0)
            ++g_SumSkips;
        else
        {
            ++g_SumWaits;
            g_SumWaitMs += waitedMs;
        }
        if (g_Pipes.size() < 4096)
            g_Pipes.push_back({ tag, waitedMs });
    }

    static void ResolvePipe(uint32_t tag, double waitedMs)
    {
        const uint32_t seq = tag & kMaxDraws, low = tag >> kSeqBits;
        char what[48];
        if (waitedMs < 0.0)
            std::snprintf(what, sizeof(what), "PIPELINE SKIPPED");
        else
            std::snprintf(what, sizeof(what), "PIPELINE waited %.1f ms", waitedMs);
        for (const Frame& f : g_Ring)
            if (seq && f.index && (f.index & ((1u << (32 - kSeqBits)) - 1)) == low && seq <= f.recs.size())
            {
                const Rec& r = f.recs[seq - 1];
                Add(f.index, "e%d %s %s | rt %ux%u #%u | prims %u", r.eye, what, g_Names[r.mat].c_str(), r.rtW, r.rtH, seq - 1, r.prims);
                return;
            }
        Add(g_Index, "%s | a draw outside the eye passes", what);
    }

    void Mark(int mark)
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_MarkNo = mark;
        Add(g_Index, "========== LOG MARK #%d ==========", mark);
    }
}

// dxvk_context.cpp (CS thread).
void BmvrWorldtracePipeline(uint32_t tag, double waitedMs)
{
    if (bmvr::worldtrace::g_On)
        bmvr::worldtrace::Pipeline(tag, waitedMs);
}
