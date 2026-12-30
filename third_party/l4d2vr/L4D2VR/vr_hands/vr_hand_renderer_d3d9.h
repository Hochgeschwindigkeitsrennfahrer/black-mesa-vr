#pragma once

#include "vr_hand_types.h"
#include "vector.h"

#include <array>
#include <string>
#include <vector>

struct IDirect3DDevice9;
struct IDirect3DBaseTexture9;
struct IDirect3DVertexDeclaration9;
struct IDirect3DVertexShader9;
struct IDirect3DPixelShader9;
struct IDirect3DVertexBuffer9;
struct IDirect3DIndexBuffer9;
struct IDirect3DTexture9;

enum class VrHandDrawPass
{
    WorldDepth,
    // Desktop backbuffer: no matching eye depth. Draw on top of the 16:9 view.
    OverlayNoDepth,
    WorldVisibilityMask,
    ViewmodelComposite,
    // Standalone magazine anchored to Source viewmodel bones. It uses the
    // viewmodel depth range but must not depend on the VR-hand stencil mask.
    ViewmodelStandalone
};

// BMVR reload guide draw parameters (VrHandRendererD3D9::DrawGhost).
struct VrGhostParams
{
    bool refused = false;       // red: seen, but it cannot be taken now (pickup highlight)
    bool bothHands = false;     // orange: a prop that is lifted with both hands (pickup highlight)
    float tooFar = 0.f;         // ... 1 = far too far away for that, 0 = near enough: dim, without its glow
    float time = 0.f;                    // s, one value per frame
    float brightness = 1.f;              // fade-in * setting
    float nearness = 0.f;                // 0..1, the hand at the part
    float worldUnitsPerCm = 0.3937f;
    float partUnitsPerCm = 0.3937f;      // the mesh's own (bone-frame) units
    float axis[3] = { 1.f, 0.f, 0.f };   // the part's long axis, its own frame
    float axis2[3] = { 0.f, 1.f, 0.f };  // its second axis
    float outlineCm = 0.12f;
    float glowCm = 0.45f;                // soft glow beyond the outline
    // Brightness where the gun (or a hand) is in front of the part: < 1
    // depth-tests the guide against the scene; 1 = no depth test.
    float occludedDim = 1.f;
    // That test as if the part were this much nearer the eye: for parts drawn
    // exactly over the gun's own, which would flicker.
    float depthNearerCm = 0.f;
    // The off hand's pixels carry the VR-hand stencil bit (WorldVisibilityMask
    // pass): what is covered there is not drawn at all.
    bool behindHandMask = false;
    // Plane in the part's own frame (xyz . p + w > 0 = sticks out of the gun): the rest is always drawn at
    // occludedDim, also where the outline and glow reach past the gun's thin walls. xyz 0 = none.
    float outside[4] = { 0.f, 0.f, 0.f, 1.f };
    // The fill's rolling scanlines (and the tracking band in them): 0 = a
    // plain faint fill (the item highlight).
    float scanlines = 1.f;
    // The tape glitch: 1 = the reload guides (TapeGlitch), less = rarer and weaker
    // (the item highlight, user 2026-12-13).
    float glitch = 1.f;
    // The faint body inside the outline: off = outline and glow only (the item
    // and prop highlight, user 2026-12-13). Without a stencil the fill is all
    // there is, so it stays.
    bool fill = true;
};

class VrHandRendererD3D9
{
public:
    VrHandRendererD3D9();
    ~VrHandRendererD3D9();

    VrHandRendererD3D9(const VrHandRendererD3D9&) = delete;
    VrHandRendererD3D9& operator=(const VrHandRendererD3D9&) = delete;

    bool Draw(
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
        std::string& outError);

    // Upload VB/IB/texture before the eye RT is bound. D3D9Ex rejects
    // D3DPOOL_MANAGED, so this must use DEFAULT-pool resources.
    bool EnsureHandMesh(
        IDirect3DDevice9* device,
        int handIndex,
        const VrHandMeshAsset& asset,
        std::string& outError);

    // BMVR reload guide (vr_reload_ghost.h): the mesh in slot meshIndex as an
    // additive orange hologram (silhouette + outline), on top of the scene
    // (no depth test), lit by nothing. palette = the part's bone-to-world
    // rows; worldViewProjection = projection * camera (world is identity).
    bool DrawGhost(
        IDirect3DDevice9* device,
        int meshIndex,
        const VrHandMeshAsset& asset,
        const std::vector<VrHandMatrixRows3x4>& palette,
        const VrHandMatrix4& worldViewProjection,
        const Vector& eyeOrigin,
        const VrGhostParams& params,
        std::string& outError);

    bool ClearViewmodelOcclusionStencil(IDirect3DDevice9* device, std::string& outError);
    void OnDeviceLost();

private:
    struct MeshResources
    {
        IDirect3DVertexBuffer9* vertexBuffer = nullptr;
        IDirect3DIndexBuffer9* indexBuffer = nullptr;
        IDirect3DTexture9* texture = nullptr;
        std::string sourcePath;
        unsigned int vertexCount = 0;
        unsigned int indexCount = 0;
    };

    bool EnsureSharedResources(IDirect3DDevice9* device, std::string& outError);
    bool EnsureMeshResources(IDirect3DDevice9* device, int handIndex, const VrHandMeshAsset& asset, std::string& outError);
    bool CreateTexture(IDirect3DDevice9* device, const VrHandMeshAsset& asset, IDirect3DTexture9** outTexture, std::string& outError);
    void ReleaseMesh(MeshResources& mesh);
    void ReleaseShared();

    IDirect3DDevice9* m_Device = nullptr;
    IDirect3DVertexDeclaration9* m_VertexDeclaration = nullptr;
    IDirect3DVertexShader9* m_VertexShader = nullptr;
    IDirect3DPixelShader9* m_PixelShader = nullptr;
    IDirect3DPixelShader9* m_GhostPixelShader = nullptr; // BMVR reload guides
    IDirect3DVertexShader9* m_GhostVertexShader = nullptr;
    // 0-3 gloves (hev/bare x left/right), 4 the satchel detonator (BMVR).
    // BMVR: 5/6 = gun-hand cuff caps, 17/18 + 22/23 + 20/21 + 4/7 gun arm
    // caps, 24.. = reload guide parts (kGhostMeshBase; was 8, which ran into
    // the arm caps' slots once there were ten parts), 48/49 = the pickup
    // highlight (kPickupMeshBase, one per hand; vr_pickup.cpp).
    std::array<MeshResources, 52> m_Meshes{};
public:
    static constexpr int kGhostMeshBase = 24;
    static constexpr int kPickupMeshBase = 48;
};
