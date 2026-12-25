#include "vr_held_water.h"
#include "bmvr_flags.h"
#include "bmvr_prof.h"
#include "game.h"
#include <d3d9.h>
#include <cmath>
#include <string>

bool VrCompileHlsl(IDirect3DDevice9* device, const char* source, bool vertex, void** outShader, std::string& outError);   // vr_hand_renderer_d3d9.cpp

namespace
{
    constexpr DWORD kSurface = 0x1, kHeld = 0x2;   // stencil: the viewmodel pass writes 0xF0, the gloves 0x80..0x10
    constexpr float kQuadHalf = 120.f;             // units around the eye: an arm and a gun reach
    constexpr float kSlack = 0.5f;                 // units: the drawn surface against its height

    const char* kVs = R"HLSL(
float4 gRows[4] : register(c0);
float4 main(float3 p : POSITION0) : POSITION0
{
    float4 v = float4(p, 1.0);
    return float4(dot(v, gRows[0]), dot(v, gRows[1]), dot(v, gRows[2]), dot(v, gRows[3]));
}
)HLSL";
    const char* kPs = R"HLSL(
sampler2D gWater : register(s0);
float4 gParam : register(c0);   // xy = 1 / eye size, z = share of the water
float4 main(float2 at : VPOS) : COLOR0
{
    return float4(tex2D(gWater, (at + 0.5) * gParam.xy).rgb, gParam.z);
}
)HLSL";

    IDirect3DVertexShader9* g_Vs = nullptr;
    IDirect3DPixelShader9* g_Ps = nullptr;
    IDirect3DStateBlock9* g_Block = nullptr;
    IDirect3DTexture9* g_Water[2]{};
    UINT g_W = 0, g_H = 0;
    D3DFORMAT g_Format = D3DFMT_UNKNOWN;
    HeldWater::View g_View[2];
    bool g_Lifted[2]{};
    bool g_Failed = false;

    template <class T> void Drop(T*& p)
    {
        if (p)
            p->Release();
        p = nullptr;
    }

    void Fail(const char* what)
    {
        g_Failed = true;
        Game::logMsg("Held things under water: %s, off this session", what);
    }

    bool Ready(IDirect3DDevice9* device, const D3DSURFACE_DESC& eye)
    {
        std::string error;
        if (!g_Vs && !VrCompileHlsl(device, kVs, true, reinterpret_cast<void**>(&g_Vs), error))
            return Fail(error.c_str()), false;
        if (!g_Ps && !VrCompileHlsl(device, kPs, false, reinterpret_cast<void**>(&g_Ps), error))
            return Fail(error.c_str()), false;
        if (!g_Block && FAILED(device->CreateStateBlock(D3DSBT_ALL, &g_Block)))
            return Fail("no state block"), false;
        const UINT w = eye.Width / 2, h = eye.Height / 2;
        if (w != g_W || h != g_H || eye.Format != g_Format)
        {
            Drop(g_Water[0]);
            Drop(g_Water[1]);
            g_W = w;
            g_H = h;
            g_Format = eye.Format;
        }
        for (auto& tex : g_Water)
            if (!tex && FAILED(device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, eye.Format, D3DPOOL_DEFAULT, &tex, nullptr)))
                return Fail("no texture for the water picture"), false;
        return true;
    }

    // A level square at height z around the eye.
    void Quad(IDirect3DDevice9* device, const HeldWater::View& v, float z)
    {
        const float x0 = v.eye.x - kQuadHalf, x1 = v.eye.x + kQuadHalf, y0 = v.eye.y - kQuadHalf, y1 = v.eye.y + kQuadHalf;
        const float p[4][3] = { { x0, y0, z }, { x1, y0, z }, { x0, y1, z }, { x1, y1, z } };
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, p, sizeof(p[0]));
    }

    void Stencil(IDirect3DDevice9* device, D3DCMPFUNC func, DWORD ref, DWORD test, DWORD write, D3DSTENCILOP pass)
    {
        device->SetRenderState(D3DRS_STENCILFUNC, func);
        device->SetRenderState(D3DRS_STENCILREF, ref);
        device->SetRenderState(D3DRS_STENCILMASK, test);
        device->SetRenderState(D3DRS_STENCILWRITEMASK, write);
        device->SetRenderState(D3DRS_STENCILPASS, pass);
    }

    void Depth(IDirect3DDevice9* device, D3DCMPFUNC func, bool write, bool atEnd)
    {
        D3DVIEWPORT9 vp{};
        device->GetViewport(&vp);
        vp.MinZ = atEnd ? 1.f : 0.f;   // atEnd: the quad's pixels are at the far end, whatever its height
        vp.MaxZ = 1.f;
        device->SetViewport(&vp);
        device->SetRenderState(D3DRS_ZFUNC, func);
        device->SetRenderState(D3DRS_ZWRITEENABLE, write);
    }

    void Begin(IDirect3DDevice9* device, const HeldWater::View& v, UINT w, UINT h)
    {
        g_Block->Capture();
        D3DVIEWPORT9 vp{ 0, 0, w, h, 0.f, 1.f };
        device->SetViewport(&vp);
        const struct { D3DRENDERSTATETYPE state; DWORD value; } states[] = {
            { D3DRS_ZENABLE, TRUE }, { D3DRS_CULLMODE, D3DCULL_NONE }, { D3DRS_FILLMODE, D3DFILL_SOLID },
            { D3DRS_ALPHATESTENABLE, FALSE }, { D3DRS_ALPHABLENDENABLE, FALSE }, { D3DRS_SEPARATEALPHABLENDENABLE, FALSE },
            { D3DRS_FOGENABLE, FALSE }, { D3DRS_SRGBWRITEENABLE, FALSE }, { D3DRS_CLIPPLANEENABLE, 0 },
            { D3DRS_SCISSORTESTENABLE, FALSE }, { D3DRS_COLORWRITEENABLE, 0 }, { D3DRS_DEPTHBIAS, 0 },
            { D3DRS_SLOPESCALEDEPTHBIAS, 0 }, { D3DRS_STENCILENABLE, TRUE }, { D3DRS_TWOSIDEDSTENCILMODE, FALSE },
            { D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP }, { D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP },
        };
        for (const auto& s : states)
            device->SetRenderState(s.state, s.value);
        device->SetFVF(D3DFVF_XYZ);
        device->SetVertexShader(g_Vs);
        device->SetPixelShader(g_Ps);
        device->SetVertexShaderConstantF(0, v.rows.data(), 4);
    }
}

void HeldWater::Lift(IDirect3DDevice9* device, int eye, const View& view)
{
    if (!device || g_Failed || eye < 1 || eye > 2)
        return;
    BMVR_PROF("held water: lift");
    const int i = eye - 1;
    g_Lifted[i] = false;
    IDirect3DSurface9 *color = nullptr, *copy = nullptr;
    D3DSURFACE_DESC desc{};
    if (SUCCEEDED(device->GetRenderTarget(0, &color)) && color && SUCCEEDED(color->GetDesc(&desc)) && Ready(device, desc)
        && SUCCEEDED(g_Water[i]->GetSurfaceLevel(0, &copy)) && SUCCEEDED(device->StretchRect(color, nullptr, copy, nullptr, D3DTEXF_LINEAR)))
    {
        g_View[i] = view;
        Begin(device, view, desc.Width, desc.Height);
        // The surface: at its height, give or take the slack (what stands in front or behind keeps its depth).
        Depth(device, D3DCMP_LESSEQUAL, false, false);
        Stencil(device, D3DCMP_ALWAYS, kSurface, 0xFF, kSurface | kHeld, D3DSTENCILOP_REPLACE);
        Quad(device, view, view.z + kSlack);
        Stencil(device, D3DCMP_ALWAYS, 0, 0xFF, kSurface, D3DSTENCILOP_REPLACE);
        Quad(device, view, view.z - kSlack);
        Depth(device, D3DCMP_ALWAYS, true, true);
        Stencil(device, D3DCMP_EQUAL, kSurface, kSurface, 0, D3DSTENCILOP_KEEP);
        Quad(device, view, view.z);
        g_Block->Apply();
        g_Lifted[i] = true;
        static bool s_logged = false;
        if (!s_logged)
            Game::logMsg("Held things under water: on, surface at z %.1f, eye %.1f above it", view.z, view.eye.z - view.z);
        s_logged = true;
    }
    Drop(copy);
    Drop(color);
}

void HeldWater::Finish(IDirect3DDevice9* device, int eye)
{
    if (!device || eye < 1 || eye > 2 || !g_Lifted[eye - 1])
        return;
    BMVR_PROF("held water: finish");
    const int i = eye - 1;
    g_Lifted[i] = false;
    IDirect3DSurface9* color = nullptr;
    D3DSURFACE_DESC desc{};
    if (FAILED(device->GetRenderTarget(0, &color)) || !color)
        return;
    color->GetDesc(&desc);
    Drop(color);
    const View& v = g_View[i];
    Begin(device, v, desc.Width, desc.Height);
    // Held things: where the depth is no longer the far end.
    Depth(device, D3DCMP_GREATER, false, true);
    Stencil(device, D3DCMP_EQUAL, kSurface | kHeld, kSurface, kHeld, D3DSTENCILOP_REPLACE);
    Quad(device, v, v.z);
    // The water over them in thin layers, each over what is below it.
    Depth(device, D3DCMP_LESS, false, false);
    Stencil(device, D3DCMP_EQUAL, kSurface | kHeld, kSurface | kHeld, 0, D3DSTENCILOP_KEEP);
    device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetTexture(0, g_Water[i]);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    constexpr int kFine = 16, kCoarse = 8;   // 1.5 units (4 cm) apart, then 4: down to the feet
    float down = 0.f;
    for (int k = 0; k <= kFine + kCoarse; ++k)
    {
        const float param[4] = { 1.f / desc.Width, 1.f / desc.Height, k == 0 ? 0.22f : k <= kFine ? 0.05f : 0.07f, 0.f };
        device->SetPixelShaderConstantF(0, param, 1);
        Quad(device, v, v.z - down);
        down += k < kFine ? 1.5f : 4.f;
    }
    // The surface's depth again, for what is drawn after the hands.
    device->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    Depth(device, D3DCMP_LESS, true, false);
    Stencil(device, D3DCMP_EQUAL, kSurface, kSurface, kSurface | kHeld, D3DSTENCILOP_ZERO);
    Quad(device, v, v.z);
    g_Block->Apply();
}

void HeldWater::DeviceLost()
{
    Drop(g_Vs);
    Drop(g_Ps);
    Drop(g_Block);
    Drop(g_Water[0]);
    Drop(g_Water[1]);
    g_W = g_H = 0;
    g_Lifted[0] = g_Lifted[1] = false;
}
