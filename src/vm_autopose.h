#pragma once

// Automatic gun pose for viewmodels that differ from Black Mesa's own.
//
// The built-in pose table (VR::ClassifyViewmodel) is tuned in the headset on
// Black Mesa's v_*.mdl. A mod that ships its own gun models (Blue Shift, Azure
// Sheep) draws them on that table, so a barrel that idles a few degrees off
// or a hand that sits further forward than Black Mesa's comes out off the
// controller (Blue Shift MP5/shotgun shots left of the barrel, .357 7 cm
// ahead, crossbow 10 cm off; 2026-12-01). Measure() poses a model at its idle
// (first frame of "idle1", as tools/mdl_anim.py) straight from the studio
// header and Correction() turns the difference to Black Mesa's model into
// pose-table deltas. Used only for weapons a game has no hand tuning for.
// Reference values: tools/vm_autopose_ref.py --cpp on Black Mesa's models.
//
// Pure code (no game, no Windows): host test tools/tests/vm_autopose_test.cpp.

#include <cstddef>
#include <cstdint>

namespace vm_autopose
{
    struct IdlePose
    {
        int checksum = 0;
        char attachment[16]{};   // "muzzle" / "bolt_spawn" / "fire01" (tau, gluon) / "" (none)
        float yaw = 0.f;         // barrel attachment forward, degrees (+ = left)
        float pitch = 0.f;       // degrees (+ = up)
        bool hasFist = false;
        float fist[3]{};         // R_Wrist + R_Middle1-3 average, model units (x fwd, y left, z up)
    };

    // Poses hdr (studiohdr_t image, len bytes readable) at its idle. False
    // when the model has no idle sequence, keeps animations outside the
    // header (.ani blocks) or does not parse; why goes to whyNot.
    bool Measure(const uint8_t* hdr, size_t len, IdlePose& out, const char** whyNot = nullptr);

    // Pose-table deltas (VR::ViewmodelClass units: ox/oy/oz model units,
    // + ox back, + oy left, + oz down; ax/ay degrees, + ax muzzle up, + ay
    // left) that put `mod`'s barrel and fist where Black Mesa's model for
    // weaponKey has them.
    struct Delta
    {
        bool known = false;          // weaponKey has a Black Mesa reference
        bool sameModel = false;      // checksum = Black Mesa's model: nothing to do
        bool angle = false;          // dax/day valid (same attachment in both)
        bool angleInRange = false;
        bool position = false;       // dox/doy/doz valid (fist bones in both)
        bool positionInRange = false;
        float dax = 0.f, day = 0.f;
        float dox = 0.f, doy = 0.f, doz = 0.f;
        int refChecksum = 0;
    };
    Delta Correction(const char* weaponKey, const IdlePose& mod);

    // Limits: larger differences are not a "same gun, different idle" case.
    // Move 8 -> 12 (2026-12-06): Juniez's Classic Weapons Pack (Workshop
    // 2332773947, same arm rig as Black Mesa's) idles its fists 7..11 units
    // further forward (shotgun 10.2, .357 10.9, tau 9.1, MP5 7.6, glock 7.2;
    // tools/vm_autopose_ref.py on its v_*_classic.mdl): at 8 the shotgun,
    // .357 and tau got no correction and sat a hand ahead of the controller
    // (user). Its gluon is compared by the fist on the top handle instead
    // (the idle hand is beside the gun, the mod draws it on the handle:
    // SnapGluonRightHand; vm_autopose.cpp kGripFist, 6.7 forward, 7.2 down).
    // Blue Shift's guns are unchanged (hand-tuned, or under 1 unit).
    constexpr float kMaxAngleDeg = 8.f;
    constexpr float kMaxMoveUnits = 12.f;
    // Below these the correction is not applied (measurement noise).
    constexpr float kMinAngleDeg = 0.25f;
    constexpr float kMinMoveUnits = 0.5f;
}
