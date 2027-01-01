// The sample cart by its handlebars (vr_cart.h). Facts from the map and the model (stable 26768221, 2027-01-01):
// - "cart" is a func_tracktrain (150 u/s at most) on a straight track of 317 u, the drawn cart a prop on it.
//   "push_trigger", a trigger_multiple on it too, sends it StartForward / Stop as the player touches it or leaves.
// - The cart comes up on a lift as the lift's child. Once its cage is open the map takes it off the lift and turns
//   the trigger on: a cart without a parent is one that may roll.
// - crystal_cart.mdl: +x = the way it rolls. Two round bars stick out of the box at its back, 2.1 u thick,
//   middles at (-47.9, +-11.4, 34.9).
// - Nobody pushes: 75 s later the map goes on by itself (disaster_timeout), so the trigger being off strands no one.
#include "vr_cart.h"
#include "vr.h"
#include "game.h"
#include "offsets.h"
#include "server_datamap.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace
{
    constexpr const char* kModel = "props_am/crystal_cart.mdl";
    constexpr float kBarX = -47.9f, kBarY = 11.4f, kBarZ = 34.9f;
    constexpr float kReachHu = 7.f;          // hand to a bar's middle (as the levers)
    constexpr float kNearHu = 120.f;
    constexpr float kFollow = 4.f;           // 1/s: how hard it makes up what the hands are ahead (drawn ~0.1 s late: more would swing)
    constexpr float kBrakeFollow = 8.f;      // 1/s: the same while the hands slow down, by where the game has it, ahead of the drawn one
    constexpr float kHandSmoothSec = 0.04f;
    constexpr float kSpeedUp = 260.f, kSlowDown = 1200.f;   // u/s^2: it has some weight
    constexpr float kLeast = 4.f;            // u/s: slower than this it stands
    constexpr float kGapFollow = 10.f;       // 1/s: how hard the walk keeps that distance
    constexpr float kWalkGapHu = 1.5f;       // walking, the body stays this much further from the cart than at the grab
    constexpr double kStandSec = 0.12;       // ... for this long, then it is stopped (its brake is heard)
    constexpr double kEndSec = 0.4;          // driven this long without moving: the end of its track

    struct Found { int prop = 0, train = 0, trigger = 0; };

    std::mutex g_Lock;                       // everything below
    Found g_Found;
    bool g_Free = false;                     // it may roll, and by hand
    bool g_Lost = false;                     // the client's place of it cannot be read: walking into it stays
    float g_MaxSpeed = 150.f;
    PushCart::Pose g_Pose;
    bool g_Ok = false;
    float g_Want = 0.f;                      // u/s, from the hands
    bool g_Held = false;
    Vector g_TrainAt{};
    float g_Walk = 0.f;                      // u/s, the stick's walk along the track
    float g_Sent = 0.f;                      // u/s, its speed in the game

    double Seconds()
    {
        LARGE_INTEGER t{}, f{};
        QueryPerformanceCounter(&t);
        QueryPerformanceFrequency(&f);
        return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
    }

    int ParentOf(void* ent)
    {
        using namespace ServerDataMap;
        const void* m = ent ? DataMapOf(ent) : nullptr;
        uint32_t parent = 0xFFFFFFFFu;
        if (!m || !ReadAt(ent, FindField(m, "m_hMoveParent", kFieldEHandle), parent) || parent == 0xFFFFFFFFu)
            return 0;
        return static_cast<int>(parent & Offsets::kEHandleEntryMask);
    }

    bool IsClass(void* ent, const char* cls)
    {
        const void* m = ent ? ServerDataMap::DataMapOf(ent) : nullptr;
        return m && ServerDataMap::DataMapChainHas(m, cls);
    }

    // The cart's prop on its train, and the trigger on that train. Nothing goes by the map's names.
    Found Find(Game* game)
    {
        Found f;
        for (int i = 1; i < kMaxEdicts && !f.prop; ++i)
        {
            void* e = game->ServerEntityByIndex(i);
            C_BaseEntity* c = e ? game->GetClientEntity(i) : nullptr;
            const char* model = c ? game->GetEntityModelName(c) : nullptr;
            if (!model || !std::strstr(model, kModel))
                continue;
            const int train = ParentOf(e);
            if (train && IsClass(game->ServerEntityByIndex(train), "CFuncTrackTrain"))
            {
                f.prop = i;
                f.train = train;
            }
        }
        for (int i = 1; i < kMaxEdicts && f.prop && !f.trigger; ++i)
        {
            void* e = game->ServerEntityByIndex(i);
            if (e && IsClass(e, "CTriggerMultiple") && ParentOf(e) == f.train)
                f.trigger = i;
        }
        return f.trigger ? f : Found{};
    }
}

bool PushCart::Pose::Reach(const Vector& hand, int taken, int& h) const
{
    h = -1;
    float best = kReachHu * kReachHu;
    for (int i = 0; i < 2; ++i)
    {
        const float d = (hand - handle[i]).LengthSqr();
        if (i != taken && d < best)
        {
            best = d;
            h = i;
        }
    }
    return h >= 0;
}

void PushCart::Frame(Game* game, bool on)
{
    int prop = 0;
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        if (on && g_Free)
            prop = g_Found.prop;
    }
    Pose p;
    bool ok = false;
    C_BaseEntity* ent = prop && game ? game->GetClientEntity(prop) : nullptr;
    const char* model = ent ? game->GetEntityModelName(ent) : nullptr;
    QAngle ang{};
    const bool cart = model && std::strstr(model, kModel);
    const bool placed = cart && Game::GetEntityPlace(ent, p.origin, ang) && std::isfinite(p.origin.x) && std::isfinite(p.origin.y) && std::isfinite(p.origin.z);
    if (placed)
    {
        const float a = ang.y * 0.0174532925f;
        p.index = prop;
        p.ahead = Vector(cosf(a), sinf(a), 0.f);
        p.left = Vector(-sinf(a), cosf(a), 0.f);
        for (int i = 0; i < 2; ++i)
            p.handle[i] = p.origin + p.ahead * kBarX + p.left * (i == 0 ? kBarY : -kBarY) + Vector(0.f, 0.f, kBarZ);
        ok = true;
    }
    std::lock_guard<std::mutex> lock(g_Lock);
    g_Ok = ok;
    if (cart)
        g_Lost = !placed;
    if (ok)
        g_Pose = p;
}

bool PushCart::HandleCommand(const char* cmd)
{
    if (!cmd || std::strcmp(cmd, "bmvr_cart_where") != 0)
        return false;
    std::lock_guard<std::mutex> lock(g_Lock);
    Game::logMsg("Cart: train at (%.1f,%.1f,%.1f)", g_TrainAt.x, g_TrainAt.y, g_TrainAt.z);
    return true;
}

bool PushCart::Now(Pose& p)
{
    std::lock_guard<std::mutex> lock(g_Lock);
    if (g_Ok)
        p = g_Pose;
    return g_Ok;
}

void PushCart::Hands(const Vector* const at[2], const int bar[2], const bool fresh[2])
{
    static float s_start[2] = {}, s_last[2] = {}, s_speed[2] = {};   // along the way: ahead of the bar at the grab; the hand, last time
    static bool s_was[2] = {};
    static double s_t = 0.0, s_rolled = 0.0;
    static float s_rest = 0.f;   // the train's place less the drawn cart's while it stands
    const double t = Seconds();
    const float dt = static_cast<float>(t - s_t);
    std::lock_guard<std::mutex> lock(g_Lock);
    const bool any = g_Ok && (at[0] || at[1]);
    if (!any)
    {
        s_was[0] = s_was[1] = false;
        s_t = t;
        g_Held = false;
        g_Want = 0.f;
        return;
    }
    if (dt < 0.001f)
        return;   // (two commands at once: no speed to read)
    float ahead = 0.f, speed = 0.f;
    int n = 0;
    for (int h = 0; h < 2; ++h)
    {
        if (!at[h] || bar[h] < 0 || bar[h] > 1)
        {
            s_was[h] = false;
            continue;
        }
        const float place = at[h]->Dot(g_Pose.ahead);
        const float off = place - g_Pose.handle[bar[h]].Dot(g_Pose.ahead);
        if (fresh[h] || !s_was[h])
        {
            s_start[h] = off;
            s_speed[h] = 0.f;
        }
        else if (dt < 0.25f)
            s_speed[h] += ((place - s_last[h]) / dt - s_speed[h]) * (1.f - expf(-dt / kHandSmoothSec));
        s_last[h] = place;
        s_was[h] = true;
        ahead += off - s_start[h];
        speed += s_speed[h];
        ++n;
    }
    s_t = t;
    g_Held = n > 0;
    if (!n)
    {
        g_Want = 0.f;
        return;
    }
    // Two hands: as far as both together. Forward only, as the map's cart.
    ahead /= static_cast<float>(n);
    speed /= static_cast<float>(n);
    if (fabsf(ahead) < 0.8f && speed < kLeast)
        ahead = 0.f;   // resting on the bar
    // The drawn cart is ~0.1 s late. Rolling, the drawn one stays with the hands; once they slow down the game's own
    // must not run past them by that much (headless 2027-01-01: 19 units after a stop at 80 u/s).
    const float lead = (g_TrainAt - g_Pose.origin).Dot(g_Pose.ahead);
    if (g_Sent > 0.f)
        s_rolled = t;
    else if (t - s_rolled > 0.3)
        s_rest = lead;
    g_Want = std::clamp(speed < 0.6f * g_Sent ? speed + (ahead - (lead - s_rest)) * kBrakeFollow : speed + ahead * kFollow, 0.f, g_MaxSpeed);
    // Walking on: as fast as the walk, the hands kept on the bars.
    if (g_Walk > 0.f)
        g_Want = std::clamp(std::max(g_Want, g_Walk + ahead * kFollow), 0.f, g_MaxSpeed);
    static int s_logs = 0;
    static double s_logT = 0.0;
    if (g_Want > 0.f && t - s_logT > 0.25 && s_logs < 120)
    {
        ++s_logs;
        s_logT = t;
        Game::logMsg("Cart: %d hand(s) %.1f units ahead of the bar at %.0f u/s, walk %.0f, wanted %.0f u/s, drawn at (%.1f,%.1f)", n, ahead, speed, g_Walk, g_Want, g_Pose.origin.x, g_Pose.origin.y);
    }
}

Vector PushCart::Walk(const Vector& wish, const Vector& body)
{
    static bool s_was = false;
    static float s_gap = 0.f;
    std::lock_guard<std::mutex> lock(g_Lock);
    g_Walk = 0.f;
    if (!g_Ok || !g_Held)
    {
        s_was = false;
        return wish;
    }
    const float gap = (g_TrainAt - body).Dot(g_Pose.ahead);
    if (!s_was)
        s_gap = gap + kWalkGapHu;
    s_was = true;
    const float along = wish.Dot(g_Pose.ahead);
    if (along < 20.f)
    {
        s_gap = gap + kWalkGapHu;   // stepped back or aside: from there
        return wish;
    }
    g_Walk = std::min(along, g_MaxSpeed);
    const float most = std::max(0.f, g_Sent + (gap - s_gap) * kGapFollow);
    return along > most ? wish - g_Pose.ahead * (along - most) : wish;
}

void PushCart::ServerTick(Game* game, void* player, bool on)
{
    using namespace ServerDataMap;
    static double s_scan = 0.0, s_t = 0.0, s_slow = 0.0, s_still = 0.0;
    static float s_speed = 0.f, s_sent = 0.f;
    static Vector s_at{};
    static bool s_ended = false;
    static int s_logs = 0;
    const double t = Seconds();
    const float dt = std::clamp(static_cast<float>(t - s_t), 0.f, 0.1f);
    s_t = t;

    Found f;
    float want = 0.f;
    {
        std::lock_guard<std::mutex> lock(g_Lock);
        f = g_Found;
        want = g_Held ? g_Want : 0.f;
        if (on && g_Lost)
        {
            static bool s_told = false;
            if (!s_told)
                Game::noteMissingOffset("client GetAbsOrigin / GetAbsAngles (test chamber cart)");
            s_told = true;
            on = false;
        }
        if (!g_Held)
            s_ended = false;   // (something was in the way: try again)
    }
    auto forget = [&]() {
        std::lock_guard<std::mutex> lock(g_Lock);
        g_Found = Found{};
        g_Free = g_Ok = g_Held = false;
        g_Want = g_Sent = 0.f;
        s_speed = s_sent = 0.f;
        s_ended = false;
        s_slow = s_still = 0.0;
    };
    if (!game || !player)
    {
        forget();
        return;
    }
    void* train = f.train ? game->ServerEntityByIndex(f.train) : nullptr;
    void* trigger = f.trigger ? game->ServerEntityByIndex(f.trigger) : nullptr;
    void* prop = f.prop ? game->ServerEntityByIndex(f.prop) : nullptr;
    // Still the same three (a map change or a loaded save puts others there).
    if (f.prop && (!IsClass(train, "CFuncTrackTrain") || !IsClass(trigger, "CTriggerMultiple") || ParentOf(trigger) != f.train || ParentOf(prop) != f.train))
    {
        forget();
        f = Found{};
    }
    if (!f.prop)
    {
        if (t - s_scan < 1.0)
            return;
        s_scan = t;
        f = Find(game);
        if (!f.prop)
            return;
        train = game->ServerEntityByIndex(f.train);
        trigger = game->ServerEntityByIndex(f.trigger);
        prop = game->ServerEntityByIndex(f.prop);
        if (s_logs++ < 40)
            Game::logMsg("Cart: prop %d on train %d, walked into by trigger %d", f.prop, f.train, f.trigger);
        std::lock_guard<std::mutex> lock(g_Lock);
        g_Found = f;
    }

    const void* tm = DataMapOf(train);
    Vector at{};
    float most = 0.f;
    if (!tm || !ReadAt(train, FindField(tm, "m_vecAbsOrigin", kFieldPositionVector), at))
        return;
    if (!ReadAt(train, FindField(tm, "m_maxSpeed", kFieldFloat), most) || !(most > 1.f && most < 2000.f))
        most = 150.f;
    const bool rolls = ParentOf(train) == 0;   // off its lift

    bool disabled = true;
    const void* gm = DataMapOf(trigger);
    if (rolls && gm && ReadAt(trigger, FindField(gm, "m_bDisabled", kFieldBoolean), disabled) && disabled != on)
    {
        // Not by hand (the row was changed): the map's way again.
        VR::SendEntityInput(trigger, on ? "Disable" : "Enable", player);
        if (on)
            VR::SendEntityInput(train, "Stop", player);   // the player stood in it already
        if (s_logs++ < 40)
            Game::logMsg("Cart: free to roll, walking into it %s", on ? "does nothing (by hand)" : "moves it");
    }
    {
        Vector me{};
        const void* m = DataMapOf(player);
        const bool near_ = m && ReadAt(player, FindField(m, "m_vecAbsOrigin", kFieldPositionVector), me) && (me - at).LengthSqr() < kNearHu * kNearHu;
        std::lock_guard<std::mutex> lock(g_Lock);
        g_Free = rolls && on && near_;
        g_MaxSpeed = most;
        g_TrainAt = at;
    }
    if (!rolls || !on || s_ended)
        return;

    s_speed = want > s_speed ? std::min(want, s_speed + kSpeedUp * dt) : std::max(want, s_speed - kSlowDown * dt);
    if (s_speed >= kLeast)
        s_slow = t;
    float send = s_speed >= kLeast ? s_speed : t - s_slow < kStandSec && s_sent > 0.f ? kLeast : 0.f;
    if (s_sent > 0.f && (at - s_at).LengthSqr() < 0.01f * 0.01f)
    {
        if (t - s_still > kEndSec)
        {
            s_ended = true;
            send = 0.f;
        }
    }
    else
    {
        s_at = at;
        s_still = t;
    }
    if (send == s_sent || (send > 0.f && s_sent > 0.f && fabsf(send - s_sent) < 1.f))
        return;
    if (send > 0.f)
        VR::SendEntityInput(train, "SetSpeed", send / most, player);
    else
        VR::SendEntityInput(train, "Stop", player);
    if (((send > 0.f) != (s_sent > 0.f) || s_ended) && s_logs++ < 60)
        Game::logMsg("Cart: %s at (%.1f,%.1f,%.1f)", s_ended ? "at the end of its track" : send > 0.f ? "rolls" : "stands", at.x, at.y, at.z);
    s_sent = send;
    std::lock_guard<std::mutex> lock(g_Lock);
    g_Sent = send;
}
