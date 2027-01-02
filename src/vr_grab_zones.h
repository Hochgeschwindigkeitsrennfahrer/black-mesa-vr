#pragma once

// Per-gun tuning of the hands' grab zones. Offsets in cm in the gun's frame
// (forward, right, up) and a size factor, per zone:
//   0 slide / charging handle / pump, 1 where a magazine / shell / bolt goes
//   in, 2 the seated MP5 magazine (pull it out), 3 the two-hand support grip,
//   4 a second support spot (pistols: under the grip, cupping).
// Built-in values per gun (the user's tuning in the headset, 2026-12-02).

namespace bmvr::grabzones
{
    enum Zone { kBolt = 0, kMagIn = 1, kSeatedMag = 2, kSupport = 3, kSupport2 = 4, kZoneCount = 5 };
    struct Tune
    {
        float fwd = 0.f, right = 0.f, up = 0.f, size = 1.f;
        // Each side of the box on its own, cm added to the zone's half size:
        // back, front, left, right, down, up.
        float ext[6] = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
        // kSupport only: cm added on the gun hand's side alone (right, left-handed: left, the gun is mirrored).
        // Takes the gun, but never a squeeze from the bolt / magazine (not in the 1x score).
        float farSide = 0.f;
        // The same toward the muzzle and below the gun.
        float farFront = 0.f, farDown = 0.f;
    };
    // Box test: 0 at the centre, 1 on its surface (each side with its own
    // half size: base * size + ext, cm -> units by cm).
    float BoxScore(float a, float b, float e, float hf, float hr, float hu, const Tune& t, float cm);
    void BoxHalves(float hf, float hr, float hu, const Tune& t, float cm, float out[6]);
    // Hand / box centre (gun frame, any one unit) and the box's half sizes
    // per side (back front left right down up): 0 at the centre, 1 on its
    // surface.
    float EditScore(const float hand[3], const float centre[3], const float half[6]);
    // Any thread. weaponKey = the viewmodel's numpad key ("glock", "mp5", ...).
    Tune Get(const char* weaponKey, int zone);
    // Key of a MagReload weapon id (kWeaponGlock ...), nullptr for none.
    const char* KeyOfMagWeapon(int weapon);
}
