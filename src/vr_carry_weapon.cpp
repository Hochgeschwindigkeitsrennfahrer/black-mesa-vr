// The weapon stays out while the other hand carries a prop (user 2026-12-25: "not hide the weapons automatically and
// rather require you to switch to empty hands, like in Half-Life: Alyx").
//
// What the game does (server.dll, stable 26768221, disassembled 2026-12-25; the Source SDK's CPlayerPickupController):
//  - Init 0x4719F0 (player, prop) puts the active weapon away (Holster, weapon vtable +0x434: EF_NODRAW) and hides the
//    weapon part of the HUD (m_Local.m_iHideHUD bit 0, player +0x8F8);
//  - each tick CBasePlayer::PostThink 0x2322C0 calls the controller's Use (vtable +0x1A8, 0x472C10), but only with no
//    visible weapon: else ClearUseEntity 0x22A700, the prop drops. Use throws it with IN_ATTACK, drops it with IN_ATTACK2;
//  - ItemPostFrame (CBlackMesaPlayer 0x480670, vtable +0x68C, called by PostThink; base 0x12D420) leaves the weapon out as
//    long as m_hUseEntity (+0xB48) is set;
//  - Shutdown 0x472040 (thrown) takes it out again (Deploy, +0x430);
//  - Weapon_CanSwitchTo 0x47DD60 refuses with a prop held (vtable +0x7F0 = GetPlayerHeldEntity 0x471710: m_hUseEntity).
// So: no active weapon while Init and Shutdown look for one, EF_NODRAW only for PostThink's look at it, no use entity for
// the weapon's own turn and for the switch's question. Nothing of it is there outside these calls, so the client and a save never see it. The fire
// buttons go to the weapon only.
//
// Since 2026-12-27 the mod holds what the hands take, so Init hands the prop over (VR::CarryFromGame) and none of the rest
// happens. The rest is for a prop the mod could not take: the game carries that one, with the weapon out.
//
// No addresses in offsets.h: that needs the newest beta's DLLs too (gen_offset_checks.py). The functions are found by RTTI
// class name + slot and by the calls in them, and each must have the traced code, which also holds every offset used here.
// TODO: move them to offsets.h with the next port, when both builds' DLLs are at hand.
#include "bmvr_prof.h"
#include "vr_carry_weapon.h"
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "hooks.h"
#include "offsets.h"
#include "offset_checks.h"
#include "bmvr_seh.h"
#include "sdk/in_buttons.h"

#include <cstring>

namespace
{
    constexpr int kUseEntity = 0xB48, kActiveWeapon = 0x848, kHideHud = 0x8F8;   // CBasePlayer
    constexpr int kButtons = 0xAD8;                                              // m_nButtons, then pressed, released
    constexpr int kEffects = 0xC4;                                               // CBaseEntity m_fEffects
    constexpr int kControllerPlayer = 0x23E0;
    constexpr int kUseSlot = 0x1A8, kPostThinkSlot = 0x58C, kItemPostFrameSlot = 0x68C;
    constexpr uint32_t kNoDraw = 0x20, kNoHandle = 0xFFFFFFFFu, kHideWeapons = 1;
    constexpr int kAttacks = IN_ATTACK | IN_ATTACK2;

    typedef void(__thiscall* tInit)(void*, void* player, void* prop);
    typedef void(__thiscall* tShutdown)(void*, int thrown);
    typedef void(__thiscall* tThink)(void*);
    Hook<tInit> hkInit;
    Hook<tShutdown> hkShutdown;
    Hook<tThink> hkPostThink, hkItemPostFrame;

    bool g_On = false;
    void* g_ControllerVtable = nullptr;
    char** g_EntityList = nullptr;   // the game's pointer to its handle table: { ?, entity, serial, ? } per entry

    // PostThink is running with a prop carried and the weapon out. Server thread only.
    struct Tick
    {
        char* weapon = nullptr;      // EF_NODRAW lent to it
        char* player = nullptr;
        int fire = 0;                // the fire buttons kept from the prop
        void GiveBack()
        {
            BMVR_TRY
            {
                if (weapon)
                    *reinterpret_cast<uint32_t*>(weapon + kEffects) &= ~kNoDraw;
                if (player)
                    *reinterpret_cast<int*>(player + kButtons) |= fire;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
            weapon = player = nullptr;
            fire = 0;
        }
    } g_Tick;

    uint32_t& Dword(void* ent, int off) { return *reinterpret_cast<uint32_t*>(static_cast<char*>(ent) + off); }

    char* FromHandle(uint32_t h)
    {
        char* ent = nullptr;
        BMVR_TRY
        {
            const char* entry = h != kNoHandle && *g_EntityList ? *g_EntityList + (h & 0x1FFF) * 16 : nullptr;
            if (entry && *reinterpret_cast<const uint32_t*>(entry + 8) == h >> 13)
                ent = *reinterpret_cast<char* const*>(entry + 4);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { ent = nullptr; }
        return ent;
    }

    // The player's weapon when it is out (also behind the mod's own empty hands). Not the satchel in both hands
    // (VrSatchelHands): the bag is in the hand that carries, the game puts it away.
    char* WeaponOut(void* player)
    {
        char* weapon = nullptr;
        BMVR_TRY
        {
            weapon = player ? FromHandle(Dword(player, kActiveWeapon)) : nullptr;
            if (weapon && (Dword(weapon, kEffects) & kNoDraw))
                weapon = nullptr;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { weapon = nullptr; }
        VR* vr = Hooks::m_VR;
        return weapon && vr && vr->m_IsVREnabled && !vr->SatchelHandsActive() ? weapon : nullptr;
    }

    bool Carries(void* player)
    {
        bool is = false;
        BMVR_TRY
        {
            char* use = FromHandle(Dword(player, kUseEntity));
            is = use && *reinterpret_cast<void**>(use) == g_ControllerVtable;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { is = false; }
        return is;
    }

    void __fastcall dInit(void* self, void*, void* player, void* prop)
    {
        BMVR_PROF("hook dInit");
        // The mod holds what the hands take (vr_carry.cpp). The game's own ends as its Init does when it may not go on: no
        // player and no prop in it yet, so it only removes itself.
        if (g_On && Hooks::m_VR && Hooks::m_VR->CarryFromGame(prop))
        {
            hkShutdown.fOriginal(self, 0);
            return;
        }
        const bool out = WeaponOut(player) != nullptr;
        const uint32_t weapon = out ? Dword(player, kActiveWeapon) : 0, hud = out ? Dword(player, kHideHud) : 0;
        if (out)
            Dword(player, kActiveWeapon) = kNoHandle;
        hkInit.fOriginal(self, player, prop);
        if (!out)
            return;
        Dword(player, kActiveWeapon) = weapon;
        Dword(player, kHideHud) = (Dword(player, kHideHud) & ~kHideWeapons) | (hud & kHideWeapons);
        static int s_logs = 0;
        if (s_logs++ < 3)
            Game::logMsg("Carry: the weapon stays out%s", Hooks::m_VR->EmptyHands() ? " (behind empty hands)" : "");
    }

    void __fastcall dShutdown(void* self, void*, int thrown)
    {
        BMVR_PROF("hook dShutdown");
        g_Tick.GiveBack();
        void* player = nullptr;
        [&] {   // on its own: BMVR_PROF and BMVR_TRY do not go together in one function
            BMVR_TRY { player = *reinterpret_cast<void**>(static_cast<char*>(self) + kControllerPlayer); }
            __except (EXCEPTION_EXECUTE_HANDLER) { player = nullptr; }
        }();
        const bool out = WeaponOut(player) != nullptr;
        const uint32_t weapon = out ? Dword(player, kActiveWeapon) : 0;
        if (out)
            Dword(player, kActiveWeapon) = kNoHandle;
        hkShutdown.fOriginal(self, thrown);
        if (out)
            Dword(player, kActiveWeapon) = weapon;
    }

    void __fastcall dPostThink(void* player, void*)
    {
        BMVR_PROF("hook dPostThink");
        if (Carries(player))
        {
            if (char* weapon = WeaponOut(player))
            {
                g_Tick.weapon = weapon;
                g_Tick.player = static_cast<char*>(player);
                Dword(weapon, kEffects) |= kNoDraw;
                g_Tick.fire = static_cast<int>(Dword(player, kButtons)) & kAttacks;
                Dword(player, kButtons) &= ~static_cast<uint32_t>(kAttacks);
            }
        }
        hkPostThink.fOriginal(player);
        g_Tick.GiveBack();   // died: no ItemPostFrame
    }

    void __fastcall dItemPostFrame(void* player, void*)
    {
        BMVR_PROF("hook dItemPostFrame");
        if (!g_Tick.weapon || g_Tick.player != player)
        {
            hkItemPostFrame.fOriginal(player);
            return;
        }
        g_Tick.GiveBack();
        const uint32_t use = Dword(player, kUseEntity);
        Dword(player, kUseEntity) = kNoHandle;
        hkItemPostFrame.fOriginal(player);
        if (Dword(player, kUseEntity) == kNoHandle)
            Dword(player, kUseEntity) = use;
    }

    const unsigned char* CallTarget(const unsigned char* call)
    {
        int rel = 0;
        std::memcpy(&rel, call + 1, 4);
        return call + 5 + rel;
    }

    // nullptr = found; else what was not as traced.
    const char* Find(HMODULE server, unsigned char*& init, unsigned char*& shutdown, unsigned char*& postThink, unsigned char*& items)
    {
        using bmvr::CodeMatches;
        auto** controller = static_cast<unsigned char**>(bmvr::FindClassVtable(server, ".?AVCPlayerPickupController@@"));
        auto** player = static_cast<unsigned char**>(bmvr::FindClassVtable(server, ".?AVCBlackMesaPlayer@@"));
        if (!controller || !player)
            return "class";
        const unsigned char* use = controller[kUseSlot / 4];
        // ... player = [esi+0x23E0]; m_nButtons & IN_ATTACK2; & IN_ATTACK: Shutdown(true)
        if (!CodeMatches(use, "558BEC83EC2456578B7D088BF185FF74??8B078BCF8B805C010000FFD084C075??33FF8B96E02300003BFA0F85????????8B8EA4230000")
            || !CodeMatches(use + 0x72, "F782D80A0000000800000F85????????")
            || !CodeMatches(use + 0xBE, "8B86E0230000F680D80A0000010F84????????6A018BCEE8????????"))
            return "controller Use";
        shutdown = const_cast<unsigned char*>(CallTarget(use + 0xD5));
        // ... GetActiveWeapon, Deploy, m_iHideHUD &= ~1
        if (!CodeMatches(shutdown, "558BEC83EC1053568BF1578B86A423000083F8FF74??8B0D????????8BF881E7FF1F0000C1E80D03FF3944F90875??8B")
            || !CodeMatches(shutdown + 0x13D, "8B8EE0230000E8????????85C074??8B8EE0230000E8????????8BC88B108B8230040000FFD084C075??8B8EE02300006A00E8????????8BBEE023000081C7F80800008B1F83E3FE391F74"))
            return "controller Shutdown";
        // GetActiveWeapon, CanHolster, Holster, Shutdown(false)
        init = bmvr::FindUniqueCode(server, "558BEC83EC0C568B7508578BF98BCEE8????????85C074??8BCEE8????????8BC88B108B8224040000FFD084C074??8BCEE8????????8BC86A008B108B8234040000FFD084C075??6A008BCFE8????????5F5E8BE55DC208008B450C");
        if (!init || CallTarget(init + 0x4C) != shutdown)
            return "controller Init";
        const unsigned char* active = CallTarget(init + 0xF);
        if (!CodeMatches(active, "8B914808000083FAFF74??A1????????8BCA81E1FF1F0000C1EA0D03C93954C80875??8B44C804C333C0"))
            return "GetActiveWeapon";
        postThink = player[kPostThinkSlot / 4];
        if (!CodeMatches(postThink, "558BEC83EC1456578BF1E8????????8BCEE8????????"))
            return "player PostThink";
        const unsigned char* base = CallTarget(postThink + 0x11);
        // ... m_hUseEntity; weapon m_fEffects bit 5; ItemPostFrame's slot
        if (!CodeMatches(base, "558BEC83EC0C568BF1578B8604010000C1E80CA80174??E8????????")
            || !CodeMatches(base + 0xB6, "8B8E480B000083F9FF0F84????????8B15????????8BC125FF1F0000C1E90D03C0394CC2080F85????????837CC204000F84????????")
            || !CodeMatches(base + 0x120, "8BCEE8????????85C074??8BCEE8????????8B80C4000000C1E805A80175??8BCEE8????????81B8B8040000AC00000075??")
            || !CodeMatches(base + 0x19C, "8B068BCEFF908C060000"))
            return "base PostThink";
        std::memcpy(&g_EntityList, base + 0xC7, 4);   // mov edx, [the entity list]
        items = player[kItemPostFrameSlot / 4];
        if (!CodeMatches(items, "558BEC83EC08568BF1E8????????C745F8????????C745FC????????85F674") || !CodeMatches(items + 0x51, "8BCEE8????????8BCE"))
            return "player ItemPostFrame";
        const unsigned char* itemsBase = CallTarget(items + 0x53);
        if (!CodeMatches(itemsBase, "558BEC83EC105356578BF98B37FF963402000050")
            || !CodeMatches(itemsBase + 0x94, "8B8F480B000083F9FF74??8B15????????8BC125FF1F0000C1E90D03C0394CC20875??837CC2040074??8B078BCFFF9008060000"))
            return "base ItemPostFrame";
        g_ControllerVtable = controller;
        return nullptr;
    }
}

bool CarryWeapon::On() { return g_On; }

CarryWeapon::PropAside::PropAside(void* player)
{
    if (!g_On || !player || !Carries(player) || !WeaponOut(player))
        return;
    m_Player = player;
    m_Use = Dword(player, kUseEntity);
    Dword(player, kUseEntity) = kNoHandle;
}

CarryWeapon::PropAside::~PropAside()
{
    if (m_Player && Dword(m_Player, kUseEntity) == kNoHandle)
        Dword(m_Player, kUseEntity) = m_Use;
}

void CarryWeapon::Install(HMODULE server)
{
    static bool s_done = false;
    if (!server || s_done)
        return;
    s_done = true;
    unsigned char *init = nullptr, *shutdown = nullptr, *postThink = nullptr, *items = nullptr;
    const char* missing = Find(server, init, shutdown, postThink, items);
    if (!missing && (hkInit.createHook(init, &dInit) || hkShutdown.createHook(shutdown, &dShutdown)
            || hkPostThink.createHook(postThink, &dPostThink) || hkItemPostFrame.createHook(items, &dItemPostFrame)))
        missing = "hook";
    // The two that only pass on without the others first.
    if (!missing && (hkItemPostFrame.enableHook() || hkShutdown.enableHook() || hkPostThink.enableHook() || hkInit.enableHook()))
    {
        for (void* p : { hkInit.pTarget, hkPostThink.pTarget, hkShutdown.pTarget, hkItemPostFrame.pTarget })
            MH_DisableHook(p);
        missing = "hook";
    }
    g_On = !missing;
    if (missing)
    {
        Game::logMsg("Carry: weapon out while carrying: off, %s not as traced; the game puts it away", missing);
        Game::noteMissingOffset("weapon out while carrying");
        return;
    }
    const auto rva = [&](const unsigned char* p) { return static_cast<unsigned>(p - reinterpret_cast<unsigned char*>(server)); };
    Game::logMsg("Hook enabled: weapon out while carrying, controller Init 0x%X Shutdown 0x%X, player PostThink 0x%X ItemPostFrame 0x%X",
        rva(init), rva(shutdown), rva(postThink), rva(items));
}
