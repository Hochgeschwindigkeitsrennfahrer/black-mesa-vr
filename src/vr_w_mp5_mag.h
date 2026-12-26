#pragma once
// The magazine of the MP5 lying around (models/weapons/w_mp5.mdl), on its own bone so it can be left out of the picture
// once it was pulled (row "Put items away by hand", vr_pickup.cpp). The model is one mesh on bone 1; the magazine is 28 of
// its 920 vertices, joined to the rest by no triangle. They go to bone 3 (the brass ejection point, no other vertex on
// it); MagBone() is where that bone must be for the gun to look like stock.
// No game or Windows dependencies.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <vector>

namespace bmvr::wmp5
{
    constexpr uint32_t kChecksum = 0x26D84CFCu;   // stock model, the same in builds 26768221 and 27526170
    constexpr int kVerts = 920, kGunBone = 1, kMagBone = 3, kBones = 4;

    inline int I32(const uint8_t* p)
    {
        int32_t v;
        std::memcpy(&v, p, 4);
        return v;
    }

    inline bool IsStock(const uint8_t* hdr)
    {
        return hdr && static_cast<uint32_t>(I32(hdr + 8)) == kChecksum && I32(hdr + 156) == kBones;
    }

    // The .vtx with the magazine on hardware bone 1 = model bone kMagBone. False: not the known layout.
    inline bool Split(const uint8_t* vtx, std::vector<uint8_t>& out)
    {
        static constexpr uint16_t kMag[] = { 85, 86, 91, 92, 93, 94, 95, 96, 97, 98, 99, 405, 406, 474, 475, 477, 478, 479, 480,
            483, 484, 485, 576, 577, 578, 579, 580, 581 };
        // One body part, model, LOD, mesh, strip group and strip, in this order from the header (dx90 and dx80; the software one, which D3D9 does not use, is refused).
        constexpr int kGroup = 73, kStrip = 98, kFirstVert = 125, kVert = 9, kIndices = 2502;
        if (I32(vtx) != 7 || static_cast<uint32_t>(I32(vtx + 16)) != kChecksum || I32(vtx + 20) != 1 || I32(vtx + 28) != 1
            || I32(vtx + 32) != 36 || I32(vtx + 36) != 1 || I32(vtx + 44) != 1 || I32(vtx + 52) != 1 || I32(vtx + 64) != 1
            || I32(vtx + kGroup) != kVerts || I32(vtx + kGroup + 4) != kFirstVert - kGroup || I32(vtx + kGroup + 8) != kIndices
            || I32(vtx + kGroup + 16) != 1 || I32(vtx + kGroup + 20) != kStrip - kGroup || vtx[kGroup + 24] != 0x02
            || I32(vtx + kStrip + 19) != 1)
            return false;
        // After the indices: the strip's bone list and the (empty) material replacement list; the new bone list goes last.
        constexpr int kTail = kFirstVert + kVerts * kVert + kIndices * 2;
        const int materials = I32(vtx + 24);
        if (materials < kTail || materials > kTail + 64 || I32(vtx + materials) != 0)
            return false;
        const int bytes = materials + 8, listAt = (bytes + 3) & ~3;
        out.assign(static_cast<size_t>(listAt) + 16, 0);
        std::memcpy(out.data(), vtx, bytes);
        int found = 0;
        for (int i = 0; i < kVerts; ++i)
        {
            uint8_t* v = out.data() + kFirstVert + i * kVert;
            const uint16_t id = static_cast<uint16_t>(v[4] | v[5] << 8);
            if (v[3] != 1 || v[6] != 0)
                return false;
            if (std::find(std::begin(kMag), std::end(kMag), id) != std::end(kMag))
            {
                v[6] = 1;
                ++found;
            }
        }
        const int32_t list[4] = { 0, kGunBone, 1, kMagBone };   // {hardware bone, model bone} x 2
        const int32_t changes = 2, at = listAt - kStrip;
        std::memcpy(out.data() + listAt, list, sizeof(list));
        std::memcpy(out.data() + kStrip + 19, &changes, 4);
        std::memcpy(out.data() + kStrip + 23, &at, 4);
        return found == static_cast<int>(std::size(kMag));
    }

    // The renderer leaves out bones no vertex is on (flag 0x400, as the gun's bone has it).
    inline void MarkMagBone(uint8_t* hdr)
    {
        const auto mark = [hdr](int at) {
            const int flags = I32(hdr + at) | 0x400;
            std::memcpy(hdr + at, &flags, 4);
        };
        mark(I32(hdr + 160) + kMagBone * 216 + 160);
        // studiorender reads the flags from the linear bone table when there is one (0x3CB4..0x3D0C): studiohdr2 (+400),
        // its table (+16), the flags' offset in it (+4).
        const int hdr2 = I32(hdr + 400), size = I32(hdr + 76);
        const int linear = hdr2 > 0 && hdr2 + 20 <= size && I32(hdr + hdr2 + 16) > 0 ? hdr2 + I32(hdr + hdr2 + 16) : 0;
        if (linear > 0 && linear + 8 <= size && I32(hdr + linear) == kBones && linear + I32(hdr + linear + 4) + kBones * 4 <= size)
            mark(linear + I32(hdr + linear + 4) + kMagBone * 4);
    }

    // The magazine's middle in the mesh.
    constexpr float kMagMid[3] = { -2.8f, -10.f, 4.8f };

    using Mat = float[3][4];
    // The gun in a fist by its pistol grip: mesh -> hand frame (x ahead along the barrel, y left, z up). In the mesh the
    // barrel runs along (-0.259, -0.966, 0) and the grip and magazine hang toward (0.966, -0.259, 0).
    constexpr Mat kMeshInHand = {
        { -0.259f, -0.966f, 0.f, -3.80f },
        { 0.f, 0.f, 1.f, -4.80f },
        { -0.966f, 0.259f, 0.f, -0.02f } };   // the grip's middle (-1, -3.67, 4.8) at the hand's own

    inline void Mul(const Mat& a, const Mat& b, Mat& o)
    {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                o[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c] + (c == 3 ? a[r][3] : 0.f);
    }

    // Gun bone -> magazine bone with the magazine in place, from the model's own poseToBone matrices.
    // gun = its own poseToBone.
    inline bool MagInGun(const uint8_t* hdr, Mat& o, Mat& gun)
    {
        const int at = I32(hdr + 160), size = I32(hdr + 76);
        if (at <= 0 || at + kBones * 216 > size)
            return false;
        Mat mag, inv;
        std::memcpy(gun, hdr + at + kGunBone * 216 + 96, sizeof(gun));
        std::memcpy(mag, hdr + at + kMagBone * 216 + 96, sizeof(mag));
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 3; ++c)
                inv[r][c] = mag[c][r];
            inv[r][3] = -(mag[0][r] * mag[0][3] + mag[1][r] * mag[1][3] + mag[2][r] * mag[2][3]);
        }
        Mul(gun, inv, o);
        return true;
    }

    // Of a turn and a move.
    inline void Inverse(const Mat& a, Mat& o)
    {
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 3; ++c)
                o[r][c] = a[c][r];
            o[r][3] = -(a[0][r] * a[0][3] + a[1][r] * a[1][3] + a[2][r] * a[2][3]);
        }
    }

    // The bones to draw it with: the game's, the magazine's in place or shrunk to a point (without).
    inline void Bones(const Mat* game, const Mat& magInGun, bool without, Mat (&o)[kBones])
    {
        std::memcpy(o, game, sizeof(o));
        Mul(game[kGunBone], magInGun, o[kMagBone]);
        if (without)
            for (int r = 0; r < 3; ++r)
            {
                o[kMagBone][r][0] = o[kMagBone][r][1] = o[kMagBone][r][2] = 0.f;
                o[kMagBone][r][3] = game[kGunBone][r][3];
            }
    }
}
