#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// First-person arms cut off cleanly behind the shirt cuff (user 2026-12-22:
// Blue Shift's watch was pressed into its sleeve). A viewmodel's arms run to
// the elbow; VR shows only the hands. Instead of squashing the forearm bones,
// its triangles are cut at a plane across the forearm and the end is closed
// as a sleeve opening (thin hem, dark inside a little way in),
// so everything in front of the plane (hand, watch, cuff) keeps its modelled
// shape. The cut is found from the model itself (bone names, vertex weights,
// where the sleeve starts): no per-game tables, any mod on Black Mesa's arm
// rig. Black Mesa's own game is never cut (bmvr::ClipModArms).
//
// Works in place on a model's .mdl / .vvd / .vtx data: triangles behind the
// cut give their vertex and index slots to the new edge and the cap, so no
// buffer grows. No game or Windows dependencies (host test:
// tools/tests/arm_clip_test.cpp).
namespace bmvr
{
    struct ArmClipResult
    {
        int arms = 0;       // arm ends cut (per arms model variant and side)
        int dropped = 0;    // triangles removed
        int split = 0;      // triangles cut at the plane
        int unsplit = 0;    // crossing triangles dropped whole (no free slots)
        int uncapped = 0;   // ends left open
        std::string info;   // one line per cut arm
        const char* why = nullptr; // nothing done: reason
    };

    // Every byte the cut changed, to put the caller's buffers back.
    class ArmClipUndo
    {
    public:
        void Poke(uint8_t* dst, const void* src, size_t n);
        void Restore();
        size_t Bytes() const { return m_Old.size(); }
        bool Empty() const { return m_Edits.empty(); }

    private:
        struct Edit { uint8_t* dst; size_t at, n; };
        std::vector<Edit> m_Edits;
        std::vector<uint8_t> m_Old;
    };

    // A dark spot of a material's texture (its name in the .mdl), for the
    // inside of the sleeve; false = none known (the cloth's own colour then).
    using DarkTexelFn = bool (*)(const char* material, float uv[2]);

    // cuffLength: how much sleeve stays behind the hand, model units from
    // where the sleeve starts. The .vvd must have its LOD fixups applied (or
    // none). Returns arms > 0 when something was cut.
    ArmClipResult ClipViewmodelArms(const uint8_t* mdl, uint8_t* vvd, uint8_t* vtx, float cuffLength, ArmClipUndo& undo,
        DarkTexelFn darkTexel = nullptr);
}
