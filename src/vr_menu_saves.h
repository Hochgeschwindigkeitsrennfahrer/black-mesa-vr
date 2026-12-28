#pragma once

namespace bmvr
{
    // The new game UI's Load Game / Save Game page: only the cards near the visible page are drawn and hold their picture.
    // fileSystem = VBaseFileSystem011; returns its Read function (nullptr: not there), to be hooked with MenuFileRead.
    void* MenuFileReadTarget(void* fileSystem);
    using MenuFileReadFn = int(__thiscall*)(void* self, void* out, int size, void* file);
    extern MenuFileReadFn g_OrigMenuFileRead;
    int __fastcall MenuFileRead(void* ecx, void* edx, void* out, int size, void* file);
}
