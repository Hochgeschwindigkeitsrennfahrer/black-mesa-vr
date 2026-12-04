// Address-space monitor for the 32-bit out-of-memory crashes at level loads
// (Blue Shift tram transition 2026-12-03/04: allocate_virtual_memory out of
// memory, then the game's allocator int3). Own thread, so it keeps logging
// while the main thread is inside a map load.
//
// Log: "VA <tag>: free ... largest ..." every 10 s, every 1 s while loading,
// and whenever the largest free block shrinks by 16 MB or more.
// Files: VR/vamap-<time>-<tag>.txt = every allocation (by AllocationBase),
// written at each load start, at the first gameplay frame after a load, every
// 5 s while loading (same file), and at each 16 MB step below 160 MB largest.
#include "bmvr_flags.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace bmvr
{
namespace
{
    std::atomic<int> g_VaPhase{0};          // 0 other, 1 loading, 2 gameplay
    std::atomic<int> g_VaPhaseSeq{0};
    char g_VaMap[64] = "";

    struct VaAlloc
    {
        uintptr_t base = 0;
        size_t reserved = 0;
        size_t committed = 0;
        DWORD type = 0;
        DWORD protect = 0;
    };

    struct VaStats
    {
        size_t freeTotal = 0, largest = 0, image = 0, mapped = 0, privCommit = 0, privReserve = 0;
        int bigGaps = 0, allocs = 0;
    };

    VaStats Walk(std::vector<VaAlloc>* out)
    {
        VaStats s;
        MEMORY_BASIC_INFORMATION mbi{};
        uintptr_t lastBase = ~uintptr_t(0);
        for (uintptr_t a = 0x10000; VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) == sizeof(mbi);)
        {
            const size_t sz = mbi.RegionSize;
            if (mbi.State == MEM_FREE)
            {
                s.freeTotal += sz;
                s.largest = (std::max)(s.largest, sz);
                if (sz >= (16u << 20))
                    ++s.bigGaps;
            }
            else
            {
                const bool commit = mbi.State == MEM_COMMIT;
                if (mbi.Type == MEM_IMAGE)
                    s.image += sz;
                else if (mbi.Type == MEM_MAPPED)
                    s.mapped += sz;
                else if (commit)
                    s.privCommit += sz;
                else
                    s.privReserve += sz;
                const uintptr_t ab = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
                if (ab != lastBase)
                {
                    ++s.allocs;
                    lastBase = ab;
                    if (out)
                    {
                        VaAlloc v;
                        v.base = ab;
                        v.type = mbi.Type;
                        out->push_back(v);
                    }
                }
                if (out && !out->empty())
                {
                    VaAlloc& v = out->back();
                    v.reserved += sz;
                    if (commit)
                    {
                        v.committed += sz;
                        if (!v.protect)
                            v.protect = mbi.Protect;
                    }
                }
            }
            const uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + sz;
            if (next <= a)
                break;
            a = next;
        }
        return s;
    }

    const char* TypeName(DWORD t)
    {
        return t == MEM_IMAGE ? "IMG" : t == MEM_MAPPED ? "MAP" : "PRV";
    }

    std::string OwnerName(const VaAlloc& v)
    {
        char name[MAX_PATH] = "";
        if (v.type == MEM_IMAGE)
            GetModuleFileNameA(reinterpret_cast<HMODULE>(v.base), name, MAX_PATH);
        else if (v.type == MEM_MAPPED)
        {
            using Fn = DWORD(WINAPI*)(HANDLE, LPVOID, LPSTR, DWORD);
            static const Fn fn = reinterpret_cast<Fn>(
                GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32GetMappedFileNameA"));
            if (fn)
                fn(GetCurrentProcess(), reinterpret_cast<void*>(v.base), name, MAX_PATH);
        }
        const char* leaf = std::strrchr(name, '\\');
        return leaf ? leaf + 1 : name;
    }

    unsigned Mb(size_t b) { return static_cast<unsigned>(b >> 20); }

    void LogLine(const char* tag, const VaStats& s)
    {
        Log("VA %s: free %u MB, largest %u MB, free blocks >=16 MB %d | private commit %u MB, reserve-only %u MB, mapped %u MB, images %u MB, %d allocations (map=%s)",
            tag, Mb(s.freeTotal), Mb(s.largest), s.bigGaps, Mb(s.privCommit), Mb(s.privReserve),
            Mb(s.mapped), Mb(s.image), s.allocs, g_VaMap);
    }

    void Dump(const char* fileTag, const char* why)
    {
        std::vector<VaAlloc> allocs;
        allocs.reserve(8192);
        const VaStats s = Walk(&allocs);
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char leaf[128];
        snprintf(leaf, sizeof(leaf), "vamap-%04u%02u%02u-%02u%02u%02u-%s.txt", st.wYear, st.wMonth, st.wDay,
            st.wHour, st.wMinute, st.wSecond, fileTag);
        const std::string path = VrFilePath(leaf);
        FILE* f = nullptr;
        if (fopen_s(&f, path.c_str(), "w") != 0 || !f)
            return;
        fprintf(f, "# %s map=%s free %u MB largest %u MB privCommit %u privReserve %u mapped %u image %u allocs %d\n",
            why, g_VaMap, Mb(s.freeTotal), Mb(s.largest), Mb(s.privCommit), Mb(s.privReserve), Mb(s.mapped),
            Mb(s.image), s.allocs);
        fprintf(f, "# base reservedKB committedKB type protect owner\n");
        for (const VaAlloc& v : allocs)
            fprintf(f, "%08zx %8zu %8zu %s %03lx %s\n", static_cast<size_t>(v.base), v.reserved >> 10,
                v.committed >> 10, TypeName(v.type), static_cast<unsigned long>(v.protect), OwnerName(v).c_str());
        // Histogram of private allocations by reserved size (where the space goes).
        static const size_t kEdges[] = {64u << 10, 1u << 20, 4u << 20, 16u << 20, 64u << 20, ~size_t(0)};
        static const char* kNames[] = {"<64K", "64K-1M", "1-4M", "4-16M", "16-64M", ">=64M"};
        size_t sum[6] = {}, cnt[6] = {};
        for (const VaAlloc& v : allocs)
        {
            if (v.type != MEM_PRIVATE)
                continue;
            int i = 0;
            while (v.reserved >= kEdges[i])
                ++i;
            sum[i] += v.reserved;
            ++cnt[i];
        }
        fprintf(f, "# private allocations by size:");
        for (int i = 0; i < 6; ++i)
            fprintf(f, " %s %zu x = %u MB;", kNames[i], cnt[i], Mb(sum[i]));
        fprintf(f, "\n");
        fclose(f);
        Log("VA map written: %s (%s)", leaf, why);
    }

    DWORD WINAPI VaThread(LPVOID)
    {
        Sleep(3000);
        size_t lastLargest = 0, lastDumpLargest = ~size_t(0);
        DWORD lastLine = 0, lastLoadDump = 0;
        int seenSeq = 0;
        while (true)
        {
            const DWORD now = GetTickCount();
            const VaStats s = Walk(nullptr);
            const int phase = g_VaPhase.load();
            const int seq = g_VaPhaseSeq.load();
            const bool phaseChanged = seq != seenSeq;
            seenSeq = seq;
            const bool loading = phase == 1;
            const bool shrunk = lastLargest && s.largest + (16u << 20) <= lastLargest;
            if (phaseChanged || shrunk || now - lastLine >= (loading ? 1000u : 10000u))
            {
                LogLine(loading ? "loading" : phase == 2 ? "gameplay" : "other", s);
                lastLine = now;
                lastLargest = s.largest;
            }
            if (phaseChanged && phase == 1)
            {
                Dump("loadstart", "load start");
                lastLoadDump = now;
            }
            else if (phaseChanged && phase == 2)
                Dump("ingame", "first gameplay after a phase change");
            else if (loading && now - lastLoadDump >= 5000)
            {
                Dump("loading", "during load (every 5 s)");
                lastLoadDump = now;
            }
            if (s.largest < (160u << 20) && s.largest + (16u << 20) <= lastDumpLargest)
            {
                Dump("low", "largest free block below 160 MB");
                lastDumpLargest = s.largest;
            }
            Sleep(loading ? 250 : 1000);
        }
        return 0;
    }
} // namespace

void StartVaMonitor()
{
    static std::atomic<bool> started{false};
    if (started.exchange(true))
        return;
    CreateThread(nullptr, 0, VaThread, nullptr, 0, nullptr);
}

void NoteVaPhase(int phase, const char* map)
{
    if (map)
        strncpy_s(g_VaMap, map, _TRUNCATE);
    if (g_VaPhase.exchange(phase) != phase)
        g_VaPhaseSeq.fetch_add(1);
}
} // namespace bmvr
