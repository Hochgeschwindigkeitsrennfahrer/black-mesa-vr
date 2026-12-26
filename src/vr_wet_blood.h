#pragma once

// Wet blood on the first-person models (test, user 2026-12-08: the game's
// blood on the gloves and guns is a flat splat). The game's ModelDetailFx
// proxy only paints the splat into the colour ($detail, blend mode 2), so it
// takes the glove's dull cloth sheen. After each viewmodel draw the same model
// is drawn once more with a bmvr/wet_blood_<type> material: a darker, grainier
// copy of the splat with a normal map from its thickness (vr_wet_blood_tex.cpp),
// translucent, with small sharp highlights, placed with the glove's current
// $detail transform and scale, fading with the game's blood. Off unless the
// developer row is on (bmvr::g_WetBlood).

struct ModelRenderInfo_t;

namespace WetBlood
{
    using DrawFn = void(__thiscall*)(void* modelRender, void* state, const ModelRenderInfo_t& info, void* bones);

    // Game thread, outside rendering (CreateMove): writes the material file
    // once, finds the material when the glove material changes.
    void Prepare(void* gloveMaterial);

    // Right after a viewmodel's draw, with the same arguments: the wet layer,
    // when the glove has blood on it. Fail soft (logs once, then nothing).
    void DrawAfter(DrawFn draw, void* modelRender, void* state, const ModelRenderInfo_t& info, void* bones);

    // A stain on the player body the game drew (DrawGameBody, hooks.cpp): type 0 red, 1 yellow, 2 slime (hevr::coat).
    bool StainReady(int type);
    void DrawStain(int type, float strength, DrawFn draw, void* modelRender, void* state, const ModelRenderInfo_t& info, void* bones);
}
