#pragma once
#include <atomic>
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
        uint32_t vsHash, psHash;   // all other float constants + ints/bools, pixel constants
        const void *vb0, *ib, *dsImage;
        uint32_t vb0Offset;
        uint32_t px;          // samples this draw got accepted (occlusion query)
    };

    // Playback thread.
    void EyeBegin(int eye);
    void PassBegin(IDirect3DDevice9* device, int queuedEye);
    void PassEnd(IDirect3DDevice9* device, const MemRef* refs, int count);
    void FrameEnd(uint32_t pairSeq);

    // True while this thread is between EyeBegin and FrameEnd / inside a pass.
    bool InFrame();
    bool InPass();
    void AddDraw(Draw& d);   // fills seq + pass, px
    void Event(const char* what, const void* a, const void* b, uint32_t v0, uint32_t v1);

    // ---- Depth probes (2026-12-15, second round) ----
    // A draw that writes the eye's depth between its clear and the gun.
    struct World
    {
        uint32_t seq;
        const void *mat, *vs, *ps, *rt;
        uint32_t prims;
        float minZ, maxZ;
        uint8_t eye, zFunc, colorWrite, blend, stencil, alphaTest, suspect, samples, route;
        uint32_t px;          // only suspects are counted
    };
    enum Kind : uint8_t
    {
        kNear,         // full-screen: samples whose stored depth is < v
        kAgain,        // the gun draw repeated unchanged (no colour / depth write)
        kNoStencil,    // ... stencil test off
        kZAlways,      // ... depth test always passes
        kZAlwaysNoSt,  // ... and stencil off
        kNoPs,         // ... and no pixel shader (nothing can discard)
        kAtDepth,      // ... flattened to depth v, normal depth test: samples with stored depth >= v
    };
    bool Probing();                       // the draw running now is a probe
    void SetProbing(bool on);
    bool EyePassPending(const void* ds);  // ds is this eye's depth and the gun's final pass has not run
    void NoteClear(const void* ds, uint32_t flags, float z, uint32_t w, uint32_t h);
    bool CheckpointDue(bool plainDraw);   // also counts plain draws
    void RequestCheckpoint();
    void GunDrawn();                      // the final pass' first gun draw is done: no more checkpoints
    bool IsFinalPass(const void* ds);
    bool WantInject();                    // BMVR_GUNTRACE_TEST=1: fake the bug now
    void QueryBegin(IDirect3DDevice9* device, Kind kind, float v, uint32_t samples);
    void QueryEnd();
    int AddWorld(World& w);               // < 0: not recorded
    void DrawQueryBegin(IDirect3DDevice9* device, bool world, int index);
    int LastDraw();
    // Every vertex shader input of a gun draw (kept for the last frames).
    struct Consts
    {
        uint32_t seq;
        uint8_t eye, pass;
        const void* vs;
        float c[256][4];
        int32_t i[16][4];
        uint32_t b;
    };
    Consts* AddConsts();   // null = full
    void NoteShader(const void* vs, const void* code, uint32_t bytes);   // written out once per lost gun
    bool ShaderKnown(const void* vs);
    void NoteGameQuery(bool begin);       // occlusion queries of the game
    void NoteMaterial(const void* material);
    const char* MaterialName(const void* material);   // hooks.cpp
    // A glow test near or large for this eye (game thread).
    void NoteGlow(int eye, const float* pos, float size, float aspect, bool screen, const float* viewOrigin);

    // LOG MARK: write the ring to a file (own thread).
    void Dump(int mark);
}
