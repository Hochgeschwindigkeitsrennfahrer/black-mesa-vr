#pragma once

// The satchel leaves the hand when it is let go. The game creates it by an event of the viewmodel's throw clip, 0.3 s in
// (v_satchel "throw", 0.40 of 0.83 s; Blue Shift's two 0.36 / 0.37), and the bag in the hand is gone from the clip's start:
// for that long there was none (user 2026-12-26: it came super delayed). VR::SatchelReleaseServerTick moves the clip on to
// its event once the hand's speed has been measured. The rest of the clip, and the wait for the next bag, stay the game's.
namespace SatchelRelease
{
    constexpr int kThrowEvent = 3005;   // the server's: CWeapon_Satchel creates the charge
    // The gun draw: the drawn satchel's clips with that event (a clip's number, the event's place in it 0..1).
    void Forget();
    void NoteClip(int seq, float cycle);
}
