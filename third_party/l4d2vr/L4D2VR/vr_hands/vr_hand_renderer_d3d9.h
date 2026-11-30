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
    // additive orange hologram, on top of everything (no depth test), lit by
    // nothing. palette = the part's bone-to-world rows; worldViewProjection =
    // projection * camera (world is identity). params: x = time (s), y =
    // brightness (fade-in * setting), z = nearness 0..1, w = units per cm.
    bool DrawGhost(
        IDirect3DDevice9* device,
        int meshIndex,
        const VrHandMeshAsset& asset,
        const std::vector<VrHandMatrixRows3x4>& palette,
        const VrHandMatrix4& worldViewProjection,
        const Vector& eyeOrigin,
        const float params[4],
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
    // 0-3 gloves (hev/bare x left/right), 4 the satchel detonator (BMVR).
    // BMVR: 5/6 = gun-hand cuff caps, 8.. = reload guide parts (kGhostMeshBase).
    std::array<MeshResources, 24> m_Meshes{};
public:
    static constexpr int kGhostMeshBase = 8;
};
