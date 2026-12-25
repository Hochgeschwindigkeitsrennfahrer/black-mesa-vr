#pragma once
#include <Windows.h>

// The player's body against loose props: slimmer than the game's 82 cm wide box, so what
// stands in front of the player is reached with the hands before the body shoves it
// (developer row PropBodySlim, on; read at the game's start; size PropBodyRadiusCm). Doors swung by hand use the size too. Walls, doors walked into, NPCs and frozen props keep the game's box.
namespace BodyRadius
{
    // Finds and hooks the server functions, once; server.dll must be loaded and the first
    // player not spawned yet (a player spawned before keeps the game's box).
    void Install(HMODULE server);
}
