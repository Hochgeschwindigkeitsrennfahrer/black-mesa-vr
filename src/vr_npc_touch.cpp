// See vr_npc_touch.h. The game's traces meet a character's upright movement box unless they are rays that ask for
// hitboxes, and a hand is boxes, so the hitboxes are met here: from the skeleton the game made for the last drawn frame.
#include "vr_npc_touch.h"
#include "bmvr_seh.h"
#include "game.h"
#include "vr_engine_offhand.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <mutex>

namespace
{
    // studiohdr_t v48: numhitboxsets / hitboxsetindex; mstudiohitboxset_t 12 bytes {name, count, index}; mstudiobbox_t 68
    // bytes {bone, group, mins, maxs, ...}. Read so from the game's own character models, and those boxes lie on the
    // skin of the same files (2026-12-27: half of it within 1 u, 20 boxes a person, 7 a headcrab).
    constexpr int kHdrLength = 76, kHdrBoxSets = 172, kHdrBoxSetIndex = 176, kSetSize = 12, kBoxSize = 68;
    constexpr int kMostBoxes = 64;
    constexpr DWORD kFreshMs = 250;       // not drawn for this long: nobody sees it, the hand passes
    constexpr DWORD kForgetMs = 10000;
    constexpr float kOffSurface = 0.03125f;   // an engine trace ends this far off what it meets
    constexpr float kPushDeepest = 4.f;   // deeper in than this: it was let through, and stays so until it is out

    using NpcTouch::Box;
    struct Npc
    {
        int index = 0;
        const void* client = nullptr;
        bool near_ = false;
        DWORD ms = 0;
        uint32_t frame = 0;
        Vector lo, hi;         // round all boxes
        std::vector<Box> boxes;
    };
    std::mutex g_Lock;
    std::vector<Npc> g_Npcs;
    std::atomic<int> g_Known{ 0 };

    // The raw file part, no C++ objects (SEH).
    struct RawBox
    {
        int bone;
        float mins[3], maxs[3];
    };
    int ReadBoxes(const unsigned char* hdr, int set, RawBox* out)
    {
        int n = 0;
        BMVR_TRY
        {
            const int length = *reinterpret_cast<const int*>(hdr + kHdrLength);
            const int sets = *reinterpret_cast<const int*>(hdr + kHdrBoxSets), at = *reinterpret_cast<const int*>(hdr + kHdrBoxSetIndex);
            if (sets >= 1 && sets <= 32 && at > 0 && at + sets * kSetSize <= length)
            {
                const int from = at + (set >= 0 && set < sets ? set : 0) * kSetSize;
                const int count = *reinterpret_cast<const int*>(hdr + from + 4), index = *reinterpret_cast<const int*>(hdr + from + 8);
                if (count > 0 && count <= kMostBoxes && from + index > 0 && from + index + count * kBoxSize <= length)
                    for (; n < count; ++n)
                    {
                        const unsigned char* b = hdr + from + index + n * kBoxSize;
                        out[n].bone = *reinterpret_cast<const int*>(b);
                        std::memcpy(out[n].mins, b + 8, 24);   // mins and maxs
                    }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { n = 0; }
        return n;
    }
    bool ReadBone(const float (*bones)[3][4], int i, float out[3][4])
    {
        BMVR_TRY { std::memcpy(out, bones[i], 48); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    // The 15 directions two boxes can be apart in: call each(axis) until it returns false.
    template <class Each> bool EachAxis(const Box& b, Each&& each)
    {
        for (int i = 0; i < 3; ++i)
        {
            Vector w(0.f, 0.f, 0.f);
            w[i] = 1.f;
            if (!each(b.ax[i]) || !each(w))
                return false;
            for (int k = 0; k < 3; ++k)
            {
                Vector x(w.y * b.ax[k].z - w.z * b.ax[k].y, w.z * b.ax[k].x - w.x * b.ax[k].z, w.x * b.ax[k].y - w.y * b.ax[k].x);
                const float len = x.Length();
                if (len > 0.05f && !each(x * (1.f / len)))
                    return false;
            }
        }
        return true;
    }
    float Reach(const Box& b, const Vector& e, const Vector& x)
    {
        return b.h[0] * std::fabs(b.ax[0].Dot(x)) + b.h[1] * std::fabs(b.ax[1].Dot(x)) + b.h[2] * std::fabs(b.ax[2].Dot(x))
            + e.x * std::fabs(x.x) + e.y * std::fabs(x.y) + e.z * std::fabs(x.z);
    }

    // A box of half size e from p along d: when it first meets b (0..1) and b's side there. inside: it starts in it.
    bool Sweep(const Box& b, const Vector& p, const Vector& d, const Vector& e, float& at, Vector& normal, bool& inside)
    {
        float in = -FLT_MAX, out = FLT_MAX;
        const Vector from = p - b.c;
        const bool meets = EachAxis(b, [&](const Vector& x) {
            const float r = Reach(b, e, x), s = from.Dot(x), v = d.Dot(x);
            if (std::fabs(v) < 1e-6f)
                return std::fabs(s) < r;
            const float side = v > 0.f ? -1.f : 1.f;   // it comes from there
            const float t0 = (side * r - s) / v, t1 = (-side * r - s) / v;
            if (t0 > in)
            {
                in = t0;
                normal = x * side;
            }
            out = std::min(out, t1);
            return in < out && out > 0.f && in <= 1.f;
        });
        if (!meets)
            return false;
        inside = in <= 0.f;
        at = std::max(in, 0.f);
        return true;
    }

    bool Apart(const Vector& lo, const Vector& hi, const Npc& n)
    {
        return lo.x > n.hi.x || lo.y > n.hi.y || lo.z > n.hi.z || hi.x < n.lo.x || hi.y < n.lo.y || hi.z < n.lo.z;
    }
    bool Usable(const Npc& n, DWORD now) { return n.near_ && !n.boxes.empty() && now - n.ms < kFreshMs; }
}

void NpcTouch::SetNear(const std::vector<std::pair<int, const void*>>& npcs)
{
    if (npcs.empty() && !g_Known.load(std::memory_order_relaxed))
        return;
    const DWORD now = GetTickCount();
    std::lock_guard<std::mutex> lock(g_Lock);
    for (Npc& n : g_Npcs)
        n.near_ = false;
    for (const auto& [index, client] : npcs)
    {
        auto it = std::find_if(g_Npcs.begin(), g_Npcs.end(), [&](const Npc& n) { return n.index == index && n.client == client; });
        if (it == g_Npcs.end())
        {
            g_Npcs.emplace_back();
            it = g_Npcs.end() - 1;
            it->index = index;
            it->client = client;
            it->ms = now;
        }
        it->near_ = true;
    }
    g_Npcs.erase(std::remove_if(g_Npcs.begin(), g_Npcs.end(), [&](const Npc& n) { return !n.near_ && now - n.ms > kForgetMs; }), g_Npcs.end());
    g_Known.store(static_cast<int>(g_Npcs.size()), std::memory_order_relaxed);
}

bool NpcTouch::IsNear(int index)
{
    if (index <= 0 || !g_Known.load(std::memory_order_relaxed))
        return false;
    const uint32_t frame = EngineOffHand::g_FrameTick.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_Lock);
    for (const Npc& n : g_Npcs)
        if (n.index == index && n.near_)
            return n.boxes.empty() || n.frame != frame;   // once a frame: each eye and shadow draws it again
    return false;
}

void NpcTouch::NoteDrawn(int index, const unsigned char* hdr, const float (*bones)[3][4], int numBones, int hitboxSet)
{
    RawBox raw[kMostBoxes];
    const int count = hdr && bones ? ReadBoxes(hdr, hitboxSet, raw) : 0;
    std::vector<Box> boxes;
    boxes.reserve(count);
    Vector lo(FLT_MAX, FLT_MAX, FLT_MAX), hi(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (int i = 0; i < count; ++i)
    {
        float m[3][4];
        if (raw[i].bone < 0 || raw[i].bone >= numBones || !ReadBone(bones, raw[i].bone, m))
            continue;
        Box b;
        float mid[3];
        bool ok = true;
        for (int k = 0; k < 3; ++k)
        {
            b.ax[k] = Vector(m[0][k], m[1][k], m[2][k]);
            const float scale = b.ax[k].Length();   // a scaled model
            ok = ok && scale > 0.01f && scale < 100.f && raw[i].maxs[k] >= raw[i].mins[k];
            if (!ok)
                break;
            b.ax[k] = b.ax[k] * (1.f / scale);
            b.h[k] = (raw[i].maxs[k] - raw[i].mins[k]) * 0.5f * scale;
            mid[k] = (raw[i].maxs[k] + raw[i].mins[k]) * 0.5f;
        }
        if (!ok)
            continue;
        for (int r = 0; r < 3; ++r)
            b.c[r] = m[r][0] * mid[0] + m[r][1] * mid[1] + m[r][2] * mid[2] + m[r][3];
        if (!std::isfinite(b.c.x + b.c.y + b.c.z))
            continue;
        for (int r = 0; r < 3; ++r)
        {
            const float e = b.h[0] * std::fabs(b.ax[0][r]) + b.h[1] * std::fabs(b.ax[1][r]) + b.h[2] * std::fabs(b.ax[2][r]);
            lo[r] = std::min(lo[r], b.c[r] - e);
            hi[r] = std::max(hi[r], b.c[r] + e);
        }
        boxes.push_back(b);
    }
    static std::atomic<int> s_logs{ 0 };
    std::lock_guard<std::mutex> lock(g_Lock);
    for (Npc& n : g_Npcs)
        if (n.index == index && n.near_)
        {
            if (n.boxes.empty() && !boxes.empty() && s_logs++ < 12)
                Game::logMsg("Hands at characters: entity %d has %d hitboxes, %.0f x %.0f x %.0f u", index, static_cast<int>(boxes.size()),
                    hi.x - lo.x, hi.y - lo.y, hi.z - lo.z);
            n.frame = EngineOffHand::g_FrameTick.load(std::memory_order_relaxed);
            n.boxes.swap(boxes);
            n.lo = lo;
            n.hi = hi;
            n.ms = GetTickCount();
            return;
        }
}

bool NpcTouch::Has(const void* client)
{
    if (!client || !g_Known.load(std::memory_order_relaxed))
        return false;
    std::lock_guard<std::mutex> lock(g_Lock);
    for (const Npc& n : g_Npcs)
        if (n.client == client && n.near_)
            return !n.boxes.empty();
    return false;
}

bool NpcTouch::ClipToBox(const Box& box, const Ray_t& ray, CGameTrace& tr, const void* ent, int hitbox)
{
    const Vector p = ray.m_Start, d = ray.m_Delta;
    float at = 0.f;
    Vector normal(0.f, 0.f, 0.f);
    bool inside = false;
    if (!Sweep(box, p, d, ray.m_Extents, at, normal, inside))
        return false;
    const float fraction = inside ? 0.f : std::max(0.f, at - kOffSurface / std::max(d.Length(), 0.001f));
    if (!inside && fraction >= tr.fraction)
        return false;
    tr.startsolid = inside;
    tr.fraction = fraction;
    tr.endpos = p + ray.m_StartOffset + d * fraction;
    tr.plane.normal = inside ? Vector(0.f, 0.f, 0.f) : normal;
    tr.plane.dist = tr.endpos.Dot(tr.plane.normal);
    tr.contents = CONTENTS_SOLID;
    tr.m_pEnt = const_cast<void*>(ent);
    tr.hitbox = hitbox;
    return true;
}

void NpcTouch::Clip(const Ray_t& ray, CGameTrace& tr)
{
    if (tr.startsolid || !g_Known.load(std::memory_order_relaxed))
        return;
    const Vector p = ray.m_Start, d = ray.m_Delta, e = ray.m_Extents;
    Vector lo, hi;
    for (int k = 0; k < 3; ++k)
    {
        lo[k] = std::min(p[k], p[k] + d[k]) - e[k];
        hi[k] = std::max(p[k], p[k] + d[k]) + e[k];
    }
    const DWORD now = GetTickCount();
    std::lock_guard<std::mutex> lock(g_Lock);
    for (const Npc& n : g_Npcs)
    {
        if (!Usable(n, now) || Apart(lo, hi, n))
            continue;
        for (size_t i = 0; i < n.boxes.size(); ++i)
        {
            if (ClipToBox(n.boxes[i], ray, tr, n.client, static_cast<int>(i)) && tr.startsolid)
                return;
        }
    }
}

Vector NpcTouch::PushOut(const Vector& at, const Vector* parts, const float* half, int count)
{
    Vector sum(0.f, 0.f, 0.f);
    if (!g_Known.load(std::memory_order_relaxed))
        return sum;
    const DWORD now = GetTickCount();
    std::lock_guard<std::mutex> lock(g_Lock);
    for (int it = 0; it < 12; ++it)
    {
        float deepest = 0.f;
        Vector push(0.f, 0.f, 0.f);
        for (const Npc& n : g_Npcs)
            for (int i = 0; i < count && Usable(n, now); ++i)
            {
                const Vector p = at + sum + parts[i], e(half[i], half[i], half[i]);
                if (Apart(p - e, p + e, n))
                    continue;
                for (const Box& b : n.boxes)
                {
                    float least = FLT_MAX;
                    Vector out(0.f, 0.f, 0.f);
                    const Vector from = p - b.c;
                    const bool in = EachAxis(b, [&](const Vector& x) {
                        const float s = from.Dot(x), depth = Reach(b, e, x) - std::fabs(s);
                        if (depth < least)
                        {
                            least = depth;
                            out = x * (s < 0.f ? -1.f : 1.f);
                        }
                        return depth > 0.f;
                    });
                    if (!in)
                        continue;
                    if (i == 0 && least > kPushDeepest)
                        return Vector(0.f, 0.f, 0.f);
                    if (least <= kPushDeepest && least > deepest)
                    {
                        deepest = least;
                        push = out * (least + kOffSurface);
                    }
                }
            }
        if (deepest <= 0.f)
            return sum;
        sum += push;
        if (sum.Length() > 2.f * kPushDeepest)
            break;
    }
    return Vector(0.f, 0.f, 0.f);   // wedged between two parts: let through
}
