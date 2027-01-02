#include "vr_grab_zones.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "vr_mag_reload.h"

namespace bmvr::grabzones
{
    namespace
    {
        // Built-in tuning (user, headset 2026-12-02). The crossbow's draw zone
        // is on its cocking handle now (was the string + an offset to reach
        // the handle), so only its size carried over.
        struct Builtin { const char* key; int zone; Tune t; };
        const Builtin kBuiltin[] = {
            { "357", kMagIn, { -4.5f, -2.0f, 0.0f, 0.45f } },
            // Both support spots as the Glock's below (user 2026-12-26: that one is good, imitate it). Its own spot was
            // 8 cm further forward, beside the gun hand, with a box reaching back to where the hands really meet: the
            // hand went on only with the controllers pushed together, and came off again easily.
            { "357", kSupport, { -10.0f, 1.5f, -2.5f, 0.65f } },
            { "357", kSupport2, { -3.0f, -1.0f, 1.2f, 0.65f } },
            { "crossbow", kBolt, { 0.0f, 0.0f, 0.0f, 0.50f } },
            // MP5, shotgun, crossbow: the spot is on the gun's left side and the box ended at the gun's middle or short of
            // it (user 2026-12-30). The far side alone grows, to about 3.4 cm past the middle: the gun's right side.
            { "crossbow", kSupport, { -1.0f, 0.0f, 0.0f, 0.80f, { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f }, 5.0f } },
            { "glock", kBolt, { 0.0f, 0.0f, 0.0f, 0.45f } },
            { "glock", kSupport, { -10.0f, 1.5f, -2.5f, 0.65f } },
            // Under the grip (user 2026-12-06, screenshots: the box sat under
            // the wrist, too far right, with a gap below the side box). Own
            // offsets now, on the base spot (-7.1, -1.0, -12.7 cm fwd/right/up
            // from the controller): centre (-10.1, -2.0, -11.5), so its top
            // overlaps the side box's bottom (-7.05) instead of 3 cm below it.
            { "glock", kSupport2, { -3.0f, -1.0f, 1.2f, 0.65f } },
            // Charging handle at 60 % (user 2026-12-02: it took the squeeze
            // meant for the handguard grip far too often).
            { "mp5", kBolt, { 0.0f, 0.0f, 0.0f, 0.60f } },
            // Squeezes that missed in play (Steam Frame, 11 of them): up to 4 cm ahead of the box, 2 cm below it, 3 cm beside it.
            { "mp5", kSupport, { 0.0f, 0.0f, 0.0f, 1.00f, { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f }, 4.5f, 6.0f, 4.0f } },
            // RPG: the glove on the front section under the tube, not the
            // box right ahead of the trigger hand (user 2026-12-06: hands too
            // close together, the zone already sits on the front). v_rpg idle
            // (model units, x fwd / z up): trigger fist x 12.5, the box the
            // stock left hand holds x 14-22 (bottom z -12.3), the front
            // section x 22-30 (bottom z -9). The spot moves 6 cm forward and
            // 1.5 cm up; the box sides move back by as much, so the grab zone
            // stays where it was.
            { "rpg", kSupport, { 6.0f, 0.0f, 1.5f, 1.00f, { 6.0f, -6.0f, 0.0f, 0.0f, 1.5f, -1.5f } } },
            // Tau / gluon side handle: twice as deep along the gun (user
            // 2026-12-07: the left hand missed it). The base box is 4 cm each
            // way from the handle (no rail); +4 cm back and front = 16 cm.
            // Width and height stay. Held by TwoHandHoldWhileGrip.
            { "gauss", kSupport, { 0.0f, 0.0f, 0.0f, 1.00f, { 4.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f } } },
            { "gluon", kSupport, { 0.0f, 0.0f, 0.0f, 1.00f, { 4.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f } } },
            { "shotgun", kBolt, { 0.0f, 0.0f, 0.0f, 0.70f } },
            { "shotgun", kMagIn, { 0.0f, 0.0f, 0.0f, 0.80f } },
            { "shotgun", kSupport, { -5.0f, 0.0f, 0.0f, 1.00f, { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f }, 4.0f } },
        };
    }

    Tune Get(const char* weaponKey, int zone)
    {
        if (!weaponKey || zone < 0 || zone >= kZoneCount)
            return Tune{};
        for (const Builtin& b : kBuiltin)
            if (b.zone == zone && std::strcmp(b.key, weaponKey) == 0)
                return b.t;
        return Tune{};
    }

    void BoxHalves(float hf, float hr, float hu, const Tune& t, float cm, float out[6])
    {
        const float base[6] = { hf, hf, hr, hr, hu, hu };
        for (int i = 0; i < 6; ++i)
            out[i] = (std::max)(base[i] * t.size + t.ext[i] * cm, 0.2f * cm);
    }

    float BoxScore(float a, float b, float e, float hf, float hr, float hu, const Tune& t, float cm)
    {
        float h[6];
        BoxHalves(hf, hr, hu, t, cm, h);
        const float sa = std::fabs(a) / (a < 0.f ? h[0] : h[1]);
        const float sb = std::fabs(b) / (b < 0.f ? h[2] : h[3]);
        const float se = std::fabs(e) / (e < 0.f ? h[4] : h[5]);
        return (std::max)(sa, (std::max)(sb, se));
    }

    float EditScore(const float hand[3], const float centre[3], const float half[6])
    {
        float s = 0.f;
        for (int i = 0; i < 3; ++i)
        {
            const float d = hand[i] - centre[i];
            const float h = d < 0.f ? half[i * 2] : half[i * 2 + 1];
            s = (std::max)(s, std::fabs(d) / (h > 0.05f ? h : 0.05f));
        }
        return s;
    }

    const char* KeyOfMagWeapon(int weapon)
    {
        switch (weapon)
        {
        case MagReload::kWeaponGlock: return "glock";
        case MagReload::kWeaponMp5: return "mp5";
        case MagReload::kWeaponShotgun: return "shotgun";
        case MagReload::kWeaponCrossbow: return "crossbow";
        case MagReload::kWeapon357: return "357";
        case MagReload::kWeaponRpg: return "rpg";
        default: return nullptr;
        }
    }
}
