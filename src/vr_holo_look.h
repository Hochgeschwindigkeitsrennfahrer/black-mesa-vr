#pragma once
// The look of the mod's holograms: the weapon wheel (vr_weapon_menu.cpp) and the usage hints and LOADING
// (vr_world_hints.cpp) are drawn from the same dark glass, outline, scanlines and tape effects, in the HUD's colours.
// Only their shapes are their own.
#include <Windows.h>
#include <d3d9.h>
#include <atomic>
#include <vector>

namespace bmvr::holo
{
    constexpr const char* kFont = "Bahnschrift";   // their letters: Windows' DIN
    // Eye-space quad (right, up, forward in game units) with three free float4s for the pixel shader.
    struct QuadVert
    {
        float x, y, z;
        float a[4];
        float b[4];
        float c[4];
    };
    constexpr DWORD kQuadFvf = D3DFVF_XYZ | D3DFVF_TEX3 | D3DFVF_TEXCOORDSIZE4(0)
        | D3DFVF_TEXCOORDSIZE4(1) | D3DFVF_TEXCOORDSIZE4(2);
    // Its vertex shader: c0 = VR::EyeProjection::ShaderScale.
    extern const char kQuadVs[];

    // The HUD's glow colour and its hot core: amber, or Blue Shift's blue.
    struct Colours
    {
        float base[4];
        float hot[4];
    };
    Colours HudColours();

    // The moving part of the look, the same for both eyes: flicker, glitches, row wobble and the opening, all only with
    // the tape effects on (row "Weapon menu animations").
    struct Tape
    {
        float t = 0.f, dt = 0.f;               // s, of this frame
        float time[4] = { 0.f, 1.f, 1.f, 0.f };   // gTime: still by default
        float noise[4]{};                      // gNoise
        // Once per drawn frame. opened = it was not there the frame before.
        void Step(float seconds, bool opened);
        // The shaders' shared constants (c0, c1, c2, c5).
        void Set(IDirect3DDevice9* device) const;

    private:
        float m_OpenT = 0.f, m_GlitchAt = -10.f, m_GlitchLen = 0.f, m_GlitchAmp = 0.f, m_NextGlitch = 0.f;
    };

    // Drawn over the scene: no depth, no culling, premultiplied blend (rgb adds light, alpha darkens what is
    // behind), linear clamped sampler 0.
    void SetGlowState(IDirect3DDevice9* device);

    // A vs_3_0 / ps_3_0 pair, compiled once on a worker thread (no hitch when it is first needed) and created per
    // device. The pixel shader's source comes after the shared look (kShared: constants c0-c2, c5, Glass, Level, ...).
    // Lives for the whole run (a global).
    class ShaderPair
    {
    public:
        ShaderPair(const char* name, const char* without, const char* vs, const char* ps)
            : m_Name(name), m_Without(without), m_VsSource(vs), m_PsSource(ps) {}
        void Kick();
        bool Failed() const { return m_State.load(std::memory_order_acquire) == kFailed; }
        // Render thread. False = not ready (yet), nothing bound.
        bool Bind(IDirect3DDevice9* device);
        bool Ready(IDirect3DDevice9* device);

    private:
        enum : int { kIdle, kCompiling, kReady, kFailed };
        const char* m_Name;       // log
        const char* m_Without;    // log: what happens without it
        const char* m_VsSource;
        const char* m_PsSource;
        std::atomic<int> m_State{ kIdle };
        std::vector<DWORD> m_VsCode, m_PsCode;
        IDirect3DDevice9* m_Device = nullptr;
        IDirect3DVertexShader9* m_Vs = nullptr;
        IDirect3DPixelShader9* m_Ps = nullptr;
    };

    // The reload guides' light (vr_hand_renderer_d3d9.cpp), also the usage hints': how one comes on, like an old bulb
    // (a few flickers, full by 0.4 s), and its faint flicker while it is up (the guides' shader has the same).
    float BulbStart(float sinceOn);
    float GuideFlicker(float seconds);
}
