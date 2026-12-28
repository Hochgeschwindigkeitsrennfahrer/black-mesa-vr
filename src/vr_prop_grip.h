#pragma once
// How a carried prop sits in the glove, found from the prop's own mesh and where it was grabbed.
//
// The fit (PropGrip::Fit) moves the prop a little so that it lies in the palm, and bends every finger joint until its
// skin touches the mesh. It tries a few places and turns near the grab, closes the hand on each, and keeps the one that
// looks most like holding: thumb against the fingers, palm on the surface, little turned and moved. Fingers that wrap
// round a can and lie flat on a crate come out of the same steps; there is no list of props or poses.
//
// No game types here: tools/tests/prop_grip_test.cpp runs vr_prop_grip.cpp by itself. The game's side (which prop, its
// mesh, the worker thread) is vr_prop_grip_game.cpp.
#include "vr_finger_fit.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <vector>

namespace PropGrip
{
    using FingerFit::M34;
    using FingerFit::V3;

    // The prop's triangles with a tree over them: nearest surface, inside or not, first hit of a ray.
    // Open and single-sided meshes are fine: "inside" counts how far the surface goes round the point (winding number),
    // and the fingers stop at the surface itself, whichever side it faces.
    class Mesh
    {
    public:
        void Build(const std::vector<V3>& verts, const std::vector<int>& tris);   // three indices a triangle
        bool Empty() const { return m_Tri.empty(); }
        size_t Triangles() const { return m_Tri.size(); }
        void Triangle(size_t i, V3& a, V3& b, V3& c) const { const Tri& t = m_Tri[i]; a = t.a; b = t.a + t.ab; c = t.a + t.ac; }
        // Distance to the surface, never more than `most` (what is further is not looked for).
        float Distance(const V3& p, float most) const;
        struct Hit { float d = 1e9f; V3 at, normal; };   // normal: the triangle's, turned toward the point asked from
        bool Nearest(const V3& p, float most, Hit& out) const;
        bool Inside(const V3& p) const;
        bool Ray(const V3& from, const V3& dir, float most, Hit& out) const;   // out.d along dir (unit length)
        V3 lo, hi;
        float Radius() const { return FingerFit::Len(hi - lo) * 0.5f; }

    private:
        struct Tri { V3 a, ab, ac; };
        struct Node { V3 lo, hi, dip, mid; float reach = 0.f; int left = -1, first = 0, count = 0; };
        std::vector<Tri> m_Tri;
        std::vector<Node> m_Node;
        int Split(std::vector<int>& order, int first, int count);
        float Turns(const V3& p) const;
    };

    // One glove, ready for fitting. Everything below is in the hand frame (the controller's, game units) once `world` is applied.
    struct Hand
    {
        bool ok = false;
        FingerFit::Hand base;            // joints, rest pose, knuckle line / fingers / out of the palm
        M34 world;                       // glove -> hand frame, with the glove's size
        float size = 1.f;                // game units per glove unit
        static constexpr int kSkin = 28;
        std::vector<V3> skin[5][3];      // the glove's surface, in its joint
        M34 rest[5][3];                  // glove -> joint, at rest
        std::vector<V3> root;            // the knuckles of straight fingers, hand frame
        V3 ball[5][3];                   // middle of that skin, and how far it reaches (game units)
        float ballR[5][3]{};
        float reach[5][3][3]{};          // [finger][joint][part]: at most this far from the joint to that part's skin
        V3 pad[5];                       // middle of the last part's inner side, in its joint
        std::vector<V3> palm;            // wrist and palm, hand frame
        struct Soft { V3 p; int joint[4]; float w[4]; };   // skin between two parts: joint = finger * 3 + part, 15 = the palm
        std::vector<Soft> softAll, soft; // ... glove space; soft = some of them
        V3 stretch[5][3];                // axis and angle that straighten the joint
        float stretchBy[5][3]{};
        V3 n, f, k, c;                   // out of the palm, along the fingers, toward the index finger; the palm's middle on its skin

        // vert(i, position, joint) as FingerFit::Hand::Build; skinned(i, joints[4], weights[4]).
        template <class Vert, class Skinned> void Build(bool right, const int fj[5][3], const std::vector<int>& parents, const std::vector<M34>& bind,
            const M34& gloveToHand, int n_, Vert vert, Skinned skinned)
        {
            base.Build(right, fj, parents, bind, n_, vert);
            std::vector<V3> all[5][3], rest, between;
            softAll.clear();
            for (int i = 0; i < n_; ++i)
            {
                V3 p;
                int j = -1;
                vert(i, p, j);
                bool found = false;
                for (int a = 0; a < 5 && !found; ++a)
                    for (int b = 0; b < 3 && !found; ++b)
                        if (fj[a][b] == j)
                        {
                            all[a][b].push_back(p);
                            found = true;
                        }
                if (!found && j >= 0)
                    rest.push_back(p);
                Soft s;
                s.p = p;
                int js[4];
                float most = 0.f, sum = 0.f;
                skinned(i, js, s.w);
                for (int q = 0; q < 4; ++q)
                {
                    s.joint[q] = 15;
                    for (int a = 0; a < 15; ++a)
                        if (fj[a / 3][a % 3] == js[q])
                            s.joint[q] = a;
                    sum += s.w[q];
                    most = std::max(most, s.w[q]);
                }
                for (float& w : s.w)
                    w /= std::max(sum, 1e-6f);
                if (most < 0.85f * sum)
                {
                    softAll.push_back(s);
                    between.push_back(p);
                }
            }
            soft.clear();
            for (const V3& p : FingerFit::Hand::Spread(between, 140))
                for (const Soft& s : softAll)
                    if (FingerFit::Len(s.p - p) < 1e-7f)
                    {
                        soft.push_back(s);
                        break;
                    }
            Finish(gloveToHand, all, rest);
        }
        // Joints of finger f0 in the space of `to` (hand frame -> there), bent by angle a[3] (radians, below 0 = straightened).
        void Pose(int f0, const M34& to, const float a[3], float swing, M34 out[3]) const;

    private:
        void Finish(const M34& gloveToHand, std::vector<V3> (&all)[5][3], const std::vector<V3>& others);
    };

    enum Kind { kNone, kWrap, kPinch, kEdge, kFlat, kHandle, kKindCount };
    const char* KindName(int kind);

    struct Hold
    {
        bool ok = false;
        Kind kind = kNone;
        M34 prop;                 // prop -> hand frame, where it is held
        float bend[5][3]{};       // joint angles (radians)
        float swing = 0.f;        // thumb toward the palm (degrees)
        unsigned touch = 0;       // fingers on the surface (bit 0 = thumb), bit 5 = palm
        float moved = 0.f;        // how far the grabbed spot went (units), and the prop turned (degrees)
        float turned = 0.f;
        float cost = 0.f;
        int tries = 0;
        int baked = 0;            // 1 + the pose in MagGrip::kPoses; bend and swing unused
    };

    // The hand on a magazine and on a shell, which have baked poses (vr_held_mag_grip.h), for one glove.
    struct MagGrip
    {
        bool ok = false;
        static constexpr int kPoses = 5;   // MP5 magazine, shell, glock's, crossbow's, rocket
        M34 skin[kPoses][5][3];   // the finger joints' skinning, glove space
        M34 wrist;                // the wrist bone in the hand frame, no scale
        float unit = 1.f;         // game units per unit of the hand's model
    };

    struct Grab
    {
        M34 prop;                 // prop -> hand frame at the grab
        V3 aim{ 1.f, 0.f, 0.f };  // which way the hand points (hand frame): where a prop out of reach was grabbed
        // Flares and magazines (user 2026-12-28): however it lay, `up` (prop space) goes to the thumb's side and `at` into the palm.
        V3 up{ 0.f, 0.f, 0.f }, at{ 0.f, 0.f, 0.f };   // up 0 = held as it was grabbed
        bool Upright() const { return FingerFit::Dot(up, up) > 0.25f; }
    };

    // Between two rigid poses, share 0..1 of the way (the turn along its shortest arc).
    M34 Between(const M34& a, const M34& b, float share);

    // Where a prop is held against the hand: from the grab onto the fitted hold, and smoothly on to a better one that comes later.
    struct Eased
    {
        double since = 0.0, turned = 0.0;   // the first hold and the latest one came in (seconds); 0 = none yet
        M34 from, to;
        bool Any() const { return since > 0.0; }
        void Add(const M34& hold, double now)
        {
            from = Any() ? Goal(now) : hold;
            to = hold;
            turned = now;
            if (!Any())
                since = now;
        }
        M34 At(const M34& grab, double now) const { return Any() ? Between(grab, Goal(now), Smooth(now - since)) : grab; }

    private:
        M34 Goal(double now) const { return Between(from, to, Smooth(now - turned)); }
        static float Smooth(double sec)
        {
            const float t = std::clamp(static_cast<float>(sec / 0.16), 0.f, 1.f);
            return t * t * (3.f - 2.f * t);
        }
    };

    // early: called once with a first guess, after about a sixth of the work; `out` is that one improved.
    bool Fit(const Hand& hand, const Mesh& mesh, const Grab& grab, Hold& out, const std::function<void(const Hold&)>& early = {});
}
