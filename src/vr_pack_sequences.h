#pragma once

#include <cctype>
#include <cstdint>
#include <cstring>
#include <vector>

namespace bmvr
{
    // Juniez's Classic Weapons Pack (Workshop 2332773947): its .357 and crossbow carry helper clips Black Mesa's do not
    // have ("center_offset" first in the .357; "bolt_poses" and "center_offset" second and third in the crossbow), so
    // every later clip has another number than in Black Mesa's model. A weapon from a save made without the pack still
    // has Black Mesa's model name, and the game sends that model's numbers: the .357 drawn = the pack's centerfire2
    // (muzzle flash), put away = its reload (casings), every other shot = a fidget (user 2026-12-25).
    // Moves the helper clips behind the others, once per loaded model: then both models agree, whichever the game asks.
    // mstudioseqdesc_t (212 bytes): its offsets count from the entry itself, so they move with it; autolayers
    // (28 bytes, the clip's number first) are renumbered.
    // hdr: the whole studiohdr_t. Returns the number of clips moved, 0 = in order already, -1 = not as expected
    // (nothing written).
    inline int OrderPackSequences(uint8_t* hdr)
    {
        constexpr int kSeq = 212, kLayer = 28;
        auto i32 = [](const uint8_t* p) { int v; std::memcpy(&v, p, 4); return v; };
        const int len = i32(hdr + 76), n = i32(hdr + 188), at = i32(hdr + 192);
        if (n <= 0 || n > 256 || at <= 0 || at > len || n > (len - at) / kSeq)
            return -1;
        uint8_t* table = hdr + at;
        std::vector<int> order, helpers;
        for (int k = 0; k < n; ++k)
        {
            const int label = at + k * kSeq + i32(table + k * kSeq + 4);
            if (label <= 0 || label > len - 16)
                return -1;
            const char* s = reinterpret_cast<const char*>(hdr + label);
            const bool helper = std::strncmp(s, "center_offset", 14) == 0 || std::strncmp(s, "bolt_poses", 11) == 0;
            (helper ? helpers : order).push_back(k);
        }
        order.insert(order.end(), helpers.begin(), helpers.end());
        std::vector<int> to(static_cast<size_t>(n));
        int moved = 0;
        for (int k = 0; k < n; ++k)
        {
            to[static_cast<size_t>(order[static_cast<size_t>(k)])] = k;
            moved += order[static_cast<size_t>(k)] != k;
        }
        if (!moved)
            return 0;

        // Every autolayer first, before anything is written.
        std::vector<uint8_t*> layers;
        for (int k = 0; k < n; ++k)
        {
            const uint8_t* d = table + k * kSeq;
            const int count = i32(d + 148), first = at + k * kSeq + i32(d + 152);
            if (count == 0)
                continue;
            if (count < 0 || count > 32 || first <= 0 || first > len - count * kLayer)
                return -1;
            for (int j = 0; j < count; ++j)
            {
                uint8_t* l = hdr + first + j * kLayer;
                int16_t seq;
                std::memcpy(&seq, l, 2);
                if (seq < 0 || seq >= n)
                    return -1;
                bool seen = false;   // clips may share a list
                for (const uint8_t* o : layers)
                    seen = seen || o == l;
                if (!seen)
                    layers.push_back(l);
            }
        }
        // Offsets from the entry: header, label, activity, events, blends, movement, autolayers, weights, pose keys,
        // IK locks, key values, cycle pose, activity modifiers. 0 = none.
        static constexpr int kRel[] = { 0, 4, 8, 28, 60, 64, 152, 156, 160, 168, 172, 180, 184 };
        std::vector<uint8_t> out(static_cast<size_t>(n) * kSeq);
        for (int k = 0; k < n; ++k)
        {
            const int from = order[static_cast<size_t>(k)];
            uint8_t* d = out.data() + k * kSeq;
            std::memcpy(d, table + from * kSeq, kSeq);
            for (const int f : kRel)
                if (int v = i32(d + f))
                {
                    v += (from - k) * kSeq;
                    std::memcpy(d + f, &v, 4);
                }
        }
        std::memcpy(table, out.data(), out.size());
        for (uint8_t* l : layers)
        {
            int16_t seq;
            std::memcpy(&seq, l, 2);
            seq = static_cast<int16_t>(to[static_cast<size_t>(seq)]);
            std::memcpy(l, &seq, 2);
        }
        return moved;
    }
}
