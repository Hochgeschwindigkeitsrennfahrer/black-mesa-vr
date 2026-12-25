#pragma once
#include "hevr_math.h"
#include <fstream>
#include <sstream>
namespace hevr {
// Per-rig cache baked locally by Dev Lab. Column vectors in Forward/Left/Up.
struct Bank {
    using Frame=std::array<float,25>;
    struct Clip { float duration=0,stride=0; Frame keys[33]{}; };
    std::vector<Clip> clips;
    bool recovery=false;
    static bool decode(const Frame& f,AnimatedLegs& a){
        for(float x:f)if(!std::isfinite(x)||std::abs(x)>40)return false;
        if(f[0]<-12||f[0]>32)return false;
        a.pelvisDrop=f[0];
        auto v=[&](int k){return V{f[k],f[k+1],f[k+2]};};
        for(int i=0;i<2;i++){
            int k=1+12*i;
            V t=v(k),c=v(k+3),x=v(k+6),y=v(k+9);
            if(len(t)<.3f||len(c)<.3f||len(x)<.3f||len(cross(x,y))<.2f)return false;
            a.thighDir[i]=unit(t);a.calfDir[i]=unit(c);
            V z=unit(cross(x,y));a.ankleDelta[i]={unit(x),cross(z,unit(x)),z,{}};
        }
        a.valid=true;return true;
    }
    bool load(std::istream& s,int model){
        clips.clear();float h[3]{};
        if(!s.read(reinterpret_cast<char*>(h),sizeof h)||h[0]!=8702||h[1]!=model||(h[2]!=0&&h[2]!=1))return false;
        std::vector<Clip> tmp(18);
        static_assert(sizeof(Clip)==(2+33*25)*4);
        for(auto& c:tmp){
            if(!s.read(reinterpret_cast<char*>(&c),sizeof c)||!(c.duration>=.05f&&c.duration<=120&&c.stride>=0&&c.stride<=500))return false;
            for(auto& f:c.keys){AnimatedLegs a;if(!decode(f,a))return false;}
        }
        if(s.peek()!=EOF)return false;
        recovery=h[2]!=0;clips.swap(tmp);return true;
    }
    static constexpr std::streamoff segmentBytes=14889*4;
    bool loadModel(std::istream& s,int model){
        clips.clear();recovery=false;
        if(model<0||model>2)return false;
        s.seekg(0,std::ios::end);
        if(s.tellg()!=3*segmentBytes)return false;
        s.seekg(segmentBytes*model,std::ios::beg);
        std::string bytes(static_cast<size_t>(segmentBytes),0);
        if(!s.read(bytes.data(),static_cast<std::streamsize>(bytes.size())))return false;
        std::istringstream part(bytes,std::ios::binary|std::ios::in);
        return load(part,model);
    }
    struct Clock {
        int id=-1;double time=0;float toe=0,phase=0,age=0;bool grounded=false;
        Frame last{},from{}; V root{};
    };
    bool sample(const Input& in,Clock& q,AnimatedLegs& out)const{
        if(clips.empty()||in.ladder||!in.valid||!finite(in.velocity)||!finite(in.forward)||!std::isfinite(in.seconds)){q={};return false;}
        bool reset=q.id<0||in.seconds<q.time||in.seconds-q.time>.25||len(in.root-q.root)>48;
        float dt=reset?0:float(in.seconds-q.time),speed=len(xy(in.velocity));
        V fw=unit(xy(in.forward));float f=dot(fw,in.velocity),l=dot(cross({0,0,1},fw),in.velocity);
        // Keep the previous sector inside a narrow diagonal dead band.
        bool longitudinal=std::abs(f)>=std::abs(l);
        if(!reset&&q.id>=5&&std::abs(std::abs(f)-std::abs(l))<speed*.12f)
            longitudinal=(q.id-5)%4<2;
        int d=longitudinal?(f>=0?0:1):(l>=0?2:3);
        // 0 idle, 1 crouch, 2 jump, 3 air, 4 land, 5..16 four directions per gait.
        int id=in.crouch?1:0;
        if(!in.grounded)id=in.velocity.z>10?2:3;
        else if((!in.crouch||in.motion22)&&!reset&&(!q.grounded||(q.id==4&&q.phase<1)))id=4;
        else if(speed>(q.id>=5?3:7))id=5+d+4*(in.crouch?2:speed>(q.id>=9&&q.id<13?155:175)?1:0);
        bool changed=reset||q.id!=id;
        if(changed){
            if(reset||id<5||q.id<5)q.phase=0;
            q.from=q.last;q.age=reset?1.f:0.f;
        }
        const Clip& c=clips[id];q.age+=dt;
        float rate=id>=5?std::min(speed/std::max(c.stride,1.f),1.3f/c.duration):1.f/c.duration;
        // Freeze the idle breathing cycle, while retaining the approved toe
        // blend. A landing clip runs once; forward/run cadence is unchanged.
        if(in.motion22&&id==0)q.phase=0;
        else q.phase+=dt*rate;
        if(id>=2&&id<=4)q.phase=sat(q.phase);else q.phase-=std::floor(q.phase);
        float at=q.phase*32;int i=std::min(31,int(at));float k=smooth(q.age/(in.motion22?(id==4?.085f:.10f):(id==4?.055f:.13f)));
        float target=id==0&&std::isfinite(in.rise)?smooth((in.rise-.5f)/4.5f):0;
        q.toe=reset?target:q.toe+std::clamp(target-q.toe,-dt*7,dt*7);
        Frame r{};
        for(int j=0;j<25;j++){
            float v=c.keys[i][j]+(at-i)*(c.keys[i+1][j]-c.keys[i][j]);
            if(id==0){
                const auto& toe=clips[17].keys;
                v+=q.toe*(toe[i][j]+(at-i)*(toe[i+1][j]-toe[i][j])-v);
            }
            r[j]=q.from[j]+k*(v-q.from[j]);
        }
        AnimatedLegs a;
        if(!decode(r,a)){
            // Avoid an abrupt return to the legacy solver on opposing directions.
            if(!decode(c.keys[i],a)){q={};return false;}
            r=c.keys[i];
        }
        q.id=id;q.time=in.seconds;q.grounded=in.grounded;q.root=in.root;q.last=r;out=a;return true;
    }
};
}
