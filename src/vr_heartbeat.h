#pragma once
// The heartbeat of Half-Life: Alyx (user 2026-12-27), without its sound: a "lub" and a "dub", faster the less health is left.
// While health is in red (kHudLowHealth) both controllers beat it, and its number and gauge on the hand and wrist HUD pulse with
// it, on the wrist armor that has run out too. Nothing else does (user 2026-12-28).
namespace bmvr::heartbeat
{
    // Seconds from the lub to the dub and from there to the next lub. health: 1 = just in red, 0 = none left.
    // Alyx's client.dll (its heartbeat at RVA 0x1f53c0, read 2026-12-27) goes in a line between these, by the convars'
    // defaults: hlvr_heartbeat_*_lubdub_spacing 0.12 .. 0.2 and 60 / hlvr_heartbeat_*_health_bpm (180 .. 90).
    struct Pace { float dub, rest; };
    constexpr Pace PaceAt(float health)
    {
        const float f = health < 0.f ? 0.f : health > 1.f ? 1.f : health;
        return { 0.12f + (0.2f - 0.12f) * f, 60.f / 180.f + (60.f / 90.f - 60.f / 180.f) * f };
    }
    // How bright low health's red is, kDim..1: `since` = seconds after the lub, `dub` = the pace's.
    constexpr float kDim = 0.35f;
    float Glow(float since, float dub);
}
