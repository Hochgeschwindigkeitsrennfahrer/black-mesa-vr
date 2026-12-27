#pragma once
// Part of hooks.cpp (included inside its anonymous namespace, after the hand helpers it uses): the gun draw's side of
// vr_grip_approach.h. Finds the parts of the drawn gun the off hand can take, their grip poses on this draw's bones, and
// puts the hand there. The bones are the gun's own, not yet reflected (left-handed mode).

// What this draw's magazine and pin passes found (world, unreflected).
struct GripSpots
{
    Vector mag{}, ring{};
    bool magOk = false, leverOk = false;
    float ringScore = 9.f;
    int pin[3]{}, pins = 0;   // the pulled pin in the hand: its bones (ring = where its ring is)
    // Black Mesa's and Blue Shift's pin (vr_pin_ring.h): held on its rod (rail), the rod's place, the pin's scale (0: another pin).
    bool rail = false;
    MagPalm::Xf rod{};
    float rodUnit = 0.f;
};
thread_local GripSpots t_GripSpots;

// The hand goes onto the grenade's ring with the squeeze and pulls it out there.
bool PinSnaps()
{
    return bmvr::g_GripApproach && bmvr::g_VrClipHandPose && bmvr::g_VrStockHandPose && bmvr::g_PhysicalWeapons;
}
thread_local PinRing::State t_PinRing;
const PinRing::Fit& PinFit() { return bmvr::IsBlueShift() ? PinRing::kBlueShift : PinRing::kBlackMesa; }
void PutPinBone(float* bone, const MagPalm::Xf& x, float unit)
{
    MagPalm::ToRows(x, bone);
    for (int i = 0; i < 12; ++i)
        if (i % 4 != 3)
            bone[i] *= unit;
}
// The pin that is out, by its ring (pin: rod, the bone between, ring).
void PutPulledPin(float* bones, const int pin[3], const MagPalm::Xf& ring, float unit)
{
    const MagPalm::Xf rod = PinRing::RodOf(ring, PinFit(), unit);
    PutPinBone(bones + pin[2] * 12, ring, unit);
    PutPinBone(bones + pin[0] * 12, rod, unit);
    float* between = bones + pin[1] * 12;   // has no mesh
    for (int r = 0; r < 3; ++r)
        between[r * 4 + 3] = rod.t[r];
}
// The ring's middle in the wrist's frame of the pin poses (world units).
void RingInHand(float unit, float p[3])
{
    const float* O = PinFit().inHand;
    for (int i = 0; i < 3; ++i)
        p[i] = (O[i * 4 + 0] * kClipPinRing[0] + O[i * 4 + 1] * kClipPinRing[1] + O[i * 4 + 2] * kClipPinRing[2] + O[i * 4 + 3]) * unit;
}

// The gun model's own left hand: wrist + 15 finger joints, and what rides along (fingertip nubs with their finger's last
// joint, any other kept bone with the wrist, the folded arm on the wrist's place).
struct LeftHandRig
{
    unsigned char* hdr = nullptr;
    int joint[EngineOffHand::kJoints]{};
    int nub[5]{};
    bool ok = false;
};
const LeftHandRig& LeftHandRigOf(unsigned char* hdr, int nBones)
{
    static thread_local LeftHandRig s;
    if (s.hdr != hdr)
    {
        s.hdr = hdr;
        s.ok = true;
        for (int j = 0; j < EngineOffHand::kJoints; ++j)
        {
            s.joint[j] = FindStudioBoneIndex(hdr, EngineOffHand::kBoneNames[0][j]);
            s.ok = s.ok && s.joint[j] >= 0 && s.joint[j] < nBones;
        }
        for (int f = 0; f < 5; ++f)
            s.nub[f] = FindStudioBoneIndex(hdr, EngineOffHand::kNubNames[0][f]);
    }
    return s;
}
struct LeftHandRiders
{
    struct Rider { int bone, carrier; float rel[3][4]; };
    Rider rider[24];
    int count = 0;
    void Take(const LeftHandRig& rig, const float (*bones)[3][4], int nBones)
    {
        count = 0;
        for (int q = 0; q < t_LeftHandCount && count < 24; ++q)
        {
            const int b = t_LeftHandBones[q];
            bool own = false;
            for (int j = 0; j < EngineOffHand::kJoints; ++j)
                own = own || rig.joint[j] == b;
            if (own || b < 0 || b >= nBones)
                continue;
            int carrier = rig.joint[0];
            for (int f = 0; f < 5; ++f)
                if (rig.nub[f] == b)
                    carrier = rig.joint[1 + f * 3 + 2];
            if (carrier < 0 || carrier >= nBones)
                continue;
            float inv[3][4];
            if (!InvertMatrix3x4General(bones[carrier], inv))
                continue;
            Rider& rd = rider[count++];
            rd.bone = b;
            rd.carrier = carrier;
            MulMatrix3x4(inv, bones[b], rd.rel);
        }
    }
    void Put(const LeftHandRig& rig, float (*bones)[3][4], int nBones) const
    {
        for (int q = 0; q < count; ++q)
            MulMatrix3x4(bones[rider[q].carrier], rider[q].rel, bones[rider[q].bone]);
        // The folded forearm (a point at the wrist's place on the gun) to the new wrist, as SnapLeftHandToClipObject
        // does: the wrist skin blended with it was drawn as a black strip back to the gun (user 2026-12-02). The mods'
        // stump fold rides the wrist (RestoreKeptForearms).
        const int wb = rig.joint[0];
        if (wb < 0 || wb >= nBones)
            return;
        for (int q = 0; q < t_LeftArmCount; ++q)
        {
            const int b = t_LeftArmBones[q];
            if (b >= 0 && b < nBones)
                for (int r = 0; r < 3; ++r)
                    bones[b][r][3] = bones[wb][r][3];
        }
    }
};

bool HandFromRig(const LeftHandRig& rig, const float (*bones)[3][4], GripApproach::Hand& out)
{
    if (!rig.ok)
        return false;
    const float (*b[16])[4];
    for (int j = 0; j < 16; ++j)
        b[j] = bones[rig.joint[j]];
    return GripApproach::FromBones(b, out);
}

thread_local GripApproach::State t_Approach;
thread_local unsigned t_ApproachHeldMs = 0;

// The published free hand (vr_engine_offhand.h). While the gun's own hand holds a part the glove pass publishes none, so
// on the first draw after letting go it is the last one: the hand comes off the part instead of blinking to the glove.
bool ReadFreeOffHand(float rel[EngineOffHand::kJoints][12], int& anchor)
{
    static thread_local float s_rel[EngineOffHand::kJoints][12];
    static thread_local bool s_have = false;
    if (EngineOffHand::Read(0, rel, 100, &anchor))
    {
        if (anchor == EngineOffHand::kController)
        {
            std::memcpy(s_rel, rel, sizeof(s_rel));
            s_have = true;
        }
        return true;
    }
    if (!s_have || !t_ApproachHeldMs || GetTickCount() - t_ApproachHeldMs > 150)
        return false;
    std::memcpy(rel, s_rel, sizeof(s_rel));
    anchor = EngineOffHand::kController;
    return true;
}

Vector XfPoint(const MagPalm::Xf& x, const float p[3])
{
    float o[3];
    MagPalm::Apply(x, p, o);
    return Vector(o[0], o[1], o[2]);
}

// The off hand on the crossbow's lever, in the knob's frame (EngineOffHand::t_Knob): the glove pass sets the fist on it
// (vr_hands.cpp). Read from a hold as it was drawn (test game 2026-12-26); the player's own, with their glove settings,
// takes its place at the first hold.
constexpr float kLeverUnit = 0.6800f;
constexpr float kLeverWrist[12] = { -0.0277f, -0.9980f, 0.0568f, -0.2698f, -0.9863f, 0.0366f, 0.1606f, 3.8782f, -0.1624f, -0.0516f, -0.9854f, 0.0000f };
constexpr float kLeverFingers[15][12] = {
    { 0.9551f, 0.1789f, 0.2362f, 1.7722f, -0.2000f, 0.9774f, 0.0680f, -1.1680f, -0.2187f, -0.1122f, 0.9693f, -1.1977f }, // L_Thumb1
    { 0.6169f, -0.7837f, 0.0729f, 4.5132f, 0.7867f, 0.6165f, -0.0303f, -1.7419f, -0.0212f, 0.0760f, 0.9969f, -1.8255f }, // L_Thumb2
    { -0.2688f, -0.9592f, 0.0878f, 5.4716f, 0.9486f, -0.2795f, -0.1486f, -0.5195f, 0.1671f, 0.0434f, 0.9850f, -1.8583f }, // L_Thumb3
    { 0.2074f, -0.2228f, 0.9525f, 5.8351f, 0.3124f, 0.9378f, 0.1513f, -1.9446f, -0.9270f, 0.2662f, 0.2641f, 0.1939f }, // L_Index1
    { -0.8865f, 0.0439f, 0.4606f, 6.1913f, 0.3037f, 0.8062f, 0.5078f, -1.4083f, -0.3490f, 0.5901f, -0.7280f, -1.3975f }, // L_Index2
    { -0.8760f, 0.4324f, -0.2135f, 5.1735f, 0.1731f, 0.6952f, 0.6977f, -1.0596f, 0.4501f, 0.5742f, -0.6839f, -1.7980f }, // L_Index3
    { 0.1490f, -0.0810f, 0.9855f, 5.8421f, 0.1140f, 0.9914f, 0.0642f, -0.7527f, -0.9823f, 0.1027f, 0.1569f, 0.2142f }, // L_Middle1
    { -0.9188f, 0.0014f, 0.3946f, 6.0588f, 0.0929f, 0.9726f, 0.2129f, -0.5870f, -0.3835f, 0.2323f, -0.8938f, -1.2141f }, // L_Middle2
    { -0.6931f, 0.2070f, -0.6904f, 4.9421f, 0.0442f, 0.9683f, 0.2460f, -0.4741f, 0.7194f, 0.1400f, -0.6803f, -1.6803f }, // L_Middle3
    { 0.0738f, 0.0294f, 0.9968f, 5.8533f, -0.0713f, 0.9972f, -0.0241f, 0.4154f, -0.9947f, -0.0693f, 0.0757f, 0.2558f }, // L_Ring1
    { -0.9958f, 0.0376f, 0.0836f, 5.9730f, 0.0300f, 0.9955f, -0.0901f, 0.2999f, -0.0866f, -0.0872f, -0.9924f, -1.3564f }, // L_Ring2
    { -0.6912f, -0.1131f, -0.7137f, 4.7378f, -0.0752f, 0.9936f, -0.0846f, 0.3372f, 0.7187f, -0.0048f, -0.6953f, -1.4636f }, // L_Ring3
    { 0.0689f, 0.1919f, 0.9790f, 5.9299f, -0.3045f, 0.9385f, -0.1625f, 1.4601f, -0.9500f, -0.2870f, 0.1231f, 0.0000f }, // L_Pinky1
    { -0.9911f, -0.0875f, -0.0999f, 6.0351f, -0.0449f, 0.9286f, -0.3685f, 0.9951f, 0.1251f, -0.3607f, -0.9243f, -1.4507f }, // L_Pinky2
    { -0.3412f, -0.0650f, -0.9378f, 4.9720f, 0.3356f, 0.9235f, -0.1861f, 0.9470f, 0.8781f, -0.3782f, -0.2932f, -1.3164f }, // L_Pinky3
};
GripApproach::Hand LeverHand()
{
    GripApproach::Hand h;
    MagPalm::FromRows(kLeverWrist, h.wrist);
    h.unit = kLeverUnit;
    std::memcpy(h.fingers, kLeverFingers, sizeof(h.fingers));
    return h;
}
// Seen in play once it has settled; until then LeverHand(). No start value here: a thread_local filled in as its thread
// starts got 16-byte instructions, Windows gives such variables 8 (tools/check_tls_align.py), and the game crashed at the start.
thread_local GripApproach::Hand t_LeverHand;
thread_local bool t_LeverHandSeen = false;

bool KnobXf(MagPalm::Xf& out)
{
    const EngineOffHand::KnobFrame& k = EngineOffHand::t_Knob;
    if (!k.ms || GetTickCount() - k.ms > 50)
        return false;
    for (int a = 0; a < 3; ++a)
    {
        for (int i = 0; i < 3; ++i)
            out.r[i][a] = k.e[a][i];
        out.t[a] = k.t[a];
    }
    return true;
}

// The hand on that part of this draw's gun; free = the hand as it is held (its turn, where the part leaves that free).
// grip = which of the part's poses.
bool GripOnPart(GripApproach::Part part, unsigned char* hdr, const float (*bones)[3][4], int nBones, float vmScale,
    const GripApproach::Hand& free, const GripApproach::Hand* stock, GripApproach::Hand& out, int& grip)
{
    grip = 0;
    const int weapon = MagReload::g_Weapon.load(std::memory_order_relaxed);
    auto edited = [](int slot, float fingers[15][12]) {
        PoseEdit::Offsets edit;
        if (PoseEdit::Current(slot, edit))
            PoseEdit::ApplyRel(edit, fingers);
    };
    auto onBone = [&](int id, const ClipHandPose::Pose& pose) {
        const int b = FindStudioBoneIndex(hdr, pose.objectBone);
        if (b < 0 || b >= nBones || !GripApproach::OnObject(&bones[b][0][0], pose.object, pose.fingers, out))
            return false;
        edited(PoseEdit::SlotForClipPose(id), out.fingers);
        return true;
    };
    // The hand keeps its turn; its point p (wrist frame, world units) goes to `at`.
    auto pointOn = [&](int id, const float p[3], const Vector& at) {
        out = free;
        std::memcpy(out.fingers, ClipHandPose::Get(id).fingers, sizeof(out.fingers));
        edited(PoseEdit::SlotForClipPose(id), out.fingers);
        const Vector d = at - XfPoint(free.wrist, p);
        out.wrist.t[0] += d.x;
        out.wrist.t[1] += d.y;
        out.wrist.t[2] += d.z;
        return true;
    };
    switch (part)
    {
    case GripApproach::kSupport:
        if (!stock)
            return false;
        out = *stock;
        edited(PoseEdit::kSupport, out.fingers);
        return true;
    case GripApproach::kBolt:
        if (weapon == MagReload::kWeaponMp5)
            return onBone(ClipHandPose::kMp5Bolt, ClipHandPose::Get(ClipHandPose::kMp5Bolt));
        if (weapon != MagReload::kWeaponGlock
            || !onBone(ClipHandPose::kGlockSlide, t_SlideGrip.on ? t_SlideGrip.pose : ClipHandPose::Get(ClipHandPose::kGlockSlide)))
            return false;
        grip = t_SlideGrip.on ? t_SlideGrip.kind : 0;
        out.wrist.t[0] += t_SnapShift.x;
        out.wrist.t[1] += t_SnapShift.y;
        out.wrist.t[2] += t_SnapShift.z;
        return true;
    case GripApproach::kLever:
    {
        MagPalm::Xf knob;
        if (!KnobXf(knob))
            return false;
        out = GripApproach::OutOf(knob, t_LeverHandSeen ? t_LeverHand : LeverHand());
        return true;
    }
    case GripApproach::kMag:
    {
        const int id = MagReload::InHandClipPose(weapon);
        if (id < 0 || !t_GripSpots.magOk)
            return false;
        const ClipHandPose::Pose& pose = ClipHandPose::Get(id);
        if (weapon == MagReload::kWeaponMp5)
            return onBone(id, pose);
        float p[3];
        ClipGraspPoint(pose, MagReload::Def(weapon).magCenter, free.unit, vmScale, p);
        return pointOn(id, p, t_GripSpots.mag);
    }
    case GripApproach::kPin:
    {
        if (t_GripSpots.rail)
        {
            // On the ring, which only moves along the rod.
            out = free;
            std::memcpy(out.fingers, ClipHandPose::Get(ClipHandPose::kPinHold).fingers, sizeof(out.fingers));
            edited(PoseEdit::SlotForClipPose(ClipHandPose::kPinHold), out.fingers);
            out.wrist = PinRing::HandOn(PinRing::OnRod(t_GripSpots.rod, PinFit(), t_PinRing.roll, t_GripSpots.rodUnit), PinFit(), free.unit);
            return true;
        }
        float p[3];
        RingInHand(free.unit, p);
        return pointOn(ClipHandPose::kPinHold, p, t_GripSpots.ring);
    }
    default:
        return false;
    }
}

enum ApproachMode
{
    kApproachFree,    // the glove's hand is on the gun's bones (t_EngineOffHand)
    kApproachKept,    // the gun's own hand holds the gun, posed
    kApproachGlove,   // the mod's glove is drawn (left-handed mode): only tells it where to go
};

// bones: the hand as it would be drawn; changed in place. True = changed (the riders have to follow).
bool ApproachGrips(VR* vr, unsigned char* hdr, float (*bones)[3][4], int nBones, float vmScale, bool supportGun,
    ApproachMode mode, const GripApproach::Hand* stock)
{
    namespace G = GripApproach;
    G::State& st = t_Approach;
    const float pistolOut = G::g_PistolOut.load(std::memory_order_relaxed);
    const bool pistolGun = pistolOut < 98.f;   // g_PistolAutoGrip, which works without g_GripApproach too
    if (!bmvr::g_GripApproach && !pistolGun)
    {
        st = G::State{};
        t_ApproachHeldMs = 0;
        return false;
    }
    const LeftHandRig& rig = LeftHandRigOf(hdr, nBones);
    Vector hp, hf, hr, hu;
    QAngle ha;
    if (!rig.ok || !vr || !OffhandPoseInGunFrame(vr, hp, ha))
        return false;
    QAngle::AngleVectors(ha, &hf, &hr, &hu);
    MagPalm::Xf ctrl;
    const Vector ax[3] = { hf, hr, hu };
    for (int c = 0; c < 3; ++c)
    {
        ctrl.r[0][c] = ax[c].x;
        ctrl.r[1][c] = ax[c].y;
        ctrl.r[2][c] = ax[c].z;
    }
    ctrl.t[0] = hp.x;
    ctrl.t[1] = hp.y;
    ctrl.t[2] = hp.z;

    float dt = 0.f;
    const bool newFrame = st.Begin(vr->OverlaySeconds(), dt);
    if (st.gun != hdr)
    {
        st.gun = hdr;
        st.Change();
        st.share = 0.f;
        st.part = G::kNone;
        st.held = false;
        st.away = false;   // (true: no bend at the first grenade's ring, the hand is in its big zone when it is drawn)
    }

    // The hand without this: on the bones, or the glove as its pass last measured it.
    G::Hand own;
    if (mode != kApproachGlove)
    {
        if (!HandFromRig(rig, bones, own))
            return false;
    }
    else
    {
        if (!G::ReadFreeGlove(own.wrist, own.unit))
            return false;
        own = G::OutOf(ctrl, own);
    }

    // What the hand holds.
    const int weapon = MagReload::g_Weapon.load(std::memory_order_relaxed);
    const int magState = weapon == MagReload::kWeaponNone ? MagReload::kLoaded : MagReload::g_State.load(std::memory_order_relaxed);
    const bool lever = weapon == MagReload::kWeaponCrossbow && MagReload::StringDrawn(MagReload::Def(weapon));
    const bool support = supportGun && vr->m_VmClass.twoHand && bmvr::g_VrSupportHandLock
        && !MagReload::g_ScrubActive.load(std::memory_order_relaxed);
    const bool boltGun = bmvr::g_VrClipHandSnap && (weapon == MagReload::kWeaponMp5 || weapon == MagReload::kWeaponGlock);
    const int pinState = MagReload::g_PinState.load(std::memory_order_relaxed);
    G::Part held = G::kNone;
    if (MagReload::g_BoltGrab.load(std::memory_order_relaxed) && (boltGun || lever))
        held = lever ? G::kLever : G::kBolt;
    else if (MagReload::g_MagHold.load(std::memory_order_relaxed) && (magState == MagReload::kLoaded || magState == MagReload::kDry))
        held = G::kMag;
    else if (pinState == MagReload::kPinHeld && PinSnaps())
        held = G::kPin;
    else if (support && vr->TwoHandGripActive())
        held = G::kSupport;
    if (!bmvr::g_GripApproach && held != G::kNone && held != G::kSupport)
    {
        st = G::State{};
        t_ApproachHeldMs = 0;
        return false;
    }

    const G::Part partWas = st.part;
    const float unitsPerCm = (vr->m_VRScale > 1.f ? vr->m_VRScale : 39.37f) * 0.01f;
    G::Way way{ 1.f, 1.f };
    auto leanOf = [&](G::Part p) -> const G::Lean& {
        if (p == G::kPin)
            return G::kLeanPin;
        if (p == G::kBolt && weapon == MagReload::kWeaponGlock)
            return G::kLeanSlide;
        const bool more = p == G::kSupport ? weapon == MagReload::kWeaponShotgun || weapon == MagReload::kWeaponCrossbow || weapon == MagReload::kWeaponMp5
            : p == G::kMag && weapon == MagReload::kWeaponMp5;
        return more ? G::kLeanMore : G::kLean;
    };
    G::Hand hand = own, on;
    int grip = 0;
    if (held != G::kNone)
    {
        const unsigned now = GetTickCount();
        t_ApproachHeldMs = now ? now : 1;
        if (held == G::kPin && !st.held && t_GripSpots.rail)
            t_PinRing.roll = PinRing::RollFor(t_GripSpots.rod, PinFit(), own.wrist);
        if (mode == kApproachFree)
        {
            // The lever's fist as the glove pass sets it, once it has settled.
            MagPalm::Xf knob;
            static thread_local float s_leverT = 0.f;
            if (held != G::kLever || !st.held)
                s_leverT = 0.f;
            else if (t_EngineOffAnchor == EngineOffHand::kXbowKnob && KnobXf(knob) && (s_leverT += dt) > 0.3f)
            {
                t_LeverHand = G::Into(knob, own);
                t_LeverHandSeen = true;
            }
            // Placed here: the glove pass follows a frame later and has its own ways there.
            if (GripOnPart(held, hdr, bones, nBones, vmScale, own, stock, on, grip))
            {
                hand = on;
                if (held == G::kMag && t_EngineOffAnchor == EngineOffHand::kGunMag)
                    hand.wrist = own.wrist;   // it keeps the turn it took the magazine with
            }
        }
        else if (held == G::kBolt && t_SlideGrip.on)
            grip = t_SlideGrip.kind;
        if (!st.held || st.part != held)
            st.Change();
        st.part = held;
        st.grip = grip;
        st.share = 1.f;
        st.closed = false;
        st.fist = 0.f;
        // Toggle grip: the squeeze that lets go leaves the hand at the part; it is let go of all the same.
        st.away = bmvr::g_TwoHandGripToggle && held == G::kSupport && !vr->TwoHandGripResting();
    }
    else
    {
        if (st.held)
            st.Change();   // from the grip to the lean, or to its own place
        if (newFrame)
            st.fist = G::g_Grip.load(std::memory_order_relaxed) > G::kFist ? st.fist + dt : 0.f;
        bool pinned = false;
        float pinShift[3];
        const bool elsewhere = (mode == kApproachFree && t_EngineOffAnchor != EngineOffHand::kController)
            || (EngineOffHand::ReadPin(0, pinned, pinShift, 100) && pinned)
            || magState == MagReload::kInHand || MagReload::PalmOnMag()
            || pinState == MagReload::kPinHeld || pinState == MagReload::kPinPulledInHand
            || vr->HandHoldsProp(!bmvr::g_LeftHanded);
        float want = 0.f;
        if (elsewhere)
        {
            // It has its own place: drawn there.
            if (st.share > 0.f)
                st.Change();
            st.share = 0.f;
            st.part = G::kNone;
        }
        else if (st.fist < G::kFistTime && !vr->IsMenuUp() && !vr->WeaponMenuOpen())
        {
            G::Scores sc;
            const bool need = MagReload::g_NeedRack.load(std::memory_order_relaxed);
            const bool any = need || bmvr::g_ActionGrabAnyTime;
            const bool poses = bmvr::g_VrClipHandPose && bmvr::g_VrStockHandPose && bmvr::g_PhysicalWeapons;
            if (support && stock)
                sc.support = MagReload::g_SupportScore.load(std::memory_order_relaxed);
            // The lever is there to take only while the string is not drawn (Blue Shift: also with no bolt on), as the grab's
            // own rule in VR::UpdateMagReload.
            const bool leverFree = lever && t_GripSpots.leverOk
                && (need || (MagReload::Def(weapon).singleShot && magState == MagReload::kEmpty));
            if (poses && ((boltGun && any) || leverFree))
                sc.bolt = MagReload::g_BoltScore.load(std::memory_order_relaxed);
            if (poses && bmvr::g_ActionGrabAnyTime && t_GripSpots.magOk)
                sc.mag = MagReload::g_MagScore.load(std::memory_order_relaxed);
            if (poses)
                sc.pin = t_GripSpots.ringScore;
            sc.boltNeeded = need || leverFree;
            sc.lever = lever;
            sc.slide = weapon == MagReload::kWeaponGlock;
            sc.pistolOut = pistolOut;
            float score = 9.f;
            const G::Part part = G::Pick(sc, score);
            if (part == G::kNone)
                st.away = false;
            else if (!st.away && (bmvr::g_GripApproach || part == G::kSupport) && GripOnPart(part, hdr, bones, nBones, vmScale, own, stock, on, grip))
            {
                const bool pistolGrip = pistolGun && part == G::kSupport;
                st.closed = pistolGrip && st.part == part && (st.closed ? st.share > 0.5f : st.share > 0.99f);
                want = G::Share(pistolGrip, leanOf(part), score, pistolOut - (st.closed ? G::kPistolKeep : 0.f), own, on, unitsPerCm);
                if (st.closed && want > 0.99f)
                    G::g_PistolOnMs.store((std::max)(1u, static_cast<unsigned>(GetTickCount())), std::memory_order_relaxed);
            }
            if (want > 0.f && part != st.part)
            {
                if (st.share > 0.02f)
                    st.Change();
                st.part = part;
                st.grip = grip;
            }
        }
        if (newFrame)
            st.Go(want, dt, pistolGun && st.part == G::kSupport ? G::kOnTime : G::kLeanTime);
        if (st.share > 0.f && GripOnPart(st.part, hdr, bones, nBones, vmScale, own, stock, on, grip))
        {
            if (grip != st.grip)
            {
                if (st.share > 0.02f)
                    st.Change();
                st.grip = grip;
            }
            way = G::WayFor(pistolGun && st.part == G::kSupport, leanOf(st.part), st.share, own, on, unitsPerCm);
            hand = mode == kApproachGlove ? on : G::Mix(own, on, way);
        }
        else
            st.share = 0.f;
    }
    if (st.held != (held != G::kNone))
    {
        st.held = held != G::kNone;
        static int s_log = 0;
        if (s_log < 60)
        {
            static const char* const kNames[] = { "none", "support grip", "slide / bolt", "lever", "magazine", "pin" };
            ++s_log;
            Game::logMsg("Off hand %s the %s", st.held ? "takes" : "lets go of", kNames[st.held ? st.part : partWas]);
        }
    }

    if (mode == kApproachGlove)
    {
        bool show = held == G::kNone ? st.share > 0.f
            : (held == G::kLever || held == G::kPin) && GripOnPart(held, hdr, bones, nBones, vmScale, own, stock, on, grip);
        if (show)
            hand = held == G::kNone ? hand : on;
        else if (pinState == MagReload::kPinPulledInHand && st.Fading())
        {
            // Back to the controller with the ring, which follows the glove.
            std::memcpy(hand.fingers, ClipHandPose::Get(ClipHandPose::kPinPulled).fingers, sizeof(hand.fingers));
            show = true;
        }
        G::PublishGlove(show ? st.Draw(G::Into(ctrl, hand)) : G::Into(ctrl, hand), show ? way : G::Way{}, GetTickCount());
        return false;
    }
    const bool change = held != G::kNone ? mode == kApproachFree || st.Fading() : st.share > 0.f || st.Fading();
    const G::Hand drawn = G::OutOf(ctrl, st.Draw(G::Into(ctrl, hand)));
    const bool ownPin = t_GripSpots.pins == 3 && t_GripSpots.rodUnit > 0.f;
    if (ownPin && mode == kApproachFree)
        PutPulledPin(&bones[0][0][0], t_GripSpots.pin, PinRing::InHand(drawn.wrist, PinFit(), drawn.unit), t_GripSpots.rodUnit);
    if (!change || (mode == kApproachKept && bmvr::g_LeftHanded))
        return false;
    float (*b[16])[4];
    for (int j = 0; j < 16; ++j)
        b[j] = bones[rig.joint[j]];
    G::ToBones(drawn, b);
    if (t_GripSpots.pins > 0 && !ownPin)
    {
        // The pulled ring comes along.
        float p[3];
        RingInHand(drawn.unit, p);
        const Vector d = XfPoint(drawn.wrist, p) - t_GripSpots.ring;
        for (int k = 0; k < t_GripSpots.pins; ++k)
            for (int r = 0; r < 3; ++r)
                bones[t_GripSpots.pin[k]][r][3] += (&d.x)[r];
    }
    return true;
}
