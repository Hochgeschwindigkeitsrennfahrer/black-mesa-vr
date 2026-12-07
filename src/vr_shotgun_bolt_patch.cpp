#include "vr_shotgun_bolt_patch.h"

#include <cstring>

namespace bmvr
{
    namespace
    {
        // Stock Black Mesa models/weapons/v_shotgun.mdl (build 26768221): .mdl and
        // .vtx checksum, gun strip group (body part 0, model 0, LOD 0, mesh 0,
        // group 0: one hardware-skinned strip, bones gun / pump / breach).
        constexpr uint32_t kChecksum = 0x65DDBF10u;
        constexpr int kGroupVerts = 34512;
        constexpr uint8_t kGroupFlags = 0x02;    // STRIPGROUP_IS_HWSKINNED; 0x10 would mean 11-byte vertices
        constexpr int kBoneGun = 1, kBonePump = 2, kBoneBreach = 3;
        constexpr int8_t kHwGun = 0, kHwBreach = 2;
        constexpr int kVertSize = 9;             // OptimizedModel::Vertex_t
        constexpr int kVertNumBones = 3, kVertBoneId = 6;

        struct VertRange { int first, last; };
        // tools/shotgun_bolt_verts.py: the slide (143 triangles) and the handle
        // on its stem (116), 305 vertices, no triangle shared with the rest.
        constexpr VertRange kRanges[] = {
            { 13710, 13764 },
            { 14010, 14044 },
            { 20617, 20691 },
            { 20698, 20713 },
            { 20717, 20768 },
            { 30389, 30391 },
            { 30395, 30397 },
            { 30401, 30403 },
            { 30407, 30409 },
            { 30418, 30425 },
            { 34358, 34374 },
            { 34381, 34388 },
            { 34485, 34511 },
        };

        int32_t I32(const uint8_t* p)
        {
            int32_t v;
            std::memcpy(&v, p, 4);
            return v;
        }

        // A header's (count, offset) pair: count in [min,max], target inside 16 MB.
        const uint8_t* Child(const uint8_t* hdr, int countAt, int offsetAt, int minCount, int maxCount)
        {
            const int32_t n = I32(hdr + countAt);
            const int32_t o = I32(hdr + offsetAt);
            if (n < minCount || n > maxCount || o <= 0 || o > (16 << 20))
                return nullptr;
            return hdr + o;
        }
    }

    bool IsStockBmShotgun(const uint8_t* studioHdr)
    {
        if (!studioHdr)
            return false;
        if (static_cast<uint32_t>(I32(studioHdr + 8)) != kChecksum)
            return false;
        static const char kName[] = "weapons\\v_shotgun.mdl";
        return std::memcmp(studioHdr + 12, kName, sizeof(kName)) == 0;
    }

    ShotgunBoltVtx LocateShotgunBoltVtx(uint8_t* vtx)
    {
        ShotgunBoltVtx r;
        if (!vtx)
        {
            r.why = "no vtx";
            return r;
        }
        // FileHeader_t: version 0, checksum 16, numLODs 20, bodyparts 28/32.
        if (I32(vtx) != 7 || static_cast<uint32_t>(I32(vtx + 16)) != kChecksum || I32(vtx + 20) != 1)
        {
            r.why = "vtx header (version / checksum / LOD count)";
            return r;
        }
        const uint8_t* bp = Child(vtx, 28, 32, 1, 64);
        const uint8_t* model = bp ? Child(bp, 0, 4, 1, 64) : nullptr;
        const uint8_t* lod = model ? Child(model, 0, 4, 1, 1) : nullptr;
        const uint8_t* mesh = lod ? Child(lod, 0, 4, 1, 64) : nullptr;
        const uint8_t* group = mesh ? Child(mesh, 0, 4, 1, 64) : nullptr;
        if (!group)
        {
            r.why = "vtx body part / model / LOD / mesh headers";
            return r;
        }
        // StripGroupHeader_t (25 bytes): verts 0/4, indices 8/12, strips 16/20, flags 24.
        if (I32(group) != kGroupVerts || group[24] != kGroupFlags || I32(group + 16) != 1)
        {
            r.why = "gun strip group (vertex count / flags / strip count)";
            return r;
        }
        const uint8_t* strip = Child(group, 16, 20, 1, 1);
        // StripHeader_t (27 bytes): bone state changes 19/23 = {hardwareID, newBoneID}.
        const uint8_t* bsc = strip ? Child(strip, 19, 23, 3, 3) : nullptr;
        if (!bsc || I32(bsc + 0) != kHwGun || I32(bsc + 4) != kBoneGun || I32(bsc + 8) != 1 || I32(bsc + 12) != kBonePump
            || I32(bsc + 16) != kHwBreach || I32(bsc + 20) != kBoneBreach)
        {
            r.why = "gun strip bone list (gun / pump / breach)";
            return r;
        }
        const int32_t vo = I32(group + 4);
        if (vo <= 0 || vo > (16 << 20))
        {
            r.why = "vertex offset";
            return r;
        }
        uint8_t* verts = vtx + (group - vtx) + vo;
        int onGun = 0, onBreach = 0;
        for (const VertRange& rg : kRanges)
        {
            for (int k = rg.first; k <= rg.last; ++k)
            {
                const uint8_t* v = verts + k * kVertSize;
                if (v[kVertNumBones] != 1)
                    continue;
                const int8_t id = static_cast<int8_t>(v[kVertBoneId]);
                onGun += id == kHwGun;
                onBreach += id == kHwBreach;
            }
        }
        if (onBreach == kShotgunBoltVertCount)
            r.alreadyPatched = true;
        else if (onGun != kShotgunBoltVertCount)
        {
            r.why = "handle / slide vertices not all single-bone on bone_gun";
            return r;
        }
        r.verts = verts;
        r.bytes = static_cast<size_t>(kGroupVerts) * kVertSize;
        return r;
    }

    int ApplyShotgunBoltVtx(const ShotgunBoltVtx& loc)
    {
        if (!loc.verts || loc.alreadyPatched)
            return 0;
        int n = 0;
        for (const VertRange& rg : kRanges)
        {
            for (int k = rg.first; k <= rg.last; ++k)
            {
                loc.verts[k * kVertSize + kVertBoneId] = static_cast<uint8_t>(kHwBreach);
                ++n;
            }
        }
        return n;
    }
}
