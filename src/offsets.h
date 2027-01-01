#pragma once
#include "sigscanner.h"
#include "game.h"
#include "offset_checks.h"

// One DLL for several game builds: every address here is the one in the NEWEST supported build
// (public beta 27526170, 2026-12-18). `static inline` constants (not constexpr) are the addresses
// that differ per build: bmvr::SelectGameBuild (src/offset_checks.cpp) recognises each game DLL at
// startup and overwrites them with the values of an older build (stable 26768221, remap rows in
// offsets_checks.inc); the Offset{} defaults go through bmvr::BuildRva. So never copy one into a
// constexpr or a static initialised before SelectGameBuild ran. constexpr = the same in every
// supported build (field offsets, vtable slots; the generator checks the registered ones).

// Signatures verified offline against the installed Steam Black Mesa modules.
// public-beta buildid 25607072 (2026-10-02, "Anomalous Improvements"):
// steam.inf PatchVersion is still 100002, but client/engine/materialsystem
// were rebuilt. Vtable slot numbers held. CMatRenderContext RT-stack fields
// moved +0xC (0x4C/0x40 -> 0x58/0x4C). CMaterialSystem alloc flags moved
// +0x24 (isGameRunning 0x2AA4 -> 0x2AC8, RT-lock 0x2AA0 -> 0x2AC4).

struct Offset
{
    std::string moduleName;
    int offset;
    int address;
    std::string signature;
    int sigOffset;
    bool optional;
    bool valid;

    Offset(std::string moduleName, int currentOffset, std::string signature, int sigOffset = 0, bool optional = false)
        : moduleName(std::move(moduleName))
        , offset(currentOffset)
        , address(0)
        , signature(std::move(signature))
        , sigOffset(sigOffset)
        , optional(optional)
        , valid(false)
    {
        if (!GetModuleHandleA(this->moduleName.c_str()))
            return;
        // The default is the newest build's address: use the running build's.
        currentOffset = bmvr::BuildRva(this->moduleName.c_str(), currentOffset);
        this->offset = currentOffset;

        // A jump at the known offset = the mod's own early hook (GetScreenAspectRatio,
        // GetBackBufferDimensions, GetScreenSize, installed from dllmain before Offsets exists): the
        // offset is right. Scanning on would pick another copy of a short signature (GetScreenSize
        // has 6) and report it as ambiguous.
        if (currentOffset > 0 && !optional
            && *(reinterpret_cast<const unsigned char*>(GetModuleHandleA(this->moduleName.c_str())) + currentOffset) == 0xE9)
        {
            this->address = (int)((uintptr_t)GetModuleHandleA(this->moduleName.c_str()) + this->offset);
            this->valid = true;
            return;
        }

        int newOffset = SigScanner::VerifyOffset(this->moduleName, currentOffset, this->signature, this->sigOffset);
        if (newOffset > 0)
        {
            this->offset = newOffset;
            // The bytes at the known offset no longer match (game update) and the scan found the
            // signature more than once: the nearest match is a guess, so it stays invalid (AGENTS.md rule 3).
            if (SigScanner::s_LastScanHits > 1)
            {
                Game::logMsg("Signature ambiguous in %s (%d matches, nearest 0x%X, was 0x%X), not used%s: %s",
                    this->moduleName.c_str(), SigScanner::s_LastScanHits, newOffset, currentOffset,
                    optional ? " (optional)" : "", this->signature.c_str());
                if (!optional)
                    Game::noteMissingOffset(("ambiguous " + this->moduleName + ": " + this->signature).c_str());
                return;
            }
            Game::logMsg("Signature moved in %s: 0x%X -> 0x%X (unique)", this->moduleName.c_str(), currentOffset, newOffset);
        }
        if (newOffset == -1)
        {
            // A jump at the old offset = the mod's own early hook (GetScreenAspectRatio, GetBackBufferDimensions),
            // not a game update: the bytes were there until MinHook replaced them.
            const auto* at = reinterpret_cast<const unsigned char*>(GetModuleHandleA(this->moduleName.c_str())) + currentOffset;
            if (!optional && currentOffset > 0 && *at == 0xE9)
                return;
            Game::logMsg("Signature not found in %s%s: %s", this->moduleName.c_str(), optional ? " (optional)" : "",
                this->signature.c_str());
            if (!optional)
                Game::noteMissingOffset((this->moduleName + ": " + this->signature).c_str());
            return;
        }
        this->address = (int)((uintptr_t)GetModuleHandleA(this->moduleName.c_str()) + this->offset);
        this->valid = this->address != 0;
    }
};

class Offsets
{
public:
    // CBlackMesaViewRender IViewRender vtable slot 6. 3-arg thiscall
    // (CViewSetup&, nClearFlags, whatToDraw), ret 0xC.
    // 0x207730 matches a nearby helper whose callers push floats — not RenderView.
    Offset RenderView{ "client.dll", 0x205210,
        "55 8B EC 81 EC DC 02 00 00 A1 ? ? ? ? 33 C5 89 45 FC 53 8B 5D 08 56" };

    Offset g_pClientMode{ "client.dll", 0x1604D6,
        "56 57 8B F9 8B 0D ? ? ? ? 8B 01 FF 50 24", 6 };

    // engine_post material proxy bind: copies two global float[4]s into
    // $FXAAInternalC and $FXAAInternalQ (the push imm32s at +15 and +34). Their
    // only filler is skipped because every caller passes 0 for its enable
    // argument, so the mat_fxaa_* cvars never reach the shader.
    Offset EnginePostProxyBind{ "client.dll", 0x1F7650,
        "56 8B F1 8B 4E 04 85 C9 74 0C 8B 01 6A 04 68 ? ? ? ? FF 50 34 8B 4E 08 85 C9 74 0C 8B 01 6A 04 68 ? ? ? ? FF 50 34" };
    static constexpr int kEnginePostBindFxaaC = 15;
    static constexpr int kEnginePostBindFxaaQ = 34;

    Offset CreateMove{ "client.dll", 0x102950,
        "55 8B EC E8 ? ? ? ? 8B C8 85 C9 75 06 B0 01 5D C2 08 00" };

    // FindNearbyVguiScreen(eye, angles, team). cdecl. Only caller is
    // C_BasePlayer::DetermineVguiInputMode. Hover (C_VGuiScreen::ClientThink)
    // uses EyePosition/EyeAngles; clicks need m_nButtonState at +0x6B4, which
    // DetermineVguiInputMode skips when ISurface::IsCursorVisible is true.
    Offset FindNearbyVguiScreen{ "client.dll", 0xEE800,
        "53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC B8 00 00 00" };
    Offset SetVGuiScreenButtonState{ "client.dll", 0xEF110,
        "55 8B EC 8B 4D 08 85 C9 74 09 8B 45 0C 89 81 B4 06 00 00 5D C3" };
    Offset IntersectVguiScreenRay{ "client.dll", 0xEEDC0,
        "55 8B EC 83 EC 48 56 8B F1 8B 06 FF 50 24" };
    static constexpr int kC_VGuiScreen_ButtonState = 0x6B4;
    static constexpr int kC_VGuiScreen_PixelWidth = 0x6A0;
    static constexpr int kC_VGuiScreen_PixelHeight = 0x6A4;
    static constexpr int kC_VGuiScreen_PanelPtr = 0x72C;
    // IClientMode* in client.dll .data. C_VGuiScreen::ClientThink 0xFB7F0.
    static inline int kClientModeGlobalRva = 0x6DB098; // beta 27526170 (was 0x6D9DE0)
    static constexpr int kIClientMode_ActivateInGameVGuiContext = 30;
    // vgui2 VGUI_InputInternal001 as used by ClientThink (no extra GetMouseFocus).
    static constexpr int kVguiVtInternalCursorMoved = 0x108 / 4;
    static constexpr int kVguiVtInternalMousePressed = 0x10C / 4;
    static constexpr int kVguiVtInternalMouseReleased = 0x114 / 4;
    static constexpr int kVguiVtSetMouseCodeState = 0x14C / 4;
    static constexpr int kVguiMouseLeftCode = 0x6B;
    // vgui2.dll VGUI_Panel009 = VPanelWrapper (slot 0 is the destructor), slots from its thunks (2026-11-01).
    static constexpr int kIPanel_GetPosVt = 3;
    static constexpr int kIPanel_SetSizeVt = 4;
    static constexpr int kIPanel_GetSizeVt = 5;
    static constexpr int kIPanel_GetAbsPosVt = 10;
    static constexpr int kIPanel_GetClipRectVt = 11;
    static constexpr int kIPanel_SetVisibleVt = 14;
    static constexpr int kIPanel_IsVisibleVt = 15;
    static constexpr int kIPanel_GetChildCountVt = 17;
    static constexpr int kIPanel_GetChildVt = 18;
    static constexpr int kIPanel_GetParentVt = 20;
    static constexpr int kIPanel_GetNameVt = 37;
    // vguimatsurface.dll VGUI_Surface030 = CMatSystemSurface, both ret 0x10 (0x3E480 / 0x41920 in both builds).
    static constexpr int kISurface_DrawFilledRectVt = 15;
    static constexpr int kISurface_DrawTexturedRectVt = 37;
    // engine.dll IEngineSoundClient003 = CEngineSoundClient, Source 2013 order.
    static constexpr int kIEngineSound_PrecacheSoundVt = 0;
    static constexpr int kIEngineSound_EmitAmbientSoundVt = 11;
    // client.dll IClientNetworkable (C_BaseEntity + 8): `mov eax, <ClientClass>; ret` in C_BlackMesaPlayer.
    static constexpr int kIClientNetworkable_GetClientClassVt = 2;
    static constexpr int kCBasePlayer_GetTeamNumberVt = 0x134;
    static constexpr int kCBasePlayer_EyePositionVt = 0x268;
    static constexpr int kCBasePlayer_EyeAnglesVt = 0x26C;

    // Build 25844216 (2026-10-10): C_BlackMesaViewModel vtable slot 230 (0x398).
    // Register allocation changed, so the 25607072 prologue no longer matches.
    Offset CalcViewModelView{ "client.dll", 0x2A1100,
        "55 8B EC 83 EC 24 53 56 57 8B 7D 08 8B F1 85 FF" };

    // Ghidra client.dll image 0x10000000. FUN_1029d930 (CalcViewModelView)
    // ends in these. FUN_100af720 writes abs origin at this+0x294 and calls
    // FUN_10077220(this,1) to invalidate; FUN_100af600 writes abs angles at
    // this+0x2D0 via FUN_10077220(this,2). Raw field writes skip invalidate,
    // so bones/render origin stay on the camera pivot.
    // Build 25844216 (2026-10-10): both moved -0xE160 from 25607072. Each
    // compares this+0x294 / this+0x2D0 (ucomiss) before writing; the call
    // site checks those bytes. Field offsets themselves did not move.
    static inline int kCBaseEntity_SetAbsOrigin = 0xA1BD0; // beta 27526170 (was 0xA1950)
    static inline int kCBaseEntity_SetAbsAngles = 0xA1AB0; // beta 27526170 (was 0xA1830)
    // C_BaseEntity abs origin written by SetAbsOrigin (Ghidra client FUN_100af720).
    static constexpr int kCBaseEntity_AbsOrigin = 0x294;
    // C_BaseEntity abs angles (m_angAbsRotation): SetAbsAngles (kCBaseEntity_SetAbsAngles,
    // client 0xA1830) compares [esi+0x2D0..0x2D8] (ucomiss) and writes them (fstp
    // [esi+0x2D0]), traced 2026-12-13. The pickup glow draws items at it.
    static constexpr int kCBaseEntity_AbsAngles = 0x2D0;

    // CBaseEntity::EmitSound(name, soundtime=0, duration=NULL). Ghidra
    // FUN_101d80d0 (thiscall). Vanilla HUD uses this for Player.WeaponSelected
    // (common/wpn_select.wav at SNDLVL_75dB — a world emit at the player).
    // The weapon wheel plays weapon_*.Draw on the weapon instead, and HUD
    // ticks go through IEngineSound::EmitAmbientSound (2D).
    static inline int kCBaseEntity_EmitSound = 0x1DB620; // beta 27526170 (was 0x1DAA40)
    static constexpr bool kCBaseEntity_EmitSoundVerified = false;

    // C_BlackMesaPlayer vtable +0x414. Thunk: call EyePosition (+0x268) and
    // return that vector. Distinct from EyePosition (do not hook +0x268 —
    // that moves the camera). Bytes: 55 8B EC 8B 11 FF 75 08 FF 92 68 02 00 00.
    static inline int kCBasePlayer_Weapon_ShootPosition = 0x6E470; // beta 27526170 (was 0x6E250)

    // server.dll CBlackMesaPlayer vtable +0x23C. Same thunk onto EyePosition
    // at +0x230. Bytes: 55 8B EC 8B 11 FF 75 08 FF 92 30 02 00 00.
    static inline int kCBasePlayer_Weapon_ShootPosition_Server = 0x11E580; // beta 26627981 (26234270: 0x11E520)

    // server.dll CBasePlayer vtable +0x474 = FUN_10077240. CGrabController::
    // UpdateObject (FUN_10470da0) uses this as the hold origin, not +0x23C.
    // Bytes: 55 8B EC 83 EC 24 57 8B F9 8D 4D E8 6A 00 51 6A 00 8B 07 8B CF
    // FF 90 4C 02 00 00. Hold distance is 2*radius + 24 (DAT_105db264).
    static inline int kCBasePlayer_GrabHoldOrigin_Server = 0x77330; // beta 26627981 (26234270: 0x772D0)

    // server.dll CBlackMesaPlayer vtable +0x474: `push [ebp+8]; call <eye
    // position>; ret 4`. Bullet weapons read their shot origin from this slot.
    // Beta 25844216: the only thunk at slot +0x474 of the two BM player
    // vtables (0x1067C7D8, 0x107268F0); stable 19042901 had it at 0x47C810.
    // Bytes: 55 8B EC FF 75 08 E8 ?? ?? ?? ?? 8B 45 08 5D C2 04 00.
    static inline int kBlackMesaPlayer_ShootSource_Server = 0x47E140; // beta 27526170 (was 0x47DE30)

    // server.dll CGrabController::SetTargetPosition FUN_10470990.
    // UpdateObject writes the hold point here after 2*radius+24. Bytes:
    // 55 8B EC 8B 45 08 8B D1 D9 00 D9 5A 04. ret 8.
    // client.dll C_BlackMesaPlayer::GetShootAngles, vtable slot 0x9D (RTTI .?AVC_BlackMesaPlayer@@),
    // beta 26234270. Was a server-byte pattern scan that never matched the client.
    static inline int kC_BlackMesaPlayer_GetShootAngles = 0x25F860; // beta 27526170 (was 0x25E9A0)
    static inline int kCGrabController_SetTargetPosition = 0x4722C0; // beta 27526170 (was 0x471FB0)
    // Return address of UpdateObject's SetTargetPosition call. Its caller frame
    // (stable 26768221): pos = ebp-0x108, angles = ebp-0x120, and the carry
    // radius R = |prop extent along the view| + player hull Length2D at
    // ebp-0xC4 (= pos+0x44). The game keeps the hold point >= R from the
    // player's centre line; the VR hold point (dGrabSetTarget) does the same.
    static inline uint32_t kGrabUpdateObjectSetTargetReturnRva = 0x472F05; // beta 27526170 (was 0x472BF5)
    static constexpr int kGrabSetTargetPosToRadius = 0x44;
    static constexpr int kGrabSetTargetPosToAngles = -0x18;
    // server.dll CBasePlayer::PlayerUse (stable 26768221, disassembled
    // 2026-11-24): thiscall, no args; early out unless IN_USE (0x20) is in
    // m_nButtons 0xAD8 | m_afButtonPressed 0xADC | m_afButtonReleased 0xAE0;
    // FindUseEntity = vtable +0x6BC, then ObjectCaps (+0x98) and
    // AcceptInput("Use", this, this, variant_t{0,0,0, eh -1, FIELD_VOID}, useType)
    // (+0x9C; useType ONOFF 1 / TOGGLE 3, release 0).
    static inline int kCBasePlayer_PlayerUse_Server = 0x12D9C0;
    // server.dll CBlackMesaPlayer::PlayerUse, the override the game runs (stable
    // 26768221, traced 2026-12-13): CBlackMesaPlayer vtable rva 0x727D48 (RTTI)
    // slot +0x6B4 = 0x479110, where CBasePlayer's vtable (0x64D67C) +0x6B4 holds
    // kCBasePlayer_PlayerUse_Server (ptr at 0x64DD30); it never calls that base.
    // Same press logic: IN_USE test on 0xAD8|0xADC|0xAE0 at +0x0B, FindUseEntity
    // +0x6BC (+0x1C9), ObjectCaps `test al,0x50` on a press (+0x23B), then
    // AcceptInput +0x9C with useType 3 (+0x27E) and the press cleared from 0xADC.
    // Before this the free-hand Use / pointed carry ran only in the base hook
    // (never called; user 2026-12-13: a lit prop, Use took another one).
    static inline int kCBlackMesaPlayer_PlayerUse_Server = 0x479420; // beta 27526170 (was 0x479110)
    static constexpr int kServerEntity_ObjectCapsVtOff = 0x98;
    // server.dll ObjectCaps (vtable +0x98) of the Use-able buttons, stable 26768221
    // (tools/offsets/vtable_slots.py server CBaseButton / CMomentaryRotButton 0x98, 2026-12-07):
    // CBaseButton (also CRotButton) 0x142FB0 = CBaseEntity::ObjectCaps (0x116F50) & ~2 |
    // (m_spawnflags [ecx+0x100] bit 10 SF_BUTTON_USE_ACTIVATES ? 0x210 IMPULSE_USE|USE_IN_RADIUS);
    // CMomentaryRotButton 0x142FE0 = the same, | 0x220 CONTINUOUS_USE|USE_IN_RADIUS with that flag.
    // Hooked so physical valves / levers can be hand-only (VR::ValveObjectCaps).
    static inline int kCBaseButton_ObjectCaps_Server = 0x142FB0;
    static inline int kCMomentaryRotButton_ObjectCaps_Server = 0x142FE0;
    // CBasePropDoor (also CPropDoorRotating; RTTI vtables 0x656848 / 0x658750 slot +0x98, no other class): the same,
    // | 0x210 unless m_spawnflags bit 15 (SF_DOOR_IGNORE_USE). Hooked so physical doors can be hand-only (VR::DoorObjectCaps).
    static inline int kCBasePropDoor_ObjectCaps_Server = 0x257C40; // beta 27526170 (was 0x257940)
    // CBaseDoor (also CRotDoor; RTTI vtables 0x606AA8 / 0x6072B4 slot +0x98, both builds): CBaseEntity's | 0x210 with
    // m_spawnflags bit 8 (SF_DOOR_USE_OPENS). Hooked for the lockers and gates the hands open (VR::DoorObjectCaps).
    static inline int kCBaseDoor_ObjectCaps_Server = 0x15CAE0;
    static constexpr int kServerEntity_AcceptInputVtOff = 0x9C;
    // server.dll CBaseEntity::GetDataDescMap, vtable slot 13 (+0x34), stable 26768221
    // (tools/offsets/vtable_slots.py 2026-12-07): `mov eax, <datamap_t>; ret` in every class,
    // CBaseEntity 0x113930 -> 0x107B2F84, CBaseToggle 0x292C40 -> 0x107E877C,
    // CMomentaryRotButton 0x142830 -> 0x107B6BE4 (dataClassName "CMomentaryRotButton").
    // The datamaps are filled by static initialisers (zero in the file), so fields are read
    // by name at run time (vr_valves.cpp); typedescription_t stride 0x34, name +4, offset +8.
    // Called only after the slot's bytes match B8 ?? ?? ?? ?? C3.
    static constexpr int kServerEntity_GetDataDescMapVtOff = 0x34;
    static constexpr int kServerTypeDescriptionSize = 0x34;
    // server.dll CBaseEntity::SetLocalAngles(const QAngle&), thiscall, stable 26768221
    // (disassembled 2026-12-07): called by CMomentaryRotButton::InputSetPositionImmediately
    // (0x142CC0, inputFunc stored by the datamap initialiser at 0x1416FC); range check on
    // the angles, compare with m_angRotation +0x314, InvalidatePhysicsRecursive(2),
    // network state change, write. Physical levers turn a lever's pivot with it.
    // Bytes: 55 8B EC 83 EC 0C 57 68 C0 03 00 00 68 00 03 00 00 FF 75 08.
    static inline int kCBaseEntity_SetLocalAngles_Server = 0x11AAE0;
    // server.dll CBaseEntity::UpdatePhysicsShadowToCurrentPosition(float dt), thiscall, ret 4, stable 26768221
    // (vtable_slots.py 2026-12-21): CBaseEntity vtable slot 174 (+0x2B8), also in CPropDoorRotating's (0x658750);
    // the next slot (+0x2BC, 0x11CFB0) is VPhysicsGetObjectList. Returns on MOVETYPE_VPHYSICS (+0x13E == 6),
    // reads m_pPhysicsObject +0x1E4, recomputes the abs transform (0x10EF80, EFL_DIRTY_ABSTRANSFORM), then
    // IPhysicsObject::UpdateShadow(abs origin, abs angles, false, dt). SetLocalAngles does not move the shadow: only
    // the game's own push (FinishPushers) does, so a hand-swung door kept its physics block at the shut spot
    // (user 2026-12-21: a carried valve would not pass a hand-opened door).
    // Bytes: 55 8B EC 56 8B F1 80 BE 3E 01 00 00 06 74 53 57 8B BE E4 01 00 00.
    static inline int kCBaseEntity_UpdatePhysicsShadow_Server = 0x11CC60;
    static constexpr int kCBaseEntity_UpdatePhysicsShadowVt = 0x2B8;
    // server.dll CBaseEntity::EmitSound(const char* name, float soundtime, float* duration), thiscall, ret 0xC, stable
    // 26768221 (disassembled 2026-12-21): the only user of "CBaseEntity::EmitSound" as a method; CBasePropDoor's
    // DoorOpen 0x253E20 / DoorOpenMoveDone 0x253F90 / DoorClose 0x253BF0 call it (name, 0, 0) with m_SoundMoving /
    // m_SoundOpen. Physical doors play the door's own sounds with it.
    static inline int kCBaseEntity_EmitSound_Server = 0x285920; // beta 27526170 (was 0x285620)
    // server.dll CBaseEntity::StopSound(const char* name), thiscall, ret 4, stable 26768221 (disassembled 2026-12-21):
    // DoorCloseMoveDone calls it at 0x253D95 with m_SoundMoving, before EmitSound(m_SoundClose).
    static inline int kCBaseEntity_StopSound_Server = 0x286990; // beta 27526170 (was 0x286690)
    // server.dll COutputEvent::FireOutput(CBaseEntity* activator, CBaseEntity* caller, float delay), thiscall, ret 0xC,
    // the same place in 26768221 and 27526170 (disassembled 2026-12-23): CBasePropDoor's DoorOpen calls it on m_OnOpen,
    // DoorOpenMoveDone on m_OnFullyOpen, DoorClose on m_OnClose, DoorCloseMoveDone on m_OnFullyClosed. Fired for
    // doors opened by hand.
    static inline int kCOutputEvent_FireOutput_Server = 0x146470;
    // server.dll CBaseEntity::SetCollisionGroup(int), thiscall, ret 4, stable 26768221
    // (disassembled 2026-12-15, 128 direct callers): compares with m_CollisionGroup +0x1E0
    // (datamap name), network state change, writes it, then CollisionRulesChanged 0x11E140
    // (the only user of "Changing collision rules within a callback is likely to cause
    // crashes!"): VPhysicsGetObjectList (vfunc +0x2BC) and RecheckCollisionFilter (vphysics
    // CPhysicsObject slot +0x68, 0x1A120) on each. IVP keeps state from the filter's last
    // answers, so the group is never written without it (physical carry).
    // Bytes: 55 8B EC 53 8B D9 56 57 8B 7D 08 39 BB E0 01 00 00.
    static inline int kCBaseEntity_SetCollisionGroup_Server = 0x120E00;
    // server.dll CCollisionEvent::ShouldCollide(IPhysicsObject*, IPhysicsObject*, void* entity0, void* entity1), thiscall,
    // ret 0x10, -> 0 / 1 (disassembled 2026-12-28, beta 27526170): slot 0 of the class's second vtable (RTTI, +0x4), what
    // vphysics asks about two objects. Same entity, constraint, parents, solid flags, shadow controllers first; then at
    // +0x379 g_pGameRules slot +0x74 with both m_CollisionGroup (+0x1E0); then contents and the disabled pairs.
    static inline int kCCollisionEvent_ShouldCollide_Server = 0x1FC2E0;
    // server.dll CBM_SP_GameRules::ShouldCollide(int group0, int group1), thiscall, ret 8: slot +0x74 of its vtable (RTTI),
    // passes both on to the rule itself (cdecl 0x2D0C10): 1, 2 (debris) with any group but 0, and 3 with 3 = no.
    static inline int kSpRules_ShouldCollide_Server = 0x362690;
    // server.dll CBaseEntity::TakeDamage(const CTakeDamageInfo&), thiscall, ret 4, stable 26768221
    // (disassembled 2026-12-21): the only user of "CBaseEntity::TakeDamage:  with
    // inputInfo.GetDamageForce() == vec3_origin" (push at +0x102). g_pGameRules null -> 0;
    // Damage_NoPhysicsForce(info+0x3C type) (rules vfunc +0x50), PassesDamageFilter (+0x104),
    // AllowDamage (rules +0x12C), PhysIsInCallback 0x1FA870 -> PhysCallbackDamage 0x1F97C0, else
    // copies the info (ctor 0x55850, 0x6C bytes), scales its damage +0x30 by the attacker's / own
    // damage scales (+0x26C / +0x270) and calls OnTakeDamage (+0x110). Vent smashing (vr_valves.cpp)
    // breaks vents through it as the crowbar does (gibs, sounds, OnBreak).
    // Bytes: 55 8B EC 83 EC 78 57 8B F9 8B 0D ?? ?? ?? ?? 85 C9 75 09 33 C0 5F 8B E5 5D C2 04 00.
    static inline int kCBaseEntity_TakeDamage_Server = 0x11C290;
    // server.dll CBreakableSurface::TraceAttack(const CTakeDamageInfo&, const Vector& dir, trace_t*, CDmgAccumulator*),
    // thiscall, ret 0x10, vtable slot 66 (+0x108; vtable_slots.py 2026-12-28, beta 27526170 and stable 26768221 alike).
    // Takes damage +0x30 off m_iHealth; not broken yet: Die (0x190B20) along endpos - startpos; damage type +0x3C & 0x82
    // (bullet | club): the pane at trace endpos (+0x0C, PanePos 0x191D50) and some beside it fall out (ShatterPane 0x192300,
    // force dir x 500) and the "GlassImpact" effect uses plane normal +0x18. Its OnTakeDamage (0x191BD0) with crush damage
    // only calls Die: the window is marked broken with every pane still in it.
    // Slot 65 (+0x104): CBaseEntity::PassesDamageFilter(const CTakeDamageInfo&), 0x1177F0, ret 4: m_hDamageFilter (+0xF0) null = true.
    // Called by slot only (an identical function sits beside it): the caller has matched the class CBreakableSurface.
    static inline int kCBreakableSurface_TraceAttack_Server = 0x192BF0;
    static constexpr int kServerEntity_TraceAttackVtOff = 0x108;
    // Its helpers (disassembled 2026-12-28, called by TraceAttack), only for a window that is broken already.
    // PanePos(const Vector& at, float* across, float* up), ret 0xC: the spot in panes from m_vCorner (+0x438).
    // bool ShatterPane(int across, int up, const Vector& force, const Vector& at), ret 0x10: that one pane falls out with
    // its sound; false outside m_nNumWide / m_nNumHigh (+0x41C / +0x420) or when it is out already.
    static inline int kCBreakableSurface_PanePos_Server = 0x191D50;
    static inline int kCBreakableSurface_ShatterPane_Server = 0x192300;
    static constexpr int kServerEntity_PassesDamageFilterVtOff = 0x104;
    // CTakeDamageInfo (server, 0x6C bytes; layout from its copy ctor 0x55850 and the
    // (inflictor, attacker, weapon, damage, type, ...) ctor ending at 0x294DD9): force +0x00,
    // position +0x0C, reported position +0x18, inflictor / attacker / weapon EHANDLE +0x24/+0x28/+0x2C
    // (each via GetRefEHandle), damage +0x30, max damage +0x34 (= damage), base damage +0x38
    // (FLT_MAX), damage type +0x3C, custom +0x40, ammo type +0x48 (-1), +0x4C/+0x50/+0x54/+0x64/+0x68
    // = 0, force friendly fire byte +0x5C = 0. The SDK 2013 layout plus two zeroed fields at the end.
    static constexpr int kTakeDamageInfoSize = 0x6C;
    // server.dll CBaseEntity::GetRefEHandle (IHandleEntity slot 2, CBaseEntity vtable rva 0x5F8B0C,
    // tools/offsets/vtable_slots.py 2026-12-21): `lea eax, [ecx+0x320]; ret`; SetRefEHandle (slot 1,
    // 0x11BDB0) writes [ecx+0x320]. So a server entity's own EHANDLE is the dword at +0x320 (read only
    // after these bytes match: 8D 81 20 03 00 00 C3).
    static inline int kCBaseEntity_GetRefEHandle_Server = 0x663C0;
    static constexpr int kServerEntity_RefEHandle = 0x320;
    // vphysics.dll CPhysicsObject (IPhysicsObject) vtable 0x100B4BB0 (no RTTI; written by
    // its ctor/dtor at 0x17838 / 0x1831B / 0x183AB). Traced 2026-12-07, stable 26768221:
    // slot 49 (+0xC4) SetVelocity(const Vector*, const AngularImpulse*) FUN_1001ad20:
    // returns unless IsMoveable (+0x28), Wake (+0x60), each pointer null-checked, x0.0254
    // into the IVP core speed, speed_change cleared. server.dll PhysForceClearVelocity
    // (0x21CD30) calls +0xC4 with two pointers. Slot 51 (+0xCC) GetVelocity FUN_100190c0:
    // (speed + speed_change) x39.37, both pointers null-checked; server ClampPhysicsVelocity
    // (0x471090, from CGrabController::DetachEntity 0x471530) calls +0xCC. The prop's
    // IPhysicsObject*: server CBaseEntity m_pPhysicsObject (+0x1E4: CPlayerPickupController::Use
    // 0x472CAF reads it, then calls IsMoveable +0x28). Call only when the slot holds these RVAs.
    // C_BaseAnimating m_flModelScale (client prediction datamap push 0x7C0, 2026-12-07):
    // the carried flare's drawn size (vr_carry.cpp / SnapCarriedProp).
    static constexpr int kC_BaseAnimating_ModelScale = 0x7C0;
    // C_BaseAnimating m_flCycle (client.dll, stable 26768221, 2026-12-18): the datamap
    // builder at 0x100831F7 pushes 0x968 with the "m_flCycle" string (0x1041E27C), and the
    // four prediction typedescription entries naming it (0x1054FD6C, 0x10550418, 0x1055D718,
    // 0x1055F21C) carry offset 0x968. The held door's handle drawn at the hand
    // (hooks.cpp SnapHeldDoor), written after the frame's interpolation.
    static constexpr int kC_BaseAnimating_Cycle = 0x968;
    // client.dll C_BaseEntity::GetAbsOrigin / GetAbsAngles, primary vtable slots 9 / 10 (vtable_slots.py 2026-12-22):
    // both call CalcAbsolutePosition (0x99E10) and return this+0x264 / +0x270. For a parented entity (a rail tram's
    // prop) kCBaseEntity_AbsOrigin / AbsAngles above hold the offset from the parent, so use these.
    static inline uint32_t kClientGetAbsOriginRva = 0x9C1C0; // beta 27526170 (was 0x9BF40)
    static inline uint32_t kClientGetAbsAnglesRva = 0x9C1B0; // beta 27526170 (was 0x9BF30)
    static constexpr int kC_BaseEntity_GetAbsOriginVt = 0x24;
    static constexpr int kC_BaseEntity_GetAbsAnglesVt = 0x28;
    // C_BaseAnimating m_flPoseParameter[] (client.dll, stable 26768221, 2026-12-22): SetPoseParameter(hdr, index, value)
    // 0x90230 stores the 0..1 value with movss [edi+esi*4+0x7C4], xmm0 at 0x9025F (vr_tram.cpp compares those bytes).
    static constexpr int kC_BaseAnimating_PoseParameters = 0x7C4;
    static inline uint32_t kClientSetPoseParameterStoreRva = 0x9047F; // beta 27526170 (was 0x9025F)
    // client.dll C_OAR_Awesome_Train, primary vtable slot 228 (2026-12-22): sets the rail tram's sequence and its
    // "turn_speed" / "turn_lever" pose parameters from the tram's m_flSpeed / m_maxSpeed. Hooked: the hand-held lever
    // goes over it. thiscall, no arguments.
    static inline uint32_t kClientTramPoseRva = 0x220CB0; // beta 27526170 (was 0x220040)
    // server.dll CBaseEntity::SetLocalOrigin(const Vector&), thiscall, ret 4 (stable 26768221, 2026-12-22): the only user
    // of "Bad SetLocalOrigin(%f,%f,%f) on %s"; range check, compare with m_vecOrigin +0x308, InvalidatePhysicsRecursive(1),
    // network change, write. Puts a player a tram drove out from under back on it (vr_tram.cpp HoldRider).
    static inline uint32_t kServerSetLocalOriginRva = 0x11AE10;
    // server.dll CFuncTrackTrain (stable 26768221, 2026-12-22). m_flDesiredSpeed: SendProp push 0x404 at 0x3215E9.
    // Driver (raw player pointer): stored by CFuncTrackTrain::Use (0x2A1E00) at 0x2A1F5E, mov [esi+0x428], eax; the
    // tram prop's think (0x3456E0) stops the tram when that player is off it and 128 u away.
    static constexpr int kServerTrackTrain_DesiredSpeed = 0x404;
    static constexpr int kServerTrackTrain_Owner = 0x428;
    static inline uint32_t kServerTrackTrainOwnerStoreRva = 0x2A225E; // beta 27526170 (was 0x2A1F5E)
    // server.dll CFuncTrackTrain::Next(), thiscall, no arguments (2026-12-23): the only user of "TRAIN(%s): Speed is 0"
    // and "TRAIN(%s): Lost path"; then m_ppath +0x354 ->LookAhead(origin less m_height +0x394, m_flSpeed +0x6C * 0.1, 1),
    // as in the SDK's trains.cpp. Sets the train's velocity and turn, applied later in the same tick. Hooked: vr_tram.cpp EaseTurn.
    static inline uint32_t kServerTrackTrainNextRva = 0x29E950; // beta 27526170 (was 0x29E650)
    static constexpr int kIPhysicsObject_SetVelocityVt = 0xC4;
    static constexpr int kIPhysicsObject_GetVelocityVt = 0xCC;
    static inline int kCPhysicsObject_SetVelocity_VPhysics = 0x1AD20;
    static inline int kCPhysicsObject_GetVelocity_VPhysics = 0x190C0;
    // Same vtable, slot 45 (+0xB4) SetPosition(const Vector&, const QAngle&, bool isTeleport), ret 0xC (traced 2026-12-26,
    // the same vphysics.dll in 26768221 and 27526170): updates the shadow (+0x10) if there is one, position x0.0254 into
    // IVP axes (x, -z, y), and with isTeleport on a moving object EnableCollisions(false) (+0x30), the core's beam call
    // (0x63AF0), EnableCollisions(true). Call only when the slot holds this RVA.
    static constexpr int kIPhysicsObject_SetPositionVt = 0xB4;
    // Slot 47 (+0xBC) GetPosition(Vector*, QAngle*) const, ret 8 (traced 2026-12-26, both builds): the IVP matrix (0x641F0),
    // position back into (x, z, -y) x39.37, angles by 0x1CA0; either pointer may be null.
    static constexpr int kIPhysicsObject_GetPositionVt = 0xBC;
    static inline int kCPhysicsObject_GetPosition_VPhysics = 0x18F00;
    static inline int kCPhysicsObject_SetPosition_VPhysics = 0x1AAF0;
    // server.dll CBasePlayer::GiveNamedItem, CBlackMesaPlayer vtable slot 422 (+0x698), thiscall, ret 0x14: (const char*
    // name, int subType, int clip1, int clip2, bool) -> the entity, or null when a weapon of that name is owned already
    // (0x1013E0). Creates it (0x1CA530) at the player's origin (SetLocalOrigin 0x11AE10), spawnflag 0x40000000, spawns it
    // (0x2B2DC0), then its Touch (+0x1B0) with the player. The game's own calls pass (name, 0, -1, -1, 0) (stable
    // 0x228D7A, 0x228E98). Only called when the slot holds this RVA.
    static constexpr int kServerPlayer_GiveNamedItemVt = 0x698;
    static inline int kCBasePlayer_GiveNamedItem_Server = 0x22E400; // beta 27526170 (was 0x22E100)
    // Same vtable, traced 2026-12-13 (vphysics.dll build of 2026-11-21, game 26768221) for
    // hands pushing props (vr_prop_push.cpp):
    // slot 10 (+0x28) IsMoveable FUN_10019b30: calls +0x4 (IsStatic) and +0x24
    // (IsMotionEnabled), true only when not static and motion enabled; the slot SetVelocity
    // and ApplyForceCenter / ApplyForceOffset call first.
    // slot 29 (+0x74) GetMass FUN_10018e50: m_pObject(+8)->physical_core(+0x90), fld [+0x1C]
    // (IVP_Core rot_inertia.hesse_val = mass); its neighbour slot 30 (+0x78, FUN_10018e40)
    // reads +0x3C (inv_rot_inertia.hesse_val = 1/mass), the slot ApplyForceCenter scales by.
    // slot 60 (+0xF0) ApplyForceOffset(const Vector& impulse, const Vector& worldPos)
    // FUN_10017b10, ret 8: IsMoveable check, impulse x0.0254 (kg in/s -> kg m/s) and the
    // position x0.0254 into IVP axes (x, -z, y), core->async_push_core (0x66590), Wake
    // (+0x60). Slot 59 (+0xEC, FUN_10017a70, ret 4) is ApplyForceCenter (one argument,
    // scaled by 1/mass). Call only when the slot holds these RVAs.
    // slot 15 (+0x3C) EnableMotion(bool) FUN_10018a10, ret 4 (traced 2026-12-26): returns when IsStatic (+0x4) or when
    // IsMotionEnabled (+0x24) is the argument already; pins or frees the core (0x64930, !enable), then RecheckCollisionFilter
    // (+0x68) and +0x6C. server.dll's three "EnableMotion" inputs call it with 1, then Wake (+0x60); the ragdoll's (0x214C00 in stable 26768221)
    // on every body of its list.
    static constexpr int kIPhysicsObject_EnableMotionVt = 0x3C;
    static inline int kCPhysicsObject_EnableMotion_VPhysics = 0x18A10;
    // slot 26 (+0x68) RecheckCollisionFilter(): see kCBaseEntity_SetCollisionGroup_Server, which calls it on a changed group.
    static constexpr int kIPhysicsObject_RecheckCollisionFilterVt = 0x68;
    static inline int kCPhysicsObject_RecheckCollisionFilter_VPhysics = 0x1A120;
    static constexpr int kIPhysicsObject_IsMoveableVt = 0x28;
    static constexpr int kIPhysicsObject_GetMassVt = 0x74;
    static constexpr int kIPhysicsObject_ApplyForceOffsetVt = 0xF0;
    static inline int kCPhysicsObject_IsMoveable_VPhysics = 0x19B30;
    static inline int kCPhysicsObject_GetMass_VPhysics = 0x18E50;
    static inline int kCPhysicsObject_ApplyForceOffset_VPhysics = 0x17B10;
    // server.dll CBasePickup::PickupTouch(CBaseEntity* other), thiscall, ret 4 (traced
    // 2026-12-13, stable 26768221): Black Mesa's item base CBasePickup (RTTI
    // .?AVCBasePickup@@, datamap 0x107F5B00 "CBasePickup" -> CBaseAnimating; every
    // CItem_ammo_* / CItem_HealthKit / CItem_Battery / CItem_weapon_* / CItem_grenade_*
    // derives from it) lists it in its datamap as the function "PickupTouch"
    // (FTYPEDESC_FUNCTIONTABLE, initializer 0x32DA09 .. 0x32DA97). Body: returns unless
    // m_bEnabled (+0x4E0, InputDisable clears it), then vfunc +0x3B0(other) (the class's
    // give: health kit 0x32A940, mp5 ammo 0x327770, each checks other->IsPlayer() first)
    // and on true vfunc +0x3B4(other), then UTIL_Remove (0x2B6360) in single player. It is
    // what SetTouch stores in m_pfnTouch (CBaseEntity datamap FIELD_FUNCTION "m_pfnTouch",
    // +0xC8, initializer 0x10943A), so calling it with the player = the engine's own touch.
    // Picking items up by pointing (vr_pickup.cpp) calls it only when the item's
    // m_pfnTouch holds this RVA.
    static inline int kCBasePickup_PickupTouch_Server = 0x32E290; // beta 27526170 (was 0x32DF90)
    // server.dll CBaseCombatWeapon::DefaultTouch(CBaseEntity* other), thiscall, ret 4: the touch of a weapon entity lying
    // around (weapon_mp5, weapon_frag ...: what a killed soldier drops; the maps lay CItem_weapon_* instead). Virtual,
    // vtable +0x3DC, the same function in every weapon class; m_pfnTouch holds the compiler's stub for the slot
    // (`mov eax,[ecx] / jmp [eax+3DCh]`, 0x1038B4). Leaves unless other is a player, then player->BumpWeapon (+0x680,
    // 0x473F30): a gun not owned is equipped, of an owned one the rounds are taken and it is removed, or it stays when
    // there is no room. Spawnflag 2 = players cannot take it.
    static inline int kCBaseCombatWeapon_DefaultTouch_Server = 0x1044E0; // the same in beta 27526170 and stable 26768221
    static constexpr int kServerWeapon_DefaultTouchVt = 0x3DC;
    // server.dll CItem_HealthKitRagdoll::Touch(CBaseEntity* other), thiscall, ret 4 (traced
    // 2026-12-13, stable 26768221): the health kit an NPC drops when the player is low
    // (entity "item_healthkit_ragdoll_clone", created by an NPC Event_Killed override at
    // 0x3B88D0) is a ragdoll (RTTI CItem_HealthKitRagdoll : CRagdollProp,
    // CDefaultPlayerPickupVPhysics; vtable 0x10696564, datamap class string 0x10696504) linked
    // to a hidden CItem_HealthKit. Its vtable slot 108 (+0x1B0, CRagdollProp's 0x11C910
    // overridden) is this function: if other->IsPlayer() (vfunc +0x15C), the EHANDLE at
    // this+0x1D8 (`8B 97 D8 01 00 00` at +0x1E; g_EntList 0x107BDD48, & 0x1FFF, serial >> 13)
    // is __RTDynamicCast from CBaseEntity (0x1081A5F0) to CBasePickup (0x10828CC4,
    // `.?AVCBasePickup@@`) and given to PickupTouch (`E8 24 31 00 00` at +0x67 ->
    // kCBasePickup_PickupTouch_Server). Picking it up by pointing (vr_pickup.cpp) calls it
    // only on an entity whose slot +0x1B0 holds this RVA, after checking the +0x1E bytes.
    static inline int kCItem_HealthKitRagdoll_Touch_Server = 0x32B100; // beta 27526170 (was 0x32AE00)
    static constexpr int kCItem_HealthKitRagdoll_TouchSlot = 0x1B0;
    static constexpr int kCItem_HealthKitRagdoll_hItem = 0x1D8;
    static constexpr int kCItem_HealthKitRagdoll_hItemSite = 0x1E;

    // client.dll DT_BasePlayer RecvTable FUN_100b6a00: m_hUseEntity.
    static constexpr int kCBasePlayer_hUseEntity = 0x1344;
    // client.dll DT_BaseCombatCharacter RecvTable FUN_100a3de0: m_hActiveWeapon
    // (the weapon in hand, an EHANDLE) and m_hMyWeapons (48 EHANDLEs, the
    // inventory). Moved here from game.cpp (2026-12-05), where they were
    // hard-coded five times and missed by the startup offset checks.
    static constexpr int kCBaseCombatCharacter_hActiveWeapon = 0xFA4;
    static constexpr int kCBaseCombatCharacter_hMyWeapons = 0xEE4;
    static constexpr int kCBaseCombatCharacter_MaxWeapons = 48;
    // client.dll C_BaseEntity m_nModelIndex (short; RecvProp "m_nModelIndex").
    static constexpr int kCBaseEntity_nModelIndex = 0x94;
    // EHANDLE entry bits: client.dll's EHANDLE RecvProxy FUN_101d0220 masks
    // the entry with 0x1FFF (13 bits; the serial number is above them).
    static constexpr unsigned kEHandleEntryMask = 0x1FFFu;

    // server.dll CBlackMesaPlayer::GetShootAngles, vtable +0x240. Verified by
    // disassembling all 0x8C bytes at this RVA in the shipped server.dll: it
    // writes EyeAngles() (vtable +0x234) into the QAngle* stack arg, then adds
    // m_Local.m_vecPunchAngle (+0x934/938/93C) and m_recoilPunchAngles
    // (+0x14BC/14C0/14C4), and returns with `ret 4`. Every weapon's attack
    // builds its bullet direction from this call, and the weapon's ApplyRecoil
    // runs after the shot, so the recoil term is exactly what walks sustained
    // fire upward. These are server offsets; the client copies the mod already
    // zeroes live at different addresses and only drive the viewmodel.
    static inline int kBlackMesaPlayer_GetShootAngles_Server = 0x4805C0; // beta 27526170 (was 0x4802B0)
    // server.dll return addresses of the weapon-fire +0x474 (shoot source) calls; see
    // Hooks::dServerBmShootSource. One line: the offset tools read one line per constant. Bullet routine, then 4 weapon fire calls, then the tau.
    static inline uint32_t kServerWeaponFireOriginReturnRvas[6] = { 0x34F2B9, 0x4906D4, 0x4865B5, 0x48683B, 0x48CD65, 0x48E1C5 }; // beta 27526170 (26768221: 0x34EFB9 0x4903C4 0x4862A5 0x48652B 0x48CA55 0x48DEB5)
    // engine.dll: Play(0, 0, DSBPLAY_LOOPING) of the sound mix buffer (vr_audio_focus.cpp).
    static inline int kMixPlayInsnRva = 0x5FB13; // beta 27526170 (was 0x5FAE3)

    // The player's body against loose props (vr_body_radius.cpp), server.dll; what each does is described there.
    static inline int kCBasePlayer_InitVCollision_Server = 0x22F0A0; // beta 27526170 (was 0x22EDA0); CBasePlayer::InitVCollision(origin, velocity): makes the player's physics shadow
    static inline int kPhysCreateBbox_Server = 0x21C920; // beta 27526170 (was 0x21C620); PhysCreateBbox(mins, maxs), cdecl
    static inline int kCGameMovement_LockTraceFilter_Server = 0x1A6F90; // CGameMovement::LockTraceFilter(group)
    static inline int kCGameMovement_TracePlayerBBox_Server = 0x1A8940; // CGameMovement::TracePlayerBBox(start, end, mask, group, trace)
    static inline int kCGameMovement_TestPlayerPosition_Server = 0x1A8820; // CGameMovement::TestPlayerPosition(ret, pos, group, trace)
    static inline int kCGameMovement_GetPlayerMins_Server = 0x1A60B0; // CGameMovement::GetPlayerMins(ret)
    static inline int kCGameMovement_GetPlayerMaxs_Server = 0x1A5F10; // CGameMovement::GetPlayerMaxs(ret)
    static inline int kUtilTraceEntity_Server = 0x2B98F0; // beta 27526170 (was 0x2B95F0); UTIL_TraceEntity(entity, start, end, mask, ignore, group, trace), cdecl
    static inline int kCTraceFilterEntity_ShouldHitEntity_Server = 0x2B7E90; // beta 27526170 (was 0x2B7B90); CTraceFilterEntity::ShouldHitEntity(entity, mask)

    // server.dll grenade spawn, cdecl (type, Vector* velocity, AngularImpulse*,
    // CBaseEntity* owner, CBaseEntity* thrower, int mode) -> grenade. Type 1 =
    // frag: CWeapon_Frag's throw (FUN_10487250, vtable 0x10729204) builds
    // forward*speed + up*lift + 0.x * player velocity from GetShootAngles and
    // calls this. It places the grenade via kGrenadeThrowPosition_Server, then
    // DispatchSpawn, then the grenade's SetVelocity (vtable +0x3B4).
    // mode: 0 = origin at owner EyePosition (vtable +0x230), 1 = halfway
    // between eye and throw position, else the throw position. The frag
    // passes 0.
    // Bytes: 55 8B EC 8B 45 08 83 EC 30 83 F8 15.
    static inline int kGrenadeCreate_Server = 0x37A5B0; // beta 27526170 (was 0x37A2B0)
    // server.dll throw position, cdecl (grenade, Vector* pos, QAngle* ang,
    // CBaseEntity* owner) -> bool (false = spawn refused, grenade removed):
    // owner EyePosition (+0x230) / EyeAngles (+0x234), an offset, then a
    // trace back to the eye. Bytes: 55 8B EC 81 EC 88 00 00 00.
    static inline int kGrenadeThrowPosition_Server = 0x483FC0; // beta 27526170 (was 0x483CB0)
    // server.dll projectile spawn, cdecl (type, Vector* target, float speed,
    // CBaseEntity* owner, CBaseEntity* thrower) -> projectile. The hivehand
    // fires type 12 (hornet) through it at the end of an eye trace along
    // GetShootAngles. It stores the target, places the projectile with
    // kGrenadeThrowPosition_Server (eye + an EyeAngles offset, i.e. head
    // frame), then sets velocity = normalize(target - origin) * speed.
    // Bytes: 55 8B EC 83 EC 3C 53 8B 5D 08 83 FB 15.
    // server.dll snark throw (beta 26713286, 26234270 + 0x9D0; disassembled
    // 2026-11-18): thiscall weapon (owner, fspeed, uspeed), called from the
    // snark anim-event handler (throw 0xBBD / lob 0xBC5). velocity = fwd x
    // fspeed + up x uspeed + a share of the owner's velocity, then Create
    // ("npc_snark") -> placement cdecl (ent, pos*, ang*, owner) -> bool,
    // then SetAbsVelocity (thiscall ent, const Vector*).
    // Server weapon m_iClip1 (datamap FIELD_INTEGER "m_iClip1", .data
    // 0x7B2778 in beta 26713286: type 5, offset 0x4E0). Reached through
    // engine VEngineServer021 vtable slot 19 = PEntityOfEntIndex (index
    // bounds check, EDICT_NUM, FL_EDICT_FREE; disassembled 2026-11-18) and
    // edict_t +0xC (m_pUnk = the CBaseEntity).
    static constexpr int kServerWeapon_Clip1 = 0x4E0;
    // Server weapon datamap FIELD_TIME m_flNextPrimaryAttack / m_flNextSecondaryAttack
    // (server.dll typedescription scan 2026-11-22: type 16, 0x49C / 0x4A0).
    static constexpr int kServerWeapon_NextPrimaryAttack = 0x49C;
    static constexpr int kServerWeapon_NextSecondaryAttack = 0x4A0;
    // Server player m_flNextAttack (datamap FIELD_TIME, 0x6BC; DefaultDeploy sets it to the deploy end).
    static constexpr int kServerPlayer_NextAttack = 0x6BC;
    static constexpr int kEngineServer_PEntityOfEntIndexVt = 19;
    static constexpr int kEdict_Unknown = 0xC;
    // edict_t +0 m_fStateFlags: engine.dll PEntityOfEntIndex (CVEngineServer vtable 0x34E378 slot 19,
    // rva 0x16D080, build 26768221, disassembled 2026-12-18) reads [edict+0] and tests bit 1
    // (FL_EDICT_FREE = 2), as the SDK's CBaseEdict. CBaseEdict::StateChanged sets FL_EDICT_CHANGED (1)
    // | FL_FULL_EDICT_CHANGED (0x100): the whole entity is packed again, not only the props whose
    // change was noted (a raw field write, e.g. m_flCycle, is otherwise never sent).
    static constexpr int kEdict_StateFlags = 0x0;
    static constexpr int kEdictFlag_FullChanged = 0x1 | 0x100;
    static inline int kSnarkThrow_Server = 0x48DA40; // beta 27526170 (was 0x48D730)
    static inline int kSnarkPlace_Server = 0x483F00; // beta 27526170 (was 0x483BF0)
    // server.dll CBM_SP_GameRules::FShouldSwitchWeapon (vtable slot 61, +0xF4; thiscall rules
    // (player, weapon) -> bool; build 26768221, disassembled 2026-11-23): ammo check, no active
    // weapon -> true, AllowsAutoSwitchTo/From, CanHolster, heavier weight. Asked by Weapon_Equip on a
    // pickup. Single player never reads cl_weapon_autoswitch (only CMultiplayRules 0x1D4C40 does).
    static inline int kSpRules_FShouldSwitchWeapon_Server = 0x280A90; // beta 27526170 (was 0x280790)
    // server.dll CBaseCombatWeapon::ReloadOrSwitchWeapons (vtable +0x444, 0x1077F0): out of ammo ->
    // `call [eax+0x55C]` (GetWeaponFlags); `test al, 4` (ITEM_FLAG_NOAUTOSWITCHEMPTY); jne skip;
    // SwitchToNextBestWeapon. The `test al, 4` (A8 04) here; `or al, 4` (0C 04) = flag always set.
    static inline int kReloadOrSwitchNoAutoSwitchInsn_Server = 0x10788D;
    // server.dll CBlackMesaBaseWeapon::Equip (weapon vtable slot 324, 0x490AE0; thiscall (owner)):
    // base Equip, then `if (this->vfunc[0x558]()) owner->Weapon_Switch(this, 0)` without asking the
    // game rules (all pickups and `give` switch through here, harness 2026-11-23). The `je` (74 0D)
    // over that switch; `jmp` (EB) = no switch.
    static inline int kBmWeaponEquipSwitchJeInsn_Server = 0x490E0E; // beta 27526170 (was 0x490AFE)
    // Drawing a gun with no ammo at all: the game refuses it twice (build 26768221, 2026-12-16).
    // server.dll CBlackMesaPlayer::Weapon_CanSwitchTo (player vtable slot 286, +0x478; thiscall
    // (weapon) -> bool, ret 4): vehicle check, `weapon->HasAnyAmmo()` (weapon +0x418) or
    // `GetAmmoCount(weapon->m_iPrimaryAmmoType)` (player +0x44C, weapon +0x4D8) else false, CanDeploy
    // (+0x42C), active weapon CanHolster (+0x424). Also the only ammo check of the single player
    // GetNextBestWeapon (0x280930), so it is lifted for the weapon the player asked for only.
    static inline int kCBlackMesaPlayer_Weapon_CanSwitchTo_Server = 0x47E070; // beta 27526170 (was 0x47DD60)
    // Its `jne` (75 14) past the reserve check after HasAnyAmmo; `jmp` (EB) = no ammo check.
    static inline int kCanSwitchToAmmoJneInsn_Server = 0x47E0A4; // beta 27526170 (was 0x47DD94)
    // server.dll CBaseCombatWeapon::DefaultDeploy (0x104000): `!HasAnyAmmo() && AllowsAutoSwitchFrom()`
    // (+0x554) -> false, nothing drawn. The `jne` (75 17) over that; `jmp` (EB) = always deploys.
    static inline int kDefaultDeployAmmoJneInsn_Server = 0x104012;
    static constexpr int kServerWeapon_HasAnyAmmoVt = 0x418;
    static constexpr int kServerWeapon_PrimaryAmmoType = 0x4D8;
    static constexpr int kServerPlayer_GetAmmoCountVt = 0x44C;
    // Server player reserve rounds per ammo type, int[32] (datamap "m_iAmmo", 0x708, the same in 26768221
    // and 27526170). CBaseCombatCharacter::GiveAmmo (player vtable +0x440, 0xF9C10: type <= 0x1F) and
    // RemoveAmmo (+0x448, 0x1007C0) read and write [player + type * 4 + 0x708]. Neither can give back
    // rounds: GiveAmmo caps at the maximum and plays the pickup sound, RemoveAmmo ignores counts <= 0.
    static constexpr int kServerPlayer_Ammo = 0x708;
    // server.dll CWeapon_Shotgun reload start (0x48D0E0, called from its ItemPostFrame 0x48CC20 slot
    // +0x45C when the tube is empty): tube not full and reserve > 0 -> load a shell; else
    // `cmp [edi+0x4E0], 0` (clip1); `jne` (75 18) -> skip; SetSuitUpdate("!HEV_AMO0") +
    // CBasePlayer::SwitchToNextBestWeapon (0x100FF0) with no ITEM_FLAG_NOAUTOSWITCHEMPTY check, so
    // the ReloadOrSwitchWeapons patch above misses it (user 2026-12-11).
    // The mod skips that HEV call for good (its `push 0` -> `jmp +0E` to the switch call, which then
    // returns to kShotgunEmptySwitchReturn_Server) and plays the line once per empty spell itself
    // from Hooks::dSwitchToNextBestWeapon: the switch is refused there while AutoSwitchEmpty is off,
    // and the game's call would queue the line every frame the empty shotgun is held.
    static inline int kShotgunEmptyHevPushInsn_Server = 0x48D4A5; // beta 27526170 (was 0x48D195)
    static inline int kShotgunEmptySwitchReturn_Server = 0x48D4BD; // beta 27526170 (was 0x48D1AD)
    // server.dll CBasePlayer::SwitchToNextBestWeapon (0x100FF0; thiscall (current weapon) -> bool,
    // ret 4): g_pGameRules vfunc +0x70 (GetNextBestWeapon), then Weapon_Switch (player +0x470).
    // Called by the exhaustible weapons' ItemPostFrame 0x493340 (`call` at 0x493385, return
    // 0x49338A): past its timer (+0x5A0), not reloading (vfunc +0x488), no ammo (vfunc +0x3D4) ->
    // switch, and "!HEV_AMO0" only if the switch happened. That ItemPostFrame is the snark's slot
    // +0x45C and the tail of the RPG's (0x48A950), frag's (0x4878A0), tripmine's (0x48F600) and
    // satchel's (0x48BED0); none checks ITEM_FLAG_NOAUTOSWITCHEMPTY (user 2026-12-11: RPG and
    // grenades still switched to another weapon when empty). Refused from that caller only.
    static inline int kCBasePlayer_SwitchToNextBestWeapon_Server = 0x100FF0;
    static inline int kExhaustibleEmptySwitchReturn_Server = 0x49369A; // beta 27526170 (was 0x49338A)
    // server.dll CBasePlayer::SetSuitUpdate (0x234CB0; thiscall (const char* name, int fgroup,
    // int iNoRepeatTime), ret 0xC): queues an HEV sentence; the weapons call it as
    // ("!HEV_AMO0", 0, 0) (0x1076A9, 0x49061E, 0x48D1A0, 0x493399). Called by the mod for the
    // empty lines the refused switches no longer play.
    static inline int kCBasePlayer_SetSuitUpdate_Server = 0x234FB0; // beta 27526170 (was 0x234CB0)
    // server.dll gpGlobals (CGlobalVars*; curtime at kCGlobalVars_curtime): ReloadOrSwitchWeapons
    // 0x10785F `mov eax, [0x1086C548]; movss xmm0, [eax+0xC]` against m_flNextPrimaryAttack.
    static inline int kServerGpGlobalsPtr_Server = 0x86C568; // beta 27526170 (was 0x86C548)
    // server.dll CWeapon_RPG vtable (RTTI .?AVCWeapon_RPG@@, 419 slots, tools/offsets/vtable_slots.py)
    // and its ItemPostFrame (slot +0x45C, 0x48A950, ends in `jmp 0x493340`), checked before the
    // vtable is used to tell the RPG apart in dSwitchToNextBestWeapon.
    static inline int kCWeapon_RPG_Vtable_Server = 0x72D1F0; // beta 27526170 (was 0x72D1E0)
    static inline int kCWeapon_RPG_ItemPostFrame_Server = 0x48AC60; // beta 27526170 (was 0x48A950)
    static inline int kSetAbsVelocity_Server = 0x11DC90;
    static inline int kProjectileCreate_Server = 0x37A7B0; // beta 27526170 (was 0x37A4B0)
    static constexpr int kBlackMesaPlayer_RecoilPunchAngles_Server = 0x14BC;
    // Bullet spread (user 2026-12-10, issue #31; disassembled in stable 26768221 with capstone).
    // server.dll: the BM weapons' shared bullet routine, the function that holds the bullet
    // shoot-source call kServerWeaponFireOriginReturnRvas[0] (0x34EFB9). thiscall (this = shooter;
    // Vector* [ebp+8], QAngle* [ebp+0xC] (AngleVectors at 0x34F08F), int weaponId, int attack,
    // int), `ret 0x14` at 0x34F3DE. It calls kWeaponDataLookup_Server(weaponId) for the weapon's
    // script data, takes the attack block data + kWeaponData_PlayerAttack + attack *
    // kWeaponData_AttackStride when the shooter IsPlayer (vtable +0x15C, else data + 0x84C, the
    // npc_attack block), and per bullet scales the random offset by the block's cone
    // (+kWeaponAttack_Spread: 0x34F28C `mulss xmm0,[eax+28h]`, 0x34F291 `mulss xmm6,[eax+24h]`).
    // That cone is the dmx "spread" (degrees, at +0x10/+0x14) as sin(half angle): glock 1 deg ->
    // 0.0087265 (logged 2026-12-10). Attack 0 = primary_attack, 1 = secondary_attack (the glock's
    // wide alt-fire), as in weapon_*.dmx.
    static inline int kBmBulletFire_Server = 0x34F140; // beta 27526170 (was 0x34EE40)
    // server.dll weapon script data by id (cdecl int -> data*; ids 0..15 go through a table built on
    // the first call, 0x470381 `cmp esi, 0Fh; ja`). Called by kBmBulletFire_Server at 0x34EE63.
    static inline int kWeaponDataLookup_Server = 0x470650; // beta 27526170 (was 0x470340)
    // client.dll copies of the two (prediction: the predicted shot's impact effects). Same body:
    // lookup call at 0x2281F9, player block `add eax, 768h` at 0x2282BD, `lea eax,[edi+84Ch]` at
    // 0x2282C6, cone multiplies at 0x2285DC; IsPlayer is vtable +0x23C there.
    static inline int kBmBulletFire_Client = 0x228E20; // beta 27526170 (was 0x2281B0)
    static inline int kWeaponDataLookup_Client = 0x25D480; // beta 27526170 (was 0x25C5C0)
    // Weapon script data: first player attack block, block size, the cone vector (x, y, z) in a
    // block (the instructions above, same in server and client).
    static constexpr int kWeaponData_PlayerAttack = 0x768;
    static constexpr int kWeaponData_AttackStride = 0x98;
    static constexpr int kWeaponAttack_Spread = 0x24;
    // Black Mesa weapons' WeaponSound(int type, float soundtime, int), thiscall, `ret 0xC`: a
    // thunk onto the engine's CBaseCombatWeapon::WeaponSound, shared by every BM gun (stable
    // 26768221, traced 2026-12-18 with llvm-objdump and the RTTI vtables).
    // client.dll: C_Weapon_Crossbow vtable 0x49E208 slot +0x4C8 = 0x29AAD0 (also
    // C_BlackMesaBaseWeapon 0x4A57F8 and C_BlackMesaBaseWeaponIronSights 0x4A62EC);
    // C_BaseCombatWeapon 0x41B8AC +0x4C8 = 0x66CA0, the thunk's call target. The BM base Reload
    // (+0x46C, 0x29A350; the crossbow's 0x291710 reaches it through the iron-sights 0x29B120)
    // calls +0x4C8 with type 6 at 0x29A38F once DefaultReload (0x65F90) returns true.
    // server.dll: CWeapon_Crossbow vtable 0x729820 slot +0x4E4 = 0x4918E0 (also
    // CBlackMesaBaseWeapon 0x72FF40); CBaseCombatWeapon 0x5F7EBC +0x4E4 = 0x108EA0, its call
    // target. The server BM Reload (+0x488, 0x490FA0) calls it with 6 at 0x490FDF.
    // Type 6 = "reload": the server's sound type names at 0x7B24B0 (empty, single_shot, ...,
    // reload at [6]), weapon_crossbow.dmx "reload" = weapon_crossbow.Reload (reload_short.wav).
    static inline int kBmWeaponSound_Client = 0x29BA20; // beta 27526170 (was 0x29AAD0)
    static inline int kBmWeaponSound_Server = 0x491BF0; // beta 27526170 (was 0x4918E0)
    static constexpr int kWeaponSoundReload = 6;

    // C_BaseAnimating IClientRenderable GetAttachment. `this` is entity+4.
    // Vec: FUN_10097a80 (index, Vector*, QAngle*). Matrix: FUN_100979b0.
    static inline int kCBaseAnimating_GetAttachmentVec = 0x89ED0; // beta 27526170 (was 0x89CB0)
    static inline int kCBaseAnimating_GetAttachmentMatrix = 0x89E00; // beta 27526170 (was 0x89BE0)
    // client.dll ::FormatViewModelAttachment(Vector&, bool bInverse), cdecl (FUN_100afab0).
    // Scales a viewmodel attachment's offset from the player view axis by
    // tan(fov/2)/tan(fovViewmodel/2) of GetPlayerViewSetup(); called by
    // C_BaseViewModel::FormatViewModelAttachment (vtable slot 223) when the
    // attachment cache is built, and by UncorrectViewModelAttachment.
    static inline int kFormatViewModelAttachment = 0xAFDD0; // beta 27526170 (was 0xAFB20)

    // IClientRenderable (entity+4) vtable: LookupAttachment +0x90, GetAttachment
    // origin/angles +0x98. Ghidra TAU Fire02 path (FUN_10234330).
    // Source 2013 LookupAttachment is slot 35; BM is slot 36 (0x90/4). The extra
    // method sits after GetRenderBoundsWorldspace (slot 21, +0x54).
    static constexpr int kIClientRenderable_LookupAttachment = 0x90;
    static constexpr int kIClientRenderable_GetAttachmentVec = 0x98;
    // Despite the name the box is relative to the entity's origin (map props, logged 2026-12-30).
    static constexpr int kIClientRenderable_GetRenderBoundsWorldspace = 21;

    // client.dll CTauBeam first-person Fire02 particle path (FUN_10234330).
    // thiscall, 5 stack args, ret 0x14. Arg1 is six floats: start xyz + end xyz.
    // Unique bytes: 55 8B EC 83 EC 60 80 7D 14 00 8B 55 08 56 57 8B
    static inline int kCTauBeam_ViewMuzzle = 0x22B460; // beta 27526170 (was 0x22A7F0)

    // client.dll CTauBeam impact glow (FUN_102346A0). ProgressBeam calls it as
    // (trace.endpos, trace.plane.normal, charge), not (beam start, beam end).
    // Unique bytes: 55 8B EC 83 EC 78 8B 45 08 0F 57 C9 56 57 8B 7D
    static inline int kCTauBeam_WorldBeam = 0x22B7D0; // beta 27526170 (was 0x22AB60)

    // client.dll CTauBeam fire: AngleVectors(this+0x18) then TraceRay from
    // this+0xC (FUN_102348B0). thiscall, 0 stack args. Unique bytes:
    // 53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC EC 00 00 00
    static inline int kCTauBeam_FireTrace = 0x22B9E0; // beta 27526170 (was 0x22AD70)

    // client.dll C_Weapon_Gluon impact trace (FUN_1029D430). ShootPosition +
    // EyeAngles (+0x274), not GetShootAngles, so the glow sits on the HMD look.
    // thiscall, 2 stack args (player, CGameTrace*), ret 8. Unique bytes:
    // 53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC D8 00 00 00
    static inline int kCWeaponGluon_ImpactTrace = 0x2A0BE0; // beta 27526170 (was 0x29FC90)
    // client.dll C_Weapon_Gluon first-person beam update (FUN_1029A7D0).
    // thiscall, 0 stack args. Calls impact trace then SetControlPoint(0, end)
    // and C_GluonBeamFx::SetBeam (FUN_1029C960). Unique bytes:
    // 55 8B EC 81 EC D0 00 00 00 A1 ? ? ? ? 33 C5 89 45 FC 56 57 8B F9
    static inline int kCWeaponGluon_BeamUpdate = 0x29DC10; // beta 27526170 (was 0x29CCC0)
    // client.dll C_GluonBeamFx::SetBeam (FUN_1029C960). thiscall, 4 stack args
    // (viewmodel, start, mid, end), ret 0x10. Unique bytes:
    // 55 8B EC 8B 45 0C 56 8B F1 C6 46 0C 01
    static inline int kCGluonBeamFx_SetBeam = 0x2A0110; // beta 27526170 (was 0x29F1C0)
    // client.dll C_GluonBeamFx Draw (FUN_1029B290) on IClientRenderable.
    // Start at this+0xC, end at this+0x24. thiscall, 1 stack arg, ret 4.
    // Unique bytes: 53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04 89 6C 24 04 8B EC 81 EC 68 05 00 00
    static inline int kCGluonBeamFx_Draw = 0x29E6D0; // beta 27526170 (was 0x29D780)
    // client.dll CNewParticleEffect::SetControlPoint (FUN_101A5170).
    // thiscall, 2 stack args (index, Vector*), ret 8.
    // Unique bytes: 55 8B EC 53 8B 5D 0C 57 8B F9 83 BF 54 1B 00 00 FF
    static inline int kParticleSetControlPoint = 0x19AC30; // beta 27526170 (was 0x19A050)
    // client.dll CParticleMgr::AddEffect (FUN_1019D940). thiscall, 1 stack arg
    // (CNewParticleEffect*), ret 4. If def+0x200 (view model effect) is set,
    // it puts the effect in render group 0xB (viewmodel FOV). Unique bytes:
    // 55 8B EC 8B 41 4C 53 56 8B 75 08
    static inline int kParticleMgr_AddEffect = 0x193400; // beta 27526170 (was 0x192820)
    // Both from `mov ecx,[g_pParticleSystemMgr]; push name; call FindParticleSystem` before the
    // "Attempted to create unknown particle system" warnings (3 sites agree). The old 0x5631CC/0x313390
    // were stale since an earlier build (no refs / mid-function on 25844216).
    static inline int kParticleSystemMgr = 0x5643CC; // beta 27526170 (was 0x56334C)
    static inline int kParticleSystemMgr_Find = 0x3150D0; // beta 27526170 (was 0x314130)
    // Re-verified on 26234270 (PatchGluonImpactParticleDefs also checks Find's prologue at runtime).
    static constexpr bool kParticleSystemMgrVerified = true;
    static constexpr int kCParticleDef_ViewModelEffect = 0x200;
    static constexpr int kCParticleDef_Name = 0x228;
    static constexpr int kCNewParticleEffect_Def = 0x58;
    static constexpr int kCNewParticleEffect_ViewModel = 0x1C80;
    // client.dll gpGlobals (CGlobalVarsBase*). CHudAir FUN_10271c90 subtracts
    // curtime at +0xC from m_AirFinished. Same .data neighborhood as the leaf
    // system pointer.
    static inline int kClientGpGlobalsPtr = 0x554A00; // beta 27526170 (was 0x553A00)
    static constexpr int kCGlobalVars_curtime = 0xC;
    // client.dll CUserMessages* usermessages (global) and CUserMessages::HookMessage
    // (thiscall: this, const char* name, void(*)(bf_read&); appends to the message's
    // hook list, so the game's own hooks stay). Traced from CHudDamageType's
    // constructor (26234270: FUN_10278c80 -> FUN_101d70b0, DevMsg "CUserMessages::
    // HookMessage:  no such message %s"); build 26768221 call sites 0x10277b48 and
    // 0x10279747: 8B 0D <usermessages> 68 <hook> 68 <"TakeDamage"> E8 <HookMessage>.
    // TakeDamage = 32 bits of DMG_* (CHudDamageType FUN_102793e0 reads them, one
    // vgui/hud/damage_<name> icon per bit, names from the table at FUN_1020e010).
    static inline int kClientUserMessagesPtr = 0x55CAF0; // beta 27526170 (was 0x55BAE8)
    static inline int kCUserMessages_HookMessage = 0x1DA480; // beta 27526170 (was 0x1D98A0)
    static constexpr int kCGlobalVars_interval_per_tick = 0x1C;   // CGlobalVarsBase (SDK globalvars_base.h)
    // DT_LocalPlayerExclusive (FUN_100b7240): m_nWaterLevel +0x180 (byte),
    // m_AirFinished +0x16e4 (float). WL_Eyes == 3 is fully underwater.
    static constexpr int kCBasePlayer_nWaterLevel = 0x180;
    // client.dll C_BaseEntity prediction datamap m_MoveType (FIELD_CHARACTER),
    // one byte; MOVETYPE_LADDER = 9.
    static constexpr int kCBaseEntity_MoveType = 0x17C;
    // client.dll DT_FuncLadder (HL2 func_useableladder): player mount points,
    // relative to the ladder's origin (func_ladder.cpp Spawn subtracts it).
    static constexpr int kCFuncLadder_MountTop = 0x6C0;
    static constexpr int kCFuncLadder_MountBottom = 0x6CC;
    static constexpr int kCBasePlayer_AirFinished = 0x16e4;

    // client.dll C_Weapon_RPG laser update (FUN_10291F80). CHudCrosshair Paint
    // calls weapon vtable +0x5C4. Draws ISurface circles at ScreenWidth/2,
    // ScreenHeight/2 (HMD centre in VR). Extra red geometry if m_bLaserOn.
    // thiscall, 0 stack args.
    static inline int kCWeaponRpg_UpdateLaser = 0x295080; // beta 27526170 (was 0x294160)
    // RecvTable DT_Weapon_RPG (FUN_10291d30): m_hHomingGrenade +0xAE0,
    // m_bNeedReload +0xAE4, m_bLaserOn +0xAE5. There is no m_hLaserDot netvar;
    // the visible mark is a separate CEnvLaserDot sprite (CSprite::DrawModel
    // FUN_101dbf70) whose origin is the look-trace, so it also sits at centre.
    static constexpr int kCWeaponRpg_hHomingGrenade = 0xAE0;
    static constexpr int kCWeaponRpg_hLaserDot = 0xAE0; // stale name; do not resolve as the dot
    static constexpr int kCWeaponRpg_bLaserOn = 0xAE5;
    // client.dll CHudCrosshair::Paint (FUN_10278460). Calls weapon vtable +0x5C4.
    // thiscall, 0 stack args. Unique bytes: 55 8B EC 51 53 56 8B 35 ? ? ? ? 8B D9
    static inline int kCHudCrosshair_Paint = 0x278630; // beta 27526170 (was 0x277710)
    // DT_BaseEntity m_fEffects (FUN_100a4cb0). EF_NODRAW = 0x20.
    static constexpr int kCBaseEntity_fEffects = 0x80;
    static constexpr int kEF_NODRAW = 0x20;
    // client.dll C_SpriteRenderer::DrawSprite (FUN_100f6900). thiscall,
    // 15 stack args, ret 0x3C. ecx is the renderer at CSprite+0x69C.
    // Copies origin from arg3; CEnvLaserDot's origin is the look-trace.
    static inline int kCSpriteRenderer_DrawSprite = 0xE8EF0; // beta 27526170 (was 0xE8BF0)
    // client.dll FUN_102dcbf0. stdcall 8 args, ret 0x20. Alternate sprite
    // draw: origin from IClientRenderable vtable+4, then FUN_100f6b40.
    // Unique bytes: 55 8B EC 83 EC 64 53 8B 5D 08 8B CB 56 8B 03 FF 50 04
    static inline int kCSpriteRenderable_Draw = 0x2E0DE0; // beta 27526170 (was 0x2DFE40)
    // client.dll C_EnvLaserDot DrawModel override (FUN_10221fd0). thiscall,
    // 1 stack arg (studio flags), ret 4. Traces from attachment "laser" or
    // owner EyePosition/EyeAngles (+0x268/+0x26c), then FUN_100821a0.
    // Unique bytes (beta 25844216; stable 19042901 had `83 EC A0` at 0x221FD0):
    // 55 8B EC 81 EC A0 00 00 00 A1 ? ? ? ? 33 C5 89 45 FC F7 45 08 00 00 00 4E
    static inline int kCEnvLaserDot_Draw = 0x219100; // beta 27526170 (was 0x218490)
    // client.dll camera-facing sprite quad (FUN_100821a0). cdecl, origin* +
    // width/height/color. Unique bytes: 53 8B DC 83 EC 08 83 E4 F0 83 C4 04 55 8B 6B 04
    static inline int kSpriteQuad = 0x745F0; // beta 27526170 (was 0x743D0)
    // The mesh calls that function makes (read at 0x74A11..0x74E8E of build 27526170 and 0x747F1.. of 26768221, same
    // slots and layout), used to draw a strip of our own; checked in its code before first use (SpriteQuadUsesMeshSlots).
    static constexpr int kIMatRenderContext_GetDynamicMesh = 0xE0;   // (buffered, vertex override, index override, material)
    static constexpr int kIMesh_SetPrimitiveType = 0x2C;             // 2 = triangles
    static constexpr int kIMesh_Draw = 0x34;                         // (first index -1, count 0) = all
    static constexpr int kIMesh_LockMesh = 0x48;                     // (vertices, indices, MeshDesc_t&)
    static constexpr int kIMesh_UnlockMesh = 0x54;                   // (vertices, indices, MeshDesc_t&)
    static constexpr int kMeshDesc_PositionStride = 0x00;
    static constexpr int kMeshDesc_ColorStride = 0x10;
    static constexpr int kMeshDesc_TexCoordStride = 0x18;
    static constexpr int kMeshDesc_Position = 0x54;
    static constexpr int kMeshDesc_Color = 0x64;
    static constexpr int kMeshDesc_TexCoord = 0x6C;
    static constexpr int kMeshDesc_FirstVertex = 0x9C;
    static constexpr int kMeshDesc_Indices = 0xA4;
    static constexpr int kMeshDesc_IndexSize = 0xB0;                 // 0 = nothing to write to
    // client.dll GetSpriteAxes (FUN_100e9380, SDK sprite.cpp): cdecl (type,
    // origin, angles, &forward, &right, &up), called by C_SpriteRenderer::
    // DrawSprite. Type 2 (VP_PARALLEL) copies CurrentViewForward/Right/Up.
    // Beta 26234270 only (checked 2026-11-11).
    static inline int kGetSpriteAxes = 0xE96F0; // beta 27526170 (was 0xE93F0)
    // CurrentViewOrigin() (FUN_101f6a10) returns this global (client RVA).
    static inline int kCurrentViewOriginGlobal = 0x6CF0F0; // beta 27526170 (was 0x6CDE38)
    // client.dll CViewRenderBeams::DrawBeam (FUN_101f5be0). thiscall, Beam_t*
    // on the stack, ret 4. Unique bytes: 55 8B EC 83 EC 2C A1 ? ? ? ? 33 C5 89 45 FC 89 4D E8
    static inline int kCViewRenderBeams_DrawBeam = 0x1EB900; // beta 27526170 (was 0x1EAC90)
    static constexpr int kBeam_t_type = 0x30;
    static constexpr int kBeam_t_start = 0x3C;
    static constexpr int kBeam_t_delta = 0xB4;
    static constexpr int kBeam_t_r = 0xE0;

    // IClientMode slot 32. Reads viewmodel_fov_override then weapon GetViewModelFOV
    // (~54). That is why console fov does not change gun/near scale in VR.
    Offset GetViewModelFOV{ "client.dll", 0x20D5A0,
        "55 8B EC 51 8B 0D ? ? ? ? 81 F9 ? ? ? ? 75 16 F3 0F 10 0D" };
    // Black Mesa's viewmodel list draw, thiscall (CViewRender* this, CUtlVector<IClientRenderable*>* list,
    // int flags), ret 8: for each renderable that ShouldDraw, SetCurrentlyDrawingEntity-style write of
    // [this+0x6CC], then DrawModel(flags | STUDIO_RENDER). Traced 2026-12-07 (build 26768221): called only
    // from 0x203420 (the viewmodel pass every G-buffer / depth / forward view runs inside its
    // DepthRange(0, 0.1) bracket: "GBuffer_FastPass" 0x2011F0, "GBuffer_Slow" 0x201920,
    // "GBuffer_DepthPepass" 0x200C20, CDepthViewNew::Draw 0x1F9C30, 0x1FFE30), at 0x20366A with the opaque
    // list and flags 0, inside the viewmodel stencil setup (SetStencilEnable(1), ref 0xFF ...), and at
    // 0x203699 with the translucent list and 0x80000000. Hooked to draw the hands when no viewmodel was
    // drawn (Hooks::dDrawViewModelList).
    Offset DrawViewModelList{ "client.dll", 0x1FF260,
        "55 8B EC 83 EC 08 8B 55 08 56 33 F6 89 4D FC 8B 42 0C 89 45 F8 85 C0 7E", 0, true };

    Offset AdjustEngineViewport{ "client.dll", 0x102900,
        "C2 10 00 CC CC CC CC CC CC CC CC CC CC CC CC CC B0 01 C2 08 00" };

    Offset LevelInit{ "client.dll", 0x1030C0,
        "55 8B EC 83 EC 20 56 8B F1 6A 01 68 ? ? ? ?" };

    Offset LevelShutdown{ "client.dll", 0x103170,
        "55 8B EC 83 EC 20 56 8B F1 B9 ? ? ? ? E8" };

    // CModelRender::DrawModelExecute — IModelRender vtable slot 19 (+0x4C).
    // thiscall (state, ModelRenderInfo_t&, bones), ret 0xC. Ghidra FUN_10113e80.
    // Do NOT use 0xF6A20: that prologue matches DispInfo_LoadDisplacements'
    // cdecl 5-arg helper (FUN_100f6a20). Hooking it as DME hung load-to-menu
    // (2026-08-18). DrawModelEx (+0x40) calls Setup (+0x48) then this slot.
    Offset DrawModelExecute{ "engine.dll", 0x114340,
        "55 8B EC 81 EC 68 03 00 00 A1 ? ? ? ? 33 C5 89 45 FC 8B 45 10 53 8B 5D 0C" };

    // engine.dll FindNearest lightcache (LRU walk, sentinel 0x200).
    // mat_queue_mode 2 + GetLightForPoint/studio lighting can cycle +0x1D0
    // next pointers; the engine walk never hits 0x200 and freezes the game
    // thread (verified 2026-09-08, PID 25228, 12-node cycle).
    Offset LightcacheFindNearest{ "engine.dll", 0x1D2150, // 27526170 (26768221: 0x1D20C0)
        "55 8B EC 83 EC 1C 0F B7 0D ? ? ? ? 33 D2 53 56 BB 00 02 00 00" };

    Offset VGui_Paint{ "engine.dll", 0x23B790, // 27526170 (26768221: 0x23B600)
        "55 8B EC 83 EC 18 53 8B D9 8B 0D ? ? ? ? FF 15" };

    // CMatRenderContext slot 7. RT-stack count moved 0x4C -> 0x58 on the beta.
    Offset GetRenderTarget{ "materialsystem.dll", 0x69BD0,
        "83 79 58 00 7E 0E 8B 41 58 8D 14 C0" };
    // CMatRenderContext::GetRenderTargetDimensions (vtable +0x20 after GetRT).
    // CLensflare WorldToScreen uses this as pixel size; GetViewport (+0x9C) is
    // the mesh NDC divisor. HWND 16:9 vs square eye parks flares off the lights.
    // Hardware slot 8. Stack base moved 0x40 -> 0x4C along with the count.
    Offset GetRenderTargetDimensions{ "materialsystem.dll", 0x69BF0,
        "55 8B EC 8B 41 58 56 8D 14 C0 8B 41 4C 8B 74 90 DC 85 F6 74 1D" };
    // Same body as the queued context on this beta (one copy). Optional.
    Offset GetRenderTargetDimensionsBase{ "materialsystem.dll", 0x65480,
        "55 8B EC 56 8B F1 57 83 7E 58 00 74 2F 8B 46 58 8D 14 C0 8B 46 4C 8B 7C 90 DC",
        0, true };
    // CMatQueuedRenderContext slot 8. The old `ret 8` stub is gone; this
    // reads the RT stack (count at +0x58) the way the hardware context does.
    Offset GetRenderTargetDimensionsQueued{ "materialsystem.dll", 0x65480,
        "55 8B EC 56 8B F1 57 83 7E 58 00 74 2F 8B 46 58 8D 14 C0 8B 46 4C 8B 7C 90 DC",
        0, true };
    Offset GetViewport{ "materialsystem.dll", 0x69E10,
        "55 8B EC 8B 41 58 56 8D 14 C0 8B 41 4C 83 7C 90 F8 00" };
    // Queued GetViewport (slot 39). Hardware 0x69E10 is a different function.
    Offset GetViewportQueued{ "materialsystem.dll", 0x65500,
        "55 8B EC 56 57 8B F9 8B 47 58 8D 14 C0 8B 47 4C 83 7C 90 F8 00 8D 34 90 7C 2C",
        0, true };
    Offset Viewport{ "materialsystem.dll", 0x6B2D0,
        "55 8B EC 56 FF 75 14 8B F1 FF 75 10 FF 75 0C FF 75 08 E8" };
    Offset PushRenderTargetAndViewport{ "materialsystem.dll", 0x6B770,
        "55 8B EC 83 EC 24 8B 45 08 89 45 DC 8B 45 0C 89 45 EC" };
    Offset PopRenderTargetAndViewport{ "materialsystem.dll", 0x6B5F0,
        "56 8B F1 83 7E 58 00 74 15 8B 06 6A 00 FF 50 10 FF 4E 58" };
    // Hardware CMatRenderContext vtable: DrawScreenSpaceRectangle is two
    // slots before the 6-arg PushRT (0x6A3D0). Wrapper ret 0x38. Fire/glass/
    // AMS overlays pass dest 2560x1440 onto the 3168 G-buffer (bm_c1a1d).
    Offset DrawScreenSpaceRectangle{ "materialsystem.dll", 0x69140,
        "55 8B EC 8B 4D 08 8B 01 FF 90 7C 01 00 00 D9 EE" };
    // CopyRenderTargetToTextureEx — UpdateRefractTexture / POT FB blit.
    Offset CopyRenderTargetToTextureEx{ "materialsystem.dll", 0x687C0,
        "55 8B EC 53 8B 5D 14 56 8B 75 08 57 8B 7D 10 85 F6" };

    // Ghidra on Steam client.dll CBlackMesaViewRender_RenderView (0x20EE40):
    // IMaterialSystem +0x19C = GetRenderContext (AddRef'd). Context then:
    // +0x8 BeginRender, +0xC EndRender, +0x4 Release, +0x1C GetRenderTarget,
    // +0x18 SetRenderTarget(ITexture*) — RenderView restores the prologue
    // GetRT with this slot at 1020f5e4. Do not use materialsystem+0x68480
    // (adjacent 6-arg function) as SetRT. 6-arg PushRT is +0x23C; Pop is
    // +0x24C (HUD PushRT/Pop pair). Call Push/Pop through the hooked RVAs.
    static constexpr int kIMaterialSystem_GetRenderContext = 0x19C;
    static constexpr int kIMatRenderContext_Release = 0x4;
    static constexpr int kIMatRenderContext_BeginRender = 0x8;
    static constexpr int kIMatRenderContext_EndRender = 0xC;
    static constexpr int kIMatRenderContext_ReadPixels = 0x34;
    static constexpr int kIMatRenderContext_SetRenderTarget = 0x18;
    static constexpr int kIMatRenderContext_GetRenderTarget = 0x1C;
    static constexpr int kIMatRenderContext_GetRenderTargetDimensions = 0x20;
    // IMatRenderContext::DepthRange(zNear, zFar). client.dll DrawViewModels
    // (FUN_1020a8f0) calls this slot with (0, 0.1) so the gun wins every world
    // Z test. Same slot as L4D2VR sdk.h. Hardware and queued vtables both
    // implement it; hook from TryHookMatContextQueries like GetViewport.
    static constexpr int kIMatRenderContext_DepthRange = 0x2C;
    // IMatRenderContext::Bind(IMaterial*, void* proxyData): slot 9, between
    // GetRenderTargetDimensions (8) and BindLightmapPage (10).
    static constexpr int kIMatRenderContext_Bind = 0x24;
    static constexpr int kIMatRenderContext_GetViewport = 0x9C;
    // CullMode(MaterialCullMode_t: 0 = CCW, 1 = CW): SDK slot 38 + IRefCounted = 40, between GetViewport (39) and
    // SetHeightClipMode (41). Left-handed mode: the reflected viewmodel is drawn with CW culling
    // (Hooks::dDepthRange). Traced 2026-12-01 (build 26768221): CMatRenderContext slot 40 = a forward to
    // g_pShaderAPI->[0x28C], the shaderapi function with "CullMode: invalid cullMode"; CMatQueuedRenderContext
    // slot 40 queues that call. The call is made only when the slot holds one of the two RVAs below (checked at
    // startup like every RVA), so a game update that moves the slot skips the flip instead of calling a stranger.
    static constexpr int kIMatRenderContext_CullMode = 0xA0;
    static inline int kCMatRenderContext_CullModeRva = 0x688F0;
    static inline int kCMatQueuedRenderContext_CullModeRva = 0x49DF0;
    // soundemittersystem.dll CSoundEmitterSystemBase (VSoundEmitter002, vtable rva 0x1E288), both thiscall without
    // arguments. Flush = slot 47 (0xBC): calls the shutdown 0x53F0 and jumps to the init 0x51A0 (reads
    // game_sounds_manifest.txt). ClearSoundOverrides = slot 43 (0xAC): prints "removing map sound overrides", puts the
    // replaced sounds back and zeroes the list of override files (+0x64, count +0x70), which Flush leaves alone.
    // Traced 2026-12-26; the DLL is the same file in every build we keep (26713286 .. 27526170).
    static inline uint32_t kSoundEmitterFlushRva = 0x3EF0;
    static inline uint32_t kSoundEmitterClearOverridesRva = 0x3390;
    // studiorender.dll CStudioRenderContext::LoadModel(studiohdr_t*, void* pVtxData, studiohwdata_t*), thiscall,
    // ret 0xC: builds a model's GPU meshes from its .vtx (Black Mesa shotgun handle/slide onto bone_breach,
    // src/vr_shotgun_bolt_patch.cpp). Traced 2026-12-07 (build 26768221, tools/offsets/vtable_slots.py):
    // CStudioRenderContext vtable (rva 0x8AFDC) slot 13 (0x34; Black Mesa has 3 slots more than the SDK's 10:
    // slot 10 stores one pointer = Mat_Stub, 11/12 copy the 14-dword config in/out = UpdateConfig /
    // GetCurrentConfig, 14 walks the hwdata = UnloadModel). Null-checks its three args, compares vtx+0x10 with
    // studiohdr+8 (checksums) and logs "Error! Model %s .vtx file out of synch with .mdl" on a mismatch.
    // Its one caller, datacache.dll+0x6B7A, calls [g_pStudioRender]+0x34 (studiohdr, vtx, &hwdata) after
    // checking vtx version 7. The GPU bone of a vertex comes from the .vtx Vertex_t::boneID (studiorender
    // +0x74000 copies byte +6..8 of each 9-byte vertex), so the patch needs only the .vtx.
    static inline uint32_t kStudioRenderLoadModelRva = 0x71030;
    // studiorender.dll CStudioRenderContext::AddDecal (vtable slot 39), thiscall, ret 0x28: (decal handle, studiohdr_t*,
    // matrix3x4_t* bones, const Ray_t&, const Vector& up, IMaterial*, float radius, int body, bool noPokeThru,
    // int maxLOD). With material threading on it queues CStudioRender::AddDecal (0x45E0) with the bones as a plain
    // pointer. AddDecal (0x466B) and the decal draw (0x6CE6) each branch on studiohdr numbones == 1, so both have to
    // see the same header (yellow train, src/vr_yellow_tram_model.h). Traced 2026-12-23, builds 26768221 and 27526170.
    static inline uint32_t kStudioRenderAddDecalRva = 0x6E990;
    // SetHeightClipMode(MaterialHeightClipMode_t) / SetHeightClipZ(float): SDK slots 39/40 + IRefCounted = 41/42.
    // client.dll CBaseWorldView::PushView calls [ctx+0xA8](waterZ) then [ctx+0xA4](mode) (beta 26672462: 0x1FDD2F,
    // 0x1FDDF2, 0x2033D6, 0x2034E2).
    static constexpr int kIMatRenderContext_SetHeightClipMode = 0xA4;
    static constexpr int kIMatRenderContext_PushRT6 = 0x23C;
    static constexpr int kIMatRenderContext_PopRT = 0x24C;
    // IMatRenderContext::GetCallQueue. HL2VR/Source 2013 absolute slot 146.
    // BM 6-arg PushRT is slot 143 vs Source 104 (~+39). Probe the BM slot
    // first, then 146, under SEH. Do not latch 146 if QueueFunctorInternal
    // SEH-fails — that object is not ICallQueue (Index SteamVR 2026-09-09).
    // public-beta materialsystem inserted one slot between 149 and 180:
    // CMatQueuedRenderContext slot 186 is `lea eax,[ecx+0x298]; ret` and
    // CMatRenderContext slot 186 returns 0. Old slot 185 now writes
    // [ecx+0x208] = 0, so probing it corrupts the context.
    static constexpr int kIMatRenderContext_GetCallQueueSlotSource = 146;
    static constexpr int kIMatRenderContext_GetCallQueueSlotBmShift = 186;

    // IMaterialSystem vtable is shifted vs L4D2 (GetBackBufferFormat returned a
    // pointer). Call these by RVA. BeginRT no-ops after startup unless
    // isGameRunning. public-beta moved this field +0x24 (was 0x2AA4).
    static constexpr int kCMaterialSystem_isGameRunning = 0x2AC8;
    Offset BeginRTAlloc{ "materialsystem.dll", 0x48810,
        "56 8B F1 80 BE C8 2A 00 00 00 74 10" };
    Offset EndRTAlloc{ "materialsystem.dll", 0x4B150,
        "80 B9 C8 2A 00 00 00 75 62" };
    // Real CreateNamedRenderTargetTextureEx. Distinct from Ex2, which ends
    // the shared prologue with `mov eax,[ecx]`. Lock flag is this+0x2AC4.
    // Also hooked early from CreateDevice (InstallEarlyFramebufferHook).
    static inline int kCreateNamedRTExRva = 0x49A30; // beta 26627981 (26234270: 0x49A30)
    static constexpr const char* kCreateNamedRTExSig =
        "55 8B EC 83 B9 C4 2A 00 00 00 75 14 68 ? ? ? ? FF 15 ? ? ? ? 83 C4 04 33 C0 5D C2 20 00 8B 0D";
    Offset CreateNamedRTEx{ "materialsystem.dll", kCreateNamedRTExRva, kCreateNamedRTExSig };
    // CreateNamedRenderTargetTextureEx2 (Begin+Ex+End). Same args as Ex.
    Offset CreateNamedRTEx2{ "materialsystem.dll", 0x499D0,
        "55 8B EC 83 B9 C4 2A 00 00 00 75 14 68 ? ? ? ? FF 15 ? ? ? ? 83 C4 04 33 C0 5D C2 20 00 8B 01" };
    // CMaterialSystem vtable slot 30 (+0x78). Thunk: g_pShaderAPI +0x458.
    // Slot 31 (+0x7C) is NOT GetBackBufferFormat on BM (returns a pointer).
    Offset GetBackBufferDimensions{ "materialsystem.dll", 0x53EF0,
        "55 8B EC 8B 0D ? ? ? ? 8B 01 8B 80 58 04 00 00 5D FF E0" };
    // IVEngineClient slot 1 = GetLightForPoint (Vector by value, bClamp).
    // Same early-vtable layout as Source SDK 2013; slot 5/7 already match BM.
    static constexpr int kIEngineClient_GetLightForPoint = 1;
    // IVEngineClient slot 5. Goes through videomode, not the D3D backbuffer.
    // After load, Source Reset(2560) while we keep a 1576 swapchain left this
    // at 2560 and HUD downsample (client FUN_10267420) used CViewSetup
    // width/height against _rt_Hud created from GetBackBufferDimensions.
    Offset GetScreenSize{ "engine.dll", 0xA6E00,
        "55 8B EC 8B 0D ? ? ? ? 56 8B 01 FF 90 9C 01 00 00" };
    // IVEngineClient slot 96 (+0x180). client.dll DrawViewModels (FUN_1020a8f0)
    // copies CViewSetup, then overwrites m_flAspectRatio with this (window
    // 16:9) before Push3DView. GetScreenSize is a different function and is
    // not on this path — the primary return is a videomode/config float.
    Offset GetScreenAspectRatio{ "engine.dll", 0x1016B0,
        "55 8B EC 8B 0D ? ? ? ? 83 EC 0C 81 F9 ? ? ? ? 75 16 F3 0F 10 0D" };

    // CViewSetup::ComputeViewMatrices(worldToView, viewToProjection,
    // worldToProjection), thiscall, ret 0xC. Honours m_bOffCenter (0xEC).
    // The areaportal view setup calls it on its private view copy (beta
    // 25844216: global engine+0x3F7820, return engine+0x139663; stable
    // 19042901: 0x3F5820 / 0x138DF3); it pairs
    // the result with a centred +-tan(fov/2) window.
    Offset ComputeViewMatrices{ "engine.dll", 0x100C90,
        "55 8B EC 51 56 8B F1 57 F3 0F 10 86 E8 00 00 00 0F 2E 05", 0, true };
    // CNewRenderer::UpdatePerCamera(?, CViewSetup* view, bool secondary, ?),
    // thiscall on the global renderer, ret 0x10: per-view deferred-light
    // update (frustum from the view's ComputeViewMatrices). Diagnostic hook
    // only (logs while a pass trace runs). Beta 26234270.
    Offset NewRendererUpdatePerCamera{ "client.dll", 0x18A4A0,
        "55 8B EC 81 EC D4 01 00 00 A1 ? ? ? ? 33 C5 89 45 FC 53 8B 5D 0C 56 8B F1", 0, true };
    // Client UpdatePVSNotifiers (no args): marks client-side PVS notifiers
    // (ragdolls, client props) seen when the renderable is in the current
    // view's PVS. BuildWorldRenderLists calls it per view; FRAME_RENDER_END
    // treats unmarked notifiers as having left the PVS. Beta 26234270.
    Offset ClientUpdatePvsNotifiers{ "client.dll", 0xF4330,
        "53 8B 1D ? ? ? ? 0F B7 83 7C 00 03 00 3D FF FF 00 00 74 ? 56 57 EB", 0, true };
    // Client FRAME_RENDER_END PVS check (no args): a notifier marked in-PVS
    // but not seen since the last check gets OnPVSStatusChanged(false)
    // (client ragdolls/props drop their projected shadow). Beta 26234270.
    Offset ClientPvsNotifierCheck{ "client.dll", 0xF43D0,
        "55 8B EC 51 56 8B 35 ? ? ? ? 8B CE 8B 06 FF 50 70 8B 0D ? ? ? ? 89 4D FC 0F B7 81 7C 00 03 00", 0, true };
    // Black Mesa's COcclusionTracker::BeginView(short viewId, int, const float* plane, bool),
    // thiscall on the global tracker (client+0x6E6780), ret 0x10. The tracker keys its GPU
    // occlusion results by (viewId, object), so both stereo eyes (same main view id) shared
    // one result per object, queried against the first eye's depth. Beta 26234270.
    Offset OcclusionTrackerBeginView{ "client.dll", 0x258A90,
        "55 8B EC 56 8B F1 80 7E 04 00 74 ? A1 ? ? ? ? B9 ? ? ? ? FF 50 2C 85 C0 74 ? 8A 45 14 88 46 06 66 8B 45 08 66 89 46", 0, true };
    // CSineProxy::OnBind(void* entity), the "Sine" material proxy: thiscall, ret 4, slot 1 of the vtable its
    // RTTI (.?AVCSineProxy@@) names. result = sin(2 pi (curtime - timeOffset) / period) scaled to min..max.
    // The bytes hold the input offsets SineProxy (vr_screen_flicker.h) uses: 0x30, 0x18, 0x24, 0x0C.
    // Traced in beta 27526170 (stable 26768221: 0x170AC0, same bytes).
    Offset SineProxyOnBind{ "client.dll", 0x1715D0,
        "55 8B EC 83 EC 10 56 8B F1 8D 4E 30 E8 ? ? ? ? D9 5D F8 8D 4E 18 E8 ? ? ? ? D9 5D F4 8D 4E 24 E8 ? ? ? ? D9 5D F0 8D 4E 0C E8", 0, true };
    // COcclusionSystem::SetView(const Vector* origin, float fov, const VMatrix* worldToView,
    // const VMatrix* viewToProjection, const VPlane* nearPlane), vtable slot 1, thiscall,
    // ret 0x14. Called by CRender::Push3DView / PopView; the occluder edge list is rebuilt
    // lazily at the next IsOccluded. Beta 26234270.
    Offset OccluderSetView{ "engine.dll", 0x130F70,
        "55 8B EC 51 56 8B 75 10 8B C1 57 8B 7D 08 56 8D 48 48 89 45 FC D9 07 D9 98 98 00 00 00", 0, true };
    // COcclusionSystem::IsOccluded(const Vector& mins, const Vector& maxs), vtable slot 2, thiscall,
    // ret 0x8. Diagnostic hook only (trace frames). Beta 26234270.
    Offset OccluderIsOccluded{ "engine.dll", 0x12F4C0,
        "55 8B EC 81 EC E4 01 00 00 A1 ? ? ? ? 33 C5 89 45 FC 57 8B F9 8B 0D ? ? ? ? 89 BD 54 FE FF FF 81 F9", 0, true };
    // CVRenderView::DrawWorldLists(IMatRenderContext*, IWorldRenderList*, unsigned long flags, float waterZAdjust),
    // VEngineRenderView014 slot 13, thiscall, ret 0x10; forwards to the renderer. flags = DRAWWORLDLISTS_*
    // (0x1 strictly above water, 0x2 strictly under water, 0x4 intersects water, 0x40 shadow depth,
    // 0x80 refraction, 0x100 reflection). Beta 26234270.
    Offset DrawWorldLists{ "engine.dll", 0x14F650,
        "55 8B EC 8B 0D ? ? ? ? D9 45 14 51 D9 1C 24 FF 75 10 8B 01 FF 75 0C FF 75 08 FF 50 20 5D C2 10 00", 0, true };
    static inline uint32_t kAreaPortalComputeViewReturnRva = 0x139A43; // beta 27526170 (was 0x139A03)
    // client CurrentViewID() and the pixel-visibility code's calls to it (E8 rel32):
    // CPixelVisibilitySystem::GetFractionVisible 0xD48B0 (view check + find/create
    // the query for the view) and EndView 0xD41F0 (issue that view's queries).
    // The debug-spew calls in the same code are left alone. Beta 26234270.
    static inline uint32_t kClientCurrentViewIdRva = 0x1F9E60; // beta 27526170 (was 0x1F91F0)
    static inline uint32_t kPixelVisViewIdCallRvas[5] = { 0xD4C44, 0xD4C66, 0xD4585, 0xD465B, 0xD475A }; // beta 26627981 (26234270: 0xD48D4 0xD48F6 0xD4215 0xD42EB 0xD43EA)
    // `cmp eax, 1` (83 F8 01) on framecount - issued frame: DeleteUnusedQueries 0xD4080
    // (per query) and the per-set check in EndScene 0xD4110. The immediate becomes
    // kPixelVisQueryGraceFrames. Beta 26234270.
    static inline uint32_t kPixelVisQueryAgeCmpRva = 0xD4441; // beta 27526170 (was 0xD4141)
    static inline uint32_t kPixelVisSetAgeCmpRva = 0xD44DB; // beta 27526170 (was 0xD41DB)
    static constexpr unsigned char kPixelVisQueryGraceFrames = 8;
    // CPixelVisibilityQuery::GetFractionVisible(float fadeTimeInv): thiscall on the
    // query, returns brightness * on-screen fraction in ST0, ret 4. Beta 26234270.
    static inline uint32_t kPixelVisQueryFractionRva = 0xD49C0; // beta 27526170 (was 0xD46C0)
    // Save thumbnail writer (CViewRender, vtable +0x5C): (name, w, h, pow2, vtf),
    // ret 0x14. Deferred unless the byte kSaveShotNowRva is set (end of
    // CViewRender::Render 0x1E50A0); then it reads the current RT (context
    // ReadPixels, RGB888), box-scales it and hands the TGA to the filesystem.
    static inline uint32_t kSaveShotWriterRva = 0x1E97B0; // beta 27526170 (was 0x1E8B40)
    static inline uint32_t kSaveShotNowRva = 0x6C9F3C; // beta 27526170 (was 0x6C8C84)
    // Headless diagnostic only (BMVR_PIXELVIS_STATS): CPixelVisibilitySystem
    // GetFractionVisible 0xD48B0 and find-or-create query for a view 0xD4560.
    static inline uint32_t kPixelVisGetFractionRva = 0xD4C20; // beta 27526170 (was 0xD4920)
    static inline uint32_t kPixelVisQueryForViewRva = 0xD48D0; // beta 27526170 (was 0xD45D0)
    // Headless diagnostic only (BMVR_WORLDBATCH_STATS): engine world surface
    // batcher (cdecl: render context, sort list, sort group, mode). Walks the
    // group's surface groups and starts a batch on every change of world static
    // mesh; local limit 127 batches ("Too many vertex format changes"), the rest
    // of the group is skipped. Static mesh table = engine+0x8E6224 (indexed by
    // the surface's material sort id, short at msurface+0x12).
    static inline uint32_t kEngineWorldBatchRva = 0x10B0F0; // beta 27526170 (was 0x10B0B0)
    // PerfLog bone/particle diagnostics (client.dll, beta 26234270; found by their
    // VPROF labels). Frame start (FRAME_RENDER_START work: bone cache
    // invalidation, threaded bone setup, ParticleMgr()->Simulate), cdecl, no args.
    static inline uint32_t kClientFrameStartRva = 0xF3870; // beta 27526170 (was 0xF3530)
    // engine.dll CEngineClient::SetAudioState(const AudioState_t&) (IVEngineClient
    // slot 61, thiscall, ret 4) -> Host_SetAudioState: rep movsd 7 dwords into the
    // sound listener. The client calls it from CViewRender::SetUpView.
    static inline uint32_t kEngineSetAudioStateRva = 0xA78F0; // beta 27526170 (was 0xA78B0)
    // engine.dll CAudioDeviceBase::SpatializeChannel(int* volumes, int master, const Vector& dir,
    // float gain, float mono) (audio device vtable slot 11, thiscall, ret 0x14; disassembled
    // 2026-12-27): direction of a sound -> its volume per ear (volumes[0] left, [1] right).
    // Reads three flags of the device: +4 surround, +5 centre speaker, +6 headphones.
    static inline uint32_t kEngineSpatializeChannelRva = 0x5CEB0; // beta 27526170 (stable 26768221 0x5CE80)
    // engine.dll Host_AllowQueuedMaterialSystem(bool), cdecl, returns the old value (disassembled
    // 2026-12-26, beta 27526170; stable 26768221 0x1BBDB0): material system AllowThreading. The
    // engine calls it with true when a map is fully loaded, except for a main menu background map
    // (0xC0390), and with false on every disconnect / load.
    static inline uint32_t kEngineAllowQueuedMaterialSystemRva = 0x1BBE40;
    // A gun model's header and mesh data without a draw of it (hooks.cpp
    // EnsureHandDonor: the crowbar's borrowed left hand right after a
    // map load). Traced 2026-12-07 (build 26768221): engine.dll
    // CModelRender::DrawModelSetup (IVModelRender slot 18, 0x1148F0) does
    // state->m_pStudioHdr = g_pMDLCache->[0x34](model->studio) and
    // state->m_pStudioHWData = g_pMDLCache->[0x38](model->studio), with
    // model->studio = the word at model_t + 0x38 (model = info.pModel); model_t
    // + 0x14 is the type, mod_studio = 3 (IVModelInfo::GetStudiomodel's first
    // test). datacache.dll CMDLCache ("MDLCache004", primary vtable 0x2AADC):
    // slot 13 (0x34) GetStudioHdr 0x80A0 (handle 0xFFFF -> NULL), slot 14
    // (0x38) GetHardwareData 0x7F70 (two test convars -> NULL, studiodata =
    // m_MDLDict[handle], flags & 9 clear -> LoadHardwareData 0x95F0, the loader
    // of "MDLCache: Begin load VTX %s"; NO_STUDIOMESH -> NULL, else
    // &studiodata->m_HardwareData). Called only while the slots hold these.
    static constexpr int kIMDLCache_GetStudioHdr = 0x34;
    static constexpr int kIMDLCache_GetHardwareData = 0x38;
    static inline uint32_t kMdlCacheGetStudioHdrRva = 0x80A0; // beta 26768221
    static inline uint32_t kMdlCacheGetHardwareDataRva = 0x7F70; // beta 26768221
    // IStudioDataCache ("VStudioDataCache005", the CMDLCache subobject at +4, vtable 0x2ABA0): slot 9 (after
    // IAppSystem's 9) CacheVertexData(studiohdr_t*) -> vertexFileHeader_t* (the .vvd with its fixups applied),
    // thiscall, ret 4: the cached block of m_MDLDict[hdr->virtualModel handle at +0x158], else loads it.
    // studiorender's LoadModel reads the vertices through it, so what it returns in the LoadModel hook is what
    // the GPU mesh gets (arms cut behind the cuff, src/vr_arm_clip.h). Traced 2026-12-22, build 26768221.
    static constexpr int kIStudioDataCache_CacheVertexData = 0x24;
    static inline uint32_t kStudioCacheVertexDataRva = 0x6BD0; // beta 26768221
    static constexpr int kModelTType = 0x14;
    static constexpr int kModelTStudioHandle = 0x38;
    // IVModelInfoClient::FindOrLoadModel(name) -> model_t* (Game::FindOrLoadModel: a gun model with
    // both hands before the map has precached one, for the hands drawn with no weapon). Traced
    // 2026-12-07 (build 26768221): engine.dll CModelInfoClient (VModelInfoClient006, vtable
    // 0x35FC1C) slot 39 (0x9C) = 0x1E1E00: GetModel(GetModelIndex(name)) through its own slots
    // 1 and 2, else g_pModelLoader->[0x1C](name, 8 = FMODELLOADER_CLIENTDLL); slot 40 is
    // InitDynamicModels ("IVModelInfo::InitDynamicModels is now obsolte."). Slot 52 (0xD0) =
    // 0x1E32E0 RegisterDynamicModel(name, bool clientSide): -1 unless clientSide; slot 50 is
    // OnLevelChange, 51 GetModelClientSideIndex (-3 - 2 * index), as in the Source 2013 order.
    // (The slot 59 the mod used to probe is 0x1E3800, a model_t* test of
    // "r_bakedvertexlit_streams", not a loader.) Called only while the slots hold these.
    static constexpr int kIVModelInfoClient_FindOrLoadModel = 0x9C;
    static constexpr int kIVModelInfoClient_RegisterDynamicModel = 0xD0;
    static inline uint32_t kModelInfoFindOrLoadModelRva = 0x1E1E90; // beta 27526170 (was 0x1E1E00)
    static inline uint32_t kModelInfoRegisterDynamicModelRva = 0x1E3370; // beta 27526170 (was 0x1E32E0)
    // CViewRender::SetCurrentlyDrawingEntity(C_BaseEntity*) (Hooks::DrawGameHandsNoGun). Traced
    // 2026-12-07 (build 26768221): client.dll CViewRender slot 31 (0x7C) = 0x205840 writes
    // [this + 0x6CC]; slot 30 = 0x202060 returns it (GetCurrentlyDrawingEntity). The viewmodel
    // list draw (DrawViewModelList below) writes the drawn viewmodel's GetBaseEntity() there
    // around each DrawModel and 0 after. Called only while the slot holds it.
    static constexpr int kIViewRender_SetCurrentlyDrawingEntity = 0x7C;
    static inline uint32_t kClientViewRenderSetCurrentlyDrawingEntityRva = 0x2064B0; // beta 27526170 (was 0x205840)
    // IVRenderView (engine "VEngineRenderView014") blend and colour modulation, which the
    // engine's DrawModelExecute (0x114300) hands to studiorender at 0x11470A / 0x11471A from
    // the globals these write (Hooks::DrawGameHandsNoGun sets them as a viewmodel's own
    // DrawModel does). Traced 2026-12-08 (build 26768221): CVRenderView vtable 0x347594, found
    // by its slot 13 = DrawWorldLists 0x14F610; slot 4 0x14FA30 stores its float at 0x10926268
    // (SetBlend), slot 5 0x14F7D0 loads it (GetBlend, ST0), slot 6 0x14FAA0 copies 3 floats to
    // 0x103F9B40 (SetColorModulation), slot 7 0x14F7E0 copies them out (GetColorModulation).
    // Called only while the slots hold these.
    static constexpr int kIVRenderView_SetBlend = 0x10;
    static constexpr int kIVRenderView_GetBlend = 0x14;
    static constexpr int kIVRenderView_SetColorModulation = 0x18;
    static constexpr int kIVRenderView_GetColorModulation = 0x1C;
    static inline uint32_t kRenderViewSetBlendRva = 0x14FA70; // beta 27526170 (was 0x14FA30)
    static inline uint32_t kRenderViewGetBlendRva = 0x14F810; // beta 27526170 (was 0x14F7D0)
    static inline uint32_t kRenderViewSetColorModulationRva = 0x14FAE0; // beta 27526170 (was 0x14FAA0)
    static inline uint32_t kRenderViewGetColorModulationRva = 0x14F820; // beta 27526170 (was 0x14F7E0)
    // C_BaseAnimating::SetupBones (IClientRenderable this, 4 args, ret 0x10).
    static inline uint32_t kClientSetupBonesRva = 0x905E0; // beta 27526170 (was 0x903C0)
    // Bone cache fields read in that SetupBones (stable 26768221, 2026-12-07; this = renderable = entity+4):
    // +0x1E4 `8B 83 00 07 00 00 3B 05` mov eax,[ebx+0x700]; cmp eax,[g_iModelBoneCounter]
    //   -> m_iMostRecentModelBoneCounter at entity+0x704;
    // +0x202 `D9 83 D0 09 00 00` fld [ebx+0x9D0] (vs LastBoneChangedTime, then set to the current time)
    //   -> m_flLastBoneSetupTime at entity+0x9D4. Both written = InvalidateBoneCache: the next
    // SetupBones rebuilds (the carried prop, after its per-eye snap; hooks.cpp SnapCarriedProp).
    // Checked at run time against those bytes.
    // Its IClientRenderable slot (renderable = entity+4), traced 2026-12-13 (stable 26768221):
    // C_BaseAnimating's renderable vtable (RTTI COL 0x1052BDE8, offset 4) 0x1041F828 +0x44 =
    // 0x100903C0; C_BaseEntity's (COL 0x1052C6A8) 0x104231D4 +0x44 = 0x100A20B0 (its own);
    // 106 client vtables hold 0x100903C0. Game calls: 0x10082B73 `mov eax,[eax+0x44]`, push
    // 0x7FF00 (BONE_USED_BY_ANYTHING), push 0x80 (max bones), call eax; 0x100872BD
    // `fld [eax+0xC]` (gpGlobals->curtime), push 0x7FF00, call [edx+0x44]. The pickup
    // highlight (Game::ClientSetupBones) calls it only while the slot holds kClientSetupBonesRva.
    static constexpr int kIClientRenderable_SetupBones = 0x44;
    static constexpr int kBoneUsedByAnything = 0x7FF00;
    static constexpr int kMaxStudioBones = 128;
    static constexpr int kClientSetupBonesCounterCheck = 0x1E4;
    static constexpr int kClientSetupBonesTimeCheck = 0x202;
    static constexpr int kC_BaseAnimating_MostRecentBoneCounter = 0x704;
    static constexpr int kC_BaseAnimating_LastBoneSetupTime = 0x9D4;
    // client.dll C_Prop_Flare::ClientThink (IClientThinkable at entity+0xC, vtable slot 1;
    // vtable client+0x475620), stable 26768221 (2026-12-07): reads the "fuse" attachment
    // (fallback GetAbsOrigin/Angles), then sets the prop_flare_fire control points (0x21BC20,
    // PATTACH_CUSTOMORIGIN), the smoke and the flare's dynamic light origin (0x21BB00). Runs in
    // SimulateEntities (OnRenderStart +0xF360E, ClientThinkList first), before
    // ParticleMgr::Simulate (+0xF36CE) where the carry snap happens: the carried flare's fire
    // + light sat at the interpolated server pose. Called again after the snap.
    // Bytes: 55 8B EC 83 EC 18 56 57 8B F9 8B 97 20 0A 00 00.
    static inline uint32_t kC_PropFlare_ClientThink = 0x21C380; // beta 27526170 (was 0x21B710)
    // client.dll C_Prop_Flare m_bActive (bool; RecvProp "m_bActive", 0x21C1A0): it burns. OnDataChanged starts the think and
    // takes the light away by it; the think itself makes the light without asking.
    static constexpr int kC_PropFlare_Active = 0xA29;
    // C_BaseAnimating::BuildTransformations (6 args, ret 0x18): runs only when
    // bones are really recomputed.
    static inline uint32_t kClientBuildTransformationsRva = 0x855D0; // beta 27526170 (was 0x853B0)
    // CParticleCollection::Simulate (float dt, bool; ret 8).
    static inline uint32_t kClientParticleCollectionSimulateRva = 0x318DC0; // beta 27526170 (was 0x317E20)
    // CParticleMgr::Simulate (float dt; ret 4).
    // CParticleEffectBinding::RenderStart(VMatrix& tempModel, VMatrix& tempView), thiscall ret 8
    // (beta 26234270; found by its GetMatrix(VIEW/MODEL) + UserClipTransform + 2x MatrixMode/LoadIdentity
    // sequence, flags +0x94 bit 0x80 = camera-space effect, manager +0x90, its material system +0x64,
    // m_mModelView at manager +0x68). Its RenderEnd is inlined in DrawModel (LoadMatrix = ctx vt 0x60).
    // The two client functions that start a view's translucent pass (both carry the VPROF name
    // "CViewRender::DrawTranslucentRenderables"): thiscall, A takes one stack arg (ret 4, 2 callers),
    // B none (7 callers). Hooked for "MSAA skips particles". Beta 26627981.
    static inline uint32_t kClientDrawTranslucentARva = 0x1FFB60; // beta 27526170 (was 0x1FEEF0)
    static inline uint32_t kClientDrawTranslucentBRva = 0x200460; // beta 27526170 (was 0x1FF7F0)
    // DrawTranslucentRenderable: cdecl (IClientRenderable* ent, bool twoPass, bool, bool, void* viewData),
    // called per sorted translucent renderable from A, B and their helper 0x1FF510; viewData = view object + 0x988.
    static inline uint32_t kClientDrawTranslucentRenderableRva = 0x1FF970; // beta 27526170 (was 0x1FED00)
    // CRefractiveGlassView (func_reflective_glass see-through view, SDK 2013 viewrender.cpp): vtable from
    // the RTTI complete object locator; slot 3 = Draw (SetupCurrentView(.., VIEW_REFRACTION=4) + DrawSetup +
    // DrawExecute = a full world render into _rt_WaterRefraction per eye). Stable 26768221.
    static inline uint32_t kClientRefractiveGlassViewVtableRva = 0x46AAB0; // beta 27526170 (was 0x469930)
    static inline uint32_t kClientRefractiveGlassViewDrawRva = 0x1FB350; // beta 27526170 (was 0x1FA6E0)
    // CViewRender::DetermineWaterRenderInfo(const VisibleFogVolumeInfo_t&, WaterRenderInfo_t&) (SDK 2013 viewrender.cpp),
    // thiscall, ret 8: the only reader of the r_waterforcereflectentities object, one caller (WaterDrawWorldAndEntities
    // 0x200DF0, at 0x200E3B). Fog volume info: +0x10 float water height (surface z, same struct as SDK: +0xC distance,
    // read at 0x1FA05E; +0x14 material, 0x1F9ECC). Render info = one byte of flags: 0x1 cheap, 0x2 reflect, 0x4 refract,
    // 0x8 reflect entities (set at 0x1FA0E0 when the cvar is on), 0x10 draw the surface, 0x20 opaque.
    // CRendering3dView: fills the view's renderables list (view +0x164), thiscall(view id), ret 4; called only by
    // BuildRenderableRenderLists 0x1F98E0. List: 15 groups of 4096 entries of 12 bytes (first field IClientRenderable*)
    // from +8, their counts from +0xB4008. Beta 27526170.
    static inline uint32_t kClientBuildViewRenderablesRva = 0x206DB0; // beta 27526170
    static inline uint32_t kClientDetermineWaterRenderInfoRva = 0x1F9EB0; // beta 27526170
    // CTempEnts: puts one temporary sprite into the render lists, once a frame from CTempEnts::Update (0x2D5A70);
    // thiscall (self, C_LocalTempEntity*), returns 1 (0 = the caller ends the sprite's life). 26768221: 0x2CD7A0.
    static inline uint32_t kClientAddVisibleTempEntityRva = 0x2CE740; // beta 27526170
    // C_BaseEntity::RemoveFromLeafSystem (thiscall, no args), first call but one in CTempEnts' free (0x2D572A);
    // render handle at +0x86 (0xFFFF = none). 26768221: 0xA0B90.
    static inline uint32_t kClientRemoveFromLeafSystemRva = 0xA0E10; // beta 27526170
    // IMatRenderContext slot 17 = CopyRenderTargetToTexture(ITexture*) (calls the Ex slot with 0/NULL/NULL;
    // materialsystem CMatRenderContext 0x687A0, queued context 0x49310).
    static constexpr int kIMatRenderContext_CopyRenderTargetToTexture = 17 * 4;
    // Deferred lights: render one shadowed light into the shadow atlas (_rt_gbShadowMapRT /
    // StaticRT), thiscall (lightingMgr, light*, bool static, int, bool copyStatic, bool, bool), ret 0x18.
    // Called per queued light from "CViewRender::RenderShadows" (VPROF name; 26234270: 0x181C60),
    // once per view = once per eye. light+4 = type, +0x48 = atlas slot (beta 26672462; 26234270: 0x181190).
    static inline uint32_t kClientRenderLightShadowRva = 0x184490; // beta 27526170 (was 0x183980)
    // Sun shadow cascades: set up one cascade state from a view, thiscall (state, const CViewSetup*, 10 more), ret 0x2C.
    // Called from the cascade light manager's per-view update (26234270: 0xBD9C0, caller 0xB7350).
    static inline uint32_t kClientCascadeSetupRva = 0xBDD00; // beta 27526170 (was 0xBDA30)
    // The cascade light manager's per-view update (caller of the set-up above): fits the cascades, draws all casters.
    // thiscall (manager, const CViewSetup*), one caller (RenderView). 26234270: 0xB7350, 26768221: 0xB73C0.
    static inline uint32_t kClientSunShadowUpdateRva = 0xB7690; // beta 27526170
    static inline uint32_t kClientParticleRenderStartRva = 0x197030; // beta 27526170 (was 0x196450)
    // Black Mesa's precipitation renderer (cdecl, no args; debug string "Rain render    : %du"; called from
    // 0x20444A): per precipitation entity GetMatrix(VIEW) -> local, LoadIdentity view, clip override, quads
    // built in camera space, LoadMatrix(local) back. Also draws smoke/fog volumes (particle_smokegrenade1 in
    // bm_c2a5g).
    static inline uint32_t kClientPrecipRenderRva = 0x2B55D0; // beta 27526170 (was 0x2B4670)
    // .pcf sprite renderer for non-spritecard materials (SDK C_OP_RenderSprites::RenderNonSpriteCardCameraFacing;
    // e.g. particle_smokegrenade1 in c2a5g_collapse_smoke, the room haze in bm_c2a5h): thiscall(particles,
    // context, IMatRenderContext*, material), ret 0x10; GetMatrix(VIEW) -> UserClipTransform -> push identity
    // view, quads built in camera space. Single caller at 0x32BDD6.
    static inline uint32_t kClientPcfCameraFacingRva = 0x3314D0; // beta 27526170 (was 0x330530)
    // CParticleCollection fields read by that renderer: particle count, and the xyz attribute (groups of
    // four: x[4] y[4] z[4]). InstallParticleLevel compares the renderer's own `mov eax,[ecx+0x17C4]` (+0xE5).
    static constexpr int kParticleCollectionCount = 0x30;
    static constexpr int kParticleCollectionXyz = 0x17C4;
    static constexpr int kPcfCameraFacingXyzRead = 0xE5;
    // C_LensFlare::m_iFlareType (client netvar): 1 = directional, the Xen suns.
    static constexpr int kLensflareType = 0x6EC;
    static inline uint32_t kClientParticleMgrSimulateRva = 0x197C70; // beta 27526170 (was 0x197090)
    static inline uint32_t kEngineWorldStaticMeshesRva = 0x8E8324; // beta 27526170 (was 0x8E82A4)
    // CLensflare's world-to-pixel helper (cdecl: world, size[2], out).  Reads the
    // view and projection matrices from the render context; diagnostic hook only.
    static inline uint32_t kLensflareWorldToScreenRva = 0x226D30; // beta 27526170 (was 0x2260C0)
    // The frame's view frustum, filled once a frame from the main view, and the
    // function that builds one (cdecl: origin, angles, near, far, fov, aspect, out).
    static inline uint32_t kClientFrameFrustumRva = 0x6C9BF4; // beta 27526170 (was 0x6C893C)
    static inline uint32_t kGeneratePerspectiveFrustumRva = 0x304690; // beta 27526170 (was 0x3036F0)
    // CLensflare's visibility fraction (thiscall: pvs-related ptr, world pos).
    static inline uint32_t kLensflareFractionRva = 0x225C60; // beta 27526170 (was 0x224FF0)
    // CLensflare quad draw (thiscall: material, x, y, w, h, color, angle; pixels).
    static inline uint32_t kLensflareDrawQuadRva = 0x2255A0; // beta 27526170 (was 0x224930)
    // CLensflare element draw (thiscall: scale, world pos by value, element, size).
    static inline uint32_t kLensflareElementRva = 0x2251B0; // beta 27526170 (was 0x224540)
    static inline uint32_t kClientMaterialsPtrRva = 0x706EE0; // beta 27526170 (was 0x705C18)

    Offset ProcessUsercmds{ "server.dll", 0x533A20,
        "55 8B EC B8 ? ? ? ? E8 ? ? ? ? A1 ? ? ? ? 33 C5 89 45 FC 8B 45 0C 8B 55 08", 0, true };

    // CBasePlayer::ImpulseCommands. Ghidra server.dll FUN_1022dd40.
    // Hooked lazily once server.dll is loaded (not at Offset() time).
    static inline int kCBasePlayer_ImpulseCommands = 0x22EE80; // beta 27526170 (was 0x22EB80)

    // L4D2 IMaterialSystem dump slots. BM is +7 (FindTexture 77→84,
    // GetRenderContext 96→103). Runtime ResolveMaterialThreadSlots confirms
    // by locating GetBackBufferDimensions in the live vtable.
    static constexpr int kDumpSetThreadModeVt = 10;
    static constexpr int kDumpGetThreadModeVt = 11;
    static constexpr int kDumpExecuteQueuedVt = 13;
    static constexpr int kDumpGetBackBufferDimensionsVt = 30;
    static constexpr int kDumpEndFrameVt = 37;
    static constexpr int kIMaterialSystemVTableShift = 7;

    // IMaterialSystem vtable (Ghidra materialsystem.dll, GetRenderContext slot 103).
    static constexpr int kIMaterialSystem_FindTextureVt = 84; // +0x150
    // FindTexture(name, textureGroup, complain, additionalCreationFlags): 26768221 vtable 0xCFE78
    // slot 84 = 0x4B9B0 (2026-12-08); client.dll's ModelDetailFx proxy calls the material system's
    // +0x150 with "decals/bms_modelfx_red.vtf", "Model textures", 1, 0 (0x24B058) and binds the
    // result to $detail. WetBlood calls it only while the slot holds it.
    static inline uint32_t kMaterialSystemFindTextureRva = 0x4B9B0; // beta 26768221
    // CMaterialSystem vtable via RTTI (26234270, 2026-11-02): 78 FirstMaterial,
    // 79 NextMaterial(h), 80 InvalidMaterial (0xffff), 81 GetMaterial(h),
    // 82 GetNumMaterials, 83 is a one-argument setter (calling it as
    // GetNumMaterials crashed the map load).
    // FindMaterial(name, textureGroup, complain, complainPrefix) is slot 76, not 77 as this note
    // said (WetBlood). Traced 2026-12-08 (build 26768221, tools/offsets/vtable_slots.py
    // materialsystem CMaterialSystem 76): vtable 0xCFE78 slot 76 = 0x4B520, forwards its four
    // arguments to this->vt[0x234/4] with a 0 context inserted, ret 0x10; slot 77 = 0x4E120 takes
    // one string, looks it up and returns a bool (IsMaterialLoaded), ret 4. Called only while
    // the slot holds it.
    static constexpr int kIMaterialSystem_FindMaterialVt = 76;
    static inline uint32_t kMaterialSystemFindMaterialRva = 0x4B520; // beta 26768221
    static constexpr int kIMaterialSystem_FirstMaterialVt = 78;
    static constexpr int kIMaterialSystem_NextMaterialVt = 79;
    static constexpr int kIMaterialSystem_InvalidMaterialVt = 80;
    static constexpr int kIMaterialSystem_GetMaterialVt = 81;
    static constexpr int kIMaterialSystem_GetNumMaterialsVt = 82;
    // CMaterial vtable via RTTI (26234270): 29 AlphaModulate, 30 ColorModulate,
    // 31 SetMaterialVarFlag(flag, on), 32 GetMaterialVarFlag. Two slots past
    // sdk.h's IMaterial (its SetMaterialVarFlag lands on AlphaModulate).
    static constexpr int kIMaterial_SetMaterialVarFlagVt = 31;
    // CMaterial 11 = FindVar(name, bool* found, bool complain) (precaches the
    // vars, scans m_pShaderParams by symbol). CMaterialVar (RTTI, 26234270):
    // SetVecValue overloads in reverse order, 10 (x,y,z,w), 11 (x,y,z),
    // 12 (x,y), 13 (const float*, int). m_VecVal at +0xC, type nibble at
    // +0x1C (2 = vector).
    static constexpr int kIMaterial_FindVarVt = 11;
    static constexpr int kIMaterialVar_SetVecValue3Vt = 11;
    static constexpr int kIMaterialVar_VecValOffset = 0xC;
    static constexpr int kIMaterialVar_TypeOffset = 0x1C;
    // CMaterialVar::SetFloatValue(float) (VR::ApplyHandPhong). Traced 2026-12-07 (build 26768221):
    // materialsystem.dll CMaterialVar (vtable 0xD3114) slot 4 = 0x58010: unless the value is unchanged,
    // writes it to m_VecVal[0..3] (+0xC..+0x18), (int) of it to +0x8, clears the type nibble at +0x1C
    // (0 = float) and reports the change to the owning material ([+0x20]->[0x168]); on the queued thread it
    // queues itself (0x55950). Slot 5 = 0x58260 is SetIntValue (type 4, float copy at +0xC as well).
    // Called only while the slot holds it.
    static constexpr int kIMaterialVar_SetFloatValueVt = 4;
    static inline uint32_t kCMaterialVarSetFloatValueRva = 0x58010; // beta 26768221
    // More CMaterialVar slots (WetBlood, src/vr_wet_blood.cpp). Traced 2026-12-08 (build
    // 26768221), vtable 0xD3114: slot 1 = 0x57320 GetTextureValue (follows the queued copy, type
    // nibble 3 = texture: returns [+0x24], -1 = error texture); slot 21 = 0x56E40 GetMatrixValue
    // (type 7: returns &[+0x24], else a static identity). Slot 20 = 0x58490 SetMatrixValue(const
    // VMatrix&): client.dll's ModelDetailFx proxy (0x24B550) calls its $detailtexturetransform var's
    // +0x50 with a translation VMatrix (when the type is 7).
    static constexpr int kIMaterialVar_GetTextureValueVt = 1;
    static constexpr int kIMaterialVar_SetMatrixValueVt = 20;
    static constexpr int kIMaterialVar_GetMatrixValueVt = 21;
    static inline uint32_t kCMaterialVarGetTextureValueRva = 0x57320; // beta 26768221
    static inline uint32_t kCMaterialVarSetMatrixValueRva = 0x58490; // beta 26768221
    static inline uint32_t kCMaterialVarGetMatrixValueRva = 0x56E40; // beta 26768221
    // IVModelRender::ForcedMaterialOverride(IMaterial*, OverrideType_t) (WetBlood). Traced
    // 2026-12-08 (build 26768221): engine CModelRender vtable 0x342D48 (slot 19 = DrawModelExecute
    // 0x114300) slot 1 = 0x116FF0 jumps to g_pStudioRender->vt[0x90] with the same two arguments;
    // studiorender CStudioRenderContext (vtable 0x8AFDC) slot 36 = 0x70010 stores them at
    // +0x250 / +0x254, ret 8. Called only while the slot holds it.
    // CMaterial (IMaterialInternal) precache, as CMatRenderContext::Bind (materialsystem 0x67780)
    // does for a material bound before it was cached: GetRealTimeVersion (+0x17C), IsPrecached
    // (+0xE8), ArtificialAddRef (+0x160), Precache (+0x100). WetBlood does it on the game thread
    // for its materials found after the map load. Traced 2026-12-08 (build 26768221): CMaterial
    // vtable 0xCE860 slot 95 = 0x3B640 (returns this), slot 58 = 0x3C170 (bit 1 of the flags word
    // at +0x20), slot 88 = 0x39720 (sets flag 0x80 once, refcount +0x1C + 1), slot 64 = 0x3CEA0
    // (returns at once when +0xE8 says precached); CMaterial_QueueFriendly (0xCE6C8) slot 95 =
    // 0x3E4B0 returns the real material at +4. Called only while the slots hold these.
    static constexpr int kIMaterialInternal_IsPrecached = 0xE8;
    static constexpr int kIMaterialInternal_Precache = 0x100;
    static constexpr int kIMaterialInternal_ArtificialAddRef = 0x160;
    static constexpr int kIMaterialInternal_GetRealTimeVersion = 0x17C;
    static inline uint32_t kCMaterialIsPrecachedRva = 0x3C170; // beta 26768221
    static inline uint32_t kCMaterialPrecacheRva = 0x3CEA0; // beta 26768221
    static inline uint32_t kCMaterialArtificialAddRefRva = 0x39720; // beta 26768221
    static inline uint32_t kCMaterialGetRealTimeVersionRva = 0x3B640; // beta 26768221
    static inline uint32_t kCMaterialQueueFriendlyGetRealTimeVersionRva = 0x3E4B0; // beta 26768221
    // CMatQueuedRenderContext init: `push 0x20000; push 0x1000000 (max); lea ecx,[esi+0x258]; call CMemoryStack::Init`
    // for the vertex stack (the index stack follows at +0x1F, [esi+0x278]). Init 0xA8C80 reserves the max:
    // user VA log `16384 KB reserve by materialsystem+65639`, 3 contexts. AllocVertices (0x63D40) past the
    // max prints "AllocVertices( %d, %d ) on %p failed" and writes to 0 (0x63E96). Constant = the
    // `push imm32` opcode; bmvr_queued_space.cpp raises the imm (MOD_PATCHED in gen_offset_checks).
    static inline uint32_t kMatQueuedVertexStackMaxPushInsnRva = 0x65623; // beta 26768221
    // CMatCallQueue init: `push 0x10000; push 0x800000 (max); mov ecx,esi; call CMemoryStack::Init`: the queue of render
    // commands. Full: null write at 0x432C1. Constant = the `push imm32` opcode, raised by bmvr_queued_space.cpp too.
    static inline uint32_t kMatCallQueueStackMaxPushInsnRva = 0x43E0F; // same in all builds 25844216..27526170
    static constexpr int kIVModelRender_ForcedMaterialOverride = 0x4;
    static inline uint32_t kModelRenderForcedMaterialOverrideRva = 0x117030; // beta 27526170 (was 0x116FF0)
    static constexpr int kIMaterialSystem_GetRTFBDimensionsVt = 143; // +0x23C

    // CBlackMesaPlayer (server). Impulse int +0xe44; flashlight virtuals.
    static constexpr int kCBasePlayer_m_nImpulse = 0xE44;
    static constexpr int kCBasePlayer_FlashlightIsOnVt = 0x5D4 / 4;
    static constexpr int kCBasePlayer_FlashlightTurnOnVt = 0x5D8 / 4;
    static constexpr int kCBasePlayer_FlashlightTurnOffVt = 0x5DC / 4;

    // client.dll CClientShadowMgr::UpdateFlashlightState.
    // FlashlightState_t: origin float[0..2], forward float[3..5], fov float[9].
    // CClientShadowMgr::UpdateFlashlightState. public-beta +0x260.
    // Pushes the string "CClientShadowMgr::UpdateFlashlightState".
    // client.dll build 25844216 (2026-10-10). 0x11BD80 is mid-function and
    // the detour AVs at client+0x11B6A4 on startup (exit code 1).
    static inline int kUpdateFlashlightState = 0x10E160; // beta 27526170 (was 0x10DE10)
    // Black Mesa's own deferred flashlight never goes through the one above.
    // The player's flashlight think (client 0xAE9F0) calls this with
    // (pos = EyePosition, player, fwd/right/up = EyeVectors) on the global
    // light at 0x105E24A0 (ret 0x14); it adds the gb_flashlight_Pos* offsets
    // (PosX -5 lands along right: headless 2026-12-13), traces back from the
    // eye, and aims at 8*fwd + 0.5*right + 2*up plus a walk bob (0x1017EE4E;
    // light pos +0x1070, dir +0x10A0, angles +0x10EC in the light object).
    static inline int kBmFlashlightUpdate = 0x17EDF0; // beta 27526170 (was 0x17E2E0)
    // Fog colour blending (env_fog_controller fogblend 1) lerps between the
    // two fog colours by C_BasePlayer::EyeVectors (client 0x6C540, thiscall,
    // ret 0xC) = the usercmd angles, which in VR are the gun or Use-hand aim.
    // E8 call sites inside GetFogColor (0x1FF8A0) and GetSkyboxFogColor
    // (0x2001C0), both preceded by `mov ecx, reg; push eax`.
    static inline int kEyeVectors = 0x6C7D0; // beta 27526170 (was 0x6C5B0)
    static inline int kFogColorEyeVectorsCall = 0x202E10; // beta 27526170 (was 0x2021A0)
    static inline int kSkyFogColorEyeVectorsCall = 0x2036C6; // beta 27526170 (was 0x202A56)
    // Particle system query: GetLocalPlayerEyeVectors(fwd, right, up), thiscall,
    // ret 0xC (client 0x19B990, build 26768221). Traced 2026-12-13: calls the
    // local-player getter, no player -> fills the three vectors from constants
    // and returns; else `mov ecx, eax; pop ebp; jmp EyeVectors` (kEyeVectors,
    // the only tail jump to it in client.dll). In the vtable at .rdata 0x458ECC
    // with its neighbours 0x19B5F0..0x19CC00. Used by "Set Control Point To
    // Player" (Blue Shift's screen water drops followed the gun hand).
    static inline int kParticleQueryEyeVectors = 0x19C570; // beta 27526170 (was 0x19B990)

    // The client's list of saved games for the menu: void ListSaves(int* count, entry* out), thiscall, ret 8. Read in the
    // binary 2026-12-28: FindFirstEx("save/*.sav", "MOD") / FindNext, skips "__*" and "HLSave*", per file Open, header
    // ("JSAV"), GetFileTime, Size; every entry found is copied to out (if not null), then *count = how many.
    // Entry: 0x214 bytes, no pointers, file name first (char[0x80]); both memcpy calls use n * 0x214.
    static inline int kClientListSavesRva = 0x23F830; // beta 27526170 (stable 26768221: 0x23EAF0)
    static constexpr int kSaveListEntrySize = 0x214;
    // IFileSystem (VFileSystem022, filesystem_stdio.dll, the same file in both builds): GetSearchPath 0x8780 (ret 0x10),
    // FindNext 0x7330 (names itself "CBaseFileSystem::FindNext"), FindFirstEx 0x6CA0 (ret 0xC); ListSaves calls the
    // last two through +0x7C and +0x88.
    static constexpr int kIFileSystem_GetSearchPathVt = 16;
    static constexpr int kIFileSystem_FindNextVt = 31;
    static constexpr int kIFileSystem_FindFirstExVt = 34;

    // L4D2 leftover referenced by copied sdk.h melee helpers. Unused on Black Mesa.
    struct { int address = 0; } GetMeleeWeaponInfoClient;
};
