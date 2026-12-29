// g++ -std=c++17 -Isrc tools/tests/gun_pivot_test.cpp && ./a.out
#include "vr_gun_pivot.h"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::printf("FAILED line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
struct V
{
    float x, y, z;
    V(float a = 0, float b = 0, float c = 0) : x(a), y(b), z(c) {}
    float Dot(const V& o) const { return x * o.x + y * o.y + z * o.z; }
    V operator+(const V& o) const { return V(x + o.x, y + o.y, z + o.z); }
    V operator-(const V& o) const { return V(x - o.x, y - o.y, z - o.z); }
    V operator*(float s) const { return V(x * s, y * s, z * s); }
    float Len() const { return std::sqrt(Dot(*this)); }
};
using namespace bmvr::gunpivot;
static void Basis(V f, V up, V b[3]) { CHECK(Unit(f)); V r = Cross(f, up); CHECK(Unit(r)); b[0] = f; b[1] = r; b[2] = Cross(r, f); }
static V At(const V b[3], const V& l) { return b[0] * l.x + b[1] * l.y + b[2] * l.z; }
int main()
{
    V b0[3]; Basis(V(1, 0.2f, -0.1f), V(0, 0, 1), b0);
    const V gripL(-3.9f, 0.3f, -1.5f), supL[] = { V(12.8f, -3.4f, -0.2f), V(5.4f, -1.9f, 0.5f), V(9.6f, -3.9f, -0.4f) };   // shotgun, MP5, crossbow (units)
    const V grip = At(b0, gripL);
    CHECK(Shift(grip, b0, b0).Len() < 1e-4f);   // not turned: nothing moves
    for (const V& s : supL)
        for (float yaw = -60; yaw <= 60; yaw += 5)
            for (float pitch = -40; pitch <= 40; pitch += 5)
            {
                // The support hand somewhere round the grip, at its distance on the gun: the gun has to meet both hands.
                const V l = s - gripL;
                const float y = yaw / 57.29578f, p = pitch / 57.29578f;
                const V hand = (b0[0] * (std::cos(y) * std::cos(p)) + b0[1] * (std::sin(y) * std::cos(p)) + b0[2] * std::sin(p)) * l.Len();
                V f; CHECK(Aim(hand, l.y, l.z, b0[2], f));
                V b1[3]; Basis(f, b0[2], b1);
                const V origin = Shift(grip, b0, b1);
                CHECK((origin + At(b1, gripL) - grip).Len() < 1e-3f);           // trigger hand stays
                CHECK((origin + At(b1, s) - (grip + hand)).Len() < 0.15f);      // support point under the other hand (< 4 mm)
            }
    // The same 2 cm of the support hand turns the gun less than from the aim point (MP5).
    auto turn = [&](const V& from) {
        const V a = supL[1] - from, c = a + V(0, 0.79f, 0);
        return std::acos(a.Dot(c) / (a.Len() * c.Len()));
    };
    CHECK(turn(gripL) < turn(V()) * 0.7f);
    V f; CHECK(!Aim(V(), 0.f, 0.f, V(0, 0, 1), f));
    std::printf("gun pivot: ok\n");
}
