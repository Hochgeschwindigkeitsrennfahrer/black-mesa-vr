#pragma once
#include <atomic>
#include <iostream>
#include "MinHook.h"
#include "bmvr_prof.h"
#include "vr_held_clutter.h"

class Game;
class VR;
class ITexture;
class IMaterial;
struct SourceRect_t
{
    int x;
    int y;
    int width;
    int height;
};
class CViewSetup;
class CUserCmd;
class QAngle;
class Vector;
struct ModelRenderInfo_t;
struct Ray_t;
class CTraceFilter;
class CGameTrace;

template <typename T>
struct Hook
{
    bmvr::prof::GameFn<T> fOriginal;
    LPVOID pTarget = nullptr;
    bool isEnabled = false;

    int createHook(LPVOID targetFunc, LPVOID detourFunc)
    {
        if (!targetFunc)
            return 1;
        if (MH_CreateHook(targetFunc, detourFunc, reinterpret_cast<LPVOID*>(&fOriginal)) != MH_OK)
            return 1;
        pTarget = targetFunc;
        return 0;
    }

    int enableHook()
    {
        if (!pTarget)
            return 1;
        if (isEnabled)
            return 0;
        if (MH_EnableHook(pTarget) != MH_OK)
            return 1;
        isEnabled = true;
        return 0;
    }
};

typedef ITexture*(__thiscall* tGetRenderTarget)(void* thisptr);
// Black Mesa: 3-arg RenderView (no separate hudViewSetup). L4D2VR is 4-arg.
typedef void(__thiscall* tRenderView)(void* thisptr, CViewSetup& setup, int nClearFlags, int whatToDraw);
typedef bool(__thiscall* tCreateMove)(void* thisptr, float flInputSampleTime, CUserCmd* cmd);
typedef void(__thiscall* tLevelInit)(void* thisptr, const char* newmap);
typedef void(__thiscall* tLevelShutdown)(void* thisptr);
typedef void(__thiscall* tCalcViewModelView)(void* thisptr, void* owner, const Vector& eyePosition, const QAngle& eyeAngles);
typedef void(__thiscall* tAdjustEngineViewport)(void* thisptr, int& x, int& y, int& width, int& height);
typedef void(__thiscall* tViewport)(void* thisptr, int x, int y, int width, int height);
typedef void(__thiscall* tGetViewport)(void* thisptr, int& x, int& y, int& width, int& height);
typedef void(__thiscall* tGetRenderTargetDimensions)(void* thisptr, int& width, int& height);
typedef void(__thiscall* tDepthRange)(void* thisptr, float zNear, float zFar);
typedef void(__thiscall* tSetHeightClipMode)(void* thisptr, int mode);
typedef void(__thiscall* tMatBind)(void* thisptr, IMaterial* material, void* proxyData);
typedef void(__thiscall* tDrawModelExecute)(void* thisptr, void* state, const ModelRenderInfo_t& info, void* pCustomBoneToWorld);
typedef void*(__cdecl* tLightcacheFindNearest)(int x, int y, int z, int flags);
typedef void(__thiscall* tPushRenderTargetAndViewport)(void* thisptr, ITexture* pTexture, ITexture* pDepthTexture, int nViewX, int nViewY, int nViewW, int nViewH);
typedef void(__thiscall* tPopRenderTargetAndViewport)(void* thisptr);
typedef void(__thiscall* tDrawScreenSpaceRectangle)(void* thisptr, IMaterial* material,
    int destX, int destY, int width, int height,
    float srcX0, float srcY0, float srcX1, float srcY1,
    int srcWidth, int srcHeight, void* clientRenderable, int xDice, int yDice);
typedef void(__thiscall* tCopyRenderTargetToTextureEx)(void* thisptr, ITexture* texture,
    int renderTargetId, SourceRect_t* srcRect, SourceRect_t* dstRect);
typedef void(__thiscall* tVgui_Paint)(void* thisptr, int mode);
typedef void(__thiscall* tGetBackBufferDimensions)(void* thisptr, int& width, int& height);
typedef void(__thiscall* tGetScreenSize)(void* thisptr, int& width, int& height);
typedef float(__thiscall* tGetScreenAspectRatio)(void* thisptr);
typedef void(__thiscall* tNewRendererUpdatePerCamera)(void* thisptr, void* a1, void* view, bool secondary, void* a4);
typedef void(__cdecl* tClientPvsVoid)();
typedef void(__thiscall* tOcclusionBeginView)(void* thisptr, int viewId, int a2, const float* plane, bool a4);
typedef void(__thiscall* tOccluderSetView)(void* thisptr, const float* origin, float fov, const float* worldToView,
    const float* viewToProjection, const float* nearPlane);
typedef void(__thiscall* tDrawWorldLists)(void* thisptr, void* renderContext, void* list, unsigned long flags, float waterZAdjust);
typedef bool(__thiscall* tOccluderIsOccluded)(void* thisptr, const float* mins, const float* maxs);
typedef void(__thiscall* tComputeViewMatrices)(void* thisptr, void* worldToView, void* viewToProjection, void* worldToProjection);
typedef ITexture*(__thiscall* tCreateNamedRTEx)(void* thisptr, const char* name, int w, int h, int sizeMode, int format, int depth, unsigned textureFlags, unsigned renderTargetFlags);
typedef void(__thiscall* tEndRTAlloc)(void* thisptr);
typedef void(__thiscall* tDrawFilledRect)(void* thisptr, int x0, int y0, int x1, int y1);
typedef void(__thiscall* tDrawTexturedRect)(void* thisptr, int x0, int y0, int x1, int y1);
typedef void(__thiscall* tPanelSetSize)(void* thisptr, unsigned int vpanel, int wide, int tall);
typedef float(__thiscall* tGetViewModelFOV)(void* thisptr);
typedef void(__thiscall* tDrawViewModelList)(void* thisptr, void* list, int flags);
typedef BOOL(WINAPI* tGetCursorPos)(LPPOINT point);
typedef BOOL(WINAPI* tSetCursorPos)(int x, int y);
typedef void(__thiscall* tEndFrame)(void* thisptr);
typedef void(__thiscall* tTraceRay)(void* thisptr, const Ray_t& ray, unsigned int fMask, CTraceFilter* filter, CGameTrace* pTrace);
typedef void(__thiscall* tImpulseCommands)(void* thisptr);
typedef void(__thiscall* tUpdateFlashlightState)(void* thisptr, void* flashlightState);
typedef void(__thiscall* tBmFlashlightUpdate)(void* thisptr, Vector* pos, void* player, Vector* fwd, Vector* right, Vector* up);
typedef Vector*(__thiscall* tWeaponShootPosition)(void* thisptr, Vector* out);
typedef void(__thiscall* tGrabSetTarget)(void* thisptr, Vector* pos, QAngle* ang);
typedef void(__thiscall* tPlayerUse)(void* thisptr);
typedef int(__thiscall* tObjectCaps)(void* thisptr);
typedef void(__thiscall* tGetShootAngles)(void* thisptr, QAngle* out);
typedef void*(__cdecl* tGrenadeCreate)(int type, Vector* velocity, void* angImpulse, void* owner, void* thrower, int mode);
typedef bool(__cdecl* tGrenadeThrowPosition)(void* grenade, Vector* pos, QAngle* ang, void* owner);
typedef void(__fastcall* tSnarkThrow)(void* weapon, void* edx, void* owner, float fspeed, float uspeed);
typedef bool(__fastcall* tShouldSwitchWeapon)(void* rules, void* edx, void* player, void* weapon);
typedef bool(__fastcall* tWeaponCanSwitchTo)(void* player, void* edx, void* weapon);
typedef bool(__fastcall* tSwitchToNextBestWeapon)(void* player, void* edx, void* current);
typedef void(__thiscall* tSetAbsVelocity)(void* entity, const Vector* velocity);
typedef void*(__cdecl* tProjectileCreate)(int type, Vector* target, float speed, void* owner, void* thrower);
typedef int(__thiscall* tGetAttachmentVec)(void* thisptr, int number, Vector* origin, QAngle* angles);
typedef void(__cdecl* tFormatViewModelAttachment)(Vector* origin, bool inverse);
typedef int(__thiscall* tGetAttachmentMatrix)(void* thisptr, int number, float* matrix);
typedef void(__thiscall* tTauBeamView)(void* thisptr, Vector* startEnd, void* a2, float a3, int a4, int a5);
typedef void(__thiscall* tTauBeamWorld)(void* thisptr, Vector* impact, Vector* normal, float width);
typedef void(__thiscall* tTauBeamFireTrace)(void* thisptr);
typedef void(__thiscall* tGluonImpactTrace)(void* thisptr, void* player, CGameTrace* trace);
// BM weapons' shared bullet routine (Offsets::kBmBulletFire_Server / _Client): this = shooter.
typedef void*(__thiscall* tBmBulletFire)(void* thisptr, void* a1, void* angles, int weaponId, int attack, int a5);
// BM weapons' WeaponSound(type, soundtime, extra) (Offsets::kBmWeaponSound_Client / _Server): this = weapon.
typedef void(__thiscall* tBmWeaponSound)(void* thisptr, int type, float soundtime, int extra);
typedef void(__thiscall* tGluonBeamUpdate)(void* thisptr);
typedef void(__thiscall* tGluonBeamFxSet)(void* thisptr, void* viewmodel, Vector* start, Vector* mid, Vector* end);
typedef int(__thiscall* tGluonBeamFxDraw)(void* thisptr, unsigned flags);
typedef void(__thiscall* tParticleSetControlPoint)(void* thisptr, int index, Vector* origin);
typedef void(__thiscall* tParticleMgrAddEffect)(void* thisptr, void* effect);
typedef void(__thiscall* tRpgUpdateLaser)(void* thisptr);
typedef void(__thiscall* tHudCrosshairPaint)(void* thisptr);
typedef int(__thiscall* tSpriteRendererDraw)(void* thisptr, void* entity, void* model,
    float* origin, float* angles, float scale, void* attach, int a7, int a8, int a9,
    unsigned a10, unsigned a11, unsigned a12, unsigned a13, float frame, int a15);
typedef void(__thiscall* tViewRenderBeamsDraw)(void* thisptr, void* beam);
// client.dll FUN_102dcbf0 — second DrawSprite path (stdcall, ret 0x20).
// IClientRenderable* on the stack; origin comes from vtable+4.
typedef int(__stdcall* tSpriteRenderableDraw)(void* renderable, float scale, float frame,
    int rendermode, int renderfx, unsigned char* color, float hdr, unsigned* unk);
typedef int(__thiscall* tEnvLaserDotDraw)(void* thisptr, unsigned flags);
typedef void(__cdecl* tSpriteQuad)(float* origin, float width, float height, unsigned color);
typedef void(__cdecl* tSpriteAxes)(int type, const float* origin, const float* angles, float* fwd, float* right, float* up);

class Hooks
{
public:
    static inline Game* m_Game;
    static inline VR* m_VR;

    static inline Hook<tGetRenderTarget> hkGetRenderTarget;
    static inline Hook<tRenderView> hkRenderView;
    static inline Hook<tCreateMove> hkCreateMove;
    static inline Hook<tLevelInit> hkLevelInit;
    static inline Hook<tLevelShutdown> hkLevelShutdown;
    static inline Hook<tCalcViewModelView> hkCalcViewModelView;
    static inline Hook<tAdjustEngineViewport> hkAdjustEngineViewport;
    static inline Hook<tViewport> hkViewport;
    static inline Hook<tGetViewport> hkGetViewport;
    static inline Hook<tGetViewport> hkGetViewportQueued;
    static inline Hook<tGetRenderTargetDimensions> hkGetRenderTargetDimensions;
    static inline Hook<tGetRenderTargetDimensions> hkGetRenderTargetDimensionsBase;
    static inline Hook<tGetRenderTargetDimensions> hkGetRenderTargetDimensionsQueued;
    static inline Hook<tDepthRange> hkDepthRange;
    static inline Hook<tDepthRange> hkDepthRangeQueued;
    static inline Hook<tSetHeightClipMode> hkSetHeightClipMode;
    static inline Hook<tSetHeightClipMode> hkSetHeightClipModeQueued;
    static inline Hook<tMatBind> hkMatBind;
    static inline Hook<tMatBind> hkMatBindQueued;
    static inline Hook<tDrawModelExecute> hkDrawModelExecute;
    static inline Hook<tLightcacheFindNearest> hkLightcacheFindNearest;
    static inline Hook<tPushRenderTargetAndViewport> hkPushRenderTargetAndViewport;
    static inline Hook<tPopRenderTargetAndViewport> hkPopRenderTargetAndViewport;
    static inline Hook<tDrawScreenSpaceRectangle> hkDrawScreenSpaceRectangle;
    static inline Hook<tCopyRenderTargetToTextureEx> hkCopyRenderTargetToTextureEx;
    static inline Hook<tVgui_Paint> hkVgui_Paint;
    static inline Hook<tGetBackBufferDimensions> hkGetBackBufferDimensions;
    static inline Hook<tGetScreenSize> hkGetScreenSize;
    static inline Hook<tGetScreenAspectRatio> hkGetScreenAspectRatio;
    static inline Hook<tComputeViewMatrices> hkComputeViewMatrices;
    static inline Hook<tNewRendererUpdatePerCamera> hkNewRendererUpdatePerCamera;
    static inline Hook<tClientPvsVoid> hkClientUpdatePvsNotifiers;
    static inline Hook<tClientPvsVoid> hkClientPvsNotifierCheck;
    static inline Hook<tOcclusionBeginView> hkOcclusionBeginView;
    static inline Hook<tOccluderSetView> hkOccluderSetView;
    static inline Hook<tOccluderIsOccluded> hkOccluderIsOccluded;
    static inline Hook<tDrawWorldLists> hkDrawWorldLists;
    // Set when a leftover main view was skipped / when a view marked the
    // client PVS notifiers; both cleared by the FRAME_RENDER_END check.
    static inline bool m_SkippedViewSinceCheck = false;
    static inline bool m_PvsSeenSinceCheck = false;
    static inline Hook<tCreateNamedRTEx> hkCreateNamedRTEx;
    static inline Hook<tEndRTAlloc> hkEndRTAlloc;
    static inline Hook<tDrawFilledRect> hkDrawFilledRect;
    static inline Hook<tDrawTexturedRect> hkDrawTexturedRect;
    static inline Hook<tPanelSetSize> hkPanelSetSize;
    static inline Hook<tGetViewModelFOV> hkGetViewModelFOV;
    static inline Hook<tDrawViewModelList> hkDrawViewModelList;
    static inline Hook<tGetCursorPos> hkGetCursorPos;
    static inline Hook<tSetCursorPos> hkSetCursorPos;
    static inline Hook<BOOL(WINAPI*)(HWND)> hkIsIconic;
    static inline Hook<tEndFrame> hkEndFrame;
    static inline Hook<tTraceRay> hkTraceRay;
    static inline Hook<tImpulseCommands> hkImpulseCommands;
    static inline Hook<tUpdateFlashlightState> hkUpdateFlashlightState;
    static inline Hook<tBmFlashlightUpdate> hkBmFlashlightUpdate;
    static inline Hook<tWeaponShootPosition> hkClientWeaponShootPosition;
    static inline Hook<tWeaponShootPosition> hkServerWeaponShootPosition;
    static inline Hook<tWeaponShootPosition> hkServerGrabHoldOrigin;
    static inline Hook<void(__thiscall*)(void*, Vector*)> hkMountedGunTarget;
    static inline Hook<tWeaponShootPosition> hkServerBmShootSource;
    static inline Hook<tGrabSetTarget> hkGrabSetTarget;
    static inline Hook<tPlayerUse> hkPlayerUse;
    static inline Hook<tPlayerUse> hkBmPlayerUse;   // CBlackMesaPlayer::PlayerUse (the one the game runs)
    static inline Hook<tObjectCaps> hkButtonObjectCaps;
    static inline Hook<tObjectCaps> hkMomentaryObjectCaps;
    static inline Hook<tObjectCaps> hkPropDoorObjectCaps;
    static inline Hook<tObjectCaps> hkBrushDoorObjectCaps;
    static inline Hook<tGetShootAngles> hkGetShootAngles;
    static inline Hook<tGetShootAngles> hkClientGetShootAngles;
    static inline Hook<tGrenadeCreate> hkGrenadeCreate;
    static inline Hook<tGrenadeThrowPosition> hkGrenadeThrowPosition;
    static inline Hook<tSnarkThrow> hkSnarkThrow;
    static inline Hook<tShouldSwitchWeapon> hkShouldSwitchWeapon;
    static inline Hook<HeldClutter::tPairShouldCollide> hkPairShouldCollide;
    static inline Hook<HeldClutter::tGroupsShouldCollide> hkGroupsShouldCollide;
    static inline Hook<tWeaponCanSwitchTo> hkWeaponCanSwitchTo;
    static inline Hook<tSwitchToNextBestWeapon> hkSwitchToNextBestWeapon;
    static inline Hook<tGrenadeThrowPosition> hkSnarkPlace;
    static inline Hook<void(__thiscall*)(void*, void*)> hkPickupTouch;
    static inline Hook<void(__thiscall*)(void*, void*)> hkWeaponTouch;
    static inline Hook<tProjectileCreate> hkProjectileCreate;
    static inline Hook<tGetAttachmentVec> hkGetAttachmentVec;
    static inline Hook<tFormatViewModelAttachment> hkFormatViewModelAttachment;
    static inline Hook<tGetAttachmentMatrix> hkGetAttachmentMatrix;
    static inline Hook<tTauBeamView> hkTauBeamView;
    static inline Hook<tTauBeamWorld> hkTauBeamWorld;
    static inline Hook<tTauBeamFireTrace> hkTauBeamFireTrace;
    static inline Hook<tGluonImpactTrace> hkGluonImpactTrace;
    static inline Hook<tBmBulletFire> hkBmBulletFireServer;
    static inline Hook<tBmBulletFire> hkBmBulletFireClient;
    static inline Hook<tBmWeaponSound> hkBmWeaponSoundClient;
    static inline Hook<tBmWeaponSound> hkBmWeaponSoundServer;
    static inline Hook<tGluonBeamUpdate> hkGluonBeamUpdate;
    static inline Hook<tGluonBeamFxSet> hkGluonBeamFxSet;
    static inline Hook<tGluonBeamFxDraw> hkGluonBeamFxDraw;
    static inline Hook<tParticleSetControlPoint> hkParticleSetControlPoint;
    static inline Hook<tParticleMgrAddEffect> hkParticleMgrAddEffect;
    static inline Hook<tRpgUpdateLaser> hkRpgUpdateLaser;
    static inline Hook<tHudCrosshairPaint> hkHudCrosshairPaint;
    static inline Hook<tSpriteRendererDraw> hkSpriteRendererDraw;
    static inline Hook<tViewRenderBeamsDraw> hkViewRenderBeamsDraw;
    static inline Hook<tSpriteRenderableDraw> hkSpriteRenderableDraw;
    static inline Hook<tEnvLaserDotDraw> hkEnvLaserDotDraw;
    static inline Hook<tSpriteQuad> hkSpriteQuad;
    static inline Hook<tSpriteAxes> hkSpriteAxes;

    Hooks() = default;
    explicit Hooks(Game* game);
    ~Hooks();

    int initSourceHooks();

    static ITexture* __fastcall dGetRenderTarget(void* ecx, void* edx);
    static void __fastcall dRenderView(void* ecx, void* edx, CViewSetup& setup, int nClearFlags, int whatToDraw);
    static bool __fastcall dCreateMove(void* ecx, void* edx, float flInputSampleTime, CUserCmd* cmd);
    static void __fastcall dLevelInit(void* ecx, void* edx, const char* newmap);
    static void __fastcall dLevelShutdown(void* ecx, void* edx);
    static void __fastcall dCalcViewModelView(void* ecx, void* edx, void* owner, const Vector& eyePosition, const QAngle& eyeAngles);
    static void __fastcall dAdjustEngineViewport(void* ecx, void* edx, int& x, int& y, int& width, int& height);
    static void __fastcall dViewport(void* ecx, void* edx, int x, int y, int width, int height);
    static void __fastcall dGetViewport(void* ecx, void* edx, int& x, int& y, int& width, int& height);
    static void __fastcall dGetRenderTargetDimensions(void* ecx, void* edx, int& width, int& height);
    static void __fastcall dDepthRange(void* ecx, void* edx, float zNear, float zFar);
    static void __fastcall dSetHeightClipMode(void* ecx, void* edx, int mode);
    static void __fastcall dSetHeightClipModeQueued(void* ecx, void* edx, int mode);
    static void SetMatBindHooks(bool on);
    static void __fastcall dMatBind(void* ecx, void* edx, IMaterial* material, void* proxyData);
    static void __fastcall dDrawModelExecute(void* ecx, void* edx, void* state, const ModelRenderInfo_t& info, void* pCustomBoneToWorld);
    static void __fastcall DrawModelBody(void* ecx, void* edx, void* state, const ModelRenderInfo_t& info, void* pCustomBoneToWorld);
    static void* __cdecl dLightcacheFindNearest(int x, int y, int z, int flags);
    static void __fastcall dPushRenderTargetAndViewport(void* ecx, void* edx, ITexture* pTexture, ITexture* pDepthTexture, int nViewX, int nViewY, int nViewW, int nViewH);
    static void __fastcall dPopRenderTargetAndViewport(void* ecx, void* edx);
    static void __fastcall dDrawScreenSpaceRectangle(void* ecx, void* edx, IMaterial* material,
        int destX, int destY, int width, int height,
        float srcX0, float srcY0, float srcX1, float srcY1,
        int srcWidth, int srcHeight, void* clientRenderable, int xDice, int yDice);
    static void __fastcall dDrawScreenSpaceRectangleBody(void* ecx, void* edx, IMaterial* material,
        int destX, int destY, int width, int height,
        float srcX0, float srcY0, float srcX1, float srcY1,
        int srcWidth, int srcHeight, void* clientRenderable, int xDice, int yDice);
    static void __fastcall dCopyRenderTargetToTextureEx(void* ecx, void* edx, ITexture* texture,
        int renderTargetId, SourceRect_t* srcRect, SourceRect_t* dstRect);
    static void __fastcall dVGui_Paint(void* ecx, void* edx, int mode);
    static void __fastcall dGetBackBufferDimensions(void* ecx, void* edx, int& width, int& height);
    static void __fastcall dGetScreenSize(void* ecx, void* edx, int& width, int& height);
    static float __fastcall dGetScreenAspectRatio(void* ecx, void* edx);
    static void __fastcall dNewRendererUpdatePerCamera(void* ecx, void* edx, void* a1, void* view, bool secondary, void* a4);
    static void __cdecl dClientUpdatePvsNotifiers();
    static void __cdecl dClientPvsNotifierCheck();
    static void __fastcall dOcclusionBeginView(void* ecx, void* edx, int viewId, int a2, const float* plane, bool a4);
    static void __fastcall dOccluderSetView(void* ecx, void* edx, const float* origin, float fov, const float* worldToView,
        const float* viewToProjection, const float* nearPlane);
    static void ReplayOccluderView(int eye);
    static bool __fastcall dOccluderIsOccluded(void* ecx, void* edx, const float* mins, const float* maxs);
    static void __fastcall dDrawWorldLists(void* ecx, void* edx, void* renderContext, void* list, unsigned long flags, float waterZAdjust);
    static void __fastcall dComputeViewMatrices(void* ecx, void* edx, void* worldToView, void* viewToProjection, void* worldToProjection);
    static void ApplyFxaaParams();
    static ITexture* __fastcall dCreateNamedRTEx(void* ecx, void* edx, const char* name, int w, int h, int sizeMode, int format, int depth, unsigned textureFlags, unsigned renderTargetFlags);
    static ITexture* __fastcall CreateNamedRTExBody(void* ecx, void* edx, const char* name, int w, int h, int sizeMode, int format, int depth, unsigned textureFlags, unsigned renderTargetFlags, void* caller);
    static void __fastcall dEndRTAlloc(void* ecx, void* edx);
    static void __fastcall dDrawFilledRect(void* ecx, void* edx, int x0, int y0, int x1, int y1);
    static void __fastcall dDrawTexturedRect(void* ecx, void* edx, int x0, int y0, int x1, int y1);
    static void __fastcall dPanelSetSize(void* ecx, void* edx, unsigned int vpanel, int wide, int tall);
    static float __fastcall dGetViewModelFOV(void* ecx, void* edx);
    static void __fastcall dDrawViewModelList(void* ecx, void* edx, void* list, int flags);
    static BOOL WINAPI dGetCursorPos(LPPOINT point);
    static BOOL WINAPI dSetCursorPos(int x, int y);
    static BOOL WINAPI dIsIconic(HWND window);
    static inline std::atomic<bool> s_TellMinimised{ false };   // test command bmvr_minimise 2: the game's own way
    static void __fastcall dEndFrame(void* ecx, void* edx);
    static void __fastcall dTraceRay(void* ecx, void* edx, const Ray_t& ray, unsigned int fMask, CTraceFilter* filter, CGameTrace* pTrace);
    static void __fastcall dImpulseCommands(void* ecx, void* edx);
    static void __fastcall dUpdateFlashlightState(void* ecx, void* edx, void* flashlightState);
    static void __fastcall UpdateFlashlightStateBody(void* ecx, void* edx, void* flashlightState);
    static Vector* __fastcall dClientWeaponShootPosition(void* ecx, void* edx, Vector* out);
    static Vector* __fastcall dServerWeaponShootPosition(void* ecx, void* edx, Vector* out);
    static void __fastcall dMountedGunTarget(void* ecx, void* edx, Vector* out);
    static Vector* __fastcall dServerGrabHoldOrigin(void* ecx, void* edx, Vector* out);
    static Vector* __fastcall dServerBmShootSource(void* ecx, void* edx, Vector* out);
    static void __fastcall dGrabSetTarget(void* ecx, void* edx, Vector* pos, QAngle* ang);
    static void __fastcall GrabSetTargetBody(void* ecx, void* edx, Vector* pos, QAngle* ang, void* caller);
    static void __fastcall dPlayerUse(void* ecx, void* edx);
    static void __fastcall dBmPlayerUse(void* ecx, void* edx);
    static void PlayerUseAround(void* ecx, tPlayerUse original);
    // The player uses a server entity (its "Use" input). useType: 0 off, 1 on, 3 toggle. False = not possible here.
    static bool ServerUse(void* player, void* ent, int useType);
    static int __fastcall dButtonObjectCaps(void* ecx, void* edx);
    static int __fastcall dMomentaryObjectCaps(void* ecx, void* edx);
    static int __fastcall dPropDoorObjectCaps(void* ecx, void* edx);
    static int __fastcall dBrushDoorObjectCaps(void* ecx, void* edx);
    static void __fastcall dBmFlashlightUpdate(void* ecx, void* edx, Vector* pos, void* player, Vector* fwd, Vector* right, Vector* up);
    static void __fastcall dGetShootAngles(void* ecx, void* edx, QAngle* out);
    static void __fastcall dClientGetShootAngles(void* ecx, void* edx, QAngle* out);
    static void* __cdecl dGrenadeCreate(int type, Vector* velocity, void* angImpulse, void* owner, void* thrower, int mode);
    static void* __cdecl GrenadeCreateBody(int type, Vector* velocity, void* angImpulse, void* owner, void* thrower, int mode);
    static void __fastcall dSnarkThrow(void* weapon, void* edx, void* owner, float fspeed, float uspeed);
    static void __fastcall SnarkThrowBody(void* weapon, void* edx, void* owner, float fspeed, float uspeed);
    static void __fastcall dPickupTouch(void* item, void* edx, void* other);
    static void __fastcall dWeaponTouch(void* weapon, void* edx, void* other);
    static bool __cdecl dSnarkPlace(void* snark, Vector* pos, QAngle* ang, void* owner);
    static bool __fastcall dShouldSwitchWeapon(void* rules, void* edx, void* player, void* weapon);
    static bool __fastcall dSwitchToNextBestWeapon(void* player, void* edx, void* current);
    static bool __fastcall SwitchToNextBestWeaponBody(void* player, void* edx, void* current, void* caller);
    // GetTickCount of the last empty auto-switch refused for an exhaustible weapon (RPG, frag,
    // snark, tripmine, satchel; repeats every frame while it stays empty). Server -> VR thread:
    // VR::UpdateEmptyAutoSwitch puts the hands empty for the throwables.
    static inline std::atomic<unsigned long> s_EmptySwitchRefusedTick{ 0 };
    static inline std::atomic<void*> s_EmptySwitchRefusedWeapon{ nullptr };   // server weapon refused
    // VR -> server: the RPG's last rocket left the tube (GetTickCount); the next refused RPG switch
    // plays "ammo depleted" then, like the guns' last shot, not when the last rocket left the reserve.
    static inline std::atomic<unsigned long> s_RpgLastRocketFiredTick{ 0 };
    // One-byte auto-switch toggles (AutoSwitchEmpty / AutoSwitchPickup); called per CreateMove.
    static void ApplyAutoSwitchPatches();
    static inline bool s_AutoSwitchSitesTried = false;
    static inline unsigned char* s_AutoSwitchEmptyInsn = nullptr;
    static inline unsigned char* s_AutoSwitchEquipInsn = nullptr;
    // Guns with no ammo at all can be drawn when the player picks them (AutoSwitchEmpty off only:
    // with it on the game would switch straight away again).
    static bool __fastcall dWeaponCanSwitchTo(void* player, void* edx, void* weapon);
    static bool CanDrawEmptyGuns();
    static void RequestWeapon(int entityIndex);   // the weapon the player asked for (CreateMove)
    static inline std::atomic<int> s_RequestedWeapon{ 0 };
    static inline std::atomic<unsigned long> s_RequestedWeaponTick{ 0 };
    static inline unsigned char* s_CanSwitchAmmoInsn = nullptr;
    static inline unsigned char* s_DeployAmmoInsn = nullptr;
    static inline unsigned char* s_ShotgunHevPushInsn = nullptr;   // permanent `jmp` over the game's HEV call
    static inline bool s_ShotgunHevSkipped = false;
    static bool __cdecl dGrenadeThrowPosition(void* grenade, Vector* pos, QAngle* ang, void* owner);
    static void* __cdecl dProjectileCreate(int type, Vector* target, float speed, void* owner, void* thrower);
    static void* __cdecl ProjectileCreateBody(int type, Vector* target, float speed, void* owner, void* thrower);
    static int __fastcall dGetAttachmentVec(void* ecx, void* edx, int number, Vector* origin, QAngle* angles);
    static void __cdecl dFormatViewModelAttachment(Vector* origin, bool inverse);
    static int __fastcall dGetAttachmentMatrix(void* ecx, void* edx, int number, float* matrix);
    static void __fastcall dTauBeamView(void* ecx, void* edx, Vector* startEnd, void* a2, float a3, int a4, int a5);
    static void __fastcall dTauBeamWorld(void* ecx, void* edx, Vector* impact, Vector* normal, float width);
    static void __fastcall dTauBeamFireTrace(void* ecx, void* edx);
    static void __fastcall dGluonImpactTrace(void* ecx, void* edx, void* player, CGameTrace* trace);
    static void* __fastcall dBmBulletFireServer(void* ecx, void* edx, void* a1, void* angles, int weaponId, int attack, int a5);
    static void* __fastcall dBmBulletFireClient(void* ecx, void* edx, void* a1, void* angles, int weaponId, int attack, int a5);
    static void __fastcall dBmWeaponSoundClient(void* ecx, void* edx, int type, float soundtime, int extra);
    static void __fastcall dBmWeaponSoundServer(void* ecx, void* edx, int type, float soundtime, int extra);
    static void __fastcall dGluonBeamUpdate(void* ecx, void* edx);
    static void __fastcall dGluonBeamFxSet(void* ecx, void* edx, void* viewmodel, Vector* start, Vector* mid, Vector* end);
    static int __fastcall dGluonBeamFxDraw(void* ecx, void* edx, unsigned flags);
    static void __fastcall dParticleSetControlPoint(void* ecx, void* edx, int index, Vector* origin);
    static void __fastcall dParticleMgrAddEffect(void* ecx, void* edx, void* effect);
    static void __fastcall dRpgUpdateLaser(void* ecx, void* edx);
    static void __fastcall RpgUpdateLaserBody(void* ecx, void* edx);
    static void __fastcall dHudCrosshairPaint(void* ecx, void* edx);
    static int __fastcall dSpriteRendererDraw(void* ecx, void* edx, void* entity, void* model,
        float* origin, float* angles, float scale, void* attach, int a7, int a8, int a9,
        unsigned a10, unsigned a11, unsigned a12, unsigned a13, float frame, int a15);
    static void __fastcall dViewRenderBeamsDraw(void* ecx, void* edx, void* beam);
    static int __stdcall dSpriteRenderableDraw(void* renderable, float scale, float frame,
        int rendermode, int renderfx, unsigned char* color, float hdr, unsigned* unk);
    static int __stdcall SpriteRenderableDrawBody(void* renderable, float scale, float frame,
        int rendermode, int renderfx, unsigned char* color, float hdr, unsigned* unk);
    static int __fastcall dEnvLaserDotDraw(void* ecx, void* edx, unsigned flags);
    static void __cdecl dSpriteQuad(float* origin, float width, float height, unsigned color);
    static void __cdecl dSpriteAxes(int type, const float* origin, const float* angles, float* fwd, float* right, float* up);
    static void EnsureServerFlashlightHook();
    static void EnsureClientFlashlightHook();
    static void EnsureBmFlashlightHook();
    static void EnsureFogColorPatch();
    static void __fastcall dFogEyeVectors(void* ecx, void* edx, Vector* fwd, Vector* right, Vector* up);
    static void EnsureWeaponShootOriginHooks();
    // Returns true once every VFX hook target is resolved (installed or skipped).
    static bool EnsureWeaponVfxHooks();
    static void RestoreViewmodelArmHides();
    // Level change (VR::OnLevelInit / OnLevelShutdown): drop the cached gun header.
    static void ForgetViewmodelStudioHdr();
};
