#pragma once
// Original, bounded studio parser for HEVR. No Source SDK code copied.
// Stable .8's vr_bm_hands.cpp documents the same on-disk fields.
#include "hevr_math.h"
#include "hevr_stains.h"
#include <cstring>
#include <map>
#include <tuple>
#include <limits>
#include <stdexcept>
#include <cstddef>
namespace hevr {
using Bytes=std::vector<uint8_t>;
struct Read {
    const Bytes& d;
    void require(size_t p,size_t n)const{if(p>d.size()||n>d.size()-p)throw std::runtime_error("truncated studio data");}
    template<class T>T get(size_t p)const{require(p,sizeof(T));T a{};std::memcpy(&a,d.data()+p,sizeof(T));return a;}
    size_t u(size_t p)const{int v=get<int32_t>(p);if(v<0)throw std::runtime_error("negative studio index");return size_t(v);}
    size_t count(size_t p,size_t limit)const{auto v=u(p);if(v>limit)throw std::runtime_error("studio count limit");return v;}
    size_t rel(size_t base,size_t p)const{auto a=u(p);require(base,a);return base+a;}
    std::string str(size_t p)const{require(p,1);std::string s;while(p<d.size()&&d[p]&&s.size()<512)s+=char(d[p++]);if(p>=d.size()||d[p])throw std::runtime_error("unterminated studio string");return s;}
};
// A render-only coverage and translation state. It is not read by pose().
struct CrouchVisual {
    bool active=false;
    float depth=0.f, backset=0.f, legs=1.f, torso=1.f;
    double time=0;
};
inline bool crouchVisualEligible(const Input& in){
    return in.valid&&in.baked&&in.tracking22&&in.grounded&&!in.ladder&&!in.swim&&
        in.eyeHeightValid&&finite(in.head)&&finite(in.root)&&
        std::isfinite(in.duckEye)&&in.duckEye>0.f&&std::isfinite(in.viewHeightOffset)&&
        std::isfinite(in.unitsPerCm)&&in.unitsPerCm>0.f&&std::isfinite(in.seconds)&&
        (in.motionState==0||(in.motionState>=5&&in.motionState<=12));
}
inline float visualDepthTarget(const Input& in){
    // Use observed Source duck-eye height (not the VR crouch trigger or
    // calibrated standing percentage). The view-height offset cancels
    // the same offset included in the world-space tracked eye.
    return sat(deepCrouchBelow(in)/(30.f*in.unitsPerCm));
}
inline CrouchVisual crouchCurve(float depth){
    depth=sat(depth);
    // Full rear travel takes 30 cm; leg fade completes at 26.67 cm.
    // 9/8 normalized fade progression, with smooth endpoints.
    return {true,depth,.25f*smooth(depth),1.f-smooth(depth*(9.f/8.f)),
        1.f-smooth(depth*2.5f),0};
}
inline void updateCrouchVisual(CrouchVisual& v,const Input& in,bool reset,const Input* raw=nullptr){
    if(!crouchVisualEligible(in)||!in.chestClearance){v={};return;}
    const float goal=visualDepthTarget(raw?*raw:in);
    const float dt=float(std::clamp(in.seconds-v.time,0.,.25));
    const float depth=reset||!v.active||in.seconds<v.time||in.seconds-v.time>.25?goal:
        v.depth+std::clamp(goal-v.depth,-dt/.20f,dt/.20f);
    v=crouchCurve(depth);v.time=in.seconds;
}
// A rigid, horizontal offset of the entire lower mesh batch. All skin
// influences receive the same translation, so bone lengths and Z are exact.
inline void shiftedLegPalette(const std::vector<VrHandMatrixRows3x4>& original,
        std::vector<VrHandMatrixRows3x4>& out,const Rig& r,const CrouchVisual& v,V forward,float scale){
    out=original;
    const float length=.5f*(len(r.local[r.calf[0]].p)+len(r.local[r.foot[0]].p)+
        len(r.local[r.calf[1]].p)+len(r.local[r.foot[1]].p));
    const V shift=unit(xy(forward),{1,0,0})*(-v.backset*length*scale);
    for(auto& row:out){row.v[3]+=shift.x;row.v[7]+=shift.y;}
}
enum class CrouchRegion { Torso, Legs, Arms };
struct Part { VrHandMeshAsset mesh;std::string material;bool chest=false,arm=false; Surface finish{}; CrouchRegion region=CrouchRegion::Torso; };
struct Body { std::vector<Part> parts; Rig rig;std::vector<std::string> dirs;std::string model;size_t multi=0; int checksum=0; };
inline bool hideBone(std::string n){n=lower(n);return n.find("head")!=std::string::npos||n.find("neck")!=std::string::npos||n.find("finger")!=std::string::npos||n.find("_hand")!=std::string::npos||n.find("wrist")!=std::string::npos||n.find("eye")!=std::string::npos||n.find("jaw")!=std::string::npos;}
inline bool armBone(std::string n){n=lower(n);return n.find("upperarm")!=std::string::npos||n.find("forearm")!=std::string::npos;}
inline bool chestBone(std::string n){n=lower(n);return n.find("spine")!=std::string::npos||n.find("clavicle")!=std::string::npos;}
// Separate the new deep-clearance region from the older chest-only mask.
// A sleeve-border triangle is retained with the arms; pelvis/thigh seams
// stay with the compressed legs. This is classification, not a new mesh.
inline CrouchRegion crouchRegion(const Rig& r,int a,int b,int c){
    int legs=0;
    for(int j:{a,b,c}){
        if(descendant(r,j,r.upper[0])||descendant(r,j,r.upper[1]))return CrouchRegion::Arms;
        if(j==r.pelvis||descendant(r,j,r.thigh[0])||descendant(r,j,r.thigh[1]))++legs;
    }
    return legs>=2?CrouchRegion::Legs:CrouchRegion::Torso;
}
inline float crouchOpacity(const CrouchVisual& v,CrouchRegion region){
    if(!v.active||region==CrouchRegion::Arms)return 1.f;
    return region==CrouchRegion::Legs?v.legs:v.torso;
}
inline bool weights(VrHandVertex& v,size_t n){
    float sum=0;for(int i=0;i<4;++i){if(!std::isfinite(v.weights[i])||v.weights[i]<0||v.joints[i]>=n)return false;sum+=v.weights[i];}
    if(sum<.001f||!std::isfinite(sum))return false;
    for(float& w:v.weights)w/=sum;
    return true;
}
inline bool parseStudio(const Bytes& mdl,const Bytes& vvd,const Bytes& vtx,Body& out,std::string& err){
    out={};try{
        Read m{mdl},v{vvd},x{vtx};
        if(m.get<uint32_t>(0)!=0x54534449||v.get<uint32_t>(0)!=0x56534449||v.get<int>(4)!=4||x.get<int>(0)!=7)throw std::runtime_error("unsupported studio headers");
        const int version=m.get<int>(4);
        if(version<48||version>49||m.get<int>(8)!=v.get<int>(8)||m.get<int>(8)!=x.get<int>(16))throw std::runtime_error("studio version/checksum mismatch");
        out.checksum=m.get<int>(8);
        VrHandMeshAsset skeleton;
        size_t nb=m.count(156,64),bi=m.u(160);
        if(!nb)throw std::runtime_error("no bones");
        m.require(bi,nb*216);
        for(size_t i=0;i<nb;++i){
            size_t o=bi+i*216;int p=m.get<int32_t>(o+4);
            if(p>=int(i)||p< -1)throw std::runtime_error("bad bone parent");
            std::string n=m.str(m.rel(o,o));if(n.empty())throw std::runtime_error("empty bone name");
            skeleton.jointNames.push_back(n);skeleton.jointParents.push_back(p);
            M a{{m.get<float>(o+96),m.get<float>(o+112),m.get<float>(o+128)},
                {m.get<float>(o+100),m.get<float>(o+116),m.get<float>(o+132)},
                {m.get<float>(o+104),m.get<float>(o+120),m.get<float>(o+136)},
                {m.get<float>(o+108),m.get<float>(o+124),m.get<float>(o+140)}};
            if(!rigid(a))throw std::runtime_error("invalid inverse bind");
            skeleton.inverseBindMatrices.push_back(writeM(a));skeleton.bindMatrices.push_back(writeM(inv(a)));
        }
        if(!makeRig(skeleton,out.rig))throw std::runtime_error("required ValveBiped bone chain absent");
        size_t nt=m.count(204,256),ti=m.u(208),nd=m.count(212,64),di=m.u(216);
        std::vector<std::string> names; m.require(ti,nt*64);m.require(di,nd*4);
        for(size_t i=0;i<nt;++i){size_t o=ti+i*64;names.push_back(lower(m.str(m.rel(o,o))));}
        for(size_t i=0;i<nd;++i)out.dirs.push_back(lower(m.str(m.u(di+4*i))));
        size_t ns=m.count(220,256),nf=m.count(224,128),skin=m.u(228);
        if(ns&&nf)m.require(skin,ns*nf*2);
        size_t n0=v.count(16,262144),fix=v.count(48,262144),fs=v.u(52),ds=v.u(56);
        if(!n0)throw std::runtime_error("no vertices");
        v.require(ds,n0*48);
        std::vector<size_t> order;
        if(fix){v.require(fs,fix*12);for(size_t i=0;i<fix;++i){size_t o=fs+i*12,from=v.u(o+4),num=v.count(o+8,n0);
            if(from>n0||num>n0-from||num>n0-order.size())throw std::runtime_error("invalid VVD fixup");
            for(size_t j=0;j<num;++j)order.push_back(from+j);
        }if(order.size()!=n0)throw std::runtime_error("VVD fixup count mismatch");}
        std::vector<VrHandVertex> verts(n0);std::vector<int> dominant(n0);std::vector<bool> hidden(n0);
        for(size_t i=0;i<n0;++i){
            size_t o=ds+48*(fix?order[i]:i);auto& a=verts[i];uint8_t nw=v.get<uint8_t>(o+15);if(nw<1||nw>3)throw std::runtime_error("invalid vertex influence count");
            for(int j=0;j<nw;++j){a.weights[j]=v.get<float>(o+j*4);a.joints[j]=v.get<uint8_t>(o+12+j);}
            if(!weights(a,nb))throw std::runtime_error("invalid vertex weights");
            int best=0;for(int j=1;j<nw;++j)if(a.weights[j]>a.weights[best])best=j;
            dominant[i]=a.joints[best];
            // Avoid slicing through the wrist by retaining mixed boundary verts
            // unless hand/head dominates. No bone removal; all weights kept.
            hidden[i]=hideBone(skeleton.jointNames[dominant[i]]);
            for(int j=0;j<3;++j){a.position[j]=v.get<float>(o+16+j*4);a.normal[j]=v.get<float>(o+28+j*4);}
            for(int j=0;j<2;++j)a.uv[j]=v.get<float>(o+40+j*4);
            if(!finite({a.position[0],a.position[1],a.position[2]})||!finite({a.normal[0],a.normal[1],a.normal[2]})||
                !std::isfinite(a.uv[0])||!std::isfinite(a.uv[1])||len({a.position[0],a.position[1],a.position[2]})>1000)throw std::runtime_error("invalid vertex coordinates");
        }
        // Per material and upper chest region. A triangle with any dominant
        // head/hand vertex is omitted; retained vertices preserve 3 influences.
        std::map<std::tuple<size_t,bool,bool,CrouchRegion>,size_t> batches;
        std::vector<std::map<size_t,uint16_t>> remaps;
        size_t tris=0; float sole=std::numeric_limits<float>::max();
        auto tri=[&](size_t mat,size_t a,size_t b,size_t c){
            if(a>=n0||b>=n0||c>=n0||mat>=names.size())throw std::runtime_error("triangle index out of bounds");
            if(a==b||b==c||a==c||hidden[a]||hidden[b]||hidden[c])return;
            bool chest=chestBone(skeleton.jointNames[dominant[a]])&&chestBone(skeleton.jointNames[dominant[b]])&&chestBone(skeleton.jointNames[dominant[c]]);
            bool arm=armBone(skeleton.jointNames[dominant[a]])&&armBone(skeleton.jointNames[dominant[b]])&&armBone(skeleton.jointNames[dominant[c]]);
            const CrouchRegion region=crouchRegion(out.rig,dominant[a],dominant[b],dominant[c]);
            auto key=std::make_tuple(mat,chest,arm,region);auto it=batches.find(key);
            if(it==batches.end()){
                if(out.parts.size()>=52) // the renderer's mesh slots (m_Meshes)
                    throw std::runtime_error("too many material batches");
                size_t id=out.parts.size();batches[key]=id;out.parts.push_back({skeleton,names[mat],chest,arm,{},region});remaps.emplace_back();it=batches.find(key);
            }
            size_t idx=it->second;auto& batch=out.parts[idx].mesh;auto& map=remaps[idx];
            for(size_t j:{a,b,c}){auto old=map.find(j);if(old==map.end()){
                if(batch.vertices.size()>=65535)throw std::runtime_error("16-bit mesh limit");
                uint16_t k=uint16_t(batch.vertices.size());map[j]=k;batch.vertices.push_back(verts[j]);
                int influences=0;for(float w:verts[j].weights)if(w>.001f)++influences;
                if(influences>1)++out.multi;
                sole=std::min(sole,verts[j].position[2]);batch.indices.push_back(k);
            }else batch.indices.push_back(old->second);}
            if(++tris>400000)throw std::runtime_error("triangle limit");
        };
        size_t bp=m.count(232,64),bpi=m.u(236),xbp=x.count(28,64),xbi=x.u(32);
        if(bp!=xbp)throw std::runtime_error("bodypart mismatch");
        m.require(bpi,bp*16);x.require(xbi,bp*8);
        for(size_t p=0;p<bp;++p){
            size_t mo=bpi+p*16,bo=xbi+p*8;
            size_t models=m.count(mo+4,64);if(models!=x.count(bo,64))throw std::runtime_error("model count mismatch");
            if(!models)continue;
            // Default bodygroup only (0); blank remains blank (longjump).
            size_t model=m.rel(mo,mo+12),xm=x.rel(bo,bo+4);
            m.require(model,148);x.require(xm,8);
            size_t nm=m.count(model+72,256),mi=m.rel(model,model+76),vidx=m.u(model+84);
            if(vidx%48)throw std::runtime_error("model vertex offset alignment");
            if(!nm)continue;
            if(!x.count(xm,8))throw std::runtime_error("no VTX lod");
            size_t lh=x.rel(xm,xm+4);if(nm!=x.count(lh,256))throw std::runtime_error("mesh count mismatch");
            size_t xmsh=x.rel(lh,lh+4);m.require(mi,nm*116);x.require(xmsh,nm*9);
            for(size_t k=0;k<nm;++k){
                size_t mm=mi+k*116,xx=xmsh+k*9,mat=m.u(mm),voff=vidx/48+m.u(mm+12);
                size_t meshVerts=m.count(mm+8,n0);
                if(ns&&nf){if(mat>=ns)throw std::runtime_error("skin reference out of bounds");mat=m.get<uint16_t>(skin+mat*2);}
                if(voff>n0||meshVerts>n0-voff)throw std::runtime_error("mesh vertex range invalid");
                size_t sg=x.count(xx,128),sgbase=x.rel(xx,xx+4);x.require(sgbase,sg*25);
                for(size_t g=0;g<sg;++g){
                    size_t o=sgbase+g*25,nv=x.count(o,65536),vi=x.rel(o,o+4),ni=x.count(o+8,1200000),ii=x.rel(o,o+12),strips=x.count(o+16,65536),si=x.rel(o,o+20);
                    x.require(vi,nv*9);x.require(ii,ni*2);x.require(si,strips*27);
                    std::vector<size_t> orig(nv);
                    for(size_t j=0;j<nv;++j){size_t id=x.get<uint16_t>(vi+j*9+4);if(id>=meshVerts)throw std::runtime_error("VTX orig mesh index out of range");orig[j]=voff+id;}
                    auto get=[&](size_t j){size_t a=x.get<uint16_t>(ii+j*2);if(a>=nv)throw std::runtime_error("strip vertex invalid");return orig[a];};
                    if(!strips&&ni)throw std::runtime_error("missing strip headers");
                    for(size_t j=0;j<strips;++j){size_t q=si+j*27,num=x.count(q,ni),start=x.u(q+4);if(start>ni||num>ni-start)throw std::runtime_error("strip range invalid");
                        uint8_t flag=x.get<uint8_t>(q+18);
                        if(flag&1){if(num%3)throw std::runtime_error("bad triangle list");for(size_t z=0;z<num;z+=3)tri(mat,get(start+z),get(start+z+1),get(start+z+2));}
                        else if(flag&2){for(size_t z=2;z<num;++z){size_t a=get(start+z-2),b=get(start+z-1),c=get(start+z);if(z&1)std::swap(a,b);tri(mat,a,b,c);}}
                        else throw std::runtime_error("unsupported strip flags");
                    }
                }
            }
        }
        if(out.parts.empty()||!out.multi||!std::isfinite(sole))throw std::runtime_error("no multi-weight body geometry");
        out.rig.sole=sole;return true;
    }catch(const std::exception& e){err=e.what();out={};return false;}
}
}
