// In-VR settings panel (docs/plans/bmvr-vr-settings-panel.md in the notes repo).
//
// Opened from the weapon menu's gear slot. Drawn by the mod in the per-eye hand
// overlay pass like the weapon menu, so it needs nothing from Black Mesa's UI and
// behaves the same on every game build. Text is rendered with GDI into a 32-bit
// DIB and uploaded to a D3D9 texture only when something changes. Values apply
// live. On close, settings that differ from the built-in default are written to
// VR/config.txt and ones back at the default are removed from it, so a later
// default change still reaches players who never changed that setting.
//
// Threads: UpdateSettingsPanel (ProcessInput) and DrawSettingsPanel (hand
// overlay) both run on the render thread; the game thread only reads the flags.

#include "vr.h"
#include "vr_grab_zones.h"
#include "game.h"
#include "bmvr_flags.h"
#include "d3d9_vr.h"
#include "bmvr_cvars.h"
#include "vr_button_map.h"
#include "vr_hud_font.h"
#include "vr_mag_reload.h"
#include "vr_controller_models.h"
#include "openxr_helper_bridge.h"
#include <d3dcompiler.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <memory>
#include <mutex>
#include <vector>

namespace
{
    constexpr float kPi = 3.14159265f;
    // Two columns of kColW with a divider: one tall column had grown to
    // ~1.2 m and was pushed far back to fit the view.
    constexpr int kColW = 1024;
    constexpr int kTexW = 2 * kColW;
    constexpr int kHeaderPx = 96;
    constexpr int kRowPx = 64;
    constexpr int kSectionPx = 48;
    constexpr int kSectionGapPx = 18;   // extra space above a heading (not a column's first)
    constexpr int kTabPx = 72;          // tab bar under the title
    constexpr int kTabGapPx = 16;
    constexpr int kContentTop = kHeaderPx + kTabPx + 24;
    constexpr int kSubTabPx = 60, kSubTabGapPx = 12;   // subtab bar (DEBUG) at kContentTop
    constexpr float kPanelWidthHu = 40.f;      // ~1 m: two ~51 cm columns, same text size as before
    constexpr float kPanelMinDistanceHu = 44.f;  // ~1.12 m in front of the eyes, near the game menu
    constexpr float kPanelHalfFovDeg = 22.f;      // pushed back until the panel is about +-22 deg tall
    constexpr float kPanelDropHu = 3.f;        // a little below eye height
    // Zones in texture pixels.
    constexpr int kMinusX0 = 600, kMinusX1 = 690;
    constexpr int kValueX0 = 690, kValueX1 = 880;
    constexpr int kPlusX0 = 880, kPlusX1 = 970;
    constexpr int kPillX0 = 790, kPillX1 = 970;

    // Panel copies of engine cvars (rows with a "cvar:" key).
    bool g_EngSvCheats = false;
    bool g_EngInfiniteAmmo = false;
    // mat_fxaa_enabled (the game's video-settings FXAA), read while the panel is open.
    bool g_FxaaVideoOn = true;
    bool g_EngOcclusion = true;
    bool g_EngOccTracker = true;
    bool g_EngOccTrackerShadow = true;
    bool g_EngPixelVis = true;
    bool g_Eng3dSky = true;
    float g_EngRopeMinWidth = 0.3f;
    // r_4way_* (terrain blend): the game's own values. The mod has no default for
    // them: unread until the first read-back, never marked changed, left alone by "Reset tab".
    constexpr float kEngUnread = -99.f;
    float g_Eng4WayMinimal = kEngUnread;
    float g_Eng4WayFastNormals = kEngUnread;
    float g_Eng4WaySingleBump = kEngUnread;
    float g_Eng4WayMinimalOverride = kEngUnread;
    float g_Eng4WayFastNormalsOverride = kEngUnread;
    std::mutex g_EngCmdLock;
    std::vector<std::string> g_EngCmds;   // run by FlushPanelEngineCommands (game thread)

    bool IsEngineCvarKey(const char* key) { return key && std::strncmp(key, "cvar:", 5) == 0; }
    // Toggle console commands (god, noclip, notarget): "cmd:" rows send the
    // command on every click and are never saved. Noclip is read back from
    // the player's move type; god/notarget live only in server flags, so
    // their rows show what the panel last set since the last map/save load
    // (ResetDevCheatRows).
    bool g_DevGod = false;
    bool g_DevNoclip = false;
    bool g_DevNotarget = false;
    // Black Mesa's own video options that decide the VR frame rate (GRAPHICS tab, "game:" rows; user
    // 2026-12-22, after an update of the game had put them back to heavy levels unnoticed). Names and levels
    // as in the game's video menu, and each row writes what that menu writes for it (routeview-video.qml):
    // players never see a console name. Measured on Xen and at the Surface Tension dam (2026-12-23): most
    // levels show what they cost, only a level above `warn` is called heavy (red): much time for little to
    // see, or frames dropped while walking around big areas: sun shadows and lights both on High were not
    // playable at the dam in the headset (user 2026-12-24), though cheap standing still.
    // `rec` = what "Turn down the heavy ones" goes back to. FXAA: only a remark when off.
    struct GameVideo
    {
        const char* key;
        const char* name;   // in the headset warning
        float rec;
        float warn;         // highest level without a warning
        float value;
    };
    enum { kGvSun, kGvLights, kGvTerrain, kGvShadows, kGvShadowRes, kGvShadowSoft, kGvGodRays, kGvFxaa, kGvCount };
    GameVideo g_GameVideo[kGvCount] = {
        { "game:sun", "Sun shadows", 0.f, 2.f, kEngUnread },              // Off, then cl_csm_qualitymode 0..4
        { "game:lights", "Dynamic lights", 2.f, 2.f, kEngUnread },        // nr_lights_quality
        { "game:terrain", "Xen terrain detail", 0.f, 0.f, kEngUnread },   // r_4way_minimal_mode: 0 = full
        { "game:shadows", "Dynamic shadows", 3.f, 9.f, kEngUnread },      // nr_shadow_quality, 0 = off
        { "game:shadowres", "Shadow detail", 2.f, 9.f, kEngUnread },      // 3 - nr_shadow_res
        { "game:shadowsoft", "Shadow softness", 1.f, 9.f, kEngUnread },   // nr_shadow_filter_quality
        { "game:godrays", "God rays", 1.f, 9.f, kEngUnread },             // np_gr_quality
        { "game:fxaa", "Anti-aliasing (FXAA)", 1.f, 9.f, kEngUnread },    // mat_fxaa_enabled
    };
    // Light level the game started with: Black Mesa builds its lighting buffers for it once.
    float g_GameLightsAtStart = kEngUnread;
    int GameVideoIndex(const char* key)
    {
        if (key && std::strncmp(key, "game:", 5) == 0)
            for (int i = 0; i < kGvCount; ++i)
                if (std::strcmp(key, g_GameVideo[i].key) == 0)
                    return i;
        return -1;
    }
    // 0 = nothing to say, 1 = a remark (FXAA off), 2 = heavy: a warning.
    int GameVideoLevel(int i)
    {
        if (i < 0 || g_GameVideo[i].value == kEngUnread)
            return 0;
        if (i == kGvFxaa)
            return g_GameVideo[i].value < 0.5f ? 1 : 0;
        return g_GameVideo[i].value > g_GameVideo[i].warn + 0.5f ? 2 : 0;
    }
    // Shown under the row's name: what this level costs over the recommended one (RX 9070, 3328x3392 per eye).
    // Empty: no cost measured.
    const char* GameVideoCost(int i)
    {
        if (i < 0 || g_GameVideo[i].value == kEngUnread)
            return "";
        const int v = static_cast<int>(std::lround(g_GameVideo[i].value));
        switch (i)
        {
        case kGvSun: return v >= 3 ? "Drops frames in big outdoor areas" : v > 0 ? "About 1 ms outdoors, more in big areas" : "";
        case kGvLights:
            return v >= 5 ? "Up to 6 ms on Xen, little to see" : v == 4 ? "Up to 3 ms on Xen, little to see"
                : v == 3 ? "Drops frames in big areas and on Xen" : "";
        case kGvTerrain: return v > 0 ? "About 3 ms on Xen, little to see" : "";
        case kGvShadows: return v >= 4 ? "Up to 2 ms of processor time" : "";
        case kGvFxaa: return v == 0 ? "Recommended: On" : "";
        default: return "";
        }
    }
    int GameVideoCount(int level)
    {
        int n = 0;
        for (int i = 0; i < kGvCount; ++i)
            n += GameVideoLevel(i) == level ? 1 : 0;
        return n;
    }
    // The lighting buffers differ between Medium and High.
    bool GameVideoNeedsRestart()
    {
        const float now = g_GameVideo[kGvLights].value;
        return g_GameLightsAtStart != kEngUnread && now != kEngUnread && (g_GameLightsAtStart > 2.5f) != (now > 2.5f);
    }
    // Game thread. True when a value changed since the last read.
    bool ReadGameVideo(const Game* game)
    {
        float v[kGvCount];
        for (float& f : v)
            f = kEngUnread;
        int a = 0, b = 0;
        if (game->GetConVarInt("cl_csm_enabled", a) && game->GetConVarInt("cl_csm_qualitymode", b))
            v[kGvSun] = a ? static_cast<float>(std::clamp(b, 0, 4) + 1) : 0.f;
        if (game->GetConVarInt("nr_lights_quality", a))
            v[kGvLights] = static_cast<float>(std::clamp(a, 0, 5));
        if (game->GetConVarInt("nr_shadow_active", a) && game->GetConVarInt("nr_shadow_quality", b))
            v[kGvShadows] = a == 666 ? static_cast<float>(std::clamp(b, 0, 4)) : 0.f;   // 666 = on (the menu's value)
        if (game->GetConVarInt("nr_shadow_res", a))
            v[kGvShadowRes] = static_cast<float>(3 - std::clamp(a, 0, 3));
        if (game->GetConVarInt("nr_shadow_filter_quality", a))
            v[kGvShadowSoft] = static_cast<float>(std::clamp(a, 0, 2));
        if (game->GetConVarInt("np_gr_quality", a))
            v[kGvGodRays] = static_cast<float>(std::clamp(a, 0, 2));
        if (game->GetConVarInt("mat_fxaa_enabled", a))
            v[kGvFxaa] = a ? 1.f : 0.f;
        // The game's menu ties this to the lights level (full from High), addons and old configs can differ.
        if (game->GetConVarInt("r_4way_minimal_mode", a))
            v[kGvTerrain] = a == 0 ? 1.f : 0.f;
        bool changed = false;
        for (int i = 0; i < kGvCount; ++i)
        {
            changed = changed || v[i] != g_GameVideo[i].value;
            g_GameVideo[i].value = v[i];
        }
        if (g_GameLightsAtStart == kEngUnread)
            g_GameLightsAtStart = v[kGvLights];
        return changed;
    }
    // Console commands that set option i to its row's value (run by FlushPanelEngineCommands), the same
    // console values as the game's menu, except that lights and terrain are two rows here.
    void QueueGameVideo(int i)
    {
        const int v = static_cast<int>(std::lround(g_GameVideo[i].value));
        auto set = [](const char* name, int value) {
            char cmd[96]{};
            _snprintf(cmd, sizeof(cmd) - 1, "%s %d", name, value);
            g_EngCmds.emplace_back(cmd);
        };
        std::lock_guard<std::mutex> lock(g_EngCmdLock);
        switch (i)
        {
        case kGvSun:
            set("cl_csm_enabled", v > 0 ? 1 : 0);
            set("cl_csm_qualitymode", (std::max)(0, v - 1));
            if (v == 0)
                set("cl_csm_memoryusage", 0);   // off: no big shadow maps kept (32-bit game)
            break;
        case kGvLights:
            set("nr_lights_quality", v);
            set("r_4way_use_fast_normals", 1);
            break;
        case kGvTerrain: set("r_4way_minimal_mode", v > 0 ? 0 : 2); break;
        case kGvShadows:
        {
            static const int kPasses[5] = { 0, 10, 12, 16, 24 };
            set("nr_shadow_active", v > 0 ? 666 : 0);
            set("nr_shadow_quality", v);
            set("nr_shadow_max_passes_per_frame", kPasses[std::clamp(v, 0, 4)]);
            break;
        }
        case kGvShadowRes: set("nr_shadow_res", 3 - v); break;
        case kGvShadowSoft: set("nr_shadow_filter_quality", v); break;
        case kGvGodRays:
            set("np_gr_quality", v);
            if (v > 0)
            {
                set("np_gr_quality_sample_count", 3);
                set("np_gr_quality_pass_count", 1);
            }
            break;
        case kGvFxaa: set("mat_fxaa_enabled", v); break;
        default: break;
        }
    }
    // "Turn down the heavy ones": only what has a warning; everything else stays as the player set it.
    int FixGameVideo()
    {
        int n = 0;
        for (int i = 0; i < kGvCount; ++i)
            if (GameVideoLevel(i) == 2)
            {
                g_GameVideo[i].value = g_GameVideo[i].rec;
                QueueGameVideo(i);
                Game::logMsg("VR settings: game video option %s -> %g (turned down)", g_GameVideo[i].name, g_GameVideo[i].value);
                ++n;
            }
        return n;
    }
    // Rows that show a value of the game: the mod has no default for them (not "changed", not reset with the tab).
    bool IsGameValueKey(const char* key) { return key && (std::strncmp(key, "cvar:r_4way_", 12) == 0 || GameVideoIndex(key) >= 0); }
    bool IsEngineCmdKey(const char* key) { return key && std::strncmp(key, "cmd:", 4) == 0; }
    bool IsEngineKey(const char* key) { return IsEngineCvarKey(key) || IsEngineCmdKey(key) || GameVideoIndex(key) >= 0; }

    // Info: a read-only status line (label left, text from InfoText right); not clickable.
    // Choice: a float stepped lo..hi by step, shown by name; fmt = "Name0|Name1|..."
    // (index = (value - lo) / step), a click cycles to the next (wraps).
    // DevSection: a heading whose rows (up to the next heading or tab) only show
    // with "Show developer rows" on (bmvr::g_PanelDevRows); still saved/loaded.
    // Preset: no value of its own; fmt names a table in Presets() that sets
    // several rows at once. Shows the matching preset's name ("Custom" if none
    // matches), a click applies the next one. Never saved (the values are).
    // Bind: one controller button (fmt "L.face1", "R.face2.hold"); label and value
    // come from the detected controller and the button map; a click opens the
    // action picker. ColumnBreak: the rows after it go to the right column
    // (CONTROLS tab: left / right controller). BindPreset: like Preset, for the
    // button-map presets (vr_button_map.h). BindPicture (fmt "L"/"R"): that
    // controller drawn from its SteamVR model with a card per button; the card
    // lines are the hand's Bind rows (hidden while the picture shows).
    // SubTab: a page of its own within its tab, with a button in a second bar (DEBUG only). The first one
    // stands right under its Tab row and is that tab's page. g_Tab and Layout::tab count pages (PageOf).
    // GestureFigure (fmt "L"/"R"): the GESTURES tab's body figure and zone
    // cards; the card lines are the grab-zone slot rows (hidden as rows).
    enum class RowKind { Tab, Section, Toggle, Number, Button, Close, Info, Choice, DevSection, Preset,
        Bind, ColumnBreak, BindPreset, BindPicture, GestureFigure, SubTab };
    bool IsHeading(RowKind k) { return k == RowKind::Section || k == RowKind::DevSection; }
    // Folded headings (user 2026-12-11: the panel with developer rows had grown
    // too long): with "Show developer rows" on, a click on a heading folds its
    // rows away or opens them again. Saved at once (VrPanelCollapsed, labels
    // joined by '|'). With developer rows off every section is open, so players
    // never meet a folded one.
    bool SectionFolded(const char* label)
    {
        const std::string& s = bmvr::g_PanelCollapsed;
        const size_t n = std::strlen(label);
        for (size_t pos = 0; pos <= s.size();)
        {
            size_t end = s.find('|', pos);
            if (end == std::string::npos)
                end = s.size();
            if (end - pos == n && s.compare(pos, n, label) == 0)
                return true;
            pos = end + 1;
        }
        return false;
    }
    int g_FoldGen = 0;   // bumped on every fold/unfold (layout rebuilt)
    void ToggleSectionFold(const char* label)
    {
        std::string out;
        bool was = false;
        const std::string& s = bmvr::g_PanelCollapsed;
        for (size_t pos = 0; pos < s.size();)
        {
            size_t end = s.find('|', pos);
            if (end == std::string::npos)
                end = s.size();
            const std::string item = s.substr(pos, end - pos);
            pos = end + 1;
            if (item.empty())
                continue;
            if (item == label)
            {
                was = true;
                continue;
            }
            out += (out.empty() ? "" : "|") + item;
        }
        if (!was)
            out += (out.empty() ? "" : "|") + std::string(label);
        bmvr::g_PanelCollapsed = out;
        ++g_FoldGen;
    }
    struct Row;
    bool r_IsTabReset(const Row& r);

    struct Row
    {
        const char* label;
        RowKind kind;
        const char* key;      // VR/config.txt key
        bool* b;
        float* f;
        float step, lo, hi;
        const char* fmt;      // number display
        bool defB = false;    // built-in default (CapturePanelDefaults)
        float defF = 0.f;
    };
    bool g_DefaultsCaptured = false;
    bool RowChanged(const Row& r);
    bool r_IsTabReset(const Row& r) { return r.fmt && std::strcmp(r.fmt, "tab_default") == 0; }
    constexpr int kTabResetX0 = 40, kTabResetX1 = 560;   // bottom bar, left of Close
    // "Tune: ..." in the title bar (user 2026-12-23, developer rows on only): opens the tuning section
    // of what a hand holds or held last, or of the gun. VR::NoteTuneTargets fills it while the panel is closed.
    bool IsTuneRow(const Row& r) { return r.fmt && std::strcmp(r.fmt, "tune_held") == 0; }
    constexpr int kTuneX0 = 1240, kTuneH = 72;
    struct TuneTarget
    {
        char name[40]{};                 // "" = none
        const char* section = nullptr;   // heading in Rows()
    };
    TuneTarget g_TuneHeld, g_TuneGun;
    DWORD g_TuneHeldMs = 0;              // when a hand last held it
    constexpr DWORD kTuneHeldForMs = 60000;
    TuneTarget g_Tune[2];                // of the open panel, latest first; a click shows the next one
    int g_TuneAt = 0;
    int g_TuneMark = -1;                 // heading row it opened (marked until another page)
    const TuneTarget* TuneNow()
    {
        return bmvr::g_PanelDevRows && g_Tune[g_TuneAt].name[0] ? &g_Tune[g_TuneAt] : nullptr;
    }
    int TabChangedCount(int tab);
    // "Reset this tab" needs a second click within 3 s (armed = that tab's index).
    int g_TabResetArmed = -1;
    DWORD g_TabResetArmedAt = 0;
    // Bind preset row on Custom binds: the first click arms, a second one within
    // 3 s applies the next preset (user 2026-12-07: one stray click wiped a
    // tester's own layout). Armed = that tab's index.
    int g_BindPresetArmed = -1;
    DWORD g_ZoneResetArmedAt = 0;   // "Reset area positions" clicked once (0 = not)
    DWORD g_BindPresetArmedAt = 0;
    // Trigger held on a changed row's label puts that one setting back to its default
    // (user 2026-12-22). Such a label acts on release, so a hold never clicks it too: let go
    // before kResetHoldShowMs = a normal click, later = cancelled, at kResetHoldMs = reset.
    constexpr DWORD kResetHoldShowMs = 350, kResetHoldMs = 950;
    constexpr int kResetHoldSteps = 12;   // of the fill behind the label
    int g_ResetHoldRow = -1;
    DWORD g_ResetHoldAt = 0;
    int g_ResetHoldStep = 0;              // 0 = nothing shown yet

    std::vector<Row>& Rows()
    {
        // A Tab row starts a tab; its rows follow until the next Tab row.
        static std::vector<Row> rows = {
            { "GENERAL", RowKind::Tab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "TURNING", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Snap turning", RowKind::Toggle, "SnapTurning", &bmvr::g_SnapTurning, nullptr, 0, 0, 0, nullptr },
            { "Snap angle", RowKind::Number, "SnapTurnAngle", nullptr, &bmvr::g_SnapTurnAngle, 15.f, 15.f, 90.f, "%.0f\xB0" },
            { "Smooth turn speed", RowKind::Number, "TurnSpeed", nullptr, &bmvr::g_TurnSpeed, 0.05f, 0.05f, 1.f, "%.2f" },
            // What stick forward means: head (default) or the move-stick hand (Pavlov); estimated body
            // (roomscale) and turn only (seated) are developer options (user 2026-12-15).
            { "Walk direction", RowKind::Choice, "WalkDir", nullptr, &bmvr::g_WalkDirection, 1.f, 0.f, 3.f, "Head|Move hand|~Body|~Turn only" },
            // Off = the engine's coast after letting the stick go (hooks.cpp ApplyStopBrake). Developer
            // row (IsDevRow), default off (user 2026-12-06: feels bad on; the other dev tests it too).
            { "Stop when the stick is released", RowKind::Toggle, "StopBrake", &bmvr::g_StopBrake, nullptr, 0, 0, 0, nullptr },
            // Stick = stick ladders as in the flat game; the rows below only act by hand (By hand / Both).
            { "PHYSICAL LADDERS", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Ladders", RowKind::Choice, "LaddersBy", nullptr, &bmvr::g_LaddersBy, 1.f, 0.f, 2.f, "By hand|Both|Stick" },
            { "Gun hand on ladders", RowKind::Choice, "LadderGunHand", nullptr, &bmvr::g_LadderGunHand, 1.f, 0.f, 2.f, "Holster + draw again|Needs empty hand|Holster only" },
            // Pull up past the top end = step off (vr.cpp PhysicalLadderClimb). Default off (user 2026-12-08:
            // trouble at several ladders); developer row since 2026-12-20 (IsDevRow).
            { "Pull over the top (beta)", RowKind::Toggle, "LadderPullOver", &bmvr::g_LadderPullOver, nullptr, 0, 0, 0, nullptr },
            // Grip a valve wheel / lever handle and turn / pull it by hand (vr_valves.cpp).
            // Player rows, on by default; out of beta 2026-12-23 with the buttons and vents (user).
            { "PHYSICAL INTERACTIONS", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Valves", RowKind::Choice, "ValvesBy", nullptr, &bmvr::g_ValvesBy, 1.f, 0.f, 2.f, "By hand|Both|Use button" },
            // Xen's long red levers too: bump them over, or grip them (vr_valves.cpp).
            { "Levers", RowKind::Choice, "LeversBy", nullptr, &bmvr::g_LeversBy, 1.f, 0.f, 2.f, "By hand|Both|Use button" },
            // Push small buttons with the index finger (vr_valves.cpp PhysicalButton*); big Use boxes only at their drawn buttons
            // (finger, or a flat-hand slam on big red console buttons and fire boxes; others on Use). Player row,
            // default on (2026-12-14). The palm on health/HEV chargers is always on (user 2026-12-15), not under this row.
            { "Buttons", RowKind::Choice, "ButtonsBy", nullptr, &bmvr::g_ButtonsBy, 1.f, 0.f, 2.f, "By hand|Both|Use button" },
            // Push breakable vent covers / grates out with a flat hand or knock them out with the gun (vr_valves.cpp,
            // vents only, never NPCs). Player row, default on (2026-12-21); speed / damage developer rows.
            { "Smash vents by hand", RowKind::Toggle, "PhysicalVents", &bmvr::g_PhysicalVents, nullptr, 0, 0, 0, nullptr },
            { "Vent smash: speed", RowKind::Number, "VentSmashSpeed", nullptr, &bmvr::g_VentSmashSpeedCmS, 10.f, 0.f, 600.f, "%.0f cm/s" },
            { "Vent smash: damage", RowKind::Number, "VentSmashDamage", nullptr, &bmvr::g_VentSmashDamage, 1.f, 1.f, 100.f, "%.0f" },
            // What is carried has a weight; barrels and crates want both hands (vr_heavy_props.cpp). Player rows (user 2026-12-25).
            { "Prop weight", RowKind::Number, "PropWeight", nullptr, &bmvr::g_PropWeight, 0.1f, 0.f, 2.f, "%.1f" },
            { "Heavy props need both hands", RowKind::Toggle, "HeavyPropsTwoHands", &bmvr::g_HeavyPropsTwoHands, nullptr, 0, 0, 0, nullptr },
            { "Second hand holds props too", RowKind::Toggle, "PropSecondHand", &bmvr::g_PropSecondHand, nullptr, 0, 0, 0, nullptr },
            { "Held props are solid", RowKind::Toggle, "HeldPropSolid", &bmvr::g_HeldPropSolid, nullptr, 0, 0, 0, nullptr },
            // A prop swung in the hand or thrown breaks windows, vents and fire-box glass (vr_prop_smash.h). Player row, on.
            { "Smash glass with props", RowKind::Toggle, "PropSmash", &bmvr::g_PropSmash, nullptr, 0, 0, 0, nullptr },
            { "Prop smash: swing speed", RowKind::Number, "PropSmashSpeed", nullptr, &bmvr::g_PropSmashCmS, 25.f, 50.f, 1500.f, "%.0f cm/s" },
            { "Prop smash: throw speed", RowKind::Number, "PropSmashThrowSpeed", nullptr, &bmvr::g_PropSmashThrowCmS, 25.f, 50.f, 1500.f, "%.0f cm/s" },
            { "Prop smash: light throw", RowKind::Number, "PropSmashLightSpeed", nullptr, &bmvr::g_PropSmashLightCmS, 25.f, 50.f, 1500.f, "%.0f cm/s" },
            { "Big button: slam speed", RowKind::Number, "ButtonSlamSpeed", nullptr, &bmvr::g_ButtonSlamSpeedCmS, 10.f, 0.f, 400.f, "%.0f cm/s" },
            // One grip turns a wheel at most this far, then hand over hand (user 2026-12-14). Developer row, 0 = no limit.
            { "Valve: turn per grip", RowKind::Number, "ValveHandTurnDeg", nullptr, &bmvr::g_ValveHandTurnDeg, 15.f, 0.f, 720.f, "%.0f deg" },
            // Betas under one heading instead of "(beta)" on every row (user 2026-12-18).
            { "BETAS", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Grip a door handle, push it down, swing the door (vr_valves.cpp kDoorModels: lever-handle
            // doors, single or double, locked ones rattle). Player row, default on (user 2026-12-23).
            { "Doors", RowKind::Choice, "DoorsBy", nullptr, &bmvr::g_DoorsBy, 1.f, 0.f, 2.f, "By hand|Both|Use button" },
            // Crouch in real life below the recenter height minus this; the view stays at the real head.
            { "PHYSICAL CROUCHING", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Physical crouching", RowKind::Toggle, "PhysicalCrouch", &bmvr::g_PhysicalCrouch, nullptr, 0, 0, 0, nullptr },
            { "Head drop to crouch", RowKind::Number, "PhysicalCrouchDropCm", nullptr, &bmvr::g_PhysicalCrouchDropCm, 5.f, 15.f, 80.f, "%.0f cm" },
            { "VIEW", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Body walks after the real head past the deadzone; view kept near the body (VR::RoomscaleWish/RoomscaleFollow).
            { "Roomscale", RowKind::Toggle, "Roomscale", &bmvr::g_Roomscale, nullptr, 0, 0, 0, nullptr },
            { "Body follows head past", RowKind::Number, "RoomscaleDeadzoneCm", nullptr, &bmvr::g_RoomscaleDeadzoneCm, 1.f, 5.f, 40.f, "%.0f cm" },
            // Where the body is held (desk, railing), the view leans on while a head trace is clear (VR::RoomscaleFollow;
            // user 2026-12-21: buttons at the back of desks). Player row, on; the distance is a developer row.
            { "Lean over tables", RowKind::Toggle, "RoomscaleLean", &bmvr::g_RoomscaleLean, nullptr, 0, 0, 0, nullptr },
            { "Lean distance", RowKind::Number, "RoomscaleLeanCm", nullptr, &bmvr::g_RoomscaleLeanCm, 5.f, 20.f, 100.f, "%.0f cm" },
            // The body's box against loose props (vr_body_radius.cpp).
            { "Slim body against props (restart)", RowKind::Toggle, "PropBodySlim", &bmvr::g_PropBodySlim, nullptr, 0, 0, 0, nullptr },
            // Walking on against anything low (desk, railing, crate) brings the view up to it, closer with a button / lever /
            // valve ahead (VR::RoomscaleCloserStep). Player row, on; the gaps and the range are developer rows.
            { "Stand closer to low obstacles", RowKind::Toggle, "RoomscaleCloser", &bmvr::g_RoomscaleCloser, nullptr, 0, 0, 0, nullptr },
            { "Distance to low obstacles", RowKind::Number, "RoomscaleCloserPlainGapCm", nullptr, &bmvr::g_RoomscaleCloserPlainGapCm, 1.f, 5.f, 40.f, "%.0f cm" },
            { "Distance near buttons and levers", RowKind::Number, "RoomscaleCloserGapCm", nullptr, &bmvr::g_RoomscaleCloserGapCm, 1.f, 5.f, 40.f, "%.0f cm" },
            { "Near = button or lever within", RowKind::Number, "RoomscaleCloserUseM", nullptr, &bmvr::g_RoomscaleCloserUseM, 0.25f, 0.f, 5.f, "%.2f m" },
            { "Recenter after pause menu", RowKind::Toggle, "AutoRecenterOnResume", &bmvr::g_AutoRecenterOnResume, nullptr, 0, 0, 0, nullptr },
            { "Cutscene cameras move the view", RowKind::Toggle, "FollowScriptedCamera", &bmvr::g_FollowScriptedCamera, nullptr, 0, 0, 0, nullptr },
            // VR::FollowRideYaw: player row, default on (user 2026-12-12); smoothing stays a developer row.
            { "Trains turn the view", RowKind::Toggle, "FollowRideYaw", &bmvr::g_FollowRideYaw, nullptr, 0, 0, 0, nullptr },
            { "Train turn smoothing", RowKind::Number, "RideYawSmoothSec", nullptr, &bmvr::g_RideYawSmoothSec, 0.01f, 0.f, 1.f, "%.2f s" },
            // Main + pause menu at the room's front (STAGE forward) instead of the head (user 2026-11-24: off by default).
            { "Room-anchored menus", RowKind::Toggle, "MenuRoomFront", &bmvr::g_MenuRoomFront, nullptr, 0, 0, 0, nullptr },
            // HeightOffset in cm; applies live to the view and hands.
            { "Height offset", RowKind::Number, "HeightOffset", nullptr, &bmvr::g_HeightOffsetCm, 2.f, -60.f, 60.f, "%+.0f cm" },
            // Subtitles / closed captions (turn them on in the game's audio options).
            { "Subtitle height", RowKind::Number, "CaptionHeight", nullptr, &bmvr::g_CaptionHeightDeg, 1.f, -30.f, 30.f, "%+.0f\xB0" },
            { "Subtitle size", RowKind::Number, "CaptionScale", nullptr, &bmvr::g_CaptionScale, 0.05f, 0.5f, 2.f, "%.2fx" },
            // Small toasts: reload steps, first carried prop / mounted gun (VR::ShowUsageHint).
            { "Usage hints", RowKind::Toggle, "VrUsageHints", &bmvr::g_VrUsageHints, nullptr, 0, 0, 0, nullptr },
            { "Near clip (7 = game)", RowKind::Number, "VrNearZ", nullptr, &bmvr::g_VrNearZ, 0.5f, 1.f, 7.f, "%.1f" },
            // No key/fmt: the button's default action is a recenter (closes the panel).
            { "Recenter", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // The first-start wizard again (VR::OpenSetupWizard).
            { "Run setup again", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "setup_wizard" },
            // Weapon menu look and feel in one place (user 2026-12-15: its retro look is not part of a HUD
            // placement preset). Tilt moved here from HANDS.
            { "WEAPON MENU", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Weapon menu tilt", RowKind::Toggle, "WeaponMenuTilt", &bmvr::g_WeaponMenuTilt, nullptr, 0, 0, 0, nullptr },
            // The weapon menu's opening animation and tape look (flicker, wobble, sweeping band, glitches); off =
            // a still menu. Renamed from "Weapon menu tape effects" (user 2026-12-15), config key kept.
            { "Weapon menu animations", RowKind::Toggle, "WeaponMenuTapeFx", &bmvr::g_WeaponMenuTapeFx, nullptr, 0, 0, 0, nullptr },
            // The gear only hides while some button opens this panel (VR settings mapped).
            { "VR gear in weapon menu", RowKind::Toggle, "WeaponMenuSettingsGear", &bmvr::g_WeaponMenuSettingsGear, nullptr, 0, 0, 0, nullptr },
            { "Weapon menu: old look (A/B)", RowKind::Toggle, "WeaponMenuOldLook", &bmvr::g_WeaponMenuOldLook, nullptr, 0, 0, 0, nullptr },
            { "THIS PANEL", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Glow fades and other effects run on game time: with the game
            // paused a change only shows after the panel closes.
            { "Panel pauses the game", RowKind::Toggle, "VrSettingsPause", &bmvr::g_VrSettingsPause, nullptr, 0, 0, 0, nullptr },
            { "HANDS & WEAPONS", RowKind::Tab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // First on the tab (user 2026-12-05): the style decides how every gun plays.
            // Physical weapons off = the stable release's reloads; the rows below only act while it is on (manual
            // mag/shell/RPG reloads always, snarks thrown from the hand too). The support hand's
            // finger pose + lock and the satchel hands are always on (user 2026-11-19).
            // Renamed from GUNPLAY / "Gunplay style" (plan bmvr-gun-feel, 2026-12-14): how you handle
            // reloads + the aim marker; how the gun behaves when fired is GUN FEEL below. Config keys kept.
            { "GUN INTERACTION", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Arcade / Casual / Simulation (StyleSets "gunplay"): sets the weapon rows it covers.
            { "Gun interaction", RowKind::Preset, nullptr, nullptr, nullptr, 0, 0, 0, "gunplay" },
            // Rows in preset order (user 2026-12-08: options stack): Arcade = all off, Casual = up to
            // Reload guides, Simulation = all on but "Ejected magazines are lost" (opt-in in every preset,
            // user 2026-12-15) and two shells at once. "Magazines need a precise fit" shows
            // MagCaptureEasy inverted (fmt "!").
            { "Physical weapons", RowKind::Toggle, "PhysicalWeapons", &bmvr::g_PhysicalWeapons, nullptr, 0, 0, 0, nullptr },
            { "Push magazines in", RowKind::Toggle, "MagSlideIn", &bmvr::g_MagSlideIn, nullptr, 0, 0, 0, nullptr },
            { "Shotgun: two shells at once", RowKind::Toggle, "ShotgunTwoShells", &bmvr::g_ShotgunTwoShells, nullptr, 0, 0, 0, nullptr },
            // Orange hologram on the gun of the next reload step (vr_reload_ghost.h).
            { "Reload guides", RowKind::Toggle, "VrReloadGuides", &bmvr::g_VrReloadGuides, nullptr, 0, 0, 0, nullptr },
            { "Magazines need a precise fit", RowKind::Toggle, "MagCaptureEasy", &bmvr::g_MagCaptureEasy, nullptr, 0, 0, 0, "!" },
            { "Ejected magazines are lost", RowKind::Toggle, "VrMagDiscard", &bmvr::g_VrMagDiscard, nullptr, 0, 0, 0, nullptr },
            // Off = bolt / slide / magazine only when the reload needs them (A/B user 2026-12-04;
            // player row since 2026-12-08).
            { "Grab bolt/magazine any time", RowKind::Toggle, "ActionGrabAnyTime", &bmvr::g_ActionGrabAnyTime, nullptr, 0, 0, 0, nullptr },
            { "+1 round when chambered", RowKind::Toggle, "ChamberPlusOne", &bmvr::g_ChamberPlusOne, nullptr, 0, 0, 0, nullptr },
            // Developer row: A/B for the hand poses taken from Black Mesa's reload clips.
            { "Hand pose from reload clips", RowKind::Toggle, "VrClipHandPose", &bmvr::g_VrClipHandPose, nullptr, 0, 0, 0, nullptr },
            { "Hand locks onto bolt/slide", RowKind::Toggle, "VrClipHandSnap", &bmvr::g_VrClipHandSnap, nullptr, 0, 0, 0, nullptr },
            { "Crossbow handle by the off hand", RowKind::Toggle, "CrossbowLeftHandle", &bmvr::g_CrossbowLeftHandle, nullptr, 0, 0, 0, nullptr },
            // Gun tweaks under test (user 2026-12-10: one place to find them while testing; whole
            // section shows only with "Show developer rows"). Defaults = the user's tuned values
            // (2026-12-11, so the other dev tests the same; was stock): spread 0/0, fast fire
            // after reload, quick crowbar, gun weight 0.5, droop 6, recoil through the weight.
            // Gun feel (plan bmvr-gun-feel, 2026-12-14): Light / Standard / Heavy set weight, recoil,
            // rapid-fire climb and spread (StyleSets "gunfeel"). Recoil works without Physical weapons.
            // All rows but the preset and Recoil are developer rows (IsDevRow).
            { "GUN FEEL", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Gun feel", RowKind::Preset, nullptr, nullptr, nullptr, 0, 0, 0, "gunfeel" },
            { "Recoil", RowKind::Toggle, "VrRecoil", &bmvr::g_VrRecoil, nullptr, 0, 0, 0, nullptr },
            // Wrist HUD (user 2026-12-11: own section, one style on top like Gunplay style).
            // HUD style (StyleSets "hudstyle"): Standard / Compact set health size, ammo
            // layout + size and leading zeros; a change shows Custom. Config keys kept
            // (HandHudSize = Health HUD size). Placement rows Up..Roll are developer rows.
            { "HUD", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Health/ammo on the hands", RowKind::Toggle, "VrHandHud", &bmvr::g_HandHud, nullptr, 0, 0, 0, nullptr },
            { "HUD style", RowKind::Preset, nullptr, nullptr, nullptr, 0, 0, 0, "hudstyle" },
            // Health HUD placement presets (rows Up..Roll below): On top / Back of hand / Palm.
            { "Health HUD placement", RowKind::Preset, nullptr, nullptr, nullptr, 0, 0, 0, "hudspot" },
            { "Health HUD size", RowKind::Number, "HandHudSize", nullptr, &bmvr::g_HandHudSize, 0.25f, 1.f, 6.f, "%.2f" },
            // Built-in per-weapon table (ammo_hud::Builtin); the DEBUG "AMMO HUD" rows tune the one in use.
            { "Ammo HUD layout", RowKind::Choice, "AmmoHudLayout", nullptr, &bmvr::g_AmmoHudLayout, 1.f, 0.f, 1.f, "Standard|Compact" },
            { "Ammo HUD size", RowKind::Number, "AmmoHudScale", nullptr, &bmvr::g_AmmoHudScale, 0.05f, 0.5f, 2.f, "%.2fx" },
            // Dim "0" digits in front of the numbers (user 2026-11-27: "006" rockets).
            { "Leading zeros", RowKind::Choice, "HudLeadingZeros", nullptr, &bmvr::g_HudLeadingZeros, 1.f, 0.f, 2.f, "Shown|Off on ammo|Off on ammo + health" },
            { "Red edges when hit", RowKind::Toggle, "DamageFlash", &bmvr::g_DamageFlash, nullptr, 0, 0, 0, nullptr },
            { "Hit flash strength", RowKind::Number, "DamageFlashStrength", nullptr, &bmvr::g_DamageFlashStrength, 0.1f, 0.1f, 1.f, "%.1f" },
            // Hands and the weapon menu (user 2026-11-19 one group with the HUD; split 2026-12-11).
            // The developer rows (size, gun hand, roll) only show with "Show developer rows";
            // the tab reset covers them.
            { "HANDS", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Grab: point at an item in reach, it glows, Use makes it fly to the hand (vr_pickup.cpp, user 2026-12-23).
            { "Pick up items by", RowKind::Choice, "PickupMode", nullptr, &bmvr::g_PickupMode, 1.f, 0.f, 2.f, "Grabbing|Walking over|Both" },
            // Off: pointing + Use takes an item just the same, it only does not light up (user 2026-12-24).
            { "Items glow when pointed at", RowKind::Toggle, "PickupGlow", &bmvr::g_PickupGlow, nullptr, 0, 0, 0, nullptr },
            // Props you can carry glow too when pointed at (off; user 2026-12-13).
            { "Highlight props you can carry", RowKind::Toggle, "PickupCarryGlow", &bmvr::g_PickupCarryGlow, nullptr, 0, 0, 0, nullptr },
            // Left column: gunplay + HUD + hands; right: flashlight, grip, aiming, grenades, ammo feedback ...
            // (user 2026-11-23/24 order; 2026-12-05: gunplay on top of the tab, break moved for balance).
            { "", RowKind::ColumnBreak, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "FLASHLIGHT", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Flashlight from", RowKind::Choice, "FlashlightFrom", nullptr, &bmvr::g_FlashlightFrom, 1.f, 0.f, 2.f, "Right hand|Left hand|Head" },
            // Support hand on the gun. Grip area scale sizes the zone where a squeeze takes the gun
            // (long guns: wider, lower and further forward, rear end and top fixed; pistols max 2x).
            { "WEAPON GRIP", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Toggle grip", RowKind::Toggle, "TwoHandGripToggle", &bmvr::g_TwoHandGripToggle, nullptr, 0, 0, 0, nullptr },
            { "Grip area scale", RowKind::Number, "TwoHandGripScale", nullptr, &bmvr::g_TwoHandGripScale, 0.1f, 0.5f, 3.f, "%.1fx" },
            // Developer rows (user 2026-12-22, headset feel test), vr_virtual_stock.h.
            { "Virtual stock", RowKind::Choice, "VirtualStock", nullptr, &bmvr::g_VirtualStock, 1.f, 0.f, 2.f, "Off|Light|Strong" },
            { "Virtual stock: tau and gluon too", RowKind::Toggle, "VirtualStockXen", &bmvr::g_VirtualStockXen, nullptr, 0, 0, 0, nullptr },
            { "AIMING", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // One preset for dot + beam (user 2026-11-27); "without sights" = tau, gluon,
            // crossbow unscoped. Dot size and beam width are developer rows.
            { "Aim marker", RowKind::Choice, "AimMarker", nullptr, &bmvr::g_AimMarker, 1.f, 0.f, 3.f, "Off|Guns without sights|Red dot|Dot + laser beam" },
            // One Euro filter on both controllers (VR::ConsumeOpenXrTracking), e.g. for hand tremor.
            { "Motion smoothing", RowKind::Toggle, "MotionSmoothing", &bmvr::g_MotionSmoothing, nullptr, 0, 0, 0, nullptr },
            { "Smoothing strength", RowKind::Number, "MotionSmoothingStrength", nullptr, &bmvr::g_MotionSmoothingStrength, 0.1f, 0.f, 1.f, "%.1f" },
            { "Gun angle", RowKind::Number, "GunPitchOffset", nullptr, &bmvr::g_GunPitchOffset, 1.f, -45.f, 45.f, "%+.0f\xB0" },
            // Weapons vs walls (user 2026-12-08: one player row, beta, on by default;
            // was two: haptics only did nothing for the crowbar). Contact buzzes the hand,
            // guns lower/stop at walls, the crowbar stops and pivots about the hand
            // (VR::UpdateGunWallBlock / UpdateCrowbarWallBlock).
            { "WEAPON COLLISION (BETA)", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Weapons collide with world", RowKind::Toggle, "WeaponCollision", &bmvr::g_WeaponCollision, nullptr, 0, 0, 0, nullptr },
            // Developer row (off): the off hand / ammo in it stops at the gun and the gun hand
            // (VR::StepOffhandAgainstGun; needs "Weapons collide with world").
            { "Off hand stops at gun", RowKind::Toggle, "OffhandGunCollision", &bmvr::g_OffhandGunCollision, nullptr, 0, 0, 0, nullptr },
            { "AMMO FEEDBACK", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Last shot buzz", RowKind::Choice, "LastShotHaptic", nullptr, &bmvr::g_LastShotHaptic, 1.f, 0.f, 2.f, "Off|Double|Long" },
            { "Last shot strength", RowKind::Number, "LastShotHapticStrength", nullptr, &bmvr::g_LastShotHapticStrength, 0.05f, 0.05f, 1.f, "%.2f" },
            { "Empty trigger buzz", RowKind::Choice, "DryFireHaptic", nullptr, &bmvr::g_DryFireHaptic, 1.f, 0.f, 2.f, "Off|Tick|Nope (double)" },
            { "Empty trigger strength", RowKind::Number, "DryFireHapticStrength", nullptr, &bmvr::g_DryFireHapticStrength, 0.05f, 0.05f, 1.f, "%.2f" },
            // The game's own auto-switches, both off by default (user 2026-11-23).
            { "WEAPON AUTO-SWITCH", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Switch to picked-up weapon", RowKind::Toggle, "AutoSwitchPickup", &bmvr::g_AutoSwitchPickup, nullptr, 0, 0, 0, nullptr },
            { "Switch away when empty", RowKind::Toggle, "AutoSwitchEmpty", &bmvr::g_AutoSwitchEmpty, nullptr, 0, 0, 0, nullptr },
            { "PISTOLS", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "One shot per trigger pull", RowKind::Toggle, "VrPistolSemiAuto", &bmvr::g_VrPistolSemiAuto, nullptr, 0, 0, 0, nullptr },
            // Quick shot (default, plan bmvr-gun-feel): a fresh pull skips the glock's wait down to
            // 0.18 s, primary fire; Alt-fire: fast pulls fire the wide alt-fire (old behaviour).
            { "Glock: fast pulls", RowKind::Choice, "VrGlockFastPulls", nullptr, &bmvr::g_VrGlockFastPulls, 1.f, 0.f, 1.f, "Quick shot|Alt-fire (wide)" },
            { "GESTURES", RowKind::Tab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Back view of the body with a card per zone (GestureFigure, user
            // 2026-11-23): the left column's figure row paints the figure across
            // the divider and the left-side cards, the right one the right-side
            // cards. The card lines are the slot rows below (always hidden).
            { "", RowKind::GestureFigure, nullptr, nullptr, nullptr, 0, 0, 0, "L" },
            // A row per zone and hand, Off as a choice (user 2026-11-19, per hand
            // 2026-11-23). Left hand: an action (quick load = 1 s hold). Right hand:
            // a weapon, buzzes and takes the grip only while you carry it; Dynamic =
            // the weapon you last put away there (ChoiceText shows which).
            { "Left shoulder, left hand", RowKind::Choice, "GestureLeftShoulder", nullptr, &bmvr::g_GestureLeft[bmvr::kGestureShoulderLeft], 1.f, -1.f, 9.f, "Off|Quick save|Flashlight|Ammo|Quick load (hold)|Screenshot|Recenter|~Mark log (dev)|~Mark yes (dev)|~Mark no (dev)|~Save last frames (dev)" },
            { "Left shoulder, right hand", RowKind::Choice, "GestureWeaponShoulderLeft", nullptr, &bmvr::g_GestureRight[bmvr::kGestureShoulderLeft], 1.f, -1.f, 11.f, "Off|Crowbar|Pistol|.357|MP5|Shotgun|Crossbow|RPG|Tau|Gluon|Hivehand|Grenade|Dynamic" },
            { "Right shoulder, left hand", RowKind::Choice, "GestureLeftHandShoulderRight", nullptr, &bmvr::g_GestureLeft[bmvr::kGestureShoulderRight], 1.f, -1.f, 9.f, "Off|Quick save|Flashlight|Ammo|Quick load (hold)|Screenshot|Recenter|~Mark log (dev)|~Mark yes (dev)|~Mark no (dev)|~Save last frames (dev)" },
            { "Right shoulder, right hand", RowKind::Choice, "GestureWeaponShoulder", nullptr, &bmvr::g_GestureRight[bmvr::kGestureShoulderRight], 1.f, -1.f, 11.f, "Off|Crowbar|Pistol|.357|MP5|Shotgun|Crossbow|RPG|Tau|Gluon|Hivehand|Grenade|Dynamic" },
            { "Left hip, left hand", RowKind::Choice, "GestureLeftHandHipLeft", nullptr, &bmvr::g_GestureLeft[bmvr::kGestureHipLeft], 1.f, -1.f, 9.f, "Off|Quick save|Flashlight|Ammo|Quick load (hold)|Screenshot|Recenter|~Mark log (dev)|~Mark yes (dev)|~Mark no (dev)|~Save last frames (dev)" },
            { "Left hip, right hand", RowKind::Choice, "GestureWeaponHipLeft", nullptr, &bmvr::g_GestureRight[bmvr::kGestureHipLeft], 1.f, -1.f, 11.f, "Off|Crowbar|Pistol|.357|MP5|Shotgun|Crossbow|RPG|Tau|Gluon|Hivehand|Grenade|Dynamic" },
            { "Right hip, left hand", RowKind::Choice, "GestureLeftHandHipRight", nullptr, &bmvr::g_GestureLeft[bmvr::kGestureHipRight], 1.f, -1.f, 9.f, "Off|Quick save|Flashlight|Ammo|Quick load (hold)|Screenshot|Recenter|~Mark log (dev)|~Mark yes (dev)|~Mark no (dev)|~Save last frames (dev)" },
            { "Right hip, right hand", RowKind::Choice, "GestureWeaponHipRight", nullptr, &bmvr::g_GestureRight[bmvr::kGestureHipRight], 1.f, -1.f, 11.f, "Off|Crowbar|Pistol|.357|MP5|Shotgun|Crossbow|RPG|Tau|Gluon|Hivehand|Grenade|Dynamic" },
            { "Forehead, left hand", RowKind::Choice, "GestureLeftHandHead", nullptr, &bmvr::g_GestureLeft[bmvr::kGestureHead], 1.f, -1.f, 9.f, "Off|Quick save|Flashlight|Ammo|Quick load (hold)|Screenshot|Recenter|~Mark log (dev)|~Mark yes (dev)|~Mark no (dev)|~Save last frames (dev)" },
            // Hip zone heights (user 2026-11-30: hips start too high): hidden
            // rows, set by dragging a hip hologram (the panel arrows are gone).
            { "Left hip height", RowKind::Number, "GestureHipLeftUpCm", nullptr, &bmvr::g_GestureHipUpCm[0], 2.f, -30.f, 20.f, "%+.0f cm" },
            { "Right hip height", RowKind::Number, "GestureHipRightUpCm", nullptr, &bmvr::g_GestureHipUpCm[1], 2.f, -30.f, 20.f, "%+.0f cm" },
            // Each zone's own offset (user 2026-11-30): set by grabbing the
            // zone's hologram with a grip and moving it; hidden rows, saved
            // with the panel, put back by "Reset tab".
            { "Left shoulder zone forward", RowKind::Number, "GestureZone0Fwd", nullptr, &bmvr::g_GestureZoneCm[0][0], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Left shoulder zone outward", RowKind::Number, "GestureZone0Out", nullptr, &bmvr::g_GestureZoneCm[0][1], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Left shoulder zone up", RowKind::Number, "GestureZone0Up", nullptr, &bmvr::g_GestureZoneCm[0][2], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Right shoulder zone forward", RowKind::Number, "GestureZone1Fwd", nullptr, &bmvr::g_GestureZoneCm[1][0], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Right shoulder zone outward", RowKind::Number, "GestureZone1Out", nullptr, &bmvr::g_GestureZoneCm[1][1], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Right shoulder zone up", RowKind::Number, "GestureZone1Up", nullptr, &bmvr::g_GestureZoneCm[1][2], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Left hip zone forward", RowKind::Number, "GestureZone2Fwd", nullptr, &bmvr::g_GestureZoneCm[2][0], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Left hip zone outward", RowKind::Number, "GestureZone2Out", nullptr, &bmvr::g_GestureZoneCm[2][1], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Right hip zone forward", RowKind::Number, "GestureZone3Fwd", nullptr, &bmvr::g_GestureZoneCm[3][0], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Right hip zone outward", RowKind::Number, "GestureZone3Out", nullptr, &bmvr::g_GestureZoneCm[3][1], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Forehead zone forward", RowKind::Number, "GestureZone4Fwd", nullptr, &bmvr::g_GestureZoneCm[4][0], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Forehead zone outward", RowKind::Number, "GestureZone4Out", nullptr, &bmvr::g_GestureZoneCm[4][1], 1.f, -40.f, 40.f, "%+.0f cm" },
            { "Forehead zone up", RowKind::Number, "GestureZone4Up", nullptr, &bmvr::g_GestureZoneCm[4][2], 1.f, -40.f, 40.f, "%+.0f cm" },
            // Drawn in the figure, only while an area is not where it started (user 2026-12-24).
            { "Reset area positions", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "gesture_pos_default" },
            { "", RowKind::ColumnBreak, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "", RowKind::GestureFigure, nullptr, nullptr, nullptr, 0, 0, 0, "R" },
            { "CONTROLS", RowKind::Tab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Left column = left controller, right column = right controller. Headings name
            // the detected controller; button names follow it (A/B, Cross/Circle).
            { "LAYOUT", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Gun in the left hand: weapon model, gloves, grab zones and manual reloads
            // mirrored. With the buttons at the defaults it also picks the Left-handed
            // preset (and back); own bindings are kept (note row below).
            { "Gun hand", RowKind::Toggle, "LeftHanded", &bmvr::g_LeftHanded, nullptr, 0, 0, 0, "Right|Left" },
            { "", RowKind::Info, nullptr, nullptr, nullptr, 0, 0, 0, "gunhand_note" },
            // Default / Jump on A / Left-handed (the controllers swapped, right stick walks).
            { "Preset", RowKind::BindPreset, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Hold this long for a button's hold action; let go earlier for its press action.
            { "Hold time", RowKind::Number, "ButtonHoldMs", nullptr, &bmvr::g_ButtonHoldMs, 50.f, 200.f, 1500.f, "%.0f ms" },
            // ButtonMapping=false in config.txt (no row): the fixed layout from before
            // mapping, for support if a mapping ever blocks a button.
            // Off (or no SteamVR model found): the button list below.
            { "Controller pictures", RowKind::Toggle, "ControlsPicture", &bmvr::g_ControlsPicture, nullptr, 0, 0, 0, nullptr },
            { "LEFT CONTROLLER", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, "bind_head_left" },
            { "", RowKind::BindPicture, nullptr, nullptr, nullptr, 0, 0, 0, "L" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.trigger" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.grip" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.bumper" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.bumper.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.face1" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.face1.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.face2" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.face2.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.face3" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.face3.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.face4" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.face4.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.stickclick" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.stickclick.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.stickup" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "L.stickdown" },
            { "Stick", RowKind::Info, nullptr, nullptr, nullptr, 0, 0, 0, "fixedL:stick" },
            { "Menu button", RowKind::Info, nullptr, nullptr, nullptr, 0, 0, 0, "fixedL:Pause" },
            { "", RowKind::ColumnBreak, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // The turn stick (right; left in the Left-handed preset) pushed up / down =
            // its Stick up / Stick down actions. Crouch hold vs toggle is the Stick down
            // mapping (was CrouchStickHold).
            { "JUMP / CROUCH STICK", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "How far to push", RowKind::Number, "StickJumpCrouchThreshold", nullptr, &bmvr::g_StickJumpCrouchThreshold, 0.05f, 0.3f, 0.95f, "%.2f" },
            { "Max sideways angle", RowKind::Number, "StickJumpCrouchAngle", nullptr, &bmvr::g_StickJumpCrouchAngle, 5.f, 10.f, 45.f, "%.0f\xB0" },
            { "No jump/crouch while turning", RowKind::Toggle, "TurnBlocksJumpCrouch", &bmvr::g_TurnBlocksJumpCrouch, nullptr, 0, 0, 0, nullptr },
            { "RIGHT CONTROLLER", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, "bind_head_right" },
            { "", RowKind::BindPicture, nullptr, nullptr, nullptr, 0, 0, 0, "R" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.trigger" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.grip" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.bumper" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.bumper.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.face1" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.face1.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.face2" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.face2.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.face3" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.face3.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.face4" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.face4.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.stickclick" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.stickclick.hold" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.stickup" },
            { "", RowKind::Bind, nullptr, nullptr, nullptr, 0, 0, 0, "R.stickdown" },
            { "Stick sideways", RowKind::Info, nullptr, nullptr, nullptr, 0, 0, 0, "fixedR:stick" },
            { "GRAPHICS", RowKind::Tab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // The game's own options, read live and saved by the game (GameVideo above).
            { "BLACK MESA VIDEO OPTIONS", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Cost in VR", RowKind::Info, nullptr, nullptr, nullptr, 0, 0, 0, "game_video" },
            { "Turn down the heavy ones", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "game_video_fix" },
            { "Sun shadows", RowKind::Choice, "game:sun", nullptr, &g_GameVideo[kGvSun].value, 1.f, 0.f, 5.f, "Off|Potato|Low|High|Ultra|Ridiculous" },
            { "Dynamic lights", RowKind::Choice, "game:lights", nullptr, &g_GameVideo[kGvLights].value, 1.f, 0.f, 5.f, "Potato|Low|Medium|High|Ultra|Ridiculous" },
            { "Xen terrain detail", RowKind::Choice, "game:terrain", nullptr, &g_GameVideo[kGvTerrain].value, 1.f, 0.f, 1.f, "Low|Full" },
            { "Dynamic shadows", RowKind::Choice, "game:shadows", nullptr, &g_GameVideo[kGvShadows].value, 1.f, 0.f, 4.f, "Off|Potato|Low|Medium|High" },
            { "Shadow detail (memory)", RowKind::Choice, "game:shadowres", nullptr, &g_GameVideo[kGvShadowRes].value, 1.f, 0.f, 3.f, "Potato|Low|Medium|High" },
            { "Shadow softness", RowKind::Choice, "game:shadowsoft", nullptr, &g_GameVideo[kGvShadowSoft].value, 1.f, 0.f, 2.f, "Low|Medium|High" },
            { "God rays", RowKind::Choice, "game:godrays", nullptr, &g_GameVideo[kGvGodRays].value, 1.f, 0.f, 2.f, "Off|Low|High" },
            { "Anti-aliasing (FXAA)", RowKind::Choice, "game:fxaa", nullptr, &g_GameVideo[kGvFxaa].value, 1.f, 0.f, 1.f, "Off|On" },
            { "Warn about heavy options", RowKind::Toggle, "GameVideoWarn", &bmvr::g_GameVideoWarn, nullptr, 0, 0, 0, nullptr },
            { "PERFORMANCE", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Frame cap", RowKind::Choice, "FrameCap", nullptr, &bmvr::g_FrameCapMode, 1.f, 0.f, 2.f, "Off|Headset +10|2x headset" },
            // Below the headset rate: every frame shown twice (45 on 90 Hz) instead
            // of an uneven 2-2-1 mix; back to full rate when the game keeps up.
            { "Half rate when slow", RowKind::Toggle, "HalfRatePacing", &bmvr::g_HalfRatePacing, nullptr, 0, 0, 0, nullptr },
            // Developer row (A/B for 21b1748): multicore, a frame already sent is not
            // sent again with the next frame's pose. Off = the old Present fallback.
            { "Multicore: no re-sent frames", RowKind::Toggle, "McDupSkip", &bmvr::g_McDupSkip, nullptr, 0, 0, 0, nullptr },
            // Developer row (A/B, user 2026-12-13): a thread hands each finished
            // frame to the headset as soon as the GPU is done, at the same point
            // every frame (off = the frame loop's polls: late, sometimes early).
            { "Frame handoff thread (A/B)", RowKind::Toggle, "HandoffThread", &bmvr::g_HandoffThread, nullptr, 0, 0, 0, nullptr },
            // Developer row (A/B, 2026-12-14): the headset side waits up to this long
            // for a frame that lands just after it picked one up (else that frame
            // shows a frame late: one repeat + one skip). 0 = off.
            { "Wait for a late frame", RowKind::Number, "HelperReadWaitMs", nullptr, &bmvr::g_HelperReadWaitMs, 0.25f, 0.f, 8.f, "%.2f ms" },
            // Developer rows (2026-12-15): frames handed to SteamVR just past
            // its pick-up point leave the headset side blocked, ~6 ms later per frame.
            { "Late frame wait stops in time", RowKind::Toggle, "HelperWaitStopsEarly", &bmvr::g_HelperWaitStopsEarly, nullptr, 0, 0, 0, nullptr },
            { "Headset frame timing", RowKind::Choice, "HelperPhaseMode", nullptr, &bmvr::g_HelperPhaseMode, 1.f, 0.f, 2.f, "Off|Keep fast|Force blocked" },
            // Coarser shading away from the centre: fixed = around each lens centre,
            // eye-tracked = where you look (lens centre while there is no gaze). The GPU
            // feature turns on at game start when this is not off; "Foveation now" says when a restart is needed.
            { "Foveated rendering", RowKind::Choice, "Foveated", nullptr, &bmvr::g_Foveated, 1.f, 0.f, 2.f, "Off|Fixed|Eye-tracked" },
            { "Foveation now", RowKind::Info, nullptr, nullptr, nullptr, 0, 0, 0, "foveation" },
            { "Foveated: sharp radius", RowKind::Number, "FoveatedInner", nullptr, &bmvr::g_FoveatedInner, 0.05f, 0.1f, 1.f, "%.2f" },
            { "Foveated: half-rate radius", RowKind::Number, "FoveatedMid", nullptr, &bmvr::g_FoveatedMid, 0.05f, 0.2f, 1.5f, "%.2f" },
            // Blend band around each ring edge (0 = hard edges): hides the line
            // where texture detail steps down on concrete / foliage.
            { "Foveated: soft edge", RowKind::Number, "FoveatedSoftEdge", nullptr, &bmvr::g_FoveatedSoftEdge, 0.02f, 0.f, 0.3f, "%.2f" },
            { "ANTI-ALIASING", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "MSAA on edges", RowKind::Choice, "Msaa", nullptr, &bmvr::g_MsaaF, 2.f, 0.f, 4.f, "Off|2x|4x" },
            // Leaves, grass, fences: their cut-out edges get the MSAA samples
            // too (softer, less crawl; can look a bit thinner). Needs MSAA on.
            { "MSAA on leaves + fences", RowKind::Toggle, "AlphaToCoverage", &bmvr::g_AlphaToCoverage, nullptr, 0, 0, 0, nullptr },
            // Smoke, sparks and drips are drawn last, after the MSAA resolve:
            // much cheaper where particles fill the view. Models, wires and
            // glass keep MSAA; the gun loses it only while particles are in view.
            { "MSAA skips particles", RowKind::Toggle, "MsaaParticles1x", &bmvr::g_MsaaParticles1x, nullptr, 0, 0, 0, nullptr },
            // Sets the three values below; "Custom" when they match no preset.
            { "FXAA preset", RowKind::Preset, nullptr, nullptr, nullptr, 0, 0, 0, "fxaa" },
            { "Sub-pixel smoothing", RowKind::Number, "FxaaSubpixel", nullptr, &bmvr::g_FxaaSubpixel, 0.05f, 0.f, 1.f, "%.2f" },
            { "Edge threshold", RowKind::Number, "FxaaEdgeThreshold", nullptr, &bmvr::g_FxaaEdgeThreshold, 0.01f, 0.f, 0.5f, "%.3f" },
            { "Dark edge threshold", RowKind::Number, "FxaaEdgeThresholdMin", nullptr, &bmvr::g_FxaaEdgeThresholdMin, 0.005f, 0.f, 0.1f, "%.3f" },
            // Cubemap reflection strength: less = less shimmer on shiny floors/walls and props.
            { "SHIMMER PREVENTION", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Reflections preset", RowKind::Preset, nullptr, nullptr, nullptr, 0, 0, 0, "envmap" },
            { "Walls/floors (cubemap)", RowKind::Number, "EnvmapScaleWorld", nullptr, &bmvr::g_EnvmapScaleWorld, 0.1f, 0.f, 1.f, "%.1f" },
            { "Props/NPCs (cubemap)", RowKind::Number, "EnvmapScaleModels", nullptr, &bmvr::g_EnvmapScaleModels, 0.1f, 0.f, 1.f, "%.1f" },
            { "LIGHTING", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Bloom and auto-exposure", RowKind::Toggle, "EyeBloom", &bmvr::g_EyeBloom, nullptr, 0, 0, 0, nullptr },
            // Mip LOD bias in the 3D views (experimental): + = softer textures;
            // foliage and fences look more solid, at the cost of detail. Does
            // not fix the shimmering sand outdoors. Menus and the HUD stay sharp.
            { "Texture calm (LOD bias)", RowKind::Number, "LodBias", nullptr, &bmvr::g_LodBias, 0.25f, -0.5f, 2.f, "%+.2f" },
            { "DEBUG", RowKind::Tab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Subtabs (user 2026-12-23): option groups of more than a few developer rows live here, one or two that refine an option stay beside it.
            { "TOOLS", RowKind::SubTab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // "Show developer rows" first (user 2026-12-08), so it keeps its spot (top left)
            // when the rows below appear. Shows the DevSection groups (A/B switches, tests,
            // engine cvars); saved.
            { "DIAGNOSTICS", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Show developer rows", RowKind::Toggle, "VrPanelDevRows", &bmvr::g_PanelDevRows, nullptr, 0, 0, 0, nullptr },
            // Offsets that no longer match the game: gameplay ones also raise the "VR MOD OUT
            // OF DATE" toast, debug-only ones (PerfLog stats, profiling) only show here.
            { "Missing hooks", RowKind::Info, nullptr, nullptr, nullptr, 0, 0, 0, "missing_hooks" },
            { "Capture debug frame", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "debug_capture" },
            // User 2026-11-26 (Xen ground fog through the floor in the research camp): a capture
            // with the global Xen fog drawn + the same eyes without it (VR/fogdump-*).
            { "Fog dump", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "fog_dump" },
            { "Screenshot (eyes only)", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "screenshot" },
            // Back (user 2026-11-20, Xen plant glow that follows the hand): 20 s of every
            // light glow's world position + brightness into VR/glowtrace-*.csv.
            { "Record glow trace (20 s)", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "glow_trace" },
            // Leftover MODEL matrix on world brushes (2026-11-26): A/B when walls look off doors/props. Not saved.
            { "Reset model each eye", RowKind::Toggle, nullptr, &bmvr::g_DebugModelReset, nullptr, 0, 0, 0, nullptr },
            // One shot: the next Pause press saves 12 eye pairs + 12 menu layers (VR/pausecap-*).
            { "Capture next pause", RowKind::Toggle, nullptr, &bmvr::g_PauseCaptureArm, nullptr, 0, 0, 0, nullptr },
            // User 2026-11-27 (laser stops in mid-air next to cover): per trigger press, what the
            // shot ray hit + the same aim from the eye (bmvr_log "AimHit"). Saved, so it can stay on.
            { "Log what the laser hits", RowKind::Toggle, "AimHitLog", &bmvr::g_AimHitLog, nullptr, 0, 0, 0, nullptr },
            // User 2026-11-27 (ammo HUD a frame ahead of the gun hand, gun hand gone for a frame
            // in heavy scenes): bmvr_log "Hand sync" lines + a 10 s summary. Saved.
            { "Log hand/gun sync", RowKind::Toggle, "HandSyncLog", &bmvr::g_HandSyncLog, nullptr, 0, 0, 0, nullptr },
            { "Performance log (costs fps)", RowKind::Toggle, "PerfLog", &bmvr::g_PerfLog, nullptr, 0, 0, 0, nullptr },
            // Eye GPU ms every ~5 s (timestamp queries); with the always-on "Frame budget" CPU line it shows
            // whether a scene is CPU- or GPU-limited.
            { "GPU timing in log", RowKind::Toggle, "GpuPassTiming", &bmvr::g_GpuPassTiming, nullptr, 0, 0, 0, nullptr },
            { "Blank eye", RowKind::Choice, nullptr, nullptr, &bmvr::g_DebugBlankEye, 1.f, 0.f, 2.f, "Off|Left|Right" },
            // Support-hand grab zones on two-handed guns as wire boxes (yellow, green = hand in
            // the zone, cyan = held). Not saved.
            { "Show grip zones", RowKind::Toggle, nullptr, &bmvr::g_DebugGripZones, nullptr, 0, 0, 0, nullptr },
            // What the gun / crowbar wall check traces each frame, as wire boxes on top of everything:
            // green = clear, red = touching (orange box = where it stopped, line = surface normal),
            // magenta = starts inside a surface, cyan = the pose as drawn (lowered / held), white = the
            // tracked gun hand, yellow = the hand held on this side of a wall, blue line = the arm (chest to hand). "Capture debug frame"
            // also writes them to VR/capture-*-state.txt and bmvr_log. Not saved.
            { "Show collision shapes", RowKind::Toggle, nullptr, &bmvr::g_DebugCollisionShapes, nullptr, 0, 0, 0, nullptr },
            // Every wall-check box (gun / crowbar parts, the fist, the hand boxes) x this, thickness
            // only (the parts keep their length). User 2026-12-04: try sizes. Not saved.
            { "Collision box scale", RowKind::Number, nullptr, nullptr, &bmvr::g_CollisionScale, 0.1f, 0.1f, 2.f, "%.1fx" },
            { "CHEATS", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "sv_cheats", RowKind::Toggle, "cvar:sv_cheats", &g_EngSvCheats, nullptr, 0, 0, 0, nullptr },
            // Turning one on also sets sv_cheats 1.
            { "God mode", RowKind::Toggle, "cmd:god", &g_DevGod, nullptr, 0, 0, 0, nullptr },
            { "No clip", RowKind::Toggle, "cmd:noclip", &g_DevNoclip, nullptr, 0, 0, 0, nullptr },
            { "No target", RowKind::Toggle, "cmd:notarget", &g_DevNotarget, nullptr, 0, 0, 0, nullptr },
            // The game's own sv_infinite_ammo (a cheat cvar: turning it on also sets sv_cheats 1).
            { "Infinite ammo", RowKind::Toggle, "cvar:sv_infinite_ammo", &g_EngInfiniteAmmo, nullptr, 0, 0, 0, nullptr },
            // sv_cheats 1 + impulse 101: all weapons and ammo (applied when the game runs again).
            { "All weapons", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "impulse101" },
            { "ENGINE CVARS", RowKind::Section, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "r_occlusion", RowKind::Toggle, "cvar:r_occlusion", &g_EngOcclusion, nullptr, 0, 0, 0, nullptr },
            // Black Mesa's GPU-query occlusion (engine/occlusionproxy draws + query readback, per eye).
            { "r_occlusion_tracker_enabled", RowKind::Toggle, "cvar:r_occlusion_tracker_enabled", &g_EngOccTracker, nullptr, 0, 0, 0, nullptr },
            { "r_occlusion_tracker_shadowdepthview_enabled", RowKind::Toggle, "cvar:r_occlusion_tracker_shadowdepthview_enabled", &g_EngOccTrackerShadow, nullptr, 0, 0, 0, nullptr },
            { "r_dopixelvisibility", RowKind::Toggle, "cvar:r_dopixelvisibility", &g_EngPixelVis, nullptr, 0, 0, 0, nullptr },
            { "r_3dsky", RowKind::Toggle, "cvar:r_3dsky", &g_Eng3dSky, nullptr, 0, 0, 0, nullptr },
            { "rope_smooth_minwidth", RowKind::Number, "cvar:rope_smooth_minwidth", nullptr, &g_EngRopeMinWidth, 0.1f, 0.f, 3.f, "%.1f" },
            { "LEVERS, DOORS", RowKind::SubTab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "LADDERS", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Ladder distance follows arms", RowKind::Toggle, "LadderBodyFollowsArms", &bmvr::g_LadderBodyFollowsArms, nullptr, 0, 0, 0, nullptr },
            { "Centre on the ladder", RowKind::Toggle, "LadderCentreHead", &bmvr::g_LadderCentreHead, nullptr, 0, 0, 0, nullptr },
            { "Hand wraps the rung", RowKind::Toggle, "LadderHandWrap", &bmvr::g_LadderHandWrap, nullptr, 0, 0, 0, nullptr },
            { "Hand distance from rung", RowKind::Number, "LadderHandBack", nullptr, &bmvr::g_LadderHandBack, 0.5f, 0.f, 10.f, "%.1f" },
            // Per ladder model, for the last rung held (VR::SyncLadderGripRows).
            { "LADDER GRIP TUNING (SAVED PER LADDER MODEL)", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Grip out (toward you)", RowKind::Number, nullptr, nullptr, &bmvr::g_LadderTuneOutCm, 0.5f, -10.f, 10.f, "%+.1f cm" },
            { "Grip up", RowKind::Number, nullptr, nullptr, &bmvr::g_LadderTuneUpCm, 0.5f, -10.f, 10.f, "%+.1f cm" },
            { "Grip curl", RowKind::Number, nullptr, nullptr, &bmvr::g_LadderTuneCurl, 0.05f, 0.f, 1.f, "%.2f" },
            // Per lever handle model, for the last lever held (VR::SyncLeverGripRows).
            { "LEVER GRIP TUNING (SAVED PER LEVER MODEL)", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Position on the handle (moves with it through the throw, same on every lever of a model);
            // turn round the handle; knuckle line off the handle's line.
            // The line the hand slides round (handle frame, turns with the throw); "Show collision
            // shapes" draws it (green) + the door's pivot axis (magenta) while a lever is held.
            { "Lever bar line toward the handle's end", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneBarOutCm, 0.25f, -15.f, 15.f, "%+.2f cm" },
            { "Lever bar line across the handle", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneBarAcrossCm, 0.25f, -15.f, 15.f, "%+.2f cm" },
            // Its direction, for handles whose grip bar is not parallel to the pivot (breakers, user 2026-12-08).
            { "Lever bar line tilt toward the handle's end", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneBarTiltDeg, 2.5f, -90.f, 90.f, "%+.1f\xB0" },
            { "Lever bar line turn across the handle", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneBarTurnDeg, 2.5f, -90.f, 90.f, "%+.1f\xB0" },
            { "Lever fist toward its knuckles", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneOutCm, 0.5f, -15.f, 15.f, "%+.1f cm" },
            { "Lever fist toward the wrist", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneTowardCm, 0.5f, -15.f, 15.f, "%+.1f cm" },
            { "Lever grip sideways along the bar", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneAlongCm, 0.5f, -15.f, 15.f, "%+.1f cm" },
            { "Lever grip turn round handle", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneRollDeg, 5.f, -180.f, 180.f, "%+.0f\xB0" },
            { "Lever grip tilt off handle line", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneTiltDeg, 5.f, -90.f, 90.f, "%+.0f\xB0" },
            { "Lever grip fingers curl", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneCurl, 0.05f, 0.f, 1.f, "%.2f" },
            { "Lever grip thumb curl", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneThumbCurl, 0.05f, 0.f, 1.f, "%.2f" },
            { "Lever grip thumb in/out", RowKind::Number, nullptr, nullptr, &bmvr::g_LeverTuneThumbSwingDeg, 5.f, -60.f, 60.f, "%+.0f\xB0" },
            { "TRAMS", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // The orange rail trams' speed lever (vr_tram.cpp). Developer row.
            { "Trams hold you on slopes", RowKind::Toggle, "TramHoldRider", &bmvr::g_TramHoldRider, nullptr, 0, 0, 0, nullptr },
            { "Trams reverse smoothly in bends", RowKind::Toggle, "TramEaseTurn", &bmvr::g_TramEaseTurn, nullptr, 0, 0, 0, nullptr },
            { "Tram lever by hand", RowKind::Toggle, "PhysicalTramLever", &bmvr::g_PhysicalTramLever, nullptr, 0, 0, 0, nullptr },
            { "XEN LEVERS", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Xen lever: length", RowKind::Number, "XenLeverLength", nullptr, &bmvr::g_XenLeverLength, 0.05f, 1.00f, 1.80f, "%.2fx" },
            { "Xen lever: bump speed", RowKind::Number, "XenLeverBump", nullptr, &bmvr::g_XenLeverBumpCmS, 5.f, 5.f, 200.f, "%.0f cm/s" },
            { "Xen lever: grip works too", RowKind::Toggle, "XenLeverGrab", &bmvr::g_XenLeverGrab, nullptr, 0, 0, 0, nullptr },
            { "Xen lever: tips over after", RowKind::Number, "XenLeverTipCm", nullptr, &bmvr::g_XenLeverTipCm, 1.f, 5.f, 60.f, "%.0f cm" },
            // One set for every valve wheel, saved (user 2026-12-08: the bm_c1a1c and
            // bm_c1a2c wheels were off by the same amount).
            { "VALVE GRIP TUNING (ALL WHEELS)", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Valve grip out from the hub", RowKind::Number, "ValveTuneRimOutCm", nullptr, &bmvr::g_ValveTuneRimOutCm, 0.5f, -10.f, 10.f, "%+.1f cm" },
            { "Valve grip toward you", RowKind::Number, "ValveTuneTowardCm", nullptr, &bmvr::g_ValveTuneTowardCm, 0.5f, -10.f, 10.f, "%+.1f cm" },
            { "Valve fist toward its knuckles", RowKind::Number, "ValveTuneKnucklesCm", nullptr, &bmvr::g_ValveTuneKnucklesCm, 0.5f, -15.f, 15.f, "%+.1f cm" },
            { "Valve fist toward the wrist", RowKind::Number, "ValveTuneWristCm", nullptr, &bmvr::g_ValveTuneWristCm, 0.5f, -15.f, 15.f, "%+.1f cm" },
            { "Valve grip turn round the rim", RowKind::Number, "ValveTuneRollDeg", nullptr, &bmvr::g_ValveTuneRollDeg, 5.f, -180.f, 180.f, "%+.0f\xB0" },
            { "Valve grip tilt off the rim", RowKind::Number, "ValveTuneTiltDeg", nullptr, &bmvr::g_ValveTuneTiltDeg, 5.f, -90.f, 90.f, "%+.0f\xB0" },
            { "Valve grip fingers curl", RowKind::Number, "ValveTuneCurl", nullptr, &bmvr::g_ValveTuneCurl, 0.05f, 0.f, 1.f, "%.2f" },
            { "Valve grip thumb curl", RowKind::Number, "ValveTuneThumbCurl", nullptr, &bmvr::g_ValveTuneThumbCurl, 0.05f, 0.f, 1.f, "%.2f" },
            { "Valve grip thumb in/out", RowKind::Number, "ValveTuneThumbSwingDeg", nullptr, &bmvr::g_ValveTuneThumbSwingDeg, 5.f, -60.f, 60.f, "%+.0f\xB0" },
            // Physical doors tuning (developer rows, user 2026-12-18: the gun pushed weaker than hands / body).
            { "DOORS", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Door push: hand strength", RowKind::Number, "DoorPushHand", nullptr, &bmvr::g_DoorPushHand, 0.1f, 0.f, 3.f, "%.1fx" },
            { "Door push: hand / gun bump", RowKind::Number, "DoorHandSmash", nullptr, &bmvr::g_DoorHandSmash, 0.25f, 0.f, 4.f, "%.2fx" },
            { "Door push: gun strength", RowKind::Number, "DoorPushGun", nullptr, &bmvr::g_DoorPushGun, 0.1f, 0.f, 3.f, "%.1fx" },
            { "Door push: body strength", RowKind::Number, "DoorPushBody", nullptr, &bmvr::g_DoorPushBody, 0.1f, 1.f, 3.f, "%.1fx" },
            { "Door push: gun gap", RowKind::Number, "DoorPushGapHu", nullptr, &bmvr::g_DoorPushGapHu, 0.5f, 0.f, 8.f, "%.1f u" },
            { "Door push: body distance", RowKind::Number, "DoorBodyGapHu", nullptr, &bmvr::g_DoorBodyGapHu, 1.f, 16.f, 40.f, "%.0f u" },
            { "Door handle: let-go speed", RowKind::Number, "DoorThrow", nullptr, &bmvr::g_DoorThrow, 0.25f, 0.f, 4.f, "%.2fx" },
            { "Push bar: smash strength", RowKind::Number, "DoorBarKick", nullptr, &bmvr::g_DoorBarKick, 0.25f, 0.f, 4.f, "%.2fx" },
            { "Door swing: slowdown", RowKind::Number, "DoorFriction", nullptr, &bmvr::g_DoorFriction, 0.2f, 0.f, 8.f, "%.1f /s" },
            { "Door swing: drag", RowKind::Number, "DoorDrag", nullptr, &bmvr::g_DoorDrag, 5.f, 0.f, 120.f, "%.0f deg/s\xB2" },
            { "Door swing: top speed", RowKind::Number, "DoorMaxSpeed", nullptr, &bmvr::g_DoorMaxSpeed, 30.f, 30.f, 720.f, "%.0f deg/s" },
            { "BUTTONS, ITEMS", RowKind::SubTab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "BUTTON FINGER", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Pointing finger pose (developer rows, user 2026-12-11: tune it in the headset).
            { "Button finger: straighten", RowKind::Number, "ButtonFingerStraight", nullptr, &bmvr::g_ButtonFingerStraight, 0.05f, 0.f, 1.5f, "%.2f" },
            { "Button finger base: bend", RowKind::Number, "ButtonFingerBaseBend", nullptr, &bmvr::g_ButtonFingerRot[0][0], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Button finger base: side", RowKind::Number, "ButtonFingerBaseSide", nullptr, &bmvr::g_ButtonFingerRot[0][1], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Button finger base: twist", RowKind::Number, "ButtonFingerBaseTwist", nullptr, &bmvr::g_ButtonFingerRot[0][2], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Button finger middle: bend", RowKind::Number, "ButtonFingerMidBend", nullptr, &bmvr::g_ButtonFingerRot[1][0], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Button finger middle: side", RowKind::Number, "ButtonFingerMidSide", nullptr, &bmvr::g_ButtonFingerRot[1][1], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Button finger middle: twist", RowKind::Number, "ButtonFingerMidTwist", nullptr, &bmvr::g_ButtonFingerRot[1][2], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Button finger tip: bend", RowKind::Number, "ButtonFingerTipBend", nullptr, &bmvr::g_ButtonFingerRot[2][0], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Button finger tip: side", RowKind::Number, "ButtonFingerTipSide", nullptr, &bmvr::g_ButtonFingerRot[2][1], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Button finger tip: twist", RowKind::Number, "ButtonFingerTipTwist", nullptr, &bmvr::g_ButtonFingerRot[2][2], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Button finger: thumb curl", RowKind::Number, "ButtonThumbCurl", nullptr, &bmvr::g_ButtonThumbCurl, 0.05f, 0.f, 1.f, "%.2f" },
            // How far the fingertip goes into a small button's (invisible) Use box before it presses; -3 = just
            // before it, as before the hands passed those boxes (2026-12-18).
            { "Button finger: press depth", RowKind::Number, "ButtonPressDepth", nullptr, &bmvr::g_ButtonPressDepthCm, 0.5f, -3.f, 20.f, "%.1f cm" },
            { "CHARGER HAND", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Flat hand on chargers and big buttons (developer rows, 2026-12-13). Big buttons: a flat-hand slam on the
            // drawn button only (big red console buttons, fire boxes after the glass; 2026-12-21), at this hand speed.
            { "Charger hand: straighten", RowKind::Number, "ButtonFlatStraight", nullptr, &bmvr::g_ButtonFlatStraight, 0.05f, 0.f, 1.5f, "%.2f" },
            { "Charger hand: finger bend", RowKind::Number, "ButtonFlatBend", nullptr, &bmvr::g_ButtonFlatBendDeg, 2.f, -45.f, 90.f, "%.0f\xB0" },
            { "Charger hand: finger spread", RowKind::Number, "ButtonFlatSpread", nullptr, &bmvr::g_ButtonFlatSpreadDeg, 1.f, -20.f, 20.f, "%.0f\xB0" },
            { "Charger hand: thumb curl", RowKind::Number, "ButtonFlatThumbCurl", nullptr, &bmvr::g_ButtonFlatThumbCurl, 0.05f, 0.f, 1.f, "%.2f" },
            { "Charger hand: thumb in", RowKind::Number, "ButtonFlatThumbSwing", nullptr, &bmvr::g_ButtonFlatThumbSwingDeg, 2.f, -60.f, 60.f, "%.0f\xB0" },
            { "Charger palm: forward", RowKind::Number, "ButtonPalmFwd", nullptr, &bmvr::g_ButtonPalmFwdCm, 0.5f, -15.f, 15.f, "%.1f cm" },
            { "Charger palm: right", RowKind::Number, "ButtonPalmSide", nullptr, &bmvr::g_ButtonPalmSideCm, 0.5f, -15.f, 15.f, "%.1f cm" },
            { "Charger palm: up", RowKind::Number, "ButtonPalmUp", nullptr, &bmvr::g_ButtonPalmUpCm, 0.5f, -15.f, 15.f, "%.1f cm" },
            { "Charger palm: size", RowKind::Number, "ButtonPalmRadius", nullptr, &bmvr::g_ButtonPalmRadiusCm, 0.5f, 0.5f, 15.f, "%.1f cm" },
            { "THROWN AND HELD PROPS", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Carried prop throws (developer A/B rows, user 2026-12-15).
            { "Throw speed by prop weight", RowKind::Toggle, "ThrowByWeight", &bmvr::g_ThrowByWeight, nullptr, 0, 0, 0, nullptr },
            { "Thrown supply crates break", RowKind::Toggle, "ThrowBreaksCrates", &bmvr::g_ThrowBreaksCrates, nullptr, 0, 0, 0, nullptr },
            { "Thrown crate damage scale", RowKind::Number, "ThrowCrateEnergyScale", nullptr, &bmvr::g_ThrowCrateEnergyScale, 0.25f, 0.f, 5.f, "%.2f" },
            { "Held crate damage scale", RowKind::Number, "CarryCrateEnergyScale", nullptr, &bmvr::g_CarryCrateEnergyScale, 0.25f, 0.f, 5.f, "%.2f" },
            { "Crate throw: skip instant contact", RowKind::Toggle, "CrateRearmFirstImpact", &bmvr::g_CrateRearmFirstImpact, nullptr, 0, 0, 0, nullptr },
            { "Hand closes round held props", RowKind::Toggle, "CarryFitHands", &bmvr::g_CarryFitHands, nullptr, 0, 0, 0, nullptr },
            // A let-go prop falls out of the hand (user 2026-12-20: a dropped flare floated in it).
            { "Let-go prop passes the hands", RowKind::Toggle, "LetGoPassesHands", &bmvr::g_LetGoPassesHands, nullptr, 0, 0, 0, nullptr },
            { "GRENADES", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Throw at hand speed", RowKind::Toggle, "VrHandThrow", &bmvr::g_VrHandThrow, nullptr, 0, 0, 0, nullptr },
            { "Throw strength", RowKind::Number, "ThrowScale", nullptr, &bmvr::g_ThrowScale, 0.25f, 1.f, 8.f, "%.2f" },
            { "Throw from whole stroke (test)", RowKind::Toggle, "ThrowStroke", &bmvr::g_ThrowStroke, nullptr, 0, 0, 0, nullptr },
            // User 2026-12-23: the snark looks alive in the hand without moving the hand
            // (hooks.cpp GrenadeHoldCorrection, wrist anchor from the frozen idle).
            { "Snark squirms in the hand", RowKind::Toggle, "SnarkIdleAlive", &bmvr::g_SnarkIdleAlive, nullptr, 0, 0, 0, nullptr },
            // Flare in the fist while carried (vr_carry.cpp; size, axis tilt, grip point, offsets in units).
            { "FLARE IN HAND", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Flare in hand: size", RowKind::Number, "CarryFlareScale", nullptr, &bmvr::g_CarryFlareScale, 0.05f, 0.30f, 1.50f, "%.2fx" },
            { "Flare in hand: tilt", RowKind::Number, "CarryFlareTilt", nullptr, &bmvr::g_CarryFlareTilt, 5.00f, -30.00f, 90.00f, "%.0f\xB0" },
            { "Flare in hand: tilt sideways", RowKind::Number, "CarryFlareSideTilt", nullptr, &bmvr::g_CarryFlareSideTilt, 5.00f, -90.00f, 90.00f, "%.0f\xB0" },
            { "Flare in hand: grip point", RowKind::Number, "CarryFlareGrip", nullptr, &bmvr::g_CarryFlareGrip, 0.50f, -6.00f, 6.00f, "%.1f" },
            { "Flare in hand: forward", RowKind::Number, "CarryFlareForward", nullptr, &bmvr::g_CarryFlareForward, 0.50f, -6.00f, 6.00f, "%.1f" },
            { "Flare in hand: up", RowKind::Number, "CarryFlareUp", nullptr, &bmvr::g_CarryFlareUp, 0.50f, -6.00f, 6.00f, "%.1f" },
            { "Flare in hand: left (mirrored in right)", RowKind::Number, "CarryFlareLeft", nullptr, &bmvr::g_CarryFlareLeft, 0.50f, -6.00f, 6.00f, "%.1f" },
            { "Flare in hand: fingers curl", RowKind::Number, "CarryFlareFingerCurl", nullptr, &bmvr::g_CarryFlareFingerCurl, 0.05f, -0.5f, 1.f, "%.2f" },
            { "Flare in hand: index finger curl", RowKind::Number, "CarryFlareIndexCurl", nullptr, &bmvr::g_CarryFlareIndexCurl, 0.05f, -0.5f, 1.f, "%.2f" },
            { "Flare in hand: thumb curl", RowKind::Number, "CarryFlareThumbCurl", nullptr, &bmvr::g_CarryFlareThumbCurl, 0.05f, -0.5f, 1.f, "%.2f" },
            { "Flare in hand: thumb in/out", RowKind::Number, "CarryFlareThumbSwing", nullptr, &bmvr::g_CarryFlareThumbSwing, 5.f, -60.f, 60.f, "%+.0f\xB0" },
            { "GUNS", RowKind::SubTab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "GUN FEEL TUNING", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Recoil strength", RowKind::Number, "VrRecoilScale", nullptr, &bmvr::g_VrRecoilScale, 0.05f, 0.25f, 3.f, "%.2f" },
            // Kick with the second hand on the gun, as a share of one-handed (pistols x5/3, capped at 1).
            { "Recoil with two hands", RowKind::Number, "VrRecoilTwoHand", nullptr, &bmvr::g_VrRecoilTwoHand, 0.05f, 0.f, 1.f, "%.2f" },
            // Rapid-fire climb (VR::UpdateVrRecoil): grows with heat (shots, cooling ~4/s).
            { "Rapid-fire climb, one hand", RowKind::Number, "RecoilClimb", nullptr, &bmvr::g_RecoilClimb, 0.05f, 0.f, 3.f, "%.2f\xB0" },
            { "Rapid-fire climb, two hands", RowKind::Number, "RecoilClimbTwoHand", nullptr, &bmvr::g_RecoilClimbTwoHand, 0.05f, 0.f, 3.f, "%.2f\xB0" },
            { "Rapid-fire climb: shots to full", RowKind::Number, "RecoilClimbShots", nullptr, &bmvr::g_RecoilClimbShots, 1.f, 2.f, 20.f, "%.0f" },
            { "Rapid-fire sideways wander", RowKind::Number, "RecoilClimbWander", nullptr, &bmvr::g_RecoilClimbWander, 0.05f, 0.f, 3.f, "%.2f\xB0" },
            // Bullet spread (issue #31): the player's primary fire (not the shotgun, not the glock
            // alt-fire) as a share of the game's cone, by gun class and hands on the gun. 1 = game.
            { "Spread: long gun, one hand", RowKind::Number, "VrSpreadOneHand", nullptr, &bmvr::g_VrSpreadOneHand, 0.1f, 0.f, 2.f, "%.1fx" },
            { "Spread: long gun, two hands", RowKind::Number, "VrSpreadTwoHand", nullptr, &bmvr::g_VrSpreadTwoHand, 0.1f, 0.f, 2.f, "%.1fx" },
            { "Spread: pistol, one hand", RowKind::Number, "VrSpreadPistolOneHand", nullptr, &bmvr::g_VrSpreadPistolOneHand, 0.1f, 0.f, 2.f, "%.1fx" },
            { "Spread: pistol, two hands", RowKind::Number, "VrSpreadPistolTwoHand", nullptr, &bmvr::g_VrSpreadPistolTwoHand, 0.1f, 0.f, 2.f, "%.1fx" },
            // Gun weight (user 2026-12-11, "loose" guns): the gun's turn follows the hands through
            // a spring (VR::ApplyGunWeight). 0 = off; the rows under it need it on. Recoil goes
            // through the spring while it is on (fixed kick only with weight off).
            { "Gun weight", RowKind::Number, "GunWeight", nullptr, &bmvr::g_GunWeight, 0.1f, 0.f, 2.f, "%.1f" },
            { "Gun weight: two hands steadier", RowKind::Number, "GunWeightTwoHand", nullptr, &bmvr::g_GunWeightTwoHand, 0.25f, 1.f, 4.f, "%.2fx" },
            { "Gun weight: fine aim stays crisp", RowKind::Toggle, "GunWeightCrisp", &bmvr::g_GunWeightCrisp, nullptr, 0, 0, 0, nullptr },
            { "Gun weight: one-hand droop", RowKind::Number, "GunWeightDroop", nullptr, &bmvr::g_GunWeightDroop, 0.5f, 0.f, 12.f, "%.1f\xB0" },
            { "Gun weight: heavy lift, dip on letting go", RowKind::Toggle, "GunWeightLift", &bmvr::g_GunWeightLift, nullptr, 0, 0, 0, nullptr },
            // Letting go of the support hand: the gun stays where two hands held it and
            // eases onto the gun hand's aim over the seconds below (user 2026-12-17).
            { "Gun weight: hold aim on letting go", RowKind::Toggle, "GunWeightReleaseHold", &bmvr::g_GunWeightReleaseHold, nullptr, 0, 0, 0, nullptr },
            { "Gun weight: ease onto gun hand", RowKind::Number, "GunWeightReleaseSec", nullptr, &bmvr::g_GunWeightReleaseSec, 0.25f, 0.25f, 8.f, "%.2f s" },
            // Slower way back down during a burst (user 2026-12-15), 1.00 = old.
            { "Recoil return speed in a burst", RowKind::Number, "RecoilReturn", nullptr, &bmvr::g_RecoilReturn, 0.05f, 0.1f, 1.f, "%.2fx" },
            // Developer: the rows above become that preset (config GunFeelLight/Standard/Heavy,
            // replaces the built-in values until removed; baked into code after tuning).
            { "Save values as Light", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "gunfeel_save0" },
            { "Save values as Standard", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "gunfeel_save1" },
            { "Save values as Heavy", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "gunfeel_save2" },
            // Live per-weapon pose, support hand + mag seat trim for the weapon in the hand (saved in
            // VR/viewmodel_offsets.txt by VR::SyncHeldWeaponAngleRows), on top of the built-in table.
            // Pose rows back since collapsible sections (user 2026-12-11), finer steps than the
            // old 2.5 deg rows; position rows = the numpad ox oy oz.
            { "HELD WEAPON TUNING (SAVED PER WEAPON)", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Pitch", RowKind::Number, nullptr, nullptr, &bmvr::g_VmTunePitch, 0.25f, -90.f, 90.f, "%+.2f\xB0" },
            { "Yaw", RowKind::Number, nullptr, nullptr, &bmvr::g_VmTuneYaw, 0.25f, -90.f, 90.f, "%+.2f\xB0" },
            { "Roll", RowKind::Number, nullptr, nullptr, &bmvr::g_VmTuneRoll, 0.25f, -90.f, 90.f, "%+.2f\xB0" },
            { "Position back (+) / forward", RowKind::Number, nullptr, nullptr, &bmvr::g_VmTuneOx, 0.1f, -20.f, 20.f, "%+.1f u" },
            { "Position left (+) / right", RowKind::Number, nullptr, nullptr, &bmvr::g_VmTuneOy, 0.1f, -20.f, 20.f, "%+.1f u" },
            { "Position down (+) / up", RowKind::Number, nullptr, nullptr, &bmvr::g_VmTuneOz, 0.1f, -20.f, 20.f, "%+.1f u" },
            { "Support hand (+ forward)", RowKind::Number, nullptr, nullptr, &bmvr::g_VmTuneSupportCm, 1.f, -20.f, 20.f, "%+.0f cm" },
            { "Mag seat distance", RowKind::Number, nullptr, nullptr, &bmvr::g_VmTuneSeatCm, 0.5f, 1.f, 30.f, "%.1f cm" },
            { "Mag seat angle (180 = any)", RowKind::Number, nullptr, nullptr, &bmvr::g_VmTuneSeatDeg, 5.f, 5.f, 180.f, "%.0f deg" },
            { "GUN TWEAKS (TESTING)", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Share of the walking speed a dropped / ejected magazine keeps (user 2026-12-20: it fell beside you while walking).
            { "Dropped magazine keeps walking speed", RowKind::Number, "DroppedMagWalkCarry", nullptr, &bmvr::g_DroppedMagWalkCarry, 0.25f, 0.f, 1.f, "%.2f" },
            // No game wait once the hands finished a reload (until the first shot; Physical weapons only).
            { "Fire right after a manual reload", RowKind::Toggle, "FastFireAfterReload", &bmvr::g_FastFireAfterReload, nullptr, 0, 0, 0, nullptr },
            // Off (default) = new pull after the pump (disconnector); on = held trigger fires as it closes.
            { "Shotgun: slam fire", RowKind::Toggle, "ShotgunSlamFire", &bmvr::g_ShotgunSlamFire, nullptr, 0, 0, 0, nullptr },
            // 0.25 s refire, one hit per swing, the game's crowbar wait cut.
            { "Crowbar: quicker second hit", RowKind::Toggle, "CrowbarFastRefire", &bmvr::g_CrowbarFastRefire, nullptr, 0, 0, 0, nullptr },
            // User 2026-12-06: low ready = both hands down, muzzle diagonally down past the
            // off-side foot; raise quicker. Long guns only (pistols keep their pose). Not saved.
            { "GUN LOWERING AT WALLS", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Raise speed", RowKind::Number, nullptr, nullptr, &bmvr::g_GunRaisePerSec, 0.5f, 0.5f, 20.f, "%.1f /s" },
            { "Long guns: hands down", RowKind::Number, nullptr, nullptr, &bmvr::g_GunLowerDropCm, 2.f, 0.f, 50.f, "%.0f cm" },
            { "Long guns: muzzle down", RowKind::Number, nullptr, nullptr, &bmvr::g_GunLowerDownDeg, 5.f, 10.f, 85.f, "%.0f\xB0" },
            { "Long guns: muzzle to off side", RowKind::Number, nullptr, nullptr, &bmvr::g_GunLowerInDeg, 5.f, 0.f, 80.f, "%.0f\xB0" },
            { "TAU / GLUON GRIP", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // User 2026-12-06: tau/gluon two-handed felt smoothed. Off = support hand turns the gun (old,
            // default until headset-tested); saved.
            { "Tau/gluon: gun hand aims", RowKind::Toggle, "XenHandleGunHandAims", &bmvr::g_XenHandleGunHandAims, nullptr, 0, 0, 0, nullptr },
            // User 2026-12-19: both controllers' rotations turn the gun, as a rigid handle held in two
            // hands (no short lever). Overrides "gun hand aims"; share = support hand's weight.
            { "Tau/gluon: hold like one rigid object", RowKind::Toggle, "XenHandleRigid", &bmvr::g_XenHandleRigid, nullptr, 0, 0, 0, nullptr },
            // With it on: 0 = the support hand does nothing, 1 = all its swing (= off).
            // Rigid hold: the support hand's weight in the blend (0.5 = both alike).
            { "Tau/gluon: support hand share", RowKind::Number, "XenHandleSupportShare", nullptr, &bmvr::g_XenHandleSupportShare, 0.1f, 0.f, 1.f, "%.1f" },
            { "AIM, HUD", RowKind::SubTab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "RED DOT AND LASER", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Red dot size", RowKind::Number, "VrCrosshairScale", nullptr, &bmvr::g_VrCrosshairScale, 0.05f, 0.2f, 3.f, "%.2f" },
            // Developer rows (2026-12-21, on by default): the red dot as the RPG dot's glow sprite in the world
            // (water reflections, bloom) vs the flat disc over the eye image; glow size = share of the RPG dot's at red dot size 0.7.
            { "Red dot as world glow", RowKind::Toggle, "VrAimDotWorld", &bmvr::g_VrAimDotWorld, nullptr, 0, 0, 0, nullptr },
            { "Red dot glow strength", RowKind::Number, "VrAimDotWorldGlow", nullptr, &bmvr::g_VrAimDotWorldGlow, 0.05f, 0.f, 2.f, "%.2f" },
            { "Red dot solid centre", RowKind::Toggle, "VrAimDotWorldSolid", &bmvr::g_VrAimDotWorldSolid, nullptr, 0, 0, 0, nullptr },
            { "Red dot daylight contrast", RowKind::Number, "VrAimDotWorldContrast", nullptr, &bmvr::g_VrAimDotWorldContrast, 0.05f, 0.f, 1.f, "%.2f" },
            { "Red dot glow size", RowKind::Number, "VrAimDotWorldGlowSize", nullptr, &bmvr::g_VrAimDotWorldGlowSize, 0.01f, 0.05f, 1.f, "%.2f" },
            { "Laser width", RowKind::Number, "VrLaserWidth", nullptr, &bmvr::g_VrLaserWidth, 0.01f, 0.01f, 0.3f, "%.2f" },
            // Developer rows (2026-12-23, on by default): the beam in the world, with hazy air and dust (vr_world_beam.h).
            { "Laser beam as world glow", RowKind::Toggle, "VrBeamWorld", &bmvr::g_VrBeamWorld, nullptr, 0, 0, 0, nullptr },
            { "Laser under water", RowKind::Number, "VrLaserUnderWater", nullptr, &bmvr::g_VrLaserUnderWater, 0.05f, 0.f, 1.f, "%.2f" },
            { "Laser fades in fog", RowKind::Toggle, "VrLaserFog", &bmvr::g_VrLaserFog, nullptr, 0, 0, 0, nullptr },
            { "Laser beam brightness", RowKind::Number, "VrBeamWorldCore", nullptr, &bmvr::g_VrBeamWorldCore, 0.01f, 0.f, 1.f, "%.2f" },
            { "Laser beam glow", RowKind::Number, "VrBeamWorldGlow", nullptr, &bmvr::g_VrBeamWorldGlow, 0.05f, 0.f, 2.f, "%.2f" },
            { "Laser beam glow size", RowKind::Number, "VrBeamWorldGlowSize", nullptr, &bmvr::g_VrBeamWorldGlowSize, 0.5f, 2.f, 30.f, "%.1fx" },
            { "Laser beam haze", RowKind::Number, "VrBeamWorldHaze", nullptr, &bmvr::g_VrBeamWorldHaze, 0.05f, 0.f, 1.f, "%.2f" },
            { "Laser beam haze patch size", RowKind::Number, "VrBeamWorldHazeCm", nullptr, &bmvr::g_VrBeamWorldHazeCm, 5.f, 10.f, 200.f, "%.0f cm" },
            { "Laser beam dust specks", RowKind::Number, "VrBeamWorldDust", nullptr, &bmvr::g_VrBeamWorldDust, 0.05f, 0.f, 2.f, "%.2f" },
            { "Laser beam speck size", RowKind::Number, "VrBeamWorldDustSize", nullptr, &bmvr::g_VrBeamWorldDustSize, 0.05f, 0.3f, 3.f, "%.2f" },
            { "Laser beam speck brightness", RowKind::Number, "VrBeamWorldDustLight", nullptr, &bmvr::g_VrBeamWorldDustLight, 0.05f, 0.f, 2.f, "%.2f" },
            { "Laser beam air speed", RowKind::Number, "VrBeamWorldDrift", nullptr, &bmvr::g_VrBeamWorldDrift, 0.05f, 0.f, 4.f, "%.2f" },
            { "CROSSBOW SCOPE", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Raise distance", RowKind::Number, "ScopeRaiseMeters", nullptr, &bmvr::g_ScopeRaiseMeters, 0.02f, 0.1f, 0.6f, "%.2f m" },
            { "Zoom smoothing", RowKind::Number, "ScopeGunSmoothSec", nullptr, &bmvr::g_ScopeGunSmoothSec, 0.02f, 0.f, 0.5f, "%.2f s" },
            { "Scope: motion smoothing", RowKind::Choice, "ScopeMotionSmoothing", nullptr, &bmvr::g_ScopeMotionSmoothing, 1.f, 0.f, 2.f, "Off|Scoped|In hand" },
            { "Scope: smoothing strength", RowKind::Number, "ScopeMotionSmoothingStrength", nullptr, &bmvr::g_ScopeMotionSmoothingStrength, 0.1f, 0.f, 1.f, "%.1f" },
            { "Scope picture", RowKind::Choice, "ScopePip", nullptr, &bmvr::g_ScopePip, 1.f, 0.f, 2.f, "Off|Near the eye|Always" },
            { "Scope picture: fade starts at", RowKind::Number, "ScopePipStartCm", nullptr, &bmvr::g_ScopePipStartCm, 2.f, 10.f, 100.f, "%.0f cm" },
            { "Scope picture: fade length", RowKind::Number, "ScopePipFadeCm", nullptr, &bmvr::g_ScopePipFadeCm, 2.f, 2.f, 80.f, "%.0f cm" },
            { "Scope picture: field of view", RowKind::Number, "ScopePipFov", nullptr, &bmvr::g_ScopePipFov, 1.f, 2.f, 60.f, "%.0f\xB0" },
            { "Scope picture: every Nth frame", RowKind::Number, "ScopePipEvery", nullptr, &bmvr::g_ScopePipEvery, 1.f, 1.f, 4.f, "%.0f" },
            { "Scope picture: shading rate", RowKind::Choice, "ScopePipCoarse", nullptr, &bmvr::g_ScopePipCoarse, 1.f, 0.f, 2.f, "Full|2x2|4x4" },
            { "Scope picture: MSAA", RowKind::Toggle, "ScopePipMsaa", &bmvr::g_ScopePipMsaa, nullptr, 0, 0, 0, nullptr },
            { "Scope picture: on the lens", RowKind::Toggle, "ScopePipLens", &bmvr::g_ScopePipLens, nullptr, 0, 0, 0, nullptr },
            { "Scope picture: dark off-axis", RowKind::Number, "ScopePipEyebox", nullptr, &bmvr::g_ScopePipEyebox, 0.25f, 0.f, 1.f, "%.2f" },
            { "Scope picture: edge distortion", RowKind::Number, "ScopePipBulge", nullptr, &bmvr::g_ScopePipBulge, 0.1f, 0.f, 0.6f, "%.1f" },
            { "Scope picture: crosshair", RowKind::Toggle, "ScopePipReticle", &bmvr::g_ScopePipReticle, nullptr, 0, 0, 0, nullptr },
            { "HEALTH HUD PLACEMENT", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Up from the hand", RowKind::Number, "HandHudUp", nullptr, &bmvr::g_HandHudUp, 0.25f, -4.f, 8.f, "%+.2f" },
            { "Forward (- = to the wrist)", RowKind::Number, "HandHudForward", nullptr, &bmvr::g_HandHudForward, 0.25f, -8.f, 8.f, "%+.2f" },
            { "Sideways (+ = left)", RowKind::Number, "HandHudSide", nullptr, &bmvr::g_HandHudSide, 0.25f, -6.f, 6.f, "%+.2f" },
            { "Tilt", RowKind::Number, "HandHudTilt", nullptr, &bmvr::g_HandHudTilt, 2.f, -90.f, 90.f, "%+.0f\xB0" },
            { "Roll toward you", RowKind::Number, "HandHudRoll", nullptr, &bmvr::g_HandHudRoll, 2.f, -180.f, 180.f, "%+.0f\xB0" },
            // Ammo panel beside the gun hand, for the weapon in the hand (VR/ammo_hud.txt,
            // VR::SyncAmmoHudRows). User 2026-11-25: tune each weapon while playing;
            // ranges +25% (user 2026-11-25: some guns hit the limits).
            { "AMMO HUD (SAVED PER WEAPON)", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Ammo HUD forward (- = back)", RowKind::Number, nullptr, nullptr, &bmvr::g_AmmoHudForward, 0.25f, -10.f, 10.f, "%+.2f" },
            { "Ammo HUD sideways (+ = out)", RowKind::Number, nullptr, nullptr, &bmvr::g_AmmoHudSide, 0.25f, -7.5f, 7.5f, "%+.2f" },
            { "Ammo HUD up", RowKind::Number, nullptr, nullptr, &bmvr::g_AmmoHudUp, 0.25f, -7.5f, 7.5f, "%+.2f" },
            { "Ammo HUD tilt (top toward you)", RowKind::Number, nullptr, nullptr, &bmvr::g_AmmoHudTilt, 5.f, -115.f, 115.f, "%+.0f\xB0" },
            { "Ammo HUD turn (front toward you)", RowKind::Number, nullptr, nullptr, &bmvr::g_AmmoHudTurn, 5.f, -115.f, 115.f, "%+.0f\xB0" },
            { "Ammo HUD roll", RowKind::Number, nullptr, nullptr, &bmvr::g_AmmoHudRoll, 5.f, -225.f, 225.f, "%+.0f\xB0" },
            { "Ammo HUD size", RowKind::Number, nullptr, nullptr, &bmvr::g_AmmoHudSize, 0.25f, 0.4f, 7.5f, "%.2f" },
            // Where the health/HEV panel sits next to it with both hands on the gun
            // (user 2026-11-27), in the ammo panel's plane.
            { "Health HUD with two hands", RowKind::Choice, nullptr, nullptr, &bmvr::g_AmmoHudHealthSide, 1.f, 0.f, 3.f, "Above ammo|Left of ammo|Right of ammo|Below ammo" },
            { "Health HUD gap", RowKind::Number, nullptr, nullptr, &bmvr::g_AmmoHudHealthGap, 0.05f, -1.f, 2.f, "%+.2f" },
            // Main + pause menu panel tuning (user 2026-11-24: whole section dev-only).
            { "GAME MENUS", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Distance", RowKind::Number, "MenuForwardMeters", nullptr, &bmvr::g_MenuForwardMeters, 0.1f, 0.5f, 3.f, "%.1f m" },
            { "Size", RowKind::Number, "MenuWidthMeters", nullptr, &bmvr::g_MenuWidthMeters, 0.1f, 0.6f, 3.f, "%.1f m" },
            { "Height", RowKind::Number, "MenuHeightOffsetMeters", nullptr, &bmvr::g_MenuHeightOffsetMeters, 0.05f, -0.4f, 0.4f, "%+.2f m" },
            { "Pointer smoothing", RowKind::Number, "MenuCursorSmoothSec", nullptr, &bmvr::g_MenuCursorSmoothSec, 0.01f, 0.02f, 0.3f, "%.2f s" },
            // User 2026-12-08: main menu background map on its own bigger quad behind the
            // menu (new game UI). Saved: the panel is not up in the main menu.
            { "Main menu: background map size", RowKind::Choice, "MenuBackgroundSize", nullptr, &bmvr::g_MenuBackgroundSize, 1.f, 0.f, 3.f, "Off|1.5x|2x|3x" },
            // User 2026-12-08: the game's ~0.74 menu backdrop hid too much of the map.
            { "Main menu: backdrop opacity", RowKind::Number, "MenuBackdropOpacity", nullptr, &bmvr::g_MenuBackdropOpacity, 0.05f, 0.f, 1.f, "%.2f" },
            { "HANDS", RowKind::SubTab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "GLOVES", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Gloves are always built from the installed game's own first-person arms.
            { "Hand size", RowKind::Number, "VrHandsBlackMesaScale", nullptr, &bmvr::g_VrHandsBlackMesaScale, 0.05f, 0.4f, 1.5f, "%.2f" },
            { "Gun's own right hand", RowKind::Toggle, "VrGunRightHand", &bmvr::g_VrGunRightHand, nullptr, 0, 0, 0, nullptr },
            // User 2026-12-02: the glove overlay is shaded unlike the gun's own hands.
            { "Off hand drawn by the game", RowKind::Toggle, "VrEngineOffHand", &bmvr::g_EngineOffHand, nullptr, 0, 0, 0, nullptr },
            { "Hand roll (thumb up)", RowKind::Number, "VrHandsRollDeg", nullptr, &bmvr::g_VrHandsRollDeg, 5.f, -135.f, 135.f, "%+.0f\xB0" },
            // Satchel hands (user 2026-12-14: tune the bag hold and the detonator hand in the headset).
            // Bag: fist curl, top depth in the fist, then turn/roll/spin about the left controller and
            // in/up/side (hooks.cpp SatchelBagToLeftHand). Detonator: trim on top of the palm match.
            { "SATCHEL HANDS", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Bag hand: finger curl", RowKind::Number, "SatchelGripCurl", nullptr, &bmvr::g_SatchelGripCurl, 0.05f, 0.f, 1.f, "%.2f" },
            { "Bag: top into the fist", RowKind::Number, "SatchelBagDepth", nullptr, &bmvr::g_SatchelBagDepth, 0.5f, -5.f, 8.f, "%+.1f" },
            { "Bag: tip toward / away", RowKind::Number, "SatchelBagTurn", nullptr, &bmvr::g_SatchelBagTurn, 5.f, -180.f, 180.f, "%+.0f\xB0" },
            { "Bag: roll", RowKind::Number, "SatchelBagRoll", nullptr, &bmvr::g_SatchelBagRoll, 5.f, -180.f, 180.f, "%+.0f\xB0" },
            { "Bag: spin", RowKind::Number, "SatchelBagSpin", nullptr, &bmvr::g_SatchelBagSpin, 5.f, -180.f, 180.f, "%+.0f\xB0" },
            { "Bag: in (toward the fist)", RowKind::Number, "SatchelBagIn", nullptr, &bmvr::g_SatchelBagInCm, 0.5f, -30.f, 30.f, "%+.1f cm" },
            { "Bag: up", RowKind::Number, "SatchelBagUp", nullptr, &bmvr::g_SatchelBagUpCm, 0.5f, -30.f, 30.f, "%+.1f cm" },
            { "Bag: right", RowKind::Number, "SatchelBagSide", nullptr, &bmvr::g_SatchelBagSideCm, 0.5f, -30.f, 30.f, "%+.1f cm" },
            { "Bag hand: thumb curl (vs fingers)", RowKind::Number, "SatchelThumbCurl", nullptr, &bmvr::g_SatchelThumbCurl, 0.05f, -1.f, 1.f, "%+.2f" },
            { "Bag hand: thumb in/out", RowKind::Number, "SatchelThumbSwing", nullptr, &bmvr::g_SatchelThumbSwing, 5.f, -60.f, 60.f, "%+.0f\xB0" },
            { "Detonator hand: forward", RowKind::Number, "SatchelRadioFwd", nullptr, &bmvr::g_SatchelRadioFwdCm, 0.5f, -15.f, 15.f, "%+.1f cm" },
            { "Detonator hand: right", RowKind::Number, "SatchelRadioSide", nullptr, &bmvr::g_SatchelRadioSideCm, 0.5f, -15.f, 15.f, "%+.1f cm" },
            { "Detonator hand: up", RowKind::Number, "SatchelRadioUp", nullptr, &bmvr::g_SatchelRadioUpCm, 0.5f, -15.f, 15.f, "%+.1f cm" },
            // RPG rocket held through the left fist (user 2026-12-14: re-added to retune; rows were
            // removed 2026-11-24). Turn/roll/spin about the left controller's right/forward/up axes,
            // round the rocket's own centre; forward/up/right move the rocket (hooks.cpp, VrClipHandRpg).
            { "RPG ROCKET IN THE HAND", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Rocket hand: finger curl", RowKind::Number, "RpgFistCurl", nullptr, &bmvr::g_RpgFistCurl, 0.05f, 0.f, 1.f, "%.2f" },
            { "Rocket hand: thumb curl (vs fingers)", RowKind::Number, "RpgThumbCurl", nullptr, &bmvr::g_RpgThumbCurl, 0.05f, -1.f, 1.f, "%+.2f" },
            { "Rocket hand: thumb in/out", RowKind::Number, "RpgThumbSwing", nullptr, &bmvr::g_RpgThumbSwing, 5.f, -60.f, 60.f, "%+.0f\xB0" },
            { "Rocket: out of the palm", RowKind::Number, "RpgFistOut", nullptr, &bmvr::g_RpgFistOutCm, 0.5f, -5.f, 10.f, "%+.1f cm" },
            { "Rocket: tip toward / away", RowKind::Number, "RpgHandTurn", nullptr, &bmvr::g_RpgHandTurn, 5.f, -180.f, 180.f, "%+.0f\xB0" },
            { "Rocket: roll", RowKind::Number, "RpgHandRoll", nullptr, &bmvr::g_RpgHandRoll, 5.f, -180.f, 180.f, "%+.0f\xB0" },
            { "Rocket: spin", RowKind::Number, "RpgHandSpin", nullptr, &bmvr::g_RpgHandSpin, 5.f, -180.f, 180.f, "%+.0f\xB0" },
            { "Rocket: forward", RowKind::Number, "RpgHandFwd", nullptr, &bmvr::g_RpgHandFwdCm, 0.5f, -30.f, 30.f, "%+.1f cm" },
            { "Rocket: up", RowKind::Number, "RpgHandUp", nullptr, &bmvr::g_RpgHandUpCm, 0.5f, -30.f, 30.f, "%+.1f cm" },
            { "Rocket: right", RowKind::Number, "RpgHandSide", nullptr, &bmvr::g_RpgHandSideCm, 0.5f, -30.f, 30.f, "%+.1f cm" },
            // G-Man gesture (grip while he is in view); "Force gesture" shows it anywhere.
            // Middle finger rows = the push-button finger model (straighten, then per joint).
            { "G-MAN GESTURE TUNING", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Force gesture (tuning)", RowKind::Toggle, nullptr, &bmvr::g_VrGmanGestureForce, nullptr, 0, 0, 0, nullptr },
            { "Gesture finger: straighten", RowKind::Number, "VrGmanFingerStraighten", nullptr, &bmvr::g_VrGmanFingerStraight, 0.05f, 0.f, 1.5f, "%.2f" },
            { "Gesture finger base: bend", RowKind::Number, "VrGmanFingerBaseBend", nullptr, &bmvr::g_VrGmanFingerRot[0][0], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Gesture finger base: side", RowKind::Number, "VrGmanFingerBaseSide", nullptr, &bmvr::g_VrGmanFingerRot[0][1], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Gesture finger base: twist", RowKind::Number, "VrGmanFingerBaseTwist", nullptr, &bmvr::g_VrGmanFingerRot[0][2], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Gesture finger middle: bend", RowKind::Number, "VrGmanFingerMidBend", nullptr, &bmvr::g_VrGmanFingerRot[1][0], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Gesture finger middle: side", RowKind::Number, "VrGmanFingerMidSide", nullptr, &bmvr::g_VrGmanFingerRot[1][1], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Gesture finger middle: twist", RowKind::Number, "VrGmanFingerMidTwist", nullptr, &bmvr::g_VrGmanFingerRot[1][2], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Gesture finger tip: bend", RowKind::Number, "VrGmanFingerTipBend", nullptr, &bmvr::g_VrGmanFingerRot[2][0], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Gesture finger tip: side", RowKind::Number, "VrGmanFingerTipSide", nullptr, &bmvr::g_VrGmanFingerRot[2][1], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Gesture finger tip: twist", RowKind::Number, "VrGmanFingerTipTwist", nullptr, &bmvr::g_VrGmanFingerRot[2][2], 2.f, -90.f, 90.f, "%.0f\xB0" },
            { "Gesture fingers: fold", RowKind::Number, "VrGmanFoldCurl", nullptr, &bmvr::g_VrGmanFoldCurl, 0.05f, 0.f, 1.f, "%.2f" },
            { "Gesture thumb: curl", RowKind::Number, "VrGmanThumbCurl", nullptr, &bmvr::g_VrGmanThumbCurl, 0.05f, 0.f, 2.f, "%.2f" },
            { "Gesture thumb: across", RowKind::Number, "VrGmanThumbSwingDeg", nullptr, &bmvr::g_VrGmanThumbSwingDeg, 2.f, -45.f, 90.f, "%.0f\xB0" },
            { "EFFECTS", RowKind::SubTab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "LENS FLARES", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Fade out at angle", RowKind::Number, "FlareFadeAngle", nullptr, &bmvr::g_FlareFadeAngle, 5.f, 0.f, 90.f, "%.0f\xB0" },
            { "Strength on the light", RowKind::Number, "FlareLightScale", nullptr, &bmvr::g_FlareLightScale, 0.05f, 0.f, 1.f, "%.2f" },
            { "Large round haze", RowKind::Number, "FlareHazeScale", nullptr, &bmvr::g_FlareHazeScale, 0.05f, 0.f, 1.f, "%.2f" },
            { "Haze from size", RowKind::Number, "FlareHazeMinSize", nullptr, &bmvr::g_FlareHazeMinSize, 0.05f, 0.05f, 4.f, "%.2f" },
            { "Ghosts away from light", RowKind::Number, "FlareGhostScale", nullptr, &bmvr::g_FlareGhostScale, 0.05f, 0.f, 1.f, "%.2f" },
            { "Reset flare values", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "flare_default" },
            { "LIGHT GLOWS", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Glow smoothing", RowKind::Number, "GlowSmooth", nullptr, &bmvr::g_GlowSmooth, 0.05f, 0.f, 0.5f, "%.2f s" },
            { "Dark when hidden after", RowKind::Number, "GlowHideMs", nullptr, &bmvr::g_GlowHideMs, 10.f, 0.f, 500.f, "%.0f ms" },
            { "Reset glow values", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "glow_default" },
            // bmvr_* fixes and tests (on/off for A/B) by subject; rows without a key are
            // not saved: a restart brings back the defaults. No forced column break here
            // (user 2026-12-08: the tuning sections had grown the left column and with it
            // every tab): the tab splits at the heading that best halves it.
            { "GLOWS & FLARES", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // User 2026-12-23 (BetterVR 1.0.3's idea): sprites that swing when looking around.
            { "Smoke faces you", RowKind::Toggle, "SpriteFace", &bmvr::g_SpriteFace, nullptr, 0, 0, 0, nullptr },
            { "Smoke faces you from", RowKind::Number, "SpriteFaceFrom", nullptr, &bmvr::g_SpriteFaceFrom, 4.f, 4.f, 200.f, "%.0f u" },
            { "Light glows face", RowKind::Choice, "GlowFaceMode", nullptr, &bmvr::g_GlowFaceMode, 1.f, 0.f, 1.f, "Each eye|Between the eyes" },
            // User 2026-12-23: monitors flicker far more in the headset than on a desktop. 1 = the game's own.
            { "Monitor flicker", RowKind::Number, "ScreenFlicker", nullptr, &bmvr::g_ScreenFlicker, 0.1f, 0.f, 1.f, "%.1fx" },
            { "Glow queries per eye", RowKind::Toggle, nullptr, &bmvr::g_PixelVisPerEye, nullptr, 0, 0, 0, nullptr },
            { "Glow through objects fix", RowKind::Toggle, nullptr, &bmvr::g_GlowCountDepthFix, nullptr, 0, 0, 0, nullptr },
            { "Flares on each eye's axis", RowKind::Toggle, nullptr, &bmvr::g_FlareEyeAxis, nullptr, 0, 0, 0, nullptr },
            // Lens flare positions per eye into the log; switch on when a flare sits in the wrong place.
            { "Flare position log", RowKind::Toggle, nullptr, &bmvr::g_FlareLog, nullptr, 0, 0, 0, nullptr },
            { "GLASS & WATER", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // User 2026-11-30: Blue Shift tram glass doubled reflections (mirror the window per eye) and
            // slow (see-through = one more world render per eye; on = copy of the eye image instead).
            { "Glass reflection per eye", RowKind::Toggle, "GlassMirrorFix", &bmvr::g_GlassMirrorFix, nullptr, 0, 0, 0, nullptr },
            { "Glass see-through from eye (faster)", RowKind::Toggle, "GlassRefractFromEye", &bmvr::g_GlassRefractFromEye, nullptr, 0, 0, 0, nullptr },
            { "Limit refractions per eye", RowKind::Toggle, "RefractOncePerEye", &bmvr::g_RefractOncePerEye, nullptr, 0, 0, 0, nullptr },
            // Copies per eye the row above lets through (1 = once); more = glass behind glass refracts again.
            { "Refraction copies per eye", RowKind::Number, "RefractCopiesPerEye", nullptr, &bmvr::g_RefractCopiesPerEye, 18.f, 1.f, 20.f, "%.0f" },
            { "Sky water per eye", RowKind::Toggle, nullptr, &bmvr::g_SkyWaterPerEye, nullptr, 0, 0, 0, nullptr },
            { "Underwater world fix", RowKind::Toggle, nullptr, &bmvr::g_EyeUnderwaterWorld, nullptr, 0, 0, 0, nullptr },
            { "Particles after water", RowKind::Toggle, "ParticlesLast", &bmvr::g_ParticlesLast, nullptr, 0, 0, 0, nullptr },
            { "XEN FOG", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Xen ground fog off", RowKind::Toggle, nullptr, &bmvr::g_XenGlobalFogOff, nullptr, 0, 0, 0, nullptr },
            // User 2026-11-27: fog noise was looked up by view direction (at infinity in stereo).
            // Auto (user 2026-11-27): the lab floor needs World, far walls blotch with it.
            { "Xen fog noise", RowKind::Choice, "XenFogNoise", nullptr, &bmvr::g_XenFogNoiseMode, 1.f, 0.f, 3.f, "Stock|Centre eye|World|Auto" },
            { "Xen fog noise size", RowKind::Number, "XenFogNoiseSize", nullptr, &bmvr::g_XenFogNoiseSize, 32.f, 32.f, 2048.f, "%.0f u" },
            { "Xen fog: world noise up to", RowKind::Number, "XenFogWorldNear", nullptr, &bmvr::g_XenFogWorldNear, 50.f, 0.f, 4000.f, "%.0f u" },
            { "Xen fog: centre eye from", RowKind::Number, "XenFogWorldFar", nullptr, &bmvr::g_XenFogWorldFar, 100.f, 100.f, 8000.f, "%.0f u" },
            // Skips Black Mesa's Xen fog (Xog) draws by material: global = __gbxog0,
            // volumes = the local fog volumes. Draw hooks run while on.
            { "Hide Xen fog", RowKind::Choice, nullptr, nullptr, &bmvr::g_DebugHideXog, 1.f, 0.f, 3.f, "Off|Global|Volumes|Both" },
            { "GOD RAYS", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // User 2026-11-27: god rays changed with head pitch (mask depth along the view axis).
            { "God rays steady with head pitch", RowKind::Toggle, "GodRayRadialMask", &bmvr::g_GodRayRadialMask, nullptr, 0, 0, 0, nullptr },
            // User 2026-11-28: the blur's 64 taps read as stacked layers that tilt with head yaw.
            { "God rays smooth layers", RowKind::Toggle, nullptr, &bmvr::g_GodRayJitter, nullptr, 0, 0, 0, nullptr },
            // User 2026-12-15: the sun disc gets oval off-centre. Disc and glow/ray fade apart for A/B.
            // 2026-12-22: also the moon sprite (rocket launch) and the Xen suns' flares.
            { "Round suns and moons", RowKind::Toggle, "GodRayDiscWorld", &bmvr::g_GodRayDiscWorld, nullptr, 0, 0, 0, nullptr },
            { "God rays: level glow + ray fade", RowKind::Toggle, "GodRayFadeWorld", &bmvr::g_GodRayFadeWorld, nullptr, 0, 0, 0, nullptr },
            { "God rays samples (test)", RowKind::Choice, nullptr, nullptr, &bmvr::g_GodRaySamples, 1.f, 0.f, 3.f, "Game|32|16|128" },
            { "God rays blur size", RowKind::Choice, "GodRayBlurScale", nullptr, &bmvr::g_GodRayBlurScale, 1.f, 0.f, 2.f, "Full|Half|Quarter" },
            { "LIGHTS & FRAME", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Lights culled per eye", RowKind::Toggle, nullptr, &bmvr::g_LightCullEyeView, nullptr, 0, 0, 0, nullptr },
            { "Light shadows: once per frame", RowKind::Toggle, "ShadowsOncePerFrame", &bmvr::g_ShadowsOncePerFrame, nullptr, 0, 0, 0, nullptr },
            { "Post copies: swap, no copy", RowKind::Toggle, "PostCopySwap", &bmvr::g_PostCopySwap, nullptr, 0, 0, 0, nullptr },
            { "World model leak fix", RowKind::Toggle, "WorldModelFix", &bmvr::g_WorldModelFix, nullptr, 0, 0, 0, nullptr },
            // The game's terrain blend cvars, read live (user 2026-12-16). minimal_mode and
            // fast_normals are archived by the game and also set by its video menu; single_bump
            // reloads materials, the overrides (-1 = follow the video options) force a mat_reload
            // (minimal_mode_override mid-map broke the ground, 2026-11-30).
            { "TERRAIN BLEND (GAME CVARS)", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "r_4way_minimal_mode", RowKind::Choice, "cvar:r_4way_minimal_mode", nullptr, &g_Eng4WayMinimal, 1.f, 0.f, 2.f, "0: full|1: cheap G-buffer|2: cheap both" },
            { "r_4way_force_single_bump", RowKind::Choice, "cvar:r_4way_force_single_bump", nullptr, &g_Eng4WaySingleBump, 1.f, 0.f, 1.f, "0: off|1: on" },
            { "r_4way_use_fast_normals", RowKind::Choice, "cvar:r_4way_use_fast_normals", nullptr, &g_Eng4WayFastNormals, 1.f, 0.f, 1.f, "0: off|1: on" },
            { "r_4way_minimal_mode_override", RowKind::Choice, "cvar:r_4way_minimal_mode_override", nullptr, &g_Eng4WayMinimalOverride, 1.f, -1.f, 2.f, "-1: auto|0: full|1: cheap G-buffer|2: cheap both" },
            { "r_4way_use_fast_normals_override", RowKind::Choice, "cvar:r_4way_use_fast_normals_override", nullptr, &g_Eng4WayFastNormalsOverride, 1.f, -1.f, 1.f, "-1: auto|0: off|1: on" },
            { "HAPTICS, BODY", RowKind::SubTab, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Every row of this tab back to its built-in default (logs, A/B fixes, tests, engine rows;
            // god/noclip/notarget off). "Show developer rows" stays as it is.
            // Engine cvars: "cvar:" keys go to the console on the game thread
            // (never saved); the shown value is read back while the panel is open.
            // User 2026-12-14: what the PSVR2 through SteamVR does with haptic frequency, short
            // lengths and strength, before the haptics are rebalanced (docs/plans in the dev
            // workspace: haptics inventory). Buttons send straight to the helper (no 45 ms floor);
            // steps play every 0.9 s, each step in the status row and bmvr_log "Haptic test".
            // Not saved.
            // Every buzz comes from one table (src/vr_haptics.cpp); these scale a whole category
            // (user 2026-12-14: tune the balance in the headset). Saved.
            { "HAPTIC STRENGTH", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Weapons (shots, crowbar, detonator)", RowKind::Number, "HapticScaleWeapons", nullptr, &bmvr::g_HapticScale[0], 0.1f, 0.f, 2.f, "%.1fx" },
            { "Reloading", RowKind::Number, "HapticScaleReload", nullptr, &bmvr::g_HapticScale[1], 0.1f, 0.f, 2.f, "%.1fx" },
            { "World (walls, valves, ladders)", RowKind::Number, "HapticScaleWorld", nullptr, &bmvr::g_HapticScale[2], 0.1f, 0.f, 2.f, "%.1fx" },
            { "Menus, buttons, body zones", RowKind::Number, "HapticScaleUi", nullptr, &bmvr::g_HapticScale[3], 0.1f, 0.f, 2.f, "%.1fx" },
            { "Crowbar hit: ringing after", RowKind::Toggle, "CrowbarRing", &bmvr::g_CrowbarRing, nullptr, 0, 0, 0, nullptr },
            { "Crowbar hit: frequency", RowKind::Number, "CrowbarHitHz", nullptr, &bmvr::g_CrowbarHitHz, 5.f, 40.f, 160.f, "%.0f Hz" },
            { "HAPTIC TEST", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Test hand", RowKind::Choice, nullptr, nullptr, &bmvr::g_HapticTestHand, 1.f, 0.f, 2.f, "Right|Left|Both" },
            { "Test frequency (0: default)", RowKind::Number, nullptr, nullptr, &bmvr::g_HapticTestFreq, 10.f, 0.f, 1000.f, "%.0f Hz" },
            { "Test strength", RowKind::Number, nullptr, nullptr, &bmvr::g_HapticTestAmp, 0.05f, 0.05f, 1.f, "%.2f" },
            { "Test length", RowKind::Number, nullptr, nullptr, &bmvr::g_HapticTestMs, 5.f, 5.f, 500.f, "%.0f ms" },
            // Right above the buttons: "3/10: 0.30, 160 Hz, 45 ms" per step, then "DONE (10 of 10)".
            { "Playing", RowKind::Info, nullptr, nullptr, nullptr, 0, 0, 0, "haptic_test" },
            { "Buzz once", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "haptic_test0" },
            { "Buzz, then a shotgun shot", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "haptic_test1" },
            { "Strength steps 0.1 to 1.0", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "haptic_test2" },
            { "Length steps 5 to 200 ms", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "haptic_test3" },
            { "Frequency steps default, 40 to 1000 Hz", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "haptic_test4" },
            { "TRACKING, HANDS & HUD", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Hands + laser per-frame snapshot", RowKind::Toggle, nullptr, &bmvr::g_McHandSnapshot, nullptr, 0, 0, 0, nullptr },
            { "Pump stroke at the controller", RowKind::Toggle, nullptr, &bmvr::g_PumpStrokeAtController, nullptr, 0, 0, 0, nullptr },
            { "Hands, gun, body seen in water", RowKind::Toggle, "HeldInWater", &bmvr::g_HeldInWater, nullptr, 0, 0, 0, nullptr },
            // Test (user 2026-12-08): wet, shiny blood over the game's own on the gloves and guns.
            { "Wet blood on hands and guns (test)", RowKind::Toggle, "WetBlood", &bmvr::g_WetBlood, nullptr, 0, 0, 0, nullptr },
            // User 2026-12-01 (Blue Shift gun hand ended in a long open "stick"): forearm
            // squashed to a short stump (off = folded to a point, before), and the wrist cap.
            { "Gun hand: short forearm stump", RowKind::Toggle, nullptr, &bmvr::g_GunHandStump, nullptr, 0, 0, 0, nullptr },
            { "Gun hand: wrist cap", RowKind::Toggle, nullptr, &bmvr::g_GunHandCuffCap, nullptr, 0, 0, 0, nullptr },
            // User 2026-12-01: mod guns (Blue Shift, ...) placed from their model vs Black Mesa's;
            // "All mod guns" replaces the hand tuning (A/B).
            { "Gun auto pose (mod guns)", RowKind::Choice, "GunAutoPose", nullptr, &bmvr::g_GunAutoPose, 1.f, 0.f, 2.f, "Off|Untuned guns|All mod guns" },
            { "Head hold: angle", RowKind::Number, "PoseHoldDeg", nullptr, &bmvr::g_PoseHoldDeg, 0.02f, 0.f, 1.f, "%.2f\xB0" },
            { "Head hold: distance", RowKind::Number, "PoseHoldMm", nullptr, &bmvr::g_PoseHoldMm, 0.5f, 0.f, 20.f, "%.1f mm" },
            { "Freeze head pose", RowKind::Toggle, nullptr, &bmvr::g_FreezeHead, nullptr, 0, 0, 0, nullptr },
            // The player body (hevr_render.h), experimental, by Z!LEX. All off with the first row off.
            { "HEVR PLAYER BODY", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "HEVR body (experimental)", RowKind::Toggle, "HevrNativeBody", &bmvr::g_HevrNativeBody, nullptr, 0, 0, 0, nullptr },
            { "HEVR: follows the headset (roomscale)", RowKind::Toggle, "HevrBodyTracking", &bmvr::g_HevrBodyTracking, nullptr, 0, 0, 0, nullptr },
            { "HEVR: suit model", RowKind::Choice, "HevrSuitModel", nullptr, &bmvr::g_HevrSuitModel, 1.f, 0.f, 1.f, "Gordon|Multiplayer" },
            { "HEVR body backset", RowKind::Number, "HevrBodyBackset", nullptr, &bmvr::g_HevrBodyBackset, .5f, -12.f, 24.f, "%+.1f HU" },
            { "HEVR body to the side", RowKind::Number, "HevrBodySide", nullptr, &bmvr::g_HevrBodySide, .5f, -12.f, 12.f, "%+.1f HU" },
            { "HEVR: arms", RowKind::Toggle, "HevrShowArms", &bmvr::g_HevrShowArms, nullptr, 0, 0, 0, nullptr },
            { "HEVR: arms stretch", RowKind::Toggle, "HevrStretch", &bmvr::g_HevrStretch, nullptr, 0, 0, 0, nullptr },
            { "HEVR: shoulders reach along", RowKind::Toggle, "HevrAdaptiveReach", &bmvr::g_HevrAdaptiveReach, nullptr, 0, 0, 0, nullptr },
            { "HEVR: hide chest when crouched", RowKind::Toggle, "HevrChestClearance", &bmvr::g_HevrChestClearance, nullptr, 0, 0, 0, nullptr },
            { "HEVR: chest in the air", RowKind::Toggle, "HevrShowChestInAir", &bmvr::g_HevrShowChestInAir, nullptr, 0, 0, 0, nullptr },
            { "HEVR: the game's walk animation", RowKind::Toggle, "HevrLegacyWalking", &bmvr::g_HevrLegacyWalking, nullptr, 0, 0, 0, nullptr },
            { "HEVR: walk file VR/HEVR87.bin", RowKind::Toggle, "HevrBank", &bmvr::g_HevrBank, nullptr, 0, 0, 0, nullptr },
            { "HEVR: tiptoe (walk file)", RowKind::Toggle, "HevrTiptoe", &bmvr::g_HevrTiptoe, nullptr, 0, 0, 0, nullptr },
            { "HEVR: blood and acid stains", RowKind::Toggle, "HevrStains", &bmvr::g_HevrStains, nullptr, 0, 0, 0, nullptr },
            // Report 2026-12-06 (roomscale sluggish/nauseating vs HL2VR): off = old follow.
            { "ROOMSCALE", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            { "Body keeps up, view held only at walls", RowKind::Toggle, nullptr, &bmvr::g_RoomscaleKeepUp, nullptr, 0, 0, 0, nullptr },
            { "GRAB ZONES: FOLLOW YOUR BODY", RowKind::DevSection, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // Shoulder / hip / pouch zones turn with an estimated body direction
            // instead of the head (VR::UpdateBodyFrame).
            { "Grab zones follow the body", RowKind::Toggle, nullptr, &bmvr::g_GestureBodyFrame, nullptr, 0, 0, 0, nullptr },
            { "Body yaw: dead zone", RowKind::Number, "BodyYawDeadzoneDeg", nullptr, &bmvr::g_BodyYawDeadzoneDeg, 5.f, 0.f, 90.f, "%.0f\xB0" },
            { "Body yaw: hard limit", RowKind::Number, "BodyYawHardLimitDeg", nullptr, &bmvr::g_BodyYawHardLimitDeg, 5.f, 20.f, 180.f, "%.0f\xB0" },
            { "Body yaw: catch-up delay", RowKind::Number, "BodyYawCatchUpSec", nullptr, &bmvr::g_BodyYawCatchUpSec, 0.1f, 0.f, 5.f, "%.1f s" },
            // Dynamic zones (user 2026-12-18): grip draws the zone's weapon, a long grip
            // swaps the one you held into it. Off = old (grip puts the held one away).
            { "Dynamic holster: long grip swaps", RowKind::Toggle, "DynamicHolsterLongSwap", &bmvr::g_DynamicHolsterLongSwap, nullptr, 0, 0, 0, nullptr },
            { "Dynamic holster: swap hold time", RowKind::Number, "DynamicHolsterSwapSec", nullptr, &bmvr::g_DynamicHolsterSwapSec, 0.1f, 0.3f, 3.f, "%.1f s" },
            // Drawn at the bottom of every tab.
            { "Close", RowKind::Close, nullptr, nullptr, nullptr, 0, 0, 0, nullptr },
            // In the bottom bar, far left: resets the tab shown (second click confirms).
            { "Reset tab", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "tab_default" },
            // Title bar, right (developer rows on): the section of what is or was last in the hands.
            { "Tune held item", RowKind::Button, nullptr, nullptr, nullptr, 0, 0, 0, "tune_held" },
        };
        return rows;
    }

    // Single developer rows inside a player section (user's panel review,
    // 2026-11-19): shown only with "Show developer rows", like a DevSection.
    bool IsDevRow(const Row& r)
    {
        const char* k = r.key ? r.key : (r.kind == RowKind::Button ? r.fmt : nullptr);
        if (!k)
            return false;
        static const char* kDev[] = {
            "LadderBodyFollowsArms", "LadderCentreHead", "LadderHandBack", "LadderHandWrap", "VrNearZ", "MenuHeightOffsetMeters", "MenuCursorSmoothSec",
            "PickupCarryGlow",   // user 2026-12-15: not for players
            "ControlsPicture", "DamageFlashStrength", "VrHandsBlackMesaScale", "VrGunRightHand", "VrEngineOffHand", "VrHandsRollDeg",
            "HandHudUp", "HandHudForward", "HandHudSide", "HandHudTilt", "HandHudRoll",
            "ScopeRaiseMeters", "ScopeGunSmoothSec", "ScopeMotionSmoothing", "ScopeMotionSmoothingStrength", "VirtualStock", "VirtualStockXen", "ThrowStroke", "LastShotHapticStrength", "DryFireHapticStrength", "VrClipHandPose", "VrClipHandSnap",
            "VrCrosshairScale", "VrAimDotWorld", "VrAimDotWorldGlow", "VrAimDotWorldGlowSize", "VrAimDotWorldContrast", "VrAimDotWorldSolid", "VrLaserWidth", "VrBeamWorld", "VrLaserUnderWater", "VrLaserFog", "VrBeamWorldCore", "VrBeamWorldGlow", "VrBeamWorldGlowSize", "VrBeamWorldHaze", "VrBeamWorldHazeCm", "VrBeamWorldDust", "VrBeamWorldDustSize", "VrBeamWorldDustLight", "VrBeamWorldDrift", "OffhandGunCollision", "XenHandleGunHandAims", "XenHandleRigid", "XenHandleSupportShare", "StopBrake", "ValveUseButton", "ValveHandTurnDeg", "ButtonFingerStraight", "ButtonThumbCurl", "ButtonPressDepth", "ButtonFingerBaseBend", "ButtonFingerBaseSide", "ButtonFingerBaseTwist", "ButtonFingerMidBend", "ButtonFingerMidSide", "ButtonFingerMidTwist", "ButtonFingerTipBend", "ButtonFingerTipSide", "ButtonFingerTipTwist", "ButtonFlatStraight", "ButtonFlatBend", "ButtonFlatSpread", "ButtonFlatThumbCurl", "ButtonFlatThumbSwing", "ButtonPalmFwd", "ButtonPalmSide", "ButtonPalmUp", "ButtonPalmRadius", "ButtonSlamSpeed", "VentSmashSpeed", "VentSmashDamage", "PropSmashSpeed", "PropSmashThrowSpeed", "PropSmashLightSpeed", "XenLeverLength", "XenLeverBump", "XenLeverGrab", "XenLeverTipCm",
            "RoomscaleCloserGapCm", "RoomscaleCloserPlainGapCm", "RoomscaleCloserUseM",
            "PropBodySlim",   // developer toggle, on (user 2026-12-24)
            "RoomscaleLeanCm",   // lean distance: developer tuning (2026-12-21)
            "LadderPullOver",  // user 2026-12-20: developer row, off; shown to a player who turned it on (DevRowShownChanged)
            "PhysicalTramLever", "TramHoldRider", "TramEaseTurn",
            "DoorPushHand", "DoorPushGun", "DoorPushBody", "DoorPushGapHu", "DoorBodyGapHu", "DoorFriction", "DoorDrag", "DoorMaxSpeed", "DoorBarKick", "DoorThrow", "DoorHandSmash",
            "ValveTuneRimOutCm", "ValveTuneTowardCm", "ValveTuneKnucklesCm", "ValveTuneWristCm", "ValveTuneRollDeg", "ValveTuneTiltDeg", "ValveTuneCurl", "ValveTuneThumbCurl", "ValveTuneThumbSwingDeg",
            "ThrowByWeight", "ThrowBreaksCrates", "ThrowCrateEnergyScale", "CarryCrateEnergyScale", "CrateRearmFirstImpact", "LetGoPassesHands", "CarryFitHands", "CarryFlareScale", "CarryFlareTilt", "CarryFlareSideTilt", "CarryFlareGrip", "CarryFlareForward", "CarryFlareUp", "CarryFlareLeft", "CarryFlareFingerCurl", "CarryFlareIndexCurl", "CarryFlareThumbCurl", "CarryFlareThumbSwing",
            "McDupSkip", "HandoffThread", "HelperReadWaitMs", "HelperWaitStopsEarly", "HelperPhaseMode", "MsaaParticles1x", "FxaaSubpixel", "FxaaEdgeThreshold", "FxaaEdgeThresholdMin",
            "EnvmapScaleWorld", "EnvmapScaleModels", "LodBias",
            "FlareFadeAngle", "FlareLightScale", "FlareHazeScale", "FlareHazeMinSize", "FlareGhostScale", "flare_default",
            "GlowSmooth", "GlowHideMs", "glow_default",
            "VrSpreadOneHand", "VrSpreadTwoHand", "VrSpreadPistolOneHand", "VrSpreadPistolTwoHand",
            "VrRecoilScale", "VrRecoilTwoHand", "RecoilClimb", "RecoilClimbTwoHand", "RecoilClimbShots", "RecoilClimbWander",
            "gunfeel_save0", "gunfeel_save1", "gunfeel_save2",
            "FastFireAfterReload", "CrowbarFastRefire", "ShotgunSlamFire",
            "RideYawSmoothSec", "WeaponMenuOldLook",
            "GunWeight", "GunWeightTwoHand", "GunWeightCrisp", "GunWeightDroop", "GunWeightLift", "RecoilReturn",
            "GunWeightReleaseHold", "GunWeightReleaseSec",
        };
        for (const char* d : kDev)
            if (std::strcmp(k, d) == 0)
                return true;
        return false;
    }

    // Row i starts a page: a Tab, or a SubTab that is not the first of its tab.
    bool PageStart(size_t i)
    {
        const auto& rows = Rows();
        return rows[i].kind == RowKind::Tab
            || (rows[i].kind == RowKind::SubTab && i > 0 && rows[i - 1].kind != RowKind::Tab);
    }
    int PageOf(int row)
    {
        int p = -1;
        for (int i = 0; i <= row && i < static_cast<int>(Rows().size()); ++i)
            p += PageStart(i) ? 1 : 0;
        return p;
    }
    // First page of the tab that page `page` belongs to.
    int TabPage(int page)
    {
        const auto& rows = Rows();
        int p = -1, base = 0;
        for (size_t i = 0; i < rows.size(); ++i)
        {
            if (!PageStart(i))
                continue;
            if (++p > page)
                break;
            if (rows[i].kind == RowKind::Tab)
                base = p;
        }
        return base;
    }

    int PictureAreaHeight(int hand);
    // GESTURES tab figure (PaintGestureFigure): its row height, the slot row
    // under a texture point (px absolute, ly from the row top), and the grab
    // zones a hand is in now (bit z = left hand, bit 8 + z = right hand; set
    // by VR::DrawSettingsPanel while the tab shows, lights the zone up).
    constexpr int kGestureFigureH = 1050;
    int GestureFigureHit(bool rightSide, int px, int ly);
    bool IsGestureSlotRow(const Row& r);
    unsigned g_GestureHot = 0;
    int RowHeight(const Row& r)
    {
        if (r.kind == RowKind::ColumnBreak)
            return 0;
        if (r.kind == RowKind::GestureFigure)
            return kGestureFigureH;
        if (r.kind == RowKind::BindPicture)
            return PictureAreaHeight(r.fmt && r.fmt[0] == 'R' ? 1 : 0);
        return IsHeading(r.kind) ? kSectionPx : kRowPx;
    }

    // Controller the CONTROLS tab shows (VR::SetPanelController from the input state).
    uint32_t g_PanelFamily = 0;
    uint32_t g_PanelRaw[2] = {};
    char g_PanelSystem[64] = {};
    bool g_BindsChanged = false;     // saved on close (Bind.<family>.* keys)
    int g_PickerRow = -1;            // Bind row whose action picker is open
    // First-start setup wizard: the page shown, -1 = the normal panel. Set by the
    // game thread, read by the render thread's paint.
    std::atomic<int> g_Wiz{ -1 };
    // GUNS page: no style is highlighted until the player picks one (user 2026-12-22:
    // let them choose, no default). On the first start Next waits for the pick; "Run
    // setup again" may keep the style it has, and so may a player who already has settings of
    // their own when the wizard comes back by itself (user 2026-12-24: had to give up their mix).
    std::atomic<bool> g_WizGunPicked{ false };
    std::atomic<bool> g_WizOwnStyle{ false };   // set by OpenSetupWizard
    bool WizNeedsGunPick() { return g_Wiz == 3 && !g_WizGunPicked && !g_WizOwnStyle && !bmvr::g_VrWelcomeSeen; }   // 3 = kWizGuns

    // Left/right swapped in a label (left-handed mode: the gesture slots and
    // controller headings are by role, the words by side).
    std::string SwapLeftRight(const std::string& s)
    {
        std::string out;
        out.reserve(s.size() + 8);
        for (size_t i = 0; i < s.size();)
        {
            auto at = [&](const char* w) { return s.compare(i, std::strlen(w), w) == 0; };
            if (at("left")) { out += "right"; i += 4; }
            else if (at("Left")) { out += "Right"; i += 4; }
            else if (at("LEFT")) { out += "RIGHT"; i += 4; }
            else if (at("right")) { out += "left"; i += 5; }
            else if (at("Right")) { out += "Left"; i += 5; }
            else if (at("RIGHT")) { out += "LEFT"; i += 5; }
            else out += s[i++];
        }
        return out;
    }
    std::string ByHandedness(const char* s)
    {
        return bmvr::g_LeftHanded ? SwapLeftRight(s ? s : "") : std::string(s ? s : "");
    }
    struct BindRowSpec { int hand = 0; bmvr::BindInput input = bmvr::BindInput::Trigger; bool hold = false; bool ok = false; };
    BindRowSpec ParseBindRow(const Row& r)
    {
        BindRowSpec b;
        if (r.kind != RowKind::Bind || !r.fmt || (r.fmt[0] != 'L' && r.fmt[0] != 'R') || r.fmt[1] != '.')
            return b;
        b.hand = r.fmt[0] == 'L' ? 0 : 1;
        std::string rest = r.fmt + 2;
        const size_t dot = rest.find('.');
        b.hold = dot != std::string::npos && rest.compare(dot + 1, std::string::npos, "hold") == 0;
        if (dot != std::string::npos)
            rest.resize(dot);
        for (int i = 0; i < bmvr::kBindInputCount; ++i)
            if (rest == bmvr::BindInputToken(static_cast<bmvr::BindInput>(i)))
            {
                b.input = static_cast<bmvr::BindInput>(i);
                b.ok = true;
            }
        return b;
    }
    bool BindRowHidden(const Row& r)
    {
        const BindRowSpec b = ParseBindRow(r);
        return !b.ok || !bmvr::BindInputExists(g_PanelFamily, g_PanelRaw[b.hand], b.hand, b.input);
    }
    std::string BindRowLabel(const Row& r)
    {
        const BindRowSpec b = ParseBindRow(r);
        if (!b.ok)
            return r.label;
        std::string s = bmvr::BindInputLabel(g_PanelFamily, g_PanelSystem, b.hand, b.input);
        if (b.hold)
            s += " (hold)";
        return s;
    }
    bmvr::BindAction BindRowAction(const Row& r, bool defaultOnly = false)
    {
        const BindRowSpec b = ParseBindRow(r);
        const bmvr::BindSlot s = defaultOnly ? bmvr::DefaultBind(g_PanelFamily, b.hand, b.input)
                                             : bmvr::EffectiveBind(g_PanelFamily, b.hand, b.input);
        return b.hold ? s.hold : s.press;
    }
    const char* ControllerName()
    {
        if (L4D2VR_TextContainsI(g_PanelSystem, "PlayStation") || L4D2VR_TextContainsI(g_PanelSystem, "PS VR2"))
            return "PS VR2 Sense";
        switch (g_PanelFamily)
        {
        case L4D2VR_OPENXR_CONTROLLER_FAMILY_KNUCKLES: return "Index";
        case L4D2VR_OPENXR_CONTROLLER_FAMILY_HP_G2: return "WMR";
        case L4D2VR_OPENXR_CONTROLLER_FAMILY_VIVE: return "Vive";
        case L4D2VR_OPENXR_CONTROLLER_FAMILY_TOUCH: return "Touch";
        case L4D2VR_OPENXR_CONTROLLER_FAMILY_FRAME: return "Steam Frame";
        default: return "not detected yet";
        }
    }
    // The controller's name is shown once, on the pictures switch (user
    // 2026-11-18: it was in both controller headings).
    std::string SectionText(const Row& r)
    {
        // Columns are always the physical controllers (user 2026-12-01); with
        // the gun in the left hand the headings add the role.
        if (bmvr::g_LeftHanded && r.fmt && std::strcmp(r.fmt, "bind_head_left") == 0)
            return "LEFT CONTROLLER (GUN HAND)";
        if (bmvr::g_LeftHanded && r.fmt && std::strcmp(r.fmt, "bind_head_right") == 0)
            return "RIGHT CONTROLLER (OFF HAND)";
        return r.label;
    }
    // The fixed stick line of a controller: the move stick tilts, the other
    // one turns sideways (up / down = its Stick up / down binds).
    bool FixedStickRow(const Row& r)
    {
        return r.kind == RowKind::Info && r.fmt && std::strncmp(r.fmt, "fixed", 5) == 0
            && std::strcmp(r.fmt + 6, ":stick") == 0;
    }
    bool FixedStickMoves(const Row& r)
    {
        return (r.fmt[5] == 'R') == bmvr::MoveStickRight(g_PanelFamily);
    }
    // Gun hand and bind layout disagree (own bindings kept on a switch).
    bool GunHandNoteShown()
    {
        return bmvr::g_LeftHanded != bmvr::MoveStickRight(g_PanelFamily);
    }
    std::string RowLabelText(const Row& r)
    {
        if (FixedStickRow(r))
            return FixedStickMoves(r) ? "Stick" : "Stick sideways";
        // Hip height rows are by the physical hip already (not swapped).
        if (bmvr::g_LeftHanded && r.key && std::strncmp(r.key, "Gesture", 7) == 0
            && std::strncmp(r.key, "GestureHip", 10) != 0)
            return SwapLeftRight(r.label);
        if (r.b == &bmvr::g_ControlsPicture)
        {
            const char* name = ControllerName();
            if (std::strcmp(name, "not detected yet") == 0)
                return "Controller pictures (no controller detected)";
            return std::string(name) + " pictures";
        }
        return r.label;
    }
    std::string BindPresetText()
    {
        const int i = bmvr::MatchBindPreset(g_PanelFamily);
        return i < 0 ? "Custom" : bmvr::BindPresetName(i);
    }
    // Returns true when the detected controller changed (relayout + repaint).
    bool SetPanelController(const L4D2VROpenXrInputStateDesc& in)
    {
        const uint32_t raw0 = in.rawHands[0].valid ? (in.rawHands[0].buttons & 0xFFFF0000u) : 0u;
        const uint32_t raw1 = in.rawHands[1].valid ? (in.rawHands[1].buttons & 0xFFFF0000u) : 0u;
        const bool changed = g_PanelFamily != in.reserved0 || g_PanelRaw[0] != raw0 || g_PanelRaw[1] != raw1
            || std::strncmp(g_PanelSystem, in.systemName, sizeof(g_PanelSystem)) != 0;
        g_PanelFamily = in.reserved0;
        g_PanelRaw[0] = raw0;
        g_PanelRaw[1] = raw1;
        std::memcpy(g_PanelSystem, in.systemName, sizeof(g_PanelSystem));
        g_PanelSystem[sizeof(g_PanelSystem) - 1] = 0;
        return changed;
    }

    std::string InfoText(const Row& r);

    // ---- Controller pictures (CONTROLS tab) ----
    // Like the PS5 button assignment screen: each controller from its thumb
    // side, drawn beside the panel (left one past the left edge, right one past
    // the right edge, in "wings" of the panel texture), so the panel keeps its
    // size. Inside, one card per button; a line runs from each card out of the
    // panel to its button. Card lines are the hand's Bind rows (same picker).
    constexpr int kPicW = 460, kPicH = 760;
    constexpr int kWingPx = kPicW + 40;
    constexpr int kCardX0 = 40, kCardW = kColW - 80, kCardHeadPx = 38, kCardLinePx = 46, kCardGap = 10;

    std::shared_ptr<const bmvr::ctlmodel::Models> g_PanelModels;
    int g_PanelModelsGen = -1;
    const bmvr::ctlmodel::Models* PanelModels()
    {
        const int gen = bmvr::ctlmodel::Generation();
        if (gen != g_PanelModelsGen)
        {
            g_PanelModels = bmvr::ctlmodel::Current();
            g_PanelModelsGen = gen;
        }
        return g_PanelModels.get();
    }
    // That hand's column shows the picture instead of its button rows.
    bool PictureShown(int hand)
    {
        if (!bmvr::g_ControlsPicture || hand < 0 || hand > 1)
            return false;
        const bmvr::ctlmodel::Models* m = PanelModels();
        return m && m->hand[hand].ok;
    }
    // Hand of a Bind / BindPicture / fixed Info row, else -1.
    int RowHand(const Row& r)
    {
        if (!r.fmt)
            return -1;
        if (r.kind == RowKind::Bind || r.kind == RowKind::BindPicture)
            return r.fmt[0] == 'L' ? 0 : r.fmt[0] == 'R' ? 1 : -1;
        if (r.kind == RowKind::Info && std::strncmp(r.fmt, "fixedL:", 7) == 0)
            return 0;
        if (r.kind == RowKind::Info && std::strncmp(r.fmt, "fixedR:", 7) == 0)
            return 1;
        return -1;
    }

    struct CardLine
    {
        int row = -1;            // Bind row (clickable) or the fixed Info row
        std::string caption;     // "Hold", "Up", ... ("" = press)
        std::string text;        // action
        bool changed = false;
        bool fixed = false;
    };
    struct Card
    {
        int part = 0;
        std::string head;
        std::vector<CardLine> lines;
        float ax = 0.f, ay = 0.f;   // anchor, column-local (area top = 0)
        int y0 = 0, y1 = 0;
    };
    // Picture position in column-local x (outside the column: in the wing).
    int PicX(int hand) { return hand == 0 ? 20 - kWingPx : kColW + 20; }
    int PictureTop(int hand);   // picture y (area-local): its buttons level with the card stack
    int CardX0(int) { return kCardX0; }
    // Leader lines: card's outer edge -> elbow just past the panel edge -> button.
    int LeaderElbowX(int hand) { return hand == 0 ? -18 : kColW + 18; }

    std::vector<Card> PictureCards(int hand, int* picTopOut = nullptr)
    {
        std::vector<Card> cards;
        const bmvr::ctlmodel::Models* m = PanelModels();
        if (!m || !m->hand[hand].ok)
            return cards;
        const bmvr::ctlmodel::HandModel& hm = m->hand[hand];
        auto cardFor = [&](int part, const std::string& head) -> Card& {
            for (Card& c : cards)
                if (c.part == part)
                    return c;
            Card c;
            c.part = part;
            c.head = head;
            c.ax = static_cast<float>(PicX(hand)) + hm.picture.anchorX[part];
            c.ay = hm.picture.anchorY[part];   // picture-local until the stack is known
            cards.push_back(c);
            return cards.back();
        };
        const bool pad = g_PanelFamily == L4D2VR_OPENXR_CONTROLLER_FAMILY_VIVE;
        const auto& rows = Rows();
        for (int i = 0; i < static_cast<int>(rows.size()); ++i)
        {
            const Row& r = rows[i];
            if (RowHand(r) != hand)
                continue;
            if (r.kind == RowKind::Bind)
            {
                if (BindRowHidden(r))
                    continue;
                const BindRowSpec b = ParseBindRow(r);
                int part = bmvr::ctlmodel::kStick;
                std::string caption;
                switch (b.input)
                {
                case bmvr::BindInput::Trigger: part = bmvr::ctlmodel::kTrigger; break;
                case bmvr::BindInput::Grip: part = bmvr::ctlmodel::kGrip; break;
                case bmvr::BindInput::Face1: part = bmvr::ctlmodel::kFace1; break;
                case bmvr::BindInput::Face2: part = bmvr::ctlmodel::kFace2; break;
                case bmvr::BindInput::Face3: part = bmvr::ctlmodel::kFace3; break;
                case bmvr::BindInput::Face4: part = bmvr::ctlmodel::kFace4; break;
                case bmvr::BindInput::Bumper: part = bmvr::ctlmodel::kBumper; break;
                case bmvr::BindInput::StickClick: caption = "Click"; break;
                case bmvr::BindInput::StickUp: caption = "Up"; break;
                case bmvr::BindInput::StickDown: caption = "Down"; break;
                default: break;
                }
                // Steam Frame left hand: the four D-pad directions are one
                // mesh (found as kFace1): one "D-pad" card, a line per direction.
                const bool dpad = hand == 0 && g_PanelFamily == L4D2VR_OPENXR_CONTROLLER_FAMILY_FRAME
                    && (b.input == bmvr::BindInput::Face1 || b.input == bmvr::BindInput::Face2
                        || b.input == bmvr::BindInput::Face3 || b.input == bmvr::BindInput::Face4);
                if (dpad)
                {
                    part = bmvr::ctlmodel::kFace1;
                    caption = b.input == bmvr::BindInput::Face1 ? "Down" : b.input == bmvr::BindInput::Face2 ? "Right"
                        : b.input == bmvr::BindInput::Face3 ? "Left" : "Up";
                }
                if (b.hold)
                    caption = caption.empty() ? "Hold" : caption + " hold";
                if (!hm.has[part])
                    part = bmvr::ctlmodel::kStick;   // drawn without a line if that is missing too
                const std::string head = part == bmvr::ctlmodel::kStick ? (pad ? "Pad" : "Stick")
                    : dpad ? "D-pad"
                    : bmvr::BindInputLabel(g_PanelFamily, g_PanelSystem, hand, b.input);
                CardLine line;
                line.row = i;
                line.caption = caption;
                const bmvr::BindAction a = BindRowAction(r);
                line.text = bmvr::BindActionLabel(a);
                line.changed = a != BindRowAction(r, true);
                cardFor(part, head).lines.push_back(line);
            }
            else if (r.kind == RowKind::Info)
            {
                const bool menu = std::strcmp(r.label, "Menu button") == 0;
                // The menu button (PS VR2: Create) cannot be mapped: left out of the picture.
                if (menu)
                    continue;
                const int part = menu ? bmvr::ctlmodel::kMenu : bmvr::ctlmodel::kStick;
                CardLine line;
                line.row = i;
                line.caption = menu ? "" : FixedStickMoves(r) ? "Tilt" : "Sideways";
                line.text = InfoText(r);
                line.fixed = true;
                const bool ps = L4D2VR_TextContainsI(g_PanelSystem, "PlayStation") || L4D2VR_TextContainsI(g_PanelSystem, "PS VR2");
                cardFor(part, menu ? (ps ? "Create" : "Menu") : (pad ? "Pad" : "Stick")).lines.push_back(line);
            }
        }
        // What the grip grabs besides its mapped action (gesture zones, ladders,
        // the support hand): fixed lines, so a "Nothing" grip is not misread.
        for (Card& c : cards)
        {
            if (c.part != bmvr::ctlmodel::kGrip)
                continue;
            auto fixedLine = [&](const char* caption, const std::string& text) {
                CardLine ln;
                ln.caption = caption;
                ln.text = text;
                ln.fixed = true;
                c.lines.push_back(ln);
            };
            // Roles: the off hand (left, or right with the gun in the left hand)
            // steadies the gun and has the action zones, the gun hand the weapon zones.
            const bool offHand = hand == (bmvr::g_LeftHanded ? 1 : 0);
            std::string grab = offHand ? "Gun with two hands" : "";
            if (bmvr::LaddersByHand())
                grab += grab.empty() ? "Ladders" : ", ladders";
            if (!grab.empty())
                fixedLine("Grab", grab);
            // Grab zones of this hand: left = actions, right = weapons.
            std::string zones;
            auto addZone = [&](int z, const char* what) {
                zones += zones.empty() ? "" : ", ";
                zones += std::string(bmvr::GestureZoneName(z)) + " " + what;
            };
            if (offHand)
            {
                for (int z = 0; z < bmvr::kGestureZoneCount; ++z)
                {
                    const int a = static_cast<int>(std::lround(bmvr::g_GestureLeft[z]));
                    if (a >= 0 && (a != bmvr::kGestureAmmo || bmvr::PhysicalWeapon(bmvr::g_VrMagReload)))
                        addZone(z, bmvr::GestureActionName(a));
                }
            }
            else
            {
                for (int z = 0; z < bmvr::kGestureWeaponZoneCount; ++z)
                {
                    const int setting = static_cast<int>(std::lround(bmvr::g_GestureRight[z]));
                    const int w = bmvr::GestureWeaponAt(z);
                    if (setting >= 0)
                        addZone(z, setting == bmvr::kGestureDynamic && w < 0 ? "dynamic" : bmvr::GestureWeaponName(w));
                }
            }
            if (!zones.empty())
                fixedLine("Zones", zones);
        }

        // Cards stack from the top of the area; the picture is moved so its
        // buttons sit level with the middle of the stack. Cards are ordered by
        // the angle of their line seen from the panel edge, so the lines fan
        // out without crossing; any pair that still crosses is swapped.
        int stackH = -kCardGap;
        for (const Card& c : cards)
            stackH += kCardHeadPx + static_cast<int>(c.lines.size()) * kCardLinePx + 6 + kCardGap;
        float meanY = 0.f;
        for (const Card& c : cards)
            meanY += c.ay;
        meanY = cards.empty() ? 0.f : meanY / static_cast<float>(cards.size());
        const int picTop = 8 + stackH / 2 - static_cast<int>(meanY);
        if (picTopOut)
            *picTopOut = picTop;
        for (Card& c : cards)
            c.ay += static_cast<float>(picTop);
        const float elbowX = static_cast<float>(LeaderElbowX(hand));
        const float midY = 8.f + stackH * 0.5f;
        std::stable_sort(cards.begin(), cards.end(), [&](const Card& a, const Card& b) {
            const float sa = (a.ay - midY) / (std::max)(1.f, std::fabs(elbowX - a.ax));
            const float sb = (b.ay - midY) / (std::max)(1.f, std::fabs(elbowX - b.ax));
            return sa < sb;
        });
        auto stack = [&]() {
            int y = 8;
            for (Card& c : cards)
            {
                c.y0 = y;
                c.y1 = y + kCardHeadPx + static_cast<int>(c.lines.size()) * kCardLinePx + 6;
                y = c.y1 + kCardGap;
            }
        };
        auto crosses = [&](const Card& a, const Card& b) {
            const float ax0 = elbowX, ay0 = static_cast<float>(a.y0 + kCardHeadPx / 2);
            const float bx0 = elbowX, by0 = static_cast<float>(b.y0 + kCardHeadPx / 2);
            auto side = [](float px, float py, float qx, float qy, float rx, float ry) {
                return (qx - px) * (ry - py) - (qy - py) * (rx - px);
            };
            const float d1 = side(ax0, ay0, a.ax, a.ay, bx0, by0), d2 = side(ax0, ay0, a.ax, a.ay, b.ax, b.ay);
            const float d3 = side(bx0, by0, b.ax, b.ay, ax0, ay0), d4 = side(bx0, by0, b.ax, b.ay, a.ax, a.ay);
            return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
        };
        stack();
        for (int iter = 0; iter < 24; ++iter)
        {
            bool swapped = false;
            for (size_t i = 0; i < cards.size() && !swapped; ++i)
                for (size_t j = i + 1; j < cards.size() && !swapped; ++j)
                    if (crosses(cards[i], cards[j]))
                    {
                        std::swap(cards[i], cards[j]);
                        stack();
                        swapped = true;
                    }
            if (!swapped)
                break;
        }
        return cards;
    }
    int PictureTop(int hand)
    {
        int top = 8;
        PictureCards(hand, &top);
        return top;
    }
    int PictureAreaHeight(int hand)
    {
        int bottom = 0;
        for (const Card& c : PictureCards(hand))
            bottom = (std::max)(bottom, c.y1);
        return bottom + 12;
    }

    // Bind row under a point of the picture area (column-local), or -1.
    int PictureHit(int hand, int lx, int ly)
    {
        const int x0 = CardX0(hand);
        if (lx < x0 || lx >= x0 + kCardW)
            return -1;
        for (const Card& c : PictureCards(hand))
            for (size_t k = 0; k < c.lines.size(); ++k)
            {
                const int y = c.y0 + kCardHeadPx + static_cast<int>(k) * kCardLinePx;
                if (ly >= y && ly < y + kCardLinePx && !c.lines[k].fixed)
                    return c.lines[k].row;
            }
        return -1;
    }

    // Action picker: a grid over the content area. Cells 0..Count-1 = actions,
    // kPickerCancel = cancel.
    constexpr int kPickerCols = 3;
    constexpr int kPickerCellW = 600, kPickerCellH = 76, kPickerGap = 12;
    constexpr int kPickerCancel = 100;
    int PickerX0() { return (kTexW - (kPickerCols * kPickerCellW + (kPickerCols - 1) * kPickerGap)) / 2; }
    int PickerTitleY() { return kContentTop + 8; }
    int PickerGridY() { return PickerTitleY() + 80; }
    // The picker also serves Choice rows with many options (the shoulder/hip
    // weapon rows: 11 weapons, cycling forward only was slow; user 2026-11-18).
    // Options are '|'-separated. A trailing option starting with '~' is a
    // developer option: offered only with "Show developer rows" on (or while
    // it is the current value); trailing only, so the indices stay put.
    std::vector<std::string> ChoiceOptions(const Row& r)
    {
        std::vector<std::string> out;
        if (!r.fmt)
            return out;
        std::string cur;
        size_t firstDev = SIZE_MAX;
        for (const char* q = r.fmt; ; ++q)
        {
            if (*q == '|' || *q == 0)
            {
                if (!cur.empty() && cur[0] == '~')
                {
                    cur.erase(0, 1);
                    if (firstDev == SIZE_MAX)
                        firstDev = out.size();
                }
                out.push_back(cur);
                cur.clear();
                if (*q == 0)
                    break;
            }
            else
                cur += *q;
        }
        if (firstDev != SIZE_MAX && !bmvr::g_PanelDevRows)
        {
            const long curIdx = (r.f && r.step > 0.f) ? std::lround((*r.f - r.lo) / r.step) : -1;
            if (curIdx < static_cast<long>(firstDev))
                out.resize(firstDev);
        }
        return out;
    }
    bool ChoiceUsesPicker(const Row& r)
    {
        return r.kind == RowKind::Choice && r.f && r.step > 0.f && ChoiceOptions(r).size() > 4;
    }
    // Rows that step through a list with "<" / ">" ends (user 2026-12-14: a click only went
    // forward): preset rows and choice rows without a picker. Left end = back.
    bool RowSteps(const Row& r);
    bool PickerIsChoice()
    {
        return g_PickerRow >= 0 && g_PickerRow < static_cast<int>(Rows().size()) && Rows()[g_PickerRow].kind == RowKind::Choice;
    }
    int PickerCount()
    {
        return PickerIsChoice() ? static_cast<int>(ChoiceOptions(Rows()[g_PickerRow]).size()) : bmvr::kBindActionCount;
    }
    int PickerCountFor(const Row& r) { return static_cast<int>(ChoiceOptions(r).size()); }
    bool RowSteps(const Row& r)
    {
        return r.kind == RowKind::Preset || (r.kind == RowKind::Choice && !ChoiceUsesPicker(r));
    }
    int PickerRows() { return (PickerCount() + kPickerCols - 1) / kPickerCols; }
    int PickerCancelY() { return PickerGridY() + PickerRows() * (kPickerCellH + kPickerGap) + 16; }
    int PickerCellAt(int px, int py)
    {
        if (py >= PickerCancelY() && py < PickerCancelY() + kPickerCellH && px >= kTexW / 2 - 200 && px < kTexW / 2 + 200)
            return kPickerCancel;
        const int gx = px - PickerX0(), gy = py - PickerGridY();
        if (gx < 0 || gy < 0)
            return -1;
        const int col = gx / (kPickerCellW + kPickerGap), row = gy / (kPickerCellH + kPickerGap);
        if (col >= kPickerCols || gx % (kPickerCellW + kPickerGap) >= kPickerCellW || gy % (kPickerCellH + kPickerGap) >= kPickerCellH)
            return -1;
        const int idx = row * kPickerCols + col;
        return idx < PickerCount() ? idx : -1;
    }

    // "Reset this tab" (one at the end of every tab): every row of tab `tab` back to its
    // built-in default (CapturePanelDefaults, taken before config.txt), "Show developer rows"
    // too (user 2026-11-19: a reset left it as the one changed row); a tab with button rows also gets the default buttons for this controller. Engine
    // rows get console commands: god/noclip/notarget (toggles) are switched off before the
    // cvars, so sv_cheats 0 comes last. Returns the number of rows changed; each one is logged.
    // Row i is a developer row: under a DevSection heading, or a single IsDevRow
    // in a player section (whatever "Show developer rows" is set to).
    bool IsDevRowAt(size_t i)
    {
        const auto& rows = Rows();
        if (i >= rows.size() || IsHeading(rows[i].kind))
            return false;
        if (IsDevRow(rows[i]))
            return true;
        for (size_t j = i + 1; j-- > 0;)
        {
            const RowKind k = rows[j].kind;
            if (k == RowKind::DevSection)
                return true;
            if (k == RowKind::Section || k == RowKind::Tab || k == RowKind::SubTab || k == RowKind::Close)
                return false;
        }
        return false;
    }
    // A developer row set away from its default shows also with "Show
    // developer rows" off (with its heading; user 2026-12-04: a changed debug
    // setting must not hide). Once shown it stays until the panel is opened
    // again, so putting it back to default does not pull it from under the
    // pointer.
    std::vector<char> g_DevShownSticky;
    int g_DevShownGen = 0;   // bumped when the panel opens (sticky set cleared)
    // Test only: BMVR_TEST_PANEL_NO_DEV=1 hides changed developer rows too,
    // and the "+N dev rows changed" note (README screenshots from a
    // developer's live settings show only what a player sees).
    bool PanelNoDevTest()
    {
        static const bool s_noDev = [] {
            char v[8] = {};
            return GetEnvironmentVariableA("BMVR_TEST_PANEL_NO_DEV", v, sizeof(v)) && v[0] == '1';
        }();
        return s_noDev;
    }
    bool DevRowShownChanged(size_t i)
    {
        if (PanelNoDevTest())
            return false;
        const auto& rows = Rows();
        // The HEVR body's options stay developer rows, even when changed; its on/off row shows like any other.
        if (rows[i].key && std::strncmp(rows[i].key, "Hevr", 4) == 0 && rows[i].b != &bmvr::g_HevrNativeBody)
            return false;
        if (g_DevShownSticky.size() != rows.size())
            g_DevShownSticky.assign(rows.size(), 0);
        if (g_DevShownSticky[i])
            return true;
        if (RowChanged(rows[i]))
        {
            g_DevShownSticky[i] = 1;
            return true;
        }
        return false;
    }
    // Row i is a developer row hidden right now ("Show developer rows" off,
    // at its default): not counted as changed, not reset.
    bool DevRowHidden(size_t i)
    {
        if (bmvr::g_PanelDevRows)
            return false;
        return IsDevRowAt(i) && !DevRowShownChanged(i);
    }

    // Rows whose default is not r.defF: per weapon / per lever model.
    bool RowOwnDefault(const Row& r, float& def)
    {
        if (bmvr::AmmoHudRowDefault(r.f, def) || bmvr::LeverGripRowDefault(r.f, def))
            return true;
        if (!r.f || (r.f != &bmvr::g_VmTuneSeatCm && r.f != &bmvr::g_VmTuneSeatDeg))
            return false;
        float cm = 0.f, deg = 0.f;
        bmvr::HeldWeaponSeatDefaults(cm, deg);
        def = r.f == &bmvr::g_VmTuneSeatCm ? cm : deg;
        return true;
    }
    // What a reset puts a Number / Choice row back to.
    float RowDefault(const Row& r)
    {
        float def = 0.f;
        return RowOwnDefault(r, def) ? def : r.defF;
    }

    int ResetTabRows(int tab)
    {
        std::vector<Row>& rows = Rows();
        size_t i = 0;
        for (int t = -1; i < rows.size(); ++i)
            if (PageStart(i) && ++t == tab)
                break;
        if (i >= rows.size())
            return 0;
        const char* tabName = rows[i].label;
        std::vector<std::string> toggles, cvars;
        int changed = 0;
        bool binds = false;
        for (++i; i < rows.size() && !PageStart(i) && rows[i].kind != RowKind::Close; ++i)
        {
            Row& r = rows[i];
            if (DevRowHidden(i))
                continue;   // hidden developer row: left as it is
            if (IsGameValueKey(r.key))
                continue;   // the game's own value: no default here
            if (r.kind == RowKind::Bind)
                binds = true;
            char cmd[96]{};
            if (r.kind == RowKind::Toggle && r.b && *r.b != r.defB)
            {
                *r.b = r.defB;
                if (IsEngineCmdKey(r.key))
                    toggles.emplace_back(r.key + 4);
                else if (IsEngineCvarKey(r.key))
                {
                    _snprintf(cmd, sizeof(cmd) - 1, "%s %d", r.key + 5, r.defB ? 1 : 0);
                    cvars.emplace_back(cmd);
                }
                Game::logMsg("VR settings reset: %s -> %s", r.label, r.defB ? "on" : "off");
                ++changed;
            }
            else if ((r.kind == RowKind::Number || r.kind == RowKind::Choice) && r.f && std::fabs(*r.f - RowDefault(r)) > 1e-4f)
            {
                *r.f = RowDefault(r);
                if (IsEngineCvarKey(r.key))
                {
                    _snprintf(cmd, sizeof(cmd) - 1, "%s %g", r.key + 5, *r.f);
                    cvars.emplace_back(cmd);
                }
                Game::logMsg("VR settings reset: %s -> %g", r.label, *r.f);
                ++changed;
            }
        }
        std::lock_guard<std::mutex> lock(g_EngCmdLock);
        for (std::string& c : toggles)
            g_EngCmds.push_back(std::move(c));
        for (std::string& c : cvars)
            g_EngCmds.push_back(std::move(c));
        if (binds)
        {
            bmvr::ResetBinds(g_PanelFamily);
            g_BindsChanged = true;
        }
        Game::logMsg("VR settings reset: tab %s back to defaults, %d rows changed%s", tabName, changed,
            binds ? " + buttons" : "");
        return changed;
    }

    struct PresetSet
    {
        const char* id;
        int count;                 // values per preset
        int def;                   // index of the built-in default (bmvr_flags.cpp)
        float* targets[5];
        int n;                     // presets in items
        struct { const char* name; float v[5]; } items[4];
    };
    // Items in order (one direction per click); the default is marked on the panel.
    const std::vector<PresetSet>& Presets()
    {
        static const std::vector<PresetSet> sets = {
            // FXAA 3.11 terms: sub-pixel smoothing, edge threshold, dark edge threshold.
            // Sharp keeps texture detail (about as sharp as the stock game); Smooth is
            // FXAA's own sub-pixel default with most edges treated (softer, calmer).
            // Stock = what the game itself sends (all 0: it never passes mat_fxaa_*).
            { "fxaa", 3, 0, { &bmvr::g_FxaaSubpixel, &bmvr::g_FxaaEdgeThreshold, &bmvr::g_FxaaEdgeThresholdMin }, 4,
              { { "Sharp", { 0.25f, 0.166f, 0.0833f } },
                { "Balanced", { 0.5f, 0.125f, 0.0625f } },
                { "Smooth", { 0.75f, 0.063f, 0.0312f } },
                { "Stock", { 0.f, 0.f, 0.f } } } },
            // Hand HUD placement: Up, Forward, Sideways, Tilt, Roll (size stays).
            { "hudspot", 5, 0, { &bmvr::g_HandHudUp, &bmvr::g_HandHudForward, &bmvr::g_HandHudSide, &bmvr::g_HandHudTilt, &bmvr::g_HandHudRoll }, 3,
              { { "On top", { 2.5f, -0.55f, 0.3f, -18.f, 14.f } },
                { "Back of hand", { 1.25f, -0.75f, 0.3f, 6.f, 116.f } },
                { "Palm", { 1.25f, -2.25f, 0.f, 6.f, -74.f } } } },
            // Cubemap reflection strength, walls/floors and props/NPCs.
            { "envmap", 2, 1, { &bmvr::g_EnvmapScaleWorld, &bmvr::g_EnvmapScaleModels, nullptr }, 3,
              { { "Full", { 1.f, 1.f, 0.f } },   // as in the game
                { "Balanced", { 0.4f, 0.8f, 0.f } },
                { "Subtle", { 0.2f, 0.5f, 0.f } } } },
        };
        return sets;
    }
    const PresetSet* FindPresetSet(const char* id)
    {
        for (const PresetSet& p : Presets())
            if (id && std::strcmp(p.id, id) == 0)
                return &p;
        return nullptr;
    }
    // Index of the preset the current values match, or -1 (custom).
    int PresetIndex(const PresetSet& p)
    {
        for (int i = 0; i < p.n; ++i)
        {
            bool match = true;
            for (int k = 0; k < p.count && match; ++k)
                match = std::fabs(*p.targets[k] - p.items[i].v[k]) <= 1e-3f;
            if (match)
                return i;
        }
        return -1;
    }
    struct StyleSet;
    const StyleSet* FindStyleSet(const char* id);
    std::string StyleText(const StyleSet& s);
    std::string PresetText(const Row& r)
    {
        if (const StyleSet* s = FindStyleSet(r.fmt))
            return StyleText(*s);
        const PresetSet* p = FindPresetSet(r.fmt);
        if (!p)
            return {};
        const int i = PresetIndex(*p);
        if (i < 0)
            return "Custom";
        return std::string(p->items[i].name) + (i == p->def ? " (default)" : "");
    }

    // Style presets with a kept Custom (Gunplay style, HUD style). A preset sets
    // the rows it covers; changing one of them shows Custom. Leaving Custom keeps
    // a copy of those rows (config key customKey), picking Custom brings it back,
    // so trying a preset never loses your own mix.
    // Gunplay style (docs plan bmvr-gunplay-presets, user 2026-12-05): Arcade =
    // button reloads; Casual = manual reloads as in 26768221.5 plus the newer
    // help; Simulation = every manual step (default, user 2026-12-08).
    // HUD style (user 2026-12-11): Standard = the built-in HUD, Compact = the
    // user's headset tuning (smaller ammo panels close to the gun, health 1.25,
    // no leading zeros). Health placement stays its own preset row.
    bool WriteConfigValues(const std::vector<std::pair<std::string, std::string>>& kv,
        const std::vector<std::string>& drop);
    struct StyleField { const char* key; bool* b; float* f; };
    struct StylePreset { const char* name; std::vector<float> v; };   // v < 0 = row not covered
    struct StyleSet
    {
        const char* id;
        const char* logName;
        std::vector<StyleField> fields;
        std::vector<StylePreset> presets;
        int def;                     // preset = the built-in defaults (bmvr_flags.cpp)
        std::string* custom;         // kept Custom copy
        const char* customKey;
    };
    std::vector<StyleSet>& StyleSetsBuiltIn();
    // Gun feel presets replaced by the developer "Save values as ..." rows
    // (bmvr::g_GunFeelSaved, config GunFeelLight/Standard/Heavy); applied again
    // when the config changes them (g_GunFeelSavedGen).
    void ApplyGunFeelSaved(std::vector<StyleSet>& sets)
    {
        static unsigned s_gen = 0;
        if (s_gen == bmvr::g_GunFeelSavedGen)
            return;
        s_gen = bmvr::g_GunFeelSavedGen;
        static std::vector<std::vector<float>> s_builtIn;
        for (StyleSet& s : sets)
        {
            if (std::strcmp(s.id, "gunfeel") != 0)
                continue;
            if (s_builtIn.empty())
                for (const StylePreset& p : s.presets)
                    s_builtIn.push_back(p.v);
            static const char* kSavedNames[3] = { "Light", "Standard", "Heavy" };   // g_GunFeelSaved order
            for (size_t i = 0; i < s.presets.size(); ++i)
            {
                s.presets[i].v = s_builtIn[i];
                int si = -1;
                for (int k = 0; k < 3; ++k)
                    if (std::strcmp(s.presets[i].name, kSavedNames[k]) == 0)
                        si = k;
                if (si < 0)
                    continue;
                const std::string& saved = bmvr::g_GunFeelSaved[si];
                size_t p = 0;
                int n = 0;
                while (p < saved.size())
                {
                    size_t e = saved.find(',', p);
                    if (e == std::string::npos)
                        e = saved.size();
                    const std::string item = saved.substr(p, e - p);
                    const size_t eq = item.find('=');
                    for (size_t k = 0; eq != std::string::npos && k < s.fields.size(); ++k)
                        if (item.compare(0, eq, s.fields[k].key) == 0 && std::strlen(s.fields[k].key) == eq)
                        {
                            s.presets[i].v[k] = static_cast<float>(std::atof(item.c_str() + eq + 1));
                            ++n;
                        }
                    p = e + 1;
                }
                if (n > 0)
                    Game::logMsg("VR settings: gun feel %s uses saved values (%d rows: %s)", s.presets[i].name, n, saved.c_str());
            }
        }
    }
    const std::vector<StyleSet>& StyleSets()
    {
        std::vector<StyleSet>& sets = StyleSetsBuiltIn();
        ApplyGunFeelSaved(sets);
        return sets;
    }
    std::vector<StyleSet>& StyleSetsBuiltIn()
    {
        static std::vector<StyleSet> sets = {
            { "gunplay", "gunplay",
              { { "PhysicalWeapons", &bmvr::g_PhysicalWeapons, nullptr },
                { "VrMagDiscard", &bmvr::g_VrMagDiscard, nullptr },
                { "ShotgunTwoShells", &bmvr::g_ShotgunTwoShells, nullptr },
                { "MagSlideIn", &bmvr::g_MagSlideIn, nullptr },
                { "MagCaptureEasy", &bmvr::g_MagCaptureEasy, nullptr },
                { "VrReloadGuides", &bmvr::g_VrReloadGuides, nullptr },
                { "ActionGrabAnyTime", &bmvr::g_ActionGrabAnyTime, nullptr },
                { "ChamberPlusOne", &bmvr::g_ChamberPlusOne, nullptr },
                { "AimMarker", nullptr, &bmvr::g_AimMarker } },
              // Stacked (user 2026-12-08): Arcade = every row off, Casual = physical .. reload guides,
              // Simulation = all of them (easy catch off = "precise fit" on) except two shells at once
              // (user 2026-12-12: one shell per push; a full tube + pump holds 9) and lost rounds
              // (user 2026-12-15: "Ejected magazines are lost" is off in every preset, players turn it on). Simulation's aim marker:
              // guns without sights (was off). Recoil moved to Gun feel (plan bmvr-gun-feel,
              // 2026-12-14); a kept Custom copy's VrRecoil is skipped (unknown key).
              //                physical discard 2shells slidein easy guides grabany +1  aim
              { { "Arcade",     { 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 2.f } },
                { "Casual",     { 1.f, 0.f, 1.f, 1.f, 1.f, 1.f, 0.f, 0.f, 2.f } },
                { "Simulation", { 1.f, 0.f, 0.f, 1.f, 0.f, 1.f, 1.f, 1.f, 1.f } } },
              2, &bmvr::g_WeaponPresetCustom, "WeaponPresetCustom" },
            // Gun feel (plan docs bmvr-gun-feel, 2026-12-14): Light = easy (no weight, soft recoil,
            // no climb, spread 0), Standard = default (the user's tuning + climb), Heavy = more of
            // everything (droop past 6, some spread one-handed). Starting values, tuned in the
            // headset; developer "Save values as ..." rows replace them from config (GunFeelSaved).
            { "gunfeel", "gun feel",
              { { "GunWeight", nullptr, &bmvr::g_GunWeight },
                { "GunWeightDroop", nullptr, &bmvr::g_GunWeightDroop },
                { "VrRecoil", &bmvr::g_VrRecoil, nullptr },
                { "VrRecoilScale", nullptr, &bmvr::g_VrRecoilScale },
                { "VrRecoilTwoHand", nullptr, &bmvr::g_VrRecoilTwoHand },
                { "RecoilClimb", nullptr, &bmvr::g_RecoilClimb },
                { "RecoilClimbTwoHand", nullptr, &bmvr::g_RecoilClimbTwoHand },
                { "RecoilClimbWander", nullptr, &bmvr::g_RecoilClimbWander },
                { "VrSpreadOneHand", nullptr, &bmvr::g_VrSpreadOneHand },
                { "VrSpreadTwoHand", nullptr, &bmvr::g_VrSpreadTwoHand },
                { "VrSpreadPistolOneHand", nullptr, &bmvr::g_VrSpreadPistolOneHand },
                { "VrSpreadPistolTwoHand", nullptr, &bmvr::g_VrSpreadPistolTwoHand } },
              // Legacy = what 26768221.7 shipped (no weight, fixed kick 1.0 / two hands 0.3, no
              // climb, the game's spread), first so it compares at a click (user 2026-12-14).
              //              weight droop recoil strength 2hands climb climb2 wander spr1 spr2 pis1 pis2
              { { "Legacy",   { 0.f,   0.f,  1.f,   1.f,     0.3f,  0.f,  0.f,   0.f,   1.f,  1.f, 1.f,  1.f } },
                { "Light",    { 0.f,   0.f,  1.f,   0.5f,    0.3f,  0.f,  0.f,   0.f,   0.f,  0.f, 0.f,  0.f } },
                { "Standard", { 0.5f,  6.f,  1.f,   1.f,     0.3f,  0.8f, 0.45f, 0.3f,  0.2f, 0.f, 0.f,  0.f } },
                { "Heavy",    { 1.f,   9.f,  1.f,   1.4f,    0.35f, 1.3f, 0.7f,  0.5f,  0.5f, 0.1f, 0.3f, 0.1f } } },
              2, &bmvr::g_GunFeelPresetCustom, "GunFeelPresetCustom" },
            { "hudstyle", "HUD style",
              { { "HandHudSize", nullptr, &bmvr::g_HandHudSize },
                { "AmmoHudLayout", nullptr, &bmvr::g_AmmoHudLayout },
                { "AmmoHudScale", nullptr, &bmvr::g_AmmoHudScale },
                { "HudLeadingZeros", nullptr, &bmvr::g_HudLeadingZeros } },
              // Retro (= Standard + weapon menu tape) removed 2026-12-15 (user: a look is not a HUD
              // placement); the tape look is the WEAPON MENU row "Weapon menu animations". A kept
              // Custom copy's WeaponMenuTapeFx is skipped (unknown key).
              //              health  ammo layout  ammo size  leading zeros
              { { "Standard", { 2.5f, 0.f, 1.f, 0.f } },
                { "Compact",  { 1.25f, 1.f, 1.f, 2.f } } },
              0, &bmvr::g_HudPresetCustom, "HudPresetCustom" },
        };
        return sets;
    }
    const StyleSet* FindStyleSet(const char* id)
    {
        for (const StyleSet& s : StyleSets())
            if (id && std::strcmp(s.id, id) == 0)
                return &s;
        return nullptr;
    }
    float StyleGet(const StyleField& f) { return f.b ? (*f.b ? 1.f : 0.f) : *f.f; }
    void StyleSetValue(const StyleField& f, float v)
    {
        if (v < 0.f)
            return;
        if (f.b)
            *f.b = v > 0.5f;
        else
            *f.f = v;
    }
    // Index of the preset the rows match, or -1 (Custom).
    int StyleIndex(const StyleSet& s)
    {
        for (size_t i = 0; i < s.presets.size(); ++i)
        {
            const std::vector<float>& v = s.presets[i].v;
            bool match = true;
            for (size_t k = 0; k < s.fields.size() && match; ++k)
                match = v[k] < 0.f || std::fabs(StyleGet(s.fields[k]) - v[k]) <= 1e-3f;
            if (match)
                return static_cast<int>(i);
        }
        return -1;
    }
    // "Key=value,Key=value" of the covered rows now.
    std::string StyleCustomNow(const StyleSet& s)
    {
        std::string out;
        for (const StyleField& f : s.fields)
        {
            char buf[64]{};
            _snprintf(buf, sizeof(buf) - 1, "%s%s=%g", out.empty() ? "" : ",", f.key, StyleGet(f));
            out += buf;
        }
        return out;
    }
    // Rows back from a saved copy (unknown keys skipped, missing ones left as they are).
    bool StyleRestoreCustom(const StyleSet& s, const std::string& saved)
    {
        int n = 0;
        size_t p = 0;
        while (p < saved.size())
        {
            size_t e = saved.find(',', p);
            if (e == std::string::npos)
                e = saved.size();
            const std::string item = saved.substr(p, e - p);
            const size_t eq = item.find('=');
            if (eq != std::string::npos)
                for (const StyleField& f : s.fields)
                    if (item.compare(0, eq, f.key) == 0 && std::strlen(f.key) == eq)
                    {
                        StyleSetValue(f, static_cast<float>(std::atof(item.c_str() + eq + 1)));
                        ++n;
                    }
            p = e + 1;
        }
        return n > 0;
    }
    // A saved Custom copy that is not just one of the presets.
    bool StyleHasCustom(const StyleSet& s)
    {
        if (s.custom->empty())
            return false;
        std::vector<float> saved;
        for (const StyleField& f : s.fields)
            saved.push_back(StyleGet(f));
        StyleRestoreCustom(s, *s.custom);
        const bool custom = StyleIndex(s) < 0;
        for (size_t k = 0; k < s.fields.size(); ++k)
            StyleSetValue(s.fields[k], saved[k]);
        return custom;
    }
    std::string StyleText(const StyleSet& s)
    {
        const int i = StyleIndex(s);
        if (i < 0)
            return "Custom";
        return std::string(s.presets[i].name) + (i == s.def ? " (default)" : "");
    }
    // A click: presets in order -> Custom (when a copy is kept) -> the first preset;
    // back (the row's "<", user 2026-12-14) walks the same ring the other way.
    void StyleNext(const StyleSet& s, bool back = false)
    {
        const int cur = StyleIndex(s);
        const int count = static_cast<int>(s.presets.size());
        if (back)
        {
            if (cur < 0)
                *s.custom = StyleCustomNow(s), WriteConfigValues({ { s.customKey, *s.custom } }, {}),
                    Game::logMsg("VR settings: %s Custom kept (%s)", s.logName, s.custom->c_str());
            if (cur == 0 && StyleHasCustom(s) && StyleRestoreCustom(s, *s.custom))
            {
                Game::logMsg("VR settings: %s preset = Custom (%s)", s.logName, s.custom->c_str());
                return;
            }
            const StylePreset& p = s.presets[cur <= 0 ? count - 1 : cur - 1];
            for (size_t k = 0; k < s.fields.size(); ++k)
                StyleSetValue(s.fields[k], p.v[k]);
            Game::logMsg("VR settings: %s preset = %s (%s)", s.logName, p.name, StyleCustomNow(s).c_str());
            return;
        }
        if (cur < 0)
        {
            // Leaving Custom: keep it (the panel's close only writes rows).
            *s.custom = StyleCustomNow(s);
            const bool ok = WriteConfigValues({ { s.customKey, *s.custom } }, {});
            Game::logMsg("VR settings: %s Custom kept (%s)%s", s.logName, s.custom->c_str(), ok ? "" : ", NOT saved");
        }
        const int next = cur < 0 ? 0 : cur + 1;
        if (next >= count)
        {
            if (StyleHasCustom(s) && StyleRestoreCustom(s, *s.custom))
            {
                Game::logMsg("VR settings: %s preset = Custom (%s)", s.logName, s.custom->c_str());
                return;
            }
        }
        const StylePreset& p = s.presets[next % count];
        for (size_t k = 0; k < s.fields.size(); ++k)
            StyleSetValue(s.fields[k], p.v[k]);
        Game::logMsg("VR settings: %s preset = %s (%s)", s.logName, p.name, StyleCustomNow(s).c_str());
    }
    // Straight to preset i (setup wizard cards); a Custom mix is kept as in StyleNext.
    void StylePick(const StyleSet& s, int i)
    {
        const int cur = StyleIndex(s);
        if (cur == i)
            return;
        if (cur < 0)
        {
            *s.custom = StyleCustomNow(s);
            const bool ok = WriteConfigValues({ { s.customKey, *s.custom } }, {});
            Game::logMsg("VR settings: %s Custom kept (%s)%s", s.logName, s.custom->c_str(), ok ? "" : ", NOT saved");
        }
        const StylePreset& p = s.presets[i];
        for (size_t k = 0; k < s.fields.size(); ++k)
            StyleSetValue(s.fields[k], p.v[k]);
        Game::logMsg("VR settings: %s preset = %s (%s)", s.logName, p.name, StyleCustomNow(s).c_str());
    }
    // Changed marks with presets (user 2026-12-14): a preset row is amber when it is
    // not on its default preset; the rows it covers are amber only under Custom (then
    // against their defaults = the default preset), not because another preset set them.
    // -1 = row covered by no preset; else 1 when its preset row shows a named preset.
    int PresetCoverMatched(const Row& r)
    {
        for (const StyleSet& s : StyleSets())
            for (const StyleField& f : s.fields)
                if ((f.b && f.b == r.b) || (f.f && f.f == r.f))
                    return StyleIndex(s) >= 0 ? 1 : 0;
        for (const PresetSet& p : Presets())
            for (int k = 0; k < p.count; ++k)
                if (p.targets[k] && p.targets[k] == r.f)
                    return PresetIndex(p) >= 0 ? 1 : 0;
        return -1;
    }
    bool PresetRowChanged(const Row& r)
    {
        if (const StyleSet* s = FindStyleSet(r.fmt))
            return StyleIndex(*s) != s->def;
        if (const PresetSet* p = FindPresetSet(r.fmt))
            return PresetIndex(*p) != p->def;
        return false;
    }

    // Name of a Choice row's current value ("" if out of range).
    std::string ChoiceText(const Row& r)
    {
        if (!r.f || !r.fmt || r.step <= 0.f)
            return {};
        if (*r.f == kEngUnread && IsGameValueKey(r.key))
            return "not read";
        int idx = static_cast<int>(std::lround((*r.f - r.lo) / r.step));
        const char* p = r.fmt;
        while (idx > 0 && *p)
        {
            if (*p++ == '|')
                --idx;
        }
        if (idx != 0 || !*p)
        {
            char buf[32]{};
            _snprintf(buf, sizeof(buf) - 1, "%g", *r.f);
            return buf;
        }
        if (*p == '~')   // developer option marker (ChoiceOptions)
            ++p;
        const char* e = std::strchr(p, '|');
        std::string name = e ? std::string(p, e) : std::string(p);
        // A Dynamic grab zone: which weapon it holds now.
        for (int z = 0; z < bmvr::kGestureWeaponZoneCount; ++z)
            if (r.f == &bmvr::g_GestureRight[z] && std::lround(*r.f) == bmvr::kGestureDynamic)
            {
                // The weapon's own option label ("MP5"): option w + 1 (after Off).
                const int w = bmvr::GestureWeaponAt(z);
                const char* o = r.fmt;
                for (int i = 0; i < w + 1 && o; ++i)
                    o = std::strchr(o, '|') ? std::strchr(o, '|') + 1 : nullptr;
                const char* oe = o ? std::strchr(o, '|') : nullptr;
                name += w >= 0 && o ? " (" + (oe ? std::string(o, oe) : std::string(o)) + ")" : " (empty)";
            }
        if (g_DefaultsCaptured && std::lround((*r.f - r.lo) / r.step) == std::lround((r.defF - r.lo) / r.step))
            name += GameVideoIndex(r.key) >= 0 ? " (recommended)" : " (default)";
        return name;
    }

    // Tab shown on the panel; kept while the game runs.
    int g_Tab = 0;
    // Distance the open panel was placed at (PanelDistanceHu at open / last relayout).
    float g_LatchDistHu = 0.f;

    // Each tab's rows split into two columns at the section heading that best
    // halves that tab's height. The panel is as tall as the tallest tab, so it
    // does not change size or move when you switch tabs. Tab buttons sit in a
    // bar under the title, Close at the bottom of every tab. The row table is
    // fixed, so this is built once.
    // Rows under a DevSection are left out (tab -2) while developer rows are off; the layout is
    // rebuilt when that switch changes, so the panel shrinks to the tallest visible tab.
    struct Layout
    {
        std::vector<int> tab, col, top, x0, x1;   // tab -1 = shown on every tab, -2 = hidden
        std::vector<int> folded;                  // per heading: rows folded away (0 = open)
        int tabCount = 0;             // pages (PageStart)
        std::vector<char> subBar;     // per page: its tab shows the subtab bar
        int closeTop = 0;   // of the tab shown (GetLayout sets it per tab)
        int bottom = 0;
        std::vector<int> tabContent;  // content bottom per tab
        int contentMax = 0;           // tallest tab
    };
    Layout BuildLayout(bool devRows)
    {
        const auto& rows = Rows();
        const int n = static_cast<int>(rows.size());
        Layout out;
        out.tab.assign(n, -1);
        out.col.assign(n, 0);
        out.top.assign(n, 0);
        out.x0.assign(n, 0);
        out.x1.assign(n, 0);
        out.folded.assign(n, 0);
        std::vector<int> tabRows;
        int mainTabs = 0;
        for (int i = 0; i < n; ++i)
            if (PageStart(i))
            {
                tabRows.push_back(i);
                mainTabs += rows[i].kind == RowKind::Tab ? 1 : 0;
            }
        out.tabCount = static_cast<int>(tabRows.size());
        // Developer-only rows: everything from a DevSection to the next heading/tab.
        std::vector<bool> hidden(n, false);
        bool inDev = false;
        for (int i = 0; i < n; ++i)
        {
            const RowKind k = rows[i].kind;
            if (k == RowKind::Tab || k == RowKind::SubTab || k == RowKind::Close || k == RowKind::Section)
                inDev = false;
            else if (k == RowKind::DevSection)
                inDev = true;
            // Picture shown: the hand's Bind and fixed rows are its card lines instead.
            const int hand = RowHand(rows[i]);
            hidden[i] = ((inDev || IsDevRow(rows[i])) && !IsHeading(k) && !devRows && !DevRowShownChanged(i))
                || k == RowKind::ColumnBreak
                || (k == RowKind::Bind && BindRowHidden(rows[i]))
                || (k == RowKind::BindPicture && !PictureShown(hand))
                || (k != RowKind::BindPicture && hand >= 0 && PictureShown(hand))
                || IsGestureSlotRow(rows[i])    // the figure's card lines
                || (k == RowKind::Info && rows[i].fmt && std::strcmp(rows[i].fmt, "gunhand_note") == 0 && !GunHandNoteShown());
        }
        // A section heading whose rows are all hidden (developer rows) goes too.
        for (int i = 0; i < n; ++i)
        {
            if (!IsHeading(rows[i].kind) || hidden[i])
                continue;
            bool any = false;
            for (int j = i + 1; j < n; ++j)
            {
                const RowKind k = rows[j].kind;
                if (IsHeading(k) || k == RowKind::Tab || k == RowKind::SubTab || k == RowKind::Close || k == RowKind::ColumnBreak)
                    break;
                if (!hidden[j])
                {
                    any = true;
                    break;
                }
            }
            if (!any)
                hidden[i] = true;
        }
        // Subtabs with nothing to show go (developer rows off: only those with a changed
        // row stay), and with one page left the whole bar.
        out.subBar.assign(tabRows.size(), 0);
        for (int t = 0; t < out.tabCount;)
        {
            int end = t + 1;
            while (end < out.tabCount && rows[tabRows[end]].kind == RowKind::SubTab)
                ++end;
            std::vector<int> shown;   // SubTab rows
            for (int p = t; p < end; ++p)
            {
                const int sub = tabRows[p] + (p == t ? 1 : 0);
                if (rows[sub].kind != RowKind::SubTab)
                    continue;
                bool any = p == t;
                for (int i = sub + 1; i < n && !any && !PageStart(i) && rows[i].kind != RowKind::Close; ++i)
                    any = !hidden[i];
                out.tab[sub] = -2;
                hidden[sub] = true;   // placed here, not with the page's rows
                if (any)
                    shown.push_back(sub);
            }
            if (shown.size() > 1)
            {
                const int k = static_cast<int>(shown.size());
                const int w = (kTexW - 80 - (k - 1) * kSubTabGapPx) / k;
                for (int j = 0; j < k; ++j)
                {
                    out.tab[shown[j]] = t;
                    out.top[shown[j]] = kContentTop;
                    out.x0[shown[j]] = 40 + j * (w + kSubTabGapPx);
                    out.x1[shown[j]] = out.x0[shown[j]] + w;
                }
                for (int p = t; p < end; ++p)
                    out.subBar[p] = 1;
            }
            t = end;
        }
        // Folded headings (developer rows on only): their shown rows go, the heading stays.
        if (devRows)
            for (int i = 0; i < n; ++i)
            {
                if (!IsHeading(rows[i].kind) || hidden[i] || !SectionFolded(rows[i].label))
                    continue;
                for (int j = i + 1; j < n; ++j)
                {
                    const RowKind k = rows[j].kind;
                    if (IsHeading(k) || k == RowKind::Tab || k == RowKind::SubTab || k == RowKind::Close)
                        break;
                    if (k == RowKind::ColumnBreak || hidden[j])
                        continue;
                    hidden[j] = true;
                    ++out.folded[i];
                }
            }
        const int tabW = mainTabs > 0 ? (kTexW - 80 - (mainTabs - 1) * kTabGapPx) / mainTabs : 0;
        int mainTab = 0;
        int contentBottom = kContentTop;
        std::string colLog;   // per tab: left/right column px (log on change)
        for (int t = 0; t < out.tabCount; ++t)
        {
            const int ti = tabRows[t];
            if (rows[ti].kind == RowKind::Tab)
            {
                out.top[ti] = kHeaderPx;
                out.x0[ti] = 40 + mainTab++ * (tabW + kTabGapPx);
                out.x1[ti] = out.x0[ti] + tabW;
            }
            const int top0 = kContentTop + (out.subBar[t] ? kSubTabPx + 20 : 0);
            const int first = ti + 1;
            int last = first;   // one past this tab's rows
            while (last < n && !PageStart(last) && rows[last].kind != RowKind::Close)
                ++last;
            int total = 0;
            for (int i = first; i < last; ++i)
                total += hidden[i] ? 0 : RowHeight(rows[i]);
            int split = last, best = total, acc = 0;
            int forced = -1;
            // A break with nothing shown after it (developer rows off) does not count.
            bool shownAfter = false;
            for (int i = last - 1; i >= first && forced < 0; --i)
            {
                if (rows[i].kind == RowKind::ColumnBreak && shownAfter)
                    forced = i;
                shownAfter = shownAfter || !hidden[i];
            }
            for (int i = first; i < last && forced < 0; ++i)
            {
                if (hidden[i])
                    continue;
                if (i > first && IsHeading(rows[i].kind))
                {
                    const int worst = acc > total - acc ? acc : total - acc;
                    if (worst < best)
                    {
                        best = worst;
                        split = i;
                    }
                }
                acc += RowHeight(rows[i]);
            }
            if (forced >= 0)
                split = forced;
            int y[2] = { top0, top0 };
            for (int i = first; i < last; ++i)
            {
                if (hidden[i])
                {
                    if (rows[i].kind != RowKind::SubTab)
                        out.tab[i] = -2;
                    continue;
                }
                const int c = i < split ? 0 : 1;
                // A gap above every heading but a column's first, so a new
                // section reads as one (user 2026-11-19).
                if (IsHeading(rows[i].kind) && y[c] > top0)
                    y[c] += kSectionGapPx;
                out.tab[i] = t;
                out.col[i] = c;
                out.top[i] = y[c];
                y[c] += RowHeight(rows[i]);
            }
            // The two controller headings start level, whatever sits above
            // them (user: the left controller sat a row lower than the right).
            {
                int head[2] = { -1, -1 };
                for (int i = first; i < last; ++i)
                    if (out.tab[i] == t && rows[i].fmt)
                    {
                        if (std::strcmp(rows[i].fmt, "bind_head_left") == 0)
                            head[out.col[i]] = i;
                        else if (std::strcmp(rows[i].fmt, "bind_head_right") == 0)
                            head[out.col[i]] = i;
                    }
                if (head[0] >= 0 && head[1] >= 0)
                {
                    const int lowCol = out.top[head[0]] < out.top[head[1]] ? 0 : 1;
                    const int delta = std::abs(out.top[head[0]] - out.top[head[1]]);
                    if (delta > 0)
                    {
                        for (int i = head[lowCol]; i < last; ++i)
                            if (out.tab[i] == t && out.col[i] == lowCol)
                                out.top[i] += delta;
                        y[lowCol] += delta;
                    }
                }
            }
            const int tabBottom = (std::max)({ top0, y[0], y[1] });
            out.tabContent.push_back(tabBottom);
            colLog += std::string(colLog.empty() ? "" : ", ") + rows[ti].label + " " + std::to_string(y[0] - kContentTop)
                + "/" + std::to_string(y[1] - kContentTop);   // with the subtab bar
            contentBottom = (std::max)(contentBottom, tabBottom);
        }
        out.contentMax = contentBottom;
        {
            static std::string s_logged[2];
            std::string& was = s_logged[devRows ? 1 : 0];
            if (was != colLog)
            {
                was = colLog;
                Game::logMsg("VR panel columns (px, developer rows %s): %s", devRows ? "on" : "off", colLog.c_str());
            }
        }
        out.closeTop = contentBottom + 16;
        out.bottom = out.closeTop + kRowPx;
        for (int i = 0; i < n; ++i)
        {
            if (IsTuneRow(rows[i]))
            {
                out.top[i] = 12;
                out.x0[i] = kTuneX0;
                out.x1[i] = kTexW - 40;
                continue;
            }
            if (r_IsTabReset(rows[i]))
            {
                out.top[i] = out.closeTop;
                out.x0[i] = kTabResetX0;
                out.x1[i] = kTabResetX1;
                continue;
            }
            if (rows[i].kind != RowKind::Close)
                continue;
            out.top[i] = out.closeTop;
            out.x0[i] = 0;
            out.x1[i] = kTexW;
        }
        return out;
    }
    // ---- First-start setup wizard ----
    // Pages over the same settings as the tabs: each page shows some of the
    // panel's own rows (left column, what they do at the right) through a layout
    // of its own, plus big choice cards and Back / Skip / Next. Clicks on rows
    // take the normal path, so a page and its tab cannot disagree.
    // Order (user 2026-12-22): comfort first, then how to play, then what the buttons and body spots do.
    enum WizPage { kWizWelcome, kWizComfort, kWizMovement, kWizGuns, kWizControls, kWizGestures, kWizReady, kWizPages };
    static_assert(kWizGuns == 3, "WizNeedsGunPick");
    const char* const kWizTitle[kWizPages] = { "WELCOME TO BLACK MESA VR", "COMFORT", "MOVEMENT", "GUNS AND ITEMS", "CONTROLS", "GESTURES", "READY" };
    const char* const kWizIntro[kWizPages] = {
        nullptr,   // WizIntro: names the pointing hand
        "Get comfortable. Not sure about one? The settings shown now are fine for most players.",
        "How do you want to turn and walk?",
        "How much of handling a gun do you want to do yourself?",
        "These are your buttons. Click a line in a card to change what it does, or pick another preset.",
        "Spots on your body: bring a hand to one and squeeze the grip. A spot lights up here while your hand is in it.\n"
        "Click a line to change what it does. Spot in the wrong place? Hold the grip in it and move it.",
        "You are all set. Good to know:",
    };
    // The pointer is on the gun hand, so it changes sides with the first choice.
    const char* WizIntro(int page)
    {
        if (page != kWizWelcome)
            return kWizIntro[page];
        return bmvr::g_LeftHanded
            ? "A few quick choices first. Aim at one with your left controller and pull the trigger to pick it.\nWhich hand do you want to shoot with?"
            : "A few quick choices first. Aim at one with your right controller and pull the trigger to pick it.\nWhich hand do you want to shoot with?";
    }
    struct WizRow { int page; const char* id; const char* help; };   // id = config key, or label of a row without one
    const WizRow kWizRows[] = {
        { kWizMovement, "SnapTurnAngle", "Snap turning: how far one flick turns you." },
        { kWizMovement, "TurnSpeed", "Smooth turning: how fast the stick turns you." },
        { kWizMovement, "WalkDir", "Head: stick forward walks where you look.\nMove hand: it walks where your walking-stick hand points." },
        { kWizComfort, "HeightOffset", "Playing seated? Raise your view until you feel\nas tall as you should be." },
        { kWizComfort, "PhysicalCrouch", "Duck in real life to crouch in the game. Leave it off when\nseated. The crouch button works either way." },
        { kWizComfort, "FollowRideYaw", "On: your view turns along when a train takes a corner.\nOff: you keep facing the same way. Try off if rides feel bad." },
        { kWizComfort, "FollowScriptedCamera", "On: cutscenes that move the camera move your view too.\nTry off if those scenes feel bad." },
        { kWizComfort, "MenuRoomFront", "On: the main and pause menu open at the front of\nyour play area. Off: they open where you are looking." },
        { kWizGuns, "AimMarker", "Shows where your gun points. Each style above sets its own;\nchange it here if you like." },
        { kWizGuns, "PickupMode", "Grabbing: point a free hand at an item until it glows, press\nUse and it flies to you. Both: walking over it works too." },
        { kWizControls, "Preset", "Ready-made button layouts." },
    };
    // Choice cards; `lines` split at '\n'.
    struct WizCard { int page; const char* title; const char* lines; };
    const WizCard kWizCards[] = {
        { kWizWelcome, "Left hand", "Gun in your left hand.\nThe sticks, the buttons and this\npointer change sides too." },
        { kWizWelcome, "Right hand", "Gun in your right hand.\nWalk with the left stick,\nturn with the right stick." },
        { kWizMovement, "Smooth turning", "The stick turns you evenly, as in a flat game.\nCan feel uneasy if you are new to VR." },
        { kWizMovement, "Snap turning", "Each flick of the stick turns you in one step.\nEasier on the stomach." },
        { kWizGuns, "Arcade", "Reload with a button press.\nRed dot to aim with.\nNothing to learn, all action." },
        { kWizGuns, "Casual", "Magazines, bolts and pumps by\nhand, but forgiving: parts fit easily\nand your hand only grabs them\nwhen a reload needs it.\nRed dot to aim with." },
        { kWizGuns, "Simulation", "The same steps, but strict:\nmagazines need a precise fit, and\nyou can grab the bolt or magazine\nany time, also by accident.\nAim with the gun's own sights." },
    };
    constexpr int kWizCardCount = static_cast<int>(sizeof(kWizCards) / sizeof(kWizCards[0]));
    // Hover ids of what is not a row: kWizElem + card index, and the bottom buttons.
    constexpr int kWizElem = 2000, kWizBack = 2100, kWizSkip = 2101, kWizNext = 2102;
    constexpr int kWizIntroY = kHeaderPx + 4;
    constexpr int kWizCardY = kContentTop + 32, kWizCardH = 384;
    constexpr int kWizRowPitch = 112;
    constexpr int kWizNavH = 88;
    // READY page: "<button>" + what it does; filled on the game thread when the page opens.
    struct WizReadyLine { char button[64]; char what[160]; };
    WizReadyLine g_WizReady[5] = {};

    bool WizHasCards(int page) { return page == kWizWelcome || page == kWizMovement || page == kWizGuns; }
    int WizRowsY(int page) { return WizHasCards(page) ? kWizCardY + kWizCardH + 72 : kContentTop + 32; }
    int WizFindRow(const char* id)
    {
        const auto& rows = Rows();
        for (int pass = 0; pass < 2; ++pass)
            for (int i = 0; i < static_cast<int>(rows.size()); ++i)
            {
                const char* v = pass == 0 ? rows[i].key : rows[i].label;
                if (v && !IsHeading(rows[i].kind) && std::strcmp(v, id) == 0)
                    return i;
            }
        return -1;
    }
    // Card `i`'s choice is the one set now.
    bool WizCardOn(int i)
    {
        const WizCard& c = kWizCards[i];
        const bool first = i == 0 || kWizCards[i - 1].page != c.page;
        if (c.page == kWizWelcome)
            return bmvr::g_LeftHanded == first;   // left hand = left card (user 2026-12-22)
        if (c.page == kWizMovement)
            return bmvr::g_SnapTurning != first;
        if (!g_WizGunPicked)
            return false;
        const StyleSet* s = FindStyleSet("gunplay");
        const int at = s ? StyleIndex(*s) : -1;
        return at >= 0 && std::strcmp(s->presets[at].name, c.title) == 0;
    }
    // One layout per page, all the same height, so the buttons at the bottom stay
    // put and nothing is rebuilt under the render thread when the page changes.
    // Page rows get tab 0 (OpenSetupWizard shows tab 0), all others are hidden.
    const Layout& WizLayout(int page, int want)
    {
        static Layout s_l[kWizPages];
        static int s_for = -1;
        if (s_for == want)
            return s_l[page];
        const auto& rows = Rows();
        const int n = static_cast<int>(rows.size());
        int content = PickerGridY() + ((bmvr::kBindActionCount + kPickerCols - 1) / kPickerCols) * (kPickerCellH + kPickerGap)
            + 16 + kPickerCellH + 16;
        for (int p = 0; p < kWizPages; ++p)
        {
            Layout& l = s_l[p];
            l.tab.assign(n, -2);
            for (std::vector<int>* v : { &l.col, &l.top, &l.x0, &l.x1, &l.folded })
                v->assign(n, 0);
            int y = WizRowsY(p);
            for (const WizRow& w : kWizRows)
            {
                const int i = w.page == p ? WizFindRow(w.id) : -1;
                if (i < 0)
                    continue;
                l.tab[i] = 0;
                l.top[i] = y;
                y += kWizRowPitch;
            }
            if (p == kWizControls)
            {
                // Both controllers as on the CONTROLS tab (pictures, or the button
                // list), without its other sections.
                const Layout base = BuildLayout(false);
                int col = -1, cy[2] = { y, y };
                for (int i = 0; i < n; ++i)
                {
                    const Row& r = rows[i];
                    if (IsHeading(r.kind) || r.kind == RowKind::Tab)
                        col = !r.fmt ? -1 : std::strcmp(r.fmt, "bind_head_left") == 0 ? 0
                            : std::strcmp(r.fmt, "bind_head_right") == 0 ? 1 : -1;
                    if (col < 0 || base.tab[i] < 0 || r.kind == RowKind::ColumnBreak || IsDevRowAt(static_cast<size_t>(i)))
                        continue;
                    l.tab[i] = 0;
                    l.col[i] = col;
                    l.top[i] = cy[col];
                    cy[col] += RowHeight(r);
                }
                y = (std::max)(cy[0], cy[1]);
            }
            if (p == kWizGestures)
            {
                // The GESTURES tab's body figure with its cards, both columns.
                for (int i = 0; i < n; ++i)
                    if (rows[i].kind == RowKind::GestureFigure)
                    {
                        l.tab[i] = 0;
                        l.col[i] = rows[i].fmt && rows[i].fmt[0] == 'R' ? 1 : 0;
                        l.top[i] = y;
                    }
                y += kGestureFigureH;
            }
            content = (std::max)(content, y);
        }
        for (Layout& l : s_l)
        {
            l.contentMax = content;
            l.closeTop = content + 16;
            l.bottom = l.closeTop + kWizNavH + 8;
        }
        s_for = want;
        return s_l[page];
    }

    int LayoutWant()
    {
        // Rebuilt when developer rows or the detected controller (its buttons) change.
        return (bmvr::g_PanelDevRows ? 1 : 0) | static_cast<int>(g_PanelFamily << 1)
            | static_cast<int>(((g_PanelRaw[0] >> 16) & 0xF) << 8) | static_cast<int>(((g_PanelRaw[1] >> 16) & 0xF) << 12)
            | (PictureShown(0) ? 1 << 16 : 0) | (PictureShown(1) ? 1 << 17 : 0)
            | (bmvr::MoveStickRight(g_PanelFamily) ? 1 << 18 : 0) | (GunHandNoteShown() ? 1 << 19 : 0);
    }
    // Content bottom every tab shares: the tallest tab without developer rows.
    // With developer rows on, only a tab that grows past it (DEBUG) makes the
    // panel taller while it is shown; the other tabs keep their normal size
    // and distance (user, 2026-11-18: dev rows made every tab small).
    int g_BaseContent = 0;
    const Layout& GetLayout()
    {
        static Layout l;
        static int s_builtFor = -1;
        static int s_tabFor = -1;
        const int want = LayoutWant();
        if (const int wiz = g_Wiz; wiz >= 0)
            return WizLayout(wiz, want);
        // Changed developer rows shown with "Show developer rows" off: how many
        // (re-counted at most every 200 ms) and the open count that clears them.
        static int s_devSig = 0, s_devSigFor = -1;
        static DWORD s_devSigMs = 0;
        if (!bmvr::g_PanelDevRows && (GetTickCount() - s_devSigMs > 200 || s_devSigMs == 0))
        {
            s_devSigMs = GetTickCount();
            int c = 0;
            const size_t n = Rows().size();
            for (size_t i = 0; i < n; ++i)
                if (IsDevRowAt(i) && DevRowShownChanged(i))
                    ++c;
            s_devSig = c * 4096 + (g_DevShownGen & 4095);
        }
        if (s_devSigFor != s_devSig)
        {
            s_devSigFor = s_devSig;
            s_builtFor = -1;
        }
        static int s_foldFor = -1;
        if (s_foldFor != g_FoldGen)
        {
            s_foldFor = g_FoldGen;
            s_builtFor = -1;
        }
        if (s_builtFor != want)
        {
            // Bit 0 only: the other bits are the controller (was want != 0, so
            // developer rows showed once a controller was detected).
            l = BuildLayout((want & 1) != 0);
            g_BaseContent = (want & 1) != 0 ? BuildLayout(false).contentMax : l.contentMax;
            s_builtFor = want;
            s_tabFor = -1;
        }
        if (s_tabFor != g_Tab)
        {
            s_tabFor = g_Tab;
            const int own = g_Tab >= 0 && g_Tab < static_cast<int>(l.tabContent.size()) ? l.tabContent[g_Tab] : l.contentMax;
            l.closeTop = (std::max)(g_BaseContent, own) + 16;
            l.bottom = l.closeTop + kRowPx;
            const auto& rows = Rows();
            for (int i = 0; i < static_cast<int>(rows.size()); ++i)
                if (rows[i].kind == RowKind::Close || r_IsTabReset(rows[i]))
                    l.top[i] = l.closeTop;
        }
        return l;
    }
    int RowTop(int index) { return GetLayout().top[index]; }
    int RowX(int index) { return GetLayout().col[index] * kColW; }
    bool RowVisible(int index)
    {
        const int t = GetLayout().tab[index];
        if (Rows()[index].kind == RowKind::SubTab)
            return g_Wiz < 0 && t >= 0 && t == TabPage(g_Tab);
        return t == -1 || t == g_Tab;
    }
    // Rows that only act while another setting allows it (user, 2026-11-18:
    // "Physical weapons (beta)" off with everything under it reading ON looked
    // wrong): drawn dim and not clickable until the setting they depend on is on.
    bool RowDisabled(const Row& r)
    {
        const char* k = r.key ? r.key : r.fmt;
        if (!k || r.kind == RowKind::Bind || r.kind == RowKind::Info)
            return false;
        auto is = [k](std::initializer_list<const char*> keys) {
            for (const char* key : keys)
                if (std::strcmp(k, key) == 0)
                    return true;
            return false;
        };
        using namespace bmvr;
        if (IsGameValueKey(r.key))
            return r.f && *r.f == kEngUnread;   // not read (or the game no longer has it)
        if (is({ "HevrStretch", "HevrAdaptiveReach" }))
            return !g_HevrNativeBody || !g_HevrShowArms;
        if (is({ "HevrTiptoe" }))
            return !g_HevrNativeBody || !g_HevrBank;
        if (r.key && std::strncmp(r.key, "Hevr", 4) == 0 && r.b != &g_HevrNativeBody)
            return !g_HevrNativeBody;
        if (is({ "game_video_fix" }))
            return GameVideoCount(2) == 0;
        if (is({ "AimMarker" }))
            return WizNeedsGunPick();   // the style picked sets it
        if (is({ "PickupGlow" }))
            return !PickupGrabOn();
        if (is({ "SnapTurnAngle" }))
            return !g_SnapTurning;
        if (is({ "TurnSpeed" }))
            return g_SnapTurning;
        if (is({ "LadderBodyFollowsArms", "LadderCentreHead", "LadderGunHand", "LadderHandBack", "LadderHandWrap", "LadderPullOver" }))
            return !LaddersByHand();
        if (is({ "ValveHandTurnDeg" }))
            return !ValvesByHand();
        if (is({ "DoorPushHand", "DoorPushGun", "DoorPushBody", "DoorPushGapHu", "DoorBodyGapHu", "DoorFriction", "DoorDrag", "DoorMaxSpeed", "DoorBarKick", "DoorThrow", "DoorHandSmash" }))
            return !DoorsByHand();
        if (is({ "PhysicalTramLever", "XenLeverLength", "XenLeverBump", "XenLeverGrab" }))
            return !LeversByHand();
        if (is({ "ButtonFingerStraight", "ButtonThumbCurl", "ButtonPressDepth", "ButtonFingerBaseBend", "ButtonFingerBaseSide", "ButtonFingerBaseTwist", "ButtonFingerMidBend", "ButtonFingerMidSide", "ButtonFingerMidTwist", "ButtonFingerTipBend", "ButtonFingerTipSide", "ButtonFingerTipTwist", "ButtonSlamSpeed" }))
            return !ButtonsByHand();   // charger hand/palm rows (ButtonFlat*, ButtonPalm*) stay: chargers are always on
        if (is({ "VentSmashSpeed", "VentSmashDamage" }))
            return !g_PhysicalVents;
        if (is({ "PropSmashSpeed", "PropSmashThrowSpeed", "PropSmashLightSpeed" }))
            return !g_PropSmash;
        if (is({ "XenLeverTipCm" }))
            return !LeversByHand() || !g_XenLeverGrab;
        if (is({ "OffhandGunCollision" }))
            return !g_WeaponCollision;
        if (is({ "PhysicalCrouchDropCm" }))
            return !g_PhysicalCrouch;
        if (is({ "RoomscaleDeadzoneCm", "RoomscaleLean" }))
            return !g_Roomscale;
        if (is({ "RoomscaleLeanCm", "RoomscaleCloser" }))
            return !g_Roomscale || !g_RoomscaleLean;
        if (is({ "RoomscaleCloserGapCm", "RoomscaleCloserPlainGapCm", "RoomscaleCloserUseM" }))
            return !g_Roomscale || !g_RoomscaleLean || !g_RoomscaleCloser;
        if (is({ "DamageFlashStrength" }))
            return !g_DamageFlash;
        if (is({ "HandHudSize", "HandHudUp", "HandHudForward", "HandHudSide", "HandHudTilt", "HandHudRoll", "AmmoHudLayout", "AmmoHudScale", "HudLeadingZeros" }))
            return !g_HandHud;
        if (is({ "VrMagDiscard", "VrClipHandPose", "VrClipHandSnap", "VrClipHandRpg", "VrClipHandRpgFlip", "VrReloadGuides", "ShotgunTwoShells", "ChamberPlusOne", "MagSlideIn", "MagCaptureEasy",
                "CrossbowLeftHandle", "ActionGrabAnyTime", "FastFireAfterReload", "ShotgunSlamFire" }))
            return !g_PhysicalWeapons;
        if (is({ "MotionSmoothingStrength" }))
            return !g_MotionSmoothing;
        if (is({ "VirtualStockXen" }))
            return g_VirtualStock < 0.5f;
        if (is({ "ScopeMotionSmoothingStrength" }))
            return g_ScopeMotionSmoothing < 0.5f;
        if (is({ "VrRecoilScale", "VrRecoilTwoHand", "RecoilClimb", "RecoilClimbTwoHand", "RecoilClimbShots", "RecoilClimbWander" }))
            return !g_VrRecoil;
        if (is({ "GunWeightTwoHand", "GunWeightCrisp", "GunWeightDroop", "GunWeightLift", "RecoilReturn", "GunWeightReleaseHold" }))
            return g_GunWeight <= 0.f;
        if (is({ "GunWeightReleaseSec" }))
            return g_GunWeight <= 0.f || !g_GunWeightReleaseHold;
        if (is({ "VrCrosshairScale" }))
            return AimMarkerMode() == 0;
        if (is({ "VrAimDotWorld" }))
            return AimMarkerMode() == 0 || !g_VrCrosshairDot;
        if (is({ "VrAimDotWorldGlow", "VrAimDotWorldGlowSize", "VrAimDotWorldContrast", "VrAimDotWorldSolid" }))
            return AimMarkerMode() == 0 || !g_VrCrosshairDot || !g_VrAimDotWorld;
        if (is({ "VrLaserWidth", "VrBeamWorld" }))
            return !AimLaserBeamOn();
        if (is({ "VrLaserUnderWater", "VrLaserFog" }))
            return AimMarkerMode() == 0 || !((g_VrAimDotWorld && g_VrCrosshairDot) || (AimLaserBeamOn() && g_VrBeamWorld));
        if (is({ "VrBeamWorldCore", "VrBeamWorldGlow", "VrBeamWorldGlowSize", "VrBeamWorldHaze", "VrBeamWorldHazeCm", "VrBeamWorldDust", "VrBeamWorldDustSize", "VrBeamWorldDustLight", "VrBeamWorldDrift" }))
            return !AimLaserBeamOn() || !g_VrBeamWorld;
        if (is({ "LastShotHapticStrength" }))
            return g_LastShotHaptic < 0.5f;
        if (is({ "DryFireHapticStrength" }))
            return g_DryFireHaptic < 0.5f;
        if (is({ "ThrowScale", "ThrowStroke" }))
            return !g_VrHandThrow;
        if (is({ "FoveatedInner", "FoveatedMid", "FoveatedSoftEdge" }))
            return g_Foveated < 0.5f;
        if (is({ "AlphaToCoverage", "MsaaParticles1x" }))
            return g_MsaaF < 0.5f;
        // FXAA preset row (fmt "fxaa") and its values.
        // Off when FXAA is off in the game's video settings (mat_fxaa_enabled).
        if (is({ "fxaa", "FxaaSubpixel", "FxaaEdgeThreshold", "FxaaEdgeThresholdMin" }))
            return !g_FxaaVideoOn;
        return false;
    }
    // Row under texture x/y, or -1 (headings are not interactive). Tab
    // buttons and Close are rows too.
    int RowAt(int px, int py)
    {
        const auto& rows = Rows();
        const Layout& l = GetLayout();
        const bool wiz = g_Wiz >= 0;   // no tab bar, Reset or Close there
        const int c = px < kColW ? 0 : 1;
        for (int i = static_cast<int>(rows.size()) - 1; i >= 0 && !wiz && py < kHeaderPx && TuneNow(); --i)
            if (IsTuneRow(rows[i]))
                return px >= l.x0[i] && px < l.x1[i] && py >= l.top[i] && py < l.top[i] + kTuneH ? i : -1;
        // Bottom bar, far left: "Reset tab" (only while something on the tab is changed).
        for (int i = static_cast<int>(rows.size()) - 1; i >= 0 && !wiz; --i)
            if (r_IsTabReset(rows[i]))
            {
                if (px >= l.x0[i] && px < l.x1[i] && py >= l.top[i] && py < l.top[i] + kRowPx)
                    return TabChangedCount(g_Tab) > 0 ? i : -1;
                break;
            }
        for (int i = 0; i < static_cast<int>(rows.size()); ++i)
        {
            const RowKind k = rows[i].kind;
            if (k == RowKind::Tab || k == RowKind::Close)
            {
                if (wiz)
                    continue;
                const int h = k == RowKind::Tab ? kTabPx : kRowPx;
                if (px >= l.x0[i] && px < l.x1[i] && py >= l.top[i] && py < l.top[i] + h)
                    return i;
                continue;
            }
            if (k == RowKind::SubTab)
            {
                if (RowVisible(i) && px >= l.x0[i] && px < l.x1[i] && py >= l.top[i] && py < l.top[i] + kSubTabPx)
                    return i;
                continue;
            }
            if (l.tab[i] != g_Tab || l.col[i] != c)
                continue;
            if (py >= l.top[i] && py < l.top[i] + RowHeight(rows[i]))
            {
                if (k == RowKind::BindPicture)
                    return PictureHit(RowHand(rows[i]), px - c * kColW, py - l.top[i]);
                if (k == RowKind::GestureFigure)
                    return GestureFigureHit(rows[i].fmt && rows[i].fmt[0] == 'R', px, py - l.top[i]);
                if (IsHeading(k))
                    return bmvr::g_PanelDevRows && !wiz ? i : -1;   // folds (developer rows on)
                return (k == RowKind::Info || RowDisabled(rows[i])) ? -1 : i;
            }
        }
        return -1;
    }
    int TexH() { return GetLayout().bottom + 16; }
    // Setup wizard: a card or bottom button (kWizElem ids) in texture px; empty = not on this page.
    RECT WizElemRect(int page, int e)
    {
        if (e >= kWizElem && e < kWizElem + kWizCardCount)
        {
            const int i = e - kWizElem;
            if (kWizCards[i].page != page)
                return RECT{};
            int count = 0, at = 0;
            for (int k = 0; k < kWizCardCount; ++k)
                if (kWizCards[k].page == page)
                {
                    at += k < i ? 1 : 0;
                    ++count;
                }
            constexpr int kGap = 32;
            const int w = (kTexW - 80 - (count - 1) * kGap) / count;
            const int x = 40 + at * (w + kGap);
            return RECT{ x, kWizCardY, x + w, kWizCardY + kWizCardH };
        }
        const int y0 = GetLayout().closeTop, y1 = y0 + kWizNavH;
        if (e == kWizBack && page > 0)
            return RECT{ 40, y0, 440, y1 };
        if (e == kWizSkip && page < kWizPages - 1)
            return RECT{ kTexW / 2 - 200, y0, kTexW / 2 + 200, y1 };
        if (e == kWizNext)
            return RECT{ kTexW - 540, y0, kTexW - 40, y1 };
        return RECT{};
    }
    const char* WizElemName(int page, int e)
    {
        return e == kWizBack ? "Back" : e == kWizSkip ? "Skip setup"
            : e == kWizNext ? (page == kWizPages - 1 ? "Start playing" : "Next") : kWizCards[e - kWizElem].title;
    }
    // Elements of `page` for which fn(id, rect) is true; -1 = none.
    template <class F> int WizElemFind(int page, F fn)
    {
        for (int k = 0; k < kWizCardCount + 3; ++k)
        {
            const int e = k < kWizCardCount ? kWizElem + k : kWizBack + (k - kWizCardCount);
            const RECT r = WizElemRect(page, e);
            if (r.right > r.left && fn(e, r))
                return e;
        }
        return -1;
    }
    int WizElemAt(int page, int px, int py)
    {
        return WizElemFind(page, [&](int e, const RECT& r) { return !(e == kWizNext && WizNeedsGunPick()) && px >= r.left && px < r.right && py >= r.top && py < r.bottom; });
    }
    float PanelHeightHu() { return kPanelWidthHu * static_cast<float>(TexH()) / kTexW; }
    // The panel grows with the tallest tab, so it moves back instead of making
    // you look far up and down (two columns keep it near the minimum distance).
    float PanelDistanceHu()
    {
        const float fit = PanelHeightHu() * 0.5f / tanf(kPanelHalfFovDeg * kPi / 180.f);
        return fit > kPanelMinDistanceHu ? fit : kPanelMinDistanceHu;
    }

    std::string FormatValue(const Row& r)
    {
        char buf[64]{};
        if (r.kind == RowKind::Toggle)
            return (r.b && *r.b) ? "true" : "false";
        _snprintf(buf, sizeof(buf) - 1, "%g", r.f ? *r.f : 0.f);
        return buf;
    }

    bool IsDefault(const Row& r)
    {
        if (!g_DefaultsCaptured)
            return false;
        if (IsGameValueKey(r.key))
            return true;
        if (r.kind == RowKind::Toggle)
            return r.b && *r.b == r.defB;
        return r.f && std::fabs(*r.f - r.defF) <= 1e-4f * (std::max)(1.f, std::fabs(r.defF));
    }
    // Set away from its built-in default (= what config.txt keeps): label (and value) amber.
    // Same colour as the changed buttons on the CONTROLS tab. Engine rows (cvar:/cmd:,
    // e.g. sv_cheats, god) count too, against the same defaults "Reset tab" puts back
    // (user 2026-11-19: sv_cheats on was not marked, yet a reset turned it off).
    bool RowChanged(const Row& r)
    {
        if (r.kind == RowKind::Bind)
            return BindRowAction(r) != BindRowAction(r, true);
        if (r.kind == RowKind::Preset)
            return PresetRowChanged(r);
        if (r.kind != RowKind::Toggle && r.kind != RowKind::Number && r.kind != RowKind::Choice)
            return false;
        if (PresetCoverMatched(r) == 1)
            return false;   // set by a named preset: the preset row carries the mark
        // Key-less rows (bmvr_* fixes, tests, tuning) count too: "Reset tab" puts them back,
        // so they must be marked and counted (user 2026-11-22: render fixes were not).
        if (float def = 0.f; RowOwnDefault(r, def))
            return std::fabs(*r.f - def) > 1e-4f;
        return !IsDefault(r);
    }
    // Holding the trigger on this row's label resets it. Preset rows have their own cycle.
    bool RowHoldResets(const Row& r)
    {
        if (const int gv = GameVideoIndex(r.key); gv >= 0)
            return GameVideoLevel(gv) > 0 || (g_GameVideo[gv].value != kEngUnread && g_GameVideo[gv].value > g_GameVideo[gv].rec + 0.5f);
        return r.kind != RowKind::Preset && RowChanged(r);
    }
    // The default as the row would show it ("OFF", "0.25", "Double", "Jump").
    std::string RowDefaultText(const Row& r)
    {
        if (r.kind == RowKind::Bind)
            return bmvr::BindActionLabel(BindRowAction(r, true));
        if (r.kind == RowKind::Toggle)
        {
            const char* bar = r.fmt ? std::strchr(r.fmt, '|') : nullptr;
            if (bar)
                return r.defB ? std::string(bar + 1) : std::string(r.fmt, bar - r.fmt);
            const bool inverted = r.fmt && r.fmt[0] == '!' && r.fmt[1] == 0;
            return r.defB != inverted ? "ON" : "OFF";
        }
        float def = RowDefault(r);
        if (r.kind == RowKind::Choice)
        {
            Row d = r;
            d.f = &def;
            std::string name = ChoiceText(d);
            for (const char* mark : { " (default)", " (recommended)" })
                if (const size_t at = name.rfind(mark); at != std::string::npos && at + std::strlen(mark) == name.size())
                    name.erase(at);
            return name;
        }
        char buf[32]{};
        _snprintf(buf, sizeof(buf) - 1, r.fmt, def);
        return buf;
    }
    // Changed developer rows of tab `tab` that are hidden ("Show developer rows"
    // off): shown as a note beside "Reset tab", which leaves them alone.
    int TabHiddenDevChangedCount(int tab)
    {
        if (bmvr::g_PanelDevRows || PanelNoDevTest())
            return 0;
        const auto& rows = Rows();
        int t = -1, n = 0;
        for (size_t i = 0; i < rows.size(); ++i)
        {
            const Row& r = rows[i];
            if (r.kind == RowKind::Close)
                break;
            if (PageStart(i))
            {
                if (++t > tab)
                    break;
                continue;
            }
            if (t == tab && DevRowHidden(i) && RowChanged(r))
                ++n;
        }
        return n;
    }
    // Changed rows of tab `tab` (its tab button gets a dot, "Reset this tab" the count).
    int TabChangedCount(int tab)
    {
        const auto& rows = Rows();
        int t = -1, n = 0;
        for (size_t i = 0; i < rows.size(); ++i)
        {
            const Row& r = rows[i];
            if (r.kind == RowKind::Close)
                break;
            if (PageStart(i))
            {
                if (++t > tab)
                    break;
                continue;
            }
            // Only rows on screen: hidden developer rows would make the count
            // disagree with the amber rows (user 2026-11-19).
            if (t == tab && !DevRowHidden(i) && RowChanged(r))
                ++n;
        }
        return n;
    }

    // Replace `Key=...` (first non-comment line) or append it; `Key=` lines of
    // the keys in `drop` are removed. Keeps the file's line endings and every
    // other line as it was.
    bool WriteConfigValues(const std::vector<std::pair<std::string, std::string>>& kv,
        const std::vector<std::string>& drop)
    {
        const std::string path = bmvr::VrFilePath("config.txt");
        std::string text;
        if (FILE* f = std::fopen(path.c_str(), "rb"))
        {
            char buf[4096];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
                text.append(buf, n);
            std::fclose(f);
        }
        if (text.empty())
            text = bmvr::UserConfigHeader();   // first save: the zip ships no config.txt
        const std::string eol = (text.find("\r\n") != std::string::npos) ? "\r\n" : "\n";
        for (const std::string& key : drop)
        {
            const std::string want = key + "=";
            size_t pos = 0;
            while (pos < text.size())
            {
                size_t end = text.find('\n', pos);
                end = (end == std::string::npos) ? text.size() : end + 1;
                if (text.compare(pos, want.size(), want) == 0)
                {
                    text.erase(pos, end - pos);
                    continue;
                }
                pos = end;
            }
        }
        for (const auto& [key, value] : kv)
        {
            const std::string want = key + "=";
            size_t pos = 0;
            bool done = false;
            while (pos < text.size())
            {
                size_t end = text.find('\n', pos);
                if (end == std::string::npos)
                    end = text.size();
                if (text.compare(pos, want.size(), want) == 0)
                {
                    size_t lineEnd = end;
                    if (lineEnd > pos && text[lineEnd - 1] == '\r')
                        --lineEnd;
                    text.replace(pos, lineEnd - pos, want + value);
                    done = true;
                    break;
                }
                pos = end + 1;
            }
            if (!done)
            {
                if (!text.empty() && text.back() != '\n')
                    text += eol;
                text += want + value + eol;
            }
        }
        const std::string tmp = path + ".tmp";
        FILE* f = std::fopen(tmp.c_str(), "wb");
        if (!f)
            return false;
        const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
        std::fclose(f);
        if (!ok || !MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        {
            std::remove(tmp.c_str());
            return false;
        }
        return true;
    }

    struct PanelGfx
    {
        IDirect3DDevice9* device = nullptr;
        IDirect3DTexture9* sys = nullptr;
        IDirect3DTexture9* gpu = nullptr;
        IDirect3DTexture9* gearGpu = nullptr;
        IDirect3DTexture9* toastGpu = nullptr;
        char toastText[64]{};
        char toastDetail[128]{};
        int toastW = 512; // texture width: wider than 512 for a long one-line message
        int w = 0, h = 0;
    };
    PanelGfx g_Gfx;

    void ReleaseGfx()
    {
        if (g_Gfx.sys) g_Gfx.sys->Release();
        if (g_Gfx.gpu) g_Gfx.gpu->Release();
        if (g_Gfx.gearGpu) g_Gfx.gearGpu->Release();
        if (g_Gfx.toastGpu) g_Gfx.toastGpu->Release();
        g_Gfx = PanelGfx{};
    }

    // GDI canvas: top-down 32-bit DIB.
    struct Canvas
    {
        HDC dc = nullptr;
        HBITMAP bmp = nullptr;
        HGDIOBJ old = nullptr;
        uint32_t* px = nullptr;
        int w = 0, h = 0;
        Canvas(int width, int height) : w(width), h(height)
        {
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = width;
            bi.bmiHeader.biHeight = -height;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            dc = CreateCompatibleDC(nullptr);
            void* bits = nullptr;
            bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            px = static_cast<uint32_t*>(bits);
            if (dc && bmp)
                old = SelectObject(dc, bmp);
            SetBkMode(dc, TRANSPARENT);
        }
        ~Canvas()
        {
            if (dc && old) SelectObject(dc, old);
            if (bmp) DeleteObject(bmp);
            if (dc) DeleteDC(dc);
        }
        bool ok() const { return dc && bmp && px; }
        void fill(int x0, int y0, int x1, int y1, COLORREF c)
        {
            RECT r{ x0, y0, x1, y1 };
            HBRUSH b = CreateSolidBrush(c);
            FillRect(dc, &r, b);
            DeleteObject(b);
        }
        int textWidth(const char* s, int height, bool bold)
        {
            HFONT f = CreateFontA(-height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                DEFAULT_PITCH | FF_SWISS, "Arial");
            HGDIOBJ of = SelectObject(dc, f);
            SIZE sz{};
            GetTextExtentPoint32A(dc, s, static_cast<int>(std::strlen(s)), &sz);
            SelectObject(dc, of);
            DeleteObject(f);
            return sz.cx;
        }
        void text(const char* s, int x0, int y0, int x1, int y1, COLORREF c, int height, bool bold, UINT align)
        {
            HFONT f = CreateFontA(-height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                DEFAULT_PITCH | FF_SWISS, "Arial");
            HGDIOBJ of = SelectObject(dc, f);
            SetTextColor(dc, c);
            RECT r{ x0, y0, x1, y1 };
            DrawTextA(dc, s, -1, &r, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, of);
            DeleteObject(f);
        }
        // GDI leaves alpha undefined; the whole panel gets one opacity.
        void setAlpha(uint8_t a)
        {
            GdiFlush();
            for (int i = 0; i < w * h; ++i)
                px[i] = (px[i] & 0x00FFFFFFu) | (static_cast<uint32_t>(a) << 24);
        }
        void setAlpha(uint8_t a, const RECT& r)
        {
            GdiFlush();
            const int x0 = (std::max)(0, static_cast<int>(r.left)), x1 = (std::min)(w, static_cast<int>(r.right));
            for (int y = (std::max)(0, static_cast<int>(r.top)); y < (std::min)(h, static_cast<int>(r.bottom)); ++y)
                for (int x = x0; x < x1; ++x)
                {
                    uint32_t& p = px[static_cast<size_t>(y) * w + x];
                    p = (p & 0x00FFFFFFu) | (static_cast<uint32_t>(a) << 24);
                }
        }
    };

    // Hover-only repaints (2026-11-27 handover: a full repaint per hover change
    // cost ~41 ms on the render thread on the DEBUG tab): body-texture rects
    // that are redrawn, nullptr = whole panel.
    using PanelClip = std::vector<RECT>;
    bool RectsOverlap(const RECT& a, const RECT& b)
    {
        return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
    }
    bool ClipHits(const PanelClip* clip, int x0, int y0, int x1, int y1)
    {
        if (!clip)
            return true;
        const RECT r{ x0, y0, x1, y1 };
        for (const RECT& c : *clip)
            if (RectsOverlap(c, r))
                return true;
        return false;
    }

    bool Upload(IDirect3DDevice9* device, const Canvas& c, IDirect3DTexture9*& sys, IDirect3DTexture9*& gpu)
    {
        if (!sys && FAILED(device->CreateTexture(c.w, c.h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr)))
            return false;
        if (!gpu && FAILED(device->CreateTexture(c.w, c.h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &gpu, nullptr)))
            return false;
        D3DLOCKED_RECT lr{};
        if (FAILED(sys->LockRect(0, &lr, nullptr, 0)))
            return false;
        for (int y = 0; y < c.h; ++y)
            std::memcpy(static_cast<uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch,
                c.px + static_cast<size_t>(y) * c.w, static_cast<size_t>(c.w) * 4u);
        sys->UnlockRect(0);
        return SUCCEEDED(device->UpdateTexture(sys, gpu));
    }

    // Panel canvases, kept between repaints while the panel is open. Each
    // repaint used to create two fresh DIB sections (~27 MB each for the
    // 3354 px Debug tab); late in a long session the 32-bit game ran out of
    // contiguous address space for them (2026-11-27 headset: clicks applied
    // without feedback, then no panel at all and ~20 ms render work per frame
    // from repainting every frame, until a map load freed memory).
    std::unique_ptr<Canvas> g_BodyCanvas, g_WideCanvas;

    Canvas* PanelCanvas(std::unique_ptr<Canvas>& c, int w, int h)
    {
        if (!c || c->w != w || c->h != h)
        {
            c.reset();   // free the old one before asking for the new size
            c = std::make_unique<Canvas>(w, h);
        }
        return c->ok() ? c.get() : nullptr;
    }

    // Closed panel: give the big buffers back (the GPU texture stays for the next open).
    void ReleasePanelBuffers()
    {
        g_BodyCanvas.reset();
        g_WideCanvas.reset();
        if (g_Gfx.sys)
        {
            g_Gfx.sys->Release();
            g_Gfx.sys = nullptr;
        }
    }

    // Largest free block of the process address space, MB (failure reports).
    unsigned LargestFreeVaMb()
    {
        size_t best = 0;
        MEMORY_BASIC_INFORMATION mbi{};
        for (uintptr_t a = 0x10000; VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) == sizeof(mbi);)
        {
            if (mbi.State == MEM_FREE && mbi.RegionSize > best)
                best = mbi.RegionSize;
            const uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            if (next <= a)
                break;
            a = next;
        }
        return static_cast<unsigned>(best >> 20);
    }

    // Upload into the panel textures. New-size textures are made before the
    // old GPU texture goes, so a failed allocation keeps the last panel image
    // on screen. Returns nullptr or the step that failed.
    const char* UploadPanel(IDirect3DDevice9* device, const Canvas& c)
    {
        const bool sameSize = g_Gfx.w == c.w && g_Gfx.h == c.h;
        if (!sameSize && g_Gfx.sys)
        {
            g_Gfx.sys->Release();   // only the GPU texture is needed to draw
            g_Gfx.sys = nullptr;
        }
        IDirect3DTexture9* gpu = sameSize ? g_Gfx.gpu : nullptr;
        bool newGpu = false;
        if (!g_Gfx.sys && FAILED(device->CreateTexture(c.w, c.h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &g_Gfx.sys, nullptr)))
        {
            g_Gfx.sys = nullptr;
            return "system-memory texture";
        }
        if (!gpu)
        {
            if (FAILED(device->CreateTexture(c.w, c.h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &gpu, nullptr)))
                return "GPU texture";
            newGpu = true;
        }
        const char* fail = nullptr;
        D3DLOCKED_RECT lr{};
        if (FAILED(g_Gfx.sys->LockRect(0, &lr, nullptr, 0)))
            fail = "lock";
        else
        {
            for (int y = 0; y < c.h; ++y)
                std::memcpy(static_cast<uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch,
                    c.px + static_cast<size_t>(y) * c.w, static_cast<size_t>(c.w) * 4u);
            g_Gfx.sys->UnlockRect(0);
            if (FAILED(device->UpdateTexture(g_Gfx.sys, gpu)))
                fail = "update";
        }
        if (fail)
        {
            if (newGpu)
                gpu->Release();
            return fail;
        }
        if (newGpu)
        {
            if (g_Gfx.gpu)
                g_Gfx.gpu->Release();
            g_Gfx.gpu = gpu;
            g_Gfx.w = c.w;
            g_Gfx.h = c.h;
        }
        return nullptr;
    }

    // Hover-only repaint upload: only `rects` (body coordinates, shifted by
    // xOff into c) go to the GPU. The locked rect is the system texture's
    // dirty box, and UpdateTexture copies only that, so one update per rect
    // (two far-apart rows would otherwise send everything between them).
    const char* UploadPanelRects(IDirect3DDevice9* device, const Canvas& c, const PanelClip& rects, int xOff)
    {
        if (!g_Gfx.sys || !g_Gfx.gpu || g_Gfx.w != c.w || g_Gfx.h != c.h)
            return "partial upload without textures";
        for (const RECT& r0 : rects)
        {
            RECT r{ (std::max)(0L, r0.left + xOff), (std::max)(0L, r0.top),
                (std::min)(static_cast<LONG>(c.w), r0.right + xOff), (std::min)(static_cast<LONG>(c.h), r0.bottom) };
            if (r.left >= r.right || r.top >= r.bottom)
                continue;
            D3DLOCKED_RECT lr{};
            if (FAILED(g_Gfx.sys->LockRect(0, &lr, &r, 0)))
                return "lock";
            const size_t bytes = static_cast<size_t>(r.right - r.left) * 4u;
            for (int y = r.top; y < r.bottom; ++y)
                std::memcpy(static_cast<uint8_t*>(lr.pBits) + static_cast<size_t>(y - r.top) * lr.Pitch,
                    c.px + static_cast<size_t>(y) * c.w + r.left, bytes);
            g_Gfx.sys->UnlockRect(0);
            if (FAILED(device->UpdateTexture(g_Gfx.sys, g_Gfx.gpu)))
                return "update";
        }
        return nullptr;
    }

    // Hover-only repaint with wings: the body rects into the wide canvas
    // (the wings themselves do not change; TabHasFigures tabs repaint fully).
    void CopyBodyRects(const Canvas& body, Canvas& out, const PanelClip& rects)
    {
        const int wing = (out.w - body.w) / 2;
        GdiFlush();
        for (const RECT& r0 : rects)
        {
            const int x0 = (std::max)(0, static_cast<int>(r0.left)), x1 = (std::min)(body.w, static_cast<int>(r0.right));
            if (x0 >= x1)
                continue;
            for (int y = (std::max)(0, static_cast<int>(r0.top)); y < (std::min)((std::min)(body.h, out.h), static_cast<int>(r0.bottom)); ++y)
                std::memcpy(out.px + static_cast<size_t>(y) * out.w + wing + x0, body.px + static_cast<size_t>(y) * body.w + x0,
                    static_cast<size_t>(x1 - x0) * 4u);
        }
    }

    constexpr COLORREF kBg = RGB(18, 22, 27);
    constexpr COLORREF kRowHover = RGB(46, 54, 64);
    constexpr COLORREF kAmber = RGB(255, 176, 0);
    constexpr COLORREF kDevMark = RGB(150, 110, 230);   // developer-row bar (violet)
    constexpr COLORREF kText = RGB(225, 230, 235);
    constexpr COLORREF kDim = RGB(120, 128, 136);
    constexpr COLORREF kBtn = RGB(60, 68, 78);
    constexpr COLORREF kBtnHover = RGB(255, 176, 0);
    constexpr COLORREF kOn = RGB(60, 150, 80);
    constexpr COLORREF kOff = RGB(70, 74, 80);
    constexpr COLORREF kDisabledBtn = RGB(42, 46, 52);   // buttons of a row whose setting it depends on is off
    constexpr COLORREF kAlert = RGB(210, 40, 30);

    // Missing-hook alert: 0 none, 1 debug-only hooks missing (amber), 2 gameplay hooks missing (red).
    // Shown as a filled bar on the Debug tab's "Missing hooks" row and a badge on the DEBUG tab
    // button, so it is seen without opening the tab.
    int MissingHooksLevel()
    {
        return Game::missingOffsetCount() > 0 ? 2 : Game::missingDebugOffsetCount() > 0 ? 1 : 0;
    }

    // Text of an Info row.
    std::string InfoText(const Row& r)
    {
        if (FixedStickRow(r))
            return FixedStickMoves(r) ? "Move (fixed)" : "Turn (fixed)";
        if (r.fmt && std::strncmp(r.fmt, "fixed", 5) == 0 && std::strchr(r.fmt, ':'))
            return std::string(std::strchr(r.fmt, ':') + 1) + " (fixed)";
        if (r.fmt && std::strcmp(r.fmt, "gunhand_note") == 0)
            return bmvr::g_LeftHanded ? "Your own bindings are kept; the Left-handed preset replaces them with its layout"
                                      : "Buttons are still left-handed; pick a preset to change them";
        if (r.fmt && std::strcmp(r.fmt, "foveation") == 0)
            return bmvr::FoveationStatusText();
        if (r.fmt && std::strcmp(r.fmt, "game_video") == 0)
        {
            const int heavy = GameVideoCount(2), notes = GameVideoCount(1);
            if (heavy > 0)
                return std::to_string(heavy) + (heavy == 1 ? " option costs" : " options cost") + " a lot";
            if (GameVideoNeedsRestart())
                return "Restart the game to finish";
            return notes > 0 ? "Nothing heavy, one tip below" : "Nothing heavy";
        }
        if (r.fmt && std::strcmp(r.fmt, "haptic_test") == 0)
            return bmvr::HapticTestStatusText();
        if (!r.fmt || std::strcmp(r.fmt, "missing_hooks") != 0)
            return {};
        const int game = Game::missingOffsetCount(), debug = Game::missingDebugOffsetCount();
        if (game == 0 && debug == 0)
            return "none";
        char buf[64]{};
        if (game == 0)
            _snprintf(buf, sizeof(buf) - 1, "%d debug only", debug);
        else if (debug == 0)
            _snprintf(buf, sizeof(buf) - 1, "%d gameplay", game);
        else
            _snprintf(buf, sizeof(buf) - 1, "%d gameplay, %d debug", game, debug);
        return buf;
    }

    // Opens a list to pick from: an arrow down, as "<" / ">" step through the values (user 2026-12-24).
    void PaintOpensList(Canvas& c, int cx, int cy, COLORREF ink)
    {
        for (int i = 0; i < 10; ++i)
        {
            c.fill(cx - 11 + i, cy - 6 + i, cx - 7 + i, cy - 3 + i, ink);
            c.fill(cx + 7 - i, cy - 6 + i, cx + 11 - i, cy - 3 + i, ink);
        }
    }

    // One card: amber head, then a line per CardLine (fixed lines dim, the
    // others buttons that open the row's picker). Controller and gesture cards.
    void PaintCard(Canvas& c, int cx0, int cx1, int y0, int y1, const std::string& head,
        const std::vector<CardLine>& lines, int hoverRow)
    {
        c.fill(cx0, y0, cx1, y1, RGB(26, 31, 38));
        c.fill(cx0, y0, cx1, y0 + 4, RGB(90, 70, 20));
        c.text(head.c_str(), cx0 + 16, y0 + 4, cx1 - 16, y0 + kCardHeadPx, kAmber, 28, true, DT_LEFT);
        for (size_t k = 0; k < lines.size(); ++k)
        {
            const CardLine& ln = lines[k];
            const int ly0 = y0 + kCardHeadPx + static_cast<int>(k) * kCardLinePx;
            const int ly1 = ly0 + kCardLinePx;
            const bool hv = !ln.fixed && ln.row == hoverRow;
            const int capW = ln.caption.empty() ? 0 : 180;
            if (!ln.fixed)
                c.fill(cx0 + 10, ly0 + 3, cx1 - 10, ly1 - 3, hv ? kBtnHover : kBtn);
            if (capW)
                c.text(ln.caption.c_str(), cx0 + 24, ly0, cx0 + 24 + capW, ly1, hv ? RGB(0, 0, 0) : kDim, 26, false, DT_LEFT);
            const int tx0 = cx0 + 24 + capW, tx1 = cx1 - (ln.fixed ? 20 : 44);
            const bool holding = hv && ln.row == g_ResetHoldRow && g_ResetHoldStep > 0;
            const std::string text = holding ? "Hold: reset to " + RowDefaultText(Rows()[ln.row]) : ln.text;
            int fontPx = 30;
            while (fontPx > 20 && c.textWidth(text.c_str(), fontPx, true) > tx1 - tx0)
                fontPx -= 2;
            const COLORREF ink = hv ? RGB(0, 0, 0) : ln.fixed ? kDim : ln.changed ? kAmber : kText;
            c.text(text.c_str(), tx0, ly0, tx1, ly1, ink, fontPx, !ln.fixed, DT_LEFT);
            if (!ln.fixed)
                PaintOpensList(c, cx1 - 29, (ly0 + ly1) / 2, hv ? RGB(0, 0, 0) : kDim);
        }
    }

    // One controller's cards (RowKind::BindPicture); picture and lines: ComposeWings.
    void PaintPicture(Canvas& c, int hand, int top, int hoverRow)
    {
        const int colX = hand * kColW;
        const int cx0 = colX + CardX0(hand), cx1 = cx0 + kCardW;
        for (const Card& card : PictureCards(hand))
            PaintCard(c, cx0, cx1, top + card.y0, top + card.y1, card.head, card.lines, hoverRow);
    }

    // Width of each side wing: the panel texture is the body plus a wing on
    // both sides while controller pictures can show (all tabs, so the panel
    // does not move when you switch; the wings are clear off the CONTROLS tab).
    int WingPx() { return (PictureShown(0) || PictureShown(1)) ? kWingPx : 0; }

    // body (painted panel) -> out (wings + body): controller pictures in the
    // wings and the lines from the cards to the buttons (CONTROLS tab only).
    void ComposeWings(const Canvas& body, Canvas& out, int hoverRow)
    {
        const int wing = (out.w - body.w) / 2;
        GdiFlush();
        std::memset(out.px, 0, static_cast<size_t>(out.w) * out.h * 4u);
        for (int y = 0; y < body.h && y < out.h; ++y)
            std::memcpy(out.px + static_cast<size_t>(y) * out.w + wing, body.px + static_cast<size_t>(y) * body.w,
                static_cast<size_t>(body.w) * 4u);
        const auto& rows = Rows();
        const Layout& l = GetLayout();
        const bmvr::ctlmodel::Models* m = PanelModels();
        for (int i = 0; m && i < static_cast<int>(rows.size()); ++i)
        {
            if (rows[i].kind != RowKind::BindPicture || l.tab[i] != g_Tab)
                continue;
            const int hand = RowHand(rows[i]);
            if (!PictureShown(hand))
                continue;
            const int top = l.top[i];
            const int colX = wing + hand * kColW;   // column origin in out
            const bmvr::ctlmodel::Picture& pic = m->hand[hand].picture;
            const int px0 = colX + PicX(hand), py0 = top + PictureTop(hand);
            for (int y = 0; y < pic.h; ++y)
            {
                const int dy = py0 + y;
                if (dy < 0 || dy >= out.h)
                    continue;
                for (int x = 0; x < pic.w; ++x)
                {
                    const int dx = px0 + x;
                    const uint32_t sp = pic.px[static_cast<size_t>(y) * pic.w + x];
                    if ((sp >> 24) && dx >= 0 && dx < out.w)
                        out.px[static_cast<size_t>(dy) * out.w + dx] = sp;
                }
            }
            for (const Card& card : PictureCards(hand))
            {
                // Fixed-only cards (the menu button) get no line: it sits next to
                // the stick and read as a second stick line.
                bool fixedOnly = true;
                for (const CardLine& ln : card.lines)
                    fixedOnly &= ln.fixed;
                if (fixedOnly)
                    continue;
                bool hot = false;
                for (const CardLine& ln : card.lines)
                    hot |= !ln.fixed && ln.row == hoverRow;
                const COLORREF ink = hot ? kAmber : RGB(170, 140, 80);
                const int ly = top + card.y0 + kCardHeadPx / 2;
                const int edge = colX + (hand == 0 ? CardX0(hand) : CardX0(hand) + kCardW);
                const int elbow = colX + LeaderElbowX(hand);
                const int ax = colX + static_cast<int>(card.ax), ay = top + static_cast<int>(card.ay);
                HPEN pen = CreatePen(PS_SOLID, hot ? 5 : 3, ink);
                HGDIOBJ op = SelectObject(out.dc, pen);
                MoveToEx(out.dc, edge, ly, nullptr);
                LineTo(out.dc, elbow, ly);
                LineTo(out.dc, ax, ay);
                HBRUSH br = CreateSolidBrush(ink);
                HGDIOBJ ob = SelectObject(out.dc, br);
                Ellipse(out.dc, ax - 8, ay - 8, ax + 9, ay + 9);
                SelectObject(out.dc, ob);
                SelectObject(out.dc, op);
                DeleteObject(br);
                DeleteObject(pen);
            }
        }
        // GDI writes alpha 0: the body keeps the panel opacity, drawn wing pixels are opaque.
        GdiFlush();
        for (int y = 0; y < out.h; ++y)
            for (int x = 0; x < out.w; ++x)
            {
                uint32_t& p = out.px[static_cast<size_t>(y) * out.w + x];
                if (x >= wing && x < wing + body.w)
                    p = (p & 0x00FFFFFFu) | (238u << 24);
                else if (!(p >> 24) && (p & 0x00FFFFFFu))
                    p |= 0xFF000000u;
            }
    }

    // ---- GESTURES tab: the body seen from behind (your left = panel left) ----
    // Texture px; y from the figure row's top. The body stands on the column
    // divider, left-side zone cards in the left column, right-side ones in the
    // right column, a leader line from each card to its zone. Card lines are
    // the slot rows (picker, save, reset, changed marks as any Choice row).
    constexpr int kFigCx = kColW;
    constexpr int kGCardW = 540;
    constexpr int kGCardL0 = 40, kGCardR0 = kTexW - 40 - kGCardW;
    // The figure sits kFigDy below the row top (user 2026-11-24: lower, so the
    // hip leader lines run straight; only the forehead's slants).
    constexpr int kFigDy = 94;
    struct ZoneBox { int x0, y0, x1, y1; };
    ZoneBox GestureZoneBox(int z)
    {
        ZoneBox b;
        switch (z)
        {
        // Fitted to VR/panel/gesture_body.png (345x860, drawn from y kFigDy):
        // behind the shoulder pads beside the head, the hands / belt sides.
        case bmvr::kGestureShoulderLeft:  b = { kFigCx - 185, 85, kFigCx - 50, 225 }; break;
        case bmvr::kGestureShoulderRight: b = { kFigCx + 50, 85, kFigCx + 185, 225 }; break;
        case bmvr::kGestureHipLeft:       b = { kFigCx - 205, 375, kFigCx - 85, 535 }; break;
        case bmvr::kGestureHipRight:      b = { kFigCx + 85, 375, kFigCx + 205, 535 }; break;
        default:                          b = { kFigCx - 58, 2, kFigCx + 58, 82 }; break;   // forehead (seen through the head)
        }
        // Left-handed mode: the zones mirror (the off hand's at the right).
        if (bmvr::g_LeftHanded)
        {
            const int x0 = 2 * kFigCx - b.x1, x1 = 2 * kFigCx - b.x0;
            b.x0 = x0;
            b.x1 = x1;
        }
        b.y0 += kFigDy;
        b.y1 += kFigDy;
        return b;
    }
    // Where a grab area sits (dragged by its hologram), not what it does.
    bool IsGesturePosRow(const Row& r)
    {
        return r.f && ((r.f >= &bmvr::g_GestureZoneCm[0][0] && r.f <= &bmvr::g_GestureZoneCm[bmvr::kGestureZoneCount - 1][2])
            || r.f == &bmvr::g_GestureHipUpCm[0] || r.f == &bmvr::g_GestureHipUpCm[1]);
    }
    bool IsGesturePosReset(const Row& r)
    {
        return r.kind == RowKind::Button && r.fmt && std::strcmp(r.fmt, "gesture_pos_default") == 0;
    }
    // The figure's "Reset area positions" row while an area was moved, else -1.
    int GesturePosResetRow()
    {
        const auto& rows = Rows();
        int row = -1;
        bool moved = false;
        for (int i = 0; i < static_cast<int>(rows.size()); ++i)
        {
            if (IsGesturePosReset(rows[i]))
                row = i;
            else if (IsGesturePosRow(rows[i]))
                moved = moved || RowChanged(rows[i]);
        }
        return moved ? row : -1;
    }
    // Under the right column's cards; the note below it goes to y + 90.
    constexpr int kPosResetY = 866, kPosResetH = 50;
    bool IsGestureSlotRow(const Row& r)
    {
        if (IsGesturePosReset(r))
            return true;
        if (!r.f)
            return false;
        for (int z = 0; z < bmvr::kGestureZoneCount; ++z)
            if (r.f == &bmvr::g_GestureLeft[z])
                return true;
        for (int z = 0; z < bmvr::kGestureWeaponZoneCount; ++z)
            if (r.f == &bmvr::g_GestureRight[z])
                return true;
        return IsGesturePosRow(r);
    }
    struct GestureCard
    {
        int zone = 0;
        std::string head;
        std::vector<CardLine> lines;
        int y0 = 0, y1 = 0;
    };
    std::vector<GestureCard> GestureCards(bool rightSide)
    {
        const auto& rows = Rows();
        auto line = [&](const char* caption, const float* f) {
            CardLine ln;
            ln.caption = caption;
            for (int i = 0; i < static_cast<int>(rows.size()); ++i)
                if (rows[i].f == f && rows[i].kind == RowKind::Choice)
                {
                    ln.row = i;
                    ln.text = ChoiceText(rows[i]);
                    const size_t d = ln.text.rfind(" (default)");
                    if (d != std::string::npos && d + 10 == ln.text.size())
                        ln.text.erase(d);
                    ln.changed = RowChanged(rows[i]);
                }
            return ln;
        };
        std::vector<GestureCard> cards;
        auto add = [&](int z, int y0, bool withRight) {
            GestureCard c;
            c.zone = z;
            // Left-handed mode: the zones and the hands are mirrored, the
            // words name the side they are on.
            std::string head = ByHandedness(bmvr::GestureZoneName(z));
            head[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(head[0])));
            c.head = head;
            c.lines.push_back(line(bmvr::g_LeftHanded ? "Right hand" : "Left hand", &bmvr::g_GestureLeft[z]));
            if (withRight)
                c.lines.push_back(line(bmvr::g_LeftHanded ? "Left hand" : "Right hand", &bmvr::g_GestureRight[z]));
            c.y0 = y0;
            c.y1 = y0 + kCardHeadPx + static_cast<int>(c.lines.size()) * kCardLinePx + 6;
            cards.push_back(c);
        };
        // Forehead is left hand only: its card sits on the left (user 2026-11-23).
        // Left-handed mode: each side shows the mirrored zones.
        if (rightSide == bmvr::g_LeftHanded)
        {
            add(bmvr::kGestureHead, 10, false);
            add(bmvr::kGestureShoulderLeft, 230, true);
            add(bmvr::kGestureHipLeft, 530, true);
        }
        else
        {
            add(bmvr::kGestureShoulderRight, 230, true);
            add(bmvr::kGestureHipRight, 530, true);
        }
        return cards;
    }
    int GestureFigureHit(bool rightSide, int px, int ly)
    {
        const int x0 = rightSide ? kGCardR0 : kGCardL0;
        if (px < x0 || px >= x0 + kGCardW)
            return -1;
        for (const GestureCard& c : GestureCards(rightSide))
            for (size_t k = 0; k < c.lines.size(); ++k)
            {
                const int y = c.y0 + kCardHeadPx + static_cast<int>(k) * kCardLinePx;
                if (ly >= y && ly < y + kCardLinePx && !c.lines[k].fixed)
                    return c.lines[k].row;
            }
        if (rightSide && ly >= kPosResetY && ly < kPosResetY + kPosResetH)
            return GesturePosResetRow();
        return -1;
    }
    bool GestureZoneOn(int z)
    {
        const int a = static_cast<int>(std::lround(bmvr::g_GestureLeft[z]));
        bool on = a >= 0 && (a != bmvr::kGestureAmmo || bmvr::PhysicalWeapon(bmvr::g_VrMagReload));
        if (z < bmvr::kGestureWeaponZoneCount)
            on = on || std::lround(bmvr::g_GestureRight[z]) >= 0;
        return on;
    }

    // The HEV suit from behind (VR/panel/gesture_body.png, transparent
    // background; user 2026-11-23), loaded once. Missing: a grey silhouette.
    struct BodyPicture { bool tried = false; int w = 0, h = 0; std::vector<uint32_t> px; };
    const BodyPicture& GestureBodyPicture()
    {
        static BodyPicture pic;
        if (!pic.tried)
        {
            pic.tried = true;
            // A shipped asset: the game's VR folder, also in test runs (VrFilePath = the test dir).
            char exe[MAX_PATH]{};
            GetModuleFileNameA(nullptr, exe, MAX_PATH);
            std::string path(exe);
            const size_t slash = path.find_last_of("\\/");
            path = (slash == std::string::npos ? std::string(".") : path.substr(0, slash)) + "\\VR\\panel\\gesture_body.png";
            if (bmvr::ctlmodel::DecodePngFile(path, pic.w, pic.h, pic.px))
                Game::logMsg("VR panel: gesture body picture %dx%d", pic.w, pic.h);
            else
            {
                pic.w = pic.h = 0;
                Game::logMsg("VR panel: %s missing or unreadable, plain figure instead (please report)", path.c_str());
            }
        }
        return pic;
    }
    // Straight-alpha blend of a 0xAARRGGBB picture onto the canvas.
    void BlendPicture(Canvas& c, const BodyPicture& pic, int x0, int y0)
    {
        GdiFlush();
        for (int y = 0; y < pic.h; ++y)
        {
            const int dy = y0 + y;
            if (dy < 0 || dy >= c.h)
                continue;
            for (int x = 0; x < pic.w; ++x)
            {
                const int dx = x0 + x;
                const uint32_t sp = pic.px[static_cast<size_t>(y) * pic.w + x];
                const uint32_t a = sp >> 24;
                if (!a || dx < 0 || dx >= c.w)
                    continue;
                uint32_t& dp = c.px[static_cast<size_t>(dy) * c.w + dx];
                uint32_t out = 0;
                for (int sh = 0; sh <= 16; sh += 8)
                {
                    const uint32_t s = (sp >> sh) & 0xFF, d = (dp >> sh) & 0xFF;
                    out |= ((s * a + d * (255 - a)) / 255) << sh;
                }
                dp = out;
            }
        }
    }
    // Tints a rectangle toward a colour (share 0..255): zone overlays that
    // keep the suit visible.
    void TintRect(Canvas& c, int x0, int y0, int x1, int y1, COLORREF col, uint32_t share)
    {
        GdiFlush();
        const uint32_t cr = GetRValue(col), cg = GetGValue(col), cb = GetBValue(col);
        for (int y = (std::max)(0, y0); y < (std::min)(c.h, y1); ++y)
            for (int x = (std::max)(0, x0); x < (std::min)(c.w, x1); ++x)
            {
                uint32_t& p = c.px[static_cast<size_t>(y) * c.w + x];
                const uint32_t r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
                p = (((r * (255 - share) + cr * share) / 255) << 16) | (((g * (255 - share) + cg * share) / 255) << 8)
                    | ((b * (255 - share) + cb * share) / 255);
            }
    }

    void PaintGestureBody(Canvas& c, int top)
    {
        const int cx = kFigCx;
        // Clear the divider behind the figure.
        c.fill(kGCardL0 + kGCardW + 6, top, kGCardR0 - 6, top + kGestureFigureH, kBg);
        const BodyPicture& pic = GestureBodyPicture();
        if (pic.w > 0)
        {
            BlendPicture(c, pic, cx - pic.w / 2, top + kFigDy);
            return;
        }
        top += kFigDy - 10;   // drawn fallback, laid out for the picture at y 10
        const COLORREF body = RGB(66, 74, 86), shade = RGB(50, 57, 67);
        HDC dc = c.dc;
        HBRUSH br = CreateSolidBrush(body);
        HGDIOBJ ob = SelectObject(dc, br);
        HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
        // Arms and legs: thick round-capped strokes.
        LOGBRUSH lb{ BS_SOLID, body, 0 };
        auto limb = [&](int width, std::initializer_list<POINT> pts) {
            HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, width, &lb, 0, nullptr);
            HGDIOBJ prev = SelectObject(dc, pen);
            bool first = true;
            for (const POINT& p : pts)
            {
                if (first)
                    MoveToEx(dc, p.x, top + p.y, nullptr);
                else
                    LineTo(dc, p.x, top + p.y);
                first = false;
            }
            SelectObject(dc, prev);
            DeleteObject(pen);
        };
        limb(86, { { cx - 70, 600 }, { cx - 84, 770 } });
        limb(86, { { cx + 70, 600 }, { cx + 84, 770 } });
        limb(60, { { cx - 178, 262 }, { cx - 214, 430 }, { cx - 222, 590 } });
        limb(60, { { cx + 178, 262 }, { cx + 214, 430 }, { cx + 222, 590 } });
        // Hands.
        Ellipse(dc, cx - 252, top + 585, cx - 192, top + 655);
        Ellipse(dc, cx + 192, top + 585, cx + 252, top + 655);
        // Torso (back), neck, head.
        const POINT torso[] = { { cx - 190, top + 232 }, { cx + 190, top + 232 }, { cx + 158, top + 330 },
            { cx + 122, top + 515 }, { cx + 152, top + 612 }, { cx - 152, top + 612 }, { cx - 122, top + 515 },
            { cx - 158, top + 330 } };
        Polygon(dc, torso, 8);
        Rectangle(dc, cx - 30, top + 170, cx + 31, top + 250);
        Ellipse(dc, cx - 64, top + 48, cx + 65, top + 192);
        // Back detail: spine and shoulder blades, so it reads as a back.
        HPEN line = CreatePen(PS_SOLID, 4, shade);
        SelectObject(dc, line);
        MoveToEx(dc, cx, top + 252, nullptr);
        LineTo(dc, cx, top + 560);
        Arc(dc, cx - 150, top + 260, cx - 30, top + 400, cx - 40, top + 300, cx - 140, top + 330);
        Arc(dc, cx + 30, top + 260, cx + 150, top + 400, cx + 140, top + 330, cx + 40, top + 300);
        SelectObject(dc, op);
        SelectObject(dc, ob);
        DeleteObject(line);
        DeleteObject(br);
    }

    void PaintGestureFigure(Canvas& c, bool rightSide, int top, int hoverRow, int hoverZone)
    {
        HDC dc = c.dc;
        if (!rightSide)
        {
            PaintGestureBody(c, top);
            // Zones: outlined while set, tinted amber while a hand is in them now.
            for (int z = 0; z < bmvr::kGestureZoneCount; ++z)
            {
                const ZoneBox b = GestureZoneBox(z);
                const bool on = GestureZoneOn(z);
                const bool hot = (g_GestureHot & (1u << z)) || (g_GestureHot & (1u << (8 + z)));
                if (hot)
                    TintRect(c, b.x0, top + b.y0, b.x1, top + b.y1, kAmber, 130);
                const COLORREF edge = hot ? kAmber : on ? RGB(255, 200, 90) : RGB(140, 146, 154);
                HPEN pen = CreatePen(on || hot ? PS_SOLID : PS_DOT, hot ? 6 : on ? 4 : 1, edge);
                HGDIOBJ op = SelectObject(dc, pen);
                HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
                RoundRect(dc, b.x0, top + b.y0, b.x1, top + b.y1, 24, 24);
                SelectObject(dc, ob);
                SelectObject(dc, op);
                DeleteObject(pen);
            }
            // How a Dynamic holster works, while one is set (user 2026-12-23).
            bool dynamicZone = false;
            for (int z = 0; z < bmvr::kGestureWeaponZoneCount; ++z)
                dynamicZone = dynamicZone || std::lround(bmvr::g_GestureRight[z]) == bmvr::kGestureDynamic;
            if (dynamicZone && bmvr::g_DynamicHolsterLongSwap)
                c.text("Dynamic holsters: short grip draws the weapon, hold grip to put the one in your hand there",
                    40, top + kGestureFigureH - 84, kTexW - 40, top + kGestureFigureH - 44, kText, 32, false, DT_CENTER);
            // Manual reload with no zone set to Ammo: no way to reload.
            bool ammoZone = false;
            for (int z = 0; z < bmvr::kGestureZoneCount; ++z)
                ammoZone = ammoZone || std::lround(bmvr::g_GestureLeft[z]) == bmvr::kGestureAmmo;
            if (bmvr::PhysicalWeapon(bmvr::g_VrMagReload) && !ammoZone)
                c.text(bmvr::g_LeftHanded ? "! Manual reload is on, but no zone gives ammo: set a right hand to Ammo"
                    : "! Manual reload is on, but no zone gives ammo: set a left hand to Ammo",
                    40, top + kGestureFigureH - 34, kTexW - 40, top + kGestureFigureH, kAlert, 28, true, DT_CENTER);
        }
        const int cx0 = rightSide ? kGCardR0 : kGCardL0, cx1 = cx0 + kGCardW;
        if (const int reset = rightSide ? GesturePosResetRow() : -1; reset >= 0)
        {
            const bool hv = hoverRow == reset, armed = g_ZoneResetArmedAt != 0;
            const int y0 = top + kPosResetY, y1 = y0 + kPosResetH;
            c.fill(cx0, y0, cx1, y1, hv ? kBtnHover : RGB(26, 31, 38));
            c.text(armed ? "Click again to reset positions" : Rows()[reset].label, cx0 + 10, y0, cx1 - 10, y1,
                hv ? RGB(0, 0, 0) : armed ? kAmber : kDim, 28, armed, DT_CENTER);
            c.text("Only where the areas are. What they do stays.", cx0, y1 + 4, cx1, y1 + 40, kDim, 24, false, DT_CENTER);
        }
        for (const GestureCard& card : GestureCards(rightSide))
        {
            PaintCard(c, cx0, cx1, top + card.y0, top + card.y1, card.head, card.lines, hoverRow);
            bool hot = false;
            for (const CardLine& ln : card.lines)
                hot |= ln.row == hoverRow;
            // The leader line ends on the zone box's side facing the card
            // (user 2026-11-23: no line into the zone, no dot).
            const ZoneBox b = GestureZoneBox(card.zone);
            const int ax = rightSide ? b.x1 : b.x0, ay = top + (b.y0 + b.y1) / 2;
            const int ly = top + card.y0 + kCardHeadPx / 2;
            const int edge = rightSide ? cx0 : cx1;
            const int elbow = rightSide ? cx0 - 24 : cx1 + 24;
            const COLORREF ink = hot ? kAmber : RGB(170, 140, 80);
            HPEN pen = CreatePen(PS_SOLID, hot ? 5 : 3, ink);
            HGDIOBJ op = SelectObject(dc, pen);
            MoveToEx(dc, edge, ly, nullptr);
            LineTo(dc, elbow, ly);
            LineTo(dc, ax, ay);
            SelectObject(dc, op);
            DeleteObject(pen);
        }
    }
    // The GESTURES tab is the one shown.
    bool GestureTabShown()
    {
        const auto& rows = Rows();
        const Layout& l = GetLayout();
        for (int i = 0; i < static_cast<int>(rows.size()); ++i)
            if (rows[i].kind == RowKind::GestureFigure)
                return l.tab[i] == g_Tab;
        return false;
    }

    // Body-texture rect a row paints into (Paint below draws nothing outside it).
    RECT RowPaintRect(int i)
    {
        const Row& r = Rows()[i];
        const Layout& l = GetLayout();
        if (r.kind == RowKind::Tab)   // with the missing-hooks frame
            return RECT{ l.x0[i] - 6, l.top[i] - 2, l.x1[i] + 6, l.top[i] + kTabPx + 6 };
        if (r.kind == RowKind::SubTab)
            return RECT{ l.x0[i], l.top[i], l.x1[i], l.top[i] + kSubTabPx };
        if (IsTuneRow(r))
            return RECT{ l.x0[i], l.top[i], l.x1[i], l.top[i] + kTuneH };
        if (r_IsTabReset(r))          // with the "+N dev rows changed" note
            return RECT{ l.x0[i], l.top[i], l.x1[i] + 340, l.top[i] + kRowPx };
        if (r.kind == RowKind::Close)
            return RECT{ 0, l.top[i], kTexW, l.top[i] + kRowPx };
        const int x = RowX(i), y = RowTop(i);
        return RECT{ x, y, x + kColW, y + RowHeight(r) };
    }

    // Where hover state `hover` (row, 1000 + picker cell, -1) is drawn, for a
    // hover-only repaint. False: not a plain rect (controller-picture card
    // lines and leader lines, gesture zones): repaint everything.
    bool HoverPaintRect(int hover, std::vector<RECT>& out)
    {
        if (hover < 0)
            return true;
        if (hover >= kWizElem)
        {
            const int page = g_Wiz;
            if (page < 0 || g_PickerRow >= 0)
                return false;
            out.push_back(WizElemRect(page, hover));
            return true;
        }
        if (hover >= 1000)
        {
            if (g_PickerRow < 0)
                return false;
            const int a = hover - 1000;
            if (a == kPickerCancel)
            {
                const int cy = PickerCancelY();
                out.push_back(RECT{ kTexW / 2 - 200, cy, kTexW / 2 + 200, cy + kPickerCellH });
                return true;
            }
            const int cx0 = PickerX0() + (a % kPickerCols) * (kPickerCellW + kPickerGap);
            const int cy0 = PickerGridY() + (a / kPickerCols) * (kPickerCellH + kPickerGap);
            out.push_back(RECT{ cx0 - 4, cy0 - 4, cx0 + kPickerCellW + 4, cy0 + kPickerCellH + 4 });
            return true;
        }
        const auto& rows = Rows();
        if (hover >= static_cast<int>(rows.size()) || g_PickerRow >= 0)
            return false;
        const Row& r = rows[hover];
        const bool always = r.kind == RowKind::Tab || r.kind == RowKind::Close || r.kind == RowKind::SubTab
            || r_IsTabReset(r) || IsTuneRow(r);
        if (!always && (GetLayout().tab[hover] != g_Tab || r.kind == RowKind::BindPicture || r.kind == RowKind::GestureFigure
            || IsGestureSlotRow(r)))
            return false;
        out.push_back(RowPaintRect(hover));
        return true;
    }

    // Tab shows controller pictures (ComposeWings draws over the body) or the gesture figure.
    bool TabHasFigures()
    {
        const auto& rows = Rows();
        const Layout& l = GetLayout();
        for (int i = 0; i < static_cast<int>(rows.size()); ++i)
            if ((rows[i].kind == RowKind::BindPicture || rows[i].kind == RowKind::GestureFigure) && l.tab[i] == g_Tab)
                return true;
        return false;
    }

    // A row's label. Under the pointer and changed: a small line with what holding the
    // trigger puts back, and the fill while it is held.
    // Red warning triangle with a white "!", s px wide and high.
    void PaintWarnSign(Canvas& c, int x, int y, int s)
    {
        for (int k = 0; k < s; k += 2)
            c.fill(x + (s - k) / 2 - 1, y + k, x + (s + k) / 2 + 1, y + k + 2, kAlert);
        const int m = x + s / 2, w = (std::max)(2, s / 10);
        c.fill(m - w / 2, y + s * 34 / 100, m - w / 2 + w, y + s * 68 / 100, RGB(255, 255, 255));
        c.fill(m - w / 2, y + s * 76 / 100, m - w / 2 + w, y + s * 88 / 100, RGB(255, 255, 255));
    }

    void PaintRowLabel(Canvas& c, int i, const char* label, int x, int y0, int y1, COLORREF ink, bool hover)
    {
        const Row& r = Rows()[i];
        const int x1 = x + kMinusX0 - (r.kind == RowKind::Bind ? 130 : 10);
        const int gv = GameVideoIndex(r.key), level = GameVideoLevel(gv);
        const char* cost = GameVideoCost(gv);
        if (*cost && !(hover && i == g_ResetHoldRow && g_ResetHoldStep > 0))
        {
            // Name over what the level costs; heavy with the warning sign.
            const int lx = level == 2 ? x + 92 : x + 40;
            if (level == 2)
                PaintWarnSign(c, x + 40, y0 + 12, 40);
            c.text(label, lx, y0, x1, y0 + 38, ink, 30, level == 2, DT_LEFT);
            int px = 24;
            while (px > 18 && c.textWidth(cost, px, false) > x1 - lx)
                px -= 2;
            c.text(cost, lx, y0 + 32, x1, y1 - 2, kText, px, false, DT_LEFT);
            return;
        }
        if (!hover || !RowHoldResets(r))
        {
            int px = 34;   // long names get a smaller font instead of being cut off
            while (px > 22 && c.textWidth(label, px, false) > kMinusX0 - 50)
                px -= 2;
            c.text(label, x + 40, y0, x + kMinusX0 - 10, y1, ink, px, false, DT_LEFT);
            return;
        }
        if (i == g_ResetHoldRow && g_ResetHoldStep > 0)
            c.fill(x + 32, y0 + 4, x + 32 + (x1 - x - 32) * g_ResetHoldStep / kResetHoldSteps, y1 - 4, RGB(120, 84, 0));
        int px = 30;
        while (px > 20 && c.textWidth(label, px, false) > x1 - x - 40)
            px -= 2;
        c.text(label, x + 40, y0, x1, y0 + 36, ink, px, false, DT_LEFT);
        c.text(("Hold: reset to " + RowDefaultText(r)).c_str(), x + 40, y0 + 32, x1, y1 - 2, kText, 26, false, DT_LEFT);
    }

    // Setup wizard: intro, choice cards, what each row does, and the bottom buttons
    // (Paint draws the rows themselves).
    void PaintWizard(Canvas& c, int page, int hoverId)
    {
        // Text lines split at '\n', the block centred on yMid.
        auto lines = [&](const char* s, int x0, int x1, int yMid, int lineH, int px, bool bold, COLORREF ink, UINT align) {
            std::vector<std::string> out(1);
            for (const char* q = s; *q; ++q)
                if (*q == '\n')
                    out.emplace_back();
                else
                    out.back() += *q;
            int y = yMid - static_cast<int>(out.size()) * lineH / 2;
            for (const std::string& t : out)
            {
                c.text(t.c_str(), x0, y, x1, y + lineH, ink, px, bold, align);
                y += lineH;
            }
        };
        char step[32]{};
        _snprintf(step, sizeof(step) - 1, "Step %d of %d", page + 1, static_cast<int>(kWizPages));
        c.text(step, c.w - 440, 10, c.w - 40, kHeaderPx - 10, kDim, 34, false, DT_RIGHT);
        lines(WizIntro(page), 40, c.w - 40, kWizIntroY + 52, 46, 36, false, kText, DT_LEFT);
        const auto& rows = Rows();
        for (const WizRow& w : kWizRows)
        {
            const int i = w.page == page ? WizFindRow(w.id) : -1;
            if (i >= 0)
                lines(w.help, kColW + 20, c.w - 40, RowTop(i) + RowHeight(rows[i]) / 2, 38, 30, false,
                    RowDisabled(rows[i]) ? kDim : kText, DT_LEFT);
        }
        WizElemFind(page, [&](int e, const RECT& r) {
            const bool hover = e == hoverId;
            const int x0 = r.left, y0 = r.top, x1 = r.right, y1 = r.bottom;
            if (e < kWizElem + kWizCardCount)
            {
                const WizCard& card = kWizCards[e - kWizElem];
                const bool on = WizCardOn(e - kWizElem);
                c.fill(x0, y0, x1, y1, on ? kAmber : hover ? kDim : kBtn);
                c.fill(x0 + 6, y0 + 6, x1 - 6, y1 - 6, hover ? kRowHover : on ? RGB(52, 42, 16) : kBg);
                c.text(card.title, x0 + 30, y0 + 16, x1 - 30, y0 + 92, on ? kAmber : kText, 50, true, DT_LEFT);
                if (on)
                    c.text("SELECTED", x0 + 30, y0 + 16, x1 - 30, y0 + 92, kAmber, 26, true, DT_RIGHT);
                lines(card.lines, x0 + 30, x1 - 20, (y0 + 92 + y1 - 16) / 2, 52, 36, false, kText, DT_LEFT);
                return false;
            }
            const bool wait = e == kWizNext && WizNeedsGunPick();
            const bool main = e == kWizNext && !wait;
            c.fill(x0, y0, x1, y1, hover ? kText : main ? kAmber : wait ? kDisabledBtn : kBtn);
            c.text(WizElemName(page, e), x0, y0, x1, y1, hover || main ? RGB(0, 0, 0) : e == kWizSkip || wait ? kDim : kText,
                e == kWizNext ? 40 : 34, true, DT_CENTER);
            return false;
        });
        if (page == kWizGuns)
        {
            const StyleSet* s = FindStyleSet("gunplay");
            const int at = s ? StyleIndex(*s) : -1;
            const bool need = WizNeedsGunPick(), picked = g_WizGunPicked;
            const bool custom = at < 0 && !need;
            const std::string note = need ? "Pick the one that sounds like you. You can switch at any time, also in the middle of the game."
                : custom ? "You have your own mix now. Picking a style replaces it."
                : picked ? "You can switch styles at any time, also in the middle of the game."
                : "You play with " + std::string(s->presets[at].name) + " now. Pick another one, or click Next to keep it.";
            c.text(note.c_str(), 40, kWizCardY + kWizCardH + 8, c.w - 40, kWizCardY + kWizCardH + 56, custom || need ? kAmber : kDim, 30, false, DT_LEFT);
        }
        if (page == kWizWelcome)
        {
            const int cur = bmvr::MatchBindPreset(g_PanelFamily);
            if (cur != 0 && cur != bmvr::BindPresetLeftHanded())
                c.text("You have your own button bindings: those stay as they are.", 40, kWizCardY + kWizCardH + 8,
                    c.w - 40, kWizCardY + kWizCardH + 56, kAmber, 30, false, DT_LEFT);
        }
        if (page == kWizReady)
        {
            int y = kContentTop + 48;
            for (const WizReadyLine& l : g_WizReady)
            {
                if (!l.what[0])
                    continue;
                c.text(l.button, 40, y, 760, y + 64, kAmber, 38, true, DT_LEFT);
                lines(l.what, 780, c.w - 40, y + 32, 42, 34, false, kText, DT_LEFT);
                y += 128;
            }
            // A last word from us, in the open space above "Start playing" (user 2026-12-24).
            lines("Black Mesa is the amazing work of Crowbar Collective. Thank you for bringing it to life!\nThis VR mod is made by fans, out of love for the Half-Life universe.\nWe hope you enjoy playing it as much as we enjoy making it!",
                40, c.w - 40, (y + GetLayout().closeTop) / 2, 56, 40, true, kAmber, DT_CENTER);
        }
    }

    void Paint(Canvas& c, int hoverRow, int hoverZone, const PanelClip* clip = nullptr)
    {
        const int wiz = g_Wiz;
        HRGN clipRgn = nullptr;
        if (clip)
        {
            clipRgn = CreateRectRgn(0, 0, 0, 0);
            for (const RECT& r : *clip)
            {
                HRGN one = CreateRectRgnIndirect(&r);
                CombineRgn(clipRgn, clipRgn, one, RGN_OR);
                DeleteObject(one);
            }
            SelectClipRgn(c.dc, clipRgn);
        }
        c.fill(0, 0, c.w, c.h, kBg);
        c.fill(0, 0, c.w, 6, kAmber);
        c.text(wiz >= 0 ? kWizTitle[wiz] : "VR SETTINGS", 40, 10, c.w - 40, kHeaderPx - 10, kAmber, 46, true, DT_LEFT);
        const Layout& l = GetLayout();
        if (wiz < 0)
        {
            // Tab bar: active tab amber, the others like buttons.
            c.fill(40, kHeaderPx + kTabPx + 4, c.w - 40, kHeaderPx + kTabPx + 8, kAmber);
            // Column divider.
            const bool subs = g_Tab >= 0 && g_Tab < static_cast<int>(l.subBar.size()) && l.subBar[g_Tab];
            c.fill(kColW - 2, kContentTop + (subs ? kSubTabPx + 20 : 0), kColW + 2, l.closeTop - 8, RGB(90, 70, 20));
        }
        const auto& rows = Rows();
        int page = -1;
        const int shownTab = TabPage(g_Tab);
        for (int i = 0; i < static_cast<int>(rows.size()); ++i)
        {
            page += PageStart(i) ? 1 : 0;
            const Row& r = rows[i];
            const bool hover = (i == hoverRow);
            if (wiz >= 0 && (r.kind == RowKind::Tab || r.kind == RowKind::Close || r.kind == RowKind::SubTab || r_IsTabReset(r) || IsTuneRow(r)))
                continue;
            if (r.kind == RowKind::Tab)
            {
                const bool active = page == shownTab;
                if (clip)
                {
                    const RECT pr = RowPaintRect(i);
                    if (!ClipHits(clip, pr.left, pr.top, pr.right, pr.bottom))
                        continue;
                }
                const int y0 = l.top[i], y1 = y0 + kTabPx;
                // Missing hooks: the DEBUG tab button is filled red (gameplay) or amber (debug only)
                // with "!" on both sides, so it shows from any tab; selected, a red/amber frame.
                const int alert = std::strcmp(r.label, "DEBUG") == 0 ? MissingHooksLevel() : 0;
                const COLORREF alertFill = alert == 2 ? kAlert : kAmber;
                if (alert && !active)
                {
                    c.fill(l.x0[i], y0 + 4, l.x1[i], y1, alertFill);
                    c.text("!   DEBUG   !", l.x0[i], y0 + 4, l.x1[i], y1, alert == 2 ? RGB(255, 255, 255) : RGB(0, 0, 0),
                        34, true, DT_CENTER);
                    continue;
                }
                if (alert)
                    c.fill(l.x0[i] - 6, y0 - 2, l.x1[i] + 6, y1 + 6, alert == 2 ? kAlert : RGB(255, 255, 255));
                c.fill(l.x0[i], y0 + 4, l.x1[i], y1, active ? kAmber : hover ? kRowHover : kBtn);
                // Six tabs: long names ("HANDS & WEAPONS") get a smaller font.
                const char* tabText = alert ? "!   DEBUG   !" : r.label;
                int tabPx = 32;
                while (tabPx > 22 && c.textWidth(tabText, tabPx, true) > l.x1[i] - l.x0[i] - 36)
                    tabPx -= 2;
                c.text(tabText, l.x0[i], y0 + 4, l.x1[i], y1, active ? RGB(0, 0, 0) : kText, tabPx, true, DT_CENTER);
                // One of the game's own video options is heavy: the warning sign shows from any tab.
                if (std::strcmp(r.label, "GRAPHICS") == 0 && GameVideoCount(2) > 0)
                    PaintWarnSign(c, l.x0[i] + 12, y0 + 18, 40);
                // Something on this tab differs from the defaults: a dot in the corner.
                int changedPages = 0;
                for (int p = page; p < static_cast<int>(l.subBar.size()) && TabPage(p) == page; ++p)
                    changedPages += TabChangedCount(p) > 0 ? 1 : 0;
                if (changedPages > 0)
                    c.fill(l.x1[i] - 22, y0 + 12, l.x1[i] - 10, y0 + 24, active ? RGB(0, 0, 0) : kAmber);
                continue;
            }
            if (r.kind == RowKind::SubTab)
            {
                if (!RowVisible(i))
                    continue;
                const bool active = page == g_Tab;
                const int x0 = l.x0[i], x1 = l.x1[i], y0 = l.top[i], y1 = y0 + kSubTabPx;
                if (clip && !ClipHits(clip, x0, y0, x1, y1))
                    continue;
                c.fill(x0, y0, x1, y1, active ? kAmber : hover ? kRowHover : kBtn);
                int px = 28;
                while (px > 18 && c.textWidth(r.label, px, true) > x1 - x0 - 44)
                    px -= 2;
                c.text(r.label, x0, y0, x1, y1, active ? RGB(0, 0, 0) : kText, px, true, DT_CENTER);
                if (TabChangedCount(page) > 0)
                    c.fill(x1 - 18, y0 + 8, x1 - 8, y0 + 18, active ? RGB(0, 0, 0) : kAmber);
                continue;
            }
            if (IsTuneRow(r))
            {
                const TuneTarget* tt = TuneNow();
                const int x0 = l.x0[i], x1 = l.x1[i], y0 = l.top[i], y1 = y0 + kTuneH;
                if (!tt || (clip && !ClipHits(clip, x0, y0, x1, y1)))
                    continue;
                c.fill(x0, y0, x1, y1, hover ? kBtnHover : kBtn);
                c.fill(x0, y0, x0 + 8, y1, kDevMark);
                c.text((std::string("Tune: ") + tt->name).c_str(), x0 + 16, y0, x1 - 8, y1, hover ? RGB(0, 0, 0) : kText, 34, true, DT_CENTER);
                continue;
            }
            if (clip && (r_IsTabReset(r) || RowVisible(i)))
            {
                const RECT pr = RowPaintRect(i);
                if (!ClipHits(clip, pr.left, pr.top, pr.right, pr.bottom))
                    continue;
            }
            if (r_IsTabReset(r))
            {
                // Danger red; dark grey + dim while the tab is all default (not clickable then).
                const int n = TabChangedCount(g_Tab);
                const bool armed = n > 0 && g_TabResetArmed == g_Tab;
                char label[64]{};
                if (armed)
                    _snprintf(label, sizeof(label) - 1, "Click again: reset %d", n);
                else if (n > 0)
                    _snprintf(label, sizeof(label) - 1, "Reset tab (%d changed)", n);
                else
                    _snprintf(label, sizeof(label) - 1, "Reset tab (all default)");
                const COLORREF fill = n == 0 ? kDisabledBtn : armed ? kAlert : hover ? RGB(170, 50, 40) : RGB(115, 35, 30);
                const int y0 = l.top[i] + 8, y1 = l.top[i] + kRowPx - 8;
                c.fill(l.x0[i], y0, l.x1[i], y1, fill);
                c.text(label, l.x0[i], l.top[i], l.x1[i], l.top[i] + kRowPx, n == 0 ? kDim : RGB(255, 255, 255), 30, true, DT_CENTER);
                // Hidden developer rows that differ from the default: a quiet
                // note after the button (they are not reset from here).
                const int hiddenDev = TabHiddenDevChangedCount(g_Tab);
                if (hiddenDev > 0)
                {
                    char note[64]{};
                    _snprintf(note, sizeof(note) - 1, "+%d dev row%s changed", hiddenDev, hiddenDev == 1 ? "" : "s");
                    c.text(note, l.x1[i] + 20, l.top[i], l.x1[i] + 340, l.top[i] + kRowPx, kDim, 24, false, DT_LEFT);
                }
                continue;
            }
            if (!RowVisible(i))
                continue;
            const int y0 = RowTop(i), y1 = y0 + RowHeight(r);
            const int x = r.kind == RowKind::Close ? 0 : RowX(i);
            const int cw = r.kind == RowKind::Close ? c.w : kColW, mid = x + cw / 2;
            if (IsHeading(r.kind))
            {
                int tx = x + 40;
                std::string head = SectionText(r);
                if (i == g_TuneMark && wiz < 0)
                    c.fill(x + 16, y0 + 2, x + cw - 16, y1 - 2, RGB(90, 60, 0));
                if (bmvr::g_PanelDevRows && wiz < 0)
                {
                    // Fold arrow: right (folded) or down (open), from 2 px strips.
                    if (hover)
                        c.fill(x + 16, y0 + 2, x + cw - 16, y1 - 2, kRowHover);
                    const int folded = l.folded[i];
                    const int ax = x + 40, ay = (y0 + 8 + y1) / 2;
                    for (int k = 0; k < 8; ++k)
                    {
                        if (folded)   // right-pointing: columns narrowing to the tip
                            c.fill(ax + 2 * k, ay - 8 + k, ax + 2 * k + 2, ay + 8 - k, kAmber);
                        else          // down-pointing: rows narrowing to the tip
                            c.fill(ax + k, ay - 6 + k, ax + 16 - k, ay - 5 + k, kAmber);
                    }
                    tx = x + 68;
                    if (folded)
                        head += "  (" + std::to_string(folded) + ")";
                }
                c.text(head.c_str(), tx, y0 + 8, x + cw - 40, y1, kAmber, 26, true, DT_LEFT);
                if (r.kind == RowKind::DevSection)
                    c.text("developer", x + 40, y0 + 8, x + cw - 40, y1, kDevMark, 22, false, DT_RIGHT);
                // 4 px: the panel is drawn minified without mipmaps, so 2 px lines dropped out.
                c.fill(x + 40, y1 - 6, x + cw - 40, y1 - 2, RGB(90, 70, 20));
                continue;
            }
            if (r.kind == RowKind::BindPicture)
            {
                PaintPicture(c, RowHand(r), y0, hoverRow);
                continue;
            }
            if (r.kind == RowKind::GestureFigure)
            {
                PaintGestureFigure(c, r.fmt && r.fmt[0] == 'R', y0, hoverRow, hoverZone);
                continue;
            }
            if (hover && r.kind != RowKind::Close)
                c.fill(x + 16, y0 + 2, x + cw - 16, y1 - 2, kRowHover);
            // Developer row (user 2026-12-04: tell them apart from player
            // settings): a violet bar at its left edge, also when it only
            // shows because it differs from the default.
            if (r.kind != RowKind::Close && IsDevRowAt(static_cast<size_t>(i)))
                c.fill(x + 20, y0 + 8, x + 28, y1 - 8, kDevMark);
            if (r.kind == RowKind::Bind || r.kind == RowKind::BindPreset)
            {
                // Like a Choice row: one wide button; a bind opens the action picker,
                // the preset row applies the next preset. Changed binds in amber.
                std::string name;
                COLORREF ink = kText;
                if (r.kind == RowKind::Bind)
                {
                    const bmvr::BindAction a = BindRowAction(r);
                    name = bmvr::BindActionLabel(a);
                    if (a != BindRowAction(r, true))
                        ink = kAmber;
                    PaintRowLabel(c, i, BindRowLabel(r).c_str(), x, y0, y1, ink, hover);
                }
                else
                {
                    c.text(r.label, x + 40, y0, x + kMinusX0 - 10, y1, kText, 34, false, DT_LEFT);
                    name = BindPresetText();
                    if (g_BindPresetArmed == g_Tab)
                    {
                        name = "Click again: replace your binds";
                        ink = kAlert;
                    }
                }
                const int bx0 = x + kMinusX0 - 120;
                c.fill(bx0, y0 + 10, x + kPlusX1, y1 - 10, hover ? kBtnHover : kBtn);
                int fontPx = 30;
                while (fontPx > 20 && c.textWidth(name.c_str(), fontPx, true) > (kPlusX1 - 36 - kMinusX0 + 120) - 16)
                    fontPx -= 2;
                c.text(name.c_str(), bx0, y0, x + kPlusX1 - 36, y1, hover ? RGB(0, 0, 0) : ink, fontPx, true, DT_CENTER);
                if (r.kind == RowKind::Bind)
                    PaintOpensList(c, x + kPlusX1 - 24, (y0 + y1) / 2, hover ? RGB(0, 0, 0) : kDim);
                else
                    c.text(">", x + kPlusX1 - 40, y0, x + kPlusX1 - 8, y1 - 2, hover ? RGB(0, 0, 0) : kDim, 30, true, DT_CENTER);
                continue;
            }
            if (r.kind == RowKind::Close)
            {
                c.fill(mid - 120, y0 + 8, mid + 120, y1 - 8, hover ? kBtnHover : kBtn);
                c.text("Close", x, y0, x + cw, y1, hover ? RGB(0, 0, 0) : kText, 34, true, DT_CENTER);
                continue;
            }
            if (r.kind == RowKind::Button)
            {
                // At least 360 px, wider for a long label, never past the column.
                const int half = (std::min)(cw / 2 - 24, (std::max)(180, c.textWidth(r.label, 34, true) / 2 + 28));
                const bool fix = r.fmt && std::strcmp(r.fmt, "game_video_fix") == 0;
                const bool off = fix && RowDisabled(r);
                const COLORREF fill = off ? kDisabledBtn : hover ? kBtnHover : fix && GameVideoCount(2) > 0 ? kAlert : kBtn;
                c.fill(mid - half, y0 + 8, mid + half, y1 - 8, fill);
                c.text(r.label, x, y0, x + cw, y1, off ? kDim : hover ? RGB(0, 0, 0) : kText, 34, true, DT_CENTER);
                continue;
            }
            if (r.kind == RowKind::Info)
            {
                const std::string info = InfoText(r);
                if (r.fmt && std::strcmp(r.fmt, "gunhand_note") == 0)
                {
                    int fontPx = 28;
                    while (fontPx > 20 && c.textWidth(info.c_str(), fontPx, false) > cw - 80)
                        fontPx -= 2;
                    c.text(info.c_str(), x + 40, y0, x + cw - 40, y1, kAmber, fontPx, false, DT_LEFT);
                    continue;
                }
                if (r.fmt && std::strcmp(r.fmt, "game_video") == 0)
                {
                    const bool heavy = GameVideoCount(2) > 0;
                    if (heavy)
                    {
                        c.fill(x + 16, y0 + 4, x + cw - 16, y1 - 4, kAlert);
                        c.text(info.c_str(), x + 40, y0, x + cw - 40, y1, RGB(255, 255, 255), 34, true, DT_CENTER);
                        continue;
                    }
                    c.text(r.label, x + 40, y0, x + kMinusX0 - 10, y1, kDim, 34, false, DT_LEFT);
                    c.text(info.c_str(), x + kMinusX0 - 60, y0, x + cw - 40, y1, GameVideoNeedsRestart() ? kAmber : kOn, 30, true, DT_RIGHT);
                    continue;
                }
                const int level = (r.fmt && std::strcmp(r.fmt, "missing_hooks") == 0) ? MissingHooksLevel() : 0;
                if (level == 0)
                {
                    c.text(RowLabelText(r).c_str(), x + 40, y0, x + kMinusX0 - 10, y1, kDim, 34, false, DT_LEFT);
                    c.text(info.c_str(), x + kMinusX0, y0, x + cw - 40, y1, kOn, 30, true, DT_RIGHT);
                    continue;
                }
                // Something is missing: a filled bar across the column, red for gameplay hooks.
                const COLORREF bar = level == 2 ? kAlert : kAmber;
                const COLORREF ink = level == 2 ? RGB(255, 255, 255) : RGB(0, 0, 0);
                c.fill(x + 16, y0 + 4, x + cw - 16, y1 - 4, bar);
                c.text(level == 2 ? "! MISSING HOOKS" : "! Missing hooks", x + 40, y0, x + kMinusX0 - 10, y1, ink, 34, true, DT_LEFT);
                c.text(info.c_str(), x + kMinusX0 - 60, y0, x + cw - 40, y1, ink, 30, true, DT_RIGHT);
                continue;
            }
            // Depends on a setting that is off: everything in kDim, dark buttons.
            const bool dis = RowDisabled(r);
            const bool changed = RowChanged(r);
            // One of the game's own options at a heavy level: red, not the amber of a changed setting.
            const int gameLevel = GameVideoLevel(GameVideoIndex(r.key));
            const COLORREF ink = dis ? kDim : gameLevel == 2 ? RGB(255, 255, 255) : changed || gameLevel == 1 ? kAmber : kText;
            const COLORREF btn = dis ? kDisabledBtn : gameLevel == 2 ? kAlert : kBtn;
            PaintRowLabel(c, i, RowLabelText(r).c_str(), x, y0, y1, ink, hover && !dis);
            if (r.kind == RowKind::Choice || r.kind == RowKind::Preset)
            {
                // One wide button (the -/+ span): left half = previous value, right half = next, or it opens the list.
                c.fill(x + kMinusX0, y0 + 10, x + kPlusX1, y1 - 10, hover ? kBtnHover : btn);
                std::string name = r.kind == RowKind::Preset ? PresetText(r) : ChoiceText(r);
                // Long names ("Headset +10 (default)") get a smaller font instead of spilling over.
                const bool steps = RowSteps(r);
                const int room = (kPlusX1 - 36 - kMinusX0) - (steps ? 36 : 0) - 8;
                // Still too long: without " (default)" (the amber of a changed row tells it too).
                if (const size_t def = name.rfind(" (default)"); def != std::string::npos && c.textWidth(name.c_str(), 22, true) > room)
                    name.resize(def);
                int fontPx = 30;
                while (fontPx > 18 && c.textWidth(name.c_str(), fontPx, true) > room)
                    fontPx -= 2;
                c.text(name.c_str(), x + kMinusX0 + (steps ? 36 : 0), y0, x + kPlusX1 - 36, y1, hover ? RGB(0, 0, 0) : ink,
                    fontPx, true, DT_CENTER);
                // Arrow under the pointer drawn bold black, the other one dim.
                const COLORREF arrowIdle = hover ? RGB(60, 60, 60) : kDim;
                if (steps)
                    c.text("<", x + kMinusX0 + 8, y0, x + kMinusX0 + 40, y1 - 2,
                        hover && hoverZone == 0 ? RGB(0, 0, 0) : arrowIdle, hover && hoverZone == 0 ? 36 : 30, true, DT_CENTER);
                if (!steps)
                    PaintOpensList(c, x + kPlusX1 - 24, (y0 + y1) / 2, hover ? RGB(0, 0, 0) : arrowIdle);
                else
                    c.text(">", x + kPlusX1 - 40, y0, x + kPlusX1 - 8, y1 - 2,
                    hover && hoverZone != 0 ? RGB(0, 0, 0) : arrowIdle, hover && hoverZone == 2 ? 36 : 30, true, DT_CENTER);
            }
            else if (r.kind == RowKind::Toggle)
            {
                // fmt "!": the row reads as the flag's opposite ("precise fit" = not easy catch).
                const bool inverted = r.fmt && r.fmt[0] == '!' && r.fmt[1] == 0;
                const bool on = r.b && (*r.b != inverted);
                // fmt "Off name|On name" (Gun hand: Right | Left): a named
                // switch, both states in the button colour.
                const char* bar = r.fmt ? std::strchr(r.fmt, '|') : nullptr;
                if (bar)
                {
                    const std::string name = on ? std::string(bar + 1) : std::string(r.fmt, bar - r.fmt);
                    c.fill(x + kPillX0, y0 + 10, x + kPillX1, y1 - 10, dis ? kDisabledBtn : hover ? kBtnHover : kBtn);
                    c.text(name.c_str(), x + kPillX0, y0, x + kPillX1, y1, dis ? kDim : hover ? RGB(0, 0, 0) : ink, 30, true, DT_CENTER);
                }
                else
                {
                    c.fill(x + kPillX0, y0 + 10, x + kPillX1, y1 - 10, dis ? kDisabledBtn : on ? kOn : kOff);
                    c.text(on ? "ON" : "OFF", x + kPillX0, y0, x + kPillX1, y1, dis ? kDim : RGB(255, 255, 255), 30, true, DT_CENTER);
                }
            }
            else
            {
                char val[32]{};
                _snprintf(val, sizeof(val) - 1, r.fmt, r.f ? *r.f : 0.f);
                c.fill(x + kMinusX0, y0 + 10, x + kMinusX1 - 8, y1 - 10, (hover && hoverZone == 0) ? kBtnHover : btn);
                c.fill(x + kPlusX0 + 8, y0 + 10, x + kPlusX1, y1 - 10, (hover && hoverZone == 2) ? kBtnHover : btn);
                c.text("-", x + kMinusX0, y0, x + kMinusX1 - 8, y1 - 4, ink, 44, true, DT_CENTER);
                c.text("+", x + kPlusX0 + 8, y0, x + kPlusX1, y1 - 2, ink, 40, true, DT_CENTER);
                c.text(val, x + kValueX0, y0, x + kValueX1, y1, ink, 34, true, DT_CENTER);
            }
        }
        if (wiz >= 0)
            PaintWizard(c, wiz, hoverRow);
        // Action picker over the content area.
        if (g_PickerRow >= 0 && g_PickerRow < static_cast<int>(rows.size()))
        {
            const Row& pr = rows[g_PickerRow];
            const bool choice = pr.kind == RowKind::Choice;
            const std::vector<std::string> opts = choice ? ChoiceOptions(pr) : std::vector<std::string>{};
            int curIdx = -1, defIdx = -1;
            if (choice)
            {
                curIdx = static_cast<int>(std::lround((*pr.f - pr.lo) / pr.step));
                defIdx = static_cast<int>(std::lround((pr.defF - pr.lo) / pr.step));
            }
            else
            {
                curIdx = static_cast<int>(BindRowAction(pr));
                defIdx = static_cast<int>(BindRowAction(pr, true));
            }
            c.fill(24, kContentTop - 8, c.w - 24, l.closeTop - 8, RGB(10, 12, 15));
            c.fill(24, kContentTop - 8, c.w - 24, kContentTop - 4, kAmber);
            const std::string title = choice ? std::string(pr.label) + ":  pick one"
                : std::string(pr.fmt[0] == 'L' ? "Left " : "Right ") + BindRowLabel(pr) + ":  pick an action";
            c.text(title.c_str(), PickerX0(), PickerTitleY(), c.w - PickerX0(), PickerTitleY() + 64, kAmber, 40, true, DT_LEFT);
            const int count = choice ? static_cast<int>(opts.size()) : bmvr::kBindActionCount;
            for (int a = 0; a < count; ++a)
            {
                const int col = a % kPickerCols, row = a / kPickerCols;
                const int cx0 = PickerX0() + col * (kPickerCellW + kPickerGap);
                const int cy0 = PickerGridY() + row * (kPickerCellH + kPickerGap);
                const bool hv = hoverRow == 1000 + a;
                const bool isCur = curIdx == a;
                if (isCur)
                    c.fill(cx0 - 4, cy0 - 4, cx0 + kPickerCellW + 4, cy0 + kPickerCellH + 4, kAmber);
                c.fill(cx0, cy0, cx0 + kPickerCellW, cy0 + kPickerCellH, hv ? kBtnHover : kBtn);
                std::string label = choice ? opts[a] : std::string(bmvr::BindActionLabel(static_cast<bmvr::BindAction>(a)));
                if (defIdx == a)
                    label += choice && GameVideoIndex(pr.key) >= 0 ? " (recommended)" : " (default)";
                c.text(label.c_str(), cx0, cy0, cx0 + kPickerCellW, cy0 + kPickerCellH, hv ? RGB(0, 0, 0) : kText, 32, true, DT_CENTER);
            }
            const bool hvCancel = hoverRow == 1000 + kPickerCancel;
            const int cy = PickerCancelY();
            c.fill(c.w / 2 - 200, cy, c.w / 2 + 200, cy + kPickerCellH, hvCancel ? kBtnHover : kOff);
            c.text("Cancel", c.w / 2 - 200, cy, c.w / 2 + 200, cy + kPickerCellH, hvCancel ? RGB(0, 0, 0) : kText, 32, true, DT_CENTER);
        }
        if (!clip)
        {
            c.setAlpha(238);
            return;
        }
        for (const RECT& r : *clip)
            c.setAlpha(238, r);
        SelectClipRgn(c.dc, nullptr);
        DeleteObject(clipRgn);
    }

    struct MenuVertTex
    {
        float x, y, z, rhw;
        D3DCOLOR color;
        float u, v;
    };

    // Blended textured quad in the world (corners: top left, top right, bottom left, bottom right). False when a
    // corner is behind the eye (nothing drawn). Leaves flat-colour drawing set up.
    bool DrawWorldTexQuad(IDirect3DDevice9* device, const VR::EyeProjection& ep, const Vector (&corners)[4],
        IDirect3DTexture9* tex, D3DCOLOR color)
    {
        MenuVertTex v[4]{};
        const float uv[4][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 } };
        for (int i = 0; i < 4; ++i)
        {
            if (!ep.Project(corners[i], v[i].x, v[i].y, v[i].rhw))
                return false;
            v[i].color = color;
            v[i].u = uv[i][0];
            v[i].v = uv[i][1];
        }
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        VR::SetLinearClampSampler(device);
        VR::BindOverlayTexture(device, tex);
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(MenuVertTex));
        device->SetTexture(0, nullptr);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        return true;
    }
    struct MenuVert
    {
        float x, y, z, rhw;
        D3DCOLOR color;
    };
}

bool bmvr::WriteVrConfigValues(const std::vector<std::pair<std::string, std::string>>& kv,
    const std::vector<std::string>& drop)
{
    return WriteConfigValues(kv, drop);
}

std::string bmvr::CaptureSettingsScenario(Game* game)
{
    std::string out = "# VR panel switches and numbers (bmvr_* cvars) and engine settings at capture time\n";
    char line[256];
    for (const Row& r : Rows())
    {
        if ((!r.b && !r.f && !IsEngineCvarKey(r.key)) || GameVideoIndex(r.key) >= 0)
            continue;   // game: rows = the "engine" lines below
        if (IsEngineCvarKey(r.key))
        {
            float v = 0.f;
            if (game && game->GetConVarFloat(r.key + 5, v))
            {
                std::snprintf(line, sizeof(line), "cmd %s %g\n", r.key + 5, v);
                out += line;
            }
            continue;
        }
        const void* target = r.b ? static_cast<const void*>(r.b) : static_cast<const void*>(r.f);
        const float v = r.b ? (*r.b ? 1.f : 0.f) : *r.f;
        if (const char* cv = VrCvarNameFor(target))
            std::snprintf(line, sizeof(line), "cmd %s %g\n", cv, v);
        else if (r.key && r.key[0])
            std::snprintf(line, sizeof(line), "# config.txt %s = %g (from the capture's config copy)\n", r.key, v);
        else
            std::snprintf(line, sizeof(line), "# NOT RESTORED (session-only switch, no cvar): %s = %g\n", r.label, v);
        out += line;
    }
    // The settings the harness guard checks plus other picture cvars.
    static const char* kEngine[] = { "cl_csm_enabled", "cl_csm_qualitymode", "cl_csm_memoryusage", "np_gr_quality",
        "mat_motion_blur_enabled", "mat_fxaa_enabled", "r_occlusion", "r_occlusion_tracker_enabled", "mat_hdr_level", "nr_lights_quality",
        "nr_shadow_quality", "nr_shadow_res", "nr_shadow_filter_quality", "mat_specular", "mat_bloomscale",
        "r_waterforceexpensive", "r_waterforcereflectentities", "mat_antialias", "mat_picmip", "r_3dsky",
        "r_dopixelvisibility", "mat_queue_mode", "host_timescale", "fov_desired" };
    for (const char* name : kEngine)
    {
        float v = 0.f;
        if (game && game->GetConVarFloat(name, v))
        {
            std::snprintf(line, sizeof(line), "engine %s %g\n", name, v);
            out += line;
        }
    }
    return out;
}

void bmvr::CapturePanelDefaults()
{
    for (Row& r : Rows())
    {
        if (r.b)
            r.defB = *r.b;
        if (r.f)
            r.defF = *r.f;
        if (const int gv = GameVideoIndex(r.key); gv >= 0)
            r.defF = g_GameVideo[gv].rec;
    }
    g_DefaultsCaptured = true;
}

namespace
{
    // Debug row "God rays samples (test)": np_gr_quality_sample_count is an
    // archived cvar the menus set to 3 (64 taps). Override it only while a
    // level runs, keep the game's value, and put it back on level shutdown
    // (before quit writes config.cfg) or when the row goes back to Game.
    int g_GrSamplesSaved = -1;   // the game's value while overridden

    void TickGodRaySamples(Game* game, bool inLevel)
    {
        const int row = static_cast<int>(bmvr::g_GodRaySamples + 0.5f);
        const int want = row == 1 ? 2 : row == 2 ? 1 : row == 3 ? 4 : -1;   // 2 = 32 taps, 1 = 16, 4 = 128
        int cur = -1;
        if (!game->GetConVarInt("np_gr_quality_sample_count", cur))
            return;
        if (want >= 0 && inLevel)
        {
            if (g_GrSamplesSaved < 0)
                g_GrSamplesSaved = cur;
            if (cur != want && game->SetConVarInt("np_gr_quality_sample_count", want))
                Game::logMsg("God rays samples: np_gr_quality_sample_count %d -> %d (test row, game value %d kept)",
                    cur, want, g_GrSamplesSaved);
        }
        else if (g_GrSamplesSaved >= 0)
        {
            if (cur != g_GrSamplesSaved)
                game->SetConVarInt("np_gr_quality_sample_count", g_GrSamplesSaved);
            Game::logMsg("God rays samples: back to the game's %d", g_GrSamplesSaved);
            g_GrSamplesSaved = -1;
        }
    }
}

void VR::RestoreGodRaySamples()
{
    if (m_Game)
        TickGodRaySamples(m_Game, false);
}

// Game thread (FlushPendingGameUi): runs the panel's engine console commands
// and, while the panel is open, reads the engine cvars back into the rows so
// a refused command (cheat-protected) shows the real value.
void VR::FlushPanelEngineCommands()
{
    if (!m_Game)
        return;
    TickGodRaySamples(m_Game, m_GameplayEligible);
    std::vector<std::string> cmds;
    {
        std::lock_guard<std::mutex> lock(g_EngCmdLock);
        cmds.swap(g_EngCmds);
    }
    // The panel pauses the game, so the client sees noclip's new move type
    // only once the game runs again: until the read-back moves away from the
    // value at the click, the row keeps what was clicked (user 2026-11-17:
    // the row flipped back to off while noclip was on).
    static int s_noclipClickMoveType = -2;
    for (const std::string& c : cmds)
    {
        const bool ok = m_Game->ClientCmd_Unrestricted(c.c_str());
        Game::logMsg("VR settings console '%s' ok=%d", c.c_str(), ok ? 1 : 0);
        if (c == "noclip" && s_noclipClickMoveType == -2)
            s_noclipClickMoveType = m_Game->LocalPlayerMoveType();
    }
    static DWORD s_lastRead;
    const DWORD now = GetTickCount();
    if (!m_SettingsOpen || (cmds.empty() && now - s_lastRead < 500))
        return;
    s_lastRead = now;
    bool changed = false;
    // MOVETYPE_NOCLIP = 8.
    const int moveType = m_Game->LocalPlayerMoveType();
    static int s_lastMoveType = -2;
    if (moveType != s_lastMoveType)
    {
        static int s_mtLog;
        if (s_mtLog++ < 20)
            Game::logMsg("VR settings: player move type %d (noclip row %d)", moveType, g_DevNoclip ? 1 : 0);
        s_lastMoveType = moveType;
    }
    if (s_noclipClickMoveType != -2 && moveType != s_noclipClickMoveType)
        s_noclipClickMoveType = -2;   // the server's answer arrived
    if (s_noclipClickMoveType == -2 && moveType >= 0 && g_DevNoclip != (moveType == 8))
    {
        g_DevNoclip = moveType == 8;
        changed = true;
    }
    for (Row& r : Rows())
    {
        if (!IsEngineCvarKey(r.key))
            continue;
        float v = 0.f;
        if (!m_Game->GetConVarFloat(r.key + 5, v))
            continue;
        if (r.kind == RowKind::Toggle && r.b && *r.b != (v != 0.f))
        {
            *r.b = v != 0.f;
            changed = true;
        }
        else if ((r.kind == RowKind::Number || r.kind == RowKind::Choice) && r.f && std::fabs(*r.f - v) > 1e-4f)
        {
            *r.f = v;
            changed = true;
        }
    }
    changed = ReadGameVideo(m_Game) || changed;
    {
        // Video-settings FXAA: the FXAA rows are greyed while it is off.
        float fx = 1.f;
        if (m_Game->GetConVarFloat("mat_fxaa_enabled", fx) && g_FxaaVideoOn != (fx != 0.f))
        {
            g_FxaaVideoOn = fx != 0.f;
            changed = true;
        }
    }
    if (changed)
        m_SettingsDirty = true;
}

IDirect3DTexture9* VR::SettingsGearTexture(IDirect3DDevice9* device)
{
    if (!device)
        return nullptr;
    if (g_Gfx.device && g_Gfx.device != device)
        ReleaseGfx();
    g_Gfx.device = device;
    if (!g_Gfx.gearGpu)
    {
        Canvas c(256, 128);
        if (!c.ok())
            return nullptr;
        c.fill(0, 0, c.w, c.h, RGB(0, 0, 0));
        c.text("VR", 0, 0, c.w, 92, RGB(255, 255, 255), 84, true, DT_CENTER);
        c.text("SETTINGS", 0, 84, c.w, 124, RGB(255, 255, 255), 30, true, DT_CENTER);
        // Alpha from brightness: white text on a transparent background.
        GdiFlush();
        for (int i = 0; i < c.w * c.h; ++i)
        {
            const uint32_t p = c.px[i];
            const uint32_t a = (std::max)({ p & 0xFF, (p >> 8) & 0xFF, (p >> 16) & 0xFF });
            c.px[i] = (a << 24) | 0x00FFFFFFu;
        }
        IDirect3DTexture9* sys = nullptr;
        if (!Upload(device, c, sys, g_Gfx.gearGpu))
        {
            if (g_Gfx.gearGpu) { g_Gfx.gearGpu->Release(); g_Gfx.gearGpu = nullptr; }
        }
        if (sys)
            sys->Release();
    }
    return g_Gfx.gearGpu;
}

IDirect3DTexture9* VR::PauseVrButtonTexture(IDirect3DDevice9* device, bool hover)
{
    // Own storage, not g_Gfx: this runs on the material thread (pause HUD
    // stamp), the panel and toasts on the render thread. Render-target
    // textures so StretchRect may read them.
    static IDirect3DDevice9* s_device = nullptr;
    static IDirect3DTexture9* s_tex[2] = {};
    if (!device)
        return nullptr;
    if (s_device != device)
    {
        for (IDirect3DTexture9*& t : s_tex)
            if (t) { t->Release(); t = nullptr; }
        s_device = device;
    }
    IDirect3DTexture9*& tex = s_tex[hover ? 1 : 0];
    if (tex)
        return tex;
    Canvas c(512, 128);
    if (!c.ok())
        return nullptr;
    const int b = 6;
    c.fill(0, 0, c.w, c.h, kAmber);
    c.fill(b, b, c.w - b, c.h - b, hover ? kAmber : kBg);
    c.text("VR SETTINGS", 0, 0, c.w, c.h, hover ? kBg : kAmber, 56, true, DT_CENTER);
    c.setAlpha(240);
    IDirect3DTexture9* sys = nullptr;
    if (FAILED(device->CreateTexture(c.w, c.h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr))
        || FAILED(device->CreateTexture(c.w, c.h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &tex, nullptr)))
    {
        if (sys) sys->Release();
        if (tex) { tex->Release(); tex = nullptr; }
        return nullptr;
    }
    D3DLOCKED_RECT lr{};
    bool ok = SUCCEEDED(sys->LockRect(0, &lr, nullptr, 0));
    if (ok)
    {
        for (int y = 0; y < c.h; ++y)
            std::memcpy(static_cast<uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch,
                c.px + static_cast<size_t>(y) * c.w, static_cast<size_t>(c.w) * 4u);
        sys->UnlockRect(0);
        ok = SUCCEEDED(device->UpdateTexture(sys, tex));
    }
    sys->Release();
    if (!ok)
    {
        tex->Release();
        tex = nullptr;
    }
    static int s_log;
    if (s_log++ < 2)
        Game::logMsg("Pause VR button texture (%s): %s", hover ? "hover" : "normal", ok ? "ok" : "FAILED");
    return tex;
}

// Headless runs (fake runtime) would stall on the setup wizard and write the
// live config.txt: only with BMVR_TEST_WELCOME=1 there.
static bool WelcomeWritesAllowed()
{
    static const bool s_allowed = !L4D2VR_FakeHelperActive() || GetEnvironmentVariableA("BMVR_TEST_WELCOME", nullptr, 0) > 0;
    return s_allowed;
}

// Puts the panel in front of the head, at the distance that fits its height.
void VR::LatchSettingsPanel()
{
    Vector body = m_HasStereoBodyOrigin ? m_StereoBodyOrigin : m_SetupOrigin;
    Vector fwd, right, up;
    GetViewBasis(&fwd, &right, &up);
    Vector yawFwd = fwd;
    yawFwd.z = 0.f;
    if (VectorNormalize(yawFwd) <= 0.01f)
        yawFwd = Vector(1.f, 0.f, 0.f);
    const Vector worldUp(0.f, 0.f, 1.f);
    // Source axes: x forward, y left, z up, so forward x up points right.
    Vector yawRight = CrossProduct(yawFwd, worldUp);
    VectorNormalize(yawRight);
    const Vector eye = GetViewOrigin(body);
    g_LatchDistHu = PanelDistanceHu();
    const Vector center = eye + yawFwd * g_LatchDistHu - worldUp * kPanelDropHu;
    // Same latching as the weapon menu: stored relative to the body and the
    // turn offset, so the panel stays put in the room while you look around.
    m_SettingsLatchDelta = center - body;
    m_SettingsLatchFwd = yawFwd;
    m_SettingsLatchRight = yawRight;
    m_SettingsLatchYaw = m_RotationOffsetY.load(std::memory_order_acquire);
}

void VR::OpenSettingsPanel()
{
    // Test only: BMVR_TEST_PANEL_TAB=<n> opens the panel on tab n (headless screenshots).
    static bool s_testTab = false;
    if (!s_testTab)
    {
        s_testTab = true;
        char v[8] = {};
        if (GetEnvironmentVariableA("BMVR_TEST_PANEL_TAB", v, sizeof(v)))
            g_Tab = std::atoi(v);
    }
    SetPanelController(m_OpenXrLastInputState);
    g_PickerRow = -1;
    g_ResetHoldRow = -1;
    g_ResetHoldStep = 0;
    g_DevShownSticky.clear();
    ++g_DevShownGen;
    // Latest first: what a hand held within the last minute, then the gun.
    g_TuneAt = 0;
    g_TuneMark = -1;
    const bool held = g_TuneHeld.name[0] && GetTickCount() - g_TuneHeldMs < kTuneHeldForMs;
    g_Tune[0] = held ? g_TuneHeld : g_TuneGun;
    g_Tune[1] = held ? g_TuneGun : TuneTarget{};
    // On a subtab that no longer shows (developer rows off, nothing changed there): its tab.
    if (const int base = TabPage(g_Tab); g_Wiz < 0 && base != g_Tab)
    {
        const Layout& l = GetLayout();
        for (int i = 0; i < static_cast<int>(Rows().size()); ++i)
            if (Rows()[i].kind == RowKind::SubTab && PageOf(i) == g_Tab && l.tab[i] < 0)
                g_Tab = base;
    }
    LatchSettingsPanel();
    m_SettingsOpen = true;
    m_SettingsHover = -1;
    m_SettingsHoverZone = -1;
    m_SettingsDirty = true;
    m_SettingsChanged = false;
    m_SettingsClickHeld = true;   // ignore the trigger until it is released once
    m_SettingsBackHeld = true;
    Buzz(bmvr::haptics::Ev::PanelOpen, vr::TrackedControllerRole_RightHand);
    // Pause without Black Mesa's menu (that would close the panel).
    m_SettingsPausedGame = bmvr::g_VrSettingsPause;
    if (m_SettingsPausedGame)
        m_PendingPauseCmd.store(1, std::memory_order_release);
    Game::logMsg("VR settings panel opened pause=%d", m_SettingsPausedGame ? 1 : 0);
}

// On every phase change (UpdateVrPhase): log Black Mesa's own video options when they changed (updates,
// addon switches and quality presets write them), and warn once in the headset while some are heavy.
// Never changed by the mod itself: the player decides (user 2026-11-30, 2026-12-22).
void VR::CheckGameVideoOptions()
{
    if (!m_Game)
        return;
    const bool first = g_GameLightsAtStart == kEngUnread;
    if (ReadGameVideo(m_Game))
    {
        std::string line;
        for (int i = 0; i < kGvCount; ++i)
        {
            char one[96]{};
            _snprintf(one, sizeof(one) - 1, " %s %g%s", g_GameVideo[i].key + 5, g_GameVideo[i].value,
                GameVideoLevel(i) == 2 ? "!" : "");
            line += one;
        }
        Game::logMsg("Game video options%s:%s (! = heavy; phase %s, map %s)", first ? "" : " CHANGED",
            line.c_str(), VrPhaseName(m_VrPhase), m_CurrentMapName.c_str());
        m_SettingsDirty = true;
    }
    if (GameVideoCount(2) == 0)
    {
        m_GameVideoToastShown = false;
        return;
    }
    if (!bmvr::g_GameVideoWarn || m_GameVideoToastShown || m_VrPhase != VrPhase::Gameplay || ToastVisible())
        return;
    m_GameVideoToastShown = true;
    std::string names;
    int listed = 0;
    for (int i = 0; i < kGvCount; ++i)
        if (GameVideoLevel(i) == 2 && ++listed <= 3)
            names += (names.empty() ? "" : ", ") + std::string(g_GameVideo[i].name);
    if (listed > 3)
        names += " and more";
    names += "\nShort on frame rate? Turn them down: VR settings, GRAPHICS tab";
    ShowToast("SOME VIDEO OPTIONS COST A LOT IN VR", 12000, names.c_str());
    Game::logMsg("Game video options: warning shown (%d)", listed);
}

void VR::ResetDevCheatRows()
{
    // User 2026-11-27: after a load or map change the rows still said on while
    // god / notarget were off. The flags are server-only (not in the client's
    // 11 networked player-flag bits), so the rows follow the load instead.
    if (!g_DevGod && !g_DevNotarget)
        return;
    Game::logMsg("VR settings: map load, God mode / No target rows reset to off (were %d/%d)",
        g_DevGod ? 1 : 0, g_DevNotarget ? 1 : 0);
    g_DevGod = false;
    g_DevNotarget = false;
    m_SettingsDirty = true;
}

// Changed rows and buttons to config.txt (panel close, each wizard page).
void VR::SaveSettingsPanel()
{
    if (m_SettingsChanged)
    {
        std::vector<std::pair<std::string, std::string>> kv;
        std::vector<std::string> drop;
        for (const Row& r : Rows())
        {
            if (!r.key || IsEngineKey(r.key))
                continue;
            if (IsDefault(r))
                drop.emplace_back(r.key);
            else
                kv.emplace_back(r.key, FormatValue(r));
        }
        // Retired keys (their rows were replaced; migrated on load).
        drop.emplace_back("VrGlockRapidAlt");   // -> VrGlockFastPulls (2026-12-14)
        drop.emplace_back("WalkDirection");     // -> WalkDir, renumbered (2026-12-15)
        if (g_BindsChanged)
            bmvr::CollectBindConfig(g_PanelFamily, kv, drop);
        const bool ok = WriteConfigValues(kv, drop);
        Game::logMsg("VR settings saved to config.txt: %s (%d set, %d at default left out)",
            ok ? "ok" : "FAILED", static_cast<int>(kv.size()), static_cast<int>(drop.size()));
    }
    m_SettingsChanged = false;
    g_BindsChanged = false;
}

void VR::CloseSettingsPanel(const char* why)
{
    if (!m_SettingsOpen)
        return;
    m_SettingsOpen = false;
    m_ZoneDrag = ZoneDrag{};
    SaveSettingsPanel();
    g_Wiz = -1;
    g_PickerRow = -1;
    // Closed by Black Mesa's pause menu: leave the pause to that menu.
    if (m_SettingsPausedGame && !(why && std::strcmp(why, "pause") == 0))
        m_PendingPauseCmd.store(2, std::memory_order_release);
    m_SettingsPausedGame = false;
    Game::logMsg("VR settings panel closed (%s)", why ? why : "");
}

// The gun hand was switched: with the buttons at the defaults the layout follows.
static void GunHandChanged()
{
    const int lh = bmvr::BindPresetLeftHanded();
    const int cur = bmvr::MatchBindPreset(g_PanelFamily);
    const int want = bmvr::g_LeftHanded ? (cur == 0 ? lh : -1) : (cur == lh ? 0 : -1);
    if (want >= 0)
    {
        bmvr::ApplyBindPreset(g_PanelFamily, want);
        g_BindsChanged = true;
    }
    Game::logMsg("VR settings: gun hand %s, buttons %s", bmvr::g_LeftHanded ? "left" : "right",
        want >= 0 ? bmvr::BindPresetName(want) : "kept");
}

void VR::WelcomeStep(bool paused)
{
    if (bmvr::g_VrWelcomeSeen || !WelcomeWritesAllowed())
        return;
    const DWORD now = GetTickCount();
    if (m_WelcomeTriedThisMap || !m_IsVREnabled || !m_GameplayEligible || m_VrPhase != VrPhase::Gameplay
        || IsMenuUp() || m_SettingsOpen || m_WeaponMenuOpen || paused)
    {
        m_WelcomeGameplaySinceMs = 0;
        return;
    }
    // Right at gameplay start (turn sync runs before gameplay): a new game
    // fires the BLACK MESA logo (env_credits, OnNewGame) at once and it fades
    // in over ~2 s; at 3 s it drew over the panel (user 2026-11-23). Pausing
    // this early freezes it before it shows.
    if (!m_WelcomeGameplaySinceMs)
        m_WelcomeGameplaySinceMs = now ? now : 1;
    if (now - m_WelcomeGameplaySinceMs < 250)
        return;
    m_WelcomeTriedThisMap = true;
    OpenSetupWizard("first start");
}

void VR::OpenSetupWizard(const char* why)
{
    const bool wasOpen = m_SettingsOpen;
    if (wasOpen)
        SaveSettingsPanel();
    g_PickerRow = -1;
    g_WizGunPicked = false;
    if (const StyleSet* s = FindStyleSet("gunplay"))
        g_WizOwnStyle = StyleIndex(*s) != s->def || !s->custom->empty();
    WizLayout(0, LayoutWant());   // built before the render thread can see the page
    g_Wiz = 0;
    if (wasOpen)
        LatchSettingsPanel();   // another height than the tab it was opened from
    else
        OpenSettingsPanel();
    g_Tab = 0;   // the wizard's rows sit on tab 0 (WizLayout)
    // Always paused, also with "Panel pauses the game" off.
    if (!m_SettingsPausedGame)
    {
        m_SettingsPausedGame = true;
        m_PendingPauseCmd.store(1, std::memory_order_release);
    }
    m_SettingsHover = -1;
    m_SettingsHoverZone = -1;
    m_SettingsDirty = true;
    Game::logMsg("Setup wizard opened (%s, map %s)", why, m_CurrentMapName.c_str());
}

// Next / Back: saves what changed, so an interrupted setup keeps its choices.
void VR::ShowSetupWizardPage(int page)
{
    SaveSettingsPanel();
    if (page == kWizReady)
    {
        static const struct { bmvr::BindAction action; const char* what; } kLines[] = {
            { bmvr::BindAction::VrSettings, "Opens the VR menu: every setting, also the ones you just picked." },
            { bmvr::BindAction::Pause, "Pause menu: save, load, the game's own options and quit." },
            { bmvr::BindAction::WeaponMenu, "Weapon menu: point at a weapon and let go to take it." },
            { bmvr::BindAction::Use, "Use: items from a distance, and what your hands cannot do themselves." },
        };
        int n = 0;
        for (const auto& l : kLines)
        {
            const char* label = nullptr;
            int hand = 0;
            bool hold = false;
            if (!FindBoundButton(l.action, l.action == bmvr::BindAction::VrSettings || l.action == bmvr::BindAction::WeaponMenu,
                    label, hand, hold) || !label)
                continue;
            WizReadyLine& out = g_WizReady[n++];
            const char* side = hand == 0 ? "left" : "right";
            strncpy_s(out.what, l.what, _TRUNCATE);
            // The fire button is Use too while the gun hand holds no gun (rightUse in vr.cpp).
            const char* fire = nullptr;
            int fireHand = 0;
            bool fireHold = false;
            if (l.action == bmvr::BindAction::Use
                && FindBoundButton(bmvr::BindAction::Fire, false, fire, fireHand, fireHold) && fire && fireHand != hand)
            {
                const char* fireSide = fireHand == 0 ? "left" : "right";
                if (std::strcmp(fire, label) == 0 && fireHold == hold)
                {
                    side = "either";
                    _snprintf_s(out.what, _TRUNCATE, "%s\nYour %s hand can do this only while it holds no gun.", l.what, fireSide);
                }
                else
                    _snprintf_s(out.what, _TRUNCATE, "%s\n%s (%s hand) does this too while that hand holds no gun.", l.what, fire, fireSide);
            }
            _snprintf_s(out.button, _TRUNCATE, "%s %s (%s hand)", hold ? "Hold" : "Press", label, side);
        }
        strncpy_s(g_WizReady[n].button, "Run setup again", _TRUNCATE);
        strncpy_s(g_WizReady[n++].what, "In the VR menu under General, whenever you want to go through this again.", _TRUNCATE);
        for (; n < static_cast<int>(std::size(g_WizReady)); ++n)
            g_WizReady[n].what[0] = 0;
    }
    g_Wiz = page;
    m_SettingsHover = -1;
    m_SettingsHoverZone = -1;
    m_SettingsDirty = true;
    Game::logMsg("Setup wizard: page %d/%d (%s)", page + 1, static_cast<int>(kWizPages), kWizTitle[page]);
}

void VR::ClickSetupWizard(int elem)
{
    const int page = g_Wiz;
    if (elem == kWizNext && WizNeedsGunPick())
        return;
    Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
    if (elem == kWizBack)
    {
        ShowSetupWizardPage(page - 1);
        return;
    }
    if (elem == kWizNext && page < kWizPages - 1)
    {
        ShowSetupWizardPage(page + 1);
        return;
    }
    if (elem == kWizNext || elem == kWizSkip)
    {
        // Only finishing or skipping counts as seen; the game menu or a load in
        // between brings the wizard back on the next map.
        if (!bmvr::g_VrWelcomeSeen && WelcomeWritesAllowed())
        {
            bmvr::g_VrWelcomeSeen = true;
            const bool ok = WriteConfigValues({ { "VrWelcomeSeen", "true" } }, {});
            Game::logMsg("Setup wizard: VrWelcomeSeen saved (%s)", ok ? "ok" : "FAILED");
        }
        const char* label = nullptr;
        int hand = 0;
        bool hold = false;
        const bool bound = FindBoundButton(bmvr::BindAction::VrSettings, true, label, hand, hold) && label;
        CloseSettingsPanel(elem == kWizSkip ? "setup skipped" : "setup done");
        if (elem == kWizSkip && bound)
        {
            char text[96]{};
            _snprintf(text, sizeof(text) - 1, "%s %s (%s hand) for the VR menu", hold ? "Hold" : "Press", label,
                hand == 0 ? "left" : "right");
            ShowToast("SETUP SKIPPED", 5000, text);
        }
        return;
    }
    const int i = elem - kWizElem;
    if (i < 0 || i >= kWizCardCount || WizCardOn(i))
        return;
    switch (kWizCards[i].page)
    {
    case kWizWelcome:
        bmvr::g_LeftHanded = !bmvr::g_LeftHanded;
        GunHandChanged();
        break;
    case kWizMovement:
        bmvr::g_SnapTurning = !bmvr::g_SnapTurning;
        break;
    default:
        g_WizGunPicked = true;
        if (const StyleSet* s = FindStyleSet("gunplay"))
            for (size_t k = 0; k < s->presets.size(); ++k)
                if (std::strcmp(s->presets[k].name, kWizCards[i].title) == 0)
                    StylePick(*s, static_cast<int>(k));
        break;
    }
    m_SettingsChanged = true;
    m_SettingsDirty = true;
    Game::logMsg("Setup wizard: %s", kWizCards[i].title);
}

void VR::SettingsPanelFrame(Vector& origin, Vector& fwd, Vector& right, Vector& up) const
{
    Vector body;
    float rotY = 0.f;
    MenuDrawBody(body, rotY);
    const float yawDelta = rotY - m_SettingsLatchYaw;
    const float a = yawDelta * (kPi / 180.f), c = cosf(a), s = sinf(a);
    auto yaw = [&](const Vector& v) { return Vector(v.x * c - v.y * s, v.x * s + v.y * c, v.z); };
    origin = body + yaw(m_SettingsLatchDelta);
    fwd = yaw(m_SettingsLatchFwd);
    right = yaw(m_SettingsLatchRight);
    up = Vector(0.f, 0.f, 1.f);
}

// What the hands hold, for the panel's "Tune" button (only while it is closed: the
// panel itself needs the hands). Every frame, cheap.
void VR::NoteTuneTargets()
{
    if (!m_GameplayEligible)
        return;
    auto set = [](TuneTarget& t, const char* name, const char* section) {
        if (std::strcmp(t.name, name) != 0)
        {
            _snprintf(t.name, sizeof(t.name) - 1, "%s", name);
            t.name[sizeof(t.name) - 1] = 0;
        }
        t.section = section;
    };
    const char *name = nullptr, *section = nullptr;
    for (int h = 0; h < 2 && !name; ++h)
    {
        const ValvePin& p = m_ValvePin[h];
        if (p.valid)
        {
            const bool xen = p.lever && !p.door && bmvr::IsXenLeverModel(p.model);
            name = p.door ? "door" : p.tram ? "train lever" : p.gun ? "mounted gun" : xen ? "Xen lever"
                : p.lever ? "lever" : "valve";
            section = p.door ? "DOORS" : xen ? "XEN LEVERS"
                : p.lever ? "LEVER GRIP TUNING (SAVED PER LEVER MODEL)" : "VALVE GRIP TUNING (ALL WHEELS)";
        }
        else if (m_LadderPin[h].valid)
        {
            name = "ladder";
            section = "LADDER GRIP TUNING (SAVED PER LADDER MODEL)";
        }
        else if (CarryFlareInHand(h == 0))
        {
            name = "flare";
            section = "FLARE IN HAND";
        }
    }
    if (name)
    {
        set(g_TuneHeld, name, section);
        g_TuneHeldMs = GetTickCount();
    }
    std::string key;
    {
        std::lock_guard<std::recursive_mutex> lock(m_ControllerMutex);
        if (m_HasHeldWeapon && !m_EmptyHands)
            key = m_VmClass.numpadKey;
    }
    static const struct { const char *key, *name, *section; } kGuns[] = {
        { "satchel", "satchel", "SATCHEL HANDS" }, { "rpg", "RPG rocket", "RPG ROCKET IN THE HAND" },
        { "crossbow", "crossbow scope", "CROSSBOW SCOPE" }, { "mp5", "MP5", nullptr }, { "gauss", "tau", nullptr },
        { "hgun", "hivehand", nullptr }, { "357", ".357", nullptr }, { "default", "held weapon", nullptr },
    };
    const char* const kGunRows = "HELD WEAPON TUNING (SAVED PER WEAPON)";
    if (key.empty())
    {
        g_TuneGun = TuneTarget{};
        return;
    }
    for (const auto& g : kGuns)
        if (key == g.key)
        {
            set(g_TuneGun, g.name, g.section ? g.section : kGunRows);
            return;
        }
    set(g_TuneGun, key.c_str(), kGunRows);
}

// Show page t (0 = GENERAL ... 5 = DEBUG, then DEBUG's further subtabs): the tab buttons and the harness
// (VR/paneltab.txt, bm-scenario "paneltab N") both come here.
void VR::SwitchSettingsTab(int t)
{
    int tabs = 0;
    const char* label = "?";
    for (const Row& r : Rows())
    {
        if (!PageStart(static_cast<size_t>(&r - Rows().data())))
            continue;
        if (tabs == t)
            label = r.label;
        ++tabs;
    }
    if (t < 0 || t >= tabs || t == g_Tab || g_Wiz >= 0)
        return;
    const int hBefore = TexH();
    g_Tab = t;
    g_TuneMark = -1;
    m_SettingsDirty = true;
    // A taller tab (DEBUG with developer rows) moves the panel back to
    // fit, the others come forward again (in the latched frame, like
    // the developer-rows switch).
    if (TexH() != hBefore)
    {
        const float d = PanelDistanceHu();
        m_SettingsLatchDelta = m_SettingsLatchDelta + m_SettingsLatchFwd * (d - g_LatchDistHu);
        Game::logMsg("VR settings panel: tab %d is %d px tall (was %d), distance %.1f -> %.1f",
            t, TexH(), hBefore, g_LatchDistHu, d);
        g_LatchDistHu = d;
        m_SettingsHover = -1;
        m_SettingsHoverZone = -1;
    }
    Game::logMsg("VR settings tab: %s", label);
}

void VR::UpdateSettingsPanel()
{
    // Test aids (bm-scenario "paneltab" / "panelclick"): a closed panel opens
    // first (user 2026-12-05: they are only used for that). The files stay
    // until the panel is open, then are read below.
    if (!m_SettingsOpen && m_GameplayEligible && !PauseUiActive())
    {
        static DWORD s_testOpenCheckMs = 0;
        const DWORD nowMs = GetTickCount();
        if (nowMs - s_testOpenCheckMs > 250)
        {
            s_testOpenCheckMs = nowMs;
            const std::string tabFile = bmvr::VrFilePath("paneltab.txt");
            const std::string clickFile = bmvr::VrFilePath("panelclick.txt");
            if (GetFileAttributesA(tabFile.c_str()) != INVALID_FILE_ATTRIBUTES
                || GetFileAttributesA(clickFile.c_str()) != INVALID_FILE_ATTRIBUTES)
            {
                Game::logMsg("VR settings panel: opened for a test aid");
                OpenSettingsPanel();
            }
        }
    }
    if (!m_SettingsOpen)
    {
        NoteTuneTargets();
        return;
    }
    // Test aid: VR/paneltab.txt "<n>" switches the open panel to tab n
    // (bm-scenario "paneltab N"; aiming the fake laser at the tab bar was
    // unreliable toward its ends).
    {
        const std::string tabFile = bmvr::VrFilePath("paneltab.txt");
        if (FILE* tf = std::fopen(tabFile.c_str(), "rb"))
        {
            int t = -1;
            const int got = std::fscanf(tf, "%d", &t);
            std::fclose(tf);
            std::remove(tabFile.c_str());
            if (got == 1)
                SwitchSettingsTab(t);
        }
    }
    // "Click again to reset this tab" goes back to normal after 3 s or on another tab.
    if (g_TabResetArmed >= 0 && (g_TabResetArmed != g_Tab || GetTickCount() - g_TabResetArmedAt > 3000))
    {
        g_TabResetArmed = -1;
        m_SettingsDirty = true;
    }
    if (g_BindPresetArmed >= 0 && (g_BindPresetArmed != g_Tab || GetTickCount() - g_BindPresetArmedAt > 3000))
    {
        g_BindPresetArmed = -1;
        m_SettingsDirty = true;
    }
    if (!m_GameplayEligible || PauseUiActive())
    {
        CloseSettingsPanel("pause");
        return;
    }
    if (g_ZoneResetArmedAt && (!GestureTabShown() || GetTickCount() - g_ZoneResetArmedAt > 3000))
    {
        g_ZoneResetArmedAt = 0;
        m_SettingsDirty = true;
    }
    // GESTURES tab: grab a zone with a grip and move it.
    UpdateGestureZoneDrag(GestureTabShown());
    if (SetPanelController(m_OpenXrLastInputState))
    {
        m_SettingsDirty = true;
        Game::logMsg("VR settings panel: controller %s (%s)", ControllerName(),
            L4D2VR_ControllerFamilyName(g_PanelFamily));
    }
    if (bmvr::g_ControlsPicture && (g_PanelFamily != 0 || g_PanelSystem[0]))
        bmvr::ctlmodel::Request(g_PanelFamily, g_PanelSystem, kPicW, kPicH);
    Vector origin, fwd, right, up;
    SettingsPanelFrame(origin, fwd, right, up);

    // Pointer: the right controller's own ray (not the shot trim).
    const Vector body = m_HasStereoBodyOrigin ? m_StereoBodyOrigin : m_SetupOrigin;
    const Vector start = GetRightControllerAbsPos(body);
    Vector dir;
    QAngle::AngleVectors(GetRightControllerAbsAngle(), &dir, nullptr, nullptr);
    int row = -1, zone = -1;
    bool onLabel = false;   // left of the row's value (binds, gesture slots: anywhere on it)
    int hitPx = -1, hitPy = -1;
    m_SettingsHitValid = false;
    const float denom = dir.Dot(fwd);
    if (fabsf(denom) > 1e-4f)
    {
        const float t = (origin - start).Dot(fwd) / denom;
        if (t > 0.f && t < 200.f)
        {
            const Vector hit = start + dir * t;
            const Vector rel = hit - origin;
            const float x = rel.Dot(right), y = rel.Dot(up);
            const float hw = kPanelWidthHu * 0.5f, hh = PanelHeightHu() * 0.5f;
            if (fabsf(x) <= hw && fabsf(y) <= hh)
            {
                m_SettingsHitX = x;
                m_SettingsHitY = y;
                m_SettingsHitValid = true;
                const int px = static_cast<int>((x / kPanelWidthHu + 0.5f) * kTexW);
                const int py = static_cast<int>((0.5f - y / PanelHeightHu()) * TexH());
                const int wiz = g_Wiz;
                const int elem = wiz >= 0 && g_PickerRow < 0 ? WizElemAt(wiz, px, py) : -1;
                const int r = g_PickerRow >= 0 || elem >= 0 ? -1 : RowAt(px, py);
                hitPx = px;
                hitPy = py;
                if (g_PickerRow >= 0)
                {
                    // Picker open: hover = 1000 + cell (action index or kPickerCancel).
                    const int cell = PickerCellAt(px, py);
                    if (cell >= 0)
                    {
                        row = 1000 + cell;
                        zone = 1;
                    }
                }
                else if (elem >= 0)
                {
                    row = elem;
                    zone = 1;
                }
                else if (r >= 0)
                {
                    row = r;
                    // -/+ zones only on number rows; elsewhere the zone
                    // flickered across the pill and repainted every frame.
                    const int cx = px - RowX(r);
                    // "<" / ">" rows: the button's left half and a margin beside it go back, the right half on. With only
                    // the 90 px at the "<", a click just beside it went forward (user 2026-12-24, log: x 592).
                    const bool steps = RowSteps(Rows()[r]) && !IsGestureSlotRow(Rows()[r]);
                    if (steps)
                        zone = cx < kMinusX0 - 60 ? 1 : cx < (kMinusX0 + kPlusX1) / 2 ? 0 : 2;
                    else if (Rows()[r].kind == RowKind::Number && !IsGestureSlotRow(Rows()[r]))
                        zone = (cx >= kMinusX0 && cx < kMinusX1) ? 0 : (cx >= kPlusX0 && cx < kPlusX1) ? 2 : 1;
                    else
                        zone = 1;
                    onLabel = Rows()[r].kind == RowKind::Bind || IsGestureSlotRow(Rows()[r])
                        || cx < (Rows()[r].kind == RowKind::Toggle ? kPillX0 : steps ? kMinusX0 - 60 : kMinusX0);
                }
            }
        }
    }
    // Test aid: VR/panelclick.txt (bm-scenario "panelclick"; aiming the fake
    // laser took calibration runs, user 2026-12-05). One line:
    //   "<row label>"           one click on the row (its button / value)
    //   "<row label>|minus|plus" one step of a number row
    //   "<row label>|tap|cancel|hold"  trigger down on the label for 0.1 / 0.6 / 1.3 s
    //   "<row label>=<value>"   clicks (one per frame, picker cell included)
    //                           until the row shows <value>: on/off, a number,
    //                           a choice / preset name ("Custom" too), a
    //                           button's action
    // The row's tab is shown first; labels ignore case (Bind rows: their
    // label or fmt, e.g. "L.face1"), the first match on the shown tab wins.
    // Greyed-out rows are refused, as by the trigger.
    bool testClick = false, testHold = false;
    {
        static int s_thRow = -1;
        static DWORD s_thAt = 0, s_thMs = 0;
        static int s_tcRow = -1, s_tcLeft = 0;
        static std::string s_tcWant;
        const auto& rows = Rows();
        auto name = [](const Row& rr) { return (rr.label && *rr.label) ? rr.label : (rr.fmt ? rr.fmt : "?"); };
        auto rowTab = [&](int idx) {
            if (g_Wiz >= 0)
                return g_Tab;
            return PageOf(idx);
        };
        auto lower = [](std::string v) {
            for (char& ch : v)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            return v;
        };
        // Shown value without " (default)" / " (MP5)" decorations.
        auto shown = [&](const Row& rr) -> std::string {
            std::string v;
            if (rr.kind == RowKind::Preset)
                v = PresetText(rr);
            else if (rr.kind == RowKind::BindPreset)
                v = BindPresetText();
            else if (rr.kind == RowKind::Choice)
                v = ChoiceText(rr);
            else if (rr.kind == RowKind::Bind)
                v = bmvr::BindActionLabel(BindRowAction(rr));
            for (const char* mark : { " (default)", " (recommended)" })
                if (v.size() > std::strlen(mark) && v.compare(v.size() - std::strlen(mark), std::string::npos, mark) == 0)
                    v.resize(v.size() - std::strlen(mark));
            return lower(v);
        };
        auto matches = [&](const Row& rr, const std::string& want) -> bool {
            const std::string w = lower(want);
            if (rr.kind == RowKind::Toggle && rr.b)
            {
                bool on = w == "on" || w == "true" || w == "1" || w == "yes";
                // Named toggles (fmt "Right|Left").
                if (rr.fmt)
                {
                    const std::vector<std::string> o = ChoiceOptions(rr);
                    if (o.size() == 2 && lower(o[1]) == w)
                        on = true;
                }
                return *rr.b == on;
            }
            if (rr.kind == RowKind::Number && rr.f)
                return std::fabs(*rr.f - static_cast<float>(std::atof(want.c_str()))) <= rr.step * 0.5f;
            // "Dynamic (MP5)" also matches "Dynamic".
            const std::string v = shown(rr);
            return v == w || v.rfind(w + " (", 0) == 0;
        };
        const std::string clickFile = bmvr::VrFilePath("panelclick.txt");
        if (FILE* cf = std::fopen(clickFile.c_str(), "rb"))
        {
            char buf[256]{};
            const size_t n = std::fread(buf, 1, sizeof(buf) - 1, cf);
            std::fclose(cf);
            std::remove(clickFile.c_str());
            std::string want(buf, n);
            while (!want.empty() && (want.back() == '\n' || want.back() == '\r' || want.back() == ' '))
                want.pop_back();
            int wantZone = 1;
            DWORD wantHoldMs = 0;
            std::string wantValue;
            bool setValue = false;
            if (const size_t eq = want.find('='); eq != std::string::npos)
            {
                wantValue = want.substr(eq + 1);
                want.resize(eq);
                setValue = true;
            }
            else if (const size_t bar = want.rfind('|'); bar != std::string::npos)
            {
                const std::string z = want.substr(bar + 1);
                wantZone = z == "minus" ? 0 : z == "plus" ? 2 : 1;
                wantHoldMs = z == "hold" ? 1300 : z == "cancel" ? 600 : z == "tap" ? 100 : 0;
                want.resize(bar);
            }
            int found = -1, foundTab = -1;
            // Headings (fold, developer rows on) only when no other row has that label.
            for (int pass = 0; pass < 2 && found < 0; ++pass)
            for (int i = 0, t = -1; i < static_cast<int>(rows.size()); ++i)
            {
                if (PageStart(i))
                    ++t;
                const Row& rr = rows[i];
                if (rr.kind == RowKind::Tab || IsHeading(rr.kind) != (pass == 1) || (g_Wiz >= 0 && !RowVisible(i) && !(g_Wiz == kWizControls && rr.kind == RowKind::Bind)
                    && !(g_Wiz == kWizGestures && rr.kind == RowKind::Choice && IsGestureSlotRow(rr))))
                    continue;
                const bool hit = (rr.label && _stricmp(rr.label, want.c_str()) == 0)
                    || (rr.kind == RowKind::Bind && (_stricmp(BindRowLabel(rr).c_str(), want.c_str()) == 0
                        || (rr.fmt && _stricmp(rr.fmt, want.c_str()) == 0)));
                if (!hit)
                    continue;
                if (found < 0 || (t == g_Tab && foundTab != g_Tab))
                {
                    found = i;
                    foundTab = IsTuneRow(rr) || r_IsTabReset(rr) || rr.kind == RowKind::SubTab ? g_Tab : t;
                }
            }
            s_tcRow = -1;
            // Setup wizard: a card or bottom button by its text ("Next", "Snap turning").
            const int wiz = g_Wiz;
            const int elem = wiz < 0 ? -1 : WizElemFind(wiz, [&](int e, const RECT&) {
                return _stricmp(WizElemName(wiz, e), want.c_str()) == 0; });
            if (elem >= 0)
            {
                row = elem;
                zone = 1;
                testClick = true;
                Game::logMsg("VR settings test click: setup \"%s\" (page %d)", want.c_str(), wiz + 1);
            }
            else if (found < 0)
                Game::logMsg("VR settings test click: no row \"%s\"", want.c_str());
            else if (RowDisabled(rows[found]))
                Game::logMsg("VR settings test click: row %d (%s) is greyed out, not clicked (as the trigger)", found, name(rows[found]));
            else if (setValue)
            {
                s_tcRow = found;
                s_tcWant = wantValue;
                s_tcLeft = rows[found].kind == RowKind::Number ? 400 : 24;
                Game::logMsg("VR settings test click: row %d (%s) -> \"%s\"", found, name(rows[found]), wantValue.c_str());
            }
            else
            {
                if (foundTab != g_Tab)
                    SwitchSettingsTab(foundTab);   // not in the wizard
                row = found;
                zone = wantZone;
                testClick = wantHoldMs == 0;
                if (wantHoldMs)
                {
                    s_thRow = found;
                    s_thAt = GetTickCount() + 100;   // a panel just opened wants the trigger up first
                    s_thMs = wantHoldMs;
                }
                Game::logMsg("VR settings test click: row %d (%s) zone %d tab %d", row, name(rows[row]), zone, g_Tab);
            }
        }
        else if (s_tcRow >= 0)
        {
            const Row& rr = rows[s_tcRow];
            const int t = rowTab(s_tcRow);
            if (t != g_Tab)
                SwitchSettingsTab(t);
            else if (g_PickerRow == s_tcRow)
            {
                // Picker open on this row: click the wanted cell.
                int cell = -1;
                const std::string w = lower(s_tcWant);
                if (PickerIsChoice())
                {
                    const std::vector<std::string> o = ChoiceOptions(rr);
                    for (int k = 0; k < static_cast<int>(o.size()) && cell < 0; ++k)
                        cell = lower(o[k]) == w ? k : -1;
                }
                else
                    for (int a = 0; a < bmvr::kBindActionCount && cell < 0; ++a)
                        cell = lower(bmvr::BindActionLabel(static_cast<bmvr::BindAction>(a))) == w ? a : -1;
                if (cell < 0)
                {
                    Game::logMsg("VR settings test click: %s has no option \"%s\" (picker cancelled)", name(rr), s_tcWant.c_str());
                    g_PickerRow = -1;
                    m_SettingsDirty = true;
                    s_tcRow = -1;
                }
                else
                {
                    row = 1000 + cell;
                    zone = -1;
                    testClick = true;
                }
            }
            else if (matches(rr, s_tcWant))
            {
                Game::logMsg("VR settings test click: %s = %s (done)", name(rr), s_tcWant.c_str());
                s_tcRow = -1;
            }
            else if (--s_tcLeft < 0)
            {
                Game::logMsg("VR settings test click: %s never showed \"%s\" (gave up)", name(rr), s_tcWant.c_str());
                s_tcRow = -1;
            }
            else
            {
                row = s_tcRow;
                zone = 1;
                if (rr.kind == RowKind::Number && rr.f)
                    zone = *rr.f < static_cast<float>(std::atof(s_tcWant.c_str())) ? 2 : 0;
                testClick = true;
            }
        }
        if (s_thRow >= 0)
        {
            row = s_thRow;
            zone = 1;
            onLabel = true;
            const int held = static_cast<int>(GetTickCount() - s_thAt);
            testHold = held >= 0 && held < static_cast<int>(s_thMs);
            if (held >= static_cast<int>(s_thMs))
                s_thRow = -1;   // this frame is the release
        }
    }
    if (row != m_SettingsHover || zone != m_SettingsHoverZone)
    {
        if (row >= 0 && row != m_SettingsHover)
            Buzz(bmvr::haptics::Ev::PanelHover, GunHandRole());
        m_SettingsHover = row;
        m_SettingsHoverZone = zone;
        m_SettingsHoverDirty = true;
    }

    // Full trigger pull (a resting finger on the PS VR2 Sense trigger reads
    // 0.6-0.7, see the menu) or A / Cross (MenuSelect), as in the game menus.
    static bool s_panelTrigLatch;
    const bool click = (MenuTriggerClickHeld(s_panelTrigLatch) || MenuSelectHeld() || testHold) && !testClick;
    const bool back = MenuBackHeld();
    const bool clickEdge = testClick || (click && !m_SettingsClickHeld);
    const bool backEdge = back && !m_SettingsBackHeld;
    // Diagnostic (2026-11-11: clicks on some Debug rows seemed lost): every
    // trigger press/release with what is under the pointer.
    if (click != m_SettingsClickHeld)
    {
        vr::InputAnalogActionData_t trig{};
        const bool haveTrig = GetAnalogActionData(m_ActionPrimaryAttack, trig);
        Game::logMsg("VR settings trigger %s: row %d (%s) zone %d at %d,%d tab %d trigger %.2f",
            click ? "press" : "release", row,
            row >= kWizElem ? "setup" : row >= 1000 ? "picker" : row >= 0 ? (Rows()[row].kind == RowKind::Bind ? Rows()[row].fmt : Rows()[row].label) : "-",
            zone, hitPx, hitPy, g_Tab,
            haveTrig ? trig.x : -1.f);
    }
    m_SettingsClickHeld = click;
    m_SettingsBackHeld = back;
    if (backEdge && g_PickerRow >= 0)
    {
        g_PickerRow = -1;
        m_SettingsDirty = true;
        return;
    }
    if (backEdge && g_Wiz >= 0)
    {
        if (g_Wiz > 0)
            ShowSetupWizardPage(g_Wiz - 1);
        return;
    }
    if (backEdge)
    {
        CloseSettingsPanel("circle");
        return;
    }
    bool choicePicked = false;
    if (g_PickerRow >= 0 && PickerIsChoice())
    {
        if (!clickEdge)
            return;
        const int cell = row >= 1000 ? row - 1000 : -1;
        const int pickedRow = g_PickerRow;
        g_PickerRow = -1;
        m_SettingsHover = -1;
        m_SettingsDirty = true;
        Row& pr = Rows()[pickedRow];
        if (cell < 0 || cell >= PickerCountFor(pr))
            return;
        // Set the value, then the usual Choice-row path below saves it.
        *pr.f = std::clamp(pr.lo + pr.step * static_cast<float>(cell), pr.lo, pr.hi);
        Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
        row = pickedRow;
        choicePicked = true;
    }
    else if (g_PickerRow >= 0)
    {
        if (!clickEdge)
            return;
        const int cell = row >= 1000 ? row - 1000 : -1;
        if (cell >= 0 && cell < bmvr::kBindActionCount)
        {
            const BindRowSpec b = ParseBindRow(Rows()[g_PickerRow]);
            std::string key, value;
            bmvr::SetBind(g_PanelFamily, b.hand, b.input, b.hold, static_cast<bmvr::BindAction>(cell), key, value);
            g_BindsChanged = true;
            m_SettingsChanged = true;
            Game::logMsg("VR settings: %s = %s", key.c_str(), value.empty() ? "(default)" : value.c_str());
            Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
        }
        // An action, Cancel or a click beside the grid closes the picker.
        g_PickerRow = -1;
        m_SettingsHover = -1;
        m_SettingsDirty = true;
        return;
    }
    if (row >= kWizElem)
    {
        g_ResetHoldRow = -1;
        g_ResetHoldStep = 0;
        if (clickEdge)
            ClickSetupWizard(row);
        return;
    }
    const DWORD now = GetTickCount();
    // Trigger on a changed row's label: click on release, reset when held (kResetHoldMs).
    bool labelTap = false, holdReset = false;
    if (g_ResetHoldRow >= 0)
    {
        const DWORD held = now - g_ResetHoldAt;
        int step = 0;
        if (row != g_ResetHoldRow || !click)
        {
            labelTap = row == g_ResetHoldRow && held < kResetHoldShowMs;
            if (!labelTap)
                Game::logMsg("VR settings: hold to reset let go after %u ms (%s)", static_cast<unsigned>(held),
                    row == g_ResetHoldRow ? "released" : "pointer left the row");
            g_ResetHoldRow = -1;
        }
        else if (held >= kResetHoldMs)
        {
            holdReset = true;
            g_ResetHoldRow = -1;
        }
        else if (held >= kResetHoldShowMs)
        {
            step = 1 + static_cast<int>((held - kResetHoldShowMs) * (kResetHoldSteps - 1) / (kResetHoldMs - kResetHoldShowMs));
            if (step != g_ResetHoldStep && (step & 1))
                Buzz(bmvr::haptics::Ev::PanelHold, GunHandRole(), 0.3f + 0.7f * step / kResetHoldSteps);
        }
        // The picture tabs repaint in full (~40 ms): shown once there, no moving fill.
        if (step != g_ResetHoldStep && (!TabHasFigures() || !step || !g_ResetHoldStep))
            m_SettingsHoverDirty = true;
        g_ResetHoldStep = step;
        if (labelTap || holdReset)
            zone = 1;
    }
    else if (clickEdge && !testClick && onLabel && row >= 0 && RowHoldResets(Rows()[row]))
    {
        g_ResetHoldRow = row;
        g_ResetHoldAt = now;
        g_ResetHoldStep = 0;
        return;
    }
    // Holding the trigger on a number row's -/+ repeats the step: first repeat
    // after 0.4 s, then ~11/s, ~25/s once held 1.5 s. Moving off the zone stops it.
    static int s_repeatRow = -1, s_repeatZone = -1;
    static DWORD s_holdStart = 0, s_nextRepeat = 0;
    static bool s_repeated = false;
    bool repeat = false;
    if (clickEdge)
    {
        s_repeatRow = row;
        s_repeatZone = zone;
        s_holdStart = now;
        s_nextRepeat = now + 400;
        s_repeated = false;
    }
    else if (click && s_repeatRow >= 0)
    {
        if (row != s_repeatRow || zone != s_repeatZone)
            s_repeatRow = -1;
        else if (Rows()[row].kind == RowKind::Number && zone != 1
            && static_cast<int>(now - s_nextRepeat) >= 0)
        {
            repeat = true;
            s_nextRepeat = now + (now - s_holdStart > 1500 ? 40 : 90);
        }
    }
    else if (!click && s_repeatRow >= 0)
    {
        if (s_repeated)
            Game::logMsg("VR settings: %s = %s (held)", Rows()[s_repeatRow].label,
                FormatValue(Rows()[s_repeatRow]).c_str());
        s_repeatRow = -1;
    }
    if ((!clickEdge && !repeat && !labelTap && !holdReset) || row < 0)
        return;
    if (repeat)
        s_repeated = true;
    Row& r = Rows()[row];
    switch (r.kind)
    {
    case RowKind::Section:
    case RowKind::DevSection:
    {
        if (!bmvr::g_PanelDevRows)
            return;
        ToggleSectionFold(r.label);
        const bool ok = WriteConfigValues(bmvr::g_PanelCollapsed.empty()
                ? std::vector<std::pair<std::string, std::string>>{}
                : std::vector<std::pair<std::string, std::string>>{ { "VrPanelCollapsed", bmvr::g_PanelCollapsed } },
            bmvr::g_PanelCollapsed.empty() ? std::vector<std::string>{ "VrPanelCollapsed" } : std::vector<std::string>{});
        // The panel may change height: back to the distance that fits it (as for developer rows).
        const float d = PanelDistanceHu();
        m_SettingsLatchDelta = m_SettingsLatchDelta + m_SettingsLatchFwd * (d - g_LatchDistHu);
        Game::logMsg("VR settings: section %s %s, %d px tall, distance %.1f -> %.1f%s", r.label,
            SectionFolded(r.label) ? "folded" : "opened", TexH(), g_LatchDistHu, d, ok ? "" : ", NOT saved");
        g_LatchDistHu = d;
        m_SettingsHover = -1;
        m_SettingsHoverZone = -1;
        s_repeatRow = -1;
        m_SettingsDirty = true;
        Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
        return;
    }
    case RowKind::Info:
    case RowKind::ColumnBreak:
    case RowKind::BindPicture:
    case RowKind::GestureFigure:
        return;
    case RowKind::Bind:
        if (holdReset)
        {
            const BindRowSpec b = ParseBindRow(r);
            std::string key, value;
            bmvr::SetBind(g_PanelFamily, b.hand, b.input, b.hold, BindRowAction(r, true), key, value);
            g_BindsChanged = true;
            m_SettingsChanged = true;
            m_SettingsDirty = true;
            Buzz(bmvr::haptics::Ev::PanelReset, GunHandRole());
            Game::logMsg("VR settings: %s = (default) (held to reset)", key.c_str());
            return;
        }
        g_PickerRow = row;
        m_SettingsHover = -1;
        m_SettingsDirty = true;
        Buzz(bmvr::haptics::Ev::PanelPick, GunHandRole());
        Game::logMsg("VR settings: picker for %s", r.fmt);
        return;
    case RowKind::BindPreset:
    {
        // Next usable preset; "Custom" goes back to the defaults (0), after a
        // second click (own binds are not kept anywhere else).
        const int cur = bmvr::MatchBindPreset(g_PanelFamily);
        if (cur < 0 && g_BindPresetArmed != g_Tab)
        {
            g_BindPresetArmed = g_Tab;
            g_BindPresetArmedAt = GetTickCount();
            m_SettingsDirty = true;
            Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
            Game::logMsg("VR settings: bind preset armed (Custom binds)");
            return;
        }
        g_BindPresetArmed = -1;
        int next = 0;
        if (cur >= 0)
            for (int k = 1; k <= bmvr::BindPresetCount(); ++k)
            {
                const int cand = (cur + k) % bmvr::BindPresetCount();
                if (bmvr::BindPresetUsable(cand, g_PanelFamily))
                {
                    next = cand;
                    break;
                }
            }
        bmvr::ApplyBindPreset(g_PanelFamily, next);
        g_BindsChanged = true;
        break;
    }
    case RowKind::Preset:
    {
        const bool back = zone == 0;
        if (const StyleSet* st = FindStyleSet(r.fmt))
        {
            StyleNext(*st, back);
            break;
        }
        const PresetSet* p = FindPresetSet(r.fmt);
        if (!p)
            return;
        const int cur = PresetIndex(*p);
        const int next = cur < 0 ? p->def : (cur + (back ? p->n - 1 : 1)) % p->n;   // custom -> the default
        for (int k = 0; k < p->count; ++k)
            *p->targets[k] = p->items[next].v[k];
        Game::logMsg("VR settings: %s preset = %s", r.fmt, p->items[next].name);
        break;
    }
    case RowKind::Choice:
        if (!r.f || r.step <= 0.f)
            return;
        if (holdReset)
            *r.f = RowDefault(r);
        if (choicePicked || holdReset)
            break;
        if (ChoiceUsesPicker(r))
        {
            g_PickerRow = row;
            m_SettingsHover = -1;
            m_SettingsDirty = true;
            Buzz(bmvr::haptics::Ev::PanelPick, GunHandRole());
            Game::logMsg("VR settings: picker for %s", r.label);
            return;
        }
        {
            const float hi = std::min(r.hi, r.lo + r.step * static_cast<float>(ChoiceOptions(r).size() - 1));
            const float cur = std::round((*r.f - r.lo) / r.step) * r.step + r.lo;
            if (zone == 0)   // "<": back, wrapping to the last option
                *r.f = cur - r.step < r.lo - r.step * 0.5f ? hi : std::clamp(cur - r.step, r.lo, hi);
            else
                *r.f = cur + r.step > hi + r.step * 0.5f ? r.lo : std::clamp(cur + r.step, r.lo, hi);
        }
        break;
    case RowKind::Tab:
    case RowKind::SubTab:
    {
        // A tab with subtabs opens on the one it was left on (its button again = the first).
        static std::map<int, int> s_lastPage;   // tab's first page -> page
        int t = PageOf(row);
        const int from = TabPage(g_Tab);
        s_lastPage[from] = g_Tab;
        if (r.kind == RowKind::Tab && t != from)
            if (const auto it = s_lastPage.find(t); it != s_lastPage.end())
                for (int i = 0; i < static_cast<int>(Rows().size()); ++i)
                    if (Rows()[i].kind == RowKind::SubTab && PageOf(i) == it->second && GetLayout().tab[i] >= 0)
                        t = it->second;
        if (t != g_Tab)
        {
            SwitchSettingsTab(t);
            Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
        }
        return;
    }
    case RowKind::Close:
        CloseSettingsPanel("close row");
        return;
    case RowKind::Button:
        if (IsTuneRow(r))
        {
            const TuneTarget* tt = TuneNow();
            if (!tt)
                return;
            int at = -1;
            for (int i = 0; i < static_cast<int>(Rows().size()) && at < 0; ++i)
                if (IsHeading(Rows()[i].kind) && std::strcmp(Rows()[i].label, tt->section) == 0)
                    at = i;
            Game::logMsg("VR settings: tune %s -> %s (row %d)", tt->name, tt->section, at);
            if (at < 0)
                return;
            // Folded: opened for now, the saved list keeps it (the next fold click saves).
            if (SectionFolded(Rows()[at].label))
                ToggleSectionFold(Rows()[at].label);
            SwitchSettingsTab(PageOf(at));
            g_TuneMark = at;
            if (g_Tune[1 - g_TuneAt].name[0])
                g_TuneAt = 1 - g_TuneAt;   // the button offers the other one next
            m_SettingsDirty = true;
            Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
            return;
        }
        // First click arms, a second one within 3 s resets the tab (nothing is lost by a stray click).
        if (r_IsTabReset(r))
        {
            if (g_TabResetArmed != g_Tab)
            {
                g_TabResetArmed = g_Tab;
                g_TabResetArmedAt = GetTickCount();
                m_SettingsDirty = true;
                Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
                Game::logMsg("VR settings: Reset this tab armed (tab %d)", g_Tab);
                return;
            }
            g_TabResetArmed = -1;
            const bool devRowsBefore = bmvr::g_PanelDevRows;
            ResetTabRows(g_Tab);
            if (bmvr::g_PanelDevRows != devRowsBefore)
            {
                // Developer rows hidden again: the panel changes height (as
                // for the row's own click below).
                const float d = PanelDistanceHu();
                m_SettingsLatchDelta = m_SettingsLatchDelta + m_SettingsLatchFwd * (d - g_LatchDistHu);
                g_LatchDistHu = d;
                m_SettingsHover = -1;
                m_SettingsHoverZone = -1;
                s_repeatRow = -1;
            }
            if (bmvr::g_VrSettingsPause != m_SettingsPausedGame)
            {
                m_SettingsPausedGame = bmvr::g_VrSettingsPause;
                m_PendingPauseCmd.store(m_SettingsPausedGame ? 1 : 2, std::memory_order_release);
            }
            break;
        }
        // Two clicks, as "Reset tab"; the areas' actions and weapons stay.
        if (IsGesturePosReset(r))
        {
            if (GesturePosResetRow() < 0)
                return;
            if (!g_ZoneResetArmedAt)
            {
                g_ZoneResetArmedAt = std::max<DWORD>(GetTickCount(), 1u);
                m_SettingsDirty = true;
                Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
                return;
            }
            g_ZoneResetArmedAt = 0;
            for (Row& pos : Rows())
                if (IsGesturePosRow(pos))
                    *pos.f = RowDefault(pos);
            Game::logMsg("VR settings: gesture area positions reset");
            break;
        }
        if (r.fmt && std::strcmp(r.fmt, "game_video_fix") == 0)
        {
            FixGameVideo();
            break;
        }
        if (r.fmt && std::strcmp(r.fmt, "impulse101") == 0)
        {
            std::lock_guard<std::mutex> lock(g_EngCmdLock);
            g_EngCmds.emplace_back("sv_cheats 1");
            g_EngCmds.emplace_back("impulse 101");
            break;
        }
        // Gun feel tuning (plan bmvr-gun-feel): the rows the preset covers become that preset,
        // saved to config.txt (GunFeelLight / GunFeelStandard / GunFeelHeavy) so they survive a
        // restart without a new build; read back and baked into the code after tuning.
        if (r.fmt && std::strncmp(r.fmt, "gunfeel_save", 12) == 0)
        {
            const int i = std::clamp(r.fmt[12] - '0', 0, 2);
            static const char* kKeys[3] = { "GunFeelLight", "GunFeelStandard", "GunFeelHeavy" };
            if (const StyleSet* gs = FindStyleSet("gunfeel"))
            {
                bmvr::g_GunFeelSaved[i] = StyleCustomNow(*gs);
                ++bmvr::g_GunFeelSavedGen;
                const bool ok = WriteConfigValues({ { kKeys[i], bmvr::g_GunFeelSaved[i] } }, {});
                Game::logMsg("VR settings: gun feel values saved as %s (%s)%s", kKeys[i] + 7,
                    bmvr::g_GunFeelSaved[i].c_str(), ok ? "" : ", NOT saved");
                Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
            }
            break;
        }
        // The glow values back at their defaults.
        if (r.fmt && std::strcmp(r.fmt, "glow_default") == 0)
        {
            bmvr::g_GlowSmooth = 0.15f;
            bmvr::g_GlowHideMs = 20.f;
            break;
        }
        // The bloom/flare values back at their defaults; on or off stays as it is.
        if (r.fmt && std::strcmp(r.fmt, "flare_default") == 0)
        {
            bmvr::g_FlareFadeAngle = 45.f;
            bmvr::g_FlareLightScale = 1.f;
            bmvr::g_FlareHazeScale = 0.f;
            bmvr::g_FlareHazeMinSize = 0.5f;
            bmvr::g_FlareGhostScale = 0.f;
            break;
        }
        // Closes the panel; 2 s later one frame is captured (eyes, audit,
        // water/fog inputs) into VR/, so a rare render bug can be looked at.
        // Haptic test (Debug tab): the panel stays open.
        if (r.fmt && std::strncmp(r.fmt, "haptic_test", 11) == 0 && r.fmt[11] >= '0' && r.fmt[11] <= '9')
        {
            StartHapticTest(r.fmt[11] - '0');
            return;
        }
        if (r.fmt && std::strcmp(r.fmt, "debug_capture") == 0)
        {
            bmvr::g_DebugCaptureAt = GetTickCount() + 2000;
            if (!bmvr::g_DebugCaptureAt)
                bmvr::g_DebugCaptureAt = 1;
            Game::logMsg("debug capture: armed, in 2 s");
            CloseSettingsPanel("debug capture");
            return;
        }
        // Closes the panel; 2 s later a debug capture with the global Xen fog
        // drawn, then the eyes again with it hidden (head pose frozen between).
        if (r.fmt && std::strcmp(r.fmt, "fog_dump") == 0)
        {
            bmvr::g_FogDumpAt = GetTickCount() + 2000;
            if (!bmvr::g_FogDumpAt)
                bmvr::g_FogDumpAt = 1;
            Game::logMsg("fog dump: armed, in 2 s");
            CloseSettingsPanel("fog dump");
            return;
        }
        // Lightweight share (user 2026-11-18): closes the panel, 2 s later the
        // two eye images at 1/3 size, no save / audit (VR/screenshot-*).
        if (r.fmt && std::strcmp(r.fmt, "screenshot") == 0)
        {
            bmvr::g_ScreenshotAt = GetTickCount() + 2000;
            if (!bmvr::g_ScreenshotAt)
                bmvr::g_ScreenshotAt = 1;
            Game::logMsg("screenshot: armed, in 2 s");
            CloseSettingsPanel("screenshot");
            return;
        }
        // Closes the panel and records 20 s of glow brightness + frame timing
        // (bmvr_glowtrace.h).
        if (r.fmt && std::strcmp(r.fmt, "glow_trace") == 0)
        {
            bmvr::g_GlowTraceSeconds = 20.f;
            Game::logMsg("glow trace: armed from the panel (20 s)");
            CloseSettingsPanel("glow trace");
            return;
        }
        if (r.fmt && std::strcmp(r.fmt, "setup_wizard") == 0)
        {
            Buzz(bmvr::haptics::Ev::PanelClick, GunHandRole());
            OpenSetupWizard("General tab");
            return;
        }
        // Recenter (was a right-stick tap, now hands/weapon).
        Recenter("settings panel");
        CloseSettingsPanel("recenter");
        return;
    case RowKind::Toggle:
        if (r.b)
            *r.b = !*r.b;   // held to reset: only on a changed row, so this is the default
        // Gun hand (user 2026-12-01): with the buttons at the defaults the
        // layout follows (Default <-> Left-handed preset); own bindings stay
        // (the note row under it says so).
        if (r.b == &bmvr::g_LeftHanded)
        {
            GunHandChanged();
        }
        break;
    case RowKind::Number:
        if (r.f && (zone != 1 || holdReset))
        {
            const float was = *r.f;
            float v = *r.f + (zone == 2 ? r.step : -r.step);
            v = std::round(v / r.step) * r.step;   // no drift from repeated float steps
            // A step across the default stops on it (user 2026-12-08: crossbow raise at
            // 0.26 never got back to its 0.25 default in 0.02 steps).
            float def = 0.f;
            bool hasDef = false;
            if (bmvr::AmmoHudRowDefault(r.f, def) || bmvr::LeverGripRowDefault(r.f, def))
                hasDef = true;
            else if (r.f != &bmvr::g_VmTuneSeatCm && r.f != &bmvr::g_VmTuneSeatDeg && r.key && g_DefaultsCaptured)
            {
                def = r.defF;
                hasDef = true;
            }
            if (hasDef && ((was < def - 1e-4f && v > def + 1e-4f) || (was > def + 1e-4f && v < def - 1e-4f)))
                v = def;
            *r.f = holdReset ? RowDefault(r) : std::clamp(v, r.lo, r.hi);
            // Foveation rings stay ordered: a half-rate radius inside the sharp
            // one does nothing (DXVK uses max(Mid, Inner)), so raising sharp
            // pushes half-rate along and half-rate stops at sharp.
            if (r.f == &bmvr::g_FoveatedInner && bmvr::g_FoveatedMid < bmvr::g_FoveatedInner)
                bmvr::g_FoveatedMid = bmvr::g_FoveatedInner;
            else if (r.f == &bmvr::g_FoveatedMid && bmvr::g_FoveatedMid < bmvr::g_FoveatedInner)
                bmvr::g_FoveatedMid = bmvr::g_FoveatedInner;
        }
        else
            return;
        break;
    }
    // Developer rows shown/hidden: the panel changes height, so it moves to the
    // distance that fits it again (in the latched frame, like on open).
    if (r.b == &bmvr::g_PanelDevRows)
    {
        const float d = PanelDistanceHu();
        m_SettingsLatchDelta = m_SettingsLatchDelta + m_SettingsLatchFwd * (d - g_LatchDistHu);
        Game::logMsg("VR settings panel: developer rows %s, %d px tall, distance %.1f -> %.1f",
            bmvr::g_PanelDevRows ? "shown" : "hidden", TexH(), g_LatchDistHu, d);
        g_LatchDistHu = d;
        m_SettingsHover = -1;
        m_SettingsHoverZone = -1;
        s_repeatRow = -1;
    }
    // Pause switched while the panel is open: apply it now.
    if (r.b == &bmvr::g_VrSettingsPause && bmvr::g_VrSettingsPause != m_SettingsPausedGame)
    {
        m_SettingsPausedGame = bmvr::g_VrSettingsPause;
        m_PendingPauseCmd.store(m_SettingsPausedGame ? 1 : 2, std::memory_order_release);
    }
    if (const int gv = GameVideoIndex(r.key); gv >= 0)
        QueueGameVideo(gv);
    else if (r.kind == RowKind::Button && r.fmt && std::strcmp(r.fmt, "game_video_fix") == 0)
        ;   // the game's own values: nothing for config.txt
    else if (IsEngineCmdKey(r.key))
    {
        std::lock_guard<std::mutex> lock(g_EngCmdLock);
        if (r.b && *r.b)
            g_EngCmds.emplace_back("sv_cheats 1");
        g_EngCmds.emplace_back(r.key + 4);
    }
    else if (IsEngineCvarKey(r.key))
    {
        char cmd[96]{};
        if (r.kind == RowKind::Toggle)
            _snprintf(cmd, sizeof(cmd) - 1, "%s %d", r.key + 5, (r.b && *r.b) ? 1 : 0);
        else
            _snprintf(cmd, sizeof(cmd) - 1, "%s %g", r.key + 5, r.f ? *r.f : 0.f);
        std::lock_guard<std::mutex> lock(g_EngCmdLock);
        // Cheat cvars need sv_cheats first.
        if (r.b && *r.b && r.b == &g_EngInfiniteAmmo)
            g_EngCmds.emplace_back("sv_cheats 1");
        g_EngCmds.emplace_back(cmd);
    }
    else
        m_SettingsChanged = true;
    m_SettingsDirty = true;
    if (repeat)
    {
        Buzz(bmvr::haptics::Ev::PanelRepeat, GunHandRole());
        return;
    }
    Buzz(holdReset ? bmvr::haptics::Ev::PanelReset : bmvr::haptics::Ev::PanelClick, GunHandRole());
    if (r.kind == RowKind::Button)
        Game::logMsg("VR settings: %s pressed", r.label);
    else if (r.kind == RowKind::Preset || r.kind == RowKind::BindPreset)
        ;   // logged with the preset name above
    else
        Game::logMsg("VR settings: %s = %s%s", r.label, FormatValue(r).c_str(), holdReset ? " (held to reset)" : "");
}

void VR::DrawSettingsPanel(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h,
    const Vector& eyeOrig, const Vector& fwd, const Vector& right, const Vector& up)
{
    if (!m_SettingsOpen || !device)
    {
        if (!m_SettingsOpen && (g_BodyCanvas || g_WideCanvas || g_Gfx.sys) && device && g_Gfx.device == device)
            ReleasePanelBuffers();
        return;
    }
    if (g_Gfx.device && g_Gfx.device != device)
    {
        g_BodyCanvas.reset();
        g_WideCanvas.reset();
        ReleaseGfx();
    }
    g_Gfx.device = device;
    // exchange before Paint: a click on the game thread while this paints
    // sets the flag again, so it is drawn next frame. (A plain bool cleared
    // after Upload lost such clicks: pills needed 2-3 pulls, 2026-11-11.)
    // Hooks resolved at a map load can go missing while the panel is open: repaint for the alert.
    static int s_paintedHookCounts = -1;
    const int hookCounts = Game::missingOffsetCount() * 1000 + Game::missingDebugOffsetCount();
    if (hookCounts != s_paintedHookCounts)
    {
        s_paintedHookCounts = hookCounts;
        m_SettingsDirty = true;
    }
    // The "Foveation now" row changes on its own (eye tracking found / paused).
    static std::string s_paintedFovStatus;
    std::string fovStatus = bmvr::FoveationStatusText();
    if (fovStatus != s_paintedFovStatus)
    {
        s_paintedFovStatus = std::move(fovStatus);
        m_SettingsDirty = true;
    }
    // GESTURES tab: a grab zone lights up while a hand is in it.
    if (GestureTabShown())
    {
        unsigned hot = 0;
        for (int z = 0; z < bmvr::kGestureZoneCount; ++z)
            if (OffHandTrackingValid() && LeftHandInSlotZone(z))
                hot |= 1u << z;
        for (int z = 0; z < bmvr::kGestureWeaponZoneCount; ++z)
            if (GunHandPhysTrackingValid() && RightHandInSlotZone(z))
                hot |= 1u << (8 + z);
        if (hot != g_GestureHot)
        {
            g_GestureHot = hot;
            m_SettingsDirty = true;
        }
    }
    // Controller models finished loading (or changed): relayout + repaint.
    static int s_paintedModelGen = -1;
    if (bmvr::ctlmodel::Generation() != s_paintedModelGen)
    {
        s_paintedModelGen = bmvr::ctlmodel::Generation();
        m_SettingsDirty = true;
    }
    // Repaint cost (render thread, inside the eye's overlay): per 10 s while
    // the panel is open, count + mean/max ms of paint, wings, upload (user
    // 2026-11-27: panel frames p99 ~40 ms vs ~20 in play).
    // [0] full repaints, [1] hover-only ones.
    struct RepaintStats { int n = 0; double sum[3]{}, max[3]{}; };
    static RepaintStats s_rs[2];
    static DWORD s_rsSince = 0;
    auto qpcMs = []() {
        LARGE_INTEGER f, c;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&c);
        return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
    };
    {
        const DWORD t = GetTickCount();
        if (!s_rsSince)
            s_rsSince = t;
        else if (t - s_rsSince >= 10000)
        {
            for (int k = 0; k < 2; ++k)
            {
                const RepaintStats& rs = s_rs[k];
                if (rs.n > 0)
                    Game::logMsg("VR settings panel %s repaints (10 s): %d, paint %.1f ms mean / %.1f max, wings %.1f / %.1f, upload %.1f / %.1f (tab %d)",
                        k ? "hover" : "full", rs.n, rs.sum[0] / rs.n, rs.max[0], rs.sum[1] / rs.n, rs.max[1], rs.sum[2] / rs.n, rs.max[2], g_Tab);
                s_rs[k] = RepaintStats{};
            }
            s_rsSince = t;
        }
    }
    // After a failed repaint, retry every 500 ms instead of every frame.
    static DWORD s_gfxRetryAt = 0;
    static int s_gfxFailLog = 0;
    static DWORD s_gfxFailSince = 0;
    const DWORD nowMs = GetTickCount();
    const bool backoff = s_gfxRetryAt != 0 && static_cast<int32_t>(s_gfxRetryAt - nowMs) > 0;
    // Hover painted into the kept canvases; s_paintedValid false = they are
    // not a complete image (new canvas, failed repaint), so no partial repaint.
    static int s_paintedHover = -1, s_paintedZone = -1, s_paintedHold = 0;
    static bool s_paintedValid = false;
    if (!g_BodyCanvas || !g_Gfx.gpu)
        s_paintedValid = false;
    // Flags exchanged before the hover is read (see above).
    const bool fullDirty = !backoff && m_SettingsDirty.exchange(false);
    const bool hoverDirty = !backoff && m_SettingsHoverDirty.exchange(false);
    if (!backoff && (fullDirty || hoverDirty || !g_Gfx.gpu))
    {
        const int hover = m_SettingsHover, hoverZone = m_SettingsHoverZone;
        const char* fail = nullptr;
        const int wing = WingPx();
        // Hover-only: old + new hover rects, when both are plain rects and the
        // canvases still hold the last full image at this size.
        PanelClip clipRects;
        const bool canvasesKept = !fullDirty && g_Gfx.gpu && s_paintedValid && g_BodyCanvas
            && g_BodyCanvas->w == kTexW && g_BodyCanvas->h == TexH()
            && (!wing || (g_WideCanvas && g_WideCanvas->w == kTexW + 2 * wing && g_WideCanvas->h == TexH()));
        // Hover moved and came back before this frame: the image is already right.
        const bool unchanged = canvasesKept && s_paintedHover == hover && s_paintedZone == hoverZone
            && s_paintedHold == g_ResetHoldStep;
        const bool partial = canvasesKept && !unchanged && !TabHasFigures()
            && HoverPaintRect(s_paintedHover, clipRects) && HoverPaintRect(hover, clipRects) && !clipRects.empty();
        if (!wing)
            g_WideCanvas.reset();
        Canvas* body = PanelCanvas(g_BodyCanvas, kTexW, TexH());
        Canvas* wide = (body && wing) ? PanelCanvas(g_WideCanvas, kTexW + 2 * wing, TexH()) : nullptr;
        if (!body)
            fail = "panel canvas";
        else if (wing && !wide)
            fail = "controller-picture canvas";
        else if (unchanged)
            ;
        else
        {
            const double t0 = qpcMs();
            Paint(*body, hover, hoverZone, partial ? &clipRects : nullptr);
            GdiFlush();
            const double t1 = qpcMs();
            if (wing && partial)
                CopyBodyRects(*body, *wide, clipRects);
            else if (wing)
                ComposeWings(*body, *wide, hover);
            const double t2 = qpcMs();
            Canvas& c = wing ? *wide : *body;
            // Test only: BMVR_TEST_PANEL_DUMP=1 saves every repaint as
            // VR/panel-tab<N>[-picker].bmp (full size, for screenshots).
            static int s_dumpPanel = -1;
            if (s_dumpPanel < 0)
            {
                char v[8]{};
                s_dumpPanel = GetEnvironmentVariableA("BMVR_TEST_PANEL_DUMP", v, sizeof(v)) && v[0] == '1' ? 1 : 0;
            }
            if (s_dumpPanel == 1)
            {
                GdiFlush();
                // With controller pictures: one file per controller model
                // (panel-tab<N>-<right model>.bmp), for the per-controller shots.
                char name[160]{};
                const bmvr::ctlmodel::Models* pm = wing ? PanelModels() : nullptr;
                const std::string model = pm && pm->hand[1].ok ? "-" + pm->hand[1].name : std::string();
                const int wizPage = g_Wiz;
                _snprintf(name, sizeof(name) - 1, "panel-%s%d%s%s.bmp", wizPage >= 0 ? "setup" : "tab",
                    wizPage >= 0 ? wizPage + 1 : g_Tab, model.c_str(), g_PickerRow >= 0 ? "-picker" : "");
                if (FILE* f = std::fopen(bmvr::VrFilePath(name).c_str(), "wb"))
                {
                    BITMAPFILEHEADER fh{};
                    BITMAPINFOHEADER ih{};
                    ih.biSize = sizeof(ih);
                    ih.biWidth = c.w;
                    ih.biHeight = -c.h;
                    ih.biPlanes = 1;
                    ih.biBitCount = 32;
                    ih.biCompression = BI_RGB;
                    const DWORD bytes = static_cast<DWORD>(c.w) * c.h * 4u;
                    fh.bfType = 0x4D42;
                    fh.bfOffBits = sizeof(fh) + sizeof(ih);
                    fh.bfSize = fh.bfOffBits + bytes;
                    std::fwrite(&fh, sizeof(fh), 1, f);
                    std::fwrite(&ih, sizeof(ih), 1, f);
                    std::fwrite(c.px, 1, bytes, f);
                    std::fclose(f);
                }
            }
            // Test only: BMVR_TEST_PANEL_VERIFY=1 paints every hover-only
            // repaint again in full into scratch canvases and logs the
            // pixels that differ (expect 0).
            static int s_verifyPanel = -1;
            if (s_verifyPanel < 0)
            {
                char v[8]{};
                s_verifyPanel = GetEnvironmentVariableA("BMVR_TEST_PANEL_VERIFY", v, sizeof(v)) && v[0] == '1' ? 1 : 0;
            }
            if (partial && s_verifyPanel == 1)
            {
                Canvas refBody(body->w, body->h);
                std::unique_ptr<Canvas> refWide = wing ? std::make_unique<Canvas>(wide->w, wide->h) : nullptr;
                if (refBody.ok() && (!wing || refWide->ok()))
                {
                    Paint(refBody, hover, hoverZone);
                    if (wing)
                        ComposeWings(refBody, *refWide, hover);
                    GdiFlush();
                    const Canvas& ref = wing ? *refWide : refBody;
                    int diff = 0, bx0 = ref.w, by0 = ref.h, bx1 = -1, by1 = -1;
                    for (int y = 0; y < ref.h; ++y)
                        for (int x = 0; x < ref.w; ++x)
                            if (ref.px[static_cast<size_t>(y) * ref.w + x] != c.px[static_cast<size_t>(y) * c.w + x])
                            {
                                ++diff;
                                bx0 = (std::min)(bx0, x); by0 = (std::min)(by0, y);
                                bx1 = (std::max)(bx1, x); by1 = (std::max)(by1, y);
                            }
                    Game::logMsg("VR settings panel verify: hover %d -> %d (zone %d), %d rect(s), %d px differ%s",
                        s_paintedHover, hover, hoverZone, static_cast<int>(clipRects.size()), diff, diff ? "" : " (ok)");
                    if (diff)
                        Game::logMsg("VR settings panel verify: differences in %d,%d - %d,%d", bx0, by0, bx1, by1);
                }
            }
            const double t3 = qpcMs();   // the verify paint above is not counted
            fail = partial ? UploadPanelRects(device, c, clipRects, wing) : UploadPanel(device, c);
            if (partial && fail)
            {
                // Fall back to a full upload of the (complete) canvas.
                Game::logMsg("VR settings panel: hover upload failed (%s), full upload", fail);
                fail = UploadPanel(device, c);
            }
            const double ms[3] = { t1 - t0, t2 - t1, qpcMs() - t3 };
            RepaintStats& rs = s_rs[partial ? 1 : 0];
            ++rs.n;
            for (int k = 0; k < 3; ++k)
            {
                rs.sum[k] += ms[k];
                rs.max[k] = (std::max)(rs.max[k], ms[k]);
            }
        }
        if (!fail)
        {
            s_paintedHover = hover;
            s_paintedZone = hoverZone;
            s_paintedHold = g_ResetHoldStep;
            s_paintedValid = true;
        }
        else
            s_paintedValid = false;
        if (fail)
        {
            m_SettingsDirty = true;
            s_gfxRetryAt = nowMs + 500;
            if (!s_gfxFailSince)
                s_gfxFailSince = nowMs;
            if (s_gfxFailLog < 20)
            {
                ++s_gfxFailLog;
                Game::logMsg("VR settings panel: repaint failed (%s), %dx%d tab %d, largest free address block %u MB; %s, retry in 500 ms",
                    fail, kTexW + 2 * wing, TexH(), g_Tab, LargestFreeVaMb(),
                    g_Gfx.gpu ? "last image kept" : "no image to show");
            }
        }
        else if (s_gfxFailSince)
        {
            Game::logMsg("VR settings panel: repaint ok again after %u ms", static_cast<unsigned>(nowMs - s_gfxFailSince));
            s_gfxFailSince = 0;
            s_gfxRetryAt = 0;
        }
    }
    if (!g_Gfx.gpu)
        return;

    EyeProjection ep;
    if (!MakeEyeProjection(stereoEye, w, h, eyeOrig, fwd, right, up, ep))
        return;
    auto project = [&](const Vector& world, float& sx, float& sy, float& rhw) { return ep.Project(world, sx, sy, rhw); };

    Vector po, pf, pr, pu;
    SettingsPanelFrame(po, pf, pr, pu);
    // The texture may be wider than the panel body (controller picture wings).
    const float hw = kPanelWidthHu * 0.5f * (g_Gfx.w > 0 ? static_cast<float>(g_Gfx.w) / kTexW : 1.f);
    const float hh = PanelHeightHu() * 0.5f;
    const Vector corners[4] = { po - pr * hw + pu * hh, po + pr * hw + pu * hh, po - pr * hw - pu * hh, po + pr * hw - pu * hh };
    if (!DrawWorldTexQuad(device, ep, corners, g_Gfx.gpu, D3DCOLOR_ARGB(255, 255, 255, 255)))
        return;

    // Pointer dot where the controller ray meets the panel, from the ray of
    // the frame being drawn (PanelPointerRayForDraw), not the last
    // UpdateSettingsPanel hit: that came from another frame and could change
    // between the two eyes (doubled, lagging dot, user 2026-12-11). Clicks
    // and hover still use UpdateSettingsPanel's hit.
    bool dotOk = false;
    float dotX = 0.f, dotY = 0.f;
    {
        Vector rs, rd;
        const float denom = PanelPointerRayForDraw(rs, rd) ? rd.Dot(pf) : 0.f;
        if (fabsf(denom) > 1e-4f)
        {
            const float t = (po - rs).Dot(pf) / denom;
            if (t > 0.f && t < 200.f)
            {
                const Vector rel = rs + rd * t - po;
                dotX = rel.Dot(pr);
                dotY = rel.Dot(pu);
                dotOk = fabsf(dotX) <= kPanelWidthHu * 0.5f && fabsf(dotY) <= PanelHeightHu() * 0.5f;
            }
        }
    }
    if (dotOk)
    {
        const Vector p = po + pr * dotX + pu * dotY - pf * 0.05f;
        constexpr int kSegs = 16;
        constexpr float kR = 0.18f;
        MenuVert fan[kSegs + 2]{};
        float cx, cy, crhw;
        if (project(p, cx, cy, crhw))
        {
            fan[0] = { cx, cy, 0.f, crhw, D3DCOLOR_ARGB(255, 255, 255, 255) };
            bool ok = true;
            for (int k = 0; k <= kSegs && ok; ++k)
            {
                const float a = static_cast<float>(k) * (2.f * kPi / kSegs);
                ok = project(p + pr * (cosf(a) * kR) + pu * (sinf(a) * kR), fan[k + 1].x, fan[k + 1].y, fan[k + 1].rhw);
                fan[k + 1].z = 0.f;
                fan[k + 1].color = D3DCOLOR_ARGB(255, 255, 255, 255);
            }
            if (ok)
                device->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, kSegs, fan, sizeof(MenuVert));
        }
    }
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
}

namespace
{
    // Usage hints are remembered per playthrough, on disk (user 2026-11-30:
    // they came back every time the game was started again). VR\
    // hints_seen.txt (Blue Shift: hints_seen_bshift.txt): "hint <name>
    // <count>" and "sound <group>" lines; the campaign's first map clears it
    // (a new game). Names, not numbers, so new hints never shift old counts.
    const char* const kUsageHintNames[] = {
        "ChargingHandle", "RackSlide", "Pump", "FlickClose", "TiltDump", "CarryThrow", "MountedFire",
        "GrabMag", "GrabShell", "GrabRocket", "GrabLoader", "EjectMag", "InsertMag", "GrenadeThrow",
        "DrawString", "BothHands",
    };
    struct HintMemory
    {
        bool loaded = false;
        bool blueShift = false;
        int shown[64]{};
        std::vector<std::string> sounded; // groups whose first hint already blipped
    };
    HintMemory g_HintMemory;

    std::string HintMemoryFile()
    {
        return bmvr::VrFilePath(bmvr::IsBlueShift() ? "hints_seen_bshift.txt" : "hints_seen.txt");
    }

    void SaveHintMemory()
    {
        FILE* f = nullptr;
        if (fopen_s(&f, HintMemoryFile().c_str(), "wb") != 0 || !f)
            return;
        std::fprintf(f, "# Black Mesa VR: usage hints shown this playthrough (a new game clears it).\n");
        for (size_t i = 0; i < sizeof(kUsageHintNames) / sizeof(kUsageHintNames[0]); ++i)
            if (g_HintMemory.shown[i] > 0)
                std::fprintf(f, "hint %s %d\n", kUsageHintNames[i], g_HintMemory.shown[i]);
        for (const std::string& g : g_HintMemory.sounded)
            std::fprintf(f, "sound %s\n", g.c_str());
        std::fclose(f);
    }

    void LoadHintMemory()
    {
        if (g_HintMemory.loaded && g_HintMemory.blueShift == bmvr::IsBlueShift())
            return;
        g_HintMemory = HintMemory{};
        g_HintMemory.loaded = true;
        g_HintMemory.blueShift = bmvr::IsBlueShift();
        FILE* f = nullptr;
        if (fopen_s(&f, HintMemoryFile().c_str(), "rb") != 0 || !f)
            return;
        char line[128];
        int hints = 0;
        while (std::fgets(line, sizeof(line), f))
        {
            char kind[16]{}, name[64]{};
            int count = 0;
            const int got = std::sscanf(line, "%15s %63s %d", kind, name, &count);
            if (got >= 3 && std::strcmp(kind, "hint") == 0)
            {
                for (size_t i = 0; i < sizeof(kUsageHintNames) / sizeof(kUsageHintNames[0]); ++i)
                    if (std::strcmp(name, kUsageHintNames[i]) == 0)
                    {
                        g_HintMemory.shown[i] = count;
                        ++hints;
                    }
            }
            else if (got >= 2 && std::strcmp(kind, "sound") == 0)
                g_HintMemory.sounded.emplace_back(name);
        }
        std::fclose(f);
        Game::logMsg("Usage hints: %d already shown this playthrough (%s)", hints, HintMemoryFile().c_str());
    }
}

void VR::ResetUsageHints(const char* why)
{
    LoadHintMemory();
    const bool blue = g_HintMemory.blueShift;
    g_HintMemory = HintMemory{};
    g_HintMemory.loaded = true;
    g_HintMemory.blueShift = blue;
    SaveHintMemory();
    Game::logMsg("Usage hints: reset (%s)", why);
}

bool VR::ShowUsageHint(UsageHint id, const char* text, int maxPerStart, const char* detail)
{
    static_assert(sizeof(kUsageHintNames) / sizeof(kUsageHintNames[0]) == static_cast<size_t>(UsageHint::Count),
        "a name for every usage hint");
    const int i = static_cast<int>(id);
    if (!bmvr::g_VrUsageHints || i < 0 || i >= static_cast<int>(UsageHint::Count))
        return false;
    LoadHintMemory();
    if (g_HintMemory.shown[i] >= maxPerStart)
        return false;
    ++g_HintMemory.shown[i];
    // 3.6 s (user 2026-11-30: 1.8 s went too quickly).
    ShowToast(text, detail ? 4000 : 3600, detail);
    m_ToastSmall = !detail;
    // A short notification blip, like Half-Life: Alyx's hint sound: the HEV
    // suit's own (hev_vox). Only with a weapon's (or action's) first hint
    // this playthrough, not with each step after it (user 2026-11-30).
    char group[32];
    if (id == UsageHint::GrenadeThrow)
        strncpy_s(group, "grenade", _TRUNCATE);
    else if (id == UsageHint::CarryThrow)
        strncpy_s(group, "carry", _TRUNCATE);
    else if (id == UsageHint::MountedFire)
        strncpy_s(group, "mounted", _TRUNCATE);
    else
        std::snprintf(group, sizeof(group), "%s", MagReload::Def(MagReload::g_Weapon.load()).name);
    const bool firstOfGroup = std::find(g_HintMemory.sounded.begin(), g_HintMemory.sounded.end(), group)
        == g_HintMemory.sounded.end();
    if (firstOfGroup)
    {
        g_HintMemory.sounded.emplace_back(group);
        if (m_Game)
            m_Game->PlayUiSound("hev_vox/blip.wav");
    }
    SaveHintMemory();
    Game::logMsg("Usage hint %d: \"%s\"%s (%d/%d this playthrough%s)", i, text, detail ? " + detail line" : "",
        g_HintMemory.shown[i], maxPerStart, firstOfGroup ? ", blip" : "");
    return true;
}

// Usage hints and LOADING in the wrist HUD's 5x7 pixel font (vr_hud_font.h)
// and its amber, with a dark orange glow round the letters and the reload
// guides' VHS look: thin scanlines rolling down, the same tape flicker and
// pulse; new hints type in left to right. One time per frame (both eyes
// alike), head-locked where the old toast sat.
void VR::DrawHoloToast(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h,
    const Vector& eyeOrig, const Vector& fwd, const Vector& right, const Vector& up)
{
    EyeProjection ep;
    if (!MakeEyeProjection(stereoEye, w, h, eyeOrig, fwd, right, up, ep))
        return;
    auto project = [&](const Vector& world, float& sx, float& sy, float& rhw) { return ep.Project(world, sx, sy, rhw); };
    // One time per frame (the HUD's present tick), so both eyes match.
    const float t = OverlaySeconds();
    auto hash = [](float n) { const float x = std::sin(n) * 43758.5453f; return x - std::floor(x); };

    const char* text = m_ToastText;
    const int len = static_cast<int>(std::strlen(text));
    if (len <= 0)
        return;
    const bool loading = std::strcmp(text, "LOADING") == 0;
    // Same spot as the old toast: 30 units ahead, 5 down, head-locked.
    const Vector po = HeadDrawOrigin() + fwd * 30.f - up * 5.f;
    // Cell = one font pixel; advance 6 cells, line pitch 10. Every hint has
    // the same letter size (user 2026-11-30: long ones came out smaller);
    // a long one wraps at spaces onto more lines instead.
    const float cell = loading ? 0.17f : 0.11f;
    const int maxCols = (std::max)(8, static_cast<int>(16.f / (6.f * cell)));
    struct Line { int start, count; };
    Line lines[6]{};
    int lineCount = 0;
    for (int pos = 0; pos < len && lineCount < 6;)
    {
        while (pos < len && text[pos] == ' ')
            ++pos;
        if (pos >= len)
            break;
        int end = (std::min)(len, pos + maxCols);
        if (end < len)
        {
            int brk = end;
            while (brk > pos && text[brk] != ' ')
                --brk;
            if (brk > pos)
                end = brk;
        }
        int count = end - pos;
        while (count > 0 && text[pos + count - 1] == ' ')
            --count;
        lines[lineCount++] = { pos, count };
        pos = end;
    }
    if (lineCount == 0)
        return;
    const float linePitch = 10.f * cell;
    const float blockH = (lineCount - 1) * linePitch + 7.f * cell;

    const DWORD now = GetTickCount();
    const float age = m_ToastStartMs ? (now - m_ToastStartMs) * 0.001f : 1.f;
    const int left = static_cast<int>(m_ToastUntilMs - now);
    // LOADING is painted on the eye pair the helper then holds, frozen,
    // through the load: no fade-in (painted at age 0 it was invisible until
    // the load ended) and no animation (user 2026-11-30), a still frame of
    // the same look.
    const float fadeIn = loading ? 1.f : (std::min)(1.f, age / 0.12f);
    const float fade = (std::min)(1.f, (std::max)(0.f, left / 400.f)) * fadeIn;
    const float ta = loading ? 0.f : t;
    // The reload guides' VHS look, stronger (user 2026-11-30): a deeper tape
    // flicker, a strong breathing glow, scanlines rolling down through the
    // letters with a clear dark gap, and now and then one row slipping
    // sideways like a tracking error.
    const float flicker = loading ? 1.f : 0.6f + 0.4f * hash(std::floor(ta * 14.f));
    const float pulse = loading ? 0.6f : 0.5f + 0.5f * std::sin(ta * 4.4f);
    auto scanline = [&](float v) {
        // v in font pixels; one thin line per ~1.2 pixels, rolling down.
        const float x = v / 1.2f - ta * 2.6f;
        const float d = std::fabs(x - std::floor(x) - 0.5f) * 2.f; // 1 at a line
        return d > 0.65f ? 1.f : 0.f;
    };
    const float slot = std::floor(ta * 6.f);
    const int slipRow = (!loading && hash(slot * 1.7f) > 0.8f) ? static_cast<int>(hash(slot * 3.1f) * 7.f) : -1;
    const float slip = (hash(slot * 5.3f) - 0.5f) * 1.6f * cell;
    // Typing in: ~30 characters a second, line after line.
    const int shown = loading ? len : static_cast<int>(age * 30.f) + 1;

    // The wrist HUD's colours (amber, or Blue Shift blue) with a dark glow.
    const bool blue = bmvr::UseBlueHud();
    struct Rgb { int r, g, b; };
    const Rgb core = blue ? Rgb{ 64, 168, 255 } : Rgb{ 255, 176, 0 };
    const Rgb glow = blue ? Rgb{ 10, 50, 150 } : Rgb{ 150, 48, 0 };

    std::vector<MenuVert> quads;
    quads.reserve(static_cast<size_t>(len) * 35 * 18);
    bool ok = true;
    Vector origin = po;
    auto quad = [&](float u, float v, float qw, float qh, const Rgb& c, float a) {
        if (a <= 0.003f)
            return;
        const int ai = (std::min)(255, static_cast<int>(a * 255.f));
        const D3DCOLOR col = D3DCOLOR_ARGB(ai, (std::min)(255, c.r), (std::min)(255, c.g), (std::min)(255, c.b));
        const Vector p[4] = { origin + right * u - up * v, origin + right * (u + qw) - up * v,
            origin + right * u - up * (v + qh), origin + right * (u + qw) - up * (v + qh) };
        MenuVert mv[4]{};
        for (int i = 0; i < 4; ++i)
        {
            if (!project(p[i], mv[i].x, mv[i].y, mv[i].rhw))
            {
                ok = false;
                return;
            }
            mv[i].color = col;
        }
        const int order[6] = { 0, 1, 2, 1, 3, 2 };
        for (int k : order)
            quads.push_back(mv[k]);
    };
    // Layer: 0 = outer glow, 1 = inner glow, 2 = the letters (three strips
    // per font pixel, so the scanlines are thinner than the pixels).
    const float glowA = fade * flicker * (0.65f + 0.7f * pulse);
    const float letterFlicker = 0.72f + 0.28f * (flicker - 0.6f) / 0.4f;
    for (int layer = 0; layer < 3 && ok; ++layer)
    {
        int typed = 0;
        for (int ln = 0; ln < lineCount && ok; ++ln)
        {
            const Line& L = lines[ln];
            const float lineW = (L.count * 6.f - 1.f) * cell;
            origin = po - right * (lineW * 0.5f) + up * (blockH * 0.5f - ln * linePitch);
            for (int i = 0; i < L.count && ok; ++i, ++typed)
            {
                if (typed >= shown)
                    break;
                const uint8_t* g = bmvr::HudGlyph5x7(text[L.start + i]);
                if (!g)
                    continue;
                for (int row = 0; row < 7; ++row)
                {
                    const float dx = (row == slipRow && ln == static_cast<int>(slot) % lineCount) ? slip : 0.f;
                    for (int col = 0; col < 5; ++col)
                    {
                        if (!(g[row] & (0x10 >> col)))
                            continue;
                        const float u = (i * 6.f + col) * cell + dx, v = row * cell;
                        switch (layer)
                        {
                        case 0: { const float e = cell * 1.2f; quad(u - e, v - e, cell + 2.f * e, cell + 2.f * e, glow, 0.11f * glowA); break; }
                        case 1: { const float e = cell * 0.5f; quad(u - e, v - e, cell + 2.f * e, cell + 2.f * e, glow, 0.22f * glowA); break; }
                        default:
                            for (int s3 = 0; s3 < 3; ++s3)
                            {
                                // The wrist HUD's own amber at its opacity; the
                                // scanlines and flicker change only how bright
                                // it is, so the dark glow under the letters
                                // never shifts the tone.
                                const float sv = v + s3 * cell * 0.28f;
                                const float k = (0.6f + 0.4f * scanline(row + (s3 + 0.5f) / 3.f)) * letterFlicker;
                                const Rgb c{ static_cast<int>(core.r * k), static_cast<int>(core.g * k), static_cast<int>(core.b * k) };
                                quad(u, sv, cell * 0.84f, cell * 0.28f, c, (235.f / 255.f) * fade);
                            }
                            break;
                        }
                    }
                }
            }
        }
    }
    if (!ok || quads.empty())
        return;
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetTexture(0, nullptr);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(quads.size() / 3), quads.data(), sizeof(MenuVert));
}

namespace
{
    // Grab-zone hologram shaders (GESTURES tab). The vertex shader takes eye
    // space (x right, y up, z ahead, Source units) and projects like the
    // panel's overlay (off-center NDC), with the near plane as clip z, so
    // the GPU clips what reaches past the eye. The pixel shader is the
    // reload guides' look (vr_hand_renderer_d3d9.cpp ghost): 3 scanlines per
    // cm rolling ~1.2 cm/s, faded to their average where finer than ~2
    // pixels (fwidth), plus a glow along the rounded edges and the outline.
    const char kZoneHoloVs[] = R"HLSL(
float4 gProj : register(c0);   // x, y = scale (right, up); z, w = off-center offset (x, y)
float4 gMisc : register(c1);   // x = near plane
struct VS_IN { float3 pos : POSITION0; float3 n : NORMAL0; float4 d : TEXCOORD0; };
struct VS_OUT { float4 pos : POSITION0; float3 eyePos : TEXCOORD0; float3 n : TEXCOORD1; float4 d : TEXCOORD2; };
VS_OUT main(VS_IN i)
{
    VS_OUT o;
    float z = i.pos.z;
    o.pos = float4(i.pos.x * gProj.x + gProj.z * z, i.pos.y * gProj.y + gProj.w * z, z - gMisc.x, z);
    o.eyePos = i.pos;
    o.n = i.n;
    o.d = i.d;
    return o;
}
)HLSL";

    const char kZoneHoloPs[] = R"HLSL(
float4 gParams : register(c0);  // x = time, y = level, z = walls (0/1), w = flicker
float4 gGlow : register(c1);    // rgb = dark orange glow
float4 gCore : register(c2);    // rgb = bright core
struct PS_IN { float3 eyePos : TEXCOORD0; float3 n : TEXCOORD1; float4 d : TEXCOORD2; };
float Lines(float x, float width)
{
    float w = max(fwidth(x), 1e-4);
    float d = abs(frac(x) - 0.5) * 2.0;
    float l = smoothstep(1.0 - width - w, 1.0 - width + w, d);
    return lerp(width, l, saturate(1.0 - w * 1.5));
}
float4 main(PS_IN i) : COLOR0
{
    float t = gParams.x;
    float level = gParams.y;
    float pulse = 0.5 + 0.5 * sin(t * 4.4);
    float3 V = normalize(i.eyePos);
    float3 N = normalize(i.n + 1e-6);
    float rim = 1.0 - abs(dot(N, V));
    // d.x = height in lines (3 per cm), d.y = along in lines (lids: the
    // lines run across them instead), d.z = edge (0 flat .. 1 mid-bevel),
    // d.w = |up| of the normal.
    float coord = i.d.w > 0.7 ? i.d.y : i.d.x;
    float scan = Lines(coord - t * 3.6, 0.2);
    float edge = saturate(i.d.z);
    float fill = (0.03 + 0.02 * pulse + scan * 0.10) * gParams.z;
    float glow = 0.22 * edge + 0.18 * pow(rim, 4.0);
    float core = 0.55 * edge * edge + 0.75 * smoothstep(0.88, 0.99, rim);
    float k = level * gParams.w;
    float3 c = (gGlow.rgb * (fill + glow) + gCore.rgb * core * (0.85 + 0.3 * pulse)) * k;
    return float4(c, 0.0);
}
)HLSL";

    struct ZoneHoloShaders
    {
        IDirect3DDevice9* device = nullptr;
        IDirect3DVertexShader9* vs = nullptr;
        IDirect3DPixelShader9* ps = nullptr;
        bool failed = false;
    };

    bool ZoneHoloShadersFor(IDirect3DDevice9* device, ZoneHoloShaders& s)
    {
        if (s.device == device)
            return s.vs && s.ps;
        // A new device: the old shaders went with the old one.
        s = ZoneHoloShaders{};
        s.device = device;
        HMODULE dll = LoadLibraryA("d3dcompiler_47.dll");
        if (!dll)
            dll = LoadLibraryA("d3dcompiler_43.dll");
        using Compile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT,
            ID3DBlob**, ID3DBlob**);
        auto compile = dll ? reinterpret_cast<Compile>(GetProcAddress(dll, "D3DCompile")) : nullptr;
        if (!compile)
        {
            Game::logMsg("Gesture zone holograms: D3DCompile missing");
            return false;
        }
        auto build = [&](const char* src, size_t len, const char* target, void** out) {
            ID3DBlob* code = nullptr;
            ID3DBlob* err = nullptr;
            HRESULT hr = compile(src, len, "zone_holo.hlsl", nullptr, nullptr, "main", target, 0, 0, &code, &err);
            if (SUCCEEDED(hr) && code)
            {
                const DWORD* fn = static_cast<const DWORD*>(code->GetBufferPointer());
                hr = target[0] == 'v' ? device->CreateVertexShader(fn, reinterpret_cast<IDirect3DVertexShader9**>(out))
                                      : device->CreatePixelShader(fn, reinterpret_cast<IDirect3DPixelShader9**>(out));
            }
            else
                Game::logMsg("Gesture zone holograms: %s compile failed: %s", target,
                    err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
            if (code)
                code->Release();
            if (err)
                err->Release();
            return SUCCEEDED(hr) && *out;
        };
        const bool ok = build(kZoneHoloVs, sizeof(kZoneHoloVs) - 1, "vs_3_0", reinterpret_cast<void**>(&s.vs))
            && build(kZoneHoloPs, sizeof(kZoneHoloPs) - 1, "ps_3_0", reinterpret_cast<void**>(&s.ps));
        Game::logMsg("Gesture zone holograms: shaders %s", ok ? "ready" : "unavailable");
        return ok;
    }

    struct ZoneHoloVert
    {
        float x, y, z;      // eye space
        float nx, ny, nz;   // eye space
        float d[4];         // height lines, along lines, edge, |up|
    };
}

// GESTURES tab: the grab zone a hand is in or near as a hologram, in the
// reload guides' look (user 2026-11-30): a rounded box (user: round, or at
// least smooth edges) with faint walls, fine scanlines rolling up through
// them, a glow along its rounded edges and outline, a tape flicker. One box
// at a time; brighter with the hand in it, brightest while dragged (grip,
// UpdateGestureZoneDrag). Drawn over the eye before the panel, without depth
// (the zones are at the body, the panel ahead).
void VR::DrawGestureZoneHolograms(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h,
    const Vector& eyeOrig, const Vector& fwd, const Vector& right, const Vector& up)
{
    if (!device || !m_SettingsOpen || !m_BodyFrameValid || !GestureTabShown() || w == 0 || h == 0)
        return;
    EyeProjection ep;
    if (!MakeEyeProjection(stereoEye, w, h, eyeOrig, fwd, right, up, ep))
        return;

    // One time per frame (the present tick), so both eyes match.
    const float t = OverlaySeconds();
    auto hash = [](float n) { const float x = std::sin(n) * 43758.5453f; return x - std::floor(x); };
    const float flicker = 0.75f + 0.25f * hash(std::floor(t * 14.f));
    const float scale = m_VRScale > 1.f ? m_VRScale : 39.37f;
    const Vector body = m_HasStereoBodyOrigin ? m_StereoBodyOrigin : m_SetupOrigin;
    const float lh = bmvr::g_LeftHanded ? -1.f : 1.f;

    // One box at a time (user 2026-11-30: all at once was a mess, and the
    // forehead one kept showing while setting up the shoulders): the box
    // being dragged; else, of each hand's own boxes of the slots it uses,
    // the one a hand is deepest in, or nearest to within 20 cm (fading in).
    // A new box takes over only when 3 cm better, so neighbours do not
    // flicker. The forehead box only with the hand at the forehead itself
    // (within 16 cm of a point just ahead of and above the eyes) and in or
    // touching its box. Chosen once per frame, so both eyes match.
    constexpr float kShowM = 0.20f, kSwitchM = 0.03f, kForeheadM = 0.16f;
    constexpr int kHeadKey = 16;            // GestureZone values are 0..7
    static uint32_t s_pickTick = ~0u;
    static int s_key = -1;
    static float s_level = 0.f;
    static bool s_inside = false;
    if (s_pickTick != m_PresentTick)
    {
        s_pickTick = m_PresentTick;
        int bestKey = -1, curKey = -1;
        float bestScore = 1e9f, curScore = 1e9f, bestLevel = 0.f, curLevel = 0.f;
        bool bestInside = false, curInside = false, dragged = false;
        Vector fo, ff, fr;
        const bool foreheadOk = ForeheadFrame(fo, ff, fr);
        const Vector foreheadPt = fo + ff * (0.08f * scale) + Vector(0.f, 0.f, 0.04f * scale);
        for (int role = 0; role < 2 && !dragged; ++role)
        {
            const bool isOff = role == 0;
            const bool ok = isOff ? OffHandTrackingValid() : GunHandPhysTrackingValid();
            const Vector& pos = isOff ? OffHandPosAbs() : GunHandPhysPosAbs();
            for (int z = 0; z < bmvr::kGestureZoneCount; ++z)
            {
                int key = kHeadKey;
                if (z != bmvr::kGestureHead)
                {
                    GestureZone gz;
                    if (!SlotGestureZone(z, isOff, gz))
                        continue;
                    key = static_cast<int>(gz);
                }
                if (m_ZoneDrag.hand >= 0 && m_ZoneDrag.zone == z && m_ZoneDrag.offHand == isOff)
                {
                    bestKey = key;
                    bestLevel = 2.2f;
                    bestInside = true;
                    dragged = true;
                    break;
                }
                if (!ok || !SlotAssigned(z, isOff))
                    continue;
                float d = 0.f;
                if (!SlotZoneDistance(pos, z, isOff, d))
                    continue;
                float level;
                if (key == kHeadKey)
                {
                    const float fd = foreheadOk ? (pos - foreheadPt).Length() / scale : 1e9f;
                    if (fd >= kForeheadM || d > 0.02f)
                        continue;
                    level = d <= 0.f ? 1.6f : 1.f - fd / kForeheadM;
                }
                else
                {
                    if (d >= kShowM)
                        continue;
                    level = d <= 0.f ? 1.6f : 1.f - d / kShowM;
                }
                if (d < bestScore)
                {
                    bestScore = d;
                    bestKey = key;
                    bestLevel = level;
                    bestInside = d <= 0.f;
                }
                if (key == s_key && d < curScore)
                {
                    curScore = d;
                    curKey = key;
                    curLevel = level;
                    curInside = d <= 0.f;
                }
            }
        }
        // Keep the shown box unless another is clearly better.
        if (!dragged && curKey >= 0 && bestKey != curKey && bestScore > curScore - kSwitchM)
        {
            bestKey = curKey;
            bestLevel = curLevel;
            bestInside = curInside;
        }
        s_key = bestKey;
        s_level = bestLevel;
        s_inside = bestInside;
    }
    if (s_key < 0 || s_level <= 0.01f)
        return;

    // The box: metres in its own frame (x along, y toward its side, z up)
    // and that frame in tracking space.
    GestureBox b{};
    Vector o, ax, ay;
    bool walls = true;
    if (s_key == kHeadKey)
    {
        Vector hf, hr;
        if (!ForeheadFrame(o, hf, hr))
            return;
        b = ForeheadBoxMeters();
        ax = hf;
        ay = hr;
        // Right in front of the eyes: walls only with the hand in it.
        walls = s_inside;
    }
    else
    {
        b = GestureBoxMeters(static_cast<GestureZone>(s_key));
        // The shoulder boxes reach far behind (any reach back counts): drawn
        // to 35 cm behind the eyes.
        b.back = (std::max)(b.back, -0.35f);
        o = m_ZoneOrigin;
        ax = m_ZoneFwd;
        ay = m_ZoneRight * (b.side * lh);   // inverse of ZoneCoords
    }
    // Box frame (metres) -> world -> eye space, all affine: map the frame's
    // origin and axes once.
    const Vector w0 = ControllerTrackingToWorld(body, o);
    const Vector wx = ControllerTrackingToWorld(body, o + ax * scale) - w0;
    const Vector wy = ControllerTrackingToWorld(body, o + ay * scale) - w0;
    const Vector wz = ControllerTrackingToWorld(body, o + Vector(0.f, 0.f, scale)) - w0;
    auto toEye = [&](const Vector& world) {
        const Vector d = world - eyeOrig;
        return Vector(d.Dot(right), d.Dot(up), d.Dot(fwd));
    };
    auto dirToEye = [&](const Vector& d) { return Vector(d.Dot(right), d.Dot(up), d.Dot(fwd)); };
    const Vector e0 = toEye(w0);
    const Vector ex = dirToEye(wx), ey = dirToEye(wy), ez = dirToEye(wz);
    // Normals: the frame's axes are orthogonal (a reflection at most).
    Vector nx = ex, ny = ey, nz = ez;
    VectorNormalize(nx);
    VectorNormalize(ny);
    VectorNormalize(nz);

    // Rounded box: a smaller box grown by a sphere of radius r. Built as a
    // sphere split at its equator and meridians, each part moved out to its
    // corner, the seams stretched into the flat walls; plus the lids.
    const float dx = b.front - b.back, dy = b.latHi - b.latLo, dz = b.hi - b.lo;
    const float r = (std::min)(0.05f, 0.25f * (std::min)(dx, (std::min)(dy, dz)));
    const float cx = 0.5f * (b.back + b.front), cy = 0.5f * (b.latLo + b.latHi), cz = 0.5f * (b.lo + b.hi);
    const float hx = (std::max)(0.f, 0.5f * dx - r), hy = (std::max)(0.f, 0.5f * dy - r), hz = (std::max)(0.f, 0.5f * dz - r);
    constexpr int kSeg = 5;                 // segments per quarter circle
    constexpr int kRows = 2 * (kSeg + 1), kCols = 4 * (kSeg + 1);
    // At 45 degrees a bevel normal's largest component is 0.707.
    constexpr float kMidBevel = 1.f - 0.70710678f;
    struct P { Vector box, n; float edge; };
    P grid[kRows][kCols];
    for (int i = 0; i < kRows; ++i)
    {
        const bool top = i > kSeg;
        const float phi = (top ? (i - (kSeg + 1)) : (i - kSeg)) * (0.5f * kPi / kSeg);   // -90..0, 0..90
        for (int j = 0; j < kCols; ++j)
        {
            const int q = j / (kSeg + 1);
            const float th = (q + static_cast<float>(j % (kSeg + 1)) / kSeg) * (0.5f * kPi);
            const float sx = (q == 0 || q == 3) ? 1.f : -1.f, sy = (q < 2) ? 1.f : -1.f;
            const Vector n(std::cos(phi) * std::cos(th), std::cos(phi) * std::sin(th), std::sin(phi));
            P& p = grid[i][j];
            p.n = n;
            p.box = Vector(cx + sx * hx + r * n.x, cy + sy * hy + r * n.y, cz + (top ? hz : -hz) + r * n.z);
            const float m = (std::max)(std::fabs(n.x), (std::max)(std::fabs(n.y), std::fabs(n.z)));
            p.edge = (1.f - m) / kMidBevel;
        }
    }
    std::vector<ZoneHoloVert> verts;
    verts.reserve(kRows * kCols * 6 + 12);
    auto emit = [&](const P& p) {
        const Vector e = e0 + ex * p.box.x + ey * p.box.y + ez * p.box.z;
        Vector n = nx * p.n.x + ny * p.n.y + nz * p.n.z;
        ZoneHoloVert v{};
        v.x = e.x;
        v.y = e.y;
        v.z = e.z;
        v.nx = n.x;
        v.ny = n.y;
        v.nz = n.z;
        v.d[0] = p.box.z * 300.f;   // 3 lines per cm, like the guides
        v.d[1] = p.box.x * 300.f;
        v.d[2] = p.edge;
        v.d[3] = std::fabs(p.n.z);
        verts.push_back(v);
    };
    // Seen from outside: only the side facing the eye (a clean shell, like
    // the guides' silhouette). The shoulder and forehead boxes reach to the
    // head (user 2026-11-30: with the head in or at them only the one wall
    // facing the eye showed): within 15 cm of the box, every side.
    bool bothSides = false;
    {
        // The eye (eye-space origin) in the box frame: the axes are orthogonal.
        auto coord = [&](const Vector& axis) {
            const float l2 = axis.Dot(axis);
            return l2 > 1e-6f ? -e0.Dot(axis) / l2 : 0.f;
        };
        const float px = coord(ex), py = coord(ey), pz = coord(ez);
        auto out = [](float v, float lo, float hi) { return v < lo ? lo - v : v > hi ? v - hi : 0.f; };
        const float ox = out(px, b.back, b.front), oy = out(py, b.latLo, b.latHi), oz = out(pz, b.lo, b.hi);
        bothSides = ox * ox + oy * oy + oz * oz < 0.15f * 0.15f;
    }
    auto quad = [&](const P& a, const P& b2, const P& c, const P& d) {
        const Vector mid = (a.box + b2.box + c.box + d.box) * 0.25f;
        const Vector nb = a.n + b2.n + c.n + d.n;
        const Vector e = e0 + ex * mid.x + ey * mid.y + ez * mid.z;
        const Vector n = nx * nb.x + ny * nb.y + nz * nb.z;
        if (!bothSides && n.Dot(e) >= 0.f)
            return;
        emit(a); emit(b2); emit(c);
        emit(b2); emit(d); emit(c);
    };
    for (int i = 0; i + 1 < kRows; ++i)
        for (int j = 0; j < kCols; ++j)
        {
            const int j1 = (j + 1) % kCols;
            quad(grid[i][j], grid[i][j1], grid[i + 1][j], grid[i + 1][j1]);
        }
    // Lids: the flat top and bottom between the poles' four corners.
    for (int lid = 0; lid < 2; ++lid)
    {
        const float s = lid ? 1.f : -1.f;
        const float z = cz + s * (hz + r);
        P c[4];
        const float cxs[4] = { 1.f, -1.f, 1.f, -1.f }, cys[4] = { 1.f, 1.f, -1.f, -1.f };
        for (int k = 0; k < 4; ++k)
        {
            c[k].box = Vector(cx + cxs[k] * hx, cy + cys[k] * hy, z);
            c[k].n = Vector(0.f, 0.f, s);
            c[k].edge = 0.f;
        }
        quad(c[0], c[1], c[2], c[3]);
    }
    if (verts.empty())
        return;

    static ZoneHoloShaders s_shaders;
    if (!ZoneHoloShadersFor(device, s_shaders))
        return;
    const bool blue = bmvr::UseBlueHud();
    const float glow[4] = { blue ? 0.08f : 0.78f, blue ? 0.27f : 0.27f, blue ? 0.75f : 0.f, 1.f };
    const float core[4] = { blue ? 0.35f : 1.f, blue ? 0.70f : 0.62f, blue ? 1.f : 0.18f, 1.f };
    const float params[4] = { t, s_level, walls ? 1.f : 0.f, flicker };
    const float proj[4] = { ep.sx / ep.tanHalf, ep.sy * ep.aspect / ep.tanHalf, ep.ox, ep.oy };
    const float misc[4] = { 1.f, 0.f, 0.f, 0.f };   // near plane: 1 unit

    IDirect3DVertexShader9* oldVs = nullptr;
    IDirect3DPixelShader9* oldPs = nullptr;
    device->GetVertexShader(&oldVs);
    device->GetPixelShader(&oldPs);
    DWORD oldZ = 0, oldCull = 0, oldBlend = 0, oldSrc = 0, oldDst = 0;
    device->GetRenderState(D3DRS_ZENABLE, &oldZ);
    device->GetRenderState(D3DRS_CULLMODE, &oldCull);
    device->GetRenderState(D3DRS_ALPHABLENDENABLE, &oldBlend);
    device->GetRenderState(D3DRS_SRCBLEND, &oldSrc);
    device->GetRenderState(D3DRS_DESTBLEND, &oldDst);

    device->SetVertexShader(s_shaders.vs);
    device->SetPixelShader(s_shaders.ps);
    device->SetVertexShaderConstantF(0, proj, 1);
    device->SetVertexShaderConstantF(1, misc, 1);
    device->SetPixelShaderConstantF(0, params, 1);
    device->SetPixelShaderConstantF(1, glow, 1);
    device->SetPixelShaderConstantF(2, core, 1);
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);    // additive, like the guides
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
    device->SetTexture(0, nullptr);
    device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE4(0));
    device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(verts.size() / 3), verts.data(), sizeof(ZoneHoloVert));

    device->SetVertexShader(oldVs);
    device->SetPixelShader(oldPs);
    if (oldVs)
        oldVs->Release();
    if (oldPs)
        oldPs->Release();
    device->SetRenderState(D3DRS_ZENABLE, oldZ);
    device->SetRenderState(D3DRS_CULLMODE, oldCull);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, oldBlend);
    device->SetRenderState(D3DRS_SRCBLEND, oldSrc);
    device->SetRenderState(D3DRS_DESTBLEND, oldDst);
}

bool VR::FindBoundButton(bmvr::BindAction a, bool holdFirst, const char*& label, int& hand, bool& hold) const
{
    const L4D2VROpenXrInputStateDesc& in = m_OpenXrLastInputState;
    const uint32_t family = in.reserved0;
    // The mapping is suspended while the panel is open (UpdateButtonMap): name the
    // buttons that work once it closes, not the fixed layout's (setup wizard).
    const bool mapped = m_ButtonMapActive || (m_SettingsOpen && m_RuntimeBackend == VrRuntimeBackend::OpenXR
        && bmvr::g_ButtonMapping && bmvr::ButtonMapper::RawAvailable(in));
    label = nullptr;
    for (int pass = 0; pass < 2; ++pass)
    {
        const bool wantHold = holdFirst ? pass == 0 : pass == 1;
        for (int h = 0; h < bmvr::kBindHands; ++h)
            for (int i = 0; i < bmvr::kBindInputCount; ++i)
            {
                const auto input = static_cast<bmvr::BindInput>(i);
                const bmvr::BindSlot slot = mapped ? bmvr::EffectiveBind(family, h, input)
                                                   : bmvr::DefaultBind(family, h, input);
                if ((wantHold ? slot.hold : slot.press) != a)
                    continue;
                // Bind hands are the physical controllers: its own button
                // name ("X", not "A") and side for the hints.
                if (!bmvr::BindInputExists(family, in.rawHands[h].valid ? in.rawHands[h].buttons : 0u, h, input))
                    continue;
                const char* l = bmvr::BindInputLabel(family, in.systemName, h, input);
                if (!l || !l[0] || l[0] == '?')
                    continue;
                label = l;
                hand = h;
                hold = wantHold;
                return true;
            }
    }
    return false;
}

bool VR::BoundButtonHint(bmvr::BindAction a, const char* fallback, const char* what, char* out, size_t n) const
{
    const char* label = nullptr;
    int hand = 0;
    bool hold = false;
    char button[32]{};
    const bool bound = FindBoundButton(a, false, label, hand, hold);
    if (bound)
    {
        // Name the hand when the other hand's button has the same name (Trigger, Grip, A on Index).
        const L4D2VROpenXrInputStateDesc& in = m_OpenXrLastInputState;
        bool shared = false;
        for (int i = 0; i < bmvr::kBindInputCount && !shared; ++i)
        {
            const char* o = bmvr::BindInputLabel(in.reserved0, in.systemName, 1 - hand, static_cast<bmvr::BindInput>(i));
            shared = o && std::strcmp(o, label) == 0;
        }
        // hand = the physical controller (FindBoundButton).
        const bool leftCtrl = hand == 0;
        std::snprintf(button, sizeof(button), "%s%s%s", hold ? "HOLD " : "", shared ? (leftCtrl ? "LEFT " : "RIGHT ") : "", label);
    }
    else
        strncpy_s(button, fallback, _TRUNCATE);
    for (char* c = button; *c; ++c)
        *c = static_cast<char>(std::toupper(static_cast<unsigned char>(*c)));
    std::snprintf(out, n, "%s = %s", button, what);
    return bound;
}

bool VR::BoundButtonPhrase(bmvr::BindAction a, const char* fallback, const char* what, char* out, size_t n) const
{
    // "PRESS A TO <what>" / "HOLD B TO <what>" (user 2026-11-30: reads
    // better than "A = <what>"); the button named as in BoundButtonHint.
    char eq[64]{};
    const bool bound = BoundButtonHint(a, fallback, what, eq, sizeof(eq));
    const char* sep = std::strstr(eq, " = ");
    std::string button = sep ? std::string(eq, static_cast<size_t>(sep - eq)) : std::string(fallback);
    bool hold = false;
    if (button.rfind("HOLD ", 0) == 0)
    {
        hold = true;
        button.erase(0, 5);
    }
    std::snprintf(out, n, "%s %s TO %s", hold ? "HOLD" : "PRESS", button.c_str(), what);
    return bound;
}

void VR::ShowToast(const char* text, DWORD ms, const char* detail)
{
    m_ToastSmall = false;
    // A new message types in again (holographic hints); the same one shown
    // again while still up keeps going.
    if (!ToastVisible() || std::strcmp(m_ToastText, text ? text : "") != 0 || m_ToastStartMs == 0)
        m_ToastStartMs = GetTickCount();
    strncpy_s(m_ToastText, text ? text : "", _TRUNCATE);
    strncpy_s(m_ToastDetail, detail ? detail : "", _TRUNCATE);
    m_ToastUntilMs = GetTickCount() + ms;
}

bool VR::ToastVisible() const
{
    return m_ToastUntilMs != 0 && static_cast<int>(m_ToastUntilMs - GetTickCount()) > 0;
}

void VR::DrawToast(IDirect3DDevice9* device, int stereoEye, UINT w, UINT h,
    const Vector& eyeOrig, const Vector& fwd, const Vector& right, const Vector& up)
{
    // Short head-locked message (quick save), slightly below the view centre.
    {
        // Test only: BMVR_TEST_TOAST=<text> shows it as a small reload hint
        // for 10 min from the first frame (headless size checks).
        static int s_testToast = -1;
        if (s_testToast < 0)
        {
            char v[64]{};
            s_testToast = GetEnvironmentVariableA("BMVR_TEST_TOAST", v, sizeof(v)) && v[0] ? 1 : 0;
            if (s_testToast)
            {
                ShowToast(v, 600000);
                m_ToastSmall = true;
                Game::logMsg("Test toast: \"%s\"", v);
            }
        }
    }
    if (!device || !ToastVisible())
        return;
    // Usage hints and LOADING: the holographic HUD-font look.
    if (m_ToastDetail[0] == 0 && (m_ToastSmall || std::strcmp(m_ToastText, "LOADING") == 0))
    {
        DrawHoloToast(device, stereoEye, w, h, eyeOrig, fwd, right, up);
        return;
    }
    if (g_Gfx.device && g_Gfx.device != device)
        ReleaseGfx();
    g_Gfx.device = device;
    const bool detail = m_ToastDetail[0] != 0;
    // Detail may hold a second line after '\n' (guided test session).
    const char* detail2 = detail ? std::strchr(m_ToastDetail, '\n') : nullptr;
    char detail1[128]{};
    if (detail)
        strncpy_s(detail1, m_ToastDetail, detail2 ? static_cast<size_t>(detail2 - m_ToastDetail) : _TRUNCATE);
    if (detail2)
        ++detail2;
    constexpr int detailPx = 24, lineH = 36;
    const int texH = detail2 ? 92 + 2 * lineH + 16 : detail ? 144 : 96;
    if (!g_Gfx.toastGpu || std::strcmp(g_Gfx.toastText, m_ToastText) != 0
        || std::strcmp(g_Gfx.toastDetail, m_ToastDetail) != 0)
    {
        if (g_Gfx.toastGpu) { g_Gfx.toastGpu->Release(); g_Gfx.toastGpu = nullptr; }
        // A long message ("PULL THE CHARGING HANDLE") was cut off at 512 px:
        // widen the texture (and the quad, below) so the letters keep their
        // size, up to 1024 px; past that the font shrinks.
        int texW = 512;
        int titlePx = detail ? 46 : 54;
        {
            Canvas probe(16, 16);
            if (!probe.ok())
                return;
            int need = probe.textWidth(m_ToastText, titlePx, true) + 32;
            if (detail)
                need = (std::max)(need, probe.textWidth(detail1, detailPx, false) + 32);
            if (detail2)
                need = (std::max)(need, probe.textWidth(detail2, detailPx, false) + 32);
            if (need > texW)
                texW = (std::min)(1024, (need + 15) & ~15);
            while (titlePx > 24 && probe.textWidth(m_ToastText, titlePx, true) + 32 > texW)
                titlePx -= 2;
        }
        g_Gfx.toastW = texW;
        Canvas c(texW, texH);
        if (!c.ok())
            return;
        c.fill(0, 0, c.w, c.h, kBg);
        c.fill(0, 0, c.w, 5, kAmber);
        c.text(m_ToastText, 0, 5, c.w, 96, kAmber, titlePx, true, DT_CENTER);
        if (detail2)
        {
            c.text(detail1, 8, 92, c.w - 8, 92 + lineH, kText, detailPx, false, DT_CENTER);
            c.text(detail2, 8, 92 + lineH, c.w - 8, c.h - 12, kText, detailPx, false, DT_CENTER);
        }
        else if (detail)
            c.text(detail1, 8, 92, c.w - 8, c.h - 8, kText, detailPx, false, DT_CENTER);
        c.setAlpha(225);
        IDirect3DTexture9* sys = nullptr;
        if (!Upload(device, c, sys, g_Gfx.toastGpu) && g_Gfx.toastGpu)
        {
            g_Gfx.toastGpu->Release();
            g_Gfx.toastGpu = nullptr;
        }
        if (sys)
            sys->Release();
        strncpy_s(g_Gfx.toastText, m_ToastText, _TRUNCATE);
        strncpy_s(g_Gfx.toastDetail, m_ToastDetail, _TRUNCATE);
    }
    if (!g_Gfx.toastGpu)
        return;

    EyeProjection ep;
    if (!MakeEyeProjection(stereoEye, w, h, eyeOrig, fwd, right, up, ep))
        return;
    // Both eyes share the head-centred placement, so it fuses at 30 HU.
    const Vector po = HeadDrawOrigin() + fwd * 30.f - up * 5.f;
    const Vector qr = right, qu = up;
    // Small (reload hints): 4.2 (3.5 was hard to read, user 2026-11-18).
    // hw is per 512 texels, so a wider texture keeps the letter size.
    const float texScale = static_cast<float>(g_Gfx.toastW) / 512.f;
    const float hw0 = m_ToastSmall ? 4.2f : detail ? 10.f : 6.f;  // warnings: larger, readable
    const float hw = hw0 * texScale, hh = hw0 * static_cast<float>(texH) / 512.f;
    const Vector corners[4] = { po - qr * hw + qu * hh, po + qr * hw + qu * hh, po - qr * hw - qu * hh, po + qr * hw - qu * hh };
    const int left = static_cast<int>(m_ToastUntilMs - GetTickCount());
    const int alpha = (std::min)(255, (std::max)(0, left * 255 / 400));
    if (!DrawWorldTexQuad(device, ep, corners, g_Gfx.toastGpu, D3DCOLOR_ARGB(alpha, 255, 255, 255)))
        return;
}
