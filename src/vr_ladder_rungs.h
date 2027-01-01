#pragma once
// Ladder rungs for hand climbing (PhysicalLadders): the world segments of
// the rungs of the ladder models placed as static props in the current map.
// Black Mesa's func_useableladder only knows two mount points; what you see
// is static props (metalladder002 sections, sewer rungs, pool ladders...).
// The map's BSP static prop lump is read once per map through the game's
// file system, and each prop with a known ladder model (table in the .cpp,
// rung heights measured from the model vertices) adds its rungs.
// prop_dynamic ladders come from the entity lump (AddMapEntities, once per
// map load); those that move with a parent (a ladder on a ceiling hatch) are
// read from the server only when a hand reaches a ladder (RefreshMovingRungs).
#include "sdk.h"
#include "trace.h"
#include <string>
#include <vector>

class Game;
namespace FingerFit { struct Handle; }

namespace bmvr::staticprops
{
    // Static props whose collision is turned 90 degrees against what is drawn
    // (the lever cabinet's cover door and handle): an invisible slab in empty
    // air, no wall for the hands and the gun. Found with the ladder props,
    // in the same read of the map's static prop lump.
    // And the open gun rack: its collision is one closed block, its guns and
    // ammo lie inside (user 2026-12-30, bm_c2a5g; 124 racks in 16 maps).
    bool HasMisplaced();
    // True for such a prop's handle entity, as the engine gives it to a trace
    // filter of type TRACE_EVERYTHING_FILTER_PROPS. Any other entity: false.
    bool IsMisplaced(const void* handleEntity);
    // The open gun rack's own walls, which its closed collision block cannot give (user 2027-01-01: hands and guns went
    // through its sides): shortens a hand's, gun's or crowbar's engine trace to them. world: the world entity.
    void ClipToRacks(const Ray_t& ray, CGameTrace& tr, const void* world);
    // Any static prop's index in the map's lump from its handle entity, as above; -1 = something else.
    int IndexOf(const void* handleEntity);

    // Static props that look solid but let shots through (their model's contents
    // are "grate"): the concrete fences around Surface Tension. index = the
    // prop's place in the map's lump, CGameTrace::hitbox of a static prop hit.
    bool IsSolidLookingGrate(int index);

    // Static props with a known button model (bmvr::buttonmodels::kModels,
    // e.g. bm_c2a5c's shutter switches), from the same read of the lump.
    struct ButtonProp
    {
        int model = -1;   // index into kModels
        Vector origin{};
        QAngle angles{};
    };
    // A copy of the current map's (empty before the first map load).
    void ButtonProps(std::vector<ButtonProp>& out);

    // Static props with "lever" in the model's file name, same read: handles
    // that are only drawn (bm_c1a2c's dummy freezer levers); and locker, fridge, stall and always locked doors.
    struct LeverProp
    {
        std::string model;   // path, lower case
        Vector origin{};
        QAngle angles{};
    };
    void LeverProps(std::vector<LeverProp>& out);
}

namespace bmvr::ladders
{
    struct Rung
    {
        Vector a, b;   // world end points (where the rails hold it)
        Vector out;    // unit, the model's own way through the ladder (either side may be the player's)
        Vector bow;    // a bent rung's middle, off the line a..b
        int model = -1; // ladder model (ModelName), for per-model grip tuning
    };
    // Path below models/ of a ladder model index ("props_c17/metalladder001.mdl").
    const char* ModelName(int model);
    // Rungs of the given map ("bm_c1a1e"); loads on the first call for a map.
    // Empty when the map could not be read or has no known ladder props.
    int MapRungs(const char* map, const Rung** out);
    // Adds the map's prop_dynamic ladder props from its entity lump (BSP
    // lump 0, read once at LevelInit). Starts the map's table over.
    void AddMapEntities(const char* map, const std::string& lump);
    // Rebuilds the rungs of ladder props that move with a parent from their
    // server entities' current pose. Event-driven (a hand reaching a ladder),
    // not per frame; does nothing on maps without such props.
    void RefreshMovingRungs(Game* game, const char* map);
    // Nearest rung point to p within maxDist (world units). The point keeps a
    // little distance from the rails. False when none is that close.
    bool NearestRung(const char* map, const Vector& p, float maxDist, Vector& onRung, float* dist = nullptr,
        Vector* axis = nullptr,    // axis: unit vector along that rung (a -> b)
        const Rung** which = nullptr);   // that rung, until the next change of map or RefreshMovingRungs
    // What a glove closes round (vr_finger_fit.h) at a point of a rung. axis: along it (either way); out: Rung::out; face:
    // from the player to it. False: that model's rungs are not measured.
    bool RungHandle(int model, const Vector& at, const Vector& axis, const Vector& out, const Vector& face, FingerFit::Handle& h);
    // True when a rung's middle lies within flatDist of p sideways and from
    // depth below p up to a little above it. False = the hand is below all
    // the rung props there (rungs that only cover a ladder's top part).
    bool RungAtOrBelow(const char* map, const Vector& p, float flatDist, float depth);
    // World pose of a server entity from its own and its move parents' local
    // poses (a child's m_vecAbsOrigin / m_angAbsRotation stay stale after its
    // parent moves). False when a link is unreadable or a parent holds it by
    // an attachment. depth = entities in the chain (1 = no parent).
    bool ServerWorldPose(Game* game, void* ent, Vector& origin, Vector& fwd, Vector& right, Vector& up,
        int* depth = nullptr);
}
