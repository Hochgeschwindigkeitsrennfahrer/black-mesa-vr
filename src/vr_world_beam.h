#pragma once
// Laser beam drawn in the world (bmvr_beam_world, hooks.cpp DrawWorldBeam): how bright the air is along it.
// Everything is a function of world position and time only, so both eyes and the water views see the same
// haze and the same dust. No engine calls here.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace world_beam
{
    inline float Hash01(int x, int y, int z, uint32_t salt)
    {
        uint32_t h = static_cast<uint32_t>(x) * 0x8DA6B343u ^ static_cast<uint32_t>(y) * 0xD8163841u
            ^ static_cast<uint32_t>(z) * 0xCB1AB31Fu ^ salt * 0x9E3779B9u;
        h ^= h >> 15;
        h *= 0x2C1B3C6Du;
        h ^= h >> 12;
        h *= 0x297A2D39u;
        h ^= h >> 15;
        return static_cast<float>(h >> 8) * (1.f / 16777216.f);
    }

    // Smooth value noise, 0..1, one feature per unit.
    inline float Noise(float x, float y, float z)
    {
        const float fx = floorf(x), fy = floorf(y), fz = floorf(z);
        const int ix = static_cast<int>(fx), iy = static_cast<int>(fy), iz = static_cast<int>(fz);
        auto ease = [](float t) { return t * t * (3.f - 2.f * t); };
        const float u = ease(x - fx), v = ease(y - fy), w = ease(z - fz);
        auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
        auto row = [&](int dy, int dz) { return mix(Hash01(ix, iy + dy, iz + dz, 1), Hash01(ix + 1, iy + dy, iz + dz, 1), u); };
        return mix(mix(row(0, 0), row(1, 0), v), mix(row(0, 1), row(1, 1), v), w);
    }

    // The air drifts as a whole, slowly (units per second at speed 1; 1 u = 2.5 cm).
    constexpr float kWind[3] = { 0.9f, 0.55f, 0.3f };

    // Haze brightness at a point: 1 = plain beam; amount 1 = from nearly out to 1.6x.
    // detail 0..1: less where the strip's points are too far apart to show the pattern.
    inline float Haze(const float p[3], const float drift[3], float size, float amount, float detail)
    {
        const float s = 1.f / size;
        const float x = (p[0] - drift[0]) * s, y = (p[1] - drift[1]) * s, z = (p[2] - drift[2]) * s;
        float n = 0.7f * Noise(x, y, z) + 0.3f * Noise(x * 2.3f + 17.f, y * 2.3f + 5.f, z * 2.3f + 31.f);
        n = (std::min)((std::max)((n - 0.5f) * 3.f + 0.42f, 0.f), 1.f);
        return 1.f + (0.08f + 1.52f * n - 1.f) * amount * detail;
    }

    struct Speck
    {
        float pos[3];
        float light;   // 0..1, from the beam's edge to its middle
        float size;    // 0.6..1.4
    };

    // Dust motes the beam touches: one possible mote per 1 u cell of air. Walks the beam in 1 u steps; a mote
    // belongs to the step its nearest point on the beam falls in, so none is found twice.
    inline int FindSpecks(const float a[3], const float dir[3], float length, const float drift[3], double time,
        float amount, Speck* out, int maxOut)
    {
        constexpr float kReach = 0.2f;      // how close to the beam's middle a mote lights up
        constexpr float kPerCell = 0.5f;    // at amount 1: ~1 lit mote per 16 u of beam
        const float chance = (std::min)(kPerCell * amount, 1.f);
        if (chance <= 0.f)
            return 0;
        const float o[3] = { a[0] - drift[0], a[1] - drift[1], a[2] - drift[2] };
        const int steps = static_cast<int>(length);
        int found = 0;
        for (int k = 0; k < steps && found < maxOut; ++k)
        {
            int lo[3], hi[3];
            for (int i = 0; i < 3; ++i)
            {
                const float p = o[i] + dir[i] * k, q = p + dir[i];
                lo[i] = static_cast<int>(floorf((std::min)(p, q) - kReach));
                hi[i] = static_cast<int>(floorf((std::max)(p, q) + kReach));
            }
            for (int z = lo[2]; z <= hi[2]; ++z)
                for (int y = lo[1]; y <= hi[1]; ++y)
                    for (int x = lo[0]; x <= hi[0]; ++x)
                    {
                        if (Hash01(x, y, z, 2) >= chance)
                            continue;
                        const int cell[3] = { x, y, z };
                        float d[3], along = 0.f, rest = 0.f;
                        for (int i = 0; i < 3; ++i)
                        {
                            d[i] = cell[i] + 0.2f + 0.6f * Hash01(x, y, z, 3u + i) - o[i];
                            along += d[i] * dir[i];
                        }
                        for (int i = 0; i < 3; ++i)
                            rest += (d[i] - dir[i] * along) * (d[i] - dir[i] * along);
                        // It floats at most 0.2 u per axis: most motes are out of reach without working that out.
                        constexpr float kFar = kReach + 0.35f;
                        if (rest > kFar * kFar)
                            continue;
                        along = 0.f;
                        for (int i = 0; i < 3; ++i)
                        {
                            // Each mote also floats around a little inside its own cell.
                            const float phase = Hash01(x, y, z, 6u + i);
                            const double turn = time * (0.25 + 0.35 * phase) + phase * 40.0;
                            d[i] += 0.2f * static_cast<float>(sin(turn));
                            along += d[i] * dir[i];
                        }
                        if (along < k || along >= k + 1)
                            continue;
                        float off = 0.f;
                        for (int i = 0; i < 3; ++i)
                            off += (d[i] - dir[i] * along) * (d[i] - dir[i] * along);
                        const float light = 1.f - off / (kReach * kReach);
                        if (light <= 0.f || found >= maxOut)
                            continue;
                        Speck& s = out[found++];
                        for (int i = 0; i < 3; ++i)
                            s.pos[i] = d[i] + a[i];
                        s.light = light * light * (0.4f + 0.6f * Hash01(x, y, z, 9));
                        s.size = 0.6f + 0.8f * Hash01(x, y, z, 10);
                    }
        }
        return found;
    }
}
