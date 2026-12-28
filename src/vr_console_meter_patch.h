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
//
// Pin board props_am/post_board (bm_c1a0a washroom and ~60 more on other maps):
// its cork is one flat panel at x -0.25, there 0.05 units (1.3 mm) in front of
// the wall: from 16 m the wall showed through it, the notes stayed (user
// 2026-12-24). All of the board but its back edge (x -0.75) goes 0.3 units out.
// The loose notes start only 0.1 (2.5 mm) above the cork, which showed through
// them at 45 m (background01, the first main menu: 32-bit vertex math ~9000
// units from the map origin is off by up to ~0.5 units of depth there). They
// and the pin heads go another 0.48 out, all by the same amount.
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

    constexpr int kPinBoardVerts = 330;   // all of the model's
    constexpr float kPinBoardForward = 0.3f;
    bool IsStockPinBoard(const uint8_t* studioHdr);
    float PinBoardX(float x);   // the new x for a vertex
    // As LocateConsoleMeters: the x coordinates that move; how many, 0 = not the known layout.
    int LocatePinBoard(const uint8_t* studioHdr, uint8_t* vvd, uint8_t* (&x)[kPinBoardVerts], const char** why);
}
