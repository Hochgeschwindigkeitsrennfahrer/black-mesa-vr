#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// Smoke, fog and other view-aligned sprites that face the player's position
// instead of copying the view axes (SpriteFace). No game dependencies:
// host-testable with tools/tests/sprite_face_test.cpp. See vr_sprite_face.h.
namespace bmvr
{
    // Added to the sprite shader: 4 constants from c246 (SpriteFaceConstants).
    constexpr unsigned kSpriteFaceConstReg = 246;
    constexpr unsigned kSpriteFaceConstCount = 4;

    struct SpriteFacePatchInfo
    {
        bool patched = false;
        uint32_t centreTemp = 0;   // first of the 7 temps added
        const char* why = "";      // not patched: what did not match
    };
    // Vertex shader bytecode that builds a view-space quad (three dp4 with
    // c[modelView..+2], corner added, four dp4 with c[proj..+3]).
    SpriteFacePatchInfo SpriteFacePatchBytecode(const uint32_t* code, int modelView, int proj, std::vector<uint32_t>& out);

    // One view as the sprites need it, all in view space (x right, y up,
    // z towards the viewer).
    struct SpriteFaceView
    {
        float player[3] = { 0.f, 0.f, 0.f };   // the point between the eyes
        float up[3] = { 0.f, 1.f, 0.f };       // world up
        float side[3] = { 1.f, 0.f, 0.f };     // world x: the "right" straight above/below
        float nearU = 0.f, farU = 0.f;         // view-aligned up to near, facing from far on
    };
    // view: row-major world -> view (3 rows of 4). player: world position.
    SpriteFaceView MakeSpriteFaceView(const float* view, const float player[3], float farU);
    // Eye position in world space of a row-major world -> view matrix.
    void ViewEyeOrigin(const float* view, float out[3]);
    // face = nullptr: constants that leave the patched shader at the game's quad.
    void SpriteFaceConstants(const SpriteFaceView* face, float out[16]);
    // Axes (right, up, normal) of a sprite with its centre at c.
    void SpriteFaceAxes(const SpriteFaceView& v, const float c[3], float axes[9]);
    // Quads of 4 consecutive vertices in view space; only squares parallel to
    // the view plane are turned (tracers, trails and other shapes are left
    // alone). Returns the number turned; skipped = the first quad left alone, or -1.
    int SpriteFaceQuads(const SpriteFaceView& v, void* positions, size_t stride, int vertexCount, int* skipped = nullptr);
}
