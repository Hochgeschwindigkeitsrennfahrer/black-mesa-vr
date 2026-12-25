#pragma once
#include "hevr_studio.h"
namespace hevr {
// Retarget game-evaluated player bones. No new offsets or third-party clips.
struct WalkRig {
    int pelvis=-1,thigh[2]{-1,-1},calf[2]{-1,-1},foot[2]{-1,-1};
    M pelvisBind{},footBind[2]{},frame{};
    float thighLength[2]{},calfLength[2]{};
    float pelvisHeight=0;
};
// A successful SetupBones call can still return a static pose. Measure
// changes in actor-local leg direction while moving, independently of root travel.
struct WalkMotionProbe {
    AnimatedLegs reference{};
    double since=0,last=0;
    float peak=0;
    bool active=false;
    int sample(const Input& input,const AnimatedLegs& pose){
        if(!pose.valid||!input.grounded||input.ladder||len(xy(input.velocity))<20.f||
            !std::isfinite(input.seconds)){*this={};return 0;}
        if(!active||input.seconds<last||input.seconds-last>.25){
            *this={};active=true;reference=pose;since=last=input.seconds;return 0;
        }
        last=input.seconds;
        for(int side=0;side<2;++side){
            peak=std::max(peak,len(pose.thighDir[side]-reference.thighDir[side]));
            peak=std::max(peak,len(pose.calfDir[side]-reference.calfDir[side]));
        }
        if(last-since<.75)return 0;
        const int report=peak>.025f?1:-1;
        reference=pose;since=last;peak=0;return report;
    }
};
inline M matrixFromRows(const float* v){
    return {{v[0],v[4],v[8]},{v[1],v[5],v[9]},{v[2],v[6],v[10]},{v[3],v[7],v[11]}};
}
inline bool readWalkRig(const Bytes& data,WalkRig& result){
    result={};
    try{
        Read r{data};
        if(r.get<uint32_t>(0)!=0x54534449||r.get<int>(4)<48||r.get<int>(4)>49)return false;
        size_t n=r.count(156,128),first=r.u(160);r.require(first,n*216);
        std::vector<std::string> names;
        std::vector<int> parent;
        std::vector<M> bind;
        for(size_t i=0;i<n;++i){
            size_t o=first+i*216;
            names.push_back(lower(r.str(r.rel(o,o))));
            int p=r.get<int>(o+4);if(p< -1||p>=int(i))return false;
            parent.push_back(p);
            float a[12];for(size_t j=0;j<12;++j)a[j]=r.get<float>(o+96+j*4);
            M m=matrixFromRows(a);if(!rigid(m))return false;
            bind.push_back(inv(m));
        }
        auto index=[&](const std::string& suffix){
            auto i=std::find(names.begin(),names.end(),"valvebiped.bip01_"+suffix);
            return i==names.end()?-1:int(i-names.begin());
        };
        WalkRig w;w.pelvis=index("pelvis");if(w.pelvis<0)return false;
        w.pelvisBind=bind[w.pelvis];
        for(int s=0;s<2;++s){
            std::string prefix=s?"r_":"l_";
            int a=index(prefix+"thigh"),b=index(prefix+"calf"),c=index(prefix+"foot");
            if(std::min({a,b,c})<0||parent[a]!=w.pelvis||parent[b]!=a||parent[c]!=b)return false;
            w.thigh[s]=a;w.calf[s]=b;w.foot[s]=c;
            w.footBind[s]=bind[c];
            w.thighLength[s]=len(bind[b].p-bind[a].p);w.calfLength[s]=len(bind[c].p-bind[b].p);
            if(w.thighLength[s]<2||w.thighLength[s]>35||w.calfLength[s]<2||w.calfLength[s]>35)return false;
        }
        V left=unit(xy(bind[w.thigh[0]].p-bind[w.thigh[1]].p),{});
        if(len(left)<.9f)return false;
        w.frame={cross(left,{0,0,1}),left,{0,0,1},{}};
        w.pelvisHeight=w.pelvisBind.p.z;
        if(!rigid(w.frame)||w.pelvisHeight<10||w.pelvisHeight>65)return false;
        result=w;return true;
    }catch(const std::exception&){return false;}
}
inline bool sampleAnimatedLegs(const EngineWalkSample& sample,const WalkRig& src,const Rig& dst,V root,AnimatedLegs& out){
    out={};if(!sample.captured||src.pelvis<0||src.pelvis>=128)return false;
    M pelvis=matrixFromRows(sample.bone[src.pelvis]);
    if(!rigid(pelvis)||len(pelvis.p-root)>100)return false;
    M actor=mul(pelvis,inv(src.pelvisBind));
    V forward=unit(xy(dir(actor,src.frame.x)),{});if(len(forward)<.9f)return false;
    M basis{forward,cross({0,0,1},forward),{0,0,1},{}};
    M undo=inv(basis);
    AnimatedLegs a;
    float srcSize=0,dstSize=0;
    for(int s=0;s<2;++s){
        int i=src.thigh[s],j=src.calf[s],k=src.foot[s];
        if(std::min({i,j,k})<0||std::max({i,j,k})>=128)return false;
        M thigh=matrixFromRows(sample.bone[i]),calf=matrixFromRows(sample.bone[j]),foot=matrixFromRows(sample.bone[k]);
        if(!rigid(thigh)||!rigid(calf)||!rigid(foot))return false;
        V one=calf.p-thigh.p,two=foot.p-calf.p;
        if(std::abs(len(one)-src.thighLength[s])>2.f||std::abs(len(two)-src.calfLength[s])>2.f)return false;
        if(len(thigh.p-pelvis.p)>25.f)return false;
        a.thighDir[s]=dir(undo,unit(one));a.calfDir[s]=dir(undo,unit(two));
        M delta=mul(mul(undo,mul(foot,inv(src.footBind[s]))),src.frame);delta.p={};
        if(!rigid(delta))return false;
        a.ankleDelta[s]=delta;
        srcSize+=src.thighLength[s]+src.calfLength[s];
        dstSize+=len(dst.local[dst.calf[s]].p)+len(dst.local[dst.foot[s]].p);
    }
    const float dz=src.pelvisHeight-(pelvis.p.z-root.z);
    if(!std::isfinite(dz)||dz< -20||dz>40||srcSize<10)return false;
    a.pelvisDrop=std::clamp(dz*std::clamp(dstSize/srcSize,.65f,1.35f),-8.f,24.f);
    a.valid=true;out=a;return true;
}
}
