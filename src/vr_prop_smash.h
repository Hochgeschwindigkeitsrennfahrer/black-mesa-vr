#pragma once
// A prop in the hand or just thrown breaks what it hits hard enough: office windows (func_breakable_surf), vent
// covers / grates and fire-box glass. The game itself ignores props under 2 kg on glass, and held ones on windows.
// The carry (vr_carry.cpp) calls this for that one prop; the targets live with the vent smashing (vr_valves.cpp).
#include "vector.h"

class Game;

namespace PropSmash
{
    struct Prop
    {
        int index = 0;
        Vector centre{};
        Vector axis[3]{};       // the prop's own axes (unit) ...
        float half[3]{};        // ... and half sizes along them
        bool held = false;
        float needCmS = 0.f;    // speed into the target that breaks it
        // Speeds (u/s) of the last moments: the hand's own (held) or the prop's.
        static constexpr int kSteps = 6;
        Vector v[kSteps]{};
        int steps = 0;
    };
    // A window (func_breakable_surf) or another glass pane (func_breakable), as a box: axis k, half size half[k].
    struct Pane
    {
        int index = 0;
        bool window = false;
        bool thick = false;     // no flat pane: glass only where its texture says so
        bool broken = false;    // window only: cracked, panes may still be in it ...
        int gone = 0;           // ... and how many have fallen out
        int health = 0;         // the others
        Vector centre{};
        Vector axis[3]{};
        float half[3]{};
    };
    constexpr float kGlassBlow = 25.f;   // damage of one blow: most panes have 1-20 health, tougher glass takes more blows
    bool ReadPane(Game* game, int index, Pane& out);   // false: no such glass (any more)
    // A blow at that spot, as the crowbar's: the window cracks and the panes there fall out. False = not possible / filtered.
    bool BreakWindow(void* ent, void* player, const Vector& at, const Vector& dir);
    // Broken already: the pane at that spot falls out. False when none is left there.
    bool DropPane(Game* game, int index, const Vector& at, const Vector& force);
    int Knock(void* ent, void* player, const Vector& at, const Vector& dir);   // the same for the others: TakeDamage's answer
    void Scan(Game* game);      // at a grab and a throw: lists the map's targets
    // Crush damage enough for any window or crate, as from a heavy thrown prop. TakeDamage's answer, 0 = not possible.
    int Crush(void* ent, void* player, const Vector& at, const Vector& dir);
    // True when it broke something.
    bool Check(Game* game, void* player, const Prop& p);
}
