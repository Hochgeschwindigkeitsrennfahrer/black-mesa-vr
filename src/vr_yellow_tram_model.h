#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// The yellow rail train (props_vehicles/oar_tram.mdl, end of On a Rail) has a T
// bar like the orange tram's, but its model is one rigid bone: nothing on it can
// move. studiorender gets a copy of the model with a second bone for the bar and
// its stem (LoadModel hook, hooks.cpp); the copy is also what the draws and the
// bullet decals of that model use (one bone and two are not mixed: decals are
// stored differently). The game's own model, with its animation and physics,
// stays as it is, and with the bone at rest the train looks like stock.
// No game or Windows dependencies (host test:
// tools/tests/yellow_tram_model_test.cpp).
namespace bmvr
{
    constexpr int kYellowTramHdrBytes = 2956;     // the stock .mdl
    constexpr int kYellowTramVtxBytes = 179609;   // the stock .vtx (dx90, dx80 and sw alike)
    constexpr int kYellowTramCopyBytes = 2960 + 2 * 216;
    constexpr int kYellowLeverVerts[2] = { 66, 52 };   // bar + stem, per LOD

    // The lever's turning point in the model's frame (front = -y): below the
    // slot of the quadrant it stands in. It tips about x.
    constexpr float kYellowLeverPivot[3] = { 18.77f, -34.3f, 71.f };

    // studiohdr_t of the stock train (checksum, name, one bone).
    bool IsStockYellowTram(const uint8_t* studioHdr);

    // The two-bone copy: header into hdrOut (kYellowTramCopyBytes, keep it as
    // long as the model is drawn), .vtx into vtxOut (needed only while the mesh is
    // built). vvd = the cached vertex data, fixups applied. False = not the
    // known layout, *why says what.
    bool BuildYellowTram(const uint8_t* studioHdr, const uint8_t* vvd, const uint8_t* vtx,
        uint8_t* hdrOut, std::vector<uint8_t>& vtxOut, const char** why);

    // Bone to world for both bones from the model's one: the lever tipped
    // forward (toward the front) by deg.
    void YellowTramBones(const float body[3][4], float deg, float (&out)[2][3][4]);
}
