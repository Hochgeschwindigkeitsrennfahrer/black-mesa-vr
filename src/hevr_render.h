#pragma once
#include "hevr_studio.h"
#include "hevr_bank.h"
#include "hevr_stains.h"
#include "hevr_legacy_walk.h"
#include "vr_hand_renderer_d3d9.h"
#include "vector.h"
struct IDirect3DBaseTexture9;
namespace hevr {
// Render-thread-owned. No shared-memory tracker, no new game hooks.
class NativeBody {
    CrouchVisual visual_{};
    std::vector<VrHandMatrixRows3x4> legPalette_;
    // 0 = no suit, 1 = Gordon's suit first, 2 = the multiplayer suit first (HevrSuitModel)
    static int slot(const Input& input){return input.suit?1+(input.suitModel?1:0):0;}
    Body body_[3];int status_[3]{};
    bool gpuReady_=false,poseReady_=false,failed_=false,depthWarned_=false;
    int selected_=-1;
    uint64_t serial_=0;
    IDirect3DTexture9* stains_[3]{};
    bool checkedStains_=false;
    int coatType_=-1;float amount_=0;
    Bank banks_[3]; Bank::Clock clock_{}; bool tried_[3]{};
    State state_; Tracking22 tracking_;
    std::vector<VrHandMatrixRows3x4> palette_;
    VrHandRendererD3D9 renderer_;
    Vector light_{1,1,1};float exposure_=.45f;
    bool hideChest_=false,hideArms_=false;
    unsigned pairs_=0;
    std::string walkModel_;
    WalkRig walkRig_{};
    WalkMotionProbe walkMotion_{};
    int motionStatus_=0;unsigned motionReports_=0;
    bool walkRigReady_=false;
    int walkStatus_=-1;unsigned walkChanges_=0;
    int trackingMode_=-1;
    void prepareWalking(const Input& input);
    bool load(int slot);
public:
    ~NativeBody();
    void deviceLost();
    void warmup(IDirect3DDevice9* device,const Input& input);
    void draw(IDirect3DDevice9* device,int eye,const Input& input,bool sceneDepth,
        const VrHandMatrix4& viewProjection,const Vector& eyeOrigin,const Vector& light,float exposure,IDirect3DBaseTexture9* cube=nullptr);
};
}
