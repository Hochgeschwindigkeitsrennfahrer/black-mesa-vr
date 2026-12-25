#include "vr_arm_clip.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <utility>

namespace bmvr
{
    void ArmClipUndo::Poke(uint8_t* dst, const void* src, size_t n)
    {
        m_Edits.push_back({ dst, m_Old.size(), n });
        m_Old.insert(m_Old.end(), dst, dst + n);
        std::memcpy(dst, src, n);
    }

    void ArmClipUndo::Restore()
    {
        for (size_t i = m_Edits.size(); i-- > 0;)
            std::memcpy(m_Edits[i].dst, m_Old.data() + m_Edits[i].at, m_Edits[i].n);
        m_Edits.clear();
        m_Old.clear();
    }

    namespace
    {
        constexpr int kMaxBones = 256;
        constexpr int kVvdVert = 48, kVvdTangent = 16;
        constexpr int kCapSides = 64;
        constexpr float kHem = 0.12f, kRecess = 0.6f;   // sleeve opening: cloth thickness, depth of its dark end
        constexpr float kForearm = 15.54f;  // wrist to elbow joint, Black Mesa's arm rig

        struct V3 { float x = 0, y = 0, z = 0; };
        V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
        V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
        V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
        float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
        V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
        float Len(V3 a) { return std::sqrt(Dot(a, a)); }
        V3 Norm(V3 a) { const float l = Len(a); return l > 1e-9f ? a * (1.f / l) : a; }

        int32_t I32(const uint8_t* p) { int32_t v; std::memcpy(&v, p, 4); return v; }
        uint16_t U16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }

        // mstudiovertex_t (48 bytes).
        struct Vert
        {
            float w[3];
            uint8_t b[3];
            uint8_t n;
            V3 pos, nrm;
            float uv[2];
        };
        static_assert(sizeof(Vert) == kVvdVert, "mstudiovertex_t");

        bool IEq(const char* a, const char* b)
        {
            for (; *a && *b; ++a, ++b)
                if ((*a | 0x20) != (*b | 0x20))
                    return false;
            return *a == *b;
        }
        bool IPrefix(const char* s, const char* pre)
        {
            for (; *pre; ++s, ++pre)
                if (!*s || (*s | 0x20) != (*pre | 0x20))
                    return false;
            return true;
        }

        enum : uint8_t { kNone = 0, kHand = 1, kFore = 2 };
        struct Rig
        {
            uint8_t part[kMaxBones]{};  // kHand / kFore
            uint8_t side[kMaxBones]{};  // 0 left, 1 right
            bool ok[2]{};
            V3 wrist[2], axis[2], lat[2], up[2]; // axis: wrist -> elbow
            float scale[2]{ 1.f, 1.f };          // bind pose size, 1 = Black Mesa's arm rig
        };

        // Bind pose position of a bone (mstudiobone_t::poseToBone inverted).
        V3 BindPos(const uint8_t* bone)
        {
            float m[12];
            std::memcpy(m, bone + 96, sizeof(m));
            V3 r;
            float* o[3] = { &r.x, &r.y, &r.z };
            for (int c = 0; c < 3; ++c)
                *o[c] = -(m[c] * m[3] + m[4 + c] * m[7] + m[8 + c] * m[11]);
            return r;
        }

        bool ReadRig(const uint8_t* mdl, Rig& rig)
        {
            const int nb = I32(mdl + 156), bi = I32(mdl + 160);
            if (nb <= 0 || nb > kMaxBones || bi <= 0)
                return false;
            int wrist[2] = { -1, -1 }, fore[2] = { -1, -1 };
            for (int i = 0; i < nb; ++i)
            {
                const uint8_t* b = mdl + bi + i * 216;
                const char* n = reinterpret_cast<const char*>(b + I32(b));
                int s = -1;
                const char* rest = n;
                if (IPrefix(n, "L_") || IPrefix(n, "R_"))
                {
                    s = (n[0] | 0x20) == 'l' ? 0 : 1;
                    rest = n + 2;
                    if (IEq(rest, "Wrist"))
                    {
                        wrist[s] = i;
                        rig.part[i] = kHand;
                    }
                    else if (IPrefix(rest, "Thumb") || IPrefix(rest, "Index") || IPrefix(rest, "Middle")
                        || IPrefix(rest, "Ring") || IPrefix(rest, "Pinky"))
                        rig.part[i] = kHand;
                    else if (IPrefix(rest, "Forearm") || IPrefix(rest, "Arm") || IPrefix(rest, "Clavicle"))
                        rig.part[i] = kFore;
                    if (IEq(rest, "Forearm"))
                        fore[s] = i;
                }
                else if (IEq(n, "SCI_Hand_Forearm_L") || IEq(n, "gman_arms_l") || IEq(n, "HEV_Forearm_L"))
                    s = 0;
                else if (IEq(n, "SCI_Hand_Forearm_R") || IEq(n, "gman_arms_r") || IEq(n, "HEV_Forearm_R"))
                    s = 1;
                if (s >= 0 && rest == n)
                    rig.part[i] = kFore;
                if (s >= 0)
                    rig.side[i] = static_cast<uint8_t>(s);
            }
            for (int s = 0; s < 2; ++s)
            {
                if (wrist[s] < 0 || fore[s] < 0)
                    continue;
                rig.wrist[s] = BindPos(mdl + bi + wrist[s] * 216);
                const V3 d = BindPos(mdl + bi + fore[s] * 216) - rig.wrist[s];
                if (Len(d) < 4.f)
                    continue;
                rig.axis[s] = Norm(d);
                rig.scale[s] = Len(d) / kForearm;
                const V3 a = rig.axis[s];
                const V3 h = std::fabs(a.z) < 0.8f ? V3{ 0, 0, 1 } : V3{ 1, 0, 0 };
                rig.lat[s] = Norm(Cross(h, a));
                rig.up[s] = Cross(a, rig.lat[s]);
                rig.ok[s] = true;
            }
            return rig.ok[0] || rig.ok[1];
        }

        // One strip group: 9-byte (11 with vertex deltas) slots pointing at
        // the mesh's vertices, 16-bit triangle list.
        struct Group
        {
            uint8_t* slots = nullptr;
            uint8_t* indices = nullptr;
            int nSlots = 0, nIndices = 0, slotSize = 9;
            bool canSplit = false;      // one strip: every slot shares its bones
        };
        struct Mesh
        {
            int base = 0, count = 0;    // vertex range in the .vvd
            std::vector<Group> groups;
            const char* material = "";
        };

        struct NewVert { Vert v; float tan[4]; int slotFrom; };

        struct Clipper
        {
            const Rig& rig;
            uint8_t* verts;
            uint8_t* tangents;
            ArmClipUndo& undo;
            ArmClipResult& res;
            DarkTexelFn darkTexel;

            Vert Get(int i) const { Vert v; std::memcpy(&v, verts + static_cast<size_t>(i) * kVvdVert, sizeof(v)); return v; }
            int Dominant(const Vert& v) const
            {
                int best = 0;
                for (int k = 1; k < std::min<int>(3, v.n); ++k)
                    if (v.w[k] > v.w[best])
                        best = k;
                return v.b[best];
            }
            // kHand / kFore on that side, else kNone.
            int PartOf(const Vert& v, int s) const
            {
                const int b = Dominant(v);
                return rig.part[b] != kNone && rig.side[b] == s ? rig.part[b] : static_cast<uint8_t>(kNone);
            }
            // Along the forearm from the wrist (toward the elbow = +), rig size 1.
            float Ax(const Vert& v, int s) const { return Dot(v.pos - rig.wrist[s], rig.axis[s]) / rig.scale[s]; }
        };

        int SlotVert(const Mesh& m, const Group& g, int slot)
        {
            return m.base + U16(g.slots + static_cast<size_t>(slot) * g.slotSize + 4);
        }

        struct Seg { float x0, y0, x1, y1; };

        // Outline of everything the plane cuts, seen from the middle: the
        // farthest crossing along each direction. Needs no closed loops (a
        // buttoned cuff is slit, sleeves have several layers).
        bool Outline(const std::vector<Seg>& segs, float& cx, float& cy, float radius[kCapSides])
        {
            double sx = 0, sy = 0, sl = 0;
            for (const Seg& s : segs)
            {
                const double l = std::hypot(s.x1 - s.x0, s.y1 - s.y0);
                sx += l * 0.5 * (s.x0 + s.x1);
                sy += l * 0.5 * (s.y0 + s.y1);
                sl += l;
            }
            if (sl < 1e-3)
                return false;
            cx = static_cast<float>(sx / sl);
            cy = static_cast<float>(sy / sl);
            int hit = 0;
            for (int k = 0; k < kCapSides; ++k)
            {
                const float t = 6.2831853f * static_cast<float>(k) / kCapSides;
                const float dx = std::cos(t), dy = std::sin(t);
                radius[k] = 0.f;
                for (const Seg& s : segs)
                {
                    const float ax = s.x0 - cx, ay = s.y0 - cy, ex = s.x1 - s.x0, ey = s.y1 - s.y0;
                    const float den = dx * ey - dy * ex;
                    if (std::fabs(den) < 1e-9f)
                        continue;
                    const float r = (ax * ey - ay * ex) / den;
                    const float u = (ax * dy - ay * dx) / den;
                    if (r > 0.f && u >= -1e-3f && u <= 1.001f)
                        radius[k] = std::max(radius[k], r);
                }
                hit += radius[k] > 0.f;
            }
            if (hit < kCapSides / 2)
                return false;
            // A gap (slit) bridges its neighbours.
            float filled[kCapSides];
            for (int k = 0; k < kCapSides; ++k)
            {
                filled[k] = radius[k];
                if (radius[k] > 0.f)
                    continue;
                int a = 1, b = 1;
                while (radius[(k - a + kCapSides) % kCapSides] <= 0.f)
                    ++a;
                while (radius[(k + b) % kCapSides] <= 0.f)
                    ++b;
                const float ra = radius[(k - a + kCapSides) % kCapSides], rb = radius[(k + b) % kCapSides];
                filled[k] = ra + (rb - ra) * static_cast<float>(a) / static_cast<float>(a + b);
            }
            std::copy(filled, filled + kCapSides, radius);
            return true;
        }

        // Cuts one side of one arms model at `cut` along the forearm.
        void CutArm(Clipper& c, std::vector<Mesh>& meshes, int s, float cuffCut)
        {
            float cut = cuffCut;
            struct Work
            {
                std::vector<std::array<int, 3>> out;
                std::vector<NewVert> add;
                bool touched = false;
            };
            // The cap goes on the mesh the plane cuts most of (the sleeve),
            // done last: it needs every mesh's outline.
            int sleeveMesh = 0, most = -1;
            std::vector<int> crossings;
            for (int m = 0; m < static_cast<int>(meshes.size()); ++m)
            {
                int n = 0;
                for (const Group& g : meshes[m].groups)
                    for (int t = 0; t + 2 < g.nIndices; t += 3)
                    {
                        int arm = 0, beyond = 0;
                        for (int k = 0; k < 3; ++k)
                        {
                            const Vert v = c.Get(SlotVert(meshes[m], g, U16(g.indices + (t + k) * 2)));
                            arm += c.PartOf(v, s) != kNone;
                            beyond += c.Ax(v, s) > cut;
                        }
                        n += arm == 3 && beyond > 0 && beyond < 3;
                    }
                crossings.push_back(n);
                if (n > most)
                {
                    most = n;
                    sleeveMesh = m;
                }
            }
            std::vector<int> order;
            for (int m = 0; m < static_cast<int>(meshes.size()); ++m)
                if (m != sleeveMesh)
                    order.push_back(m);
            order.push_back(sleeveMesh);
            std::vector<Seg> segs;
            bool capped = false;
            for (const int mi : order)
            {
                Mesh& mesh = meshes[mi];
                // What runs on inside the sleeve (the skin) ends in front of
                // its dark end; what lies outside (watch, buttons) does not
                // reach the plane and stays whole.
                cut = mi != sleeveMesh && crossings[mi] > 0 ? cuffCut - kRecess - 0.05f : cuffCut;
                std::vector<Work> work(mesh.groups.size());
                std::vector<uint8_t> vertUsed(static_cast<size_t>(mesh.count), 0);
                std::vector<std::vector<uint8_t>> slotUsed(mesh.groups.size());
                // Pass 1: sort triangles; what stays marks its slots used.
                std::vector<std::vector<std::array<int, 3>>> crossing(mesh.groups.size());
                for (size_t gi = 0; gi < mesh.groups.size(); ++gi)
                {
                    const Group& g = mesh.groups[gi];
                    slotUsed[gi].assign(static_cast<size_t>(g.nSlots), 0);
                    auto keep = [&](int slot) {
                        slotUsed[gi][slot] = 1;
                        vertUsed[SlotVert(mesh, g, slot) - mesh.base] = 1;
                    };
                    for (int t = 0; t + 2 < g.nIndices; t += 3)
                    {
                        const std::array<int, 3> tri = { U16(g.indices + t * 2), U16(g.indices + t * 2 + 2), U16(g.indices + t * 2 + 4) };
                        int arm = 0, beyond = 0;
                        for (const int slot : tri)
                        {
                            const Vert v = c.Get(SlotVert(mesh, g, slot));
                            if (c.PartOf(v, s) != kNone)
                            {
                                ++arm;
                                beyond += c.Ax(v, s) > cut;
                            }
                        }
                        if (tri[0] == tri[1] || tri[1] == tri[2] || tri[0] == tri[2])
                            continue;   // an earlier cut's filler
                        if (arm < 3 || beyond == 0)
                        {
                            work[gi].out.push_back(tri);
                            for (const int slot : tri)
                                keep(slot);
                            continue;
                        }
                        work[gi].touched = true;
                        if (beyond == 3)
                        {
                            ++c.res.dropped;
                            continue;
                        }
                        crossing[gi].push_back(tri);
                        for (const int slot : tri)
                            if (c.Ax(c.Get(SlotVert(mesh, g, slot)), s) <= cut)
                                keep(slot);
                    }
                }
                int freeVerts = 0;
                for (const uint8_t u : vertUsed)
                    freeVerts += !u;
                // Pass 2: cut the crossing triangles into free slots.
                for (size_t gi = 0; gi < mesh.groups.size(); ++gi)
                {
                    Group& g = mesh.groups[gi];
                    Work& w = work[gi];
                    if (!w.touched)
                        continue;
                    std::vector<int> freeSlots;
                    for (int k = 0; k < g.nSlots; ++k)
                        if (!slotUsed[gi][k])
                            freeSlots.push_back(k);
                    std::map<std::pair<int, int>, int> edge;   // (inside slot, outside slot) -> added vertex
                    for (const auto& tri : crossing[gi])
                        for (int k = 0; k < 3; ++k)
                        {
                            const int p = tri[k], q = tri[(k + 1) % 3];
                            const bool pin = c.Ax(c.Get(SlotVert(mesh, g, p)), s) <= cut;
                            const bool qin = c.Ax(c.Get(SlotVert(mesh, g, q)), s) <= cut;
                            if (pin != qin)
                                edge.emplace(pin ? std::make_pair(p, q) : std::make_pair(q, p), 0);
                        }
                    const bool split = g.canSplit && edge.size() <= freeSlots.size()
                        && static_cast<int>(edge.size()) <= freeVerts;
                    if (!split)
                        c.res.unsplit += static_cast<int>(crossing[gi].size());
                    else
                    {
                        for (auto& kv : edge)
                        {
                            const int ia = SlotVert(mesh, g, kv.first.first), ib = SlotVert(mesh, g, kv.first.second);
                            const Vert a = c.Get(ia), b = c.Get(ib);
                            const float xa = c.Ax(a, s), xb = c.Ax(b, s);
                            const float f = xb - xa > 1e-6f ? std::clamp((cut - xa) / (xb - xa), 0.f, 1.f) : 0.f;
                            NewVert nv{};
                            nv.v = a;   // weights, bones: the kept side's
                            nv.v.pos = a.pos + (b.pos - a.pos) * f;
                            nv.v.nrm = Norm(a.nrm + (b.nrm - a.nrm) * f);
                            for (int k = 0; k < 2; ++k)
                                nv.v.uv[k] = a.uv[k] + (b.uv[k] - a.uv[k]) * f;
                            if (c.tangents)
                            {
                                float ta[4], tb[4];
                                std::memcpy(ta, c.tangents + static_cast<size_t>(ia) * kVvdTangent, sizeof(ta));
                                std::memcpy(tb, c.tangents + static_cast<size_t>(ib) * kVvdTangent, sizeof(tb));
                                const V3 t = Norm(V3{ ta[0], ta[1], ta[2] } + (V3{ tb[0], tb[1], tb[2] } - V3{ ta[0], ta[1], ta[2] }) * f);
                                nv.tan[0] = t.x; nv.tan[1] = t.y; nv.tan[2] = t.z; nv.tan[3] = ta[3];
                            }
                            nv.slotFrom = kv.first.first;
                            kv.second = static_cast<int>(w.add.size());
                            w.add.push_back(nv);
                        }
                        const int newBase = 1 << 20;   // added vertex k = newBase + k until slots are given out
                        for (const auto& tri : crossing[gi])
                        {
                            int poly[4], n = 0, onCut[2], nc = 0;
                            for (int k = 0; k < 3; ++k)
                            {
                                const int p = tri[k], q = tri[(k + 1) % 3];
                                const bool pin = c.Ax(c.Get(SlotVert(mesh, g, p)), s) <= cut;
                                const bool qin = c.Ax(c.Get(SlotVert(mesh, g, q)), s) <= cut;
                                if (pin)
                                    poly[n++] = p;
                                if (pin != qin)
                                {
                                    const int e = edge[pin ? std::make_pair(p, q) : std::make_pair(q, p)];
                                    poly[n++] = newBase + e;
                                    onCut[nc++] = e;
                                }
                            }
                            for (int k = 1; k + 1 < n; ++k)
                                w.out.push_back({ poly[0], poly[k], poly[k + 1] });
                            ++c.res.split;
                            if (nc == 2 && mi == sleeveMesh)
                            {
                                Seg sg{};
                                const V3 p0 = w.add[onCut[0]].v.pos - c.rig.wrist[s], p1 = w.add[onCut[1]].v.pos - c.rig.wrist[s];
                                sg.x0 = Dot(p0, c.rig.lat[s]); sg.y0 = Dot(p0, c.rig.up[s]);
                                sg.x1 = Dot(p1, c.rig.lat[s]); sg.y1 = Dot(p1, c.rig.up[s]);
                                segs.push_back(sg);
                            }
                        }
                        float cx = 0, cy = 0, radius[kCapSides];
                        const size_t need = w.add.size() + kCapSides * 5 + 1;
                        if (mi == sleeveMesh && !capped && !w.add.empty() && need <= freeSlots.size()
                            && static_cast<int>(need) <= freeVerts
                            && (w.out.size() + kCapSides * 5) * 3 <= static_cast<size_t>(g.nIndices)
                            && Outline(segs, cx, cy, radius))
                        {
                            // The opening: rings of kCapSides vertices, 0/1 the hem
                            // (cloth), 2/3 the wall into the sleeve, 4 the dark end.
                            const NewVert proto = w.add[w.add.size() / 2];
                            float dark[2] = { proto.v.uv[0], proto.v.uv[1] };
                            if (c.darkTexel)
                                c.darkTexel(mesh.material, dark);
                            const int first = newBase + static_cast<int>(w.add.size());
                            for (int ring = 0; ring < 5; ++ring)
                                for (int k = 0; k < kCapSides + (ring == 4); ++k)
                                {
                                    const float t = 6.2831853f * static_cast<float>(k) / kCapSides;
                                    const float sc = c.rig.scale[s];
                                    const float r = k == kCapSides ? 0.f : ring == 0 ? radius[k] : std::max(radius[k] - kHem * sc, 0.f);
                                    const V3 out = c.rig.lat[s] * std::cos(t) + c.rig.up[s] * std::sin(t);
                                    NewVert nv = proto;
                                    nv.v.pos = c.rig.wrist[s] + c.rig.axis[s] * ((ring < 3 ? cut : cut - kRecess) * sc)
                                        + c.rig.lat[s] * cx + c.rig.up[s] * cy + out * r;
                                    // The dark end's normals point into the arm: whenever it is
                                    // seen it faces away from the light (facing out, one flat
                                    // normal, a light in line with it lit it whole; a hollow
                                    // showed streaks. Blue Shift MP5, headless 2026-12-22).
                                    nv.v.nrm = ring == 2 || ring == 3 ? out * -1.f : c.rig.axis[s] * (ring == 4 ? -1.f : 1.f);
                                    if (ring >= 2)
                                        std::copy(dark, dark + 2, nv.v.uv);
                                    const V3 tan = ring == 2 || ring == 3 ? c.rig.axis[s] : c.rig.lat[s];
                                    nv.tan[0] = tan.x; nv.tan[1] = tan.y; nv.tan[2] = tan.z; nv.tan[3] = 1.f;
                                    w.add.push_back(nv);
                                }
                            // Winding as in the mesh: which way its faces turn against its normals.
                            float facing = 0.f;
                            for (const auto& tri : work[gi].out)
                            {
                                if (tri[0] >= newBase || tri[1] >= newBase || tri[2] >= newBase)
                                    continue;
                                const Vert a = c.Get(SlotVert(mesh, g, tri[0])), b = c.Get(SlotVert(mesh, g, tri[1])),
                                    d = c.Get(SlotVert(mesh, g, tri[2]));
                                facing += Dot(Cross(b.pos - a.pos, d.pos - a.pos), a.nrm + b.nrm + d.nrm);
                            }
                            // lat x up = axis: rim k -> k+1 -> centre turns with +axis.
                            auto face = [&](int p, int q, int m) {
                                w.out.push_back(facing >= 0.f ? std::array<int, 3>{ p, q, m } : std::array<int, 3>{ q, p, m });
                            };
                            for (int k = 0; k < kCapSides; ++k)
                            {
                                const int n = (k + 1) % kCapSides;
                                auto at = [&](int ring, int i) { return first + ring * kCapSides + i; };
                                for (int ring = 0; ring < 4; ring += 2)   // hem, wall
                                {
                                    face(at(ring, k), at(ring, n), at(ring + 1, k));
                                    face(at(ring, n), at(ring + 1, n), at(ring + 1, k));
                                }
                                face(at(4, k), at(4, n), at(4, kCapSides));
                            }
                            capped = true;
                        }
                        // Give the added vertices their slots.
                        std::vector<int> slotOf(w.add.size());
                        size_t nextVert = 0;
                        std::vector<std::vector<uint8_t>> slotBytes;
                        for (const NewVert& nv : w.add)
                            slotBytes.emplace_back(g.slots + static_cast<size_t>(nv.slotFrom) * g.slotSize,
                                g.slots + static_cast<size_t>(nv.slotFrom + 1) * g.slotSize);
                        for (size_t k = 0; k < w.add.size(); ++k)
                        {
                            while (vertUsed[nextVert])
                                ++nextVert;
                            vertUsed[nextVert] = 1;
                            --freeVerts;
                            const int vi = mesh.base + static_cast<int>(nextVert);
                            c.undo.Poke(c.verts + static_cast<size_t>(vi) * kVvdVert, &w.add[k].v, kVvdVert);
                            if (c.tangents)
                                c.undo.Poke(c.tangents + static_cast<size_t>(vi) * kVvdTangent, w.add[k].tan, kVvdTangent);
                            const uint16_t id = static_cast<uint16_t>(nextVert);
                            std::memcpy(slotBytes[k].data() + 4, &id, 2);
                            slotOf[k] = freeSlots[k];
                            c.undo.Poke(g.slots + static_cast<size_t>(freeSlots[k]) * g.slotSize, slotBytes[k].data(),
                                static_cast<size_t>(g.slotSize));
                        }
                        for (auto& tri : w.out)
                            for (int& k : tri)
                                if (k >= newBase)
                                    k = slotOf[static_cast<size_t>(k - newBase)];
                    }
                    // Indices: the result, then degenerate filler (the counts stay).
                    std::vector<uint16_t> ix(static_cast<size_t>(g.nIndices), 0);
                    const size_t n = std::min(w.out.size(), ix.size() / 3);
                    for (size_t k = 0; k < n; ++k)
                        for (int j = 0; j < 3; ++j)
                            ix[k * 3 + j] = static_cast<uint16_t>(w.out[k][j]);
                    const uint16_t fill = n ? ix[0] : 0;
                    std::fill(ix.begin() + static_cast<std::ptrdiff_t>(n * 3), ix.end(), fill);
                    c.undo.Poke(g.indices, ix.data(), ix.size() * 2);
                }
            }
            ++c.res.arms;
            c.res.uncapped += !capped && most > 0;   // nothing crosses: a part wholly behind the cut
        }
    }

    ArmClipResult ClipViewmodelArms(const uint8_t* mdl, uint8_t* vvd, uint8_t* vtx, float cuffLength, ArmClipUndo& undo,
        DarkTexelFn darkTexel)
    {
        ArmClipResult res;
        auto fail = [&](const char* why) { res.why = why; return res; };
        if (!mdl || !vvd || !vtx || std::memcmp(mdl, "IDST", 4) != 0)
            return fail("no model data");
        if (std::memcmp(vvd, "IDSV", 4) != 0 || I32(vvd + 4) != 4 || I32(vvd + 8) != I32(mdl + 8))
            return fail("vvd header");
        if (I32(vtx) != 7 || I32(vtx + 16) != I32(mdl + 8))
            return fail("vtx header");
        if (I32(vvd + 48) != 0 || I32(vtx + 20) != 1)
            return fail("more than one LOD");
        Rig rig;
        if (!ReadRig(mdl, rig))
            return fail("no arm bones");
        const int total = I32(vvd + 16);
        const int vStart = I32(vvd + 56), tStart = I32(vvd + 60);
        const int parts = I32(mdl + 232);
        if (total <= 0 || total > 1000000 || vStart < 64 || parts <= 0 || parts > 64 || I32(vtx + 28) != parts)
            return fail("vertex / body part counts");
        Clipper c{ rig, vvd + vStart, tStart > 0 ? vvd + tStart : nullptr, undo, res, darkTexel };
        const int nTex = I32(mdl + 204), texAt = I32(mdl + 208);

        for (int p = 0; p < parts; ++p)
        {
            const uint8_t* bp = mdl + I32(mdl + 236) + p * 16;
            uint8_t* xbp = vtx + I32(vtx + 32) + p * 8;
            const int models = I32(bp + 4);
            if (models <= 0 || models > 64 || I32(xbp) != models)
                continue;
            for (int k = 0; k < models; ++k)
            {
                const uint8_t* md = bp + I32(bp + 12) + k * 148;
                const int nMesh = I32(md + 72);
                if (nMesh <= 0 || nMesh > 64)
                    continue;
                uint8_t* xm = xbp + I32(xbp + 4) + k * 8;
                uint8_t* lod = xm + I32(xm + 4);
                if (I32(xm) != 1 || I32(lod) != nMesh)
                    continue;
                std::vector<Mesh> meshes(static_cast<size_t>(nMesh));
                bool sane = true;
                for (int m = 0; m < nMesh && sane; ++m)
                {
                    const uint8_t* ms = md + I32(md + 76) + m * 116;
                    Mesh& mesh = meshes[m];
                    mesh.base = I32(md + 84) / kVvdVert + I32(ms + 12);
                    mesh.count = I32(ms + 8);
                    if (const int mat = I32(ms); mat >= 0 && mat < nTex)
                    {
                        const uint8_t* tx = mdl + texAt + mat * 64;
                        mesh.material = reinterpret_cast<const char*>(tx + I32(tx));
                    }
                    sane = mesh.base >= 0 && mesh.count >= 0 && mesh.count <= 65536 && mesh.base + mesh.count <= total;
                    uint8_t* xh = lod + I32(lod + 4) + m * 9;
                    const int groups = I32(xh);
                    sane = sane && groups >= 0 && groups <= 64;
                    for (int gi = 0; gi < groups && sane; ++gi)
                    {
                        uint8_t* gh = xh + I32(xh + 4) + gi * 25;
                        Group g;
                        g.nSlots = I32(gh);
                        g.slots = gh + I32(gh + 4);
                        g.nIndices = I32(gh + 8);
                        g.indices = gh + I32(gh + 12);
                        g.slotSize = (gh[24] & 0x10) ? 11 : 9;
                        const int strips = I32(gh + 16);
                        sane = g.nSlots >= 0 && g.nSlots <= 65536 && g.nIndices >= 0 && g.nIndices <= 1000000
                            && strips >= 0 && strips <= 4096;
                        for (int si = 0; si < strips && sane; ++si)
                            sane = ((gh + I32(gh + 20) + si * 27)[18] & 1) != 0;   // triangle lists only
                        g.canSplit = strips == 1;
                        for (int j = 0; j < g.nSlots && sane; ++j)
                            sane = U16(g.slots + j * g.slotSize + 4) < mesh.count;
                        for (int j = 0; j < g.nIndices && sane; ++j)
                            sane = U16(g.indices + j * 2) < g.nSlots;
                        mesh.groups.push_back(g);
                    }
                }
                if (!sane)
                {
                    res.why = "mesh layout";
                    continue;
                }
                for (int s = 0; s < 2; ++s)
                {
                    if (!rig.ok[s])
                        continue;
                    // The sleeve = the mesh reaching farthest up the arm; it
                    // starts at its foremost forearm vertex.
                    int sleeve = -1;
                    float start = 0.f, reach = 0.f;
                    auto findSleeve = [&](uint8_t part, float from) {
                        for (int m = 0; m < nMesh; ++m)
                        {
                            float lo = 1e9f, hi = -1e9f;
                            for (const Group& g : meshes[m].groups)
                                for (int j = 0; j < g.nIndices; ++j)
                                {
                                    const Vert v = c.Get(SlotVert(meshes[m], g, U16(g.indices + j * 2)));
                                    const float x = c.Ax(v, s);
                                    if (c.PartOf(v, s) != part || x < from)
                                        continue;
                                    lo = std::min(lo, x);
                                    hi = std::max(hi, x);
                                }
                            if (hi > lo && hi > reach)
                            {
                                sleeve = m;
                                start = lo;
                                reach = hi;
                            }
                        }
                    };
                    findSleeve(kFore, -1e9f);
                    // An arm skinned to its wrist alone (Classic Weapons Pack
                    // .357, right armour): what of it lies behind the wrist.
                    if (sleeve < 0)
                    {
                        findSleeve(kHand, 0.f);
                        if (reach < 6.f)
                            sleeve = -1;    // just a hand
                    }
                    // Arm vertices far in front of their wrist: the mesh was not
                    // bound to this pose, lengths along it mean nothing.
                    if (sleeve >= 0 && start < -4.f)
                    {
                        undo.Restore();
                        res = ArmClipResult{};
                        return fail("arms not at the bind pose");
                    }
                    const float cut = std::clamp(start, -0.5f, 2.f) + std::max(cuffLength, 0.2f);
                    if (sleeve < 0 || reach <= cut)
                        continue;
                    const int open = res.uncapped;
                    CutArm(c, meshes, s, cut);
                    char line[160];
                    std::snprintf(line, sizeof(line), "%s%d.%d %c sleeve %.2f..%.2f cut %.2f%s", res.info.empty() ? "" : "; ", p, k,
                        s ? 'R' : 'L', start, reach, cut, res.uncapped > open ? " OPEN" : "");
                    res.info += line;
                }
            }
        }
        if (!res.arms && !res.why)
            res.why = "no arm runs past the cut";
        return res;
    }
}
