#pragma once
// The weapon stays out while the other hand carries a prop, as in Half-Life: Alyx (vr_carry_weapon.cpp).
#include <Windows.h>

namespace CarryWeapon
{
    // Finds the game's functions in server.dll and hooks them, once. All or nothing: anything not as traced leaves the
    // game as it was (it puts the weapon away for a carry; the VR code still handles that, VR::GunOutOfSight).
    void Install(HMODULE server);
    // The hooks are on.
    bool On();
    // While it lives the game sees no prop in the player's hands (not without the hooks, or with the weapon put away).
    class PropAside
    {
    public:
        explicit PropAside(void* serverPlayer);
        ~PropAside();
        PropAside(const PropAside&) = delete;
        PropAside& operator=(const PropAside&) = delete;
    private:
        void* m_Player = nullptr;
        unsigned int m_Use = 0;
    };
}

// Code checks by masked bytes (hooks.cpp): "558BEC????8B", ?? = any.
namespace bmvr
{
    bool CodeMatches(const unsigned char* p, const char* hex);              // false outside executable memory
    unsigned char* FindUniqueCode(HMODULE mod, const char* hex);            // nullptr unless it occurs exactly once
}
