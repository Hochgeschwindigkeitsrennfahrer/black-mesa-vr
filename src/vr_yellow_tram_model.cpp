#include "vr_yellow_tram_model.h"

#include <cmath>
#include <cstring>

namespace bmvr
{
    namespace
    {
        // Stock model, the same in builds 26768221 and 27526170.
        constexpr uint32_t kChecksum = 0x7E83D75Cu;
        constexpr char kName[] = "props_vehicles\\oar_tram.mdl";
        constexpr int kBoneSize = 216;            // mstudiobone_t
        constexpr int kBonesAt = 2960;            // in the copy, after the stock file
        constexpr int kModelVerts = 8349;
        // Model detail below high (r_rootlod 1): the engine drops the vertices only LOD 0 has, moves the
        // meshes' offsets in the .mdl to match and never draws LOD 0 (headless 2026-12-23).
        constexpr int kLod1Verts = 5775;
        constexpr int kVertSize = 48, kVertPos = 16;   // mstudiovertex_t
        constexpr int kVtxVert = 9;               // OptimizedModel::Vertex_t
        constexpr int kStaticProp = 0x10;         // STUDIOHDR_FLAGS_STATIC_PROP

        int32_t I32(const uint8_t* p)
        {
            int32_t v;
            std::memcpy(&v, p, 4);
            return v;
        }
        void Put32(uint8_t* p, int32_t v) { std::memcpy(p, &v, 4); }

        // The bar (a rod along x) and the stem below it. No triangle joins them
        // to the rest of the train.
        bool OnLever(const float (&p)[3])
        {
            const bool bar = p[0] > 13.6f && p[0] < 23.9f && p[1] > -35.5f && p[1] < -33.1f && p[2] > 84.95f && p[2] < 87.35f;
            const bool stem = p[0] > 18.2f && p[0] < 19.4f && p[1] > -35.1f && p[1] < -33.55f && p[2] > 74.f && p[2] < 85.45f;
            return bar || stem;
        }
    }

    bool IsStockYellowTram(const uint8_t* h)
    {
        return h && static_cast<uint32_t>(I32(h + 8)) == kChecksum && I32(h + 76) == kYellowTramHdrBytes
            && std::memcmp(h + 12, kName, sizeof(kName)) == 0 && I32(h + 156) == 1;
    }

    bool BuildYellowTram(const uint8_t* hdr, const uint8_t* vvd, const uint8_t* vtx,
        uint8_t* out, std::vector<uint8_t>& vo, const char** why)
    {
        const int boneAt = I32(hdr + 160);
        if (boneAt <= 0 || boneAt + kBoneSize > kYellowTramHdrBytes)
        {
            *why = "bone table";
            return false;
        }
        if (std::memcmp(vvd, "IDSV", 4) != 0 || I32(vvd + 4) != 4 || static_cast<uint32_t>(I32(vvd + 8)) != kChecksum
            || (I32(vvd + 16) != kModelVerts && I32(vvd + 16) != kLod1Verts) || I32(vvd + 56) < 64 || I32(vvd + 56) > 4096)
        {
            *why = "vvd header";
            return false;
        }
        if (I32(vtx) != 7 || static_cast<uint32_t>(I32(vtx + 16)) != kChecksum || I32(vtx + 20) != 2 || I32(vtx + 28) != 1)
        {
            *why = "vtx header";
            return false;
        }
        // Header: the bone table goes to the end, with the lever's bone after the
        // body's; offsets in a bone count from the bone itself.
        std::memset(out, 0, kYellowTramCopyBytes);
        std::memcpy(out, hdr, kYellowTramHdrBytes);
        for (int b = 0; b < 2; ++b)
        {
            uint8_t* bone = out + kBonesAt + b * kBoneSize;
            std::memcpy(bone, hdr + boneAt, kBoneSize);
            const int moved = boneAt - (kBonesAt + b * kBoneSize);
            for (const int field : { 0, 176 })   // name, surface prop
                if (I32(bone + field))
                    Put32(bone + field, I32(bone + field) + moved);
        }
        Put32(out + kBonesAt + kBoneSize + 4, 0);     // the lever's parent: the body
        Put32(out + 156, 2);
        Put32(out + 160, kBonesAt);
        Put32(out + 76, kYellowTramCopyBytes);
        Put32(out + 152, I32(out + 152) & ~kStaticProp);

        // Mesh: every vertex on hardware bone 0, the lever's on 1, and each strip
        // told which bones those are. The list goes after the file.
        const auto at = [&](int offset, int bytes) { return offset > 0 && bytes >= 0 && offset <= kYellowTramVtxBytes - bytes; };
        const int listAt = (kYellowTramVtxBytes + 3) & ~3;
        vo.assign(static_cast<size_t>(listAt) + 16, 0);
        std::memcpy(vo.data(), vtx, kYellowTramVtxBytes);
        uint8_t* v = vo.data();
        const int32_t list[4] = { 0, 0, 1, 1 };        // {hardware bone, model bone} x 2
        std::memcpy(v + listAt, list, sizeof(list));

        const int bp = I32(v + 32);
        *why = "vtx layout";
        if (!at(bp, 8) || I32(v + bp) != 1)
            return false;
        const int model = bp + I32(v + bp + 4);
        const int mdlPart = I32(hdr + 236);
        if (!at(model, 8) || I32(v + model) != 2 || mdlPart <= 0 || mdlPart > kYellowTramHdrBytes - 16)
            return false;
        const int mdlModel = mdlPart + I32(hdr + mdlPart + 12);
        if (mdlModel <= 0 || mdlModel > kYellowTramHdrBytes - 148 || I32(hdr + mdlModel + 72) != 4)
            return false;
        const int mdlMeshes = mdlModel + I32(hdr + mdlModel + 76);
        if (mdlMeshes <= 0 || mdlMeshes > kYellowTramHdrBytes - 4 * 116)
            return false;
        const uint8_t* verts = vvd + I32(vvd + 56);
        const int haveVerts = I32(vvd + 16), rootLod = haveVerts == kModelVerts ? 0 : 1;
        for (int l = 0; l < 2; ++l)
        {
            const int lod = model + I32(v + model + 4) + l * 12;
            if (!at(lod, 12) || I32(v + lod) != 4)
                return false;
            int lever = 0;
            for (int k = 0; k < 4; ++k)
            {
                const int mesh = lod + I32(v + lod + 4) + k * 9;
                const int first = I32(hdr + mdlMeshes + k * 116 + 12);
                if (!at(mesh, 9) || I32(v + mesh) < 0 || I32(v + mesh) > 4)
                    return false;
                for (int g = 0; g < I32(v + mesh); ++g)
                {
                    const int group = mesh + I32(v + mesh + 4) + g * 25;
                    if (!at(group, 25))
                        return false;
                    const int n = I32(v + group), va = group + I32(v + group + 4);
                    const int strips = I32(v + group + 16), sa = group + I32(v + group + 20);
                    // 0x02 = hardware skinned; 0x10 would mean 11-byte vertices
                    if (n < 0 || n > kModelVerts || !at(va, n * kVtxVert) || strips != 1 || !at(sa, 27) || v[group + 24] != 0x02
                        || I32(v + sa + 19) != 0)
                        return false;
                    for (int i = 0; i < n; ++i)
                    {
                        uint8_t* x = v + va + i * kVtxVert;
                        const int vert = first + (x[4] | x[5] << 8);
                        if (vert < 0 || vert >= (l < rootLod ? kModelVerts : haveVerts))
                            return false;
                        bool on = false;
                        if (l >= rootLod)
                        {
                            float p[3];
                            std::memcpy(p, verts + static_cast<size_t>(vert) * kVertSize + kVertPos, sizeof(p));
                            on = OnLever(p);
                        }
                        lever += on;
                        x[0] = x[1] = x[2] = 0;        // weight 0 (1.0 in the file)
                        x[3] = 1;                      // one bone
                        x[6] = on ? 1 : 0;
                        x[7] = x[8] = 0;
                    }
                    v[sa + 16] = 1;                    // bones per vertex (short)
                    v[sa + 17] = 0;
                    Put32(v + sa + 19, 2);
                    Put32(v + sa + 23, listAt - sa);
                }
            }
            if (l >= rootLod && lever != kYellowLeverVerts[l])
            {
                *why = "lever vertices not where expected";
                return false;
            }
        }
        *why = nullptr;
        return true;
    }

    void YellowTramBones(const float body[3][4], float deg, float (&out)[2][3][4])
    {
        // Lever bone = body * T(pivot) * Rx(deg) * T(-pivot); + brings the top toward -y.
        const float a = deg / 57.29578f, c = std::cos(a), s = std::sin(a);
        const float y = kYellowLeverPivot[1], z = kYellowLeverPivot[2];
        const float ty = y - (c * y - s * z), tz = z - (s * y + c * z);
        for (int r = 0; r < 3; ++r)
        {
            const float b0 = body[r][0], b1 = body[r][1], b2 = body[r][2], b3 = body[r][3];
            out[0][r][0] = b0;
            out[0][r][1] = b1;
            out[0][r][2] = b2;
            out[0][r][3] = b3;
            out[1][r][0] = b0;
            out[1][r][1] = b1 * c + b2 * s;
            out[1][r][2] = b2 * c - b1 * s;
            out[1][r][3] = b3 + b1 * ty + b2 * tz;
        }
    }
}
