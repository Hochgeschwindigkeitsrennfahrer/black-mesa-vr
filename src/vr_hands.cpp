#include "vr_hands.h"
#include "vr_holo_look.h"
#include "bmvr_prof.h"
#include "hevr_render.h"

#include "bmvr_flags.h"
#include "game.h"
#include "vr.h"
#include "vr_bm_hands.h"
#include "vr_hand_math.h"
#include "vr_hand_renderer_d3d9.h"
#include "vr_mag_palm.h"
#include "vr_mag_reload.h"
#include "vr_grip_approach.h"
#include "vr_engine_offhand.h"
#include "vr_finger_fit.h"
#include "vr_prop_grip_game.h"
#include "vr_finger_touch_game.h"
#include "vr_pulled_mag_fit.h"
#include "vr_reload_ghost.h"
#include "vr_pose_edit.h"

#include "openvr.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
    // Source 3x4 bone matrices (rows): out = a * b.
    void Mul3x4(const float a[12], const float b[12], float out[12])
    {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                out[r * 4 + c] = a[r * 4 + 0] * b[0 * 4 + c] + a[r * 4 + 1] * b[1 * 4 + c] + a[r * 4 + 2] * b[2 * 4 + c]
                    + (c == 3 ? a[r * 4 + 3] : 0.f);
    }
    // General affine inverse (scaled / sheared bones).
    bool Invert3x4(const float m[12], float out[12])
    {
        const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
        const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
        const float det = a * A + b * B + c * C;
        if (std::fabs(det) < 1e-12f)
            return false;
        const float k = 1.f / det;
        const float r[9] = { A * k, -(b * i - c * h) * k, (b * f - c * e) * k,
                             B * k, (a * i - c * g) * k, -(a * f - c * d) * k,
                             C * k, -(a * h - b * g) * k, (a * e - b * d) * k };
        for (int row = 0; row < 3; ++row)
        {
            out[row * 4 + 0] = r[row * 3 + 0];
            out[row * 4 + 1] = r[row * 3 + 1];
            out[row * 4 + 2] = r[row * 3 + 2];
            out[row * 4 + 3] = -(r[row * 3 + 0] * m[3] + r[row * 3 + 1] * m[7] + r[row * 3 + 2] * m[11]);
        }
        return true;
    }

    constexpr float kEyeZNear = 7.f;
    constexpr float kEyeZFar = 28377.f;

    int FindNameIndex(const std::vector<std::string>& names, const std::string& name)
    {
        for (size_t i = 0; i < names.size(); ++i)
        {
            if (names[i] == name)
                return static_cast<int>(i);
        }
        return -1;
    }

    VrHandMatrix4 BuildBindLocalMatrix(const VrHandMeshAsset& asset, int joint)
    {
        const int parent = asset.jointParents[static_cast<size_t>(joint)];
        if (parent >= 0 && parent < static_cast<int>(asset.inverseBindMatrices.size()))
        {
            return VrHandMath::Multiply(
                asset.inverseBindMatrices[static_cast<size_t>(parent)],
                asset.bindMatrices[static_cast<size_t>(joint)]);
        }
        return asset.bindMatrices[static_cast<size_t>(joint)];
    }

    VrHandMatrix4 MakeLocalYRotation(float radians)
    {
        VrHandMatrix4 out = VrHandMath::Identity();
        const float c = std::cos(radians);
        const float s = std::sin(radians);
        VrHandMath::Set(out, 0, 0, c);
        VrHandMath::Set(out, 0, 2, s);
        VrHandMath::Set(out, 2, 0, -s);
        VrHandMath::Set(out, 2, 2, c);
        return out;
    }

    // Rotation (column vectors) turning unit vector a towards unit vector b
    // by `weight` of the angle between them.
    VrHandMatrix4 MakeTurnTowards(const float a[3], const float b[3], float weight)
    {
        VrHandMatrix4 out = VrHandMath::Identity();
        float axis[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
        const float s = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
        const float c = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        if (s < 1e-6f)
            return out;
        for (float& v : axis)
            v /= s;
        const float ang = std::atan2(s, c) * weight;
        const float ca = std::cos(ang), sa = std::sin(ang), t = 1.f - ca;
        const float x = axis[0], y = axis[1], z = axis[2];
        VrHandMath::Set(out, 0, 0, t * x * x + ca);     VrHandMath::Set(out, 0, 1, t * x * y - sa * z); VrHandMath::Set(out, 0, 2, t * x * z + sa * y);
        VrHandMath::Set(out, 1, 0, t * x * y + sa * z); VrHandMath::Set(out, 1, 1, t * y * y + ca);     VrHandMath::Set(out, 1, 2, t * y * z - sa * x);
        VrHandMath::Set(out, 2, 0, t * x * z - sa * y); VrHandMath::Set(out, 2, 1, t * y * z + sa * x); VrHandMath::Set(out, 2, 2, t * z * z + ca);
        return out;
    }

    // Rotation about a unit axis (joint frame).
    VrHandMatrix4 MakeAxisRotation(const float axis[3], float radians)
    {
        VrHandMatrix4 out = VrHandMath::Identity();
        const float ca = std::cos(radians), sa = std::sin(radians), t = 1.f - ca;
        const float x = axis[0], y = axis[1], z = axis[2];
        VrHandMath::Set(out, 0, 0, t * x * x + ca);     VrHandMath::Set(out, 0, 1, t * x * y - sa * z); VrHandMath::Set(out, 0, 2, t * x * z + sa * y);
        VrHandMath::Set(out, 1, 0, t * x * y + sa * z); VrHandMath::Set(out, 1, 1, t * y * y + ca);     VrHandMath::Set(out, 1, 2, t * y * z - sa * x);
        VrHandMath::Set(out, 2, 0, t * x * z - sa * y); VrHandMath::Set(out, 2, 1, t * y * z + sa * x); VrHandMath::Set(out, 2, 2, t * z * z + ca);
        return out;
    }

    VrHandMatrix4 MakeLocalZRotation(float radians)
    {
        VrHandMatrix4 out = VrHandMath::Identity();
        const float c = std::cos(radians);
        const float s = std::sin(radians);
        VrHandMath::Set(out, 0, 0, c);
        VrHandMath::Set(out, 0, 1, -s);
        VrHandMath::Set(out, 1, 0, s);
        VrHandMath::Set(out, 1, 1, c);
        return out;
    }

    // L4D2VR VrHandSkeletonRuntime::BuildSummaryCurlPalette — GLB bind locals
    // plus OpenVR summary curls. No ozz.
    bool PathContainsI(const std::string& path, const char* needle)
    {
        if (!needle || needle[0] == '\0')
            return false;
        const size_t nlen = std::strlen(needle);
        if (nlen == 0 || nlen > path.size())
            return false;
        for (size_t i = 0; i + nlen <= path.size(); ++i)
        {
            size_t j = 0;
            for (; j < nlen; ++j)
            {
                char a = path[i + j];
                char b = needle[j];
                if (a >= 'A' && a <= 'Z')
                    a = static_cast<char>(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z')
                    b = static_cast<char>(b - 'A' + 'a');
                if (a != b)
                    break;
            }
            if (j == nlen)
                return true;
        }
        return false;
    }

    // HEV and bare-hand rips share ValveBiped hinges (index–pinky opposite
    // SteamVR glove +Z). Do not negate SteamVR vr_glove fallback assets.
    bool AssetUsesValveBipedCurl(const VrHandMeshAsset& asset)
    {
        return PathContainsI(asset.sourcePath, "hev_glove")
            || PathContainsI(asset.sourcePath, "bare_hand");
    }

    // Everything about a hand asset that does not depend on the live finger
    // curls: joint lookups, bind-local matrices, a parents-first evaluation
    // order and the curl sign. Built once per asset. The old per-call version
    // rebuilt 15 joint-name strings, ran ~450 std::string compares, allocated
    // four vectors and resolved the hierarchy in O(joints^2) passes — per
    // hand, per eye, per frame.
    struct HandRig
    {
        bool built = false;
        bool valid = false;
        bool valveBiped = false;
        bool rightHand = false;
        int fingerJoint[vr::VRFinger_Count][3]{};
        std::vector<VrHandMatrix4> bindLocal;
        std::vector<int> order;
        std::vector<VrHandMatrix4> scratchLocal;
        std::vector<VrHandMatrix4> scratchModel;
        // Inputs of the last palette so an identical request (the second eye
        // of the same frame, or idle hands) is a no-op.
        bool paletteValid = false;
        float lastCurl[vr::VRFinger_Count]{};
        float lastGripCurlMin = -1.f;
        float lastGmanThumb[3]{};
        float lastStraight = 0.f;
        float lastStraightIndex = 0.f;
        float lastIndexRot[3][3]{};
        float lastFlat[3]{};   // flat hand (big push buttons): straighten, bend, spread
        float lastGmanRot[3][3]{};
        float lastGmanStraight = 0.f;
        float lastThumbSwing = 0.f;
        float lastRest = 0.f;
    };

    void BuildHandRig(const VrHandMeshAsset& asset, HandRig& rig)
    {
        rig.built = true;
        rig.valid = false;
        rig.paletteValid = false;
        const bool rightHand = FindNameIndex(asset.jointNames, "wrist_r") >= 0;
        const bool leftHand = FindNameIndex(asset.jointNames, "wrist_l") >= 0;
        if (!rightHand && !leftHand)
            return;

        rig.rightHand = rightHand;
        const char suffix = rightHand ? 'r' : 'l';
        static const char* kFingerNames[vr::VRFinger_Count] =
        {
            "thumb",
            "index",
            "middle",
            "ring",
            "pinky"
        };
        for (int finger = 0; finger < vr::VRFinger_Count; ++finger)
        {
            for (int segment = 0; segment < 3; ++segment)
            {
                const std::string jointName = std::string("finger_") +
                    kFingerNames[finger] + "_" + static_cast<char>('0' + segment) + "_" + suffix;
                const int joint = FindNameIndex(asset.jointNames, jointName);
                if (joint < 0)
                    return;
                rig.fingerJoint[finger][segment] = joint;
            }
        }

        const size_t n = asset.jointNames.size();
        if (asset.jointParents.size() < n || asset.inverseBindMatrices.size() < n
            || asset.bindMatrices.size() < n)
            return;
        rig.bindLocal.resize(n);
        for (size_t joint = 0; joint < n; ++joint)
            rig.bindLocal[joint] = BuildBindLocalMatrix(asset, static_cast<int>(joint));

        // Parents-first order, same fixpoint the old loop computed each call.
        rig.order.clear();
        rig.order.reserve(n);
        std::vector<bool> resolved(n, false);
        size_t unresolved = n;
        for (size_t pass = 0; pass < n && unresolved > 0; ++pass)
        {
            bool progressed = false;
            for (size_t joint = 0; joint < n; ++joint)
            {
                if (resolved[joint])
                    continue;
                const int parent = asset.jointParents[joint];
                if (parent >= 0 && (parent >= static_cast<int>(n) || !resolved[static_cast<size_t>(parent)]))
                    continue;
                rig.order.push_back(static_cast<int>(joint));
                resolved[joint] = true;
                --unresolved;
                progressed = true;
            }
            if (!progressed)
                return;
        }
        // HEV/bare ValveBiped index–pinky hinges are opposite SteamVR glove +Z.
        // Thumb already curls inward on the ripped mesh. Do not negate
        // SteamVR vr_glove fallback assets.
        rig.valveBiped = AssetUsesValveBipedCurl(asset);
        rig.scratchLocal.resize(n);
        rig.scratchModel.resize(n);
        rig.valid = true;
    }

    // L4D2VR VrHandSkeletonRuntime::BuildSummaryCurlPalette — GLB bind locals
    // plus OpenVR summary curls. No ozz.
    bool BuildSummaryCurlPalette(
        const VrHandMeshAsset& asset,
        HandRig& rig,
        const vr::VRSkeletalSummaryData_t& summary,
        std::vector<VrHandMatrixRows3x4>& outPalette,
        float gripCurlMin,
        float gmanThumb = 0.f,
        float straightMiddle = 0.f,
        float thumbSwingDeg = 0.f,
        float straightIndex = 0.f,
        float straightFlat = 0.f,
        const FingerTouch::Rest* rest = nullptr,
        float restShare = 0.f)
    {
        BMVR_PROF("gloves: finger pose");
        if (!rig.built)
            BuildHandRig(asset, rig);
        if (!rig.valid)
            return false;

        float curls[vr::VRFinger_Count];
        for (int finger = 0; finger < vr::VRFinger_Count; ++finger)
        {
            float curl = std::clamp(summary.flFingerCurl[finger], -0.5f, 1.0f);
            if (gripCurlMin > 0.f)
            {
                // Thumb (finger 0): keep nearly open so it does not clip into
                // the pistol grip. Other fingers use the grip floor.
                const float minCurl = (finger == 0) ? 0.05f : gripCurlMin;
                if (curl < minCurl)
                    curl = minCurl;
            }
            curls[finger] = curl;
        }
        // Gesture thumb: lies across the folded fingers instead of curling
        // through them, which takes a swing at its root as well as a curl.
        // Only the ripped gloves have these hinges; others just curl.
        const float thumbWeight = rig.valveBiped ? gmanThumb : 0.f;
        if (!rig.valveBiped && gmanThumb > curls[0])
            curls[0] = gmanThumb;
        const float gmanThumbState[3] = {
            thumbWeight,
            thumbWeight * bmvr::g_VrGmanThumbCurl,
            thumbWeight * bmvr::g_VrGmanThumbSwingDeg * (3.14159265f / 180.f),
        };
        const size_t n = asset.jointNames.size();
        if (rig.paletteValid && outPalette.size() == n && rig.lastGripCurlMin == gripCurlMin
            && std::memcmp(curls, rig.lastCurl, sizeof(curls)) == 0
            && std::memcmp(gmanThumbState, rig.lastGmanThumb, sizeof(gmanThumbState)) == 0
            && rig.lastStraight == straightMiddle && rig.lastGmanStraight == bmvr::g_VrGmanFingerStraight
            && rig.lastStraightIndex == straightIndex
            && std::memcmp(rig.lastIndexRot, bmvr::g_ButtonFingerRot, sizeof(rig.lastIndexRot)) == 0
            && rig.lastFlat[0] == straightFlat && rig.lastFlat[1] == bmvr::g_ButtonFlatBendDeg
            && rig.lastFlat[2] == bmvr::g_ButtonFlatSpreadDeg
            && std::memcmp(rig.lastGmanRot, bmvr::g_VrGmanFingerRot, sizeof(rig.lastGmanRot)) == 0
            && rig.lastThumbSwing == thumbSwingDeg && rig.lastRest == restShare)
            return true;

        static const float kMaxCurlRadians[vr::VRFinger_Count][3] =
        {
            { 0.75f, 0.90f, 0.65f },
            { 1.15f, 1.25f, 0.90f },
            { 1.15f, 1.25f, 0.90f },
            { 1.15f, 1.25f, 0.90f },
            { 1.15f, 1.25f, 0.90f },
        };
        // Thumb joint angles of the gesture at g_VrGmanThumbCurl 1.
        static const float kGmanThumbRadians[3] = { 0.30f, 0.60f, 0.40f };

        std::vector<VrHandMatrix4>& localMatrices = rig.scratchLocal;
        std::vector<VrHandMatrix4>& modelMatrices = rig.scratchModel;
        localMatrices.assign(rig.bindLocal.begin(), rig.bindLocal.end());
        for (int finger = 0; finger < vr::VRFinger_Count; ++finger)
        {
            const float sign = (rig.valveBiped && finger > 0) ? -1.f : 1.f;
            for (int segment = 0; segment < 3; ++segment)
            {
                const size_t joint = static_cast<size_t>(rig.fingerJoint[finger][segment]);
                float radians = sign * curls[finger] * kMaxCurlRadians[finger][segment];
                // Thumb in/out (levers; user 2026-12-07: round a
                // thick handle the thumb swings in toward the palm, not down):
                // the gesture's root swing hinge, + = in, mirrored per hand.
                if (finger == 0 && segment == 0 && thumbSwingDeg != 0.f)
                    localMatrices[joint] = VrHandMath::Multiply(localMatrices[joint],
                        MakeLocalYRotation((rig.rightHand ? -1.f : 1.f) * thumbSwingDeg * (3.14159265f / 180.f)));
                if (finger == 0 && thumbWeight > 0.f)
                {
                    radians = (1.f - thumbWeight) * radians + gmanThumbState[1] * kGmanThumbRadians[segment];
                    if (segment == 0)
                    {
                        // The rigs are mirrored, so the swing changes sign per hand.
                        const float swing = (rig.rightHand ? -1.f : 1.f) * gmanThumbState[2];
                        localMatrices[joint] = VrHandMath::Multiply(localMatrices[joint], MakeLocalYRotation(swing));
                    }
                }
                const float back = rest && restShare > 0.f
                    ? FingerTouch::Rest::Back(curls[finger]) * kMaxCurlRadians[finger][segment] * restShare : 0.f;
                localMatrices[joint] = VrHandMath::Multiply(
                    localMatrices[joint],
                    MakeLocalZRotation(radians - sign * back));
                // The open hand's own pose (as FingerTouch::Rest::Joint), gone in a fist.
                if (rest && restShare > 0.f)
                {
                    const FingerFit::V3& a = rest->axis[finger][segment];
                    const float axis[3] = { a.x, a.y, a.z };
                    localMatrices[joint] = VrHandMath::Multiply(localMatrices[joint],
                        MakeAxisRotation(axis, rest->angle[finger][segment] * FingerTouch::Rest::Share(curls[finger]) * restShare));
                    if (back != 0.f)
                    {
                        const FingerFit::V3& b = rest->flat[finger][segment];
                        const float flat[3] = { b.x, b.y, b.z };
                        localMatrices[joint] = VrHandMath::Multiply(localMatrices[joint], MakeAxisRotation(flat, back));
                    }
                }
            }
        }

        // Straight middle finger (G-Man gesture on the Black Mesa gloves):
        // each segment turned so it continues the one before it (the first
        // along the wrist -> knuckle line). Bending back about the curl axis
        // made it zig-zag sideways on these rigs, whose joint axes are not
        // square to the finger (user 2026-11-19: "crooked").
        // Same for the pointing index finger (push buttons, straightIndex);
        // both take per-joint bend / side / twist rows on top (rot: VrGmanFinger*,
        // ButtonFinger*), and
        // for all four fingers of the flat hand (big push buttons, straightFlat).
        auto straighten = [&](int finger, float amount, const float (*rot3)[3], float blend = -1.f)
        {
            const bool curlAfter = rot3 != nullptr;
            auto trans = [&](size_t j, float out[3]) {
                for (int r = 0; r < 3; ++r)
                    out[r] = VrHandMath::Get(rig.bindLocal[j], r, 3);
            };
            auto norm = [](float v[3]) {
                const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                if (l < 1e-6f)
                    return false;
                v[0] /= l; v[1] /= l; v[2] /= l;
                return true;
            };
            const int* fj = rig.fingerJoint[finger];
            const float sign = rig.valveBiped ? -1.f : 1.f;
            for (int segment = 0; segment < 3; ++segment)
            {
                const size_t joint = static_cast<size_t>(fj[segment]);
                // Bone direction in the joint's own frame: towards the next
                // joint; the tip has none, so it reuses the previous
                // segment's (same joint-frame convention along the finger).
                float bone[3];
                trans(static_cast<size_t>(fj[segment < 2 ? segment + 1 : 2]), bone);
                // Where it should point, in the parent frame: along this
                // joint's offset from the parent (the parent's bone).
                float want[3];
                trans(joint, want);
                if (!norm(bone) || !norm(want))
                    continue;
                // Into the joint frame (rotation part of the bind local, transposed).
                float a[3];
                for (int r = 0; r < 3; ++r)
                    a[r] = VrHandMath::Get(rig.bindLocal[joint], 0, r) * want[0]
                        + VrHandMath::Get(rig.bindLocal[joint], 1, r) * want[1]
                        + VrHandMath::Get(rig.bindLocal[joint], 2, r) * want[2];
                localMatrices[joint] = VrHandMath::Multiply(rig.bindLocal[joint], MakeTurnTowards(bone, a, amount));
                // Finger tuning (ButtonFinger* / VrGmanFinger* rows), scaled with the
                // straightening's blend: bend / side / twist in the finger's own
                // frame (the bone, the joint's curl axis squared to it, their
                // cross). The joint axes themselves are not square to the
                // finger on these rigs: a plain curl about them bent it sideways.
                if (curlAfter)
                {
                    float bend[3] = { 0.f, 0.f, 1.f };
                    const float d = bend[0] * bone[0] + bend[1] * bone[1] + bend[2] * bone[2];
                    for (int k = 0; k < 3; ++k)
                        bend[k] -= bone[k] * d;
                    if (norm(bend))
                    {
                        const float side[3] = { bone[1] * bend[2] - bone[2] * bend[1], bone[2] * bend[0] - bone[0] * bend[2], bone[0] * bend[1] - bone[1] * bend[0] };
                        const float mirror = rig.rightHand ? -1.f : 1.f;
                        const float w = (blend >= 0.f ? std::min(1.f, blend) : std::min(1.f, amount)) * (3.14159265f / 180.f);
                        const float* rot = rot3[segment];
                        if (rot[0] != 0.f)
                            localMatrices[joint] = VrHandMath::Multiply(localMatrices[joint], MakeAxisRotation(bend, sign * rot[0] * w));
                        if (rot[1] != 0.f)
                            localMatrices[joint] = VrHandMath::Multiply(localMatrices[joint], MakeAxisRotation(side, mirror * rot[1] * w));
                        if (rot[2] != 0.f)
                            localMatrices[joint] = VrHandMath::Multiply(localMatrices[joint], MakeAxisRotation(bone, mirror * rot[2] * w));
                    }
                }
            }
        };
        if (straightMiddle > 0.f)
            // straightMiddle = the gesture's blend (grip fold); the joint rows
            // follow it, not the straighten amount, so they work at any straighten.
            straighten(2, straightMiddle * bmvr::g_VrGmanFingerStraight, bmvr::g_VrGmanFingerRot, straightMiddle);
        if (straightIndex > 0.f)
            straighten(1, straightIndex, bmvr::g_ButtonFingerRot);
        if (straightFlat > 0.f)
        {
            // Flat hand: every finger along its knuckle line, then one bend
            // on all joints and a fan (index toward the thumb, ring and
            // pinky away; middle stays). Blended in with straightFlat.
            const float w = std::min(1.f, straightFlat / std::max(0.01f, bmvr::g_ButtonFlatStraight));
            const float bend = bmvr::g_ButtonFlatBendDeg * w;
            const float spread = bmvr::g_ButtonFlatSpreadDeg * w;
            static const float kFan[5] = { 0.f, 1.f, 0.f, -1.f, -2.f };
            for (int f = 1; f < 5; ++f)
            {
                // The rows are scaled by min(1, amount) inside; undo that so
                // the blend comes from w alone.
                const float k = 1.f / std::max(0.01f, std::min(1.f, straightFlat));
                const float rot[3][3] = { { bend * k, spread * kFan[f] * k, 0.f }, { bend * k, 0.f, 0.f }, { bend * k, 0.f, 0.f } };
                straighten(f, straightFlat, rot);
            }
        }

        for (const int j : rig.order)
        {
            const size_t joint = static_cast<size_t>(j);
            const int parent = asset.jointParents[joint];
            modelMatrices[joint] = (parent >= 0)
                ? VrHandMath::Multiply(modelMatrices[static_cast<size_t>(parent)], localMatrices[joint])
                : localMatrices[joint];
        }

        outPalette.resize(n);
        for (size_t joint = 0; joint < n; ++joint)
        {
            outPalette[joint] = VrHandMath::ToRows3x4(VrHandMath::Multiply(
                modelMatrices[joint],
                asset.inverseBindMatrices[joint]));
        }
        std::memcpy(rig.lastCurl, curls, sizeof(curls));
        std::memcpy(rig.lastGmanThumb, gmanThumbState, sizeof(gmanThumbState));
        rig.lastStraight = straightMiddle;
        rig.lastGmanStraight = bmvr::g_VrGmanFingerStraight;
        rig.lastStraightIndex = straightIndex;
        std::memcpy(rig.lastIndexRot, bmvr::g_ButtonFingerRot, sizeof(rig.lastIndexRot));
        rig.lastFlat[0] = straightFlat;
        rig.lastFlat[1] = bmvr::g_ButtonFlatBendDeg;
        rig.lastFlat[2] = bmvr::g_ButtonFlatSpreadDeg;
        std::memcpy(rig.lastGmanRot, bmvr::g_VrGmanFingerRot, sizeof(rig.lastGmanRot));
        rig.lastThumbSwing = thumbSwingDeg;
        rig.lastRest = restShare;
        rig.lastGripCurlMin = gripCurlMin;
        rig.paletteValid = true;
        return true;
    }

    // VrStockHandPose: left glove fingers in the gun's own stock left-hand
    // pose (idle), wrist kept on the controller. rel = each finger joint
    // relative to L_Wrist on the viewmodel (VR::GetStockOffhandFingers).
    // Only the joint rotations come from the viewmodel; bone lengths come
    // from the glove's source bones (asset.sourceBoneBind: BM bone frames
    // in glove space), so units and per-model bind differences drop out.
    bool BuildStockPosePalette(const VrHandMeshAsset& asset, HandRig& rig, const float rel[15][12],
        std::vector<VrHandMatrixRows3x4>& outPalette)
    {
        if (!rig.built)
            BuildHandRig(asset, rig);
        const size_t n = asset.jointNames.size();
        if (!rig.valid || asset.sourceBoneBind.size() != n)
            return false;
        const int wrist = FindNameIndex(asset.jointNames, rig.rightHand ? "wrist_r" : "wrist_l");
        if (wrist < 0)
            return false;
        auto fromRows = [](const float* r) {
            VrHandMatrix4 m = VrHandMath::Identity();
            for (int row = 0; row < 3; ++row)
                for (int col = 0; col < 4; ++col)
                    VrHandMath::Set(m, row, col, r[row * 4 + col]);
            return m;
        };
        const VrHandMatrix4& gw = asset.sourceBoneBind[static_cast<size_t>(wrist)];
        outPalette.resize(n);
        const VrHandMatrixRows3x4 identity = VrHandMath::ToRows3x4(VrHandMath::Identity());
        for (size_t j = 0; j < n; ++j)
            outPalette[j] = identity;
        for (int finger = 0; finger < 5; ++finger)
        {
            VrHandMatrix4 parentPosed = gw;            // glove space
            VrHandMatrix4 parentBind = gw;
            VrHandMatrix4 parentRel = VrHandMath::Identity(); // viewmodel, wrist-relative
            for (int seg = 0; seg < 3; ++seg)
            {
                const int joint = rig.fingerJoint[finger][seg];
                if (joint < 0 || static_cast<size_t>(joint) >= n)
                    return false;
                const VrHandMatrix4 relB = fromRows(rel[finger * 3 + seg]);
                VrHandMatrix4 parentRelInv, parentBindInv, bindInv;
                const VrHandMatrix4& bind = asset.sourceBoneBind[static_cast<size_t>(joint)];
                if (!VrHandMath::Invert4x4(parentRel, parentRelInv) || !VrHandMath::Invert4x4(parentBind, parentBindInv)
                    || !VrHandMath::Invert4x4(bind, bindInv))
                    return false;
                VrHandMatrix4 local = VrHandMath::Multiply(parentRelInv, relB);
                // Rotation, normalised per column (viewmodel bones can carry scale).
                for (int col = 0; col < 3; ++col)
                {
                    float len = 0.f;
                    for (int row = 0; row < 3; ++row)
                        len += VrHandMath::Get(local, row, col) * VrHandMath::Get(local, row, col);
                    len = std::sqrt(len);
                    if (len < 1e-6f)
                        return false;
                    for (int row = 0; row < 3; ++row)
                        VrHandMath::Set(local, row, col, VrHandMath::Get(local, row, col) / len);
                }
                const VrHandMatrix4 bindLocal = VrHandMath::Multiply(parentBindInv, bind);
                for (int row = 0; row < 3; ++row)
                    VrHandMath::Set(local, row, 3, VrHandMath::Get(bindLocal, row, 3));
                const VrHandMatrix4 posed = VrHandMath::Multiply(parentPosed, local);
                outPalette[static_cast<size_t>(joint)] = VrHandMath::ToRows3x4(VrHandMath::Multiply(posed, bindInv));
                parentPosed = posed;
                parentBind = bind;
                parentRel = relB;
            }
        }
        // The curl palette cache must rebuild once the stock pose ends.
        rig.paletteValid = false;
        return true;
    }

    // Pinch (VrStockHandPose): thumb and index meet, the rest tuck in. For
    // the MP5 charging handle, the glock slide and the grenade pin ring.
    bool LeftGlovePinch()
    {
        if (!bmvr::g_VrStockHandPose)
            return false;
        if (bmvr::g_VrPinchForce)
            return true;
        if (MagReload::g_BoltGrab.load(std::memory_order_relaxed))
        {
            const int w = MagReload::g_Weapon.load(std::memory_order_relaxed);
            if (w == MagReload::kWeaponMp5 || w == MagReload::kWeaponGlock)
                return true;
        }
        // A shotgun shell in the hand, held by its base like the stock
        // shell reload (user, 2026-11-18).
        if (MagReload::g_Weapon.load(std::memory_order_relaxed) == MagReload::kWeaponShotgun
            && MagReload::g_State.load(std::memory_order_relaxed) == MagReload::kInHand)
            return true;
        if (MagReload::g_PinWeapon.load(std::memory_order_relaxed))
        {
            const int s = MagReload::g_PinState.load(std::memory_order_relaxed);
            return s == MagReload::kPinHeld || s == MagReload::kPinPulledInHand;
        }
        return false;
    }
    constexpr float kPinchRest[3] = { 0.80f, 0.90f, 0.95f }; // middle, ring, pinky

    void BuildBindPosePalette(const VrHandMeshAsset& asset, std::vector<VrHandMatrixRows3x4>& outPalette)
    {
        outPalette.resize(asset.jointNames.size());
        const VrHandMatrixRows3x4 identity = VrHandMath::ToRows3x4(VrHandMath::Identity());
        for (size_t i = 0; i < outPalette.size(); ++i)
            outPalette[i] = identity;
    }

    // BuildSummaryCurlPalette only reads flFingerCurl: VR::GetFingerCurls.
    bool TryGetSummary(vr::VRActionHandle_t action, vr::VRSkeletalSummaryData_t& out)
    {
        out = {};
        if (g_Game && g_Game->m_VR)
        {
            float curls[5]{};
            if (g_Game->m_VR->GetFingerCurls(action, curls))
            {
                for (int i = 0; i < vr::VRFinger_Count && i < 5; ++i)
                    out.flFingerCurl[i] = curls[i];
                return true;
            }
        }
        return false;
    }

    Vector FlashlightBoostAt(const Vector& palm)
    {
        Vector add(0.f, 0.f, 0.f);
        if (!g_Game || !g_Game->m_VR)
            return add;
        Vector origin{};
        Vector forward{};
        if (!g_Game->m_VR->CopyFlashlightState(origin, forward))
            return add;
        Vector delta = palm - origin;
        const float dist = delta.Length();
        if (!(dist > 1.f) || !(dist < 2500.f))
            return add;
        delta = delta * (1.f / dist);
        const float spot = delta.Dot(forward);
        if (spot < 0.35f)
            return add;
        const float cone = (spot - 0.35f) / 0.65f;
        const float atten = 750.f / (750.f + dist);
        const float beam = cone * atten * 0.85f;
        add.x = beam;
        add.y = beam;
        add.z = beam * 0.82f;
        return add;
    }

    // GetLightForPoint goes through the engine's light cache, which is not
    // thread-safe: called from the material thread (multicore) it raced the
    // game thread and left a cycle in a cache bucket — engine.dll spun
    // forever in the lookup (train intro, 2026-10-15). The game thread fills
    // this cache (VR::TickMatQueueFromRenderView); drawing only reads it.
    struct PalmLightEntry { Vector pos{}; Vector rgb{}; bool valid = false; };
    std::mutex g_PalmLightMutex;
    PalmLightEntry g_PalmLight[2];

    bool CachedPalmLight(const Vector& palm, Vector& rgb)
    {
        std::lock_guard<std::mutex> lock(g_PalmLightMutex);
        int best = -1;
        float bestD = 48.f * 48.f;   // within ~1.2 m of a sampled hand
        for (int i = 0; i < 2; ++i)
        {
            if (!g_PalmLight[i].valid)
                continue;
            const float d = (g_PalmLight[i].pos - palm).LengthSqr();
            if (d < bestD)
            {
                bestD = d;
                best = i;
            }
        }
        if (best < 0)
            return false;
        rgb = g_PalmLight[best].rgb;
        return true;
    }

    // Which hand the game draws (vr_engine_offhand.h) and which this glove
    // (user 2026-12-07: the two looked different), logged on every change.
    void NoteHandDrawSource(int side, bool byGame)
    {
        static int s_last[2] = { -1, -1 };
        static int s_logs = 0;
        const int v = byGame ? 1 : 0;
        if (s_last[side] == v)
            return;
        s_last[side] = v;
        if (s_logs >= 200)
            return;
        ++s_logs;
        const bool empty = g_Game && g_Game->m_VR && g_Game->m_VR->WantsRightGloveVisible();
        Game::logMsg("Hand draw: %s hand by %s (%s)", side ? "right" : "left",
            byGame ? "the game" : "the mod's glove", empty ? "empty hands" : "gun out");
    }

    Vector SamplePalmSceneLight(const Vector& palm, float& outEnvExposure)
    {
        BMVR_PROF("gloves: light");
        // Diffuse uses a high floor so indoor gloves stay readable.
        // Spec/cubemap uses raw luma so dark rooms do not stay chrome.
        outEnvExposure = 0.45f;
        Vector rgb(1.f, 1.f, 1.f);
        if (bmvr::g_VrHandLightRaw)
        {
            // A/B: the light the game reports at the palm, unchanged (0..1 scale),
            // plus the flashlight; no floor, lift or tint.
            Vector raw(0.f, 0.f, 0.f);
            if (CachedPalmLight(palm, raw))
            {
                if (raw.x > 1.5f || raw.y > 1.5f || raw.z > 1.5f)
                {
                    raw.x *= (1.f / 255.f);
                    raw.y *= (1.f / 255.f);
                    raw.z *= (1.f / 255.f);
                }
                rgb = Vector(std::max(0.f, raw.x), std::max(0.f, raw.y), std::max(0.f, raw.z));
            }
            const float luma = 0.2126f * rgb.x + 0.7152f * rgb.y + 0.0722f * rgb.z;
            outEnvExposure = std::clamp(luma, 0.03f, 1.35f);
            const Vector beam = FlashlightBoostAt(palm);
            rgb.x = std::clamp(rgb.x + beam.x * 0.28f, 0.f, 1.28f);
            rgb.y = std::clamp(rgb.y + beam.y * 0.28f, 0.f, 1.28f);
            rgb.z = std::clamp(rgb.z + beam.z * 0.28f, 0.f, 1.28f);
            outEnvExposure = std::clamp(outEnvExposure + beam.x * 0.55f, 0.03f, 1.5f);
            return rgb;
        }
        if (CachedPalmLight(palm, rgb))
        {
            if (rgb.x > 1.5f || rgb.y > 1.5f || rgb.z > 1.5f)
            {
                rgb.x *= (1.f / 255.f);
                rgb.y *= (1.f / 255.f);
                rgb.z *= (1.f / 255.f);
            }
            rgb.x = std::max(0.f, rgb.x);
            rgb.y = std::max(0.f, rgb.y);
            rgb.z = std::max(0.f, rgb.z);
            const float luma = 0.2126f * rgb.x + 0.7152f * rgb.y + 0.0722f * rgb.z;
            outEnvExposure = std::clamp(luma, 0.03f, 1.35f);
            const float safe = std::max(luma, 0.0001f);
            const float lift = 0.18f + 0.92f * (luma / (luma + 0.22f));
            const float tx = rgb.x / safe;
            const float ty = rgb.y / safe;
            const float tz = rgb.z / safe;
            constexpr float kTint = 0.28f;
            rgb.x = lift * (1.f - kTint + kTint * tx);
            rgb.y = lift * (1.f - kTint + kTint * ty);
            rgb.z = lift * (1.f - kTint + kTint * tz);
        }
        const Vector beam = FlashlightBoostAt(palm);
        rgb.x += beam.x * 0.28f;
        rgb.y += beam.y * 0.28f;
        rgb.z += beam.z * 0.28f;
        outEnvExposure = std::clamp(outEnvExposure + beam.x * 0.55f, 0.03f, 1.5f);
        rgb.x = std::clamp(rgb.x, 0.06f, 1.28f);
        rgb.y = std::clamp(rgb.y, 0.06f, 1.28f);
        rgb.z = std::clamp(rgb.z, 0.06f, 1.28f);
        return rgb;
    }
}

struct BmVrGloves::Impl
{
    struct Hand
    {
        const char* fileName = nullptr;
        VrHandMeshAsset asset;
        // Sleeve cuff + its end fill (BmHands::GloveCuff), drawn with the
        // glove's palette; empty when the hand has none.
        VrHandMeshAsset cuff, cuffCap;
        std::vector<VrHandMatrixRows3x4> palette;
        HandRig rig;
        // Palm scene light is sampled per hand per eye; both eyes of a frame
        // ask for the same palm position.
        bool lightValid = false;
        uint32_t lightTick = 0;
        Vector lightPalm{};
        Vector lightRgb{};
        float lightExposure = 0.45f;
    };

    Hand hev[2];
    Hand bare[2];
    // HEV cuff caps drawn over the gun's own hands (BmHands::GunCuffCap).
    VrHandMeshAsset gunCap[2][2];          // [0 HEV, 1 bare][hand]
    BmHands::ArmCaps armCaps[2][2];        // [0 HEV, 1 bare][side] (BmHands::GunArmCaps)
    int armCapsState[2][2] = {};           // 0 not tried, 1 loaded, -1 none
    int gunCapLoaded[2][2] = {};           // 0 not tried, 1 loaded, -1 none (cuff closed)
    // Reload guide meshes (BmHands::GhostPart), cut from the game's
    // viewmodels once; ghostTried keeps a missing part from retrying.
    VrHandMeshAsset ghost[ReloadGhost::kMeshCount];
    bool ghostLoaded[ReloadGhost::kMeshCount] = {};
    bool ghostTried = false;
    std::vector<VrHandMatrixRows3x4> ghostPalette;
    // Per part: its long axis and its second axis, in the mesh's own frame
    // (the guide's scanlines run along the part, not the world).
    float ghostAxis[ReloadGhost::kMeshCount][3]{};
    float ghostAxis2[ReloadGhost::kMeshCount][3]{};

    // Pickup highlight (vr_pickup.cpp): one mesh per hand slot, the item's
    // whole world model (BmHands::PickupMesh), reloaded when the model changes.
    VrHandMeshAsset pickup[2];
    std::string pickupPath[2];
    bool pickupOk[2] = {};
    float pickupAxis[2][3]{};
    float pickupAxis2[2][3]{};

    // Leaves only the plug: on the bone with the most of the mesh in the glow's box, the largest piece and what lies within
    // that (its pins). The bone has the first stretch of the cable too, a piece of its own.
    static bool OnlyEnd(VrHandMeshAsset& mesh, const VR::PickupGlow& g, std::string& path)
    {
        const size_t joints = mesh.jointNames.size();
        if (g.bones <= 0 || joints > static_cast<size_t>(VR::PickupGlow::kBones) || mesh.inverseBindMatrices.size() != joints)
            return false;
        auto rows = [](const float* m, const float p[3], float out[3]) {
            for (int r = 0; r < 3; ++r)
                out[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3];
        };
        std::vector<int> in(joints, 0);
        for (const VrHandVertex& v : mesh.vertices)
        {
            const size_t j = v.joints[0];
            if (j >= joints)
                continue;
            const VrHandMatrix4& b = mesh.inverseBindMatrices[j];
            float own[3], world[3], box[3];
            for (int r = 0; r < 3; ++r)
                own[r] = b.m[r] * v.position[0] + b.m[4 + r] * v.position[1] + b.m[8 + r] * v.position[2] + b.m[12 + r];
            rows(g.bone[j], own, world);
            rows(g.toBox, world, box);
            bool inside = true;
            for (int k = 0; k < 3; ++k)
                inside = inside && box[k] >= g.boxLo[k] && box[k] <= g.boxHi[k];
            in[j] += inside;
        }
        const auto most = std::max_element(in.begin(), in.end());
        if (most == in.end() || *most == 0)
            return false;
        const size_t bone = static_cast<size_t>(most - in.begin());
        std::vector<std::uint16_t> kept;
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
            if (mesh.vertices[mesh.indices[i]].joints[0] == bone && mesh.vertices[mesh.indices[i + 1]].joints[0] == bone
                && mesh.vertices[mesh.indices[i + 2]].joints[0] == bone)
                kept.insert(kept.end(), { mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2] });
        if (kept.empty())
            return false;
        // Pieces: triangles that share a corner's place.
        std::map<std::array<int, 3>, int> places;
        std::vector<int> piece;
        auto root = [&](int i) {
            while (piece[i] != i)
                i = piece[i] = piece[piece[i]];
            return i;
        };
        std::vector<int> corner(kept.size());
        for (size_t i = 0; i < kept.size(); ++i)
        {
            const float* p = mesh.vertices[kept[i]].position;
            const std::array<int, 3> at{ static_cast<int>(std::lround(p[0] * 100.f)), static_cast<int>(std::lround(p[1] * 100.f)),
                static_cast<int>(std::lround(p[2] * 100.f)) };
            const auto place = places.emplace(at, static_cast<int>(piece.size()));
            if (place.second)
                piece.push_back(place.first->second);
            corner[i] = place.first->second;
            if (i % 3)
                piece[root(corner[i])] = root(corner[i - 1]);
        }
        struct Extent { int count = 0; float lo[3]{ 1e9f, 1e9f, 1e9f }, hi[3]{ -1e9f, -1e9f, -1e9f }; };
        std::map<int, Extent> extents;
        for (size_t i = 0; i < kept.size(); ++i)
        {
            Extent& e = extents[root(corner[i])];
            ++e.count;
            for (int k = 0; k < 3; ++k)
            {
                e.lo[k] = std::min(e.lo[k], mesh.vertices[kept[i]].position[k]);
                e.hi[k] = std::max(e.hi[k], mesh.vertices[kept[i]].position[k]);
            }
        }
        const Extent& plug = std::max_element(extents.begin(), extents.end(), [](const auto& a, const auto& b) { return a.second.count < b.second.count; })->second;
        std::vector<std::uint16_t> whole;
        whole.swap(kept);
        for (size_t i = 0; i < whole.size(); ++i)
        {
            const Extent& e = extents[root(corner[i])];
            bool within = true;
            for (int k = 0; k < 3; ++k)
                within = within && (e.lo[k] + e.hi[k]) * 0.5f > plug.lo[k] && (e.lo[k] + e.hi[k]) * 0.5f < plug.hi[k];
            if (within)
                kept.push_back(whole[i]);
        }
        Game::logMsg("Pickup highlight %s: only its end, %s, %zu of %zu triangles", path.c_str(), mesh.jointNames[bone].c_str(), kept.size() / 3,
            mesh.indices.size() / 3);
        mesh.indices.swap(kept);
        mesh.sourcePath += "#" + std::to_string(bone);   // the renderer's key
        return true;
    }

    // Only what hangs on that bone, and its box.
    static bool OnlyBone(VrHandMeshAsset& mesh, int bone, float lo[3], float hi[3])
    {
        std::vector<std::uint16_t> kept;
        for (int k = 0; k < 3; ++k)
            lo[k] = 1e9f, hi[k] = -1e9f;
        auto on = [&](size_t i) { return mesh.vertices[mesh.indices[i]].joints[0] == bone; };
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
            if (on(i) && on(i + 1) && on(i + 2))
                for (size_t n = i; n < i + 3; ++n)
                {
                    kept.push_back(mesh.indices[n]);
                    for (int k = 0; k < 3; ++k)
                    {
                        lo[k] = std::min(lo[k], mesh.vertices[mesh.indices[n]].position[k]);
                        hi[k] = std::max(hi[k], mesh.vertices[mesh.indices[n]].position[k]);
                    }
                }
        if (kept.empty() || mesh.jointNames.size() <= static_cast<size_t>(bone))
            return false;
        Game::logMsg("Pickup highlight: only bone %s, %zu of %zu triangles", mesh.jointNames[bone].c_str(), kept.size() / 3, mesh.indices.size() / 3);
        mesh.indices.swap(kept);
        mesh.sourcePath += "#bone" + std::to_string(bone);   // the renderer's key
        return true;
    }

    bool LoadPickup(int s, const VR::PickupGlow& g)
    {
        const char* model = g.model;
        std::string path = model;
        if (g.end)
            path += "#" + std::to_string(g.index);
        if (g.onlyBone >= 0)
            path += "#bone" + std::to_string(g.onlyBone);
        if (pickupPath[s] == path)
            return pickupOk[s];
        pickupPath[s] = path;
        float lo[3]{}, hi[3]{};
        std::string error;
        pickupOk[s] = BmHands::PickupMesh(model, pickup[s], lo, hi, error) && (!g.end || OnlyEnd(pickup[s], g, path));
        if (pickupOk[s] && g.onlyBone >= 0)
            pickupOk[s] = OnlyBone(pickup[s], g.onlyBone, lo, hi);
        if (pickupOk[s])
        {
            int order[3] = { 0, 1, 2 };
            std::sort(order, order + 3, [&](int x, int y) { return hi[x] - lo[x] > hi[y] - lo[y]; });
            for (int k = 0; k < 3; ++k)
                pickupAxis[s][k] = pickupAxis2[s][k] = 0.f;
            pickupAxis[s][order[0]] = 1.f;
            pickupAxis2[s][order[1]] = 1.f;
        }
        return pickupOk[s];
    }
    void LoadReloadGhosts()
    {
        if (ghostTried)
            return;
        ghostTried = true;
        int ok = 0;
        for (int p = 0; p < ReloadGhost::kMeshCount; ++p)
        {
            std::string error;
            ghostLoaded[p] = BmHands::GhostPart(p, ghost[p], error);
            // The glock's stand-in round is drawn solid: brass (the glove
            // shader gives orange-ish colours its metal shine).
            if (p == ReloadGhost::kGlockRound && ghostLoaded[p])
            {
                ghost[p].baseColorTextureBytes.clear();
                ghost[p].fallbackColorArgb = 0xFFB98A3Eu;
                // Guide meshes keep a welded normal in weights 1-3 (their
                // outline); the glove shader skins with all four weights, which
                // stretched the round into a long black sliver.
                // Centred on the round itself: the MP5's Shell_New bone origin
                // sits ~10 units from its mesh, so it swung in wide circles.
                double cx = 0.0, cy = 0.0, cz = 0.0;
                for (const VrHandVertex& gv : ghost[p].vertices)
                {
                    cx += gv.position[0];
                    cy += gv.position[1];
                    cz += gv.position[2];
                }
                const double nv = ghost[p].vertices.empty() ? 1.0 : double(ghost[p].vertices.size());
                for (VrHandVertex& gv : ghost[p].vertices)
                {
                    gv.weights[0] = 1.f;
                    gv.weights[1] = gv.weights[2] = gv.weights[3] = 0.f;
                    gv.joints[0] = gv.joints[1] = gv.joints[2] = gv.joints[3] = 0;
                    gv.position[0] -= static_cast<float>(cx / nv);
                    gv.position[1] -= static_cast<float>(cy / nv);
                    gv.position[2] -= static_cast<float>(cz / nv);
                }
            }
            ghostAxis[p][0] = 1.f;
            ghostAxis2[p][1] = 1.f;
            if (ghostLoaded[p])
            {
                float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f };
                for (const auto& v : ghost[p].vertices)
                    for (int k = 0; k < 3; ++k)
                    {
                        lo[k] = (std::min)(lo[k], v.position[k]);
                        hi[k] = (std::max)(hi[k], v.position[k]);
                    }
                int order[3] = { 0, 1, 2 };
                std::sort(order, order + 3, [&](int x, int y) { return hi[x] - lo[x] > hi[y] - lo[y]; });
                ghostAxis[p][0] = ghostAxis[p][1] = ghostAxis[p][2] = 0.f;
                ghostAxis2[p][0] = ghostAxis2[p][1] = ghostAxis2[p][2] = 0.f;
                ghostAxis[p][order[0]] = 1.f;
                ghostAxis2[p][order[1]] = 1.f;
            }
            ok += ghostLoaded[p] ? 1 : 0;
        }
        Game::logMsg("Reload guides: %d/%d part meshes built", ok, static_cast<int>(ReloadGhost::kMeshCount));
    }
    VrHandRendererD3D9 renderer;
    hevr::NativeBody nativeBody;
    bool assetAttempted = false;
    bool assetsLoaded = false;
    bool hevLoaded = false;
    bool bareLoaded = false;
    bool unavailable = false;
    bool loggedReady = false;
    std::string failure;
    // The hand size the loaded assets were built at, so the panel can switch live.
    float builtBlackMesaScale = 0.f;
    bool builtPack = false;   // ... and BmHands::g_PackGuns then

    void Fail(const std::string& reason)
    {
        unavailable = true;
        failure = reason;
        Game::logMsg("VR gloves fail: %s", reason.c_str());
    }

    void ResetAssets()
    {
        for (Hand* h : { &hev[0], &hev[1], &bare[0], &bare[1] })
        {
            h->asset = VrHandMeshAsset{};
            h->palette.clear();
            h->rig = HandRig{};
        }
        assetAttempted = assetsLoaded = hevLoaded = bareLoaded = unavailable = false;
        loggedReady = false;
        failure.clear();
    }

    // Black Mesa's own hands, built from the installed game files.
    bool LoadBlackMesaHands(float scale)
    {
        // HEV and bare hands apart: with no glove files to fall back on, one
        // variant the game files lack (a mod) must not cost the other.
        std::string hevError, bareError;
        bool hevOk = true, bareOk = true;
        for (int i = 0; i < 2 && hevOk; ++i)
            hevOk = BmHands::Build(BmHands::Variant::Hev, i, scale, hev[i].asset, hevError);
        for (int i = 0; i < 2 && bareOk; ++i)
            bareOk = BmHands::Build(BmHands::Variant::Bare, i, scale, bare[i].asset, bareError);
        for (int v = 0; v < 2; ++v)
        {
            if (v == 0 ? hevOk : bareOk)
                continue;
            Game::logMsg("VR Black Mesa %s hands failed (%s)", v == 0 ? "HEV" : "bare", (v == 0 ? hevError : bareError).c_str());
            for (Hand* h : { v == 0 ? &hev[0] : &bare[0], v == 0 ? &hev[1] : &bare[1] })
                h->asset = h->cuff = h->cuffCap = VrHandMeshAsset{};
        }
        if (!hevOk && !bareOk)
            return false;
        for (int i = 0; i < 2; ++i)
        {
            hev[i].cuff = hev[i].cuffCap = bare[i].cuff = bare[i].cuffCap = VrHandMeshAsset{};
            if (hevOk)
            {
                BuildBindPosePalette(hev[i].asset, hev[i].palette);
                BmHands::GloveCuff(BmHands::Variant::Hev, i, hev[i].cuff, hev[i].cuffCap);
            }
            if (bareOk)
            {
                BuildBindPosePalette(bare[i].asset, bare[i].palette);
                BmHands::GloveCuff(BmHands::Variant::Bare, i, bare[i].cuff, bare[i].cuffCap);
            }
        }
        // Mesh size per glove (user 2026-11-19: right glove looked bigger).
        for (Hand* h : { &hev[0], &hev[1], &bare[0], &bare[1] })
        {
            if (h->asset.vertices.empty())
                continue;
            float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f };
            for (const auto& v : h->asset.vertices)
                for (int k = 0; k < 3; ++k)
                {
                    lo[k] = (std::min)(lo[k], v.position[k]);
                    hi[k] = (std::max)(hi[k], v.position[k]);
                }
            Game::logMsg("VR glove %s mesh size x %.3f y %.3f z %.3f m (z from %.3f)", h->asset.sourcePath.c_str(),
                hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], lo[2]);
        }
        hev[0].fileName = "bm:hev_left";
        hev[1].fileName = "bm:hev_right";
        bare[0].fileName = "bm:bare_left";
        bare[1].fileName = "bm:bare_right";
        hevLoaded = hevOk;
        bareLoaded = bareOk;
        Game::logMsg("VR gloves loaded source=blackmesa scale=%.2f hev=%u/%u bare=%u/%u verts",
            scale,
            static_cast<unsigned>(hev[0].asset.vertices.size()), static_cast<unsigned>(hev[1].asset.vertices.size()),
            static_cast<unsigned>(bare[0].asset.vertices.size()), static_cast<unsigned>(bare[1].asset.vertices.size()));
        // Same game files: build the reload guide meshes now, not on the
        // first reload (a VPK read mid-fight would hitch).
        LoadReloadGhosts();
        return true;
    }

    bool EnsureAssets()
    {
        const float wantScale = std::clamp(bmvr::g_VrHandsBlackMesaScale, 0.4f, 1.5f);
        const bool wantPack = BmHands::g_PackGuns.load(std::memory_order_relaxed);
        if (assetAttempted && (std::fabs(wantScale - builtBlackMesaScale) > 1e-4f || wantPack != builtPack))
        {
            Game::logMsg("VR gloves: rebuilding (hand size %.2f%s)", wantScale, wantPack ? ", weapon pack" : "");
            ResetAssets();
        }
        if (unavailable)
            return false;
        if (assetsLoaded)
            return true;
        if (assetAttempted)
            return false;
        assetAttempted = true;
        builtBlackMesaScale = wantScale;
        builtPack = wantPack;
        // The only source since 2026-12-07 (user: no hand models of our own or
        // from third parties): the game's own arms, built from the installed
        // VPKs. The ripped HEV / bare-hand GLBs (VR/hands) and SteamVR's
        // vr_glove fallback are gone; a build failure (a game update that
        // moved the arms) leaves the mod's glove out, and the game-drawn
        // hands still show whenever a gun model is out.
        if (LoadBlackMesaHands(wantScale))
        {
            assetsLoaded = true;
            return true;
        }
        Game::noteMissingOffset("hands from the game files");
        Fail("Black Mesa's hands could not be built from the game files (see the line above); please report this");
        return false;
    }
};

BmVrGloves::BmVrGloves()
    : m_Impl(std::make_unique<Impl>())
{
}

BmVrGloves::~BmVrGloves() = default;

void BmVrGloves::OnDeviceLost()
{
    if (m_Impl)
    {
        m_Impl->renderer.OnDeviceLost();
        m_Impl->nativeBody.deviceLost();
    }
}

bool BmVrGloves::AssetsReady() const
{
    return m_Impl && m_Impl->assetsLoaded;
}

bool BmVrGloves::HasBareHands() const
{
    return m_Impl && m_Impl->bareLoaded;
}

bool BmVrGloves::Failed() const
{
    return m_Impl && m_Impl->unavailable;
}

const std::string& BmVrGloves::FailureReason() const
{
    static const std::string kEmpty;
    return m_Impl ? m_Impl->failure : kEmpty;
}

bool BmVrGloves::WarmupGpu(IDirect3DDevice9* device, const hevr::Input* nativeBody)
{
    if (!device || !m_Impl || !m_Impl->EnsureAssets())
        return false;
    if (nativeBody && nativeBody->valid)
        m_Impl->nativeBody.warmup(device, *nativeBody);
    auto warmup = [&](int gpuIndex, Impl::Hand& hand, const char* label) {
        std::string error;
        if (m_Impl->renderer.EnsureHandMesh(device, gpuIndex, hand.asset, error))
            return true;
        if (!error.empty())
        {
            static int s_warmLog;
            if (s_warmLog < 8)
            {
                Game::logMsg("VR glove warmup %s: %s", label, error.c_str());
                ++s_warmLog;
            }
        }
        return false;
    };
    bool ok = false;
    if (m_Impl->hevLoaded)
    {
        ok |= warmup(0, m_Impl->hev[0], "hev-left");
        warmup(1, m_Impl->hev[1], "hev-right");
    }
    if (m_Impl->bareLoaded)
    {
        ok |= warmup(2, m_Impl->bare[0], "bare-left");
        warmup(3, m_Impl->bare[1], "bare-right");
    }
    // Reload guide meshes: uploaded with the gloves, not on the first reload.
    for (int p = 0; p < ReloadGhost::kMeshCount; ++p)
    {
        if (!m_Impl->ghostLoaded[p])
            continue;
        std::string error;
        static int s_ghostWarmLog;
        if (!m_Impl->renderer.EnsureHandMesh(device, VrHandRendererD3D9::kGhostMeshBase + p, m_Impl->ghost[p], error)
            && !error.empty() && s_ghostWarmLog < 8)
        {
            ++s_ghostWarmLog;
            Game::logMsg("Reload guide %s warmup: %s", ReloadGhost::Def(p).name, error.c_str());
        }
    }
    return ok;
}

namespace
{
    // When the off-hand glove was last skipped for the gun's own hand.
    DWORD g_OffGloveHiddenMs = 0;

    // Centre of the drawn left fist for the magazine in the hand
    // (MagReload::g_LeftPalmLocal): the mean of the wrist and the middle
    // finger's three joints as posed (curled around a held magazine, they
    // ring the inside of the fist), in the controller frame the viewmodel
    // draw uses (OffhandWorldPoseForDraw).
    // VrClipHandPose: Black Mesa's L_Wrist frame on the drawn left glove
    // (MagReload::g_LeftClipWrist, controller frame) while it shows a
    // reload-clip pose. BuildStockPosePalette leaves the wrist joint at
    // identity, so the frame is world * the glove's source wrist bone.
    // Units: the source bones are Black Mesa's in glove metres (x size), so
    // the wrist -> middle knuckle distance against Black Mesa's own (5.894
    // model units, rigid in every clip frame measured) gives game units per
    // model unit at the glove's size.
    // The glove's place in its controller's frame (x forward, y left, z up; game units).
    FingerFit::M34 GloveInHandFrame(const VrHandMatrix4& world, const Vector& controller, const QAngle& controllerAng)
    {
        BMVR_PROF("gloves: hand frame");
        Vector f, r, u;
        QAngle::AngleVectors(controllerAng, &f, &r, &u);
        const Vector ax[3] = { f, r * -1.f, u };
        FingerFit::M34 o;
        for (int c = 0; c < 4; ++c)
        {
            Vector v(VrHandMath::Get(world, 0, c), VrHandMath::Get(world, 1, c), VrHandMath::Get(world, 2, c));
            if (c == 3)
                v = v - controller;
            for (int k = 0; k < 3; ++k)
                o.m[k][c] = v.Dot(ax[k]);
        }
        return o;
    }

#include "vr_held_mag_grip.h"

    // The left glove for the host tests (tools/tests, hand_glove.h): VR/hand_glove.txt (rig, mesh, and where the glove
    // sits against the controller a held prop follows, VR::CarryHandPose) and VR/hand_glove.bmp (its texture). Written
    // when the glove or its place changed, at most every 2 s.
    void DumpGlove(const VrHandMeshAsset& asset, const HandRig& rig, const VrHandMatrix4& world,
        const Vector& controller, const QAngle& controllerAng, float unitsPerMeter)
    {
        static const VrHandMeshAsset* s_asset = nullptr;
        static float s_rel[12]{};
        static DWORD s_lastMs = 0;
        if (!rig.valid || !asset.IsValid())
            return;
        float rel[12];
        const FingerFit::M34 place = GloveInHandFrame(world, controller, controllerAng);
        std::memcpy(rel, place.m, sizeof(rel));
        float diff = 0.f;
        for (int k = 0; k < 12; ++k)
            diff = std::max(diff, std::fabs(rel[k] - s_rel[k]) * ((k % 4) == 3 ? 1.f : 40.f));
        const DWORD now = GetTickCount();
        if (s_asset == &asset && diff < 0.05f)
            return;
        if (s_lastMs && now - s_lastMs < 2000)
            return;
        s_asset = &asset;
        std::memcpy(s_rel, rel, sizeof(rel));
        s_lastMs = now;

        const std::string path = bmvr::VrFilePath("hand_glove.txt");
        const std::string tmp = path + ".tmp";
        FILE* fp = std::fopen(tmp.c_str(), "wb");
        if (!fp)
            return;
        std::fprintf(fp, "# Written by the VR mod for tools/tests (src/vr_hands.cpp DumpGlove): the left glove as drawn holding a prop.\n"
            "# Not a setting: it can be deleted.\n"
            "# Matrices are 16 numbers, rows of 4x4. world: glove model (metres) -> controller frame (x forward, y left,\n"
            "# z up; game units). finger <f> <segment> <joint>; joint <i> <parent> <name> <bindLocal 16> <inverseBind 16>.\n");
        std::fprintf(fp, "glove valve %d right %d unitsPerMeter %.4f\n", rig.valveBiped ? 1 : 0, rig.rightHand ? 1 : 0,
            unitsPerMeter);
        std::fprintf(fp, "world");
        for (int k = 0; k < 12; ++k)
            std::fprintf(fp, " %.6f", rel[k]);
        std::fprintf(fp, " 0 0 0 1\n");
        for (int fi = 0; fi < vr::VRFinger_Count; ++fi)
            for (int sg = 0; sg < 3; ++sg)
                std::fprintf(fp, "finger %d %d %d\n", fi, sg, rig.fingerJoint[fi][sg]);
        auto rows = [&](const VrHandMatrix4& m) {
            for (int rr = 0; rr < 4; ++rr)
                for (int cc = 0; cc < 4; ++cc)
                    std::fprintf(fp, " %.6f", VrHandMath::Get(m, rr, cc));
        };
        for (size_t j = 0; j < asset.jointNames.size(); ++j)
        {
            std::fprintf(fp, "joint %d %d %s", static_cast<int>(j), asset.jointParents[j], asset.jointNames[j].c_str());
            rows(j < rig.bindLocal.size() ? rig.bindLocal[j] : asset.bindMatrices[j]);
            rows(asset.inverseBindMatrices[j]);
            std::fprintf(fp, "\n");
        }
        for (const VrHandVertex& v : asset.vertices)
            std::fprintf(fp, "v %.5f %.5f %.5f %.4f %.4f %d %d %d %d %.3f %.3f %.3f %.3f\n", v.position[0], v.position[1],
                v.position[2], v.uv[0], v.uv[1], v.joints[0], v.joints[1], v.joints[2], v.joints[3], v.weights[0],
                v.weights[1], v.weights[2], v.weights[3]);
        for (size_t t = 0; t + 2 < asset.indices.size(); t += 3)
            std::fprintf(fp, "t %d %d %d\n", asset.indices[t], asset.indices[t + 1], asset.indices[t + 2]);
        std::fclose(fp);
        MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (!asset.baseColorTextureBytes.empty())
        {
            const std::string bmp = bmvr::VrFilePath("hand_glove.bmp");
            if (FILE* fb = std::fopen(bmp.c_str(), "wb"))
            {
                std::fwrite(asset.baseColorTextureBytes.data(), 1, asset.baseColorTextureBytes.size(), fb);
                std::fclose(fb);
            }
        }
        Game::logMsg("Glove for the host tests written to %s (%d joints, %d vertices)", path.c_str(),
            static_cast<int>(asset.jointNames.size()), static_cast<int>(asset.vertices.size()));
    }

    // The left glove's Black Mesa wrist in the world, its origin, and game units per model unit at the glove's size.
    bool GloveWrist(const VrHandMeshAsset& asset, const VrHandMatrix4& world, VrHandMatrix4& w, Vector& wo, float& unit)
    {
        static const VrHandMeshAsset* s_asset = nullptr;
        static int s_wrist = -1, s_middle = -1;
        if (s_asset != &asset)
        {
            s_asset = &asset;
            s_wrist = FindNameIndex(asset.jointNames, "wrist_l");
            s_middle = FindNameIndex(asset.jointNames, "finger_middle_0_l");
        }
        const size_t n = asset.sourceBoneBind.size();
        if (s_wrist < 0 || s_middle < 0 || static_cast<size_t>(s_wrist) >= n || static_cast<size_t>(s_middle) >= n)
            return false;
        w = VrHandMath::Multiply(world, asset.sourceBoneBind[static_cast<size_t>(s_wrist)]);
        const VrHandMatrix4 mid = VrHandMath::Multiply(world, asset.sourceBoneBind[static_cast<size_t>(s_middle)]);
        wo = Vector(VrHandMath::Get(w, 0, 3), VrHandMath::Get(w, 1, 3), VrHandMath::Get(w, 2, 3));
        const Vector mo(VrHandMath::Get(mid, 0, 3), VrHandMath::Get(mid, 1, 3), VrHandMath::Get(mid, 2, 3));
        constexpr float kBmWristToMiddle = 5.894f;
        unit = (mo - wo).Length() / kBmWristToMiddle;
        return true;
    }

    void NoteGloveFrame(const VrHandMeshAsset& asset, const VrHandMatrix4& world, const Vector& controller,
        const QAngle& controllerAng, float unitsPerMeter, int slot)
    {
        if (slot < 0)
            return;
        VrHandMatrix4 w;
        Vector wo;
        float unit;
        if (!GloveWrist(asset, world, w, wo, unit))
            return;
        float axes[3][3];
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < 3; ++k)
                axes[c][k] = VrHandMath::Get(w, k, c);
        Vector f, r, u;
        QAngle::AngleVectors(controllerAng, &f, &r, &u);
        const float wo3[3] = { wo.x, wo.y, wo.z }, co[3] = { controller.x, controller.y, controller.z };
        const float f3[3] = { f.x, f.y, f.z }, r3[3] = { r.x, r.y, r.z }, u3[3] = { u.x, u.y, u.z };
        PoseEdit::NoteHandFrame(slot, false, axes, wo3, unit, co, f3, r3, u3, unitsPerMeter);
    }

    // The glove's Black Mesa wrist in the controller frame (3x4 rows, unit
    // axes) and game units per model unit at the glove's size.
    bool LeftClipWristRel(const VrHandMeshAsset& asset, const VrHandMatrix4& world, const Vector& controller,
        const QAngle& controllerAng, float out[12], float& unitOut)
    {
        VrHandMatrix4 w;
        Vector wo;
        float unit;
        if (!GloveWrist(asset, world, w, wo, unit))
            return false;
        if (!(unit > 1e-4f))
            return false;
        Vector f, r, u;
        QAngle::AngleVectors(controllerAng, &f, &r, &u);
        const Vector d = wo - controller;
        for (int col = 0; col < 3; ++col)
        {
            Vector a(VrHandMath::Get(w, 0, col), VrHandMath::Get(w, 1, col), VrHandMath::Get(w, 2, col));
            const float len = a.Length();
            if (len < 1e-6f)
                return false;
            a = a * (1.f / len);
            out[0 * 4 + col] = a.Dot(f);
            out[1 * 4 + col] = a.Dot(r);
            out[2 * 4 + col] = a.Dot(u);
        }
        out[3] = d.Dot(f);
        out[7] = d.Dot(r);
        out[11] = d.Dot(u);
        unitOut = unit;
        return true;
    }

    // The glove moved so that its wrist is at K in the controller's frame (3x4 rows as LeftClipWristRel gives them).
    bool PutGloveWrist(const VrHandMeshAsset& asset, VrHandMatrix4& world, const Vector& controller,
        const QAngle& controllerAng, const MagPalm::Xf& K)
    {
        VrHandMatrix4 w;
        Vector wo;
        float unit;
        MagPalm::Xf was, to;
        float rows[12];
        if (!GloveWrist(asset, world, w, wo, unit))
            return false;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                rows[r * 4 + c] = VrHandMath::Get(w, r, c);
        if (!MagPalm::FromRows(rows, was))
            return false;
        Vector f, r, u;
        QAngle::AngleVectors(controllerAng, &f, &r, &u);
        for (int c = 0; c < 4; ++c)
        {
            const float k[3] = { c < 3 ? K.r[0][c] : K.t[0], c < 3 ? K.r[1][c] : K.t[1], c < 3 ? K.r[2][c] : K.t[2] };
            const Vector v = f * k[0] + r * k[1] + u * k[2] + (c == 3 ? controller : Vector(0.f, 0.f, 0.f));
            (c < 3 ? to.r[0][c] : to.t[0]) = v.x;
            (c < 3 ? to.r[1][c] : to.t[1]) = v.y;
            (c < 3 ? to.r[2][c] : to.t[2]) = v.z;
        }
        const MagPalm::Xf move = MagPalm::Mul(to, MagPalm::Inverse(was));
        VrHandMatrix4 m = VrHandMath::Identity();
        for (int row = 0; row < 3; ++row)
        {
            for (int c = 0; c < 3; ++c)
                VrHandMath::Set(m, row, c, move.r[row][c]);
            VrHandMath::Set(m, row, 3, move.t[row]);
        }
        world = VrHandMath::Multiply(m, world);
        return true;
    }

    void StoreLeftClipWrist(const VrHandMeshAsset& asset, const VrHandMatrix4& world, const Vector& controller,
        const QAngle& controllerAng, int clip)
    {
        if (clip < 0)
            return;
        float out[12], unit = 0.f;
        if (!LeftClipWristRel(asset, world, controller, controllerAng, out, unit))
            return;
        for (int k = 0; k < 12; ++k)
            MagReload::g_LeftClipWrist[k].store(out[k], std::memory_order_relaxed);
        MagReload::g_LeftClipUnit.store(unit, std::memory_order_relaxed);
        MagReload::g_LeftClipPose.store(clip, std::memory_order_relaxed);
        const DWORD now = GetTickCount();
        MagReload::g_LeftClipMs.store(now ? now : 1, std::memory_order_relaxed);
        static DWORD s_logMs = 0;
        if (now - s_logMs > 5000)
        {
            s_logMs = now;
            Game::logMsg("Clip hand pose: %s wrist %.1f fwd %.1f right %.1f up of the controller, %.3f units per model unit",
                ClipHandPose::Get(clip).name, out[3], out[7], out[11], unit);
        }
    }

    // A glove joint's world position from the skinning palette and the glove's world matrix.
    bool GloveJointWorld(const VrHandMeshAsset& asset, const std::vector<VrHandMatrixRows3x4>& palette,
        const VrHandMatrix4& world, int j, Vector& out)
    {
        if (j < 0 || static_cast<size_t>(j) >= palette.size() || static_cast<size_t>(j) >= asset.bindMatrices.size())
            return false;
        const VrHandMatrix4& bind = asset.bindMatrices[static_cast<size_t>(j)];
        const float b[3] = { VrHandMath::Get(bind, 0, 3), VrHandMath::Get(bind, 1, 3), VrHandMath::Get(bind, 2, 3) };
        const auto& r = palette[static_cast<size_t>(j)].v;
        float m[3];
        for (int row = 0; row < 3; ++row)
            m[row] = r[row * 4 + 0] * b[0] + r[row * 4 + 1] * b[1] + r[row * 4 + 2] * b[2] + r[row * 4 + 3];
        float w[3];
        for (int row = 0; row < 3; ++row)
            w[row] = VrHandMath::Get(world, row, 0) * m[0] + VrHandMath::Get(world, row, 1) * m[1]
                + VrHandMath::Get(world, row, 2) * m[2] + VrHandMath::Get(world, row, 3);
        out = Vector(w[0], w[1], w[2]);
        return true;
    }

    // A glove turn held relative to the gun: rel = G^T W when the hold
    // starts (G = gun axes, W = the glove's unit rotation), N = G rel each
    // frame after. Shared by the fist-on-a-bar lock and the Blue Shift bolt
    // rail.
    // The gun's axes (columns: forward, right, up) the draw code published.
    void LoadGunAxes(float G[3][3])
    {
        for (int c = 0; c < 3; ++c)
            for (int r = 0; r < 3; ++r)
                G[r][c] = MagReload::g_GunAxes[c * 3 + r].load(std::memory_order_relaxed);
    }

    void GunRelativeTurn(const float G[3][3], const float W[3][3], float rel[3][3])
    {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                rel[r][c] = G[0][r] * W[0][c] + G[1][r] * W[1][c] + G[2][r] * W[2][c];
    }

    void TurnFromGun(const float G[3][3], const float rel[3][3], float N[3][3])
    {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                N[r][c] = G[r][0] * rel[0][c] + G[r][1] * rel[1][c] + G[r][2] * rel[2][c];
    }

    // The glove's world matrix turned from W to N (scale s) about pivot P:
    // t' = P + N W^T (t - P). localOut (optional): W^T (t - P), the glove
    // origin in the old turn's frame about P.
    void TurnGloveAbout(VrHandMatrix4& world, float s, const float N[3][3], const float W[3][3], const Vector& P,
        float* localOut = nullptr)
    {
        const float t[3] = { VrHandMath::Get(world, 0, 3) - P.x, VrHandMath::Get(world, 1, 3) - P.y,
            VrHandMath::Get(world, 2, 3) - P.z };
        float lt[3];
        for (int k = 0; k < 3; ++k)
            lt[k] = W[0][k] * t[0] + W[1][k] * t[1] + W[2][k] * t[2];
        if (localOut)
            std::memcpy(localOut, lt, sizeof(lt));
        const float Pv[3] = { P.x, P.y, P.z };
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 3; ++c)
                VrHandMath::Set(world, r, c, s * N[r][c]);
            VrHandMath::Set(world, r, 3, Pv[r] + N[r][0] * lt[0] + N[r][1] * lt[1] + N[r][2] * lt[2]);
        }
    }

    // LadderHandWrap: turn and move the glove's world matrix so its fist closes
    // round the rung. The knuckle line (pinky -> index knuckle) is the axis of
    // the tunnel through a closed fist: the smallest rotation lays it along
    // the rung (thumb side = axis), which keeps the controller's twist about
    // the rung (the wrist tipping up or down). The centre of the middle
    // finger's curl (circle through its three joints) lands on the rung.
    // eitherWay (valve rims): the axis may be taken either way round; the
    // one nearer the hand's own knuckle line wins (kept until the hand turns
    // well past square to it; on a lever for the whole hold), so the glove keeps the controller's
    // orientation instead of a fixed thumb side (user 2026-12-07: with the
    // thumb toward the body's middle the hand flipped upside down onto the
    // far side of the rim when standing in line with the hub).
    // palmDown (door lever handles): rungAxis is the thumb side of a hand on top of the bar. A controller held level
    // (thumb up) is square to the bar, so the nearest side was a coin toss and the hand took the handle from below
    // (user 2026-12-23); now only a palm clearly turned up does.
    void WrapGloveOnRung(const VrHandMeshAsset& asset, const std::vector<VrHandMatrixRows3x4>& palette,
        VrHandMatrix4& world, bool rightHand, const Vector& rung, const Vector& rungAxis, bool eitherWay,
        float rollDeg, float tiltDeg, VrGloveRungXform& xf, const Vector& wheelAxis = Vector(0.f, 0.f, 0.f),
        float shiftKnuckles = 0.f, float shiftWrist = 0.f, bool palmDown = false, const Vector* leafFace = nullptr)
    {
        const char* suf = rightHand ? "r" : "l";
        auto idx = [&](const char* base) { return FindNameIndex(asset.jointNames, std::string(base) + suf); };
        static const VrHandMeshAsset* s_asset[2] = { nullptr, nullptr };
        static int s_j[2][6];
        const int h = rightHand ? 1 : 0;
        if (s_asset[h] != &asset)
        {
            s_asset[h] = &asset;
            s_j[h][0] = idx("finger_index_0_");
            s_j[h][1] = idx("finger_pinky_0_");
            s_j[h][2] = idx("finger_middle_0_");
            s_j[h][3] = idx("finger_middle_1_");
            s_j[h][4] = idx("finger_middle_2_");
            s_j[h][5] = idx("wrist_");
        }
        Vector p[6];   // 5: the wrist (the glove's own origin is at its fingertips)
        for (int k = 0; k < 6; ++k)
            if (!GloveJointWorld(asset, palette, world, s_j[h][k], p[k]))
                return;
        Vector a = p[0] - p[1];
        if (VectorNormalize(a) < 1e-3f)
            return;
        Vector axis = rungAxis;
        bool freshGrab = true;
        {
            static float s_sign[2] = { 1.f, 1.f };
            static DWORD s_seenMs[2] = { 0, 0 };
            static Vector s_axis[2];   // the bar as held last time (signed)
            const DWORD nowMs = GetTickCount();
            const float d = a.Dot(rungAxis);
            // A lever's bar (no wheel axis) turns in the fist while the wrist may stay: the hand keeps the way round
            // it took hold, following the bar. Picked by the wrist it turned over halfway through a pull (freezer lever).
            const bool lever = wheelAxis.LengthSqr() < 0.25f;
            if (!eitherWay)
                s_seenMs[h] = 0;
            else
            {
                const bool fresh = !s_seenMs[h] || nowMs - s_seenMs[h] > 250;
                freshGrab = fresh;
                if (fresh)
                    s_sign[h] = d >= (palmDown ? -0.7f : 0.f) ? 1.f : -1.f;
                else if (lever || palmDown)
                    s_sign[h] = s_axis[h].Dot(rungAxis) >= 0.f ? 1.f : -1.f;
                else if (s_sign[h] * d < -0.25f)
                    s_sign[h] = -s_sign[h];
                s_seenMs[h] = nowMs ? nowMs : 1;
                axis = rungAxis * s_sign[h];
                s_axis[h] = axis;
            }
        }
        // Curl centre: circumcentre of the middle finger's joints.
        Vector c = (p[2] + p[3] + p[4]) * (1.f / 3.f);
        {
            const Vector u = p[3] - p[2], v = p[4] - p[2];
            const Vector n = CrossProduct(u, v);
            const float n2 = n.Dot(n);
            if (n2 > 1e-4f)
                c = p[2] + (CrossProduct(n, u) * v.Dot(v) + CrossProduct(v, n) * u.Dot(u)) * (0.5f / n2);
            if ((c - p[3]).LengthSqr() > 6.f * 6.f)
                c = (p[2] + p[3] + p[4]) * (1.f / 3.f);   // nearly straight finger: no usable circle
        }
        // Rotation taking a onto axis (Rodrigues); opposite: half turn about
        // the palm normal-ish (a x (c - p[2])).
        float R[3][3];
        const Vector v = CrossProduct(a, axis);
        const float cs = a.Dot(axis);
        if (cs > -0.999f)
        {
            const float k = 1.f / (1.f + cs);
            const float r[3][3] = {
                { 1.f - (v.y * v.y + v.z * v.z) * k, -v.z + v.x * v.y * k, v.y + v.x * v.z * k },
                { v.z + v.x * v.y * k, 1.f - (v.x * v.x + v.z * v.z) * k, -v.x + v.y * v.z * k },
                { -v.y + v.x * v.z * k, v.x + v.y * v.z * k, 1.f - (v.x * v.x + v.y * v.y) * k } };
            std::memcpy(R, r, sizeof(R));
        }
        else
        {
            Vector q = CrossProduct(a, p[3] - p[2]);
            if (VectorNormalize(q) < 1e-3f)
                return;
            const float qq[3] = { q.x, q.y, q.z };
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    R[i][j] = 2.f * qq[i] * qq[j] - (i == j ? 1.f : 0.f);
        }
        // Lever grip tuning (lever_tune): the fist turned about the rung
        // axis by rollDeg, then its knuckle line tilted off the axis by
        // tiltDeg (about the curl centre -> knuckles direction).
        auto turnR = [&R](const Vector& k, float deg) {
            const float th = deg * 0.0174533f, sn = sinf(th), cn = cosf(th), ic = 1.f - cn;
            const float x = k.x, y = k.y, z = k.z;
            const float Q[3][3] = {
                { cn + x * x * ic, x * y * ic - z * sn, x * z * ic + y * sn },
                { y * x * ic + z * sn, cn + y * y * ic, y * z * ic - x * sn },
                { z * x * ic - y * sn, z * y * ic + x * sn, cn + z * z * ic } };
            float QR[3][3];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    QR[i][j] = Q[i][0] * R[0][j] + Q[i][1] * R[1][j] + Q[i][2] * R[2][j];
            std::memcpy(R, QR, sizeof(QR));
        };
        // Mirrored for the left glove (user 2026-12-08: a tilt tuned on the
        // right hand turned the left one the same way in the world): the
        // axes (knuckle line toward the index, curl centre -> knuckles) are
        // mirror images on the two hands, so the mirror turn is the opposite angle.
        if (!rightHand)
        {
            rollDeg = -rollDeg;
            tiltDeg = -tiltDeg;
        }
        if (rollDeg != 0.f)
            turnR(axis, rollDeg);
        if (tiltDeg != 0.f)
        {
            const Vector k = (p[0] + p[1]) * 0.5f - c;
            Vector hk(R[0][0] * k.x + R[0][1] * k.y + R[0][2] * k.z,
                R[1][0] * k.x + R[1][1] * k.y + R[1][2] * k.z,
                R[2][0] * k.x + R[2][1] * k.y + R[2][2] * k.z);
            hk -= axis * hk.Dot(axis);
            if (VectorNormalize(hk) > 1e-3f)
                turnR(hk, tiltDeg);
        }
        // A fist on a leaf's handle that turns with the controller (VR::HeldLeafFace): the arm stays on this side of the leaf.
        if (leafFace)
        {
            // From the wrist joint: by the glove's origin (its fingertips) the arm was read backwards, and turned to the
            // far side of the leaf (fence gate, user 2026-12-28).
            const Vector q = p[5] - c;
            Vector arm(R[0][0] * q.x + R[0][1] * q.y + R[0][2] * q.z, R[1][0] * q.x + R[1][1] * q.y + R[1][2] * q.z,
                R[2][0] * q.x + R[2][1] * q.y + R[2][2] * q.z);
            arm -= axis * arm.Dot(axis);
            auto round = [&](const Vector& v) { return atan2f(axis.Dot(CrossProduct(*leafFace, v)), leafFace->Dot(v)) * 57.29578f; };
            const float at = round(arm);
            // Counted toward the leaf's free edge: past it there is no leaf, so the arm of a player standing at the
            // edge may come from a little behind. Followed past half a turn: near straight behind, the clamp jumped
            // from one side to the other (fence gate, user 2026-12-24).
            constexpr float kArmHinge = -80.f, kArmEdge = 120.f;
            const float side = round(leafFace[1]) < 0.f ? -1.f : 1.f;
            static float s_armAt[2] = {};
            const float around = freshGrab ? 0.5f * (kArmHinge + kArmEdge) : s_armAt[h];
            s_armAt[h] = around + std::remainder(at * side - around, 360.f);
            turnR(axis, std::clamp(s_armAt[h], kArmHinge, kArmEdge) * side - at);
        }
        float M[3][4];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j)
                M[i][j] = VrHandMath::Get(world, i, j);
        // Wheel (user 2026-12-07, tester video: the hand still snapped upside
        // down turning with both hands): a hand on a wheel is clamped to the
        // rim and turns with it. The glove's pose found at the grab is kept
        // in the rim's frame (along the rim, wheel axis) for the whole hold,
        // so twisting the controller during a turn cannot flip it; a new
        // grab (hand over hand) takes the controller's pose again. Door
        // handles the same way: LadderRungGrip gives the door's face normal as
        // the axis (roll / tilt grip tuning shows at the next grab). Levers:
        // no axis, the glove follows the controller as before.
        {
            static float s_rel[2][3][3];
            static bool s_relOk[2] = { false, false };
            Vector e3 = wheelAxis;
            Vector e1 = rungAxis - e3 * rungAxis.Dot(e3);
            const bool wheel = VectorNormalize(e3) > 0.5f && VectorNormalize(e1) > 0.5f;
            float s = std::sqrt(M[0][0] * M[0][0] + M[1][0] * M[1][0] + M[2][0] * M[2][0]);
            if (!wheel || s < 1e-6f)
                s_relOk[h] = false;
            else
            {
                const Vector e2 = CrossProduct(e3, e1);
                const float F[3][3] = { { e1.x, e2.x, e3.x }, { e1.y, e2.y, e3.y }, { e1.z, e2.z, e3.z } };
                float Mr[3][3];
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                        Mr[i][j] = M[i][j] / s;
                if (freshGrab || !s_relOk[h])
                {
                    // rel = F^T (R Mr)
                    float G[3][3];
                    for (int i = 0; i < 3; ++i)
                        for (int j = 0; j < 3; ++j)
                            G[i][j] = R[i][0] * Mr[0][j] + R[i][1] * Mr[1][j] + R[i][2] * Mr[2][j];
                    for (int i = 0; i < 3; ++i)
                        for (int j = 0; j < 3; ++j)
                            s_rel[h][i][j] = F[0][i] * G[0][j] + F[1][i] * G[1][j] + F[2][i] * G[2][j];
                    s_relOk[h] = true;
                }
                else
                {
                    // R = (F rel) Mr^T
                    float G[3][3];
                    for (int i = 0; i < 3; ++i)
                        for (int j = 0; j < 3; ++j)
                            G[i][j] = F[i][0] * s_rel[h][0][j] + F[i][1] * s_rel[h][1][j] + F[i][2] * s_rel[h][2][j];
                    for (int i = 0; i < 3; ++i)
                        for (int j = 0; j < 3; ++j)
                            R[i][j] = G[i][0] * Mr[j][0] + G[i][1] * Mr[j][1] + G[i][2] * Mr[j][2];
                }
            }
        }
        // A held glove turning more than 90 deg in one frame = a visible snap.
        {
            static float s_prevG[2][3][3];
            static int s_snapLogs = 0;
            const float s = std::sqrt(M[0][0] * M[0][0] + M[1][0] * M[1][0] + M[2][0] * M[2][0]);
            float G[3][3];
            float tr = 0.f;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                {
                    G[i][j] = (R[i][0] * M[0][j] + R[i][1] * M[1][j] + R[i][2] * M[2][j]) / (s > 1e-6f ? s : 1.f);
                    tr += G[i][j] * s_prevG[h][i][j];
                }
            if (!freshGrab && eitherWay && tr < 1.f && s_snapLogs < 20)   // 1 + 2 cos 90
            {
                ++s_snapLogs;
                Game::logMsg("Ladder hand wrap: %s glove snapped round on the valve/lever (%.0f deg in one frame)",
                    rightHand ? "right" : "left", std::acos(std::clamp((tr - 1.f) * 0.5f, -1.f, 1.f)) * 57.2958f);
            }
            std::memcpy(s_prevG[h], G, sizeof(G));
        }
        const float t[3] = { M[0][3] - c.x, M[1][3] - c.y, M[2][3] - c.z };
        // Lever grip tuning: the fist shifted in its own frame (user
        // 2026-12-08: the hand slides round a lever bar like a rung, so the
        // tuning must go with the hand, not with the turning handle):
        // toward the knuckles (curl centre -> knuckle middle, square to the
        // bar) and toward the wrist (square to both).
        Vector target = rung;
        if (shiftKnuckles != 0.f || shiftWrist != 0.f)
        {
            auto rot = [&R](const Vector& v) {
                return Vector(R[0][0] * v.x + R[0][1] * v.y + R[0][2] * v.z,
                    R[1][0] * v.x + R[1][1] * v.y + R[1][2] * v.z,
                    R[2][0] * v.x + R[2][1] * v.y + R[2][2] * v.z);
            };
            Vector ek = rot((p[0] + p[1]) * 0.5f - c);
            ek -= axis * ek.Dot(axis);
            Vector ew = rot(Vector(t[0], t[1], t[2]));   // curl centre -> glove origin (at the fingertips; the tuned shifts go by it)
            ew -= axis * ew.Dot(axis);
            if (VectorNormalize(ek) > 1e-3f)
            {
                ew -= ek * ew.Dot(ek);
                if (VectorNormalize(ew) < 1e-3f)
                    ew = CrossProduct(axis, ek);
                target += ek * shiftKnuckles + ew * shiftWrist;
            }
        }
        const float dst[3] = { target.x, target.y, target.z };
        std::memcpy(xf.R, R, sizeof(R));
        xf.from = c;
        xf.to = target;
        xf.valid = true;
        for (int i = 0; i < 3; ++i)
        {
            for (int j = 0; j < 3; ++j)
                VrHandMath::Set(world, i, j, R[i][0] * M[0][j] + R[i][1] * M[1][j] + R[i][2] * M[2][j]);
            VrHandMath::Set(world, i, 3, R[i][0] * t[0] + R[i][1] * t[1] + R[i][2] * t[2] + dst[i]);
        }
        static DWORD s_logMs[2] = { 0, 0 };
        const DWORD now = GetTickCount();
        if (now - s_logMs[h] > 2000)
        {
            s_logMs[h] = now;
            // Wrist -> middle knuckle before and after, for a hand that looks wrong on a bar.
            Vector fw = p[2] - p[5];
            VectorNormalize(fw);
            const Vector fa(R[0][0] * fw.x + R[0][1] * fw.y + R[0][2] * fw.z, R[1][0] * fw.x + R[1][1] * fw.y + R[1][2] * fw.z,
                R[2][0] * fw.x + R[2][1] * fw.y + R[2][2] * fw.z);
            Game::logMsg("Ladder hand wrap: %s glove turned %.0f deg onto the rung, curl centre moved %.1f units; axis (%.2f %.2f %.2f), "
                "knuckle line (%.2f %.2f %.2f), wrist to knuckles (%.2f %.2f %.2f) -> (%.2f %.2f %.2f)",
                rightHand ? "right" : "left", std::acos(std::clamp(cs, -1.f, 1.f)) * 57.2958f, (rung - c).Length(), axis.x, axis.y, axis.z,
                a.x, a.y, a.z, fw.x, fw.y, fw.z, fa.x, fa.y, fa.z);
        }
    }

    // The glove closed round a held lever / wheel / knob (vr_finger_fit.h):
    // replaces the fixed curls. WrapGloveOnRung has turned the glove along the
    // handle (its own turn kept, or the grab's on a wheel); here the palm goes
    // onto the surface and the fingers bend until they touch it. A change
    // while held takes them a moment (OverlaySeconds: the same in both eyes).
    struct GloveFit
    {
        const VrHandMeshAsset* asset = nullptr;
        FingerFit::Hand hand;
        // The last answer, for the same glove against the same handle.
        FingerFit::Handle handle;
        FingerFit::M34 in, out;      // glove -> handle's axes
        FingerFit::Joints want, now;
        float seconds = 0.f;
        bool held = false;
        float dialSign = 1.f;
        float wrist = 0.f, wristAt = 0.f;   // a handle the hand turns about (Turned): where the wrist is, and in the last answer
        float age = 0.f;                    // seconds since the grab
        std::vector<VrHandMatrixRows3x4> from;   // the glove's fingers at the grab (kEaseIn)
    };
    GloveFit g_GloveFit[2];

    FingerFit::M34 ToFit(const VrHandMatrix4& m)
    {
        FingerFit::M34 o;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                o.m[r][c] = VrHandMath::Get(m, r, c);
        return o;
    }

    void FitGloveToHandle(const VrHandMeshAsset& asset, const HandRig& rig, const FingerFit::Handle& hd, bool wheel, const VrHandMatrix4& free,
        VrHandMatrix4& world, std::vector<VrHandMatrixRows3x4>& palette, VrGloveRungXform& xf)
    {
        BMVR_PROF("gloves: fit");
        using namespace FingerFit;
        GloveFit& g = g_GloveFit[rig.rightHand ? 1 : 0];
        if (!rig.valid || !rig.valveBiped)
            return;
        if (g.asset != &asset)
        {
            g = GloveFit{};
            g.asset = &asset;
            std::vector<M34> bind;
            for (const VrHandMatrix4& m : asset.bindMatrices)
                bind.push_back(ToFit(m));
            g.hand.Build(rig.rightHand, rig.fingerJoint, asset.jointParents, bind, static_cast<int>(asset.vertices.size()), [&](int i, V3& p, int& j) {
                const VrHandVertex& v = asset.vertices[static_cast<size_t>(i)];
                int b = 0;
                for (int k = 1; k < 4; ++k)
                    if (v.weights[k] > v.weights[b])
                        b = k;
                p = { v.position[0], v.position[1], v.position[2] };
                j = v.joints[b];
            });
            Game::logMsg("Glove fit: %s glove %s", rig.rightHand ? "right" : "left", g.hand.ok ? "ready" : "NOT usable, fixed grips stay");
        }
        if (!g.hand.ok)
            return;
        const bool dial = Pinched(hd.section);
        const TurnGrips turning = TurnGripsOf(hd.section);
        const M34 start = ToFit(world);
        // Both in the handle's axes: a glove that turns with its handle keeps its answer.
        auto local = [&hd](const M34& w) {
            M34 o;
            const V3 ax[3] = { hd.ex, hd.ey, hd.ez };
            for (int r = 0; r < 3; ++r)
            {
                for (int c = 0; c < 3; ++c)
                    o.m[r][c] = ax[r].x * w.m[0][c] + ax[r].y * w.m[1][c] + ax[r].z * w.m[2][c];
                o.m[r][3] = Dot(ax[r], w.Origin() - hd.o);
            }
            return o;
        };
        const float seconds = g_Game->m_VR->OverlaySeconds();
        const float dt = seconds - g.seconds;
        const bool fresh = !g.held || dt > 0.25f || dt < 0.f || g.handle.section != hd.section;
        const M34 in = local(start);
        float moved = fresh ? 1.f : 0.f;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)   // where the glove is along its palm does not matter, only its turn
                moved = std::max(moved, std::fabs(in.m[r][c] - g.in.m[r][c]) / Len(start.Dir({ 1.f, 0.f, 0.f })));
        if (fresh && dial)
        {
            // The fingers lie across the ridge, either way: the way the arm can come from. The controller's
            // own finger direction counts, then up, and toward the other hand's side (seen facing the knob).
            const V3 up{ 0.f, 0.f, 1.f };
            const V3 inward = Cross(hd.ex * -1.f, up) * (rig.rightHand ? -1.f : 1.f);
            const V3 want = Unit(ToFit(free).Dir(g.hand.fingers)) * 2.f + up + inward * 0.6f;
            M34 w = start;
            Dial(g.hand, hd, 1.f, w);
            g.dialSign = Dot(w.Dir(g.hand.fingers), want) >= 0.f ? 1.f : -1.f;
        }
        // Slid along its bar (the other hand joined or let go): another thickness, or a post beside the fingers now.
        const bool slid = std::fabs(hd.along - g.handle.along) > 0.05f || hd.post != g.handle.post;
        if (turning.n)
        {
            // Followed past half a turn, so a hand behind the door stays at the end it went out at.
            const float at = WristRound(g.hand, hd, start);
            const float around = fresh ? 0.5f * (turning.row[0].wrist + turning.row[turning.n - 1].wrist) : g.wrist;
            g.wrist = around + std::remainder(at - around, 360.f);
        }
        if (turning.n ? fresh || std::fabs(g.wrist - g.wristAt) > 0.05f : (dial || wheel) ? fresh : moved > 0.002f || slid)
        {
            Handle h = hd;   // the same handle at the axes themselves
            h.o = {};
            h.ex = { 1.f, 0.f, 0.f };
            h.ey = { 0.f, 1.f, 0.f };
            h.ez = { 0.f, 0.f, 1.f };
            M34 w = in;
            if (turning.n)
            {
                g.want = Turned(g.hand, h, g.wrist, w);
                g.wristAt = g.wrist;
            }
            else if (dial)
                g.want = Dial(g.hand, h, g.dialSign, w);
            else
            {
                Place(g.hand, h, w);
                g.want = Close(g.hand, h, w, fresh ? nullptr : &g.want);
            }
            g.in = in;
            g.out = w;
            g.handle = hd;
        }
        // Closed from the first frame on: the hand is on the handle at once, and opened there it showed a wide open hand
        // for a frame or two on every grab (twist lock, user 2026-12-24).
        if (fresh)
        {
            g.now = g.want;
            g.from = palette;
        }
        g.age = fresh ? 0.f : g.age + dt;
        // One fixed hold (lockers, a flat knob, a door's edge): the glove goes over to its hold instead of jumping there (user 2026-12-25), from where the hand
        // is now and from its fingers at the grab.
        constexpr float kEaseIn = 0.18f;
        const float share = turning.n == 1 ? std::clamp(g.age / kEaseIn, 0.f, 1.f) : 1.f;
        const float ease = share * share * (3.f - 2.f * share);
        // Closed on such a handle, the fingers go with the turn at once: late, they would lift off it.
        const float k = fresh ? 0.f : turning.n && g.age > 0.25f ? 1.f : 1.f - std::exp(-dt / 0.045f);
        for (int f = 0; f < 5; ++f)
            for (int s = 0; s < 3; ++s)
                g.now.curl[f][s] += (g.want.curl[f][s] - g.now.curl[f][s]) * k;
        g.now.swing += (g.want.swing - g.now.swing) * k;
        g.seconds = seconds;
        g.held = true;

        M34 w;
        const V3 ax[3] = { hd.ex, hd.ey, hd.ez };
        for (int c = 0; c < 4; ++c)
        {
            const V3 v = ax[0] * g.out.m[0][c] + ax[1] * g.out.m[1][c] + ax[2] * g.out.m[2][c] + (c == 3 ? hd.o : V3{});
            w.m[0][c] = v.x;
            w.m[1][c] = v.y;
            w.m[2][c] = v.z;
        }
        // Share k of the way from a to b (the same scale), the point `pivot` in a straight line.
        auto mix = [](const M34& a, const M34& b, const V3& pivot, float k) {
            const float s = Len(b.Dir({ 1.f, 0.f, 0.f }));
            float ra[3][3], rb[3][3], ro[3][3];
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                {
                    ra[r][c] = a.m[r][c] / s;
                    rb[r][c] = b.m[r][c] / s;
                }
            MagPalm::MixTurn(ra, rb, k, ro);
            M34 o;
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    o.m[r][c] = ro[r][c] * s;
            const V3 pa = a.Point(pivot), pb = b.Point(pivot);
            o.Move(pa + (pb - pa) * k - o.Point(pivot));
            return o;
        };
        // Where the free glove goes (controller model, hand HUD).
        const M34 was = ToFit(free);
        if (ease < 1.f)
            w = mix(was, w, g.hand.mid, ease);
        const M34 turn = Mul(w, [&was] {
            M34 i = Hand::Inverse(was);
            const V3 x = was.Dir({ 1.f, 0.f, 0.f });
            const float s2 = Dot(x, x);
            for (auto& r : i.m)
                for (float& v : r)
                    v /= s2;
            return i;
        }());
        const V3 a = was.Point(g.hand.mid), b = w.Point(g.hand.mid);
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                xf.R[r][c] = turn.m[r][c];
        xf.from = Vector(a.x, a.y, a.z);
        xf.to = Vector(b.x, b.y, b.z);
        xf.valid = true;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                VrHandMath::Set(world, r, c, w.m[r][c]);

        std::vector<M34> model(g.hand.bind);   // wrist and palm stay as they are
        for (int f = 0; f < 5; ++f)
        {
            M34 m[3];
            const M34& root = g.hand.bind[static_cast<size_t>(g.hand.parent0[f])];
            g.hand.Pose(f, root, g.now.curl[f], f ? 0.f : g.now.swing, m);
            if (ease < 1.f && g.from.size() == model.size())
            {
                // Joint by joint, so that the fingers keep their length.
                M34 to = root, from = root, out = root;
                for (int s = 0; s < 3; ++s)
                {
                    const size_t j = static_cast<size_t>(g.hand.joint[f][s]);
                    M34 p;
                    std::memcpy(p.m, g.from[j].v.data(), sizeof(p.m));
                    const M34 at = Mul(p, g.hand.bind[j]);
                    const M34 a = Mul(Hand::Inverse(from), at), b = Mul(Hand::Inverse(to), m[s]);
                    from = at;
                    to = m[s];
                    m[s] = out = Mul(out, mix(a, b, {}, ease));
                }
            }
            for (int s = 0; s < 3; ++s)
                model[static_cast<size_t>(g.hand.joint[f][s])] = m[s];
        }
        palette.resize(model.size());
        for (size_t j = 0; j < model.size(); ++j)
        {
            const M34 m = Mul(model[j], ToFit(asset.inverseBindMatrices[j]));
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    palette[j].v[r * 4 + c] = m.m[r][c];
        }
    }

    // The left fist in the glove's own space (before its world matrix): the
    // grip tunnel's centre (circumcentre of the middle finger's joints), its
    // axis (pinky -> index knuckle) and the wrist.
    // A glove's wrist frame (world x palette x source bind: the L_Wrist /
    // R_Wrist bone's frame), unit axes.
    bool GloveWristFrame(const VrHandMeshAsset& asset, const std::vector<VrHandMatrixRows3x4>& palette,
        const VrHandMatrix4& world, float R[3][3], Vector& t)
    {
        static const VrHandMeshAsset* s_asset[2]{};
        static int s_wrist[2]{ -1, -1 };
        const int k = s_asset[0] == &asset ? 0 : s_asset[1] == &asset ? 1 : s_asset[0] ? 1 : 0;
        if (s_asset[k] != &asset)
        {
            s_asset[k] = &asset;
            s_wrist[k] = FindNameIndex(asset.jointNames, "wrist_l");
            if (s_wrist[k] < 0)
                s_wrist[k] = FindNameIndex(asset.jointNames, "wrist_r");
        }
        const int s_w = s_wrist[k];
        if (s_w < 0 || static_cast<size_t>(s_w) >= palette.size() || static_cast<size_t>(s_w) >= asset.sourceBoneBind.size())
            return false;
        VrHandMatrix4 pal = VrHandMath::Identity();
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                VrHandMath::Set(pal, r, c, palette[static_cast<size_t>(s_w)].v[r * 4 + c]);
        const VrHandMatrix4 M = VrHandMath::Multiply(world, VrHandMath::Multiply(pal, asset.sourceBoneBind[static_cast<size_t>(s_w)]));
        for (int c = 0; c < 3; ++c)
        {
            Vector a(VrHandMath::Get(M, 0, c), VrHandMath::Get(M, 1, c), VrHandMath::Get(M, 2, c));
            if (VectorNormalize(a) < 1e-6f)
                return false;
            R[0][c] = a.x;
            R[1][c] = a.y;
            R[2][c] = a.z;
        }
        t = Vector(VrHandMath::Get(M, 0, 3), VrHandMath::Get(M, 1, 3), VrHandMath::Get(M, 2, 3));
        return true;
    }
    // to = Rt * from^-1 (rotation Rt Rf^T about the from point).
    void SetHandXform(VrGloveRungXform& x, const float Rf[3][3], const Vector& tf, const float Rt[3][3], const Vector& tt)
    {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                x.R[r][c] = Rt[r][0] * Rf[c][0] + Rt[r][1] * Rf[c][1] + Rt[r][2] * Rf[c][2];
        x.from = tf;
        x.to = tt;
        x.valid = true;
    }
    // The off glove's wrist at its controller pose, in the controller's frame
    // (last drawn glove): for the frames the gun's own left hand is drawn.
    bool g_OffWristCtrlOk = false;
    float g_OffWristCtrlR[3][3];
    float g_OffWristCtrlT[3];

    // The crossbow knob frame the off glove was set on this frame (fixed grip).
    bool g_KnobAnchorOn = false;
    // The glove on a magazine (rail / held seated, its turn locked): the
    // game-drawn hand goes with the magazine (EngineOffHand::kGunMag).
    bool g_MagAnchorOn = false;
    Vector g_KnobE[3];
    Vector g_KnobT;
    // The gun's own left wrist the off glove was set on this frame (tau /
    // gluon side handle, fully taken hold).
    bool g_XenAnchorOn = false;
    Vector g_XenE[3];
    Vector g_XenT;

    bool LeftFistFrameLocal(const VrHandMeshAsset& asset, const std::vector<VrHandMatrixRows3x4>& palette,
        Vector& centre, Vector& axis, Vector& wrist)
    {
        static const VrHandMeshAsset* s_asset = nullptr;
        static int s_j[6] = { -1, -1, -1, -1, -1, -1 };
        if (s_asset != &asset)
        {
            s_asset = &asset;
            const char* names[6] = { "wrist_l", "finger_index_0_l", "finger_pinky_0_l", "finger_middle_0_l",
                "finger_middle_1_l", "finger_middle_2_l" };
            for (int k = 0; k < 6; ++k)
                s_j[k] = FindNameIndex(asset.jointNames, names[k]);
        }
        Vector p[6];
        for (int k = 0; k < 6; ++k)
        {
            const int j = s_j[k];
            if (j < 0 || static_cast<size_t>(j) >= palette.size() || static_cast<size_t>(j) >= asset.bindMatrices.size())
                return false;
            const VrHandMatrix4& bind = asset.bindMatrices[static_cast<size_t>(j)];
            const float b[3] = { VrHandMath::Get(bind, 0, 3), VrHandMath::Get(bind, 1, 3), VrHandMath::Get(bind, 2, 3) };
            const auto& r = palette[static_cast<size_t>(j)].v;
            p[k] = Vector(r[0] * b[0] + r[1] * b[1] + r[2] * b[2] + r[3], r[4] * b[0] + r[5] * b[1] + r[6] * b[2] + r[7],
                r[8] * b[0] + r[9] * b[1] + r[10] * b[2] + r[11]);
        }
        wrist = p[0];
        axis = p[1] - p[2];
        if (VectorNormalize(axis) < 1e-3f)
            return false;
        const Vector m0 = p[3], uu = p[4] - p[3], vv = p[5] - p[3];
        const Vector n = CrossProduct(uu, vv);
        const float n2 = n.Dot(n);
        centre = (p[3] + p[4] + p[5]) * (1.f / 3.f);
        if (n2 > 1e-4f)
            centre = m0 + (CrossProduct(n, uu) * vv.Dot(vv) + CrossProduct(vv, n) * uu.Dot(uu)) * (0.5f / n2);
        return true;
    }

    void StoreLeftFistCentre(const VrHandMeshAsset& asset, const std::vector<VrHandMatrixRows3x4>& palette,
        const VrHandMatrix4& world, const Vector& controller, const QAngle& controllerAng)
    {
        BMVR_PROF("gloves: fist centre");
        static const VrHandMeshAsset* s_asset = nullptr;
        static int s_joints[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
        if (s_asset != &asset)
        {
            s_asset = &asset;
            const char* names[8] = { "wrist_l", "finger_middle_0_l", "finger_middle_1_l", "finger_middle_2_l",
                "finger_thumb_2_l", "finger_index_2_l", "finger_index_0_l", "finger_pinky_0_l" };
            for (int k = 0; k < 8; ++k)
                s_joints[k] = FindNameIndex(asset.jointNames, names[k]);
        }
        auto jointWorld = [&](int j, Vector& out) {
            return GloveJointWorld(asset, palette, world, j, out);
        };
        Vector sum(0.f, 0.f, 0.f);
        for (int k = 0; k < 4; ++k)
        {
            Vector p;
            if (!jointWorld(s_joints[k], p))
                return;
            sum = sum + p;
        }
        const Vector centre = sum * 0.25f;
        Vector f, r, u;
        QAngle::AngleVectors(controllerAng, &f, &r, &u);
        Vector thumbP, indexP;
        if (jointWorld(s_joints[4], thumbP) && jointWorld(s_joints[5], indexP))
        {
            const Vector dp = (thumbP + indexP) * 0.5f - controller;
            MagReload::g_LeftPinchLocal[0].store(dp.Dot(f), std::memory_order_relaxed);
            MagReload::g_LeftPinchLocal[1].store(dp.Dot(r), std::memory_order_relaxed);
            MagReload::g_LeftPinchLocal[2].store(dp.Dot(u), std::memory_order_relaxed);
            const DWORD t = GetTickCount();
            MagReload::g_LeftPinchMs.store(t ? t : 1, std::memory_order_relaxed);
        }
        // Fist tunnel (what a closed fist holds a rod through): along the
        // knuckle line pinky -> index, through the circumcentre of the middle
        // finger's joints (as WrapGloveOnRung). Holds the RPG rocket.
        {
            Vector ip, pp, m0, m1, m2;
            if (jointWorld(s_joints[6], ip) && jointWorld(s_joints[7], pp) && jointWorld(s_joints[1], m0)
                && jointWorld(s_joints[2], m1) && jointWorld(s_joints[3], m2))
            {
                Vector a = ip - pp;
                if (VectorNormalize(a) > 1e-3f)
                {
                    Vector c = (m0 + m1 + m2) * (1.f / 3.f);
                    const Vector uu = m1 - m0, vv = m2 - m0;
                    const Vector n = CrossProduct(uu, vv);
                    const float n2 = n.Dot(n);
                    if (n2 > 1e-4f)
                        c = m0 + (CrossProduct(n, uu) * vv.Dot(vv) + CrossProduct(vv, n) * uu.Dot(uu)) * (0.5f / n2);
                    const Vector dc = c - controller;
                    MagReload::g_LeftTunnelLocal[0].store(dc.Dot(f), std::memory_order_relaxed);
                    MagReload::g_LeftTunnelLocal[1].store(dc.Dot(r), std::memory_order_relaxed);
                    MagReload::g_LeftTunnelLocal[2].store(dc.Dot(u), std::memory_order_relaxed);
                    MagReload::g_LeftTunnelLocal[3].store(a.Dot(f), std::memory_order_relaxed);
                    MagReload::g_LeftTunnelLocal[4].store(a.Dot(r), std::memory_order_relaxed);
                    MagReload::g_LeftTunnelLocal[5].store(a.Dot(u), std::memory_order_relaxed);
                    const DWORD t = GetTickCount();
                    MagReload::g_LeftTunnelMs.store(t ? t : 1, std::memory_order_relaxed);
                }
            }
        }
        const Vector d = centre - controller;
        MagReload::g_LeftPalmLocal[0].store(d.Dot(f), std::memory_order_relaxed);
        MagReload::g_LeftPalmLocal[1].store(d.Dot(r), std::memory_order_relaxed);
        MagReload::g_LeftPalmLocal[2].store(d.Dot(u), std::memory_order_relaxed);
        const DWORD now = GetTickCount();
        MagReload::g_LeftPalmMs.store(now ? now : 1, std::memory_order_relaxed);
        static DWORD s_logMs = 0;
        if (now - s_logMs > 5000)
        {
            s_logMs = now;
            Game::logMsg("Mag reload: left fist centre %.1f fwd %.1f right %.1f up of the controller",
                d.Dot(f), d.Dot(r), d.Dot(u));
        }
    }
}

namespace
{
    bool UnitAxes(const float W[12], float R[3][3])
    {
        for (int c = 0; c < 3; ++c)
        {
            Vector a(W[c], W[4 + c], W[8 + c]);
            if (VectorNormalize(a) <= 1e-6f)
                return false;
            R[0][c] = a.x;
            R[1][c] = a.y;
            R[2][c] = a.z;
        }
        return true;
    }

    // Where the player's settings put a glove against its controller.
    void GloveOffsets(bool rightHand, bool gripCurl, Vector& pos, Vector& rot)
    {
        rot = Vector(
            bmvr::g_VrHandsPoseRotX + (rightHand && gripCurl ? bmvr::g_VrHandsRightGripRotX : 0.f),
            bmvr::g_VrHandsPoseRotY + (rightHand && gripCurl ? bmvr::g_VrHandsRightGripRotY : 0.f),
            bmvr::g_VrHandsPoseRotZ + (rightHand && gripCurl ? bmvr::g_VrHandsRightGripRotZ : 0.f));
        pos = Vector(0.f, 0.f, 0.f);
        const uint32_t family = (g_Game && g_Game->m_VR)
            ? g_Game->m_VR->m_ControllerFamily
            : L4D2VR_OPENXR_CONTROLLER_FAMILY_UNKNOWN;
        bmvr::EffectiveVrHandsPoseOffset(family, pos.x, pos.y, pos.z);
        pos.x += rightHand ? bmvr::g_VrHandsRightPoseOffX : bmvr::g_VrHandsLeftPoseOffX;
        pos.y += rightHand ? bmvr::g_VrHandsRightPoseOffY : bmvr::g_VrHandsLeftPoseOffY;
        pos.z += rightHand ? bmvr::g_VrHandsRightPoseOffZ : bmvr::g_VrHandsLeftPoseOffZ;
    }

    // Hands around a grip sit thumb-up, not palm-down: roll the drawn
    // glove (only) around the controller's forward axis, mirrored per
    // hand. One setting for every controller. Also on a hand holding the
    // gun: rolled, it sits under the gun instead of on its side.
    QAngle GloveAngles(bool rightHand, const QAngle& controller)
    {
        QAngle a = controller;
        a.z += rightHand ? bmvr::g_VrHandsRollDeg : -bmvr::g_VrHandsRollDeg;
        return a;
    }

    // Reflection across a controller's own vertical plane (through it, normal = its right axis).
    VrHandMatrix4 ControllerMirror(const Vector& p, const QAngle& ang)
    {
        Vector cf, cr, cu;
        QAngle::AngleVectors(ang, &cf, &cr, &cu);
        const float n[3] = { cr.x, cr.y, cr.z };
        const float pd = p.Dot(cr);
        VrHandMatrix4 mirror;
        for (int c = 0; c < 3; ++c)
            for (int r = 0; r < 3; ++r)
                mirror.m[c * 4 + r] = (r == c ? 1.f : 0.f) - 2.f * n[r] * n[c];
        for (int r = 0; r < 3; ++r)
            mirror.m[12 + r] = 2.f * pd * n[r];
        mirror.m[3] = mirror.m[7] = mirror.m[11] = 0.f;
        mirror.m[15] = 1.f;
        return mirror;
    }

    // The cut-off end of the wrist of an empty glove at `world` in its rest pose.
    bool WristEnd(const VrHandMeshAsset& asset, const std::vector<VrHandMatrixRows3x4>& palette, const VrHandMatrix4& world,
        const Vector& wrist, int role, VrDrawnWrist& out)
    {
        const char* const names[2][3] = { { "finger_index_0_l", "finger_middle_0_l", "finger_pinky_0_l" },
            { "finger_index_0_r", "finger_middle_0_r", "finger_pinky_0_r" } };
        Vector k[3];
        for (int i = 0; i < 3; ++i)
        {
            int j = FindNameIndex(asset.jointNames, names[role][i]);
            if (j < 0)
                j = FindNameIndex(asset.jointNames, names[1 - role][i]);
            if (!GloveJointWorld(asset, palette, world, j, k[i]))
                return false;
        }
        Vector along = k[1] - wrist;
        const float hand = VectorNormalize(along);
        out.thumb = k[0] - k[2];
        out.thumb = out.thumb - along * out.thumb.Dot(along);
        if (hand < 0.5f || VectorNormalize(out.thumb) < 0.1f)
            return false;
        out.palm = CrossProduct(along, out.thumb);
        if ((role == 1) != bmvr::g_LeftHanded)   // a right hand as seen
            out.palm = out.palm * -1.f;
        // Where the arm stops, in hand lengths from the wrist joint (once per glove): how far back it goes, and the middle of
        // its last bit across.
        struct End { const VrHandMeshAsset* asset = nullptr; size_t verts = 0; float back = 0.f, thumb = 0.f, palm = 0.f, halfThumb = 0.f, halfPalm = 0.f; };
        static End s_end[2];
        End& e = s_end[role];
        if (e.asset != &asset || e.verts != asset.vertices.size())   // rebuilt in place
        {
            std::vector<Vector> at;   // along the arm, to the thumb's side, out of the palm
            float back = 1e9f;
            for (const auto index : asset.indices)   // what is drawn: the list has unused ones too
            {
                const VrHandVertex& v = asset.vertices[index];
                Vector p;
                for (int r = 0; r < 3; ++r)
                    (&p.x)[r] = VrHandMath::Get(world, r, 0) * v.position[0] + VrHandMath::Get(world, r, 1) * v.position[1]
                        + VrHandMath::Get(world, r, 2) * v.position[2] + VrHandMath::Get(world, r, 3);
                p = p - wrist;
                at.push_back(Vector(p.Dot(along), p.Dot(out.thumb), p.Dot(out.palm)) * (1.f / hand));
                back = (std::min)(back, at.back().x);
            }
            // The cut is not straight: how far the arm goes on each side of it, and of those the third furthest.
            constexpr int kSides = 8;
            float side[kSides];
            std::fill(side, side + kSides, 1e9f);
            Vector mid(0.f, 0.f, 0.f);
            int n = 0;
            for (const Vector& p : at)
                if (p.x < back + 0.2f)
                {
                    mid += p;
                    ++n;
                }
            mid = mid * (1.f / (std::max)(n, 1));
            for (const Vector& p : at)
            {
                const float y = p.y - mid.y, z = p.z - mid.z;
                if (y * y + z * z < 0.12f * 0.12f)
                    continue;   // the lid over the cut
                float& s = side[static_cast<int>((std::atan2(z, y) / 6.2831853f + 1.f) * kSides) % kSides];
                s = (std::min)(s, p.x);
            }
            std::string sides;
            for (const float s : side)
                sides += " " + std::to_string(static_cast<int>(std::lround(-100.f * s)));
            Game::logMsg("Wrist HUD: %s arm's end, 1/100 hand lengths behind the wrist: furthest %d, round it%s", role ? "right" : "left",
                static_cast<int>(std::lround(-100.f * back)), sides.c_str());
            std::sort(side, side + kSides);
            if (side[2] < 1e8f)
                back = side[2];
            Vector lo(1e9f, 1e9f, 1e9f), hi(-1e9f, -1e9f, -1e9f);
            for (const Vector& p : at)
                if (p.x < back + 0.2f)
                    for (int a = 1; a < 3; ++a)
                    {
                        (&lo.x)[a] = (std::min)((&lo.x)[a], (&p.x)[a]);
                        (&hi.x)[a] = (std::max)((&hi.x)[a], (&p.x)[a]);
                    }
            e = { &asset, asset.vertices.size(), back, 0.5f * (lo.y + hi.y), 0.5f * (lo.z + hi.z), 0.5f * (hi.y - lo.y), 0.5f * (hi.z - lo.z) };
            // A wrist is wider than thick; a slanted cut hides that (the right glove's is nearly round).
            constexpr float kWiderBy = 1.3f;
            if (e.halfThumb < e.halfPalm * kWiderBy)
            {
                const float mean = std::sqrt(e.halfThumb * e.halfPalm), k = std::sqrt(kWiderBy);
                e.halfThumb = mean * k;
                e.halfPalm = mean / k;
            }
            Game::logMsg("Wrist HUD: %s arm stops %.2f hand lengths behind the wrist, %.2f x %.2f across (hand %.2f units)",
                role ? "right" : "left", -back, hi.y - lo.y, hi.z - lo.z, hand);
        }
        out.out = along * -1.f;
        out.hand = hand;
        out.halfThumb = e.halfThumb * hand;
        out.halfPalm = e.halfPalm * hand;
        out.pack = PathContainsI(asset.sourcePath, "glove_pack");
        out.centre = wrist + (along * e.back + out.thumb * e.thumb + out.palm * e.palm) * hand;
        return true;
    }

    // VrEmptyGunHandWrist's, written where the gloves are drawn.
    struct EmptyWrist { std::mutex lock; bool valid = false; float R[3][3]; Vector t; } g_EmptyGunWrist;

    // g_VrHandOnController (and g_VrDrawnWrist) of a glove drawn at `world`, or (null) of the gun model's own wrist as drawn.
    void NoteHandOnController(int role, const VrHandMeshAsset& asset, const std::vector<VrHandMatrixRows3x4>& palette,
        const VrHandMatrix4* world, const Vector& controller, const QAngle& controllerAng, float unitsPerMeter, float scale)
    {
        BMVR_PROF("gloves: on controller");
        float Rt[3][3], Rf[3][3], W[12];
        Vector tt, tf, pos, rot;
        if (world)
        {
            if (!GloveWristFrame(asset, palette, *world, Rt, tt))
                return;
        }
        else
        {
            const VR* vr = g_Game ? g_Game->m_VR : nullptr;
            if (!vr || !(role == 1 ? vr->GunCapWristForDraw(W) : vr->GunLeftWristForDraw(W)) || !UnitAxes(W, Rt))
                return;
            tt = Vector(W[3], W[7], W[11]);
        }
        GloveOffsets(role == 1, false, pos, rot);
        VrHandMatrix4 free = VrHandMath::BuildControllerWorld(controller, GloveAngles(role == 1, controllerAng), unitsPerMeter, scale, pos, rot);
        static std::vector<VrHandMatrixRows3x4> s_bind[2];
        if (s_bind[role].empty())
            BuildBindPosePalette(asset, s_bind[role]);
        if (role == 1 && GloveWristFrame(asset, s_bind[role], free, Rf, tf))
        {
            Vector ax[3];
            QAngle::AngleVectors(controllerAng, &ax[0], &ax[1], &ax[2]);
            std::lock_guard<std::mutex> lock(g_EmptyGunWrist.lock);
            for (int k = 0; k < 3; ++k)
            {
                for (int c = 0; c < 3; ++c)
                    g_EmptyGunWrist.R[k][c] = ax[k].x * Rf[0][c] + ax[k].y * Rf[1][c] + ax[k].z * Rf[2][c];
                (&g_EmptyGunWrist.t.x)[k] = (tf - controller).Dot(ax[k]);
            }
            g_EmptyGunWrist.valid = true;
        }
        if (bmvr::g_LeftHanded)
            free = VrHandMath::Multiply(ControllerMirror(controller, controllerAng), free);
        if (!GloveWristFrame(asset, s_bind[role], free, Rf, tf))
            return;
        VrGloveRungXform& x = g_VrHandOnController[role];
        SetHandXform(x, Rf, tf, Rt, tt);
        // A turn only (one of the two reflected = not the wrist as drawn), and not a wrist from somewhere else.
        const float det = x.Dir(Vector(1.f, 0.f, 0.f)).Dot(CrossProduct(x.Dir(Vector(0.f, 1.f, 0.f)), x.Dir(Vector(0.f, 0.f, 1.f))));
        x.valid = det > 0.9f && (tt - tf).LengthSqr() < 48.f * 48.f;
        VrDrawnWrist end;
        if (bmvr::g_VrWristHud && x.valid && WristEnd(asset, s_bind[role], free, tf, role, end))
        {
            // The game's own drawing of the off hand folds Black Mesa's forearm into the wrist (CollapseViewmodelArmBones), so
            // that arm stops this much sooner than the glove's (seen from the side in the test game, 2026-12-25).
            constexpr float kFoldedShorter = 0.08f;
            // The weapon pack's arms are cut, not folded, like its glove's.
            if (!world && role == 0 && !(bmvr::g_GunHandStump && bmvr::ModArmRig()) && !end.pack)
                end.centre = end.centre - end.out * (kFoldedShorter * end.hand);
            end.centre = x.Point(end.centre);
            for (Vector* v : { &end.out, &end.palm, &end.thumb })
                *v = x.Dir(*v);
            end.valid = true;
            g_VrDrawnWrist[role] = end;
        }
    }

    // The hand HUD onto the left wrist the gun model drew this frame (the
    // gun's own left hand, or the game-drawn off hand), from the glove's
    // wrist at the bare controller pose (g_OffWristCtrl*), so it sits on the
    // hand that is seen, not on the glove's pose a frame apart.
    bool HudOntoDrawnLeftWrist(const Vector& ctrlOrigin, const QAngle& ctrlAng)
    {
        float W[12];
        if (!g_OffWristCtrlOk || !g_Game || !g_Game->m_VR || !g_Game->m_VR->GunLeftWristForDraw(W))
            return false;
        Vector cf, cr, cu;
        QAngle::AngleVectors(ctrlAng, &cf, &cr, &cu);
        const Vector ax[3] = { cf, cr, cu };
        float Rf[3][3], Rt[3][3];
        Vector tf = ctrlOrigin;
        for (int k = 0; k < 3; ++k)
            tf = tf + ax[k] * g_OffWristCtrlT[k];
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                Rf[r][c] = (&ax[0].x)[r] * g_OffWristCtrlR[0][c] + (&ax[1].x)[r] * g_OffWristCtrlR[1][c]
                    + (&ax[2].x)[r] * g_OffWristCtrlR[2][c];
        if (!UnitAxes(W, Rt))
            return false;
        SetHandXform(g_VrOffHandHudXform, Rf, tf, Rt, Vector(W[3], W[7], W[11]));
        return true;
    }
}

// World -> clip of an eye, the same matrix the gloves are drawn with (so it meets the scene's depth).
static VrHandMatrix4 EyeProjectionMatrix(int stereoEye, float horizontalFovDegrees, float aspectRatio, float zNear, float zFar)
{
    const float nearPlane = (zNear > 0.01f) ? zNear : kEyeZNear;
    const float farPlane = (zFar > nearPlane + 1.f) ? zFar : kEyeZFar;
    VrHandMatrix4 projection = VrHandMath::BuildPerspective(
        horizontalFovDegrees, aspectRatio, nearPlane, farPlane);
    // OffCenterEyes: clip' = clip * s + w * o on x/y (union NDC -> eye NDC).
    float ocSx = 1.f, ocOx = 0.f, ocSy = 1.f, ocOy = 0.f;
    if (g_Game && g_Game->m_VR && g_Game->m_VR->OffCenterNdc(stereoEye, ocSx, ocOx, ocSy, ocOy))
    {
        for (int c = 0; c < 4; ++c)
        {
            const float w = VrHandMath::Get(projection, 3, c);
            VrHandMath::Set(projection, 0, c, VrHandMath::Get(projection, 0, c) * ocSx + w * ocOx);
            VrHandMath::Set(projection, 1, c, VrHandMath::Get(projection, 1, c) * ocSy + w * ocOy);
        }
    }
    return projection;
}

bool VrEmptyGunHandWrist(float R[3][3], Vector& t)
{
    std::lock_guard<std::mutex> lock(g_EmptyGunWrist.lock);
    if (!g_EmptyGunWrist.valid)
        return false;
    std::memcpy(R, g_EmptyGunWrist.R, sizeof(g_EmptyGunWrist.R));
    t = g_EmptyGunWrist.t;
    return true;
}

void VrHands_EyeMatrixRows(int stereoEye, const Vector& eyeOrigin, const Vector& viewAngles, float horizontalFovDegrees,
    float aspectRatio, float zNear, float zFar, float rows[16])
{
    const VrHandMatrix4 m = VrHandMath::Multiply(EyeProjectionMatrix(stereoEye, horizontalFovDegrees, aspectRatio, zNear, zFar),
        VrHandMath::BuildSourceView(eyeOrigin, viewAngles));
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            rows[r * 4 + c] = VrHandMath::Get(m, r, c);
}

bool BmVrGloves::DrawForEye(
    IDirect3DDevice9* device,
    int stereoEye,
    const Vector& eyeOrigin,
    const Vector& viewAngles,
    float horizontalFovDegrees,
    float aspectRatio,
    float sourceUnitsPerMeter,
    float modelScale,
    vr::VRActionHandle_t leftSkeleton,
    vr::VRActionHandle_t rightSkeleton,
    bool leftOk,
    const Vector& leftWorld,
    const QAngle& leftAngles,
    bool rightOk,
    const Vector& rightWorld,
    const QAngle& rightAngles,
    float zNear,
    float zFar,
    bool overlayNoDepth, const hevr::Input* nativeBody, bool bodySceneDepth)
{
    g_VrGloveRungXform[0].valid = g_VrGloveRungXform[1].valid = false;
    g_VrOffHandHudXform.valid = false;
    g_VrHandOnController[0].valid = g_VrHandOnController[1].valid = false;
    g_VrDrawnWrist[0].valid = g_VrDrawnWrist[1].valid = false;
    if (!device || !m_Impl || !m_Impl->EnsureAssets())
        return false;

    const float scale = std::clamp(modelScale, 0.2f, 2.0f);
    const VrHandMatrix4 projection = EyeProjectionMatrix(stereoEye, horizontalFovDegrees, aspectRatio, zNear, zFar);
    const VrHandMatrix4 camera = VrHandMath::BuildSourceView(eyeOrigin, viewAngles);
    hevr::Input bodyInput{};
    if (nativeBody) bodyInput = *nativeBody;

    bool drew = false;
    // Index 0 = the off hand's glove (Black Mesa's left glove and its poses:
    // magazine, pinch, pin...), 1 = the gun hand's. Left-handed mode: the
    // off hand is the right controller, so each glove draws at the other
    // controller and is reflected sideways there (the left glove mirrored is
    // a right hand), and all the left-glove data the reload code reads stays
    // as it is (vr_hand ... hooks.cpp GunMirror).
    const bool lefty = bmvr::g_LeftHanded;
    const vr::VRActionHandle_t actions[2] = { lefty ? rightSkeleton : leftSkeleton, lefty ? leftSkeleton : rightSkeleton };
    const bool valid[2] = { lefty ? rightOk : leftOk, lefty ? leftOk : rightOk };
    const Vector* origins[2] = { lefty ? &rightWorld : &leftWorld, lefty ? &leftWorld : &rightWorld };
    const QAngle* angles[2] = { lefty ? &rightAngles : &leftAngles, lefty ? &leftAngles : &rightAngles };

    const bool wearingSuit = g_Game && g_Game->m_VR && g_Game->m_VR->WearingHevSuit();
    Impl::Hand* pair = nullptr;
    int gpuBase = 0;
    const char* source = "hev";
    // Blue Shift / Azure Sheep: security uniform — never HEV gloves.
    const bool forceBare = bmvr::IsBlueShift() || bmvr::IsAzureSheep();
    if (m_Impl->bareLoaded && (forceBare || !wearingSuit))
    {
        pair = m_Impl->bare;
        gpuBase = 2;
        source = "bare";
    }
    else if (m_Impl->hevLoaded)
    {
        pair = m_Impl->hev;
        gpuBase = 0;
        source = "hev";
    }
    else if (m_Impl->bareLoaded)
    {
        pair = m_Impl->bare;
        gpuBase = 2;
        source = "bare";
    }
    else
        return false;

    // Reload guide (vr_reload_ghost.h): the part the next manual-reload step
    // needs, as an orange hologram on the gun, from the bone matrices the
    // viewmodel was drawn with this frame. It shines through the gun, not
    // through the off hand (user 2026-12-30). The game draws that hand with
    // the gun, so depth alone cannot tell them apart: the glove's own mesh
    // at the same pose marks it (offHandMask, filled by the glove loop).
    // The guide switches on like an old bulb (a few flickers, then up to
    // full) and off like an old TV (squashed to a line, then a dot, a flash)
    // (user 2026-12-02).
    struct { const Impl::Hand* hand = nullptr; VrHandMatrix4 world; int slot = 0; } offHandMask;
    auto drawReloadGuide = [&]()
    {
        if (!g_Game || !g_Game->m_VR || !bmvr::g_VrReloadGuides)
            return;
        static int s_lastPart = -1;
        static std::vector<VrHandMatrixRows3x4> s_lastPal;
        static VrGhostParams s_lastGp;
        static DWORD s_onMs = 0, s_offMs = 0;
        static float s_lastC[3]{};
        const DWORD now = GetTickCount();
        ReloadGhost::GhostFrame gs;
        const bool have = g_Game->m_VR->ReloadGhostForDraw(gs) && gs.part >= 0 && gs.part < ReloadGhost::kCount;
        if (have)
            m_Impl->LoadReloadGhosts();
        const bool drawable = have && m_Impl->ghostLoaded[gs.mesh];
        int drawPart = -1;
        VrGhostParams gp;
        if (drawable)
        {
            const VrHandMeshAsset& ga = m_Impl->ghost[gs.mesh];
            const size_t n = (std::min)(ga.jointNames.size(), static_cast<size_t>(ReloadGhost::kMaxBones));
            m_Impl->ghostPalette.resize(n);
            for (size_t j = 0; j < n; ++j)
                std::copy(std::begin(gs.bones[j]), std::end(gs.bones[j]), m_Impl->ghostPalette[j].v.begin());
            // One time per frame, so both eyes animate (and flicker) alike.
            const float s_time = g_Game->m_VR->OverlaySeconds();
            // Fading out (the draw keeps it on the gun): the start backwards.
            const unsigned fadeMs = ReloadGhost::g_FadeOutMs.load(std::memory_order_relaxed);
            static bool s_wasFading = false;
            if (!fadeMs && (s_lastPart != gs.part || s_wasFading))
                s_onMs = now;
            s_wasFading = fadeMs != 0;
            (void)s_offMs;
            gp.time = s_time;
            // Bulb start: on dim, off, on, off, on and up to full by 0.4 s.
            const float t = (now - s_onMs) * 0.001f;
            float bulb = bmvr::holo::BulbStart(t);
            // Fading out: a quick smooth fade (0.2 s), in place.
            if (fadeMs)
            {
                const float k = std::clamp((now - fadeMs) / 300.f, 0.f, 1.f);
                bulb = (1.f - k) * (1.f - k);
            }
            gp.brightness = bulb * std::clamp(bmvr::g_ReloadGuideStrength, 0.2f, 2.f);
            gp.nearness = gs.nearness;
            gp.worldUnitsPerCm = (sourceUnitsPerMeter > 1.f ? sourceUnitsPerMeter : 39.37f) * 0.01f;
            gp.partUnitsPerCm = 39.37f * 0.01f; // model units (inches) before the viewmodel scale
            for (int k = 0; k < 3; ++k)
            {
                gp.axis[k] = m_Impl->ghostAxis[gs.mesh][k];
                gp.axis2[k] = m_Impl->ghostAxis2[gs.mesh][k];
            }
            // Parts that go into the gun: what the gun (or a hand) covers
            // is dimmer (user 2026-11-30: half the crossbow magazine sits
            // inside the gun). Parts drawn over the gun's own (slide,
            // handle, pump, pin) are full everywhere but behind the hand.
            switch (gs.part)
            {
            // Magazines: only what sticks out of the gun lights up (user 2026-12-24), below the edge of the
            // well as measured on the viewmodels' meshes, magazine seated, in its bone's frame.
            case ReloadGhost::kXbowMag:
            {
                static const float kWell[4] = { 0.f, -1.f, 0.f, 2.6f }; // the higher part of the bent stock; the lower part hides it itself
                gp.occludedDim = bmvr::IsBlueShift() ? 0.25f : 0.06f; // Blue Shift: a bolt, no magazine
                if (!bmvr::IsBlueShift())
                    std::copy(std::begin(kWell), std::end(kWell), gp.outside);
                break;
            }
            case ReloadGhost::kGlockMag:
            {
                static const float kWell[4] = { -0.964f, -0.265f, 0.f, 0.13f };
                gp.occludedDim = 0.06f;
                std::copy(std::begin(kWell), std::end(kWell), gp.outside);
                break;
            }
            case ReloadGhost::kMp5Mag:
            {
                static const float kWell[4] = { 0.f, -0.138f, -0.990f, -7.72f };
                static const float kWellBlueShift[4] = { 0.f, 0.113f, -0.994f, 2.51f };
                const float* well = bmvr::IsBlueShift() ? kWellBlueShift : kWell;
                gp.occludedDim = 0.06f;
                std::copy(well, well + 4, gp.outside);
                break;
            }
            case ReloadGhost::kShotgunShell:
            case ReloadGhost::kRevolverLoader: gp.occludedDim = 0.45f; break;
            default:
                gp.occludedDim = 1.f;
                gp.depthNearerCm = 0.5f;
                break;
            }
            // Its middle (world): the mean of its vertices on its first bone.
            double cx = 0.0, cy = 0.0, cz = 0.0;
            const size_t nv = ga.vertices.size();
            const size_t step = nv > 400 ? nv / 400 : 1;
            size_t cnt = 0;
            for (size_t vi = 0; vi < nv && !m_Impl->ghostPalette.empty(); vi += step, ++cnt)
            {
                const float* p = ga.vertices[vi].position;
                const auto& r = m_Impl->ghostPalette[0].v;
                cx += r[0] * p[0] + r[1] * p[1] + r[2] * p[2] + r[3];
                cy += r[4] * p[0] + r[5] * p[1] + r[6] * p[2] + r[7];
                cz += r[8] * p[0] + r[9] * p[1] + r[10] * p[2] + r[11];
            }
            if (cnt)
            {
                s_lastC[0] = static_cast<float>(cx / cnt);
                s_lastC[1] = static_cast<float>(cy / cnt);
                s_lastC[2] = static_cast<float>(cz / cnt);
            }
            s_lastPart = gs.part;
            s_lastPal = m_Impl->ghostPalette;
            s_lastGp = gp;
            drawPart = gs.mesh;
        }
        else
            s_lastPart = -1;
        if (drawPart >= 0)
        {
            const VrHandMatrix4 viewProj = VrHandMath::Multiply(projection, camera);
            std::string error;
            if (offHandMask.hand && m_Impl->renderer.ClearViewmodelOcclusionStencil(device, error))
            {
                // Shrunk towards the eye: the same pixels, ~8 cm nearer at arm's length, so it wins from the hand the
                // game drew (its skin is up to a few cm nearer than the glove's). Generous is fine: where the part itself
                // is in front it is drawn depth-tested, mask or not. Only runs while a guide shows.
                constexpr float kNearer = 0.8f;
                VrHandMatrix4 near_ = VrHandMath::Identity();
                for (int k = 0; k < 3; ++k)
                {
                    VrHandMath::Set(near_, k, k, kNearer);
                    VrHandMath::Set(near_, k, 3, (&eyeOrigin.x)[k] * (1.f - kNearer));
                }
                const VrHandMatrix4 world = VrHandMath::Multiply(near_, offHandMask.world);
                const VrHandMatrix4 wvp = VrHandMath::Multiply(viewProj, world);
                gp.behindHandMask = m_Impl->renderer.Draw(device, offHandMask.slot, offHandMask.hand->asset, offHandMask.hand->palette,
                    world, wvp, VrHandDrawPass::WorldVisibilityMask, Vector(1.f, 1.f, 1.f), eyeOrigin, 1.f, nullptr, error);
            }
            if (!m_Impl->renderer.DrawGhost(device, VrHandRendererD3D9::kGhostMeshBase + drawPart, m_Impl->ghost[drawPart],
                    m_Impl->ghostPalette, viewProj, eyeOrigin, gp, error))
            {
                static int s_ghostFail;
                if (s_ghostFail++ < 4)
                    Game::logMsg("Reload guide %s draw: %s", ReloadGhost::Def(drawPart).name, error.c_str());
            }
        }
    };
    // The desktop overlay has no scene depth: under the gloves there.
    const bool guideUnderGloves = overlayNoDepth || stereoEye == 0;
    if (guideUnderGloves)
        drawReloadGuide();

    // Pickup highlight (vr_pickup.cpp): the item a Use hand points at, as a
    // reload-guide hologram over the item; what covers it shows dimmer. Fades
    // in quickly and out where it was (taken, or the hand moved off).
    static_assert(VrHandRendererD3D9::kGhostMeshBase + ReloadGhost::kMeshCount <= VrHandRendererD3D9::kPickupMeshBase,
        "reload guide mesh slots run into the pickup highlight's");
    if (g_Game && g_Game->m_VR && bmvr::PickupGrabOn())
    {
        VR::PickupGlow glows[2];
        BMVR_PROF("gloves: pickup glow");
        if (g_Game->m_VR->PickupGlowForDraw(glows))
        {
            const DWORD now = GetTickCount();
            const float s_time = g_Game->m_VR->OverlaySeconds();
            const VrHandMatrix4 viewProj = VrHandMath::Multiply(projection, camera);
            for (int s = 0; s < 2; ++s)
            {
                const VR::PickupGlow& g = glows[s];
                if (!g.carry && !(bmvr::g_PickupGlow && bmvr::g_PickupCarryGlow))
                    continue;
                float fade = 0.f;
                // Props: on or off, no fade (user 2026-12-18: a prop taken
                // left its highlight fading where it had been).
                if (g.carry)
                    fade = g.active ? 1.f : 0.f;
                else if (g.active)
                    fade = std::clamp((now - g.sinceMs) / 120.f, 0.f, 1.f);
                else if (g.offMs && now - g.offMs < 180)
                {
                    const float k = (now - g.offMs) / 180.f;
                    fade = (1.f - k) * (1.f - k);
                }
                // An MP5 magazine drawn as the gun's own: that one's shape, where it is drawn (user 2026-12-26: the
                // outline was the ammo item's, much larger). Kept while it fades: the item can be gone by then.
                static struct { int index = 0, shells = 0, part = 0; float bone[12]{}; } s_mag[2];
                int shells = 0, part = 0;
                if (float at[12]; g_Game->m_VR->PulledMagDrawn(g.index, at, shells, nullptr, &part))
                {
                    s_mag[s].shells = shells;
                    s_mag[s].part = part;
                    s_mag[s].index = g.index;
                    std::copy(std::begin(at), std::end(at), s_mag[s].bone);
                }
                else if (g.active)
                    s_mag[s].index = 0;
                const int magPart = s_mag[s].part;
                if (s_mag[s].index)
                    m_Impl->LoadReloadGhosts();
                const bool asMag = g.index > 0 && s_mag[s].index == g.index && m_Impl->ghostLoaded[magPart];
                if (fade <= 0.f || !g.model[0] || (!asMag && !m_Impl->LoadPickup(s, g)))
                    continue;
                // Per bone: bone to world (as the game draws the item) x its
                // poseToBone; without bones (or a one-joint mesh) the entity's
                // model-to-world for every joint.
                static_assert(VR::PickupGlow::kBones == BmHands::kPickupMaxBones, "pickup glow bones");
                const VrHandMeshAsset& mesh = asMag ? m_Impl->ghost[magPart] : m_Impl->pickup[s];
                const size_t joints = mesh.jointNames.size();
                const bool posed = !asMag && g.bones > 0 && joints <= static_cast<size_t>(VR::PickupGlow::kBones)
                    && mesh.inverseBindMatrices.size() == joints
                    && !(joints == 1 && mesh.jointNames[0] == BmHands::kPickupModelJoint);
                std::vector<VrHandMatrixRows3x4> palette(joints);
                for (size_t j = 0; j < joints; ++j)
                {
                    if (!posed)
                    {
                        const float* whole = asMag ? s_mag[s].bone : g.world;   // the magazine's mesh is in its bone's frame
                        std::copy(whole, whole + 12, palette[j].v.begin());
                        continue;
                    }
                    const float* a = g.bone[j];
                    const VrHandMatrix4& b = mesh.inverseBindMatrices[j];
                    for (int r = 0; r < 3; ++r)
                        for (int c = 0; c < 4; ++c)
                        {
                            float v = 0.f;
                            for (int k = 0; k < 4; ++k)
                                v += a[r * 4 + k] * b.m[c * 4 + k];
                            palette[j].v[r * 4 + c] = v;
                        }
                }
                VrGhostParams gp;
                // Items: the breathing pulse only (glitch 0 = no flicker or glitch).
                // Props: still, one fixed time (user 2026-12-13).
                gp.time = g.carry ? 0.f : s_time;
                gp.refused = g.refused;
                gp.bothHands = g.bothHands;
                gp.tooFar = g.tooFar;
                gp.brightness = fade * std::clamp(bmvr::g_ReloadGuideStrength, 0.2f, 2.f);
                gp.nearness = g.nearness;
                gp.worldUnitsPerCm = (sourceUnitsPerMeter > 1.f ? sourceUnitsPerMeter : 39.37f) * 0.01f;
                gp.partUnitsPerCm = 39.37f * 0.01f;
                for (int k = 0; k < 3; ++k)
                {
                    gp.axis[k] = asMag ? m_Impl->ghostAxis[magPart][k] : m_Impl->pickupAxis[s][k];
                    gp.axis2[k] = asMag ? m_Impl->ghostAxis2[magPart][k] : m_Impl->pickupAxis2[s][k];
                }
                gp.occludedDim = 0.35f;
                gp.scanlines = 0.f;   // outline and glow only (user 2026-12-13: lines over the item looked wrong)
                gp.glitch = 0.f;
                gp.fill = false;      // outline and glow only (user 2026-12-13)
                std::string error;
                for (int n = 0; n < (asMag ? std::max(s_mag[s].shells, 1) : 1); ++n)
                {
                    if (asMag && s_mag[s].shells)
                        for (VrHandMatrixRows3x4& row : palette)
                            PulledMag::ShellAt(s_mag[s].bone, n, row.v.data());
                    if (!m_Impl->renderer.DrawGhost(device, asMag ? VrHandRendererD3D9::kGhostMeshBase + magPart : VrHandRendererD3D9::kPickupMeshBase + s, mesh, palette,
                            viewProj, eyeOrigin, gp, error))
                    {
                        static int s_fail;
                        if (s_fail++ < 4)
                            Game::logMsg("Pickup highlight %s draw: %s", g.model, error.c_str());
                    }
                }
            }
        }
    }

    // A round racked out of Black Mesa's glock (no round of its own): the
    // MP5's round mesh, solid, where the viewmodel draw threw it.
    if (g_Game && g_Game->m_VR)
    {
        const unsigned rms = MagReload::g_RoundWorldMs.load(std::memory_order_relaxed);
        if (rms && GetTickCount() - rms < 60)
        {
            m_Impl->LoadReloadGhosts();
            const int rp = ReloadGhost::kGlockRound;
            if (m_Impl->ghostLoaded[rp])
            {
                float W[12];
                for (int k = 0; k < 12; ++k)
                    W[k] = MagReload::g_RoundWorld[k].load(std::memory_order_relaxed);
                VrHandMatrix4 world;
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c)
                        world.m[c * 4 + r] = W[r * 4 + c];
                world.m[3] = world.m[7] = world.m[11] = 0.f;
                world.m[15] = 1.f;
                const VrHandMatrix4 wvp = VrHandMath::Multiply(projection, VrHandMath::Multiply(camera, world));
                std::vector<VrHandMatrixRows3x4> palette(m_Impl->ghost[rp].jointNames.size());
                for (auto& pr : palette)
                    pr.v = { 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f };
                float exposure = 0.45f;
                const Vector rgb = SamplePalmSceneLight(Vector(W[3], W[7], W[11]), exposure);
                std::string error;
                m_Impl->renderer.Draw(device, VrHandRendererD3D9::kGhostMeshBase + rp, m_Impl->ghost[rp], palette,
                    world, wvp, (overlayNoDepth || stereoEye == 0) ? VrHandDrawPass::OverlayNoDepth : VrHandDrawPass::WorldDepth,
                    rgb, eyeOrigin, exposure, g_Game->m_VR->SceneCubemap(), error);
            }
        }
    }

    BMVR_PROF("gloves: both hands");
    bool gloveDrawn[2]{};   // for the trace
    for (int i = 0; i < 2; ++i)
    {
        const bool rightHand = (i == 1);
        const bool showRight = g_Game && g_Game->m_VR
            ? g_Game->m_VR->WantsRightGloveVisible()
            : bmvr::g_VrHandsRightEnabled;
        if (!valid[i])
            continue;
        if (rightHand && !showRight)
        {
            NoteHandOnController(1, pair[1].asset, pair[1].palette, nullptr, *origins[1], *angles[1], sourceUnitsPerMeter, scale);
            continue;
        }
        // The gun's own left hand is the support hand this frame (not with
        // empty hands: the right glove shows then and no gun is drawn).
        if (!rightHand)
        {
            const bool fromGun = g_Game && g_Game->m_VR && g_Game->m_VR->LeftHandFromGun(stereoEye);
            const bool emptyHands = g_Game && g_Game->m_VR && g_Game->m_VR->WantsRightGloveVisible();
            if (fromGun && !emptyHands)
            {
                g_OffGloveHiddenMs = GetTickCount() ? GetTickCount() : 1;
                NoteHandOnController(0, pair[0].asset, pair[0].palette, nullptr, *origins[0], *angles[0], sourceUnitsPerMeter, scale);
                // The hand HUD onto the gun's own left wrist (on a bolt /
                // slide; not the two-hand grip, whose HUD sits at the grip).
                // Tau / gluon side handle: also with two hands (the HUD stays on that hand).
                if (!lefty && valid[0] && g_Game && g_Game->m_VR
                    && (!g_Game->m_VR->WantsOffhandGloveWeaponGripCurl() || g_Game->m_VR->ViewmodelHasSideHandle()))
                    HudOntoDrawnLeftWrist(*origins[0], *angles[0]);
                continue;
            }
        }

        Impl::Hand& hand = pair[i];
        vr::VRSkeletalSummaryData_t summary{};
        int drawnClip = ClipHandPose::kNone; // reload-clip hand pose drawn on this glove
        bool drawnStock = false;             // the gun's own support-hand fingers on this glove
        Vector rungPoint{}, rungAxis{}, rungWheelAxis{};
        float rungShiftK = 0.f, rungShiftW = 0.f;   // lever fist shift, units (hand frame)
        float rungCurl = bmvr::g_LadderGripCurl;
        bool rungEitherWay = false;
        float rungRoll = 0.f, rungTilt = 0.f, rungThumb = -1.f, rungThumbSwing = 0.f;
        float thumbSwing = 0.f;   // thumb in/out for this glove (lever rows)
        // Ladders go by the physical hand.
        const bool physLeft = (!rightHand) != lefty;
        // Only while this pass's hand spot is on the rung too (the frame
        // snapshot, EngineOffHand::t_GlovePin): the live pin can change
        // between the snapshot and this pass. On a release the hand was
        // drawn open at the rung for a frame, published as pinned (a ghost
        // between the two poses, user 2026-12-08).
        EngineOffHand::GlovePin& gpin = EngineOffHand::t_GlovePin[rightHand ? 1 : 0];
        const bool rungGrip = gpin.pinned && g_Game && g_Game->m_VR
            && g_Game->m_VR->LadderRungGrip(physLeft, rungPoint, rungAxis, &rungCurl, &rungEitherWay, &rungRoll, &rungTilt, &rungThumb, &rungThumbSwing, &rungWheelAxis, &rungShiftK, &rungShiftW);
        const bool rungValve = rungGrip && g_Game->m_VR->ValvePinForDraw(physLeft ? 0 : 1).valid;
        // Published with this glove's pose: wrapped or not.
        gpin.pinned = rungGrip;
        const bool gripCurl = !rungGrip && g_Game && g_Game->m_VR && (
            (rightHand && g_Game->m_VR->WantsRightGloveWeaponGripCurl())
            || (!rightHand && g_Game->m_VR->WantsOffhandGloveWeaponGripCurl()));
        if (TryGetSummary(actions[i], summary))
        {
            // G-Man in view: grip folds every finger but the middle one.
            // Grip drives the middle/ring/pinky curls, so their max is the
            // grip pull; the gesture follows it in and out. The fingers fold
            // over the first half of the pull, then the thumb comes over
            // them: moved together, it passes through them on the way.
            float gmanThumb = 0.f;
            float straightMiddle = 0.f;
            if (!gripCurl && g_Game && g_Game->m_VR && (g_Game->m_VR->GmanGestureActive() || bmvr::g_VrGmanGestureForce))
            {
                // Tracked fingers rest round the controller without a squeeze.
                const float grip = g_Game->m_VR->FingersTracked(physLeft ? 0 : 1) ? g_Game->m_VR->PhysicalGripValue(physLeft ? 0 : 1)
                    : std::max({ summary.flFingerCurl[2], summary.flFingerCurl[3], summary.flFingerCurl[4] });
                if (grip > 0.05f)
                {
                    const float fold = std::min(1.f, grip / 0.5f);
                    gmanThumb = std::clamp((grip - 0.5f) / 0.3f, 0.f, 1.f);
                    // Middle finger straightened along the knuckle line, then
                    // turned per joint (VrGmanFinger* rows, as the push-button
                    // finger); the others fold to VrGmanFoldCurl.
                    summary.flFingerCurl[1] = fold * bmvr::g_VrGmanFoldCurl;
                    summary.flFingerCurl[2] = 0.f;
                    straightMiddle = fold;   // blend; the straighten amount is applied in the palette
                    summary.flFingerCurl[3] = fold * bmvr::g_VrGmanFoldCurl;
                    summary.flFingerCurl[4] = fold * bmvr::g_VrGmanFoldCurl;
                }
            }
            // Reload-clip hand pose (VrClipHandPose): Black Mesa's own left
            // fingers around the held magazine / bolt / slide, baked. The
            // palette depends only on the pose and the glove, so it is built
            // once per pose and reused.
            bool clipPose = false;
            // Satchel bag hung from the left glove (SatchelBagToLeftHand):
            // the fist closes round its top. The left grip is Use there, so
            // the glove otherwise stayed open with the bag under the palm
            // (user screenshot 2026-11-19).
            unsigned bagMs = 0;
            // The Black Mesa crossbow's lever: a fist round it, as a crowbar
            // is held (user 2026-12-02; was the pinch).
            const bool xbowLever = !rightHand && !rungGrip && MagReload::g_BoltGrab.load(std::memory_order_relaxed)
                && MagReload::g_Weapon.load(std::memory_order_relaxed) == MagReload::kWeaponCrossbow
                && MagReload::StringDrawn(MagReload::Def(MagReload::kWeaponCrossbow));
            const bool bagGrip = !rightHand && !rungGrip
                && (xbowLever
                    || ((bagMs = MagReload::g_SatchelBagMs.load(std::memory_order_relaxed)) != 0
                        && GetTickCount() - bagMs < 200));
            if (rungGrip || bagGrip)
            {
                // Round the rung / bag top: one fixed curl, thumb over the fingers.
                for (int f = 0; f < 5; ++f)
                    summary.flFingerCurl[f] = rungGrip ? rungCurl
                        : (xbowLever ? 0.85f : bmvr::g_SatchelGripCurl);
                if (rungGrip && rungThumb >= 0.f)
                    summary.flFingerCurl[0] = rungThumb;   // lever grip tuning
                if (rungGrip)
                    thumbSwing = rungThumbSwing;
                // Bag: the thumb's own rows (user 2026-12-14: no pose
                // worked with the thumb tied to the fingers).
                if (!rungGrip && !xbowLever)
                {
                    summary.flFingerCurl[0] = std::clamp(summary.flFingerCurl[0]
                        + bmvr::g_SatchelThumbCurl, 0.f, 1.f);
                    thumbSwing = bmvr::g_SatchelThumbSwing;
                }
                gmanThumb = 0.f;
                straightMiddle = 0.f;
            }
            // Squeezed at a handle: the grab is decided a tick after the squeeze, so the fingers wait for it (else a fist
            // beside the handle for a frame, user 2026-12-24). No grab = they close kGrabWaitMs late.
            {
                constexpr ULONGLONG kGrabWaitMs = 60;
                struct Wait { ULONGLONG since = 0; float open[5]{}; };
                static Wait s_wait[2];
                Wait& w = s_wait[physLeft ? 0 : 1];
                // A lit prop the same: its hold comes a moment later (vr_prop_grip_game.h).
                const bool atHandle = !rungGrip && !bagGrip && g_Game && g_Game->m_VR
                    && (g_Game->m_VR->m_ValveTouch[physLeft ? 0 : 1].load(std::memory_order_acquire)
                        || (bmvr::g_CarryFitHands && g_Game->m_VR->m_PickupTargetCarry[rightHand ? 1 : 0].load(std::memory_order_relaxed)));
                if (!atHandle || summary.flFingerCurl[2] < 0.5f)
                {
                    w.since = 0;
                    for (int f = 0; f < 5; ++f)
                        w.open[f] = summary.flFingerCurl[f];
                }
                else
                {
                    const ULONGLONG now = GetTickCount64();
                    if (!w.since)
                        w.since = now;
                    if (now - w.since < kGrabWaitMs && w.open[2] < 0.5f)
                        for (int f = 0; f < 5; ++f)
                            summary.flFingerCurl[f] = w.open[f];
                }
            }
            // Push button in reach (PhysicalSmallButtons, vr_valves.cpp): the index
            // finger out, the other fingers folded, thumb over them; blended
            // in and out with the reach.
            float straightIndex = 0.f;
            float straightFlat = 0.f;
            bool knock = false;
            if (!rungGrip && !bagGrip && g_Game && g_Game->m_VR)
            {
                const float point = g_Game->m_VR->ButtonPointAmount(physLeft);
                if (point > 0.f && g_Game->m_VR->ButtonFist(physLeft))
                {
                    // Something to knock on: a closed fist, whatever the controller's buttons say.
                    knock = true;
                    for (int f = 0; f < 5; ++f)
                        summary.flFingerCurl[f] += (1.f - summary.flFingerCurl[f]) * point;
                    gmanThumb *= 1.f - point;
                    straightMiddle *= 1.f - point;
                }
                else if (point > 0.f && g_Game->m_VR->ButtonFlatHand(physLeft))
                {
                    // Big push button (bridge_button, plungers, fire boxes): a
                    // flat open hand to slam it, thumb beside the fingers
                    // (ButtonFlat* rows).
                    const float kFlat[5] = { bmvr::g_ButtonFlatThumbCurl, 0.f, 0.f, 0.f, 0.f };
                    straightFlat = point * bmvr::g_ButtonFlatStraight;
                    for (int f = 0; f < 5; ++f)
                        summary.flFingerCurl[f] += (kFlat[f] - summary.flFingerCurl[f]) * point;
                    thumbSwing += (bmvr::g_ButtonFlatThumbSwingDeg - thumbSwing) * point;
                    gmanThumb *= 1.f - point;
                    straightMiddle *= 1.f - point;
                }
                else if (point > 0.f)
                {
                    // Black Mesa gloves: curl 0 is the bind pose, already bent,
                    // so the finger is straightened along the knuckle line
                    // (ButtonFingerStraight), then turned per joint (ButtonFinger* rows).
                    const float kPoint[5] = { bmvr::g_ButtonThumbCurl, 0.f, 1.f, 1.f, 1.f };
                    straightIndex = point * bmvr::g_ButtonFingerStraight;
                    for (int f = 0; f < 5; ++f)
                        summary.flFingerCurl[f] += (kPoint[f] - summary.flFingerCurl[f]) * point;
                    gmanThumb *= 1.f - point;
                    straightMiddle *= 1.f - point;
                }
            }
            const int clipId = (rightHand || rungGrip) ? ClipHandPose::kNone : MagReload::WantedClipHandPose();
            if (clipId >= 0 && clipId < ClipHandPose::kAll)
            {
                static const VrHandMeshAsset* s_clipAsset = nullptr;
                static const ClipHandPose::Pose* s_clipPose = nullptr;
                static int s_clipId = -1;
                static float s_clipOpen = 0.f;
                static PoseEdit::Offsets s_clipEdit;
                static std::vector<VrHandMatrixRows3x4> s_clipPalette;
                // Glock magazine going in: the pinch opens to the flat palm (vr_mag_palm.h).
                const float open = clipId == ClipHandPose::kGlockMag && MagReload::PalmOnMag()
                    ? MagReload::g_PalmOpen.load(std::memory_order_relaxed) : 0.f;
                const ClipHandPose::Pose* pose = &ClipHandPose::Get(clipId);
                float fingers[15][12];
                std::memcpy(fingers, pose->fingers, sizeof(fingers));
                // Desktop editor edits (VR/hand_poses.txt) on top.
                PoseEdit::Offsets edit;
                PoseEdit::Current(PoseEdit::SlotForClipPose(clipId), edit);
                PoseEdit::ApplyRel(edit, fingers);
                MagPalm::OpenFingers(fingers, GlockMagPose::kPush.fingers, MagPalm::FingerShare(open));
                const bool sameEdit = std::memcmp(&edit, &s_clipEdit, sizeof(edit)) == 0;
                if (s_clipAsset == &hand.asset && s_clipPose == pose && s_clipId == clipId && s_clipOpen == open
                    && sameEdit && !s_clipPalette.empty())
                {
                    hand.palette = s_clipPalette;
                    clipPose = true;
                }
                else if (BuildStockPosePalette(hand.asset, hand.rig, fingers, hand.palette))
                {
                    s_clipAsset = &hand.asset;
                    s_clipPose = pose;
                    s_clipId = clipId;
                    s_clipOpen = open;
                    s_clipEdit = edit;
                    s_clipPalette = hand.palette;
                    clipPose = true;
                }
                hand.rig.paletteValid = false;
            }
            drawnClip = clipPose ? clipId : ClipHandPose::kNone;
            const bool pinch = !clipPose && !rightHand && !rungGrip && LeftGlovePinch();
            if (pinch)
            {
                summary.flFingerCurl[0] = bmvr::g_VrPinchThumb;
                summary.flFingerCurl[1] = bmvr::g_VrPinchIndex;
                for (int f = 2; f < 5; ++f)
                    summary.flFingerCurl[f] = kPinchRest[f - 2];
                gmanThumb = 0.f;
            }
            float stockRel[15][12];
            // The support hand's fingers as the gun's own left hand holds it,
            // with the desktop editor's support edits (VR/hand_poses.txt).
            auto stockFingers = [&](float rel[15][12]) {
                if (!g_Game->m_VR->GetStockOffhandFingers(rel))
                    return false;
                PoseEdit::Offsets edit;
                if (PoseEdit::Current(PoseEdit::kSupport, edit))
                    PoseEdit::ApplyRel(edit, rel);
                return true;
            };
            const bool stockPose = !clipPose && !pinch && !xbowLever && !rightHand && gripCurl && bmvr::g_VrStockHandPose
                && stockFingers(stockRel)
                && BuildStockPosePalette(hand.asset, hand.rig, stockRel, hand.palette);
            drawnStock = stockPose;
            {
                static int s_lastMode = -1;
                const int mode = clipPose ? 10 + clipId : pinch ? 2 : xbowLever ? 4 : (stockPose ? 1 : (gripCurl ? 3 : 0));
                if (!rightHand && mode != s_lastMode)
                {
                    s_lastMode = mode;
                    if (clipPose)
                        Game::logMsg("Stock hand pose: left glove clip pose (%s: %s @ %.2f)", ClipHandPose::Get(clipId).name,
                            ClipHandPose::Get(clipId).clip, ClipHandPose::Get(clipId).cycle);
                    else
                        Game::logMsg("Stock hand pose: left glove %s", mode == 2 ? "pinch" : mode == 4 ? "fist on the crossbow lever" : mode == 1 ? "stock fingers"
                            : mode == 3 ? "grip curl (no stock pose)" : "controller curls");
                }
            }
            // The fingers on what the hand touches.
            FingerTouch::Rest rest;
            float restShare = 0.f;
            if (!stockPose && !clipPose && !pinch && !gripCurl && !rungGrip && !bagGrip && g_Game && g_Game->m_VR)
            {
                const bool plain = hand.rig.valveBiped && gmanThumb == 0.f && straightMiddle == 0.f && straightIndex == 0.f
                    && straightFlat == 0.f && !knock && !g_Game->m_VR->CarryPropInHand(physLeft);
                FingerTouch::Show(physLeft, plain, summary.flFingerCurl, g_Game->m_VR->OverlaySeconds());
                restShare = FingerTouch::RestShare(physLeft, plain, g_Game->m_VR->OverlaySeconds(), rest);
            }
            if (!stockPose && !clipPose
                && !BuildSummaryCurlPalette(hand.asset, hand.rig, summary, hand.palette,
                    (gripCurl && !pinch && !xbowLever) ? 0.40f : 0.f, gmanThumb, pinch ? 0.f : straightMiddle, thumbSwing,
                    pinch ? 0.f : straightIndex, pinch ? 0.f : straightFlat, &rest, restShare))
                BuildBindPosePalette(hand.asset, hand.palette);
            // The off hand going into a held pose (clip pose, pinch, fist, the
            // gun's grip) or out of it: blended over 0.12 s, so the fingers
            // are seen closing (user 2026-12-02: they jumped).
            if (!rightHand)
            {
                static int s_prevMode = -100;
                static DWORD s_blendMs = 0;
                static std::vector<VrHandMatrixRows3x4> s_fromPal, s_lastPal;
                const int poseMode = clipPose ? 10 + clipId : pinch ? 2 : stockPose ? 1 : gripCurl ? 3 : (bagGrip ? 4 : 0);
                const DWORD nowP = GetTickCount();
                if (poseMode != s_prevMode && s_prevMode != -100 && s_lastPal.size() == hand.palette.size())
                {
                    s_fromPal = s_lastPal;
                    s_blendMs = nowP ? nowP : 1;
                }
                s_prevMode = poseMode;
                if (s_blendMs && s_fromPal.size() == hand.palette.size())
                {
                    const float k = (nowP - s_blendMs) / 120.f;
                    if (k >= 1.f)
                        s_blendMs = 0;
                    else
                    {
                        const float w = 1.f - (1.f - k) * (1.f - k);
                        for (size_t j = 0; j < hand.palette.size(); ++j)
                            for (int q = 0; q < 12; ++q)
                                hand.palette[j].v[q] = s_fromPal[j].v[q] + (hand.palette[j].v[q] - s_fromPal[j].v[q]) * w;
                        hand.rig.paletteValid = false;
                    }
                }
                s_lastPal = hand.palette;
            }
        }
        else if (hand.palette.empty())
        {
            BuildBindPosePalette(hand.asset, hand.palette);
        }

        Vector posOffset, rotOffset;
        GloveOffsets(rightHand, gripCurl, posOffset, rotOffset);
        const QAngle gloveAngles = GloveAngles(rightHand, *angles[i]);
        // Support hand on the gun: toward the gun, so the gun sits in the palm.
        Vector gloveOrigin = *origins[i];
        if (gripCurl && g_Game && g_Game->m_VR)
            gloveOrigin = gloveOrigin + g_Game->m_VR->GunGripHandOffset(rightHand, *angles[1 - i]);
        VrHandMatrix4 world = VrHandMath::BuildControllerWorld(
            gloveOrigin,
            gloveAngles,
            sourceUnitsPerMeter,
            scale,
            posOffset,
            rotOffset);
        // The off glove's wrist at its controller pose (hand HUD transform).
        float hudR0[3][3];
        Vector hudT0;
        const bool hudWrist0 = i == 0 && !lefty && GloveWristFrame(hand.asset, hand.palette, world, hudR0, hudT0);
        if (hudWrist0)
        {
            Vector cf, cr, cu;
            QAngle::AngleVectors(*angles[0], &cf, &cr, &cu);
            const Vector ax[3] = { cf, cr, cu };
            const Vector d = hudT0 - *origins[0];
            for (int k = 0; k < 3; ++k)
            {
                g_OffWristCtrlT[k] = d.Dot(ax[k]);
                for (int c = 0; c < 3; ++c)
                    g_OffWristCtrlR[k][c] = ax[k].x * hudR0[0][c] + ax[k].y * hudR0[1][c] + ax[k].z * hudR0[2][c];
            }
            g_OffWristCtrlOk = true;
        }
        // Desktop editor (VR/hand_poses.txt "<slot> controller move / turn"):
        // the glove moved against the controller for this interaction. After
        // the HUD's reference wrist above, so the hand HUD goes with the hand
        // (user 2026-12-06: it sat inside the moved hand).
        const int editSlot = drawnClip != ClipHandPose::kNone ? PoseEdit::SlotForClipPose(drawnClip)
            : (drawnStock ? PoseEdit::kSupport : -1);
        if (i == 0 && !lefty && editSlot >= 0)
        {
            Vector cf, cr, cu;
            QAngle::AngleVectors(*angles[0], &cf, &cr, &cu);
            const float o3[3] = { origins[0]->x, origins[0]->y, origins[0]->z };
            const float f3[3] = { cf.x, cf.y, cf.z }, r3[3] = { cr.x, cr.y, cr.z }, u3[3] = { cu.x, cu.y, cu.z };
            float D[12];
            if (PoseEdit::HandDelta(editSlot, o3, f3, r3, u3,
                    (sourceUnitsPerMeter > 1.f ? sourceUnitsPerMeter : 39.37f) * 0.01f, D))
            {
                VrHandMatrix4 Dm = VrHandMath::Identity();
                for (int rr = 0; rr < 3; ++rr)
                    for (int cc = 0; cc < 4; ++cc)
                        VrHandMath::Set(Dm, rr, cc, D[rr * 4 + cc]);
                world = VrHandMath::Multiply(Dm, world);
            }
        }
        FingerFit::Handle handle;
        const bool fitted = rungGrip && g_Game->m_VR->GloveHandle(physLeft, handle);
        const VrHandMatrix4 freeWorld = world;
        if (!fitted)
            g_GloveFit[rightHand ? 1 : 0].held = false;
        Vector leafFace[2];   // out of its face, toward its free edge
        const bool leafFist = rungGrip && rungValve && !fitted && g_Game->m_VR->HeldLeafFace(physLeft, leafFace[0], &leafFace[1]);
        if (rungGrip)
            WrapGloveOnRung(hand.asset, hand.palette, world, rightHand, rungPoint, rungAxis, rungEitherWay, rungRoll, rungTilt, g_VrGloveRungXform[physLeft ? 0 : 1], rungWheelAxis, rungShiftK, rungShiftW, rungValve && g_Game->m_VR->HoldsDoorLever(physLeft),
                leafFist ? leafFace : nullptr);
        if (fitted)
        {
            FitGloveToHandle(hand.asset, hand.rig, handle, rungWheelAxis.LengthSqr() > 0.25f, freeWorld, world, hand.palette, g_VrGloveRungXform[physLeft ? 0 : 1]);
            hand.rig.paletteValid = false;
        }
        // A free hand's fingers round the prop it carries.
        if (!rungGrip && !gripCurl && drawnClip == ClipHandPose::kNone && !drawnStock && hand.rig.valid && hand.rig.valveBiped && g_Game && g_Game->m_VR)
        {
            PropGrip::NoteGlove(physLeft, lefty, rightHand, hand.asset, hand.rig.fingerJoint, GloveInHandFrame(world, *origins[i], *angles[i]),
                [&](PropGrip::MagGrip& mag) { return MagGripOf(hand.asset, hand.rig, world, *origins[i], *angles[i], mag); });
            if (PropGrip::CloseGlove(physLeft, g_Game->m_VR->CarryPropInHand(physLeft), hand.asset, g_Game->m_VR->OverlaySeconds(), hand.palette))
                hand.rig.paletteValid = false;
        }
        // The left-glove data is stored unreflected: it is read in the gun's
        // unreflected frame (hooks.cpp GunMirror) with the same controller.
        if (i == 0 && !gripCurl)
            StoreLeftFistCentre(hand.asset, hand.palette, world, *origins[0], *angles[0]);
        if (i == 0)
            StoreLeftClipWrist(hand.asset, world, *origins[0], *angles[0], drawnClip);
        // The left controller in this glove's wrist frame, for the desktop
        // editor's controller ghost (VR/hand_frames.txt).
        if (i == 0 && !lefty)
            NoteGloveFrame(hand.asset, world, *origins[0], *angles[0], sourceUnitsPerMeter, editSlot);
        // Developer rows on, a prop in the left hand: the glove for the host tests.
        if (i == 0 && !lefty && !rungGrip && bmvr::g_PanelDevRows && g_Game && g_Game->m_VR && g_Game->m_VR->CarryPropInHand(true))
        {
            DumpGlove(hand.asset, hand.rig, world, *origins[0], *angles[0], sourceUnitsPerMeter);
        }
        // Holding the Black Mesa crossbow's handle: the glove keeps the turn it
        // had on the gun when it took hold (turned about the fist, so it stays
        // on the handle).
        if (i == 0)
        {
            static bool s_lockWas = false;
            static float s_rel[3][3];
            static float s_pinch0[3]{};
            static float s_tunAx0[3]{};
            const bool lock = MagReload::g_GloveLockTurn.load(std::memory_order_relaxed);
            float G[3][3];
            LoadGunAxes(G);
            float s = 0.f;
            for (int r = 0; r < 3; ++r)
                s += VrHandMath::Get(world, r, 0) * VrHandMath::Get(world, r, 0);
            s = std::sqrt(s);
            // The fist set on the knob in one fixed way, whatever the hand's
            // turn (user 2026-12-02: it followed the hand's turn and sat
            // skewed): the grip tunnel along the knob, index side up to the
            // arm, the wrist back toward the player (a handshake grip, the
            // fingers round the knob's front), eased in over 0.1 s.
            bool fixedGrip = false;
            g_KnobAnchorOn = false;
            {
                static bool s_fixWas = false;
                static DWORD s_fixMs = 0;
                static float s_fixFrom[16];
                const unsigned hms = MagReload::g_HandleTargetMs.load(std::memory_order_relaxed);
                Vector fc, fa, fw;
                if (lock && s > 1e-6f && hms && GetTickCount() - hms < 100
                    && LeftFistFrameLocal(hand.asset, hand.palette, fc, fa, fw))
                {
                    Vector K(MagReload::g_HandleAxis[0].load(std::memory_order_relaxed),
                        MagReload::g_HandleAxis[1].load(std::memory_order_relaxed),
                        MagReload::g_HandleAxis[2].load(std::memory_order_relaxed));
                    Vector D(-MagReload::g_GunAxes[0].load(std::memory_order_relaxed),
                        -MagReload::g_GunAxes[1].load(std::memory_order_relaxed),
                        -MagReload::g_GunAxes[2].load(std::memory_order_relaxed));
                    Vector e2 = fw - fc;
                    e2 = e2 - fa * e2.Dot(fa);
                    if (VectorNormalize(K) > 0.5f && VectorNormalize(e2) > 1e-3f)
                    {
                        D = D - K * D.Dot(K);
                        if (VectorNormalize(D) > 1e-3f)
                        {
                            const Vector e3 = CrossProduct(fa, e2), E3 = CrossProduct(K, D);
                            const Vector e[3] = { fa, e2, e3 }, E[3] = { K, D, E3 };
                            float R[3][3];
                            for (int r = 0; r < 3; ++r)
                                for (int q = 0; q < 3; ++q)
                                {
                                    R[r][q] = 0.f;
                                    for (int k = 0; k < 3; ++k)
                                    {
                                        const float Er = r == 0 ? E[k].x : r == 1 ? E[k].y : E[k].z;
                                        const float eq = q == 0 ? e[k].x : q == 1 ? e[k].y : e[k].z;
                                        R[r][q] += Er * eq;
                                    }
                                }
                            const float tg[3] = { MagReload::g_HandleTarget[0].load(std::memory_order_relaxed),
                                MagReload::g_HandleTarget[1].load(std::memory_order_relaxed),
                                MagReload::g_HandleTarget[2].load(std::memory_order_relaxed) };
                            const float cv[3] = { fc.x, fc.y, fc.z };
                            if (!s_fixWas)
                            {
                                std::memcpy(s_fixFrom, world.m.data(), sizeof(s_fixFrom));
                                s_fixMs = GetTickCount();
                            }
                            for (int r = 0; r < 3; ++r)
                            {
                                for (int q = 0; q < 3; ++q)
                                    VrHandMath::Set(world, r, q, s * R[r][q]);
                                VrHandMath::Set(world, r, 3, tg[r] - s * (R[r][0] * cv[0] + R[r][1] * cv[1] + R[r][2] * cv[2]));
                            }
                            const float k = (GetTickCount() - s_fixMs) / 100.f;
                            if (k < 1.f)
                            {
                                const float wk = 1.f - (1.f - k) * (1.f - k);
                                for (int q = 0; q < 16; ++q)
                                    world.m[q] = s_fixFrom[q] + (world.m[q] - s_fixFrom[q]) * wk;
                            }
                            fixedGrip = true;
                            g_KnobAnchorOn = true;
                            g_KnobE[0] = K;
                            g_KnobE[1] = D;
                            g_KnobE[2] = E3;
                            g_KnobT = Vector(tg[0], tg[1], tg[2]);
                        }
                    }
                }
                s_fixWas = fixedGrip;
            }
            if (lock && s > 1e-6f && !fixedGrip)
            {
                float W[3][3];
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 3; ++c)
                        W[r][c] = VrHandMath::Get(world, r, c) / s;
                // The fist's grip tunnel (where a bar runs through it,
                // controller frame): followed while the fist closes (0.2 s),
                // then kept while held (curls moving it made the hand wobble).
                static DWORD s_lockMs = 0;
                const DWORD nowL = GetTickCount();
                if (!s_lockWas)
                    s_lockMs = nowL ? nowL : 1;
                if (nowL - s_lockMs < 200)
                {
                    const unsigned tms = MagReload::g_LeftTunnelMs.load(std::memory_order_relaxed);
                    const bool tun = tms && nowL - tms < 500;
                    for (int k = 0; k < 3; ++k)
                    {
                        s_pinch0[k] = tun ? MagReload::g_LeftTunnelLocal[k].load(std::memory_order_relaxed)
                                          : MagReload::g_LeftPalmLocal[k].load(std::memory_order_relaxed);
                        s_tunAx0[k] = tun ? MagReload::g_LeftTunnelLocal[3 + k].load(std::memory_order_relaxed) : 0.f;
                    }
                }
                if (!s_lockWas)
                    GunRelativeTurn(G, W, s_rel);
                float N[3][3];
                TurnFromGun(G, s_rel, N);
                // About the fist: t' = F + N W^T (t - F).
                Vector cf, cr, cu;
                QAngle::AngleVectors(*angles[0], &cf, &cr, &cu);
                const Vector F = *origins[0] + cf * MagReload::g_LeftPalmLocal[0].load(std::memory_order_relaxed)
                    + cr * MagReload::g_LeftPalmLocal[1].load(std::memory_order_relaxed)
                    + cu * MagReload::g_LeftPalmLocal[2].load(std::memory_order_relaxed);
                float lt[3];
                TurnGloveAbout(world, s, N, W, F, lt);
                // The pinch onto the lever: the held pinch point, turned with
                // the glove, moved onto the lever's grip point.
                const unsigned hms = MagReload::g_HandleTargetMs.load(std::memory_order_relaxed);
                if (hms && GetTickCount() - hms < 100)
                {
                    const Vector P0 = *origins[0] + cf * s_pinch0[0] + cr * s_pinch0[1] + cu * s_pinch0[2];
                    const float pd[3] = { P0.x - F.x, P0.y - F.y, P0.z - F.z };
                    float pl[3];
                    for (int k = 0; k < 3; ++k)
                        pl[k] = W[0][k] * pd[0] + W[1][k] * pd[1] + W[2][k] * pd[2];
                    const float tg[3] = { MagReload::g_HandleTarget[0].load(std::memory_order_relaxed),
                        MagReload::g_HandleTarget[1].load(std::memory_order_relaxed),
                        MagReload::g_HandleTarget[2].load(std::memory_order_relaxed) };
                    // The grip tunnel turned onto the knob's axis (user
                    // 2026-12-02: the fist sat a little skewed on it), about
                    // the tunnel point.
                    {
                        const Vector a0 = cf * s_tunAx0[0] + cr * s_tunAx0[1] + cu * s_tunAx0[2];
                        float al[3];
                        for (int k = 0; k < 3; ++k)
                            al[k] = W[0][k] * a0.x + W[1][k] * a0.y + W[2][k] * a0.z;
                        Vector a1(N[0][0] * al[0] + N[0][1] * al[1] + N[0][2] * al[2],
                            N[1][0] * al[0] + N[1][1] * al[1] + N[1][2] * al[2],
                            N[2][0] * al[0] + N[2][1] * al[1] + N[2][2] * al[2]);
                        Vector K(MagReload::g_HandleAxis[0].load(std::memory_order_relaxed),
                            MagReload::g_HandleAxis[1].load(std::memory_order_relaxed),
                            MagReload::g_HandleAxis[2].load(std::memory_order_relaxed));
                        if (VectorNormalize(a1) > 0.5f && VectorNormalize(K) > 0.5f)
                        {
                            if (a1.Dot(K) < 0.f)
                                K = K * -1.f;
                            const Vector v = CrossProduct(a1, K);
                            const float c = a1.Dot(K);
                            const float kk = 1.f / (1.f + c);
                            const float V[3][3] = { { 0.f, -v.z, v.y }, { v.z, 0.f, -v.x }, { -v.y, v.x, 0.f } };
                            float R[3][3];
                            for (int r = 0; r < 3; ++r)
                                for (int q = 0; q < 3; ++q)
                                {
                                    float v2 = 0.f;
                                    for (int k = 0; k < 3; ++k)
                                        v2 += V[r][k] * V[k][q];
                                    R[r][q] = (r == q ? 1.f : 0.f) + V[r][q] + v2 * kk;
                                }
                            float N2[3][3];
                            for (int r = 0; r < 3; ++r)
                                for (int q = 0; q < 3; ++q)
                                    N2[r][q] = R[r][0] * N[0][q] + R[r][1] * N[1][q] + R[r][2] * N[2][q];
                            std::memcpy(N, N2, sizeof(N));
                            for (int r = 0; r < 3; ++r)
                                for (int q = 0; q < 3; ++q)
                                    VrHandMath::Set(world, r, q, s * N[r][q]);
                        }
                    }
                    // Glove origin = target + N (lt - pl): the tunnel point on the target.
                    for (int r = 0; r < 3; ++r)
                        VrHandMath::Set(world, r, 3, tg[r] + N[r][0] * (lt[0] - pl[0]) + N[r][1] * (lt[1] - pl[1])
                            + N[r][2] * (lt[2] - pl[2]));
                }
            }
            s_lockWas = lock;
        }
        // Blue Shift crossbow bolt on its rail: the glove keeps the turn it had
        // on the gun when the bolt locked on, about the bolt's grip point, so
        // the shift below still puts that point on the bolt (user 2026-12-03:
        // the hand could be turned around the bolt going in).
        if (i == 0)
        {
            static bool s_railTurnWas = false;
            static float s_railRel[3][3];
            static float s_railOffT = -1.f;   // OverlaySeconds
            const float frameT = g_Game && g_Game->m_VR ? g_Game->m_VR->OverlaySeconds() : 0.f;
            const unsigned rms = MagReload::g_GloveRailTurnMs.load(std::memory_order_relaxed);
            const DWORD nowT = GetTickCount();
            const bool on = rms && nowT - rms < 100;
            g_MagAnchorOn = false;
            float s = 0.f;
            for (int r = 0; r < 3; ++r)
                s += VrHandMath::Get(world, r, 0) * VrHandMath::Get(world, r, 0);
            s = std::sqrt(s);
            if (!on && s_railTurnWas)
                s_railOffT = frameT;
            // Let go: back to the controller's turn over 0.15 s (it snapped).
            const float offW = (!on && s_railOffT >= 0.f && frameT >= s_railOffT && frameT - s_railOffT < 0.15f)
                ? 1.f - (frameT - s_railOffT) / 0.15f : 0.f;
            float ctrl[16];
            if (offW > 0.f)
                std::memcpy(ctrl, world.m.data(), sizeof(ctrl));
            if ((on || offW > 0.f) && s > 1e-6f)
            {
                float G[3][3], W[3][3];
                LoadGunAxes(G);
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 3; ++c)
                        W[r][c] = VrHandMath::Get(world, r, c) / s;
                if (on && !s_railTurnWas)
                    GunRelativeTurn(G, W, s_railRel);
                float N[3][3];
                TurnFromGun(G, s_railRel, N);
                Vector cf, cr, cu;
                QAngle::AngleVectors(*angles[0], &cf, &cr, &cu);
                const Vector P = *origins[0] + cf * MagReload::g_GloveRailPivot[0].load(std::memory_order_relaxed)
                    + cr * MagReload::g_GloveRailPivot[1].load(std::memory_order_relaxed)
                    + cu * MagReload::g_GloveRailPivot[2].load(std::memory_order_relaxed);
                TurnGloveAbout(world, s, N, W, P);
                // Only while the magazine pass refreshed it just now: the lock
                // counts as on for 100 ms, and the hand published against a
                // magazine frame no longer drawn was not placed at all: the
                // gun's stock left hand showed on the MP5 grip for a moment
                // after the pull-out (user 2026-12-04).
                g_MagAnchorOn = on && nowT - rms < 40;
                if (!on)
                {
                    // Easing out: locked -> controller, the turn kept a rotation
                    // (columns re-orthonormalised at the glove's scale).
                    const float e = offW * offW;
                    for (int q = 0; q < 16; ++q)
                        world.m[q] = ctrl[q] + (world.m[q] - ctrl[q]) * e;
                    Vector c0(VrHandMath::Get(world, 0, 0), VrHandMath::Get(world, 1, 0), VrHandMath::Get(world, 2, 0));
                    Vector c1(VrHandMath::Get(world, 0, 1), VrHandMath::Get(world, 1, 1), VrHandMath::Get(world, 2, 1));
                    VectorNormalize(c0);
                    c1 = c1 - c0 * c1.Dot(c0);
                    VectorNormalize(c1);
                    Vector c2 = CrossProduct(c0, c1);
                    // Keep the handedness the glove's frame had.
                    const Vector o2(ctrl[8], ctrl[9], ctrl[10]);
                    if (c2.Dot(o2) < 0.f)
                        c2 = c2 * -1.f;
                    const Vector cs[3] = { c0, c1, c2 };
                    for (int c = 0; c < 3; ++c)
                    {
                        VrHandMath::Set(world, 0, c, s * cs[c].x);
                        VrHandMath::Set(world, 1, c, s * cs[c].y);
                        VrHandMath::Set(world, 2, c, s * cs[c].z);
                    }
                }
            }
            s_railTurnWas = on && s > 1e-6f;
        }
        // A magazine / bolt riding its rail: the glove stays on it (moved
        // after the fist measurements above, which must stay controller-based);
        // once it is in (or off the rail) the glove eases back over 0.2 s.
        Vector clipEase(0.f, 0.f, 0.f);
        if (i == 0)
        {
            const unsigned ms = MagReload::g_GloveShiftMs.load(std::memory_order_relaxed);
            const DWORD age = ms ? GetTickCount() - ms : 0xFFFFFFFFu;
            // Timed per frame: GetTickCount steps ~16 ms, and the hand came back in jerks.
            static float s_shiftT = -1.f;
            const float t = g_Game && g_Game->m_VR ? g_Game->m_VR->OverlaySeconds() : 0.f;
            float w = 0.f;
            if (age < 60)
            {
                w = 1.f;
                s_shiftT = t;
            }
            else if (s_shiftT >= 0.f && t >= s_shiftT && t - s_shiftT < 0.2f)
                w = 1.f - MagPalm::Smooth((t - s_shiftT) / 0.2f);
            else
                s_shiftT = -1.f;
            if (w > 0.f)
            {
                const Vector sh(MagReload::g_GloveShift[0].load(std::memory_order_relaxed),
                    MagReload::g_GloveShift[1].load(std::memory_order_relaxed),
                    MagReload::g_GloveShift[2].load(std::memory_order_relaxed));
                world.m[12] += w * sh.x;
                world.m[13] += w * sh.y;
                world.m[14] += w * sh.z;
                if (age >= 60)
                    clipEase = sh * w;
            }
        }
        // A Glock magazine going in (vr_mag_palm.h): the wrist where the magazine draw put it, on the magazine; let go,
        // back to the controller over 0.22 s.
        if (i == 0)
        {
            static MagPalm::Xf s_palmLast;
            static float s_palmT = -1.f;     // OverlaySeconds when it was last on the magazine
            const float t = g_Game && g_Game->m_VR ? g_Game->m_VR->OverlaySeconds() : 0.f;
            float share = 0.f, rows[12], unit;
            if (MagReload::PalmOnMag())
            {
                for (int k = 0; k < 12; ++k)
                    rows[k] = MagReload::g_PalmWrist[k].load(std::memory_order_relaxed);
                if (MagPalm::FromRows(rows, s_palmLast))
                {
                    s_palmT = t;
                    share = 1.f;
                    // As the turn lock above: only while the magazine is being drawn.
                    g_MagAnchorOn = GetTickCount() - MagReload::g_PalmMs.load(std::memory_order_relaxed) < 40;
                }
            }
            else if (s_palmT >= 0.f && t >= s_palmT && t - s_palmT < 0.22f)
                share = 1.f - MagPalm::Smooth((t - s_palmT) / 0.22f);
            else
                s_palmT = -1.f;
            MagPalm::Xf ctrl;
            if (share > 0.f && LeftClipWristRel(hand.asset, world, *origins[0], *angles[0], rows, unit)
                && MagPalm::FromRows(rows, ctrl))
            {
                const float palm[3] = { MagPalm::kPalm[0] * unit, MagPalm::kPalm[1] * unit, MagPalm::kPalm[2] * unit };
                PutGloveWrist(hand.asset, world, *origins[0], *angles[0], MagPalm::Mix(ctrl, s_palmLast, share, palm));
            }
        }
        // Left-handed mode: onto the gun part the hand is near (vr_grip_approach.h); otherwise the gun draw does it.
        if (i == 0 && lefty && !rungGrip)
        {
            GripApproach::Hand part;
            GripApproach::Way way;
            float rows[12], unit;
            MagPalm::Xf ctrl;
            std::vector<VrHandMatrixRows3x4> pal;
            const bool measured = LeftClipWristRel(hand.asset, world, *origins[0], *angles[0], rows, unit) && MagPalm::FromRows(rows, ctrl);
            if (measured)
                GripApproach::PublishFreeGlove(ctrl, unit, GetTickCount());
            if (measured && GripApproach::ReadGlove(part, way, GetTickCount())
                && BuildStockPosePalette(hand.asset, hand.rig, part.fingers, pal) && pal.size() == hand.palette.size())
            {
                const float palm[3] = { MagPalm::kPalm[0] * unit, MagPalm::kPalm[1] * unit, MagPalm::kPalm[2] * unit };
                PutGloveWrist(hand.asset, world, *origins[0], *angles[0], MagPalm::Mix(ctrl, part.wrist, way.hand, palm));
                for (size_t j = 0; j < pal.size(); ++j)
                    for (int q = 0; q < 12; ++q)
                        hand.palette[j].v[q] += (pal[j].v[q] - hand.palette[j].v[q]) * way.fingers;
                hand.rig.paletteValid = false;
            }
        }
        // Tau / gluon side handle: the glove takes Black Mesa's own left
        // wrist on the drawn gun (place and turn, as the flat game holds the
        // handle; follows the fire clips' shake, no turning with the wrist).
        // world * wristBind = that wrist: rotation from the normalized frames,
        // the glove's own scale kept.
        if (!rightHand)
        {
            g_XenAnchorOn = false;
            const unsigned xms = MagReload::g_XenWristMs.load(std::memory_order_relaxed);
            static const VrHandMeshAsset* s_xAsset = nullptr;
            static int s_xWrist = -1;
            if (s_xAsset != &hand.asset)
            {
                s_xAsset = &hand.asset;
                s_xWrist = FindNameIndex(hand.asset.jointNames, "wrist_l");
            }
            static DWORD s_xOnMs = 0, s_xOffMs = 0;
            static Vector s_xLastT(0.f, 0.f, 0.f), s_xOffD(0.f, 0.f, 0.f);
            const bool xenOn = xms && GetTickCount() - xms < 100 && s_xWrist >= 0
                && static_cast<size_t>(s_xWrist) < hand.asset.sourceBoneBind.size();
            const Vector ctrlT(VrHandMath::Get(world, 0, 3), VrHandMath::Get(world, 1, 3), VrHandMath::Get(world, 2, 3));
            if (!xenOn && s_xOnMs)
            {
                // Let go: from where it held the handle back onto the controller.
                s_xOnMs = 0;
                s_xOffMs = GetTickCount() ? GetTickCount() : 1;
                s_xOffD = s_xLastT - ctrlT;
                if (s_xOffD.Length() > 24.f)
                    s_xOffMs = 0;
            }
            if (!xenOn && s_xOffMs)
            {
                const float k = (GetTickCount() - s_xOffMs) / 220.f;
                if (k >= 1.f)
                    s_xOffMs = 0;
                else
                {
                    const float w = (1.f - k) * (1.f - k);
                    VrHandMath::Set(world, 0, 3, ctrlT.x + s_xOffD.x * w);
                    VrHandMath::Set(world, 1, 3, ctrlT.y + s_xOffD.y * w);
                    VrHandMath::Set(world, 2, 3, ctrlT.z + s_xOffD.z * w);
                }
            }
            if (xenOn && !s_xOnMs)
                s_xOnMs = GetTickCount() ? GetTickCount() : 1;
            if (xenOn)
            {
                float K[12];
                for (int k = 0; k < 12; ++k)
                    K[k] = MagReload::g_XenWrist[k].load(std::memory_order_relaxed);
                const VrHandMatrix4& Bw = hand.asset.sourceBoneBind[static_cast<size_t>(s_xWrist)];
                float Rk[3][3], Rb[3][3];
                bool ok = true;
                for (int c = 0; c < 3 && ok; ++c)
                {
                    float lk = 0.f, lb = 0.f;
                    for (int r = 0; r < 3; ++r)
                    {
                        lk += K[r * 4 + c] * K[r * 4 + c];
                        lb += VrHandMath::Get(Bw, r, c) * VrHandMath::Get(Bw, r, c);
                    }
                    lk = std::sqrt(lk);
                    lb = std::sqrt(lb);
                    ok = lk > 1e-5f && lb > 1e-5f;
                    for (int r = 0; r < 3 && ok; ++r)
                    {
                        Rk[r][c] = K[r * 4 + c] / lk;
                        Rb[r][c] = VrHandMath::Get(Bw, r, c) / lb;
                    }
                }
                float s = 0.f;
                for (int r = 0; r < 3; ++r)
                    s += VrHandMath::Get(world, r, 0) * VrHandMath::Get(world, r, 0);
                s = std::sqrt(s);
                if (ok && s > 1e-6f)
                {
                    // Q = Rk * Rb^T; world rotation = s * Q.
                    float Q[3][3];
                    for (int r = 0; r < 3; ++r)
                        for (int c = 0; c < 3; ++c)
                            Q[r][c] = Rk[r][0] * Rb[c][0] + Rk[r][1] * Rb[c][1] + Rk[r][2] * Rb[c][2];
                    const float tb[3] = { VrHandMath::Get(Bw, 0, 3), VrHandMath::Get(Bw, 1, 3), VrHandMath::Get(Bw, 2, 3) };
                    for (int r = 0; r < 3; ++r)
                    {
                        for (int c = 0; c < 3; ++c)
                            VrHandMath::Set(world, r, c, s * Q[r][c]);
                        const float rt = s * (Q[r][0] * tb[0] + Q[r][1] * tb[1] + Q[r][2] * tb[2]);
                        VrHandMath::Set(world, r, 3, K[r * 4 + 3] - rt);
                    }
                    // Taking hold: on the handle at once (user 2026-12-06: the
                    // 0.1 s travel, with the turn already snapped and the
                    // anchor switching at its end, looked like a twitch and a
                    // late grab).
                    const float kOn = 1.f;
                    const float wOn = 1.f;
                    const Vector tgt(VrHandMath::Get(world, 0, 3), VrHandMath::Get(world, 1, 3), VrHandMath::Get(world, 2, 3));
                    const Vector t = ctrlT + (tgt - ctrlT) * wOn;
                    VrHandMath::Set(world, 0, 3, t.x);
                    VrHandMath::Set(world, 1, 3, t.y);
                    VrHandMath::Set(world, 2, 3, t.z);
                    s_xLastT = t;
                    if (kOn >= 1.f)
                    {
                        g_XenAnchorOn = true;
                        for (int c = 0; c < 3; ++c)
                            g_XenE[c] = Vector(Rk[0][c], Rk[1][c], Rk[2][c]);
                        g_XenT = Vector(K[3], K[7], K[11]);
                    }
                }
            }
        }
        // Back from the gun's own hand (two-hand grip, slide / handle, held
        // magazine let go): the glove starts at the wrist that hand was drawn
        // with and eases onto the controller over 0.22 s.
        if (!rightHand)
        {
            static DWORD s_relMs = 0;
            static Vector s_relOff(0.f, 0.f, 0.f);
            const DWORD nowMs = GetTickCount();
            if (g_OffGloveHiddenMs && nowMs - g_OffGloveHiddenMs < 120)
            {
                const unsigned km = MagReload::g_KeptWristMs.load(std::memory_order_relaxed);
                static const VrHandMeshAsset* s_relAsset = nullptr;
                static int s_relWrist = -1;
                if (s_relAsset != &hand.asset)
                {
                    s_relAsset = &hand.asset;
                    s_relWrist = FindNameIndex(hand.asset.jointNames, "wrist_l");
                }
                if (km && nowMs - km < 200 && s_relWrist >= 0
                    && static_cast<size_t>(s_relWrist) < hand.asset.sourceBoneBind.size())
                {
                    const VrHandMatrix4 wr = VrHandMath::Multiply(world, hand.asset.sourceBoneBind[static_cast<size_t>(s_relWrist)]);
                    const Vector gw(VrHandMath::Get(wr, 0, 3), VrHandMath::Get(wr, 1, 3), VrHandMath::Get(wr, 2, 3));
                    const Vector kw(MagReload::g_KeptWrist[0].load(std::memory_order_relaxed),
                        MagReload::g_KeptWrist[1].load(std::memory_order_relaxed),
                        MagReload::g_KeptWrist[2].load(std::memory_order_relaxed));
                    s_relOff = kw - gw;
                    // Not across the room (a teleport, a weapon switch).
                    s_relMs = s_relOff.Length() < 24.f ? (nowMs ? nowMs : 1) : 0;
                }
                g_OffGloveHiddenMs = 0;
            }
            if (s_relMs)
            {
                const float k = (nowMs - s_relMs) / 220.f;
                if (k >= 1.f)
                    s_relMs = 0;
                else
                {
                    const float w = (1.f - k) * (1.f - k);
                    world.m[12] += s_relOff.x * w;
                    world.m[13] += s_relOff.y * w;
                    world.m[14] += s_relOff.z * w;
                    clipEase = clipEase + s_relOff * w;
                }
            }
            for (int k = 0; k < 3; ++k)
                MagReload::g_LeftClipEase[k].store((&clipEase.x)[k], std::memory_order_relaxed);
        }
        if (hudWrist0)
        {
            float R1[3][3];
            Vector t1;
            if (GloveWristFrame(hand.asset, hand.palette, world, R1, t1))
                SetHandXform(g_VrOffHandHudXform, hudR0, hudT0, R1, t1);
        }
        // Left-handed mode: reflect the glove across its controller's own
        // vertical plane (through the controller, normal = its right axis).
        if (lefty)
        {
            world = VrHandMath::Multiply(ControllerMirror(*origins[i], *angles[i]), world);
        }
        if (!rightHand)
        {
            offHandMask.hand = &hand;
            offHandMask.world = world;
            offHandMask.slot = gpuBase + i;
        }
        NoteHandOnController(i, hand.asset, hand.palette, &world, *origins[i], *angles[i], sourceUnitsPerMeter, scale);
        // HEVR: final rendered glove wrist (after rung, pin, reload, mirror).
        // Prefer visible glove over a possibly stale snapshot of a gun wrist.
        if (nativeBody && stereoEye == 1)
        {
            const int w = FindNameIndex(hand.asset.jointNames, i == 0 ? "wrist_l" : "wrist_r");
            if (w >= 0 && static_cast<size_t>(w) < hand.palette.size() && static_cast<size_t>(w) < hand.asset.sourceBoneBind.size())
            {
                VrHandMatrix4 pal = VrHandMath::Identity();
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c)
                        VrHandMath::Set(pal, r, c, hand.palette[w].v[r * 4 + c]);
                const auto wrist = VrHandMath::Multiply(world, VrHandMath::Multiply(pal, hand.asset.sourceBoneBind[w]));
                const int physical = lefty ? 1 - i : i;
                hevr::V p{wrist.m[12], wrist.m[13], wrist.m[14]};
                if (hevr::finite(p))
                {
                    if(bodyInput.fix24){
                        // Use the same final palette as the visible glove, including mirroring.
                        auto jointPoint=[&](const char* name,hevr::V& result){
                            const int j=FindNameIndex(hand.asset.jointNames,name);
                            if(j<0||size_t(j)>=hand.palette.size()||size_t(j)>=hand.asset.sourceBoneBind.size())return false;
                            VrHandMatrix4 skin=VrHandMath::Identity();
                            for(int row=0;row<3;row++)for(int col=0;col<4;col++)
                                VrHandMath::Set(skin,row,col,hand.palette[j].v[row*4+col]);
                            const auto boneWorld=VrHandMath::Multiply(world,VrHandMath::Multiply(skin,hand.asset.sourceBoneBind[j]));
                            result={boneWorld.m[12],boneWorld.m[13],boneWorld.m[14]};
                            return hevr::finite(result);
                        };
                        hevr::V idx{},little{};
                        if(jointPoint(i?"finger_index_0_r":"finger_index_0_l",idx)&&
                           jointPoint(i?"finger_pinky_0_r":"finger_pinky_0_l",little)){
                            bodyInput.gloveSpan[physical]=idx-little;
                            // Tiny overlap inside the palm, derived independently on each side.
                            p=p+hevr::clampLen(((idx+little)*.5f-p)*.12f,.4f);
                        }
                    }
                    bodyInput.wrist[physical] = p;
                    bodyInput.wristOk[physical] = true;
                    bodyInput.wristUp[physical] = hevr::unit({wrist.m[8],wrist.m[9],wrist.m[10]});
                    bodyInput.wristAxisOk[physical] = true;
                    if(bodyInput.tracking22){
                        bodyInput.wristSide[physical]=hevr::unit({wrist.m[4],wrist.m[5],wrist.m[6]});
                        // Actual visible glove wins over the previous gun draw.
                        bodyInput.elbowCueOk[physical]=false;
                    }
                }
            }
        }
        // The off hand drawn by the game (vr_engine_offhand.h): every joint's
        // source-bone frame (world x palette x source bind, rotation scaled to
        // model units) in the controller's frame. Published after the last
        // eye, so both eyes of the next frame use the same pose.
        if (!lefty && bmvr::g_EngineOffHand && hand.asset.sourceUnitScale > 0.f
            && hand.asset.sourceBoneBind.size() >= static_cast<size_t>(EngineOffHand::kJoints)
            && hand.palette.size() >= static_cast<size_t>(EngineOffHand::kJoints))
        {
            if (stereoEye == 2)
            {
                Vector cf, cr, cu;
                QAngle::AngleVectors(*angles[i], &cf, &cr, &cu);
                Vector co = *origins[i];
                const bool knob = !rightHand && g_KnobAnchorOn;
                const bool gunWrist = !rightHand && !knob && g_XenAnchorOn;
                const bool magHeld = !rightHand && !knob && !gunWrist && g_MagAnchorOn;
                Vector dO, dF, dR, dU;
                // (Not left-handed here: the right glove is the right controller's.)
                const bool doorHeld = !knob && !gunWrist && !magHeld && g_Game && g_Game->m_VR
                    && g_Game->m_VR->HeldDoorHandFrame(rightHand ? 1 : 0, dO, dF, dR, dU);
                if (doorHeld)
                {
                    cf = dF;
                    cr = dR;
                    cu = dU;
                    co = dO;
                }
                else if (knob)
                {
                    cf = g_KnobE[0];
                    cr = g_KnobE[1];
                    cu = g_KnobE[2];
                    co = g_KnobT;
                }
                else if (gunWrist)
                {
                    cf = g_XenE[0];
                    cr = g_XenE[1];
                    cu = g_XenE[2];
                    co = g_XenT;
                }
                else if (magHeld)
                {
                    for (int a = 0; a < 3; ++a)
                    {
                        Vector e(MagReload::g_GunAxes[a * 3 + 0].load(std::memory_order_relaxed),
                            MagReload::g_GunAxes[a * 3 + 1].load(std::memory_order_relaxed),
                            MagReload::g_GunAxes[a * 3 + 2].load(std::memory_order_relaxed));
                        VectorNormalize(e);
                        (a == 0 ? cf : a == 1 ? cr : cu) = e;
                    }
                    co = Vector(MagReload::g_GloveRailTarget[0].load(std::memory_order_relaxed),
                        MagReload::g_GloveRailTarget[1].load(std::memory_order_relaxed),
                        MagReload::g_GloveRailTarget[2].load(std::memory_order_relaxed));
                }
                const float k = hand.asset.sourceUnitScale;
                float rel[EngineOffHand::kJoints][12];
                for (int j = 0; j < EngineOffHand::kJoints; ++j)
                {
                    VrHandMatrix4 pal = VrHandMath::Identity();
                    for (int r = 0; r < 3; ++r)
                        for (int c = 0; c < 4; ++c)
                            VrHandMath::Set(pal, r, c, hand.palette[static_cast<size_t>(j)].v[r * 4 + c]);
                    const VrHandMatrix4 M = VrHandMath::Multiply(world,
                        VrHandMath::Multiply(pal, hand.asset.sourceBoneBind[static_cast<size_t>(j)]));
                    for (int c = 0; c < 4; ++c)
                    {
                        Vector col(VrHandMath::Get(M, 0, c), VrHandMath::Get(M, 1, c), VrHandMath::Get(M, 2, c));
                        if (c < 3)
                            col = col * k;
                        else
                            col = col - co;
                        rel[j][0 * 4 + c] = col.Dot(cf);
                        rel[j][1 * 4 + c] = col.Dot(cr);
                        rel[j][2 * 4 + c] = col.Dot(cu);
                    }
                }
                EngineOffHand::Publish(rightHand ? 1 : 0, rel, doorHeld ? EngineOffHand::kDoorHandle : knob ? EngineOffHand::kXbowKnob
                    : gunWrist ? EngineOffHand::kGunWrist : magHeld ? EngineOffHand::kGunMag : EngineOffHand::kController);
            }
            if (g_Game && g_Game->m_VR && g_Game->m_VR->HandDrawnByGame(rightHand ? 1 : 0, stereoEye))
            {
                NoteHandDrawSource(rightHand ? 1 : 0, true);
                // On the wrist the game drew, where it is fresh (else the glove's, set above).
                NoteHandOnController(i, hand.asset, hand.palette, nullptr, *origins[i], *angles[i], sourceUnitsPerMeter, scale);
                // The HUD on the hand the game drew (user 2026-12-06: it
                // wobbled against it when turning the controller). Not on the
                // two-hand grip of a long gun: its HUD is on the gun.
                if (!rightHand && (!g_Game || !g_Game->m_VR || !g_Game->m_VR->WantsOffhandGloveWeaponGripCurl()
                        || g_Game->m_VR->ViewmodelHasSideHandle()))
                    HudOntoDrawnLeftWrist(*origins[0], *angles[0]);
                continue;
            }
        }
        NoteHandDrawSource(rightHand ? 1 : 0, false);
        const VrHandMatrix4 wvp = VrHandMath::Multiply(projection, VrHandMath::Multiply(camera, world));

        // GetLightForPoint + flashlight cone once per hand per frame; the
        // second eye reuses it (same palm position, same Present tick).
        const uint32_t tick = (g_Game && g_Game->m_VR) ? g_Game->m_VR->m_PresentTick : 0u;
        const Vector& palm = *origins[i];
        if (!hand.lightValid || hand.lightTick != tick
            || hand.lightPalm.x != palm.x || hand.lightPalm.y != palm.y || hand.lightPalm.z != palm.z)
        {
            hand.lightExposure = 0.45f;
            hand.lightRgb = SamplePalmSceneLight(palm, hand.lightExposure);
            hand.lightPalm = palm;
            hand.lightTick = tick;
            hand.lightValid = true;
        }
        const float envExposure = hand.lightExposure;
        const Vector sceneRgb = hand.lightRgb;
        IDirect3DBaseTexture9* envCube = (g_Game && g_Game->m_VR)
            ? g_Game->m_VR->SceneCubemap() : nullptr;

        std::string error;
        if (!m_Impl->renderer.Draw(
                device,
                gpuBase + i,
                hand.asset,
                hand.palette,
                world,
                wvp,
                (overlayNoDepth || stereoEye == 0)
                    ? VrHandDrawPass::OverlayNoDepth : VrHandDrawPass::WorldDepth,
                sceneRgb,
                eyeOrigin,
                envExposure,
                envCube,
                error))
        {
            if (!error.empty())
            {
                static int s_drawFailLog[2]{};
                if (s_drawFailLog[i] < 4)
                {
                    Game::logMsg("VR glove draw hand=%d: %s", i, error.c_str());
                    ++s_drawFailLog[i];
                }
            }
            continue;
        }
        drew = true;
        gloveDrawn[i] = true;
        // Sleeve cuff on the glove's wrist (same palette, world and light).
        for (int c = 0; c < 2; ++c)
        {
            const VrHandMeshAsset& part = c == 0 ? hand.cuff : hand.cuffCap;
            if (!part.IsValid())
                continue;
            std::string cuffError;
            if (!m_Impl->renderer.Draw(device, (c == 0 ? 17 : 22) + i, part, hand.palette, world, wvp,
                    (overlayNoDepth || stereoEye == 0) ? VrHandDrawPass::OverlayNoDepth : VrHandDrawPass::WorldDepth,
                    sceneRgb, eyeOrigin, envExposure, envCube, cuffError))
            {
                static int s_cuffFail;
                if (s_cuffFail++ < 4)
                    Game::logMsg("VR glove cuff draw hand=%d part=%d: %s", i, c, cuffError.c_str());
            }
        }
    }

    if (g_Game && g_Game->m_VR)
        g_Game->m_VR->TraceHandOwners(stereoEye, gloveDrawn[0], gloveDrawn[1]);

    if (!guideUnderGloves)
        drawReloadGuide();

    // Gun's own hands (viewmodel arms, forearm folded away): the HEV glove's
    // open cuff is capped with the same fan as the gloves', placed on the
    // wrist bone as drawn (user 2026-11-19: hands looked hollow from the
    // wrist side). Bare hands are closed.
    // Arm caps and bare / left caps: mods with their own arm models only
    // (bmvr::ModArmRig). Black Mesa keeps the HEV right wrist cap (user
    // 2026-12-01: the arm caps showed yellow beside the MP5's left hand).
    const bool modArms = bmvr::ModArmRig();
    if (bmvr::g_GunHandCuffCap && (pair == m_Impl->hev || (modArms && pair == m_Impl->bare))
        && !MagReload::g_GunArmsForeign.load(std::memory_order_relaxed))
    {
        const int vi = pair == m_Impl->hev ? 0 : 1;
        // Right: never with the right glove showing (switch to empty hands:
        // the cap stayed a frame). Left (the gun's own left hand, support
        // lock / bolt snap): only the skinned arm caps, only while that hand
        // is drawn (its wrist is published then). The old wrist-local left
        // cap sat off the hand (user 2026-11-19); these come from the gun
        // model and its drawn bones.
        // The empty right hand drawn by the game (vr_engine_offhand.h) is the
        // same open HEV cuff: capped too (user 2026-12-02: see-through).
        const bool engineRight = g_Game && g_Game->m_VR && g_Game->m_VR->HandDrawnByGame(1, stereoEye);
        const bool rightGlove = g_Game && g_Game->m_VR && g_Game->m_VR->WantsRightGloveVisible() && !engineRight;
        for (int h = 0; h < 2; ++h)
        {
            if ((h == 1 && rightGlove) || (h == 0 && !modArms))
                continue;
            float W[12];
            if (!g_Game || !g_Game->m_VR
                || !(h == 1 ? g_Game->m_VR->GunCapWristForDraw(W) : g_Game->m_VR->GunLeftWristForDraw(W)))
                continue;
            // Arm caps (user 2026-12-01): every open loop of the gun's own
            // arm (sleeve end, glove cuff, armour) fanned and skinned to its
            // bones, so the caps follow the forearm stump and the wrist.
            // They replace the wrist-only cap when the drawn gun has the bones.
            if (modArms && m_Impl->armCapsState[vi][h] == 0)
                m_Impl->armCapsState[vi][h] = BmHands::GunArmCaps(vi == 0 ? BmHands::Variant::Hev : BmHands::Variant::Bare,
                    h, m_Impl->armCaps[vi][h]) ? 1 : -1;
            if (modArms && m_Impl->armCapsState[vi][h] == 1)
            {
                const BmHands::ArmCaps& ac = m_Impl->armCaps[vi][h];
                float B[BmHands::kArmCapBoneCount][12];
                const unsigned mask = g_Game->m_VR->GunArmBonesForDraw(h, B);
                float invW[12];
                if ((mask & ac.usedMask) == ac.usedMask && Invert3x4(W, invW))
                {
                    std::vector<VrHandMatrixRows3x4> palette(BmHands::kArmCapBoneCount);
                    for (int j = 0; j < BmHands::kArmCapBoneCount; ++j)
                    {
                        float t[12], p[12];
                        if (mask & (1u << j))
                        {
                            Mul3x4(B[j], ac.invBind[j], t);
                            Mul3x4(invW, t, p);
                        }
                        else
                        {
                            const float id[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
                            std::memcpy(p, id, sizeof(p));
                        }
                        for (int k = 0; k < 12; ++k)
                            palette[j].v[k] = p[k];
                    }
                    VrHandMatrix4 world;
                    for (int r = 0; r < 3; ++r)
                        for (int c = 0; c < 4; ++c)
                            world.m[c * 4 + r] = W[r * 4 + c];
                    world.m[3] = world.m[7] = world.m[11] = 0.f;
                    world.m[15] = 1.f;
                    const VrHandMatrix4 wvp = VrHandMath::Multiply(projection, VrHandMath::Multiply(camera, world));
                    float exposure = 0.45f;
                    const Vector rgb = SamplePalmSceneLight(Vector(W[3], W[7], W[11]), exposure);
                    IDirect3DBaseTexture9* envCube = g_Game->m_VR->SceneCubemap();
                    for (int s = 0; s < 2; ++s)
                    {
                        const VrHandMeshAsset& mesh = s == 0 ? ac.skin : ac.cloth;
                        if (!mesh.IsValid())
                            continue;
                        std::string error;
                        // Slots: right 20/21, left 4/7 (one asset per slot: no re-upload).
                        const int slot = h == 1 ? 20 + s : (s == 0 ? 4 : 7);
                        if (!m_Impl->renderer.Draw(device, slot, mesh, palette, world, wvp,
                                (overlayNoDepth || stereoEye == 0) ? VrHandDrawPass::OverlayNoDepth : VrHandDrawPass::WorldDepth,
                                rgb, eyeOrigin, exposure, envCube, error))
                        {
                            static int s_armFail;
                            if (s_armFail++ < 4)
                                Game::logMsg("Gun arm caps draw %d: %s", s, error.c_str());
                        }
                    }
                    static int s_armLog[2];
                    if (s_armLog[h]++ < 1)
                        Game::logMsg("Gun arm caps drawn (%s %s): bones 0x%x, needed 0x%x", vi == 0 ? "hev" : "bare",
                            h ? "right" : "left", mask, ac.usedMask);
                    continue;
                }
                static int s_armMiss[2];
                if (s_armMiss[h]++ < 4)
                    Game::logMsg("Gun arm caps skipped (%s): drawn gun bones 0x%x, caps need 0x%x", h ? "right, wrist cap instead" : "left",
                        mask, ac.usedMask);
            }
            if (h == 0)
                continue;   // no wrist-only cap on the left (it sat off the hand)
            if (m_Impl->gunCapLoaded[vi][h] == 0)
            {
                const bool ok = BmHands::GunCuffCap(vi == 0 ? BmHands::Variant::Hev : BmHands::Variant::Bare, h,
                    m_Impl->gunCap[vi][h]);
                m_Impl->gunCapLoaded[vi][h] = ok ? 1 : -1;
                Game::logMsg("Gun hand cuff cap %s %s: %s", vi == 0 ? "hev" : "bare", h ? "right" : "left",
                    ok ? (std::to_string(m_Impl->gunCap[vi][h].indices.size() / 3) + " triangles").c_str()
                       : "none (cuff closed)");
            }
            if (m_Impl->gunCapLoaded[vi][h] != 1)
                continue;
            VrHandMatrix4 world;
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    world.m[c * 4 + r] = W[r * 4 + c];
            world.m[3] = world.m[7] = world.m[11] = 0.f;
            world.m[15] = 1.f;
            const VrHandMatrix4 wvp = VrHandMath::Multiply(projection, VrHandMath::Multiply(camera, world));
            std::vector<VrHandMatrixRows3x4> palette(1);
            palette[0].v = { 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f };
            float exposure = 0.45f;
            const Vector at(W[3], W[7], W[11]);
            const Vector rgb = SamplePalmSceneLight(at, exposure);
            IDirect3DBaseTexture9* envCube = (g_Game && g_Game->m_VR) ? g_Game->m_VR->SceneCubemap() : nullptr;
            std::string error;
            if (!m_Impl->renderer.Draw(device, 5 + h, m_Impl->gunCap[vi][h], palette, world, wvp,
                    (overlayNoDepth || stereoEye == 0) ? VrHandDrawPass::OverlayNoDepth : VrHandDrawPass::WorldDepth,
                    rgb, eyeOrigin, exposure, envCube, error))
            {
                static int s_capFail;
                if (s_capFail++ < 4)
                    Game::logMsg("Gun hand cuff cap draw %d: %s", h, error.c_str());
            }
        }
    }

    if (nativeBody && stereoEye >= 1 && stereoEye <= 2)
    {
        BMVR_PROF("hevr: pose + draw calls (render thread)");
        float exposure = .45f;
        const Vector bodyPoint(bodyInput.head.x, bodyInput.head.y, bodyInput.head.z);
        const Vector rgb = stereoEye == 1 ? SamplePalmSceneLight(bodyPoint, exposure) : Vector(1,1,1);
        m_Impl->nativeBody.draw(device, stereoEye, bodyInput, bodySceneDepth,
            VrHandMath::Multiply(projection, camera), eyeOrigin, rgb, exposure,
            (g_Game && g_Game->m_VR) ? g_Game->m_VR->SceneCubemap() : nullptr);
    }
    if (drew && !m_Impl->loggedReady)
    {
        m_Impl->loggedReady = true;
        Game::logMsg("VR gloves drew source=%s eye=%d fov=%.1f aspect=%.3f scale=%.2f cubemap=%d",
            source, stereoEye, horizontalFovDegrees, aspectRatio, scale,
            (g_Game && g_Game->m_VR && g_Game->m_VR->SceneCubemap()) ? 1 : 0);
    }
    return drew;
}

VrGloveRungXform g_VrGloveRungXform[2];
VrGloveRungXform g_VrOffHandHudXform;
VrGloveRungXform g_VrHandOnController[2];
VrDrawnWrist g_VrDrawnWrist[2];

void VrHands_UpdatePalmLight(int hand, const Vector& pos)
{
    // Game thread only (see CachedPalmLight).
    if (hand < 0 || hand > 1 || !g_Game)
        return;
    Vector rgb(1.f, 1.f, 1.f);
    const bool ok = g_Game->TryGetLightForPoint(pos, rgb, false);
    std::lock_guard<std::mutex> lock(g_PalmLightMutex);
    g_PalmLight[hand].pos = pos;
    g_PalmLight[hand].rgb = rgb;
    g_PalmLight[hand].valid = ok;
}
