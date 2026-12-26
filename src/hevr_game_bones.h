#pragma once
// The solved body as bones for the game's own draw of the suit model (DrawGameBody, hooks.cpp): the game gives it the
// materials, bump maps, reflections and light it gives the hands. It draws the whole model, so what the mod's own
// renderer leaves out (head, hands, hidden chest, deep crouch) is shrunk away here instead.
#include "hevr_studio.h"
namespace hevr {
// Not zero: a normal of length 0 turns into NaN in the shaders.
inline constexpr float kFolded=.01f;
// Per bone: the topmost bone of its hidden part (head with neck, hand with fingers), -1 = shown.
inline std::vector<int> foldRoots(const Body& b){
    std::vector<int> out(b.rig.parent.size(),-1);
    if(b.parts.empty())return out;
    const auto& names=b.parts[0].mesh.jointNames;
    for(size_t i=0;i<out.size()&&i<names.size();++i){
        const int p=b.rig.parent[i];
        out[i]=p>=0&&out[p]>=0?out[p]:hideBone(names[i])?int(i):-1;
    }
    return out;
}
inline CrouchRegion boneRegion(const Rig& r,int j){
    if(descendant(r,j,r.upper[0])||descendant(r,j,r.upper[1]))return CrouchRegion::Arms;
    if(j==r.pelvis||descendant(r,j,r.thigh[0])||descendant(r,j,r.thigh[1]))return CrouchRegion::Legs;
    return CrouchRegion::Torso;
}
inline V bonePoint(const VrHandMatrixRows3x4& a){return {a.v[3],a.v[7],a.v[11]};}
inline void shrinkBone(VrHandMatrixRows3x4& a,V about,float s){
    const V p=about+(bonePoint(a)-about)*s;
    for(float& x:a.v)x*=s;
    a.v[3]=p.x;a.v[7]=p.y;a.v[11]=p.z;
}
// palette: skin matrices (bind space to world). legs: the lower body's own while a deep crouch moves it back.
inline void gameBones(const Rig& r,const std::vector<int>& foldRoot,const std::vector<VrHandMatrixRows3x4>& palette,
        const std::vector<VrHandMatrixRows3x4>& legs,const CrouchVisual& v,bool hideChest,bool hideArms,
        std::vector<VrHandMatrixRows3x4>& out){
    const size_t n=r.bind.size();out.resize(n);
    const bool shifted=v.active&&v.backset>0.f&&legs.size()==n;
    for(size_t j=0;j<n;++j){
        const auto& s=(shifted&&boneRegion(r,int(j))==CrouchRegion::Legs?legs:palette)[j].v;
        const auto b=rows(r.bind[j]);
        for(int row=0;row<3;++row)for(int c=0;c<4;++c)
            out[j].v[row*4+c]=s[row*4]*b.v[c]+s[row*4+1]*b.v[4+c]+s[row*4+2]*b.v[8+c]+(c==3?s[row*4+3]:0.f);
    }
    const auto posed=out;
    const V hip=bonePoint(posed[r.pelvis]);
    const float torso=v.active?std::max(v.torso,kFolded):hideChest?kFolded:1.f;
    const float lower=v.active?std::max(v.legs,kFolded):1.f;
    for(size_t j=0;j<n;++j){
        const auto region=boneRegion(r,int(j));
        if(region==CrouchRegion::Arms&&hideArms){
            shrinkBone(out[j],bonePoint(posed[descendant(r,int(j),r.upper[0])?r.upper[0]:r.upper[1]]),kFolded);
            continue;
        }
        const int root=foldRoot.size()==n?foldRoot[j]:-1;
        if(root>=0)shrinkBone(out[j],bonePoint(posed[root]),kFolded);
        const float s=region==CrouchRegion::Torso?torso:region==CrouchRegion::Legs?lower:1.f;
        if(s<1.f)shrinkBone(out[j],hip,s);
    }
}
}
