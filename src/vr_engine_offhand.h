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
        float rel[2][kJoints][12]{}; // 3x4 rows, in the controller's frame (forward, right, up), world units
        unsigned ms[2]{};
    };
    inline Shared& State()
    {
        static Shared s;
        return s;
    }
    inline void Publish(int side, const float rel[kJoints][12])
    {
        Shared& s = State();
        std::lock_guard<std::mutex> lock(s.mu);
        std::memcpy(s.rel[side], rel, sizeof(s.rel[side]));
        const DWORD now = GetTickCount();
        s.ms[side] = now ? now : 1;
    }
    inline bool Read(int side, float rel[kJoints][12], unsigned maxAgeMs)
    {
        Shared& s = State();
        std::lock_guard<std::mutex> lock(s.mu);
        if (!s.ms[side] || GetTickCount() - s.ms[side] > maxAgeMs)
            return false;
        std::memcpy(rel, s.rel[side], sizeof(s.rel[side]));
        return true;
    }
    // GetTickCount() of the last viewmodel draw that drew that hand.
    inline std::atomic<unsigned> g_DrawnMs[2]{};
}
