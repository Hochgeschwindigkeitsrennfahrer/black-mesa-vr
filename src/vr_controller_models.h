#pragma once

// Controller pictures for the VR panel's CONTROLS tab and the button labels
// shown on the controllers in your hands.
//
// The models are SteamVR render models (OBJ + PNG + JSON per controller),
// read from the user's own SteamVR / driver folders at runtime. Nothing is
// shipped with the mod. We read the files ourselves instead of using
// IVRRenderModels, because the OpenXR helper path never calls VR_Init.
//
// A worker thread loads both hands' models and renders each once, on the CPU,
// into a small picture (side view from the thumb side, ring down, like the
// PS5 button assignment screen). The panel pastes the picture into its GDI
// canvas, so nothing is drawn per frame. Each button part also gets a point in
// OpenXR grip space, and the whole model is kept as a small untextured mesh
// there: the in-world usage hints (vr_world_hints.cpp) draw it as a hologram
// over the real controller, with the button to press lit.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bmvr { enum class BindInput : uint8_t; }

namespace bmvr::ctlmodel
{
    // kFace3 / kFace4 / kBumper: Steam Frame only (right X / Y, bumpers). The
    // Frame's left D-pad is one mesh ("dpad"), found as kFace1.
    enum Part : int { kTrigger = 0, kGrip, kFace1, kFace2, kStick, kMenu, kFace3, kFace4, kBumper, kPartCount };

    struct Picture
    {
        int w = 0, h = 0;
        std::vector<uint32_t> px;             // 0xAARRGGBB, straight alpha (0 = background)
        float anchorX[kPartCount] = {};       // part centre in picture pixels
        float anchorY[kPartCount] = {};
    };

    // The model without its textures, OpenXR grip space (metres), vertices
    // shared, normals smoothed. Triangles sorted by part.
    struct HoloMesh
    {
        struct Vert { float p[3]; float n[3]; };
        std::vector<Vert> verts;
        std::vector<uint32_t> indices;
        uint32_t first[kPartCount] = {};      // a part's range in `indices`; the body is what no part has
        uint32_t count[kPartCount] = {};
        float centre[kPartCount][3] = {};     // of the part's box
        float radius[kPartCount] = {};        // ... and about how far it reaches from there
    };

    struct HandModel
    {
        bool ok = false;
        bool gripKnown = false;               // the model says where the grip pose is
        std::string name;                     // folder name, e.g. playstation_vr2_sense_left
        Picture picture;
        bool has[kPartCount] = {};
        float gripPoint[kPartCount][3] = {};  // part centre, OpenXR grip space (metres)
        float devicePoint[kPartCount][3] = {};// part centre, model (OpenVR device) space
        float gripCenter[3] = {};             // middle of the model, grip space
        float deviceCenter[3] = {};
        HoloMesh holo;
    };

    struct Models
    {
        std::string key;
        HandModel hand[2];                    // 0 = left, 1 = right
    };

    // Size of the CONTROLS tab's pictures: one for every Request, so the
    // panel and the usage hints ask for the same models.
    constexpr int kPictureW = 460, kPictureH = 760;
    // Starts a background load when the controller changed; cheap otherwise.
    // Call it whenever the panel is open, or before a hint needs the models.
    void Request(uint32_t family, const char* systemName);
    // The model part a bindable input sits on (the stick for its click and
    // directions; the Steam Frame's left D-pad is one mesh, found as kFace1).
    int PartOf(uint32_t family, int hand, BindInput input);
    // A Request is still being worked on.
    bool Loading();
    // Loaded models (either hand may still be !ok), or null while loading or
    // when nothing was found.
    std::shared_ptr<const Models> Current();
    // Folder of the render model the loader would pick for a hand (0 = left),
    // without loading it (the desktop hand pose editor draws it).
    bool FindModelDir(uint32_t family, const char* systemName, int hand, std::string& dir);
    // Changes whenever Current() changes.
    int Generation();
    // Any PNG (WIC) as straight-alpha 0xAARRGGBB pixels, top-down. Initialises
    // COM on the calling thread if needed. False if missing or undecodable.
    bool DecodePngFile(const std::string& path, int& w, int& h, std::vector<uint32_t>& px);
}
