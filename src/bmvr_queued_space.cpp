// Queued render context vertex space (MulticoreMode).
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
    constexpr uint32_t kGameVertexMax = 16u << 20;
    constexpr uint32_t kVertexMax = 24u << 20;

    // 0 = materialsystem.dll not seen yet, 1 = raised, 2 = already raised (another install copy of this
    // DLL did it), -2 = unexpected bytes (game updated), -3 = no loader notification
    volatile LONG g_Result = 0;

    LONG Raise(unsigned char* base)
    {
        // push 0x20000 | push <max> | lea ecx,[esi+0x258]; the constant = the second push
        unsigned char* p = base + Offsets::kMatQueuedVertexStackMaxPushInsnRva;
        const unsigned char before[] = { 0x68, 0x00, 0x00, 0x02, 0x00 };
        const unsigned char after[] = { 0x8D, 0x8E, 0x58, 0x02, 0x00, 0x00 };
        if (!bmvr::seh::IsReadable(p - 5, 16) || std::memcmp(p - 5, before, 5) != 0 || p[0] != 0x68
            || std::memcmp(p + 5, after, 6) != 0)
            return -2;
        uint32_t v = 0;
        std::memcpy(&v, p + 1, 4);
        if (v == kVertexMax)
            return 2;
        if (v != kGameVertexMax)
            return -2;
        DWORD old = 0;
        if (!VirtualProtect(p + 1, 4, PAGE_EXECUTE_READWRITE, &old))
            return -2;
        std::memcpy(p + 1, &kVertexMax, 4);
        VirtualProtect(p + 1, 4, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p + 1, 4);
        return 1;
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
        if (reason != kLoaded || g_Result != 0 || !data || !data->baseName || !data->baseName->Buffer)
            return;
        static const wchar_t kName[] = L"materialsystem.dll";
        constexpr size_t kLen = sizeof(kName) / sizeof(wchar_t) - 1;
        if (data->baseName->Length / sizeof(wchar_t) != kLen || _wcsnicmp(data->baseName->Buffer, kName, kLen) != 0)
            return;
        InterlockedExchange(&g_Result, Raise(static_cast<unsigned char*>(data->base)));
    }
}

void bmvr::StartQueuedRenderSpacePatch()
{
    if (HMODULE ms = GetModuleHandleA("materialsystem.dll"))
    {
        InterlockedExchange(&g_Result, Raise(reinterpret_cast<unsigned char*>(ms)));
        return;
    }
    auto reg = reinterpret_cast<LdrRegisterFn>(
        GetProcAddress(GetModuleHandleA("ntdll.dll"), "LdrRegisterDllNotification"));
    void* cookie = nullptr;
    if (!reg || reg(0, &OnDllNotify, nullptr, &cookie) < 0)
        g_Result = -3;
}

void bmvr::ReportQueuedRenderSpace()
{
    static bool s_done = false;
    if (s_done)
        return;
    s_done = true;
    const LONG r = g_Result;
    if (r == 1 || r == 2)
    {
        Game::logMsg("Queued render vertex space: 16 -> %u MB%s", kVertexMax >> 20, r == 2 ? " (already)" : "");
        return;
    }
    Game::logMsg("WARNING: queued render vertex space left at 16 MB (%s); heavy VR frames can crash in materialsystem",
        r == 0 ? "materialsystem.dll load not seen" : r == -3 ? "no DLL load notification" : "game code changed");
    Game::noteMissingOffset("Queued render vertex space (materialsystem)");
}
