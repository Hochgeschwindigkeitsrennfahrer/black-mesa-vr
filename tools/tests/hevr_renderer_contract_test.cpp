// Compiles the actual HEVR render adapter with mocked platform/renderer APIs.
// This is NOT a Direct3D or Win32 compilation.
#define main portableTestMain
#include "hevr_native_test.cpp"
#undef main
#include "hevr_render.h"
#include "bmvr_flags.h"
#include <filesystem>
#include <map>
void vpk(const std::filesystem::path& out,const std::map<std::string,Bytes>& files){
    using Entries=std::map<std::string,std::map<std::string,std::map<std::string,Bytes>>>;
    Entries dirs;
    for(auto& x:files){size_t slash=x.first.rfind('/'),dot=x.first.rfind('.');dirs[x.first.substr(dot+1)][x.first.substr(0,slash)][x.first.substr(slash+1,dot-slash-1)]=x.second;}
    Bytes tree;
    auto cs=[&](const std::string& s){tree.insert(tree.end(),s.begin(),s.end());tree.push_back(0);};
    auto append=[&](auto v){auto* p=reinterpret_cast<uint8_t*>(&v);tree.insert(tree.end(),p,p+sizeof(v));};
    for(auto& e:dirs){cs(e.first);for(auto& path:e.second){cs(path.first);for(auto& item:path.second){
        cs(item.first);append(uint32_t(0));append(uint16_t(item.second.size()));append(uint16_t(0x7fff));append(uint32_t(0));append(uint32_t(0));append(uint16_t(0xffff));
        tree.insert(tree.end(),item.second.begin(),item.second.end());
    }cs("");}cs("");}cs("");
    std::ofstream file(out,std::ios::binary);uint32_t header[3]={0x55aa1234,1,uint32_t(tree.size())};file.write(reinterpret_cast<char*>(header),12);file.write(reinterpret_cast<char*>(tree.data()),tree.size());
}
int main(int argc,char** argv){
    assert(argc==2);std::filesystem::path dir(argv[1]);std::filesystem::create_directories(dir);bmvr::mockGameDir=dir.wstring();
    auto f=fixture();std::map<std::string,Bytes> files;
    // Preferred model deliberately absent, verifying actual MP fallback.
    for(std::string base:{"models/player/mp_scientist_hev","models/player/mp_scientist"}){
        files[base+".mdl"]=f.mdl;files[base+".vvd"]=f.vvd;files[base+".dx90.vtx"]=f.vtx;
    }
    files["models/player.mdl"]=f.mdl;
    vpk(dir/"bms_models_dir.vpk",files);
    std::string material="VertexLitGeneric { $basetexture models/player/suit }";
    Bytes t(84);put<uint32_t>(t,0,0x00465456);put<int>(t,4,7);put<int>(t,8,2);put<int>(t,12,80);put<uint16_t>(t,16,1);put<uint16_t>(t,18,1);put<uint16_t>(t,24,1);put<int>(t,52,0);put<uint8_t>(t,56,1);put<uint16_t>(t,63,1);t[80]=255;t[81]=128;
    vpk(dir/"bms_textures_dir.vpk",{{"materials/models/player/suit.vmt",Bytes(material.begin(),material.end())},{"materials/models/player/suit.vtf",t}});
    IDirect3DDevice9 device;NativeBody body;Input p;p.suit=true;
    auto draw=[&](int eye,bool depth){body.draw(&device,eye,p,depth,writeM({}),{},Vector(1,1,1),.45f);};
    body.warmup(&device,p);assert(uploads==0);draw(1,true);assert(mockDraws.empty());
    p.valid=true;p.grounded=true;p.serial=1;p.seconds=1;p.head={2,0,65};p.wristOk[0]=p.wristOk[1]=true;p.wrist[0]={10,13,50};p.wrist[1]={14,-12,51};
    body.warmup(&device,p);assert(uploads==1);draw(1,true);assert(mockDraws.size()==1);
    auto left=mockDraws.back();
    p.head={500,500,500};p.wrist[0]={200,0,100};draw(2,true);assert(mockDraws.size()==2);
    assert(left.source.find("mp_scientist_hev")!=std::string::npos);
    assert(!std::memcmp(left.palette.data(),mockDraws.back().palette.data(),left.palette.size()*sizeof(left.palette[0])));
    p.serial=2;draw(2,true);assert(mockDraws.size()==2); // stale pair rejected
    p.head={2,0,65};p.wrist[0]={10,13,50};draw(1,false);draw(2,true);assert(mockDraws.size()==2);
    p.serial=3;p.suit=false;p.seconds+=.02;body.warmup(&device,p);draw(1,true);draw(2,true);
    assert(mockDraws.size()==4&&mockDraws.back().source.find("mp_scientist:")!=std::string::npos);
    body.deviceLost();assert(deviceLosses==1);p.serial=4;p.seconds+=.02;body.warmup(&device,p);draw(1,true);draw(2,true);assert(mockDraws.size()==6);
    failDraw=true;p.serial=5;p.seconds+=.02;draw(1,true);draw(2,true);assert(mockDraws.size()==6);failDraw=false;p.serial=6;draw(1,true);assert(mockDraws.size()==6);
    NativeBody uploadFail;failUpload=true;uploadFail.warmup(&device,p);failUpload=false;uploadFail.warmup(&device,p);uploadFail.draw(&device,1,p,true,writeM({}),{},Vector(1,1,1),.45f);assert(mockDraws.size()==6);
    NativeBody anim; p.serial=10;p.seconds=10;p.grounded=true;p.suit=true;
    p.engineWalk.requested=true;p.engineWalk.captured=true;
    std::snprintf(p.engineWalk.model,sizeof(p.engineWalk.model),"models/player.mdl");
    auto skel=synthetic();for(size_t j=0;j<skel.bindMatrices.size();++j){auto a=rows(readM(skel.bindMatrices[j]));std::copy(a.v.begin(),a.v.end(),p.engineWalk.bone[j]);}
    p.engineWalk.required=true;
    auto before=mockDraws.size();
    anim.warmup(&device,p);anim.draw(&device,1,p,true,writeM({}),{},Vector(1,1,1),.45f);
    assert(mockDraws.size()==before+1);
    auto saved=mockDraws.back().palette;
    p.engineWalk.required=false;
    p.engineWalk.bone[0][0]=42;
    anim.draw(&device,2,p,true,writeM({}),{},Vector(1,1,1),.45f);
    assert(mockDraws.size()==before+2&&!std::memcmp(saved.data(),mockDraws.back().palette.data(),saved.size()*sizeof(saved[0])));
    p.serial++;p.seconds+=.02;anim.draw(&device,1,p,true,writeM({}),{},Vector(1,1,1),.45f);
    assert(mockDraws.size()==before+3);
    p.engineWalk.required=true;p.serial++;p.seconds+=.02;
    auto strictBefore=mockDraws.size();
    anim.draw(&device,1,p,true,writeM({}),{},Vector(1,1,1),.45f);
    anim.draw(&device,2,p,true,writeM({}),{},Vector(1,1,1),.45f);
    assert(mockDraws.size()==strictBefore);
    std::cout<<"strict engine animation diagnostic suppresses fallback in both eyes PASS\n";
    std::cout<<"engine animation source loaded in mock VPK; same both eyes, invalid pose falls back PASS\n";
    // A chest-only mock batch must disappear in both eyes on legacy crouch
    // and recover on standing. Real stock mesh seam quality is a headset test.
    auto chest=f;for(int j=0;j<3;++j){put<uint8_t>(chest.vvd,64+j*48+12,1);put<uint8_t>(chest.vvd,64+j*48+13,2);}
    files["models/player/mp_scientist_hev.vvd"]=chest.vvd;
    vpk(dir/"bms_models_dir.vpk",files);
    NativeBody clearance;Input c;c.valid=true;c.suit=true;c.grounded=true;c.legacyCrouch=true;
    c.head={2,0,65};c.wristOk[0]=c.wristOk[1]=true;c.wrist[0]={10,13,50};c.wrist[1]={14,-12,51};c.serial=1;c.seconds=1;
    clearance.warmup(&device,c);
    auto eyes=[&](){for(int eye:{1,2})clearance.draw(&device,eye,c,true,writeM({}),{},Vector(1,1,1),.45f);};
    auto count=mockDraws.size();eyes();assert(mockDraws.size()==count+2);
    c.crouch=true;
    for(int j=0;j<20;++j){++c.serial;c.seconds+=.02;eyes();}
    count=mockDraws.size();++c.serial;c.seconds+=.02;eyes();assert(mockDraws.size()==count);
    c.crouch=false;for(int j=0;j<25;++j){++c.serial;c.seconds+=.02;eyes();}
    count=mockDraws.size();++c.serial;c.seconds+=.02;eyes();assert(mockDraws.size()==count+2);
    c.grounded=false;c.showChestInAir=true;
    count=mockDraws.size();++c.serial;c.seconds+=.02;eyes();assert(mockDraws.size()==count+2);
    c.showChestInAir=false;for(int j=0;j<20;++j){++c.serial;c.seconds+=.02;eyes();}
    count=mockDraws.size();++c.serial;c.seconds+=.02;eyes();assert(mockDraws.size()==count);
    std::cout<<"air chest opt-in stereo and default clearance PASS\n";
    std::cout<<"legacy crouch chest mask both eyes and stand recovery PASS\n";
    c.ladder=true;c.ladderClearance=true;c.tracking22=c.fix23=true;
    count=mockDraws.size();++c.serial;c.seconds+=.02;eyes();assert(mockDraws.size()==count);
    c.fix24=true;c.rungFace={0,1,0};
    count=mockDraws.size();++c.serial;c.seconds+=.02;eyes();assert(mockDraws.size()==count+2);
    assert(!mockDraws[count].palette.empty());
    assert(mockDraws[count].palette.size()==mockDraws.back().palette.size());
    assert(!std::memcmp(mockDraws[count].palette.data(),mockDraws.back().palette.data(),
        mockDraws[count].palette.size()*sizeof(mockDraws[count].palette[0])));
    std::cout<<"R24 full ladder chest stereo and disabled control PASS\n";
    // Repeated left-eye rendering of the same immutable snapshot cannot
    // re-run pose history and twitch a body with unchanged tracking.
    NativeBody repeated;Input rep=p;rep.valid=true;rep.suit=false;rep.tracking22=true;
    rep.engineWalk={};rep.serial=100;rep.seconds=100;rep.root={};rep.head={2,0,65};
    rep.wrist[0]={10,13,50};rep.wrist[1]={14,-12,51};
    repeated.warmup(&device,rep);
    auto renderRepeat=[&](int eye){repeated.draw(&device,eye,rep,true,writeM({}),{},Vector(1,1,1),.45f);};
    renderRepeat(1);auto same=mockDraws.back().palette;
    rep.wrist[0]={35,25,40};renderRepeat(1);renderRepeat(2);
    assert(!std::memcmp(same.data(),mockDraws.back().palette.data(),same.size()*sizeof(same[0])));
    std::cout<<"R22 repeated stereo snapshot palette stable PASS\n";
    rep.fix23=rep.motion22=true;rep.ladder=true;rep.grounded=false;rep.ladderShift={1,0,2};
    ++rep.serial;rep.seconds+=.01;count=mockDraws.size();
    renderRepeat(1);renderRepeat(2);
    assert(mockDraws.size()==count+2);
    const auto& left23=mockDraws[count].palette;
    assert(!left23.empty()&&left23.size()==mockDraws.back().palette.size());
    assert(!std::memcmp(left23.data(),mockDraws.back().palette.data(),left23.size()*sizeof(left23[0])));
    std::cout<<"R23 ladder shifted palette identical in both eyes PASS\n";
    rep.ladder=false;rep.ladderShift={};rep.grounded=true;
    rep.fix24=rep.fix26=rep.roomOn=true;rep.roomHead={9,1,0};
    for(int i=0;i<5;++i){
        rep.root.x+=1;rep.serial++;rep.seconds+=.01;count=mockDraws.size();
        renderRepeat(1);renderRepeat(2);
        assert(mockDraws.size()==count+2);
        const auto& left=mockDraws[count].palette;
        assert(!left.empty()&&left.size()==mockDraws.back().palette.size());
        assert(!std::memcmp(left.data(),mockDraws.back().palette.data(),left.size()*sizeof(left[0])));
    }
    std::cout<<"R311 roomscale stereo agreement PASS\n";
    std::cout<<"renderer contract: default invalid, fallback VPK loading, upload, same palette both eyes, stale pair rejection, no depth, suit swap, device reset, injected failures PASS\n";
}
