#pragma once
#include <cstdint>

// TEMP worldtrace (world flicker hunt, 2026-12-16): remove before the next
// release (grep "worldtrace"). Outdoors, rocks change shape and water flashes
// white for a single frame. This compares the draws of every eye, as played
// back on the render thread, with the frame before and after: what is missing,
// extra or a different size for ONE frame, and one-frame jumps of the view
// position or the projection scale. A LOG MARK (also the "Save last frames"
// gesture) writes the last ~5 s of that to VR/worldtrace-<time>.txt, with the
// frame id that names the helper's capture files (f<id>_*.bmp). Draws DXVK
// skipped because their pipeline was not compiled yet are always written.
//
// Full recorder (2026-12-17): the comparison above skips what is not steady and
// does not see depth / clip / texture state. So every draw of the last ~5 s is
// also kept with its state, unfiltered, and a LOG MARK writes it to
// VR/worldrec-<time>-m<N>.bin (reader: worldrec.py in the dev workspace).
namespace bmvr::worldtrace
{
    extern bool g_On;   // panel row "World flicker trace"

    // Render (playback) thread.
    void EyeBegin(int eye);
    uint32_t FrameEnd();                       // trace frame number, 0 = none
    bool InFrame();
    void NoteMaterial(const char* name);
    struct DrawIn
    {
        uint32_t rtW, rtH, rtFormat;
        const void *vs, *ps;
        const void *vb, *ib;                   // null = dynamic / user memory
        uint32_t start, prims;
        int32_t base;
        const float* c;                        // vertex shader constants c0.. (4 floats each)
        // Full recorder only (worldrec): state the one-frame comparison does not look at.
        const void* ds;
        uint32_t dsW, dsH;
        uint32_t state;                        // see BmvrWorldtraceDraw
        uint32_t stencil;                      // func | ref << 8 | mask << 16
        uint32_t tex[8];                       // s0..s7
        uint32_t texRest;                      // s8..s15, mixed
        const float* clip;                     // clip plane 0, null = off
    };
    uint32_t Draw(const DrawIn& d);            // tag for Pipeline(), 0 = none
    void Event(const char* what, uint32_t a, uint32_t b, uint32_t c);   // literal; counted like a draw

    // Any thread.
    void Published(uint32_t frame, uint32_t publishId);
    void Pipeline(uint32_t tag, double waitedMs);   // < 0: the draw was skipped
    void Mark(int mark);
}
