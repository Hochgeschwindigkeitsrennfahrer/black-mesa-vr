#pragma once

// The wet blood layer's textures (vr_wet_blood.cpp), made from the game's own
// blood splats (bms/bms_textures_dir.vpk) into bms/materials/bmvr/ on a worker
// thread, once: kept until the game's splats or this generator change.
// Per blood type: wet_blood_<type>_c.vtf (colour: darker where thick, rims,
// clots, grain; alpha = where it is wet) and wet_blood_<type>_n.vtf (normal
// map from the splat's thickness; alpha = reflection mask).

namespace WetBloodTex
{
    // Starts the worker on the first call. True once every file is on disk;
    // false while it works or when it failed (Failed(), logged once).
    bool Ready();
    bool Failed();
}
