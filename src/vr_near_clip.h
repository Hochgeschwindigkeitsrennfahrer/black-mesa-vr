#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_set>
#include <vector>

// Adaptive near clip (NearClipAdaptive): the eyes' near plane goes from its far value (steady depth far away) down to its
// near value as the held gun or a hand comes to the face, for every weapon. The gun counts by its own mesh, so a stock or
// tube behind the gun hand is seen as well. Units: game units unless a name says Cm.
namespace NearClip
{
    // One vertex of the gun, in its bone's frame.
    struct Point { int bone; float p[3]; };

    // Depth of the near plane that would touch this point, or the nearest place where it could come into the picture. In the
    // picture = its depth; beside or behind the eye = the depth at which the picture's edge is that far out. So a stock at the
    // shoulder counts by how far beside the eye it is, and nothing jumps when it enters the picture.
    inline float ViewDepth(float ahead, float side, float up, float tanSide, float tanUp)
    {
        return (std::max)({ ahead, std::fabs(side) / (std::max)(tanSide, 0.1f), std::fabs(up) / (std::max)(tanUp, 0.1f) });
    }

    // depth: of the nearest thing. From `start` (nearZ == hi) to `full` (nearZ == lo), smooth at both ends; never past the thing itself.
    inline float Target(float depth, float start, float full, float lo, float hi)
    {
        hi = (std::max)(hi, lo);
        start = (std::max)(start, full + 0.1f);
        float t = std::clamp((depth - full) / (start - full), 0.f, 1.f);
        t = t * t * (3.f - 2.f * t);
        return (std::max)(lo, (std::min)(lo + (hi - lo) * t, depth));
    }

    // Down at once (else the gun is cut), up over releaseSec, in steps: every change of the near plane rounds the depth of the
    // whole map differently, which shimmers on things that lie close together far away.
    inline float Follow(float now, float target, float dt, float releaseSec, float step, float lo, float hi)
    {
        hi = (std::max)(hi, lo);
        if (step > 0.001f)   // counted from the top, rounded down: never past the thing
            target = hi - std::ceil((hi - target) / step - 0.001f) * step;
        target = std::clamp(target, lo, hi);
        if (!(now >= lo && now <= hi))
            now = std::clamp(now, lo, hi);
        if (target <= now || releaseSec <= 0.001f)
            return target;
        const float to = now + (hi - lo) * dt / releaseSec;
        return (std::min)(target, to);
    }

    inline bool ArmBoneName(const char* n)
    {
        char s[64]{};
        for (int i = 0; i < 63 && n[i]; ++i)
            s[i] = n[i] >= 'A' && n[i] <= 'Z' ? static_cast<char>(n[i] + 32) : n[i];
        for (const char* k : { "forearm", "upperarm", "elbow", "shoulder", "clavicle", "_arm", "arms_" })
            if (std::strstr(s, k))
                return true;
        return false;
    }

    // The gun's vertices from its .mdl (studiohdr_t) and .vvd (fixups applied), thinned to one per bone and cell, at most
    // maxPoints. Not the arms: their sleeves reach back past the head, the hands are counted from the controllers.
    inline bool SamplePoints(const uint8_t* mdl, const uint8_t* vvd, int body, size_t maxPoints, std::vector<Point>& out)
    {
        out.clear();
        const auto I = [](const uint8_t* p, int o) { int v; std::memcpy(&v, p + o, 4); return v; };
        if (!mdl || !vvd || std::memcmp(mdl, "IDST", 4) != 0 || std::memcmp(vvd, "IDSV", 4) != 0 || I(vvd, 8) != I(mdl, 8))
            return false;
        const int bones = I(mdl, 156), boneAt = I(mdl, 160), parts = I(mdl, 232), partAt = I(mdl, 236);
        const int total = I(vvd, 16), vertsAt = I(vvd, 56), length = I(mdl, 76);
        if (bones < 1 || bones > 256 || parts < 1 || parts > 64 || total < 1 || total > 200000 || vertsAt < 64
            || boneAt < 0 || boneAt + bones * 216 > length || partAt < 0 || partAt + parts * 16 > length)
            return false;
        bool skip[256]{};
        for (int b = 0; b < bones; ++b)
        {
            const uint8_t* bone = mdl + boneAt + b * 216;
            skip[b] = ArmBoneName(reinterpret_cast<const char*>(bone + I(bone, 0)));
        }
        for (float cell = 1.f; cell < 20.f; cell *= 1.4f)
        {
            out.clear();
            std::unordered_set<uint64_t> seen;
            for (int q = 0; q < parts; ++q)
            {
                const uint8_t* part = mdl + partAt + q * 16;
                const char* name = reinterpret_cast<const char*>(part + I(part, 0));
                const int models = I(part, 4), base = I(part, 8);
                if (models < 1 || base < 1 || std::strcmp(name, "arms") == 0 || std::strcmp(name, "Arms") == 0)
                    continue;
                const uint8_t* model = part + I(part, 12) + (body / base) % models * 148;
                const int count = I(model, 80), first = I(model, 84) / 48;
                if (count < 0 || first < 0 || first + count > total)
                    return false;
                for (int i = first; i < first + count; ++i)
                {
                    const uint8_t* v = vvd + vertsAt + i * 48;   // mstudiovertex_t: weight[3], bone[3], numbones, position
                    float w[3], p[3];
                    std::memcpy(w, v, 12);
                    std::memcpy(p, v + 16, 12);
                    const int n = std::clamp<int>(v[15], 1, 3);
                    int k = 0;
                    for (int j = 1; j < n; ++j)
                        if (w[j] > w[k])
                            k = j;
                    const int b = v[12 + k];
                    if (b >= bones || skip[b])
                        continue;
                    float m[12];
                    std::memcpy(m, mdl + boneAt + b * 216 + 96, sizeof(m));   // poseToBone
                    Point pt{ b, {} };
                    uint64_t key = static_cast<uint64_t>(b) << 48;
                    for (int r = 0; r < 3; ++r)
                    {
                        pt.p[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3];
                        key |= static_cast<uint64_t>(static_cast<int>(std::floor(pt.p[r] / cell)) & 0xFFFF) << (r * 16);
                    }
                    if (seen.insert(key).second)
                        out.push_back(pt);
                }
            }
            if (out.size() <= maxPoints)
                break;
        }
        return !out.empty();
    }
}
