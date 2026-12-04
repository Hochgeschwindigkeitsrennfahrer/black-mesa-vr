// Engine restart guard: addon switch (and other in-place engine restarts) -> a fresh game process.
//
// Black Mesa's addon switch (`changegame <dir>`, used by the new game UI's addon list) does not start
// a new process: launcher.dll (run result 4) moves the new folder from -pendingchangegame to -game on
// tier0's command line, unloads every engine module and loads them again in the same process, several
// at new bases. Every mod hook, byte patch, interface pointer and cached offset would go stale (seen:
// menu at 4 fps, crash on starting a game). Our d3d9.dll stays loaded through it, so we see the second
// engine.dll load. The old engine has shut down cleanly by then (Run returned, configs written), so
// instead of letting it come back up in this process we start a new bms.exe with the same command line
// and the new -game, then quit this one.
//
// Starting bms.exe directly (not a steam://run URL): Steam asks the player to confirm URL arguments,
// which cannot be answered in the headset. The child inherits the Steam/Proton environment and Steam
// keeps tracking it as the running game. -multirun: the launcher holds its singleton mutex until this
// process is gone. The OpenXR helper exits by itself when this process ends (it watches its parent);
// the child starts its own.
//
// BMVR_RESTART_ACTION (tests): spawn (default) | quit (no new process) | off (let the engine reload).
#include "bmvr_flags.h"
#include "MinHook.h"
#include <Windows.h>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace
{
using LoadLibraryExWFn = HMODULE(WINAPI*)(LPCWSTR, HANDLE, DWORD);
LoadLibraryExWFn g_OrigLoadLibraryExW = nullptr;
volatile LONG g_Handled = 0;

bool EndsWithEngineDll(LPCWSTR name)
{
    const size_t n = wcslen(name);
    const size_t k = wcslen(L"engine.dll");
    if (n < k || _wcsicmp(name + n - k, L"engine.dll") != 0)
        return false;
    return n == k || name[n - k - 1] == L'\\' || name[n - k - 1] == L'/';
}

// tier0 ICommandLine::ParmValue(const char*, const char*): vtable +0x24, where launcher.dll calls it
// for -pendingchangegame.
const char* CmdLineParm(const char* key)
{
    HMODULE tier0 = GetModuleHandleA("tier0.dll");
    if (!tier0)
        return nullptr;
    using CommandLineFn = void* (*)();
    auto get = reinterpret_cast<CommandLineFn>(GetProcAddress(tier0, "CommandLine_Tier0"));
    void* cl = get ? get() : nullptr;
    if (!cl)
        return nullptr;
    using ParmValueFn = const char*(__thiscall*)(void*, const char*, const char*);
    auto fn = reinterpret_cast<ParmValueFn>((*reinterpret_cast<void***>(cl))[9]);
    return fn(cl, key, "");
}

// -game for the new process: a plain folder name as is, a path quoted. Empty if unusable.
std::string GameArg(const char* game)
{
    std::string dir = game ? game : "";
    while (!dir.empty() && (dir.back() == '\\' || dir.back() == '/'))
        dir.pop_back();
    if (dir.empty())
        return "bms";
    for (char c : dir)
        if (c == '"' || static_cast<unsigned char>(c) < 0x20)
            return {};
    return dir.find_first_of(" \\/:") == std::string::npos ? dir : "\"" + dir + "\"";
}

// Windows command line -> tokens with their quotes kept (only re-joined, never unquoted).
std::vector<std::string> SplitCommandLine(const char* s)
{
    std::vector<std::string> out;
    while (*s)
    {
        while (*s == ' ' || *s == '\t')
            ++s;
        if (!*s)
            break;
        std::string tok;
        bool quoted = false;
        while (*s && (quoted || (*s != ' ' && *s != '\t')))
        {
            if (*s == '"')
                quoted = !quoted;
            tok += *s++;
        }
        out.push_back(tok);
    }
    return out;
}

// Black Mesa itself (-game bms, or a path ending in \bms), not an addon.
bool IsBaseGame(const std::string& dir)
{
    std::string d = dir;
    if (!d.empty() && d.front() == '"')
        d = d.substr(1, d.size() >= 2 ? d.size() - 2 : 0);
    const size_t cut = d.find_last_of("\\/");
    const std::string leaf = cut == std::string::npos ? d : d.substr(cut + 1);
    return _stricmp(leaf.c_str(), "bms") == 0;
}

// Addons start with the classic game UI (-oldgameui). Blue Shift with the new (Qt/QML) UI ran out of
// 32-bit address space at level transitions (2026-12-04): the new UI took ~400 MB of the largest
// free block headless (644 vs ~1050 MB) and the game never gives memory back between maps. The flag
// is ours only when we added it (BMVR_ADDED_OLDGAMEUI, inherited by the child), so switching back to
// Black Mesa restores the player's own choice.
constexpr const char* kAddedOldUiEnv = "BMVR_ADDED_OLDGAMEUI";

// Same command line with the new -game. Dropped: the old -game, -multirun, -pendingchangegame, and
// commands that would load a map or save (the player picked an addon: land in its menu).
std::string RelaunchCommandLine(const std::string& dir)
{
    const std::vector<std::string> toks = SplitCommandLine(GetCommandLineA());
    const bool addon = !IsBaseGame(dir);
    char added[4] = {};
    const bool weAddedOldUi = GetEnvironmentVariableA(kAddedOldUiEnv, added, sizeof(added)) > 0 && added[0] == '1';
    bool hasOldUi = false;
    std::string cmd;
    for (size_t i = 0; i < toks.size(); ++i)
    {
        const std::string& t = toks[i];
        if (i > 0)
        {
            if (_stricmp(t.c_str(), "-multirun") == 0)
                continue;
            if (_stricmp(t.c_str(), "-oldgameui") == 0)
            {
                if (!addon && weAddedOldUi)
                    continue;   // back to Black Mesa: drop the flag we added for the addon
                hasOldUi = true;
            }
            if (_stricmp(t.c_str(), "-game") == 0 || _stricmp(t.c_str(), "-pendingchangegame") == 0
                || _stricmp(t.c_str(), "+map") == 0 || _stricmp(t.c_str(), "+load") == 0
                || _stricmp(t.c_str(), "+map_background") == 0 || _stricmp(t.c_str(), "+playdemo") == 0
                || _stricmp(t.c_str(), "+connect") == 0)
            {
                if (i + 1 < toks.size() && toks[i + 1][0] != '-' && toks[i + 1][0] != '+')
                    ++i;
                continue;
            }
        }
        if (!cmd.empty())
            cmd += ' ';
        cmd += t;
    }
    if (addon && !hasOldUi)
    {
        cmd += " -oldgameui";
        SetEnvironmentVariableA(kAddedOldUiEnv, "1");
        bmvr::Log("Engine restart: addon gets the classic game UI (-oldgameui): the new UI ran Blue Shift out of address space at level loads");
    }
    else if (!addon && weAddedOldUi)
        SetEnvironmentVariableA(kAddedOldUiEnv, nullptr);
    cmd += " -game " + dir + " -multirun";
    return cmd;
}

void KeepLogCopy()
{
    // The new process starts bmvr_log.txt from scratch: keep this run's log next to it.
    const std::wstring log = bmvr::LogFilePath();
    const size_t dot = log.find_last_of(L'.');
    const std::wstring copy = (dot == std::wstring::npos ? log : log.substr(0, dot)) + L"-before-restart.txt";
    CopyFileW(log.c_str(), copy.c_str(), FALSE);
}

void OnEngineReload()
{
    const char* game = CmdLineParm("-game");
    bmvr::Log("Engine restart: the launcher is loading engine.dll again in this process (-game '%s')",
        game ? game : "?");

    char action[32] = "spawn";
    GetEnvironmentVariableA("BMVR_RESTART_ACTION", action, sizeof(action));
    if (_stricmp(action, "off") == 0)
    {
        bmvr::Log("Engine restart: BMVR_RESTART_ACTION=off, letting the engine reload in place (VR will not work after this)");
        return;
    }
    const std::string dir = GameArg(game);
    if (dir.empty())
    {
        bmvr::Log("Engine restart: WARNING: unexpected -game '%s', letting the engine reload in place (VR will not work after this; please report)",
            game ? game : "");
        return;
    }
    const bool spawn = _stricmp(action, "quit") != 0;
    const std::string cmdText = RelaunchCommandLine(dir);
    bmvr::Log("Engine restart: %s (game '%s')", spawn ? "starting a new game process, then quitting this one" : "quitting (BMVR_RESTART_ACTION=quit)", dir.c_str());

    if (HMODULE steam = GetModuleHandleA("steam_api.dll"))
    {
        using ShutdownFn = void(__cdecl*)();
        if (auto shutdown = reinterpret_cast<ShutdownFn>(GetProcAddress(steam, "SteamAPI_Shutdown")))
            shutdown();
    }

    if (spawn)
    {
        std::vector<char> cmd(cmdText.begin(), cmdText.end());
        cmd.push_back(0);
        char pid[16];
        snprintf(pid, sizeof(pid), "%lu", GetCurrentProcessId());
        SetEnvironmentVariableA("BMVR_RELAUNCHED_FROM", pid);  // the child logs where it came from
        STARTUPINFOA si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
        if (ok)
        {
            bmvr::Log("Engine restart: new process %lu: %s", pi.dwProcessId, cmdText.c_str());
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        else
        {
            bmvr::Log("Engine restart: WARNING: starting the new process failed (err %lu): %s", GetLastError(), cmdText.c_str());
        }
    }
    KeepLogCopy();
    ExitProcess(0);
}

HMODULE WINAPI HookLoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags)
{
    // d3d9.dll is loaded after the first engine.dll, so an engine.dll load while none is mapped is
    // the launcher's in-process restart.
    if (name && EndsWithEngineDll(name) && !GetModuleHandleW(L"engine.dll")
        && InterlockedCompareExchange(&g_Handled, 1, 0) == 0)
        OnEngineReload();
    return g_OrigLoadLibraryExW(name, file, flags);
}
} // namespace

namespace bmvr
{
void InstallEngineRestartGuard()
{
    static bool attempted = false;
    if (attempted)
        return;
    attempted = true;

    char from[16] = {};
    if (GetEnvironmentVariableA("BMVR_RELAUNCHED_FROM", from, sizeof(from)) > 0)
    {
        Log("Engine restart: this process was started by the mod after an addon switch in process %s (its log: bmvr_log-before-restart.txt)", from);
        SetEnvironmentVariableA("BMVR_RELAUNCHED_FROM", nullptr);
    }

    const MH_STATUS mh = MH_Initialize();
    if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED)
    {
        Log("Engine restart guard: MinHook init failed (%d)", static_cast<int>(mh));
        return;
    }
    HMODULE kb = GetModuleHandleA("kernelbase.dll");
    if (!kb)
        kb = GetModuleHandleA("kernel32.dll");
    void* target = kb ? reinterpret_cast<void*>(GetProcAddress(kb, "LoadLibraryExW")) : nullptr;
    MH_STATUS st = target ? MH_CreateHook(target, reinterpret_cast<void*>(&HookLoadLibraryExW),
        reinterpret_cast<void**>(&g_OrigLoadLibraryExW)) : MH_ERROR_FUNCTION_NOT_FOUND;
    if (st == MH_OK)
        st = MH_EnableHook(target);
    Log("Engine restart guard: %s (%d)", st == MH_OK ? "on" : "FAILED, addon switches will not work in VR", static_cast<int>(st));
}
} // namespace bmvr
