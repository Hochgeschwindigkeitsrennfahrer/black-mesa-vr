#pragma once
#include <cstdint>

// TEMP pubtrace (stale-frame hunt, 2026-12-11): remove before the next release
// (grep "pubtrace"). The headset now and then showed a picture about a second
// old over the live view (most visible strafing). Suspect: a publish that
// hands the helper the shared "submit" eye textures instead of a publish slot;
// in multicore gameplay those are only written by the Present fallback /
// menus / loading, so they can hold a very old pair.
//
// Always on, cheap: every frame handed to the helper goes into a ~10 s ring.
// Anomalies log one line plus the last 0.5 s of the ring (rate limited); the
// "Mark log" left-hand gesture dumps the last 10 s.
namespace bmvr::pubtrace
{
    // Which code path produced the eye copy being published.
    enum Path : char
    {
        kPathUnknown = '?',
        kPathMcRing = 'R',      // multicore: material thread composite -> slot
        kPathMcFallback = 'F',  // multicore: Present found no queued copy
        kPathPresent = 'P',     // single-threaded Present copy
        kPathLoading = 'L',     // loading card on the held pair
        kPathMono = 'M',        // menu / 2D panel letterbox
    };
    // Handoff outcome (what the helper was pointed at).
    enum Handoff : char
    {
        kHandSlot = 'S',        // rotating publish slot (normal)
        kHandDirect = 'D',      // shared eye/submit textures (suspect)
        kHandSameId = '=',      // not handed over: same frame id
        kHandNotReady = 'r',    // not handed over: shared textures not exported
        kHandInvalid = 'i',     // not handed over: shared descs invalid
    };

    struct Event
    {
        double ms = 0.0;          // QPC ms at the handoff
        char path = kPathUnknown;
        char hand = kHandSlot;
        bool panel2d = false;
        bool timedOut = false;    // slot published after the 250 ms wait, copy maybe unfinished
        int slot = -1;
        uint32_t frameId = 0;
        uint32_t contentSeq = 0;  // eye pair the image came from (0 = unknown / menu)
        double contentMs = 0.0;   // when that pair finished drawing
        uint32_t latestSeq = 0;   // newest drawn pair at the handoff
        uint32_t submitSeq = 0;   // pair last resolved into the submit textures
        double submitMs = 0.0;
        uint32_t pending = 0;
        int visibleSlot = -1;
        uint32_t consumed = 0;    // helper's consumed frame id
        float drawnAt[3] = {};    // body origin when the image's pair was drawn
        float nowAt[3] = {};      // body origin at the handoff
        bool haveOrigin = false;
    };

    // Eye pair bookkeeping (any thread).
    uint32_t NoteEyePairDrawn();          // returns the new pair seq
    uint32_t LatestEyeSeq();
    double LatestEyeMs();
    void NoteSubmitResolved();            // ResolveMsaaEyesToSubmit wrote the submit textures
    uint32_t SubmitSeq();
    double SubmitMs();

    // One handoff (or refused handoff) to the helper. Runs the anomaly checks.
    void Record(const Event& e);
    // Free-form anomaly line (e.g. why the multicore fallback ran); with
    // context=true also dumps the last 0.5 s of the ring. Rate limited.
    void Anomaly(bool context, const char* fmt, ...);
    // Dump the last `seconds` of the ring into the log under a title.
    void Dump(double seconds, const char* title);
    // Per-10 s summary line (called from the publish rate log).
    void LogSummary();
}
