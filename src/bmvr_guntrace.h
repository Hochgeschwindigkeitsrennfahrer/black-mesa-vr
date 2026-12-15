#pragma once
#include <cstdint>

struct IDirect3DDevice9;

// TEMP guntrace (gun flicker hunt, 2026-12-15): remove before the next release
// (grep "guntrace"). In heavy scenes the held gun is gone from the left eye for
// one frame although the game thread drew it. This records, on the thread that
// plays back the draws (multicore), every viewmodel pass of every eye: an
// occlusion count around the pass (were its pixels accepted?), the real device
// state of each draw, and what happened to the eye images around it (clears,
// copies, MSAA retire, post swaps).
//
// A pass that loses most of its pixels for one frame logs "guntrace DROP".
// LOG MARK writes the last ~4 s to VR/guntrace-mark<N>-<time>.txt. Frames there
// carry the pair number: pubtrace's "img=#N", next to the publish id "id=" that
// names the frame capture files (f<id>).
namespace bmvr::guntrace
{
    constexpr int kMaxMem = 12;

    // Memory the queued draw may still read (bones, model info, matrix), with
    // its hash when the game thread queued the draw.
    struct MemRef
    {
        const void* p = nullptr;
        uint32_t bytes = 0;
        uint32_t hash = 0;
        char tag = 0;   // b bones, i info, m model-to-world
    };
    uint32_t Hash(const void* p, uint32_t bytes);

    struct Draw
    {
        uint32_t seq;
        uint8_t pass;
        uint8_t rtRetired, dsRetired, dsPending;
        uint32_t prims;
        const void *vs, *ps, *rt, *ds, *tex0;
        uint32_t rtW, rtH, rtSamples, dsW, dsH, dsSamples;
        uint32_t vpX, vpY, vpW, vpH;
        float minZ, maxZ;
        uint32_t scissor;
        long sc[4];
        uint32_t z, zFunc, zWrite, st, stFunc, stRef, stMask, stWriteMask, stPass;
        uint32_t colorWrite, cull, blend, alphaTest, clip;
        float viewProj[16];   // c8-c11
        float bone0[12];      // c58-c60
        uint32_t boneHash;    // c58-c216
        uint32_t badFloats;   // non-finite values there
    };

    // Playback thread.
    void EyeBegin(int eye);
    void PassBegin(IDirect3DDevice9* device, int queuedEye);
    void PassEnd(IDirect3DDevice9* device, const MemRef* refs, int count);
    void FrameEnd(uint32_t pairSeq);

    // True while this thread is between EyeBegin and FrameEnd / inside a pass.
    bool InFrame();
    bool InPass();
    void AddDraw(Draw& d);   // fills seq + pass
    void Event(const char* what, const void* a, const void* b, uint32_t v0, uint32_t v1);

    // LOG MARK: write the ring to a file (own thread).
    void Dump(int mark);
}
