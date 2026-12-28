#include "vr_prop_grip.h"

#include <array>

namespace PropGrip
{
    using namespace FingerFit;

    namespace
    {
        constexpr float kPi = 3.14159265f;
        constexpr float kOpenKnuckle = 0.75f;   // an open finger's knuckle: this share of the way to straight (all of it lies a little behind the palm)
        float Rad(float d) { return d * kPi / 180.f; }
        float Deg(float r) { return r * 180.f / kPi; }
        V3 Min(const V3& a, const V3& b) { return { std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z) }; }
        V3 Max(const V3& a, const V3& b) { return { std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z) }; }

        float BoxDist2(const V3& lo, const V3& hi, const V3& p)
        {
            const float x = std::max({ lo.x - p.x, 0.f, p.x - hi.x }), y = std::max({ lo.y - p.y, 0.f, p.y - hi.y }), z = std::max({ lo.z - p.z, 0.f, p.z - hi.z });
            return x * x + y * y + z * z;
        }

        // Nearest point of a triangle (a, a + ab, a + ac) to p, from a.
        V3 NearestOnTri(const V3& ab, const V3& ac, const V3& ap)
        {
            const float d1 = Dot(ab, ap), d2 = Dot(ac, ap);
            if (d1 <= 0.f && d2 <= 0.f)
                return {};
            const V3 bp = ap - ab;
            const float d3 = Dot(ab, bp), d4 = Dot(ac, bp);
            if (d3 >= 0.f && d4 <= d3)
                return ab;
            const float vc = d1 * d4 - d3 * d2;
            if (vc <= 0.f && d1 >= 0.f && d3 <= 0.f)
                return ab * (d1 / std::max(d1 - d3, 1e-12f));
            const V3 cp = ap - ac;
            const float d5 = Dot(ab, cp), d6 = Dot(ac, cp);
            if (d6 >= 0.f && d5 <= d6)
                return ac;
            const float vb = d5 * d2 - d1 * d6;
            if (vb <= 0.f && d2 >= 0.f && d6 <= 0.f)
                return ac * (d2 / std::max(d2 - d6, 1e-12f));
            const float va = d3 * d6 - d5 * d4;
            if (va <= 0.f && d4 - d3 >= 0.f && d5 - d6 >= 0.f)
                return ab + (ac - ab) * ((d4 - d3) / std::max((d4 - d3) + (d5 - d6), 1e-12f));
            const float s = va + vb + vc;
            if (s < 1e-12f)
                return ab;
            return ab * (vb / s) + ac * (vc / s);
        }

        M34 Turn(const V3& axis, float a)   // about a unit axis through the origin
        {
            const float c = std::cos(a), s = std::sin(a), t = 1.f - c;
            const V3& u = axis;
            M34 o;
            o.m[0][0] = t * u.x * u.x + c;       o.m[0][1] = t * u.x * u.y - s * u.z; o.m[0][2] = t * u.x * u.z + s * u.y;
            o.m[1][0] = t * u.x * u.y + s * u.z; o.m[1][1] = t * u.y * u.y + c;       o.m[1][2] = t * u.y * u.z - s * u.x;
            o.m[2][0] = t * u.x * u.z - s * u.y; o.m[2][1] = t * u.y * u.z + s * u.x; o.m[2][2] = t * u.z * u.z + c;
            return o;
        }
        // The shortest turn from one unit direction to another, at most `most` radians of it.
        M34 TurnTo(const V3& from, const V3& to, float most)
        {
            const V3 x = Cross(from, to);
            const float s = Len(x), c = Dot(from, to);
            if (s < 1e-4f)
                return M34{};
            return Turn(x * (1.f / s), std::min(std::atan2(s, c), most));
        }
        float TurnAngle(const M34& a, const M34& b)   // between two rigid poses
        {
            float t = 0.f;
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    t += a.m[r][c] * b.m[r][c];
            return std::acos(std::clamp((t - 1.f) * 0.5f, -1.f, 1.f));
        }
        // `pose` turned by `turn` with `about` (hand frame) staying where it is.
        M34 TurnedAbout(const M34& pose, const M34& turn, const V3& about)
        {
            M34 o = Mul(turn, pose);
            const V3 p = turn.Dir(pose.Origin() - about) + about;
            o.m[0][3] = p.x;
            o.m[1][3] = p.y;
            o.m[2][3] = p.z;
            return o;
        }
    }

    // ---- mesh ----

    void Mesh::Build(const std::vector<V3>& v, const std::vector<int>& t)
    {
        m_Tri.clear();
        m_Node.clear();
        lo = { 1e9f, 1e9f, 1e9f };
        hi = { -1e9f, -1e9f, -1e9f };
        std::vector<Tri> in;
        in.reserve(t.size() / 3);
        for (size_t i = 0; i + 2 < t.size(); i += 3)
        {
            const V3 &a = v[t[i]], &b = v[t[i + 1]], &c = v[t[i + 2]];
            const V3 ab = b - a, ac = c - a;
            if (Dot(Cross(ab, ac), Cross(ab, ac)) < 1e-12f)
                continue;
            in.push_back({ a, ab, ac });
            for (const V3* p : { &a, &b, &c })
            {
                lo = Min(lo, *p);
                hi = Max(hi, *p);
            }
        }
        if (in.empty())
            return;
        std::vector<int> order(in.size());
        for (size_t i = 0; i < order.size(); ++i)
            order[i] = static_cast<int>(i);
        m_Tri = in;
        m_Node.reserve(in.size());
        Split(order, 0, static_cast<int>(order.size()));
        for (size_t i = 0; i < order.size(); ++i)
            m_Tri[i] = in[order[i]];
    }

    int Mesh::Split(std::vector<int>& order, int first, int count)
    {
        const int at = static_cast<int>(m_Node.size());
        m_Node.emplace_back();
        Node n;
        n.lo = { 1e9f, 1e9f, 1e9f };
        n.hi = { -1e9f, -1e9f, -1e9f };
        V3 mlo = n.lo, mhi = n.hi, sum;
        float area = 0.f;
        auto middle = [&](int i) { const Tri& t = m_Tri[i]; return t.a + (t.ab + t.ac) * (1.f / 3.f); };
        for (int i = first; i < first + count; ++i)
        {
            const Tri& t = m_Tri[order[i]];
            for (const V3& p : { t.a, t.a + t.ab, t.a + t.ac })
            {
                n.lo = Min(n.lo, p);
                n.hi = Max(n.hi, p);
            }
            const V3 m = middle(order[i]), x = Cross(t.ab, t.ac) * 0.5f;
            mlo = Min(mlo, m);
            mhi = Max(mhi, m);
            n.dip = n.dip + x;
            sum = sum + m * Len(x);
            area += Len(x);
        }
        n.mid = sum * (1.f / std::max(area, 1e-9f));
        const V3 far = Max(n.hi - n.mid, n.mid - n.lo);
        n.reach = Len(far);
        n.first = first;
        n.count = count;
        if (count > 4)
        {
            const V3 e = mhi - mlo;
            const int ax = e.x >= e.y && e.x >= e.z ? 0 : e.y >= e.z ? 1 : 2;
            const int half = count / 2;
            std::nth_element(order.begin() + first, order.begin() + first + half, order.begin() + first + count, [&](int a, int b) {
                const V3 p = middle(a), q = middle(b);
                return (&p.x)[ax] < (&q.x)[ax];
            });
            Split(order, first, half);   // the left child is the next node
            n.left = Split(order, first + half, count - half);   // ... and this the right one
        }
        m_Node[at] = n;
        return at;
    }

    bool Mesh::Nearest(const V3& p, float most, Hit& out) const
    {
        if (m_Tri.empty())
            return false;
        float best = most * most;
        int tri = -1;
        V3 at;
        int stack[64], n = 0;
        stack[n++] = 0;
        while (n)
        {
            const int i = stack[--n];
            const Node& nd = m_Node[i];
            if (BoxDist2(nd.lo, nd.hi, p) >= best)
                continue;
            if (nd.left < 0)
            {
                for (int t = nd.first; t < nd.first + nd.count; ++t)
                {
                    const V3 ap = p - m_Tri[t].a, q = NearestOnTri(m_Tri[t].ab, m_Tri[t].ac, ap), d = ap - q;
                    const float d2 = Dot(d, d);
                    if (d2 < best)
                    {
                        best = d2;
                        tri = t;
                        at = m_Tri[t].a + q;
                    }
                }
                continue;
            }
            const int a = i + 1, b = nd.left;
            const bool aFirst = BoxDist2(m_Node[a].lo, m_Node[a].hi, p) < BoxDist2(m_Node[b].lo, m_Node[b].hi, p);
            if (n + 2 <= 64)
            {
                stack[n++] = aFirst ? b : a;
                stack[n++] = aFirst ? a : b;
            }
        }
        if (tri < 0)
            return false;
        out.d = std::sqrt(best);
        out.at = at;
        out.normal = Unit(Cross(m_Tri[tri].ab, m_Tri[tri].ac));
        if (Dot(out.normal, p - at) < 0.f)
            out.normal = out.normal * -1.f;
        return true;
    }

    float Mesh::Distance(const V3& p, float most) const
    {
        Hit h;
        return Nearest(p, most, h) ? h.d : most;
    }

    // How often the surface goes round p (1 inside a closed mesh, 0 outside): exact near by, far groups as one sheet.
    float Mesh::Turns(const V3& p) const
    {
        float far = 0.f;
        // The near triangles' half angles are added as a product of (cos, sin) pairs with the full turns counted: one atan2 in all.
        float re = 1.f, im = 0.f;
        int turns = 0;
        int stack[64], n = 0;
        stack[n++] = 0;
        while (n)
        {
            const int i = stack[--n];
            const Node& nd = m_Node[i];
            const V3 d = nd.mid - p;
            const float l = Len(d);
            if (l > nd.reach * 2.f)
            {
                far += Dot(nd.dip, d) / (l * l * l);
                continue;
            }
            if (nd.left >= 0 && n + 2 <= 64)
            {
                stack[n++] = nd.left;
                stack[n++] = i + 1;
                continue;
            }
            for (int t = nd.first; t < nd.first + nd.count; ++t)
            {
                const V3 a = m_Tri[t].a - p, b = a + m_Tri[t].ab, c = a + m_Tri[t].ac;
                const float la = Len(a), lb = Len(b), lc = Len(c);
                float y = Dot(a, Cross(b, c)), x = la * lb * lc + Dot(a, b) * lc + Dot(b, c) * la + Dot(c, a) * lb;
                const float s = std::max(std::fabs(x), std::fabs(y));
                if (s < 1e-20f)
                    continue;
                x /= s;
                y /= s;
                const float r2 = re * x - im * y, i2 = re * y + im * x;
                if (im > 0.f && y > 0.f && i2 <= 0.f)
                    ++turns;
                else if (im < 0.f && y < 0.f && i2 >= 0.f)
                    --turns;
                const float q = 1.f / std::max(std::fabs(r2), std::fabs(i2));
                re = r2 * q;
                im = i2 * q;
            }
        }
        return (far + 2.f * (std::atan2(im, re) + 2.f * kPi * turns)) / (4.f * kPi);
    }

    bool Mesh::Inside(const V3& p) const
    {
        if (m_Tri.empty() || BoxDist2(lo, hi, p) > 0.f)
            return false;
        return std::fabs(Turns(p)) > 0.5f;
    }

    bool Mesh::Ray(const V3& from, const V3& dir, float most, Hit& out) const
    {
        if (m_Tri.empty())
            return false;
        const V3 inv{ 1.f / (std::fabs(dir.x) > 1e-7f ? dir.x : 1e-7f), 1.f / (std::fabs(dir.y) > 1e-7f ? dir.y : 1e-7f), 1.f / (std::fabs(dir.z) > 1e-7f ? dir.z : 1e-7f) };
        float best = most;
        int tri = -1;
        int stack[64], n = 0;
        stack[n++] = 0;
        while (n)
        {
            const int i = stack[--n];
            const Node& nd = m_Node[i];
            const V3 a = nd.lo - from, b = nd.hi - from;
            const float x0 = a.x * inv.x, x1 = b.x * inv.x, y0 = a.y * inv.y, y1 = b.y * inv.y, z0 = a.z * inv.z, z1 = b.z * inv.z;
            const float t0 = std::max({ std::min(x0, x1), std::min(y0, y1), std::min(z0, z1), 0.f });
            const float t1 = std::min({ std::max(x0, x1), std::max(y0, y1), std::max(z0, z1), best });
            if (t0 > t1)
                continue;
            if (nd.left >= 0 && n + 2 <= 64)
            {
                stack[n++] = nd.left;
                stack[n++] = i + 1;
                continue;
            }
            for (int t = nd.first; t < nd.first + nd.count; ++t)
            {
                const Tri& q = m_Tri[t];
                const V3 h = Cross(dir, q.ac);
                const float det = Dot(q.ab, h);
                if (std::fabs(det) < 1e-9f)
                    continue;
                const V3 s = from - q.a;
                const float u = Dot(s, h) / det;
                if (u < 0.f || u > 1.f)
                    continue;
                const V3 g = Cross(s, q.ab);
                const float v = Dot(dir, g) / det, d = Dot(q.ac, g) / det;
                if (v < 0.f || u + v > 1.f || d < 0.f || d >= best)
                    continue;
                best = d;
                tri = t;
            }
        }
        if (tri < 0)
            return false;
        out.d = best;
        out.at = from + dir * best;
        out.normal = Unit(Cross(m_Tri[tri].ab, m_Tri[tri].ac));
        if (Dot(out.normal, dir) > 0.f)
            out.normal = out.normal * -1.f;
        return true;
    }

    // ---- glove ----

    void Hand::Finish(const M34& gloveToHand, std::vector<V3> (&all)[5][3], const std::vector<V3>& others)
    {
        ok = false;
        if (!base.ok || others.empty())
            return;
        world = gloveToHand;
        size = Len(world.Dir({ 1.f, 0.f, 0.f }));
        k = Unit(world.Dir(base.knuckles));
        f = Unit(world.Dir(base.fingers));
        n = Unit(world.Dir(base.out));
        for (int a = 0; a < 5; ++a)
        {
            for (int g = 0; g < 3; ++g)
            {
                const M34 to = FingerFit::Hand::Inverse(base.bind[base.joint[a][g]]);
                skin[a][g] = FingerFit::Hand::Spread(all[a][g], kSkin);
                if (skin[a][g].empty())
                    return;
                this->rest[a][g] = to;
                V3 l{ 1e9f, 1e9f, 1e9f }, h{ -1e9f, -1e9f, -1e9f };
                for (V3& p : skin[a][g])
                {
                    p = to.Point(p);
                    l = Min(l, p);
                    h = Max(h, p);
                }
                ball[a][g] = (l + h) * 0.5f;
                ballR[a][g] = 0.f;
                for (const V3& p : skin[a][g])
                    ballR[a][g] = std::max(ballR[a][g], Len(p - ball[a][g]) * size);
                // The turn that lays this part in line with the one before it.
                const M34& l0 = base.local[a][g];
                const V3 bone = Unit((g < 2 ? base.local[a][g + 1] : base.local[a][2]).Origin());
                const V3 want = Unit(l0.Origin());
                const V3 in{ l0.m[0][0] * want.x + l0.m[1][0] * want.y + l0.m[2][0] * want.z, l0.m[0][1] * want.x + l0.m[1][1] * want.y + l0.m[2][1] * want.z,
                    l0.m[0][2] * want.x + l0.m[1][2] * want.y + l0.m[2][2] * want.z };
                const V3 x = Cross(bone, in);
                stretch[a][g] = Unit(x);
                stretchBy[a][g] = std::min(std::atan2(Len(x), Dot(bone, in)), 1.f);
            }
            for (int j = 0; j < 3; ++j)
                for (int g = j; g < 3; ++g)
                {
                    float r = 0.f;
                    for (const V3& p : skin[a][g])
                        r = std::max(r, Len(p) * size);
                    for (int q = j + 1; q <= g; ++q)
                        r += Len(base.local[a][q].Origin()) * size;
                    reach[a][j][g] = r;
                }
            // The pad: the inner half of the last part, toward its end. The finger bends about its joint's z axis
            // (FingerFit::Hand::Pose), so "in" is across the bone and that axis.
            const V3 bone = Unit(base.local[a][2].Origin());
            V3 in = Unit(Cross({ 0.f, 0.f, a ? -1.f : 1.f }, bone));
            float far = 0.f;
            for (const V3& p : skin[a][2])
                far = std::max(far, Dot(p, bone));
            V3 sum;
            int cnt = 0;
            for (const V3& p : skin[a][2])
                if (Dot(p - ball[a][2], in) > 0.f && Dot(p, bone) > far * 0.4f)
                {
                    sum = sum + p;
                    ++cnt;
                }
            pad[a] = cnt ? sum * (1.f / cnt) : ball[a][2];
        }
        palm.clear();
        for (const V3& p : FingerFit::Hand::Spread(others, 150))
            palm.push_back(world.Point(p));
        root.clear();
        for (int a = 1; a < 5; ++a)
        {
            const float open[3] = { -stretchBy[a][0] * kOpenKnuckle, 0.f, 0.f };
            M34 m[3];
            Pose(a, M34{}, open, 0.f, m);
            for (size_t i = 0; i < skin[a][0].size(); i += 2)
                root.push_back(m[0].Point(skin[a][0][i]));
        }
        // The palm's middle: half way from the wrist to the knuckles, on the skin.
        const V3 knuckle = world.Point(base.mid), wrist = world.Point(base.bind[base.parent0[2]].Origin());
        const V3 mid = wrist + (knuckle - wrist) * 0.62f;
        float skinAt = -1e9f;
        for (const V3& p : palm)
        {
            const V3 d = p - mid, side = d - n * Dot(d, n);
            if (Len(side) < 0.7f)
                skinAt = std::max(skinAt, Dot(d, n));
        }
        c = mid + n * (skinAt > -1e8f ? skinAt : 0.8f);
        ok = true;
    }

    void Hand::Pose(int f0, const M34& to, const float a[3], float swing, M34 out[3]) const
    {
        M34 m = Mul(to, Mul(world, base.bind[base.parent0[f0]]));
        for (int g = 0; g < 3; ++g)
        {
            m = Mul(m, base.local[f0][g]);
            if (f0 == 0 && g == 0 && swing != 0.f)
                m = Mul(m, RotY((base.right ? -1.f : 1.f) * Rad(swing)));
            if (a[g] < 0.f)
                m = Mul(m, Turn(stretch[f0][g], std::min(-a[g], stretchBy[f0][g])));
            else if (a[g] > 0.f)
                m = Mul(m, RotZ((f0 ? -1.f : 1.f) * a[g]));
            out[g] = m;
        }
    }

    const char* KindName(int kind)
    {
        static const char* const k[kKindCount] = { "none", "wrap", "pinch", "edge", "flat", "handle" };
        return kind >= 0 && kind < kKindCount ? k[kind] : "?";
    }

    // ---- the fit ----
    namespace
    {
        constexpr int kSkin = Hand::kSkin;
        constexpr float kTouch = 0.025f;     // units between skin and surface when a finger stops
        constexpr float kTouching = 0.14f;   // at most this far from the surface counts as touching
        constexpr float kFingerR = 0.36f;    // a finger's thickness for the thumb that lies over it
        constexpr float kFull[3] = { 1.32f, 1.44f, 1.03f };   // most a finger joint bends (FingerFit's 1.15 of kMaxCurl)
        // The thumb stops where a relaxed one does: further round, its root kinks out of the hand (user: on cans it bent too far).
        constexpr float kThumbFull[3] = { 0.5f, 0.7f, 0.6f };
        constexpr float kThumbSwing = 82.f, kThumbEasySwing = 54.f;
        constexpr float kRelaxed[3] = { 0.33f, 0.36f, 0.24f };

        constexpr float kNoHold = 9.f;      // a cost above this is no hold: better the hand as it is without a fit

        struct Contact { bool touch = false; float gap = 9.f; V3 normal, at; };

        struct Eval
        {
            float cost = 1e9f;
            M34 prop;
            float bend[5][3]{};
            float swing = 0.f;
            Contact on[5];
            float palm = 0.f;        // how much of the palm lies on the surface, 0..1
            V3 palmN;
            bool blocked[5]{};
            float around = 0.f;      // how well the grip closes round it, 0..1
        };

        class Fitter
        {
        public:
            Fitter(const Hand& hand, const Mesh& mesh, const Grab& grab) : H(hand), M(mesh), G(grab), m_Cell(kCells * kCells * kCells, 0.f) {}
            bool Run(Hold& out, const std::function<void(const Hold&)>& early);
            void Put(const Eval& e, Hold& out) const;
            int tries = 0;

        private:
            const Hand& H;
            const Mesh& M;
            const Grab& G;
            M34 m_Start;             // the grab, brought to the palm when it was out of reach
            V3 m_Anchor;             // the grabbed spot, prop space
            V3 m_AnchorN;            // ... and the way its surface faces
            float m_TurnWall = 1.6f; // more turn than this many times m_TurnMax is out of the question
            float m_TurnMax = 0.6f, m_MoveMax = 3.f;
            bool m_Far = false;
            float m_Thin = 1e9f;     // thickness behind the grabbed spot
            bool m_Bar = false;
            V3 m_BarAxis;
            float m_Small = 0.f;     // 1 = fits in the hand, 0 = does not
            size_t m_Points = 14;    // skin points looked at per part: half of them while searching, all for the hold that wins

            // The distance at the middle of small cells round the grabbed spot, filled in as they are asked for (0 = not yet;
            // below 0 = inside). The tries differ by little, so most questions are answered by a cell seen before.
            static constexpr int kCells = 44;
            static constexpr float kCell = 0.4f;
            mutable std::vector<float> m_Cell;
            V3 m_CellLo;
            // The signed distance at p's cell and how far p is from there. false = outside the cells.
            bool Cell(const V3& p, float& d, float& off) const
            {
                const V3 q = (p - m_CellLo) * (1.f / kCell);
                if (!(q.x >= 0.f && q.y >= 0.f && q.z >= 0.f && q.x < kCells && q.y < kCells && q.z < kCells))
                    return false;
                const int x = static_cast<int>(q.x), y = static_cast<int>(q.y), z = static_cast<int>(q.z);
                float& c = m_Cell[(z * kCells + y) * kCells + x];
                const V3 mid = m_CellLo + V3{ x + 0.5f, y + 0.5f, z + 0.5f } * kCell;
                if (c == 0.f)
                {
                    c = std::max(M.Distance(mid, 4.f), 1e-6f);
                    // In or out as the cell next to it, when no surface can lie between the two.
                    const int next[6] = { x > 0 ? -1 : 0, x + 1 < kCells ? 1 : 0, y > 0 ? -kCells : 0, y + 1 < kCells ? kCells : 0,
                        z > 0 ? -kCells * kCells : 0, z + 1 < kCells ? kCells * kCells : 0 };
                    float seen = 0.f;
                    for (const int o : next)
                        if (o && std::fabs((&c)[o]) + c > kCell * 1.01f && (&c)[o] != 0.f)
                            seen = (&c)[o];
                    if (seen != 0.f ? seen < 0.f : M.Inside(mid))
                        c = -c;
                }
                d = c;
                off = Len(p - mid);
                return true;
            }
            // Never more than the distance to the surface, and exact close to it. At most `most`.
            float Near(const V3& p, float most) const
            {
                float d, off;
                if (Cell(p, d, off))
                {
                    const float least = std::fabs(d) - off;
                    if (least >= most)
                        return most;
                    if (least > 0.2f)
                        return least;
                }
                return M.Distance(p, most);
            }
            bool In(const V3& p) const
            {
                float d, off;
                return Cell(p, d, off) && std::fabs(d) > off ? d < 0.f : M.Inside(p);
            }

            float PartDist(const M34& m, int f, int g, float most) const
            {
                const float r = H.ballR[f][g], d = Near(m.Point(H.ball[f][g]), most + r);
                if (d - r >= most)
                    return most;
                float best = most;
                for (size_t i = 0; i < H.skin[f][g].size() && i < m_Points; ++i)
                    best = std::min(best, Near(m.Point(H.skin[f][g][i]), best));
                return best;
            }
            struct Bone { V3 a, b; };
            // Closes joints from `from` on, lo -> hi, until a part touches; returns it (3 = none). at: the angles there.
            int Sweep(int f, const M34& to, const float lo[3], const float hi[3], float s0, float s1, int from, const std::vector<Bone>& bones,
                float at[3], float& swing) const;
            bool Clear(int f, const M34& to, const float a[3], float swing) const;
            void Finger(Eval& e, const M34& to, int f) const;
            void Thumb(Eval& e, const M34& to) const;
            void Settle(Eval& e, int f, const M34& to) const;
            void Judge(Eval& e) const;
            float Moved(const M34& prop) const;
            float Misses(const Eval& e, int from, V3* fingers, int* touching) const;
            bool Push(M34& prop) const;
            Eval Try(const M34& prop, bool push, float limit = 1e9f);   // gives up (cost 1e9) once it cannot be below limit
            void Refine(Eval& e, bool push, int rounds);
            void Look();
        };

        int Fitter::Sweep(int f, const M34& to, const float lo[3], const float hi[3], float s0, float s1, int from, const std::vector<Bone>& bones,
            float at[3], float& swing) const
        {
            float speed[3]{};
            for (int g = 0; g < 3; ++g)
            {
                for (int j = 0; j <= g; ++j)
                    speed[g] += std::fabs(hi[j] - lo[j]) * H.reach[f][j][g];
                speed[g] += Rad(std::fabs(s1 - s0)) * H.reach[f][0][g];
            }
            float t = 0.f, last = 0.f;
            int hit = 3;
            // Each skin point is at least this far from the surface; it is looked at again only once it may be the nearest.
            float room[3][kSkin]{};
            for (int i = 0; i < 48; ++i)
            {
                float a[3];
                for (int g = 0; g < 3; ++g)
                    a[g] = lo[g] + (hi[g] - lo[g]) * t;
                M34 m[3];
                H.Pose(f, to, a, s0 + (s1 - s0) * t, m);
                float step = 1.f;
                for (int g = from; g < 3; ++g)
                {
                    if (speed[g] < 1e-5f)
                        continue;
                    float d = std::min(step * speed[g] + kTouch, 6.f);
                    const size_t n = std::min(H.skin[f][g].size(), m_Points);
                    for (size_t q = 0; q < n; ++q)
                        if (room[g][q] < d)
                            d = room[g][q] = Near(m[g].Point(H.skin[f][g][q]), d);
                    if (g > 0 && !bones.empty())
                    {
                        const V3 mid = m[g].Point(H.ball[f][g]);
                        for (const Bone& b : bones)
                        {
                            const V3 e = b.b - b.a;
                            const float ee = 1.f / std::max(Dot(e, e), 1e-9f);
                            auto off = [&](const V3& p) { const V3 q = p - b.a; return Len(q - e * std::clamp(Dot(q, e) * ee, 0.f, 1.f)) - kFingerR; };
                            const float whole = off(mid) - H.ballR[f][g];
                            if (whole >= d)
                                continue;
                            if (whole > 0.3f)   // far enough to do without its single points
                                d = whole;
                            else
                                for (size_t q = 0; q < n; ++q)
                                    d = std::min(d, off(m[g].Point(H.skin[f][g][q])));
                        }
                    }
                    if (d <= kTouch)
                    {
                        hit = g;
                        step = 0.f;
                        break;
                    }
                    step = std::min(step, (d - kTouch) / speed[g]);
                }
                if (hit < 3)
                    break;
                last = t;
                if (t >= 1.f)
                    break;
                t = std::min(1.f, t + std::max(step, 0.008f));
                for (int g = from; g < 3; ++g)
                    for (float& r : room[g])
                        r -= (t - last) * speed[g];
            }
            for (int g = 0; g < 3; ++g)
                at[g] = lo[g] + (hi[g] - lo[g]) * last;
            swing = s0 + (s1 - s0) * last;
            return hit;
        }

        bool Fitter::Clear(int f, const M34& to, const float a[3], float swing) const
        {
            M34 m[3];
            H.Pose(f, to, a, swing, m);
            for (int g = 0; g < 3; ++g)
            {
                if (In(m[g].Point(H.ball[f][g])))
                    return false;
                if (Near(m[g].Point(H.ball[f][g]), H.ballR[f][g] + 0.02f) >= H.ballR[f][g] + 0.02f)
                    continue;
                if (PartDist(m[g], f, g, 0.03f) < 0.02f)
                    return false;
                // The first ones are the ones furthest apart (Spread): a surface right through the part has some of them behind it.
                for (size_t i = 0; i < H.skin[f][g].size() && i < 10; ++i)
                    if (In(m[g].Point(H.skin[f][g][i])))
                        return false;
            }
            return true;
        }

        void Fitter::Settle(Eval& e, int f, const M34& to) const
        {
            M34 m[3];
            H.Pose(f, to, e.bend[f], f ? 0.f : e.swing, m);
            Contact& c = e.on[f];
            c = Contact{};
            // Where the finger lies on it: the last part counts, then the middle one.
            for (int g = 2; g >= 1 && !c.touch; --g)
            {
                Mesh::Hit best;
                V3 from;
                for (size_t i = 0; i < H.skin[f][g].size() && i < m_Points; ++i)
                {
                    Mesh::Hit h;
                    const V3 q = m[g].Point(H.skin[f][g][i]);
                    if (Near(q, std::min(best.d, 6.f)) < std::min(best.d, 6.f) && M.Nearest(q, std::min(best.d, 6.f), h))
                    {
                        best = h;
                        from = q;
                    }
                }
                if (best.d < c.gap)
                {
                    c.gap = best.d;
                    c.at = e.prop.Point(best.at);
                    // Which way it holds against: from the surface to the middle of the finger there.
                    const V3 mid = m[g].Point(H.ball[f][g]) - best.at;
                    const V3 nn = Dot(best.normal, mid) < 0.f ? best.normal * -1.f : best.normal;
                    c.normal = e.prop.Dir(nn);
                }
                c.touch = c.gap <= kTouching;
            }
        }

        void Fitter::Finger(Eval& e, const M34& to, int f) const
        {
            float lo[3], a[3], swing = 0.f;
            for (int g = 0; g < 3; ++g)
                lo[g] = -H.stretchBy[f][g] * (g == 0 ? kOpenKnuckle : 1.f);
            static const std::vector<Bone> none;
            // A finger that starts in the mesh starts further closed.
            int start = 0;
            float from[3]{};
            for (; start < 5; ++start)
            {
                for (int g = 0; g < 3; ++g)
                    from[g] = lo[g] + (kFull[g] * 0.75f - lo[g]) * start * 0.25f;
                if (Clear(f, to, from, 0.f))
                    break;
            }
            if (start == 5)
            {
                e.blocked[f] = true;
                for (int g = 0; g < 3; ++g)
                    e.bend[f][g] = lo[g];
                return;
            }
            std::memcpy(a, from, sizeof(a));
            int fixed = 0;
            bool hit = false;
            while (fixed < 3)
            {
                float hi[3], l[3], at[3];
                for (int g = 0; g < 3; ++g)
                {
                    l[g] = a[g];
                    // A fingertip cannot bend far by itself.
                    hi[g] = g < fixed ? a[g] : fixed == 0 ? kFull[g] : std::min(kFull[g], std::max(a[g], (g ? std::max(a[g - 1], 0.f) : 0.f) + 0.75f));
                }
                const int part = Sweep(f, to, l, hi, 0.f, 0.f, fixed, none, at, swing);
                std::memcpy(a, at, sizeof(a));
                if (part == 3)
                    break;
                hit = true;
                fixed = part + 1;
            }
            // Past everything: at rest, not a fist beside it. What touched with an inner part keeps that, the rest relaxed.
            if (!hit)
                std::memcpy(a, kRelaxed, sizeof(a));
            else
                for (int g = fixed; g < 3; ++g)
                    a[g] = std::min(a[g], std::max(kRelaxed[g], a[g - 1] * 0.8f));
            if (!Clear(f, to, a, 0.f) && !hit)
                std::memcpy(a, from, sizeof(a));
            std::memcpy(e.bend[f], a, sizeof(a));
        }

        void Fitter::Thumb(Eval& e, const M34& to) const
        {
            std::vector<Bone> bones;
            for (int f = 1; f < 5; ++f)
            {
                M34 m[3];
                H.Pose(f, to, e.bend[f], 0.f, m);
                const V3 a = m[0].Origin(), b = m[1].Origin(), c = m[2].Origin();
                bones.push_back({ a, b });
                bones.push_back({ b, c });
                bones.push_back({ c, c + (c - b) * 0.8f });
            }
            V3 against;   // the way the fingers (or the palm) press from
            for (int f = 1; f < 5; ++f)
                if (e.on[f].touch)
                    against = against + e.on[f].normal;
            against = Len(against) > 0.2f ? Unit(against) : e.palm > 0.f ? e.palmN : V3{};
            // Not in the fingers to begin with.
            auto free = [&](const float a[3], float swing) {
                M34 m[3];
                H.Pose(0, to, a, swing, m);
                for (int g = 1; g < 3; ++g)
                    for (size_t q = 0; q < H.skin[0][g].size() && q < m_Points; ++q)
                        for (const Bone& b : bones)
                        {
                            const V3 e = b.b - b.a, p = m[g].Point(H.skin[0][g][q]) - b.a;
                            if (Len(p - e * std::clamp(Dot(p, e) / std::max(Dot(e, e), 1e-9f), 0.f, 1.f)) < kFingerR)
                                return false;
                        }
                return true;
            };
            struct Way { float s0, s1, c0, c1; };
            // Bent across the palm at one swing; from far round in, against the fingers; from beside the hand onto a face.
            static const Way kWays[] = { { 15.f, 15.f, -0.3f, 1.f }, { 40.f, 40.f, -0.3f, 1.f }, { 60.f, 60.f, -0.3f, 1.f },
                { kThumbSwing, 8.f, -0.2f, -0.2f }, { kThumbSwing, 8.f, 0.3f, 0.3f }, { kThumbSwing, 8.f, 0.75f, 0.75f }, { -22.f, kThumbSwing, -0.4f, -0.4f },
                { -22.f, kThumbSwing, 0.15f, 0.15f }, { -22.f, kThumbSwing, 0.6f, 0.6f } };
            float best = 1e9f;
            Eval top = e;
            bool any = false;
            for (const Way& w : kWays)
            {
                float lo[3], hi[3], a[3], swing = 0.f;
                for (int g = 0; g < 3; ++g)
                {
                    lo[g] = w.c0 < 0.f ? w.c0 * H.stretchBy[0][g] : w.c0 * kThumbFull[g];
                    hi[g] = w.c1 < 0.f ? w.c1 * H.stretchBy[0][g] : w.c1 * kThumbFull[g];
                }
                if (!Clear(0, to, lo, w.s0) || !free(lo, w.s0))
                    continue;
                const int part = Sweep(0, to, lo, hi, w.s0, w.s1, 0, bones, a, swing);
                const bool hit = part < 3;
                for (int fixed = part + 1; hit && fixed < 3;)
                {
                    float l[3], h[3], at[3], sw;
                    for (int g = 0; g < 3; ++g)
                    {
                        l[g] = a[g];
                        h[g] = g < fixed ? a[g] : kThumbFull[g];
                    }
                    const int p2 = Sweep(0, to, l, h, swing, swing, fixed, bones, at, sw);
                    std::memcpy(a, at, sizeof(a));
                    if (p2 == 3)
                    {
                        for (int g = fixed; g < 3; ++g)
                            a[g] = std::min(a[g], std::max(l[g], 0.25f));
                        break;
                    }
                    fixed = p2 + 1;
                }
                Eval t = e;
                std::memcpy(t.bend[0], a, sizeof(a));
                t.swing = swing;
                Settle(t, 0, to);
                float cost = std::min(t.on[0].gap, 1.5f) * 0.7f + (t.on[0].touch ? 0.f : 0.5f) + std::max(0.f, swing - kThumbEasySwing) * 0.02f + std::max(0.f, -swing) * 0.01f
                    + std::max(0.f, a[0] + a[1] + a[2] - 0.9f) * 0.2f;
                if (t.on[0].touch)
                    cost += 0.5f * (1.f + Dot(t.on[0].normal, against)) * (Len(against) > 0.f ? 1.f : 0.f);
                if (cost < best)
                {
                    best = cost;
                    top = t;
                    any = true;
                }
            }
            e = top;
            if (!any)
            {
                e.blocked[0] = true;
                e.swing = 0.f;
                for (float& a : e.bend[0])
                    a = 0.f;
            }
            else if (!e.on[0].touch)
            {
                // Nothing for it: at rest beside the hand, if there is room.
                const float rest[3] = { 0.05f, 0.12f, 0.1f };
                for (const float s : { 15.f, 0.f, -15.f })
                    if (Clear(0, to, rest, s) && free(rest, s))
                    {
                        e.swing = s;
                        std::memcpy(e.bend[0], rest, sizeof(rest));
                        break;
                    }
                Settle(e, 0, to);
            }
        }

        // The prop moved along the palm's direction until it lies on it. false = no room anywhere near.
        bool Fitter::Push(M34& prop) const
        {
            const V3 in = H.n * -1.f;
            // The last ones: a hand deep in an open bucket comes out at its rim.
            for (const float d0 : { 2.f, 3.3f, 4.6f, 5.9f, 9.f, 14.f, 22.f })
            {
                M34 p = prop;
                p.Move(H.n * d0);
                M34 to = FingerFit::Hand::Inverse(p);
                bool free = true;
                for (size_t i = 0; i < H.palm.size() && free; ++i)
                    free = !In(to.Point(H.palm[i]));
                for (size_t i = 0; i < H.root.size() && free; i += 2)
                    free = !In(to.Point(H.root[i]));
                if (!free)
                    continue;
                float t = 0.f;
                const V3 way = to.Dir(in) * -1.f;   // the hand toward the prop
                // Palm, wrist and the straight fingers' knuckles, each with how far off it is at least.
                struct Point { V3 p; float room; };
                static thread_local std::vector<Point> pts;
                pts.clear();
                for (const V3& q : H.palm)
                    pts.push_back({ to.Point(q), 0.f });
                for (const V3& q : H.root)
                    pts.push_back({ to.Point(q), 0.f });
                for (int i = 0; i < 40; ++i)
                {
                    float d = 6.f;
                    for (Point& q : pts)
                        if (q.room < d)
                            d = q.room = Near(q.p + way * t, d);
                    if (d <= kTouch || t > d0 + 6.f)
                        break;
                    const float step = std::max(d - kTouch, 0.01f);
                    t += step;
                    for (Point& q : pts)
                        q.room -= step;
                }
                if (t > d0 + 6.f)
                    return false;
                p.Move(in * t);
                prop = p;
                return true;
            }
            return false;
        }

        // Where it was grabbed, and how it was turned.
        float Fitter::Moved(const M34& prop) const
        {
            const float side = Len(prop.Point(m_Anchor) - m_Start.Point(m_Anchor)) / m_MoveMax, turn = TurnAngle(prop, m_Start) / m_TurnMax;
            float cost = 0.45f * side * side + (turn < 1.f ? turn * turn : 1.f + (turn - 1.f) * 1.8f) + std::max(0.f, turn - m_TurnWall) * 8.f;
            if (G.Upright())   // round the knuckle line it may turn as any prop, over to a side hardly
            {
                const float tilt = std::acos(std::clamp(Dot(Unit(prop.Dir(G.up)), H.k), -1.f, 1.f)) / Rad(16.f);
                cost += tilt * tilt;
            }
            return cost;
        }

        float Fitter::Misses(const Eval& e, int from, V3* fingers, int* touching) const
        {
            static const float kMiss[5] = { 0.75f, 0.45f, 0.45f, 0.3f, 0.18f };
            float cost = 0.f;
            for (int f = from; f < 5; ++f)
            {
                if (e.blocked[f])
                    cost += 2.f;
                else if (!e.on[f].touch)
                    cost += kMiss[f] * (0.6f + 0.4f * std::min(e.on[f].gap, 1.f));
                else if (f)
                {
                    *fingers = *fingers + e.on[f].normal;
                    ++*touching;
                }
            }
            // One finger much further closed than the next looks broken.
            for (int f = 1; f < 4; ++f)
            {
                const float s = std::fabs(e.bend[f][0] + e.bend[f][1] - e.bend[f + 1][0] - e.bend[f + 1][1]);
                cost += 0.12f * std::max(0.f, s - 0.5f);
            }
            return cost;
        }

        void Fitter::Judge(Eval& e) const
        {
            const M34 to = FingerFit::Hand::Inverse(e.prop);
            V3 fingers;
            int touching = 0;
            float cost = Misses(e, 0, &fingers, &touching) + Moved(e.prop);
            // Held from two sides: thumb against fingers, or fingertips against the palm.
            float around = 0.f;
            if (touching)
            {
                const V3 u = Unit(fingers);
                if (e.on[0].touch)
                    around = std::max(around, -Dot(u, e.on[0].normal));
                if (e.palm > 0.f)
                    around = std::max(around, -Dot(u, e.palmN) * 0.9f);
            }
            e.around = std::clamp(around, 0.f, 1.f);
            cost += 1.1f * (1.f - e.around);
            cost += 0.7f * (1.f - e.palm);
            // Next to the prop with nothing on it is no hold.
            if (!touching && e.palm <= 0.f)
                cost += 2.f;
            // The skin between thumb and palm goes with both.
            {
                M34 in[16];
                for (int f = 0; f < 5; ++f)
                {
                    M34 m[3];
                    H.Pose(f, to, e.bend[f], f ? 0.f : e.swing, m);
                    for (int g = 0; g < 3; ++g)
                        in[f * 3 + g] = Mul(m[g], H.rest[f][g]);
                }
                in[15] = Mul(to, H.world);
                float deep = 0.f;
                for (const Hand::Soft& s : m_Points < kSkin ? H.soft : H.softAll)
                {
                    V3 p;
                    for (int q = 0; q < 4; ++q)
                        if (s.w[q] > 0.f)
                            p = p + in[s.joint[q]].Point(s.p) * s.w[q];
                    if (In(p))
                        deep = std::max(deep, M.Distance(p, 2.f));
                }
                cost += std::max(0.f, deep - 0.04f) * 10.f;
            }
            e.cost = cost;
        }

        Eval Fitter::Try(const M34& prop, bool push, float limit)
        {
            ++tries;
            Eval e;
            e.prop = prop;
            if (push && !Push(e.prop))
                return e;
            const M34 to = FingerFit::Hand::Inverse(e.prop);
            // How much of the palm's inner side lies on it.
            int near = 0, all = 0;
            for (const V3& q : H.palm)
            {
                const V3 d = q - H.c;
                if (Dot(d, H.n) < -0.75f || Len(d - H.n * Dot(d, H.n)) > 1.9f)
                    continue;
                ++all;
                Mesh::Hit h;
                if (Near(to.Point(q), 0.35f) < 0.35f && M.Nearest(to.Point(q), 0.35f, h))
                {
                    near += h.d < 0.3f;
                    e.palmN = e.palmN + e.prop.Dir(h.normal);
                }
                if (!push && In(to.Point(q)))
                    return e;
            }
            e.palm = all ? std::min(1.f, near / (all * 0.3f)) : 0.f;
            e.palmN = Unit(e.palmN);
            const float sure = Moved(e.prop) + 0.7f * (1.f - e.palm);
            if (sure > limit)
                return e;
            for (int f = 1; f < 5; ++f)
            {
                Finger(e, to, f);
                Settle(e, f, to);
            }
            V3 dir;
            int count = 0;
            if (sure + Misses(e, 1, &dir, &count) > limit)
                return e;
            Thumb(e, to);
            Judge(e);
            return e;
        }

        void Fitter::Refine(Eval& e, bool push, int rounds)
        {
            float turn = Rad(14.f), move = 0.8f;
            for (int r = 0; r < rounds; ++r)
            {
                bool better = false;
                const V3 about = e.prop.Point(m_Anchor);
                for (int i = 0; i < (push ? 10 : 12); ++i)
                {
                    const float s = i & 1 ? -1.f : 1.f;
                    const V3& ax = i / 2 % 3 == 0 ? H.k : i / 2 % 3 == 1 ? H.f : H.n;
                    M34 p = e.prop;
                    if (i < 6)
                        p = TurnedAbout(p, Turn(ax, s * turn), about);
                    else
                        p.Move((i < 8 ? H.k : i < 10 ? H.f : H.n) * (s * move));
                    const Eval t = Try(p, push, e.cost);
                    if (t.cost < e.cost - 0.01f)
                    {
                        e = t;
                        better = true;
                    }
                }
                if (!better || r % 2)
                {
                    turn *= 0.45f;
                    move *= 0.45f;
                }
            }
        }

        // What the prop is like at the grabbed spot: thickness, and a bar's direction.
        void Fitter::Look()
        {
            m_Thin = 1e9f;
            Mesh::Hit h;
            if (M.Ray(m_Anchor - m_AnchorN * 0.02f, m_AnchorN * -1.f, 60.f, h))
                m_Thin = h.d;
            float c[3][3]{};
            constexpr int kN = 40;
            for (int i = 0; i < kN; ++i)
            {
                const float z = 1.f - (2.f * i + 1.f) / kN, r = std::sqrt(1.f - z * z), a = 2.39996f * i;
                const V3 from = m_Anchor - m_AnchorN * std::min(m_Thin * 0.5f, 1.5f) + V3{ r * std::cos(a), r * std::sin(a), z } * 2.6f;
                if (!M.Nearest(from, 6.f, h))
                    continue;
                const float* q = &h.normal.x;
                for (int x = 0; x < 3; ++x)
                    for (int y = 0; y < 3; ++y)
                        c[x][y] += q[x] * q[y] / kN;
            }
            // The direction no surface there faces: the least of c (power iteration on trace - c).
            const float tr = c[0][0] + c[1][1] + c[2][2];
            V3 v{ 0.577f, 0.577f, 0.578f };
            for (int i = 0; i < 40; ++i)
                v = Unit({ tr * v.x - (c[0][0] * v.x + c[0][1] * v.y + c[0][2] * v.z), tr * v.y - (c[1][0] * v.x + c[1][1] * v.y + c[1][2] * v.z),
                    tr * v.z - (c[2][0] * v.x + c[2][1] * v.y + c[2][2] * v.z) });
            const float least = v.x * (c[0][0] * v.x + c[0][1] * v.y + c[0][2] * v.z) + v.y * (c[1][0] * v.x + c[1][1] * v.y + c[1][2] * v.z)
                + v.z * (c[2][0] * v.x + c[2][1] * v.y + c[2][2] * v.z);
            m_BarAxis = v;
            m_Bar = least < 0.22f && m_Thin < 5.5f;
        }

        void Fitter::Put(const Eval& e, Hold& out) const
        {
            out = Hold{};
            out.cost = e.cost;
            out.tries = tries;
            if (e.cost > kNoHold)
                return;
            out.ok = true;
            out.prop = e.prop;
            std::memcpy(out.bend, e.bend, sizeof(out.bend));
            out.swing = e.swing;
            for (int f = 0; f < 5; ++f)
                out.touch |= e.on[f].touch ? 1u << f : 0u;
            out.touch |= e.palm > 0.f ? 1u << 5 : 0u;
            out.moved = Len(e.prop.Point(m_Anchor) - m_Start.Point(m_Anchor));
            out.turned = Deg(TurnAngle(e.prop, m_Start));
            float bent = 0.f;
            for (int f = 1; f < 5; ++f)
                bent += (e.bend[f][0] + e.bend[f][1]) * 0.25f;
            out.kind = e.around < 0.35f ? kFlat : !(out.touch & 32) ? kPinch : m_Thin < 2.f && bent < 0.7f ? kEdge : m_Bar && m_Thin < 1.6f && M.Radius() > 2.5f ? kHandle : kWrap;
        }

        bool Fitter::Run(Hold& out, const std::function<void(const Hold&)>& early)
        {
            m_Start = G.prop;
            if (G.Upright())
            {
                V3 up = Unit(m_Start.Dir(G.up));
                if (Dot(up, H.k) < -0.95f)   // upside down: over the fingers, not any way round
                {
                    m_Start = TurnedAbout(m_Start, Turn(H.n, kPi * 0.5f), H.c);
                    up = Unit(m_Start.Dir(G.up));
                }
                m_Start = TurnedAbout(m_Start, TurnTo(up, H.k, kPi), H.c);
                m_Start.Move(H.c + H.n * 0.5f - m_Start.Point(G.at));
            }
            const M34 to = FingerFit::Hand::Inverse(m_Start);
            Mesh::Hit h;
            const V3 palm = to.Point(H.c), aim = Unit(to.Dir(G.aim));
            const float radius = M.Radius();
            const bool in = M.Inside(palm);
            if (M.Nearest(palm, 1e4f, h) && (in || h.d < 5.f))
            {
                m_Anchor = h.at;
                m_AnchorN = h.d > 1e-3f ? Unit(palm - h.at) * (in ? -1.f : 1.f) : h.normal;
                // On a corner the way to the hand counts, on a face the face.
                if (Dot(m_AnchorN, h.normal) < 0.f && in)
                    m_AnchorN = h.normal * -1.f;
            }
            else
            {
                m_Far = true;
                Mesh::Hit r;
                if (M.Ray(to.Point({}), aim, 4096.f, r))
                    h = r;
                m_Anchor = h.at;
                m_AnchorN = h.normal;
            }
            // It comes to the palm as it is turned.
            m_Start.Move(H.c - m_Start.Point(m_Anchor));
            Look();

            const float small = std::clamp((14.f - radius) / 9.f, 0.f, 1.f);   // 1 up to 5 units, 0 from 14 on
            m_Small = small;
            m_TurnMax = Rad(m_Far ? 55.f + 15.f * small : 38.f + 32.f * small);   // from afar it comes flying: a turn more is no jump
            m_MoveMax = (m_Far ? 5.f : 2.2f) + 1.6f * small;

            struct Seed { M34 p; bool push; };
            std::vector<Seed> seeds;
            const V3 back = H.n * -1.f;   // the surface faces this way when the palm lies on it
            auto add = [&](const M34& p, bool push) { seeds.push_back({ p, push }); };
            // Another side of it, one that faces the palm: the nearest to the grabbed spot.
            if (Dot(m_Start.Dir(m_AnchorN), back) < 0.6f)
            {
                const M34 st = FingerFit::Hand::Inverse(m_Start);
                Mesh::Hit best;
                for (int i = 0; i < 9 * 7; ++i)
                {
                    const float s = std::max(1.f, radius * 0.25f);
                    const V3 from = H.c + H.f * ((i % 9 - 4) * s) + H.k * ((i / 9 - 3) * s) + back * (radius * 2.f + 20.f);
                    Mesh::Hit r;
                    if (!M.Ray(st.Point(from), st.Dir(H.n), 400.f, r) || Dot(m_Start.Dir(r.normal), back) < 0.6f)
                        continue;
                    const float d = Len(r.at - m_Anchor);
                    if (d < best.d)
                    {
                        best = r;
                        best.d = d;
                    }
                }
                M34 p = m_Start;
                p.Move(H.c - p.Point(best.at));
                if (m_Far && best.d < 1e8f)   // free to choose: this is the spot then
                {
                    m_Start = p;
                    m_Anchor = best.at;
                    m_AnchorN = best.normal;
                    Look();
                }
                else if (best.d < 8.f)
                    add(p, true);
            }
            add(m_Start, true);
            const V3 an = m_Start.Dir(m_AnchorN);
            const float turnMost = std::min(m_TurnMax * 1.75f, Rad(75.f));
            m_TurnWall = turnMost / m_TurnMax;
            const M34 flat = TurnedAbout(m_Start, TurnTo(an, back, turnMost), H.c);
            add(flat, true);
            add(TurnedAbout(m_Start, TurnTo(an, back, m_TurnMax * 0.5f), H.c), true);
            for (const M34& b : { m_Start, flat })
            {
                if (!m_Bar)
                    break;
                // The bar along the knuckles, the shorter way round.
                V3 ax = b.Dir(m_BarAxis);
                if (Dot(ax, H.k) < 0.f)
                    ax = ax * -1.f;
                const M34 a = TurnedAbout(b, TurnTo(ax, H.k, m_TurnMax), H.c);
                add(a, true);
                // Further out in the fingers, where the thumb gets round it.
                for (const float o : { 1.f, 2.f })
                {
                    M34 p = a;
                    p.Move(H.f * o);
                    add(p, true);
                }
            }
            for (const float o : { 1.f, 2.f })
            {
                M34 p = flat;
                p.Move(H.f * o);
                add(p, true);
            }
            // A thin thing between thumb and fingertips.
            const V3 pinch = H.c + H.f * 2.6f + H.n * 1.5f + H.k * 0.9f;
            if (m_Thin < 3.f)
                for (const float o : { 0.f, 0.8f })
                {
                    M34 p = m_Start;
                    p.Move(pinch + H.f * o - p.Point(m_Anchor - m_AnchorN * (m_Thin * 0.5f)));
                    add(p, false);
                    p = flat;
                    p.Move(pinch + H.f * o - p.Point(m_Anchor - m_AnchorN * (m_Thin * 0.5f)));
                    add(p, false);
                }

            m_CellLo = m_Anchor - V3{ 1.f, 1.f, 1.f } * (kCells * kCell * 0.5f);
            std::vector<std::pair<Eval, bool>> done;
            float least = 1e9f;
            for (const Seed& s : seeds)
            {
                done.push_back({ Try(s.p, s.push, least + 1.f), s.push });
                least = std::min(least, done.back().first.cost);
            }
            std::sort(done.begin(), done.end(), [](const auto& a, const auto& b) { return a.first.cost < b.first.cost; });
            if (early && !done.empty())
            {
                Hold guess;
                Put(done[0].first, guess);
                if (guess.ok)
                    early(guess);
            }
            Eval best;
            bool pushed = true;
            for (size_t i = 0; i < done.size() && i < 3; ++i)
            {
                if (done[i].first.cost > 1e8f)
                    break;
                Refine(done[i].first, done[i].second, 1);
                if (done[i].first.cost < best.cost)
                {
                    best = done[i].first;
                    pushed = done[i].second;
                }
            }
            if (best.cost > 1e8f)
                return false;
            Refine(best, pushed, 4);
            m_Points = kSkin;
            // Every skin point now: as it is, or a hair further off.
            Eval full;
#ifdef GRIP_TRACE
            for (const auto& d : done)
                std::printf("  seed %.2f palm %.2f moved %.2f turned %.0f\n", d.first.cost, d.first.palm, Moved(d.first.prop), Deg(TurnAngle(d.first.prop, m_Start)));
            std::printf("  best %.2f palm %.2f blocked %d%d%d%d%d touch %d%d%d%d%d\n", best.cost, best.palm, best.blocked[0], best.blocked[1], best.blocked[2], best.blocked[3], best.blocked[4],
                best.on[0].touch, best.on[1].touch, best.on[2].touch, best.on[3].touch, best.on[4].touch);
#endif
            for (int i = 0; i < 5; ++i)
            {
                M34 p = best.prop;
                p.Move(H.n * (0.035f * i));
                const Eval t = Try(p, false, full.cost);
                if (t.cost < full.cost)
                    full = t;
            }
            if (full.cost < 1e8f)
                best = full;
            Put(best, out);
            return out.ok;
        }
    }

    M34 Between(const M34& a, const M34& b, float share)
    {
        share = std::clamp(share, 0.f, 1.f);
        M34 back = FingerFit::Hand::Inverse(a);
        const M34 d = Mul(b, back);   // b's turn on top of a's
        const V3 ax{ d.m[2][1] - d.m[1][2], d.m[0][2] - d.m[2][0], d.m[1][0] - d.m[0][1] };
        const float s = Len(ax), angle = std::atan2(s * 0.5f, (d.m[0][0] + d.m[1][1] + d.m[2][2] - 1.f) * 0.5f);
        M34 o = s > 1e-5f ? Mul(Turn(ax * (1.f / s), angle * share), a) : share < 0.5f ? a : b;
        const V3 p = a.Origin() + (b.Origin() - a.Origin()) * share;
        o.m[0][3] = p.x;
        o.m[1][3] = p.y;
        o.m[2][3] = p.z;
        return o;
    }

    bool Fit(const Hand& hand, const Mesh& mesh, const Grab& grab, Hold& out, const std::function<void(const Hold&)>& early)
    {
        out = Hold{};
        if (!hand.ok || mesh.Empty())
            return false;
        Fitter f(hand, mesh, grab);
        return f.Run(out, early);
    }
}
