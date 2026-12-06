#include "bmvr_session_log.h"
#include "bmvr_flags.h"
#include <Windows.h>
#include <share.h>
#include <cmath>
#include <cstdio>
#include <mutex>

namespace bmvr::session
{
    namespace
    {
        constexpr int kFormat = 1;   // see bmvr_session_log.h before changing a field
        std::mutex g_Mutex;
        FILE* g_File = nullptr;
        bool g_Failed = false;

        void WriteLine(const std::string& line)
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (!g_File && !g_Failed)
            {
                std::wstring path = LogFilePath();   // next to bmvr_log.txt (the game folder)
                path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"bmvr_session.jsonl";
                g_File = _wfsopen(path.c_str(), L"wb", _SH_DENYNO);   // replaced at each start, readable while open
                if (!g_File)
                {
                    g_Failed = true;
                    Log("Session record: cannot write %ls (the launcher's performance page will miss this start)", path.c_str());
                }
            }
            if (!g_File)
                return;
            std::fwrite(line.data(), 1, line.size(), g_File);
            std::fputc('\n', g_File);
            std::fflush(g_File);   // a line every 10 s at most: cheap, and a crash keeps everything before it
        }

        void AppendEscaped(std::string& out, const char* s)
        {
            out.push_back('"');
            for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s ? s : ""); *p; ++p)
            {
                const unsigned char c = *p;
                if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(static_cast<char>(c)); }
                else if (c < 0x20) { char u[8]; std::snprintf(u, sizeof(u), "\\u%04x", c); out += u; }
                else if (c >= 0x80) out.push_back('?');   // ANSI text from the game or runtime: keep the line valid UTF-8
                else out.push_back(static_cast<char>(c));
            }
            out.push_back('"');
        }
    }

    Line::Line(const char* type)
    {
        m_Text = "{\"type\":";
        AppendEscaped(m_Text, type);
    }

    Line::~Line()
    {
        m_Text.push_back('}');
        WriteLine(m_Text);
    }

    void Line::Key(const char* key)
    {
        m_Text.push_back(',');
        AppendEscaped(m_Text, key);
        m_Text.push_back(':');
    }

    Line& Line::Str(const char* key, const char* value)
    {
        Key(key);
        AppendEscaped(m_Text, value);
        return *this;
    }

    Line& Line::Num(const char* key, double value, int decimals)
    {
        Key(key);
        if (!std::isfinite(value)) { m_Text += "null"; return *this; }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.*f", decimals, value);
        for (char* c = buf; *c; ++c)
            if (*c == ',') *c = '.';   // a decimal comma from the process locale is not JSON
        m_Text += buf;
        return *this;
    }

    Line& Line::Int(const char* key, long long value)
    {
        Key(key);
        m_Text += std::to_string(value);
        return *this;
    }

    Line& Line::Bool(const char* key, bool value)
    {
        Key(key);
        m_Text += value ? "true" : "false";
        return *this;
    }

    void Start(const char* release, const char* commit)
    {
        std::wstring dir = GameDirPath();
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos)
            dir.erase(0, slash + 1);
        std::string game;
        for (wchar_t c : dir)
            game.push_back(c < 128 ? static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c) : '?');
        SYSTEMTIME t;
        GetLocalTime(&t);
        char time[32];
        std::snprintf(time, sizeof(time), "%04u-%02u-%02uT%02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        Line("start").Int("format", kFormat).Str("release", release).Str("commit", commit)
            .Str("game", game.empty() ? "bms" : game.c_str()).Str("time", time).Num("render_scale", g_RenderScale);
    }
}
