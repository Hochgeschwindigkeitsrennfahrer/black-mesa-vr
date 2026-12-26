#pragma once
#include "hevr_studio.h"
#include <cctype>
#include <functional>
#include <sstream>
namespace hevr {
inline std::string path(std::string s){
    for(char& c:s)if(c=='\\')c='/';
    s=lower(s);while(s.find("//")!=std::string::npos)s.replace(s.find("//"),2,"/");
    if(s.rfind("materials/",0)==0)s.erase(0,10);
    if(s.empty()||s.front()=='/'||s.find(':')!=std::string::npos||s.find("..")!=std::string::npos)return {};
    if(s.size()>4&&(s.substr(s.size()-4)==".vmt"||s.substr(s.size()-4)==".vtf"))s.resize(s.size()-4);
    return s;
}
using Fetch=std::function<bool(const std::string&,Bytes&)>;
inline std::vector<std::string> tokens(const Bytes& d){
    if(d.size()>1024*1024)throw std::runtime_error("VMT limit");
    std::vector<std::string> out;size_t p=0;
    while(p<d.size()){
        unsigned char c=d[p];if(std::isspace(c)||c==0){++p;continue;}
        if(c=='/'&&p+1<d.size()&&d[p+1]=='/'){while(p<d.size()&&d[p]!='\n')++p;continue;}
        if(c=='/'&&p+1<d.size()&&d[p+1]=='*'){p+=2;while(p+1<d.size()&&!(d[p]=='*'&&d[p+1]=='/'))++p;if(p+1>=d.size())throw std::runtime_error("unterminated VMT comment");p+=2;continue;}
        std::string s;
        if(c=='{'||c=='}'){s+=char(c);++p;}
        else if(c=='"'){++p;while(p<d.size()&&d[p]!='"')s+=char(d[p++]);if(p>=d.size())throw std::runtime_error("unterminated VMT string");++p;}
        else {while(p<d.size()&&!std::isspace(d[p])&&d[p]!='{'&&d[p]!='}'&&d[p]!='"'&&d[p]!=0)s+=char(d[p++]);}
        if(!s.empty())out.push_back(lower(s));
        if(out.size()>65536)throw std::runtime_error("VMT token limit");
    }
    return out;
}
struct KV{std::map<std::string,std::string> value;std::map<std::string,KV> child;};
inline KV block(const std::vector<std::string>& t,size_t& i,int depth){
    if(depth>16||i>=t.size()||t[i++]!="{")throw std::runtime_error("VMT block");
    KV out;
    while(i<t.size()&&t[i]!="}"){std::string k=t[i++];if(i>=t.size()||k=="{")throw std::runtime_error("VMT key");
        if(t[i]=="{")out.child[k]=block(t,i,depth+1);
        else {if(t[i]=="}")throw std::runtime_error("VMT value");out.value[k]=t[i++];}
    }
    if(i>=t.size()||t[i++]!="}")throw std::runtime_error("VMT end");
    return out;
}
inline KV resolve(const Fetch& fetch,const std::string& p,int depth=0){
    if(depth>8||p.empty())throw std::runtime_error("VMT include depth/path");
    Bytes b;if(!fetch("materials/"+p+".vmt",b))throw std::runtime_error("VMT missing "+p);
    auto t=tokens(b);if(t.empty())throw std::runtime_error("empty VMT");size_t i=1;KV kv=block(t,i,0);
    if(t[0]!="patch")return kv;
    KV base=resolve(fetch,path(kv.value["include"]),depth+1);
    for(const auto& item:kv.child["insert"].value)base.value.emplace(item);
    for(const auto& item:kv.child["replace"].value)base.value[item.first]=item.second;
    return base;
}
// Translate the supported VertexLitGeneric subset into the glove shader.
inline Surface finishFor(const KV& kv){
    auto field=[&](const char* name){
        auto it=kv.value.find(name);
        return it==kv.value.end()?std::string{}:it->second;
    };
    auto number=[&](const char* name,float fallback,float limit){
        float v;
        std::istringstream input(field(name));
        return input>>v && std::isfinite(v)?std::clamp(v,0.f,limit):fallback;
    };
    Surface s;
    if(number("$phong",0,1)>0||field("$phong")=="true"){
        s.boost=number("$phongboost",1,8);
        s.exponent=std::max(1.f,number("$phongexponent",16,128));
    }
    const auto env=field("$envmap");
    if(!env.empty()&&env!="0"&&env!="false"){
        std::string text=field("$envmaptint");
        const bool bytes=text.find('{')!=std::string::npos;
        for(char& c:text)if(c=='['||c==']'||c=='{'||c=='}'||c==',')c=' ';
        std::istringstream rgb(text);
        for(float& channel:s.tint){
            float v;
            channel=rgb>>v&&std::isfinite(v)?std::clamp(v/(bytes?255.f:1.f),0.f,1.f):.15f;
        }
    }
    return s;
}
inline bool opaque(const KV& k){
    for(const char* key:{"$translucent","$additive","$alphatest"}){auto it=k.value.find(key);if(it!=k.value.end()&&it->second!="0"&&it->second!="false")return false;}
    auto it=k.value.find("$alpha");if(it!=k.value.end()&&it->second!="1"&&it->second!="1.0")return false;
    return true;
}
inline bool decodeVtf(const Bytes& d,Bytes& bmp,std::string& error){
    bmp.clear();try{
        Read r{d};
        if(r.get<uint32_t>(0)!=0x00465456||r.get<int>(4)!=7)throw std::runtime_error("bad VTF magic/version");
        int minor=int(r.count(8,5)),hdr=int(r.count(12,1<<20)),w=r.get<uint16_t>(16),h=r.get<uint16_t>(18);
        int fmt=r.get<int>(52),mips=r.get<uint8_t>(56);
        if(hdr<63||!w||!h||w>4096||h>4096||mips<1||mips>16||r.get<uint16_t>(24)!=1||(r.get<uint32_t>(20)&0x4000)||(minor>=2&&r.get<uint16_t>(63)!=1))throw std::runtime_error("unsupported VTF dimensions");
        r.require(0,hdr); int bs=fmt==13||fmt==20?8:fmt==14||fmt==15?16:0;
        int ch=fmt==0||fmt==1||fmt==11||fmt==12||fmt==16?4:fmt==2||fmt==3?3:fmt==4||fmt==6||fmt==17?2:fmt==5||fmt==8?1:0;
        if(!bs&&!ch)throw std::runtime_error("unsupported VTF format "+std::to_string(fmt));
        auto size=[&](int a,int b){return bs?size_t((a+3)/4)*((b+3)/4)*bs:size_t(a)*b*ch;};
        size_t off=0;
        if(minor>=3){size_t n=r.count(68,256);if(80+n*8>size_t(hdr))throw std::runtime_error("VTF resource range");
            for(size_t j=0;j<n;++j){size_t p=80+j*8;if(r.get<uint8_t>(p)==0x30&&r.get<uint8_t>(p+1)==0&&r.get<uint8_t>(p+2)==0){
                if(off||(r.get<uint8_t>(p+3)&2))throw std::runtime_error("invalid VTF resource");
                off=r.u(p+4);}}
            if(off<size_t(hdr))throw std::runtime_error("VTF image missing");
        }else{int lw=r.get<uint8_t>(61),lh=r.get<uint8_t>(62);off=hdr+size_t((lw+3)/4)*((lh+3)/4)*8;}
        // Mip 1 saves GPU resources; if absent use full resolution.
        int level=mips>1?1:0;
        for(int i=mips-1;i>level;--i){size_t skip=size(std::max(1,w>>i),std::max(1,h>>i));r.require(off,skip);off+=skip;}
        w=std::max(1,w>>level);h=std::max(1,h>>level);r.require(off,size(w,h));
        bmp.assign(54+size_t(w)*h*4,0);auto set32=[&](size_t o,uint32_t v){std::memcpy(bmp.data()+o,&v,4);};
        auto set16=[&](size_t o,uint16_t v){std::memcpy(bmp.data()+o,&v,2);};
        bmp[0]='B';bmp[1]='M';set32(2,uint32_t(bmp.size()));set32(10,54);set32(14,40);set32(18,w);set32(22,h);set16(26,1);set16(28,32);set32(34,uint32_t(bmp.size()-54));
        auto pixel=[&](int x,int y,int R,int G,int B){if(x>=w||y>=h)return;size_t p=54+(size_t(h-1-y)*w+x)*4;bmp[p]=uint8_t(B);bmp[p+1]=uint8_t(G);bmp[p+2]=uint8_t(R);bmp[p+3]=255;};
        auto rgb=[](uint16_t c){return std::array<int,3>{int((c>>11)&31)*255/31,int((c>>5)&63)*255/63,int(c&31)*255/31};};
        if(bs){for(int y=0;y<h;y+=4)for(int x=0;x<w;x+=4){
            size_t p=off+(bs==16?8:0);uint16_t a=r.get<uint16_t>(p),b=r.get<uint16_t>(p+2);uint32_t bits=r.get<uint32_t>(p+4);
            std::array<int,3> c[4]{rgb(a),rgb(b),{},{}};
            for(int j=0;j<3;++j){if(a>b||bs==16){c[2][j]=(2*c[0][j]+c[1][j])/3;c[3][j]=(c[0][j]+2*c[1][j])/3;}else{c[2][j]=(c[0][j]+c[1][j])/2;}}
            for(int yy=0;yy<4;++yy)for(int xx=0;xx<4;++xx){auto z=c[(bits>>(2*(yy*4+xx)))&3];pixel(x+xx,y+yy,z[0],z[1],z[2]);}
            off+=bs;
        }}else for(int y=0;y<h;++y)for(int x=0;x<w;++x){
            int R=0,G=0,B=0;auto get=[&](int i){return int(d[off+i]);};
            switch(fmt){
                case 0:case 2:R=get(0);G=get(1);B=get(2);break;
                case 1:R=get(3);G=get(2);B=get(1);break;
                case 11:R=get(1);G=get(2);B=get(3);break;
                case 3:case 12:case 16:R=get(2);G=get(1);B=get(0);break;
                case 4:{auto z=rgb(r.get<uint16_t>(off));R=z[0];G=z[1];B=z[2];break;}
                case 17:{auto z=rgb(r.get<uint16_t>(off));R=z[2];G=z[1];B=z[0];break;}
                case 5:case 6:R=G=B=get(0);break;
                case 8:R=G=B=255;break;
            }pixel(x,y,R,G,B);off+=ch;
        }
        // Opaque suit: alpha is often a specular/selfillum mask, not opacity.
        return true;
    }catch(const std::exception& e){error=e.what();bmp.clear();return false;}
}
}
