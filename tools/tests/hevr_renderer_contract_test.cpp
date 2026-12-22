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
    std::cout<<"renderer contract: default invalid, fallback VPK loading, upload, same palette both eyes, stale pair rejection, no depth, suit swap, device reset, injected failures PASS\n";
}
