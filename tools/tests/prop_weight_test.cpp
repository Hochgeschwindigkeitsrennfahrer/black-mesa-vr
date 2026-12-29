// Prop weight, by itself (no game): the weight table and the weighted hold (src/vr_prop_weight.cpp).
//   g++ -std=c++17 -O2 -Isrc tools/tests/prop_weight_test.cpp src/vr_prop_weight.cpp -o /tmp/pwt && /tmp/pwt [LIST]
// LIST: lines "model kg XxYxZ ..." (a prop list with the game's masses) prints what each one is taken for.
#include "vr_prop_weight.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace PropWeight;
using namespace FingerFit;

static int g_Bad = 0;
static void Check(bool ok, const char* what, float v)
{
    std::printf("%-62s %8.2f %s\n", what, v, ok ? "ok" : "BAD");
    g_Bad += ok ? 0 : 1;
}
static float Deg(const M34& a, const M34& b)
{
    float tr = 0.f;
    for (int i = 0; i < 3; ++i)
        for (int r = 0; r < 3; ++r)
            tr += a.m[r][i] * b.m[r][i];
    return std::acos(std::fmax(-1.f, std::fmin(1.f, (tr - 1.f) * 0.5f))) * 57.29578f;
}
static Load Of(float kg, V3 centre, V3 size, float apart = 0.f) { Load l; l.kg = kg; l.centre = centre; l.size = size; l.apart = apart; return l; }
static M34 Turn(V3 axis, float a, V3 p)
{
    const V3 k = Unit(axis), e[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    M34 m;
    for (int i = 0; i < 3; ++i)
    {
        const V3 r = e[i] * std::cos(a) + Cross(k, e[i]) * std::sin(a) + k * (Dot(k, e[i]) * (1.f - std::cos(a)));
        m.m[0][i] = r.x;
        m.m[1][i] = r.y;
        m.m[2][i] = r.z;
    }
    m.Move(p);
    return m;
}
static M34 Place(V3 p) { M34 m; m.Move(p); return m; }

struct Run { float off = 0.f, behind = 0.f, over = 0.f, settle = 0.f, tilt = 0.f, end = 0.f; };
// A hand that goes `way` in `sec` (smoothly) and then stays for a second.
static Run Go(const Load& l, V3 way, float sec, float dt, bool rest = true)
{
    Swing s;
    M34 at = Place({});
    s.Reset(at);
    if (rest)
        for (float t = 0.f; t < 2.f; t += dt)
            at = s.Step(Place({}), l, dt);
    const V3 sag = at.Origin();
    Run r;
    r.tilt = Deg(at, Place({}));
    for (float t = dt; t < sec + 1.f; t += dt)
    {
        const float k = std::fmin(t / sec, 1.f), e = k * k * (3.f - 2.f * k);
        at = s.Step(Place(way * e), l, dt);
        const V3 d = at.Origin() - way * e - sag;
        r.off = std::fmax(r.off, Len(d));
        r.behind = std::fmax(r.behind, -Dot(d, Unit(way)));
        if (k >= 1.f)
        {
            r.over = std::fmax(r.over, Dot(d, Unit(way)));
            if (Len(d) > 0.25f)
                r.settle = t - sec;
        }
        r.end = Len(d);
    }
    return r;
}

int main(int argc, char** argv)
{
    if (argc > 1)
    {
        std::FILE* f = std::fopen(argv[1], "r");
        char m[200];
        float kg, x, y, z;
        for (char line[400]; f && std::fgets(line, sizeof(line), f);)
            if (std::sscanf(line, "%199s %f %fx%fx%f", m, &kg, &x, &y, &z) == 5)
            {
                const What w = PropWeight::Of(m, kg, { x, y, z });
                std::printf("%s %g>%.3g%s%s; ", m, kg, w.kg, w.named ? "" : "~", w.hands == 2 ? " BOTH" : "");
            }
        std::printf("\n");
        if (f)
            std::fclose(f);
        return 0;
    }
    auto kg = [](const char* m, float d, V3 s) { return PropWeight::Of(m, d, s); };
    Check(kg("models/props_junk/taco.mdl", 30.f, { 2, 6, 4 }).kg < 0.5f, "taco, 30 kg in the game", kg("taco.mdl", 30.f, { 2, 6, 4 }).kg);
    Check(kg("models/props_blackmesa/barrel01.mdl", 30.f, { 30, 30, 46 }).hands == 2, "barrel: both hands", 2.f);
    Check(kg("models/props_generic/crate_48x48.mdl", 20.f, { 49, 49, 48 }).hands == 2, "large crate: both hands", 2.f);
    Check(kg("models/props_generic/bm_supplycrate01.mdl", 20.f, { 47, 45, 27 }).hands == 1, "supply crate: one hand", 1.f);
    Check(CanCarry("models/props_c17/chair_office01a.mdl", 50.f, 35.f), "office chair, 50 kg in the game: the table's weight counts", 50.f);
    Check(!CanCarry("models/props_x/unknown_thing.mdl", 50.f, 35.f), "not in the table, 50 kg: the game's limit counts", 50.f);
    Check(CanCarry("models/props_x/unknown_thing.mdl", 30.f, 35.f), "not in the table, 30 kg: carried", 30.f);
    Check(!CanCarry("models/props_c17/chair_office01a.mdl", 5000.f, 35.f), "in the table, but the map made it a wall", 5000.f);
    Check(CanCarry("models/NPCs/sentry_ground.mdl", 50.f, 35.f) && kg("models/NPCs/sentry_ground.mdl", 50.f, { 37, 40, 59 }).hands == 2,
        "ground turret, 50 kg in the game: carried, both hands", 50.f);
    Check(!CanCarry("models/props_marines/sentry_undeployed.mdl", 40.f, 35.f), "folded turret, a prop of 40 kg: the game's limit counts", 40.f);
    Check(!CanCarry("models/props_canteen/soda_machine.mdl", 600.f, 35.f), "soda machine: stays where it is", 600.f);
    Check(!CanCarry("models/props_lab/reciever_cart.mdl", 300.f, 35.f), "receiver cart, 300 kg: stays, its receivers are carried", 300.f);
    Check(CanCarry("models/props_lab/reciever01b.mdl", 50.f, 35.f), "a receiver by itself: carried", 50.f);
    Check(kg("models/props_vehicles/tire001b_truck.mdl", 75.f, { 13, 50, 50 }).hands == 2, "truck tyre: both hands", 75.f);
    Check(kg("models/props_vehicles/tire001c_car.mdl", 20.f, { 9, 27, 27 }).hands == 1, "car tyre: one hand", 20.f);
    Check(CanCarry("models/props_lab/monitor01b.mdl", 65.f, 35.f) && kg("models/props_lab/monitor01b.mdl", 65.f, { 13, 15, 13 }).hands == 2,
        "small monitor, 65 kg in the game: carried, both hands", 65.f);
    Check(kg("models/props_junk/cardboardbox04.mdl", 3.f, { 25, 19, 12 }).hands == 2, "large cardboard box: both hands", 2.f);
    Check(kg("models/props_junk/cardboardbox01b.mdl", 1.f, { 14, 10, 11 }).hands == 1, "small cardboard box: one hand", 1.f);
    for (const float d : { 11.95f, 15.f })   // its first body, all of it
        Check(kg("models/xenians/headcrab.mdl", d, { 28.4f, 17.9f, 16.6f }).hands == 1, "dead headcrab: one hand", d);
    Check(kg("models/xenians/bebcrab.mdl", 5.f, { 22.3f, 22.1f, 12.8f }).hands == 1, "dead baby headcrab: one hand", 5.f);
    Check(kg("models/xenians/houndeye.mdl", 30.f, { 58.4f, 35.7f, 47.8f }).hands == 2, "dead houndeye: both hands", 30.f);
    Check(kg("models/props_junk/popcan01a.mdl", 1.f, { 4, 4, 7 }).kg < 0.5f, "can", kg("popcan01a", 1.f, { 4, 4, 7 }).kg);
    Check(std::fabs(kg("some/new_thing.mdl", 7.f, { 14, 14, 14 }).kg - 7.f) < 0.01f, "unknown prop keeps the mass the game gives it", 7.f);
    Check(kg("models/weapons/w_mp5.mdl", 20.f, { 31, 20, 5 }).hands == 1 && kg("models/weapons/w_mp5.mdl", 20.f, { 31, 20, 5 }).kg < 5.f, "a soldier's MP5, 20 kg in the game: one hand", 1.f);
    Check(kg("models/weapons/w_addon_gun.mdl", 20.f, { 31, 20, 5 }).hands == 1, "an unknown weapon: one hand", 1.f);
    Check(kg("some/new_thing.mdl", 1.f, { 14, 14, 14 }).kg > 2.f, "unknown prop with the default of 1 kg: by its size", kg("x", 1.f, { 14, 14, 14 }).kg);

    for (const float dt : { 1.f / 144.f, 1.f / 90.f, 1.f / 45.f, 1.f / 25.f })
    {
        char what[100];
        const Run can = Go(::Of(0.35f, { 0, 1.5f, 0 }, { 4, 4, 7 }), { 30, 0, 0 }, 0.4f, dt);
        const Run box = Go(::Of(9.f, { 0, 0, -6 }, { 20, 14, 14 }), { 30, 0, 0 }, 0.4f, dt);
        const Run plank = Go(::Of(8.f, { 0, -25, 0 }, { 3, 65, 9 }), { 0, 0, 20 }, 0.5f, dt);
        const Run barrel = Go(::Of(18.f, { 0, 0, 0 }, { 30, 30, 46 }, 30.f), { 30, 0, 0 }, 0.6f, dt);
        std::snprintf(what, sizeof(what), "%3.0f fps: can, a quick move: behind the hand (u)", 1.f / dt);
        Check(can.off < 1.2f, what, can.off);
        std::snprintf(what, sizeof(what), "%3.0f fps: 9 kg, a quick move: behind the hand (u)", 1.f / dt);
        Check(box.off > 1.5f && box.off < 9.1f, what, box.off);
        std::snprintf(what, sizeof(what), "%3.0f fps: 9 kg: back on the hand after (s)", 1.f / dt);
        Check(box.settle < 0.6f, what, box.settle);
        std::snprintf(what, sizeof(what), "%3.0f fps: plank held at one end: hangs by (deg)", 1.f / dt);
        Check(plank.tilt > 3.f && plank.tilt < 9.f, what, plank.tilt);   // more and it falls over the top as the wrist turns (below)
        std::snprintf(what, sizeof(what), "%3.0f fps: barrel in two hands: behind them (u)", 1.f / dt);
        Check(barrel.off > 0.8f && barrel.off < 9.1f && barrel.end < 0.3f, what, barrel.off);
    }
    // Turned all round at a steady 60 deg/s by a hand that also goes up and down 5 cm: it comes along steadily, no standing
    // still and falling over (user 2026-12-29: "cliffs", crate parts more than a battery).
    for (const Load& l : { ::Of(1.2f, { 8, 0, 0 }, { 7, 7, 13 }), ::Of(2.f, { 14, 0, 0 }, { 4, 20, 36 }), ::Of(5.f, { 14, 0, 0 }, { 8, 20, 30 }) })
    {
        const float dt = 1.f / 90.f;
        Swing s;
        M34 turn = Place({});
        s.Reset(turn);
        float slow = 1e9f, fast = 0.f, off = 0.f;
        for (int i = 0; i < 1080; ++i)
        {
            turn = PropWeight::Turned(turn, { 0.f, dt * 60.f / 57.2958f, 0.f });
            turn.m[2][3] = 1.97f * std::sin(i * dt * 6.2832f);
            const M34 was = s.Now(), at = s.Step(turn, l, dt);
            if (i < 180)
                continue;
            slow = std::fmin(slow, Deg(at, was) / dt);
            fast = std::fmax(fast, Deg(at, was) / dt);
            off = std::fmax(off, Deg(at, turn));
        }
        char what[100];
        std::snprintf(what, sizeof(what), "%.1f kg turned at 60 deg/s: slowest (deg/s)", l.kg);
        Check(slow > 45.f, what, slow);
        std::snprintf(what, sizeof(what), "%.1f kg turned at 60 deg/s: fastest (deg/s)", l.kg);
        Check(fast < 75.f, what, fast);
        std::snprintf(what, sizeof(what), "%.1f kg turned at 60 deg/s: off the hand (deg)", l.kg);
        Check(off < 10.f, what, off);
    }
    {
        const Load l = ::Of(10.f, { 0, 0, 0 }, { 12, 12, 12 });
        const Run up = Go(l, { 0, 0, 20 }, 0.3f, 0.011f), down = Go(l, { 0, 0, -20 }, 0.3f, 0.011f);
        Check(up.behind > down.behind + 0.5f, "10 kg goes up slower than down: behind by, up (u)", up.behind);
        std::printf("%-62s %8.2f\n", "   ... down (u)", down.behind);
    }
    {
        // A tracking jump, a hitch: it is where the hand is.
        Swing s;
        const Load l = ::Of(10.f, {}, { 12, 12, 12 });
        s.Reset(Place({}));
        Check(Len(s.Step(Place({ 90, 0, 0 }), l, 0.011f).Origin() - V3{ 90, 0, 0 }) < 0.01f, "a jump of the tracking is not a swing", 0.f);
    }
    {
        // Two hands: starts where it is, both up = straight up, one up = it tips, turned by both wrists.
        const M34 prop = Turn({ 0.3f, -0.8f, 0.5f }, 0.7f, { 5, 6, 7 });
        const M34 hand[2] = { Turn({ 1, 0, 0 }, 0.4f, { 5, 20, 9 }), Turn({ 0, 1, 1 }, -1.1f, { 3, -10, 8 }) };
        Pair p;
        p.Begin(prop, hand);
        const M34 same = p.Prop(hand);
        Check(Len(same.Origin() - prop.Origin()) + Deg(same, prop) < 0.05f, "two hands: stays where it was at the start", Len(same.Origin() - prop.Origin()) + Deg(same, prop));
        M34 up[2] = { hand[0], hand[1] };
        up[0].Move({ 0, 0, 12 });
        up[1].Move({ 0, 0, 12 });
        const M34 u = p.Prop(up);
        Check(std::fabs(u.Origin().z - prop.Origin().z - 12.f) + Deg(u, prop) < 0.05f, "both hands up 12: up by", u.Origin().z - prop.Origin().z);
        M34 tip[2] = { hand[0], hand[1] };
        tip[0].Move({ 0, 0, 12 });
        const float d = Deg(p.Prop(tip), prop), want = std::atan2(12.f, 30.f) * 57.3f;
        Check(std::fabs(d - want) < 3.f, "one hand up 12 of 30 apart: it tips by (deg)", d);
        Check(std::fabs(p.Apart(tip)) < 3.f, "... the hands further apart by (u)", p.Apart(tip));
    }
    {
        // Back from both hands to one: goes on from where it is, no jump, and ends up in the hand.
        const Load l = ::Of(6.f, { 8, 0, 0 }, { 25, 29, 46 });
        Swing both, one;
        const M34 at = Turn({ 0, 0, 1 }, 1.1f, { 12, 5, 0 }), hand = Place({});
        both.Reset(at);
        one.GoOn(at, hand, both);
        M34 was = at;
        float jump = 0.f, turn = 0.f;
        for (int i = 0; i < 270; ++i)
        {
            const M34 is = one.Step(hand, l, 0.011f);
            jump = std::max(jump, Len(is.Origin() - was.Origin()));
            turn = std::max(turn, Deg(is, was));
            was = is;
        }
        Check(jump < 2.f, "second hand off: most it moves in a frame (u)", jump);
        Check(turn < 9.f, "... and turns (deg)", turn);
        Check(Len(was.Origin()) < 3.f, "... and hangs this far off the hand at the end (u)", Len(was.Origin()));
        Check(RoomForTwo("models/x/stackingchair01.mdl", { 25, 29, 46 }) && RoomForTwo("m.mdl", { 12, 19, 25 }) && RoomForTwo("m.mdl", { 98, 1, 7 })
            && !RoomForTwo("m.mdl", { 4, 7, 4 }) && !RoomForTwo("m.mdl", { 5, 5, 16.5f }) && !RoomForTwo("*17", { 30, 30, 30 }) && !RoomForTwo(nullptr, { 30, 30, 30 }),
            "a chair, a box and a plank take two hands; a can, a bottle and a power plug do not", 0.f);
    }
    {
        // One hand on a barrel on the floor: a pull, never more than half its weight up.
        const float kg = 30.f, dt = 0.015f;
        const V3 j = Pull({}, { 0, 0, 60 }, { 15, 0, 40 }, {}, { 0, 0, 23 }, { 30, 30, 46 }, kg, 18.f, 0.5f, dt);
        Check(j.z > 0.f && j.z <= 0.5f * kg * kGravity * dt + 0.01f, "one hand pulls a barrel up with (of its weight)", j.z / (kg * kGravity * dt));
        const float barrel = TipHeight({}, { 30, 30, 46 }, { 1, 0, 0 });
        Check(barrel > 30.f && barrel < 38.f, "a barrel topples when pulled from this high up (of 46)", barrel);
        Check(std::fabs(TipHeight({}, { 30, 30, 46 }, { 1, 1, 0 }) - barrel) < 0.01f, "... whichever way it is turned", barrel);
        Check(TipHeight({}, { 23.f, 20.4f, 20.2f }, { 0, 1, 0 }) > 20.2f, "a desktop monitor only slides (its height 20.2)", TipHeight({}, { 23.f, 20.4f, 20.2f }, { 0, 1, 0 }));
        Check(TipHeight(Turn({ 0, 1, 0 }, 1.5708f, {}), { 30, 30, 46 }, { 1, 0, 0 }) > 30.f, "a barrel that lies slides along its length", TipHeight(Turn({ 0, 1, 0 }, 1.5708f, {}), { 30, 30, 46 }, { 1, 0, 0 }));
        // Hanging on it as a step by step run: comes to the hand, does not swing up.
        V3 at{ 0, 0, 0 }, vel;
        float most = 0.f;
        for (int i = 0; i < 200; ++i)
        {
            const V3 push = Pull({}, { 10, 0, 0 }, at, vel, at, { 30, 30, 46 }, kg, 18.f, 0.5f, dt);
            vel = vel + V3{ push.x / kg, 0, 0 };
            const float drag = 0.5f * kGravity * dt;   // the floor
            vel.x = std::fabs(vel.x) > drag ? vel.x - std::copysign(drag, vel.x) : 0.f;
            at = at + vel * dt;
            most = std::fmax(most, at.x);
        }
        Check(at.x > 8.5f && most < 10.8f, "dragged 10 along the floor: gets to", at.x);
    }
    {
        // Held at its side with a hand that trembles: it comes to rest there, it does not turn back and forth. The physics
        // run at 66 Hz, the pushes come at 90 (they add up until the next step). A round barrel, free to slide.
        const float kg = 30.f, frame = 1.f / 90.f, step = 1.f / 66.f, spinInertia = kg * 15.f * 15.f * 0.5f;
        V3 centre{ 0, 0, 0 }, vel, add;
        float yaw = 0.f, spin = 0.f, addSpin = 0.f, next = 0.f, most = 0.f, off = 0.f;
        for (int i = 0; i < 270; ++i)
        {
            const float t = i * frame;
            for (; next <= t; next += step)
            {
                vel = vel + add * (1.f / kg);
                spin += addSpin / spinInertia;
                add = {};
                addSpin = 0.f;
                centre = centre + vel * step;
                yaw += spin * step;
            }
            M34 prop;
            prop.m[0][0] = prop.m[1][1] = std::cos(yaw);
            prop.m[1][0] = std::sin(yaw);
            prop.m[0][1] = -prop.m[1][0];
            prop.Move(centre);
            const V3 grip = prop.Point({ 15, 0, 0 }), r = grip - centre;
            const V3 hand{ 17.f + 0.05f * std::sin(57 * t), 5.f + 0.05f * std::sin(63 * t), 0.f };
            const V3 push = Pull(prop, hand, grip, vel + V3{ -spin * r.y, spin * r.x, 0 }, centre, { 30, 30, 46 }, kg, 18.f, 0.5f, frame);
            add = add + V3{ push.x, push.y, 0 };
            addSpin += r.x * push.y - r.y * push.x;
            if (i > 135)
            {
                most = std::fmax(most, std::fabs(spin) * 57.3f);
                off = std::fmax(off, Len(hand - grip));
            }
        }
        const float tremble = 63.f * 0.05f / 15.f * 57.3f;   // the hand alone (the push of before made it 1.8 times that)
        Check(most < 1.3f * tremble, "a barrel held at its side turns no more than the hand trembles (times)", most / tremble);
        Check(off < 0.5f, "... and stays in the hand, off by at most", off);
    }
    // The other hand (or its weapon) against it, 6 units past where its side is: both give way, nothing trembles, and it
    // comes back when that hand is gone. Then a full swing with a crowbar.
    for (const float dt : { 1.f / 72.f, 1.f / 90.f, 1.f / 144.f })
        for (const float kg : { 0.15f, 0.4f, 1.f, 4.5f, 12.f })
        {
            char what[96];
            const float reach = kg < 1.f ? 2.f : 9.f;   // the side pressed is this far from the hand
            const Load free_ = Of(kg, { 0, 0, kg < 1.f ? 1.f : 6.f }, kg < 1.f ? V3{ 3, 3, 5 } : V3{ 18, 18, 24 });
            const V3 side{ reach, 0, kg < 1.f ? 1.f : 6.f };
            Swing s;
            s.Reset(Place({}));
            M34 at = Place({});
            float t = 0.f;
            for (; t < 1.5f; t += dt)
                at = s.Step(Place({}), free_, dt);
            const float x0 = at.Point(side).x, stop = x0 - 6.f;
            float lo = 1e9f, hi = -1e9f;
            for (t = 0.f; t < 1.5f; t += dt)
            {
                Load l = free_;
                const float depth = at.Point(side).x - stop * std::fmin(t / 0.15f, 1.f) - x0 * (1.f - std::fmin(t / 0.15f, 1.f));
                l.touch.on = depth > 0.f;
                l.touch.at = side;
                l.touch.where = at.Point(side);
                l.touch.into = { -1, 0, 0 };
                l.touch.depth = depth;
                at = s.Step(Place({}), l, dt);
                if (t > 0.8f)
                {
                    lo = std::fmin(lo, at.Point(side).x);
                    hi = std::fmax(hi, at.Point(side).x);
                }
            }
            std::snprintf(what, sizeof(what), "%.2f kg pressed 6 u at %.0f fps: gives way", kg, 1.f / dt);
            Check(x0 - hi > 1.5f && x0 - lo < 6.01f, what, x0 - 0.5f * (lo + hi));
            Check(hi - lo < (kg > 10.f ? 0.1f : 0.05f), "... and lies still", hi - lo);
            for (t = 0.f; t < 0.6f; t += dt)
                at = s.Step(Place({}), free_, dt);
            Check(std::fabs(at.Point(side).x - x0) < (kg > 10.f ? 1.2f : 0.3f), "... back 0.6 s after", at.Point(side).x - x0);
            float most = 0.f, turn = 0.f;
            for (int i = 0; i * dt < 0.8f; ++i)
            {
                Load l = free_;
                if (i == 0)
                {
                    l.touch.on = true;
                    l.touch.at = side;
                    l.touch.where = at.Point(side);
                    l.touch.into = { -1, 0, 0 };
                    l.touch.hit = V3{ -1, 0, 0 } * (1.2f * kg * 8.f / (kg + 8.f) * 600.f);
                }
                at = s.Step(Place({}), l, dt);
                most = std::fmax(most, Len(at.Origin()));
                turn = std::fmax(turn, Deg(at, Place({})));
            }
            Check(most > 0.3f && most < 7.f && turn < 40.f, "... a crowbar's blow moves it", most);
            Check(std::fabs(at.Point(side).x - x0) < (kg > 10.f ? 1.f : 0.4f), "... and it is back 0.8 s after", at.Point(side).x - x0);
        }
    std::printf(g_Bad ? "%d BAD\n" : "all ok\n", g_Bad);
    return g_Bad ? 1 : 0;
}
