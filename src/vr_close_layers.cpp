#include "vr_close_layers.h"

#include <cstring>
#include <iterator>

namespace bmvr
{
    namespace
    {
#include "vr_close_layers_data.inc"

        constexpr int kVertSize = 48, kVertPos = 16;   // mstudiovertex_t

        int32_t I32(const uint8_t* p)
        {
            int32_t v;
            std::memcpy(&v, p, 4);
            return v;
        }

        // The .vvd as the game keeps it: LOD fixups applied, or still to be
        // applied (then a vertex is found through the table).
        struct Vvd
        {
            uint8_t* base;
            int start, count, fixups, fixupStart;
            bool viaFixups;
            uint8_t* Pos(int i) const
            {
                if (viaFixups)
                {
                    int left = i, k = 0;
                    for (; k < fixups; ++k)
                    {
                        const uint8_t* f = base + fixupStart + k * 12;   // lod, source vertex, count
                        if (left < I32(f + 8))
                        {
                            i = I32(f + 4) + left;
                            break;
                        }
                        left -= I32(f + 8);
                    }
                    if (k == fixups || i < 0 || i >= count)
                        return nullptr;
                }
                return base + start + static_cast<size_t>(i) * kVertSize + kVertPos;
            }
        };

        bool HashMatches(const LayerModel& m, const Vvd& v)
        {
            uint32_t h = 2166136261u;
            for (int r = 0; r < m.runCount; ++r)
                for (int i = 0; i < m.runs[r].count; ++i)
                {
                    const uint8_t* p = v.Pos(m.runs[r].first + i);
                    if (!p)
                        return false;
                    for (int b = 0; b < 12; ++b)
                        h = (h ^ p[b]) * 16777619u;
                }
            return h == m.hash;
        }

        bool Open(const LayerModel& m, uint8_t* vvd, Vvd& v, const char** why)
        {
            // vertexFileHeader_t: id, version, checksum, numLODs, numLODVertexes[8]
            // (16), numFixups (48), fixup / vertex / tangent offsets (52 / 56 / 60).
            if (std::memcmp(vvd, "IDSV", 4) != 0 || I32(vvd + 4) != 4 || static_cast<uint32_t>(I32(vvd + 8)) != m.checksum)
            {
                *why = "vvd header";
                return false;
            }
            v = { vvd, I32(vvd + 56), m.verts, I32(vvd + 48), I32(vvd + 52), false };
            if (I32(vvd + 16) != m.verts || v.start < 64 || v.start > (1 << 20) || v.fixups < 0 || v.fixups > 4096)
            {
                *why = "vvd layout";
                return false;
            }
            return true;
        }

        template <typename Fn>
        void Each(const LayerModel& m, const Vvd& v, Fn fn)
        {
            int n = 0;
            for (int r = 0; r < m.runCount; ++r)
                for (int i = 0; i < m.runs[r].count; ++i, ++n)
                    fn(v.Pos(m.runs[r].first + i), n, m.runs[r].out);
        }
    }

    const LayerModel* FindLayerModel(const uint8_t* studioHdr)
    {
        if (!studioHdr)
            return nullptr;
        const uint32_t checksum = static_cast<uint32_t>(I32(studioHdr + 8));
        for (const LayerModel& m : kLayerModels)
            if (checksum == m.checksum)
                return std::memcmp(studioHdr + 12, m.name, std::strlen(m.name) + 1) == 0 ? &m : nullptr;
        return nullptr;
    }

    bool MoveLayers(const LayerModel& m, uint8_t* vvd, float* old, const char** why)
    {
        Vvd v;
        if (!Open(m, vvd, v, why))
            return false;
        if (!HashMatches(m, v))
        {
            v.viaFixups = v.fixups > 0 && v.fixupStart >= 64 && v.fixupStart < (1 << 20);
            if (!v.viaFixups || !HashMatches(m, v))
            {
                *why = "vertices not where expected";
                return false;
            }
        }
        Each(m, v, [&](uint8_t* p, int n, const float (&out)[3]) { std::memcpy(old + n * 3, p, 12); });
        Each(m, v, [&](uint8_t* p, int n, const float (&out)[3]) {
            const float to[3] = { old[n * 3] + out[0], old[n * 3 + 1] + out[1], old[n * 3 + 2] + out[2] };
            std::memcpy(p, to, 12);
        });
        return true;
    }

    void RestoreLayers(const LayerModel& m, uint8_t* vvd, const float* old)
    {
        Vvd v;
        const char* why = nullptr;
        if (!Open(m, vvd, v, &why))
            return;
        // Which layout it was: the one where the first vertex is the moved one.
        const float to[3] = { old[0] + m.runs[0].out[0], old[1] + m.runs[0].out[1], old[2] + m.runs[0].out[2] };
        if (std::memcmp(v.Pos(m.runs[0].first), to, 12) != 0)
            v.viaFixups = true;
        const uint8_t* first = v.Pos(m.runs[0].first);
        if (!first || std::memcmp(first, to, 12) != 0)
            return;
        Each(m, v, [&](uint8_t* p, int n, const float (&)[3]) { std::memcpy(p, old + n * 3, 12); });
    }

    bool IsBareOverlayMaterial(const char* name)
    {
        static constexpr const char* kNames[] = {
            "decals/stain_oil_01", "decals/stain_oil_02", "decals/stain_oil_03", "decals/stain_oil_04", "decals/stain_oil_05",
            "decals/stain_concrete002", "decals/stain_concrete012", "decals/warehouse_1a", "decals/warehouse_2a",
            "decals/storage_area_3", "signs/do_not_stack", "signs/c1a4_sign_blue", "signs/c1a4_sign_red",
            "signs/c1a4_sign_green", "signs/c1a4_sign_orange",
        };
        if (!name)
            return false;
        const auto same = [](char a, char b) {
            if (a >= 'A' && a <= 'Z') a += 32;
            return (a == '\\' ? '/' : a) == b;
        };
        const auto starts = [&](const char* s, const char* with) {
            for (; *with; ++s, ++with)
                if (!same(*s, *with))
                    return false;
            return true;
        };
        if (starts(name, "maps/"))
        {
            name += 5;
            while (*name && *name != '/' && *name != '\\')
                ++name;
            if (!*name++)
                return false;
        }
        for (const char* n : kNames)
        {
            if (!starts(name, n))
                continue;
            // Nothing after it, or the three numbers of a map copy.
            const char* t = name + std::strlen(n);
            int numbers = 0;
            while (*t == '_')
            {
                ++t;
                if (*t == '-') ++t;
                const char* d = t;
                while (*t >= '0' && *t <= '9') ++t;
                if (t == d)
                    return false;
                ++numbers;
            }
            return !*t && (numbers == 0 || numbers == 3);
        }
        return false;
    }
}
