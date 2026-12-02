#pragma once

// Per-gun tuning of the hands' grab zones (VR panel Debug tab, under "Show
// grip zones"; dev file VR/grab_zones.txt, never shipped). Offsets in cm in
// the gun's frame (forward, right, up) and a size factor, per zone:
//   0 slide / charging handle / pump, 1 where a magazine / shell / bolt goes
//   in, 2 the seated MP5 magazine (pull it out), 3 the two-hand support grip,
//   4 a second support spot (pistols: under the grip, cupping).
// Built-in defaults per gun (the user's tuning of 2026-12-02); the file
// overrides them per zone.
#include <string>


namespace bmvr::grabzones
{
    enum Zone { kBolt = 0, kMagIn = 1, kSeatedMag = 2, kSupport = 3, kSupport2 = 4, kZoneCount = 5 };
    struct Tune
    {
        float fwd = 0.f, right = 0.f, up = 0.f, size = 1.f;
        // Each side of the box on its own, cm added to the zone's half size:
        // back, front, left, right, down, up.
        float ext[6] = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
    };
    // Box test: 0 at the centre, 1 on its surface (each side with its own
    // half size: base * size + ext, cm -> units by cm).
    float BoxScore(float a, float b, float e, float hf, float hr, float hu, const Tune& t, float cm);
    void BoxHalves(float hf, float hr, float hu, const Tune& t, float cm, float out[6]);
    // Draw thread (hand editing): replace a zone's tuning, saved.
    void Set(const char* weaponKey, int zone, const Tune& t);
    // Any thread. weaponKey = the viewmodel's numpad key ("glock", "mp5", ...).
    Tune Get(const char* weaponKey, int zone);
    // Key of a MagReload weapon id (kWeaponGlock ...), nullptr for none.
    const char* KeyOfMagWeapon(int weapon);

    // Panel rows (the held gun's zone picked by g_EditZone).
    extern float g_EditZone, g_Fwd, g_Right, g_Up, g_Size;
    extern float g_Ext[6];
    // Debug row: move / stretch the picked zone's box with the left hand
    // (trigger held at its centre moves it, at a side drags that side).
    extern bool g_HandEdit;
    // Game -> draw: the off hand's trigger (0..1).
    extern float g_EditTrigger;
    // Game thread, every frame: the rows show the held gun's zone; a changed
    // row goes into it and the file.
    void SyncRows(const std::string& weaponKey);

    // Draw thread -> stereo overlay: up to 4 wire boxes (world space, as
    // drawn) with a colour, shown with "Show grip zones".
    struct Box
    {
        float corners[8][3];
        unsigned color;
    };
    void PublishBoxes(const Box* boxes, int count);
    int CopyBoxes(Box* out, int max);
}
