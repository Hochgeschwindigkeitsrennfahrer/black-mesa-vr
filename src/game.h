#pragma once

#include <cstdint>
#include <array>
#include <atomic>
#include <string>
#include <cstdarg>
#include <Windows.h>
#include "vector.h"

class IClientEntityList;
class IEngineTrace;
class IEngineClient;
class IEngineVGui;
class IMaterialSystem;
class IModelInfo;
class IBaseFileSystemBm;
class IModelRender;
class IInput;
class ISurface;
class C_BaseEntity;
class IMaterial;
struct model_t;

class Offsets;
class VR;
class Hooks;

inline class Game* g_Game = nullptr;

// Entities with an edict: indices 1..kMaxEdicts-1. Black Mesa has more than the SDK's 2048 (a locker button at 2324 on
// Azure Sheep Reborn's first map, 2026-12-23): scans up to 2048 missed valves, levers and buttons on big maps.
constexpr int kMaxEdicts = 4096;

class Game
{
public:
    IClientEntityList* m_ClientEntityList = nullptr;
    IEngineTrace* m_EngineTrace = nullptr;
    IEngineTrace* m_EngineTraceServer = nullptr;   // server entities (VR::TraceRayProps: ragdoll props); may be null
    IEngineClient* m_EngineClient = nullptr;
    IEngineVGui* m_EngineVGui = nullptr;
    IMaterialSystem* m_MaterialSystem = nullptr;
    IModelInfo* m_ModelInfo = nullptr;
    IModelRender* m_ModelRender = nullptr;
    void* m_RenderView = nullptr;   // IVRenderView ("VEngineRenderView014"), slots in offsets.h
    IInput* m_VguiInput = nullptr;
    ISurface* m_VguiSurface = nullptr;
    void* m_EngineSound = nullptr;
    void* m_Cvar = nullptr;
    IBaseFileSystemBm* m_BaseFileSystem = nullptr;
    void* m_FileSystem = nullptr;   // IFileSystem

    uintptr_t m_BaseEngine = 0;
    uintptr_t m_BaseClient = 0;
    uintptr_t m_BaseServer = 0;
    uintptr_t m_BaseMaterialSystem = 0;
    uintptr_t m_BaseVgui2 = 0;

    Offsets* m_Offsets = nullptr;
    VR* m_VR = nullptr;
    Hooks* m_Hooks = nullptr;

    bool m_Initialized = false;
    bool m_SwitchedWeapons = false;
    // Present/DXVK must not call IMaterialSystem. Refresh only from RenderView.
    mutable std::atomic<int> m_CachedMatQueueMode{ 0 };
    mutable int m_MatSetThreadSlot = -1;
    mutable int m_MatGetThreadSlot = -1;
    mutable int m_MatExecuteQueuedSlot = -1;
    mutable int m_MatEndFrameSlot = -1;
    mutable bool m_MatSlotsValid = false;

    float m_AnalogForward = 0.f;
    float m_AnalogSide = 0.f;

    Game();

    void* GetInterface(const char* dllname, const char* interfacename);
    C_BaseEntity* GetClientEntity(int entityIndex);
    C_BaseEntity* GetLocalPlayerEntity();
    // Networked m_hUseEntity (DT_BasePlayer +0x1344). Null when not using /
    // not holding a pickup.
    C_BaseEntity* LocalPlayerUseEntity();
    C_BaseEntity* ResolveEntityFromHandle(uint32_t handle);
    // Client entity index of an EHANDLE (0 = none). Every handle -> index
    // lookup goes through here (entry mask, stale-handle fallback scan).
    int ClientIndexFromHandle(uint32_t handle);
    // m_hActiveWeapon of the local player (0 = none / unreadable).
    uint32_t ActiveWeaponHandle();
    C_BaseEntity* GetActiveWeaponEntity();
    C_BaseEntity* GetViewModelEntity();
    bool GetEntityAttachment(C_BaseEntity* entity, const char* name, Vector& origin, QAngle& angles);
    void EmitPlayerSound(const char* soundName);
    void EmitEntitySound(C_BaseEntity* entity, const char* soundName);
    void PlayUiSound(const char* sample, float volume = 1.f);
    // Shotgun pump in two parts, cut from the game's own pump.wav on first
    // use (bms/sound/bmvr/pump_back.wav, pump_forward.wav). Returns the
    // sample to play, or nullptr if the split is not available.
    const char* PumpHalfSound(bool forward);
    void ScanWristHudNetVars();
    bool ReadWristHudValues(int& health, int& armor, int& clip, int& reserve, int& secondary, int& air);
    // Hazards the player was hurt by in the last few seconds, as the flat HUD's damage
    // icons (CHudDamageType): HazardBit flags, 0 = none. Fed by the game's TakeDamage user
    // message (our own hook next to the game's, installed on first use).
    enum HazardBit : int
    {
        kHazardBurn = 1 << 0, kHazardFreeze = 1 << 1, kHazardShock = 1 << 2, kHazardPoison = 1 << 3,
        kHazardRadiation = 1 << 4,
        kHazardCount = 5
    };
    int RecentHazardMask();
    // False only when m_bWearingSuit resolved and reads 0 (pre-HEV intro).
    bool LocalPlayerHasSuit();
    // Local player m_hViewEntity is set (a point_viewcontrol camera has the
    // view; death, view punch and shakes never set it). False when it cannot
    // be read (offset not found, no player).
    bool ReadLocalPlayerViewEntitySet(bool& set);
    // Its handle, 0 when none is set.
    bool ReadLocalPlayerViewEntity(unsigned int& handle);
    // True only when m_bZooming resolved and reads 1 (crossbow scope).
    bool LocalPlayerZooming();
    // -1 if the netvar is missing/retired, otherwise 0 or 1.
    int LocalPlayerZoomFlag();
    // MOVETYPE_* of the local player (9 = ladder), -1 when unavailable.
    int LocalPlayerMoveType();
    int LocalPlayerFlags();
    // Network class name of what the local player stands on ("" = world/none), nullptr = unknown
    // (m_hGroundEntity not found). Tells train controls (standing on an entity) from a game_ui
    // (standing on the world): both set FL_ONTRAIN.
    const char* LocalPlayerGroundNetworkName();
    // Entity index of what the local player stands on: 0 = the world or
    // nothing (in the air), -1 = unknown (m_hGroundEntity not found).
    int LocalPlayerGroundIndex();
    int LocalPlayerWaterLevel();
    bool LocalPlayerAbsOrigin(Vector& out);
    // The game's own eye (C_BasePlayer::EyePosition = origin + view offset,
    // ducked when crouched): where the server's melee/use traces start. Not
    // the VR head (physical crouch keeps the view higher than this).
    bool LocalPlayerEyePosition(Vector& out);
    // m_vecVelocity of the local player: its own movement, without what a
    // parent (intro tram) or pusher carries. False = unreadable.
    bool LocalPlayerVelocity(Vector& out);
    // World-space bottom/top mount points of the map's func_useableladders
    // (CFuncLadder; entity list rescanned at most once a second).
    int CollectLadders(Vector* bottoms, Vector* tops, int maxLadders);
    // gpGlobals->interval_per_tick (seconds), 0.015 when unreadable.
    float TickInterval();
    // Client gpGlobals->curtime (seconds), -1 when unreadable.
    float ClientCurTime();
    // The client entity's bone-to-world matrices (3x4 rows, kMaxStudioBones of
    // them) as the game draws it: its renderable's SetupBones (offsets.h), only
    // while that slot holds C_BaseAnimating's. False: not an animating model,
    // or it failed.
    bool ClientSetupBones(const void* clientEnt, float (*out)[12]);
    // Entity indexes of the props mounted guns turn (50cal / TOW model; the
    // func_50cal / func_tow itself is a brush with no model of its own).
    // Rescanned at most once a second.
    int CollectMountedGunProps(int* indexes, int maxProps);
    bool GetEntityAbsOrigin(C_BaseEntity* entity, Vector& out);   // the field: of a thing riding on another only its place on that
    static bool GetEntityPlace(C_BaseEntity* entity, Vector& origin, QAngle& angles);   // in the world, by the game's own getters
    // Client model precache index of a model path, -1 if the map does not use it.
    int ModelPrecacheIndex(const char* name);
    // Entity lump (BSP lump 0) of maps/<map>.bsp through the engine filesystem
    // (VPKs included). Returns its size, or a negative code: -1 no filesystem,
    // -2 open failed, -3 not a BSP, -4 bad lump, -5 short read, -6 LZMA lump
    // that did not decode (Blue Shift's lumps are LZMA; decoded here).
    // Reads up to ~1 MB, so call it once per map load, not per frame.
    int ReadMapEntityLump(const char* map, std::string& out);
    // Entity indexes whose model index is one of modelIndexes (no strings
    // compared; a full entity-list pass, so call it sparingly).
    int CollectEntitiesWithModelIndex(const int* modelIndexes, int modelCount, int* out, int maxOut);
    // Model index of the entity at entityIndex if it exists and is not
    // EF_NODRAW; -1 otherwise. Fills its abs origin (may be stale while the
    // entity is dormant, so check line of sight).
    int VisibleEntityModelIndex(int entityIndex, Vector& origin);
    // EF_NODRAW set on the entity (m_fEffects); false when null or unreadable.
    bool EntityNoDraw(C_BaseEntity* ent);
    int RpgLaserOnOffset() const;
    // True when m_bLaserOn was found in DT_Weapon_RPG (not the fallback offset).
    bool RpgLaserOnResolved() const;
    int RpgLaserDotOffset() const;
    C_BaseEntity* FindEntityByNetworkNameContains(const char* token);
    // Networked bool at a scanned player offset. Retires the offset if it ever
    // reads a value that is not 0 or 1. Returns -1 when unavailable.
    int ReadPlayerFlagByte(int& offset);
    int ReadWeaponClip(C_BaseEntity* weapon);
    // The local player's reserve of the weapon's primary ammo (-1 = unknown).
    int ReadWeaponReserve(C_BaseEntity* weapon);
    // Single player: set the active weapon's clip on the server (the game's
    // own count). Only when the server clip equals expectClip. Returns false
    // (nothing written) when the server weapon cannot be reached safely.
    // allowRaise: one round more is allowed (a chambered round the mod took
    // out of the count for the game's reload, given back on top).
    bool SetServerActiveWeaponClip(int expectClip, int newClip, bool allowRaise = false);
    // Single player: rounds above `keep` in the clip of a gun that was put away
    // go back to the player's reserve, on the server, and both entities are sent
    // to the client. weaponHandle: the gun's client handle. Returns the rounds
    // moved (0 = nothing to move or not possible); reserve = the count after it.
    // mayFill: also up to `keep`, out of the reserve (then < 0 = so many went into the gun).
    int ReturnClipToReserve(uint32_t weaponHandle, int keep, int maxClip, int& reserve, bool mayFill = false);
    // The server's own clip of the active weapon (-1 = not available); the client's copy follows a frame or two later.
    int ReadServerActiveWeaponClip();
    // The same for the player's reserve of its ammo (-1 = not available, or the game counts otherwise).
    int ReadServerActiveWeaponReserve();
    // Every reserve count the mod writes: the client is told too, else it shows (and the reload worked with) the old one
    // until the game changes that ammo itself (user 2026-12-28: stashed magazines did not count, then came back at once).
    bool WriteServerReserve(int type, int rounds);
    // Server CBaseEntity of an entity index (single player: the server is in
    // this process), via VEngineServer021 PEntityOfEntIndex; nullptr if none.
    void* ServerEntityByIndex(int index);
    // Mark a server entity fully changed (edict FL_EDICT_CHANGED | FL_FULL_EDICT_CHANGED), so fields
    // written directly (no NetworkStateChanged) are sent to the client. False if it has no edict.
    bool MarkServerEntityChanged(int index);
    // Server CBaseEntity of the local player's active weapon (nullptr if none).
    // The one lookup behind every server clip / attack-time access.
    void* ServerActiveWeapon();
    // Quick draw: right after the active weapon changed, cuts the server weapon's
    // next primary / secondary attack time (the deploy wait) to curtime + capSec.
    // Call every usercmd; returns true on the tick it shortened a timer.
    bool ClampServerWeaponDeploy(float capSec);
    // The active server weapon's wait before its next attack (primary,
    // secondary, the player's next attack) cut to curtime + capSec where it is
    // further ahead. oldPri / oldSec out: the waits before (s from now). True
    // when it shortened one. Fast fire after a manual reload, crowbar refire.
    bool CutActiveWeaponWait(float capSec, float* oldPriOut = nullptr, float* oldSecOut = nullptr);
    // Inner part of the two above (server weapon entity, curtime known).
    bool CutWeaponWait(char* entity, float now, float capSec, float& oldPri, float& oldSec);
    bool WeaponHasNoAmmo(C_BaseEntity* weapon);
    // m_nBody (bodygroups) of a client entity; -1 if unknown.
    int ReadEntityBody(void* entity);
    bool WriteEntityBody(void* entity, int body);
    // RPG m_bNeedReload and base m_bInReload (0/1, -1 = unknown).
    int ReadWeaponReloadFlags(void* weapon, int& needReload, int& inReload);
    const char* GetActiveWeaponModelName();
    const char* GetEntityModelName(C_BaseEntity* entity);
    // Precache/load a client model by path. Null if the file is missing.
    void* FindOrLoadModel(const char* name);
    const char* GetEntityNetworkName(int entityIndex);
    const char* GetEntityClientClassName(C_BaseEntity* entity);
    struct InventoryWeapon
    {
        int entityIndex = 0;
        const char* modelName = nullptr;
        const char* networkName = nullptr;
    };
    int CollectInventoryWeapons(InventoryWeapon* out, int maxCount);
    int CycleWeaponSelect(int direction);
    bool ClientCmd(const char* szCmdString);
    bool ClientCmd_Unrestricted(const char* szCmdString);
    // IVEngineClient slot 1. Samples static + dynamic light at a world point.
    // Does not include the deferred flashlight projection. False on SEH / junk.
    bool TryGetLightForPoint(const Vector& pos, Vector& outRgb, bool clamp = true) const;
    int GetMatQueueMode() const;
    void ResolveMaterialThreadSlots() const;
    bool MaterialThreadSlotsValid() const { return m_MatSlotsValid; }
    int EndFrameVTableSlot() const { return m_MatEndFrameSlot; }
    void ProbeMatQueueModeFromRenderView();
    bool SetMatQueueMode(int mode) const;
    void ExecuteQueuedMaterials() const;
    bool SetConVarInt(const char* name, int value) const;
    bool SetConVarFloat(const char* name, float value) const;
    bool GetConVarInt(const char* name, int& value) const;
    bool GetConVarFloat(const char* name, float& value) const;
    // ICvar::FindVar (slot-probed); null when the cvar does not exist.
    void* FindConVar(const char* name) const;
    bool MaterialVTableMatchesDump() const;

    static void logMsg(const char* fmt, ...);
    static void errorMsg(const char* msg);
    // A signature or byte check that no longer matches the game (usually a Black Mesa update), counted
    // once per name so VR can warn in the headset (ShowToast) instead of only in bmvr_log.txt.
    // debugOnly: the offset only feeds a debug feature (PerfLog stats, profiling, headless logs);
    // players lose nothing, so it shows on the VR panel's Debug tab only, never in the toast.
    static void noteMissingOffset(const char* what, bool debugOnly = false);
    static int missingOffsetCount();        // gameplay offsets (the out-of-date toast)
    static int missingDebugOffsetCount();   // debug-only offsets (Debug tab)
    static bool InstallVertexFormatWarningFilter() { return false; }
    static void UninstallVertexFormatWarningFilter() {}
};

#ifdef _DEBUG
#define LOG(fmt, ...) Game::logMsg("[LOG] " fmt, ##__VA_ARGS__)
#else
#define LOG(fmt, ...)
#endif
