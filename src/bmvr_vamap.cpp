// Address-space monitor for the 32-bit out-of-memory crashes at level loads
// (Blue Shift tram transition 2026-12-03/04: allocate_virtual_memory out of
// memory, then the game's allocator int3). Own thread, so it keeps logging
// while the main thread is inside a map load.
//
// Log: "VA <tag>: linux free ... largest ... | windows ..." every 10 s, every
// 1 s while loading, and whenever the largest free block shrinks by 16 MB or
// more. The Linux numbers (/proc/self/maps) are the real ones: Wine reports
// everything above 2 GB as one reservation, yet places Windows blocks there.
// Files: VR/vamap-<time>-<tag>.txt = every allocation (by AllocationBase),
// written at each load start, at the first gameplay frame after a load, every
// 5 s while loading (same file), and at each 16 MB step below 160 MB largest.
// "VA alloc" lines: every NtAllocateVirtualMemory of 4 MB or more with the
// code addresses found on the caller's stack (owner of the big blocks).
// "DXVK memory <tag> devN" lines (every 10 s, 5 s while loading, on drops):
// what our DXVK holds per Vulkan memory type and how much of it is mapped
// into this address space; vamap files tag the blocks holding DXVK mappings
// ("dxvk devN tT"), so the driver's own arenas stand apart (tester OOM on
// native Windows 2026-12-19: nvoglv32 held ~1 GB).
#include "bmvr_flags.h"
#include "MinHook.h"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// Our DXVK (third_party/l4d2vr/dxvk_new/src/dxvk/dxvk_memory.cpp, same DLL).
extern "C" void BmvrDxvkMemoryLog(const char* tag);
extern "C" size_t BmvrDxvkMappedRanges(uintptr_t* bases, uint64_t* sizes, uint8_t* types, uint8_t* devs,
    uint8_t* dedicated, size_t max);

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

    // Mapped Vulkan memory of our DXVK (third_party dxvk_memory.cpp), to tell
    // DXVK's own mappings from the driver's private arenas in the vamap files.
    struct DxvkRange
    {
        uintptr_t base;
        uint64_t size;
        uint8_t type, dev, dedicated;
    };

    std::vector<DxvkRange> DxvkMappedRanges()
    {
        constexpr size_t kMax = 4096;
        static uintptr_t bases[kMax];
        static uint64_t sizes[kMax];
        static uint8_t types[kMax], devs[kMax], ded[kMax];
        const size_t n = (std::min)(BmvrDxvkMappedRanges(bases, sizes, types, devs, ded, kMax), kMax);
        std::vector<DxvkRange> out(n);
        for (size_t i = 0; i < n; ++i)
            out[i] = {bases[i], sizes[i], types[i], devs[i], ded[i]};
        std::sort(out.begin(), out.end(), [](const DxvkRange& a, const DxvkRange& b) { return a.base < b.base; });
        return out;
    }

    // " dxvk dev1 t2 3 x 48 MB" for the DXVK mappings inside one allocation.
    std::string DxvkTag(const VaAlloc& v, const std::vector<DxvkRange>& ranges)
    {
        std::string tag;
        const uintptr_t end = v.base + v.reserved;
        auto it = std::lower_bound(ranges.begin(), ranges.end(), v.base,
            [](const DxvkRange& r, uintptr_t b) { return r.base < b; });
        // Group consecutive ranges with the same device/type/kind.
        while (it != ranges.end() && it->base < end)
        {
            const DxvkRange first = *it;
            size_t count = 0;
            uint64_t bytes = 0;
            while (it != ranges.end() && it->base < end && it->dev == first.dev && it->type == first.type
                && it->dedicated == first.dedicated)
            {
                ++count;
                bytes += it->size;
                ++it;
            }
            char buf[96];
            snprintf(buf, sizeof(buf), " dxvk dev%u t%u %zu x %u MB%s", first.dev, first.type, count,
                static_cast<unsigned>((bytes + (1u << 19)) >> 20), first.dedicated ? " dedicated" : "");
            tag += buf;
        }
        return tag;
    }

    // Linux view of the same 4 GB (Wine exposes / as Z:). The Windows view
    // cannot see what the Unix side (Vulkan driver, LLVM, steamclient, GPU
    // mappings) takes above 2 GB: Wine reports all of it as one reservation,
    // free parts included, and still places Windows allocations there.
    struct LinuxVa
    {
        bool ok = false;
        size_t used = 0, free = 0, largest = 0, gpu = 0, files = 0, anon = 0;
    };

    // Linux system call from 32-bit code (int 0x80 i386 ABI). Wine only: a
    // Wine process is a Linux process; on Windows this would fault.
    long LinuxSyscall3(long nr, long a, long b, long c)
    {
        long ret;
        __asm__ volatile("int $0x80" : "=a"(ret) : "a"(nr), "b"(a), "c"(b), "d"(c) : "memory");
        return ret;
    }

    bool UnderWine()
    {
        static const bool wine = GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != nullptr;
        return wine;
    }

    // Only use int 0x80 where the game has an i386 Linux syscall ABI.
    const char* LinuxMapsSkipReason()
    {
        char arch[16] = {};
        const DWORD n = GetEnvironmentVariableA("WINEARCH", arch, sizeof(arch));
        if (n > 0 && n < sizeof(arch) && _stricmp(arch, "wow64") == 0)
            return "new WoW64 (WINEARCH=wow64)";

        // Steam Frame's ARM64 Proton runs WoW64 without setting WINEARCH.
        // int 0x80 faults with STATUS_ILLEGAL_INSTRUCTION there. Wine can
        // report AMD64 via GetNativeSystemInfo even on an ARM64 host.
        const auto query = reinterpret_cast<decltype(&IsWow64Process2)>(
            GetProcAddress(GetModuleHandleA("kernel32.dll"), "IsWow64Process2"));
        USHORT processMachine = 0, nativeMachine = 0;
        if (!query || !query(GetCurrentProcess(), &processMachine, &nativeMachine))
            return "unknown native architecture";
        if (nativeMachine != IMAGE_FILE_MACHINE_I386 && nativeMachine != IMAGE_FILE_MACHINE_AMD64)
            return "non-x86 host";
        return nullptr;
    }

    std::string ReadLinuxMaps()
    {
        std::string text;
        // Wine's ReadFile returns nothing for procfs files (size 0), so read
        // with Linux open/read/close (i386: 5/3/6). O_RDONLY = 0.
        if (!UnderWine())
            return text;
        static const char* const skipReason = LinuxMapsSkipReason();
        static int s_state = 0;   // 0 untried, 1 ok, -1 failed or unsupported
        if (s_state == 0 && skipReason)
        {
            s_state = -1;
            Log("VA: Linux maps skipped: %s, Windows view only", skipReason);
        }
        if (s_state >= 0)
        {
            static const char kPath[] = "/proc/self/maps";
            const long fd = LinuxSyscall3(5, reinterpret_cast<long>(kPath), 0, 0);
            if (fd >= 0)
            {
                char buf[16384];
                while (text.size() < (8u << 20))
                {
                    const long n = LinuxSyscall3(3, fd, reinterpret_cast<long>(buf), sizeof(buf));
                    if (n <= 0)
                        break;
                    text.append(buf, static_cast<size_t>(n));
                }
                LinuxSyscall3(6, fd, 0, 0);
            }
            if (s_state == 0)
            {
                s_state = text.empty() ? -1 : 1;
                Log("VA: Linux maps via syscalls: %s (fd %ld, %zu bytes)", text.empty() ? "FAILED" : "ok", fd, text.size());
            }
        }
        return text;
    }

    LinuxVa ParseLinuxMaps(const std::string& text)
    {
        LinuxVa v;
        const unsigned long long lim = 0xFFFF0000ull;
        unsigned long long prevEnd = 0x10000;
        size_t pos = 0;
        while (pos < text.size())
        {
            size_t eol = text.find('\n', pos);
            if (eol == std::string::npos)
                eol = text.size();
            const std::string line = text.substr(pos, eol - pos);
            pos = eol + 1;
            unsigned long long a = 0, b = 0;
            if (sscanf_s(line.c_str(), "%llx-%llx", &a, &b) != 2 || a >= lim)
                continue;
            b = (std::min)(b, lim);
            if (a > prevEnd)
            {
                v.free += static_cast<size_t>(a - prevEnd);
                v.largest = (std::max)(v.largest, static_cast<size_t>(a - prevEnd));
            }
            prevEnd = (std::max)(prevEnd, b);
            const size_t sz = static_cast<size_t>(b - a);
            v.used += sz;
            const size_t slash = line.find('/');
            if (line.find("/dev/dri/") != std::string::npos)
                v.gpu += sz;
            else if (slash != std::string::npos)
                v.files += sz;
            else
                v.anon += sz;
            v.ok = true;
        }
        if (v.ok && lim > prevEnd)
        {
            v.free += static_cast<size_t>(lim - prevEnd);
            v.largest = (std::max)(v.largest, static_cast<size_t>(lim - prevEnd));
        }
        return v;
    }

    void LogLine(const char* tag, const VaStats& s, const LinuxVa& lx)
    {
        Log("VA %s: linux free %u MB, largest %u MB (gpu maps %u, files %u, anon %u MB) | windows free %u MB, largest %u MB | private commit %u MB, reserve-only %u MB, mapped %u MB, images %u MB, %d allocations (map=%s)%s",
            tag, Mb(lx.free), Mb(lx.largest), Mb(lx.gpu), Mb(lx.files), Mb(lx.anon), Mb(s.freeTotal), Mb(s.largest),
            Mb(s.privCommit), Mb(s.privReserve), Mb(s.mapped), Mb(s.image), s.allocs, g_VaMap,
            lx.ok ? "" : " [Linux maps unreadable]");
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
        const std::vector<DxvkRange> dxvkRanges = DxvkMappedRanges();
        uint64_t dxvkBytes = 0;
        for (const DxvkRange& r : dxvkRanges)
            dxvkBytes += r.size;
        fprintf(f, "# DXVK CPU-mapped Vulkan memory: %zu ranges, %u MB (tagged \"dxvk devN tT\" on the blocks that hold them)\n",
            dxvkRanges.size(), static_cast<unsigned>(dxvkBytes >> 20));
        fprintf(f, "# base reservedKB committedKB type protect owner\n");
        for (const VaAlloc& v : allocs)
            fprintf(f, "%08zx %8zu %8zu %s %03lx %s%s\n", static_cast<size_t>(v.base), v.reserved >> 10,
                v.committed >> 10, TypeName(v.type), static_cast<unsigned long>(v.protect), OwnerName(v).c_str(),
                DxvkTag(v, dxvkRanges).c_str());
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
        const std::string lm = ReadLinuxMaps();
        const LinuxVa lx = ParseLinuxMaps(lm);
        fprintf(f, "# linux /proc/self/maps: free %u MB, largest %u MB, gpu %u MB, files %u MB, anon %u MB\n", Mb(lx.free),
            Mb(lx.largest), Mb(lx.gpu), Mb(lx.files), Mb(lx.anon));
        fwrite(lm.data(), 1, lm.size(), f);
        fclose(f);
        Log("VA map written: %s (%s)", leaf, why);
    }

    // --- Big-allocation owners -------------------------------------------
    // The hook runs inside the allocator (often under the heap lock): it only
    // copies the raw stack into a ring; the monitor thread resolves + logs.
    using NtAllocFn = LONG(NTAPI*)(HANDLE, PVOID*, ULONG_PTR, PSIZE_T, ULONG, ULONG);
    NtAllocFn g_OrigNtAlloc = nullptr;
    constexpr size_t kBigAlloc = 4u << 20;
    constexpr int kRing = 512, kStackDwords = 384;
    struct AllocRec
    {
        std::atomic<int> ready{0};
        uintptr_t base;
        size_t size;
        ULONG type;
        LONG status;
        DWORD tid;
        int n;
        uintptr_t stack[kStackDwords];
    };
    AllocRec g_Ring[kRing];
    std::atomic<unsigned> g_RingHead{0};
    unsigned g_RingTail = 0;
    std::atomic<unsigned> g_RingDropped{0};

    LONG NTAPI HookNtAlloc(HANDLE proc, PVOID* base, ULONG_PTR zeroBits, PSIZE_T size, ULONG type, ULONG protect)
    {
        const size_t want = size ? *size : 0;
        const LONG st = g_OrigNtAlloc(proc, base, zeroBits, size, type, protect);
        if (want >= kBigAlloc && (proc == GetCurrentProcess() || proc == nullptr) && (type & MEM_RESERVE || !(base && *base)))
        {
            const unsigned slot = g_RingHead.fetch_add(1) % kRing;
            AllocRec& r = g_Ring[slot];
            if (r.ready.load() != 0)
            {
                g_RingDropped.fetch_add(1);
                return st;
            }
            r.base = base ? reinterpret_cast<uintptr_t>(*base) : 0;
            r.size = size ? *size : want;
            r.type = type;
            r.status = st;
            r.tid = GetCurrentThreadId();
            const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(_AddressOfReturnAddress());
            const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
            const uintptr_t* top = reinterpret_cast<const uintptr_t*>(tib->StackBase);
            int n = 0;
            while (n < kStackDwords && sp + n < top)
            {
                r.stack[n] = sp[n];
                ++n;
            }
            r.n = n;
            r.ready.store(1);
        }
        return st;
    }

    void InstallAllocHook()
    {
        const MH_STATUS mh = MH_Initialize();
        if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED)
        {
            Log("VA alloc hook: MinHook init failed (%d)", static_cast<int>(mh));
            return;
        }
        void* target = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtAllocateVirtualMemory"));
        MH_STATUS st = target ? MH_CreateHook(target, reinterpret_cast<void*>(&HookNtAlloc),
            reinterpret_cast<void**>(&g_OrigNtAlloc)) : MH_ERROR_FUNCTION_NOT_FOUND;
        if (st == MH_OK)
            st = MH_EnableHook(target);
        Log("VA alloc hook (>= %u MB with caller stack): %s (%d)", Mb(kBigAlloc), st == MH_OK ? "on" : "FAILED", static_cast<int>(st));
    }

    // Code address -> "module+rva", or empty if not inside an executable image.
    bool CodeName(uintptr_t a, char* out, size_t outSize)
    {
        if (a < 0x10000)
            return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) != sizeof(mbi) || mbi.Type != MEM_IMAGE
            || !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
            return false;
        char name[MAX_PATH] = "";
        GetModuleFileNameA(reinterpret_cast<HMODULE>(mbi.AllocationBase), name, MAX_PATH);
        const char* leaf = std::strrchr(name, '\\');
        snprintf(out, outSize, "%s+%zx", leaf ? leaf + 1 : name, static_cast<size_t>(a - reinterpret_cast<uintptr_t>(mbi.AllocationBase)));
        return true;
    }

    std::map<std::string, int> g_AllocRepeats;   // monitor thread only

    // Same size + same caller chain again: counted, logged once per phase.
    void FlushAllocRepeats()
    {
        for (const auto& kv : g_AllocRepeats)
            if (kv.second > 1)
                Log("VA alloc repeats: %d x %s", kv.second, kv.first.c_str());
        g_AllocRepeats.clear();
    }

    void DrainAllocRing()
    {
        while (true)
        {
            AllocRec& r = g_Ring[g_RingTail % kRing];
            if (r.ready.load() != 1)
                break;
            std::string chain;
            int hits = 0;
            char prev[96] = "";
            for (int i = 0; i < r.n && hits < 14; ++i)
            {
                char nm[96];
                if (!CodeName(r.stack[i], nm, sizeof(nm)) || std::strcmp(nm, prev) == 0)
                    continue;
                std::strcpy(prev, nm);
                chain += hits ? " < " : "";
                chain += nm;
                ++hits;
            }
            const std::string key = std::to_string(r.size >> 10) + " KB " + chain;
            if (++g_AllocRepeats[key] > 1)
            {
                r.ready.store(0);
                ++g_RingTail;
                continue;
            }
            Log("VA alloc %u KB at %08zx %s%s st=%08lx tid=%lu map=%s by %s", static_cast<unsigned>(r.size >> 10),
                static_cast<size_t>(r.base), (r.type & MEM_RESERVE) ? "reserve" : "", (r.type & MEM_COMMIT) ? "+commit" : "",
                static_cast<unsigned long>(r.status), static_cast<unsigned long>(r.tid), g_VaMap, chain.c_str());
            r.ready.store(0);
            ++g_RingTail;
        }
        static unsigned lastDropped = 0;
        const unsigned d = g_RingDropped.load();
        if (d != lastDropped)
        {
            Log("VA alloc ring: %u records dropped", d - lastDropped);
            lastDropped = d;
        }
    }

    DWORD WINAPI VaThread(LPVOID)
    {
        InstallAllocHook();
        Sleep(3000);
        size_t lastLargest = 0, lastDumpLargest = ~size_t(0);
        DWORD lastLine = 0, lastLoadDump = 0, lastDxvkLine = 0;
        int seenSeq = 0;
        while (true)
        {
            const DWORD now = GetTickCount();
            const VaStats s = Walk(nullptr);
            const LinuxVa lx = ParseLinuxMaps(ReadLinuxMaps());
            // Space left for a new block: Linux largest gap (true picture), else the Windows view.
            const size_t room = lx.ok ? lx.largest : s.largest;
            const int phase = g_VaPhase.load();
            const int seq = g_VaPhaseSeq.load();
            const bool phaseChanged = seq != seenSeq;
            seenSeq = seq;
            const bool loading = phase == 1;
            const bool shrunk = lastLargest && room + (16u << 20) <= lastLargest;
            DrainAllocRing();
            if (phaseChanged || shrunk || now - lastLine >= (loading ? 1000u : 10000u))
            {
                LogLine(loading ? "loading" : phase == 2 ? "gameplay" : "other", s, lx);
                // DXVK memory per type: every 10 s, every 5 s while loading, and on each drop.
                if (shrunk || phaseChanged || now - lastDxvkLine >= (loading ? 5000u : 10000u))
                {
                    BmvrDxvkMemoryLog(loading ? "loading" : phase == 2 ? "gameplay" : "other");
                    lastDxvkLine = now;
                }
                lastLine = now;
                lastLargest = room;
            }
            if (phaseChanged)
                FlushAllocRepeats();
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
            if (room < (160u << 20) && room + (16u << 20) <= lastDumpLargest)
            {
                Dump("low", "largest free block below 160 MB");
                lastDumpLargest = room;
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
