#include "vr_pose_edit.h"

#include "bmvr_flags.h"
#include "game.h"
#include "vr_clip_hand_poses.h"
#include "vr_controller_models.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>

namespace PoseEdit
{
    namespace
    {
        const char* const kSlotNames[kSlotCount] = { "grip", "support", "mag", "bolt", "pin_hold", "pin_pulled",
            "hold", "point", "flat" };
        const char* const kFingers[5] = { "thumb", "index", "middle", "ring", "pinky" };

        struct Entry
        {
            Offsets slot[kSlotCount];
            float scale = 0.f;   // held item size (0 = not set)
            MagPlace mag;
            MagPlace hold;       // the hand on a prop (kHold)
            CtlOffset ctl[kSlotCount];
        };

        // Controller pose in a wrist bone's frame (VR/hand_frames.txt).
        struct Frame
        {
            float X[12]{};          // rows; columns: controller fwd, left, up and origin, wrist frame, model units
            float perMeter = 0.f;   // model units per metre
            bool have = false;
        };
        struct FrameRec
        {
            Frame done;             // last one written
            Frame cand;             // the one being watched for stillness
            int still = 0;
            bool right = false;
        };
        std::map<std::string, FrameRec[kSlotCount]> g_Frames;   // key -> slot
        bool g_FramesLoaded = false, g_FramesDirty = false;
        DWORD g_FramesWriteMs = 0;
        std::string g_CtlLine[2];   // "controller left grip_aim 0 <dir>"

        std::mutex g_Lock;
        std::map<std::string, Entry> g_File;   // key (lower case) -> edits
        FILETIME g_FileTime{};
        bool g_FileSeen = false;
        bool g_FileExists = false;   // VR/hand_poses.txt there: the editor is in use
        DWORD g_LastCheckMs = 0;
        std::string g_Name, g_Exact;          // current viewmodel: "v_mp5", "v_mp5@1a2b3c4d"
        Offsets g_Cur[kSlotCount];
        float g_CurScale = 1.f;
        MagPlace g_CurMag;
        CtlOffset g_CurCtl[kSlotCount];

        std::string Lower(std::string s)
        {
            for (char& c : s)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }

        // "L_Index2" -> 4 (thumb1 = 0); -1 if not a finger joint.
        int JointIndex(const std::string& bone)
        {
            const std::string b = Lower(bone);
            if (b.size() < 4 || (b[0] != 'l' && b[0] != 'r') || b[1] != '_')
                return -1;
            for (int f = 0; f < 5; ++f)
            {
                const size_t n = std::strlen(kFingers[f]);
                if (b.size() == 2 + n + 1 && b.compare(2, n, kFingers[f]) == 0)
                {
                    const char s = b[2 + n];
                    if (s >= '1' && s <= '3')
                        return f * 3 + (s - '1');
                }
            }
            return -1;
        }

        int SlotIndex(const std::string& name)
        {
            const std::string s = Lower(name);
            for (int i = 0; i < kSlotCount; ++i)
                if (s == kSlotNames[i])
                    return i;
            return -1;
        }

        void Resolve()
        {
            g_CurScale = 1.f;
            g_CurMag = MagPlace{};
            {
                auto exact = g_File.find(g_Exact);
                auto name = g_File.find(g_Name);
                if (exact != g_File.end() && exact->second.scale > 0.f)
                    g_CurScale = exact->second.scale;
                else if (name != g_File.end() && name->second.scale > 0.f)
                    g_CurScale = name->second.scale;
                if (exact != g_File.end() && exact->second.mag.any)
                    g_CurMag = exact->second.mag;
                else if (name != g_File.end() && name->second.mag.any)
                    g_CurMag = name->second.mag;
            }
            for (int s = 0; s < kSlotCount; ++s)
            {
                g_CurCtl[s] = CtlOffset{};
                auto ex = g_File.find(g_Exact);
                auto nm = g_File.find(g_Name);
                if (ex != g_File.end() && ex->second.ctl[s].any)
                    g_CurCtl[s] = ex->second.ctl[s];
                else if (nm != g_File.end() && nm->second.ctl[s].any)
                    g_CurCtl[s] = nm->second.ctl[s];
                g_Cur[s] = Offsets{};
                auto exact = g_File.find(g_Exact);
                if (exact != g_File.end() && exact->second.slot[s].any)
                    g_Cur[s] = exact->second.slot[s];
                else if (auto name = g_File.find(g_Name); name != g_File.end())
                    g_Cur[s] = name->second.slot[s];
            }
        }

        // Built-in poses (user 2026-12-08: the tuned VR/hand_poses.txt values
        // are the defaults; the editor is a developer tool, not shipped). A
        // VR/hand_poses.txt replaces a model's built-in entry wholesale for
        // every key it names. Same format as the file.
        const char* const kDefaultPoses = R"BMVR(
v_357@c7c181f6 grip controller move -3.7 -0.7 -1.9
v_crowbar@467893a0 grip R_Pinky2 0 -17 0
v_crowbar@467893a0 grip R_Pinky3 0 1.5 0
v_crowbar@50e28091 grip controller move -1.4 -0.4 -2.7
v_crowbar_classic@e3a6af35 grip controller move -1.4 -1.7 -10
v_glock@a188fd7c grip controller move -2.7 0 1.7
v_glock_classic@92417971 grip controller move -1.6 2.3 2.7
v_grenade@df30fbb1 scale 1.25
v_grenade@df30fbb1 grip R_Index1 0 -11.5 0
v_grenade@df30fbb1 grip R_Index3 0 -20 0
v_grenade@df30fbb1 grip R_Middle2 0 -14.5 0
v_grenade@df30fbb1 grip R_Middle3 0 -14.5 0
v_grenade@df30fbb1 grip R_Pinky1 0 -14.5 0
v_grenade@df30fbb1 grip R_Pinky2 0 -5.5 0
v_grenade@df30fbb1 grip R_Pinky3 0 7 0
v_grenade@df30fbb1 grip R_Ring2 0 -15.5 0
v_grenade@df30fbb1 grip R_Ring3 0 -8.5 0
v_grenade@df30fbb1 grip R_Thumb1 27 0 11.5
v_grenade@df30fbb1 grip R_Thumb2 -35.5 1.5 -5.5
v_grenade@df30fbb1 grip R_Thumb3 0 0 -7
v_grenade@fb71f7f3 grip R_Pinky3 0 -8.5 0
v_grenade@fb71f7f3 grip R_Thumb2 0 10 0
v_mp5@ca752aae grip controller move -2.3 0 0
v_rpg_classic@fa8f0d37 grip controller move 9 -5 -13
v_rpg_classic@fa8f0d37 grip controller turn 0 4.5 0
v_satchel_radio@9394c401 grip R_Index1 0 -18.5 0
v_satchel_radio@9394c401 grip R_Index2 0 21.5 0
v_satchel_radio@9394c401 grip R_Index3 0 -18.5 0
v_satchel_radio@9394c401 grip R_Pinky1 20 35.5 0
v_satchel_radio@9394c401 grip R_Pinky2 0 -60 0
v_satchel_radio@9394c401 grip R_Pinky3 0 55.5 0
v_satchel_radio@9394c401 grip R_Thumb1 0 0 5.5
v_satchel_radio@9394c401 grip R_Thumb3 0 0 -14.5
v_shotgun_classic@032f7e3e grip controller move 16 1.6 -0.6
v_shotgun_classic@032f7e3e grip controller turn 12 16.5 0
v_squeak@03589e92 grip R_Middle3 0 -34.5 0
v_squeak@03589e92 grip R_Ring3 0 8.5 0
v_squeak@03589e92 grip R_Thumb1 0 8.5 13
v_squeak@03589e92 grip R_Thumb2 0 0 -15.5
v_squeak@03589e92 grip R_Thumb3 0 0 -4.5
)BMVR";

        // Lines of the hand_poses.txt format into out; n / bad: lines read / not understood.
        void ParseLines(std::istream& in, std::map<std::string, Entry>& g_File, int& n, int& bad)
        {
            std::string line;
            while (in && std::getline(in, line))
            {
                if (!line.empty() && line[0] == '#')
                    continue;
                if (line.rfind("flare ", 0) == 0)
                    continue;   // LoadFlareLines
                std::istringstream ls(line);
                std::string key, slot, bone;
                float r[3]{};
                // "<key> scale <factor>": size of the item the gun hand holds.
                {
                    std::istringstream ss(line);
                    std::string k, word;
                    float f = 0.f;
                    if ((ss >> k >> word >> f) && Lower(word) == "scale")
                    {
                        if (f >= 0.5f && f <= 2.f)
                        {
                            g_File[Lower(k)].scale = f;
                            ++n;
                        }
                        else
                            ++bad;
                        continue;
                    }
                }
                // "<key> mag move|turn <a> <b> <c>": the held magazine's place.
                {
                    std::istringstream ss(line);
                    std::string k, sl, word;
                    float v[3]{};
                    if ((ss >> k >> sl >> word >> v[0] >> v[1] >> v[2]) && Lower(sl) == "mag"
                        && (Lower(word) == "move" || Lower(word) == "turn"))
                    {
                        const bool move = Lower(word) == "move";
                        const float lim = move ? 20.f : 180.f;
                        if (std::fabs(v[0]) <= lim && std::fabs(v[1]) <= lim && std::fabs(v[2]) <= lim)
                        {
                            MagPlace& m = g_File[Lower(k)].mag;
                            std::memcpy(move ? m.move : m.turn, v, sizeof(v));
                            m.any = true;
                            ++n;
                        }
                        else
                            ++bad;
                        continue;
                    }
                }
                // "<prop> hold hand move|turn <a> <b> <c>": the hand on a handle.
                {
                    std::istringstream ss(line);
                    std::string k, sl, word, what;
                    float v[3]{};
                    if ((ss >> k >> sl >> word >> what >> v[0] >> v[1] >> v[2]) && Lower(sl) == "hold" && Lower(word) == "hand")
                    {
                        const bool move = Lower(what) == "move";
                        const float lim = move ? 20.f : 180.f;
                        if ((move || Lower(what) == "turn") && std::fabs(v[0]) <= lim && std::fabs(v[1]) <= lim && std::fabs(v[2]) <= lim)
                        {
                            MagPlace& m = g_File[Lower(k)].hold;
                            std::memcpy(move ? m.move : m.turn, v, sizeof(v));
                            m.any = true;
                            ++n;
                        }
                        else
                            ++bad;
                        continue;
                    }
                }
                // "<key> <slot> controller move|turn <a> <b> <c>": the controller's offset.
                {
                    std::istringstream ss(line);
                    std::string k, sl, word, what;
                    float v[3]{};
                    if ((ss >> k >> sl >> word >> what >> v[0] >> v[1] >> v[2]) && Lower(word) == "controller")
                    {
                        const int si = SlotIndex(sl);
                        const bool move = Lower(what) == "move";
                        const float lim = move ? 30.f : 180.f;
                        if (si >= 0 && (move || Lower(what) == "turn") && std::fabs(v[0]) <= lim
                            && std::fabs(v[1]) <= lim && std::fabs(v[2]) <= lim)
                        {
                            CtlOffset& c = g_File[Lower(k)].ctl[si];
                            std::memcpy(move ? c.move : c.turn, v, sizeof(v));
                            c.any = true;
                            ++n;
                        }
                        else
                            ++bad;
                        continue;
                    }
                }
                if (!(ls >> key >> slot >> bone >> r[0] >> r[1] >> r[2]))
                {
                    bad += line.find_first_not_of(" \t\r") != std::string::npos ? 1 : 0;
                    continue;
                }
                const int si = SlotIndex(slot), j = JointIndex(bone);
                if (si < 0 || j < 0)
                {
                    ++bad;
                    continue;
                }
                // Props: the left hand's values, whichever hand they were written for.
                if (si >= kHold && Lower(bone)[0] == 'r')
                {
                    r[0] = -r[0];
                    r[2] = -r[2];
                }
                Offsets& o = g_File[Lower(key)].slot[si];
                for (int k = 0; k < 3; ++k)
                    o.rot[j][k] = r[k];
                o.any = true;
                ++n;
            }
        }

        void LoadDefaults()
        {
            g_File.clear();
            std::istringstream in(kDefaultPoses);
            int n = 0, bad = 0;
            ParseLines(in, g_File, n, bad);
            static bool s_logged = false;
            if (!s_logged || bad)
            {
                s_logged = true;
                Game::logMsg("Hand pose defaults: %d lines for %d models%s", n, static_cast<int>(g_File.size()),
                    bad ? " (some lines not understood)" : "");
            }
        }

        // "flare <name> <value>": the carried flare in the fist (the FLARE IN
        // HAND developer rows, bmvr::g_CarryFlare*), set by the editor's flare
        // page (user 2026-12-18). A value in the file replaces the row's.
        struct FlareRow { const char* name; float* value; float lo, hi; };
        const FlareRow kFlareRows[] = {
            { "scale", &bmvr::g_CarryFlareScale, 0.3f, 1.5f },
            { "tilt", &bmvr::g_CarryFlareTilt, -30.f, 90.f },
            { "side_tilt", &bmvr::g_CarryFlareSideTilt, -90.f, 90.f },
            { "grip", &bmvr::g_CarryFlareGrip, -6.f, 6.f },
            { "forward", &bmvr::g_CarryFlareForward, -6.f, 6.f },
            { "up", &bmvr::g_CarryFlareUp, -6.f, 6.f },
            { "left", &bmvr::g_CarryFlareLeft, -6.f, 6.f },
            { "finger_curl", &bmvr::g_CarryFlareFingerCurl, -0.5f, 1.f },
            { "index_curl", &bmvr::g_CarryFlareIndexCurl, -0.5f, 1.f },
            { "thumb_curl", &bmvr::g_CarryFlareThumbCurl, -0.5f, 1.f },
            { "thumb_swing", &bmvr::g_CarryFlareThumbSwing, -60.f, 60.f },
        };

        void LoadFlareLines(const std::string& path)
        {
            std::ifstream in(path);
            std::string line;
            int n = 0;
            bool fingers = false, index = false;
            while (in && std::getline(in, line))
            {
                std::istringstream ss(line);
                std::string word, name;
                float v = 0.f;
                if (!(ss >> word >> name >> v) || Lower(word) != "flare")
                    continue;
                for (const FlareRow& r : kFlareRows)
                    if (Lower(name) == r.name && v >= r.lo && v <= r.hi)
                    {
                        *r.value = v;
                        ++n;
                        fingers |= r.value == &bmvr::g_CarryFlareFingerCurl;
                        index |= r.value == &bmvr::g_CarryFlareIndexCurl;
                    }
            }
            // Saved before the index finger had its own row: it curls with the others.
            if (fingers && !index)
                bmvr::g_CarryFlareIndexCurl = bmvr::g_CarryFlareFingerCurl;
            if (n)
                Game::logMsg("Hand pose edits: flare in hand, %d values from %s", n, path.c_str());
        }

        void LoadFile(const std::string& path)
        {
            LoadDefaults();
            LoadFlareLines(path);
            std::ifstream in(path);
            std::map<std::string, Entry> file;
            int n = 0, bad = 0;
            ParseLines(in, file, n, bad);
            for (auto& kv : file)
                g_File[kv.first] = kv.second;
            Game::logMsg("Hand pose edits: %d joints for %d models from %s%s", n, static_cast<int>(file.size()),
                path.c_str(), bad ? " (some lines not understood)" : "");
        }

        // Re-read the file when its time stamp changes (or it appears / goes).
        void CheckFile()
        {
            const DWORD now = GetTickCount();
            if (g_FileSeen && now - g_LastCheckMs < 500)
                return;
            g_LastCheckMs = now;
            const std::string path = bmvr::VrFilePath("hand_poses.txt");
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            const bool exists = GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &fa) != 0;
            const FILETIME t = exists ? fa.ftLastWriteTime : FILETIME{};
            if (g_FileSeen && t.dwLowDateTime == g_FileTime.dwLowDateTime && t.dwHighDateTime == g_FileTime.dwHighDateTime)
                return;
            const bool first = !g_FileSeen;
            g_FileSeen = true;
            g_FileTime = t;
            g_FileExists = exists;
            if (exists)
                LoadFile(path);
            else
            {
                if (!first)
                    Game::logMsg("Hand pose edits: %s removed", path.c_str());
                LoadDefaults();
            }
            Resolve();
        }

        void RotationRows(const float deg[3], float R[3][3])
        {
            const float k = 3.14159265f / 180.f;
            const float cx = std::cos(deg[0] * k), sx = std::sin(deg[0] * k);
            const float cy = std::cos(deg[1] * k), sy = std::sin(deg[1] * k);
            const float cz = std::cos(deg[2] * k), sz = std::sin(deg[2] * k);
            // Rz * Ry * Rx
            R[0][0] = cz * cy; R[0][1] = cz * sy * sx - sz * cx; R[0][2] = cz * sy * cx + sz * sx;
            R[1][0] = sz * cy; R[1][1] = sz * sy * sx + cz * cx; R[1][2] = sz * sy * cx - cz * sx;
            R[2][0] = -sy;     R[2][1] = cy * sx;                R[2][2] = cy * cx;
        }

        void Mul(const float* a, const float* b, float* out)   // 3x4 rows
        {
            float r[12];
            for (int i = 0; i < 3; ++i)
            {
                for (int j = 0; j < 4; ++j)
                    r[i * 4 + j] = a[i * 4 + 0] * b[0 * 4 + j] + a[i * 4 + 1] * b[1 * 4 + j] + a[i * 4 + 2] * b[2 * 4 + j];
                r[i * 4 + 3] += a[i * 4 + 3];
            }
            std::memcpy(out, r, sizeof(r));
        }

        bool Invert(const float* m, float* out)   // general 3x4 affine
        {
            const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
            const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
            const float det = a * A + b * B + c * C;
            if (std::fabs(det) < 1e-12f)
                return false;
            const float s = 1.f / det;
            float r[12];
            r[0] = A * s; r[1] = -(b * i - c * h) * s; r[2] = (b * f - c * e) * s;
            r[4] = B * s; r[5] = (a * i - c * g) * s;  r[6] = -(a * f - c * d) * s;
            r[8] = C * s; r[9] = -(a * h - b * g) * s; r[10] = (a * e - b * d) * s;
            for (int row = 0; row < 3; ++row)
                r[row * 4 + 3] = -(r[row * 4 + 0] * m[3] + r[row * 4 + 1] * m[7] + r[row * 4 + 2] * m[11]);
            std::memcpy(out, r, sizeof(r));
            return true;
        }
    }

    namespace
    {
        const char* const kFramesHeader =
            "# Written by the VR mod for tools/hand_pose_editor (src/vr_pose_edit.h): where each controller sits\n"
            "# relative to the hand, as seen in play. Not a setting: deleting it only hides the editor's controller ghost.\n"
            "# controller <left|right> <pose: aim | grip | grip_aim (grip origin, aim turn)> <roll deg> <render model folder>\n"
            "# <model key> <slot> <L|R> <12 numbers: rows of [controller fwd, left, up | origin] in the wrist bone's frame,\n"
            "#   model units> <model units per metre>\n";

        void LoadFrames()
        {
            g_FramesLoaded = true;
            std::ifstream in(bmvr::VrFilePath("hand_frames.txt"));
            std::string line;
            while (in && std::getline(in, line))
            {
                if (line.empty() || line[0] == '#' || line.rfind("controller ", 0) == 0)
                    continue;
                std::istringstream ls(line);
                std::string key, slot, hand;
                Frame f;
                if (!(ls >> key >> slot >> hand))
                    continue;
                bool ok = true;
                for (float& v : f.X)
                    ok = ok && static_cast<bool>(ls >> v);
                const int si = SlotIndex(slot);
                if (!ok || !(ls >> f.perMeter) || si < 0)
                    continue;
                f.have = true;
                FrameRec& rec = g_Frames[Lower(key)][si];
                rec.done = f;
                rec.right = hand == "R";
            }
        }

        void WriteFrames()
        {
            const std::string path = bmvr::VrFilePath("hand_frames.txt");
            const std::string tmp = path + ".tmp";
            {
                std::ofstream out(tmp, std::ios::trunc);
                if (!out)
                    return;
                out << kFramesHeader;
                for (const std::string& c : g_CtlLine)
                    if (!c.empty())
                        out << c << "\n";
                char buf[512];
                for (const auto& kv : g_Frames)
                    for (int s = 0; s < kSlotCount; ++s)
                    {
                        const FrameRec& rec = kv.second[s];
                        if (!rec.done.have)
                            continue;
                        const float* x = rec.done.X;
                        std::snprintf(buf, sizeof(buf),
                            "%s %s %s %.4f %.4f %.4f %.3f %.4f %.4f %.4f %.3f %.4f %.4f %.4f %.3f %.3f\n",
                            kv.first.c_str(), kSlotNames[s], rec.right ? "R" : "L", x[0], x[1], x[2], x[3], x[4], x[5],
                            x[6], x[7], x[8], x[9], x[10], x[11], rec.done.perMeter);
                        out << buf;
                    }
            }
            MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
        }

        bool Near(const Frame& a, const Frame& b, float dt, float dr)
        {
            for (int i = 0; i < 3; ++i)
            {
                if (std::fabs(a.X[i * 4 + 3] - b.X[i * 4 + 3]) > dt)
                    return false;
                for (int j = 0; j < 3; ++j)
                    if (std::fabs(a.X[i * 4 + j] - b.X[i * 4 + j]) > dr)
                        return false;
            }
            return true;
        }
    }

    void NoteControllers(uint32_t family, const char* systemName, bool aimPose);

    void Poll()
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        CheckFile();
    }

    void NoteViewmodel(const char* modelPath, int checksum)
    {
        if (!modelPath)
            return;
        // Cheap per-draw path: only the base name is compared before locking.
        const char* base = modelPath;
        for (const char* p = modelPath; *p; ++p)
            if (*p == '/' || *p == '\\')
                base = p + 1;
        char name[64]{};
        size_t n = 0;
        for (; base[n] && n + 1 < sizeof(name); ++n)
            name[n] = static_cast<char>(std::tolower(static_cast<unsigned char>(base[n])));
        if (n > 4 && std::strcmp(name + n - 4, ".mdl") == 0)
            name[n - 4] = 0;
        char exact[80]{};
        std::snprintf(exact, sizeof(exact), "%s@%08x", name, static_cast<unsigned>(checksum));
        std::lock_guard<std::mutex> lock(g_Lock);
        CheckFile();
        // VR/hand_frames.txt is for the desktop editor: only written while
        // it has a VR/hand_poses.txt to work on.
        if (g_FramesDirty && g_FileExists)
        {
            const DWORD now = GetTickCount();
            if (now - g_FramesWriteMs > 2000)
            {
                g_FramesWriteMs = now;
                g_FramesDirty = false;
                WriteFrames();
            }
        }
        if (g_Exact != exact)
        {
            g_Name = name;
            g_Exact = exact;
            Resolve();
            bool any = false;
            for (const Offsets& o : g_Cur)
                any = any || o.any;
            any = any || g_CurScale != 1.f || g_CurMag.any;
            for (const CtlOffset& c : g_CurCtl)
                any = any || c.any;
            static std::set<std::string> s_logged;
            if (any && s_logged.insert(g_Exact).second)
                Game::logMsg("Hand pose edits: %s has edits", exact);
        }
    }

    bool Current(int slot, Offsets& out)
    {
        if (slot < 0 || slot >= kSlotCount)
        {
            out = Offsets{};
            return false;
        }
        std::lock_guard<std::mutex> lock(g_Lock);
        out = g_Cur[slot];
        return out.any;
    }

    float ItemScale()
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        return g_CurScale;
    }

    bool CurrentMagPlace(MagPlace& out)
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        out = g_CurMag;
        return out.any;
    }

    bool CurrentCtlOffset(int slot, CtlOffset& out)
    {
        out = CtlOffset{};
        if (slot < 0 || slot >= kSlotCount)
            return false;
        std::lock_guard<std::mutex> lock(g_Lock);
        out = g_CurCtl[slot];
        return out.any;
    }

    void CtlRotation(const CtlOffset& o, float R[3][3])
    {
        // Rz(yaw) * Ry(-pitch) * Rx(roll): RotationRows takes rx ry rz.
        const float deg[3] = { o.turn[2], -o.turn[0], o.turn[1] };
        RotationRows(deg, R);
    }

    bool HandDelta(int slot, const float origin[3], const float f[3], const float r[3], const float u[3],
        float unitsPerCm, float D[12])
    {
        static const float kId[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
        std::memcpy(D, kId, sizeof(kId));
        CtlOffset o;
        if (!CurrentCtlOffset(slot, o))
            return false;
        float Rt[3][3];
        CtlRotation(o, Rt);
        // C's rotation: columns fwd, left, up.
        const float C[3][3] = { { f[0], -r[0], u[0] }, { f[1], -r[1], u[1] }, { f[2], -r[2], u[2] } };
        // inv(T) in the controller frame: rotation Rt^T, translation -Rt^T t.
        float tInv[3];
        for (int i = 0; i < 3; ++i)
            tInv[i] = -(Rt[0][i] * o.move[0] + Rt[1][i] * o.move[1] + Rt[2][i] * o.move[2]) * unitsPerCm;
        float A[3][3];   // C * Rt^T
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                A[i][j] = C[i][0] * Rt[j][0] + C[i][1] * Rt[j][1] + C[i][2] * Rt[j][2];
        for (int i = 0; i < 3; ++i)
        {
            for (int j = 0; j < 3; ++j)   // A * C^T
                D[i * 4 + j] = A[i][0] * C[j][0] + A[i][1] * C[j][1] + A[i][2] * C[j][2];
            // origin + C * tInv - Drot * origin
            D[i * 4 + 3] = origin[i] + C[i][0] * tInv[0] + C[i][1] * tInv[1] + C[i][2] * tInv[2]
                - (D[i * 4 + 0] * origin[0] + D[i * 4 + 1] * origin[1] + D[i * 4 + 2] * origin[2]);
        }
        return true;
    }

    bool HandFrame(const float fingers[15][12], float H[3][3])
    {
        // fwd: wrist (origin) -> middle base; side: pinky base -> index base, square to fwd.
        float f[3] = { fingers[6][3], fingers[6][7], fingers[6][11] };
        float s[3] = { fingers[3][3] - fingers[12][3], fingers[3][7] - fingers[12][7], fingers[3][11] - fingers[12][11] };
        const float fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
        if (fl < 1e-4f)
            return false;
        for (float& v : f)
            v /= fl;
        const float d = s[0] * f[0] + s[1] * f[1] + s[2] * f[2];
        for (int i = 0; i < 3; ++i)
            s[i] -= f[i] * d;
        const float sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
        if (sl < 1e-4f)
            return false;
        for (float& v : s)
            v /= sl;
        const float o[3] = { f[1] * s[2] - f[2] * s[1], f[2] * s[0] - f[0] * s[2], f[0] * s[1] - f[1] * s[0] };
        for (int i = 0; i < 3; ++i)
        {
            H[0][i] = f[i];
            H[1][i] = s[i];
            H[2][i] = o[i];
        }
        return true;
    }

    void NoteControllers(uint32_t family, const char* systemName, bool aimPose)
    {
        static uint32_t s_family = 0xFFFFFFFFu;
        static std::string s_sys;
        static bool s_aim = false;
        const std::string sys = systemName ? systemName : "";
        if (family == s_family && sys == s_sys && aimPose == s_aim)
            return;
        s_family = family;
        s_sys = sys;
        s_aim = aimPose;
        std::string dir[2];
        for (int h = 0; h < 2; ++h)
            bmvr::ctlmodel::FindModelDir(family, sys.c_str(), h, dir[h]);
        char buf[64];
        std::lock_guard<std::mutex> lock(g_Lock);
        for (int h = 0; h < 2; ++h)
        {
            // Left: the glove follows the hand pose (grip origin, aim turn on
            // Touch / Index). Right: the gun follows the aim
            // pose (grip without an aim preference).
            const char* pose = h == 0 ? (aimPose ? "grip_aim" : "grip") : (aimPose ? "aim" : "grip");
            std::snprintf(buf, sizeof(buf), "controller %s %s 0 ", h ? "right" : "left", pose);
            g_CtlLine[h] = dir[h].empty() ? std::string() : buf + dir[h];
        }
        g_FramesDirty = true;
    }

    void NoteHandFrame(int slot, bool right, const float wristAxes[3][3], const float wristOrigin[3], float unit,
        const float ctrlOrigin[3], const float f[3], const float r[3], const float u[3], float unitsPerMeter)
    {
        if (slot < 0 || slot >= kSlotCount || !(unit > 1e-4f) || !(unitsPerMeter > 1.f))
            return;
        Frame fr;
        const float* axes[3] = { f, nullptr, u };
        const float left[3] = { -r[0], -r[1], -r[2] };
        axes[1] = left;
        float a[3][3];
        for (int c = 0; c < 3; ++c)
        {
            const float len = std::sqrt(wristAxes[c][0] * wristAxes[c][0] + wristAxes[c][1] * wristAxes[c][1]
                + wristAxes[c][2] * wristAxes[c][2]);
            if (len < 1e-6f)
                return;
            for (int k = 0; k < 3; ++k)
                a[c][k] = wristAxes[c][k] / len;
        }
        const float d[3] = { ctrlOrigin[0] - wristOrigin[0], ctrlOrigin[1] - wristOrigin[1], ctrlOrigin[2] - wristOrigin[2] };
        for (int k = 0; k < 3; ++k)
        {
            for (int j = 0; j < 3; ++j)
                fr.X[k * 4 + j] = a[k][0] * axes[j][0] + a[k][1] * axes[j][1] + a[k][2] * axes[j][2];
            fr.X[k * 4 + 3] = (a[k][0] * d[0] + a[k][1] * d[1] + a[k][2] * d[2]) / unit;
        }
        fr.perMeter = unitsPerMeter / unit;
        fr.have = true;
        std::lock_guard<std::mutex> lock(g_Lock);
        if (g_Exact.empty())
            return;
        // The hand was drawn moved by this slot's controller offset: record
        // the controller as it is without it (X = X_drawn * inv(T)).
        if (g_CurCtl[slot].any)
        {
            float Rt[3][3];
            CtlRotation(g_CurCtl[slot], Rt);
            const float k = 0.01f * fr.perMeter;   // cm -> model units
            float out[12];
            for (int i = 0; i < 3; ++i)
            {
                for (int j = 0; j < 3; ++j)   // X_R * Rt^T
                    out[i * 4 + j] = fr.X[i * 4 + 0] * Rt[j][0] + fr.X[i * 4 + 1] * Rt[j][1] + fr.X[i * 4 + 2] * Rt[j][2];
                float t = fr.X[i * 4 + 3];
                for (int j = 0; j < 3; ++j)   // + X_R * (-Rt^T t)
                {
                    const float ti = -(Rt[0][j] * g_CurCtl[slot].move[0] + Rt[1][j] * g_CurCtl[slot].move[1]
                        + Rt[2][j] * g_CurCtl[slot].move[2]) * k;
                    t += fr.X[i * 4 + j] * ti;
                }
                out[i * 4 + 3] = t;
            }
            std::memcpy(fr.X, out, sizeof(out));
        }
        if (!g_FramesLoaded)
            LoadFrames();
        auto note = [&](const std::string& key) {
            FrameRec& rec = g_Frames[key][slot];
            rec.right = right;
            if (rec.cand.have && Near(fr, rec.cand, 0.4f, 0.03f))
                ++rec.still;
            else
            {
                rec.cand = fr;
                rec.still = 0;
            }
            // Held still for ~half a second (both eyes draw): keep it if it moved.
            if (rec.still == 45 && (!rec.done.have || !Near(rec.cand, rec.done, 0.8f, 0.05f)))
            {
                rec.done = rec.cand;
                g_FramesDirty = true;
            }
        };
        note(g_Exact);
        // Off-hand clip poses: the glove sits the same way on every weapon of
        // a game, so the editor can show it for weapons not yet held.
        if (!right && slot != kSupport)
            note(bmvr::IsBlueShift() ? "left_glove@bshift" : "left_glove@bms");
    }

    bool Hold(const char* prop, int slot, bool right, float amount, Offsets& joints, MagPlace& place)
    {
        joints = Offsets{};
        place = MagPlace{};
        if (!prop || slot < kHold || slot >= kSlotCount || !(amount > 0.f))
            return false;
        std::string key = Lower(prop);
        if (key.size() > 4 && key.compare(key.size() - 4, 4, ".mdl") == 0)
            key.resize(key.size() - 4);
        std::lock_guard<std::mutex> lock(g_Lock);
        CheckFile();
        auto has = [slot](const Entry& e) { return e.slot[slot].any || (slot == kHold && e.hold.any); };
        auto it = g_File.find(key);
        if ((it == g_File.end() || !has(it->second)) && slot != kHold)
            it = g_File.find(slot == kPoint ? "any_button" : "any_flat");
        if (it == g_File.end() || !has(it->second))
            return false;
        joints = it->second.slot[slot];
        if (slot == kHold)
            place = it->second.hold;
        // The hands mirror through each joint's local y (tools/bake_clip_hand_poses_mdl.py):
        // turns about x and z change sign on the right one.
        const float k = amount < 1.f ? amount : 1.f, m = right ? -k : k;
        for (auto& j : joints.rot)
        {
            j[0] *= m;
            j[1] *= k;
            j[2] *= m;
        }
        return true;
    }

    void PlaceRotation(const MagPlace& m, const float H[3][3], bool mirrored, float R[3][3])
    {
        // R = Rout(spin) * Rfwd(roll) * Rside(tilt), about H's axes.
        const int axis[3] = { 1, 0, 2 };
        const float id[3][3] = { { 1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f } };
        std::memcpy(R, id, sizeof(id));
        for (int s = 0; s < 3; ++s)
        {
            const float a = (mirrored ? -m.turn[s] : m.turn[s]) * 3.14159265f / 180.f;
            const float c = std::cos(a), sn = std::sin(a), t = 1.f - c;
            const float x = H[axis[s]][0], y = H[axis[s]][1], z = H[axis[s]][2];
            const float Q[3][3] = {
                { c + x * x * t, x * y * t - z * sn, x * z * t + y * sn },
                { y * x * t + z * sn, c + y * y * t, y * z * t - x * sn },
                { z * x * t - y * sn, z * y * t + x * sn, c + z * z * t } };
            float out[3][3];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    out[i][j] = Q[i][0] * R[0][j] + Q[i][1] * R[1][j] + Q[i][2] * R[2][j];
            std::memcpy(R, out, sizeof(out));
        }
    }

    int SlotForClipPose(int clipId)
    {
        switch (clipId)
        {
        case ClipHandPose::kMp5Mag:
        case ClipHandPose::kGlockMag:
        case ClipHandPose::kXbowMag:
        case ClipHandPose::k357Loader:
        case ClipHandPose::kShell:
        case ClipHandPose::kRpgRocket:
            return kMag;
        case ClipHandPose::kMp5Bolt:
        case ClipHandPose::kGlockSlide:
            return kBolt;
        case ClipHandPose::kPinHold:
            return kPinHold;
        case ClipHandPose::kPinPulled:
            return kPinPulled;
        default:
            return -1;
        }
    }

    void ApplyChain(const Offsets& o, float* const mats[15])
    {
        if (!o.any)
            return;
        for (int f = 0; f < 5; ++f)
        {
            // carry = new_parent * inv(old_parent); identity for the base joint.
            float carry[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
            bool moved = false;
            for (int s = 0; s < 3; ++s)
            {
                float* m = mats[f * 3 + s];
                if (!m)
                    break;
                const float* deg = o.rot[f * 3 + s];
                const bool turn = deg[0] != 0.f || deg[1] != 0.f || deg[2] != 0.f;
                if (!turn && !moved)
                    continue;
                float old[12];
                std::memcpy(old, m, sizeof(old));
                float cur[12];
                Mul(carry, old, cur);
                if (turn)
                {
                    float R[3][3];
                    RotationRows(deg, R);
                    const float Rm[12] = { R[0][0], R[0][1], R[0][2], 0, R[1][0], R[1][1], R[1][2], 0,
                        R[2][0], R[2][1], R[2][2], 0 };
                    Mul(cur, Rm, cur);
                }
                std::memcpy(m, cur, sizeof(cur));
                float inv[12];
                if (!Invert(old, inv))
                    break;
                Mul(cur, inv, carry);
                moved = true;
            }
        }
    }

    void ApplyRel(const Offsets& o, float rel[15][12])
    {
        float* mats[15];
        for (int j = 0; j < 15; ++j)
            mats[j] = rel[j];
        ApplyChain(o, mats);
    }
}
