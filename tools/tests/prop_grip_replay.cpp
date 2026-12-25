// Replays prop grip fits recorded in the game (BMVR_TEST_GRIP_RECORD=1 -> VR/grip-<n>.bin, src/vr_prop_grip_game.cpp):
//   g++ -std=c++17 -O2 -Isrc tools/tests/prop_grip_replay.cpp src/vr_prop_grip.cpp -o /tmp/pgr && /tmp/pgr [-n rounds] grip-*.bin
// One line per file: the game's times, then the same fit here (first run, median, fastest). cost and tries must be the game's.
// Time a real grab with this, not with prop_grip_test's made-up shapes: how long a fit takes goes by the model.
#include "vr_prop_grip.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

using namespace PropGrip;

namespace
{
    struct Reader
    {
        std::vector<char> b;
        size_t at = 0;
        bool ok = true;
        void Raw(void* p, size_t n)
        {
            if (!ok || n > b.size() - at) { ok = false; std::memset(p, 0, n); return; }
            std::memcpy(p, b.data() + at, n);
            at += n;
        }
        template <class T> T Get() { T v{}; Raw(&v, sizeof(v)); return v; }
        template <class T> std::vector<T> List()
        {
            const int n = Get<int>();
            std::vector<T> v;
            if (n < 0 || static_cast<size_t>(n) > (b.size() - at) / sizeof(T)) { ok = false; return v; }
            v.resize(static_cast<size_t>(n));
            Raw(v.data(), v.size() * sizeof(T));
            return v;
        }
    };
    struct Vertex { V3 p; int j[4]; float w[4]; };
    double Now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}

int main(int argc, char** argv)
{
    int rounds = 9, first = 1, wrong = 0;
    if (argc > 2 && !std::strcmp(argv[1], "-n")) { rounds = std::max(1, std::atoi(argv[2])); first = 3; }
    for (int a = first; a < argc; ++a)
    {
        std::ifstream in(argv[a], std::ios::binary);
        Reader r{ { std::istreambuf_iterator<char>(in), {} } };
        char magic[6];
        r.Raw(magic, 6);
        if (!r.ok || std::memcmp(magic, "GRIP1", 6)) { std::printf("%s: not a recording\n", argv[a]); ++wrong; continue; }
        const std::vector<char> name = r.List<char>();
        const bool right = r.Get<int>() != 0;
        int fj[5][3];
        r.Raw(fj, sizeof(fj));
        const std::vector<int> parents = r.List<int>();
        const std::vector<M34> bind = r.List<M34>();
        const M34 world = r.Get<M34>();
        const std::vector<Vertex> skin = r.List<Vertex>();
        const std::vector<V3> verts = r.List<V3>();
        const std::vector<int> tris = r.List<int>();
        const Grab grab = r.Get<Grab>();
        const float cost = r.Get<float>();
        const int tries = r.Get<int>();
        const float gameGuess = r.Get<float>(), gameFit = r.Get<float>();
        if (!r.ok) { std::printf("%s: cut off\n", argv[a]); ++wrong; continue; }
        Hand hand;
        hand.Build(right, fj, parents, bind, world, static_cast<int>(skin.size()), [&](int i, V3& p, int& j) {
            const Vertex& v = skin[static_cast<size_t>(i)];
            p = v.p;
            j = v.j[std::max_element(v.w, v.w + 4) - v.w];
        }, [&](int i, int* j, float* w) {
            std::memcpy(j, skin[static_cast<size_t>(i)].j, 16);
            std::memcpy(w, skin[static_cast<size_t>(i)].w, 16);
        });
        Mesh mesh;
        mesh.Build(verts, tris);
        std::vector<double> ms;
        double guess = 0.0;
        Hold h;
        for (int k = 0; k < rounds; ++k)
        {
            const double t0 = Now();
            Fit(hand, mesh, grab, h, [&](const Hold&) { guess = Now() - t0; });
            ms.push_back(Now() - t0);
        }
        const double one = ms[0];
        std::sort(ms.begin(), ms.end());
        const bool same = h.tries == tries && std::abs(h.cost - cost) < 0.02f;
        wrong += !same;
        std::string n(name.begin(), name.end());
        n = n.substr(n.find_last_of("/\\") + 1);
        std::printf("%-26s %5zu triangles | game: guess %5.1f fit %5.1f ms | here: guess %5.1f, fit first %5.1f median %5.1f fastest %5.1f ms | game / here %.2f | %d tries, cost %.2f%s\n",
            n.c_str(), mesh.Triangles(), gameGuess, gameFit, guess, one, ms[ms.size() / 2], ms[0], gameFit / ms[ms.size() / 2], h.tries, h.cost,
            same ? "" : "  ^ NOT THE GAME'S RESULT");
    }
    return wrong ? 1 : 0;
}
