#include "vr_hand_renderer_d3d9.h"
#include "bmvr_prof.h"

#include "vr_hand_math.h"
#include "bmvr_flags.h"
#include "hevr_stains.h"

#include <Windows.h>
#include <d3d9.h>
#include <d3dcompiler.h>
#include <wincodec.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace
{
    constexpr int kMaxShaderBones = 64;
    constexpr int kBoneConstantStart = 8;
    constexpr float kWorldDepthRangeMin = 0.0f;
    constexpr float kWorldDepthRangeMax = 1.0f;
    // VR hands and detached viewmodel components are placed in world space and
    // share the eye scene projection. Keep their depth comparable with Source's
    // world depth so nearby geometry can occlude them.
    constexpr float kViewmodelDepthRangeMax = 1.0f;
    constexpr DWORD kVrHandOcclusionStencilBit = 0x80u;

    // Save/restore around the hand draws. The old code created a D3DSBT_ALL
    // block per call; on DXVK that Capture()/Apply() walks every render
    // state, all sampler and texture-stage states, 260 transforms and ~480
    // shader constants (one SetXxx each), plus a ~40KB allocation — twice per
    // hand per eye. This block is recorded once with exactly the states
    // Draw() / ClearViewmodelOcclusionStencil() touch. Values recorded are
    // irrelevant; only the set of touched states matters.
    IDirect3DDevice9* g_HandStateBlockDevice = nullptr;
    IDirect3DStateBlock9* g_HandStateBlock = nullptr;

    IDirect3DPixelShader9* coatShader=nullptr;
    bool triedCoat=false;
    void ReleaseHandStateBlock()
    {
        if(coatShader){coatShader->Release();coatShader=nullptr;}
        triedCoat=false;
        if (g_HandStateBlock)
        {
            g_HandStateBlock->Release();
            g_HandStateBlock = nullptr;
        }
        g_HandStateBlockDevice = nullptr;
    }

    IDirect3DStateBlock9* AcquireHandStateBlock(IDirect3DDevice9* device, IDirect3DVertexDeclaration9* decl)
    {
        if (!device)
            return nullptr;
        if (g_HandStateBlock && g_HandStateBlockDevice == device)
            return g_HandStateBlock;
        ReleaseHandStateBlock();
        if (FAILED(device->BeginStateBlock()))
            return nullptr;
        static const D3DRENDERSTATETYPE kRenderStates[] = {
            D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_CULLMODE, D3DRS_FILLMODE,
            D3DRS_ALPHABLENDENABLE, D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND,
            D3DRS_BLENDOP, D3DRS_ALPHATESTENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_FOGENABLE,
            D3DRS_COLORWRITEENABLE, D3DRS_TEXTUREFACTOR, D3DRS_COLORVERTEX, D3DRS_LIGHTING,
            D3DRS_DIFFUSEMATERIALSOURCE, D3DRS_STENCILENABLE, D3DRS_STENCILFUNC, D3DRS_STENCILREF,
            D3DRS_STENCILMASK, D3DRS_STENCILWRITEMASK, D3DRS_STENCILFAIL, D3DRS_STENCILZFAIL,
            D3DRS_STENCILPASS,
        };
        for (D3DRENDERSTATETYPE rs : kRenderStates)
            device->SetRenderState(rs, 0);
        static const D3DTEXTURESTAGESTATETYPE kStage0[] = {
            D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1,
        };
        for (D3DTEXTURESTAGESTATETYPE ts : kStage0)
            device->SetTextureStageState(0, ts, 0);
        device->SetTextureStageState(1, D3DTSS_COLOROP, 0);
        device->SetTextureStageState(1, D3DTSS_ALPHAOP, 0);
        static const D3DSAMPLERSTATETYPE kSampler[] = {
            D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER,
            D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_ADDRESSW,
        };
        for (D3DSAMPLERSTATETYPE ss : kSampler)
        {
            device->SetSamplerState(0, ss, 0);
            device->SetSamplerState(1, ss, 0);
            device->SetSamplerState(2, ss, 0);
        }
        // SetFVF is the same device state as the vertex declaration.
        device->SetVertexDeclaration(decl);
        device->SetVertexShader(nullptr);
        device->SetPixelShader(nullptr);
        device->SetTexture(0, nullptr);
        device->SetTexture(1, nullptr);
        device->SetTexture(2, nullptr);
        // DrawPrimitiveUP also resets stream 0.
        device->SetStreamSource(0, nullptr, 0, 0);
        device->SetIndices(nullptr);
        static const float kZero[4 * (kBoneConstantStart + kMaxShaderBones * 3)]{};
        device->SetVertexShaderConstantF(0, kZero, kBoneConstantStart + kMaxShaderBones * 3);
        // c0..c7: c6 = the reload guide's outside dim, c7 = body tint and fade. One left out
        // stays set in the game's own shaders.
        device->SetPixelShaderConstantF(0, kZero, 8);
        D3DVIEWPORT9 vp{};
        vp.Width = 1;
        vp.Height = 1;
        vp.MaxZ = 1.f;
        device->SetViewport(&vp);
        IDirect3DStateBlock9* block = nullptr;
        if (FAILED(device->EndStateBlock(&block)) || !block)
            return nullptr;
        g_HandStateBlock = block;
        g_HandStateBlockDevice = device;
        return block;
    }

    // Recorded block when available, else the old per-call D3DSBT_ALL.
    IDirect3DStateBlock9* BeginHandStateScope(IDirect3DDevice9* device, IDirect3DVertexDeclaration9* decl, bool& owned)
    {
        owned = false;
        IDirect3DStateBlock9* block = AcquireHandStateBlock(device, decl);
        if (!block)
        {
            if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &block)) || !block)
                return nullptr;
            owned = true;
        }
        block->Capture();
        return block;
    }

    void EndHandStateScope(IDirect3DStateBlock9* block, bool owned)
    {
        if (!block)
            return;
        block->Apply();
        if (owned)
            block->Release();
    }

    const char* kVertexShaderSource = R"HLSL(
float4 gWorldViewProjectionRows[4] : register(c0);
float4 gWorldRows[3] : register(c5);
float4 gBoneRows[192] : register(c8);

struct VS_INPUT
{
    float3 position : POSITION0;
    float3 normal : NORMAL0;
    float2 uv : TEXCOORD0;
    float4 weights : BLENDWEIGHT0;
    float4 joints : BLENDINDICES0;
};

struct VS_OUTPUT
{
    float4 position : POSITION0;
    float2 uv : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float3 worldPos : TEXCOORD2;
};

float3 TransformBonePosition(float3 position, int joint)
{
    int row = joint * 3;
    float4 v = float4(position, 1.0);
    return float3(dot(v, gBoneRows[row + 0]), dot(v, gBoneRows[row + 1]), dot(v, gBoneRows[row + 2]));
}

float3 TransformBoneNormal(float3 normal, int joint)
{
    int row = joint * 3;
    return float3(dot(normal, gBoneRows[row + 0].xyz), dot(normal, gBoneRows[row + 1].xyz), dot(normal, gBoneRows[row + 2].xyz));
}

VS_OUTPUT main(VS_INPUT input)
{
    VS_OUTPUT output;
    int4 joints = int4(input.joints);
    float3 skinnedPosition =
        TransformBonePosition(input.position, joints.x) * input.weights.x +
        TransformBonePosition(input.position, joints.y) * input.weights.y +
        TransformBonePosition(input.position, joints.z) * input.weights.z +
        TransformBonePosition(input.position, joints.w) * input.weights.w;
    float3 skinnedNormal = normalize(
        TransformBoneNormal(input.normal, joints.x) * input.weights.x +
        TransformBoneNormal(input.normal, joints.y) * input.weights.y +
        TransformBoneNormal(input.normal, joints.z) * input.weights.z +
        TransformBoneNormal(input.normal, joints.w) * input.weights.w);
    float4 sp = float4(skinnedPosition, 1.0);
    output.worldPos = float3(
        dot(sp, gWorldRows[0]),
        dot(sp, gWorldRows[1]),
        dot(sp, gWorldRows[2]));
    output.worldNormal = normalize(float3(
        dot(skinnedNormal, gWorldRows[0].xyz),
        dot(skinnedNormal, gWorldRows[1].xyz),
        dot(skinnedNormal, gWorldRows[2].xyz)));
    output.position = float4(
        dot(sp, gWorldViewProjectionRows[0]),
        dot(sp, gWorldViewProjectionRows[1]),
        dot(sp, gWorldViewProjectionRows[2]),
        dot(sp, gWorldViewProjectionRows[3]));
    output.uv = input.uv;
    return output;
}
)HLSL";

    const char* kPixelShaderSource = R"HLSL(
sampler2D gTexture : register(s0);
#ifdef HEVR_COAT
sampler2D gCoat : register(s2);
float4 gStain : register(c5);
#endif
samplerCUBE gEnv : register(s1);
float4 gSceneLightRgb : register(c0);
float4 gEyePosition : register(c1);
float4 gLightDirectionAmbient : register(c2);
float4 gEnvAmount : register(c3);
float4 gBodyTint : register(c7);

float4 gFace : register(c4);

struct PS_INPUT
{
    float2 uv : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float3 worldPos : TEXCOORD2;
    float face : VFACE;
};

float4 main(PS_INPUT input) : COLOR0
{
    // UV-stable coverage: identical on both eyes, retains opaque depth.
    if(gBodyTint.w < 0.999) {
        float noise=frac(dot(floor(input.uv*1024.0),float2(0.75487766,0.56984029)));
        clip(gBodyTint.w-noise);
    }
    float4 color = tex2D(gTexture, input.uv);
    #ifdef HEVR_COAT
    if(gStain.x>0.0){
        float4 mark=tex2Dlod(gCoat,float4(frac((input.uv-.5)*2.5+.5),0,0));
        color.rgb=lerp(color.rgb,mark.rgb,saturate(mark.a*gStain.x));
    }
    #endif
    // Inside of the glove (seen through the open cuff): back faces, drawn
    // dark instead of lit like the outside (user 2026-11-19: hollow hands).
    // gFace.x = sign of a front face's VFACE, 0 = off.
    if (gFace.x != 0.0 && input.face * gFace.x < 0.0)
        return float4(color.rgb * gSceneLightRgb.xyz * 0.12, 1.0);
    float3 N = normalize(input.worldNormal);
    float3 V = normalize(gEyePosition.xyz - input.worldPos);
    float3 L = normalize(-gLightDirectionAmbient.xyz);
    float3 scene = gSceneLightRgb.xyz;
    float exposure = saturate(gSceneLightRgb.w);

    float wrap = saturate(dot(N, L) * 0.5 + 0.5);
    float diffuse = 0.35 + wrap * 0.65;
    float3 lit = color.rgb * diffuse * scene;

    float chroma = max(color.r, max(color.g, color.b)) - min(color.r, min(color.g, color.b));
    float orange = saturate((color.r - color.g) * 5.0 + 0.15)
        * saturate((color.r - color.b) * 2.8)
        * saturate((chroma - 0.045) * 12.0)
        * saturate((color.r - 0.08) * 6.0);
    float metal = orange * saturate(gLightDirectionAmbient.w);

    float ndotv = saturate(dot(N, V));
    float f = 1.0 - ndotv;
    float3 H = normalize(L + V);

    float rubberFresnel = lerp(0.03, 0.16, saturate(f * 1.2));
    float rubberPhong = pow(saturate(dot(N, H)), 18.0) * 0.20 * rubberFresnel;
    float3 spec = color.rgb * rubberPhong * scene * (1.0 - metal);

    float metalFresnel = lerp(0.35, 1.15, saturate(f * 1.1)) + f * f * 1.2;
    float metalPhong = pow(saturate(dot(N, H)), 36.0) * 2.4 * saturate(metalFresnel);
    float3 metalSpecColor = lerp(color.rgb, float3(1.0, 0.72, 0.28), 0.40);
    spec += metalSpecColor * metalPhong * scene * metal;

    float3 R = reflect(-V, N);
    float sky = saturate(R.z * 0.55 + 0.45);
    float3 fake = lerp(scene * 0.20, scene * 1.15 + float3(0.18, 0.10, 0.04), sky) * color.rgb;
    float3 cubeDir = float3(R.x, R.z, R.y);
    float3 cubeSample = texCUBE(gEnv, cubeDir).rgb * lerp(color.rgb, float3(1.0, 1.0, 1.0), 0.22);
    float cubeLuma = dot(cubeSample, float3(0.30, 0.59, 0.11));
    float useCube = saturate(gEnvAmount.x) * saturate(cubeLuma * 3.5);
    float3 envCol = lerp(fake, cubeSample, useCube);
    float envDim = lerp(0.55, 1.0, saturate(exposure * 1.8));
    spec += envCol * saturate(metalFresnel) * (0.85 * metal) * envDim;

    if (gEnvAmount.w > 0.5) {
        float shine = pow(saturate(dot(N,H)), max(1.0, gEnvAmount.z));
        spec = scene * shine * rubberFresnel * gEnvAmount.y
             + cubeSample * gBodyTint.rgb * gEnvAmount.x * envDim;
    }
    return float4(saturate(lit + spec), 1.0);
}
)HLSL";

    // BMVR reload guide hologram (VrHandRendererD3D9::DrawGhost): a
    // Titanfall-2-VR-style ghost of the gun part. Drawn as a silhouette
    // (stencil: every pixel of the part once, no insides) with thin
    // scanlines, a bright outline (the part pushed out along its welded
    // normals, drawn only outside the silhouette) and a soft glow around it.
    // The lines run in the part's own frame, so they move with the gun; on
    // faces across the part's long axis (a magazine's floor plate) they run
    // along the second axis, so every face gets the same thin lines. One
    // time per frame, so both eyes match; fwidth fades lines finer than ~2
    // pixels to their average, so nothing shimmers. No texture reads.
    const char* kGhostVertexShaderSource = R"HLSL(
float4 gViewProjRows[4] : register(c0);
float4 gInflate : register(c4);      // x = push along the welded normal, y = depth taken this much nearer the eye (world units)
float4 gTape : register(c5);         // x = time (s), y = nearness, z = colour bleed side (0 none), w = glitch strength
float4 gPart : register(c6);         // xyz = the part's long axis (its own frame), w = part units per cm
float4 gBoneRows[192] : register(c8);

float Hash(float n) { return frac(sin(n) * 43758.5453); }
// The weapon wheel's tape glitch (vr_weapon_menu.cpp), from the time alone
// so both eyes and every pass agree: in 1 of 10 quarter-second slots (about
// every 2.5 s; up to 3 in 20 as the hand / magazine nears, user 2026-12-12)
// a 60-140 ms burst, stuttering on and off.
float TapeGlitch(float t, float nearness, float s)
{
    float slot = floor(t * 4.0);
    float hit = step(1.0 - (0.1 + 0.05 * saturate(nearness)) * s, Hash(slot * 0.731 + 3.1)) * step(0.001, s);
    float len = 0.06 + 0.08 * Hash(slot * 1.37 + 7.0);
    float amp = (0.35 + 0.4 * Hash(slot * 2.11 + 1.0)) * lerp(0.35, 1.0, saturate(s));
    float stutter = Hash(floor(t * 30.0) * 0.71) > 0.3 ? 1.0 : 0.35;
    return hit * step(frac(t * 4.0) * 0.25, len) * amp * stutter;
}

struct VS_INPUT
{
    float3 position : POSITION0;
    float3 normal : NORMAL0;
    float2 uv : TEXCOORD0;
    float4 weights : BLENDWEIGHT0;   // yzw = welded normal (bone frame)
    float4 joints : BLENDINDICES0;
};

struct VS_OUTPUT
{
    float4 position : POSITION0;
    float3 localPos : TEXCOORD3;
    float3 localNormal : TEXCOORD4;
    float2 lineDir : TEXCOORD5;   // the part's long axis on screen (pixel y down)
};

VS_OUTPUT main(VS_INPUT input)
{
    VS_OUTPUT o;
    int row = int(input.joints.x) * 3;
    float4 p = float4(input.position, 1.0);
    float3 wp = float3(dot(p, gBoneRows[row + 0]), dot(p, gBoneRows[row + 1]), dot(p, gBoneRows[row + 2]));
    float3 sn = input.weights.yzw;
    if (dot(sn, sn) < 1e-8)
        sn = input.normal;
    sn = float3(dot(sn, gBoneRows[row + 0].xyz), dot(sn, gBoneRows[row + 1].xyz), dot(sn, gBoneRows[row + 2].xyz));
    float l = dot(sn, sn);
    sn = l > 1e-12 ? sn * rsqrt(l) : float3(0.0, 0.0, 0.0);
    wp += sn * gInflate.x;
    float4 w = float4(wp, 1.0);
    o.position = float4(dot(w, gViewProjRows[0]), dot(w, gViewProjRows[1]), dot(w, gViewProjRows[2]), dot(w, gViewProjRows[3]));
    // Only the depth, as if the part were nearer: in front of the gun's own copy of it, still behind a hand on it.
    if (gInflate.y > 0.0 && o.position.w > gInflate.y * 2.0)
    {
        float nearW = o.position.w - gInflate.y;
        float nearZ = o.position.z - dot(gViewProjRows[3].xyz, gViewProjRows[2].xyz) * gInflate.y;
        o.position.z = max(nearZ, 0.0) / nearW * o.position.w;
    }
    // The part's long axis on screen, for the scanlines across it (user
    // 2026-12-12: along the gun, not the view's rows).
    float3 ax = float3(dot(gPart.xyz, gBoneRows[row + 0].xyz), dot(gPart.xyz, gBoneRows[row + 1].xyz),
        dot(gPart.xyz, gBoneRows[row + 2].xyz));
    float axl = dot(ax, ax);
    ax = axl > 1e-12 ? ax * rsqrt(axl) : float3(0.0, 0.0, 1.0);
    float4 w1 = float4(wp + ax, 1.0);
    float4 at1 = float4(dot(w1, gViewProjRows[0]), dot(w1, gViewProjRows[1]), dot(w1, gViewProjRows[2]), dot(w1, gViewProjRows[3]));
    float2 sd = at1.xy / max(at1.w, 1e-4) - o.position.xy / max(o.position.w, 1e-4);
    o.lineDir = float2(sd.x, -sd.y);
    // Glitch: the hologram tears sideways in ~2.3 cm blocks along the part,
    // by the same angle in both eyes (a shift in NDC), so its depth stays.
    float g = TapeGlitch(gTape.x, gTape.y, gTape.w);
    if (g > 0.0)
    {
        float seed = fmod(floor(gTape.x * 24.0), 89.0) * 2.11 + 0.5;
        float block = floor(dot(input.position, gPart.xyz) / max(gPart.w, 1e-3) / 2.3 + Hash(seed) * 4.0);
        float tear = (Hash(block * 7.31 + seed) - 0.5) * 0.28 * g;
        o.position.x += tear * 0.1 * o.position.w;
    }
    // Colour bleed passes (gTape.z: +1 red, -1 blue): the outline shell
    // shifted sideways; none at rest, faint with the hand / magazine near
    // (gTape.y = nearness), a little more in a glitch.
    if (gTape.z != 0.0)
        o.position.x += gTape.z * (0.0025 * gTape.y + 0.006 * g) * o.position.w;
    o.localPos = input.position;
    o.localNormal = input.normal;
    return o;
}
)HLSL";

    const char* kGhostPixelShaderSource = R"HLSL(
float4 gColor : register(c0);  // rgb = glow colour (the weapon wheel's), a = brightness of this pass
float4 gEye : register(c1);    // w = time (s)
float4 gParams : register(c2); // x = nearness 0..1, y = part units per cm, z = glow ring place 0..1, w = mode
float4 gAxis : register(c3);   // xyz = the part's long axis (its own frame), w = glitch strength
float4 gAxis2 : register(c4);  // xyz = its second axis
float4 gHot : register(c5);    // rgb = the hot core colour, w = scanline strength (0 = plain fill)
float4 gOutside : register(c6); // plane in the part's frame: only where xyz . p + w > 0 (0 0 0 1 = everywhere)

// The weapon wheel's hologram (vr_weapon_menu.cpp kWheelPs) on a gun part,
// (user 2026-12-12: the same treatment, kept to the guide's own outline
// look after trying more): a breathing outline with the wheel's smooth
// breathing glow, the guide's faint body with its rolling bright lines
// and the tape's tracking band, colour bleed at the outline, the tape
// flicker and the glitch (tearing in the vertex shader, a jump in level and
// the red / blue colour error here). Scanlines on screen across the part's
// long axis; glitch
// blocks in the part's own frame, so they turn with the gun. One time per
// frame: both eyes alike.
struct PS_INPUT
{
    float3 localPos : TEXCOORD3;
    float3 localNormal : TEXCOORD4;
    float2 lineDir : TEXCOORD5;
    float2 vpos : VPOS;
};

float Hash(float n) { return frac(sin(n) * 43758.5453); }
// Thin lines (1 on them), faded to their average where finer than ~2 pixels.
float Lines(float x, float width)
{
    float w = max(fwidth(x), 1e-4);
    float d = abs(frac(x) - 0.5) * 2.0;
    float l = smoothstep(1.0 - width - w, 1.0 - width + w, d);
    return lerp(width, l, saturate(1.0 - w * 1.5));
}
// Same as the vertex shader's: one glitch for all.
float TapeGlitch(float t, float nearness, float s)
{
    float slot = floor(t * 4.0);
    float hit = step(1.0 - (0.1 + 0.05 * saturate(nearness)) * s, Hash(slot * 0.731 + 3.1)) * step(0.001, s);
    float len = 0.06 + 0.08 * Hash(slot * 1.37 + 7.0);
    float amp = (0.35 + 0.4 * Hash(slot * 2.11 + 1.0)) * lerp(0.35, 1.0, saturate(s));
    float stutter = Hash(floor(t * 30.0) * 0.71) > 0.3 ? 1.0 : 0.35;
    return hit * step(frac(t * 4.0) * 0.25, len) * amp * stutter;
}

float4 main(PS_INPUT i) : COLOR0
{
    clip(dot(i.localPos, gOutside.xyz) + gOutside.w);
    float t = gEye.w;
    float g = TapeGlitch(t, saturate(gParams.x), gAxis.w);
    float seed = fmod(floor(t * 24.0), 89.0) * 2.11 + 0.5;
    float cm = max(gParams.y, 1e-3);
    float nearness = saturate(gParams.x);
    float mode = gParams.w; // 0 = fill, 1 = outline, 2 = glow ring, 3 / 4 = colour bleed red / blue
    float pulse = 0.5 + 0.5 * sin(t * 4.4);
    float3 base = gColor.rgb;
    float3 hot = gHot.rgb;
    // The wheel's tape flicker (none with the glitch off: the item highlight);
    // in a glitch a jump in level and the colour error per ~2.3 cm block.
    float flicker = gAxis.w > 0.0 ? 0.88 + 0.12 * Hash(floor(t * 14.0)) : 1.0;
    float block = floor(dot(i.localPos, gAxis.xyz) / cm / 2.3 + Hash(seed) * 4.0);
    float level = flicker * (1.0 + 0.2 * g * Hash(block + seed));
    float chroma = (Hash(block * 3.17 + seed) - 0.5) * 2.0 * g;
    float3 fringe = float3(1.0, 0.18, 0.06) * max(chroma, 0.0) + float3(0.12, 0.55, 1.0) * max(-chroma, 0.0);
    float k = gColor.a;

    if (mode > 2.5)
    {
        // Colour bleed: the sliver the shifted outline shows past the real one.
        float3 c = mode > 3.5 ? float3(0.12, 0.55, 1.0) : float3(1.0, 0.18, 0.06);
        return float4(c * 0.35 * k * level, 0.0);
    }
    if (mode > 1.5)
    {
        // Glow: the wheel's halo, smooth and breathing. Each ring (gParams.z
        // = its place out, 0..1) steps a little down an exp falloff that
        // reaches further out and brighter on the pulse.
        float f = gParams.z;
        float fall = exp(-f * 3.2 / (0.8 + 0.4 * pulse));
        float ga = (0.85 + 0.3 * pulse) * fall * k;
        return float4((base + fringe * 0.35) * ga * level, 0.0);
    }
    if (mode > 0.5)
    {
        // Outline: solid, hot amber, breathing.
        float oa = (0.95 + 0.3 * pulse + 0.35 * nearness) * k;
        float3 oc = lerp(base, hot, saturate(0.55 + 0.3 * nearness));
        return float4((oc + fringe * 0.35) * oa * level, 0.0);
    }
    // Fill: a faint body with thin bright scanlines, the same on every part
    // and face (user 2026-12-12: in the part's own frame they differed):
    // every 6 pixels on screen, across the part's long axis as it is seen
    // (along the gun, not the view's rows), rolling slowly along it. The
    // tape's tracking band drifts along the lines; the lines in it wobble.
    float dl = length(i.lineDir);
    float2 dir = dl > 1e-6 ? i.lineDir / dl : float2(0.0, 1.0);
    float row = dot(i.vpos.xy, dir) / 6.0;
    float bandPos = frac(t * 0.07) * 600.0 - 200.0;
    float inBand = exp(-abs(row - bandPos) * 0.06);
    float noiseSeed = fmod(floor(t * 30.0), 97.0) * 1.37;
    float wobble = (Hash(floor(row) * 2.17 + noiseSeed) - 0.5) * 0.3 * inBand;
    float scan = Lines(row - t * 3.6 + wobble, 0.25);
    float a = 0.07 + 0.04 * pulse + 0.12 * nearness + scan * 0.24 * gHot.w;
    float3 col = lerp(base, hot, nearness * 0.2) + fringe * 0.3;
    a *= k * (0.8 + 0.6 * nearness) * level;
    return float4(col * a, 0.0);
}
)HLSL";

    template <typename T>
    void SafeRelease(T*& pointer)
    {
        if (!pointer)
            return;
        pointer->Release();
        pointer = nullptr;
    }

    using tD3DCompile = pD3DCompile;

    tD3DCompile ResolveD3DCompile()
    {
        static tD3DCompile fn = nullptr;
        static bool tried = false;
        if (tried)
            return fn;
        tried = true;
        HMODULE dll = LoadLibraryA("d3dcompiler_47.dll");
        if (!dll)
            dll = LoadLibraryA("d3dcompiler_43.dll");
        if (!dll)
            return nullptr;
        fn = reinterpret_cast<tD3DCompile>(GetProcAddress(dll, "D3DCompile"));
        return fn;
    }

    bool CompileHlsl(
        IDirect3DDevice9* device,
        const char* source,
        const char* profile,
        bool vertex,
        void** outShader,
        std::string& outError)
    {
        tD3DCompile compile = ResolveD3DCompile();
        if (!compile)
        {
            outError = "d3dcompiler_47.dll D3DCompile missing (VR gloves)";
            return false;
        }

        ID3DBlob* bytecode = nullptr;
        ID3DBlob* errors = nullptr;
        const HRESULT compileResult = compile(
            source,
            std::strlen(source),
            "vr_hands.hlsl",
            nullptr,
            nullptr,
            "main",
            profile,
            0,
            0,
            &bytecode,
            &errors);
        if (FAILED(compileResult) || !bytecode)
        {
            if (errors && errors->GetBufferPointer())
                outError = static_cast<const char*>(errors->GetBufferPointer());
            else
                outError = vertex
                    ? "D3DCompile failed for VR hand vertex shader"
                    : "D3DCompile failed for VR hand pixel shader";
            SafeRelease(errors);
            SafeRelease(bytecode);
            return false;
        }
        SafeRelease(errors);

        HRESULT createResult = E_FAIL;
        if (vertex)
        {
            createResult = device->CreateVertexShader(
                static_cast<const DWORD*>(bytecode->GetBufferPointer()),
                reinterpret_cast<IDirect3DVertexShader9**>(outShader));
        }
        else
        {
            createResult = device->CreatePixelShader(
                static_cast<const DWORD*>(bytecode->GetBufferPointer()),
                reinterpret_cast<IDirect3DPixelShader9**>(outShader));
        }
        SafeRelease(bytecode);
        if (FAILED(createResult) || !*outShader)
        {
            outError = vertex ? "CreateVertexShader failed for VR hands" : "CreatePixelShader failed for VR hands";
            return false;
        }
        return true;
    }

    bool CompileVertexShader(IDirect3DDevice9* device, IDirect3DVertexShader9** outShader, std::string& outError)
    {
        return CompileHlsl(device, kVertexShaderSource, "vs_3_0", true, reinterpret_cast<void**>(outShader), outError);
    }

    bool CompilePixelShader(IDirect3DDevice9* device, IDirect3DPixelShader9** outShader, std::string& outError)
    {
        return CompileHlsl(device, kPixelShaderSource, "ps_3_0", false, reinterpret_cast<void**>(outShader), outError);
    }

    bool CreateDefaultTextureFromSysMem(
        IDirect3DDevice9* device,
        IDirect3DTexture9* sysMem,
        IDirect3DTexture9** outTexture,
        std::string& outError)
    {
        *outTexture = nullptr;
        if (!device || !sysMem)
            return false;
        D3DSURFACE_DESC desc{};
        if (FAILED(sysMem->GetLevelDesc(0, &desc)))
        {
            outError = "VR hand texture GetLevelDesc failed";
            return false;
        }
        IDirect3DTexture9* gpu = nullptr;
        if (FAILED(device->CreateTexture(
                desc.Width, desc.Height, sysMem->GetLevelCount(), 0, desc.Format, D3DPOOL_DEFAULT, &gpu, nullptr))
            || !gpu)
        {
            outError = "CreateTexture D3DPOOL_DEFAULT failed for VR hands";
            return false;
        }
        if (FAILED(device->UpdateTexture(sysMem, gpu)))
        {
            outError = "UpdateTexture failed for VR hands";
            SafeRelease(gpu);
            return false;
        }
        *outTexture = gpu;
        return true;
    }

    bool CreateFallbackTexture(
        IDirect3DDevice9* device,
        std::uint32_t argb,
        IDirect3DTexture9** outTexture,
        std::string& outError)
    {
        IDirect3DTexture9* sys = nullptr;
        if (FAILED(device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr)) || !sys)
        {
            outError = "cannot create VR hand fallback SYSTEMMEM texture";
            return false;
        }
        D3DLOCKED_RECT lock{};
        if (FAILED(sys->LockRect(0, &lock, nullptr, 0)))
        {
            outError = "cannot initialize VR hand fallback texture";
            SafeRelease(sys);
            return false;
        }
        *static_cast<DWORD*>(lock.pBits) = argb;
        sys->UnlockRect(0);
        const bool ok = CreateDefaultTextureFromSysMem(device, sys, outTexture, outError);
        SafeRelease(sys);
        return ok;
    }

    // Every level from the one above, each texel the mean of its four.
    void FillSmallerLevels(IDirect3DTexture9* tex)
    {
        for (DWORD level = 1; level < tex->GetLevelCount(); ++level)
        {
            D3DSURFACE_DESC from{}, to{};
            D3DLOCKED_RECT a{}, b{};
            if (FAILED(tex->GetLevelDesc(level - 1, &from)) || FAILED(tex->GetLevelDesc(level, &to))
                || FAILED(tex->LockRect(level - 1, &a, nullptr, D3DLOCK_READONLY)))
                return;
            if (FAILED(tex->LockRect(level, &b, nullptr, 0)))
            {
                tex->UnlockRect(level - 1);
                return;
            }
            for (UINT y = 0; y < to.Height; ++y)
            {
                const BYTE* r0 = static_cast<const BYTE*>(a.pBits) + static_cast<size_t>((std::min)(y * 2, from.Height - 1)) * a.Pitch;
                const BYTE* r1 = static_cast<const BYTE*>(a.pBits) + static_cast<size_t>((std::min)(y * 2 + 1, from.Height - 1)) * a.Pitch;
                BYTE* o = static_cast<BYTE*>(b.pBits) + static_cast<size_t>(y) * b.Pitch;
                for (UINT x = 0; x < to.Width; ++x)
                {
                    const UINT x0 = (std::min)(x * 2, from.Width - 1) * 4, x1 = (std::min)(x * 2 + 1, from.Width - 1) * 4;
                    for (UINT c = 0; c < 4; ++c)
                        o[x * 4 + c] = static_cast<BYTE>((r0[x0 + c] + r0[x1 + c] + r1[x0 + c] + r1[x1 + c] + 2) / 4);
                }
            }
            tex->UnlockRect(level);
            tex->UnlockRect(level - 1);
        }
    }

    bool CreateTextureFromMemoryWic(
        IDirect3DDevice9* device,
        const std::uint8_t* bytes,
        size_t byteCount,
        IDirect3DTexture9** outTexture)
    {
        if (!device || !bytes || byteCount < 8 || !outTexture)
            return false;
        *outTexture = nullptr;

        const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool needUninit = (hrCo == S_OK);
        if (FAILED(hrCo) && hrCo != RPC_E_CHANGED_MODE)
            return false;

        IWICImagingFactory* factory = nullptr;
        IWICStream* stream = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICFormatConverter* converter = nullptr;
        IDirect3DTexture9* sys = nullptr;
        bool ok = false;

        HRESULT hr = CoCreateInstance(
            CLSID_WICImagingFactory,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&factory));
        if (SUCCEEDED(hr) && factory &&
            SUCCEEDED(factory->CreateStream(&stream)) && stream &&
            SUCCEEDED(stream->InitializeFromMemory(
                const_cast<BYTE*>(bytes), static_cast<DWORD>(byteCount))) &&
            SUCCEEDED(factory->CreateDecoderFromStream(
                stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) && decoder &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) && frame)
        {
            UINT width = 0, height = 0;
            if (SUCCEEDED(frame->GetSize(&width, &height)) &&
                width > 0 && height > 0 && width <= 4096 && height <= 4096 &&
                SUCCEEDED(factory->CreateFormatConverter(&converter)) && converter &&
                SUCCEEDED(converter->Initialize(
                    frame,
                    GUID_WICPixelFormat32bppBGRA,
                    WICBitmapDitherTypeNone,
                    nullptr,
                    0.0,
                    WICBitmapPaletteTypeCustom)) &&
                SUCCEEDED(device->CreateTexture(
                    // Smaller levels too: a hand at arm's length has far fewer pixels than its texture, without them its
                    // fine parts turned to grain (seen on the weapon pack's glove, 2026-12-29). Not for a strip of colours.
                    width, height, width >= 64 && height >= 64 ? 0 : 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
                sys)
            {
                D3DLOCKED_RECT lock{};
                if (SUCCEEDED(sys->LockRect(0, &lock, nullptr, 0)))
                {
                    hr = converter->CopyPixels(
                        nullptr,
                        lock.Pitch,
                        lock.Pitch * height,
                        static_cast<BYTE*>(lock.pBits));
                    if (SUCCEEDED(hr))
                    {
                        // HEV/SteamVR GLBs store unused alpha 0 on opaque
                        // rubber. WorldDepth ignores it; the desktop overlay
                        // can still dest-alpha composite those texels away.
                        auto* bits = static_cast<BYTE*>(lock.pBits);
                        for (UINT y = 0; y < height; ++y)
                        {
                            auto* row = reinterpret_cast<DWORD*>(bits + static_cast<size_t>(y) * lock.Pitch);
                            for (UINT x = 0; x < width; ++x)
                                row[x] |= 0xFF000000u;
                        }
                    }
                    sys->UnlockRect(0);
                    if (SUCCEEDED(hr))
                    {
                        FillSmallerLevels(sys);
                        std::string promoteError;
                        ok = CreateDefaultTextureFromSysMem(device, sys, outTexture, promoteError);
                    }
                }
                SafeRelease(sys);
            }
        }

        SafeRelease(converter);
        SafeRelease(frame);
        SafeRelease(decoder);
        SafeRelease(stream);
        SafeRelease(factory);
        if (needUninit)
            CoUninitialize();
        return ok;
    }
}

VrHandRendererD3D9::VrHandRendererD3D9() = default;

VrHandRendererD3D9::~VrHandRendererD3D9()
{
    OnDeviceLost();
}

bool VrHandRendererD3D9::EnsureSharedResources(IDirect3DDevice9* device, std::string& outError)
{
    if (!device)
    {
        outError = "VR hand renderer received no D3D9 device";
        return false;
    }
    if (m_Device != device)
    {
        OnDeviceLost();
        m_Device = device;
        m_Device->AddRef();
    }
    if (m_VertexDeclaration && m_VertexShader && m_PixelShader)
        return true;

    const D3DVERTEXELEMENT9 elements[] =
    {
        { 0, static_cast<WORD>(offsetof(VrHandVertex, position)), D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
        { 0, static_cast<WORD>(offsetof(VrHandVertex, normal)), D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0 },
        { 0, static_cast<WORD>(offsetof(VrHandVertex, uv)), D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
        { 0, static_cast<WORD>(offsetof(VrHandVertex, weights)), D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDWEIGHT, 0 },
        { 0, static_cast<WORD>(offsetof(VrHandVertex, joints)), D3DDECLTYPE_UBYTE4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDINDICES, 0 },
        D3DDECL_END()
    };

    if (FAILED(device->CreateVertexDeclaration(elements, &m_VertexDeclaration)) || !m_VertexDeclaration)
    {
        outError = "CreateVertexDeclaration failed for VR hands";
        return false;
    }
    if (!CompileVertexShader(device, &m_VertexShader, outError))
        return false;
    if (!CompilePixelShader(device, &m_PixelShader, outError))
        return false;
    // Reload guide shaders: optional, a failure only hides the guides.
    if (!m_GhostPixelShader || !m_GhostVertexShader)
    {
        SafeRelease(m_GhostPixelShader);
        SafeRelease(m_GhostVertexShader);
        std::string ghostError;
        if (!CompileHlsl(device, kGhostVertexShaderSource, "vs_3_0", true,
                reinterpret_cast<void**>(&m_GhostVertexShader), ghostError)
            || !CompileHlsl(device, kGhostPixelShaderSource, "ps_3_0", false,
                reinterpret_cast<void**>(&m_GhostPixelShader), ghostError))
        {
            SafeRelease(m_GhostPixelShader);
            SafeRelease(m_GhostVertexShader);
        }
    }
    return true;
}

bool VrHandRendererD3D9::CreateTexture(IDirect3DDevice9* device, const VrHandMeshAsset& asset, IDirect3DTexture9** outTexture, std::string& outError)
{
    *outTexture = nullptr;
    if (!asset.baseColorTextureBytes.empty() &&
        CreateTextureFromMemoryWic(
            device,
            asset.baseColorTextureBytes.data(),
            asset.baseColorTextureBytes.size(),
            outTexture))
    {
        return true;
    }
    return CreateFallbackTexture(device, asset.fallbackColorArgb, outTexture, outError);
}

bool VrHandRendererD3D9::EnsureMeshResources(IDirect3DDevice9* device, int handIndex, const VrHandMeshAsset& asset, std::string& outError)
{
    if (handIndex < 0 || handIndex >= static_cast<int>(m_Meshes.size()))
    {
        outError = "invalid VR hand index";
        return false;
    }
    if (!asset.IsValid())
    {
        outError = "VR hand mesh asset is invalid";
        return false;
    }

    MeshResources& mesh = m_Meshes[static_cast<size_t>(handIndex)];
    if (mesh.vertexBuffer && mesh.indexBuffer && mesh.texture && mesh.sourcePath == asset.sourcePath)
        return true;
    ReleaseMesh(mesh);

    const UINT vertexBytes = static_cast<UINT>(asset.vertices.size() * sizeof(VrHandVertex));
    const UINT indexBytes = static_cast<UINT>(asset.indices.size() * sizeof(std::uint16_t));
    // D3D9Ex (DXVK OpenVR path) rejects D3DPOOL_MANAGED. DEFAULT + DYNAMIC
    // is lockable and valid. WRITEONLY-only MANAGED is why the left glove
    // never uploaded (right independent glove is disabled).
    constexpr DWORD kDynWrite = D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY;
    HRESULT hrVb = device->CreateVertexBuffer(
        vertexBytes, kDynWrite, 0, D3DPOOL_DEFAULT, &mesh.vertexBuffer, nullptr);
    if (FAILED(hrVb) || !mesh.vertexBuffer)
    {
        char buf[128];
        sprintf_s(buf, "CreateVertexBuffer failed for VR hands hr=0x%08X bytes=%u",
            static_cast<unsigned>(hrVb), vertexBytes);
        outError = buf;
        return false;
    }
    HRESULT hrIb = device->CreateIndexBuffer(
        indexBytes, kDynWrite, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &mesh.indexBuffer, nullptr);
    if (FAILED(hrIb) || !mesh.indexBuffer)
    {
        char buf[128];
        sprintf_s(buf, "CreateIndexBuffer failed for VR hands hr=0x%08X bytes=%u",
            static_cast<unsigned>(hrIb), indexBytes);
        outError = buf;
        ReleaseMesh(mesh);
        return false;
    }

    void* vertexData = nullptr;
    if (FAILED(mesh.vertexBuffer->Lock(0, vertexBytes, &vertexData, D3DLOCK_DISCARD)) || !vertexData)
    {
        outError = "cannot lock VR hand vertex buffer";
        ReleaseMesh(mesh);
        return false;
    }
    std::memcpy(vertexData, asset.vertices.data(), vertexBytes);
    mesh.vertexBuffer->Unlock();

    void* indexData = nullptr;
    if (FAILED(mesh.indexBuffer->Lock(0, indexBytes, &indexData, D3DLOCK_DISCARD)) || !indexData)
    {
        outError = "cannot lock VR hand index buffer";
        ReleaseMesh(mesh);
        return false;
    }
    std::memcpy(indexData, asset.indices.data(), indexBytes);
    mesh.indexBuffer->Unlock();

    if (!CreateTexture(device, asset, &mesh.texture, outError))
    {
        ReleaseMesh(mesh);
        return false;
    }

    mesh.sourcePath = asset.sourcePath;
    mesh.vertexCount = static_cast<unsigned int>(asset.vertices.size());
    mesh.indexCount = static_cast<unsigned int>(asset.indices.size());
    return true;
}

bool VrHandRendererD3D9::EnsureHandMesh(
    IDirect3DDevice9* device,
    int handIndex,
    const VrHandMeshAsset& asset,
    std::string& outError)
{
    outError.clear();
    return EnsureSharedResources(device, outError) && EnsureMeshResources(device, handIndex, asset, outError);
}

bool VrHandRendererD3D9::ClearViewmodelOcclusionStencil(IDirect3DDevice9* device, std::string& outError)
{
    outError.clear();
    if (!device)
    {
        outError = "VR hand stencil clear received a null D3D9 device";
        return false;
    }

    IDirect3DSurface9* depthStencil = nullptr;
    D3DSURFACE_DESC depthStencilDesc{};
    if (FAILED(device->GetDepthStencilSurface(&depthStencil)) || !depthStencil || FAILED(depthStencil->GetDesc(&depthStencilDesc)))
    {
        SafeRelease(depthStencil);
        outError = "VR hand viewmodel occlusion requires an active depth-stencil surface";
        return false;
    }
    const bool hasStencil =
        depthStencilDesc.Format == D3DFMT_D15S1 ||
        depthStencilDesc.Format == D3DFMT_D24S8 ||
        depthStencilDesc.Format == D3DFMT_D24X4S4 ||
        depthStencilDesc.Format == D3DFMT_D24FS8;
    SafeRelease(depthStencil);
    if (!hasStencil)
    {
        outError = "VR hand viewmodel occlusion requires a stencil-capable depth surface";
        return false;
    }

    bool ownedBlock = false;
    IDirect3DStateBlock9* stateBlock = BeginHandStateScope(device, m_VertexDeclaration, ownedBlock);
    if (!stateBlock)
    {
        outError = "CreateStateBlock failed before VR hand stencil-bit clear";
        return false;
    }

    D3DVIEWPORT9 viewport{};
    const bool haveViewport = SUCCEEDED(device->GetViewport(&viewport));
    HRESULT drawResult = E_FAIL;
    if (haveViewport)
    {
        struct ClearStencilVertex
        {
            float x, y, z, rhw;
        };
        const float left = static_cast<float>(viewport.X) - 0.5f;
        const float top = static_cast<float>(viewport.Y) - 0.5f;
        const float right = static_cast<float>(viewport.X + viewport.Width) - 0.5f;
        const float bottom = static_cast<float>(viewport.Y + viewport.Height) - 0.5f;
        const ClearStencilVertex vertices[4] =
        {
            { left,  top,    0.0f, 1.0f },
            { right, top,    0.0f, 1.0f },
            { left,  bottom, 0.0f, 1.0f },
            { right, bottom, 0.0f, 1.0f }
        };

        // Clear only the reserved VR-hand stencil bit. D3D9 Clear(D3DCLEAR_STENCIL)
        // would erase every stencil bit and could disturb Source's own later passes.
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_COLORWRITEENABLE, 0u);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_STENCILENABLE, TRUE);
        device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
        device->SetRenderState(D3DRS_STENCILREF, 0u);
        device->SetRenderState(D3DRS_STENCILMASK, kVrHandOcclusionStencilBit);
        device->SetRenderState(D3DRS_STENCILWRITEMASK, kVrHandOcclusionStencilBit);
        device->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
        device->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
        device->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
        device->SetVertexDeclaration(nullptr);
        device->SetVertexShader(nullptr);
        device->SetPixelShader(nullptr);
        device->SetTexture(0, nullptr);
        device->SetFVF(D3DFVF_XYZRHW);
        drawResult = device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(ClearStencilVertex));
    }

    EndHandStateScope(stateBlock, ownedBlock);
    if (!haveViewport || FAILED(drawResult))
    {
        outError = "D3D9 reserved stencil-bit clear failed before VR hand world-depth mask";
        return false;
    }
    return true;
}

bool VrHandRendererD3D9::Draw(
    IDirect3DDevice9* device,
    int handIndex,
    const VrHandMeshAsset& asset,
    const std::vector<VrHandMatrixRows3x4>& palette,
    const VrHandMatrix4& world,
    const VrHandMatrix4& worldViewProjection,
    VrHandDrawPass drawPass,
    const Vector& sceneLightRgb,
    const Vector& eyeOrigin,
    float envExposure,
    IDirect3DBaseTexture9* envCubemap,
    std::string& outError)
{
    BMVR_PROF("gloves: draw");
    outError.clear();
    static_assert(sizeof(VrHandMatrixRows3x4) == sizeof(float) * 12u, "VR hand palette rows must be tightly packed");
    if (palette.empty() || palette.size() > kMaxShaderBones)
    {
        outError = "VR hand skinning palette count is invalid";
        return false;
    }
    if (!EnsureSharedResources(device, outError) || !EnsureMeshResources(device, handIndex, asset, outError))
        return false;

    bool ownedBlock = false;
    IDirect3DStateBlock9* stateBlock = BeginHandStateScope(device, m_VertexDeclaration, ownedBlock);
    if (!stateBlock)
    {
        outError = "CreateStateBlock failed before VR hand draw";
        return false;
    }

    const MeshResources& mesh = m_Meshes[static_cast<size_t>(handIndex)];
    const std::array<float, 16> wvpRows = VrHandMath::ToRows4x4(worldViewProjection);
    const VrHandMatrixRows3x4 worldRows = VrHandMath::ToRows3x4(world);

    const bool maskPass = drawPass == VrHandDrawPass::WorldVisibilityMask;
    const bool compositePass = drawPass == VrHandDrawPass::ViewmodelComposite;
    const bool standaloneViewmodelPass = drawPass == VrHandDrawPass::ViewmodelStandalone;
    const bool overlayNoDepth = drawPass == VrHandDrawPass::OverlayNoDepth;
    const bool viewmodelDepthPass = compositePass || standaloneViewmodelPass;
    const bool standaloneGeneratedBox =
        asset.sourcePath.rfind("generated:magazine_box:", 0) == 0;
    const bool magazineAsset =
        standaloneGeneratedBox
        || asset.sourcePath.find("magazine") != std::string::npos;
    const bool opaqueStandaloneMagazine = magazineAsset && !standaloneGeneratedBox;
    const bool opaqueStandaloneDebugBox = standaloneGeneratedBox;
    const bool opaqueStandaloneMesh = opaqueStandaloneMagazine || opaqueStandaloneDebugBox;

    const float sceneConst[4] = {
        opaqueStandaloneMesh ? 1.0f : sceneLightRgb.x,
        opaqueStandaloneMesh ? 1.0f : sceneLightRgb.y,
        opaqueStandaloneMesh ? 1.0f : sceneLightRgb.z,
        opaqueStandaloneMesh ? 1.0f : std::clamp(envExposure, 0.03f, 1.5f) };
    const float eyeConst[4] = { eyeOrigin.x, eyeOrigin.y, eyeOrigin.z, 1.0f };
    const float hevOrangeMetal =
        asset.sourcePath.find("hev_glove") != std::string::npos ? 1.0f : 0.0f;
    const float lightConst[4] = { 0.35f, -0.45f, -0.82f, hevOrangeMetal };
    const bool bodySurface = asset.sourcePath.rfind("hevr_native:",0)==0;
    const auto& finish = hevr::surface;
    const float tint[4]={finish.tint[0],finish.tint[1],finish.tint[2],bodySurface?hevr::bodyOpacity:1.f};
    const float bodyAmt[4]={envCubemap?1.f:0.f,finish.boost,finish.exponent,1.f};
    const float envAmt[4] = { (envCubemap && hevOrangeMetal > 0.5f) ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f };
    device->SetRenderState(D3DRS_ZENABLE, overlayNoDepth ? FALSE : TRUE);
    // The final color pass must write depth as well. Otherwise every triangle of the
    // same glove blends through the others, so folded fingers remain visible through
    // the palm. The standalone magazine skips the VR-hand stencil test because it is
    // a viewmodel component, but it still uses the full world-comparable depth range.
    const bool writeDepth = !overlayNoDepth && (drawPass == VrHandDrawPass::WorldDepth || viewmodelDepthPass);
    device->SetRenderState(D3DRS_ZWRITEENABLE, writeDepth ? TRUE : FALSE);
    device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_FILLMODE, standaloneGeneratedBox ? D3DFILL_WIREFRAME : D3DFILL_SOLID);
    // Detached magazine meshes need opaque rendering because exported materials may
    // carry an unused zero alpha channel. Generated debug boxes render as wireframe
    // so they do not hide the weapon while calibrating.
    // Some exported materials keep an unused zero alpha channel, which made a successfully
    // loaded GLB invisible. Hands retain normal alpha blending; standalone helpers render opaque.
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, (opaqueStandaloneMesh || drawPass == VrHandDrawPass::WorldDepth || overlayNoDepth) ? FALSE : TRUE);
    device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    // Desktop overlay: force opaque replace. Source/HUD may leave dest-alpha
    // or SRCALPHA state that punches through black HEV rubber (A was 0).
    if (overlayNoDepth)
    {
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ZERO);
        device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
        device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_FOGENABLE, FALSE);
        // Write opaque alpha so later HUD/desktop composites cannot punch
        // through HEV fabric via dest-alpha (HMD WorldDepth path unchanged).
        device->SetRenderState(D3DRS_COLORWRITEENABLE,
            D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN
            | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
        device->SetRenderState(D3DRS_TEXTUREFACTOR, 0xFFFFFFFFu);
        device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
        // Fixed-function safety if the PS path is bypassed mid-frame.
        device->SetRenderState(D3DRS_COLORVERTEX, FALSE);
        device->SetRenderState(D3DRS_LIGHTING, FALSE);
        device->SetRenderState(D3DRS_DIFFUSEMATERIALSOURCE, D3DMCS_MATERIAL);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    }
    else
    {
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetRenderState(D3DRS_COLORWRITEENABLE,
            maskPass ? 0u : (D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA));
    }
    device->SetRenderState(D3DRS_STENCILENABLE, (maskPass || compositePass) ? TRUE : FALSE);
    device->SetRenderState(D3DRS_STENCILFUNC, maskPass ? D3DCMP_ALWAYS : D3DCMP_EQUAL);
    device->SetRenderState(D3DRS_STENCILREF, kVrHandOcclusionStencilBit);
    device->SetRenderState(D3DRS_STENCILMASK, kVrHandOcclusionStencilBit);
    device->SetRenderState(D3DRS_STENCILWRITEMASK, maskPass ? kVrHandOcclusionStencilBit : 0u);
    device->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
    device->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
    device->SetRenderState(D3DRS_STENCILPASS, maskPass ? D3DSTENCILOP_REPLACE : D3DSTENCILOP_KEEP);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
    device->SetSamplerState(1, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(1, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(1, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    device->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    device->SetSamplerState(1, D3DSAMP_ADDRESSW, D3DTADDRESS_CLAMP);
    device->SetFVF(0);
    device->SetVertexDeclaration(m_VertexDeclaration);
    device->SetVertexShader(m_VertexShader);
    device->SetPixelShader(m_PixelShader);
    device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetTexture(0, mesh.texture);
    device->SetTexture(1, envCubemap);
    const bool coated=hevr::stainMap && asset.sourcePath.rfind("hevr_native:",0)==0;
    if(coated&&!triedCoat&&g_HandStateBlockDevice==device){
        triedCoat=true;
        std::string err,source=std::string("#define HEVR_COAT 1\n")+kPixelShaderSource;
        CompileHlsl(device,source.c_str(),"ps_3_0",false,reinterpret_cast<void**>(&coatShader),err);
    }
    if(coated&&coatShader&&g_HandStateBlockDevice==device){
        device->SetPixelShader(coatShader);
        float coating[4]={hevr::stainAmount,0,0,0};
        device->SetPixelShaderConstantF(5,coating,1);
        device->SetTexture(2,hevr::stainMap);
        device->SetSamplerState(2,D3DSAMP_MINFILTER,D3DTEXF_LINEAR);
        device->SetSamplerState(2,D3DSAMP_MAGFILTER,D3DTEXF_LINEAR);
        device->SetSamplerState(2,D3DSAMP_ADDRESSU,D3DTADDRESS_WRAP);
        device->SetSamplerState(2,D3DSAMP_ADDRESSV,D3DTADDRESS_WRAP);
    }
    device->SetStreamSource(0, mesh.vertexBuffer, 0, sizeof(VrHandVertex));
    device->SetIndices(mesh.indexBuffer);
    device->SetVertexShaderConstantF(0, wvpRows.data(), 4);
    device->SetVertexShaderConstantF(5, worldRows.v.data(), 3);
    device->SetVertexShaderConstantF(kBoneConstantStart, palette.front().v.data(), static_cast<UINT>(palette.size() * 3u));
    device->SetPixelShaderConstantF(0, sceneConst, 1);
    device->SetPixelShaderConstantF(1, eyeConst, 1);
    device->SetPixelShaderConstantF(2, lightConst, 1);
    device->SetPixelShaderConstantF(3, bodySurface && hevr::bodyMaterialEffects ? bodyAmt : envAmt, 1);
    device->SetPixelShaderConstantF(7, tint, 1);
    // Glove inside dark (back faces); not for standalone meshes. Front faces
    // have VFACE > 0 with these meshes' winding (BMVR_TEST_HAND_FACE=-1/0
    // flips / disables, for checking).
    static const float s_faceSign = [] {
        char buf[16]{};
        return GetEnvironmentVariableA("BMVR_TEST_HAND_FACE", buf, sizeof(buf)) ? static_cast<float>(atof(buf)) : 1.f;
    }();
    // A reflected world (left-handed mode: mirrored gloves, the cuff cap on
    // the mirrored gun's wrist) turns the winding around: VFACE flips too.
    const float* wm = world.m.data();
    const float det = wm[0] * (wm[5] * wm[10] - wm[9] * wm[6]) - wm[4] * (wm[1] * wm[10] - wm[9] * wm[2])
        + wm[8] * (wm[1] * wm[6] - wm[5] * wm[2]);
    const float faceSign = det < 0.f ? -s_faceSign : s_faceSign;
    const float faceConst[4] = { opaqueStandaloneMesh ? 0.f : faceSign, 0.f, 0.f, 0.f };
    device->SetPixelShaderConstantF(4, faceConst, 1);

    D3DVIEWPORT9 oldViewport{};
    const bool haveOldViewport = SUCCEEDED(device->GetViewport(&oldViewport));
    if (haveOldViewport)
    {
        D3DVIEWPORT9 handViewport = oldViewport;
        handViewport.MinZ = kWorldDepthRangeMin;
        handViewport.MaxZ = viewmodelDepthPass ? kViewmodelDepthRangeMax : kWorldDepthRangeMax;
        device->SetViewport(&handViewport);
    }

    HRESULT drawResult = device->DrawIndexedPrimitive(
        D3DPT_TRIANGLELIST,
        0,
        0,
        mesh.vertexCount,
        0,
        mesh.indexCount / 3u);

    if (SUCCEEDED(drawResult) && standaloneGeneratedBox && !asset.vertices.empty())
    {
        Vector mins(
            asset.vertices.front().position[0],
            asset.vertices.front().position[1],
            asset.vertices.front().position[2]);
        Vector maxs = mins;
        for (const VrHandVertex& vertex : asset.vertices)
        {
            mins.x = std::min(mins.x, vertex.position[0]);
            mins.y = std::min(mins.y, vertex.position[1]);
            mins.z = std::min(mins.z, vertex.position[2]);
            maxs.x = std::max(maxs.x, vertex.position[0]);
            maxs.y = std::max(maxs.y, vertex.position[1]);
            maxs.z = std::max(maxs.z, vertex.position[2]);
        }

        const Vector center = (mins + maxs) * 0.5f;
        const Vector span = maxs - mins;
        const float markerX = std::max(0.025f, span.x * 0.12f);
        const float markerY = std::max(0.025f, span.y * 0.12f);
        const float markerZ = std::max(0.025f, span.z * 0.12f);
        VrHandVertex marker[12]{};
        int markerVertexCount = 0;
        auto addMarkerVertex = [&](const Vector& position)
        {
            VrHandVertex& vertex = marker[markerVertexCount++];
            vertex.position[0] = position.x;
            vertex.position[1] = position.y;
            vertex.position[2] = position.z;
            vertex.normal[2] = 1.0f;
            vertex.weights[0] = 1.0f;
            vertex.joints[0] = 0;
        };
        auto addMarkerLine = [&](const Vector& a, const Vector& b)
        {
            addMarkerVertex(a);
            addMarkerVertex(b);
        };
        addMarkerLine(
            center + Vector(-markerX, -markerY, 0.0f),
            center + Vector(markerX, markerY, 0.0f));
        addMarkerLine(
            center + Vector(-markerX, markerY, 0.0f),
            center + Vector(markerX, -markerY, 0.0f));
        addMarkerLine(
            center + Vector(-markerX, 0.0f, -markerZ),
            center + Vector(markerX, 0.0f, markerZ));
        addMarkerLine(
            center + Vector(-markerX, 0.0f, markerZ),
            center + Vector(markerX, 0.0f, -markerZ));
        addMarkerLine(
            center + Vector(0.0f, -markerY, -markerZ),
            center + Vector(0.0f, markerY, markerZ));
        addMarkerLine(
            center + Vector(0.0f, -markerY, markerZ),
            center + Vector(0.0f, markerY, -markerZ));

        const HRESULT markerResult = device->DrawPrimitiveUP(
            D3DPT_LINELIST,
            static_cast<UINT>(markerVertexCount / 2),
            marker,
            sizeof(VrHandVertex));
        if (FAILED(markerResult))
            drawResult = markerResult;
    }

    if (haveOldViewport)
        device->SetViewport(&oldViewport);

    EndHandStateScope(stateBlock, ownedBlock);
    if (FAILED(drawResult))
    {
        outError = "DrawIndexedPrimitive failed for VR hands";
        return false;
    }
    return true;
}

namespace
{
    // Reload guide stencil bits (the VR-hand occlusion bit is 0x80): 0x40 =
    // inside the part's silhouette, 0x20 = outline drawn, 0x10 = glow drawn.
    // All are cleared before and after every guide draw.
    constexpr DWORD kGhostInsideBit = 0x40u;
    constexpr DWORD kGhostOutlineBit = 0x20u;
    // A prop for both hands, too far away: its orange outline dim and without the glow, a little brighter with every bit
    // closer, and at once at full where it can be gripped (user + other dev 2026-12-29; red is only for what cannot be taken).
    // Then also thicker: at 0.12 cm (a pixel, with gaps) the step to full did not show.
    constexpr float kTooFarDim = 0.3f, kTooFarNearDim = 0.5f, kTooFarOutlineCm = 0.2f, kBothHandsOutlineCm = 0.36f;
    constexpr DWORD kGhostGlowBit = 0x10u;
    constexpr DWORD kGhostBits = kGhostInsideBit | kGhostOutlineBit | kGhostGlowBit;

    // Full-viewport quad that only zeroes the given stencil bits.
    HRESULT ZeroStencilBits(IDirect3DDevice9* device, const D3DVIEWPORT9& vp, DWORD bits)
    {
        struct V { float x, y, z, rhw; };
        const float l = static_cast<float>(vp.X) - 0.5f, t = static_cast<float>(vp.Y) - 0.5f;
        const float r = static_cast<float>(vp.X + vp.Width) - 0.5f, b = static_cast<float>(vp.Y + vp.Height) - 0.5f;
        const V quad[4] = { { l, t, 0.f, 1.f }, { r, t, 0.f, 1.f }, { l, b, 0.f, 1.f }, { r, b, 0.f, 1.f } };
        device->SetRenderState(D3DRS_COLORWRITEENABLE, 0u);
        device->SetRenderState(D3DRS_STENCILENABLE, TRUE);
        device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
        device->SetRenderState(D3DRS_STENCILREF, 0u);
        device->SetRenderState(D3DRS_STENCILMASK, 0xFFu);
        device->SetRenderState(D3DRS_STENCILWRITEMASK, bits);
        device->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
        device->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
        device->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
        device->SetVertexShader(nullptr);
        device->SetPixelShader(nullptr);
        device->SetVertexDeclaration(nullptr);
        device->SetFVF(D3DFVF_XYZRHW);
        return device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(V));
    }

    bool DepthHasStencil(IDirect3DDevice9* device)
    {
        IDirect3DSurface9* ds = nullptr;
        D3DSURFACE_DESC desc{};
        const bool ok = SUCCEEDED(device->GetDepthStencilSurface(&ds)) && ds && SUCCEEDED(ds->GetDesc(&desc));
        if (ds)
            ds->Release();
        return ok && (desc.Format == D3DFMT_D15S1 || desc.Format == D3DFMT_D24S8 || desc.Format == D3DFMT_D24X4S4
            || desc.Format == D3DFMT_D24FS8);
    }
}

bool VrHandRendererD3D9::DrawGhost(
    IDirect3DDevice9* device,
    int meshIndex,
    const VrHandMeshAsset& asset,
    const std::vector<VrHandMatrixRows3x4>& palette,
    const VrHandMatrix4& worldViewProjection,
    const Vector& eyeOrigin,
    const VrGhostParams& params,
    std::string& outError)
{
    outError.clear();
    if (palette.empty() || palette.size() > kMaxShaderBones)
    {
        outError = "reload guide palette count is invalid";
        return false;
    }
    if (!EnsureSharedResources(device, outError) || !EnsureMeshResources(device, meshIndex, asset, outError))
        return false;
    if (!m_GhostPixelShader || !m_GhostVertexShader)
    {
        outError = "reload guide shaders unavailable";
        return false;
    }
    D3DVIEWPORT9 oldViewport{};
    if (FAILED(device->GetViewport(&oldViewport)))
    {
        outError = "reload guide: no viewport";
        return false;
    }
    const bool stencil = DepthHasStencil(device);
    bool ownedBlock = false;
    IDirect3DStateBlock9* stateBlock = BeginHandStateScope(device, m_VertexDeclaration, ownedBlock);
    if (!stateBlock)
    {
        outError = "CreateStateBlock failed before reload guide draw";
        return false;
    }
    const MeshResources& mesh = m_Meshes[static_cast<size_t>(meshIndex)];
    const std::array<float, 16> wvpRows = VrHandMath::ToRows4x4(worldViewProjection);

    // On top of the scene (the magazine well and slide sit inside the gun),
    // additive, no depth or alpha written: it never hides anything and never
    // punches through a dest-alpha composite.
    D3DVIEWPORT9 vp = oldViewport;
    vp.MinZ = kWorldDepthRangeMin;
    vp.MaxZ = kWorldDepthRangeMax;
    device->SetViewport(&vp);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_ZFUNC, D3DCMP_ALWAYS);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
    device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetTexture(0, nullptr);
    device->SetTexture(1, nullptr);

    HRESULT hr = S_OK;
    if (stencil)
        hr = ZeroStencilBits(device, vp, kGhostBits);

    // The weapon wheel's colours (vr_weapon_menu.cpp: amber; Blue Shift /
    // Azure Sheep: Calhoun blue, as their HUD); brightness = fade-in * setting.
    const bool blue = bmvr::UseBlueHud();
    // Prop for both hands: with the prop highlight's gain the outline comes out near the Half-Life logo's
    // orange (255, 130, 0; the HUD's 255, 160, 0 was too close to the amber, user 2026-12-27), between the amber (pale yellow close by) and the red. Also with the blue HUD.
    struct Tint { float base[3], hot[3]; };
    static constexpr Tint kAmber{ { 1.0f, 0.58f, 0.07f }, { 1.0f, 0.88f, 0.50f } };
    static constexpr Tint kBlue{ { 0.18f, 0.60f, 1.0f }, { 0.72f, 0.92f, 1.0f } };
    static constexpr Tint kRed{ { 1.0f, 0.06f, 0.04f }, { 1.0f, 0.35f, 0.28f } };
    static constexpr Tint kOrange{ { 1.0f, 0.29f, 0.0f }, { 1.0f, 0.38f, 0.0f } };
    const Tint& tint = params.refused ? kRed : params.bothHands ? kOrange : blue ? kBlue : kAmber;
    auto bindMesh = [&]() {
        device->SetFVF(0);
        device->SetVertexDeclaration(m_VertexDeclaration);
        device->SetVertexShader(m_GhostVertexShader);
        device->SetPixelShader(m_GhostPixelShader);
        device->SetStreamSource(0, mesh.vertexBuffer, 0, sizeof(VrHandVertex));
        device->SetIndices(mesh.indexBuffer);
        device->SetVertexShaderConstantF(0, wvpRows.data(), 4);
        device->SetVertexShaderConstantF(kBoneConstantStart, palette.front().v.data(), static_cast<UINT>(palette.size() * 3u));
        // The same in every pass (up to 24 per eye), so once.
        const float hot[4] = { tint.hot[0], tint.hot[1], tint.hot[2], std::clamp(params.scanlines, 0.f, 1.f) };
        const float eye[4] = { eyeOrigin.x, eyeOrigin.y, eyeOrigin.z, params.time };
        const float axis[4] = { params.axis[0], params.axis[1], params.axis[2], std::clamp(params.glitch, 0.f, 1.f) };
        const float axis2[4] = { params.axis2[0], params.axis2[1], params.axis2[2], 0.f };
        const float partVs[4] = { params.axis[0], params.axis[1], params.axis[2],
            params.partUnitsPerCm > 1e-3f ? params.partUnitsPerCm : 0.3937f };
        device->SetPixelShaderConstantF(1, eye, 1);
        device->SetPixelShaderConstantF(3, axis, 1);
        device->SetPixelShaderConstantF(4, axis2, 1);
        device->SetPixelShaderConstantF(5, hot, 1);
        device->SetVertexShaderConstantF(6, partVs, 1);
    };
    auto pass = [&](float inflateCm, float mode, float strength, float ringPlace = 0.f) {
        const float inflate[4] = { inflateCm * params.worldUnitsPerCm, params.depthNearerCm * params.worldUnitsPerCm, 0.f, 0.f };
        device->SetVertexShaderConstantF(4, inflate, 1);
        // Tape glitch in the vertex shader: the time; blocks along the part;
        // nearness and the side for the colour bleed passes (modes 3 / 4).
        const float tape[4] = { params.time, std::clamp(params.nearness, 0.f, 1.f),
            mode > 3.5f ? -1.f : (mode > 2.5f ? 1.f : 0.f), std::clamp(params.glitch, 0.f, 1.f) };
        device->SetVertexShaderConstantF(5, tape, 1);
        const float a = std::clamp(params.brightness, 0.f, 3.f) * strength;
        const float color[4] = { tint.base[0], tint.base[1], tint.base[2], a };
        const float p2[4] = { std::clamp(params.nearness, 0.f, 1.f),
            params.partUnitsPerCm > 1e-3f ? params.partUnitsPerCm : 0.3937f, ringPlace, mode };
        device->SetPixelShaderConstantF(0, color, 1);
        device->SetPixelShaderConstantF(2, p2, 1);
        const HRESULT r = device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, mesh.vertexCount, 0, mesh.indexCount / 3u);
        if (FAILED(r))
            hr = r;
    };
    DWORD stencilMask = 0xFFu;
    auto stencilState = [&](D3DCMPFUNC func, DWORD ref, DWORD mask, DWORD writeMask, D3DSTENCILOP op) {
        stencilMask = mask;
        device->SetRenderState(D3DRS_STENCILENABLE, TRUE);
        device->SetRenderState(D3DRS_STENCILFUNC, func);
        device->SetRenderState(D3DRS_STENCILREF, ref);
        device->SetRenderState(D3DRS_STENCILMASK, mask);
        device->SetRenderState(D3DRS_STENCILWRITEMASK, writeMask);
        device->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
        device->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
        device->SetRenderState(D3DRS_STENCILPASS, op);
    };
    const DWORD rgb = D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE;
    // Depth-tested: what the gun (or a hand) covers is drawn at occludedDim.
    // Behind the off hand (its pixels marked with the VR-hand bit): not drawn.
    const bool depthDim = params.occludedDim < 0.999f || params.behindHandMask;
    const float dim = std::clamp(params.occludedDim, 0.f, 1.f);
    auto depth = [&](bool on) {
        device->SetRenderState(D3DRS_ZENABLE, on ? TRUE : FALSE);
        device->SetRenderState(D3DRS_ZFUNC, on ? D3DCMP_LESSEQUAL : D3DCMP_ALWAYS);
    };
    // One layer, split into the visible part (depth-tested, full) and the
    // covered part (no depth test, dim); the stencil op marks each pixel
    // as drawn, so the second pass only fills what the first left.
    static const float kEverywhere[4] = { 0.f, 0.f, 0.f, 1.f };
    device->SetPixelShaderConstantF(6, kEverywhere, 1);
    auto layer = [&](float inflateCm, float mode, float strength, float ringPlace = 0.f) {
        if (depthDim)
        {
            depth(true);
            device->SetPixelShaderConstantF(6, params.outside, 1);
            pass(inflateCm, mode, strength, ringPlace);
            device->SetPixelShaderConstantF(6, kEverywhere, 1);
            depth(false);
            if (params.behindHandMask)
                device->SetRenderState(D3DRS_STENCILMASK, stencilMask | kVrHandOcclusionStencilBit);
            pass(inflateCm, mode, strength * dim, ringPlace);
            device->SetRenderState(D3DRS_STENCILMASK, stencilMask);
        }
        else
            pass(inflateCm, mode, strength, ringPlace);
    };
    if (stencil && SUCCEEDED(hr))
    {
        bindMesh();
        // 1. Silhouette into the stencil (no colour).
        device->SetRenderState(D3DRS_COLORWRITEENABLE, 0u);
        stencilState(D3DCMP_ALWAYS, kGhostInsideBit, 0xFFu, kGhostInsideBit, D3DSTENCILOP_REPLACE);
        pass(0.f, 0.f, 1.f);
        device->SetRenderState(D3DRS_COLORWRITEENABLE, rgb);
        // 2. Outline: the part pushed out, only outside the silhouette, each
        //    pixel once (its bit set as it is drawn).
        stencilState(D3DCMP_EQUAL, 0u, kGhostBits, kGhostOutlineBit, D3DSTENCILOP_INVERT);
        const bool tooFar = params.tooFar > 0.f;
        const float outlineCm = tooFar ? kTooFarOutlineCm : params.bothHands && !params.refused ? kBothHandsOutlineCm : params.outlineCm;
        layer(outlineCm, 1.f, tooFar ? kTooFarNearDim + (kTooFarDim - kTooFarNearDim) * std::min(params.tooFar, 1.f) : 1.f);
        // 3. Colour bleed (the weapon wheel's): the outline shifted to either
        //    side, only the sliver past the real outline shows (red one side,
        //    blue the other). None at rest (no shift: all of it is behind the
        //    outline), faint with the hand / magazine near, more in a glitch.
        stencilState(D3DCMP_EQUAL, 0u, kGhostBits, kGhostGlowBit, D3DSTENCILOP_INVERT);
        //    Not on a prop for both hands: its red side grew with the hand coming nearer.
        if (!params.bothHands)
        {
            layer(outlineCm, 3.f, 1.f);
            layer(outlineCm, 4.f, 1.f);
        }
        // 4. Glow round the outline, the weapon wheel's: smooth and breathing
        //    (user 2026-12-12: not two hard rings). Eight thin rings out to
        //    1.6x glowCm, each only where nothing is drawn yet; the shader
        //    steps each a little down an exp falloff that swells with the
        //    pulse, so the steps are too small to read as rings.
        constexpr int kGlowRings = 8;
        for (int ring = 0; ring < kGlowRings && !tooFar; ++ring)
        {
            const float place = (ring + 0.5f) / kGlowRings;
            layer(outlineCm + params.glowCm * 1.6f * (ring + 1) / kGlowRings, 2.f, 0.26f, place);
        }
        // 5. Fill: inside the silhouette, each pixel once (its bit cleared as
        //    it is drawn), so the insides never add up.
        //    Off (params.fill): the bits are cleared below all the same.
        if (params.fill)
        {
            stencilState(D3DCMP_EQUAL, kGhostInsideBit, kGhostInsideBit, kGhostInsideBit, D3DSTENCILOP_INVERT);
            layer(0.f, 0.f, 1.f);
        }
        // 6. Leave the stencil as it was found (bits zero).
        depth(false);
        const HRESULT z = ZeroStencilBits(device, vp, kGhostBits | (params.behindHandMask ? kVrHandOcclusionStencilBit : 0u));
        if (FAILED(z))
            hr = z;
    }
    else if (SUCCEEDED(hr))
    {
        // No stencil on this depth surface: the fill, every layer.
        bindMesh();
        device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        device->SetRenderState(D3DRS_COLORWRITEENABLE, rgb);
        pass(0.f, 0.f, 0.6f);
    }

    device->SetViewport(&oldViewport);
    EndHandStateScope(stateBlock, ownedBlock);
    if (FAILED(hr))
    {
        outError = "draw failed for a reload guide";
        return false;
    }
    return true;
}

void VrHandRendererD3D9::ReleaseMesh(MeshResources& mesh)
{
    SafeRelease(mesh.vertexBuffer);
    SafeRelease(mesh.indexBuffer);
    SafeRelease(mesh.texture);
    mesh.sourcePath.clear();
    mesh.vertexCount = 0;
    mesh.indexCount = 0;
}

void VrHandRendererD3D9::ReleaseShared()
{
    ReleaseHandStateBlock();
    SafeRelease(m_VertexDeclaration);
    SafeRelease(m_VertexShader);
    SafeRelease(m_PixelShader);
    SafeRelease(m_GhostPixelShader);
    SafeRelease(m_GhostVertexShader);
}

void VrHandRendererD3D9::OnDeviceLost()
{
    for (MeshResources& mesh : m_Meshes)
        ReleaseMesh(mesh);
    ReleaseShared();
    SafeRelease(m_Device);
}

// For the mod's other small D3D9 passes (vr_held_water.cpp).
bool VrCompileHlsl(IDirect3DDevice9* device, const char* source, bool vertex, void** outShader, std::string& outError)
{
    return CompileHlsl(device, source, vertex ? "vs_3_0" : "ps_3_0", vertex, outShader, outError);
}
