#pragma once
// The sample cart of the test chamber (bm_c1a0b, props_am/crystal_cart.mdl) pushed by its handlebars. The game drives
// it from a trigger behind it: walking into the cart starts it, leaving stops it. By hand that trigger is off and the
// cart goes as far and as fast as the hands on the bars do. Grab, glove and release are the levers' (vr_valves.cpp).
#include "sdk.h"

class Game;

namespace PushCart
{
    struct Pose
    {
        int index = 0;          // the cart's prop (server = client entity index)
        Vector origin{};        // as drawn now
        Vector ahead{}, left{}; // the way it rolls, and the pusher's left (unit, level)
        Vector handle[2]{};     // the bars' middles, 0 = left
        // The bar nearest the hand but `taken` (-1 = none); false: out of reach.
        bool Reach(const Vector& hand, int taken, int& h) const;
    };
    // Each frame before the hands are drawn (game thread).
    void Frame(Game* game, bool on);
    bool Now(Pose& p);          // false: no cart that is free to roll near

    // Each command, both hands: where that hand is (world), nullptr = not on a bar. `fresh`: it took hold just now.
    void Hands(const Vector* const at[2], const int bar[2], const bool fresh[2]);

    // The stick's walk (world, u/s), before it goes to the game: walking on with a hand on a bar pushes, and the body keeps
    // its distance instead of bumping into the cart. Returns the walk to send.
    Vector Walk(const Vector& wish, const Vector& body);

    // Server half, each command. on = by hand: the trigger behind the cart stays off.
    void ServerTick(Game* game, void* player, bool on);

    bool HandleCommand(const char* cmd);   // headless: bmvr_cart_where
}
