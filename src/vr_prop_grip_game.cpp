#include "vr_prop_grip_game.h"
#include "bmvr_prof.h"
#include "vr_finger_touch_game.h"

#include "bmvr_flags.h"
#include "game.h"
#include "offsets.h"
#include "sdk.h"
#include "server_datamap.h"
#include "vr_bm_hands.h"
#include "vr_hand_types.h"
#include "vr_prop_touch.h"
#include "vr_mag_reload.h"
#include "vr_clip_hand_poses.h"
#include "vr_ammo_item.h"
#include "vr_shell_bundle.h"
#include "vr.h"

#include <chrono>
#include <condition_variable>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <windows.h>

namespace PropGrip
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        float MsSince(Clock::time_point t) { return std::chrono::duration<float, std::milli>(Clock::now() - t).count(); }

        struct Glove
        {
            Hand hand;
            MagGrip mag;
            bool mirrored = false;
            std::vector<M34> inverseBind;
            std::vector<char> made;   // Record: what Hand::Build was given
            mutable Hold shells[4];   // on this many shells lying their own way (worker only)
        };
        struct Part   // one studio model, as the game has it
        {
            std::string model;
            M34 world;                 // entity to world, with the model's scale
            std::vector<M34> bones;    // bone to world; empty = unknown
            bool cable = false;        // a ragdoll whose end is fixed in the prop's box: only what is round that box
        };
        struct Job
        {
            unsigned id = 0;
            bool left = false;
            std::shared_ptr<const Glove> glove;
            Grab grab;
            M34 entity;                // entity to world, no scale
            std::vector<Part> parts;
            V3 lo, hi;
            bool boxOnly = false;   // only the triangles in lo..hi
            bool brush = false;     // the map's own piece (model "*N"): its box when no model is found on it
            Hold known;             // ok: held so, nothing to fit
            Hold start;             // ok: the fit starts from this one's place, not from the grab
            V3 up, at;              // Grab's, in the entity's space
            int shells = 0;         // this many shells are drawn in the item's place (vr_shell_bundle.h)
            Clock::time_point asked;
            float gameMs = 0.f;        // what collecting it cost the game thread
        };

        enum Phase { kIdle, kAsked, kWorking, kGuessed, kReady, kFailed };   // kGuessed: a first hold is there, the worker improves it
        struct Slot   // one hand
        {
            Phase phase = kIdle;
            unsigned id = 0;
            bool fresh = false;                     // a hold Answer has not given out yet
            Grab grab;
            V3 lo, hi;
            Clock::time_point asked;
            Hold hold;                              // in the glove's own (unmirrored) frame
            std::shared_ptr<const Glove> glove;     // on this hand now
            std::shared_ptr<const Glove> used;      // the one the hold is for
            std::unique_ptr<Job> job;
            std::shared_ptr<const PropTouch::Solid> solid;
        };
        struct State
        {
            std::mutex lock;
            std::condition_variable wake;
            unsigned id = 0;
            Slot hand[2];   // [0] = the left controller's
            HANDLE worker = nullptr;
            bool hurried = false;
        } S;
        Slot& Of(bool left) { return S.hand[left ? 0 : 1]; }
        constexpr float kOverdueMs = 120.f;   // no answer by then: other programs keep the PC busy, the worker goes to normal priority

        M34 Rows(const float* m)
        {
            M34 o;
            std::memcpy(o.m, m, sizeof(o.m));
            return o;
        }
        M34 FromMatrix4(const VrHandMatrix4& m)   // column major
        {
            M34 o;
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    o.m[r][c] = m.m[c * 4 + r];
            return o;
        }
        // The same thing seen in the mirror of the hand's vertical plane (left-handed mode draws the gloves so).
        M34 Mirrored(M34 m)
        {
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    if ((r == 1) != (c == 1))
                        m.m[r][c] = -m.m[r][c];
            return m;
        }

        // Something held in one of the hand's baked poses. item: its bone, game units -> its entity; even: the way (0 x, 1 y) in
        // which it is the same on both sides, so a hand the other way round takes it mirrored.
        Hold BakedHold(const Glove& glove, const ClipHandPose::Pose& pose, const M34& item, int even, int baked)
        {
            const float size = bmvr::g_ViewmodelScale, unit = glove.mag.unit;
            M34 held = Rows(pose.object);   // the bone -> the wrist
            for (int r = 0; r < 3; ++r)
            {
                const float grasp = (pose.fingers[6][r * 4 + 3] + pose.fingers[7][r * 4 + 3] + pose.fingers[8][r * 4 + 3]) * 0.25f;
                held.m[r][3] = pose.object[r * 4 + 3] * size + grasp * (unit - size);
            }
            M34 flipY, flipItem;
            flipY.m[1][1] = flipItem.m[even][even] = -1.f;
            if (glove.hand.base.right)
                held = Mul(flipY, held);
            if (glove.hand.base.right != glove.mirrored)
                held = Mul(held, flipItem);
            Hold h;
            h.prop = Mul(Mul(glove.mag.wrist, held), FingerFit::Hand::Inverse(item));
            if (glove.mirrored)
                h.prop = Mul(h.prop, flipY);   // Answer turns both sides round
            h.ok = true;
            h.baked = baked;
            h.kind = kWrap;
            h.touch = 63;
            return h;
        }

        // The items held as the same thing from the pouch. even: BakedHold; baked: MagGrip's pose.
        struct HeldAmmo { const char* model; int weapon, pose, even, baked; };
        constexpr HeldAmmo kHeldAmmo[] = {
            { "w_9mmarclip.mdl", MagReload::kWeaponMp5, ClipHandPose::kMp5Mag, 0, 1 },
            { "w_9mmclip.mdl", MagReload::kWeaponGlock, ClipHandPose::kGlockMag, 2, 3 },
            { "w_crossbow_clip.mdl", MagReload::kWeaponCrossbow, ClipHandPose::kXbowMag, 0, 4 },
            { "w_rpgammo.mdl", MagReload::kWeaponRpg, ClipHandPose::kRpgRocket, 1, 5 },
        };
        const HeldAmmo* HeldAmmoOf(const std::string& model)
        {
            for (const HeldAmmo& a : kHeldAmmo)
                if (const size_t n = std::strlen(a.model); model.size() > n && _stricmp(model.c_str() + model.size() - n, a.model) == 0)
                    return bmvr::IsBlueShift() && a.weapon == MagReload::kWeaponCrossbow ? nullptr : &a;   // its hold is a single bolt's
            return nullptr;
        }

        // A flare is held with its fuse up at the thumb (user 2026-12-28: it burned in the palm). Model space: the fuse is at z +6.
        constexpr float kFlareInPalm = -1.5f;
        bool IsFlare(const std::string& model)
        {
            return model.size() >= 9 && _stricmp(model.c_str() + model.size() - 9, "flare.mdl") == 0;
        }

        // The bones of a static prop come without the item's scale, which the draw puts on round the entity's place. Without
        // it the shells were held 2.7 units off the hand (user 2026-12-27).
        void ScaleBone(M34& b, const M34& entity, float size)
        {
            const float len = FingerFit::Len({ b.m[0][0], b.m[1][0], b.m[2][0] });
            if (!(size > 1e-3f && len > 1e-3f))
                return;
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    b.m[r][c] = c < 3 ? b.m[r][c] * size / len : entity.m[r][3] + (b.m[r][3] - entity.m[r][3]) * size / len;
        }

        // A magazine or rocket in the hand's pose for one from the pouch (ApplyMagReloadBonesInner's place for it, hooks.cpp), as
        // the gun's own magazine is drawn on the item (vr_pulled_mag_draw.h). model: the item's space in its entity, scaled.
        Hold MagHold(const Glove& glove, M34 model, const HeldAmmo& ammo)
        {
            AmmoItem::Def fit;
            if (!AmmoItem::Of(ammo.weapon, fit))
                return {};
            const float size = bmvr::g_ViewmodelScale;
            const float len = FingerFit::Len({ model.m[0][0], model.m[1][0], model.m[2][0] });
            if (!(len > 1e-3f))
                return {};
            const V3 at = model.Point({ fit.itemMid[0], fit.itemMid[1], fit.itemMid[2] });
            for (auto& row : model.m)
                for (int c = 0; c < 3; ++c)
                    row[c] /= len;
            M34 item;   // the magazine's bone, game units -> the item's entity
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    item.m[r][c] = fit.rot[r][c];
            item = Mul(model, item);
            item.m[0][3] = item.m[1][3] = item.m[2][3] = 0.f;
            item.Move(at - item.Point({ fit.gunMid[0] * size, fit.gunMid[1] * size, fit.gunMid[2] * size }));
            return BakedHold(glove, ClipHandPose::Get(ammo.pose), item, ammo.even, ammo.baked);
        }

        // Once per model and reason.
        void LogFail(const std::string& what, const char* why)
        {
            static std::mutex s_lock;
            static std::set<std::string> s_said;
            std::lock_guard<std::mutex> lock(s_lock);
            if (s_said.size() < 40 && s_said.insert(what + why).second)
                Game::logMsg("Prop grip: %s: %s, the hand stays as it is", what.c_str(), why);
        }

        // BMVR_TEST_GRIP_RECORD=1: every fit's input and time in VR/grip-<n>.bin, for tools/tests/prop_grip_replay.cpp: the same
        // work outside the game. The worker is named then, so its processor counters can be read (tools/headless/thread-counters.py).
        struct Record
        {
            std::vector<char> b;
            void Raw(const void* p, size_t n) { const char* c = static_cast<const char*>(p); b.insert(b.end(), c, c + n); }
            template <class T> void Add(const T& v) { Raw(&v, sizeof(v)); }
            template <class T> void List(const std::vector<T>& v)
            {
                Add(static_cast<int>(v.size()));
                Raw(v.data(), v.size() * sizeof(T));
            }
        };
        bool Recording()
        {
            static const bool on = [] { char v[8]{}; return GetEnvironmentVariableA("BMVR_TEST_GRIP_RECORD", v, sizeof(v)) && v[0] == '1'; }();
            return on;
        }

        // ---- worker ----
        struct Cached
        {
            std::shared_ptr<const Mesh> mesh;
            std::vector<M34> pose;
            bool mirrored = false;
            std::shared_ptr<const std::vector<char>> made;   // Record: the mesh as Build got it
        };
        std::shared_ptr<const std::vector<char>> g_MeshMade;   // of the latest MeshOf
        std::unordered_map<std::string, Cached> g_Meshes;   // worker only

        bool SamePose(const std::vector<M34>& a, const std::vector<M34>& b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c)
                        if (std::fabs(a[i].m[r][c] - b[i].m[r][c]) > (c == 3 ? 0.06f : 0.004f))
                            return false;
            return true;
        }

        constexpr float kCableRound = 6.f;   // u round the prop's box

        std::shared_ptr<const Mesh> MeshOf(const Job& j, bool mirrored)
        {
            const M34 toEntity = FingerFit::Hand::Inverse(j.entity);
            const std::string key = j.parts.size() == 1 && !j.parts[0].cable ? j.parts[0].model + (mirrored ? "|m" : "") + (j.boxOnly ? "|b" : "") : std::string();
            std::vector<V3> verts;
            std::vector<int> tris;
            std::vector<M34> pose;
            for (const Part& p : j.parts)
            {
                // Bones against the entity: the prop may lie anywhere, the same model stays the same.
                pose.clear();
                pose.push_back(Mul(toEntity, p.world));
                for (const M34& b : p.bones)
                    pose.push_back(Mul(toEntity, b));
                if (!key.empty())
                {
                    const auto at = g_Meshes.find(key);
                    if (at != g_Meshes.end() && SamePose(at->second.pose, pose))
                    {
                        g_MeshMade = at->second.made;
                        return at->second.mesh;
                    }
                }
                VrHandMeshAsset a;
                float lo[3], hi[3];
                std::string error;
                if (!BmHands::PickupMesh(p.model, a, lo, hi, error))
                {
                    LogFail(p.model, error.c_str());
                    continue;
                }
                const bool one = a.jointNames.size() == 1 && a.jointNames[0] == BmHands::kPickupModelJoint;
                const bool posed = !one && p.bones.size() >= a.jointNames.size() && a.inverseBindMatrices.size() == a.jointNames.size();
                std::vector<M34> place;
                for (size_t b = 0; b < a.jointNames.size(); ++b)
                    place.push_back(posed ? Mul(pose[b + 1], FromMatrix4(a.inverseBindMatrices[b])) : pose[0]);
                const int first = static_cast<int>(verts.size());
                for (const VrHandVertex& v : a.vertices)
                {
                    const size_t b = v.joints[0] < place.size() ? v.joints[0] : 0;
                    V3 q = place[b].Point({ v.position[0], v.position[1], v.position[2] });
                    if (mirrored)
                        q.y = -q.y;
                    verts.push_back(q);
                }
                // A cable's end: the plug and the first bit of the cable, which the fingers must not go through.
                auto onEnd = [&](size_t i) {
                    const V3& q = verts[static_cast<size_t>(first) + a.indices[i]];
                    const float y = mirrored ? -q.y : q.y;
                    return q.x > j.lo.x - kCableRound && q.x < j.hi.x + kCableRound && y > j.lo.y - kCableRound && y < j.hi.y + kCableRound
                        && q.z > j.lo.z - kCableRound && q.z < j.hi.z + kCableRound;
                };
                auto out = [&](size_t i) {
                    const float* q = a.vertices[a.indices[i]].position;
                    const float lows[3] = { j.lo.x, j.lo.y, j.lo.z }, highs[3] = { j.hi.x, j.hi.y, j.hi.z };
                    for (int c = 0; c < 3; ++c)
                        if (q[c] < lows[c] - 0.1f || q[c] > highs[c] + 0.1f)
                            return true;
                    return false;
                };
                for (size_t i = 0; i + 2 < a.indices.size(); i += 3)
                    if (p.cable ? onEnd(i) || onEnd(i + 1) || onEnd(i + 2) : !j.boxOnly || !(out(i) || out(i + 1) || out(i + 2)))
                        for (size_t k = i; k < i + 3; ++k)
                            tris.push_back(first + static_cast<int>(a.indices[k]));
            }
            if (j.parts.empty() || (j.brush && tris.empty()))
            {
                // Brush work: its box.
                verts.clear();
                const float y0 = mirrored ? -j.hi.y : j.lo.y, y1 = mirrored ? -j.lo.y : j.hi.y;
                for (int i = 0; i < 8; ++i)
                    verts.push_back({ i & 1 ? j.hi.x : j.lo.x, i & 2 ? y1 : y0, i & 4 ? j.hi.z : j.lo.z });
                tris = { 0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5 };
            }
            for (const V3& v : verts)
                if (!(std::fabs(v.x) + std::fabs(v.y) + std::fabs(v.z) < 4096.f))
                    return nullptr;
            auto mesh = std::make_shared<Mesh>();
            mesh->Build(verts, tris);
            if (mesh->Empty())
                return nullptr;
            g_MeshMade = nullptr;
            if (Recording())
            {
                Record rec;
                rec.List(verts);
                rec.List(tris);
                g_MeshMade = std::make_shared<const std::vector<char>>(std::move(rec.b));
            }
            if (!key.empty())
            {
                if (g_Meshes.size() > 64)
                    g_Meshes.clear();
                g_Meshes[key] = { mesh, pose, mirrored, g_MeshMade };
            }
            return mesh;
        }

        float TiltOf(const M34& prop, const V3& up, const V3& k)
        {
            return std::acos(std::clamp(FingerFit::Dot(FingerFit::Unit(prop.Dir(up)), k), -1.f, 1.f)) * 57.29578f;
        }

        void Work(const Job& j)
        {
            const std::string name = j.shells ? std::to_string(j.shells) + " shotgun shells" : j.parts.empty() ? "brush prop" : j.parts[0].model;
            const auto t0 = Clock::now();
            Hold hold, guessed, known = j.known;
            float guessMs = 0.f;
            const char* why = nullptr;
            Grab grab = j.grab;
            if (j.glove->mirrored)
                grab.prop = Mirrored(grab.prop);
            grab.up = j.up;
            grab.at = j.at;
            if (j.glove->mirrored)
            {
                grab.up.y = -grab.up.y;
                grab.at.y = -grab.at.y;
            }
            if (j.start.ok)
            {
                // Another size than the pouch's: turned as that one, the fingers fitted.
                const M34 back = FingerFit::Hand::Inverse(j.start.prop);
                grab.prop = j.start.prop;
                grab.up = back.Dir(j.glove->hand.k);
                grab.at = back.Point(j.glove->hand.c + j.glove->hand.n * 0.5f);
            }
            std::shared_ptr<const Mesh> mesh;
            if (j.shells)
            {
                const float gun = bmvr::g_ViewmodelScale;
                ShellBundle::Shape s = ShellBundle::Make(Mul(FingerFit::Hand::Inverse(j.entity), j.parts[0].bones[0]), gun, j.shells);
                if (j.shells == 1 && j.glove->mag.ok)   // as one from the pouch (user 2026-12-27)
                    known = BakedHold(*j.glove, ClipHandPose::Get(ClipHandPose::kShell), s.first, 1, 2);
                if (j.glove->mirrored)
                    ShellBundle::Mirror(s);
                auto made = std::make_shared<Mesh>();
                made->Build(s.verts, s.tris);
                mesh = made;
                const ShellBundle::Shape own = ShellBundle::Own(gun, j.shells);
                auto alone = std::make_shared<Mesh>();
                alone->Build(own.verts, own.tris);
                Hold& kept = j.glove->shells[std::clamp(j.shells, 0, 3)];
                if (!known.ok && (kept.ok || ShellBundle::Fit(j.glove->hand, *alone, own, j.shells, kept)))
                {
                    known = kept;
                    known.prop = ShellBundle::OnItem(kept.prop, own, s, gun, j.shells, j.glove->mirrored);
                }
                g_MeshMade = nullptr;
            }
            else
                mesh = MeshOf(j, j.glove->mirrored);
            const float loadMs = MsSince(t0);
            const auto t1 = Clock::now();
            if (known.ok)
                hold = known;
            else if (!mesh)
                why = "no mesh";
            else
            {
                const bool ok = Fit(j.glove->hand, *mesh, grab, hold, [&](const Hold& guess) {
                    std::lock_guard<std::mutex> lock(S.lock);
                    // The hand has something to close to: the rest may wait for the game.
                    if (!S.hurried)
                        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                    Slot& h = Of(j.left);
                    if (h.id != j.id || h.phase != kWorking)
                        return;
                    h.hold = guess;
                    h.used = j.glove;
                    h.phase = kGuessed;
                    h.fresh = true;
                    guessMs = MsSince(j.asked);
                    guessed = guess;
                });
                if (!ok && guessed.ok)
                    hold = guessed;   // the prop is on its way there already
                else if (!ok)
                    why = "no hold found";
            }
            const float fitMs = MsSince(t1);
            if (!why && !hold.baked && Recording() && g_MeshMade)
            {
                static int s_count = 0;
                Record rec;
                rec.Raw("GRIP1", 6);
                rec.List(std::vector<char>(name.begin(), name.end()));
                rec.Raw(j.glove->made.data(), j.glove->made.size());
                rec.Raw(g_MeshMade->data(), g_MeshMade->size());
                rec.Add(grab);
                rec.Add(hold.cost);
                rec.Add(hold.tries);
                rec.Add(guessMs - std::chrono::duration<float, std::milli>(t1 - j.asked).count());
                rec.Add(fitMs);
                std::ofstream(bmvr::VrFilePath(("grip-" + std::to_string(s_count++) + ".bin").c_str()), std::ios::binary).write(rec.b.data(), static_cast<std::streamsize>(rec.b.size()));
            }
            if (why)
                LogFail(name, why);
            else if (hold.baked)
                Game::logMsg("Prop grip: %s in the %s hand as one from the pouch, %.0f ms after the grab", name.c_str(), j.left ? "left" : "right", MsSince(j.asked));
            else
            {
                if (grab.Upright())
                    Game::logMsg("Prop grip: %s held upright in the %s hand, %.0f deg off the thumb's side (as it lay: %.0f)", name.c_str(), j.left ? "left" : "right",
                        TiltOf(hold.prop, grab.up, j.glove->hand.k), TiltOf(j.glove->mirrored ? Mirrored(j.grab.prop) : j.grab.prop, grab.up, j.glove->hand.k));
                Game::logMsg("Prop grip: %s, %zu triangles: %s, touching %s%s%s%s%s%s, moved %.1f u, turned %.0f deg, cost %.2f; game thread %.2f ms, mesh %.1f ms, fit %.1f ms (%d tries), %.0f ms after the grab; first guess after %.0f ms, cost %.2f, core %lu",
                    name.c_str(), mesh->Triangles(), KindName(hold.kind), hold.touch & 1 ? "T" : "-", hold.touch & 2 ? "I" : "-", hold.touch & 4 ? "M" : "-",
                    hold.touch & 8 ? "R" : "-", hold.touch & 16 ? "P" : "-", hold.touch & 32 ? " palm" : "", hold.moved, hold.turned, hold.cost, j.gameMs, loadMs, fitMs, hold.tries,
                    MsSince(j.asked), guessMs, guessed.cost, GetCurrentProcessorNumber());
            }
            const auto solid = mesh ? PropTouch::MakeSolid(mesh, j.glove->mirrored) : nullptr;
            std::lock_guard<std::mutex> lock(S.lock);
            Slot& h = Of(j.left);
            if (h.id != j.id || (h.phase != kWorking && h.phase != kGuessed))
                return;   // let go or handed over meanwhile
            h.solid = solid;
            h.hold = hold;
            h.used = j.glove;
            h.phase = why ? kFailed : kReady;
            h.fresh = !why;
        }

        void Worker()
        {
            if (Recording())
                if (const HMODULE k = GetModuleHandleA("kernelbase.dll"))
                    if (const auto name = reinterpret_cast<HRESULT(WINAPI*)(HANDLE, PCWSTR)>(GetProcAddress(k, "SetThreadDescription")))
                        name(GetCurrentThread(), L"bmvr-grips");
            for (;;)
            {
                std::unique_ptr<Job> job;
                {
                    std::unique_lock<std::mutex> lock(S.lock);
                    S.wake.wait(lock, [] { return S.hand[0].job || S.hand[1].job; });
                    Slot& h = S.hand[S.hand[0].job && (!S.hand[1].job || S.hand[0].id < S.hand[1].id) ? 0 : 1];
                    job = std::move(h.job);
                    S.hurried = false;
                }
                Work(*job);
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);   // up to the next first guess
            }
        }

        // A number that changes when the glove or its place does.
        float Print(const VrHandMeshAsset& a, const M34& m, bool mirrored)
        {
            float s = static_cast<float>(a.vertices.size()) + (mirrored ? 0.5f : 0.f);
            for (size_t i = 0; i < a.vertices.size(); i += 97)
                s += a.vertices[i].position[0] * 31.f + a.vertices[i].position[1] * 17.f + a.vertices[i].position[2] * 7.f;
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    s += std::round(m.m[r][c] * (c == 3 ? 50.f : 10.f)) * (0.013f * (r * 4 + c + 1));
            return s;
        }
    }

    // The cable of a plug that is no child of its box: a ragdoll with an end fixed in it by a constraint (Blue Shift's power
    // cables and lift telephones, Xen's plugs). Its bone deepest in the box says which one. 0 = none. Game thread; goes through
    // all entities. invalidate: as in Collect, may be null.
    int CableIn(Game* game, const M34& prop, const V3& lo, const V3& hi, void (*invalidate)(void* clientEnt))
    {
        constexpr float kFar = 512.f;    // its entity's place is somewhere along the cable
        constexpr float kOutside = 4.f;  // the bone at most this far out of the box
        const M34 toProp = FingerFit::Hand::Inverse(prop);
        const V3 mid = (lo + hi) * 0.5f;
        int best = 0, bone = -1;
        float bestD = 1e9f, nearest = 1e9f;
        const int top = std::min(game->m_ClientEntityList->GetHighestEntityIndex(), kMaxEdicts - 1);
        for (int i = 1; i <= top; ++i)
        {
            void* server = game->ServerEntityByIndex(i);
            const void* map = server ? ServerDataMap::DataMapOf(server) : nullptr;
            if (!map || !ServerDataMap::DataMapChainHas(map, "CRagdollProp"))
                continue;
            C_BaseEntity* ent = game->GetClientEntity(i);
            Vector o{};
            if (!ent || !ServerDataMap::ReadAt(ent, Offsets::kCBaseEntity_AbsOrigin, o)
                || FingerFit::Len(V3{ o.x, o.y, o.z } - prop.Origin()) > kFar)
                continue;
            static float s_bones[Offsets::kMaxStudioBones][12];
            if (invalidate)
                invalidate(ent);
            std::memset(s_bones, 0, sizeof(s_bones));
            if (!game->ClientSetupBones(ent, s_bones))
                continue;
            for (int b = 0; b < BmHands::kPickupMaxBones; ++b)
            {
                if (s_bones[b][0] == 0.f && s_bones[b][1] == 0.f && s_bones[b][2] == 0.f)
                    continue;   // it has fewer bones
                const V3 p = toProp.Point({ s_bones[b][3], s_bones[b][7], s_bones[b][11] });
                const V3 q{ std::clamp(p.x, lo.x, hi.x), std::clamp(p.y, lo.y, hi.y), std::clamp(p.z, lo.z, hi.z) };
                const float off = FingerFit::Len(p - q), d = FingerFit::Len(p - mid);
                nearest = std::min(nearest, off);
                if (off <= kOutside && d < bestD)
                {
                    bestD = d;
                    best = i;
                    bone = b;
                }
            }
        }
        static int s_logs, s_last = -1;
        if (best != std::exchange(s_last, best) && s_logs++ < 40)
        {
            if (best)
                Game::logMsg("Prop grip: the box is the end of ragdoll %d, bone %d %.1f u from its middle", best, bone, bestD);
            else
                Game::logMsg("Prop grip: an unseen box with nothing on it (nearest ragdoll bone %.1f u)", nearest);
        }
        return best;
    }

    void NoteGlove(bool physLeft, bool mirrored, bool rightGlove, const VrHandMeshAsset& asset, const int fingerJoint[5][3], const M34& gloveToHand,
        const std::function<bool(MagGrip&)>& mag)
    {
        BMVR_PROF("gloves: prop grip note");
        static float s_print[2] = { -1.f, -1.f };   // glove pass only
        const int h = physLeft ? 0 : 1;
        const float print = Print(asset, gloveToHand, mirrored);
        if (std::fabs(print - s_print[h]) < 0.02f)
            return;
        s_print[h] = print;
        auto g = std::make_shared<Glove>();
        g->mirrored = mirrored;
        std::vector<M34> bind;
        for (const VrHandMatrix4& m : asset.bindMatrices)
            bind.push_back(FromMatrix4(m));
        for (const VrHandMatrix4& m : asset.inverseBindMatrices)
            g->inverseBind.push_back(FromMatrix4(m));
        g->hand.Build(rightGlove, fingerJoint, asset.jointParents, bind, gloveToHand, static_cast<int>(asset.vertices.size()), [&](int i, V3& p, int& j) {
            const VrHandVertex& v = asset.vertices[static_cast<size_t>(i)];
            const int b = static_cast<int>(std::max_element(std::begin(v.weights), std::end(v.weights)) - std::begin(v.weights));
            p = { v.position[0], v.position[1], v.position[2] };
            j = v.joints[b];
        }, [&](int i, int* j, float* w) {
            const VrHandVertex& v = asset.vertices[static_cast<size_t>(i)];
            for (int q = 0; q < 4; ++q)
            {
                j[q] = v.joints[q];
                w[q] = v.weights[q];
            }
        });
        FingerTouch::NoteGlove(physLeft, g->hand, mirrored);
        g->mag.ok = mag && mag(g->mag);
        if (Recording())
        {
            Record rec;
            rec.Add(static_cast<int>(rightGlove));
            rec.Raw(fingerJoint, sizeof(int) * 15);
            rec.List(asset.jointParents);
            rec.List(bind);
            rec.Add(gloveToHand);
            rec.Add(static_cast<int>(asset.vertices.size()));
            for (const VrHandVertex& v : asset.vertices)
            {
                rec.Raw(v.position, 12);
                for (int q = 0; q < 4; ++q)
                    rec.Add(static_cast<int>(v.joints[q]));
                for (int q = 0; q < 4; ++q)
                    rec.Add(static_cast<float>(v.weights[q]));
            }
            g->made = std::move(rec.b);
        }
        static int s_logs = 0;
        if (s_logs++ < 12)
            Game::logMsg("Prop grip: %s glove%s %s", physLeft ? "left" : "right", mirrored ? " (mirrored)" : "", g->hand.ok ? "ready" : "NOT usable, props are held as before");
        std::lock_guard<std::mutex> lock(S.lock);
        S.hand[h].glove = g->hand.ok ? g : nullptr;
    }

    bool CloseGlove(bool physLeft, bool carrying, const VrHandMeshAsset& asset, float seconds, std::vector<VrHandMatrixRows3x4>& palette)
    {
        BMVR_PROF("gloves: prop grip close");
        struct Anim { float seconds = -1.f, share = 0.f, bend[5][3]{}, swing = 0.f, mag = 0.f; int baked = 1; unsigned id = 0; std::shared_ptr<const Glove> glove; };
        static Anim s_anim[2];   // glove pass only
        Anim& a = s_anim[physLeft ? 0 : 1];
        // Between the grab and the answer the fingers are open round it: closed at once, they would be a fist in it.
        static const float kOpen[5][3] = { { 0.05f, 0.1f, 0.1f }, { 0.12f, 0.15f, 0.1f }, { 0.12f, 0.15f, 0.1f }, { 0.14f, 0.17f, 0.1f }, { 0.16f, 0.2f, 0.1f } };
        bool hold = false;
        int mag = 0;   // Hold::baked
        float bend[5][3], swing = 12.f;
        std::memcpy(bend, kOpen, sizeof(bend));
        if (carrying)
        {
            std::lock_guard<std::mutex> lock(S.lock);
            const Slot& s = Of(physLeft);
            if (s.phase != kIdle && s.phase != kFailed)
            {
                hold = true;
                const bool known = s.phase == kReady || s.phase == kGuessed;
                a.glove = known ? s.used : s.glove;
                if (known)
                {
                    mag = s.hold.baked;
                    if (!mag)
                    {
                        std::memcpy(bend, s.hold.bend, sizeof(bend));
                        swing = s.hold.swing;
                    }
                }
            }
        }
        const float dt = a.seconds < 0.f ? 0.f : seconds - a.seconds;
        a.seconds = seconds;
        if (dt < 0.f || dt > 0.5f)
            a.share = 0.f;
        if (!hold && a.share <= 0.f)
            return false;
        const float k = dt > 0.f && dt <= 0.5f ? 1.f - std::exp(-dt / 0.05f) : 0.f;
        if (hold && a.share <= 0.f)
        {
            std::memcpy(a.bend, bend, sizeof(bend));
            a.swing = swing;
            a.mag = mag ? 1.f : 0.f;
        }
        a.share += ((hold ? 1.f : 0.f) - a.share) * k;
        if (!hold && a.share < 0.01f)
            a.share = 0.f;
        if (mag)
            a.baked = mag;
        if (hold)
        {
            a.share = std::max(a.share, 0.02f);
            for (int f = 0; f < 5; ++f)
                for (int g = 0; g < 3; ++g)
                    a.bend[f][g] += (bend[f][g] - a.bend[f][g]) * k;
            a.swing += (swing - a.swing) * k;
            a.mag += ((mag ? 1.f : 0.f) - a.mag) * k;
        }
        if (a.share <= 0.f || !a.glove || a.glove->inverseBind.size() != asset.inverseBindMatrices.size() || palette.size() != a.glove->inverseBind.size())
            return false;
        const Hand& h = a.glove->hand;
        std::vector<M34> model(h.base.bind);   // wrist and palm stay as they are, in the glove's own space
        const M34 toGlove = FingerFit::Hand::Inverse(h.world);
        for (int f = 0; f < 5; ++f)
        {
            M34 m[3];
            h.Pose(f, M34{}, a.bend[f], f ? 0.f : a.swing, m);
            for (int g = 0; g < 3; ++g)
            {
                M34& o = model[static_cast<size_t>(h.base.joint[f][g])];
                o = Mul(toGlove, m[g]);
                for (int r = 0; r < 3; ++r)   // the inverse of a scaled pose
                    for (int c = 0; c < 4; ++c)
                        o.m[r][c] /= h.size * h.size;
            }
        }
        for (size_t j = 0; j < model.size(); ++j)
            model[j] = Mul(model[j], a.glove->inverseBind[j]);
        for (int q = 0; a.mag > 0.f && a.glove->mag.ok && q < 15; ++q)
        {
            M34& o = model[static_cast<size_t>(h.base.joint[q / 3][q % 3])];
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    o.m[r][c] += (a.glove->mag.skin[a.baked - 1][q / 3][q % 3].m[r][c] - o.m[r][c]) * a.mag;
        }
        for (size_t j = 0; j < model.size(); ++j)
        {
            const M34& m = model[j];
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                {
                    float& v = palette[j].v[static_cast<size_t>(r * 4 + c)];
                    v += (m.m[r][c] - v) * a.share;
                }
        }
        return true;
    }

    unsigned Ask(bool left, const M34& grab, const V3& lo, const V3& hi)
    {
        std::lock_guard<std::mutex> lock(S.lock);
        Slot& s = Of(left);
        s.id = ++S.id;
        s.job.reset();
        s.phase = bmvr::g_CarryFitHands ? kAsked : kIdle;
        s.fresh = false;
        s.grab = Grab{};
        s.grab.prop = grab;
        s.lo = lo;
        s.hi = hi;
        s.asked = Clock::now();
        s.used = nullptr;
        s.solid = nullptr;
        return s.id;
    }

    bool Answer(bool left, M34& prop, unsigned request)
    {
        std::lock_guard<std::mutex> lock(S.lock);
        Slot& s = Of(left);
        if ((s.phase == kWorking || s.phase == kGuessed) && !S.hurried && S.worker && MsSince(s.asked) > kOverdueMs)
            S.hurried = SetThreadPriority(S.worker, THREAD_PRIORITY_NORMAL) != 0;
        if (!s.fresh || (request && request != s.id) || (s.phase != kReady && s.phase != kGuessed))
            return false;
        s.fresh = false;
        prop = s.used->mirrored ? Mirrored(s.hold.prop) : s.hold.prop;
        return true;
    }

    bool Waiting(bool left)
    {
        std::lock_guard<std::mutex> lock(S.lock);
        const Phase p = Of(left).phase;
        return p == kAsked || p == kWorking;
    }

    std::shared_ptr<const PropTouch::Solid> SolidOf(bool left)
    {
        std::lock_guard<std::mutex> lock(S.lock);
        return Of(left).solid;
    }

    bool Collecting(bool left)
    {
        std::lock_guard<std::mutex> lock(S.lock);
        return Of(left).phase == kAsked;
    }

    void Collect(Game* game, bool left, int index, const int* parts, int partCount, void (*invalidate)(void* clientEnt),
        bool (*poseOfBones)(const void* boneToWorld, M34& out))
    {
        using ServerDataMap::ReadAt;
        const auto t0 = Clock::now();
        auto job = std::make_unique<Job>();
        {
            std::lock_guard<std::mutex> lock(S.lock);
            Slot& s = Of(left);
            if (s.phase != kAsked)
                return;
            job->left = left;
            job->glove = s.glove;
            if (!job->glove)
            {
                // Its glove may show a moment later (the gun just put away).
                if (MsSince(s.asked) > 1500.f)
                {
                    s.phase = kFailed;
                    LogFail("hand", "no glove to fit");
                }
                return;
            }
            job->id = s.id;
            job->grab = s.grab;
            job->lo = s.lo;
            job->hi = s.hi;
            job->boxOnly = poseOfBones != nullptr;
            job->asked = s.asked;
        }
        auto place = [&](const void* ent, float scale, M34& out) {
            Vector o{};
            QAngle a{};
            if (!ent || !ReadAt(ent, Offsets::kCBaseEntity_AbsOrigin, o) || !ReadAt(ent, Offsets::kCBaseEntity_AbsAngles, a))
                return false;
            Vector f, r, u;
            QAngle::AngleVectors(a, &f, &r, &u);
            const float m[12] = { f.x * scale, -r.x * scale, u.x * scale, o.x, f.y * scale, -r.y * scale, u.y * scale, o.y, f.z * scale, -r.z * scale, u.z * scale, o.z };
            out = Rows(m);
            return true;
        };
        auto studio = [&](int i) {
            C_BaseEntity* ent = game->GetClientEntity(i);
            const char* name = ent ? game->GetEntityModelName(ent) : nullptr;
            const size_t len = name ? std::strlen(name) : 0;
            if (len <= 4 || _stricmp(name + len - 4, ".mdl") != 0)
                return;
            Part p;
            p.model = name;
            float scale = 1.f;
            if (!ReadAt(ent, Offsets::kC_BaseAnimating_ModelScale, scale) || !(scale > 0.05f && scale < 20.f))
                scale = 1.f;
            invalidate(ent);
            static float s_bones[Offsets::kMaxStudioBones][12];   // game thread only
            const bool posed = game->ClientSetupBones(ent, s_bones);
            if (poseOfBones && !(posed && poseOfBones(s_bones, job->entity)))
                return;
            if (posed)
                for (int b = 0; b < BmHands::kPickupMaxBones; ++b)
                    p.bones.push_back(Rows(s_bones[b]));
            if (place(ent, scale, p.world))
                job->parts.push_back(std::move(p));
        };
        const bool there = place(game->GetClientEntity(index), 1.f, job->entity);
        if (there)
        {
            studio(index);
            if (job->parts.empty())
                for (int i = 0; i < partCount; ++i)
                    studio(parts[i]);
            const char* own = game->GetEntityModelName(game->GetClientEntity(index));
            job->brush = own && own[0] == '*';
            if (job->brush && job->parts.empty())
                if (const int cable = CableIn(game, job->entity, job->lo, job->hi, invalidate))
                {
                    studio(cable);
                    if (!job->parts.empty())
                        job->parts[0].cable = true;
                }
            const bool ours = game->m_VR && game->m_VR->IsPulledMagazine(index) && job->parts.size() == 1 && !job->parts[0].bones.empty();
            const bool single = job->parts.size() == 1 && !job->parts[0].bones.empty();
            const HeldAmmo* const kind = single && job->glove->mag.ok ? HeldAmmoOf(job->parts[0].model) : nullptr;
            const HeldAmmo* ammo = ours ? kind : nullptr;
            const bool dropped = ammo && game->m_VR->PulledRounds(index) >= 0;   // out of the player's gun: at the gun's size
            float drawnAt[12];
            int none = 0;
            // Off the map's floor, or a rocket: as the gun's own only if it is drawn so.
            if (ammo && (!dropped || ammo->weapon == MagReload::kWeaponRpg) && !game->m_VR->PulledMagDrawn(index, drawnAt, none))
            {
                if (MsSince(job->asked) < 100.f)
                    return;
                ammo = nullptr;   // drawn as the item it is
            }
            if (ammo)
            {
                M34& b = job->parts[0].bones[0];
                if (AmmoItem::Def def; dropped && AmmoItem::Of(ammo->weapon, def))
                    ScaleBone(b, job->entity, bmvr::g_ViewmodelScale * def.drawn / (bmvr::IsBlueShift() ? def.lengthShift : def.length));
                job->known = MagHold(*job->glove, Mul(FingerFit::Hand::Inverse(job->entity), b), *ammo);
            }
            else if (ours && job->parts[0].model.size() > 13 && _stricmp(job->parts[0].model.c_str() + job->parts[0].model.size() - 13, "w_shotbox.mdl") == 0)
            {
                // Shells or the box itself (Blue Shift, a model pack): its first draw tells, a frame or two after it came out.
                float bone[12], size = 0.f;
                if (!game->m_VR->PulledMagDrawn(index, bone, job->shells, &size) && MsSince(job->asked) < 100.f)
                    return;
                if (job->shells)
                    ScaleBone(job->parts[0].bones[0], job->entity, size);
            }
            if (!job->known.ok && job->parts.size() == 1)
            {
                if (IsFlare(job->parts[0].model))
                {
                    const M34 in = Mul(FingerFit::Hand::Inverse(job->entity), job->parts[0].world);
                    job->up = FingerFit::Unit(in.Dir({ 0.f, 0.f, 1.f }));
                    job->at = in.Point({ 0.f, 0.f, kFlareInPalm });
                }
                else if (kind && kind->weapon != MagReload::kWeaponRpg)
                    job->start = MagHold(*job->glove, Mul(FingerFit::Hand::Inverse(job->entity), job->parts[0].bones[0]), *kind);
            }
        }
        std::lock_guard<std::mutex> lock(S.lock);
        Slot& s = Of(left);
        if (s.phase != kAsked || s.id != job->id)
            return;
        if (!there)
        {
            if (MsSince(s.asked) > 1500.f)
                s.phase = kFailed;
            return;
        }
        s.phase = kWorking;
        job->gameMs = MsSince(t0);
        s.job = std::move(job);
        if (!S.worker)
        {
            std::thread t(Worker);
            DuplicateHandle(GetCurrentProcess(), t.native_handle(), GetCurrentProcess(), &S.worker, 0, FALSE, DUPLICATE_SAME_ACCESS);
            t.detach();
        }
        S.wake.notify_one();
    }
}
