#pragma once
// Mounted guns (props_marines/50cal.mdl, tow_missile_system*.mdl) held by their
// handles. This part knows where the gun near the
// player is as the game draws it; grab, glove and release are the levers'
// (vr_valves.cpp), taking the gun, aim and fire the mounted guns' (vr.cpp
// UpdateMountedGun / MountedGunAim).
#include "sdk.h"

class Game;

namespace MountedGun
{
    constexpr const char* kTuneName = "50cal.mdl";   // the lever_tune key of the 50cal's handles

    struct Pose
    {
        int index = 0;             // the gun prop (server = client entity index)
        Vector pivot{};            // where the gun turns on its mount
        Vector back{}, up{};       // from the muzzle to the player along the barrel; up across it (unit)
        bool handles = false;      // the model has handles (50cal: two upright spade grips)
        Vector handle[2]{};        // their middles, 0 = the player's left, 1 = right
        // The gun's frame: x = back, y = across (cross(up, back)), z = up, from the pivot.
        Vector ToLocal(const Vector& w) const;
        // The held point: a handle, or (handle < 0) one kept in the gun's frame.
        Vector Point(int h, const Vector& local) const;
        // In reach of a hand there: the nearest handle but `taken`, or without handles the spot itself.
        bool Reach(const Vector& hand, int taken, int& h, Vector& local) const;
        bool Near(const Vector& w, float dist) const;
    };

    // Each frame before the hands are drawn (game thread): the gun nearest the player.
    void Frame(Game* game, const Vector& body, bool eligible);
    bool Now(Pose& p);             // false: no gun near

    // Server half, each tick: while the hands hold the gun it may turn as fast as they do.
    void ServerTick(Game* game, void* player, bool held);
    // Server, while a hand is at its handles: a soldier the game put down for this gun but who is nowhere near it (asleep
    // in another building, bm_c2a5h) no longer keeps the player off it.
    void FreeFromAbsentGunner(Game* game, void* player);

    // Where the hands point the barrel (each command while they hold the gun), and what the game's gun aims at instead of
    // the point the player looks at. ServerAim false: not the gun the hands hold, the game's own point stays.
    void SetAim(const Vector* point);   // nullptr: none
    bool ServerAim(const void* gun, Vector& point);
}
