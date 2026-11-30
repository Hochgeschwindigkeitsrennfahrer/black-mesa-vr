#pragma once

#include <atomic>

// Reload guides (VrReloadGuides): a glowing orange hologram of the part the
// next manual-reload step needs, drawn on the gun (Titanfall 2 VR style):
// where the ejected magazine goes back in, then the slide / charging handle
// to pull, the shotgun loading port and pump, the frag grenade's pin ring.
// One step shows at a time, in reload order.
//
// The meshes are the gun's own parts (magazine bone + children, slide bone,
// ...), cut from the installed game's viewmodels at startup
// (BmHands::GhostPart), in their bone's own frame. The viewmodel bone code
// (hooks.cpp, render/record thread) publishes which part to show and the
// bone matrices it sits on; the glove draw (vr_hands.cpp) draws it additively
// with its own VHS-style hologram shader (vr_hand_renderer_d3d9.cpp).
namespace ReloadGhost
{
    enum Part : int
    {
        kNone = -1,
        kGlockMag = 0,
        kGlockSlide,
        kMp5Mag,
        kMp5Bolt,
        kShotgunShell, // a shell at the loading port (tube empty / shell in the hand)
        kShotgunPump,
        kXbowMag,
        kPin,          // frag grenade: rod + ring
        kCount,
    };
    constexpr int kMaxBones = 3;

    struct PartDef
    {
        const char* name;
        const char* model;              // viewmodel in bms_models_dir.vpk
        const char* bones[kMaxBones];   // palette order; nullptr = unused
        // Also take the triangles of the bones' descendants (magazine rounds,
        // crossbow bolts), placed in the bind pose relative to their ancestor.
        bool withChildren;
    };
    const PartDef& Def(int part);

    // Bone code -> glove draw. g_Ms = GetTickCount of the last publish
    // (0 = never); a stale publish (no gun drawn) hides the guide.
    extern std::atomic<int> g_Part;
    extern std::atomic<float> g_Bones[kMaxBones][12]; // bone-to-world 3x4 rows, as drawn
    extern std::atomic<float> g_Near;                 // 0..1: the hand is at the part
    extern std::atomic<unsigned> g_Ms;
    extern std::atomic<unsigned> g_SinceMs;           // when this part started showing (fade-in)

    // Which guide the hands' reload state asks for now (MagReload atomics),
    // kNone with the feature off. Grenade pin excluded (PinPart).
    int WantedGunPart();
    // kPin while the frag grenade's pin waits to be pulled, else kNone.
    int PinPart();
    // How close the left hand is to completing the step, 0..1.
    float Nearness(int part);

    // bones[i] = 3x4 rows for Def(part).bones[i] (null = identity, unused).
    void Publish(int part, const float* const* bones, float nearness);
    // Nothing to guide (keeps the timestamp fresh so a stale part never
    // flashes back).
    void PublishNone();

    // What one eye draws (MulticoreMode: copied into the frame's snapshot).
    struct GhostFrame
    {
        int part = kNone;
        float bones[kMaxBones][12]{};
        float nearness = 0.f;
        unsigned sinceMs = 0;
    };
    // Latest publish, if it is fresh (< 150 ms) and names a part.
    bool ReadLatest(GhostFrame& out);
}
