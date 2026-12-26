#pragma once
// HEVR runtime locomotion. Reads only the player's installed MDL v48 bytes.
// Original implementation of the bounded format subset used by the local
// Dev Lab. No generated game animation data or file-based cache.
#include "hevr_studio.h"
#include "hevr_bank.h"
namespace hevr {
namespace stockmotion {
struct Q {float x=0,y=0,z=0,w=1;};
inline Q norm(Q q){
    float n=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z+q.w*q.w);
    if(!(n>.001f&&n<2.f))throw std::runtime_error("invalid stock quaternion");
    return {q.x/n,q.y/n,q.z/n,q.w/n};
}
inline Q product(Q a,Q b){
    return {a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y,
        a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x,
        a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w,
        a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z};
}
inline Q mix(Q a,Q b,float t){
    if(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w<0)b={-b.x,-b.y,-b.z,-b.w};
    return norm({a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t,a.z+(b.z-a.z)*t,a.w+(b.w-a.w)*t});
}
inline Q euler(V v){
    Q x{std::sin(v.x*.5f),0,0,std::cos(v.x*.5f)};
    Q y{0,std::sin(v.y*.5f),0,std::cos(v.y*.5f)};
    Q z{0,0,std::sin(v.z*.5f),std::cos(v.z*.5f)};
    return norm(product(product(z,y),x));
}
inline M matrix(Q q,V p={}){
    q=norm(q);float x=q.x,y=q.y,z=q.z,w=q.w;
    return {{1-2*(y*y+z*z),2*(x*y+w*z),2*(x*z-w*y)},
        {2*(x*y-w*z),1-2*(x*x+z*z),2*(y*z+w*x)},
        {2*(x*z+w*y),2*(y*z-w*x),1-2*(x*x+y*y)},p};
}
inline M rotation(V axis,float radians){
    axis=unit(axis);float s=std::sin(radians),c=std::cos(radians);
    return {rotate({1,0,0},axis,s,c),rotate({0,1,0},axis,s,c),rotate({0,0,1},axis,s,c),{}};
}
inline V vec(Read r,size_t p){
    V v{r.get<float>(p),r.get<float>(p+4),r.get<float>(p+8)};
    if(!finite(v))throw std::runtime_error("nonfinite animation vector");
    return v;
}
inline float half(uint16_t h){
    int exp=(h>>10)&31; unsigned mant=h&1023;
    if(exp==31)throw std::runtime_error("nonfinite half");
    return (h&32768?-1.f:1.f)*std::ldexp(exp?1.f+float(mant)/1024.f:float(mant)/1024.f,exp?exp-15:-14);
}
struct Local {V p;Q q;};
struct Bone {std::string name;int parent;Local rest;V rot,ps,rs;};
struct Anim {size_t at;std::string name;float fps;int flags,frames;};
struct Seq {std::string name;int flags,nx,ny,layers;std::vector<int> anims;};
class Catalog {
    Read r_;
    int value(size_t p,int frame)const{
        for(int iter=0;iter<10000;++iter){
            int valid=r_.get<uint8_t>(p),total=r_.get<uint8_t>(p+1);
            if(!valid||valid>total)throw std::runtime_error("invalid animation run");
            r_.require(p+2,size_t(valid)*2);
            if(frame<total)return r_.get<int16_t>(p+2*std::min(frame+1,valid));
            frame-=total;p+=2+size_t(valid)*2;
        }
        throw std::runtime_error("animation run limit");
    }
    V channels(size_t p,int frame,V scale,V base)const{
        r_.require(p,6);
        float out[3]{base.x,base.y,base.z},sc[3]{scale.x,scale.y,scale.z};
        for(int k=0;k<3;++k){int off=r_.get<int16_t>(p+2*k);
            if(off<0)throw std::runtime_error("negative animation channel");
            if(off)out[k]+=value(p+size_t(off),frame)*sc[k];}
        V v{out[0],out[1],out[2]};if(!finite(v))throw std::runtime_error("invalid animation channel");
        return v;
    }
public:
    std::vector<Bone> bones;
    std::vector<Anim> anims;
    std::vector<Seq> seqs;
    explicit Catalog(const Bytes& data):r_{data}{
        if(r_.get<uint32_t>(0)!=0x54534449||r_.get<int>(4)!=48||r_.u(76)!=data.size())
            throw std::runtime_error("unsupported motion MDL");
        size_t n=r_.count(156,128),p=r_.u(160);r_.require(p,n*216);
        for(size_t j=0;j<n;++j){
            size_t o=p+j*216;int parent=r_.get<int>(o+4);
            if(parent>=int(j)||parent< -1)throw std::runtime_error("invalid motion hierarchy");
            auto name=lower(r_.str(r_.rel(o,o)));
            for(const auto& bone:bones)if(bone.name==name)throw std::runtime_error("duplicate motion bone");
            bones.push_back({name,parent,{vec(r_,o+32),norm({r_.get<float>(o+44),r_.get<float>(o+48),r_.get<float>(o+52),r_.get<float>(o+56)})},vec(r_,o+60),vec(r_,o+72),vec(r_,o+84)});
        }
        n=r_.count(180,10000);p=r_.u(184);r_.require(p,n*100);
        for(size_t j=0;j<n;++j){size_t o=p+j*100;
            anims.push_back({o,lower(r_.str(r_.rel(o,o+4))),r_.get<float>(o+8),r_.get<int>(o+12),r_.get<int>(o+16)});
        }
        n=r_.count(188,10000);p=r_.u(192);r_.require(p,n*212);
        for(size_t j=0;j<n;++j){size_t o=p+j*212;
            Seq s{lower(r_.str(r_.rel(o,o+4))),r_.get<int>(o+12),int(r_.count(o+68,64)),int(r_.count(o+72,64)),r_.get<int>(o+148),{}};
            size_t count=size_t(s.nx)*s.ny,a=r_.rel(o,o+60);
            if(!count)throw std::runtime_error("empty animation grid");
            r_.require(a,count*2);
            for(size_t k=0;k<count;++k){int id=r_.get<int16_t>(a+k*2);if(id<0||size_t(id)>=anims.size())throw std::runtime_error("invalid animation grid");s.anims.push_back(id);}
            seqs.push_back(std::move(s));
        }
    }
    int boneIndex(const std::string& n)const{for(size_t i=0;i<bones.size();++i)if(bones[i].name==n)return int(i);return -1;}
    const Seq& sequence(const std::string& n)const{
        for(const auto& s:seqs)if(s.name==n)return s;
        throw std::runtime_error("missing stock sequence: "+n);
    }
    std::vector<Local> frame(int id,int frame)const{
        const auto& a=anims.at(size_t(id));size_t o=a.at;
        if((a.flags&4)||a.frames<1||a.frames>10000||frame<0||frame>=a.frames||!(a.fps>0&&a.fps<=1000))
            throw std::runtime_error("unsupported stock clip");
        int block=r_.get<int>(o+52),index=r_.get<int>(o+56),sf=r_.get<int>(o+84);
        if(sf<0||sf>10000)throw std::runtime_error("invalid animation section");
        if(sf>0){int sec=frame/sf;int local=frame%sf;
            if(a.frames>sf&&frame==a.frames-1){sec=a.frames/sf+1;local=0;}
            size_t table=r_.rel(o,o+80);if(table==o)throw std::runtime_error("missing section table");
            size_t entry=table+size_t(sec)*8;block=r_.get<int>(entry);index=r_.get<int>(entry+4);frame=local;}
        if(block||index<0)throw std::runtime_error("external/invalid animation block");
        std::vector<Local> out;for(const auto& b:bones)out.push_back(b.rest);
        if(index==0)return out;
        size_t p=o+size_t(index);std::vector<bool> seen(bones.size());
        for(size_t count=0;count<=bones.size();++count){
            unsigned bone=r_.get<uint8_t>(p),flags=r_.get<uint8_t>(p+1);int next=r_.get<int16_t>(p+2);
            if(bone==255)return out;
            if(bone>=bones.size()||seen[bone]||(flags&~63u)||(flags&16)||
               (int(bool(flags&2))+int(bool(flags&8))+int(bool(flags&32))>1)||((flags&1)&&(flags&4)))
                throw std::runtime_error("unsupported stock bone channel");
            seen[bone]=true;size_t q=p+4;const auto& b=bones[bone];auto v=b.rest;
            if(flags&2){
                float x=(int(r_.get<uint16_t>(q))-32768)/32768.f,y=(int(r_.get<uint16_t>(q+2))-32768)/32768.f;
                unsigned zbits=r_.get<uint16_t>(q+4);float z=(int(zbits&32767)-16384)/16384.f;
                v.q=norm({x,y,z,std::sqrt(std::max(0.f,1-x*x-y*y-z*z))*(zbits&32768?-1.f:1.f)});q+=6;
            }else if(flags&32){
                uint64_t bits=r_.get<uint64_t>(q);auto component=[&](int shift){return (int((bits>>shift)&0x1fffff)-1048576)/1048576.5f;};
                float x=component(0),y=component(21),z=component(42);
                v.q=norm({x,y,z,std::sqrt(std::max(0.f,1-x*x-y*y-z*z))*(bits>>63?-1.f:1.f)});q+=8;
            }else if(flags&8){v.q=euler(channels(q,frame,b.rs,b.rot));q+=6;}
            if(flags&1){v.p={half(r_.get<uint16_t>(q)),half(r_.get<uint16_t>(q+2)),half(r_.get<uint16_t>(q+4))};}
            else if(flags&4)v.p=channels(q,frame,b.ps,b.rest.p);
            if(!finite(v.p)||len(v.p)>2000)throw std::runtime_error("invalid stock position");
            out[bone]=v;
            if(!next)return out;
            if(next<4)throw std::runtime_error("invalid animation link");
            p+=size_t(next);
        }
        throw std::runtime_error("animation bone chain limit");
    }
    std::vector<Local> clip(int id,float phase)const{
        const auto& a=anims.at(size_t(id)); if(a.frames<1||a.frames>10000)throw std::runtime_error("invalid clip frames");
        float f=sat(phase)*(a.frames-1);int lo=int(f);auto out=frame(id,lo);
        if(lo==a.frames-1||f==lo)return out;
        auto hi=frame(id,lo+1);float t=f-lo;
        for(size_t i=0;i<out.size();++i){out[i].p=out[i].p+(hi[i].p-out[i].p)*t;out[i].q=mix(out[i].q,hi[i].q,t);}
        return out;
    }
    float duration(int id)const{const auto& a=anims.at(size_t(id));if(!(a.fps>0&&a.fps<=1000))throw std::runtime_error("invalid clip rate");return std::max(1,a.frames-1)/a.fps;}
    V displacement(int id)const{
        const auto& a=anims.at(size_t(id));size_t n=r_.count(a.at+20,1024),p=r_.rel(a.at,a.at+24);
        if(!n)return {};
        r_.require(p,n*44);
        return vec(r_,p+(n-1)*44+32);
    }
    int directional(const Seq& seq,V target)const{
        if((seq.flags&4)||seq.layers||seq.nx<2||seq.ny<2)throw std::runtime_error("invalid stock directional sequence");
        float best=.85f;int chosen=-1;
        for(int id:seq.anims){V d=xy(displacement(id));if(len(d)<1)continue;float score=dot(unit(d),target);
            if(score>best){best=score;chosen=id;}}
        if(chosen<0)throw std::runtime_error("stock directional cell missing");
        return chosen;
    }
};
inline std::vector<M> world(const Rig& r,const std::vector<M>& local){
    std::vector<M> out;out.reserve(local.size());
    for(size_t i=0;i<local.size();++i)out.push_back(r.parent[i]<0?local[i]:mul(out[r.parent[i]],local[i]));
    return out;
}
inline void setRotation(const Rig& r,std::vector<M>& w,int i,M rot){
    M delta=mul(rot,inv(w[i])); // rotate descendants around the joint
    delta.p=w[i].p-dir(delta,w[i].p);
    for(size_t j=size_t(i)+1;j<w.size();++j)if(descendant(r,int(j),i))w[j]=mul(delta,w[j]);
    rot.p=w[i].p;w[i]=rot;
}
inline void setChain(const Rig& r,std::vector<M>& w,int s,V goal,M ankle){
    int a=r.thigh[s],b=r.calf[s],c=r.foot[s];
    auto sol=solve(w[a].p,goal,len(r.local[b].p),len(r.local[c].p),w[b].p-w[a].p);
    if(!sol.valid)throw std::runtime_error("stock leg correction invalid");
    setRotation(r,w,a,aim(w[a],w[b].p-w[a].p,sol.knee-w[a].p));
    setRotation(r,w,b,aim(w[b],w[c].p-w[b].p,sol.end-w[b].p));
    setRotation(r,w,c,ankle);
}
// Joint-local sole support: use weighted mesh samples around each foot when
// available; MDL-only diagnostic tests intentionally use the geometric proxy.
struct Support {std::array<std::vector<V>,2> local;};
inline Support supports(const Body& body){
    Support s;const auto& r=body.rig;
    for(int k=0;k<2;++k){
        int foot=r.foot[k];float low=r.sole;
        for(const auto& part:body.parts)for(const auto& v:part.mesh.vertices){
            V p{v.position[0],v.position[1],v.position[2]};if(p.z>low+1.5f)continue;
            float weight=0;
            for(int j=0;j<4;++j)if(v.weights[j]>0&&descendant(r,v.joints[j],foot))weight+=v.weights[j];
            if(weight>.75f)s.local[k].push_back(point(r.inverse[foot],p));
        }
        if(s.local[k].empty()){
            for(float f:{-2.4f,5.f})s.local[k].push_back(dir(r.inverse[foot],r.modelFrame.x*f+V{0,0,r.sole-r.bind[foot].p.z}));
        }
    }
    return s;
}
inline float ground(const Rig& r,const Support& s,const std::vector<M>& w){
    float z=1e6f;for(int k=0;k<2;++k)for(V p:s.local[k])z=std::min(z,point(w[r.foot[k]],p).z);
    return z;
}
inline void shift(std::vector<M>& w,float dz){for(auto& b:w)b.p.z+=dz;}
inline Bank::Frame pack(const Rig& r,const Support& s,std::vector<M> w,int id){
    bool air=id==2||id==3||id>=18;
    // Keep stock foot sagittal pitch but remove unstable yaw/roll.
    if(id<18)for(int side=0;side<2;++side){
        int c=r.foot[side];M delta=mul(w[c],inv(r.bind[c]));
        V f=r.modelFrame.x,live=dir(delta,f);
        float pitch=std::atan2(live.z,std::max(.15f,len(xy(live))));
        float lift=w[c].p.z-std::min(w[r.foot[0]].p.z,w[r.foot[1]].p.z);
        float lim=(8+24*(air?1.f:(id==0||id==1||id==17)?0.f:smooth(lift/5)))*.01745329252f;
        pitch=std::clamp(pitch,-lim,lim);
        M ankle=mul(rotation(cross(f,V{0,0,1}),pitch),r.bind[c]);ankle.p=w[c].p;
        setRotation(r,w,c,ankle);
    }
    if(id==1||(id>=13&&id<=16)){
        // Dev Lab lower-body hull fit: target pelvis 47% of the 36 HU
        // crouched hull, retaining the source sagittal motion.
        const auto base=w; V f=r.modelFrame.x,axis=cross(V{0,0,1},f);
        auto candidate=[&](float extra){
            auto a=base;
            for(int k=0;k<2;++k){
                int t=r.thigh[k],b=r.calf[k],c=r.foot[k];
                auto angle=[&](V v){return std::atan2(dot(v,f),-v.z)*57.2957795f;};
                float u=angle(base[b].p-base[t].p),l=angle(base[c].p-base[b].p);
                setRotation(r,a,t,mul(rotation(axis,-std::clamp(85-u,0.f,extra)*.01745329252f),base[t]));
                setRotation(r,a,b,mul(rotation(axis,std::clamp(85+l,0.f,extra)*.01745329252f),base[b]));
                setRotation(r,a,c,base[c]);
            }
            return a;
        };
        auto height=[&](const std::vector<M>& a){return a[r.pelvis].p.z-ground(r,s,a);};
        constexpr float target=36*.47f;
        if(height(w)>target+.4f){
            float lo=0,hi=48,best=std::abs(height(w)-target);
            for(int n=0;n<9;++n){float x=(lo+hi)*.5f;auto a=candidate(x);float h=height(a);
                if(h>target)lo=x;else hi=x;
                if(std::abs(h-target)<best){best=std::abs(h-target);w=std::move(a);}
            }
        }
    }
    if(!air)shift(w,r.sole-ground(r,s,w));
    if(id>=5&&id<=8){
        // Fixed local hip height, retain animated ankle positions.
        float dz=std::clamp((r.bind[r.pelvis].p.z-2.5f-w[r.pelvis].p.z)*.9f,-8.f,8.f);
        V goals[2]{w[r.foot[0]].p,w[r.foot[1]].p};M ankles[2]{w[r.foot[0]],w[r.foot[1]]};
        for(int k=0;k<2;++k){V d=goals[k]-w[r.thigh[k]].p;float reach=len(r.local[r.calf[k]].p)+len(r.local[r.foot[k]].p)-.002f;
            dz=std::min(dz,d.z+std::sqrt(std::max(0.f,reach*reach-dot(xy(d),xy(d)))));}
        shift(w,dz);for(int k=0;k<2;++k)setChain(r,w,k,goals[k],ankles[k]);
        shift(w,r.sole-ground(r,s,w));
    }
    if(id==0||id==17){
        V goals[2];M ankles[2];float rise=0;
        for(int k=0;k<2;++k){
            int c=r.foot[k];V f=r.modelFrame.x,heel{},toe{};float lo=1e6f,hi=-1e6f;
            for(V p:s.local[k]){V wp=point(w[c],p);float d=dot(wp,f);
                if(d<lo){lo=d;heel=wp;}if(d>hi){hi=d;toe=wp;}}
            V d=toe-heel;float correction=-std::atan2(d.z,std::max(.001f,dot(d,f)))-(id==17?30*.01745329252f:0);
            M rot=rotation(cross(f,V{0,0,1}),correction);
            V pivot=id==17?toe:(heel+toe)*.5f;
            ankles[k]=mul(rot,w[c]);goals[k]=pivot+dir(rot,w[c].p-pivot);ankles[k].p=goals[k];
            float low=1e6f;for(V p:s.local[k])low=std::min(low,point(ankles[k],p).z);
            goals[k].z+=r.sole-low;
            rise+=(goals[k].z-w[c].p.z)*.5f;
        }
        rise=id==17?std::clamp(rise,0.f,5.f):0.f;
        for(int k=0;k<2;++k){V d=goals[k]-w[r.thigh[k]].p;float reach=len(r.local[r.calf[k]].p)+len(r.local[r.foot[k]].p)-.002f;
            rise=std::min(rise,d.z+std::sqrt(std::max(0.f,reach*reach-dot(xy(d),xy(d)))));}
        shift(w,rise);for(int k=0;k<2;++k)setChain(r,w,k,goals[k],ankles[k]);
        shift(w,r.sole-ground(r,s,w));
    }
    Bank::Frame frame{};frame[0]=air?0.f:r.bind[r.pelvis].p.z-w[r.pelvis].p.z;
    M coords=inv(r.modelFrame);auto put=[&](int j,V v){v=dir(coords,v);frame[j]=v.x;frame[j+1]=v.y;frame[j+2]=v.z;};
    for(int k=0;k<2;++k){int a=r.thigh[k],b=r.calf[k],c=r.foot[k],j=1+12*k;
        M delta=mul(w[c],inv(r.bind[c]));put(j,unit(w[b].p-w[a].p));put(j+3,unit(w[c].p-w[b].p));
        put(j+6,dir(delta,r.modelFrame.x));put(j+9,dir(delta,r.modelFrame.y));}
    AnimatedLegs legs;if(!Bank::decode(frame,legs))throw std::runtime_error("stock motion outside validated bounds");
    return frame;
}
inline bool build(const Bytes& bytes,const Body& body,Bank& dst,std::string& error){
    dst={};
    try{
        Catalog cat(bytes);const Rig& r=body.rig;
        if(body.parts.empty())throw std::runtime_error("missing target rig names");
        const auto& names=body.parts[0].mesh.jointNames;
        if(names.size()!=r.bind.size())throw std::runtime_error("target name count mismatch");
        std::vector<int> mapping;for(const auto& n:names)mapping.push_back(cat.boneIndex(lower(n)));
        for(int k=0;k<2;++k)for(int j:{r.thigh[k],r.calf[k],r.foot[k]}){
            int src=mapping.at(j),parent=r.parent[j];
            if(src<0||parent<0||cat.bones[src].parent!=mapping[parent])throw std::runtime_error("incompatible target leg hierarchy");
        }
        if(mapping.at(r.pelvis)<0)throw std::runtime_error("missing stock pelvis");
        auto support=supports(body);
        auto single=[&](const char* name){const auto& s=cat.sequence(name);if((s.flags&4)||s.layers||s.anims.size()!=1)throw std::runtime_error("not a base sequence");return s.anims[0];};
        int idle=single("idle_noweapon"),crouch=single("cidle_noweapon"),jump=single("jump_start_noweapon"),air=single("jump_float_noweapon");
        auto idlePose=cat.clip(idle,0);
        const auto& run=cat.sequence("run_noweapon");const auto& duck=cat.sequence("cwalk_noweapon");
        const auto& land=cat.sequence("jump_land_noweapon");
        // Supplied landing is STUDIO_DELTA. Use a labelled air->crouch->idle
        // recovery rather than misinterpreting a corrective layer as base.
        if(!(land.flags&4))throw std::runtime_error("landing semantics changed; inspect sequence");
        Bank next;next.recovery=true;next.clips.resize(18);
        auto decodeClip=[&](int id,int swimAnim){
            const bool swimming=id>=18;
            int a=id==0||id==17?idle:id==1?crouch:id==2?jump:id==3?air:idle;
            bool gait=id>=5&&id<17,walk=id>=5&&id<=8;
            if(gait){V directions[4]{{1,0,0},{-1,0,0},{0,1,0},{0,-1,0}};
                a=cat.directional(id>=13?duck:run,directions[(id-5)%4]);}
            if(swimming)a=swimAnim;
            auto& clip=next.clips[id];
            // R3.1.1 gait timing is a tuning contract, not the MDL root travel.
            // Retain cycle time and effective contact distance rather than
            // using the substantially larger authored root displacement.
            constexpr float stride[12]{27.88f,24.35f,9.32f,9.78f,78.36f,102.23f,4.55f,7.90f,39.08f,32.57f,39.08f,10.22f};
            clip.duration=id==4?.40f:walk?1.25f:cat.duration(a);
            clip.stride=gait?stride[id-5]:0;
            for(int key=0;key<=32;++key){
                float phase=key/32.f;auto sample=cat.clip(a,phase);
                auto sourceWorld=[&](const std::vector<Local>& pose){
                    std::vector<M> w;w.reserve(pose.size());
                    for(size_t i=0;i<pose.size();++i){M m=matrix(pose[i].q,pose[i].p);
                        int parent=cat.bones[i].parent;w.push_back(parent<0?m:mul(w[parent],m));}
                    return w;
                };
                std::vector<Local> neutral;for(const auto& bone:cat.bones)neutral.push_back(bone.rest);
                if(walk)for(size_t i=0;i<sample.size();++i)sample[i].q=mix(idlePose[i].q,sample[i].q,.70f);
                if(id==4)sample=idlePose;
                auto base=sourceWorld(neutral),motion=sourceWorld(sample);
                auto heading=[&](const std::vector<M>& w){
                    V left=unit(xy(w[mapping[r.thigh[0]]].p-w[mapping[r.thigh[1]]].p),r.modelFrame.y);
                    return M{cross(left,V{0,0,1}),left,{0,0,1},{}};
                };
                M bindAlign=mul(r.modelFrame,inv(heading(base))),poseAlign=mul(r.modelFrame,inv(heading(motion)));
                if(swimming){
                    const int pelvis=mapping[r.pelvis];
                    poseAlign=mul(bindAlign,mul(base[pelvis],inv(motion[pelvis])));
                }
                auto w=r.bind;
                for(int side=0;side<2;++side)for(int j:{r.thigh[side],r.calf[side],r.foot[side]}){
                    int src=mapping[j];M delta=mul(mul(poseAlign,motion[src]),mul(inv(base[src]),inv(bindAlign)));
                    setRotation(r,w,j,mul(delta,r.bind[j]));
                }
                if(swimming){
                    clip.keys[key]=pack(r,support,std::move(w),id);
                    continue;
                }
                // Clamp cross-body swing without changing segment lengths.
                for(int side=0;side<2;++side)for(int k=0;k<2;++k){
                    int j=k?r.calf[side]:r.thigh[side],child=k?r.foot[side]:r.calf[side];
                    V v=unit(w[child].p-w[j].p),axis=r.modelFrame.y;
                    float lat=dot(v,axis),lim=k?.23f:.20f,c=std::clamp(lat,-lim,lim);
                    V sag=v-axis*lat;
                    if(std::abs(lat)>lim&&len(sag)>.01f)setRotation(r,w,j,aim(w[j],v,unit(sag)*std::sqrt(1-c*c)+axis*c));
                }
                if(id==4){ // Original HEVR procedural impact envelope; no additive layer.
                    float k=phase<.24f?smooth(phase/.24f):1-smooth((phase-.24f)/.76f);
                    V axis=cross(V{0,0,1},r.modelFrame.x);auto basePose=w;
                    for(int side=0;side<2;++side){
                        int a=r.thigh[side],b=r.calf[side],c=r.foot[side];
                        setRotation(r,w,a,mul(rotation(axis,-28*.01745329252f*k),basePose[a]));
                        setRotation(r,w,b,mul(rotation(axis,32*.01745329252f*k),basePose[b]));
                        setRotation(r,w,c,basePose[c]);
                    }
                }
                if(id==2||id==3){float k=id==2?smooth(phase*3):1.f;V axis=cross(V{0,0,1},r.modelFrame.x);
                    for(int s=0;s<2;++s){M foot=w[r.foot[s]];
                        setRotation(r,w,r.thigh[s],mul(rotation(axis,-25.f*.01745329252f*k),w[r.thigh[s]]));
                        setRotation(r,w,r.calf[s],mul(rotation(axis,35.f*.01745329252f*k),w[r.calf[s]]));
                        setRotation(r,w,r.foot[s],foot);}
                }
                clip.keys[key]=pack(r,support,std::move(w),id);
            }
        };
        for(int id=0;id<18;++id)decodeClip(id,-1);
        // Keep land motion available if the optional water sequences differ.
        try{
            const Seq& grid=cat.sequence("swim_noweapon");
            if(grid.nx!=3||grid.ny!=3||grid.layers||(grid.flags&4))throw std::runtime_error("swim grid");
            next.clips.resize(28);
            decodeClip(18,single("swimidle_noweapon"));
            const char* names9[]={"a_swimnw","a_swimn","a_swimne","a_swimw","a_swimcenter","a_swime","a_swimsw","a_swims","a_swimse"};
            for(int j=0;j<9;++j){
                int a=-1;
                for(int i:grid.anims)if(lower(cat.anims.at(i).name)==names9[j])a=i;
                if(a<0)throw std::runtime_error("swim cell");
                decodeClip(19+j,a);
            }
        }catch(const std::exception& ex){
            next.clips.resize(18);
            error=std::string("procedural swim fallback: ")+ex.what();
        }
        dst=std::move(next);return true;
    }catch(const std::exception& e){error=e.what();return false;}
}
} // namespace stockmotion
} // namespace hevr
