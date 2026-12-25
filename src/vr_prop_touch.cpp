#include "vr_prop_touch.h"
#include "vr_prop_weight.h"

#include <cmath>
#include <unordered_set>

namespace PropTouch
{
    using namespace FingerFit;
    using PropWeight::Inverse;
    using PropWeight::Turned;
    using PropWeight::TurnBetween;

    namespace
    {
        constexpr float kSkin = 0.1f;       // they stop this far from each other
        constexpr float kStep = 0.2f;       // the longest way in one step ...
        constexpr int kMaxSteps = 10;
        constexpr float kLook = 0.5f;       // ... and how deep a point is still found under the surface
        constexpr int kTries = 3;           // a step
        constexpr size_t kMaxPoints = 300;
        constexpr float kLeft = 0.6f;       // still so far in each other after all of it: squeezed through

        V3 Flip(V3 p, bool mirrored)
        {
            if (mirrored)
                p.y = -p.y;
            return p;
        }

        // Points of one on the other's surface or under it, in the room.
        struct Contacts
        {
            V3 at, push;            // weighted by depth
            float weight = 0.f, deepest = 0.f;
            V3 deepAt, deepPush;
            std::vector<std::pair<V3, float>> all;   // the way out x 1, depth
            void Add(const V3& p, const V3& out, float depth)
            {
                at = at + p * depth;
                push = push + out * depth;
                weight += depth;
                if (depth > deepest)
                {
                    deepest = depth;
                    deepAt = p;
                    deepPush = out;
                }
                all.push_back({ out, depth });
            }
        };

        // sign: 1 = a push out of `other` moves the first body, -1 = the second. close: those of near_ worth another look
        // after a push.
        void Collect(const Solid& mine, const std::vector<int>& near_, const M34& myProp, const Solid& other, const M34& itsProp, float sign, Contacts& c,
            std::vector<int>* close)
        {
            const V3 lo = other.mesh->lo, hi = other.mesh->hi;
            const M34 rel = Mul(Inverse(itsProp), myProp);
            for (const int i : near_)
            {
                const V3 p = Flip(rel.Point(mine.points[static_cast<size_t>(i)]), other.mirrored);
                PropGrip::Mesh::Hit h;
                if (p.x < lo.x - kLook || p.x > hi.x + kLook || p.y < lo.y - kLook || p.y > hi.y + kLook || p.z < lo.z - kLook || p.z > hi.z + kLook
                    || !other.mesh->Nearest(p, kLook, h))
                    continue;
                if (close)
                    close->push_back(i);
                const bool in = other.mesh->Inside(p);
                const float depth = in ? kSkin + h.d : kSkin - h.d;
                if (depth <= 0.f)
                    continue;
                const V3 out = h.d > 1e-4f ? Unit(p - h.at) * (in ? -1.f : 1.f) : h.normal;
                c.Add(myProp.Point(mine.points[static_cast<size_t>(i)]), itsProp.Dir(Flip(out, other.mirrored)) * sign, depth);
            }
        }

        // The points of one that can come to the other at all.
        std::vector<int> Near(const Solid& mine, const M34& myProp, const Solid& other, const M34& itsProp, float way)
        {
            const M34 rel = Mul(Inverse(itsProp), myProp);
            const V3 lo = other.mesh->lo, hi = other.mesh->hi;
            std::vector<int> out;
            for (size_t i = 0; i < mine.points.size(); ++i)
            {
                const V3 p = Flip(rel.Point(mine.points[i]), other.mirrored);
                if (p.x > lo.x - way && p.x < hi.x + way && p.y > lo.y - way && p.y < hi.y + way && p.z > lo.z - way && p.z < hi.z + way)
                    out.push_back(static_cast<int>(i));
            }
            return out;
        }

        // The nearest any of them is to the other, up to `most`.
        float Gap(const Solid& mine, const std::vector<int>& near_, const M34& myProp, const Solid& other, const M34& itsProp, float most)
        {
            const M34 rel = Mul(Inverse(itsProp), myProp);
            for (const int i : near_)
                most = std::min(most, other.mesh->Distance(Flip(rel.Point(mine.points[static_cast<size_t>(i)]), other.mirrored), most));
            return most;
        }

        void Push(Body& b, const V3& at, const V3& by)
        {
            const V3 r = at - b.to.Origin();
            b.to.Move(by * (1.f / b.kg));
            b.to = Turned(b.to, Cross(r, by) * (1.f / b.inertia));
        }
        float Give(const Body& b, const V3& at, const V3& n)
        {
            const V3 t = Cross(at - b.to.Origin(), n);
            return 1.f / b.kg + Dot(t, t) / b.inertia;
        }
    }

    std::shared_ptr<const Solid> MakeSolid(std::shared_ptr<const PropGrip::Mesh> mesh, bool mirrored)
    {
        if (!mesh || mesh->Empty())
            return nullptr;
        auto s = std::make_shared<Solid>();
        s->mirrored = mirrored;
        s->mid = Flip((mesh->lo + mesh->hi) * 0.5f, mirrored);
        s->radius = mesh->Radius();
        // As close together as the count allows: edges and corners first, they are what meets.
        for (float apart = std::max(0.5f, s->radius / 14.f);; apart *= 1.35f)
        {
            std::unordered_set<uint64_t> used;
            s->points.clear();
            auto add = [&](const V3& p) {
                const auto cell = [&](float v) { return static_cast<uint64_t>(static_cast<int64_t>(std::floor(v / apart)) + 0x80000) & 0xFFFFF; };
                if (used.insert(cell(p.x) | cell(p.y) << 20 | cell(p.z) << 40).second)
                    s->points.push_back(Flip(p, mirrored));
                return s->points.size() <= kMaxPoints;
            };
            bool fits = true;
            for (int pass = 0; pass < 3 && fits; ++pass)
                for (size_t i = 0; i < mesh->Triangles() && fits; ++i)
                {
                    V3 v[3];
                    mesh->Triangle(i, v[0], v[1], v[2]);
                    if (pass == 0)
                        fits = add(v[0]) && add(v[1]) && add(v[2]);
                    else if (pass == 1)
                        for (int e = 0; e < 3 && fits; ++e)
                        {
                            const V3 way = v[(e + 1) % 3] - v[e];
                            const int n = static_cast<int>(Len(way) / apart);
                            for (int k = 1; k < n && fits; ++k)
                                fits = add(v[e] + way * (static_cast<float>(k) / n));
                        }
                    else
                    {
                        const V3 ab = v[1] - v[0], ac = v[2] - v[0];
                        const int n = static_cast<int>(std::max(Len(ab), Len(ac)) / apart);
                        for (int x = 1; x < n && fits; ++x)
                            for (int y = 1; x + y < n && fits; ++y)
                                fits = add(v[0] + ab * (static_cast<float>(x) / n) + ac * (static_cast<float>(y) / n));
                    }
                }
            if (fits)
                break;
        }
        s->mesh = std::move(mesh);
        return s;
    }

    std::shared_ptr<const Solid> MakeBox(const V3& centre, const V3& size)
    {
        const V3 h = size * 0.5f;
        std::vector<V3> v;
        for (int i = 0; i < 8; ++i)
            v.push_back(centre + V3{ i & 1 ? h.x : -h.x, i & 2 ? h.y : -h.y, i & 4 ? h.z : -h.z });
        auto mesh = std::make_shared<PropGrip::Mesh>();
        mesh->Build(v, { 0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5 });
        return MakeSolid(mesh, false);
    }

    Met Meet(Body& a, Body& b)
    {
        Met met;
        Body* const both[2] = { &a, &b };
        const M34 want[2] = { a.to, b.to };
        V3 move[2], turn[2], mid[2];
        float reach = 0.f, turned = 0.f;
        for (int i = 0; i < 2; ++i)
        {
            move[i] = want[i].Origin() - both[i]->from.Origin();
            turn[i] = TurnBetween(both[i]->from, want[i]);
            mid[i] = Mul(both[i]->from, both[i]->hold).Point(both[i]->solid->mid);
            reach += both[i]->solid->radius;
            turned += Len(turn[i]) * (Len(mid[i] - both[i]->from.Origin()) + both[i]->solid->radius);
        }
        const float way = Len(move[0] - move[1]) + turned;
        if (!std::isfinite(way) || Len(mid[0] - mid[1]) > reach + way + kSkin)
            return met;
        const M34 at0 = Mul(a.from, a.hold), at1 = Mul(b.from, b.hold);
        const std::vector<int> near0 = Near(*a.solid, at0, *b.solid, at1, way + 1.f), near1 = Near(*b.solid, at1, *a.solid, at0, way + 1.f);
        if (near0.empty() && near1.empty())
            return met;
        // The part of the way before they can touch goes in one.
        const float apart = Gap(*b.solid, near1, at1, *a.solid, at0, Gap(*a.solid, near0, at0, *b.solid, at1, way + 2.f * kSkin)) - 2.f * kSkin;
        if (apart >= way)
            return met;
        const float free = way > 1e-4f ? std::max(apart, 0.f) / way : 0.f;
        const int steps = std::clamp(static_cast<int>(std::ceil(way * (1.f - free) / kStep)), 1, kMaxSteps);
        a.to = a.from;
        b.to = b.from;
        for (int i = 0; i < 2; ++i)
        {
            both[i]->to.Move(move[i] * free);
            both[i]->to = Turned(both[i]->to, turn[i] * free);
        }
        for (int s = 0; s < steps; ++s)
        {
            for (int i = 0; i < 2; ++i)
            {
                both[i]->to.Move(move[i] * ((1.f - free) / steps));
                both[i]->to = Turned(both[i]->to, turn[i] * ((1.f - free) / steps));
            }
            std::vector<int> close0, close1;
            for (int t = 0; t <= kTries; ++t)
            {
                if (t == kTries && s + 1 < steps)
                    break;
                Contacts c;
                const M34 p0 = Mul(a.to, a.hold), p1 = Mul(b.to, b.hold);
                Collect(*a.solid, t ? close0 : near0, p0, *b.solid, p1, 1.f, c, t ? nullptr : &close0);
                Collect(*b.solid, t ? close1 : near1, p1, *a.solid, p0, -1.f, c, t ? nullptr : &close1);
                if (c.weight <= 0.f)
                    break;
                met.on = true;
                if (t == kTries)
                {
                    met.in = s + 1 == steps && c.deepest > kLeft;
                    break;
                }
                V3 at = c.at * (1.f / c.weight), n = c.push * (1.f / c.weight);
                float depth = 0.f;
                if (Len(n) < 0.35f)   // held between two sides: the deeper one first
                {
                    at = c.deepAt;
                    n = c.deepPush;
                    depth = c.deepest;
                }
                else
                {
                    n = Unit(n);
                    for (const auto& one : c.all)
                        depth = std::max(depth, one.second * Dot(one.first, n));
                }
                const V3 by = n * (depth / (Give(a, at, n) + Give(b, at, n)));
                Push(a, at, by);
                Push(b, at, by * -1.f);
                met.at = at;
                met.into = n;
            }
        }
        if (!met.on)
        {
            a.to = want[0];
            b.to = want[1];
        }
        return met;
    }

    bool Inside(const Body& a, const Body& b)
    {
        const M34 p0 = Mul(a.to, a.hold), p1 = Mul(b.to, b.hold);
        if (Len(p0.Point(a.solid->mid) - p1.Point(b.solid->mid)) > a.solid->radius + b.solid->radius)
            return false;
        auto in = [](const Solid& mine, const M34& myProp, const Solid& other, const M34& itsProp) {
            const M34 rel = Mul(Inverse(itsProp), myProp);
            for (const int i : Near(mine, myProp, other, itsProp, 0.f))
                if (other.mesh->Inside(Flip(rel.Point(mine.points[static_cast<size_t>(i)]), other.mirrored)))
                    return true;
            return false;
        };
        return in(*a.solid, p0, *b.solid, p1) || in(*b.solid, p1, *a.solid, p0);
    }
}
