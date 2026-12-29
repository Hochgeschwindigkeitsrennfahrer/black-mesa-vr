#pragma once
// Whether the game itself puts a weight limit on picking a thing up. There is no flag for it: every class that can be carried
// calls the player's PickupObject(this, limit) from its own Use (server.dll vtable +0x1A8), and `limit` is a constant there.
// 1 = up to 35 kg and 128 units (CPhysicsProp, crates, items), 0 = at any weight (CNPC_Sentry_Ground, the satchel). So the
// answer is read from that code, per class. Same in all builds from 25844216 to 27526170. No game types: tested by
// tools/tests/game_lift_test.cpp against the game's own server.dll.
#include <cstddef>

namespace GameLift
{
    enum class Limit { None, Any, Limited };   // None: its Use does not pick it up (or not in the way we know)
    Limit InCode(const unsigned char* use, size_t most);   // use: the class's Use; most: bytes that may be read
    bool AnyWeight(const void* serverEnt);   // vr_heavy_props.cpp
}
