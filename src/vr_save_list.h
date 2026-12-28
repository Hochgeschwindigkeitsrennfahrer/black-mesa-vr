#pragma once

namespace bmvr
{
    // The game's list of saved games (client kClientListSavesRva) without reading every save again, see vr_save_list.cpp.
    // Hooks: ListSaves on that function, SaveFindFirst / SaveFindNext on the file system's FindFirstEx / FindNext.
    using ListSavesFn = void(__thiscall*)(void* self, int* count, void* out);
    using SaveFindFirstFn = const char*(__thiscall*)(void* self, const char* wildcard, const char* pathId, int* handle);
    using SaveFindNextFn = const char*(__thiscall*)(void* self, int handle);
    extern ListSavesFn g_OrigListSaves;
    extern SaveFindFirstFn g_OrigSaveFindFirst;
    extern SaveFindNextFn g_OrigSaveFindNext;
    void __fastcall ListSaves(void* ecx, void* edx, int* count, void* out);
    const char* __fastcall SaveFindFirst(void* ecx, void* edx, const char* wildcard, const char* pathId, int* handle);
    const char* __fastcall SaveFindNext(void* ecx, void* edx, int handle);
    // The file system the list is read from (VFileSystem022); ListSaves passes everything on to the game until it is set.
    void SaveListReady(void* fileSystem);
}
