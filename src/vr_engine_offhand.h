#pragma once

// The off hand drawn by the game as the viewmodel's own left hand, posed by
// the VR glove (user 2026-12-02: the mod's glove overlay is lit and shaded
// unlike the gun's own hands, so the off hand changed look whenever it took
// the gun). The glove pass (vr_hands.cpp) works out the hand as before and
// publishes every joint's source-bone frame relative to the off-hand
// controller; the viewmodel bone pass (hooks.cpp) keeps the gun's left hand
// and puts those frames on its L_ bones at the controller's pose of its own
// frame; the glove overlay then skips that hand. Guns without their own left
// hand, empty hands and the left-handed mode keep the glove overlay.

#include <Windows.h>

#include <atomic>
#include <cstring>
#include <mutex>

namespace EngineOffHand
{
    constexpr int kJoints = 16;
    // The glove's joint order (BmHands::Build): wrist, then thumb, index,
    // middle, ring, pinky, three segments each.
    inline const char* const kBoneNames[kJoints] = {
        "L_Wrist",
        "L_Thumb1", "L_Thumb2", "L_Thumb3",
        "L_Index1", "L_Index2", "L_Index3",
        "L_Middle1", "L_Middle2", "L_Middle3",
        "L_Ring1", "L_Ring2", "L_Ring3",
        "L_Pinky1", "L_Pinky2", "L_Pinky3",
    };

    struct Shared
    {
        std::mutex mu;
        float rel[kJoints][12]{}; // 3x4 rows, in the controller's frame (forward, right, up), world units
        unsigned ms = 0;
    };
    inline Shared& State()
    {
        static Shared s;
        return s;
    }
    inline void Publish(const float rel[kJoints][12])
    {
        Shared& s = State();
        std::lock_guard<std::mutex> lock(s.mu);
        std::memcpy(s.rel, rel, sizeof(s.rel));
        const DWORD now = GetTickCount();
        s.ms = now ? now : 1;
    }
    inline bool Read(float rel[kJoints][12], unsigned maxAgeMs)
    {
        Shared& s = State();
        std::lock_guard<std::mutex> lock(s.mu);
        if (!s.ms || GetTickCount() - s.ms > maxAgeMs)
            return false;
        std::memcpy(rel, s.rel, sizeof(s.rel));
        return true;
    }
    // GetTickCount() of the last viewmodel draw that drew the off hand.
    inline std::atomic<unsigned> g_DrawnMs{ 0 };
}
