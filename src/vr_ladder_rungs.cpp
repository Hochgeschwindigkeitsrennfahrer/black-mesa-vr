// Ladder rungs from the map's static and dynamic ladder props, see vr_ladder_rungs.h.
#include "vr_ladder_rungs.h"
#include "vr_npc_touch.h"
#include "vr_finger_fit.h"
#include "game.h"
#include "bmvr_seh.h"
#include "bmvr_lzma.h"
#include "bmvr_entity_lump.h"
#include "vr_button_models.h"
#include "server_datamap.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <cstdint>
#include <windows.h>
#include <cmath>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    // Rungs of one ladder model in model space: horizontal bars at
    // z = z0 + k * step (k < count), centred on the lateral axis at
    // +-half, at `depth` on the other horizontal axis. Measured from the
    // models' .vvd vertices (2026-11-18, all ladder models placed next to a
    // func_useableladder in the 78 campaign maps). Cage pieces, the curved
    // metalladder002b top and other frames have no rungs of their own (the
    // ladder inside the cage is a metalladder prop).
    // Sewer staples (props_sewer/*rung*) leave the wall, bend down ~4 u and
    // only then run across: z is the cross bar, not the wall entry.
    // A hand-made rung that sags or leans: height and depth 5.4 u to either side of its middle and there
    // (-lateral, middle, +lateral). A straight line through them was up to 0.5 u beside the bar.
    struct BentRung { float z[3], d[3]; };
    constexpr float kBentAt = 5.4f;

    struct RungModel
    {
        const char* name;   // path below models/, lower case
        bool lateralX;      // rungs run along model x (else along y)
        float depth;        // the other horizontal coordinate
        float half;         // half rung length
        float z0, step;
        int count;
        int section;        // its outline (FingerFit::Section), -1 = not measured: one fixed fist
        float size;         // ... and how large
        const float* zs = nullptr;   // uneven rungs: count heights (z0/step unused)
        const BentRung* bent = nullptr;   // count rows (depth/z0/step unused)
    };
    // Gasworks ladders: rung spacing varies 19.4..22.8 along the ladder.
    const float kGasworks128[] = { 22.42f, 42.76f, 62.19f, 82.78f, 103.12f };
    const float kGasworks256[] = { 22.42f, 42.76f, 62.19f, 83.88f, 104.81f, 125.11f, 147.88f, 168.81f, 189.11f,
        210.78f, 231.12f };
    const float kGasworks512[] = { 22.42f, 42.76f, 62.19f, 83.88f, 104.81f, 125.11f, 147.88f, 168.81f, 189.11f,
        211.88f, 232.81f, 253.11f, 275.88f, 296.81f, 317.11f, 339.88f, 360.81f, 381.11f, 403.88f, 424.81f, 445.11f,
        466.78f, 487.12f };
    // Gasworks ladder top piece: two rungs (bm_c1a4e silo ladder; .vvd
    // 2026-12-09, same depth / width as the 128/256/512 pieces).
    const float kGasworksTop64[] = { 18.75f, 39.15f };
    // Rungs measured 2026-12-26 from the .vvd triangles, cut across the bar.
    // Three runs of 20, a wider gap between them.
    const float kSiloPlatform[] = {
        11.52f, 31.52f, 51.52f, 71.52f, 91.52f, 111.52f, 131.52f, 151.52f, 171.52f, 191.52f,
        211.52f, 231.52f, 251.52f, 271.52f, 291.52f, 311.52f, 331.52f, 351.52f, 371.52f, 391.52f,
        414.17f, 434.17f, 454.17f, 474.17f, 494.17f, 514.17f, 534.17f, 554.17f, 574.17f, 594.17f,
        614.17f, 634.17f, 654.17f, 674.17f, 694.17f, 714.17f, 734.17f, 754.17f, 774.17f, 794.17f,
        816.86f, 836.86f, 856.86f, 876.86f, 896.86f, 916.86f, 936.86f, 956.86f, 976.86f, 996.86f,
        1016.86f, 1036.86f, 1056.86f, 1076.86f, 1096.86f, 1116.86f, 1136.86f, 1156.86f, 1176.86f, 1196.86f };
    const float kXenScaffold[] = {
        1.83f, 18.27f, 35.75f, 53.21f, 70.69f, 88.15f, 105.63f, 121.57f };
    const float kXenScaffolding64[] = {
        -9.44f, 1.36f, 12.16f, 22.75f, 33.34f, 44.14f, 54.94f };
    const BentRung kSewerRungs[] = {
        { { -54.27f, -54.40f, -54.41f }, { 7.35f, 7.35f, 7.35f } }, { { -38.64f, -38.88f, -39.03f }, { 7.36f, 7.36f, 7.36f } },
        { { -22.65f, -23.42f, -23.40f }, { 7.04f, 7.36f, 7.39f } }, { { -7.93f, -7.43f, -7.19f }, { 7.36f, 7.36f, 7.36f } },
        { { 8.46f, 8.07f, 8.61f }, { 7.36f, 7.36f, 7.36f } }, { { 24.50f, 24.00f, 24.42f }, { 7.36f, 7.36f, 7.36f } },
        { { 40.67f, 40.73f, 40.73f }, { 7.35f, 7.35f, 7.35f } }, { { 56.92f, 56.80f, 56.82f }, { 7.04f, 6.99f, 6.91f } } };
    const BentRung kSewerRung1[] = { { { -2.20f, -2.59f, -2.05f }, { 8.94f, 8.94f, 8.94f } } };
    const BentRung kSewerRung2[] = { { { -1.60f, -2.37f, -2.35f }, { 8.70f, 9.02f, 9.05f } } };
    const BentRung kHatchRungs[] = {
        { { 3.95f, 3.41f, 3.80f }, { 9.94f, 9.94f, 9.94f } }, { { 19.65f, 19.63f, 20.40f }, { 10.05f, 10.02f, 9.70f } },
        { { 35.95f, 35.41f, 35.80f }, { 9.94f, 9.94f, 9.94f } }, { { 51.95f, 51.41f, 51.80f }, { 9.94f, 9.94f, 9.94f } } };
    const RungModel kModels[] = {
        { "props_c17/metalladder001.mdl", false, 0.1f, 10.5f, 8.09f, 16.f, 8, FingerFit::kRungFlat, 1.f },
        { "props_c17/metalladder002.mdl", false, 8.0f, 10.8f, 8.f, 16.f, 8, FingerFit::kRungRound, 1.f },
        { "props_c17/metalladder003.mdl", false, 8.0f, 10.8f, 8.f, 16.f, 73, FingerFit::kRungRound, 1.f },
        { "props_sewer/ladderrung.mdl", true, 7.4f, 9.4f, -54.6f, 15.88f, 8, FingerFit::kRungRound, 1.f, nullptr, kSewerRungs },
        { "props_sewer/single_rung01.mdl", true, 8.9f, 9.4f, -2.5f, 0.f, 1, FingerFit::kRungRound, 1.f, nullptr, kSewerRung1 },
        { "props_sewer/single_rung02.mdl", true, 8.9f, 9.4f, -2.1f, 0.f, 1, FingerFit::kRungRound, 1.f, nullptr, kSewerRung2 },
        { "props_lambda/pool_ladder_section.mdl", false, 9.8f, 18.f, -14.55f, 14.f, 4, FingerFit::kRungStep, 1.f },
        { "props_lambda/pool_ladder_top.mdl", false, 9.8f, 18.f, -30.55f, 14.f, 3, FingerFit::kRungStep, 1.f },
        { "props_lambda/pool_ladder_bottom.mdl", false, 9.8f, 18.f, 3.45f, 0.f, 1, FingerFit::kRungStep, 1.f },
        { "props_questionableethics/qe_ladder.mdl", false, 1.5f, 12.f, -73.5f, 17.f, 9, FingerFit::kRungRound, 1.f },
        // Hatch ladder (bm_c1a2a): its .vvd has the rungs along x at y -9.9, but
        // its idle pose turns the one bone (func_door_rotating003) +90 deg about
        // z, so drawn they run along the entity's y at x +9.9 (user 2026-12-08:
        // with the .vvd axes the grab spot was a staple leg). Heights = the
        // cross bars after the bend (3.5/19.9/35.6/51.6), as the sewer rungs.
        { "props_office/ladder_hatch.mdl", false, 9.9f, 9.4f, 3.5f, 16.f, 4, FingerFit::kRungRound, 1.f, nullptr, kHatchRungs },
        { "props_silo/c2a2b_ladder_01.mdl", true, 0.f, 16.f, -248.f, 16.f, 31, FingerFit::kRungRound, 1.5f },
        { "props_silo/c2a2b_ladder_02.mdl", true, 0.f, 16.f, -200.f, 16.f, 25, FingerFit::kRungRound, 1.5f },
        { "props_silo/c2a2b_ladder_03.mdl", true, 0.f, 16.f, -216.f, 16.f, 27, FingerFit::kRungRound, 1.5f },
        { "props_silo/silo_platformladder.mdl", true, 0.55f, 16.f, 11.5f, 20.f, 60, FingerFit::kRungRound, 1.45f, kSiloPlatform },
        { "props_xen/c4a1a/scafold_ladder00.mdl", true, 0.f, 18.f, 2.f, 17.1f, 8, FingerFit::kRungRound, 2.08f, kXenScaffold },
        // Hazard Course addon (props_hc) and the gasworks wall ladder it uses.
        { "props_hc/ladders/ladder_256_free.mdl", false, -2.0f, 13.f, 15.5f, 16.f, 16, -1, 1.f },
        { "props_hc/ladders/ladder_128_free.mdl", false, -2.0f, 13.f, 15.5f, 16.f, 8, -1, 1.f },
        { "props_gasworks/gasworks_128_ladder.mdl", false, 10.04f, 15.2f, 0.f, 0.f, 5, FingerFit::kRungChannel, 1.f, kGasworks128 },
        { "props_gasworks/gasworks_256_ladder.mdl", false, 10.04f, 15.2f, 0.f, 0.f, 11, FingerFit::kRungChannel, 1.f, kGasworks256 },
        { "props_gasworks/gasworks_512_ladder.mdl", false, 10.04f, 15.2f, 0.f, 0.f, 23, FingerFit::kRungChannel, 1.f, kGasworks512 },
        { "props_gasworks/gasworks_64_ladder_top.mdl", false, 10.04f, 15.2f, 0.f, 0.f, 2, FingerFit::kRungChannel, 1.f, kGasworksTop64 },
        // metalladder002 pieces (Blue Shift uses them a lot): same rungs,
        // origin in the middle for _64/_96/a, the _nospprt ones without the
        // wall brackets (closer to the origin), _broken only its top three.
        { "props_c17/metalladder002_96.mdl", false, 8.0f, 10.8f, -39.88f, 16.f, 6, FingerFit::kRungRound, 1.f },
        { "props_c17/metalladder002_64.mdl", false, 8.0f, 10.8f, -23.82f, 16.f, 4, FingerFit::kRungRound, 1.f },
        { "props_c17/metalladder002a.mdl", false, 8.0f, 10.8f, -56.f, 16.f, 8, FingerFit::kRungRound, 1.f },
        { "props_c17/metalladder002_nospprt.mdl", false, 8.0f, 10.8f, 8.f, 16.f, 8, FingerFit::kRungRound, 1.f },
        { "props_c17/metalladder002_96_nospprt.mdl", false, 2.1f, 10.8f, -37.7f, 16.f, 6, FingerFit::kRungRound, 1.f },
        { "props_c17/metalladder002_64_nospprt.mdl", false, 2.6f, 10.8f, -23.8f, 16.f, 4, FingerFit::kRungRound, 1.f },
        { "props_c17/metalladder002_broken.mdl", false, 8.0f, 10.8f, 24.f, 16.f, 3, FingerFit::kRungRound, 1.f },
        // Blue Shift Xen ladders.
        { "props_focalpoint/xen_scaffolding_ladder64.mdl", true, -1.0f, 11.8f, -9.4f, 10.8f, 7, FingerFit::kRungRound, 1.8f, kXenScaffolding64 },
        { "props_focalpoint/xen_scaffolding_ladder128.mdl", true, -1.0f, 11.8f, 12.0f, 10.8f, 11, FingerFit::kRungRound, 1.8f },
        { "props_blueshift/bs_xen/bs_xen_survey_emergencyladder_frame.mdl", false, 0.f, 14.8f, -56.67f, 16.f, 8, FingerFit::kRungTread, 1.f },
        { "props_blueshift/bs_xen/bs_xen_survey_emergencyladder_frame2.mdl", false, 0.f, 14.8f, 7.33f, 16.f, 4, FingerFit::kRungTread, 1.f },
    };

    constexpr int kModelCount = static_cast<int>(sizeof(kModels) / sizeof(kModels[0]));

    // kModels index of a model path ("models/props_c17/metalladder001.mdl",
    // any case, either slash), -1 if it is no known ladder model.
    int LadderModelOf(const char* path, size_t len)
    {
        char name[160];
        if (!path || len == 0 || len >= sizeof(name))
            return -1;
        for (size_t i = 0; i < len; ++i)
        {
            const char c = path[i];
            name[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : (c == '\\' ? '/' : c);
        }
        name[len] = 0;
        const char* rel = std::strncmp(name, "models/", 7) == 0 ? name + 7 : name;
        for (int m = 0; m < kModelCount; ++m)
            if (std::strcmp(rel, kModels[m].name) == 0)
                return m;
        return -1;
    }

    // A placement: model x -> f, y -> l (left), z -> u, at o.
    struct Frame
    {
        Vector o, f, l, u;
        static Frame FromAngles(const Vector& origin, const QAngle& ang)
        {
            Frame fr;
            Vector r{};
            QAngle::AngleVectors(ang, &fr.f, &r, &fr.u);
            fr.l = r * -1.f;
            fr.o = origin;
            return fr;
        }
        Vector Point(const Vector& p) const { return o + f * p.x + l * p.y + u * p.z; }
        Vector Dir(const Vector& d) const { return f * d.x + l * d.y + u * d.z; }
        // This frame's child placed at local (its frame relative to this one).
        Frame Child(const Frame& local) const
        {
            Frame c;
            c.o = Point(local.o);
            c.f = Dir(local.f);
            c.l = Dir(local.l);
            c.u = Dir(local.u);
            return c;
        }
    };

    // The rungs of one ladder prop (kModels[mi]) placed at fr.
    void AppendRungs(int mi, const Frame& fr, std::vector<bmvr::ladders::Rung>& rungs)
    {
        const RungModel& m = kModels[mi];
        auto model = [&m](float along, float depth, float z) { return m.lateralX ? Vector(along, depth, z) : Vector(depth, along, z); };
        for (int k = 0; k < m.count; ++k)
        {
            const float z = m.zs ? m.zs[k] : m.z0 + m.step * k;
            bmvr::ladders::Rung rung;
            rung.model = mi;
            rung.out = fr.Dir(model(0.f, 1.f, 0.f));
            if (m.bent)
            {
                const BentRung& r = m.bent[k];
                const Vector l = model(-kBentAt, r.d[0], r.z[0]), h = model(kBentAt, r.d[2], r.z[2]);
                const Vector c = (l + h) * 0.5f, end = (h - l) * (0.5f * m.half / kBentAt);
                rung.a = fr.Point(c - end);
                rung.b = fr.Point(c + end);
                rung.bow = fr.Dir(model(0.f, r.d[1], r.z[1]) - c);
            }
            else
            {
                rung.a = fr.Point(model(-m.half, m.depth, z));
                rung.b = fr.Point(model(m.half, m.depth, z));
            }
            rungs.push_back(rung);
        }
    }

    // IBaseFileSystem (VBaseFileSystem011), first six entries; none of them
    // is overloaded, so the vtable order is the declaration order.
    struct IBaseFileSystemMin
    {
        virtual int Read(void* out, int size, void* file) = 0;
        virtual int Write(const void* in, int size, void* file) = 0;
        virtual void* Open(const char* name, const char* options, const char* pathId) = 0;
        virtual void Close(void* file) = 0;
        virtual void Seek(void* file, int pos, int seekType) = 0;
        virtual unsigned int Tell(void* file) = 0;
    };

    IBaseFileSystemMin* FileSystem()
    {
        static IBaseFileSystemMin* s_fs = nullptr;
        static bool s_tried = false;
        if (s_tried)
            return s_fs;
        s_tried = true;
        HMODULE mod = GetModuleHandleA("filesystem_stdio.dll");
        using tCreateInterface = void*(__cdecl*)(const char*, int*);
        auto create = mod ? reinterpret_cast<tCreateInterface>(GetProcAddress(mod, "CreateInterface")) : nullptr;
        int rc = 0;
        s_fs = create ? static_cast<IBaseFileSystemMin*>(create("VBaseFileSystem011", &rc)) : nullptr;
        Game::logMsg("Ladder rungs: file system %s", s_fs ? "VBaseFileSystem011 ok" : "missing (no rung snapping)");
        return s_fs;
    }

    bool ReadAt(IBaseFileSystemMin* fs, void* f, int pos, void* out, int size)
    {
        fs->Seek(f, pos, 0);   // FILESYSTEM_SEEK_HEAD
        return fs->Read(out, size, f) == size;
    }

    // Reads the static prop lump of maps/<map>.bsp. Guarded: a file system
    // interface that does not match this layout must not take the game down.
    // The guarded file part: a plain lump into `lump`, or an LZMA one (its
    // Valve header + stream) into `packed` with compressed = true.
    bool ReadStaticPropsFile(const char* map, std::vector<char>& lump, int& lumpVersion, std::vector<char>& packed,
        bool& compressed)
    {
        BMVR_SEH_SAVE_REGS();
        IBaseFileSystemMin* fs = FileSystem();
        if (!fs)
            return false;
        char path[160];
        sprintf_s(path, "maps/%s.bsp", map);
        bool ok = false;
        compressed = false;
        void* f = nullptr;
        BMVR_TRY
        {
            f = fs->Open(path, "rb", "GAME");
            if (f)
            {
                int header[2 + 64 * 4]{};
                if (ReadAt(fs, f, 0, header, sizeof(header)) && header[0] == 0x50534256)   // "VBSP"
                {
                    const int gameOfs = header[2 + 35 * 4];
                    int count = 0;
                    if (gameOfs > 0 && ReadAt(fs, f, gameOfs, &count, 4) && count > 0 && count < 64)
                    {
                        struct GameLump { int id; unsigned short flags, version; int ofs, len; };
                        GameLump gl[64]{};
                        if (ReadAt(fs, f, gameOfs + 4, gl, count * static_cast<int>(sizeof(GameLump))))
                        {
                            for (int i = 0; i < count; ++i)
                            {
                                if (gl[i].id != 0x73707270)   // 'sprp'
                                    continue;
                                if (gl[i].len <= 12 || gl[i].len > (64 << 20))
                                {
                                    Game::logMsg("Ladder rungs: %s static props odd (flags %d len %d)",
                                        map, gl[i].flags, gl[i].len);
                                    break;
                                }
                                lumpVersion = gl[i].version;
                                if (gl[i].flags & 1)
                                {
                                    // LZMA (all Blue Shift maps): len is the plain size,
                                    // the packed size is in Valve's LZMA header.
                                    char head[bmvr::lzma::kValveHeaderSize];
                                    unsigned int actual = 0, packedLen = 0;
                                    if (ReadAt(fs, f, gl[i].ofs, head, sizeof(head))
                                        && bmvr::lzma::ValveHeader(head, sizeof(head), actual, packedLen)
                                        && packedLen > 0 && packedLen < (64u << 20))
                                    {
                                        packed.resize(sizeof(head) + packedLen);
                                        compressed = ReadAt(fs, f, gl[i].ofs, packed.data(), static_cast<int>(packed.size()));
                                    }
                                    if (!compressed)
                                        Game::logMsg("Ladder rungs: %s static props: LZMA header not read", map);
                                    break;
                                }
                                lump.resize(gl[i].len);
                                ok = ReadAt(fs, f, gl[i].ofs, lump.data(), gl[i].len);
                                break;
                            }
                        }
                    }
                }
                fs->Close(f);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            Game::logMsg("Ladder rungs: reading %s faulted (file system layout?)", path);
            compressed = false;
            return false;
        }
        return ok || compressed;
    }

    bool ReadStaticProps(const char* map, std::vector<char>& lump, int& lumpVersion)
    {
        std::vector<char> packed;
        bool compressed = false;
        bool ok = ReadStaticPropsFile(map, lump, lumpVersion, packed, compressed);
        if (ok && compressed)
        {
            ok = bmvr::lzma::DecodeValve(packed.data(), packed.size(), lump, 64u << 20);
            Game::logMsg("Ladder rungs: %s static props LZMA %u -> %u bytes%s", map,
                static_cast<unsigned>(packed.size()), static_cast<unsigned>(lump.size()), ok ? "" : " (decode failed)");
        }
        return ok;
    }

    template <typename T> bool Get(const std::vector<char>& d, size_t at, T& v)
    {
        if (at + sizeof(T) > d.size())
            return false;
        std::memcpy(static_cast<void*>(&v), d.data() + at, sizeof(T));
        return true;
    }

    struct Cache
    {
        std::string map;
        std::vector<bmvr::ladders::Rung> rungs;
        // Rungs [0, fixedCount) never move (static props, unparented entity
        // props); the rest are rebuilt by RefreshMovingRungs.
        size_t fixedCount = 0;
        // Ladder models of the map's props that move with a parent (a hatch
        // ladder on its rotating hatch), and their server entities once found.
        std::vector<int> movingModels;
        int movingListed = 0;
        bool movingScanned = false;
        struct Moving { int index; int model; Vector origin; Vector forward; };
        std::vector<Moving> moving;
    };
    Cache& TheCache()
    {
        static Cache c;
        return c;
    }

    // Lump indices of the static props with misplaced collision (see
    // bmvr::staticprops). Written at map load, read by the hand / gun traces.
    constexpr int kMisplacedMax = 128;   // 124 gun racks in all maps together
    std::atomic<int> g_Misplaced[kMisplacedMax]{};
    std::atomic<int> g_MisplacedCount{ 0 };

    // gunrack.mdl: 16 x 32 x 48, open at the front (+x). Its back, sides, top and bottom by its mesh. Not the shelf:
    // that one is notched for the guns.
    struct Rack { int prop; Vector at; NpcTouch::Box walls[5]; };
    constexpr float kRackWalls[5][6] = {   // mins, maxs
        { -8.f, -16.f, -24.f, -7.6f, 16.f, 24.f }, { -8.f, 14.9f, -24.f, 8.f, 16.f, 24.f }, { -8.f, -16.f, -24.f, 8.f, -14.9f, 24.f },
        { -8.f, -16.f, 22.9f, 8.f, 16.f, 24.f }, { -8.f, -16.f, -24.f, 8.f, 16.f, -22.9f } };
    constexpr float kRackRound = 30.f;       // from its middle to a corner
    std::mutex g_RackLock;
    std::vector<Rack> g_Racks;
    std::atomic<int> g_RackCount{ 0 };

    Rack RackAt(int prop, const Frame& fr)
    {
        Rack r{ prop, fr.o, {} };
        for (int i = 0; i < 5; ++i)
        {
            const float* w = kRackWalls[i];
            r.walls[i].c = fr.Point(Vector(w[0] + w[3], w[1] + w[4], w[2] + w[5]) * 0.5f);
            r.walls[i].ax[0] = fr.f;
            r.walls[i].ax[1] = fr.l;
            r.walls[i].ax[2] = fr.u;
            for (int k = 0; k < 3; ++k)
                r.walls[i].h[k] = (w[k + 3] - w[k]) * 0.5f;
        }
        return r;
    }

    // Static props with a button model (bmvr::staticprops::ButtonProps):
    // written at map load, read by the server's button scan.
    std::mutex g_ButtonPropsLock;
    std::vector<bmvr::staticprops::ButtonProp> g_ButtonProps;
    std::vector<bmvr::staticprops::LeverProp> g_LeverProps;   // same lock

    std::vector<int> g_SolidLookingGrates;   // lump indices, ascending; same lock

    // All 9 of the game's models with grate contents were checked (2026-12-23): the others are chain link
    // (metalfence01*, concfence01a_*) and a see-through Xen vein.
    std::string LowerPath(const char* path, size_t len)
    {
        std::string n(path, len);
        for (char& ch : n)
            ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
        return n;
    }

    bool IsSolidLookingGrateModel(const char* path, size_t len)
    {
        const std::string n = LowerPath(path, len);
        return n.find("concfence01b_") != std::string::npos || n.find("interloper/vein_holder_lg.mdl") != std::string::npos;
    }

    // The path in lower case when the file name has "lever" (or a small door's name) in it, else empty.
    std::string LeverModelPath(const char* path, size_t len)
    {
        const std::string n = LowerPath(path, len);
        const size_t slash = n.find_last_of("/\\");
        for (const char* word : { "lever", "locker_cluster", "locker_door", "lockerdoor", "frig_door", "stall_door", "door_locked_01", "bs_gen_doorframe_locked" })
            if (n.find(word, slash == std::string::npos ? 0 : slash) != std::string::npos)
                return n;
        return {};
    }

    constexpr char kRackModel[] = "props_blackmesa/gunrack.mdl";

    bool IsMisplacedModel(const char* path, size_t len)
    {
        const std::string n = LowerPath(path, len);
        for (const char* model : { "faf_lever_cover.mdl", "faf_lever_handle.mdl", kRackModel })
            if (n.find(model) != std::string::npos)
                return true;
        return false;
    }

    void Load(const char* map, std::vector<bmvr::ladders::Rung>& rungs)
    {
        rungs.clear();
        g_MisplacedCount.store(0, std::memory_order_release);
        std::vector<bmvr::staticprops::ButtonProp> buttonProps;
        std::vector<bmvr::staticprops::LeverProp> leverProps;
        std::vector<int> solidGrates;
        std::vector<Rack> racks;
        struct Publish   // every return below: the map's button and lever props (or none)
        {
            std::vector<bmvr::staticprops::ButtonProp>& v;
            std::vector<bmvr::staticprops::LeverProp>& l;
            std::vector<int>& g;
            std::vector<Rack>& r;
            ~Publish()
            {
                {
                    std::lock_guard<std::mutex> lock(g_RackLock);
                    g_Racks.swap(r);
                    g_RackCount.store(static_cast<int>(g_Racks.size()), std::memory_order_release);
                }
                std::lock_guard<std::mutex> lock(g_ButtonPropsLock);
                g_ButtonProps.swap(v);
                g_LeverProps.swap(l);
                g_SolidLookingGrates.swap(g);
            }
        } publish{ buttonProps, leverProps, solidGrates, racks };
        std::vector<char> d;
        int version = 0;
        if (!ReadStaticProps(map, d, version))
        {
            Game::logMsg("Ladder rungs: %s: no static prop lump read", map);
            return;
        }
        size_t p = 0;
        int nDict = 0;
        if (!Get(d, p, nDict) || nDict < 0 || nDict > 8192)
            return;
        p += 4;
        // Which dictionary entries are ladder models.
        std::vector<int> modelOf(nDict, -1);
        std::vector<char> misplaced(nDict, 0);
        std::vector<char> isRack(nDict, 0);
        std::vector<char> solidGrate(nDict, 0);
        std::vector<int> buttonOf(nDict, -1);
        std::vector<std::string> leverOf(nDict);
        for (int i = 0; i < nDict; ++i)
        {
            if (p + 128 > d.size())
                return;
            const char* name = d.data() + p;
            modelOf[i] = LadderModelOf(name, strnlen(name, 128));
            misplaced[i] = IsMisplacedModel(name, strnlen(name, 128));
            isRack[i] = misplaced[i] && LowerPath(name, strnlen(name, 128)).find(kRackModel) != std::string::npos;
            solidGrate[i] = IsSolidLookingGrateModel(name, strnlen(name, 128));
            buttonOf[i] = bmvr::buttonmodels::Of(name, strnlen(name, 128));
            leverOf[i] = LeverModelPath(name, strnlen(name, 128));
            p += 128;
        }
        int nLeaf = 0;
        if (!Get(d, p, nLeaf) || nLeaf < 0)
            return;
        p += 4 + 2 * static_cast<size_t>(nLeaf);
        int nProps = 0;
        if (!Get(d, p, nProps) || nProps <= 0)
            return;
        p += 4;
        const size_t rec = (d.size() - p) / static_cast<size_t>(nProps);
        if (rec < 26)
        {
            Game::logMsg("Ladder rungs: %s static prop records too small (%u bytes, lump v%d)",
                map, static_cast<unsigned>(rec), version);
            return;
        }
        int ladderProps = 0, misplacedProps = 0;
        for (int i = 0; i < nProps; ++i)
        {
            const size_t o = p + rec * i;
            Vector origin{};
            QAngle ang{};
            unsigned short type = 0;
            if (!Get(d, o, origin) || !Get(d, o + 12, ang) || !Get(d, o + 24, type))
                break;
            if (type < misplaced.size() && misplaced[type] && misplacedProps < kMisplacedMax)
            {
                g_Misplaced[misplacedProps++].store(i, std::memory_order_relaxed);
                if (isRack[type])
                    racks.push_back(RackAt(i, Frame::FromAngles(origin, ang)));
            }
            if (type < solidGrate.size() && solidGrate[type])
                solidGrates.push_back(i);
            if (type < buttonOf.size() && buttonOf[type] >= 0)
                buttonProps.push_back(bmvr::staticprops::ButtonProp{ buttonOf[type], origin, ang });
            if (type < leverOf.size() && !leverOf[type].empty())
                leverProps.push_back(bmvr::staticprops::LeverProp{ leverOf[type], origin, ang });
            if (type >= modelOf.size() || modelOf[type] < 0)
                continue;
            AppendRungs(modelOf[type], Frame::FromAngles(origin, ang), rungs);
            ++ladderProps;
        }
        Game::logMsg("Ladder rungs: %s: %d ladder props, %d rungs (lump v%d, %u-byte props)",
            map, ladderProps, static_cast<int>(rungs.size()), version, static_cast<unsigned>(rec));
        g_MisplacedCount.store(misplacedProps, std::memory_order_release);
        if (!buttonProps.empty())
            Game::logMsg("Static props: %s: %d with a button model (finger press zones)", map, static_cast<int>(buttonProps.size()));
        if (!solidGrates.empty())
            Game::logMsg("Static props: %s: %d solid-looking prop(s) that let shots through (the aim marker stops on them)",
                map, static_cast<int>(solidGrates.size()));
        if (misplacedProps)
            Game::logMsg("Static props: %s: hands and gun pass %d lever cabinet part(s) / gun rack(s) with wrong collision (first: prop %d)",
                map, misplacedProps, g_Misplaced[0].load(std::memory_order_relaxed));
    }

    void StartMap(Cache& c, const char* map)
    {
        c.map = map;
        Load(map, c.rungs);
        c.fixedCount = c.rungs.size();
        c.movingModels.clear();
        c.movingListed = 0;
        c.movingScanned = false;
        c.moving.clear();
    }

    // Server entity reads for the moving ladder props (single player: the
    // server is in this process). Fields by name from the entity's datamap,
    // as the valves do; a missing field = that prop keeps no rungs.
    constexpr int kFieldModelName = 18;
    using ServerDataMap::kFieldEHandle;
    constexpr int kFieldCharacter = 8;
    using ServerDataMap::kFieldVector;

    struct PropFields
    {
        const void* map = nullptr;
        int model = -1, parent = -1, localOrigin = -1, localAngles = -1, attachment = -1, moveType = -1;
    };

    // Field offsets of a datamap, cached for the last few classes.
    const PropFields& FieldsOf(const void* map)
    {
        static PropFields s_cache[8];
        static int s_next = 0;
        for (const PropFields& f : s_cache)
            if (f.map == map)
                return f;
        PropFields& f = s_cache[s_next];
        s_next = (s_next + 1) % 8;
        f.map = map;
        f.model = ServerDataMap::FindField(map, "m_ModelName", kFieldModelName);
        f.parent = ServerDataMap::FindField(map, "m_hMoveParent", kFieldEHandle);
        // Local to the move parent. Not m_vecAbsOrigin / m_angAbsRotation:
        // a child's abs pose is only recomputed when something asks for it,
        // and the bm_c1a2a hatch ladder still read its map pose with the
        // hatch open (2026-12-08, rungs 90 deg off).
        f.localOrigin = ServerDataMap::FindField(map, "m_vecOrigin", kFieldVector);
        f.localAngles = ServerDataMap::FindField(map, "m_angRotation", kFieldVector);
        f.attachment = ServerDataMap::FindField(map, "m_iParentAttachment", kFieldCharacter);
        f.moveType = ServerDataMap::FindField(map, "m_MoveType", kFieldCharacter);
        return f;
    }

    bool ReadRaw(const void* ent, int off, void* out, size_t n)
    {
        if (!ent || off <= 0)
            return false;
        bool ok = true;
        BMVR_TRY { std::memcpy(out, static_cast<const char*>(ent) + off, n); }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // The entity's model path (string_t = pooled char*) into out.
    bool ReadModelName(const void* ent, int off, char* out, size_t outSize)
    {
        const char* name = nullptr;
        if (!ReadRaw(ent, off, &name, sizeof(name)) || !name)
            return false;
        bool ok = true;
        BMVR_TRY { strncpy_s(out, outSize, name, _TRUNCATE); }
        __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
        return ok;
    }

    // kModels index of a server entity that is a ladder prop with a move
    // parent or physics (prop_physics*, can be knocked loose) and one of the
    // wanted models; -1 otherwise.
    int MovingLadderModel(void* ent, const std::vector<int>& wanted)
    {
        const void* map = ent ? ServerDataMap::DataMapOf(ent) : nullptr;
        if (!map)
            return -1;
        const PropFields& f = FieldsOf(map);
        uint32_t parent = 0xFFFFFFFFu;
        char name[160];
        constexpr char kMoveTypeVPhysics = 6;
        char moveType = 0;
        const bool physics = ReadRaw(ent, f.moveType, &moveType, 1) && moveType == kMoveTypeVPhysics;
        if (f.model <= 0 || !ReadRaw(ent, f.parent, &parent, 4) || (parent == 0xFFFFFFFFu && !physics)
            || !ReadModelName(ent, f.model, name, sizeof(name)))
            return -1;
        const int mi = LadderModelOf(name, std::strlen(name));
        for (int w : wanted)
            if (w == mi)
                return mi;
        return -1;
    }

    // World placement of a server entity from its local pose and its move
    // parents' local poses (up to the root, whose local pose is its world
    // pose). False when a link is unreadable or a parent holds it by an
    // attachment (bone pose not known here).
    bool ComposePose(Game* game, void* ent, Frame& out, int& depth)
    {
        Frame chain[8];
        depth = 0;
        while (ent && depth < 8)
        {
            const void* map = ServerDataMap::DataMapOf(ent);
            if (!map)
                return false;
            const PropFields& f = FieldsOf(map);
            Vector o{};
            float a[3]{};
            if (!ReadRaw(ent, f.localOrigin, &o, 12) || !ReadRaw(ent, f.localAngles, a, 12))
                return false;
            char attachment = 0;
            if (ReadRaw(ent, f.attachment, &attachment, 1) && attachment > 0)
                return false;
            chain[depth++] = Frame::FromAngles(o, QAngle(a[0], a[1], a[2]));
            uint32_t parent = 0xFFFFFFFFu;
            if (!ReadRaw(ent, f.parent, &parent, 4) || parent == 0xFFFFFFFFu || parent == 0)
                break;
            ent = game->ServerEntityByIndex(static_cast<int>(parent & Offsets::kEHandleEntryMask));
            if (!ent)
                return false;
        }
        if (depth == 0 || depth == 8)
            return false;
        out = chain[depth - 1];
        for (int k = depth - 2; k >= 0; --k)
            out = out.Child(chain[k]);
        return true;
    }
}

namespace bmvr::staticprops
{
    bool HasMisplaced()
    {
        return g_MisplacedCount.load(std::memory_order_acquire) > 0;
    }

    void ButtonProps(std::vector<ButtonProp>& out)
    {
        std::lock_guard<std::mutex> lock(g_ButtonPropsLock);
        out = g_ButtonProps;
    }

    void LeverProps(std::vector<LeverProp>& out)
    {
        std::lock_guard<std::mutex> lock(g_ButtonPropsLock);
        out = g_LeverProps;
    }

    bool IsSolidLookingGrate(int index)
    {
        std::lock_guard<std::mutex> lock(g_ButtonPropsLock);
        return std::binary_search(g_SolidLookingGrates.begin(), g_SolidLookingGrates.end(), index);
    }

    int IndexOf(const void* handleEntity)
    {
        if (!handleEntity)
            return -1;
        // IHandleEntity::GetRefEHandle (vtable slot 2) returns a reference to
        // the handle. A static prop's is 0x40000000 | its index in the map's
        // lump (engine.dll CStaticProp::Init, CStaticPropMgr::IsStaticProp).
        using tGetRefEHandle = const unsigned int*(__thiscall*)(const void*);
        const auto vtbl = *static_cast<void* const* const*>(handleEntity);
        const unsigned int* handle = reinterpret_cast<tGetRefEHandle>(vtbl[2])(handleEntity);
        return handle && (*handle & 0xFFFFE000u) == 0x40000000u ? static_cast<int>(*handle & 0x1FFFu) : -1;
    }

    void ClipToRacks(const Ray_t& ray, CGameTrace& tr, const void* world)
    {
        if (!world || tr.startsolid || !g_RackCount.load(std::memory_order_acquire))
            return;
        const Vector mid = ray.m_Start + ray.m_Delta * 0.5f;
        const float reach = kRackRound + ray.m_Delta.Length() * 0.5f + ray.m_Extents.Length();
        std::lock_guard<std::mutex> lock(g_RackLock);
        for (const Rack& r : g_Racks)
        {
            if ((r.at - mid).LengthSqr() > reach * reach)
                continue;
            for (const NpcTouch::Box& wall : r.walls)
                if (NpcTouch::ClipToBox(wall, ray, tr, world, r.prop) && tr.startsolid)
                    return;
        }
    }

    bool IsMisplaced(const void* handleEntity)
    {
        const int n = g_MisplacedCount.load(std::memory_order_acquire);
        const int index = n > 0 ? IndexOf(handleEntity) : -1;
        if (index < 0)
            return false;
        for (int i = 0; i < n; ++i)
            if (g_Misplaced[i].load(std::memory_order_relaxed) == index)
            {
                static std::atomic<int> s_logged{ -1 };
                if (s_logged.exchange(index) != index)
                    Game::logMsg("Static props: hand / gun passes lever cabinet part or gun rack, prop %d", index);
                return true;
            }
        return false;
    }
}

namespace bmvr::ladders
{
    int MapRungs(const char* map, const Rung** out)
    {
        Cache& c = TheCache();
        if (!map || !map[0])
        {
            *out = nullptr;
            return 0;
        }
        if (c.map != map)
            StartMap(c, map);
        *out = c.rungs.empty() ? nullptr : c.rungs.data();
        return static_cast<int>(c.rungs.size());
    }

    bool ServerWorldPose(Game* game, void* ent, Vector& origin, Vector& fwd, Vector& right, Vector& up, int* depth)
    {
        Frame fr;
        int d = 0;
        if (!game || !ent || !ComposePose(game, ent, fr, d))
            return false;
        origin = fr.o;
        fwd = fr.f;
        right = fr.l * -1.f;
        up = fr.u;
        if (depth)
            *depth = d;
        return true;
    }

    void AddMapEntities(const char* map, const std::string& lump)
    {
        if (!map || !map[0])
            return;
        Cache& c = TheCache();
        StartMap(c, map);   // a reload of the same map: its entities are new
        int fixedProps = 0, orphans = 0;
        const size_t before = c.rungs.size();
        // A parentname that names no entity (bm_c1a2b's lower hatch rungs:
        // "ceiling_hatch" does not exist): the game leaves the prop where
        // the lump puts it, with no move parent, so its rungs are fixed.
        std::vector<std::string> names;
        bmvr::entlump::ForEachEntity(lump.data(), lump.size(), [&](const bmvr::entlump::Key* keys, int count) {
            for (int i = 0; i < count; ++i)
                if (bmvr::entlump::KeyIs(keys[i], "targetname") && keys[i].valueLen > 0)
                {
                    std::string n = bmvr::entlump::Value(keys[i]);
                    for (char& ch : n)
                        ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
                    names.push_back(std::move(n));
                }
        });
        std::sort(names.begin(), names.end());
        auto parentExists = [&](const bmvr::entlump::Key& k) {
            std::string n = bmvr::entlump::Value(k);
            if (n.empty() || n[0] == '!' || n.find('*') != std::string::npos)
                return true;   // !player / wildcards: resolved at run time
            const size_t comma = n.find(',');   // "name,attachment"
            if (comma != std::string::npos)
                n.resize(comma);
            for (char& ch : n)
                ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
            return std::binary_search(names.begin(), names.end(), n);
        };
        bmvr::entlump::ForEachEntity(lump.data(), lump.size(), [&](const bmvr::entlump::Key* keys, int count) {
            const bmvr::entlump::Key* cls = nullptr;
            const bmvr::entlump::Key* model = nullptr;
            const bmvr::entlump::Key* origin = nullptr;
            const bmvr::entlump::Key* angles = nullptr;
            const bmvr::entlump::Key* parent = nullptr;
            for (int i = 0; i < count; ++i)
            {
                const bmvr::entlump::Key& k = keys[i];
                if (bmvr::entlump::KeyIs(k, "classname"))
                    cls = &k;
                else if (bmvr::entlump::KeyIs(k, "model"))
                    model = &k;
                else if (bmvr::entlump::KeyIs(k, "origin"))
                    origin = &k;
                else if (bmvr::entlump::KeyIs(k, "angles"))
                    angles = &k;
                else if (bmvr::entlump::KeyIs(k, "parentname"))
                    parent = &k;
            }
            // prop_dynamic, prop_dynamic_override, ... (static props come
            // from the static prop lump). prop_physics(_override) ladders
            // (bm_c1a2c elevator shaft: the scene knocks them loose) are
            // read live like parented ones.
            const bool dynamicProp = cls && cls->valueLen >= 12 && _strnicmp(cls->value, "prop_dynamic", 12) == 0;
            const bool physicsProp = cls && cls->valueLen >= 12 && _strnicmp(cls->value, "prop_physics", 12) == 0;
            if (!model || (!dynamicProp && !physicsProp))
                return;
            const int mi = LadderModelOf(model->value, model->valueLen);
            if (mi < 0)
                return;
            const bool parented = parent && parent->valueLen > 0 && parentExists(*parent);
            if (parent && parent->valueLen > 0 && !parented)
                ++orphans;
            if (parented || physicsProp)
            {
                // Its lump pose is the parent's start (a closed hatch) or a
                // physics prop that may have fallen: the live pose is read
                // when a hand reaches a ladder.
                ++c.movingListed;
                if (std::find(c.movingModels.begin(), c.movingModels.end(), mi) == c.movingModels.end())
                    c.movingModels.push_back(mi);
                return;
            }
            Vector o{};
            float a[3]{};
            const std::string os = origin ? bmvr::entlump::Value(*origin) : std::string();
            const std::string as = angles ? bmvr::entlump::Value(*angles) : std::string();
            if (sscanf_s(os.c_str(), "%f %f %f", &o.x, &o.y, &o.z) != 3)
                return;
            if (!as.empty() && sscanf_s(as.c_str(), "%f %f %f", &a[0], &a[1], &a[2]) != 3)
                a[0] = a[1] = a[2] = 0.f;
            AppendRungs(mi, Frame::FromAngles(o, QAngle(a[0], a[1], a[2])), c.rungs);
            ++fixedProps;
        });
        c.fixedCount = c.rungs.size();
        if (fixedProps > 0 || c.movingListed > 0)
            Game::logMsg("Ladder rungs: %s entity props: %d fixed (%d rungs; %d with a parent name no entity has), %d moving (parent or physics prop)", map,
                fixedProps, static_cast<int>(c.rungs.size() - before), orphans, c.movingListed);
    }

    void RefreshMovingRungs(Game* game, const char* map)
    {
        Cache& c = TheCache();
        if (!game || !map || c.map != map || c.movingModels.empty())
            return;
        // Entities found earlier still the same props? (indexes hold for a
        // map session; LevelInit starts over.)
        bool rescan = !c.movingScanned;
        for (const Cache::Moving& m : c.moving)
            if (MovingLadderModel(game->ServerEntityByIndex(m.index), c.movingModels) != m.model)
                rescan = true;
        if (rescan)
        {
            c.moving.clear();
            for (int i = 1; i < kMaxEdicts; ++i)
            {
                void* ent = game->ServerEntityByIndex(i);
                const int mi = ent ? MovingLadderModel(ent, c.movingModels) : -1;
                if (mi >= 0)
                    c.moving.push_back(Cache::Moving{ i, mi, Vector{}, Vector{} });
            }
            Game::logMsg("Ladder rungs: %s: %d of %d moving ladder props found on the server%s", map,
                static_cast<int>(c.moving.size()), c.movingListed, c.movingScanned ? " (rescan)" : "");
            c.movingScanned = true;
        }
        c.rungs.resize(c.fixedCount);
        for (Cache::Moving& m : c.moving)
        {
            Frame fr;
            int depth = 0;
            if (!ComposePose(game, game->ServerEntityByIndex(m.index), fr, depth))
            {
                static int s_failLog;
                if (s_failLog++ < 5)
                    Game::logMsg("Ladder rungs: moving prop %d (%s): pose not readable (no rungs)", m.index,
                        kModels[m.model].name);
                continue;
            }
            AppendRungs(m.model, fr, c.rungs);
            if ((fr.o - m.origin).LengthSqr() > 1.f || (fr.f - m.forward).LengthSqr() > 0.0003f)
                Game::logMsg("Ladder rungs: moving prop %d (%s) at (%.0f,%.0f,%.0f) forward (%.2f,%.2f,%.2f) up (%.2f,%.2f,%.2f), %d parent link%s",
                    m.index, kModels[m.model].name, fr.o.x, fr.o.y, fr.o.z, fr.f.x, fr.f.y, fr.f.z, fr.u.x, fr.u.y,
                    fr.u.z, depth - 1, depth == 2 ? "" : "s");
            m.origin = fr.o;
            m.forward = fr.f;
        }
    }

    const char* ModelName(int model)
    {
        if (model < 0 || model >= static_cast<int>(sizeof(kModels) / sizeof(kModels[0])))
            return nullptr;
        return kModels[model].name;
    }

    bool NearestRung(const char* map, const Vector& p, float maxDist, Vector& onRung, float* dist, Vector* axis,
        const Rung** which)
    {
        const Rung* rungs = nullptr;
        const int n = MapRungs(map, &rungs);
        float best = maxDist * maxDist;
        bool found = false;
        for (int i = 0; i < n; ++i)
        {
            const Vector ab = rungs[i].b - rungs[i].a;
            const float len2 = ab.LengthSqr();
            if (len2 < 1.f)
                continue;
            // Keep a hand's half width off the rails.
            const float len = sqrtf(len2);
            const float margin = len > 12.f ? 4.f / len : 0.f;
            float t = (p - rungs[i].a).Dot(ab) / len2;
            t = t < margin ? margin : (t > 1.f - margin ? 1.f - margin : t);
            const float off = (t - 0.5f) * len / kBentAt;
            const Vector c = rungs[i].a + ab * t + rungs[i].bow * (1.f - off * off);
            const float d2 = (p - c).LengthSqr();
            if (d2 < best)
            {
                best = d2;
                onRung = c;
                if (axis)
                    *axis = ab * (1.f / len);
                if (which)
                    *which = &rungs[i];
                found = true;
            }
        }
        if (found && dist)
            *dist = sqrtf(best);
        return found;
    }

    bool RungHandle(int model, const Vector& at, const Vector& axis, const Vector& out, const Vector& face, FingerFit::Handle& h)
    {
        if (model < 0 || model >= kModelCount || kModels[model].section < 0)
            return false;
        const auto v3 = [](const Vector& v) { return FingerFit::V3{ v.x, v.y, v.z }; };
        const FingerFit::V3 along = FingerFit::Unit(v3(axis)), front = v3(out);
        // The player's side of it; the outline is the model's own.
        const float side = FingerFit::Dot(front, v3(face)) > 0.f ? -1.f : 1.f;
        h = FingerFit::Handle{};
        h.section = kModels[model].section;
        h.sy = kModels[model].size;
        h.sx = h.sy * side;
        h.o = v3(at);
        h.ex = FingerFit::Unit(front * side - along * (FingerFit::Dot(front, along) * side));
        h.ey = FingerFit::Cross(along, h.ex);
        if (h.ey.z < 0.f)
            h.ey = h.ey * -1.f;
        h.ez = FingerFit::Cross(h.ex, h.ey);
        FingerFit::AddStand(h, 1.f);
        return FingerFit::Len(h.ex) > 0.5f && FingerFit::Len(h.ey) > 0.5f;
    }

    bool RungAtOrBelow(const char* map, const Vector& p, float flatDist, float depth)
    {
        const Rung* rungs = nullptr;
        const int n = MapRungs(map, &rungs);
        for (int i = 0; i < n; ++i)
        {
            const Vector m = (rungs[i].a + rungs[i].b) * 0.5f;
            const float dx = m.x - p.x, dy = m.y - p.y;
            if (dx * dx + dy * dy <= flatDist * flatDist && m.z <= p.z + 4.f && m.z >= p.z - depth)
                return true;
        }
        return false;
    }
}
