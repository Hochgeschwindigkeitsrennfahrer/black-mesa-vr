#include "vm_autopose.h"

#include <cmath>
#include <cstring>
#include <vector>

// Studio header walk mirrors tools/mdl_anim.py (MDL v48 layout, same field
// offsets), first frame of the idle sequence only (no blending).

namespace vm_autopose
{
namespace
{
    constexpr uint8_t kAnimRawPos = 0x01;
    constexpr uint8_t kAnimRawRot = 0x02;
    constexpr uint8_t kAnimAnimPos = 0x04;
    constexpr uint8_t kAnimAnimRot = 0x08;
    constexpr uint8_t kAnimDelta = 0x10;
    constexpr uint8_t kAnimRawRot2 = 0x20;

    struct Reader
    {
        const uint8_t* d;
        size_t len;
        bool ok = true;
        bool in(long long o, size_t n)
        {
            if (o < 0 || static_cast<unsigned long long>(o) + n > len)
            {
                ok = false;
                return false;
            }
            return true;
        }
        int i32(long long o)
        {
            int v = 0;
            if (in(o, 4))
                std::memcpy(&v, d + o, 4);
            return v;
        }
        short i16(long long o)
        {
            short v = 0;
            if (in(o, 2))
                std::memcpy(&v, d + o, 2);
            return v;
        }
        uint16_t u16(long long o)
        {
            uint16_t v = 0;
            if (in(o, 2))
                std::memcpy(&v, d + o, 2);
            return v;
        }
        uint64_t u64(long long o)
        {
            uint64_t v = 0;
            if (in(o, 8))
                std::memcpy(&v, d + o, 8);
            return v;
        }
        uint8_t u8(long long o) { return in(o, 1) ? d[o] : 0; }
        float f32(long long o)
        {
            float v = 0.f;
            if (in(o, 4))
                std::memcpy(&v, d + o, 4);
            return v;
        }
        // Zero-terminated name, compared case-insensitively.
        bool nameIs(long long o, const char* want)
        {
            for (size_t k = 0;; ++k)
            {
                if (!in(o + static_cast<long long>(k), 1))
                    return false;
                char c = static_cast<char>(d[o + k]);
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
                if (c != want[k])
                    return false;
                if (!c)
                    return true;
            }
        }
        bool nameStartsWith(long long o, const char* prefix)
        {
            for (size_t k = 0; prefix[k]; ++k)
            {
                if (!in(o + static_cast<long long>(k), 1))
                    return false;
                char c = static_cast<char>(d[o + k]);
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
                if (c != prefix[k])
                    return false;
            }
            return true;
        }
    };

    struct Mat
    {
        float m[3][4];
    };

    Mat Mul(const Mat& a, const Mat& b)
    {
        Mat r{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j)
                r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j]
                    + (j == 3 ? a.m[i][3] : 0.f);
        return r;
    }

    Mat QuatMatrix(const float q[4], const float p[3])
    {
        const float x = q[0], y = q[1], z = q[2], w = q[3];
        Mat r{};
        r.m[0][0] = 1.f - 2.f * y * y - 2.f * z * z;
        r.m[0][1] = 2.f * x * y - 2.f * w * z;
        r.m[0][2] = 2.f * x * z + 2.f * w * y;
        r.m[1][0] = 2.f * x * y + 2.f * w * z;
        r.m[1][1] = 1.f - 2.f * x * x - 2.f * z * z;
        r.m[1][2] = 2.f * y * z - 2.f * w * x;
        r.m[2][0] = 2.f * x * z - 2.f * w * y;
        r.m[2][1] = 2.f * y * z + 2.f * w * x;
        r.m[2][2] = 1.f - 2.f * x * x - 2.f * y * y;
        r.m[0][3] = p[0];
        r.m[1][3] = p[1];
        r.m[2][3] = p[2];
        return r;
    }

    void AngleQuat(const float e[3], float q[4])
    {
        const float sy = std::sin(e[2] * 0.5f), cy = std::cos(e[2] * 0.5f);
        const float sp = std::sin(e[1] * 0.5f), cp = std::cos(e[1] * 0.5f);
        const float sr = std::sin(e[0] * 0.5f), cr = std::cos(e[0] * 0.5f);
        const float srcp = sr * cp, crsp = cr * sp, crcp = cr * cp, srsp = sr * sp;
        q[0] = srcp * cy - crsp * sy;
        q[1] = crsp * cy + srcp * sy;
        q[2] = crcp * sy - srsp * cy;
        q[3] = crcp * cy + srsp * sy;
    }

    float Half(uint16_t h)
    {
        const int s = (h >> 15) & 1, e = (h >> 10) & 0x1f, f = h & 0x3ff;
        float v;
        if (e == 0)
            v = std::ldexp(static_cast<float>(f), -24);
        else if (e == 31)
            v = f ? NAN : INFINITY;
        else
            v = std::ldexp(static_cast<float>(f | 0x400), e - 25);
        return s ? -v : v;
    }

    // ExtractAnimValue at frame 0: the first value of the run.
    float AnimValue0(Reader& r, long long vo, float scale)
    {
        int k = 0;
        for (int guard = 0; guard < 4096; ++guard)
        {
            const int valid = r.u8(vo), total = r.u8(vo + 1);
            if (!r.ok)
                return 0.f;
            if (total > k)
                break;
            k -= total;
            vo += 2LL * (valid + 1);
            if (r.u8(vo + 1) == 0)
                return 0.f;
        }
        const int valid = r.u8(vo);
        const int n = valid > k ? k + 1 : valid;
        return static_cast<float>(r.i16(vo + 2LL * n)) * scale;
    }

    struct Bone
    {
        int parent;
        float pos[3], quat[4], rot[3], posscale[3], rotscale[3];
    };
}

bool Measure(const uint8_t* hdr, size_t len, IdlePose& out, const char** whyNot)
{
    auto fail = [&](const char* why) {
        if (whyNot)
            *whyNot = why;
        return false;
    };
    out = IdlePose{};
    if (!hdr || len < 408)
        return fail("short header");
    Reader r{ hdr, len };
    if (r.i32(0) != 0x54534449 /* IDST */)
        return fail("not a studio header");
    const int version = r.i32(4);
    if (version < 44 || version > 49)
        return fail("unknown studio version");
    out.checksum = r.i32(8);

    const int nb = r.i32(156), bi = r.i32(160);
    if (nb <= 0 || nb > 512)
        return fail("bone count");
    std::vector<Bone> bones(static_cast<size_t>(nb));
    for (int k = 0; k < nb; ++k)
    {
        const long long o = bi + 216LL * k;
        Bone& b = bones[static_cast<size_t>(k)];
        b.parent = r.i32(o + 4);
        float f[16];
        for (int j = 0; j < 16; ++j)
            f[j] = r.f32(o + 32 + 4LL * j);
        std::memcpy(b.pos, f, 12);
        std::memcpy(b.quat, f + 3, 16);
        std::memcpy(b.rot, f + 7, 12);
        std::memcpy(b.posscale, f + 10, 12);
        std::memcpy(b.rotscale, f + 13, 12);
        if (b.parent >= k)
            return fail("bone parent order");
    }
    if (!r.ok)
        return fail("bone table");

    // Idle sequence: "idle1", else the first label starting with "idle".
    const int ns = r.i32(188), si = r.i32(192);
    long long seq = -1;
    for (int pass = 0; pass < 2 && seq < 0; ++pass)
        for (int k = 0; k < ns && k < 4096; ++k)
        {
            const long long o = si + 212LL * k;
            const long long label = o + r.i32(o + 4);
            if (pass == 0 ? r.nameIs(label, "idle1") : r.nameStartsWith(label, "idle"))
            {
                seq = o;
                break;
            }
        }
    if (seq < 0 || !r.ok)
        return fail("no idle sequence");
    const int animIdx = r.i16(seq + r.i32(seq + 60));
    const int na = r.i32(180), ai = r.i32(184);
    if (animIdx < 0 || animIdx >= na)
        return fail("idle animation index");
    const long long a = ai + 100LL * animIdx;
    const int animFlags = r.i32(a + 12);
    int block = r.i32(a + 52), index = r.i32(a + 56);
    if (r.i32(a + 84) != 0)   // sectionframes: frame 0 = section 0
    {
        const long long so = a + r.i32(a + 80);
        block = r.i32(so);
        index = r.i32(so + 4);
    }
    if (!r.ok)
        return fail("animation header");
    if (block != 0)
        return fail("animation in an .ani block");
    const bool delta = (animFlags & 0x04) != 0;

    // Per-bone frame-0 local pose.
    std::vector<float> lpos(static_cast<size_t>(nb) * 3), lquat(static_cast<size_t>(nb) * 4);
    std::vector<char> animated(static_cast<size_t>(nb), 0);
    for (int k = 0; k < nb; ++k)
    {
        const Bone& b = bones[static_cast<size_t>(k)];
        for (int j = 0; j < 3; ++j)
            lpos[k * 3 + j] = delta ? 0.f : b.pos[j];
        for (int j = 0; j < 4; ++j)
            lquat[k * 4 + j] = delta ? (j == 3 ? 1.f : 0.f) : b.quat[j];
    }
    long long po = a + index;
    for (int guard = 0; guard < 1024; ++guard)
    {
        const int bone = r.u8(po);
        const uint8_t fl = r.u8(po + 1);
        const short next = r.i16(po + 2);
        if (!r.ok)
            return fail("animation data");
        if (bone < nb && !animated[static_cast<size_t>(bone)])
        {
            animated[static_cast<size_t>(bone)] = 1;
            const Bone& b = bones[static_cast<size_t>(bone)];
            long long o = po + 4;
            float* q = &lquat[bone * 4];
            if (fl & kAnimRawRot)
            {
                const uint16_t x = r.u16(o), y = r.u16(o + 2), zw = r.u16(o + 4);
                q[0] = (static_cast<int>(x) - 32768) / 32768.f;
                q[1] = (static_cast<int>(y) - 32768) / 32768.f;
                q[2] = (static_cast<int>(zw & 0x7fff) - 16384) / 16384.f;
                q[3] = std::sqrt(std::fmax(0.f, 1.f - q[0] * q[0] - q[1] * q[1] - q[2] * q[2]));
                if (zw & 0x8000)
                    q[3] = -q[3];
                o += 6;
            }
            else if (fl & kAnimRawRot2)
            {
                const uint64_t v = r.u64(o);
                q[0] = (static_cast<long long>(v & 0x1fffff) - 1048576) / 1048576.5f;
                q[1] = (static_cast<long long>((v >> 21) & 0x1fffff) - 1048576) / 1048576.5f;
                q[2] = (static_cast<long long>((v >> 42) & 0x1fffff) - 1048576) / 1048576.5f;
                q[3] = std::sqrt(std::fmax(0.f, 1.f - q[0] * q[0] - q[1] * q[1] - q[2] * q[2]));
                if (v >> 63)
                    q[3] = -q[3];
                o += 8;
            }
            else if (fl & kAnimAnimRot)
            {
                float e[3];
                for (int j = 0; j < 3; ++j)
                {
                    const short off = r.i16(o + 2LL * j);
                    e[j] = off > 0 ? AnimValue0(r, o + off, b.rotscale[j]) : 0.f;
                    if (!(fl & kAnimDelta))
                        e[j] += b.rot[j];
                }
                AngleQuat(e, q);
                o += 6;
            }
            else if (fl & kAnimDelta)
            {
                q[0] = q[1] = q[2] = 0.f;
                q[3] = 1.f;
            }
            float* p = &lpos[bone * 3];
            if (fl & kAnimRawPos)
            {
                for (int j = 0; j < 3; ++j)
                    p[j] = Half(r.u16(o + 2LL * j));
            }
            else if (fl & kAnimAnimPos)
            {
                for (int j = 0; j < 3; ++j)
                {
                    const short off = r.i16(o + 2LL * j);
                    p[j] = off > 0 ? AnimValue0(r, o + off, b.posscale[j]) : 0.f;
                    if (!(fl & kAnimDelta))
                        p[j] += b.pos[j];
                }
            }
            else if (fl & kAnimDelta)
                p[0] = p[1] = p[2] = 0.f;
        }
        if (next == 0)
            break;
        po += next;
    }
    if (!r.ok)
        return fail("animation data");

    std::vector<Mat> world(static_cast<size_t>(nb));
    for (int k = 0; k < nb; ++k)
    {
        const Mat m = QuatMatrix(&lquat[k * 4], &lpos[k * 3]);
        const int parent = bones[static_cast<size_t>(k)].parent;
        world[static_cast<size_t>(k)] = parent >= 0 ? Mul(world[static_cast<size_t>(parent)], m) : m;
    }

    // Barrel attachment.
    const int nAtt = r.i32(240), attIdx = r.i32(244);
    static const char* const kAttachments[] = { "muzzle", "bolt_spawn" };
    for (const char* want : kAttachments)
    {
        for (int k = 0; k < nAtt && k < 256 && !out.attachment[0]; ++k)
        {
            const long long o = attIdx + 92LL * k;
            if (!r.nameIs(o + r.i32(o), want))
                continue;
            const int bone = r.i32(o + 8);
            if (bone < 0 || bone >= nb)
                continue;
            Mat local{};
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 4; ++j)
                    local.m[i][j] = r.f32(o + 12 + 16LL * i + 4LL * j);
            const Mat m = Mul(world[static_cast<size_t>(bone)], local);
            const float fx = m.m[0][0], fy = m.m[1][0], fz = m.m[2][0];
            out.yaw = std::atan2(fy, fx) * 57.2957795f;
            out.pitch = std::atan2(fz, std::sqrt(fx * fx + fy * fy)) * 57.2957795f;
            std::strncpy(out.attachment, want, sizeof(out.attachment) - 1);
        }
        if (out.attachment[0])
            break;
    }

    // Fist centre, as hooks.cpp LogGunFistVsController.
    static const char* const kFist[] = { "r_wrist", "r_middle1", "r_middle2", "r_middle3" };
    int found = 0;
    float c[3]{};
    for (const char* want : kFist)
        for (int k = 0; k < nb; ++k)
        {
            const long long o = bi + 216LL * k;
            if (!r.nameIs(o + r.i32(o), want))
                continue;
            for (int j = 0; j < 3; ++j)
                c[j] += world[static_cast<size_t>(k)].m[j][3] * 0.25f;
            ++found;
            break;
        }
    if (found == 4)
    {
        out.hasFist = true;
        std::memcpy(out.fist, c, sizeof(c));
    }
    if (!r.ok)
        return fail("attachment or bone names");
    if (whyNot)
        *whyNot = nullptr;
    return true;
}

namespace
{
    struct Reference
    {
        const char* key;
        int checksum;
        const char* attachment;
        float yaw, pitch;
        bool hasFist;
        float fist[3];
    };
    // Black Mesa build 26768221, tools/vm_autopose_ref.py --cpp.
    const Reference kReference[] = {
        { "glock", -1584857732, "muzzle", -0.004f, 1.058f, true, { 16.276f, -4.429f, -7.173f } },
        { "357", -943619594, "muzzle", -0.001f, 2.500f, true, { 9.326f, -4.069f, -7.404f } },
        { "mp5", -898291026, "muzzle", 1.253f, -0.802f, true, { 8.382f, -5.324f, -10.044f } },
        { "shotgun", 1709031184, "muzzle", 3.347f, 2.016f, true, { 9.575f, -8.548f, -11.241f } },
        { "crossbow", 1851878852, "bolt_spawn", 3.792f, -0.582f, true, { 11.908f, -11.497f, -13.173f } },
        { "rpg", -1785189871, "muzzle", 2.987f, 0.000f, true, { 12.533f, -12.072f, -8.107f } },
        { "gauss", 1847955252, "", 0.000f, 0.000f, true, { 13.555f, -12.428f, -17.828f } },
        { "gluon", -1941257158, "", 0.000f, 0.000f, true, { 23.496f, -29.963f, -17.627f } },
        { "hgun", 455268085, "muzzle", 6.691f, 12.532f, true, { 29.442f, -13.974f, -33.373f } },
        { "crowbar", 1357021329, "", 0.000f, 0.000f, true, { 14.864f, -8.355f, -10.925f } },
    };

    // Gluon: the mod draws the gun's right hand on its top handle
    // (hooks.cpp SnapGluonRightHand), so the idle fist (beside the gun) is
    // not where the hand is. The fist on the handle instead: Egon_handle at
    // idle1 frame 0 x the baked grip (R_Wrist + R_Middle1-3 average).
    // Black Mesa: vr_gluon_grip.h; Juniez's Classic Weapons Pack
    // (v_egon_classic.mdl): vr_gluon_grip_classic.h (2026-12-06).
    struct GripFist
    {
        int checksum;
        float fist[3];
    };
    const GripFist kGripFist[] = {
        { -1941257158, { 19.665f, -8.921f, -2.832f } },
        { -1493738926, { 26.368f, -7.555f, -10.050f } },
    };
    const float* GripFistOf(int checksum)
    {
        for (const GripFist& g : kGripFist)
            if (g.checksum == checksum)
                return g.fist;
        return nullptr;
    }
}

Delta Correction(const char* weaponKey, const IdlePose& mod)
{
    Delta d{};
    const Reference* ref = nullptr;
    for (const Reference& e : kReference)
        if (weaponKey && std::strcmp(weaponKey, e.key) == 0)
            ref = &e;
    if (!ref)
        return d;
    d.known = true;
    d.refChecksum = ref->checksum;
    if (mod.checksum == ref->checksum)
    {
        d.sameModel = true;
        return d;
    }
    float yaw = 0.f, pitch = 0.f;
    if (ref->attachment[0] && std::strcmp(ref->attachment, mod.attachment) == 0)
    {
        d.angle = true;
        yaw = ref->yaw - mod.yaw;
        pitch = ref->pitch - mod.pitch;
        d.angleInRange = std::fabs(yaw) <= kMaxAngleDeg && std::fabs(pitch) <= kMaxAngleDeg;
        d.day = yaw;      // + ay turns the gun left (+ model yaw)
        d.dax = pitch;    // + ax turns the muzzle up
    }
    const float* refGrip = GripFistOf(ref->checksum);
    const float* modGrip = GripFistOf(mod.checksum);
    const bool grip = refGrip && modGrip;
    if ((ref->hasFist && mod.hasFist) || grip)
    {
        d.position = true;
        // Where the mod's fist lands after the angle correction (turned about
        // the model origin: yaw about z, then pitch about the turned y).
        const float* mf = grip ? modGrip : mod.fist;
        const float* rf = grip ? refGrip : ref->fist;
        float f[3] = { mf[0], mf[1], mf[2] };
        if (d.angle && d.angleInRange)
        {
            const float cy = std::cos(yaw / 57.2957795f), sy = std::sin(yaw / 57.2957795f);
            const float x = f[0] * cy - f[1] * sy, y = f[0] * sy + f[1] * cy;
            f[0] = x;
            f[1] = y;
            const float cp = std::cos(pitch / 57.2957795f), sp = std::sin(pitch / 57.2957795f);
            const float x2 = f[0] * cp - f[2] * sp, z2 = f[0] * sp + f[2] * cp;
            f[0] = x2;
            f[2] = z2;
        }
        const float mx = rf[0] - f[0], my = rf[1] - f[1], mz = rf[2] - f[2];
        d.positionInRange = std::fabs(mx) <= kMaxMoveUnits && std::fabs(my) <= kMaxMoveUnits
            && std::fabs(mz) <= kMaxMoveUnits;
        // + ox pulls back, + oy moves left, + oz moves down; the gun's offset
        // scales with the model around the controller, so model units = table units.
        d.dox = -mx;
        d.doy = my;
        d.doz = -mz;
    }
    return d;
}
}
