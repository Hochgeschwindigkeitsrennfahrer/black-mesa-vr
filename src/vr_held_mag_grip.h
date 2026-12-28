#pragma once
// Part of vr_hands.cpp (included inside its anonymous namespace): the hand on an MP5 magazine it picked up is the one on a
// magazine from the pouch (ClipHandPose::kMp5Mag), not a fitted one (user 2026-12-26); the same for a single shotgun shell and the other guns' (2026-12-28). The right glove gets it mirrored:
// both games' R_ bones have the L_ ones' axes with the wrist's y turned round (its finger bases sit up to 0.5 units elsewhere).
bool MagGripOf(const VrHandMeshAsset& asset, HandRig& rig, const VrHandMatrix4& world, const Vector& controller,
    const QAngle& controllerAng, PropGrip::MagGrip& out)
{
    using FingerFit::M34;
    if (!bmvr::g_VrClipHandPose || !bmvr::g_VrStockHandPose || !rig.valid)
        return false;
    const int wrist = FindNameIndex(asset.jointNames, rig.rightHand ? "wrist_r" : "wrist_l"), middle = rig.fingerJoint[2][0];
    const size_t n = asset.sourceBoneBind.size();
    if (wrist < 0 || middle < 0 || static_cast<size_t>(wrist) >= n || static_cast<size_t>(middle) >= n)
        return false;
    static constexpr int kIds[PropGrip::MagGrip::kPoses] = { ClipHandPose::kMp5Mag, ClipHandPose::kShell, ClipHandPose::kGlockMag, ClipHandPose::kXbowMag, ClipHandPose::kRpgRocket };
    for (int k = 0; k < PropGrip::MagGrip::kPoses; ++k)
    {
        float fingers[15][12];
        std::memcpy(fingers, ClipHandPose::Get(kIds[k]).fingers, sizeof(fingers));
        if (rig.rightHand)
            for (float (&m)[12] : fingers)
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c)
                        if ((r == 1) != (c == 1))
                            m[r * 4 + c] = -m[r * 4 + c];
        std::vector<VrHandMatrixRows3x4> palette;
        if (!BuildStockPosePalette(asset, rig, fingers, palette))
            return false;
        for (int f = 0; f < 5; ++f)
            for (int g = 0; g < 3; ++g)
                std::memcpy(out.skin[k][f][g].m, palette[static_cast<size_t>(rig.fingerJoint[f][g])].v.data(), sizeof(out.skin[k][f][g].m));
    }
    const M34 w = GloveInHandFrame(VrHandMath::Multiply(world, asset.sourceBoneBind[static_cast<size_t>(wrist)]), controller, controllerAng);
    const M34 mid = GloveInHandFrame(VrHandMath::Multiply(world, asset.sourceBoneBind[static_cast<size_t>(middle)]), controller, controllerAng);
    out.wrist = w;
    for (int c = 0; c < 3; ++c)
    {
        const float len = std::sqrt(w.m[0][c] * w.m[0][c] + w.m[1][c] * w.m[1][c] + w.m[2][c] * w.m[2][c]);
        if (!(len > 1e-6f))
            return false;
        for (int r = 0; r < 3; ++r)
            out.wrist.m[r][c] /= len;
    }
    constexpr float kBmWristToMiddle = 5.894f;   // as GloveWrist
    out.unit = FingerFit::Len(mid.Origin() - w.Origin()) / kBmWristToMiddle;
    return out.unit > 1e-4f;
}
