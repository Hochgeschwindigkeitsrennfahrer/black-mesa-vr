// Ray casts for close_layers.py (built by it with g++): a BVH over triangles, nearest hit with a facing filter.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <vector>
struct V { double x, y, z; };
static V operator-(V a, V b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static V cross(V a, V b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
static double dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
struct Tri { V a, e1, e2, n; int id; };
struct Node { double lo[3], hi[3]; int first, count; };   // count 0: children at first, first + 1
struct Bvh { std::vector<Tri> t; std::vector<Node> n; };
static void Build(Bvh& b, int node, int first, int count)
{
    Node nd{ { 1e30, 1e30, 1e30 }, { -1e30, -1e30, -1e30 }, first, count };
    double clo[3] = { 1e30, 1e30, 1e30 }, chi[3] = { -1e30, -1e30, -1e30 };
    auto centre = [](const Tri& t, int k) { return (&t.a.x)[k] + ((&t.e1.x)[k] + (&t.e2.x)[k]) / 3; };
    for (int i = first; i < first + count; ++i)
        for (int k = 0; k < 3; ++k)
        {
            const double a = (&b.t[i].a.x)[k], p = a + (&b.t[i].e1.x)[k], q = a + (&b.t[i].e2.x)[k], c = centre(b.t[i], k);
            nd.lo[k] = std::min({ nd.lo[k], a, p, q }); nd.hi[k] = std::max({ nd.hi[k], a, p, q });
            clo[k] = std::min(clo[k], c); chi[k] = std::max(chi[k], c);
        }
    for (int k = 0; k < 3; ++k) { nd.lo[k] -= 1e-3; nd.hi[k] += 1e-3; }
    int ax = 0;
    for (int k = 1; k < 3; ++k) if (chi[k] - clo[k] > chi[ax] - clo[ax]) ax = k;
    if (count > 4 && chi[ax] - clo[ax] > 1e-9)
    {
        const int half = count / 2;
        std::nth_element(b.t.begin() + first, b.t.begin() + first + half, b.t.begin() + first + count,
            [&](const Tri& p, const Tri& q) { return centre(p, ax) < centre(q, ax); });
        const int kid = static_cast<int>(b.n.size());
        b.n.resize(kid + 2);
        nd.first = kid; nd.count = 0;
        b.n[node] = nd;
        Build(b, kid, first, half);
        Build(b, kid + 1, first + half, count - half);
        return;
    }
    b.n[node] = nd;
}
extern "C" {
void* bvh_new(const double* p, int n)
{
    auto* b = new Bvh;
    for (int i = 0; i < n; ++i, p += 9)
    {
        V a{ p[0], p[1], p[2] }, e1 = V{ p[3], p[4], p[5] } - a, e2 = V{ p[6], p[7], p[8] } - a, c = cross(e1, e2);
        const double l = std::sqrt(dot(c, c));
        if (l > 1e-9) b->t.push_back({ a, e1, e2, { c.x / l, c.y / l, c.z / l }, i });
    }
    b->n.resize(1);
    if (!b->t.empty()) Build(*b, 0, 0, static_cast<int>(b->t.size()));
    return b;
}
void bvh_free(void* h) { delete static_cast<Bvh*>(h); }
// Nearest hit with tmin < t < tmax whose normal . dir lies in [flo, fhi]; triangle skip[i] is left out. id -1 = none.
void bvh_cast(void* h, const double* o, const double* d, const double* tmax, int n, double tmin, double flo, double fhi,
    const int* skip, double* tOut, int* idOut)
{
    const Bvh& b = *static_cast<Bvh*>(h);
    for (int i = 0; i < n; ++i)
    {
        const V O{ o[3 * i], o[3 * i + 1], o[3 * i + 2] }, D{ d[3 * i], d[3 * i + 1], d[3 * i + 2] };
        double best = tmax[i]; int id = -1, st[128], sp = 0;
        if (!b.t.empty()) st[sp++] = 0;
        while (sp)
        {
            const Node& nd = b.n[st[--sp]];
            double lo = tmin, hi = best;
            for (int k = 0; k < 3 && lo <= hi; ++k)
            {
                const double ok = (&O.x)[k], dk = (&D.x)[k];
                if (std::fabs(dk) < 1e-12) { if (ok < nd.lo[k] || ok > nd.hi[k]) lo = 1e30; continue; }
                double p = (nd.lo[k] - ok) / dk, q = (nd.hi[k] - ok) / dk;
                if (p > q) std::swap(p, q);
                lo = std::max(lo, p); hi = std::min(hi, q);
            }
            if (lo > hi) continue;
            if (!nd.count) { st[sp++] = nd.first; st[sp++] = nd.first + 1; continue; }
            for (int k = nd.first; k < nd.first + nd.count; ++k)
            {
                const Tri& t = b.t[k];
                const double f = dot(t.n, D);
                if (f < flo || f > fhi || (skip && t.id == skip[i])) continue;
                const V p = cross(D, t.e2);
                const double det = dot(t.e1, p);
                if (std::fabs(det) < 1e-14) continue;
                const V s = O - t.a; const double u = dot(s, p) / det;
                if (u < 1e-6 || u > 1) continue;
                const V q = cross(s, t.e1); const double v = dot(D, q) / det;
                if (v < 1e-6 || u + v > 1 - 1e-6) continue;
                const double tt = dot(t.e2, q) / det;
                if (tt > tmin && tt < best) { best = tt; id = t.id; }
            }
        }
        tOut[i] = best; idOut[i] = id;
    }
}
}
