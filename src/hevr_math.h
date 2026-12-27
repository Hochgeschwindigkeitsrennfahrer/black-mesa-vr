#pragma once
// Original HEVR math. Source coordinates: X forward, Y left, Z up; HU.
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <string>
#include <cstdint>
#include "vr_hand_types.h"
namespace hevr {
struct V {
    float x=0,y=0,z=0;
    V operator+(V b)const{return {x+b.x,y+b.y,z+b.z};}
    V operator-(V b)const{return {x-b.x,y-b.y,z-b.z};}
    V operator*(float s)const{return {x*s,y*s,z*s};}
};
inline float dot(V a,V b){ return a.x*b.x+a.y*b.y+a.z*b.z; }
inline V cross(V a,V b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
inline float len(V a){return std::sqrt(dot(a,a));}
inline bool finite(V a){return std::isfinite(a.x)&&std::isfinite(a.y)&&std::isfinite(a.z);}
inline V unit(V a,V fallback={0,0,1}){float n=len(a);return n>1e-5f&&std::isfinite(n)?a*(1/n):fallback;}
inline V xy(V a){return {a.x,a.y,0};}
inline V clampLen(V a,float n){return len(a)>n?unit(a)*n:a;}
inline V mix(V a,V b,float t){return a+(b-a)*t;}
inline float sat(float a){return std::clamp(a,0.f,1.f);}
inline float smooth(float a){a=sat(a);return a*a*(3-2*a);}
struct M { V x{1,0,0},y{0,1,0},z{0,0,1},p{}; };
inline V dir(M a,V v){return a.x*v.x+a.y*v.y+a.z*v.z;}
inline V point(M a,V v){return dir(a,v)+a.p;}
inline M mul(M a,M b){return {dir(a,b.x),dir(a,b.y),dir(a,b.z),point(a,b.p)};}
inline M inv(M a){
    M b{{a.x.x,a.y.x,a.z.x},{a.x.y,a.y.y,a.z.y},{a.x.z,a.y.z,a.z.z},{}};
    b.p=dir(b,a.p)*-1;return b;
}
inline bool rigid(M a){
    return finite(a.x)&&finite(a.y)&&finite(a.z)&&finite(a.p)&&
        std::abs(len(a.x)-1)<.015f&&std::abs(len(a.y)-1)<.015f&&std::abs(len(a.z)-1)<.015f&&
        std::abs(dot(a.x,a.y))<.015f&&std::abs(dot(a.x,a.z))<.015f&&std::abs(dot(a.y,a.z))<.015f&&dot(cross(a.x,a.y),a.z)>.97f;
}
inline M readM(const VrHandMatrix4& a){return {{a.m[0],a.m[1],a.m[2]},{a.m[4],a.m[5],a.m[6]},{a.m[8],a.m[9],a.m[10]},{a.m[12],a.m[13],a.m[14]}};}
inline VrHandMatrix4 writeM(M a){VrHandMatrix4 v;v.m={a.x.x,a.x.y,a.x.z,0,a.y.x,a.y.y,a.y.z,0,a.z.x,a.z.y,a.z.z,0,a.p.x,a.p.y,a.p.z,1};return v;}
inline VrHandMatrixRows3x4 rows(M a){VrHandMatrixRows3x4 v; v.v={a.x.x,a.y.x,a.z.x,a.p.x,a.x.y,a.y.y,a.z.y,a.p.y,a.x.z,a.y.z,a.z.z,a.p.z};return v;}
inline V rotate(V v,V axis,float s,float c){return v*c+cross(axis,v)*s+axis*(dot(axis,v)*(1-c));}
// Aim a joint without introducing arbitrary roll. Antiparallel has a stable fallback.
inline M aim(M a,V from,V to) {
    from=unit(from); to=unit(to); V axis=cross(from,to); float s=len(axis),c=std::clamp(dot(from,to),-1.f,1.f);
    if(s<1e-5f){if(c>0)return a; axis=unit(cross(from,std::abs(from.z)<.9f?V{0,0,1}:V{0,1,0}));s=0;c=-1;}
    else axis=axis*(1/s);
    a.x=rotate(a.x,axis,s,c);a.y=rotate(a.y,axis,s,c);a.z=rotate(a.z,axis,s,c);return a;
}
struct Solve {V knee{},end{};float error=0;bool valid=false;};
inline Solve solve(V hip,V goal,float a,float b,V pole){
    if(!finite(hip)||!finite(goal)||!finite(pole)||!std::isfinite(a)||!std::isfinite(b)||a<.01f||b<.01f)return {};
    V d=goal-hip;float n=len(d);if(!std::isfinite(n)||n<.001f)return {};
    V line=d*(1/n),bend=pole-line*dot(pole,line);
    if(len(bend)<.001f)bend=cross(line,std::abs(line.z)<.9f?V{0,0,1}:V{0,1,0});
    float dist=std::clamp(n,std::abs(a-b)+.001f,a+b-.001f),along=(a*a+dist*dist-b*b)/(2*dist);
    Solve r; r.knee=hip+line*along+unit(bend)*std::sqrt(std::max(0.f,a*a-along*along)); r.end=hip+line*dist;
    r.error=len(r.end-goal);r.valid=finite(r.knee)&&finite(r.end);return r;
}
struct Floor {bool valid=false;V point{},normal{0,0,1};};
// Source engine animation snapshot copied on the game thread.
struct EngineWalkSample {
    bool requested=false, captured=false, required=false;
    char model[128]{};
    float bone[128][12]{};
};
struct AnimatedLegs {
    bool valid=false;
    float pelvisDrop=0;
    V thighDir[2]{},calfDir[2]{};
    M ankleDelta[2]{};
};
// The menu's height offset, measured from the approved +12 cm fit. Never scale
// from live headset height, which changes during crouch and tiptoe.
inline float fittedBodyScale(float offsetCm){
    if(!std::isfinite(offsetCm))offsetCm=12.f;
    return std::clamp((170.f+(offsetCm-12.f))/170.f,.7f,1.3f);
}
struct Input {
    bool bank=false,baked=false,stretch=false,neutral=false,stains=false;
    bool fix23=false,fix24=false,fix26=false;
    bool roomOn=false,stickMove=false,seated26=false,roomPlanted=false;
    V roomHead{},roomCm{},seatDelta{};
    // Roomscale: the player's hull walks after the head. Its moves are not the player's steps.
    bool roomFollow=false,      // the hull is being walked after the head now
        roomOriginOk=false;     // roomOrigin is set
    V roomOrigin{},             // where the room's zero is in the world, without the view hold at walls
        roomDrift{};            // out: the room's move since the last sample (lift, tram, a push)
    bool swim=false;            // waist deep or more, feet off the ground
    V rungFace{},gloveSpan[2]{};
    V ladderShift{};
    float bankAge=0,gaitDrop=0, gaitBlend=0;
    bool tracking22=false,motion22=false,leanValid=false; int motionState=-1;
    V physicalLean{}; float virtualYaw=0;
    float scale=1,rise=0;
    int suitModel=0;            // 0 = Gordon's suit, 1 = the multiplayer one
    bool valid=false,suit=false,grounded=false,crouch=false,ladder=false,lefty=false;
    int carrier=0;
    uint64_t serial=0;
    double seconds=0;
    uint64_t stainMs=0, gibEpoch=0;
    V root{},zone{},head{},forward{1,0,0},headForward{1,0,0},velocity{};
    float backset=3,sideTrim=0,heightTrim=0;
    bool showArms=true,ladderClearance=false,chestClearance=true,legacyCrouch=false,legacyHipPlant=false;
    bool adaptiveReach=false,showChestInAir=false,refineBend=false;
    float lookDown=0;
    // Already-latched BMVR observations; never inferred from gaze direction.
    bool eyeHeightValid=false, physicalDropValid=false, carrierOriginValid=false;
    float standEye=64.f;bool buttonDuck=false;
    float calibratedCm=170.f, duckEye=28.f, viewHeightOffset=0.f, unitsPerCm=1.f/2.54f;
    float eyeHeight=0, physicalDropCm=0, crouchThresholdCm=0;
    V carrierOrigin{};
    Floor floor[2]{};
    EngineWalkSample engineWalk{};
    AnimatedLegs animated{};
    bool wristOk[2]{};
    V wrist[2]{};
    bool wristAxisOk[2]{}; V wristUp[2]{},wristSide[2]{};
    bool elbowCueOk[2]{}; V elbowCue[2]{};
};
struct Rig {
    std::vector<M> bind,local,inverse;
    std::vector<int> parent;
    int indexBase[2]{-1,-1},littleBase[2]{-1,-1};
    int pelvis=-1,spine=-1,neck=-1;
    std::vector<int> spineChain;
    int thigh[2]{-1,-1},calf[2]{-1,-1},foot[2]{-1,-1},upper[2]{-1,-1},lower[2]{-1,-1},hand[2]{-1,-1};
    float sole=0; M modelFrame{};
};
inline std::string lower(std::string s){for(char& c:s)if(c>='A'&&c<='Z')c=char(c+32);return s;}
inline int bone(const VrHandMeshAsset& a,const std::string& suffix){
    const std::string name="valvebiped.bip01_"+lower(suffix);
    for(size_t i=0;i<a.jointNames.size();++i)if(lower(a.jointNames[i])==name)return int(i);
    return -1;
}
inline bool descendant(const Rig& r,int a,int b){for(;a>=0;a=r.parent[a])if(a==b)return true;return false;}
inline bool makeRig(const VrHandMeshAsset& a,Rig& r){
    r={};size_t n=a.jointNames.size();if(!n||n>64||a.jointParents.size()!=n||a.inverseBindMatrices.size()!=n)return false;
    r.parent=a.jointParents;r.bind.resize(n);r.inverse.resize(n);r.local.resize(n);
    for(size_t i=0;i<n;++i){int p=r.parent[i];if(p>=int(i)||p< -1)return false;
        r.inverse[i]=readM(a.inverseBindMatrices[i]);if(!rigid(r.inverse[i]))return false;
        r.bind[i]=inv(r.inverse[i]);r.local[i]=p<0?r.bind[i]:mul(r.inverse[p],r.bind[i]);
    }
    r.pelvis=bone(a,"Pelvis");r.spine=bone(a,"Spine");r.neck=bone(a,"Neck1");
    if(r.pelvis<0||r.spine<0||r.neck<0||!descendant(r,r.spine,r.pelvis)||!descendant(r,r.neck,r.spine))return false;
    for(const char* name:{"Spine","Spine1","Spine2","Spine4"}){int i=bone(a,name);if(i>=0&&descendant(r,r.neck,i))r.spineChain.push_back(i);}
    if(r.spineChain.empty())return false;
    for(int s=0;s<2;++s){std::string t=s?"R_":"L_";
        r.thigh[s]=bone(a,t+"Thigh");r.calf[s]=bone(a,t+"Calf");r.foot[s]=bone(a,t+"Foot");
        r.indexBase[s]=bone(a,t+"Finger1");r.littleBase[s]=bone(a,t+"Finger4");
        r.upper[s]=bone(a,t+"UpperArm");r.lower[s]=bone(a,t+"Forearm");r.hand[s]=bone(a,t+"Hand");
        if(std::min({r.thigh[s],r.calf[s],r.foot[s],r.upper[s],r.lower[s],r.hand[s]})<0)return false;
        if(!descendant(r,r.thigh[s],r.pelvis)||!descendant(r,r.upper[s],r.spine)||
            r.parent[r.calf[s]]!=r.thigh[s]||r.parent[r.foot[s]]!=r.calf[s]||
            r.parent[r.lower[s]]!=r.upper[s]||r.parent[r.hand[s]]!=r.lower[s])return false;
        for(int j:{r.calf[s],r.foot[s],r.lower[s],r.hand[s]})if(len(r.local[j].p)<2||len(r.local[j].p)>35)return false;
    }
    V anatomicalLeft=unit(xy(r.bind[r.thigh[0]].p-r.bind[r.thigh[1]].p),{0,0,0});
    if(len(anatomicalLeft)<.5f)return false;
    r.modelFrame={cross(anatomicalLeft,V{0,0,1}),anatomicalLeft,{0,0,1},{}};
    if(!finite(r.bind[r.neck].p)||r.bind[r.neck].p.z-r.bind[r.pelvis].p.z<8)return false;
    return true;
}
struct FootState { V anchor{},from{},to{},normal{0,0,1}; bool swinging=false;float t=0,duration=.25f; };
// Legacy behavior, independently expressed for the stock weighted mesh.
struct LegacyPosture {
    float progress=0, cover=0, standingEye=0, airOffset=0;
    bool eyeReady=false, physicalLatch=false, chestHidden=false;
};
inline void updateLegacyPosture(LegacyPosture& p,const Input& in,float dt,bool reset){
    if(reset)p={};
    const bool duck=in.crouch;
    // Original 0.1 stance timing: continuous across reversals, smooth endpoints.
    p.progress=reset?(duck?1.f:0.f):sat(p.progress+(duck?dt:-dt)/.22f);
    const bool eyeOk=in.eyeHeightValid&&std::isfinite(in.eyeHeight)&&in.eyeHeight>=8&&in.eyeHeight<=100;
    p.airOffset=0;
    if(in.ladder||in.carrier>0||!eyeOk)p.eyeReady=false;
    else if(in.grounded){p.standingEye=in.eyeHeight;p.eyeReady=true;}
    else if(p.eyeReady)p.airOffset=std::clamp(in.eyeHeight-p.standingEye,-40.f,0.f);
    float physical=0;
    if(in.physicalDropValid&&std::isfinite(in.physicalDropCm)&&std::isfinite(in.crouchThresholdCm)&&in.crouchThresholdCm>6.f){
        const float threshold=in.crouchThresholdCm;
        if(in.physicalDropCm>=threshold)p.physicalLatch=true;
        else if(in.physicalDropCm<=threshold-6.f)p.physicalLatch=false;
        physical=p.physicalLatch?1.f:sat((in.physicalDropCm-threshold*.5f)/(threshold*.5f));
    }else p.physicalLatch=false;
    // Stock mesh cannot reproduce the legacy split caps/alpha fades.
    // Use a hysteretic visibility mask; never hide normal standing chest.
    if(in.showChestInAir&&!in.grounded&&!in.swim&&!in.ladder){p.cover=0;p.chestHidden=false;return;}
    const bool wantCover=in.chestClearance&&!in.ladder&&((!in.grounded&&!in.swim)||p.progress>.15f||smooth(physical)>.85f);
    p.cover=reset?(wantCover?1.f:0.f):sat(p.cover+(wantCover?dt:-dt)/.16f);
    if(!in.chestClearance||in.ladder)p.chestHidden=false;
    else if(p.cover>=.6f||(!in.suit&&p.progress>.15f))p.chestHidden=true;
    else if(p.cover<=.25f&&(in.grounded||in.swim)&&p.progress<=.15f)p.chestHidden=false;
}
struct IdleHip {
    bool planted=false,releasing=false;
    V anchor{},releaseOffset{};
    float releaseAge=0;
};
inline V stabilizeHip(IdleHip& h,V desired,bool eligible,float gaze,float dt,bool reset,bool continuous=false,float radius=12.f){
    if(reset||!finite(desired)||!std::isfinite(gaze)||!std::isfinite(dt)){h={};return desired;}
    if(h.planted&&len(xy(desired-h.anchor))>24.f&&!continuous){h={};return desired;}
    if(h.planted&&(!eligible||gaze<.24f)){
        h.releaseOffset=xy(h.anchor-desired);h.releaseAge=0;h.releasing=true;h.planted=false;
    }
    if(h.releasing){
        h.releaseAge+=dt;
        if(h.releaseAge>=.24f){h={};return desired;}
        return desired+h.releaseOffset*(1.f-smooth(h.releaseAge/.24f));
    }
    if(!eligible)return desired;
    if(!h.planted&&gaze>=.38f){h.anchor=desired;h.planted=true;}
    if(h.planted){
        V d=xy(desired-h.anchor);float n=len(d);
        if(n>radius)h.anchor=h.anchor+d*((n-radius)/n);
        return {h.anchor.x,h.anchor.y,desired.z};
    }
    return desired;
}
// Read-only post-sample height reference. A lower pelvis keeps both
// ankle goals reachable without scaling or changing the sampled clip.
template<class Clip> inline void gaitReference23(Input& in,const Clip& clip,float age){
    if(!in.fix23||!in.motion22||in.motionState<5||in.motionState>12)return;
    float low=clip.keys[0][0];
    for(const auto& key:clip.keys)low=std::max(low,key[0]);
    in.gaitDrop=low;in.gaitBlend=smooth(age/.10f);
}
// Render-owned, root-relative tracking filter. Never smooth world/platform
// translation or wrists; virtual turn is applied exactly once.
struct Tracking22 {
    bool room=false;
    V lastHead{},seat{};
    V seatTrim{},release{},releaseTrim{},lastTrim{},seatHeading{};
    float releaseAge=0,lastBackset=0;
    bool planted=false,physicalStep=false,wasWalking=false;
    V anchorCm{},stillCm{},previousCm{};
    double stillSince=0, lastTravel=0;
    // Keep both spaces from the same stereo pair. Only a timed stop
    // uses this sample. Stick turns and stick stops plant at the live pose.
    bool sampled=false,centering=false;
    bool turnReplant=false;
    V turnStartSeat{},turnStartTrim{},turnGoal{};
    float turnAge=0,turnDuration=0;
    bool originOk=false; V origin{};
    V savedCm{},savedSeat{},centerStart{};
    double centerSince=0;
    float fitBlend=0, stepAge=0, stepDuration=0;
    V stepGap{},plantTrim{};
    V idleBase{},heldLook{},face{};
    float dwell=0;
    bool idle=false,climbing=false;
    bool valid=false; double time=0; uint64_t serial=0;
    V root{},forward{1,0,0},lean{}; float yaw=0;
};
inline float response(float dt,float tau){return 1.f-std::exp(-dt/tau);}
inline float signedAngle(V a,V b,V axis){return std::atan2(dot(b,cross(axis,a)),dot(a,b));}
// Two half ellipses in the original standing frame. A change of gaze
// cannot rotate the boundary. All dimensions here are physical centimetres.
inline bool outsideLeanZone(V displacement,V heading,float virtualYaw){
    const float a=virtualYaw*.01745329252f;
    const V d=rotate(xy(displacement),{0,0,1},std::sin(a),std::cos(a));
    const float x=dot(d,heading);
    const float y=dot(d,cross({0,0,1},heading))/35.f;
    const float u=x/(x<0?12.f:42.f);
    return u*u+y*y>1.000001f;
}
// Tuning applies only to the standing/anchored branch, never to the
// existing continuously following crouch, ladder or airborne modes.
inline float anchorTurnThreshold(const Input& in){
    const float h=in.physicalDropValid&&std::isfinite(in.physicalDropCm)&&
        std::isfinite(in.calibratedCm)&&in.calibratedCm>0.f?
        sat(1.f-in.physicalDropCm/in.calibratedCm):1.f;
    // Was 65 + 45: standing, the feet stayed put until 110 degrees, which read as legs that do not turn at all (tour 2026-12-27).
    return (50.f+20.f*sat((h-.25f)/.5f))*.01745329252f;
}
inline void prepareTracking22(Input& in,Tracking22& t){
    if(!in.tracking22||!in.valid||!std::isfinite(in.virtualYaw)){t={};return;}
    const V up{0,0,1};
    in.seated26=false;in.roomPlanted=false;in.seatDelta={};in.roomDrift={};
    // On a lift, tram or prop too, where the snapshot says how the room moves.
    const bool room=in.fix26&&in.roomOn&&!in.ladder&&(!in.carrier||in.roomOriginOk)&&finite(in.roomHead)&&finite(in.roomCm)&&finite(in.root);
    if(room){
        // Use the entire resolved head XY once. No pending engine displacement.
        in.root.x=in.roomHead.x;in.root.y=in.roomHead.y;
        in.physicalLean={};
    }
    V goal=unit(xy(room?in.headForward:in.forward),{1,0,0});
    V lean=in.leanValid&&finite(in.physicalLean)?clampLen(xy(in.physicalLean),18.f):V{};
    bool reset=!t.valid||(in.fix24&&in.ladder&&!t.climbing)||room!=t.room||in.serial<t.serial||in.seconds<t.time||in.seconds-t.time>.25||len(in.root-(room?t.lastHead:t.root))>48;
    float dt=reset?0:std::clamp(float(in.seconds-t.time),0.f,.1f);
    const bool turning=!reset&&std::abs(std::remainder(in.virtualYaw-t.yaw,360.f))>.01f;
    // Only check engine coasting after actual stick input. The hull can
    // move under a stationary user during ordinary roomscale follow.
    const bool coasting=!reset&&t.wasWalking&&!in.carrier&&!in.roomFollow&&len(xy(in.velocity))>=8.f;
    const bool driven=in.stickMove||coasting;
    const bool standing=room&&in.grounded&&!in.crouch;
    const bool freeRoom=standing&&!driven&&!turning;
    bool replant=false;
    // The room itself moved (lift, tram, a push): everything standing in it goes along.
    if(room&&!reset&&!turning&&in.roomOriginOk&&t.originOk){
        const V d=xy(in.roomOrigin-t.origin);
        if(finite(d)&&len(d)<48.f){
            in.roomDrift=d;
            t.lastHead=t.lastHead+d;t.seat=t.seat+d;t.savedSeat=t.savedSeat+d;t.centerStart=t.centerStart+d;
            t.turnStartSeat=t.turnStartSeat+d;
        }
    }
    if(room&&!reset){
        const V head=xy(in.root);
        const V cm=xy(in.roomCm);
        if(!freeRoom){
            t.turnReplant=false;
            if(t.planted){
                t.release=clampLen(t.seat-xy(t.lastHead),18.f);
                t.releaseTrim=t.seatTrim-t.lastTrim;
                t.releaseAge=0;
                t.planted=false;
            }
            if(in.stickMove)t.physicalStep=false;
            if(turning||t.physicalStep)t.releaseAge=.24f;
            t.sampled=t.centering=false;
            t.stillSince=in.seconds;t.stillCm=cm;
            if(turning&&!driven&&standing)in.velocity.x=in.velocity.y=0;
            // Crouched: the head's own move, not the hull's catching up.
            else if(!driven&&!turning&&in.grounded&&dt>0){
                const V own=clampLen((head-xy(t.lastHead))*(1.f/dt),150.f);
                in.velocity.x=own.x;in.velocity.y=own.y;
            }
        }else{
            V travel{};
            if(t.planted&&!t.physicalStep&&outsideLeanZone(cm-t.anchorCm,t.seatHeading,in.virtualYaw)){
                t.physicalStep=true;
                if(t.turnReplant){t.plantTrim=t.seatTrim;t.fitBlend=0;}
                t.turnReplant=false;
                t.sampled=t.centering=false;
                t.stillSince=in.seconds;t.stillCm=cm;
                t.stepGap=head-t.seat;
                t.stepAge=0;
                t.stepDuration=std::clamp(len(t.stepGap)*.052f,.12f,.84f);
            }
            if(t.physicalStep){
                // Fixed reference catches slow travel that a per-frame
                // deadband misses. Ignore hands, pitch, yaw and height.
                // Do not treat isolated frame noise inside the sway radius
                // as walking. During sustained travel track the final stop.
                if(len(cm-t.stillCm)>2.25f)t.lastTravel=in.seconds;
                if(t.lastTravel==in.seconds||(in.seconds-t.lastTravel<.15&&dt>0&&len(cm-t.previousCm)>dt*12.f)){
                    t.sampled=t.centering=false;
                    t.stillSince=in.seconds;t.stillCm=cm;
                }
                const double quiet=in.seconds-t.stillSince;
                if(!t.sampled&&quiet>=1.-1e-8){
                    t.savedCm=cm;t.savedSeat=head;t.sampled=true;
                }
                if(quiet>=1.5-1e-8){
                    t.physicalStep=false;
                    t.centering=true;t.centerSince=in.seconds;
                    t.centerStart=head;
                    replant=true;
                }else if(t.planted){
                    t.stepAge+=dt;
                    t.fitBlend=smooth(sat(t.stepAge/t.stepDuration));
                    const V next=head-t.stepGap*(1.f-t.fitBlend);
                    travel=next-t.seat;
                    t.seat=next;
                    if(t.fitBlend>=1.f){
                        t.planted=false;
                        t.releaseAge=.24f;
                    }
                }else travel=head-xy(t.lastHead);
            }
            if(t.planted&&!t.physicalStep&&!t.centering&&!t.turnReplant&&
                std::abs(in.lookDown)<.975f&&
                std::abs(signedAngle(t.seatHeading,goal,up))>=anchorTurnThreshold(in)){
                t.turnReplant=true;
                t.turnStartSeat=t.seat;t.turnStartTrim=t.seatTrim;t.turnGoal=goal;
                t.turnAge=0;
                t.turnDuration=std::clamp(len(head-t.seat)*.052f,.24f,.84f);
            }
            const V speed=dt>0?clampLen(travel*(1.f/dt),150.f):V{};
            in.velocity.x=speed.x;in.velocity.y=speed.y;
        }
    }
    if(reset){
        t={};t.forward=goal;t.lean=lean;
        if(freeRoom)in.velocity.x=in.velocity.y=0;
    }
    else{
        float turn=std::remainder(in.virtualYaw-t.yaw,360.f)*.01745329252f;
        if(!in.fix24||!in.ladder)t.forward=rotate(t.forward,up,std::sin(turn),std::cos(turn));
        // At near-vertical gaze hold the last reliable orientation.
        if(in.fix24 && in.ladder){
            // Latch the wall in world space. A hand change or glance must not turn the boots.
            if(!t.climbing){t.face={};t.heldLook=unit(xy(in.headForward),t.forward);}
            if(len(t.face)<.5f&&finite(in.rungFace)&&len(xy(in.rungFace))>.5f)t.face=unit(xy(in.rungFace));
            V target=len(t.face)>.5f?t.face:t.heldLook;
            float a=std::clamp(signedAngle(t.forward,target,up),-6.f*dt,6.f*dt);
            t.forward=rotate(t.forward,up,std::sin(a),std::cos(a));
            t.idle=false;t.climbing=true;
        }else if(freeRoom&&t.turnReplant){
            // Deliberate turn: move/yaw together. Keep the last reliable
            // heading through vertical gaze and bound the angular step.
            t.idle=false;t.dwell=0;
            if(std::abs(in.lookDown)<.975f)t.turnGoal=goal;
            const float delta=signedAngle(t.forward,t.turnGoal,up);
            const float limit=2.0943951f*dt; // 120 degrees/sec
            const float a=std::clamp(delta,-limit,limit);
            t.forward=rotate(t.forward,up,std::sin(a),std::cos(a));
        }else if(freeRoom&&t.centering){
            // During the automatic settling second, align to full gaze
            // before switching to the normal anchored 33 percent response.
            t.idle=false;t.dwell=0;
            if(std::abs(in.lookDown)<.975f){
                const float a=signedAngle(t.forward,goal,up)*response(dt,.06f);
                t.forward=rotate(t.forward,up,std::sin(a),std::cos(a));
            }
        }else if(standing&&(turning||(!t.planted&&!t.physicalStep&&freeRoom))){
            t.idle=false;t.dwell=0;
            if(std::abs(in.lookDown)<.975f)t.forward=goal;
        }else if(freeRoom&&t.planted&&!t.physicalStep){
            // Fixed stance, no dwell-based recenter while leaning.
            t.idle=false;
            if(std::abs(in.lookDown)<.975f){
                const float arc=signedAngle(t.seatHeading,goal,up);
                const float threshold=anchorTurnThreshold(in);
                const float target=.33f*std::clamp(arc,-threshold,threshold);
                const float delta=target-signedAngle(t.seatHeading,t.forward,up);
                const float a=std::clamp(delta*response(dt,.055f),-4.f*dt,4.f*dt);
                t.forward=rotate(t.forward,up,std::sin(a),std::cos(a));
            }
        }else if(room&&t.physicalStep){
            // Shortest arc, no idle free angle. Ignore ambiguous vertical yaw.
            t.idle=false;t.dwell=0;
            if(std::abs(in.lookDown)<.975f){
                const float delta=signedAngle(t.forward,goal,up);
                const float a=std::clamp(delta*response(dt,.12f),-2.8f*dt,2.8f*dt);
                t.forward=rotate(t.forward,up,std::sin(a),std::cos(a));
            }
        }else if(!room&&in.fix24&&in.grounded&&!in.crouch&&!in.carrier&&len(xy(in.velocity))<8.f){
            auto yaw=[&](V v,float a){return rotate(v,up,std::sin(a),std::cos(a));};
            if(!t.idle){t.idleBase=t.heldLook=t.forward;t.dwell=0;}
            else{t.idleBase=yaw(t.idleBase,turn);t.heldLook=yaw(t.heldLook,turn);}
            t.idle=true;t.climbing=false;
            if(std::abs(in.lookDown)<.975f){
                V gaze=unit(xy(in.headForward),t.forward);
                float arc=signedAngle(t.idleBase,gaze,up);
                float bounded=std::clamp(arc,-1.047198f,1.047198f);
                t.idleBase=yaw(t.idleBase,arc-bounded);
                if(std::abs(signedAngle(t.heldLook,gaze,up))>.105f||(t.dwell<=.8f&&std::abs(bounded)<.07f)){
                    t.heldLook=gaze;t.dwell=0;
                }else t.dwell+=dt;
                if(t.dwell>.8f){
                    float advance=std::clamp(bounded*response(dt,.45f),-.65f*dt,.65f*dt);
                    t.idleBase=yaw(t.idleBase,advance);bounded-=advance;
                }
                V target=yaw(t.idleBase,bounded*.33f);
                t.forward=yaw(t.forward,std::clamp(signedAngle(t.forward,target,up)*response(dt,.055f),-4.f*dt,4.f*dt));
            }else t.dwell=0;
        }else if(std::abs(in.lookDown)<.975f){
            float d=signedAngle(t.forward,goal,up);
            float dead=len(xy(in.velocity))<8.f?.35f:.06f;
            float a=std::copysign(std::max(0.f,std::abs(d)-dead),d);
            a=std::clamp(a*response(dt,.085f),-4.0f*dt,4.0f*dt);
            t.forward=rotate(t.forward,up,std::sin(a),std::cos(a));
        }
        // Keep physical lean in world axes across an actual virtual turn.
        t.lean=rotate(t.lean,up,std::sin(turn),std::cos(turn));
        t.lean=mix(t.lean,lean,response(dt,.055f));
    }
    if(in.fix24){
        if(!in.ladder)t.climbing=false;
        if(!in.grounded||in.carrier||in.crouch||len(xy(in.velocity))>=8.f)t.idle=false;
        if(reset&&in.ladder){
            t.climbing=true;
            t.heldLook=t.forward;
            if(finite(in.rungFace)&&len(xy(in.rungFace))>.5f)
                t.forward=t.face=unit(xy(in.rungFace));
        }
    }
    t.room=room;
    if(room){
        t.lastHead=in.root;
        const V left=cross(up,t.forward);
        t.previousCm=xy(in.roomCm);
        // BeltPlant (HEVR 0.1) adapted to the resolved stereo head.
        // Lock the fitted pelvis, not just the head pivot. This prevents
        // backset from tracing an arc when the shoulders turn at idle.
        const V head=xy(in.root);
        const V trim=left*std::clamp(in.sideTrim,-12.f,12.f)
            -t.forward*std::clamp(in.backset,-12.f,24.f);
        if(reset||freeRoom)t.releaseAge=.24f;
        t.releaseAge=std::min(.24f,t.releaseAge+dt);
        if(!t.planted){
            const float blend=smooth(t.releaseAge/.24f);
            t.seat=head+t.release*(1.f-blend);
            t.seatTrim=trim+t.releaseTrim*(1.f-blend);
            t.seatHeading=t.forward;
            if(freeRoom&&!t.physicalStep){
                t.anchorCm=replant?t.savedCm:xy(in.roomCm);
                t.fitBlend=0;
                t.plantTrim=t.seatTrim;
                t.planted=true;
            }
        }else{
            // The developer trim remains live even with a planted stance.
            t.plantTrim=t.plantTrim-t.seatHeading*(in.backset-t.lastBackset);
            t.seatTrim=mix(t.plantTrim,trim,t.fitBlend);
        }
        if(t.turnReplant){
            // Keep the pivot in world space, slide the fitted belt towards
            // the live head, then plant a new anchor at the completed pose.
            // No old room anchor is reused; never change game or HMD position.
            t.turnAge+=dt;
            const float k=smooth(sat(t.turnAge/t.turnDuration));
            t.seat=mix(t.turnStartSeat,head,k);
            t.seatTrim=mix(t.turnStartTrim,trim,k);
            if(k>=1.f&&std::abs(signedAngle(t.forward,t.turnGoal,up))<.0005f){
                t.anchorCm=xy(in.roomCm);t.seatHeading=t.forward;
                t.plantTrim=t.seatTrim=trim;t.fitBlend=0;
                t.turnReplant=false;
            }
        }
        if(t.centering){
            const double elapsed=in.seconds-t.centerSince;
            t.seat=mix(t.centerStart,t.savedSeat,smooth(sat(float(elapsed))));
            t.plantTrim=t.seatTrim=trim;
            t.seatHeading=t.forward;
            if(elapsed>=1.-1e-8)t.centering=false;
        }
        t.wasWalking=driven;
        t.lastBackset=in.backset;
        // Keep lean separate from cosmetic trim. Air and jump height stay
        // owned by the game. A virtual turn changes heading exactly once.
        t.lastTrim=trim;
        const V pivot=t.seat+(t.seatTrim-trim);
        in.seatDelta=head-t.seat;
        in.root.x=pivot.x;in.root.y=pivot.y;
        in.roomPlanted=t.planted&&!t.physicalStep&&!t.turnReplant&&len(xy(in.velocity))<3.f;
        in.seated26=true;
    }
    t.origin=in.roomOrigin;t.originOk=room&&in.roomOriginOk;
    t.valid=true;t.time=in.seconds;t.serial=in.serial;t.root=in.root;t.yaw=in.virtualYaw;
    in.forward=t.forward;in.physicalLean=t.lean;
}
// Presentation-space clearance, independent of the physical knee dead zone.
inline float deepCrouchBelow(const Input& in){
    if(!in.tracking22||!in.grounded||in.ladder||in.swim||!in.eyeHeightValid)return 0.f;
    return std::max(0.f,in.duckEye+in.viewHeightOffset-(in.head.z-in.root.z));
}
inline float physicalKneeLower(const Input& in){
    float lower=0.f;
    if(in.physicalDropValid&&std::isfinite(in.physicalDropCm))
        lower=std::max(0.f,in.physicalDropCm-.25f*in.calibratedCm)*in.unitsPerCm;
    if(in.buttonDuck&&in.eyeHeightValid&&in.eyeHeight<in.standEye-0.1f)
        lower=std::max(lower,in.standEye+in.viewHeightOffset-(in.head.z-in.root.z));
    return lower;
}
// Turning on the spot: a foot stays where it stands while the body turns over it, then steps after it. The game has no clip
// for that, the legs just swivelled (tour 2026-12-27).
struct TurnStep {
    V at{},heading{};            // where it stands
    V offset{}; float lag=0;     // that, off the pose's own foot: XY, and the turn (radians)
    float t=1.f,duration=.25f;   // < 1: on its way over to the pose's foot
    bool on=false;
};
struct State {
    float kneeDrop=0;
    bool valid=false;double time=0;V root{},fwd{1,0,0},pelvis{};
    int carrier=0,next=0;FootState feet[2];float crouch=0,rungCycle=0;
    bool grounded=false, animatedWalking=false, ladder=false;uint64_t serial=0;
    LegacyPosture legacy{};IdleHip idleHip{};float lastTurn23=0;
    bool carrierOriginValid=false;V carrierOrigin{};
    float ladderZ=0,footYaw=0; V plantedFoot[2]{},contactDelta[2]{}; bool locked=false;
    V elbowPole[2]{}; bool poleValid[2]{}; float roll[2]{};
    TurnStep turn[2]; int turnNext=0; float turnYaw=0;
    float footError[2]{},wristError[2]{}; float gaitPrevious=0,gaitFrom=0;int gaitId=-1; float shoulderShift=0,airCorrection=0,pelvisSmooth=0;
};
inline V floorAt(V p,const Floor& f,float fallback){
    p.z=fallback;
    if(f.valid&&finite(f.point)&&finite(f.normal)&&f.normal.z>.35f)
        p.z=std::clamp(f.point.z-(f.normal.x*(p.x-f.point.x)+f.normal.y*(p.y-f.point.y))/f.normal.z,fallback-24.f,fallback+24.f);
    return p;
}
inline void propagate(const Rig& r,std::vector<M>& m,int j){
    for(size_t i=static_cast<size_t>(j)+1;i<m.size();++i)if(descendant(r,int(i),j))m[i]=mul(m[r.parent[i]],r.local[i]);
}
inline bool chain(const Rig& r,std::vector<M>& m,int a,int b,int c,V target,V pole){
    Solve s=solve(m[a].p,target,len(r.local[b].p),len(r.local[c].p),pole);
    if(!s.valid)return false;
    m[a]=aim(m[a],m[b].p-m[a].p,s.knee-m[a].p);propagate(r,m,a);
    m[b]=aim(m[b],m[c].p-m[b].p,s.end-m[b].p);propagate(r,m,b);return true;
}
// The steps of a turn on the spot, on top of the idle pose. A foot is off the ground only while the other one stands.
inline bool turnSteps(const Input& in,const Rig& r,State& st,std::vector<M>& m,V fwd,float dt,bool reset){
    constexpr float kTurn=.33f,kOff=3.5f,kMostTurn=1.0f,kMostOff=9.f,kEase=.12f;   // radians, units, seconds
    const V up{0,0,1};
    const bool stands=in.fix24&&in.baked&&in.motionState==0&&in.grounded&&!in.ladder&&!in.swim&&(!in.carrier||in.roomOriginOk);
    const float snap=std::abs(std::remainder(in.virtualYaw-st.turnYaw,360.f));
    if(reset||snap>12.f)for(auto& f:st.turn)f={};   // a snap turn takes the feet along
    st.turnYaw=in.virtualYaw;
    float lag[2]{};V off[2]{};
    for(int s=0;s<2;++s){
        auto& f=st.turn[s];const V live=xy(m[r.foot[s]].p);
        if(!stands){   // walking off: over to the clip's foot
            const float k=std::max(0.f,1.f-dt/kEase);
            f.offset=f.on?f.offset*k:V{};f.lag=f.on?f.lag*k:0.f;f.t=1.f;
            if(len(f.offset)<.05f&&std::abs(f.lag)<.01f)f={};
            continue;
        }
        if(!f.on){f.on=true;f.at=live;f.heading=fwd;f.t=1.f;}
        f.at=f.at+in.roomDrift;
        lag[s]=signedAngle(fwd,f.heading,up);
        if(std::abs(lag[s])>kMostTurn){
            lag[s]=std::clamp(lag[s],-kMostTurn,kMostTurn);
            f.heading=rotate(fwd,up,std::sin(lag[s]),std::cos(lag[s]));
        }
        off[s]=clampLen(f.at-live,kMostOff);f.at=live+off[s];
    }
    if(stands)for(int i=0;i<2;++i){
        const int s=i?1-st.turnNext:st.turnNext;auto& f=st.turn[s];
        if(f.t<1.f||st.turn[1-s].t<1.f)continue;
        const float need=std::max(std::abs(lag[s])/kTurn,len(off[s])/kOff);
        const float other=std::max(std::abs(lag[1-s])/kTurn,len(off[1-s])/kOff);
        // Once the first foot stepped, the second comes along for less.
        if(need>=1.f&&(i==1||need>=other*.6f)||(need>=.45f&&st.turnNext==s&&other<.3f)){
            f.t=0.f;f.duration=std::clamp(.30f-.05f*need,.18f,.28f);st.turnNext=1-s;
        }
    }
    for(int s=0;s<2;++s){
        auto& f=st.turn[s];if(!f.on)continue;
        float lift=0.f;
        if(stands){
            f.offset=off[s];f.lag=lag[s];
            if(f.t<1.f){
                f.t=std::min(1.f,f.t+dt/f.duration);
                const float k=1.f-smooth(f.t);f.offset=f.offset*k;f.lag*=k;
                lift=std::sin(f.t*3.14159265f)*2.6f;
                if(f.t>=1.f){f.at=xy(m[r.foot[s]].p);f.heading=fwd;f.offset={};f.lag=0.f;lift=0.f;}
            }
        }
        if(len(f.offset)<.01f&&std::abs(f.lag)<.002f&&lift<.01f)continue;
        const int a=r.thigh[s],b=r.calf[s],c=r.foot[s];
        M ankle=m[c];const float sn=std::sin(f.lag),cs=std::cos(f.lag);
        ankle.x=rotate(ankle.x,up,sn,cs);ankle.y=rotate(ankle.y,up,sn,cs);ankle.z=rotate(ankle.z,up,sn,cs);
        const V pole=rotate(m[b].p-m[a].p,up,std::sin(f.lag*.5f),std::cos(f.lag*.5f));   // the knee half way
        if(!chain(r,m,a,b,c,ankle.p+f.offset+up*lift,pole))return false;
        ankle.p=m[c].p;m[c]=ankle;propagate(r,m,c);
    }
    return true;
}
// One call per stereo pair. World-space footsteps, bounded reach, and spine
// pivot at waist (not whole-body tilt). No changes to player input or physics.
inline bool poseLocal(const Input& in,const Rig& r,State& st,std::vector<VrHandMatrixRows3x4>& out){
    if(!in.valid||len(in.velocity)>2000.f||!finite(in.root)||!finite(in.zone)||!finite(in.head)||!finite(in.forward)||!finite(in.velocity)||!std::isfinite(in.seconds)||len(xy(in.forward))<.5f)return false;
    V fwd=unit(xy(in.forward)),left=cross(V{0,0,1},fwd),up{0,0,1};
    V root=in.root+clampLen(xy(in.zone-in.root),7.f)-fwd*std::clamp(in.backset,-12.f,24.f)+left*std::clamp(in.sideTrim,-12.f,12.f);root.z=in.root.z;
    const bool animated=in.animated.valid;
    if(in.tracking22) root=in.root+clampLen(xy(in.physicalLean)*.10f,1.8f)-fwd*std::clamp(in.backset,-12.f,24.f)+left*std::clamp(in.sideTrim,-12.f,12.f);
    const bool reset=!st.valid||(in.tracking22?in.serial<st.serial:in.serial<=st.serial)||in.seconds<st.time||in.seconds-st.time>.25||len(in.root-st.root)>48||
        (!in.tracking22&&(dot(fwd,st.fwd)<.20f||st.carrier!=in.carrier));
    // Switching supports resets contacts, not the upper-body history.
    const bool resetFeet=reset||st.animatedWalking!=animated||st.grounded!=in.grounded||st.ladder!=in.ladder||st.carrier!=in.carrier||(in.tracking22&&dot(fwd,st.fwd)<.20f);
    float dt=reset?0:std::clamp(float(in.seconds-st.time),0.f,.05f);
    if(reset){st={};st.valid=true;st.pelvis=root;}
    if(in.legacyCrouch||in.tracking22)updateLegacyPosture(st.legacy,in,dt,reset);
    else st.legacy={};
    const float speed=len(xy(in.velocity));
    V held{};
    if(in.seated26){
        st.idleHip={};
        st.idleHip.planted=in.roomPlanted;
        st.lastTurn23=in.virtualYaw;
        held=in.seatDelta;
        if(finite(in.ladderShift))root=root+in.ladderShift;
    }else if(in.fix23){
        const bool stationary=in.grounded&&!in.crouch&&!in.ladder&&in.carrier==0&&speed<8.f;
        const V desired=root;
        // Keep the anchor relative to the avatar during stick turns.
        if(!reset&&st.idleHip.planted&&std::isfinite(in.virtualYaw)){
            float turn=std::remainder(in.virtualYaw-st.lastTurn23,360.f)*.01745329252f;
            V arm=xy(st.idleHip.anchor-st.root);
            st.idleHip.anchor=st.idleHip.anchor+rotate(arm,up,std::sin(turn),std::cos(turn))-arm;
        }
        st.lastTurn23=in.virtualYaw;
        root=stabilizeHip(st.idleHip,desired,stationary,1.f,dt,false,true,in.fix24?18.f:12.f);
        held=xy(desired-root);
        if(finite(in.ladderShift))root=root+in.ladderShift;
        if(in.ladder)root=root-clampLen(xy(in.physicalLean)*(in.fix24?.10f:.08f),in.fix24?1.8f:1.44f);
    }else if(in.legacyHipPlant&&!in.tracking22){
        const bool stationary=in.grounded&&!in.crouch&&!in.ladder&&in.carrier==0&&speed<8.f;
        // A virtual turn or discontinuous tracking reset releases the visual
        // anchor immediately. This never writes player motion or the HMD.
        root=stabilizeHip(st.idleHip,root,stationary,in.lookDown,dt,reset||dot(fwd,st.fwd)<.96f);
    }else st.idleHip={};
    // Stock model dimensions, not hardcoded engine movement speeds.
    // Visual reference only. Keep real HMD, hands, world origin and physics unchanged.
    float eyeRef=r.bind[r.neck].p.z+5.f-r.sole;
    float drop=std::clamp(eyeRef-(in.head.z-root.z),0.f,24.f);
    if(animated){
        // Game animation already contains the crouch/air posture.
        drop=std::clamp(in.animated.pelvisDrop,-8.f,24.f);
        if(!in.baked&&in.grounded&&!in.crouch&&!in.ladder)
            drop=std::max(drop,std::clamp(eyeRef-(in.head.z-root.z),0.f,8.f));
    }else{
        // Legacy air anchor accounts for the engine eye/hull delta separately.
        // Remove that delta from the HMD-derived pelvis drop to avoid counting
        // the same hull lift twice. The stock animation path does neither.
        const bool legacyAir=in.legacyCrouch&&!in.grounded&&!in.ladder&&st.legacy.eyeReady;
        if(legacyAir)drop=std::clamp(eyeRef-(in.head.z-root.z)+st.legacy.airOffset,0.f,24.f);
        if(in.legacyCrouch){
            // Preserve rigid arms and stock bone lengths: map the legacy
            // .855 size ratio to a visual pelvis-height target, not mesh scale.
            const float sizeDrop=(r.bind[r.pelvis].p.z-r.sole)*.145f;
            drop=std::max(drop,sizeDrop*smooth(st.legacy.progress));
        }else if(in.crouch)drop=std::max(drop,12.f);
        if(!in.grounded&&!in.ladder&&!legacyAir)drop=std::max(drop,7.f);
    }
    const bool reactive=in.baked&&in.tracking22&&in.grounded&&!in.ladder&&!in.swim&&
        (in.motionState==0||(in.motionState>=5&&in.motionState<=12));
    const float lower=reactive?physicalKneeLower(in):0.f;
    st.kneeDrop=!reactive||reset?lower:st.kneeDrop+(lower-st.kneeDrop)*response(dt,.045f);
    if(!in.baked||!in.grounded||(!reactive&&in.crouch)||in.ladder||in.motionState<5||in.motionState>12)st.gaitId=-1;
    if(in.fix23&&in.ladder)drop=0.f; // View already contains hand climb displacement.
    if(in.baked)st.crouch=in.animated.pelvisDrop;
    else if(animated||in.legacyCrouch){
        const float maxStep=32.f*dt/.22f;
        st.crouch=reset?drop:st.crouch+std::clamp(drop-st.crouch,-maxStep,maxStep);
    }else st.crouch=reset?drop:st.crouch+(drop-st.crouch)*sat(dt*12);
    M groundBase=mul(M{fwd,left,up,root+up*(std::clamp(in.heightTrim,-12.f,12.f)-r.sole)},inv(r.modelFrame));
    // Engine-evaluated bones already express animation displacement. Apply
    // old airborne hull/eye correction ONLY on the procedural fallback.
    if(in.legacyCrouch&&!animated&&!in.tracking22)groundBase.p=groundBase.p+up*st.legacy.airOffset;
    if(in.tracking22){
        // The hull can rise independently of the visible eye during a jump.
        // On a baked pose apply that visual anchor once, not as leg crouch.
        const float target=(!in.grounded&&!in.ladder&&st.legacy.eyeReady)?st.legacy.airOffset:0.f;
        st.airCorrection=target; // engine hull delta is synchronous with the root; never lag it
        groundBase.p=groundBase.p+up*st.airCorrection;
    }
    M base=groundBase;base.p=base.p-up*st.crouch;
    // Stable knee bend at rest: lower pelvis a tiny amount, never tilt the floor.
    if(in.legacyCrouch){if(!in.ladder)base.p=base.p-fwd*(1.5f*smooth(st.legacy.progress));}
    else if(animated&&in.grounded&&!in.ladder)base.p=base.p-fwd*(1.5f*smooth(st.crouch/12.f));
    if(!animated)base.p=base.p-up*1.3f;
    std::vector<M> m(r.bind.size());for(size_t i=0;i<m.size();++i)m[i]=mul(base,r.bind[i]);
    if(!animated)st.locked=false;
    if(animated){
        // Game animator owns phase and cadence; retarget directions onto
        // destination bone lengths rather than scaling or replaying custom clips.
        M targetFrame{fwd,left,up,{}};
        for(int s=0;s<2;++s){
            int a=r.thigh[s],b=r.calf[s],c=r.foot[s];
            V td=dir(targetFrame,in.animated.thighDir[s]);
            V cd=dir(targetFrame,in.animated.calfDir[s]);
            if(!finite(td)||!finite(cd)||len(td)<.9f||len(cd)<.9f)return false;
            m[a]=aim(m[a],m[b].p-m[a].p,td);propagate(r,m,a);
            m[b]=aim(m[b],m[c].p-m[b].p,cd);propagate(r,m,b);
            M ankle=mul(mul(targetFrame,in.animated.ankleDelta[s]),inv(targetFrame));
            M neutral=mul(base,r.bind[c]);
            neutral.p={};M corrected=mul(ankle,neutral);corrected.p=m[c].p;
            if(!rigid(corrected))return false;
            m[c]=corrected;propagate(r,m,c);
            st.footError[s]=std::abs(len(m[c].p-m[b].p)-len(r.local[c].p));
        }
        // Keep the sampled foot height and toe animation. Keep XY fixed for
        // small glances, then let the stance turn with intentional reorientation.
        const bool planting=in.fix24&&st.idleHip.planted&&in.motionState==0&&in.baked&&in.bankAge>=.10f;
        const bool easing=in.fix24&&st.locked&&in.baked&&in.motionState>=5&&in.motionState<=12&&in.bankAge<.1f;
        if(planting||easing){
            for(int s=0;s<2;s++){
                int a=r.thigh[s],b=r.calf[s],c=r.foot[s];
                M ankle=m[c];
                if(!st.locked||std::abs(std::remainder(in.virtualYaw-st.footYaw,360.f))>1.f){
                    st.plantedFoot[s]=xy(ankle.p);st.contactDelta[s]={};
                }
                st.plantedFoot[s]=st.plantedFoot[s]+in.roomDrift;
                V offset=easing?st.contactDelta[s]*(1.f-smooth(in.bankAge/.1f)):
                    clampLen(st.plantedFoot[s]-xy(ankle.p),1.25f);
                if(planting)st.contactDelta[s]=offset;
                st.plantedFoot[s]=xy(ankle.p)+offset;
                if(len(offset)>.001f&&chain(r,m,a,b,c,ankle.p+offset,m[b].p-m[a].p)){
                    ankle.p=m[c].p;m[c]=ankle;propagate(r,m,c);
                }
            }
            st.locked=true;st.footYaw=in.virtualYaw;
        }else st.locked=false;
        if(!turnSteps(in,r,st,m,fwd,dt,resetFeet))return false;
        // V8.7 already stabilizes the gait offline. Limit remaining root bob
        // without changing clip timing or either animated ankle position.
        // This is a bounded two-link height correction, not the legacy
        // world-space footstep generator. Off by default.
        if((reactive&&st.kneeDrop>.01f)||(in.motion22&&in.baked&&in.motionState>=5&&in.motionState<=12&&in.grounded&&!in.crouch&&!in.ladder)){
            st.pelvisSmooth=reset||!st.animatedWalking?st.crouch:st.pelvisSmooth+(st.crouch-st.pelvisSmooth)*response(dt,.12f);
            // Use a constant local height for a settled gait. World Z and
            // carrier translation stay in groundBase, outside the correction.
            if(in.fix23&&st.gaitId!=in.motionState){
                st.gaitFrom=st.gaitId<0?st.crouch:st.gaitPrevious;
                st.gaitId=in.motionState;
            }
            const float maxDrop=in.fix24?8.f:4.f;
            float dz=in.fix23?std::clamp(st.crouch-(st.gaitFrom+(in.gaitDrop-st.gaitFrom)*in.gaitBlend),-maxDrop,maxDrop):
                std::clamp(st.crouch-st.pelvisSmooth,-1.5f,1.5f);
            if(reactive&&st.kneeDrop>.01f){
                const float floor=23.5f;
                const float room=std::max(0.f,r.bind[r.pelvis].p.z-r.sole-floor);
                const float desired=std::min(room,2.5f+st.kneeDrop);
                const float weight=smooth(st.kneeDrop/5.f);
                if(in.motionState==0)dz=0;
                dz+=(st.crouch-desired-dz)*weight;
            }
            for(int side=0;side<2;++side){
                V d=m[r.foot[side]].p-m[r.thigh[side]].p;
                float reach=len(r.local[r.calf[side]].p)+len(r.local[r.foot[side]].p)-.002f;
                dz=std::min(dz,d.z+std::sqrt(std::max(0.f,reach*reach-dot(xy(d),xy(d)))));
            }
            st.gaitPrevious=st.crouch-dz;
            if(std::abs(dz)>.001f&&std::abs(dz)<=(reactive&&st.kneeDrop>.01f?32.f:in.fix23?maxDrop:1.5f)){
                M ankle[2]={m[r.foot[0]],m[r.foot[1]]};
                V pole[2]={m[r.calf[0]].p-m[r.thigh[0]].p,m[r.calf[1]].p-m[r.thigh[1]].p};
                if(reactive&&st.kneeDrop>0){
                    for(auto& hint:pole)hint=mix(hint,fwd*12.f,smooth(st.kneeDrop/5.f));
                }
                for(auto& bone:m)bone.p.z+=dz;
                for(int side=0;side<2;++side){
                    if(!chain(r,m,r.thigh[side],r.calf[side],r.foot[side],ankle[side].p,pole[side]))return false;
                    st.footError[side]=len(m[r.foot[side]].p-ankle[side].p);
                    const V solved=m[r.foot[side]].p;
                    m[r.foot[side]]=ankle[side];m[r.foot[side]].p=solved;propagate(r,m,r.foot[side]);
                }
            }
        }else st.pelvisSmooth=st.crouch;
    }else{
    // Feet stay at planted world coordinates until a step starts. Moving
    // carriers: approximate translation from root delta minus own motion.
    V carry{};
    if(!resetFeet&&in.carrier>0){
        if(in.carrierOriginValid&&st.carrierOriginValid&&finite(in.carrierOrigin)&&finite(st.carrierOrigin))
            carry=in.carrierOrigin-st.carrierOrigin;
        else carry=(in.root-st.root)-xy(in.velocity)*dt;
        // Never translate old contacts across a carrier teleport.
        if(!finite(carry)||len(carry)>24.f)carry={};
    }
    V goal[2]{};
    // Original ladder cadence follows actual rise / 32 game units.
    if(!in.ladder||!st.ladder)st.rungCycle=0;
    const float viewZ=in.root.z+in.ladderShift.z*in.scale;
    if(in.fix24&&in.ladder&&(reset||!st.ladder))st.ladderZ=viewZ;
    if((in.engineWalk.requested||in.fix24)&&in.ladder&&!reset&&st.ladder){
        float rise=std::clamp(in.root.z-st.root.z,-8.f,8.f);
        if(in.fix24){
            // Use presentation height, integrating only motion outside a small noise band.
            float delta=viewZ-st.ladderZ;
            rise=std::clamp(delta-std::clamp(delta,-.08f,.08f),-8.f,8.f);
            st.ladderZ+=rise;
        }
        st.rungCycle+=rise/32.f;st.rungCycle-=std::floor(st.rungCycle);
    }
    for(int s=0;s<2;++s){
        auto& ft=st.feet[s]; V rest=point(groundBase,r.bind[r.foot[s]].p);
        float ankle=r.bind[r.foot[s]].p.z-r.sole;
        V target=floorAt(rest,in.floor[s],root.z)+up*ankle;
        // A missing trace uses the engine origin floor; ladder/air use body-relative feet.
        if(resetFeet){ft.swinging=false;ft.anchor=target;ft.normal=in.floor[s].valid?unit(in.floor[s].normal):up;}
        else if(in.carrier>0){ft.anchor=ft.anchor+carry;ft.from=ft.from+carry;ft.to=ft.to+carry;}
        if(in.swim&&!in.ladder){
            // Afloat: legs trail behind the hips with a slow kick.
            ft.swinging=false;ft.anchor=target;
            const float kick=std::sin(float(std::fmod(in.seconds,1000.))*(3.f+sat(speed/120.f)*3.f)+(s?3.14159265f:0.f));
            goal[s]=rest+up*3.f-fwd*(6.f+kick*5.f);continue;
        }
        if(!in.grounded||in.ladder){
            ft.swinging=false;ft.anchor=target;float phase=(in.engineWalk.requested||(in.fix24&&in.ladder))?st.rungCycle*6.28318531f:float(in.seconds*std::clamp(std::abs(in.velocity.z)*.04f,1.f,6.f));float climb = std::sin(phase+(s?3.14159265f:0.f));
            goal[s]=rest+up*(in.ladder?(1.f+climb*6.f):4.f)+(in.ladder?fwd*3.f:V{});continue;
        }
        const float drift=len(xy(target-ft.anchor));
        if(!ft.swinging&&(!st.feet[1-s].swinging||(speed>130.f&&drift>13.f))&&!resetFeet){
            if(drift>(speed>15?6.f:4.f) && (s==st.next||len(xy(target-ft.anchor))>12.f||speed<15)){
                ft.swinging=true;ft.t=0;ft.from=ft.anchor;
                ft.duration=std::clamp(0.33f-speed*.001f,.085f,.33f);
                float stride=std::clamp(speed*(ft.duration*.80f+.04f),0.f,28.f);
                ft.to=floorAt(rest+unit(xy(in.velocity),fwd)*stride,in.floor[s],root.z)+up*ankle;
                ft.normal=in.floor[s].valid?unit(in.floor[s].normal):up;
            }
        }
        if(ft.swinging){ft.t+=dt/ft.duration;float t=sat(ft.t);goal[s]=mix(ft.from,ft.to,smooth(t))+up*(std::sin(t*3.14159265f)*std::clamp(3.f+speed*.016f,3.f,8.f));
            if(t>=1){ft.anchor=ft.to;ft.swinging=false;st.next=1-s;}}
        else goal[s]=ft.anchor;
    }
    // Adaptive pelvis height: lower enough to reach both ankles, within a
    // conservative limit; never extend a bone to reach an impossible target.
    float extra=0;
    for(int s=0;s<2;++s){V delta=goal[s]-m[r.thigh[s]].p;float reach=len(r.local[r.calf[s]].p)+len(r.local[r.foot[s]].p)-.4f;
        float allowed=std::sqrt(std::max(0.f,reach*reach-dot(xy(delta),xy(delta))));extra=std::max(extra,-delta.z-allowed);}
    extra=in.fix23&&in.ladder?0.f:std::clamp(extra,0.f,8.f);
    for(auto& a:m)a.p=a.p-up*extra;
    if(in.grounded){for(int s=0;s<2;++s)if(!chain(r,m,r.thigh[s],r.calf[s],r.foot[s],goal[s],fwd+left*(s?-.08f:.08f)))return false;}
    else {for(int s=0;s<2;++s)if(!chain(r,m,r.thigh[s],r.calf[s],r.foot[s],goal[s],fwd))return false;}
    // Rotate the foot's entire distal subtree into the planted surface frame.
    for(int s=0;s<2;++s){int j=r.foot[s];M neutral=mul(base,r.bind[j]);neutral.p=m[j].p;
        if(in.grounded&&!in.ladder)neutral=aim(neutral,up,st.feet[s].normal);
        m[j]=neutral;propagate(r,m,j);st.footError[s]=len(m[j].p-goal[s]);}
    }
    // Z stays independent of lean; the pelvis is not dragged by headset pitch.
    V headDelta=clampLen(xy(in.head-m[r.neck].p)-fwd*2.5f,10.f);
    if(in.tracking22){
        // Only actual translated headset motion bends the waist. Backset,
        // headset pitch and yaw are not positional lean signals.
        headDelta=clampLen(xy(in.physicalLean)*.90f+held,12.f);
    }else if(in.neutral){
        // Use the physical tracking displacement. The body backset is visual.
        const V centered=root+fwd*std::clamp(in.backset,-12.f,24.f)-left*std::clamp(in.sideTrim,-12.f,12.f);
        headDelta=clampLen(xy(in.zone-centered)+xy(in.head-in.zone)*.10f,10.f);
    }
    const V hf=unit(xy(in.headForward),fwd);
    float twist=std::clamp(std::atan2(dot(hf,left),dot(hf,fwd))*.55f,-.60f,.60f);
    if(in.fix23){
        const float arc=std::abs(signedAngle(fwd,hf,up));
        twist*=1.f-smooth((arc-1.745329f)/1.047198f);
        twist*=1.f-smooth((std::abs(in.lookDown)-.84f)/.13f);
    }else if(in.tracking22&&std::abs(in.lookDown)>=.975f)twist=0;
    const float portion=1.f/float(r.spineChain.size());
    const V neckTarget=m[r.neck].p+headDelta;
    for(int sp:r.spineChain){
        V neckLine=m[r.neck].p-m[sp].p;
        // Residual-driven distributed lean, with a conservative per-joint
        // angular limit. Pelvis, feet and headset never move with this correction.
        V bend=headDelta*portion;
        if(in.refineBend||in.tracking22)
            bend=clampLen(xy(neckTarget-m[r.neck].p)*portion,len(neckLine)*.14f);
        m[sp]=aim(m[sp],neckLine,neckLine+bend);
        float a=twist*portion;
        m[sp].x=rotate(m[sp].x,up,std::sin(a),std::cos(a));
        m[sp].y=rotate(m[sp].y,up,std::sin(a),std::cos(a));
        m[sp].z=rotate(m[sp].z,up,std::sin(a),std::cos(a));
        propagate(r,m,sp);
    }
    // Crouched or airborne shoulders must remain below the actual HMD.
    // Distribute a bounded vertical fit over the spine chain; the legs and
    // existing chest mask are untouched. No player hull/camera writes.
    if(in.tracking22){
        float highest=std::max(m[r.upper[0]].p.z,m[r.upper[1]].p.z);
        float wanted=(in.crouch||!in.grounded||st.legacy.progress>.01f)&&!in.ladder?
            std::clamp(in.head.z-8.f-highest,-12.f,0.f):0.f;
        st.shoulderShift=reset?wanted:st.shoulderShift+(wanted-st.shoulderShift)*response(dt,.035f);
        const float per=st.shoulderShift/float(r.spineChain.size());
        for(int sp:r.spineChain)
            for(size_t j=0;j<m.size();++j)if(descendant(r,int(j),sp))m[j].p.z+=per;
    }
    float stretch[2]={1,1};
    for(int s=0;s<2;++s){
        if(!in.wristOk[s]||!finite(in.wrist[s]))return false;
        int a=r.upper[s],b=r.lower[s],c=r.hand[s];
        // Shoulder protraction is a bounded visual adjustment, not a scaled
        // skeleton or a change to the actual tracked hand.
        if(in.adaptiveReach){
            const V delta=in.wrist[s]-m[a].p;
            const float reach=len(r.local[b].p)+len(r.local[c].p)-.1f;
            m[a].p=m[a].p+unit(delta,fwd)*std::clamp(len(delta)-reach,0.f,3.f);
            propagate(r,m,a);
        }
        V line=unit(in.wrist[s]-m[a].p,fwd);
        // Keep elbow on its bend circle when tracking swings through vertical.
        // Smooth the pole only, never the tracked wrist endpoint.
        V pref=up*-1+left*(s?-.52f:.52f)-fwd*.15f;
        if(in.tracking22){
            float raised=smooth((in.wrist[s].z-m[a].p.z-1.f)/11.f);
            pref=up*(-.85f+.18f*raised)+left*((s?-1.f:1.f)*(.52f+.34f*raised))-fwd*.43f;
            if(!in.fix23&&in.wristAxisOk[s]&&finite(in.wristUp[s]))pref=pref-in.wristUp[s]*.12f;
            // Measured viewmodel forearm can steer the pole, not the wrist.
            if((!in.fix23||in.fix24)&&in.elbowCueOk[s]&&finite(in.elbowCue[s])){
                V cue=in.elbowCue[s]-line*dot(in.elbowCue[s],line);
                V natural=pref-line*dot(pref,line);
                if(len(cue)>.15f&&len(natural)>.15f){
                    float gain=.28f*smooth((dot(unit(cue),unit(natural))+.5f)/1.2f);
                    pref=mix(pref,unit(cue),gain);
                }
            }
        }
        V projected=pref-line*dot(pref,line);
        V pole=unit(projected,in.tracking22?unit(cross(line,up),left*(s?-1.f:1.f)):left*(s?-1.f:1.f));
        if(in.tracking22&&len(projected)<.14f&&st.poleValid[s])
            pole=unit(st.elbowPole[s]-line*dot(st.elbowPole[s],line),pole);
        if(st.poleValid[s]&&!reset&&(!in.ladder||in.fix23)){
            V previous=st.elbowPole[s]-line*dot(st.elbowPole[s],line);
            if(len(previous)>.1f){
                previous=unit(previous);float angle=std::atan2(dot(pole,cross(line,previous)),dot(pole,previous));
                if(in.fix23){
                    const float confidence=smooth((len(projected)-.10f)/.30f)*
                        smooth((len(in.wrist[s]-m[a].p)-.3f)/2.7f);
                    if(in.fix24){
                        float reach=len(r.local[b].p)+len(r.local[c].p);
                        float weight=smooth((reach-len(in.wrist[s]-m[a].p))/3.f);
                        float limit=dt*(1.5f+4.f*weight);
                        angle=std::clamp(angle*confidence*response(dt,.065f),-limit,limit);
                    }else angle=std::clamp(angle*confidence*response(dt,.045f),-dt*7.f,dt*7.f);
                }
                else angle=std::clamp(angle,-dt*13.f,dt*13.f);
                pole=rotate(previous,line,std::sin(angle),std::cos(angle));
            }
        }
        st.elbowPole[s]=pole;st.poleValid[s]=true;
        float l1=len(r.local[b].p),l2=len(r.local[c].p);
        if(in.stretch)stretch[s]=std::clamp((len(in.wrist[s]-m[a].p)+.01f)/(l1+l2),1.f,1.33f);
        if(stretch[s]>1.f){
            auto sol=solve(m[a].p,in.wrist[s],l1*stretch[s],l2*stretch[s],pole);
            if(!sol.valid)return false;
            m[a]=aim(m[a],m[b].p-m[a].p,sol.knee-m[a].p);propagate(r,m,a);
            m[b]=aim(m[b],m[c].p-m[b].p,sol.end-sol.knee);m[b].p=sol.knee;propagate(r,m,b);
            m[c].p=sol.end;propagate(r,m,c);
        }else if(!chain(r,m,a,b,c,in.wrist[s],pole))return false;
        V solvedHand=m[c].p;
        // Conservative forearm armor roll, evaluated around the solved link:
        // it cannot move the elbow or wrist. The reference axis is the
        // projected body up, since model/VM bone local axes differ.
        st.wristError[s]=len(m[c].p-in.wrist[s]);
        if(in.wristAxisOk[s]&&finite(in.wristUp[s])){
            V axis=unit(m[c].p-m[b].p),reference=up-axis*dot(up,axis),
                target=in.wristUp[s]-axis*dot(in.wristUp[s],axis);
            if(in.tracking22){
                // Use the posed bone's transverse basis, not world-up which
                // degenerates on a hanging/raised forearm.
                reference=m[c].z-axis*dot(m[c].z,axis);
                if(len(reference)<.2f)reference=m[c].y-axis*dot(m[c].y,axis);
                // If glove Z is parallel to the arm use the orthogonal glove
                // axis to recover a transverse reference, rather than zero roll.
                if(len(target)<.15f&&finite(in.wristSide[s])){
                    V side=in.wristSide[s]-axis*dot(in.wristSide[s],axis);
                    if(len(side)>.15f)target=unit(cross(axis,side));
                }
            }
            // Compare anatomical little-to-index spans per hand. The two
            // skeletons need not agree on the sign of their local Z axes.
            if(in.fix24&&r.indexBase[s]>=0&&r.littleBase[s]>=0&&finite(in.gloveSpan[s])){
                V src=m[r.indexBase[s]].p-m[r.littleBase[s]].p;
                V dst=in.gloveSpan[s];
                src=src-axis*dot(src,axis);dst=dst-axis*dot(dst,axis);
                if(len(src)>.25f&&len(dst)>.25f){reference=src;target=dst;}
            }
            if(len(reference)>.15f&&len(target)>.15f){
                reference=unit(reference);target=unit(target);
                float desired=std::clamp(signedAngle(reference,target,axis)*(in.tracking22?1.f:.35f),in.tracking22?-1.92f:-.45f,in.tracking22?1.92f:.45f);
                if(in.fix23){
                    // Only the R23 control inverts the solved angle. Keep
                    // continuity when the projected target crosses +/- pi.
                    float raw=(in.fix24?1.f:-1.f)*signedAngle(reference,target,axis);
                    if(!reset)raw=st.roll[s]+std::remainder(raw-st.roll[s],6.28318531f);
                    desired=std::clamp(raw,-1.92f,1.92f);
                    st.roll[s]=reset?desired:st.roll[s]+std::clamp((desired-st.roll[s])*response(dt,.025f),-20.f*dt,20.f*dt);
                }else st.roll[s]=reset?desired:in.tracking22?
                    st.roll[s]+std::clamp(std::remainder(desired-st.roll[s],6.28318531f)*response(dt,.025f),-20.f*dt,20.f*dt):
                    st.roll[s]+(desired-st.roll[s])*sat(dt*16);
            }
            if(in.tracking22||(len(reference)>.15f&&len(target)>.15f)){
                float sn=std::sin(st.roll[s]),cs=std::cos(st.roll[s]);
                m[b].x=rotate(m[b].x,axis,sn,cs);m[b].y=rotate(m[b].y,axis,sn,cs);m[b].z=rotate(m[b].z,axis,sn,cs);
                propagate(r,m,b);if(stretch[s]>1){m[c].p=solvedHand;propagate(r,m,c);}
            }
        }
    }
    out.resize(m.size());
    for(size_t j=0;j<m.size();++j){M skin=mul(m[j],r.inverse[j]);if(!rigid(skin))return false;for(int s=0;s<2;s++)if(stretch[s]>1&&(int(j)==r.upper[s]||int(j)==r.lower[s])){
        int child=int(j)==r.upper[s]?r.lower[s]:r.hand[s];
        V axis=unit(r.bind[child].p-r.bind[j].p),d=dir(skin,axis)*(stretch[s]-1);
        skin.x=skin.x+d*axis.x; skin.y=skin.y+d*axis.y; skin.z=skin.z+d*axis.z;
        skin.p=skin.p-d*dot(axis,r.bind[j].p);
    }
        // Subtle chest expansion about the bone pivot, with no change to tracked joints.
        if(in.baked&&!in.ladder&&in.tracking22&&std::isfinite(in.seconds)&&
           (int(j)==r.spineChain.back()||(r.spineChain.size()>1&&int(j)==r.spineChain[r.spineChain.size()-2]))){
            const bool run=in.motionState>=9&&in.motionState<=12;
            const float amplitude=in.swim?.35f:in.crouch?.45f:run?1.5f:1.f;
            const float breath=.0063f*amplitude*float(std::sin(in.seconds*6.283185307*(run?.65:.28)));
            const V axis=r.modelFrame.x,d=dir(skin,axis)*breath;
            skin.x=skin.x+d*axis.x;skin.y=skin.y+d*axis.y;skin.z=skin.z+d*axis.z;
            skin.p=skin.p-d*dot(axis,r.bind[j].p);
        }
        out[j]=rows(skin);
    }
    st.animatedWalking=animated;st.root=in.root;st.fwd=fwd;st.time=in.seconds;st.serial=in.serial;st.carrier=in.carrier;st.grounded=in.grounded;st.ladder=in.ladder;
    st.carrierOriginValid=in.carrierOriginValid&&finite(in.carrierOrigin);st.carrierOrigin=in.carrierOrigin;
    return true;
}

inline bool pose(Input in,const Rig& r,State& st,std::vector<VrHandMatrixRows3x4>& out){
    float k=in.scale;
    if(!(k>=.7f&&k<=1.3f))return false;
    if(k==1)return poseLocal(in,r,st,out);
    auto normalizePoint=[&](V& v){v=in.root+(v-in.root)*(1/k);};
    normalizePoint(in.head);normalizePoint(in.zone);
    for(int i=0;i<2;++i){normalizePoint(in.wrist[i]);normalizePoint(in.floor[i].point);}
    in.seatDelta=in.seatDelta*(1/k);in.backset/=k;in.heightTrim/=k;in.sideTrim/=k;in.physicalLean=in.physicalLean*(1/k);in.ladderShift=in.ladderShift*(1/k);in.roomDrift=in.roomDrift*(1/k);
    if(in.tracking22){in.eyeHeight/=k;in.standEye/=k;in.duckEye/=k;in.viewHeightOffset/=k;in.unitsPerCm/=k;}
    if(!poseLocal(in,r,st,out))return false;
    for(auto& row:out){
        for(float& x:row.v)x*=k;
        row.v[3]+=in.root.x*(1-k);row.v[7]+=in.root.y*(1-k);row.v[11]+=in.root.z*(1-k);
    }
    return true;
}
}
