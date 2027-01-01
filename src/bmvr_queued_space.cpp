// Queued render context vertex space and the render command queue (MulticoreMode).
//
// materialsystem gives each queued render context (3 of them) a CMemoryStack for vertices with a 16 MB
// maximum (ctx+0x258; offsets.h kMatQueuedVertexStackMaxPushInsnRva). A queued frame that needs more
// prints "AllocVertices( %d, %d ) on %p failed" to the console and crashes on purpose
// (materialsystem+0x63E96). VR draws both eyes into one queued frame, so it uses about twice what flat
// does: a tester crashed three times in a row on bm_c2a5i while particles were drawn (2026-12-18).
//
// The maximum is raised to 24 MB (1.5x, user 2026-12-19: enough headroom for a rare spike without
// spending address space in a 32-bit process; only address space is reserved up front, 3 x 8 MB more;
// memory is committed as a frame uses it) before the contexts are created.
// The index stack (ctx+0x278, also 16 MB) is left as it is: indices take a fraction of the vertex bytes.
// The command queue itself (CMatCallQueue) is one more such stack, 8 MB. Full, its next command is written
// through a null pointer (materialsystem+0x432C1 and others like it). Normal play uses 1 to 2 MB. With the eyes
// outside the map the game draws all of it: about 2 MB for each eye and for each eye's mirror view. bs_c2m0a with
// its reflecting glass on, headless 2027-01-01: up to 9.3 MB, a crash in 2 of 3 starts. Raised to 16 MB, only reserved.
//
// This DLL loads before materialsystem.dll, so the patch runs from a loader notification as soon as
// materialsystem.dll is mapped, before any of its code runs (or at once if it is already loaded). The
// result is logged from Game init (ReportQueuedRenderSpace).
#include <Windows.h>
#include <winternl.h>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include "bmvr_queued_space.h"
#include "bmvr_seh.h"
#include "game.h"
#include "offsets.h"

namespace
{
    struct Space
    {
        const char* name;
        const char* missing;
        uint32_t gameMax, max;
        uint32_t step;             // the push before it
        unsigned char after[7];    // what follows the pushed maximum
        size_t afterLen;
        // 0 = materialsystem.dll not seen yet, 1 = raised, 2 = already raised (another install copy of this
        // DLL did it), -2 = unexpected bytes (game updated), -3 = no loader notification
        volatile LONG result;
    };
    // push <step> | push <max> | lea ecx,[esi+0x258]   and   push <step> | push <max> | mov ecx,esi / call
    Space g_Vertices{ "vertex space", "Queued render vertex space (materialsystem)", 16u << 20, 24u << 20, 0x20000,
        { 0x8D, 0x8E, 0x58, 0x02, 0x00, 0x00 }, 6, 0 };
    Space g_Commands{ "command queue", "Render command queue space (materialsystem)", 8u << 20, 16u << 20, 0x10000,
        { 0x8B, 0xCE, 0xE8 }, 3, 0 };

    LONG Raise(Space& s, unsigned char* p)
    {
        unsigned char before[5] = { 0x68 };
        std::memcpy(before + 1, &s.step, 4);
        if (!bmvr::seh::IsReadable(p - 5, 10 + s.afterLen) || std::memcmp(p - 5, before, 5) != 0 || p[0] != 0x68
            || std::memcmp(p + 5, s.after, s.afterLen) != 0)
            return -2;
        uint32_t v = 0;
        std::memcpy(&v, p + 1, 4);
        if (v == s.max)
            return 2;
        if (v != s.gameMax)
            return -2;
        DWORD old = 0;
        if (!VirtualProtect(p + 1, 4, PAGE_EXECUTE_READWRITE, &old))
            return -2;
        std::memcpy(p + 1, &s.max, 4);
        VirtualProtect(p + 1, 4, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p + 1, 4);
        return 1;
    }

    void RaiseAll(void* materialsystem)
    {
        auto* base = static_cast<unsigned char*>(materialsystem);
        InterlockedExchange(&g_Vertices.result, Raise(g_Vertices, base + Offsets::kMatQueuedVertexStackMaxPushInsnRva));
        InterlockedExchange(&g_Commands.result, Raise(g_Commands, base + Offsets::kMatCallQueueStackMaxPushInsnRva));
    }

    struct DllLoadedData
    {
        ULONG flags;
        const UNICODE_STRING* fullName;
        const UNICODE_STRING* baseName;
        void* base;
        ULONG size;
    };
    using DllNotifyFn = VOID(CALLBACK*)(ULONG reason, const DllLoadedData* data, void* ctx);
    using LdrRegisterFn = LONG(NTAPI*)(ULONG flags, DllNotifyFn fn, void* ctx, void** cookie);

    VOID CALLBACK OnDllNotify(ULONG reason, const DllLoadedData* data, void*)
    {
        constexpr ULONG kLoaded = 1;
        if (reason != kLoaded || g_Vertices.result != 0 || !data || !data->baseName || !data->baseName->Buffer)
            return;
        static const wchar_t kName[] = L"materialsystem.dll";
        constexpr size_t kLen = sizeof(kName) / sizeof(wchar_t) - 1;
        if (data->baseName->Length / sizeof(wchar_t) != kLen || _wcsnicmp(data->baseName->Buffer, kName, kLen) != 0)
            return;
        RaiseAll(data->base);
    }
}

void bmvr::StartQueuedRenderSpacePatch()
{
    if (HMODULE ms = GetModuleHandleA("materialsystem.dll"))
    {
        RaiseAll(ms);
        return;
    }
    auto reg = reinterpret_cast<LdrRegisterFn>(
        GetProcAddress(GetModuleHandleA("ntdll.dll"), "LdrRegisterDllNotification"));
    void* cookie = nullptr;
    if (!reg || reg(0, &OnDllNotify, nullptr, &cookie) < 0)
        g_Vertices.result = g_Commands.result = -3;
}

void bmvr::ReportQueuedRenderSpace()
{
    static bool s_done = false;
    if (s_done)
        return;
    s_done = true;
    for (const Space* s : { &g_Vertices, &g_Commands })
    {
        const LONG r = s->result;
        if (r == 1 || r == 2)
        {
            Game::logMsg("Queued render %s: %u -> %u MB%s", s->name, s->gameMax >> 20, s->max >> 20, r == 2 ? " (already)" : "");
            continue;
        }
        Game::logMsg("WARNING: queued render %s left at %u MB (%s); heavy VR frames can crash in materialsystem", s->name, s->gameMax >> 20,
            r == 0 ? "materialsystem.dll load not seen" : r == -3 ? "no DLL load notification" : "game code changed");
        Game::noteMissingOffset(s->missing);
    }
}
