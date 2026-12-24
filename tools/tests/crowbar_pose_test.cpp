// Host test for the held crowbar's pose (VR::SolidPoseStep, src/vr_gun_collision.cpp): no game, no Windows.
//   tools/tests/run_crowbar_pose_test.sh [source.cpp]
// The real functions, cut out of the source by the script, against simple solids (boxes, swept as the engine does it).
// A still hand has to give a still bar; the bar goes along with a moving hand or a walking player without trailing;
// it never ends up inside something. Also by hand:  crowbar_pose_test [scene|-1] [mode 0 new, 1 hybrid, 2 old] [dump]
//   -6 <mode> <count> <first> [us per trace] = random scenes, "Collision search" New against As before, frame by frame;
//   (NUDGE=0.02: instead As before against itself with the hand that much higher = how much any difference grows);
//   -7 the same for a free hand; -2 = moving cases, -9 <mode> <count> <first> = random scenes (LIST=1 names the ones that do not settle, DET=1 frames).
#include "sdk/vector.h"
#include <vector>
#include <cstdio>
#include <cstdint>
#include <string>
#include <random>
#include <functional>
#include <iterator>
#include <algorithm>
#include <cstring>
#include <cmath>
typedef uint32_t DWORD; typedef long long LONGLONG;
union LARGE_INTEGER{LONGLONG QuadPart;};
static double g_usPerTrace=0,g_us=0;   // the clock of the time limit: goes on with every trace
static int QueryPerformanceFrequency(LARGE_INTEGER*f){f->QuadPart=1000000000;return 1;}
static int QueryPerformanceCounter(LARGE_INTEGER*t){t->QuadPart=(LONGLONG)(g_us*1000);return 1;}
static double g_now=1000.0; // s
static DWORD GetTickCount(){return (DWORD)(g_now*1000);}
struct Plane{Vector normal;float dist;};
struct CGameTrace{const void*m_pEnt=nullptr;int hitbox=0;Vector startpos,endpos;Plane plane;float fraction=1;bool allsolid=false,startsolid=false;CGameTrace(){plane.normal=Vector(0,0,0);startsolid=allsolid=false;}};
struct Ray_t{Vector s,e,h;void Init(const Vector&a,const Vector&b){s=a;e=b;h=Vector(0,0,0);}
 void Init(const Vector&a,const Vector&b,const Vector&mn,const Vector&mx){Vector c=(mn+mx)*0.5f;s=a+c;e=b+c;h=(mx-mn)*0.5f;}};
struct Brush{std::vector<Plane> p;};
static std::vector<Brush> g_world;
static void BoxBrush(Vector c,Vector half,float yaw=0){
 Brush b;float r=yaw*3.14159265f/180;Vector ax(cosf(r),sinf(r),0),ay(-sinf(r),cosf(r),0),az(0,0,1);
 Vector A[3]={ax,ay,az};
 for(int i=0;i<3;i++)for(int s=-1;s<=1;s+=2){Vector n=A[i]*(float)s;b.p.push_back({n,n.Dot(c)+half[i]});}
 if(yaw!=0)for(int k=0;k<2;k++){float ext=fabsf(ax[k])*half.x+fabsf(ay[k])*half.y;for(int s=-1;s<=1;s+=2){Vector n(0,0,0);n[k]=(float)s;b.p.push_back({n,n.Dot(c)+ext});}}
 g_world.push_back(b);}
static void DoTrace(const Ray_t&ray,CGameTrace*tr){
 g_us+=g_usPerTrace;
 tr->fraction=1;tr->startsolid=tr->allsolid=false;tr->startpos=ray.s;tr->plane.normal=Vector(0,0,0);
 const float eps=0.03125f;
 for(auto&b:g_world){float enter=-1,leave=1;const Plane*hit=nullptr;bool so=false,go=false,miss=false;
  for(auto&pl:b.p){const Vector&n=pl.normal;float dist=pl.dist+fabsf(n.x)*ray.h.x+fabsf(n.y)*ray.h.y+fabsf(n.z)*ray.h.z;
   float d1=ray.s.Dot(n)-dist,d2=ray.e.Dot(n)-dist;
   if(d1>0){so=true; if(d2>=eps||d2>=d1){miss=true;break;}} 
   if(d2>0)go=true;
   if(d1<=0&&d2<=0)continue;
   if(d1>d2){float f=std::max(0.f,(d1-eps)/(d1-d2)); if(f>enter){enter=f;hit=&pl;}}
   else{float f=std::min(1.f,(d1+eps)/(d1-d2)); if(f<leave)leave=f;}}
  if(miss)continue;
  if(!so){tr->startsolid=true;if(!go){tr->allsolid=true;}tr->fraction=0;tr->endpos=ray.s;return;}
  if(enter<leave&&enter>-1&&enter<tr->fraction){tr->fraction=std::max(0.f,enter);tr->plane=*hit;}}
 tr->endpos=ray.s+(ray.e-ray.s)*tr->fraction;}
struct C_BaseEntity;struct CTraceFilter{};
struct Eng{void TraceRay(const Ray_t&r,unsigned,CTraceFilter*,CGameTrace*t){DoTrace(r,t);}};
struct Game{Eng*m_EngineTrace;C_BaseEntity*GetLocalPlayerEntity(){return nullptr;}C_BaseEntity*GetViewModelEntity(){return nullptr;}
 static bool verbose;template<class...A>static void logMsg(const char*f,A...a){if(verbose){printf(f,a...);puts("");}}};
bool Game::verbose=false;
constexpr unsigned kGunWallMask=1;
namespace bmvr{float g_CrowbarCollisionMode=0,g_CollisionSearch=0,g_CollisionSearchMs=1;bool g_CollisionSearchHands=true;}
struct CollisionDebug{struct Sweep{Vector s,e;float half;int kind;Vector hitPos,hitNormal;};enum{StartSolid,Hit,Clear};static constexpr int kMaxSweeps=96;Sweep sweeps[96];int count=0;};
struct VR{
 Eng eng;Game game{&eng};Game*m_Game=&game;
 struct WeaponSweepShape{static constexpr int kMax=20;int n=0;Vector a[kMax]{},b[kMax]{};float half[kMax]{};bool fromModel=false;unsigned hookMask=0;Vector palm{};};
 mutable int m_WallTraceCount=0;mutable int m_ArmHolds=0;
 C_BaseEntity*CarriedPropClientEntity()const{return nullptr;}
 bool HeldDoorFaceToward(const Vector&,Vector&)const{return false;}
 void TraceRayProps(const Ray_t&r,unsigned,CTraceFilter*,CGameTrace*t)const{DoTrace(r,t);}
 bool ArmBlocked(const Vector&,const Vector&,float)const;
 int WeaponShapeHit(const WeaponSweepShape&,const Vector&,const Vector&,float,float*,Vector*,CollisionDebug*,int=-1,unsigned=~0u,unsigned*first=nullptr)const;
 enum class PartsTest{Each,Grouped,Whole};
 void StartSearchClock(float,int);bool SearchLate();
 LONGLONG m_SearchEnd=0;int m_SearchFrom=0,m_SearchLeast=0;bool m_SearchLate=false;int m_SearchLateCount=0;unsigned m_SolidPoseHitPart=0;
 struct HandShape{static constexpr int kMax=28;int n=0;Vector at[kMax]{};float half[kMax]{};void Add(const Vector&p,float h){if(n<kMax){at[n]=p;half[n++]=h;}}};
 struct HandProxy{Vector p{};bool valid=false;DWORD armSince=0;int n=0,last=0;Vector at[HandShape::kMax]{};};
 const void*m_HandProxyHit=nullptr;int m_HandProxyHitBox=0;
 template<class T>static unsigned HandPartsNear(const HandShape&,const Vector*,const Vector&,const Vector&,float,T&&);
 static bool HandShapeFromJoints(const Vector*,HandShape&);
 bool StepHandProxy(const Vector&,const HandShape&,const Vector&,float,Vector&,HandProxy&);
 unsigned WeaponPartsNear(const WeaponSweepShape&,const Vector&,const Vector&,const Vector&,const Vector&,const Vector&,float,unsigned=~0u,PartsTest=PartsTest::Each)const;
 bool WeaponContactNormal(const WeaponSweepShape&,const Vector&,const Vector&,const Vector&,const Vector&,const Vector&,unsigned,Vector&)const;
 bool SolidPoseStep(const Vector&,const WeaponSweepShape&,const Vector&,const Vector&,const Vector&,float,Vector&,Vector&,Vector&);
 Vector m_SolidPoseP{},m_SolidPoseD{},m_SolidPoseN{};bool m_SolidPoseValid=false,m_SolidPoseHeld=false,m_SolidPoseHooked=false,m_SolidPoseLetGo=false;
 DWORD m_SolidPoseCaughtMs=0;Vector m_SolidPoseBehindN{},m_SolidPoseBesideN{},m_SolidPoseCaughtP{};float m_SolidPoseCaughtReach=0;
 DWORD m_SolidPoseStuckMs=0;Vector m_SolidPoseHookN{};DWORD m_SolidPosePropMs=0;int m_SolidPoseGlide=0;DWORD m_SolidPoseGlideMs=0,m_SolidPoseArmSince=0;
};
struct HandWallFilter:CTraceFilter{HandWallFilter(const VR*,C_BaseEntity*,C_BaseEntity*,C_BaseEntity*){}};
struct ArmWallFilter:HandWallFilter{using HandWallFilter::HandWallFilter;};
#include "crowbar_pose_test.inc"   // made by the script
static Vector N(Vector v){VectorNormalize(v);return v;}
// controller pose = position p + orthonormal bar dir d + claw dir c
struct Pose{Vector p,d,c;};
static VR::WeaponSweepShape Shape(const Pose&q,int mode,Vector&tdir,float&tipDist){
 Vector z=N(q.d),y=N(q.c-z*q.c.Dot(z))*-1.f,x=CrossProduct(y,z);
 Vector grip=z*1.0f; // the grip point ahead of the controller
 Vector o=grip-(x*0.05f+y*1.5f+z*-7.f);
 auto pt=[&](float a,float b,float c){return x*a+y*b+z*c+o;};
 VR::WeaponSweepShape s;Vector t=pt(0,1.5f,12.25f);tipDist=t.Length();tdir=N(t);
 if(mode!=2){for(const CrowbarPart&p:kCrowbarParts){s.a[s.n]=pt(kCrowbarX,p.ay,p.az);s.b[s.n]=pt(kCrowbarX,p.by,p.bz);s.half[s.n]=p.r;if(p.hook)s.hookMask|=1u<<s.n;++s.n;}}
 else{s.a[0]=pt(0,1.5f,-12.25f);s.b[0]=t;s.half[0]=kBarrelHalf;s.a[1]=pt(0,1,11.5f);s.b[1]=pt(0,-2.2f,11);s.half[1]=1.f;s.n=2;}
 // hand
 s.palm=grip+x*1.0f; Vector w=grip+x*2.5f-z*1.5f,k=grip-x*1.5f+z*0.5f;
 if(mode==2){s.a[s.n]=w;s.b[s.n]=k;s.half[s.n++]=2.2f;}
 else{Vector k2=k-z*2.5f;struct{Vector a,b;float r;}hp[]={{w,k,0.75f},{w,k2,0.75f},{k,k2,0.6f}};for(auto&h:hp){s.a[s.n]=h.a;s.b[s.n]=h.b;s.half[s.n++]=h.r;}}
 return s;}
struct Scene{const char*name;std::function<void()>world;std::function<Pose(double)>pose;Vector chest;};
static Pose Mix(Pose a,Pose b,float t){t=std::clamp(t,0.f,1.f);return{a.p+(b.p-a.p)*t,N(a.d+(b.d-a.d)*t),N(a.c+(b.c-a.c)*t)};}
struct Res{float hj=0,hmax=0,tj=0,tmax=0,aj=0,range=0,off=0,ang=0;int held=0,hooked=0,n=0,letgo=0;float traces=0;};
static bool g_dump=false,g_quiet=false;static int g_fail=0;
static void Check(bool ok,const char*what,const char*name,float v){if(!ok){g_fail++;printf("FAIL %s: %s (%.3f)\n",name,what,v);}}
static Res Run(const Scene&sc,int mode,float tremor,double hz=120,double T=4,double settle=2){
 g_world.clear();sc.world();bmvr::g_CrowbarCollisionMode=(float)mode;VR vr;std::mt19937 rng(7);std::normal_distribution<float>g(0,1);Res r;g_now+=100;double t0=g_now;
 Vector lp,lt,ld,lcp,lct;Vector lo(1e9f,1e9f,1e9f),hi=lo*-1.f;bool have=false;
 for(int i=0;i<T*hz;i++){double t=i/hz;g_now=t0+t;Pose q=sc.pose(t);
  if(tremor>0){Vector n;for(int k=0;k<3;k++)n[k]=tremor*(0.03f*sinf(6.283f*(8.3f+k*0.9f)*t+k)+0.02f*sinf(6.283f*(4.1f+k*0.7f)*t+2*k)+0.004f*g(rng));q.p+=n;
   Vector m;for(int k=0;k<3;k++)m[k]=tremor*(0.0025f*sinf(6.283f*(9.1f+k*0.8f)*t+k*1.7f)+0.0004f*g(rng));q.d=N(q.d+m);}
  Vector td;float tipd;auto s=Shape(q,mode,td,tipd);Vector P,D,nn(0,0,0);vr.m_WallTraceCount=0;bool held=vr.SolidPoseStep(td,s,q.p,td,sc.chest,39.37f,P,D,nn);
  if(!held){P=q.p;D=td;}
  Vector solidP=P,solidD=D;
  if(mode==3){P=solidP;D=solidD;}
  Vector tip=P+D*tipd,ct=q.p+td*tipd;
  if(vr.m_SolidPoseLetGo)r.letgo++;
  if(g_dump&&t>=settle&&t<settle+0.25)printf("   t%.3f held%d hook%d P(%.3f %.3f %.3f) ang%.2f n(%.2f %.2f %.2f) tip(%.3f %.3f %.3f)\n",t,held,vr.m_SolidPoseHooked,P.x-q.p.x,P.y-q.p.y,P.z-q.p.z,acosf(std::clamp(D.Dot(td),-1.f,1.f))*57.3f,nn.x,nn.y,nn.z,tip.x,tip.y,tip.z);
  if(t>=settle){if(have){ // movement beyond the controller's own
    float dh=((P-lp)-(q.p-lcp)*0.f).Length(),dt=(tip-lt).Length();float a=acosf(std::clamp(D.Dot(ld),-1.f,1.f))*57.3f;
    r.hj+=dh;r.hmax=std::max(r.hmax,dh);r.tj+=dt;r.tmax=std::max(r.tmax,dt);r.aj+=a;r.n++;}
   for(int k=0;k<3;k++){lo[k]=std::min(lo[k],P[k]);hi[k]=std::max(hi[k],P[k]);}
   r.held+=held;r.hooked+=vr.m_SolidPoseHooked;r.off+=(P-q.p).Length();r.ang+=acosf(std::clamp(D.Dot(td),-1.f,1.f))*57.3f;r.traces+=vr.m_WallTraceCount;have=true;}
  lp=P;lt=tip;ld=D;lcp=q.p;lct=ct;}
 r.range=(hi-lo).Length();float n=(float)r.n;r.hj/=n;r.tj/=n;r.aj/=n;r.off/=n;r.ang/=n;r.traces/=n;return r;}

struct MScene{const char*name;std::function<void()>world;Pose at;Vector vel;Vector chest;bool body;Vector dto{};};
// steady motion along the surface(s): the drawn hand should go along at the same speed
static float g_lag,g_step;
static void Move(const MScene&m,int mode,float tremor,double hz){
 g_world.clear();m.world();bmvr::g_CrowbarCollisionMode=(float)mode;VR vr;std::mt19937 rng(7);std::normal_distribution<float>g(0,1);g_now+=100;double t0=g_now;
 Vector v=m.vel;float sp=v.Length();Vector dir=sp>0?N(v):Vector(0,0,0);float lagSum=0,lagMax=0,stepMax=0,rough=0,angSum=0;int n=0,held=0,still=0;Vector lp;bool have=false;float lag0=0;Vector ltip;float tipStep=0;
 double push=0.6,T=push+0.6+2.5;
 for(int i=0;i<T*hz;i++){double t=i/hz;g_now=t0+t;Pose q=m.at;Vector ch=m.chest;float in=std::clamp((float)(t/push),0.f,1.f);
  q.p=m.at.p;float mt=std::max(0.0,t-push-0.6);q.p+=v*mt;if(m.body)ch+=v*mt;q.p-=m.dto*(1-in);
  if(tremor>0){for(int k=0;k<3;k++)q.p[k]+=tremor*(0.03f*sinf(6.283f*(8.3f+k*0.9f)*t+k)+0.02f*sinf(6.283f*(4.1f+k*0.7f)*t+2*k)+0.004f*g(rng));Vector mm;for(int k=0;k<3;k++)mm[k]=tremor*(0.0025f*sinf(6.283f*(9.1f+k*0.8f)*t+k*1.7f)+0.0004f*g(rng));q.d=N(q.d+mm);}
  Vector td;float tipd;auto s=Shape(q,mode,td,tipd);Vector P,D,nn(0,0,0);bool h=vr.SolidPoseStep(td,s,q.p,td,ch,39.37f,P,D,nn);if(!h){P=q.p;D=td;}
  Vector tip=P+D*tipd;
  if(vr.m_SolidPoseLetGo&&getenv("EV"))printf("     letgo t%.2f off %.1f\n",t,(P-q.p).Length());
  if(getenv("EV")&&have&&(P-lp).Length()>0.25f+sp/hz)printf("     jump %.2f t%.3f held%d hooked%d glide%d n(%.2f %.2f %.2f) P-q(%.2f %.2f %.2f) step(%.2f %.2f %.2f)\n",(P-lp).Length(),t,h,vr.m_SolidPoseHooked,vr.m_SolidPoseGlide,nn.x,nn.y,nn.z,P.x-q.p.x,P.y-q.p.y,P.z-q.p.z,P.x-lp.x,P.y-lp.y,P.z-lp.z);
  if(mt>0.3){float lag=(q.p-P).Dot(dir);lagSum+=lag;lagMax=std::max(lagMax,fabsf(lag));if(have){Vector st=P-lp;float along=st.Dot(dir);float ex=(st-dir*(sp/(float)hz)).Length();rough+=ex;stepMax=std::max(stepMax,ex);tipStep=std::max(tipStep,(tip-ltip-dir*(sp/(float)hz)).Length());if(sp>0&&along<0.1f*sp/hz)still++;}n++;held+=h;angSum+=acosf(std::clamp(D.Dot(td),-1.f,1.f))*57.3f;have=true;}
  lp=P;ltip=tip;}
 g_lag=lagMax;g_step=std::max(stepMax,tipStep);
 if(!g_quiet)printf("  %-34s %-7s %5.0f u/s | lag %.2f (max %.2f) | jerk per frame %.3f (max %.2f, tip %.2f) | stands still %.0f%% | ang %.1f held %.0f%%\n",m.name,mode==0?"new":mode==1?"hybrid":"old",sp,lagSum/n,lagMax,rough/(n-1),stepMax,tipStep,100.f*still/(n-1),angSum/n,100.f*held/n);}
// New against As before on the same hand movement, each going its own way from frame to frame. usPerTrace > 0: the time
// limit counts, so many us a trace, and only New's end pose has to be the same (the hand stands still for the last part).
static int Compare(bool hands,int mode,int count,int first,double usPerTrace){
 std::mt19937 r;auto u=[&](float a,float b){return a+(b-a)*(float)(r()%100000)/1e5f;};
 std::vector<float>step,dp,da,dt,tr[2];long inside[2]{},through[2]{};int cases=0,frames=0,late=0,lateIn=0,off=0;float worst=0;int worstI=-1;double jit[2]{},worstJ[2]{};float lag=0;
 const char*kinds[]={"slow","reach","fast","swing"};
 for(int i=first;i<first+count;i++){r.seed(5000+i);g_world.clear();bmvr::g_CrowbarCollisionMode=(float)mode;const int nb=1+r()%4;Vector ch(-14,6,60);
  for(int b=0;b<nb;b++){int ty=r()%5;Vector c(u(12,40),u(-15,15),u(25,60));float yaw=(r()%3)?u(-45,45):0;
   if(ty==0)BoxBrush(Vector(u(35,60),0,50),Vector(10,200,200),yaw*0.5f);else if(ty==1)BoxBrush(c,Vector(u(0.5f,2),u(0.5f,2),200),yaw);else if(ty==2)BoxBrush(c,Vector(u(0.5f,2),100,u(0.5f,2)),yaw*0.6f);
   else if(ty==3)BoxBrush(Vector(20,0,u(5,20)),Vector(200,200,10));else BoxBrush(c,Vector(u(3,10),u(3,10),u(3,10)),yaw);}
  const int kind=r()%4;const double leg=kind==0?1.2:kind==1?0.5:kind==2?0.2:0.09;const bool tremor=r()%2;
  Pose way[5];for(auto&w:way){w.d=N(Vector(u(0.2f,1),u(-0.7f,0.7f),u(-0.8f,0.9f)));w.c=N(Vector(u(-1,1),u(-1,1),u(-1,1)));w.p=Vector(u(-2,24),u(-14,14),u(28,60));}way[0].p.x=u(-6,2);
  auto poseAt=[&](double t){int k=std::min(3,(int)(t/leg));Pose q=t>=4*leg?way[4]:Mix(way[k],way[k+1],(float)(t/leg-k));
   if(tremor)for(int k2=0;k2<3;k2++){q.p[k2]+=0.03f*sinf(6.283f*(8.3f+k2*0.9f)*t+k2)+0.02f*sinf(6.283f*(4.1f+k2*0.7f)*t+2*k2);q.d[k2]+=0.0025f*sinf(6.283f*(9.1f+k2*0.8f)*t+k2*1.7f);}q.d=N(q.d);return q;};
  auto handAt=[&](const Pose&q,float curl){Vector z=N(q.d),y=N(q.c-z*q.c.Dot(z)),x=CrossProduct(y,z);Vector j[16];j[0]=z*-1.5f;
   for(int f=0;f<5;f++){float s=(f-2.f)*0.8f;Vector base=j[0]+z*(f?3.6f:1.5f)+x*s;Vector dir=N(z*cosf(curl)-y*sinf(curl)+x*(f?0.f:-0.7f));for(int k=0;k<3;k++)j[1+3*f+k]=base+dir*(k*1.1f);}
   VR::HandShape h;VR::HandShapeFromJoints(j,h);return h;};
  {VR v;Pose q=poseAt(0);if(hands){auto h=handAt(q,0.3f);bool in=false;for(int k=0;k<h.n;k++){Ray_t ry;CGameTrace t;float e=h.half[k];ry.Init(q.p+h.at[k],q.p+h.at[k],Vector(-e,-e,-e),Vector(e,e,e));DoTrace(ry,&t);in|=t.startsolid;}if(in||v.ArmBlocked(ch,q.p+h.at[0],1))continue;}
   else{Vector td;float tl;auto sh=Shape(q,mode,td,tl);if(v.WeaponShapeHit(sh,q.p,Vector(0,0,1),0,nullptr,nullptr,nullptr)||v.ArmBlocked(ch,q.p+sh.palm,1))continue;}}
  cases++;g_now+=100;const double t0=g_now;std::vector<Vector>P[2],D[2];std::vector<char>H[2];float reach=1;
  for(int s=0;s<2;s++){VR vr;VR::HandProxy hp;bool was=false,have=false;Vector ld;const float nudge=getenv("NUDGE")?(float)atof(getenv("NUDGE")):0.f;bmvr::g_CollisionSearch=s&&!nudge?0.f:1.f;Vector lp;
   for(int j=0;j<120*(4*leg+0.7);j++){double t=j/120.0;g_now=t0+t;g_us=0;g_usPerTrace=usPerTrace;Pose q=poseAt(t);if(s)q.p.z+=nudge;Vector p,d,n(0,0,0);bool h;int used=0;vr.m_WallTraceCount=0;vr.m_SearchLate=false;
    if(hands){auto shp=handAt(q,0.3f+0.9f*(float)(0.5-0.5*cos(t*4)));h=vr.StepHandProxy(q.p,shp,ch,39.37f,n,hp);used=vr.m_WallTraceCount;p=hp.p;d=N(q.d);
     bool in=false;for(int k=0;k<shp.n&&!in;k++){Ray_t ry;CGameTrace tr1;float e=std::max(0.02f,shp.half[k]-0.15f);ry.Init(p+shp.at[k],p+shp.at[k],Vector(-e,-e,-e),Vector(e,e,e));DoTrace(ry,&tr1);in=tr1.startsolid;}inside[s]+=in;}
    else{Vector td;float tl;auto sh=Shape(q,mode,td,tl);VR same=vr;h=vr.SolidPoseStep(td,sh,q.p,td,ch,39.37f,p,d,n);used=vr.m_WallTraceCount;reach=tl;
     if(s&&usPerTrace==0&&!nudge){ // one step from the same state
      bmvr::g_CollisionSearch=1;Vector p2,d2,n2(0,0,0);const bool h2=same.SolidPoseStep(td,sh,q.p,td,ch,39.37f,p2,d2,n2);bmvr::g_CollisionSearch=0;if(h||h2){const float e=h!=h2?99.f:(p-p2).Length()+tl*(d-d2).Length();step.push_back(e);
       if(e>0.001f&&getenv("STEP"))printf("  case %d t%.3f %s apart %.4f held %d %d hooked %d %d n(%.2f %.2f %.2f) (%.2f %.2f %.2f) off %.2f glide %d %d arm %d %d\n",i,t,kinds[kind],e,h,h2,vr.m_SolidPoseHooked,same.m_SolidPoseHooked,n.x,n.y,n.z,n2.x,n2.y,n2.z,(p2-q.p).Length(),vr.m_SolidPoseGlide,same.m_SolidPoseGlide,vr.m_SolidPoseArmSince!=0,same.m_SolidPoseArmSince!=0);}}if(!h){p=q.p;d=td;}
     if(!vr.m_SolidPoseGlide&&!vr.m_SolidPoseStuckMs){const WeaponPlace at(td,p,d);auto s2=sh;for(int z=0;z<s2.n;z++)s2.half[z]=std::max(0.02f,s2.half[z]-0.15f);const bool in=vr.WeaponShapeHit(s2,p,at.axis,at.deg,nullptr,nullptr,nullptr,-1,0x3fffffffu)!=0;inside[s]+=in;
      // Out of time: into something it was not in. Straight from the last pose to this one: through something (round a corner too).
      if(s&&vr.m_SearchLate&&in&&!was)lateIn++;was=in;
      if(have&&h)for(int z=1;z<8&&!in;z++){Vector dz=N(ld+(d-ld)*(z/8.f));const WeaponPlace az(td,lp+(p-lp)*(z/8.f),dz);if(vr.WeaponShapeHit(s2,az.p,az.axis,az.deg,nullptr,nullptr,nullptr,-1,0x3fffffffu)){through[s]++;break;}}have=true;}else have=false;ld=d;}
    tr[s].push_back((float)used);if(s&&vr.m_SearchLate)late++;P[s].push_back(p);D[s].push_back(d);H[s].push_back(h);
    // The last quarter second: a still hand, a still bar.
    if(!tremor&&t>4*leg+0.45){float m=(p-P[s][P[s].size()-2]).Length();jit[s]+=m;worstJ[s]=std::max(worstJ[s],(double)m);}lp=p;}}
  float wc=0;for(size_t j=0;j<P[0].size();j++){float a=(P[0][j]-P[1][j]).Length(),b=acosf(std::clamp(D[0][j].Dot(D[1][j]),-1.f,1.f))*57.3f,c=((P[0][j]+D[0][j]*reach)-(P[1][j]+D[1][j]*reach)).Length();
   if(usPerTrace>0&&j+1<P[0].size()){lag=std::max(lag,a);continue;}
   if(H[0][j]||H[1][j]){dp.push_back(a);da.push_back(b);dt.push_back(c);}frames++;wc=std::max(wc,std::max(a,c));}
  if(wc>0.1f){off++;if(getenv("LIST"))printf("  case %d %s max %.2f\n",i,kinds[kind],wc);}if(wc>worst){worst=wc;worstI=i;}}
 auto q=[](std::vector<float>&v,double p){if(v.empty())return 0.f;std::sort(v.begin(),v.end());return v[std::min(v.size()-1,(size_t)(v.size()*p))];};
 printf("%s, new against as before%s: %d cases, %zu held frames | hand apart, u: median %.4f p99 %.4f max %.2f | turned apart, deg: p99 %.4f max %.2f | tip apart, u: p99 %.4f max %.2f | cases over 0.1 u: %d (worst %d) | inside something: before %ld new %ld frames (from clear, when out of time: %d) | straight way from frame to frame through something: before %ld new %ld | still hand, bar moves, u per frame at most: before %.4f new %.4f | late frames %d of %zu\n",
  hands?"free hand":mode?"crowbar, hybrid":"crowbar",usPerTrace>0?", time limit, end poses only":"",cases,dp.size(),q(dp,.5),q(dp,.99),q(dp,1),q(da,.99),q(da,1),q(dt,.99),q(dt,1),off,worstI,inside[0],inside[1],lateIn,through[0],through[1],worstJ[0],worstJ[1],late,tr[1].size());
 if(!step.empty()){const long n1=std::count_if(step.begin(),step.end(),[](float v){return v>0.001f;}),n2=std::count_if(step.begin(),step.end(),[](float v){return v>0.1f;});printf("  one step from the same pose (hand + tip): apart > 0.001 u in %ld, > 0.1 u in %ld of %zu; p99 %.4f max %.2f\n",n1,n2,step.size(),q(step,.99),q(step,1));Check(n2*100<(long)step.size(),"new and before part from the same pose, frames","Collision search",(float)n2);}
 Check(!lateIn,"out of time, into something, frames","Collision search",(float)lateIn);if(hands&&usPerTrace==0)Check(!off,"free hand, new is not as before, cases","Collision search",(float)off);
 for(int s=0;s<2;s++)printf("  traces %s: median %.0f p95 %.0f p99 %.0f max %.0f\n",s?"new   ":"before",q(tr[s],.5),q(tr[s],.95),q(tr[s],.99),q(tr[s],1));
 return g_fail!=0;}
int main(int argc,char**argv){
 Vector X(1,0,0),Y(0,1,0),Z(0,0,1);Vector ch(-14,6,50);
 Vector fu=N(X+Z*0.7f); // bar forward-up, claw forward-down
 Vector claw=N(X*0.7f-Z);
 std::vector<Scene> S;
 auto push=[&](Pose a,Pose b){return [=](double t){return Mix(a,b,(float)(t/0.8));};};
 S.push_back({"wall straight, tip pressed in",[]{BoxBrush(Vector(60,0,50),Vector(20,100,100));},push({Vector(10,0,40),fu,claw},{Vector(32,0,40),fu,claw}),ch});
 S.push_back({"wall at 30 deg, tip pressed in",[]{BoxBrush(Vector(60,0,50),Vector(20,100,100),30);},push({Vector(-20,0,40),fu,claw},{Vector(28,0,40),fu,claw}),Vector(-34,6,50)});
 S.push_back({"floor, bar flat pushed down",[]{BoxBrush(Vector(0,0,0),Vector(200,200,20));},push({Vector(10,0,34),N(X-Z*0.1f),Z*-1.f},{Vector(14,0,18),N(X-Z*0.1f),Z*-1.f}),Vector(-14,6,60)});
 S.push_back({"on a rail (across), pushed down",[]{BoxBrush(Vector(24,0,40),Vector(1,100,1));},push({Vector(10,0,50),N(X+Z*0.1f),Z*-1.f},{Vector(10,0,34),N(X+Z*0.1f),Z*-1.f}),Vector(-14,6,60)});
 S.push_back({"claw behind a rail, pulled",[]{BoxBrush(Vector(26,0,44),Vector(1,100,1));},[=](double t){Pose a{Vector(9.8f,0,46.6f),X,Z*-1.f};Pose b=a;b.p=Vector(2,0,46.6f);return Mix(a,b,(float)((t-0.3)/0.8));},Vector(-24,6,60)});
 S.push_back({"claw behind a rail, pulled+lift",[]{BoxBrush(Vector(26,0,44),Vector(1,100,1));},[=](double t){Pose a{Vector(9.8f,0,46.6f),X,Z*-1.f};Pose b=a;b.p=Vector(3,0,50.f);return Mix(a,b,(float)((t-0.3)/0.8));},Vector(-24,6,60)});
 S.push_back({"claw behind a rail, pulled+down",[]{BoxBrush(Vector(26,0,44),Vector(1,100,1));},[=](double t){Pose a{Vector(9.8f,0,46.6f),X,Z*-1.f};Pose b=a;b.p=Vector(2,0,42.f);return Mix(a,b,(float)((t-0.3)/0.8));},Vector(-24,6,60)});
 S.push_back({"claw behind a rail, wrist tipped",[]{BoxBrush(Vector(26,0,44),Vector(1,100,1));},[=](double t){Pose a{Vector(9.8f,0,46.6f),X,Z*-1.f};Pose b=a;b.p=Vector(3,0,45.f);b.d=N(X-Z*0.4f);b.c=N(Z*-1.f-X*0.4f);return Mix(a,b,(float)((t-0.3)/0.8));},Vector(-24,6,60)});
 S.push_back({"claw round a door frame, pulled",[]{BoxBrush(Vector(26,-52,50),Vector(2,50,100));},[=](double t){Pose a{Vector(9.8f,0.6f,46.6f),X,Y*-1.f};a.p=Vector(12.5f,0.8f,46);Pose b=a;b.p=Vector(4,-2,46);return Mix(a,b,(float)((t-0.3)/0.8));},Vector(-24,6,60)});
 S.push_back({"corner of two walls",[]{BoxBrush(Vector(60,0,50),Vector(20,100,100));BoxBrush(Vector(0,-60,50),Vector(100,50,100));},push({Vector(10,4,40),N(X-Y*0.3f+Z*0.4f),claw},{Vector(30,-9,40),N(X-Y*0.3f+Z*0.4f),claw}),ch});
 S.push_back({"pole, bar pushed sideways",[]{BoxBrush(Vector(24,-6,50),Vector(1,1,100));},push({Vector(10,2,42),N(X+Z*0.3f),claw},{Vector(10,-14,42),N(X+Z*0.3f),claw}),ch});
 S.push_back({"box edge, bar laid over it",[]{BoxBrush(Vector(40,0,20),Vector(20,40,20));},push({Vector(8,0,50),N(X-Z*0.2f),Z*-1.f},{Vector(8,0,33),N(X+Z*0.1f),Z*-1.f}),Vector(-14,6,60)});

 if(getenv("OLD"))bmvr::g_CollisionSearch=1;
 int only=argc>1?atoi(argv[1]):-1;int om=argc>2?atoi(argv[2]):-1;g_dump=argc>3;

 if(only==-6||only==-7)return Compare(only==-7,std::max(om,0),argc>3?atoi(argv[3]):2000,argc>4?atoi(argv[4]):0,argc>5?atof(argv[5]):0);
 if(only==-9){ // random scenes: mode, count
  int N0=argc>3?atoi(argv[3]):2000;int I0=argc>4?atoi(argv[4]):0;bool det=getenv("DET")!=nullptr;g_dump=false;
  for(int mode:{0,1}){if(om>=0&&mode!=om)continue;std::mt19937 r;auto u=[&](float a,float b){return a+(b-a)*(float)(r()%100000)/1e5f;};
  int cases=0,unsettled=0,inside=0,jumpy=0,bad=0;double jerk=0,tr=0,trMax=0;float worst=0;int worstI=-1;long frames=0;
  for(int i=I0;i<I0+N0;i++){r.seed(1000+i);g_world.clear();bmvr::g_CrowbarCollisionMode=mode;VR vr;int nb=1+r()%3;Vector ch(-14,6,60);
   for(int b=0;b<nb;b++){int ty=r()%4;Vector c(u(18,40),u(-15,15),u(25,60));float yaw=(r()%3)?u(-45,45):0;
    if(ty==0)BoxBrush(Vector(u(35,60),0,50),Vector(10,200,200),yaw*0.5f);else if(ty==1)BoxBrush(c,Vector(u(0.7f,2),u(0.7f,2),200),yaw);else if(ty==2)BoxBrush(c,Vector(u(0.7f,2),100,u(0.7f,2)),yaw*0.6f);else BoxBrush(c,Vector(u(3,10),u(3,10),u(3,10)),yaw);}
   auto rp=[&](){Vector d=N(Vector(u(0.3f,1),u(-0.7f,0.7f),u(-0.8f,0.9f)));Vector c=N(Vector(u(-1,1),u(-1,1),u(-1,1)));return Pose{Vector(u(-2,22),u(-14,14),u(30,60)),d,c};};
   Pose a=rp(),m=rp(),b=rp();a.p.x=u(-6,2);
   {Vector td;float tl;auto sh=Shape(a,mode,td,tl);if(vr.WeaponShapeHit(sh,a.p,Vector(0,0,1),0,nullptr,nullptr,nullptr)||vr.ArmBlocked(ch,a.p+sh.palm,1))continue;}
   cases++;g_now+=100;double t0=g_now;Vector lp,lt;float late=0,lateMax=0;bool heldEnd=false;
   for(int j=0;j<120*3;j++){double t=j/120.0;g_now=t0+t;Pose q=t<0.6?Mix(a,m,t/0.6):Mix(m,b,(t-0.6)/0.8);
    Vector td;float tl;auto sh=Shape(q,mode,td,tl);Vector P,D,nn(0,0,0);vr.m_WallTraceCount=0;bool h=vr.SolidPoseStep(td,sh,q.p,td,ch,39.37f,P,D,nn);tr+=vr.m_WallTraceCount;trMax=std::max(trMax,(double)vr.m_WallTraceCount);frames++;
    if(!h){P=q.p;D=td;}Vector tip=P+D*tl;if(!std::isfinite(P.x+P.y+P.z+D.x))bad++;
    if(h&&vr.m_SolidPoseStuckMs==0){Vector ax=CrossProduct(td,D);float dg=acosf(std::clamp(td.Dot(D),-1.f,1.f))*57.29578f;bool tn=VectorNormalize(ax)>0.001f&&dg>0.01f;if(vr.WeaponShapeHit(sh,P,ax,tn?dg:0,nullptr,nullptr,nullptr)){auto s2=sh;for(int z=0;z<s2.n;z++)s2.half[z]=std::max(0.02f,s2.half[z]-0.15f);
      bool deep=vr.WeaponShapeHit(s2,P,ax,tn?dg:0,nullptr,nullptr,nullptr,-1,0x7fffffffu)!=0;if(deep)inside++;if(getenv("INS"))printf("  ins case %d t%.3f deep%d arm%d glide%d kept%d\n",i,t,deep,vr.m_SolidPoseArmSince!=0,vr.m_SolidPoseGlide,(P-lp).Length()<1e-5f);}}
    if(det&&t>2.2&&t<2.26)printf("   %.3f held%d hook%d glide%d stuck%d P-q(%.3f %.3f %.3f) ang%.2f n(%.2f %.2f %.2f) tip(%.3f %.3f %.3f)\n",t,h,vr.m_SolidPoseHooked,vr.m_SolidPoseGlide,vr.m_SolidPoseStuckMs!=0,P.x-q.p.x,P.y-q.p.y,P.z-q.p.z,acosf(std::clamp(td.Dot(D),-1.f,1.f))*57.3f,nn.x,nn.y,nn.z,tip.x,tip.y,tip.z);
    if(t>2.2){float e=std::max((P-lp).Length(),(tip-lt).Length());late+=e;lateMax=std::max(lateMax,e);}
    heldEnd=h;lp=P;lt=tip;}
   if(lateMax>0.02f){unsettled++;if(getenv("LIST"))printf("  case %d mode %d max %.3f sum %.2f held%d\n",i,mode,lateMax,late,heldEnd);}if(lateMax>0.2f)jumpy++;jerk+=late;if(late>worst){worst=late;worstI=i;}
  }
  printf("random, %s: %d cases | hand still, bar moves >0.02 u: %d, jumps >0.2 u: %d | mean way per case %.4f u | worst case %d (%.1f u) | frames with the bar inside something %d, not finite %d | traces mean %.0f max %.0f\n",mode?"hybrid":"new",cases,unsettled,jumpy,jerk/cases,worstI,worst,inside,bad,tr/frames,trMax);
   if(mode==0&&getenv("CHECK")&&(unsettled*200>cases||bad)){g_fail++;printf("FAIL random scenes: %d of %d do not settle\n",unsettled,cases);}}
  return g_fail!=0;}
 if(only==-4){g_quiet=true;om=0;only=-2;}   // the moving cases as a check
 if(only==-5){ // still hand, trembling hand
  for(auto&sc:S){Res a=Run(sc,0,0),b=Run(sc,0,1);Check(a.hmax<0.002f&&a.tmax<0.002f,"moves with a still hand, u per frame",sc.name,std::max(a.hmax,a.tmax));Check(b.tmax<0.2f,"jumps with a trembling hand, u",sc.name,b.tmax);}
  printf("still cases %s\n",g_fail?"FAILED":"ok");return g_fail!=0;}
 if(only<=-2){ // moving
  auto wall=[]{BoxBrush(Vector(60,0,50),Vector(20,1000,1000));};auto wall30=[]{BoxBrush(Vector(60,0,50),Vector(20,1000,1000),30);};auto floor=[]{BoxBrush(Vector(0,0,0),Vector(1000,1000,20));};
  auto rail=[]{BoxBrush(Vector(26,0,44),Vector(1,1000,1));};auto corner=[]{BoxBrush(Vector(60,0,50),Vector(20,1000,1000));BoxBrush(Vector(0,-60,50),Vector(1000,50,1000));};auto pole=[]{BoxBrush(Vector(24,-6,50),Vector(1,1,1000));};
  Vector rd(cosf(0.5236f),sinf(0.5236f),0),rt(-rd.y,rd.x,0);
  std::vector<MScene> M;for(float v:{6.f,14.f}){float w=v;
  M.push_back({"along a straight wall",wall,{Vector(28,-20,40),fu,claw},Y*w,ch,false,X*14});
  M.push_back({"up a straight wall",wall,{Vector(28,0,30),fu,claw},Z*w,ch,false,X*14});
  M.push_back({"along a wall at 30 deg",wall30,{Vector(24,0,40),fu,claw},rt*w,Vector(-34,6,50),false,X*30});
  M.push_back({"forward over the floor",floor,{Vector(0,0,18),N(X-Z*0.1f),Z*-1.f},X*w,Vector(-14,6,60),true,Z*-16.f});
  M.push_back({"along a rail, claw caught",rail,{Vector(4,-5,46.6f),X,Z*-1.f},Y*w,Vector(-24,6,60),false,X*-6.f});
  M.push_back({"up a corner",corner,{Vector(28,-8,30),N(X-Y*0.3f+Z*0.4f),claw},Z*w,ch,false,N(X-Y)*18});
  M.push_back({"bar drawn back along a pole",pole,{Vector(14,-12,42),N(X+Z*0.1f),claw},X*(w>20?-4.f:-2.f),ch,false,Y*-14});}
  M.push_back({"strafe along a wall",wall,{Vector(28,-40,40),fu,claw},Y*190,ch,true,X*14});
  M.push_back({"strafe at a corner's wall 30",wall30,{Vector(24,0,40),fu,claw},rt*60,Vector(-34,6,50),true,X*30});
  M.push_back({"walk with the bar on the floor",floor,{Vector(0,0,18),N(X-Z*0.1f),Z*-1.f},X*150,Vector(-14,6,60),true,Z*-16.f});
  for(auto&m:M)for(int k:{0,1,2})if(om<0||k==om){Move(m,k,only==-3?0:1,120);
   if(g_quiet){bool claw=strstr(m.name,"claw")!=nullptr;Check(claw?g_lag<6.f:g_lag<0.1f,"trails the hand, u",m.name,g_lag);Check(g_step<0.2f,"jumps while the hand moves evenly, u",m.name,g_step);}}
  if(g_quiet)printf("moving cases %s\n",g_fail?"FAILED":"ok");return g_fail!=0;}

 printf("%-34s %-7s| still hand: hand/tip u per frame, deg | trembling: hand/tip u per frame (max), deg, range | off  ang held hook traces\n","","");
 for(size_t i=0;i<S.size();i++){if(only>=0&&(int)i!=only)continue;
  for(int m:{0,1,2}){if(om>=0&&m!=om)continue;Res a=Run(S[i],m,0),b=Run(S[i],m,1);
   printf("%2zu %-31s %-7s| %.4f %.4f %.3f | %.4f(%.2f) %.4f(%.2f) %.3f %.2f | %.1f %.1f %.0f%% %.0f%% %.0f%s\n",i,S[i].name,m==0?"new":m==1?"hybrid":"old",a.hj,a.tj,a.aj,b.hj,b.hmax,b.tj,b.tmax,b.aj,b.range,b.off,b.ang,100.f*b.held/(b.n+1),100.f*b.hooked/(b.n+1),b.traces,b.letgo?" LETGO":"");}}
}
