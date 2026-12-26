#pragma once
// Stock death-gib placement preflight. No new game addresses or entity writes.
// A checked server-side factory, model precache, spawn/physics and cleanup
// adapter must be verified before these plans can be submitted to the engine.
#include "hevr_math.h"
#include <mutex>
namespace hevr {
enum class GibFamily { None, Scientist, Hev };
inline GibFamily gibFamily(const std::string& model){
    if(model=="models/player/mp_scientist")return GibFamily::Scientist;
    if(model=="models/humans/hev_gordon"||model=="models/player/mp_scientist_hev")return GibFamily::Hev;
    return GibFamily::None;
}
inline std::string gibModel(GibFamily f,size_t i){
    constexpr const char* names[]={"torso","left_arm","right_arm","left_leg","right_leg"};
    if(i>=5||f==GibFamily::None)return {};
    return std::string("models/gibs/humans/")+(f==GibFamily::Scientist?"scientists/":"hev_male/")+names[i]+".mdl";
}
// Source DMG_BLAST, DMG_NEVERGIB and DMG_ALWAYSGIB as used by HEVR 0.1.
// The current HUD message contains bits, not damage amount. Do not invent
// the old heavy-buckshot test when the amount is unavailable.
inline bool gibDamage(uint32_t bits){return !(bits&(1u<<12))&&(bits&((1u<<6)|(1u<<13)));}
struct GibPose {
    GibFamily family=GibFamily::None;
    uint64_t stamp=0,epoch=0;
    V head{},origin{},forward{};
    std::array<V,5> anchor{};
};
inline GibPose gibPose(const Input& in,const Rig& r,const std::vector<VrHandMatrixRows3x4>& palette,const std::string& model){
    GibPose out;
    if(!in.valid||!in.gibEpoch||!in.stainMs||palette.size()!=r.bind.size()||!finite(in.head)||!finite(in.root))return out;
    out.family=gibFamily(model);
    if(out.family==GibFamily::None)return {};
    const auto at=[&](int j){const auto& m=palette.at(j).v;const V p=r.bind.at(j).p;
        return V{m[0]*p.x+m[1]*p.y+m[2]*p.z+m[3],m[4]*p.x+m[5]*p.y+m[6]*p.z+m[7],m[8]*p.x+m[9]*p.y+m[10]*p.z+m[11]};};
    out.origin=at(r.pelvis);out.head=in.head;out.forward=unit(xy(in.forward),{1,0,0});
    out.anchor[0]=mix(out.origin,at(r.neck),.5f);
    for(int s=0;s<2;++s){
        out.anchor[1+s]=mix(at(r.upper[s]),at(r.hand[s]),.5f);
        out.anchor[3+s]=mix(at(r.thigh[s]),at(r.foot[s]),.5f);
    }
    if(!finite(out.origin)||len(out.head-in.root)>200.f)return {};
    for(V p:out.anchor)if(!finite(p)||len(p-in.root)>200.f)return {};
    out.stamp=in.stainMs;out.epoch=in.gibEpoch;return out;
}
struct GibPlan {GibPose pose{};uint32_t damage=0;};
// Render thread publishes the exact last successful live pose. Game thread
// consumes it at most once at a health transition, not from either eye's
// death-camera location. A generation prevents stale queued poses after
// respawn/load/reset. This is diagnostic only until a factory is verified.
class GibTracker {
    std::mutex mutex_;
    uint64_t epoch_=1,damageMs_=0;
    uint32_t bits_=0;
    bool alive_=false;
    int health_=0;
    GibPose last_{};
    void clear(){++epoch_;alive_=false;health_=0;damageMs_=0;bits_=0;last_={};}
public:
    void reset(){std::lock_guard<std::mutex> lock(mutex_);clear();}
    void damage(uint32_t bits,uint64_t ms){
        std::lock_guard<std::mutex> lock(mutex_);
        if(!alive_||!ms)return;
        if(damageMs_&&ms<damageMs_)return;
        bits_=damageMs_&&ms-damageMs_<=45?bits_|bits:bits;
        damageMs_=ms;
    }
    uint64_t observe(bool eligible,bool known,int health,bool livePose,uint64_t ms,GibPlan& out){
        std::lock_guard<std::mutex> lock(mutex_);out={};
        if(!eligible||!known||!ms){if(alive_)clear();return 0;}
        if(health>0){
            if(!livePose){if(alive_)clear();return 0;}
            if(!alive_){clear();alive_=true;}
            // A hit already observed as nonfatal must not qualify a later
            // unrelated death. Also discard state on heal/reset.
            if(health_>0&&health_!=health){damageMs_=0;bits_=0;}
            health_=health;return epoch_;
        }
        if(!alive_)return 0;
        if(last_.family!=GibFamily::None&&last_.epoch==epoch_&&last_.stamp&&
            ms>=last_.stamp&&ms-last_.stamp<=250&&damageMs_&&ms>=damageMs_&&ms-damageMs_<=250&&gibDamage(bits_))
            out={last_,bits_};
        clear();return 0;
    }
    void record(GibPose p){
        std::lock_guard<std::mutex> lock(mutex_);
        if(alive_&&p.family!=GibFamily::None&&p.epoch==epoch_&&p.stamp>=last_.stamp)last_=p;
    }
};
inline GibTracker deathGibs;
}
