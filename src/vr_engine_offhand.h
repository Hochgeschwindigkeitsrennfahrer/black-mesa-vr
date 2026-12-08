#pragma once

// The hands drawn by the game as the viewmodel's own hands, posed by the VR
// gloves (user 2026-12-02: the mod's glove overlay is lit and shaded unlike
// the gun's own hands, so a hand changed look whenever it took the gun). The
// glove pass (vr_hands.cpp) works out each hand as before and publishes every
// joint's source-bone frame relative to that hand's controller; the
// viewmodel draw (hooks.cpp) puts those frames on the L_ / R_ bones at the
// controller's pose of its own frame, and the glove overlay skips a hand the
// game drew. With a gun out: the off hand on the gun model's left hand (the
// gun hand is the gun's own). With empty hands (gun put away): the gun model
// is drawn with only its two hands (everything else folded away). No gun
// model with hands (no weapon yet, satchel, hivehand) and the left-handed
// mode keep the glove overlay.

#include <Windows.h>

#include <atomic>
#include <cstring>
#include <mutex>

namespace EngineOffHand
{
    constexpr int kJoints = 16;
    // The glove's joint order (BmHands::Build): wrist, then thumb, index,
    // middle, ring, pinky, three segments each. [0] left, [1] right.
    inline const char* const kBoneNames[2][kJoints] = {
        { "L_Wrist", "L_Thumb1", "L_Thumb2", "L_Thumb3", "L_Index1", "L_Index2", "L_Index3",
          "L_Middle1", "L_Middle2", "L_Middle3", "L_Ring1", "L_Ring2", "L_Ring3", "L_Pinky1", "L_Pinky2", "L_Pinky3" },
        { "R_Wrist", "R_Thumb1", "R_Thumb2", "R_Thumb3", "R_Index1", "R_Index2", "R_Index3",
          "R_Middle1", "R_Middle2", "R_Middle3", "R_Ring1", "R_Ring2", "R_Ring3", "R_Pinky1", "R_Pinky2", "R_Pinky3" },
    };
    inline const char* const kNubNames[2][5] = {
        { "L_Thumbnub", "L_Indexnub", "L_Middlenub", "L_Ringnub", "L_Pinkynub" },
        { "R_Thumbnub", "R_Indexnub", "R_Middlenub", "R_Ringnub", "R_Pinkynub" },
    };

    struct Shared
    {
        std::mutex mu;
        float rel[2][kJoints][12]{}; // 3x4 rows, in the anchor's frame, world units
        unsigned ms[2]{};
        int anchor[2]{};
        bool pinned[2]{};
        float pinShift[2][3]{};
    };
    inline Shared& State()
    {
        static Shared s;
        return s;
    }
    // What the pose is relative to: the hand's controller (forward, right,
    // up), or the Black Mesa crossbow's lever knob while the off hand holds
    // it (knob axis, back toward the player, their cross; at the grip point):
    // the hand stays on the lever as the gun moves, not with the controller
    // (user 2026-12-02: it wobbled on the lever).
    // kGunWrist: the tau / gluon side handle, where the glove takes the
    // gun's own (stock) left wrist; the hand then moves with the drawn gun,
    // not with the controller between frames (user 2026-12-02: it wobbled
    // and sat off the handle).
    // kGunMag: a magazine on its rail or held seated (the hand is on it, so it
    // goes with the gun of this draw; against the controller it lagged the
    // gun a frame: the hand wiggled on the held crossbow magazine, user
    // 2026-12-04).
    enum Anchor { kController = 0, kXbowKnob = 1, kGunWrist = 2, kGunMag = 3 };
    // The glove pass's hand spot for the pose it publishes (set by VR before
    // DrawForEye, same thread): on a rung / valve or not, and the tracking
    // shift to that spot from the controller (VR::PinnedHandDrawPos). The
    // glove pass wraps a hand round its rung only while pinned is set, and
    // then sets pinned to whether it did (what Publish sends).
    // By glove role, like Publish's side.
    struct GlovePin { bool pinned = false; float shift[3]{}; };
    inline thread_local GlovePin t_GlovePin[2]{};
    inline void Publish(int side, const float rel[kJoints][12], int anchor = kController)
    {
        Shared& s = State();
        std::lock_guard<std::mutex> lock(s.mu);
        std::memcpy(s.rel[side], rel, sizeof(s.rel[side]));
        s.anchor[side] = anchor;
        s.pinned[side] = t_GlovePin[side].pinned;
        std::memcpy(s.pinShift[side], t_GlovePin[side].shift, sizeof(s.pinShift[side]));
        const DWORD now = GetTickCount();
        s.ms[side] = now ? now : 1;
    }
    inline bool Read(int side, float rel[kJoints][12], unsigned maxAgeMs, int* anchor = nullptr)
    {
        Shared& s = State();
        std::lock_guard<std::mutex> lock(s.mu);
        if (!s.ms[side] || GetTickCount() - s.ms[side] > maxAgeMs)
            return false;
        std::memcpy(rel, s.rel[side], sizeof(s.rel[side]));
        if (anchor)
            *anchor = s.anchor[side];
        return true;
    }
    // The pin state of the last published pose (see t_GlovePin).
    inline bool ReadPin(int side, bool& pinned, float shift[3], unsigned maxAgeMs)
    {
        Shared& s = State();
        std::lock_guard<std::mutex> lock(s.mu);
        if (!s.ms[side] || GetTickCount() - s.ms[side] > maxAgeMs)
            return false;
        pinned = s.pinned[side];
        std::memcpy(shift, s.pinShift[side], sizeof(s.pinShift[side]));
        return true;
    }
    // The crossbow knob frame as the viewmodel pass has it this draw (hooks).
    struct KnobFrame { float e[3][3]; float t[3]; unsigned ms; };
    inline thread_local KnobFrame t_Knob{};
    // The held magazine's frame this draw (gun axes, the point the hand holds).
    inline thread_local KnobFrame t_MagHold{};
    // GetTickCount() of the last viewmodel draw that drew that hand.
    inline std::atomic<unsigned> g_DrawnMs[2]{};
    // The game holstered the active weapon for a Use pickup (EF_NODRAW while
    // the grab controller runs; VR::RefreshHeldWeaponState): its viewmodel
    // draws no hands now. The viewmodel pass then draws them itself
    // (Hooks::DrawGameHandsNoGun) from the same frame on, so a hand counts
    // as game-drawn only if it was drawn within the last couple of frames:
    // when that draw is off, the glove overlay takes over at once instead of
    // waiting out the 150 ms (user 2026-12-07: both hands gone for a moment
    // at every pickup with empty hands; then the gloves, unlike the game's
    // hands, for the whole carry).
    inline std::atomic<bool> g_GameHandsHolstered{ false };
    inline bool DrawnRecently(int side)
    {
        const unsigned em = g_DrawnMs[side].load(std::memory_order_relaxed);
        const unsigned window = g_GameHandsHolstered.load(std::memory_order_relaxed) ? 40u : 150u;
        return em && GetTickCount() - em < window;
    }
}
