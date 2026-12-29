// See vr_game_lift.h.
#include "vr_game_lift.h"

#include <cstdint>

GameLift::Limit GameLift::InCode(const unsigned char* c, size_t most)
{
    // push limit; push ent (a register); call [player's vtable + 0x6C4]
    constexpr size_t kCall = 9;
    for (size_t i = 0; i + kCall <= most; ++i)
    {
        if (c[i] == 0x6A && c[i + 1] <= 1 && (c[i + 2] & 0xF8) == 0x50 && c[i + 3] == 0xFF && (c[i + 4] & 0xF8) == 0x90
            && c[i + 5] == 0xC4 && c[i + 6] == 0x06 && c[i + 7] == 0 && c[i + 8] == 0)
            return c[i + 1] ? Limit::Limited : Limit::Any;
        // Its end: ret 10h (Use has four arguments), then padding or the next function.
        if (c[i] == 0xC2 && c[i + 1] == 0x10 && c[i + 2] == 0 && (c[i + 3] == 0xCC || (reinterpret_cast<uintptr_t>(c + i + 3) & 15) == 0))
            break;
    }
    return Limit::None;
}
