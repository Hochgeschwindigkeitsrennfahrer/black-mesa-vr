#pragma once
// Part of hooks.cpp (included inside its anonymous namespace, after WholeItem's helpers): the magazine pulled out of a
// dropped MP5 (vr_pickup.cpp). The item is w_9mmarclip, a block of 28 triangles; drawn in its place is the magazine of the
// gun in the hand (v_mp5, every other bone folded away), as large as one from the pouch (user 2026-12-26).
struct PulledMagFit
{
    unsigned item, gun;      // checksums: w_9mmarclip.mdl, v_mp5.mdl
    float rot[3][3];         // the gun model's Clip_New bone -> the item's model
    float gunMid[3], itemMid[3];
};
// The two meshes laid over each other: 0.28 / 0.20 units apart (Blue Shift), the item 1.75 / 1.29 times as large.
constexpr PulledMagFit kPulledMagFits[] = {
    { 0xf5ba4269u, 0xca752aaeu, { { 0.f, -0.2504f, -0.9681f }, { 0.f, -0.9681f, 0.2504f }, { -1.f, 0.f, 0.f } },
        { 0.f, -9.166f, -9.669f }, { 0.513f, 0.168f, 1.363f } },
    { 0x730722d1u, 0x7eb0362bu, { { 0.f, 0.1925f, -0.9813f }, { 0.f, -0.9813f, -0.1925f }, { -1.f, 0.f, 0.f } },
        { -0.011f, -0.25f, -0.467f }, { 0.12f, -0.024f, 0.662f } },
};

// False: draw the item itself.
bool DrawPulledMag(void* ecx, void* state, const ModelRenderInfo_t& info, const void* itemBones)
{
    const auto refuse = [](const char* why) {
        static const char* s_why = nullptr;
        if (s_why != why)
            Game::logMsg("Pulled MP5 magazine: drawn as the item, %s", why);
        s_why = why;
        return false;
    };
    const auto checksumOf = [](const unsigned char* hdr) {
        unsigned c = 0;
        BMVR_TRY { c = hdr ? *reinterpret_cast<const unsigned*>(hdr + 8) : 0; }
        __except (EXCEPTION_EXECUTE_HANDLER) { c = 0; }
        return c;
    };
    if (!itemBones || !Hooks::m_Game || !Hooks::m_Game->m_ModelInfo)
        return false;
    const unsigned item = checksumOf(ResolveStudioHdr(state));
    const PulledMagFit* fit = nullptr;
    for (const PulledMagFit& f : kPulledMagFits)
        if (f.item == item)
            fit = &f;
    if (!fit)
        return refuse("another item model");
    MdlCacheApi& mc = MdlCache();
    void* model = PrecachedModel(Hooks::m_Game->m_ModelInfo, "models/weapons/v_mp5.mdl");
    if (mc.state != 1 || !model)
        return refuse("v_mp5 is not loaded");
    WholeItemDraw w;
    BMVR_TRY
    {
        if (*reinterpret_cast<int*>(static_cast<unsigned char*>(model) + Offsets::kModelTType) == 3)
        {
            const unsigned handle = *reinterpret_cast<unsigned short*>(static_cast<unsigned char*>(model) + Offsets::kModelTStudioHandle);
            w.hdr = AsStudioHdr(mc.getStudioHdr(mc.cache, handle));
            w.hw = w.hdr ? mc.getHardwareData(mc.cache, handle) : nullptr;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { w.hdr = nullptr; }
    const int n = w.hdr ? StudioHdrNumBones(w.hdr) : 0;
    if (!w.hdr || !w.hw || n <= 0 || n > kMaxStudioBones || checksumOf(w.hdr) != fit->gun)
        return refuse("another v_mp5 than the one fitted");
    const int mag = FindStudioBoneIndex(w.hdr, "Clip_New");
    if (mag < 0 || mag >= n)
        return refuse("no magazine bone");
    float bones[kMaxStudioBones][3][4]{}, from[3][4];
    BMVR_TRY { std::memcpy(from, itemBones, sizeof(from)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    const float len = std::sqrt(from[0][0] * from[0][0] + from[1][0] * from[1][0] + from[2][0] * from[2][0]);
    if (!(len > 1e-3f))
        return false;
    // The item's first bone is its model's space in both. The magazine's middle goes where the item's is drawn.
    const float size = bmvr::g_ViewmodelScale / len;
    float at[3];
    for (int r = 0; r < 3; ++r)
    {
        at[r] = from[r][0] * fit->itemMid[0] + from[r][1] * fit->itemMid[1] + from[r][2] * fit->itemMid[2] + from[r][3];
        float (&m)[4] = bones[mag][r];
        for (int c = 0; c < 3; ++c)
            m[c] = (from[r][0] * fit->rot[0][c] + from[r][1] * fit->rot[1][c] + from[r][2] * fit->rot[2][c]) * size;
        m[3] = at[r] - (m[0] * fit->gunMid[0] + m[1] * fit->gunMid[1] + m[2] * fit->gunMid[2]);
        for (int b = 0; b < n; ++b)
            if (b != mag)
                bones[b][r][3] = at[r];
    }
    w.model = model;
    DrawWholeItem(ecx, state, info, w, bones);
    static bool s_told = false;
    if (!std::exchange(s_told, true))
        Game::logMsg("Pulled MP5 magazine: entity %d drawn with the gun's own magazine (item scale %.3f, gun %.3f)", info.entity_index, len,
            bmvr::g_ViewmodelScale);
    return true;
}
