// Host test: g++ -std=c++17 -I src tools/tests/grip_approach_test.cpp -o /tmp/t && /tmp/t
// The off hand going onto a gun part (src/vr_grip_approach.h): bones in = bones out, the hand on the part is exactly the
// part's, no jump on the way in or out, on a grab, a release, or another part, and both eyes get the same hand.
#include "vr_grip_approach.h"
#include "vr_pin_ring.h"
#include "vr_tripmine_hold.h"

#include <cstdio>

using namespace GripApproach;

static int g_bad = 0;
static void Check(bool ok, const char* what, float v)
{
    std::printf("%s %-64s %.4f\n", ok ? "ok  " : "FAIL", what, v);
    g_bad += ok ? 0 : 1;
}
static MagPalm::Xf Turn(float deg, int axis, float x, float y, float z)
{
    MagPalm::Xf o;
    const float c = std::cos(deg / 57.29578f), s = std::sin(deg / 57.29578f);
    const int a = (axis + 1) % 3, b = (axis + 2) % 3;
    o.r[a][a] = c; o.r[a][b] = -s; o.r[b][a] = s; o.r[b][b] = c;
    o.t[0] = x; o.t[1] = y; o.t[2] = z;
    return o;
}
static Hand Make(float bend, const MagPalm::Xf& wrist, float unit)
{
    Hand h;
    h.wrist = wrist;
    h.unit = unit;
    for (int f = 0; f < 5; ++f)
    {
        MagPalm::Xf p = Turn(bend, 1, 4.f, f * 0.8f - 2.f, 0.f);
        for (int g = 0; g < 3; ++g)
        {
            if (g)
                p = MagPalm::Mul(p, Turn(bend, 1, 1.3f, 0.f, 0.f));
            MagPalm::ToRows(p, h.fingers[f * 3 + g]);
        }
    }
    return h;
}
// The furthest any joint is from the same joint of the other hand.
static float Gap(const Hand& a, const Hand& b)
{
    float m = 0.f;
    for (int j = 0; j < 15; ++j)
    {
        float pa[3], pb[3], d = 0.f;
        const float la[3] = { a.fingers[j][3] * a.unit, a.fingers[j][7] * a.unit, a.fingers[j][11] * a.unit };
        const float lb[3] = { b.fingers[j][3] * b.unit, b.fingers[j][7] * b.unit, b.fingers[j][11] * b.unit };
        MagPalm::Apply(a.wrist, la, pa);
        MagPalm::Apply(b.wrist, lb, pb);
        for (int i = 0; i < 3; ++i)
            d += (pa[i] - pb[i]) * (pa[i] - pb[i]);
        m = (std::max)(m, std::sqrt(d));
    }
    return m;
}

// The grenade's pin (src/vr_pin_ring.h) and the hand on the tripmine (src/vr_tripmine_hold.h).
static void PinAndMine()
{
    const float u = 0.68f;
    for (const PinRing::Fit* fit : { &PinRing::kBlackMesa, &PinRing::kBlueShift })
    {
        const MagPalm::Xf rod = MagPalm::Mul(Turn(33.f, 0, 3.f, -7.f, 40.f), Turn(-71.f, 2, 0.f, 0.f, 0.f));
        const float grab[3] = { 1.f, -6.f, 2.f }, side[3] = { 3.f, -6.f, 1.f }, back[3] = { 1.f, -4.f, 2.f }, half[3] = { 2.f, -6.8f, 1.f }, out[3] = { 1.f, -7.5f, 2.f };
        Check(PinRing::Slide(side, grab) == 0.f && PinRing::Pull(side, grab) == 0.f, "pin: sideways moves nothing", PinRing::Pull(side, grab));
        Check(PinRing::Slide(back, grab) == 0.f, "pin: pushed in further, stays", PinRing::Slide(back, grab));
        Check(std::fabs(PinRing::Slide(half, grab) - 0.8f * PinRing::kGive) < 1e-4f && PinRing::Pull(half, grab) < 0.99f, "pin: moves by the way along the rod", PinRing::Slide(half, grab));
        Check(PinRing::Slide(out, grab) == PinRing::kOut && PinRing::Pull(out, grab) >= 0.999f, "pin: held on the rod no further than it is out", PinRing::Slide(out, grab));
        const MagPalm::Xf slid = PinRing::Slid(rod, 1.2f, u);
        const MagPalm::Xf ring = PinRing::OnRod(slid, *fit, 0.7f, u), hand = PinRing::HandOn(ring, *fit, u);
        const MagPalm::Xf again = PinRing::InHand(hand, *fit, u), rodAgain = PinRing::RodOf(ring, *fit, u);
        float d = 0.f, r = 0.f;
        for (int i = 0; i < 3; ++i)
        {
            d += std::fabs(again.t[i] - ring.t[i]);
            r += std::fabs(rodAgain.t[i] - slid.t[i]);
        }
        Check(d < 1e-3f, "pin: the ring is on the finger of the hand put on it", d);
        Check(r < 1e-3f, "pin: the rod stays on the ring", r);
        const float roll = PinRing::RollFor(slid, *fit, hand);
        Check(std::fabs(roll - 0.7f) < 1e-3f, "pin: turned to how the hand is held", roll);
        const MagPalm::Xf held = MagPalm::Mul(hand, MagPalm::Mul(Turn(24.f, 0, 0.f, 0.f, 0.f), Turn(15.f, 1, 0.f, 0.f, 0.f)));
        const float best = TurnDeg(held, PinRing::HandOn(PinRing::OnRod(slid, *fit, PinRing::RollFor(slid, *fit, held), u), *fit, u));
        float least = 999.f;
        for (int a = 0; a < 360; ++a)
            least = (std::min)(least, TurnDeg(held, PinRing::HandOn(PinRing::OnRod(slid, *fit, a / 57.29578f, u), *fit, u)));
        Check(best < least + 0.1f, "pin: no other way round is nearer, degrees", best);
    }
    float w[3][4], th[3][3][4], m[3][4];
    const MagPalm::Xf wrist = Turn(50.f, 1, 4.f, 5.f, 6.f);
    MagPalm::Xf clip, joint = wrist;
    MagPalm::FromRows(TripmineHold::kClip, clip);
    MagPalm::ToRows(wrist, &w[0][0]);
    MagPalm::ToRows(MagPalm::Mul(wrist, clip), &m[0][0]);
    for (auto& j : th)
        MagPalm::ToRows(joint = MagPalm::Mul(joint, Turn(12.f, 2, 1.5f, 0.f, 0.f)), &j[0][0]);
    float (*const thumb[3])[4] = { th[0], th[1], th[2] };
    const float base = th[0][0][3], tip = th[2][0][3], mine = m[0][3];
    const bool did = TripmineHold::Ease(w, thumb, m);
    Check(did && th[0][0][3] == base && th[2][0][3] != tip && m[0][3] != mine, "tripmine: thumb turned at its joints, mine moved", m[0][3] - mine);
    const float moved = m[0][3];
    Check(!TripmineHold::Ease(w, thumb, m) && m[0][3] == moved, "tripmine: another hold is left alone", m[0][3] - moved);
}

int main()
{
    const Hand freeHand = Make(8.f, Turn(20.f, 2, 0.f, 0.f, 0.f), 0.9f);
    const Hand part = Make(45.f, Turn(-35.f, 0, 2.f, 1.f, -1.f), 0.8f);
    {
        float store[16][3][4]{};
        float (*w[16])[4];
        const float (*r[16])[4];
        for (int j = 0; j < 16; ++j)
            r[j] = w[j] = store[j];
        Hand back;
        ToBones(part, w);
        Check(FromBones(r, back), "bones read back", 1.f);
        Check(Gap(part, back) < 1e-3f, "hand -> bones -> hand", Gap(part, back));
    }
    {
        const MagPalm::Xf c = Turn(77.f, 1, 5.f, -3.f, 8.f);
        const Hand b = OutOf(c, Into(c, part));
        Check(Gap(part, b) < 1e-3f, "into a frame and back", Gap(part, b));
        const float o[12] = { 1, 0, 0, 3, 0, 1, 0, 0, 0, 0, 1, -1 }, bone[12] = { 2, 0, 0, 10, 0, 2, 0, 0, 0, 0, 2, 0 };
        Hand on;
        OnObject(bone, o, part.fingers, on);
        Check(std::fabs(on.wrist.t[0] - 4.f) < 1e-3f && std::fabs(on.wrist.t[2] - 2.f) < 1e-3f, "pose on a scaled object", on.wrist.t[0]);
    }
    // In, held, out: 90 frames a second.
    State st;
    Hand last;
    float t = 1.f, jump = 0.f, atHold = 1.f, atEnd = 1.f, eye = 0.f, halfway = 0.f;
    for (int i = 0; i < 270; ++i)
    {
        t += 1.f / 90.f;
        const float d = i < 90 ? 8.f - i / 10.f : i < 180 ? -1.f : -1.f + (i - 180) / 10.f;   // cm outside the pistol grip's zone
        const bool held = i >= 100 && i < 180;
        Hand shown[2];
        for (int e = 0; e < 2; ++e)
        {
            float dt;
            if (st.Begin(t, dt))
                st.Go(held ? 1.f : Share(true, kLean, 9.f, d, freeHand, part, 0.39f), dt);
            if (held != st.held)
            {
                st.Change();
                st.held = held;
                if (held)
                    st.share = 1.f;
            }
            shown[e] = st.Draw(held ? part : Mix(freeHand, part, st.share));
        }
        eye = (std::max)(eye, Gap(shown[0], shown[1]));
        if (i)
            jump = (std::max)(jump, Gap(last, shown[0]));
        last = shown[0];
        if (i == 70)
            halfway = st.share;
        if (i == 150)
            atHold = Gap(last, part);
        if (i == 269)
            atEnd = Gap(last, freeHand);
    }
    Check(eye < 1e-4f, "both eyes the same hand", eye);
    Check(jump < 0.2f * Gap(freeHand, part), "largest step in a frame, share of the way", jump / Gap(freeHand, part));
    Check(halfway > 0.02f && halfway < 0.98f, "part way on when near", halfway);
    Check(atHold < 1e-3f, "held: exactly on the part", atHold);
    Check(atEnd < 1e-3f, "gone: exactly the free hand", atEnd);
    // Far away or turned round: not pulled.
    Hand far = part;
    far.wrist.t[0] += 40.f * 0.39f;
    Check(Share(true, kLean, 0.f, -1.f, far, part, 0.39f) == 0.f, "40 cm away: not pulled", 0.f);
    Hand round = part;
    round.wrist = MagPalm::Mul(part.wrist, Turn(170.f, 0, 0.f, 0.f, 0.f));
    Check(Share(true, kLean, 0.f, -1.f, round, part, 0.39f) == 0.f, "turned round: not pulled", 0.f);
    // Other parts: a lean.
    Hand away = part;
    away.wrist = MagPalm::Mul(part.wrist, Turn(80.f, 0, 20.f * 0.39f, 0.f, 0.f));
    const Hand lean = Mix(away, part, WayFor(false, kLean, Share(false, kLean, 0.f, 99.f, away, part, 0.39f), away, part, 0.39f));
    Check(ApartCm(away, lean, 0.39f) > 0.3f && ApartCm(away, lean, 0.39f) < kLeanCm + 0.1f, "lean: moved, cm", ApartCm(away, lean, 0.39f));
    Check(TurnDeg(away.wrist, lean.wrist) < kLeanDeg + 0.1f, "lean: turned, degrees", TurnDeg(away.wrist, lean.wrist));
    Check(Share(false, kLean, kLean.start, 99.f, away, part, 0.39f) == 0.f, "no lean outside the grab zone", kLean.start);
    Check(kPistolKeep < kPistolGrab, "a hand fully on the pistol grip is one a squeeze takes", kPistolGrab);
    // Which part.
    float sc;
    Scores s;
    Check(Pick(s, sc) == kNone, "nothing near", sc);
    s.support = 1.6f;
    s.pistolOut = 2.f;
    Check(Pick(s, sc) == kSupport, "pistol grip from outside its zone", sc);
    s.bolt = 1.3f;
    Check(Pick(s, sc) == kNone, "not from outside when the slide is nearer", sc);
    s.pistolOut = 99.f;
    s = Scores{};
    s.slide = true;
    s.bolt = 1.2f;
    s.support = 2.5f;
    Check(Pick(s, sc) == kBolt, "over the slide, a little outside its zone", sc);
    s = Scores{};
    s.support = 0.5f;
    s.bolt = 0.4f;
    Check(Pick(s, sc) == kSupport, "support grip before a bolt that is not needed", sc);
    s.boltNeeded = true;
    Check(Pick(s, sc) == kBolt, "the bolt when the gun waits for it", sc);
    s.boltNeeded = false;
    s.mag = 0.2f;
    Check(Pick(s, sc) == kMag, "the magazine when nearest", sc);
    PinAndMine();
    std::printf("%s\n", g_bad ? "FAILED" : "all ok");
    return g_bad ? 1 : 0;
}
