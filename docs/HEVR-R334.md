# HEVR Native R3.3.4 — validation candidate

Incremental changes on verified R3.3.3. No new hooks, offsets, assets, engine
settings, or gib spawning code. The optional existing gib preflight is
unchanged and off by default. Marno's upstream build and platform code are
unchanged. Existing stock MDL motion remains the only motion-cache input.

## Tracking
- Asymmetric lean ellipse: forward 42 cm, lateral 35 cm, backward 12 cm.
- While anchored: 33% head-yaw following. Relative to anchor heading,
  deliberate turn threshold is 110 degrees at 75–100% physical standing
  height, 87.5 at 50%, 65 at 25% or below, linearly interpolated. No
  threshold is applied once gameplay crouch activates.
- When crossing the threshold inside the lean ellipse, release the
  visual idle foot lock, rotate towards the head at up to 120 degrees/s,
  blend the fitted pelvis to the live head (respecting backset), replant
  the new heading and XY when the turn completes. No dedicated authored
  turn-step clip is introduced; idle stance pivots during this transition.
  Stick motion, stick yaw, crouch, physical walking, ladder and tracking
  resets cancel the pivot. No HMD, player movement or physics writes.
- On roomscale walking stop, sample the new anchor at 1.0 seconds of
  stillness, re-anchor at 1.5 seconds, retain the previous automatic
  one-second settling blend. Never reuse the pre-walk anchor. The fixed
  stillness displacement tolerance is 2.25 cm (previously 3 cm) so slow
  travel can still cancel the shortened timer. Real HMD noise needs VR
  validation. Normal crouch and deep crouch continue following the head;
  no new anchored crouch state. Ladder remains unchanged.

## Clearance
Only below the existing Source crouched eye-height reference (including
the same view offset): the leg fade uses 9/8 normalized progression
(12.5% faster than the rearward shift), instead of 4/3. Fade reaches zero
coverage at 26.67 cm below reference rather than 22.5 cm. Normal physical
and stick crouch have zero clearance fade/rear shift. Torso coverage,
rear shift, arm visibility, skeleton, collision, knee solver and
vertical alignment unchanged. No vertical skeleton scaling.

## Performance and compatibility
Avoid copying the full tracking/animation snapshot a second time for
non-crouched stock motion; samples and clip timing are unchanged. The
crouch adjustment still uses a separate copy. No new render passes,
per-frame allocations, material effects, asset duplication, debug GUI,
or dependence on serialized animations. Actual FPS has not been measured.
Existing native-upper, gait, swimming, ladder, stains, stereo and
adaptive reach paths are retained.

Host tests exercise the motion solver and mocked renderer, plus stock
MDLs supplied by the tester. The host cannot validate Windows DLL
compilation, in-headset comfort, actual leg appearance during pivot, or
frame timing. Local scripts preserve the existing verified deployment
guards; no live game was changed here. See local HOST-RESULTS.txt.
