#pragma once
#include "vector.h"

// A lever's handle prop as its pivot turns, posed as the game does it (parent -> pivot ->
// handle): where it is at any pivot angle, for drawing it at the hand between ticks (vr_valves.cpp).
struct LeverChain
{
    bool ok = false;
    bool drive = false;       // the hand moves it (not locked, used or moving by itself)
    int child = 0;            // the handle prop's entity
    int comp = 1;             // the pivot's local angle component that turns
    float deg = 0.f;          // that angle now (server)
    float lo = 0.f, hi = 0.f; // ... and its ends
    float gain = 1.f;         // pivot degrees per degree of the hand
    Vector pivot{};           // world
    Vector pF{ 1.f, 0.f, 0.f }, pR{ 0.f, -1.f, 0.f }, pU{ 0.f, 0.f, 1.f };   // the pivot's parent (none: the world's axes)
    float ang[3]{};           // the pivot's local angles
    Vector cO{}, cF{}, cR{}, cU{};   // the handle prop in the pivot's frame
    float gripL[3]{}, barL[3]{};     // grip point and bar in the handle's own axes (forward, right, up)
};
