#pragma once
// The visible front of the health and HEV chargers. Their collision lies up to 9 cm behind it (the health charger's ends 2 u from
// the wall, the panel at 5), so a hand that collides by its shape sank into the panel (user 2026-12-29). Only for the drawn hand
// at those two (VR::m_ChargerStop); charging goes by the real one.
// Heights measured on the meshes (health_charger / hev_charger, the _clean ones are the same), u from the wall, the front-most
// point per 2 x 2 u. Entity axes: x across, y out of the wall, z up; first row = bottom, first column = -x.
#include "vector.h"
#include <algorithm>
#include <cmath>

namespace ChargerFront
{
    constexpr int kRows = 18, kCols = 12;
    constexpr float kHalfX = 12.f, kHalfZ = 18.f, kCell = 2.f;
    constexpr float kHealth[kRows][kCols] = {
        { 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f },
        { 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f },
        { 4.0f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.0f },
        { 4.0f, 4.2f, 4.2f, 4.1f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.0f },
        { 4.0f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.0f },
        { 4.0f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.0f },
        { 4.0f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.0f },
        { 4.0f, 5.0f, 5.0f, 5.0f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.2f, 4.0f },
        { 4.0f, 5.0f, 5.0f, 5.0f, 3.3f, 3.3f, 3.3f, 3.3f, 3.3f, 3.3f, 3.8f, 4.0f },
        { 4.0f, 4.7f, 4.7f, 4.8f, 2.8f, 2.8f, 2.8f, 2.8f, 2.8f, 2.8f, 3.8f, 4.0f },
        { 4.0f, 4.7f, 4.7f, 4.8f, 2.4f, 2.4f, 2.2f, 2.2f, 2.2f, 2.2f, 3.8f, 4.0f },
        { 4.0f, 5.0f, 5.0f, 5.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f },
        { 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f },
        { 4.0f, 3.9f, 3.9f, 3.9f, 3.9f, 3.9f, 3.8f, 3.8f, 3.8f, 3.8f, 3.8f, 4.0f },
        { 4.0f, 3.9f, 3.9f, 3.9f, 3.9f, 3.9f, 3.8f, 3.8f, 3.8f, 3.8f, 3.8f, 4.0f },
        { 4.0f, 3.9f, 3.9f, 3.9f, 3.9f, 3.9f, 3.8f, 3.8f, 3.8f, 3.8f, 3.8f, 4.0f },
        { 5.0f, 5.0f, 5.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 5.0f, 5.0f, 5.0f },
        { 5.0f, 5.0f, 5.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 5.0f, 5.0f, 5.0f },
    };
    constexpr float kHev[kRows][kCols] = {
        { 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f },
        { 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 7.1f, 7.3f, 7.3f, 6.4f, 5.0f, 5.0f },
        { 4.0f, 2.7f, 2.7f, 2.7f, 2.7f, 4.0f, 7.1f, 7.1f, 7.2f, 7.0f, 5.0f, 5.0f },
        { 4.0f, 3.7f, 3.6f, 3.7f, 3.7f, 4.0f, 6.9f, 6.7f, 7.3f, 7.2f, 5.0f, 5.0f },
        { 4.0f, 3.5f, 3.4f, 3.5f, 3.5f, 4.0f, 6.8f, 6.8f, 7.5f, 7.3f, 5.0f, 5.0f },
        { 4.0f, 3.7f, 3.7f, 3.7f, 3.8f, 4.0f, 6.5f, 7.8f, 7.8f, 6.8f, 5.0f, 5.0f },
        { 5.4f, 5.4f, 5.4f, 5.4f, 5.4f, 5.4f, 7.1f, 8.0f, 7.8f, 4.3f, 5.0f, 5.0f },
        { 5.3f, 5.3f, 5.3f, 5.3f, 5.3f, 5.3f, 8.0f, 8.2f, 7.4f, 4.4f, 5.0f, 5.0f },
        { 4.0f, 3.9f, 3.9f, 3.9f, 3.9f, 4.0f, 8.0f, 8.3f, 6.4f, 4.4f, 5.0f, 5.0f },
        { 4.0f, 4.1f, 4.1f, 4.0f, 4.1f, 4.1f, 7.7f, 8.3f, 8.3f, 4.4f, 5.0f, 5.0f },
        { 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 5.0f, 8.3f, 8.3f, 7.9f, 5.0f, 5.0f },
        { 4.0f, 3.4f, 3.4f, 3.4f, 3.4f, 4.0f, 5.0f, 4.3f, 8.2f, 8.0f, 5.1f, 5.0f },
        { 4.0f, 3.4f, 3.4f, 3.4f, 3.4f, 4.0f, 5.0f, 5.0f, 5.1f, 6.6f, 5.1f, 5.0f },
        { 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f, 5.0f },
        { 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f },
        { 5.0f, 5.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 5.0f, 5.0f },
        { 5.0f, 5.0f, 5.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 5.0f, 5.0f, 5.0f },
        { 5.0f, 5.0f, 5.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 4.0f, 5.0f, 5.0f, 5.0f },
    };

    struct Frame { Vector origin{}, f{}, r{}, u{}; bool hev = false; };   // world = origin + f*x - r*y + u*z

    // How far a ball at p (radius rad) is behind the front, along the way out (-r); 0 or less: not in it. Beside the panel: none.
    inline float Behind(const Frame& c, const Vector& p, float rad)
    {
        const Vector d = p - c.origin;
        const float x = d.Dot(c.f), y = -d.Dot(c.r), z = d.Dot(c.u);
        const float side = std::min(rad, 1.f);
        const int x0 = static_cast<int>(std::floor((x - side + kHalfX) / kCell)), x1 = static_cast<int>(std::floor((x + side + kHalfX) / kCell));
        const int z0 = static_cast<int>(std::floor((z - side + kHalfZ) / kCell)), z1 = static_cast<int>(std::floor((z + side + kHalfZ) / kCell));
        float front = -1e9f;
        for (int row = std::max(z0, 0); row <= std::min(z1, kRows - 1); ++row)
            for (int col = std::max(x0, 0); col <= std::min(x1, kCols - 1); ++col)
                front = std::max(front, c.hev ? kHev[row][col] : kHealth[row][col]);
        return front - (y - rad);
    }
}
