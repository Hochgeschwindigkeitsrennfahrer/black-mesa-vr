// Host test for src/vr_hand_way.h: g++ -std=c++17 -I src tools/tests/hand_way_test.cpp -o /tmp/t && /tmp/t
#include "vr_hand_way.h"
#include <cstdio>
#include <cmath>

static int g_Bad = 0;
static void Check(bool ok, const char* what) { if (!ok) { ++g_Bad; std::printf("FAILED: %s\n", what); } }

int main()
{
    constexpr double dt = 1.0 / 66.0;
    double t = 10.0;
    int way = 0;
    auto turn = [&](bmvr::HandWay& w, float degPerS, double secs) {
        for (double e = t + secs; t < e; t += dt)
            way = w.Step(degPerS * static_cast<float>(dt), t);
    };
    {
        bmvr::HandWay w(false);
        turn(w, 0.f, 1.0);    Check(way == 0, "wheel: gripped only, stands");
        turn(w, 60.f, 0.5);   Check(way == 1, "wheel: turned, goes forward");
        turn(w, 0.f, 0.2);    Check(way == 1, "wheel: short pause goes on");
        turn(w, 0.f, 0.3);    Check(way == 0, "wheel: hand still, stops");
        turn(w, -60.f, 0.3);  Check(way == -1, "wheel: other way, goes back");
        turn(w, 60.f, 0.2);   Check(way == 1, "wheel: turned round without a stop");
        turn(w, 10.f, 2.0);   Check(way == 1, "wheel: slow turn keeps going");
    }
    {
        bmvr::HandWay w(true);
        turn(w, 40.f, 0.3);   Check(way == 1, "lever: pushed");
        turn(w, 0.f, 30.0);   Check(way == 1, "lever: held still goes on");
        for (int i = 0; i < 400; ++i) { way = w.Step(i % 2 ? 2.f : -2.f, t); t += dt; }
        Check(way == 1, "lever: shaky hand does not reverse");
        turn(w, -40.f, 0.3);  Check(way == -1, "lever: pulled back reverses");
        turn(w, 0.f, 5.0);    Check(way == -1, "lever: goes on back");
    }
    {
        // Tracking noise alone never starts it.
        bmvr::HandWay w(false);
        bool moved = false;
        for (int i = 0; i < 6000; ++i) { moved |= w.Step(std::sin(i * 0.9f) * 0.8f, t) != 0; t += dt; }
        Check(!moved, "noise does not start it");
    }
    std::printf(g_Bad ? "%d failed\n" : "hand_way_test: all ok\n", g_Bad);
    return g_Bad != 0;
}
