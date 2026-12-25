#include "vr_holo_look.h"

#include "bmvr_flags.h"
#include "game.h"

#include <d3dcompiler.h>

#include <cstring>
#include <string>
#include <thread>

namespace
{
    // Edges stay sharp at any size (fwidth) and the scanlines fade to their average where finer than ~2 pixels
    // (no shimmer).
    const char kShapes[] = R"HLSL(
float Hash(float n) { return frac(sin(n) * 43758.5453); }
// Thin dark lines, faded to their average where finer than ~2 pixels.
float Lines(float x, float width)
{
    float w = max(fwidth(x), 1e-4);
    float d = abs(frac(x) - 0.5) * 2.0;
    float l = smoothstep(1.0 - width - w, 1.0 - width + w, d);
    return lerp(width, l, saturate(1.0 - w * 1.5));
}
float Band(float d, float halfW, float px)
{
    return 1.0 - smoothstep(halfW - px, halfW + px, abs(d));
}
// Two layers sinking through a hologram: a thin bright line and a soft band, each every few seconds. y in units of about 5 cm.
float Moving(float y, float t)
{
    float a = (frac(y * 0.5 + t * 0.25) - 0.5) * 2.0;
    float b = (frac(y * 0.4 + t * 0.14 + 0.3) - 0.5) * 2.5;
    return 0.7 * exp(-a * a * 1600.0) + 0.45 * exp(-b * b * 40.0);
}
)HLSL";
}

namespace bmvr::holo
{
    const char kQuadVs[] = R"HLSL(
float4 gProj : register(c0);   // x, y = scale (right, up); z, w = off-center offset (x, y)
struct VS_IN { float3 pos : POSITION0; float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };
struct VS_OUT { float4 pos : POSITION0; float4 a : TEXCOORD0; float4 b : TEXCOORD1; float4 c : TEXCOORD2; };
VS_OUT main(VS_IN i)
{
    VS_OUT o;
    float z = i.pos.z;
    o.pos = float4(i.pos.x * gProj.x + gProj.z * z, i.pos.y * gProj.y + gProj.w * z, z - 1.0, z);
    o.a = i.a;
    o.b = i.b;
    o.c = i.c;
    return o;
}
)HLSL";
}

bmvr::holo::Colours bmvr::holo::HudColours()
{
    if (UseBlueHud())
        return { { 0.18f, 0.60f, 1.f, 1.f }, { 0.72f, 0.92f, 1.f, 1.f } };
    return { { 1.f, 0.58f, 0.07f, 1.f }, { 1.f, 0.88f, 0.50f, 1.f } };
}

void bmvr::holo::SetGlowState(IDirect3DDevice9* device)
{
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    device->SetTexture(0, nullptr);
}

void bmvr::holo::ShaderPair::Kick()
{
    int expect = kIdle;
    if (!m_State.compare_exchange_strong(expect, kCompiling, std::memory_order_acq_rel))
        return;
    std::thread([this] {
        HMODULE dll = LoadLibraryA("d3dcompiler_47.dll");
        if (!dll)
            dll = LoadLibraryA("d3dcompiler_43.dll");
        auto compile = dll ? reinterpret_cast<pD3DCompile>(GetProcAddress(dll, "D3DCompile")) : nullptr;
        auto build = [&](const std::string& src, const char* target, std::vector<DWORD>& out) -> bool {
            ID3DBlob* code = nullptr;
            ID3DBlob* err = nullptr;
            const HRESULT hr = compile(src.data(), src.size(), m_Name, nullptr, nullptr, "main", target, 0, 0, &code, &err);
            const bool ok = SUCCEEDED(hr) && code && code->GetBufferSize() >= 4;
            if (ok)
            {
                out.resize((code->GetBufferSize() + 3) / 4);
                std::memcpy(out.data(), code->GetBufferPointer(), code->GetBufferSize());
            }
            else
                Game::logMsg("%s: %s compile failed: %s", m_Name, target,
                    err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
            if (code)
                code->Release();
            if (err)
                err->Release();
            return ok;
        };
        if (!compile)
            Game::logMsg("%s: D3DCompile missing, %s", m_Name, m_Without);
        const bool ok = compile && build(m_VsSource, "vs_3_0", m_VsCode)
            && build(std::string(kShapes) + m_PsSource, "ps_3_0", m_PsCode);
        m_State.store(ok ? kReady : kFailed, std::memory_order_release);
    }).detach();
}

bool bmvr::holo::ShaderPair::Ready(IDirect3DDevice9* device)
{
    if (m_State.load(std::memory_order_acquire) != kReady)
        return false;
    if (m_Device == device)
        return m_Vs && m_Ps;
    // A new device: the old shaders went with the old one.
    m_Device = device;
    m_Vs = nullptr;
    m_Ps = nullptr;
    const bool ok = SUCCEEDED(device->CreateVertexShader(m_VsCode.data(), &m_Vs)) && m_Vs
        && SUCCEEDED(device->CreatePixelShader(m_PsCode.data(), &m_Ps)) && m_Ps;
    Game::logMsg("%s: shaders %s%s", m_Name, ok ? "ready" : "unavailable, ", ok ? "" : m_Without);
    return ok;
}

bool bmvr::holo::ShaderPair::Bind(IDirect3DDevice9* device)
{
    if (!Ready(device))
        return false;
    device->SetVertexShader(m_Vs);
    device->SetPixelShader(m_Ps);
    return true;
}
