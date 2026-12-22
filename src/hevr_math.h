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
struct Input {
    bool valid=false,suit=false,grounded=false,crouch=false,ladder=false,lefty=false;
    int carrier=0;
    uint64_t serial=0;
    double seconds=0;
    V root{},zone{},head{},forward{1,0,0},headForward{1,0,0},velocity{};
    Floor floor[2]{};
    bool wristOk[2]{};
    V wrist[2]{};
    bool wristAxisOk[2]{}; V wristUp[2]{};
};
struct Rig {
    std::vector<M> bind,local,inverse;
    std::vector<int> parent;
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
struct State {
    bool valid=false;double time=0;V root{},fwd{1,0,0},pelvis{};
    int carrier=0,next=0;FootState feet[2];float crouch=0;
    bool grounded=false;uint64_t serial=0;
    V elbowPole[2]{}; bool poleValid[2]{}; float roll[2]{};
    float footError[2]{},wristError[2]{};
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
// One call per stereo pair. World-space footsteps, bounded reach, and spine
// pivot at waist (not whole-body tilt). No changes to player input or physics.
inline bool pose(const Input& in,const Rig& r,State& st,std::vector<VrHandMatrixRows3x4>& out){
    if(!in.valid||len(in.velocity)>2000.f||!finite(in.root)||!finite(in.zone)||!finite(in.head)||!finite(in.forward)||!finite(in.velocity)||!std::isfinite(in.seconds)||len(xy(in.forward))<.5f)return false;
    V fwd=unit(xy(in.forward)),left=cross(V{0,0,1},fwd),up{0,0,1};
    V root=in.root+clampLen(xy(in.zone-in.root),7.f)-fwd*3.f;root.z=in.root.z;
    const bool reset=!st.valid||in.serial<=st.serial||in.seconds<st.time||in.seconds-st.time>.25||len(root-st.root)>48||dot(fwd,st.fwd)<.20f||st.carrier!=in.carrier;
    const bool resetFeet=reset||st.grounded!=in.grounded;
    float dt=reset?0:std::clamp(float(in.seconds-st.time),.001f,.05f);
    if(reset){st={};st.valid=true;st.pelvis=root;}
    const float speed=len(xy(in.velocity));
    // Stock model dimensions, not hardcoded engine movement speeds.
    float eyeRef=r.bind[r.neck].p.z+5.f-r.sole;
    float drop=std::clamp(eyeRef-(in.head.z-root.z),0.f,24.f);
    if(in.crouch)drop=std::max(drop,12.f);
    if(!in.grounded&&!in.ladder)drop=std::max(drop,7.f);
    st.crouch=reset?drop:st.crouch+(drop-st.crouch)*sat(dt*12);
    M groundBase=mul(M{fwd,left,up,root-up*r.sole},inv(r.modelFrame));
    M base=groundBase;base.p=base.p-up*st.crouch;
    // Stable knee bend at rest: lower pelvis a tiny amount, never tilt the floor.
    base.p=base.p-up*1.3f;
    std::vector<M> m(r.bind.size());for(size_t i=0;i<m.size();++i)m[i]=mul(base,r.bind[i]);
    // Feet stay at planted world coordinates until a step starts. Moving
    // carriers: approximate translation from root delta minus own motion.
    V carry{}; if(!reset&&in.carrier>0)carry=(in.root-st.root)-xy(in.velocity)*dt;
    V goal[2]{};
    for(int s=0;s<2;++s){
        auto& ft=st.feet[s]; V rest=point(groundBase,r.bind[r.foot[s]].p);
        float ankle=r.bind[r.foot[s]].p.z-r.sole;
        V target=floorAt(rest,in.floor[s],root.z)+up*ankle;
        // A missing trace uses the engine origin floor; ladder/air use body-relative feet.
        if(resetFeet){ft.swinging=false;ft.anchor=target;ft.normal=in.floor[s].valid?unit(in.floor[s].normal):up;}
        else if(in.carrier>0){ft.anchor=ft.anchor+carry;ft.from=ft.from+carry;ft.to=ft.to+carry;}
        if(!in.grounded||in.ladder){
            ft.swinging=false;ft.anchor=target;float climb = std::sin(float(in.seconds*std::clamp(std::abs(in.velocity.z)*.04f,1.f,6.f))+(s?3.14159265f:0.f));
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
    extra=std::clamp(extra,0.f,8.f);
    for(auto& a:m)a.p=a.p-up*extra;
    if(in.grounded){for(int s=0;s<2;++s)if(!chain(r,m,r.thigh[s],r.calf[s],r.foot[s],goal[s],fwd+left*(s?-.08f:.08f)))return false;}
    else {for(int s=0;s<2;++s)if(!chain(r,m,r.thigh[s],r.calf[s],r.foot[s],goal[s],fwd))return false;}
    // Rotate the foot's entire distal subtree into the planted surface frame.
    for(int s=0;s<2;++s){int j=r.foot[s];M neutral=mul(base,r.bind[j]);neutral.p=m[j].p;
        if(in.grounded&&!in.ladder)neutral=aim(neutral,up,st.feet[s].normal);
        m[j]=neutral;propagate(r,m,j);st.footError[s]=len(m[j].p-goal[s]);}
    // Z stays independent of lean; the pelvis is not dragged by headset pitch.
    V headDelta=clampLen(xy(in.head-m[r.neck].p)-fwd*2.5f,10.f);
    const V hf=unit(xy(in.headForward),fwd);
    float twist=std::clamp(std::atan2(dot(hf,left),dot(hf,fwd))*.55f,-.60f,.60f);
    const float portion=1.f/float(r.spineChain.size());
    for(int sp:r.spineChain){
        V neckLine=m[r.neck].p-m[sp].p;
        m[sp]=aim(m[sp],neckLine,neckLine+headDelta*portion);
        float a=twist*portion;
        m[sp].x=rotate(m[sp].x,up,std::sin(a),std::cos(a));
        m[sp].y=rotate(m[sp].y,up,std::sin(a),std::cos(a));
        m[sp].z=rotate(m[sp].z,up,std::sin(a),std::cos(a));
        propagate(r,m,sp);
    }
    for(int s=0;s<2;++s){
        if(!in.wristOk[s]||!finite(in.wrist[s]))return false;
        int a=r.upper[s],b=r.lower[s],c=r.hand[s];
        V line=unit(in.wrist[s]-m[a].p,fwd);
        // Keep elbow on its bend circle when tracking swings through vertical.
        // Smooth the pole only, never the tracked wrist endpoint.
        V pref=up*-1+left*(s?-.52f:.52f)-fwd*.15f;
        V pole=unit(pref-line*dot(pref,line),left*(s?-1.f:1.f));
        if(st.poleValid[s]&&!reset&&!in.ladder){
            V previous=st.elbowPole[s]-line*dot(st.elbowPole[s],line);
            if(len(previous)>.1f){
                previous=unit(previous);float angle=std::atan2(dot(pole,cross(line,previous)),dot(pole,previous));
                angle=std::clamp(angle,-dt*13.f,dt*13.f);
                pole=rotate(previous,line,std::sin(angle),std::cos(angle));
            }
        }
        st.elbowPole[s]=pole;st.poleValid[s]=true;
        if(!chain(r,m,a,b,c,in.wrist[s],pole))return false;
        // Conservative forearm armor roll, evaluated around the solved link:
        // it cannot move the elbow or wrist. The reference axis is the
        // projected body up, since model/VM bone local axes differ.
        st.wristError[s]=len(m[c].p-in.wrist[s]);
        if(in.wristAxisOk[s]&&finite(in.wristUp[s])){
            V axis=unit(m[c].p-m[b].p),reference=up-axis*dot(up,axis),
                target=in.wristUp[s]-axis*dot(in.wristUp[s],axis);
            if(len(reference)>.15f&&len(target)>.15f){
                reference=unit(reference);target=unit(target);
                float desired=std::clamp(std::atan2(dot(target,cross(axis,reference)),dot(target,reference))*.35f,-.45f,.45f);
                st.roll[s]=reset?desired:st.roll[s]+(desired-st.roll[s])*sat(dt*16);
                float sn=std::sin(st.roll[s]),cs=std::cos(st.roll[s]);
                m[b].x=rotate(m[b].x,axis,sn,cs);m[b].y=rotate(m[b].y,axis,sn,cs);m[b].z=rotate(m[b].z,axis,sn,cs);
                propagate(r,m,b);
            }
        }
    }
    out.resize(m.size());
    for(size_t j=0;j<m.size();++j){M skin=mul(m[j],r.inverse[j]);if(!rigid(skin))return false;out[j]=rows(skin);}
    st.root=in.root;st.fwd=fwd;st.time=in.seconds;st.serial=in.serial;st.carrier=in.carrier;st.grounded=in.grounded;
    return true;
}
}
