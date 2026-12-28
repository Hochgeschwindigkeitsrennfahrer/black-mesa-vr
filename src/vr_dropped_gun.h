#pragma once
#include <cstring>

// The guns soldiers and guards drop, and those the maps lay (item_weapon_*), and what comes out of one the player has already
// (row "Put items away by hand").
// The entity's server class (vr_pickup.cpp).
const char* ServerItemClass(void* server, char (&out)[64]);

namespace DroppedGun
{
    struct Def
    {
        const char* weapon;     // server class
        const char* ammo;       // the item that comes out of it
        const char* carried;    // datamap class
        float length;           // of that item's model, units; Blue Shift's own where it differs
        float lengthShift;
        float drawn;            // as long as this in the hand, in viewmodel units (drawn at the guns' scale)
        float at[3];            // where to pull, in the frame of the world model's first bone (the MP5: from its drawn magazine)
        const char* hint;
    };
    // MP5: its magazine is 8.52 units in v_mp5. Glock: 7.67 in v_glock (bone_clip); the world gun has no magazine of its own,
    // at = the grip's floor plate. Shotgun: a few loose shells drawn in place of the box (vr_pulled_mag_draw.h), at = the loading port.
    inline constexpr Def kDefs[] = {
        { "weapon_mp5", "item_ammo_mp5", "CWeapon_MP5", 14.89f, 10.89f, 8.52f, { 0.f, 0.f, 0.f }, "PULL OUT THE MAGAZINE" },
        { "weapon_glock", "item_ammo_glock", "CWeapon_Glock", 7.18f, 7.18f, 7.67f, { 2.04f, -1.93f, 2.42f }, "PULL OUT THE MAGAZINE" },
        { "weapon_shotgun", "item_ammo_shotgun", "CWeapon_Shotgun", 11.6f, 11.6f, 4.9f, { 10.56f, -2.57f, -2.55f }, "TAKE OUT THE SHELLS" },
    };
    // One the map placed: an item without a clip, its touch gives the rounds and removes it (vr_pickup.cpp, StandIn).
    inline bool Placed(const char* cls) { return cls && !std::strncmp(cls, "item_weapon_", 12); }
    inline const Def* Of(const char* cls)
    {
        if (Placed(cls))
            cls += 5;
        for (const Def& d : kDefs)
            if (cls && !std::strcmp(cls, d.weapon))
                return &d;
        return nullptr;
    }
}
