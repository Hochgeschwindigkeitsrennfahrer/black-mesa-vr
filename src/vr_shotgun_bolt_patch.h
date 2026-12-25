#pragma once
#include <cstddef>
#include <cstdint>

// Black Mesa shotgun: its handle and ejection-port slide are part of the gun
// body in v_shotgun (skinned to bone_gun, no stock clip moves them). At model
// load (LoadModel hook, hooks.cpp) their .vtx vertices get bone_breach's
// hardware bone, so the bolt bone the mod slides with the pump carries them.
// No game or Windows dependencies (host test: tools/tests/shotgun_bolt_patch_test.cpp).
// Vertex list: tools/shotgun_bolt_verts.py.
namespace bmvr
{
    // studiohdr_t of the stock Black Mesa v_shotgun (checksum and name).
    bool IsStockBmShotgun(const uint8_t* studioHdr);

    struct ShotgunBoltVtx
    {
        uint8_t* verts = nullptr;     // strip group vertex array (9-byte Vertex_t)
        size_t bytes = 0;             // its size
        bool alreadyPatched = false;  // every listed vertex already on bone_breach
        const char* why = nullptr;    // set when the layout is not the known one
    };
    // Checks the .vtx handed to LoadModel against the known layout (version,
    // checksum, one LOD, the gun's strip group and its bone list, every listed
    // vertex on bone_gun). verts == nullptr: do not patch (why says why).
    ShotgunBoltVtx LocateShotgunBoltVtx(uint8_t* vtx);
    // Moves the listed vertices to bone_breach. Returns how many.
    int ApplyShotgunBoltVtx(const ShotgunBoltVtx& loc);
    constexpr int kShotgunBoltVertCount = 305;
}
