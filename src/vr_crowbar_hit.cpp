// What the crowbar hits is what the bar touched (user 2027-01-01: it struck the unseen front of an open gun rack that
// hands and guns go into). UpdateCrowbarMelee finds the contact with the mod's own rules, then presses attack; the
// game's swing (CBlackMesaBaseWeaponMelee, in server.dll and predicted in client.dll) then looked again by itself: a
// line, then a 32 u box, from the eyes, which know nothing of those rules and meet whatever is in between first.
// Only those two calls in the swing are redirected, no other trace of the game. An attack without a VR contact
// (a trigger press) stays the game's own.
#include "vr_crowbar_hit.h"
#include "vr_carry_weapon.h"
#include "vr_ladder_rungs.h"
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "hooks.h"

#include <cstring>

namespace
{
    typedef void(__cdecl* tTraceLine)(const Vector*, const Vector*, unsigned, IHandleEntity*, int, CGameTrace*);
    typedef void(__cdecl* tTraceHull)(const Vector*, const Vector*, const Vector*, const Vector*, unsigned, IHandleEntity*, int, CGameTrace*);
    typedef void(__thiscall* tFilterCtor)(void*, IHandleEntity*, int, void*);

    struct Side
    {
        const char* name;
        const char* code;      // start of the swing, the same in both supported builds
        int line, hull;        // its two calls
        tTraceLine traceLine = nullptr;
        tTraceHull traceHull = nullptr;
        tFilterCtor filterCtor = nullptr;
        IEngineTrace* trace = nullptr;
    };
    Side g_Server{ "server", "558BEC81EC00010000A1????????33C58945FC8B450856578BF18945A4E8????????8BF885FF0F84", 0x166, 0x19A };
    Side g_Client{ "client", "558BEC81EC80000000A1????????33C58945FC538B5D0856578BF1E8????????8BF885FF0F84????????85DB75", 0x143, 0x177 };

    // The game's own rules for the swing (CTraceFilterSimple, made by its constructor), and the props hands go through.
    class Filter : public CTraceFilter
    {
    public:
        Filter(const Side& s, IHandleEntity* skip, int group) : CTraceFilter(skip, group) { s.filterCtor(m_Game, skip, group, nullptr); }
        bool ShouldHitEntity(IHandleEntity* e, int mask) override
        {
            if (bmvr::staticprops::IndexOf(e) >= 0)
                return !bmvr::staticprops::IsMisplaced(e);
            using tShould = bool(__thiscall*)(void*, IHandleEntity*, int);
            return reinterpret_cast<tShould>((*static_cast<void***>(static_cast<void*>(m_Game)))[0])(m_Game, e, mask);
        }
        TraceType GetTraceType() const override
        {
            return bmvr::staticprops::HasMisplaced() ? TraceType::TRACE_EVERYTHING_FILTER_PROPS : TraceType::TRACE_EVERYTHING;
        }

    private:
        void* m_Game[4]{};
    };

    bool Contact(VR::MeleeContact& c) { return Hooks::m_VR && Hooks::m_VR->m_IsVREnabled && Hooks::m_VR->TryGetMeleeContact(c); }

    void LineFor(Side& s, const Vector* from, const Vector* to, unsigned mask, IHandleEntity* skip, int group, CGameTrace* tr)
    {
        VR::MeleeContact c;
        if (!Contact(c))
            return s.traceLine(from, to, mask, skip, group, tr);
        Filter filter(s, skip, group);
        const auto run = [&](const Vector& a, const Vector& b, float half) {
            Ray_t ray;
            if (half > 0.f)
                ray.Init(a, b, Vector(-half, -half, -half), Vector(half, half, half));
            else
                ray.Init(a, b);
            s.trace->TraceRay(ray, mask, &filter, tr);
            return tr->fraction < 1.f && tr->m_pEnt;
        };
        // At the contact: into what was touched, then along the swing, then with the bar's thickness; last the game's way.
        const char* how = "at the bar";
        if (!run(c.at - c.into * 1.f, c.at + c.into * c.reach, 0.f) && !run(c.at - c.swing * 4.f, c.at + c.swing * c.reach, 0.f)
            && !run(c.at - c.into * 1.f, c.at + c.into * c.reach, 3.f))
            how = run(*from, *to, 0.f) || run(*from, *to, 16.f) ? "from the eyes" : "nothing";
        static int s_logs = 0;
        if (s_logs++ < 60)
            Game::logMsg("Crowbar strike (%s): %s, contact (%.1f %.1f %.1f), hit (%.1f %.1f %.1f) %s", s.name, how,
                c.at.x, c.at.y, c.at.z, tr->endpos.x, tr->endpos.y, tr->endpos.z, tr->surface.name ? tr->surface.name : "?");
    }
    void HullFor(Side& s, const Vector* from, const Vector* to, const Vector* mins, const Vector* maxs, unsigned mask, IHandleEntity* skip,
        int group, CGameTrace* tr)
    {
        // With a contact the line above has looked everywhere: its miss (still in tr) stands.
        if (VR::MeleeContact c; !Contact(c))
            s.traceHull(from, to, mins, maxs, mask, skip, group, tr);
    }
    void __cdecl ServerLine(const Vector* a, const Vector* b, unsigned m, IHandleEntity* e, int g, CGameTrace* t) { LineFor(g_Server, a, b, m, e, g, t); }
    void __cdecl ClientLine(const Vector* a, const Vector* b, unsigned m, IHandleEntity* e, int g, CGameTrace* t) { LineFor(g_Client, a, b, m, e, g, t); }
    void __cdecl ServerHull(const Vector* a, const Vector* b, const Vector* n, const Vector* x, unsigned m, IHandleEntity* e, int g, CGameTrace* t) { HullFor(g_Server, a, b, n, x, m, e, g, t); }
    void __cdecl ClientHull(const Vector* a, const Vector* b, const Vector* n, const Vector* x, unsigned m, IHandleEntity* e, int g, CGameTrace* t) { HullFor(g_Client, a, b, n, x, m, e, g, t); }

    unsigned char* CallTarget(unsigned char* call)
    {
        int rel = 0;
        std::memcpy(&rel, call + 1, 4);
        return *call == 0xE8 ? call + 5 + rel : nullptr;
    }
    bool Redirect(unsigned char* call, const void* to)
    {
        DWORD old = 0;
        if (!VirtualProtect(call, 5, PAGE_EXECUTE_READWRITE, &old))
            return false;
        const int rel = static_cast<int>(static_cast<const unsigned char*>(to) - (call + 5));
        std::memcpy(call + 1, &rel, 4);
        VirtualProtect(call, 5, old, &old);
        FlushInstructionCache(GetCurrentProcess(), call, 5);
        return true;
    }
    void InstallSide(Side& s, HMODULE mod, IEngineTrace* trace, const void* line, const void* hull)
    {
        static const unsigned char kHelper[] = { 0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08 };
        unsigned char* fn = trace ? bmvr::FindUniqueCode(mod, s.code) : nullptr;
        unsigned char* l = fn ? CallTarget(fn + s.line) : nullptr;
        unsigned char* h = fn ? CallTarget(fn + s.hull) : nullptr;
        // The line helper makes its filter at +0x3A.
        unsigned char* ctor = l && h && !std::memcmp(l, kHelper, sizeof kHelper) && !std::memcmp(h, kHelper, sizeof kHelper) ? CallTarget(l + 0x3A) : nullptr;
        if (ctor)
        {
            s.trace = trace;
            s.traceLine = reinterpret_cast<tTraceLine>(l);
            s.traceHull = reinterpret_cast<tTraceHull>(h);
            s.filterCtor = reinterpret_cast<tFilterCtor>(ctor);
            if (Redirect(fn + s.hull, hull) && Redirect(fn + s.line, line))
            {
                Game::logMsg("Crowbar strike (%s): hits what the bar touched, swing 0x%X", s.name, static_cast<unsigned>(fn - reinterpret_cast<unsigned char*>(mod)));
                return;
            }
        }
        Game::logMsg("Crowbar strike (%s): the swing is not as traced, it hits what the game finds from the eyes", s.name);
        Game::noteMissingOffset(s.name[0] == 's' ? "crowbar strike (server)" : "crowbar strike (client)");
    }
}

void CrowbarHit::Install(HMODULE server, HMODULE client)
{
    static bool s_done = false;
    if (s_done || !server || !client || !Hooks::m_Game)
        return;
    s_done = true;
    InstallSide(g_Server, server, Hooks::m_Game->m_EngineTraceServer, reinterpret_cast<const void*>(&ServerLine), reinterpret_cast<const void*>(&ServerHull));
    InstallSide(g_Client, client, Hooks::m_Game->m_EngineTrace, reinterpret_cast<const void*>(&ClientLine), reinterpret_cast<const void*>(&ClientHull));
}
