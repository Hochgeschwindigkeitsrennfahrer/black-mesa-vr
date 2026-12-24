// Host test: g++ -std=c++17 -I src tools/tests/mag_palm_test.cpp -o /tmp/t && /tmp/t
// The Glock magazine pushed home with the palm (src/vr_mag_palm.h): the travel never jumps or runs back, the hand
// opens without a jump, no finger bone changes length, and the fingers are off the magazine before the grip is there.
#include "vr_mag_palm.h"

#include <cstdio>

using namespace MagPalm;

static int g_bad = 0;
static void Check(bool ok, const char* what, float v)
{
    std::printf("%s %-60s %.4f\n", ok ? "ok  " : "FAIL", what, v);
    g_bad += ok ? 0 : 1;
}
static float Dist(const float* a, const float* b)
{
    return std::sqrt((a[3] - b[3]) * (a[3] - b[3]) + (a[7] - b[7]) * (a[7] - b[7]) + (a[11] - b[11]) * (a[11] - b[11]));
}

int main()
{
    // Travel.
    float last = 0.f, maxStep = 0.f, minStep = 1.f, behind = 0.f;
    for (int i = 0; i <= 1000; ++i)
    {
        const float h = i / 1000.f, d = DrawnIn(h);
        if (i)
        {
            maxStep = (std::max)(maxStep, (d - last) * 1000.f);
            minStep = (std::min)(minStep, (d - last) * 1000.f);
        }
        if (h <= kHandHome)
            behind = (std::max)(behind, h - d);
        last = d;
    }
    Check(DrawnIn(0.f) == 0.f && DrawnIn(-1.f) == 0.f, "at the mouth with the hand", DrawnIn(0.f));
    Check(minStep >= 0.f, "never runs back", minStep);
    Check(maxStep < 2.2f, "most it outruns the hand (times)", maxStep);
    Check(behind <= 0.f, "never behind the hand before it is home", behind);
    Check(DrawnIn(1.f) < 1.f, "clicks the last bit home", DrawnIn(1.f));

    // The push: shares of an 11.2 cm travel.
    {
        Push p;
        p.Catch(-1.2f, 5.f);
        Check(p.in == 0.f, "starts at the mouth", p.in);
        p.Move(5.3f, 0.18f);
        const float half = p.in;
        p.Move(5.2f, 0.18f);
        Check(p.in == half, "a small pull back does not move it", p.in);
        Check(!p.Out(5.2f, 12.f), "over a quarter in: 12 cm to the side keeps it in", DrawnIn(p.in));
        Check(!p.Home(), "not home yet", p.in);
        p.Move(5.69f, 0.18f);
        Check(p.Home(), "home after 68 % of the travel", p.in);
        p.Move(4.7f, 0.18f);
        Check(p.in == 0.f && p.Out(4.7f, 0.f), "pulled out below the mouth", p.in);
        p.Catch(-0.95f, 5.f);
        p.Move(4.8f, 0.18f);
        p.Move(5.49f, 0.18f);
        Check(p.Home(), "backed off first: the same push from there", p.in);
    }

    {
        // A trembling hand does not walk it in.
        Push p;
        p.Catch(-1.f, 0.f);
        for (int i = 0; i < 2000; ++i)
            p.Move(0.15f + (i % 2 ? 0.01f : -0.01f), 0.18f);
        Check(p.in < 0.17f, "a trembling hand does not walk it in", p.in);
    }

    // The hand opening: fingers and wrist.
    float prev[15][12], worstStep = 0.f, worstLen = 0.f, worstDet = 0.f;
    for (int i = 0; i <= 200; ++i)
    {
        float rel[15][12];
        std::memcpy(rel, GlockMagPose::kPinch.fingers, sizeof(rel));
        OpenFingers(rel, GlockMagPose::kPush.fingers, FingerShare(i / 200.f));
        for (int j = 0; j < 15; ++j)
        {
            if (i)
                worstStep = (std::max)(worstStep, Dist(rel[j], prev[j]));
            if (j % 3)
                worstLen = (std::max)(worstLen, std::fabs(Dist(rel[j], rel[j - 1])
                    - Dist(GlockMagPose::kPinch.fingers[j], GlockMagPose::kPinch.fingers[j - 1])));
            Xf x;
            FromRows(rel[j], x);
            const Xf id = Mul(x, Inverse(x));
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    worstDet = (std::max)(worstDet, std::fabs(id.r[r][c] - (r == c ? 1.f : 0.f)));
        }
        std::memcpy(prev, rel, sizeof(prev));
    }
    float open[15][12];
    std::memcpy(open, GlockMagPose::kPinch.fingers, sizeof(open));
    OpenFingers(open, GlockMagPose::kPush.fingers, 1.f);
    float end = 0.f;
    for (int j = 0; j < 15; ++j)
        for (int k = 0; k < 12; ++k)
            end = (std::max)(end, std::fabs(open[j][k] - GlockMagPose::kPush.fingers[j][k]));
    Check(end < 0.01f, "ends at the flat palm", end);
    Check(worstStep < 0.12f, "largest finger step in 1/200 of the way (units)", worstStep);
    Check(worstLen < 0.01f, "finger bones keep their length (units)", worstLen);
    Check(worstDet < 0.01f, "joints stay rotations", worstDet);

    Xf a, b;
    FromRows(GlockMagPose::kPinch.object, a);
    FromRows(GlockMagPose::kPush.object, b);
    a = Inverse(a);
    b = Inverse(b);
    Xf was = a;
    float wrist = 0.f, turn = 0.f;
    for (int i = 1; i <= 200; ++i)
    {
        const Xf w = Mix(a, b, WristShare(i / 200.f), kPalm);
        const Xf d = Mul(Inverse(was), w);
        turn = (std::max)(turn, std::acos((std::min)(1.f, 0.5f * (d.r[0][0] + d.r[1][1] + d.r[2][2] - 1.f))) * 57.3f);
        float p[3], q[3];
        Apply(was, kPalm, p);
        Apply(w, kPalm, q);
        wrist = (std::max)(wrist, std::sqrt((p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2])));
        was = w;
    }
    Check(wrist < 0.08f, "largest palm step in 1/200 of the way (units)", wrist);
    Check(turn < 2.f, "largest wrist turn in 1/200 of the way (deg)", turn);
    const Xf full = Mix(a, b, 1.f, kPalm);
    Check(std::fabs(full.t[0] - b.t[0]) + std::fabs(full.t[1] - b.t[1]) + std::fabs(full.t[2] - b.t[2]) < 0.01f,
        "wrist ends under the base", full.t[0] - b.t[0]);
    // The grip reaches the fingertips (2.4 of 6.5 units up the magazine) at this share of the travel.
    Check(FingerShare(OpenFor(1.f - 2.4f / 6.5f)) > 0.8f, "fingers open when the grip gets to them",
        FingerShare(OpenFor(1.f - 2.4f / 6.5f)));
    Check(OpenFor(kCatchIn) >= 1.f, "flat palm at the catch", OpenFor(kCatchIn));
    return g_bad;
}
