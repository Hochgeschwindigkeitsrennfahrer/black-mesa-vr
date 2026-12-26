// Wet blood on the first-person models (see vr_wet_blood.h).

#include "vr_wet_blood.h"
#include "hevr_stains.h"

#include "bmvr_flags.h"
#include "bmvr_seh.h"
#include "vr_wet_blood_tex.h"
#include "game.h"
#include "hooks.h"
#include "offsets.h"
#include "sdk/sdk.h"
#include "vr.h"

#include <Windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace
{
    // Loose files in the game's own folder: FindMaterial only reads the game's
    // search paths. Written when missing or different.
    // One material per blood type of the game's proxy (client.dll 0x1055E18C:
    // red, yellow, slime), each naming its own texture; the glove's current
    // $detail texture picks one, none when it is none of them. (Swapping one
    // material's $basetexture at draw time drew the error texture over the
    // whole model, 2026-12-08.)
    // No $viewmodelhands (the glove's Black Mesa flag): with it the layer drew
    // the error texture over the whole model although the file loaded; the
    // suspicion (untested) is that it samples the blood $detail the game's
    // proxy fills on the glove, which this material has not.
    // $decal: the first try crashed in Black Mesa's VertexLitGeneric (null
    // shader API at shadow state setup, stdshader_dx9 0x566CC, 2026-12-08),
    // but the material was not precached then (see PrecacheMaterial); with
    // the precache it runs (headset, 2026-12-08).
    struct BloodType
    {
        const char* material;   // FindMaterial name of layer 0; layer 1 adds "_2"
        const char* file;       // loose file of layer 0 (relative to the game folder, without ".vmt")
        const char* texture;    // the proxy's texture for this type
        const char* normal;     // normal map made from that texture's alpha (thickness)
        const char* color;      // that texture darkened where thick, thin parts see-through
        float wet;              // shine and reflections, 1 = red's
    };
    constexpr int kNumTypes = 3;
    constexpr BloodType kTypes[kNumTypes] = {
        { "bmvr/wet_blood_red", "bms/materials/bmvr/wet_blood_red", "decals/bms_modelfx_red", "bmvr/wet_blood_red_n", "bmvr/wet_blood_red_c", 1.f },
        { "bmvr/wet_blood_yellow", "bms/materials/bmvr/wet_blood_yellow", "decals/bms_modelfx_yellow", "bmvr/wet_blood_yellow_n", "bmvr/wet_blood_yellow_c", 1.8f },
        { "bmvr/wet_blood_slime", "bms/materials/bmvr/wet_blood_slime", "decals/slime_splat_02", "bmvr/wet_blood_slime_n", "bmvr/wet_blood_slime_c", 1.8f },
    };
    // Files of earlier test builds (2026-12-08), removed at start.
    constexpr const char* kOldFiles[] = { "bms/materials/bmvr/wet_blood.vmt", "bms/materials/bmvr/wet_blood_red_a.vmt",
        "bms/materials/bmvr/wet_blood_yellow_a.vmt", "bms/materials/bmvr/wet_blood_slime_a.vmt" };

    // Layers drawn over the game's splat (test, user 2026-12-08: "layer it so
    // it looks more realistic"): 0 = the game's splat where it is, 1 = the
    // same splat turned, larger and shifted (kLayer1*), fainter, so the blood
    // is thicker where they overlap and less uniform.
    // Layer 1 off: on top of the full-strength layer 0 it covered nearly the
    // whole glove in even colour, "like untextured paint" (headset,
    // 2026-12-08). TODO: kLayersOn back to 2 if the textured layer 0 looks thin.
    constexpr int kLayers = 2;
    constexpr int kLayersOn = 1;
    constexpr float kLayer1Turn = 2.1f;     // radians
    constexpr float kLayer1Scale = 0.75f;   // texture coordinate scale (< 1 = larger splat)
    constexpr float kLayer1Shift[2] = { 0.37f, 0.21f };
    constexpr float kLayer1Alpha = 0.6f;    // of layer 0's

    std::string LayerName(const char* base, int layer, const char* ext)
    {
        std::string s = base;
        if (layer > 0)
            s += "_" + std::to_string(layer + 1);
        s += ext;
        return s;
    }

    // Translucent: the splat's alpha times $alpha blends it over the model, as
    // the game's own $detail (blend mode 2) blends it into the glove, so the
    // layer fades with the game's blood (alpha test popped off, 2026-12-08).
    // Normal map: made from the splat's own alpha (its thickness: raised
    // drops and rims), placed with the splat, its alpha the reflection mask.
    // The .vtf files are made at start from the game's splats
    // (vr_wet_blood_tex.cpp).
    // Tried before (headset, 2026-12-08): the glove's own (v_hand_normal)
    // drew its fabric seams and dots through the blood; a flat one looked like
    // glossy plastic; the game's blood pool (xen/blood_water00a) tiled over
    // the model still looked like a flat glossy texture.
    // Base texture: the splat darkened where thick, with darker rims and
    // clots, uneven tone and grain; the alien blood's colour fuller; the thin
    // parts fainter. Made there too.
    // Shine: small sharp highlights, weak head-on, strong at grazing angles;
    // broad ones (exponent 50, fresnel from 0.2) still looked like glossy
    // plastic (headset, 2026-12-08). The alien blood shines more (wet 1.8:
    // "doesn't look wet enough" at red's settings, 2026-12-08).
    std::string Num(float v)
    {
        char b[32];
        std::snprintf(b, sizeof(b), "%g", v);
        return b;
    }
    std::string Num3(float v)
    {
        return "[" + Num(v) + " " + Num(v) + " " + Num(v) + "]";
    }

    // wet: shine and reflection scale (BloodType::wet).
    std::string MaterialText(const char* texture, const char* normal, float wet)
    {
        std::string t;
        t += "// Written by Black Mesa VR (d3d9.dll) at start; rewritten when it differs. Wet layer drawn over\n";
        t += "// the game's blood on the first-person models (src/vr_wet_blood.cpp).\n";
        t += "\"VertexLitGeneric\"\n{\n";
        t += "\t\"$basetexture\" \"";
        t += texture;
        t += "\"\n";
        t += "\t\"$bumpmap\" \"";
        t += normal;
        t += "\"\n";
        t += "\t\"$bumptransform\" \"center .5 .5 scale 1 1 rotate 0 translate 0 0\"\n";
        t += "\t\"$nodecal\" \"1\"\n";
        t += "\t\"$multipass\" \"0\"\n";
        t += "\t\"$model\" \"1\"\n";
        t += "\t\"$envmap\" \"env_cubemap\"\n";
        t += "\t\"$normalmapalphaenvmapmask\" \"1\"\n";
        t += "\t\"$envmaptint\" \"" + Num3(0.1f * wet) + "\"\n";
        t += "\t\"$phong\" \"1\"\n";
        t += "\t\"$phongboost\" \"" + Num(3.f * wet) + "\"\n";
        t += "\t\"$phongexponent\" \"150\"\n";
        t += "\t\"$phongalbedotint\" \"1\"\n";
        t += "\t\"$phongfresnelranges\" \"[0.05 0.3 1]\"\n";
        t += "\t\"$translucent\" \"1\"\n";
        t += "\t\"$decal\" \"1\"\n";
        t += "}\n";
        return t;
    }

    struct Layer
    {
        void* material = nullptr;   // bmvr/wet_blood_<type>[_2]
        void* baseXform = nullptr;  // its $basetexturetransform
        void* bumpXform = nullptr;  // its $bumptransform (the same placement)
        void* alpha = nullptr;      // its $alpha
        float lastXform[16]{};
        float lastAlpha = -1.f;
        bool ok = false;
    };

    struct Wet
    {
        void* texture = nullptr;    // the game's texture for this blood type (FindTexture)
        Layer layer[kLayers];
        bool ok = false;            // layer 0 ok
    };

    struct Vars
    {
        void* glove = nullptr;          // the glove material these were found on
        void* detail = nullptr;         // glove $detail (texture)
        void* detailScale = nullptr;    // glove $detailscale
        void* detailFactor = nullptr;   // glove $detailblendfactor
        void* detailXform = nullptr;    // glove $detailtexturetransform
        Wet wet[kNumTypes];
        bool ok = false;
    };
    Vars g_Vars;
    bool g_Off = false;          // turned off for the session (logged once)
    bool g_FilesDone = false;

    void TurnOff(const char* why)
    {
        if (g_Off)
            return;
        g_Off = true;
        Game::logMsg("Wet blood: off (%s). Please report this.", why);
    }

    // A function in a vtable slot, only when it is the traced one.
    void* CheckedSlot(void* obj, int index, const char* module, uint32_t rva, const char* what)
    {
        const uintptr_t mod = reinterpret_cast<uintptr_t>(GetModuleHandleA(module));
        void* fn = nullptr;
        BMVR_TRY { fn = (*reinterpret_cast<void***>(obj))[index]; }
        __except (EXCEPTION_EXECUTE_HANDLER) { fn = nullptr; }
        if (!fn || !mod || reinterpret_cast<uintptr_t>(fn) != mod + rva)
        {
            static char s_why[160];
            std::snprintf(s_why, sizeof(s_why), "%s slot %d is %s+0x%X, not +0x%X: game update?", what, index, module,
                static_cast<unsigned>(fn && mod ? reinterpret_cast<uintptr_t>(fn) - mod : 0), rva);
            TurnOff(s_why);
            return nullptr;
        }
        return fn;
    }

    void* FindVar(void* material, const char* name)
    {
        if (!BMVR_OFFSET_OK(kIMaterial_FindVarVt))
            return nullptr;
        BMVR_TRY
        {
            using tFindVar = void*(__thiscall*)(void*, const char*, bool*, bool);
            bool found = false;
            void* var = reinterpret_cast<tFindVar>((*reinterpret_cast<void***>(material))[Offsets::kIMaterial_FindVarVt])(
                material, name, &found, false);
            return found ? var : nullptr;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return nullptr;
        }
    }

    void WriteFileIfDifferent(const char* path, const std::string& text)
    {
        std::string have;
        {
            std::ifstream in(path, std::ios::binary);
            if (in)
            {
                std::ostringstream ss;
                ss << in.rdbuf();
                have = ss.str();
            }
        }
        if (have == text)
            return;
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        Game::logMsg("Wet blood: %s %s", path, out ? "written" : "could not be written");
    }

    void* FindMaterialGuarded(void* findMat, void* materialSystem, const char* name)
    {
        BMVR_TRY
        {
            return reinterpret_cast<void*(__thiscall*)(void*, const char*, const char*, bool, const char*)>(findMat)(
                materialSystem, name, "Model textures", false, nullptr);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return nullptr;
        }
    }

    void WriteMaterialFiles()
    {
        g_FilesDone = true;
        for (const BloodType& t : kTypes)
            for (int l = 0; l < kLayersOn; ++l)
                WriteFileIfDifferent(LayerName(t.file, l, ".vmt").c_str(), MaterialText(t.color, t.normal, t.wet));
        std::error_code ec;
        for (const char* f : kOldFiles)
            if (std::filesystem::remove(f, ec))
                Game::logMsg("Wet blood: removed %s (old test build)", f);
    }

    // Precache a material found after the map load, on the game thread, as
    // the render context's Bind would at first use (offsets.h
    // kIMaterialInternal_*): drawn through the override before that, the
    // layer was the error texture (2026-12-08, the game's own glove material
    // drew fine). Returns whether it is precached.
    bool PrecacheMaterial(void* material)
    {
        const uintptr_t ms = reinterpret_cast<uintptr_t>(GetModuleHandleA("materialsystem.dll"));
        void** vt = nullptr;
        BMVR_TRY { vt = *reinterpret_cast<void***>(material); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        const uintptr_t rt = reinterpret_cast<uintptr_t>(vt[Offsets::kIMaterialInternal_GetRealTimeVersion / 4]);
        if (rt != ms + Offsets::kCMaterialGetRealTimeVersionRva && rt != ms + Offsets::kCMaterialQueueFriendlyGetRealTimeVersionRva)
        {
            TurnOff("material GetRealTimeVersion slot is not the traced function: game update?");
            return false;
        }
        void* real = nullptr;
        BMVR_TRY { real = reinterpret_cast<void*(__thiscall*)(void*)>(rt)(material); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        if (!real)
            return false;
        void* isPre = CheckedSlot(real, Offsets::kIMaterialInternal_IsPrecached / 4, "materialsystem.dll",
            Offsets::kCMaterialIsPrecachedRva, "material IsPrecached");
        void* addRef = CheckedSlot(real, Offsets::kIMaterialInternal_ArtificialAddRef / 4, "materialsystem.dll",
            Offsets::kCMaterialArtificialAddRefRva, "material ArtificialAddRef");
        void* pre = CheckedSlot(real, Offsets::kIMaterialInternal_Precache / 4, "materialsystem.dll",
            Offsets::kCMaterialPrecacheRva, "material Precache");
        if (!isPre || !addRef || !pre)
            return false;
        BMVR_TRY
        {
            using tBool = bool(__thiscall*)(void*);
            using tVoid = void(__thiscall*)(void*);
            if (!reinterpret_cast<tBool>(isPre)(real))
            {
                reinterpret_cast<tVoid>(addRef)(real);
                reinterpret_cast<tVoid>(pre)(real);
            }
            return reinterpret_cast<tBool>(isPre)(real);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    int VarType(void* var)
    {
        int t = -1;
        BMVR_TRY { t = reinterpret_cast<const unsigned char*>(var)[Offsets::kIMaterialVar_TypeOffset] & 0xf; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        return t;
    }

    bool VarFloats(void* var, float* out, int n)
    {
        BMVR_TRY
        {
            std::memcpy(out, reinterpret_cast<const unsigned char*>(var) + Offsets::kIMaterialVar_VecValOffset, n * sizeof(float));
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    // One layer's material: found, checked that its file loaded, precached.
    void PrepareLayer(Layer& L, void* findMat, void* materialSystem, const std::string& name)
    {
        L.material = FindMaterialGuarded(findMat, materialSystem, name.c_str());
        // The file read as written: a VertexLitGeneric with phong. A file
        // the game could not read gives its error material (purple
        // checker, an UnlitGeneric that has $basetexturetransform too, but
        // no $phongexponent): drawn over the whole model, 2026-12-08.
        bool loaded = false;
        if (L.material)
        {
            loaded = FindVar(L.material, "$phongexponent") != nullptr;
            L.baseXform = FindVar(L.material, "$basetexturetransform");
            L.bumpXform = FindVar(L.material, "$bumptransform");
            L.alpha = FindVar(L.material, "$alpha");
        }
        if (L.material && !loaded)
            Game::logMsg("Wet blood: %s did not load (the game's error material); a file written this session "
                "is read from the next start", name.c_str());
        const bool pre = loaded && PrecacheMaterial(L.material);
        if (!pre && loaded)
            Game::logMsg("Wet blood: %s could not be precached: not drawn", name.c_str());
        L.ok = L.material && loaded && pre && L.baseXform && L.bumpXform && L.alpha;
    }

    // The model once more with a layer's material, placed and faded.
    bool DrawLayer(Layer& L, const float* xform, float alpha, void* setOverride, WetBlood::DrawFn draw, void* modelRender,
        void* state, const ModelRenderInfo_t& info, void* bones)
    {
        void* setMat = CheckedSlot(L.baseXform, Offsets::kIMaterialVar_SetMatrixValueVt, "materialsystem.dll",
            Offsets::kCMaterialVarSetMatrixValueRva, "material var SetMatrixValue");
        void* setFloat = CheckedSlot(L.alpha, Offsets::kIMaterialVar_SetFloatValueVt, "materialsystem.dll",
            Offsets::kCMaterialVarSetFloatValueRva, "material var SetFloatValue");
        if (!setMat || !setFloat)
            return false;
        BMVR_TRY
        {
            if (std::memcmp(L.lastXform, xform, sizeof(L.lastXform)) != 0)
            {
                reinterpret_cast<void(__thiscall*)(void*, const float*)>(setMat)(L.baseXform, xform);
                reinterpret_cast<void(__thiscall*)(void*, const float*)>(setMat)(L.bumpXform, xform);
                std::memcpy(L.lastXform, xform, sizeof(L.lastXform));
            }
            if (alpha != L.lastAlpha)
            {
                reinterpret_cast<void(__thiscall*)(void*, float)>(setFloat)(L.alpha, alpha);
                L.lastAlpha = alpha;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            TurnOff("fault setting the wet layer");
            return false;
        }
        using tOverride = void(__thiscall*)(void*, void*, int);
        BMVR_TRY
        {
            reinterpret_cast<tOverride>(setOverride)(modelRender, L.material, 0);
            draw(modelRender, state, info, bones);
            reinterpret_cast<tOverride>(setOverride)(modelRender, nullptr, 0);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            BMVR_TRY { reinterpret_cast<tOverride>(setOverride)(modelRender, nullptr, 0); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
            TurnOff("fault drawing the wet layer");
            return false;
        }
        return true;
    }

    bool Wanted()
    {
        return bmvr::g_WetBlood || (bmvr::g_HevrNativeBody && bmvr::g_HevrGameBody && bmvr::g_HevrStains);
    }
}

// Developer row "Wet blood on hands and guns (test)" (bmvr::g_WetBlood, off
// by default): the layer draws wet splats where the blood is and fades with
// it (headset, 2026-12-08: "I like that").

void WetBlood::Prepare(void* gloveMaterial)
{
    if (!Wanted() || g_Off || !gloveMaterial || g_Vars.glove == gloveMaterial)
        return;
    // Its textures first (worker thread, once; vr_wet_blood_tex.cpp): a
    // material found before they are on disk would keep the error texture.
    if (!WetBloodTex::Ready())
    {
        if (WetBloodTex::Failed())
            g_Off = true;   // the worker logged why
        return;
    }
    Game* game = Hooks::m_Game;
    if (!game || !game->m_MaterialSystem)
        return;
    if (!g_FilesDone)
        WriteMaterialFiles();
    g_Vars = Vars{};
    g_Vars.glove = gloveMaterial;
    void* findMat = CheckedSlot(game->m_MaterialSystem, Offsets::kIMaterialSystem_FindMaterialVt, "materialsystem.dll",
        Offsets::kMaterialSystemFindMaterialRva, "material system FindMaterial");
    void* findTex = CheckedSlot(game->m_MaterialSystem, Offsets::kIMaterialSystem_FindTextureVt, "materialsystem.dll",
        Offsets::kMaterialSystemFindTextureRva, "material system FindTexture");
    if (!findMat || !findTex)
        return;
    Vars v;
    v.glove = gloveMaterial;
    v.detail = FindVar(gloveMaterial, "$detail");
    v.detailScale = FindVar(gloveMaterial, "$detailscale");
    v.detailFactor = FindVar(gloveMaterial, "$detailblendfactor");
    v.detailXform = FindVar(gloveMaterial, "$detailtexturetransform");
    int ready = 0;
    for (int i = 0; i < kNumTypes; ++i)
    {
        Wet& w = v.wet[i];
        BMVR_TRY
        {
            // As the proxy finds them (client.dll 0x24AF05): "Model textures", complain.
            w.texture = reinterpret_cast<void*(__thiscall*)(void*, const char*, const char*, bool, int)>(findTex)(
                game->m_MaterialSystem, kTypes[i].texture, "Model textures", false, 0);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            w.texture = nullptr;
        }
        for (int l = 0; l < kLayersOn; ++l)
            PrepareLayer(w.layer[l], findMat, game->m_MaterialSystem, LayerName(kTypes[i].material, l, ""));
        w.ok = w.texture && w.layer[0].ok;
        ready += w.ok ? 1 : 0;
    }
    v.ok = ready > 0 && v.detail && v.detailScale && v.detailFactor && v.detailXform;
    g_Vars = v;
    Game::logMsg("Wet blood: %s (glove vars %d%d%d%d; layers ok red %d%d, yellow %d%d, slime %d%d)",
        v.ok ? "ready" : "not ready", v.detail ? 1 : 0, v.detailScale ? 1 : 0, v.detailFactor ? 1 : 0,
        v.detailXform ? 1 : 0, v.wet[0].ok ? 1 : 0, v.wet[0].layer[1].ok ? 1 : 0, v.wet[1].ok ? 1 : 0,
        v.wet[1].layer[1].ok ? 1 : 0, v.wet[2].ok ? 1 : 0, v.wet[2].layer[1].ok ? 1 : 0);
}

bool WetBlood::StainReady(int type)
{
    return !g_Off && g_Vars.ok && type >= 0 && type < kNumTypes && g_Vars.wet[type].ok;
}

void WetBlood::DrawStain(int type, float strength, DrawFn draw, void* modelRender, void* state, const ModelRenderInfo_t& info, void* bones)
{
    if (!StainReady(type) || !draw || !modelRender)
        return;
    void* setOverride = CheckedSlot(modelRender, Offsets::kIVModelRender_ForcedMaterialOverride / 4, "engine.dll",
        Offsets::kModelRenderForcedMaterialOverrideRva, "model render ForcedMaterialOverride");
    if (!setOverride)
        return;
    // The splat's place on the suit as in the mod's own body shader (HEVR_COAT, vr_hand_renderer_d3d9.cpp).
    static const float kPlace[16] = { 2.5f, 0.f, 0.f, -0.75f, 0.f, 2.5f, 0.f, -0.75f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f };
    static bool s_logged = false;
    if (DrawLayer(g_Vars.wet[type].layer[0], kPlace, strength, setOverride, draw, modelRender, state, info, bones) && !s_logged)
    {
        s_logged = true;
        Game::logMsg("Wet blood: stain on the player body (%s, %.2f)", kTypes[type].material, strength);
    }
}

void WetBlood::DrawAfter(DrawFn draw, void* modelRender, void* state, const ModelRenderInfo_t& info, void* bones)
{
    Vars& v = g_Vars;
    if (!bmvr::g_WetBlood || g_Off || !v.ok || !draw || !modelRender)
        return;
    // Blood on the glove: the proxy's fade (0 = none; 0.75 fresh red / yellow, 1 fresh slime).
    // The game holds it ~40 s, then fades it in ~1.5 s (log, 2026-12-08: "it
    // instantly vanishes"). The wet layer fades on its own over kLingerMs from
    // the last full blend, on the last splat place and type, after the game's
    // stain is gone.
    constexpr DWORD kLingerMs = 8000;
    static int s_wi = -1;           // index into v.wet of the last blood drawn
    static float s_m[4][4];         // its place, scale folded in
    static void* s_glove = nullptr; // the glove material it was read from
    static DWORD s_fullMs = 0;      // last time the blend was full
    const DWORD now = GetTickCount();
    auto linger = [&]() {
        const DWORD t = now - s_fullMs;
        return t >= kLingerMs ? 0.f : 1.f - static_cast<float>(t) / static_cast<float>(kLingerMs);
    };
    float factor = 0.f;
    const bool blood = VarType(v.detailFactor) == 0 && VarFloats(v.detailFactor, &factor, 1) && factor > 0.03f;
    void* override_ = CheckedSlot(modelRender, Offsets::kIVModelRender_ForcedMaterialOverride / 4, "engine.dll",
        Offsets::kModelRenderForcedMaterialOverrideRva, "model render ForcedMaterialOverride");
    if (!override_)
        return;
    Wet* w = nullptr;
    float m[4][4];
    float scale[2] = { 1.f, 1.f };
    float alpha = 0.f;
    static int previousType=-1;
    static float previousX=0,previousY=0;
    if(!blood)previousType=-1;
    if (!blood)
    {
        if (s_wi < 0 || s_glove != v.glove || !v.wet[s_wi].ok)
            return;
        alpha = linger();
        if (!(alpha > 0.01f))
        {
            s_wi = -1;
            return;
        }
        w = &v.wet[s_wi];
        std::memcpy(m, s_m, sizeof(m));
    }
    else
    {
        void* getTex = CheckedSlot(v.detail, Offsets::kIMaterialVar_GetTextureValueVt, "materialsystem.dll",
            Offsets::kCMaterialVarGetTextureValueRva, "material var GetTextureValue");
        void* getMat = CheckedSlot(v.detailXform, Offsets::kIMaterialVar_GetMatrixValueVt, "materialsystem.dll",
            Offsets::kCMaterialVarGetMatrixValueRva, "material var GetMatrixValue");
        if (!getTex || !getMat)
            return;
        void* tex = nullptr;
        BMVR_TRY
        {
            tex = reinterpret_cast<void*(__thiscall*)(void*)>(getTex)(v.detail);
            const float* src = reinterpret_cast<const float*(__thiscall*)(void*)>(getMat)(v.detailXform);
            if (!tex || !src)
                return;
            std::memcpy(m, src, sizeof(m));
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            TurnOff("fault reading the glove's blood");
            return;
        }
        // Which blood: the glove's texture is one of the game's three, else nothing.
        for (Wet& c : v.wet)
            if (c.ok && c.texture == tex)
                w = &c;
        if (!w)
        {
            static void* s_logged[4]{};
            static int s_logs = 0;
            bool seen = false;
            for (void* p : s_logged)
                seen = seen || p == tex;
            if (!seen && s_logs < 4)
            {
                s_logged[s_logs++] = tex;
                Game::logMsg("Wet blood: the glove's blood texture %p is none of the game's three: not drawn", tex);
            }
            return;
        }
        // The splat's place: the glove's detail transform with its scale folded
        // in, as the shader does (SetVertexShaderTextureScaledTransform).
        {
            const int t = VarType(v.detailScale);
            float s[2]{};
            if (t == 2 && VarFloats(v.detailScale, s, 2))
            {
                scale[0] = s[0];
                scale[1] = s[1];
            }
            else if ((t == 0 || t == 4) && VarFloats(v.detailScale, s, 1))
                scale[0] = scale[1] = s[0];
        }
        m[0][0] *= scale[0];
        m[0][1] *= scale[1];
        m[1][0] *= scale[0];
        m[1][1] *= scale[1];
        m[0][3] *= scale[0];
        m[1][3] *= scale[1];
        // The game's blend, along a square root, or the layer's own fade.
        if (factor >= 0.7f)
            s_fullMs = now;
        const float fresh = factor / 0.75f;
        const float game = fresh >= 1.f ? 1.f : std::sqrt(fresh);
        const float own = linger();
        alpha = game > own ? game : own;
        s_wi = static_cast<int>(w - v.wet);
        // Observe a new game proxy stamp once, independent of eye count.
        if(bmvr::g_HevrNativeBody && bmvr::g_HevrStains && (s_wi!=previousType ||
            std::abs(previousX-m[0][3])>.001f || std::abs(previousY-m[1][3])>.001f)){
            hevr::coat.hit(s_wi,GetTickCount64());
            previousType=s_wi;previousX=m[0][3];previousY=m[1][3];
        }
        std::memcpy(s_m, m, sizeof(s_m));
        s_glove = v.glove;
    }
    // Layer 1: the splat coordinates turned about the texture centre, scaled
    // and shifted after the glove's transform.
    float m1[4][4];
    {
        const float c = std::cos(kLayer1Turn) * kLayer1Scale, s = std::sin(kLayer1Turn) * kLayer1Scale;
        const float e[2][3] = {
            { c, -s, 0.5f - (c * 0.5f - s * 0.5f) + kLayer1Shift[0] },
            { s, c, 0.5f - (s * 0.5f + c * 0.5f) + kLayer1Shift[1] },
        };
        std::memcpy(m1, m, sizeof(m1));
        for (int r = 0; r < 2; ++r)
            for (int col = 0; col < 4; ++col)
                m1[r][col] = e[r][0] * m[0][col] + e[r][1] * m[1][col] + (col == 3 ? e[r][2] : 0.f);
    }
    // The blend is logged as it changes (steps of 0.05, at most 60 lines).
    {
        static int s_lastStep = -1;
        static int s_stepLogs = 0;
        static DWORD s_lastMs = 0;
        const int step = static_cast<int>(factor / 0.05f);
        if (step != s_lastStep && s_stepLogs < 60)
        {
            ++s_stepLogs;
            Game::logMsg("Wet blood: blend %.3f (layer alpha %.2f), %.1f s since the last step", factor, alpha,
                s_lastStep < 0 ? 0.0 : (now - s_lastMs) / 1000.0);
            s_lastStep = step;
            s_lastMs = now;
        }
    }
    const float alphas[kLayers] = { alpha, alpha * kLayer1Alpha };
    const float* xforms[kLayers] = { &m[0][0], &m1[0][0] };
    int drawn = 0;
    for (int l = 0; l < kLayersOn; ++l)
        if (w->layer[l].ok && DrawLayer(w->layer[l], xforms[l], alphas[l], override_, draw, modelRender, state, info, bones))
            ++drawn;
    if (drawn == 0)
        return;
    static int s_logs = 0;
    if (s_logs < 3)
    {
        ++s_logs;
        Game::logMsg("Wet blood: drawn (%s, %d layers, blend %.2f, alpha %.2f, scale %.2f, offset %.3f %.3f)",
            kTypes[w - v.wet].material, drawn, factor, alpha, scale[0], m[0][3], m[1][3]);
    }
}
