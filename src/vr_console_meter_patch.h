#pragma once
#include <cstddef>
#include <cstdint>

// Lab cabinets props_lab/console01a/b/c (start of Questionable Ethics): the
// three big meters at the top lie 0.018 units (0.35 mm) in front of the panel,
// less than what the vertex positions keep a few metres away and ~2000 units
// from the map origin, so the panel shows through them at random (also in the
// flat game). While the model's GPU mesh is built (LoadModel hook, hooks.cpp)
// the meters' front corners (face and rim) sit 0.3 units (6 mm) further out.
// No game or Windows dependencies (host test:
// tools/tests/console_meter_patch_test.cpp).
namespace bmvr
{
    constexpr int kConsoleMeterVerts = 36;   // 3 thin boxes: 4 front corners each, 3 vertices (normals) per corner

    // studiohdr_t of one of the three stock cabinets (checksum and name).
    bool IsStockLabConsole(const uint8_t* studioHdr);

    // The meters' x coordinates in the model's .vvd (vertexFileHeader_t, no
    // LOD fixups). False = not the known layout, *why says what.
    bool LocateConsoleMeters(const uint8_t* studioHdr, uint8_t* vvd, uint8_t* (&x)[kConsoleMeterVerts], const char** why);

    // The new x for a meter vertex.
    float ConsoleMeterX();
}
