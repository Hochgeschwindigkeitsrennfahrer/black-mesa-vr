#pragma once
#include <cstdint>

// Labels and gauges that lie too close on the surface behind them: 0.003 to
// 0.09 units, less than what depth keeps apart a few metres away, so they
// flicker or vanish as the head moves (also in the flat game, less visibly).
// While such a model's GPU mesh is built (LoadModel hook, hooks.cpp) those
// pieces sit 0.15 to 0.3 units (3 to 6 mm) further out; the cached .vvd gets
// its stock bytes back. Which vertices: vr_close_layers_data.inc, made by
// tools/bake_close_layers.py; found with tools/close_layers.py. Older fixes of
// the same kind: vr_console_meter_patch.h.
// No game or Windows dependencies (host test: tools/tests/close_layers_test.cpp).
namespace bmvr
{
    struct LayerRun { int first, count; float out[3]; };
    struct LayerModel
    {
        uint32_t checksum;
        const char* name;
        uint32_t hash;      // FNV-1a of the moved vertices' stock positions
        int verts, moved;
        const LayerRun* runs;
        int runCount;
    };

    // A stock model with such layers (studiohdr_t: checksum and name), or null.
    const LayerModel* FindLayerModel(const uint8_t* studioHdr);

    // Moves the layers in the model's .vvd; old = room for moved * 3 floats, gets the stock
    // positions. False = not the known vertices, nothing changed, *why says what.
    bool MoveLayers(const LayerModel& m, uint8_t* vvd, float* old, const char** why);
    void RestoreLayers(const LayerModel& m, uint8_t* vvd, const float* old);

    // Map overlays (stains, signs) whose material lacks the $decal that gives all the others
    // their depth offset. Only materials no map has on a wall itself. Takes the name as the
    // game lists it, map copies (maps/<map>/<name>_<x>_<y>_<z>) too.
    bool IsBareOverlayMaterial(const char* name);
}
