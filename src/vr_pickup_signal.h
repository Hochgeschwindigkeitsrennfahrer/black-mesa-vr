#pragma once
// Tells a prop that the player took it or let go of it, as the game's own pickup does (vr_pickup_signal.cpp).

struct HINSTANCE__;

namespace PickupSignal
{
    // The game's own questions about what is held (vr_pickup_signal.cpp).
    void Install(HINSTANCE__* server);
    // What the game wants out of the hands since the last call, nullptr = nothing; DropAsked: is it this entity?
    void* TakeDropAsked();
    bool DropAsked(const void* ent, void* asked);

    // server entities. false: this one has no such interface (nothing to tell) or the call faulted.
    bool Taken(void* ent, void* player);
    bool LetGo(void* ent, void* player, bool thrown);
}
