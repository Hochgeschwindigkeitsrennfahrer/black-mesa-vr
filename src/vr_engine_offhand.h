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

    struct Published
    {
        float rel[2][kJoints][12]{}; // 3x4 rows, in the anchor's frame, world units
        unsigned ms[2]{};
        int anchor[2]{};
        bool pinned[2]{};
        float pinShift[2][3]{};
    };
    struct Shared : Published
    {
        std::mutex mu;
    };
    inline Shared& State()
    {
        static Shared s;
        return s;
    }
    // Both eyes of a pair draw the same pose: with MulticoreMode the glove pass publishes at any moment, also between the
    // two eyes' draws (one eye saw the hand still on the handle, the other already off it, 2026-12-24).
    inline thread_local Published t_Pair{};
    inline thread_local bool t_PairOn = false;
    inline void LatchPair()
    {
        Shared& s = State();
        std::lock_guard<std::mutex> lock(s.mu);
        t_Pair = s;
        t_PairOn = true;
    }
    inline void UnlatchPair() { t_PairOn = false; }
    // Who drew which hand in the stereo pair being recorded (game thread; cleared at its start), as eye bits (1 left eye,
    // 2 right eye). The pair's snapshot takes it along (VR::HandDrawSnap), so the glove pass of a frame asks about that
    // frame: with MulticoreMode the game thread is a frame ahead, and its "drawn" stamp for the next frame kept the glove
    // away in a frame where the game had no hand yet (a frame without hands on R3, user 2026-12-29).
    struct PairHands
    {
        uint8_t game[2]{};   // the game's hand in the glove's pose (NoteDrawn)
        uint8_t gun[2]{};    // the gun model's own hand
        uint8_t radio = 0;   // the satchel's detonator, with its own right hand
    };
    inline thread_local PairHands t_PairHands{};
    inline thread_local uint8_t t_EyeBit = 0;   // the eye being recorded (0 = no stereo eye)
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
    // kDoorHandle: a door handle the hand holds (VR::HeldDoorHandFrame): against the
    // controller the wrap lagged a frame and a fast hand went through the handle (2026-12-22).
    enum Anchor { kController = 0, kXbowKnob = 1, kGunWrist = 2, kGunMag = 3, kDoorHandle = 4 };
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
        Shared& shared = State();
        std::lock_guard<std::mutex> lock(shared.mu);
        const Published& s = t_PairOn ? t_Pair : shared;
        if (!s.ms[side] || GetTickCount() - s.ms[side] > maxAgeMs)
            return false;
        std::memcpy(rel, s.rel[side], sizeof(s.rel[side]));
        if (anchor)
            *anchor = s.anchor[side];
        return true;
    }
    // One box around the drawn hand (its 16 joints + 0.75 for the skin): middle in the
    // controller's frame (forward, right, up) and half size. False (and a 3-unit box a little
    // in front of the controller) without a fresh pose taken against the controller.
    inline bool HandBox(int side, float centre[3], float& half)
    {
        centre[0] = 1.5f;
        centre[1] = 0.f;
        centre[2] = -0.5f;
        half = 3.f;
        float rel[kJoints][12];
        int anchor = -1;
        if (!Read(side, rel, 250, &anchor) || anchor != kController)
            return false;
        float mid[3], most = 0.f, len = 0.f;
        for (int k = 0; k < 3; ++k)
        {
            float lo = 1e9f, hi = -1e9f;
            for (int j = 0; j < kJoints; ++j)
            {
                const float v = rel[j][k * 4 + 3];
                lo = v < lo ? v : lo;
                hi = v > hi ? v : hi;
            }
            most = hi - lo > most ? hi - lo : most;
            mid[k] = 0.5f * (lo + hi);
            len += (lo + hi) * (lo + hi);
        }
        if (!(most > 0.5f && most < 20.f && len < 30.f * 30.f))
            return false;
        std::memcpy(centre, mid, sizeof(mid));
        const float m = most * 0.5f + 0.75f;
        half = m < 1.5f ? 1.5f : m > 5.f ? 5.f : m;
        return true;
    }
    // The pin state of the last published pose (see t_GlovePin).
    inline bool ReadPin(int side, bool& pinned, float shift[3], unsigned maxAgeMs)
    {
        Shared& shared = State();
        std::lock_guard<std::mutex> lock(shared.mu);
        const Published& s = t_PairOn ? t_Pair : shared;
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
    // Frames (VR::m_PresentTick, advanced at Present on the render thread,
    // after that frame's viewmodel and glove passes).
    inline std::atomic<uint32_t> g_FrameTick{ 0 };
    inline std::atomic<uint32_t> g_DrawnTick[2]{};
    inline void NoteDrawn(int side)
    {
        const unsigned now = GetTickCount();
        t_PairHands.game[side] |= t_EyeBit;
        g_DrawnMs[side].store(now ? now : 1, std::memory_order_relaxed);
        g_DrawnTick[side].store(g_FrameTick.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    // The game drew that hand in this frame or the one before: the glove
    // overlay draws it otherwise, at most one frame after the game's hand is
    // gone. (This frame alone is not enough: with MulticoreMode the game's
    // draw is now and then stamped before the render thread's Present of the
    // frame before, which drew the glove over the game's hand for a frame,
    // headless trace 2026-12-14.) Was a 150 ms wait (40 ms while the
    // weapon was holstered for a pickup): a hand handed over from the game
    // to the glove was missing that long (user 2026-12-07: pickups; user
    // 2026-12-14: switching weapons, the satchel's detonator going away).
    // The game holstered the active weapon for a Use pickup (EF_NODRAW while
    // the grab controller runs; VR::RefreshHeldWeaponState): its viewmodel
    // draws no hands now, the viewmodel pass draws them itself
    // (Hooks::DrawGameHandsNoGun).
    inline std::atomic<bool> g_GameHandsHolstered{ false };
    inline bool DrawnRecently(int side)
    {
        return g_DrawnMs[side].load(std::memory_order_relaxed) != 0
            && g_FrameTick.load(std::memory_order_relaxed) - g_DrawnTick[side].load(std::memory_order_relaxed) <= 1;
    }
    // The satchel's detonator viewmodel (it draws its own right hand,
    // SatchelRadioToRightHand) drawn within the last `frames` frames
    // (0 = this frame; 1 allows the MulticoreMode stamp race above). Was 300 ms: the right hand was missing that long
    // after a detonation (user 2026-12-14).
    inline std::atomic<uint32_t> g_SatchelRadioTick{ 0 };
    inline std::atomic<bool> g_SatchelRadioSeen{ false };
    inline void NoteSatchelRadioDrawn()
    {
        t_PairHands.radio |= t_EyeBit;
        g_SatchelRadioTick.store(g_FrameTick.load(std::memory_order_relaxed), std::memory_order_relaxed);
        g_SatchelRadioSeen.store(true, std::memory_order_relaxed);
    }
    inline bool SatchelRadioOut(uint32_t frames)
    {
        return g_SatchelRadioSeen.load(std::memory_order_relaxed)
            && g_FrameTick.load(std::memory_order_relaxed) - g_SatchelRadioTick.load(std::memory_order_relaxed) <= frames;
    }
}
