#pragma once
// The control lever of Black Mesa's rail trams worked by hand (bmvr::g_PhysicalTramLever,
// vr_tram.cpp): the orange one (prop_train_awesome, oar_awesome_tram.mdl) and the yellow
// train at the end of On a Rail (prop_train_apprehension, oar_tram.mdl; its lever is made
// movable by vr_yellow_tram_model.h).
// Grab, glove and release are the levers' (vr_valves.cpp); this part knows the
// lever, the hands in the tram's own frame, and the tram's speed.
#include "sdk.h"

class Game;
class C_BaseEntity;

namespace TramLever
{
    constexpr const char* kModel = "oar_awesome_tram.mdl";   // also the lever_tune keys
    constexpr const char* kYellowModel = "oar_tram.mdl";

    // The lever's turning point in the prop's frame, by the prop's model. False = no such tram.
    bool PivotOf(const char* model, Vector& pivot);

    // The yellow train's model has its moving lever (hooks.cpp, as its mesh is built).
    // Without it that train stays on the game's controls.
    void SetYellowMovable(bool on);
    // How far the lever of the yellow train with this entity index is tipped forward
    // (degrees); 0 = as in the stock model, also for the soldiers' one.
    float YellowTilt(int entity);

    // The lever as last drawn, in the world (this frame's drawn tram).
    struct Pose
    {
        int index = 0;             // the tram prop (server = client entity index)
        Vector pivot{}, axis{};    // turning point and axis (unit)
        Vector grip{}, out{}, bar{};   // middle of the T bar, pivot -> bar, along the bar (units)
        Vector hF{}, hR{}, hU{};   // the tram's axes
        QAngle ang{};
        bool stuck = false;        // the game has the controls off: held, but does not move
        bool yellow = false;       // the yellow train's
    };
    enum class Feel { None, Notch, Neutral, Locked };

    bool Now(Game* game, Pose& p);              // false: no tram lever near
    float HandDist(int hand);                   // controller to grip point; big when unknown
    void Grab(int hand);                        // the hand now works the lever
    void Release(int hand);
    bool TakenOver();                           // the game changed the speed itself: the hands let go (read once)
    Feel TakeFeel(int hand);                    // haptic since the last call: a hand moved the lever onto a step
    float TakeRub(int hand);                    // the lever grinding under the hand: strength of a tick, 0 = none

    // Each frame (hooks.cpp SnapHeldDoor): the hands against the tram as it is
    // drawn now, then the lever. hands[h] valid only with ok[h].
    // body = the player position the view and hands are built from.
    // yawToCome = the part of the tram's turn the view (and hands) still have to follow, degrees.
    // Returns the tram prop when its lever changed (its bones need rebuilding).
    C_BaseEntity* Frame(Game* game, bool newPoses, const Vector& body, const Vector hands[2], const bool ok[2], float yawToCome);
    // The game has just posed a tram's lever from its speed: ours goes over it.
    void AfterGamePose(void* clientEnt);

    // Between server ticks: a tram that tips onto a slope overlaps the box of a
    // player standing at its console; the game then leaves the player where they
    // are and drives out from under them, to the rear railing (stock bug, bm_c2a2a).
    // Put back where they stood on it, a little further from the console.
    // With a hand on the lever the player is pinned to their place on the tram
    // instead, clear of the console. walking = the stick or jump is used: no pin.
    // Rail trams only (with a prop_train_*), not lifts or pistons.
    void HoldRider(Game* game, void* player, bool walking);
    bool Pinned();                              // pinned now: the body does not walk after the head
    // Per frame, pinned: how far the player (body, drawn) moved on the tram since
    // the last call, in the world. False = not pinned.
    bool PinSlide(Game* game, const Vector& body, Vector& moved);
    // Between server ticks: find trams, read and set the speed.
    void ServerTick(Game* game, void* player, bool on);
    // In the server tick, after the game set a train's turn (CFuncTrackTrain::Next,
    // hooks.cpp): a turn it wants done in one tick (the tram in reach changed
    // direction in a bend) is spread out.
    void EaseTurn(Game* game, void* train);
}
