#pragma once
#include "vr_sprite_face_patch.h"

// SpriteFace ("Smoke faces you"): view-aligned particles turn towards the
// point between the player's eyes, so they no longer swing when the head
// turns, and both eyes see the same quad. Three paths:
//   spritecard .pcf particles  vertex shader patched at creation (d3d9_device.cpp)
//   other .pcf particles       quads turned when the game unlocks the mesh (hooks.cpp)
//   CParticleMgr smoke/dust    the same
// GlowFaceMode: light glows (GetSpriteAxes hook) face each eye or that point.
namespace bmvr
{
    // Game thread, once per stereo pair before the first eye is drawn.
    void NoteEyePair(const float left[3], const float right[3]);
    // Any thread: the point between the eyes of the newest pair. False before the first one.
    bool NewestEyePairMid(float out[3]);
    // Any thread: the point between the eyes for a view drawn from `eye`.
    // The render thread runs up to a frame behind the game thread, so the last
    // few pairs are kept and matched by position. False (out = eye) for views
    // that are not an eye: water reflections, 3D skybox, monitors, scope.
    bool PlayerPointForEye(const float eye[3], float out[3]);
    // view: row-major world -> view, 3 rows of 4.
    SpriteFaceView SpriteFaceViewFor(const float* view, bool* eyeFound = nullptr);
}
