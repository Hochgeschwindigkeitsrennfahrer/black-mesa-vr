// Host test for src/vm_autopose.cpp (no game, no Windows):
//   g++ -std=c++17 -O1 -Isrc tools/tests/vm_autopose_test.cpp src/vm_autopose.cpp -o /tmp/vmap
//   /tmp/vmap <weaponKey>=<v_model.mdl>...
// Models: extracted with tools/vpk.py (game files, never committed). Prints the idle pose
// in the format of tools/vm_autopose_ref.py (compare the two) and the correction the game
// would apply against Black Mesa's model.
#include "vm_autopose.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
    int failures = 0;
    for (int a = 1; a < argc; ++a)
    {
        const char* eq = std::strchr(argv[a], '=');
        if (!eq)
        {
            std::fprintf(stderr, "usage: %s key=model.mdl...\n", argv[0]);
            return 2;
        }
        const std::string key(argv[a], static_cast<size_t>(eq - argv[a]));
        std::ifstream f(eq + 1, std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        vm_autopose::IdlePose p;
        const char* why = nullptr;
        if (!vm_autopose::Measure(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), p, &why))
        {
            std::printf("%-8s FAILED: %s\n", key.c_str(), why ? why : "?");
            ++failures;
            continue;
        }
        std::printf("%-8s checksum %11d att %-10s yaw %+6.2f pitch %+6.2f fist ", key.c_str(), p.checksum,
            p.attachment[0] ? p.attachment : "-", p.yaw, p.pitch);
        if (p.hasFist)
            std::printf("(%.2f %.2f %.2f)", p.fist[0], p.fist[1], p.fist[2]);
        else
            std::printf("-");
        const vm_autopose::Delta d = vm_autopose::Correction(key.c_str(), p);
        if (!d.known)
            std::printf("  | no reference\n");
        else if (d.sameModel)
            std::printf("  | Black Mesa's model\n");
        else
            std::printf("  | ax %+.2f ay %+.2f%s  ox %+.2f oy %+.2f oz %+.2f%s\n", d.dax, d.day,
                d.angle ? (d.angleInRange ? "" : " (out of range)") : " (no angle)", d.dox, d.doy, d.doz,
                d.position ? (d.positionInRange ? "" : " (out of range)") : " (no position)");
    }
    return failures ? 1 : 0;
}
