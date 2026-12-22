#pragma once
#include "hevr_studio.h"
#include "vr_hand_renderer_d3d9.h"
#include "vector.h"
namespace hevr {
// Render-thread-owned. No shared-memory tracker, no new game hooks.
class NativeBody {
    Body body_[2];int status_[2]{};
    bool gpuReady_=false,poseReady_=false,failed_=false,depthWarned_=false;
    int selected_=-1;
    uint64_t serial_=0;
    State state_;
    std::vector<VrHandMatrixRows3x4> palette_;
    VrHandRendererD3D9 renderer_;
    Vector light_{1,1,1};float exposure_=.45f;
    bool hideChest_=false;
    unsigned pairs_=0;
    bool load(bool suit);
public:
    void deviceLost();
    void warmup(IDirect3DDevice9* device,const Input& input);
    void draw(IDirect3DDevice9* device,int eye,const Input& input,bool sceneDepth,
        const VrHandMatrix4& viewProjection,const Vector& eyeOrigin,const Vector& light,float exposure);
};
}
