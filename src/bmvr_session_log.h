#pragma once
#include <string>

// bmvr_session.jsonl: what a game start was, for programs (the launcher's PERFORMANCE page,
// launcher/src/Core/Sessions.cs). bmvr_log.txt is for people and changes its wording freely;
// this file is the stable record. Next to bmvr_log.txt, replaced at each game start like it.
//
// One JSON object per line, each with "type". The first line is
//   {"type":"start","format":1,...}
// Format rule: new fields and new line types keep the format number (readers skip what they do
// not know). Renaming or removing a field, or changing its meaning or unit, bumps "format", and
// the launcher (kSessionFormat in Sessions.cs) is changed in the same commit.
//
// Line types (format 1):
//   start      format, release, commit, game (folder leaf: bms, bshift, ...), time (local, ISO 8601), render_scale
//   offsets    module, ok, total                       (one per checked module, at boot)
//   eye        width, height, recommended_width, recommended_height   (per-eye pixels, when VR starts)
//   controller name, system                            (OpenXR controller family and system name)
//   level      map, gameplay (false: menu/background map)
//   frames     every 10 s of presented frames: seconds, frames, on_time_pct, on_time_ms, hz, hz_known,
//              p50, p95, p99, max (ms), fps, render_work_ms, render_pct, main_cpu_ms, pose_wait_ms
//   error      one per [ERROR] line in bmvr_log.txt (no text)
namespace bmvr::session
{
    // Builds one line; the destructor writes it (thread-safe, flushed).
    class Line
    {
    public:
        explicit Line(const char* type);
        ~Line();
        Line(const Line&) = delete;
        Line& operator=(const Line&) = delete;

        Line& Str(const char* key, const char* value);
        Line& Num(const char* key, double value, int decimals = 2);
        Line& Int(const char* key, long long value);
        Line& Bool(const char* key, bool value);

    private:
        void Key(const char* key);
        std::string m_Text;
    };

    // The start line (after the config is read: game folder and render scale known).
    void Start(const char* release, const char* commit);
}
