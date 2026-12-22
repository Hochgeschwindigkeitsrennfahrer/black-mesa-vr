#include "offset_checks.h"
#include "bmvr_session_log.h"
#include "offsets.h"
#include "game.h"
#include "bmvr_seh.h"

#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "offsets_checks.inc"

namespace
{
    // "8B FF ?? 55" -> bytes, -1 = wildcard.
    std::vector<int> ParsePattern(const char* p)
    {
        std::vector<int> out;
        while (p && *p)
        {
            while (*p == ' ')
                ++p;
            if (!*p)
                break;
            if (p[0] == '?')
            {
                out.push_back(-1);
                while (*p == '?')
                    ++p;
                continue;
            }
            char* end = nullptr;
            out.push_back(static_cast<int>(std::strtoul(p, &end, 16)));
            p = end;
        }
        return out;
    }

    // hookAt: index in the pattern where a mod detour (E9 rel32) may already sit; its 5 bytes are skipped.
    bool MatchAt(uintptr_t addr, const char* pattern, int hookAt = -1)
    {
        std::vector<int> pat = ParsePattern(pattern);
        if (hookAt >= 0 && hookAt + 5 <= static_cast<int>(pat.size())
            && bmvr::seh::IsReadable(reinterpret_cast<const void*>(addr + hookAt), 1)
            && *reinterpret_cast<const uint8_t*>(addr + hookAt) == 0xE9)
        {
            for (int i = hookAt; i < hookAt + 5; ++i)
                pat[i] = -1;
        }
        if (pat.empty() || !bmvr::seh::IsReadable(reinterpret_cast<const void*>(addr), pat.size()))
            return false;
        const auto* b = reinterpret_cast<const uint8_t*>(addr);
        for (size_t i = 0; i < pat.size(); ++i)
        {
            if (pat[i] >= 0 && b[i] != static_cast<uint8_t>(pat[i]))
                return false;
        }
        return true;
    }

    bool ReadU32(uintptr_t addr, uint32_t& out)
    {
        if (!bmvr::seh::IsReadable(reinterpret_cast<const void*>(addr), 4))
            return false;
        std::memcpy(&out, reinterpret_cast<const void*>(addr), 4);
        return true;
    }

    bool PointsToString(uint32_t ptr, const char* s)
    {
        const size_t n = std::strlen(s) + 1;
        if (!ptr || !bmvr::seh::IsReadable(reinterpret_cast<const void*>(static_cast<uintptr_t>(ptr)), n))
            return false;
        return std::memcmp(reinterpret_cast<const void*>(static_cast<uintptr_t>(ptr)), s, n) == 0;
    }

    // Empty = passed, otherwise what did not match.
    std::string RunCheck(uintptr_t base, const OffsetCheck& c)
    {
        switch (c.kind)
        {
        case OffsetCheckKind::Code:
            return MatchAt(base + c.value + c.site, c.pattern, -c.site) ? "" : "code bytes differ";
        case OffsetCheckKind::Data:
        {
            if (!MatchAt(base + c.site, c.pattern))
                return "referencing instruction moved";
            uint32_t v = 0;
            if (!ReadU32(base + c.site + c.ref, v) || v != base + c.value)
                return "game code references another address";
            return "";
        }
        case OffsetCheckKind::FieldPush:
        {
            const auto* b = reinterpret_cast<const uint8_t*>(base + c.site);
            uint32_t off = 0, name = 0;
            if (!bmvr::seh::IsReadable(b, 10) || b[0] != 0x68 || b[5] != 0x68
                || !ReadU32(base + c.site + 1, off) || !ReadU32(base + c.site + 6, name))
                return "field registration moved";
            if (!PointsToString(name, c.field))
                return "field registration moved";
            return off == c.value ? "" : "field offset changed to 0x" + [&] { char t[16]; sprintf_s(t, "%X", off); return std::string(t); }();
        }
        case OffsetCheckKind::FieldRecv:
        {
            uint32_t name = 0, off = 0;
            if (!ReadU32(base + c.site, name) || !PointsToString(name, c.field) || !ReadU32(base + c.site + 4, off))
                return "RecvProp moved";
            return off == c.value ? "" : "RecvProp offset changed";
        }
        }
        return "unknown check";
    }

    constexpr size_t kBuilds = sizeof(kOffsetBuilds) / sizeof(kOffsetBuilds[0]);
    constexpr size_t kModules = kOffsetModuleCount;
    bool g_Checked[kModules]{};
    std::recursive_mutex g_BuildMutex;
    int g_ModuleBuild[kModules];         // index in kOffsetBuilds, valid once g_ModuleKnown
    bool g_ModuleKnown[kModules]{};      // the DLL was loaded and recognised (or scored)
    bool g_ModuleExact[kModules]{};      // by its fingerprint

    std::string Fingerprint(uintptr_t base, const OffsetModuleFingerprint& fp, bool& same)
    {
        same = false;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (!bmvr::seh::IsReadable(dos, sizeof(*dos)) || dos->e_magic != IMAGE_DOS_SIGNATURE)
            return "no PE header";
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (!bmvr::seh::IsReadable(nt, sizeof(*nt)))
            return "no PE header";
        same = nt->FileHeader.TimeDateStamp == fp.timeDateStamp && nt->OptionalHeader.SizeOfImage == fp.sizeOfImage;
        char buf[96];
        sprintf_s(buf, "stamp %08X size %X", static_cast<unsigned>(nt->FileHeader.TimeDateStamp),
            static_cast<unsigned>(nt->OptionalHeader.SizeOfImage));
        return buf;
    }

    // Points the constants of one module at build b. Values are written as a whole dword each.
    void ApplyBuild(size_t m, size_t b)
    {
        // The newest build's own value first: a module can go from a provisional build to the real one.
        for (size_t other = 0; other < kBuilds; ++other)
        {
            if (other == b)
                continue;
            for (size_t i = 0; i < kOffsetBuilds[other].remapCount; ++i)
            {
                const OffsetRemap& r = kOffsetBuilds[other].remaps[i];
                if (r.target && _stricmp(r.module, kOffsetBuilds[0].fingerprints[m].module) == 0)
                    *static_cast<volatile uint32_t*>(r.target) = r.newest;
            }
        }
        for (size_t i = 0; i < kOffsetBuilds[b].remapCount; ++i)
        {
            const OffsetRemap& r = kOffsetBuilds[b].remaps[i];
            if (r.target && _stricmp(r.module, kOffsetBuilds[0].fingerprints[m].module) == 0)
                *static_cast<volatile uint32_t*>(r.target) = r.value;
        }
    }

    // An unknown DLL (a game update): the supported build most of whose checks still pass.
    size_t NearestBuild(size_t m, uintptr_t base)
    {
        size_t best = 0;
        int bestOk = -1;
        for (size_t b = 0; b < kBuilds; ++b)
        {
            int ok = 0;
            for (size_t i = 0; i < kOffsetBuilds[b].checkCount; ++i)
            {
                const OffsetCheck& c = kOffsetBuilds[b].checks[i];
                if (_stricmp(c.module, kOffsetBuilds[b].fingerprints[m].module) == 0 && RunCheck(base, c).empty())
                    ++ok;
            }
            if (ok > bestOk)
            {
                bestOk = ok;
                best = b;
            }
        }
        return best;
    }
}

void bmvr::SelectGameBuild()
{
    std::lock_guard<std::recursive_mutex> lock(g_BuildMutex);
    static int s_provisional = -1;
    for (size_t m = 0; m < kModules; ++m)
    {
        if (g_ModuleKnown[m])
            continue;
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(kOffsetBuilds[0].fingerprints[m].module));
        if (!base)
            continue;
        size_t build = kBuilds;
        int matches = 0;
        for (size_t b = 0; b < kBuilds; ++b)
        {
            bool same = false;
            Fingerprint(base, kOffsetBuilds[b].fingerprints[m], same);
            if (!same)
                continue;
            ++matches;
            if (build == kBuilds)
                build = b;
        }
        g_ModuleExact[m] = matches > 0;
        if (!matches)
            build = NearestBuild(m, base);
        ApplyBuild(m, build);
        g_ModuleBuild[m] = static_cast<int>(build);
        g_ModuleKnown[m] = true;
        if (matches == 1 && s_provisional != static_cast<int>(build))
        {
            // This DLL exists in one build only: DLLs that load later (server.dll) are most likely
            // from it too, so nothing sees another build's address in between.
            s_provisional = static_cast<int>(build);
            for (size_t later = 0; later < kModules; ++later)
            {
                if (!g_ModuleKnown[later])
                    ApplyBuild(later, build);
            }
            Game::logMsg("Game build %s (from %s)", kOffsetBuilds[build].build, kOffsetBuilds[0].fingerprints[m].module);
        }
    }
}

int bmvr::BuildRva(const char* module, int newestRva)
{
    SelectGameBuild();
    std::lock_guard<std::recursive_mutex> lock(g_BuildMutex);
    for (size_t m = 0; m < kModules; ++m)
    {
        if (!g_ModuleKnown[m] || _stricmp(kOffsetBuilds[0].fingerprints[m].module, module) != 0)
            continue;
        const OffsetBuild& b = kOffsetBuilds[g_ModuleBuild[m]];
        for (size_t i = 0; i < b.remapCount; ++i)
        {
            // Offset{} rows only: an Offsets:: constant already holds the running build's address.
            if (!b.remaps[i].target && b.remaps[i].newest == static_cast<uint32_t>(newestRva)
                && _stricmp(b.remaps[i].module, module) == 0)
                return static_cast<int>(b.remaps[i].value);
        }
    }
    return newestRva;
}

void bmvr::VerifyGameOffsets()
{
    SelectGameBuild();
    // Test only: BMVR_TEST_MISSING_HOOKS=<gameplay>,<debug> adds that many fake missing offsets, to
    // check the out-of-date toast and the Debug tab alert headless.
    static bool s_testInjected = false;
    if (!s_testInjected)
    {
        s_testInjected = true;
        char v[32] = {};
        int game = 0, debug = 0;
        if (GetEnvironmentVariableA("BMVR_TEST_MISSING_HOOKS", v, sizeof(v))
            && sscanf_s(v, "%d,%d", &game, &debug) >= 1)
        {
            Game::logMsg("BMVR_TEST_MISSING_HOOKS: %d gameplay, %d debug (fake)", game, debug);
            for (int i = 0; i < game; ++i)
                Game::noteMissingOffset(("test gameplay " + std::to_string(i)).c_str());
            for (int i = 0; i < debug; ++i)
                Game::noteMissingOffset(("test debug " + std::to_string(i)).c_str(), true);
        }
    }
    std::lock_guard<std::recursive_mutex> lock(g_BuildMutex);
    for (size_t m = 0; m < kModules; ++m)
    {
        if (g_Checked[m] || !g_ModuleKnown[m])
            continue;
        const OffsetBuild& build = kOffsetBuilds[g_ModuleBuild[m]];
        const OffsetModuleFingerprint& fp = build.fingerprints[m];
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(fp.module));
        if (!base)
            continue;
        g_Checked[m] = true;
        const DWORD t0 = GetTickCount();
        int total = 0, failed = 0;
        for (size_t i = 0; i < build.checkCount; ++i)
        {
            const OffsetCheck& c = build.checks[i];
            if (_stricmp(c.module, fp.module) != 0)
                continue;
            ++total;
            const std::string why = RunCheck(base, c);
            if (why.empty())
                continue;
            ++failed;
            Game::logMsg("Offset check FAILED%s: %s (%s+0x%X): %s", c.debugOnly ? " (debug only)" : "",
                c.name, c.module, c.value, why.c_str());
            Game::noteMissingOffset((std::string("offset ") + c.name).c_str(), c.debugOnly);
        }
        // offsets.h edited without regenerating the table: the remap would put back an old address.
        for (size_t i = 0; i < build.remapCount; ++i)
        {
            const OffsetRemap& r = build.remaps[i];
            if (r.target && _stricmp(r.module, fp.module) == 0
                && *static_cast<const volatile uint32_t*>(r.target) != r.value)
            {
                ++failed;
                Game::logMsg("Offset remap FAILED: %s", r.name);
                Game::noteMissingOffset((std::string("offset ") + r.name).c_str());
            }
        }
        bool same = false;
        const std::string have = Fingerprint(base, fp, same);
        Game::logMsg("Offset checks %s: %d/%d ok (%u ms); module %s game build %s it was ported for (%s)",
            fp.module, total - failed, total, static_cast<unsigned>(GetTickCount() - t0),
            g_ModuleExact[m] ? "IS the" : "is NOT the", build.build, have.c_str());
        bmvr::session::Line("offsets").Str("module", fp.module).Int("ok", total - failed).Int("total", total);
    }
}
