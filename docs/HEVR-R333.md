# HEVR Native R3.3.3 — validation candidate

Based on the supplied R3.3.1 and R3.3.2 source archives. R3.3.1 crouch
solver restored; all vertical clearance scaling (including the old 28%
fallback) removed. The clearance renderer cannot modify the solver,
calibrated tracking, leg lengths, or physical collision hull.

## Clearance

The existing Source duck-eye observation (28 HU fallback) plus BMVR
view-height offset is the reference. It is not the physical crouch
activation setting, calibrated-standing percentage, or a measurement
of each map's vent geometry. At or above that eye height, both normal
stick and physical crouch have 100% leg and torso coverage, zero
clearance rear offset. Below it, coverage and cosmetic shift progress
over the extra vertical distance (30 cm reference, inherited from
R3.3.1 deep clearance):

| Below duck-eye reference | Leg coverage | Torso coverage | Rear offset (fraction of leg length) |
|---:|---:|---:|---:|
| 0 cm | 100% | 100% | 0% |
| 12 cm | 45% | 0% | 8.8% |
| 15 cm | 25.9% | 0% | 12.5% |
| 22.5 cm | 0% | 0% | 21.1% |
| 30 cm | 0% | 0% | 25% |

Leg fade uses a 4/3 progression relative to rear travel; smoothstep
coverage/translation and time-limited transitions. Sleeves are always
opaque unless the existing arm toggle is disabled. Leg draw calls use a
cached horizontally translated copy of the original palette only when
needed. The original skeleton and arms are unchanged; all translations
are XY, never Z. This is a cosmetic clearance effect, not new IK or
collision. Inspect mesh boundaries and potential visual seams in VR.

Ladder, air and swimming bypass clearance; stock gait timing, reactive
knee dead zone, arm solver, roomscale, stains, stereo and disabled
material effects remain unchanged.

## Gibs

The stock model families verified in the supplied VPK directory index
are scientists/ and hev_male/ (five parts each). The last live body/HMD
capture and single-use fatal blast/always-gib candidate are retained,
but disabled by default via HevrGibs; optional HevrGibDiagnostics
logs qualifying candidates. No per-frame pose recording when off.
The existing verified server hooks create specific grenade/projectile
classes and operate on existing physics props; none is a verified generic
physics entity factory. No guesses, cheat commands, external tracker,
new offsets or SDK code are used. Actual physics gib spawning remains
blocked until matching server binaries and lifecycle hooks are verified.
No gib is spawned by this candidate.

## Native motion and packaging

Removed legacy serialized animation loaders and obsolete bank file
validator. Test fixtures now construct in-memory clips. HevrBank is
retained as the existing config key for the stock MDL decoder/cache;
no external motion data is read. No proprietary model or animation
files included. Source defaults unchanged; existing upstream build
dependencies preserved. No new launcher. Local package only includes
safe build/deploy/rollback scripts; explicit game path authorizes
automatic deployment after successful verified build.

## Validation scope

Host tests cover the three local stock rigs, animation keys and 3,240
motion frames, deep-crouch visibility/pose independence, leg lengths,
ankle Z, pure horizontal palette translation, physical/stick threshold
equivalence, roomscale, ladder, swimming, stereo mock, and gib preflight.
Actual Windows compile, PowerShell execution, headset visuals, frame
time, vent traversal and physics spawning must not be inferred from
host-test results.
