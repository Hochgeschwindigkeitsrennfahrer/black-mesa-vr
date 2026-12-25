#include "vr_console_meter_patch.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bmvr
{
    namespace
    {
        // Stock models (builds 26768221 and 27526170). All three share the
        // same meters in the same place.
        struct Console { uint32_t checksum; const char* name; };
        constexpr Console kConsoles[] = {
            { 0x0E76555Fu, "props_lab/console01a.mdl" },
            { 0x11D2F450u, "props_lab/console01b.mdl" },
            { 0xA8772F61u, "props_lab/console01c.mdl" },
        };
        // The panel behind is at x 22.3994.
        constexpr float kMeterX = 22.4177f, kForward = 0.3f, kTol = 0.002f;
        constexpr float kMeterY[] = { 4.5652f, 6.9565f, 16.0869f };   // both signs
        constexpr float kMeterZ[] = { 70.1699f, 74.5177f };
        constexpr int kVertSize = 48, kVertPos = 16;                  // mstudiovertex_t

        int32_t I32(const uint8_t* p)
        {
            int32_t v;
            std::memcpy(&v, p, 4);
            return v;
        }

        bool Near(float a, float b) { return std::fabs(a - b) <= kTol; }

        bool IsMeterVertex(const float (&p)[3])
        {
            if (!Near(p[0], kMeterX) || !(Near(p[2], kMeterZ[0]) || Near(p[2], kMeterZ[1])))
                return false;
            for (const float y : kMeterY)
                if (Near(std::fabs(p[1]), y))
                    return true;
            return false;
        }
    }

    bool IsStockLabConsole(const uint8_t* studioHdr)
    {
        if (!studioHdr)
            return false;
        const uint32_t checksum = static_cast<uint32_t>(I32(studioHdr + 8));
        for (const Console& c : kConsoles)
            if (checksum == c.checksum)
                return std::memcmp(studioHdr + 12, c.name, std::strlen(c.name) + 1) == 0;
        return false;
    }

    bool LocateConsoleMeters(const uint8_t* studioHdr, uint8_t* vvd, uint8_t* (&x)[kConsoleMeterVerts], const char** why)
    {
        // vertexFileHeader_t: id, version, checksum, numLODs, numLODVertexes[8]
        // (16), numFixups (48), fixup / vertex / tangent offsets (52 / 56 / 60).
        if (std::memcmp(vvd, "IDSV", 4) != 0 || I32(vvd + 4) != 4 || I32(vvd + 8) != I32(studioHdr + 8))
        {
            *why = "vvd header";
            return false;
        }
        const int count = I32(vvd + 16), start = I32(vvd + 56);
        if (I32(vvd + 48) != 0 || count < kConsoleMeterVerts || count > 65536 || start < 64 || start > (1 << 20))
        {
            *why = "vvd layout";
            return false;
        }
        int found = 0;
        for (int i = 0; i < count; ++i)
        {
            uint8_t* at = vvd + start + static_cast<size_t>(i) * kVertSize + kVertPos;
            float p[3];
            std::memcpy(p, at, sizeof(p));
            if (!IsMeterVertex(p))
                continue;
            if (found < kConsoleMeterVerts)
                x[found] = at;
            ++found;
        }
        if (found != kConsoleMeterVerts)
        {
            *why = "meter vertices not where expected";
            return false;
        }
        return true;
    }

    float ConsoleMeterX() { return kMeterX + kForward; }

    bool IsStockPinBoard(const uint8_t* studioHdr)
    {
        constexpr char kName[] = "props_am\\post_board.mdl";
        return studioHdr && static_cast<uint32_t>(I32(studioHdr + 8)) == 0x882573DFu
            && std::memcmp(studioHdr + 12, kName, sizeof(kName)) == 0;
    }

    float PinBoardX(float x)
    {
        constexpr float kCork = -0.25f, kTopPaper = 0.35f, kFrame = 0.75f, kSpread = 0.8f;
        const float above = Near(x, kFrame) ? 0.f : std::min(x, kTopPaper) - kCork;   // pins go with the top paper, the frame does not
        return x + kPinBoardForward + kSpread * std::max(above, 0.f);
    }

    int LocatePinBoard(const uint8_t* studioHdr, uint8_t* vvd, uint8_t* (&x)[kPinBoardVerts], const char** why)
    {
        const int start = I32(vvd + 56);
        if (std::memcmp(vvd, "IDSV", 4) != 0 || I32(vvd + 4) != 4 || I32(vvd + 8) != I32(studioHdr + 8)
            || I32(vvd + 16) != kPinBoardVerts || I32(vvd + 48) != 0 || start < 64 || start > (1 << 20))
        {
            *why = "vvd header or layout";
            return 0;
        }
        int found = 0, cork = 0;
        for (int i = 0; i < kPinBoardVerts; ++i)
        {
            uint8_t* at = vvd + start + static_cast<size_t>(i) * kVertSize + kVertPos;
            float px;
            std::memcpy(&px, at, sizeof(px));
            if (px > -0.7f)
                x[found++] = at;
            if (Near(px, -0.25f))
                ++cork;
        }
        if (cork != 12)   // the panel's corners, 3 vertices (normals) each; moved already = not found either
        {
            *why = "cork panel not where expected";
            return 0;
        }
        return found;
    }
}
