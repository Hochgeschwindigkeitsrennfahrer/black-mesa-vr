// The menu's hitches with hundreds of saves (user 2026-12-28, 433 of them). The new game UI asks for the list of saves at
// every opening of the main / pause menu and at every Back, only to know whether LOAD GAME is to be greyed out, and the
// client opens each save, reads its header and looks up its file time: 130-250 ms per list, several lists per pause menu.
// Here the client reads only saves that are new or changed (size or file time); what it said about the others is kept.
// Its own code still does the reading: while it lists, FindFirst / FindNext leave out the saves that are known.
#include "bmvr_prof.h"
#include "vr_save_list.h"
#include "game.h"
#include "offsets.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace bmvr
{
    ListSavesFn g_OrigListSaves = nullptr;
    SaveFindFirstFn g_OrigSaveFindFirst = nullptr;
    SaveFindNextFn g_OrigSaveFindNext = nullptr;

    namespace
    {
        constexpr size_t kNameSize = 0x80;   // the entry starts with the file name ("bms-012.sav")
        struct Entry { char data[Offsets::kSaveListEntrySize]; };
        struct Known
        {
            unsigned long long size = 0, time = 0;
            bool listed = false;   // false: the client leaves this file out (HLSave*, not a save, ...)
            Entry entry{};
        };

        void* g_FileSystem = nullptr;
        std::unordered_map<std::string, Known> g_Known;
        std::vector<Entry> g_List;
        std::vector<std::string> g_Folders;
        std::string g_SearchPath;
        bool g_Counted = false;      // the last call asked for the count: the next one fetches that same list
        DWORD g_CountedMs = 0;
        thread_local bool t_Listing = false;

        std::string Lower(const char* name)
        {
            std::string s(name, strnlen(name, kNameSize - 1));
            for (char& c : s)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c + 32);
            return s;
        }

        // Loose folders of the search path "MOD", where the client looks for save/*.sav. An add-on has its own.
        bool ReadFolders()
        {
            using GetSearchPathFn = int(__thiscall*)(void*, const char* pathId, bool packFiles, char* out, int size);
            char path[8192] = {};
            (*static_cast<GetSearchPathFn**>(g_FileSystem))[Offsets::kIFileSystem_GetSearchPathVt](
                g_FileSystem, "MOD", false, path, sizeof(path));
            path[sizeof(path) - 1] = 0;
            if (g_SearchPath != path)
            {
                g_SearchPath = path;
                g_Folders.clear();
                g_Known.clear();
                for (size_t at = 0; at < g_SearchPath.size();)
                {
                    size_t end = g_SearchPath.find(';', at);
                    if (end == std::string::npos)
                        end = g_SearchPath.size();
                    std::string folder = g_SearchPath.substr(at, end - at);
                    at = end + 1;
                    if (folder.empty())
                        continue;
                    if (folder.back() != '\\' && folder.back() != '/')
                        folder += '\\';
                    g_Folders.push_back(folder + "save\\*.sav");
                }
            }
            return !g_Folders.empty();
        }

        struct OnDisk { unsigned long long size, time; };
        std::unordered_map<std::string, OnDisk> ReadDisk()
        {
            std::unordered_map<std::string, OnDisk> files;
            for (const std::string& folder : g_Folders)
            {
                WIN32_FIND_DATAA f{};
                const HANDLE h = FindFirstFileA(folder.c_str(), &f);
                if (h == INVALID_HANDLE_VALUE)
                    continue;
                do   // the first folder with a name wins, as in the search path
                    files.emplace(Lower(f.cFileName),
                        OnDisk{ (static_cast<unsigned long long>(f.nFileSizeHigh) << 32) | f.nFileSizeLow,
                            (static_cast<unsigned long long>(f.ftLastWriteTime.dwHighDateTime) << 32) | f.ftLastWriteTime.dwLowDateTime });
                while (FindNextFileA(h, &f));
                FindClose(h);
            }
            return files;
        }

        // false: something is not as expected, the caller lets the game do it.
        bool Refresh(void* self)
        {
            if (!ReadFolders())
                return false;
            const auto files = ReadDisk();
            for (auto it = g_Known.begin(); it != g_Known.end();)
            {
                const auto f = files.find(it->first);
                const bool same = f != files.end() && f->second.size == it->second.size && f->second.time == it->second.time;
                it = same ? std::next(it) : g_Known.erase(it);
            }
            const size_t fresh = files.size() - g_Known.size();
            if (fresh)
            {
                // The client copies every entry it found, whatever the count says: room for all files and more.
                std::vector<Entry> found(fresh + 256);
                int count = static_cast<int>(found.size());
                t_Listing = true;
                g_OrigListSaves(self, &count, found.data());
                t_Listing = false;
                if (count < 0 || static_cast<size_t>(count) > fresh)
                    return false;
                std::unordered_map<std::string, Known> read;
                for (const auto& f : files)
                    if (!g_Known.count(f.first))
                    {
                        Known k;
                        k.size = f.second.size;
                        k.time = f.second.time;
                        read.emplace(f.first, k);
                    }
                for (int i = 0; i < count; ++i)
                {
                    const auto k = read.find(Lower(found[i].data));
                    if (k == read.end())
                        return false;   // a save from a folder that is not known here
                    k->second.listed = true;
                    k->second.entry = found[i];
                }
                g_Known.insert(read.begin(), read.end());
            }
            // In the order of the names, as the folder lists them (the menu sorts by date).
            std::vector<std::pair<const std::string*, const Known*>> order;
            for (const auto& k : g_Known)
                if (k.second.listed)
                    order.push_back({ &k.first, &k.second });
            std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return *a.first < *b.first; });
            g_List.clear();
            for (const auto& k : order)
                g_List.push_back(k.second->entry);
            static int s_log = 0;
            if (fresh && s_log++ < 20)
                Game::logMsg("Save list: %u saves, %u read by the game, the others kept", static_cast<unsigned>(g_List.size()),
                    static_cast<unsigned>(fresh));
            return true;
        }

        bool IsKnown(const char* name)
        {
            return g_Known.count(Lower(name)) != 0;
        }
    }

    void SaveListReady(void* fileSystem)
    {
        g_FileSystem = fileSystem;
    }

    const char* __fastcall SaveFindFirst(void* ecx, void* edx, const char* wildcard, const char* pathId, int* handle)
    {
        BMVR_PROF("hook SaveFindFirst");
        (void)edx;
        const char* name = g_OrigSaveFindFirst(ecx, wildcard, pathId, handle);
        if (t_Listing)
            while (name && handle && IsKnown(name))
                name = g_OrigSaveFindNext(ecx, *handle);
        return name;
    }

    const char* __fastcall SaveFindNext(void* ecx, void* edx, int handle)
    {
        BMVR_PROF("hook SaveFindNext");
        (void)edx;
        const char* name = g_OrigSaveFindNext(ecx, handle);
        if (t_Listing)
            while (name && IsKnown(name))
                name = g_OrigSaveFindNext(ecx, handle);
        return name;
    }

    // The client's callers ask twice: count only (out = null), then with room for that many entries.
    void __fastcall ListSaves(void* ecx, void* edx, int* count, void* out)
    {
        BMVR_PROF("hook ListSaves");
        (void)edx;
        static const DWORD s_thread = GetCurrentThreadId();
        static bool s_off = false;
        if (!count || !g_FileSystem || s_off || GetCurrentThreadId() != s_thread)
        {
            g_OrigListSaves(ecx, count, out);
            return;
        }
        const bool sameList = out && g_Counted && GetTickCount() - g_CountedMs < 100;
        g_Counted = false;
        if (!sameList && !Refresh(ecx))
        {
            s_off = true;
            Game::logMsg("Save list: not as expected (%u folders, %u known), left to the game", static_cast<unsigned>(g_Folders.size()),
                static_cast<unsigned>(g_Known.size()));
            g_OrigListSaves(ecx, count, out);
            return;
        }
        int n = static_cast<int>(g_List.size());
        if (out)
        {
            n = (std::min)(n, (std::max)(*count, 0));
            if (n > 0)
                std::memcpy(out, g_List.data(), static_cast<size_t>(n) * sizeof(Entry));
        }
        else
        {
            g_Counted = true;
            g_CountedMs = GetTickCount();
        }
        *count = n;
    }
}
