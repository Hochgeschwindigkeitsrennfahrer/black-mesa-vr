#pragma once
// A supply crate smacked against something while it is still held breaks, as a thrown one does (row "Thrown supply crates
// break"). The game never damages a prop in the player's hands: the hand's own speed into what the crate meets counts
// (row "Prop smash: swing speed"), not the player's walking or turning. For vr_carry.cpp, once per server tick.
#include "vr.h"
#include "game.h"
#include "sdk.h"
#include "trace.h"
#include "vr_prop_smash.h"

#include <algorithm>
#include <cmath>

namespace CrateSmack
{
    constexpr float kReachHu = 4.f;       // the crate hangs behind the hand and stops a little off what it hits
    constexpr float kLookSec = 0.03f;     // ... and goes this far on until the next look
    constexpr float kHalfHu = 5.f;        // the box traced from its middle
    constexpr unsigned int kMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE;

    class Filter : public CTraceFilter
    {
    public:
        Filter(const VR* vr, const void* player, const void* crate) : CTraceFilter(nullptr, 0), m_VR(vr), m_Player(player), m_Crate(crate) {}
        bool ShouldHitEntity(IHandleEntity* ent, int) override
        {
            return ent && ent != m_Player && ent != m_Crate && !m_VR->IsCarriedPart(ent) && !m_VR->IsNearbyNpc(ent);
        }

    private:
        const VR* m_VR;
        const void *m_Player, *m_Crate;
    };

    // True when it was dealt the damage that breaks it. p.v = the hand's speeds of the last moments.
    inline bool Check(VR* vr, Game* game, void* player, const PropSmash::Prop& p)
    {
        Vector v{};
        for (int i = 0; i < p.steps; ++i)
            if (p.v[i].LengthSqr() > v.LengthSqr())
                v = p.v[i];
        const float speed = v.Length();
        const void* own = game->GetLocalPlayerEntity();
        const void* crate = game->GetClientEntity(p.index);
        if (speed * 2.54f < p.needCmS || !own || !crate || !game->m_EngineTrace)
            return false;
        const Vector dir = v * (1.f / speed);
        float half = 0.f;
        for (int k = 0; k < 3; ++k)
            half += p.half[k] * std::fabs(p.axis[k].Dot(dir));
        Filter filter(vr, own, crate);
        const Vector h(kHalfHu, kHalfHu, kHalfHu);
        Ray_t ray;
        ray.Init(p.centre, p.centre + dir * ((std::max)(half - kHalfHu, 0.f) + kReachHu + speed * kLookSec), h * -1.f, h);
        CGameTrace tr{};
        tr.fraction = 1.f;
        game->m_EngineTrace->TraceRay(ray, kMask, &filter, &tr);
        if (tr.startsolid || !(tr.fraction < 1.f))
            return false;
        const float into = v.Dot(tr.plane.normal) * -2.54f;   // a swing along the floor does not break it
        if (into < p.needCmS)
            return false;
        void* ent = game->ServerEntityByIndex(p.index);
        const int answer = PropSmash::Crush(ent, player, tr.endpos, dir);
        Game::logMsg("Crate smack: held crate %d hit something at %.0f cm/s (needs %.0f), %.0f u above the player's feet (TakeDamage %d)",
            p.index, into, p.needCmS, tr.endpos.z - game->GetLocalPlayerEntity()->GetAbsOrigin().z, answer);
        return true;
    }
}
