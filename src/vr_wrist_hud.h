#pragma once
// The HUD at the ends of the wrists (row "HUD inside the wrists", VrWristHud; its looks: row "Wrist HUD look"). Health, armor,
// air and what hurts at the off hand's, the ammo at the gun hand's, not beside the gun. The readouts stay upright
// however the hands and the head turn (row "Wrist HUD numbers stay level", off: they turn with the wrist). In the look of vr_holo_look.h.
#include "game.h"

#include <Windows.h>
#include <cmath>

namespace bmvr
{
    // Hazard icons (fire, freezing, shock, poison, radiation) as the flat HUD's damage icons.
    struct HazardIcon { int bit; const char* vtf; };
    inline constexpr HazardIcon kHazardIcons[] = {
        { Game::kHazardBurn, "damage_burn.vtf" }, { Game::kHazardFreeze, "damage_paralyze.vtf" },
        { Game::kHazardShock, "damage_shock.vtf" }, { Game::kHazardPoison, "damage_poison.vtf" },
        { Game::kHazardRadiation, "damage_radiation.vtf" },
    };
    // They pulse once a second between 59% and full, as the flat HUD's
    // (client.dll CHudDamageType icon panel: 0.794 + 0.206 cos(2 pi t)).
    inline float HazardPulse()
    {
        return 0.794f + 0.206f * std::cos(6.2831853f * static_cast<float>(GetTickCount64() % 1000) * 0.001f);
    }
    constexpr int kHudLowHealth = 25;
}
