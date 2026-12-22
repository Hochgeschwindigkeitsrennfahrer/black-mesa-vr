#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// Black Mesa's god rays (np_gr_quality, passes __grmask0 / __grblur0 /
// __grfinal0): the mask pass draws a full-screen quad at the light's depth
// (VS c27.z) against the scene depth, so "farther than the light" is a test on
// the depth along the view axis. A surface the same distance away as the
// light passes or fails depending on where it sits in the view: with the
// head pitched the planar depth of a point off to the side shrinks by
// cos(angle), and the rays through a cave opening came and went as the
// player looked up and down (bm_c4a1a1, `fogdistancetest`, 2026-11-27:
// threshold 2851 u level, 3162 u looking up 25 deg, 2007 u looking down).
// The level mask (GodRayRadialMask, default on) draws the quad with a pixel
// shader that writes, per pixel, the depth the stock test would use if the
// head looked level toward the light's yaw (how flat players see these maps
// when looking at the light), so it no longer depends on head pitch. A pure
// radial test ("farther from the eye than the light") was stable too but
// left only a faint shaft there. The light's position comes from its
// depth (c27.z) + its screen position (the blur pass's c10, same eye, the
// previous frame) through the draw's own view (GodRayView). Bytecode + maths here; the draw-time swap is in DXVK's
// d3d9_device.cpp (BmvrGodRayMaskBegin).
namespace bmvr
{
    // CreateVertexShader: the mask VS (full-screen quad, `mov o0.z, c27.z`).
    bool GodRayIsMaskVs(const uint32_t* bytecode);
    // CreatePixelShader: the blur PS (first `add rN.xy, c10, -vM`, then
    // `mul rN.xy, rN, c9.x`, radial taps toward the light at c10.xy).
    bool GodRayIsBlurPs(const uint32_t* bytecode);
    // God ray blur PS (`_sunShaftDENSITY` c9, `_SunPosUV` c10, stock 64 taps
    // at 1/64 steps): every pixel starts its taps one step toward the light, so
    // the sum is 64 copies of the mask, each shrunk toward the light's screen
    // point. In stereo those copies read as flat stacked cards that swing as
    // the head turns (user 2026-11-28). The jittered copy starts each pixel at
    // 0.5..1.5 steps from interleaved gradient noise on vPos, so the copies
    // blend into fine noise (the quarter-size blur + linear read smooth it).
    // Same tap count and spacing. Builds `out` from the game's blur bytecode;
    // false = not the expected layout (game's blur kept).
    bool GodRayJitterBlurPs(const uint32_t* bytecode, std::vector<uint32_t>& out);
    // CreatePixelShader: the final PS (blends the blur result into the eye:
    // reads c10 + c11, dp2add for the distance to the light, pow falloff;
    // plain or with a sun disc).
    bool GodRayIsFinalPs(const uint32_t* bytecode);
    // Final PS with a sun (`_SunPosUV` c10, newLight DiskRadius = c10.z): the
    // game measures each pixel's distance to the light in eye UV (disc radius,
    // ray falloff) and its angle around it from the screen x axis (acos of
    // the UV offset's x; the rays and the disc's rim are sin(angle * c15.w +
    // time)). Fine on a flat screen that never rolls; in the headset the disc
    // is a circle in eye pixels, oval off the view axis (40 deg off: 6.5 x
    // 9.2 deg, bms-212 bm_c1a3c; user 2026-12-15: oval, turns with the head),
    // and the glow falloff pow(distance) is squeezed the same way. The
    // angular term would turn with head roll; bm_c1a3c and bm_c2a5a set
    // c14 = c15 = 0, so it is off there. The copy hands those instructions a stand-in UV per
    // pixel: c10 + the pixel's offset on a plane facing the light with world
    // up as up (gnomonic), in this eye's UV units, so the game's maths sees
    // what a level flat view centred on the light would. At the light and for
    // a level head looking at it nothing changes. Prologue:
    //   dp2add rQ.x/y/z, vM, c107/c108/c109 (.xy . uv + .z: depth along the
    //   light, right, -up), max rQ.x, rQ.x, c107.w (pixels 90+ deg away go
    //   far off), rcp rQ.w, mad rV.xy, rQ.yz, rQ.w, c10
    // then every add/sub/mul/mad/dp2add reading c10 and vM reads rV instead
    // (texture reads keep vM). The disc and the falloff share one distance in
    // the game's shader; pow(distance, c11.w) gets its own here (rD.x, same
    // formula), so GodRayDiscWorld (c110.x: rV = plane or vM) and
    // GodRayFadeWorld (c110.y: same for rD) switch apart. The glow right
    // around the sun goes with the disc (c111, fades out by ~27 deg).
    // False = not that layout (stock kept).
    bool GodRaySunPatchPs(const uint32_t* bytecode, std::vector<uint32_t>& out);
    constexpr unsigned kGodRaySunConstReg = 107;
    // Final draw: c107-c111 for the copy from this eye's c10 (light UV) and
    // the draw's view (GodRayView: eye + inverse view-projection). False =
    // keep the stock PS (light near the zenith, odd matrix).
    bool GodRaySunConstants(int eye, const float c10[4], const float eyePos[4], const float invViewProj[16], float out[20]);
    // GodRayBlurScale (Debug row "God rays blur size"): the blur pass draws
    // into a 1/divisor-size stand-in for the game's eye-sized _rt_lsBlur*
    // (swapped at the draw, read back by the final pass with linear
    // filtering). 1 = stock full size. The blur is 64 taps per pixel at eye
    // resolution (~0.8 ms/frame for both eyes, 2026-11-27).
    int GodRayBlurDivisor();
    // Replacement mask PS (oC0 = 0, oDepth = radial threshold; c104-c105 from
    // GodRayMaskConstants, c106.xy = 1 / target size from the draw's viewport).
    const uint32_t* GodRayMaskPs(size_t* tokens);
    constexpr unsigned kGodRayConstReg = 104;
    // Blur draw: the light's screen position (c10.xy, 0..1) for this eye.
    void GodRayNoteBlur(int eye, const float c10[4]);
    // 1/2 = the eye being drawn (MulticoreMode playback aware), 0 = none.
    int CurrentDrawEye();
    // The view of a god ray draw, from the vertex shader's cViewProj (c8-c11,
    // rows): out = eye position (4 floats) + inverse view-projection (16), the
    // layout of the game's PS c51 + c52-c55. Those PS registers are written by
    // the light and fog passes only: with none drawn in this eye they still
    // hold the other eye's view, and the sun disc came out ~1.7x too wide for
    // as long as that lasted (bm_c1a3c, 2026-12-22). False = no perspective
    // view in c8-c11.
    bool GodRayView(const float viewProj[16], float out[20]);
    // Mask draw: c104-c105 for the replacement PS from the mask's light depth
    // (VS c27.z) and the draw's view (GodRayView: eye, inverse
    // view-projection; the PS reads them at c107-c111). False = keep the game's mask (no light position
    // yet, light behind the eye, odd numbers).
    bool GodRayMaskConstants(int eye, float lightDepth, const float eyePos[4], const float invViewProj[16], float out[8]);
}
