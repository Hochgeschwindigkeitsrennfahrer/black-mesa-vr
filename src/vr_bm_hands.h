#pragma once

#include "vr_hand_types.h"

#include <string>

// Black Mesa's own first-person hands as glove meshes, built at startup from
// the installed game's VPKs (models/weapons/v_glock.mdl, "arms" body part).
// Nothing is shipped: every player converts their own copy. The result uses
// the same joint names and joint-frame convention as the HEV glove GLBs, so
// the finger-curl code treats it like them.
namespace BmHands
{
    enum class Variant
    {
        Hev,   // HEV suit gloves (v_hand)
        Bare,  // scientist bare hands (bare_hands_d), before the suit
    };

    // hand: 0 left, 1 right. scale: 1 = Black Mesa's viewmodel size.
    bool Build(Variant variant, int hand, float scale, VrHandMeshAsset& out, std::string& error);
    // Cuff cap for the gun's own hand (viewmodel arms): positions in the
    // R_/L_Wrist bone frame, model units, one joint. After a Build of that
    // variant; false when its cuff is closed already.
    bool GunCuffCap(Variant variant, int hand, VrHandMeshAsset& out);
    // Sleeve cuff of a VR glove (after its Build): the arm's sleeve as a short
    // stump on the glove's wrist joint (same joints as the glove: draw with
    // the glove's palette), and the fill of its open ends. False = none (the
    // hand's skin runs on past the wrist, or the arms have no sleeve).
    bool GloveCuff(Variant variant, int hand, VrHandMeshAsset& cuff, VrHandMeshAsset& cap);
    // Caps over every open edge loop of one of the gun's own arms (viewmodel
    // arms model of that variant: sleeve end, glove cuff, armour), skinned
    // like the loop to kArmCapBones[side]. Draw with palette[j] = bone_j as
    // drawn x invBind[j] (model units). skin = loops on the hand material
    // (glove texture), cloth = the rest (the sleeve's tint). side 0 left.
    constexpr int kArmCapBoneCount = 5;
    extern const char* const kArmCapBones[2][kArmCapBoneCount];
    struct ArmCaps
    {
        VrHandMeshAsset skin, cloth;
        float invBind[kArmCapBoneCount][12]{}; // 3x4 rows
        unsigned usedMask = 0;                 // joints any cap vertex uses
        int skinLoops = 0, clothLoops = 0, rejected = 0;
    };
    bool GunArmCaps(Variant variant, int side, ArmCaps& out);
    // Juniez's Classic Weapons Pack (MagReload::g_GunArmsClassic): the cap of
    // its glove's open cuff (vr_classic_cuff.h), skinned like that ring to
    // joint 0 (wrist) and joint 3 (HEV_Forearm, published in that slot).
    // which: 0 left, 1 right, 2 right of its .357 (rigid on the wrist). In
    // out.cloth; draw as GunArmCaps.
    bool ClassicCuffCaps(int which, ArmCaps& out);
    // The darkest spot of an arms material's texture (materials/models/weapons/
    // v_hand/<material>.vtf of the running mod, then Black Mesa's): the inside
    // of a cut sleeve (vr_arm_clip.h DarkTexelFn). Read once per material.
    bool DarkTexel(const char* material, float uv[2]);
    // Reload guide mesh (ReloadGhost::Part): the part's triangles from its
    // viewmodel, vertices in their palette bone's own frame (model units),
    // joint j = ReloadGhost::Def(part).bones[j]. Built once, then cached.
    bool GhostPart(int part, VrHandMeshAsset& out, std::string& error);
    // Pickup highlight mesh (vr_pickup.cpp): every LOD 0 triangle of a world
    // model (per body part its first bodygroup), vertices in model space;
    // lo/hi its bounds. Joint j = the model's bone j (inverse bind = its
    // poseToBone: draw with palette[j] = bone j to world x invBind[j]), or,
    // with more than kPickupMaxBones bones, one joint kPickupModelJoint (the
    // entity's model-to-world). From the running game's models VPK, then
    // Black Mesa's, then a loose file. Cached per path, failures too.
    constexpr int kPickupMaxBones = 64;   // the ghost shader's palette (vr_hand_renderer_d3d9.cpp)
    constexpr const char* kPickupModelJoint = "model";
    // Opens the archives PickupMesh reads from (up to 10 ms), so that the first prop does not wait for it. Any thread.
    void OpenPickupArchives();
    bool PickupMesh(const std::string& modelPath, VrHandMeshAsset& out, float lo[3], float hi[3], std::string& error);
}
