// Guided headset test session (developer): a script outside the game loads
// the player to one test spot after another and reads the "Mark yes" / "Mark no"
// gestures from bmvr_log.txt. This is the game's end of it: while
// VR\session-cmd.txt exists (the script creates and removes it) and "Show
// developer rows" is on, every line appended to that file runs once as a
// console command. Lines already there when the game first sees the file are
// skipped, so a restarted game never replays an old session. Own verbs:
//   bmvr_toast <seconds>|<title>[|<line 1>[|<line 2>]]
//   bmvr_goto <x y z>    stand on free floor within reach of that point, facing it
//   bmvr_face / bmvr_where   as in the headless runs (HandleAimCommand)
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "bmvr_flags.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

namespace
{
    constexpr unsigned int kSolid = 0x0201400B;   // MASK_PLAYERSOLID
    const Vector kHullMin(-16.f, -16.f, 0.f), kHullMax(16.f, 16.f, 72.f);

    bool g_Open = false;
    std::streamoff g_Read = 0;
    DWORD g_NextPoll = 0;
    DWORD g_FaceAt = 0;
    Vector g_FaceTarget{};
    std::string g_GotoCmd;   // the setpos, sent again while the player is not there yet
    int g_GotoTries = 0;

    void Trace(Game* game, const Ray_t& ray, CGameTrace& tr)
    {
        CTraceFilterSkipNPCsAndPlayers filter(static_cast<IHandleEntity*>(static_cast<void*>(
            game->GetClientEntity(game->m_EngineClient->GetLocalPlayer()))), 0);
        tr.fraction = 1.f;
        game->m_EngineTrace->TraceRay(ray, kSolid, &filter, &tr);
    }

    // Free floor 30..60 u from the point, the point in sight from standing eye
    // height and best at chest height. False: none (the caller goes there anyway).
    bool FindSpot(Game* game, const Vector& t, Vector& out)
    {
        float best = 1e9f;
        for (float dist : { 38.f, 30.f, 50.f, 60.f })
            for (int a = 0; a < 360; a += 30)
            {
                const float rad = static_cast<float>(a) * (3.14159265f / 180.f);
                const Vector at(t.x + cosf(rad) * dist, t.y + sinf(rad) * dist, t.z);
                Ray_t down;
                Vector floor{};
                bool free = false;
                for (float up : { -34.f, -52.f, 0.f })
                {
                    down.Init(at + Vector(0.f, 0.f, up), at + Vector(0.f, 0.f, up - 96.f), kHullMin, kHullMax);
                    CGameTrace fall{};
                    Trace(game, down, fall);
                    if (!fall.startsolid && fall.fraction < 1.f)
                    {
                        free = true;
                        floor = fall.endpos;
                        break;
                    }
                }
                if (!free)
                    continue;
                const Vector feet = floor + Vector(0.f, 0.f, 1.f);
                const Vector eye = feet + Vector(0.f, 0.f, 64.f);
                Ray_t see;
                see.Init(eye, t);
                CGameTrace line{};
                Trace(game, see, line);
                const float left = (1.f - line.fraction) * (t - eye).Length();
                if (line.startsolid || left > 16.f)
                    continue;
                const float score = fabsf(t.z - feet.z - 46.f) + fabsf(dist - 38.f) * 0.5f + left;
                if (score < best)
                {
                    best = score;
                    out = feet;
                }
            }
        return best < 1e8f;
    }
}

bool VR::HandleSessionCommand(const char* cmd)
{
    static const char kToast[] = "bmvr_toast ";
    static const char kGoto[] = "bmvr_goto ";
    if (std::strncmp(cmd, kToast, sizeof(kToast) - 1) == 0)
    {
        std::string part[4];
        int n = 0;
        for (const char* p = cmd + sizeof(kToast) - 1; *p; ++p)
        {
            if (*p == '|' && n < 3)
                ++n;
            else
                part[n] += *p;
        }
        if (!part[3].empty())
            part[2] += "\n" + part[3];
        const float secs = std::clamp(static_cast<float>(std::atof(part[0].c_str())), 1.f, 60.f);
        ShowToast(part[1].c_str(), static_cast<DWORD>(secs * 1000.f), part[2].empty() ? nullptr : part[2].c_str());
        return true;
    }
    if (std::strncmp(cmd, kGoto, sizeof(kGoto) - 1) == 0)
    {
        Vector t{};
        if (std::sscanf(cmd + sizeof(kGoto) - 1, "%f %f %f", &t.x, &t.y, &t.z) != 3 || !m_Game->m_EngineTrace || !m_Game->m_EngineClient)
        {
            Game::logMsg("session goto: needs x y z in a map: '%s'", cmd);
            return true;
        }
        Vector feet = t + Vector(38.f, 0.f, -46.f);
        const bool found = FindSpot(m_Game, t, feet);
        char b[128];
        std::snprintf(b, sizeof(b), "setpos %.1f %.1f %.1f", feet.x, feet.y, feet.z);
        const bool ok = m_Game->ClientCmd_Unrestricted(b);
        g_FaceTarget = t;
        g_GotoCmd = b;
        g_GotoTries = 1;
        g_FaceAt = GetTickCount() + 600;   // once the player and the eye are there
        Game::logMsg("session goto (%.1f %.1f %.1f): %s, '%s' ok=%d", t.x, t.y, t.z,
            found ? "free floor" : "NO FREE FLOOR in reach", b, ok ? 1 : 0);
        return true;
    }
    return HandleAimCommand(cmd);
}

void VR::TickTestSession()
{
    if (!m_Game)
        return;
    const DWORD now = GetTickCount();
    if (g_FaceAt && static_cast<LONG>(now - g_FaceAt) >= 0)
    {
        g_FaceAt = 0;
        // A map's own start (spawn scripts, a late load) can put the player back.
        const float off = (GetViewOrigin(m_SetupOrigin) - g_FaceTarget).Length();
        if (off > 150.f && g_GotoTries < 8)
        {
            const bool ok = m_Game->ClientCmd_Unrestricted(g_GotoCmd.c_str());
            ++g_GotoTries;
            g_FaceAt = now + 600;
            Game::logMsg("session goto: still %.0f u away, try %d ok=%d", off, g_GotoTries, ok ? 1 : 0);
            return;
        }
        char b[96];
        std::snprintf(b, sizeof(b), "bmvr_face %.1f %.1f %.1f", g_FaceTarget.x, g_FaceTarget.y, g_FaceTarget.z);
        HandleAimCommand(b);
    }
    if (static_cast<LONG>(now - g_NextPoll) < 0)
        return;
    g_NextPoll = now + (g_Open ? 100 : 1000);
    static const std::string path = bmvr::VrFilePath("session-cmd.txt");
    if (!bmvr::g_PanelDevRows || GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        if (g_Open)
            Game::logMsg("test session: closed");
        g_Open = false;
        return;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return;
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (!g_Open)
    {
        g_Open = true;
        g_Read = size;
        Game::logMsg("test session: open");
        return;
    }
    if (size <= g_Read)
        return;
    in.seekg(g_Read);
    std::string text(static_cast<size_t>(size - g_Read), '\0');
    in.read(&text[0], static_cast<std::streamsize>(text.size()));
    const size_t end = text.rfind('\n');   // whole lines only
    if (end == std::string::npos)
        return;
    g_Read += static_cast<std::streamoff>(end + 1);
    for (size_t at = 0; at <= end;)
    {
        const size_t nl = text.find('\n', at);
        std::string line = text.substr(at, nl - at);
        at = nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        if (line.empty() || HandleSessionCommand(line.c_str()))
            continue;
        const bool ok = m_Game->ClientCmd_Unrestricted(line.c_str());
        Game::logMsg("session cmd '%s' ok=%d", line.c_str(), ok ? 1 : 0);
    }
}
