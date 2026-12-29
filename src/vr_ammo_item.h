#pragma once
#include "vr_dropped_gun.h"
#include "vr_mag_reload.h"
#include "vr_pulled_mag_fit.h"

namespace bmvr { bool IsBlueShift(); }

// The item a gun's magazine, shell or rocket is once it lies on the floor (developer row "Ammo in dropped magazines: Pick it up").
// Not the .357: its loader and rounds stay as they were (user 2026-12-28).
namespace AmmoItem
{
    struct Def
    {
        const char* cls;                        // server class
        float length, lengthShift, drawn;       // as DroppedGun::Def
        // The gun's own magazine bone -> the item's model: its axes, and a point that lies at the same place in both.
        const float (*rot)[3];
        const float* gunMid;
        const float* itemMid;
        const PulledMag::Fit* fit = nullptr;    // its collision model
    };
    // False: this gun's stay as they were.
    inline bool Of(int weapon, Def& out)
    {
        const auto fitted = [&](const DroppedGun::Def& g, const PulledMag::Fit& f) {
            out = { g.ammo, g.length, g.lengthShift, g.drawn, f.rot, f.gunMid, f.itemMid, &f };
        };
        switch (weapon)
        {
        case MagReload::kWeaponMp5: fitted(DroppedGun::kDefs[0], PulledMag::kFits[bmvr::IsBlueShift() ? 1 : 0]); return true;
        case MagReload::kWeaponShotgun: fitted(DroppedGun::kDefs[2], PulledMag::kShell); return true;
        case MagReload::kWeaponGlock:
            fitted(DroppedGun::kDefs[1], PulledMag::kGlock);
            if (bmvr::IsBlueShift())
                out.fit = nullptr;   // the item itself is drawn
            return true;
        case MagReload::kWeaponCrossbow:
            out = { "item_ammo_crossbow", 14.73f, 14.73f, 13.06f, PulledMag::kXbow.rot, PulledMag::kXbow.gunMid,
                PulledMag::kXbow.itemMid, &PulledMag::kXbow };
            return true;
        case MagReload::kWeaponRpg:
            // The game's item is a canister 19.9 long and 3.4 in radius; the rocket is drawn in its place. So long that it is
            // as thick as the rocket (2.11): the hand closes round it.
            out = { "item_grenade_rpg", 19.88f, 19.88f, 12.4f, PulledMag::kRocket.rot, PulledMag::kRocket.gunMid, PulledMag::kRocket.itemMid,
                &PulledMag::kRocket };
            return true;
        }
        return false;
    }
}
