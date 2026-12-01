#pragma once
// LZMA decoder for the compressed lumps of Source maps (Blue Shift ships all
// its maps with LZMA lumps: the static prop game lump and the entity lump).
// Plain C++, no engine calls: tested natively against the game's maps.
#include <cstddef>
#include <vector>

namespace bmvr::lzma
{
    // Size of Valve's header in front of the LZMA stream:
    // "LZMA", u32 actual size, u32 compressed size, 5 LZMA property bytes.
    constexpr size_t kValveHeaderSize = 17;
    constexpr unsigned int kValveId = 0x414D5A4C;   // "LZMA" little endian

    // Reads a Valve LZMA header. False when it is not one.
    bool ValveHeader(const void* in, size_t inLen, unsigned int& actualSize, unsigned int& lzmaSize);

    // Decodes a whole Valve LZMA block (header + stream) into out (resized to
    // the header's actual size). False on a bad header, a size above maxOut,
    // or a corrupt stream (out is cleared then).
    bool DecodeValve(const void* in, size_t inLen, std::vector<char>& out, size_t maxOut);

    // Raw LZMA stream with the 5 property bytes (lc/lp/pb, dictionary size),
    // known output size. False on corrupt input.
    bool Decode(const unsigned char* props, const unsigned char* in, size_t inLen, unsigned char* out, size_t outLen);
}
