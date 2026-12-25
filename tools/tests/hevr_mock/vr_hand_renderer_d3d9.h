#pragma once
#include "vr_hand_types.h"
#include "vector.h"
#include <vector>
#include <string>
struct IDirect3DDevice9{};
enum class VrHandDrawPass { WorldDepth };
struct MockDraw {std::string source;std::vector<VrHandMatrixRows3x4> palette;};
inline std::vector<MockDraw> mockDraws;
inline bool failUpload=false,failDraw=false;
inline unsigned uploads=0,deviceLosses=0;
class VrHandRendererD3D9 {
public:
    bool EnsureHandMesh(IDirect3DDevice9*,int,const VrHandMeshAsset& a,std::string& err){
        if(failUpload){err="injected upload failure";return false;}++uploads;return a.IsValid()&&!a.baseColorTextureBytes.empty();
    }
    bool Draw(IDirect3DDevice9*,int,const VrHandMeshAsset& a,const std::vector<VrHandMatrixRows3x4>& p,const VrHandMatrix4&,const VrHandMatrix4&,VrHandDrawPass,const Vector&,const Vector&,float,void*,std::string& err){
        if(failDraw){err="injected draw failure";return false;}mockDraws.push_back({a.sourcePath,p});return true;
    }
    void OnDeviceLost(){++deviceLosses;}
};
