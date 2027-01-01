// The sound of a breaking window comes from the window (user 2026-12-27: a prop thrown through glass often made none).
// The game's own bug: CBreakableSurface::Die plays it at the entity's origin (PhysBreakSound, server.dll 0x1F9A90 on
// beta 27526170; found by its code), and a window is a brush without one: the sound came from the map's 0 0 0, for
// every way to break it.
#include "bmvr_prof.h"
#include "vr_carry_weapon.h"
#include "vr_glass_sound.h"
#include "game.h"
#include "sdk.h"
#include "hooks.h"
#include "server_datamap.h"
#include "bmvr_seh.h"

#include <cstring>

namespace
{
    using namespace ServerDataMap;

    typedef void(__cdecl* tPhysBreakSound)(void* ent, void* phys, Vector at);
    Hook<tPhysBreakSound> hkPhysBreakSound;

    // The middle of the pane, from two corners of it.
    bool PaneCentre(void* ent, Vector& at)
    {
        const void* map = ent ? DataMapOf(ent) : nullptr;
        const int a = map ? FindField(map, "m_vULVertex", kFieldVector) : -1, b = map ? FindField(map, "m_vLRVertex", kFieldVector) : -1;
        Vector ul{}, lr{};
        if (a <= 0 || b <= 0 || !ReadAt(ent, a, ul) || !ReadAt(ent, b, lr))
            return false;
        at = (ul + lr) * 0.5f;
        return std::isfinite(at.x + at.y + at.z) && at.LengthSqr() > 1.f;
    }

    void __cdecl dPhysBreakSound(void* ent, void* phys, Vector at)
    {
        BMVR_PROF("hook dPhysBreakSound");
        if (Vector pane{}; at.LengthSqr() < 1.f && PaneCentre(ent, pane))
        {
            static int s_logs = 0;
            if (s_logs++ < 20)
                Game::logMsg("Window broken: its sound from (%.0f %.0f %.0f), not the map's 0 0 0%s", pane.x, pane.y, pane.z,
                    phys ? "" : " (NO PHYSICS OBJECT: the game plays none)");
            at = pane;
        }
        hkPhysBreakSound.fOriginal(ent, phys, at);
    }
}

void GlassSound::Install(HMODULE server)
{
    static bool s_done = false;
    if (!server || s_done)
        return;
    s_done = true;
    unsigned char* fn = bmvr::FindUniqueCode(server, "558BEC8B4D0C85C9741A8B01FF9098000000508D45105068????????E8????????83C40C5DC3");
    if (!fn || hkPhysBreakSound.createHook(fn, &dPhysBreakSound) || hkPhysBreakSound.enableHook())
    {
        Game::logMsg("Window break sound: not as traced, left where the game plays it");
        Game::noteMissingOffset("window break sound");
        return;
    }
    Game::logMsg("Hook enabled: window break sound 0x%X", static_cast<unsigned>(fn - reinterpret_cast<unsigned char*>(server)));
}
