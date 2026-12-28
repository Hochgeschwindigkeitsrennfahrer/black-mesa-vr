#pragma once
// Part of hooks.cpp (included inside its anonymous namespace, after WholeItem's helpers): the magazine pulled out of a
// dropped MP5, or picked up (vr_pickup.cpp). The item is w_9mmarclip, a block of 28 triangles; drawn in its place is the magazine of the
// gun in the hand (v_mp5, every other bone folded away), as large as one from the pouch (user 2026-12-26).
// Out of a shotgun: up to three of its shells in place of the box; a rocket in place of its canister. A glock's and a
// crossbow's only out of the player's gun (rounds noted); off the floor they are the items themselves. False: draw the item itself.
bool DrawPulledMag(void* ecx, void* state, const ModelRenderInfo_t& info, const void* itemBones)
{
    const auto refuse = [](const char* why) {
        static const char* s_why = nullptr;
        if (s_why != why)
            Game::logMsg("Pulled magazine: drawn as the item, %s", why);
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
    const int rounds = Hooks::m_VR ? Hooks::m_VR->PulledRounds(info.entity_index) : -1;
    const int shells = item == PulledMag::kShellBox && Hooks::m_VR ? std::clamp(rounds, 1, PulledMag::kShellsMost) : 0;
    const PulledMag::Fit* fit = shells ? &PulledMag::kShell : nullptr;
    for (const PulledMag::Fit& f : PulledMag::kFits)
        if (f.item == item)
            fit = &f;
    if (item == PulledMag::kRocket.item)
        fit = &PulledMag::kRocket;
    if (rounds >= 0)
        for (const PulledMag::Fit* f : { &PulledMag::kXbow, &PulledMag::kGlock })
            if (f->item == item)
                fit = f;
    if (!fit)
        return refuse("another item model");
    MdlCacheApi& mc = MdlCache();
    void* model = PrecachedModel(Hooks::m_Game->m_ModelInfo, fit->model);
    if (mc.state != 1 || !model)
        return refuse("the gun's model is not loaded");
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
        return refuse("another gun model than the one fitted");
    const int mag = FindStudioBoneIndex(w.hdr, fit->bone);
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
    float at[3], low = 0.f;
    if (fit->physCount > 0 && Hooks::m_VR)
    {
        // Lying: down onto what the item's own, unscaled collision model lies on.
        float up[3], gunUp[3];   // the item's axes, the gun bone's
        for (int c = 0; c < 3; ++c)
            up[c] = from[2][c] / len;
        for (int c = 0; c < 3; ++c)
            gunUp[c] = up[0] * fit->rot[0][c] + up[1] * fit->rot[1][c] + up[2] * fit->rot[2][c];
        const float drawn = from[2][0] * fit->itemMid[0] + from[2][1] * fit->itemMid[1] + from[2][2] * fit->itemMid[2];
        low = std::clamp(PulledMag::PhysLow(*fit, up) + PulledMag::DrawnBelow(*fit, gunUp, shells) * bmvr::g_ViewmodelScale - drawn, -12.f, 12.f)
            * Hooks::m_VR->PulledMagLying(info.entity_index);
    }
    for (int r = 0; r < 3; ++r)
    {
        at[r] = from[r][0] * fit->itemMid[0] + from[r][1] * fit->itemMid[1] + from[r][2] * fit->itemMid[2] + from[r][3] + (r == 2 ? low : 0.f);
        float (&m)[4] = bones[mag][r];
        for (int c = 0; c < 3; ++c)
            m[c] = (from[r][0] * fit->rot[0][c] + from[r][1] * fit->rot[1][c] + from[r][2] * fit->rot[2][c]) * size;
        m[3] = at[r] - (m[0] * fit->gunMid[0] + m[1] * fit->gunMid[1] + m[2] * fit->gunMid[2]);
        for (int b = 0; b < n; ++b)
            if (b != mag)
                bones[b][r][3] = at[r];
    }
    if (fit == &PulledMag::kXbow)
        for (int i = 0; i < std::min(rounds, static_cast<int>(std::size(PulledMag::kXbowBolts))); ++i)
            if (const int b = FindStudioBoneIndex(w.hdr, PulledMag::kXbowBolts[i].bone); b >= 0 && b < n)
                PulledMag::BoltAt(bones[mag], PulledMag::kXbowBolts[i], bones[b]);
    static_assert(PulledMag::kGlock.outline == ReloadGhost::kGlockMag && PulledMag::kFits[0].outline == ReloadGhost::kMp5Mag && PulledMag::kShell.outline == ReloadGhost::kShotgunShell
        && PulledMag::kXbow.outline == ReloadGhost::kXbowMag && PulledMag::kRocket.outline == ReloadGhost::kRocket, "outline parts");
    if (Hooks::m_VR && fit->outline >= 0)
        Hooks::m_VR->NotePulledMagDrawn(info.entity_index, &bones[mag][0][0], shells, len, fit->outline);   // for its outline and its hold
    w.model = model;
    float first[3][4];
    std::memcpy(first, bones[mag], sizeof(first));
    for (int i = 0; i < std::max(shells, 1); ++i)
    {
        if (shells)
            PulledMag::ShellAt(&first[0][0], i, &bones[mag][0][0]);
        DrawWholeItem(ecx, state, info, w, bones, fit->body);
    }
    static bool s_told[2] = {};
    if (!std::exchange(s_told[shells > 0], true))
        Game::logMsg("Pulled magazine: entity %d drawn with the gun's own %s (item scale %.3f, gun %.3f)", info.entity_index, shells ? "shells" : "magazine", len,
            bmvr::g_ViewmodelScale);
    return true;
}
