// The display: replaces the vendor's libdisplay_composer_vdi_impl. One screen, whose frames go to Android as shared buffers, without a copy (native/screen.cc, protocol/disp.h).
// A single full-screen layer is shown directly. Several (the user interface and videos below it) are put together by Android. What it cannot do
// (rotated layers) goes back to render_service for GPU composition.
#include "link.h"
#include "ohos.h"
enum { OK=0, FAIL=-1, BAD=-3, UNSUPPORTED=-5 }; enum { CLIENT=0, DEVICE=1 };
#define LOG(l,...) HiLogPrint(3,l,0xD001400,"mshdisp",__VA_ARGS__)
struct Rect { int x,y,w,h; };
struct Mode { int w,h; u32 rate; int id; }; struct ModeExt { int w,h; u32 rate; int id; u64 group; };
struct Cap { u64 name[3]; int type; u32 phyw,phyh,layers,virt; bool wb; u32 nprop; Vec<u64> props; };
struct Layer { bool used,wanted_client,told; int type; Rect dst,crop; u32 z; int fence; NB nb; bool has; int last; u32 alpha,blend,color; int tr; float over; };
enum { MAXL=12 }; struct Frame { NB nb; int fence; u64 seq; u32 n; PL l[MAXL]; int fences[MAXL]; float over[MAXL]; }; // over: disp.h
typedef void(*vblank_t)(u32,u64,void*); typedef void(*hot_t)(u32,bool,void*); typedef void(*mode_t_)(u32,u64,void*);
static int SW=3120,SH=2080,HZ=60,DPI=264; static pthread_mutex_t M=PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t CV=PTHREAD_COND_INITIALIZER; static bool started;
static Layer L[65]; static NB fb; static int fbfence=-1; static bool hasfb,use_layer; static u32 shown,nstack,stack[MAXL]; static u32 power=0,light=255; static Frame Qf[16]; static u32 qh,qt; static vblank_t vb; static void*vbd; static bool vson; static u32 vseq; static u64 frames;
// The service copies every fence it gets from here into its answer and leaves the original open: two a frame, so after 16384 frames the process had no
// file numbers left, no frame could be committed and the screen flickered between old buffers. So the fences are closed here, 16 frames after they were
// handed out, and only if the number still is that very fence (the kernel names it "...-SEQ").
struct SyncInfo { char name[32]; int status; u32 flags,n,pad; u64 p; }; static struct Given { int fd; u64 seq,at; } given[256]; static u32 gh,gt;
// This kernel's name is longer than the field, so the number is cut off, and a finished fence has another name altogether: by the name nothing was ever closed, and after
// some minutes of use the file numbers ran out.
// So every fence gets a mark of its own when it is handed out: the signal number of its open file (F_SETSIG), which nothing uses.
static int mark(u64 seq){ return 33+(int)(seq%30); }
static bool is_fence(int fd,u64 seq,int*status){ SyncInfo i; memset(&i,0,sizeof i); if(ioctl(fd,_IOWR('>',4,SyncInfo),&i)){ pollfd p={fd,POLLIN,0}; *status=poll(&p,1,0)>0&&(p.revents&POLLIN)?1:0; return true; } // not a sync file: our JM timeline fence is an eventfd (link.h), readable once seq_done() signalled it
 if(fcntl(fd,11)!=mark(seq))return false; *status=i.status; return true; }
static void reap(){ while(gt!=gh){ Given&g=given[gt&255]; int st=0; if(gh-gt<250&&g.at+16>frames)return; if(is_fence(g.fd,g.seq,&st)){ if(!st&&gh-gt<250)return; close(g.fd); } gt++; } }
static int hand(u64 seq){ reap();
  int fd=seq_fd(seq); if(fd<0)return fd;
  fcntl(fd,10,mark(seq));
  given[gh++&255]={fd,seq,frames}; return fd; } // M is held
// The Android app shows the buffers themselves; the fences of the drawings go with them, nobody waits here. Its answers: a beat for every refresh and the number of the latest frame on the screen.
static u64 vsync_last;
static void put(DMsg&m,const PL&p,int fence,int*fds,int&nf){ DLayer&d=m.l[m.n++]; memset(&d,0,sizeof d); d.ino=p.nb.off; memcpy(d.dst,p.dst,16); memcpy(d.crop,p.crop,16); d.alpha=(float)p.alpha/255; d.fmt=p.nb.fmt; d.flags=p.flags|(p.blend==0||p.nb.fmt==11||p.nb.fmt==3?2:0); d.color=p.color; d.fence=-1; if(fence>=0){ d.fence=nf; fds[nf++]=fence; } }
static void*show(void*){ pthread_mutex_lock(&M); for(;;){ while(qh==qt)pthread_cond_wait(&CV,&M); Frame f=Qf[qt&15]; pthread_mutex_unlock(&M); DMsg m; memset(&m,0,D_HEAD); m.type=D_SHOW; m.seq=f.seq; int fds[D_MAXL+1],nf=0;
  if(f.n)for(u32 i=0;i<f.n;i++){ put(m,f.l[i],f.fences[i],fds,nf); m.l[m.n-1].over=f.over[i]; } else { PL p; memset(&p,0,sizeof p); p.nb=f.nb; p.dst[2]=SW; p.dst[3]=SH; p.crop[2]=(int)f.nb.w; p.crop[3]=(int)f.nb.h; p.alpha=255; p.flags=2; put(m,p,f.fence,fds,nf); m.l[0].over=f.over[0]; }
  if(!d_send(X.s,m,D_HEAD+m.n*sizeof(DLayer),fds,nf))seq_done(f.seq); for(int i=0;i<nf;i++)close(fds[i]); pthread_mutex_lock(&M); qt++; pthread_cond_broadcast(&CV); } return nullptr; }
static void tick(u64 t){ pthread_mutex_lock(&M); vsync_last=now(); auto f=vson?vb:nullptr; auto d=vbd; u32 s=++vseq; pthread_mutex_unlock(&M); if(f)f(s,t,d); }
static void*answers(void*){ DMsg m; while(d_recv(X.s,m,nullptr)){ if(m.type==D_VSYNC)tick(m.seq); else if(m.type==D_DONE)seq_done(m.seq); } LOG(6,"the app is gone"); for(;;){ seq_done(X.submits); usleep(100000); } return nullptr; }
static void*beat(void*){ for(;;){ usleep(50000); if(now()-vsync_last>200000000ull)tick(now()); } return nullptr; } // nothing on the screen: slowly on
static int start(){ pthread_mutex_lock(&M); for(int i=0;!started&&i<50;i++){ if(!up()||!fences()){ usleep(100000); continue; } DMsg m; memset(&m,0,D_HEAD); m.type=D_DISPLAY; if(!d_send(X.s,m,D_HEAD,nullptr,0)||!d_recv(X.s,m,nullptr)||m.type!=D_HELLO)break; SW=m.w; SH=m.h; HZ=m.hz; DPI=m.dpi; started=true; pthread_t t; pthread_create(&t,0,show,0); pthread_create(&t,0,answers,0); pthread_create(&t,0,beat,0); LOG(4,"display %{public}dx%{public}d at %{public}d Hz",SW,SH,HZ); } bool r=started; pthread_mutex_unlock(&M); if(!r)LOG(6,"no display: socket %{public}d, fences %{public}u",X.s,X.tl); return r?OK:FAIL; }
#define DEV if(dev)return BAD
#define LAY(i) if(dev||!(i)||(i)>64||!L[i].used)return BAD; Layer&l=L[i]
struct Guard { Guard(){ pthread_mutex_lock(&M); } ~Guard(){ pthread_mutex_unlock(&M); } };
EXPORT int RegHotPlugCallback(hot_t cb,void*d){ if(start())return FAIL; if(cb)cb(0,true,d); return OK; }
EXPORT int RegRefreshCallback(void*,void*){ return OK; } EXPORT int RegHwcEventCallback(void*,void*){ return OK; } EXPORT int RegSeamlessChangeCallback(void*,void*){ return OK; } EXPORT int RegDisplayVBlankIdleCallback(void*,void*){ return OK; }
EXPORT int RegDisplayVBlankCallback(u32 dev,vblank_t cb,void*d){ DEV; Guard g; vb=cb; vbd=d; pthread_cond_broadcast(&CV); return OK; }
EXPORT int SetDisplayVsyncEnabled(u32 dev,bool on){ DEV; Guard g; vson=on; pthread_cond_broadcast(&CV); return OK; }
EXPORT int WaitForVBlank(u32 dev,u64*ns){ DEV; if(ns)*ns=now(); return OK; }
EXPORT int InitDisplay(u32 dev){ DEV; return start(); } EXPORT int DeinitDisplay(u32 dev){ DEV; return OK; }
EXPORT int GetDisplayCapability(u32 dev,Cap&c){ DEV; c.type=1; c.phyw=(u32)(SW*254/(DPI*10)); c.phyh=(u32)(SH*254/(DPI*10)); c.layers=12; c.virt=0; c.wb=false; c.nprop=0; return OK; }
EXPORT int GetDisplaySupportedModes(u32 dev,Vec<Mode>&v){ DEV; v.resize(1); v.b[0]={SW,SH,(u32)HZ,0}; return OK; }
EXPORT int GetDisplaySupportedModesExt(u32 dev,Vec<ModeExt>&v){ DEV; v.resize(1); v.b[0]={SW,SH,(u32)HZ,0,0}; return OK; }
EXPORT int GetDisplayMode(u32 dev,u32&m){ DEV; m=0; return OK; } EXPORT int SetDisplayMode(u32 dev,u32 m){ DEV; return m?BAD:OK; }
EXPORT int SetDisplayModeAsync(u32 dev,u32 m,mode_t_ cb,void*d){ DEV; if(m)return BAD; if(cb)cb(0,now(),d); return OK; } EXPORT int GetDisplayVBlankPeriod(u32 dev,u64&p){ DEV; p=1000000000ull/HZ; return OK; }
EXPORT int GetDisplayPowerStatus(u32 dev,u32&s){ DEV; s=power; return OK; } EXPORT int SetDisplayPowerStatus(u32 dev,u32 s){ DEV; power=s;
 DMsg m; memset(&m,0,D_HEAD); m.type=D_POWER; m.n=s; d_send(X.s,m,D_HEAD,nullptr,0); // the app then offers to wake it
 return OK; }
 EXPORT int GetPanelPowerStatus(u32 dev,u32&s){ DEV; s=0; return OK; }
EXPORT int GetDisplayBacklight(u32 dev,u32&v){ DEV; v=light; return OK; } EXPORT int SetDisplayBacklight(u32 dev,u32 v){ DEV; if(v!=light){ light=v; if(started){ DMsg m; memset(&m,0,D_HEAD); m.type=D_LIGHT; m.n=v; d_send(X.s,m,D_HEAD,nullptr,0); } } return OK; }
EXPORT int GetDisplayProperty(u32 dev,u32,u64&v){ DEV; v=0; return UNSUPPORTED; } EXPORT int SetDisplayProperty(u32 dev,u32,u64){ DEV; return OK; } EXPORT int GetDisplayConnectionType(u32 dev,u32&t){ DEV; t=0; return OK; } // 0: built-in
EXPORT int GetDisplaySupportedColorGamuts(u32 dev,Vec<int>&v){ DEV; v.resize(1); v.b[0]=4; return OK; } // sRGB
EXPORT int SetDisplayColorGamut(u32 dev,int){ DEV; return OK; } 
// HDR: HarmonyOS draws everything ordinary darker, so that there is room above it, and tells with every picture by how much (SDRBrightnessRatio). The app passes that on, and Android makes the white of the picture so much brighter than
// its own; what the panel cannot give is cut off at the top, never in what is ordinary.
struct HdrCap { u32 n; Vec<int> f; float most,average,least; }; struct Str { u8 b[24]; const char*c()const{ return b[0]&1?*(const char*const*)(b+16):(const char*)b+1; } }; // Str: libc++'s std::string, short ones inside
EXPORT int GetHDRCapabilityInfos(u32 dev,HdrCap&c){ DEV; static const int k[]={2,3,5}; c.f.resize(3); for(int i=0;i<3;i++)c.f.b[i]=k[i]; c.n=3; c.most=1600; c.average=600; c.least=0; return OK; } // HDR10, HLG, Vivid
EXPORT int GetSupportedLayerPerFrameParameterKey(Vec<Str>&v){ static const char k[]="SDRBrightnessRatio"; v.resize(1); memset(&v.b[0],0,24); v.b[0].b[0]=(u8)((sizeof k-1)*2); memcpy(v.b[0].b+1,k,sizeof k); return OK; }

EXPORT int GetDisplayClientTargetProperty(u32 dev,int&fmt,int&space){ DEV; fmt=12; space=0; return OK; }
EXPORT int SetDisplayClientCrop(u32 dev,const Rect&){ DEV; return OK; } EXPORT int SetDisplayClientDamage(u32 dev,const void*){ DEV; return OK; } EXPORT int SetDisplayPerFrameParameter(u32,...){ return OK; } EXPORT int SetDisplayConstraint(u32,...){ return OK; } EXPORT int SetDisplayActiveRegion(u32,...){ return OK; }
EXPORT int CreateLayer(u32 dev,const int*info,u32&id){ DEV; Guard g; for(u32 i=1;i<=64;i++)if(!L[i].used){ memset(&L[i],0,sizeof L[i]); L[i].used=true; L[i].fence=-1; L[i].type=DEVICE; L[i].alpha=255; L[i].blend=3; id=i; (void)info; return OK; } return FAIL; }
EXPORT int DestroyLayer(u32 dev,u32 i){ Guard g; LAY(i); if(l.fence>=0)close(l.fence); l.used=false; l.fence=-1; return OK; }
EXPORT int SetLayerBuffer(u32 dev,u32 i,const BufferHandle&h,int fence){ Guard g; LAY(i); if(l.fence>=0)close(l.fence); l.fence=fence; l.has=nb_from(&h,&l.nb); return OK; }
EXPORT int SetLayerCompositionType(u32 dev,u32 i,int t){ Guard g; LAY(i); l.type=t; return OK; }
EXPORT int SetLayerRegion(u32 dev,u32 i,const Rect&r){ Guard g; LAY(i); l.dst=r; return OK; } EXPORT int SetLayerCrop(u32 dev,u32 i,const Rect&r){ Guard g; LAY(i); l.crop=r; return OK; } EXPORT int SetLayerZorder(u32 dev,u32 i,u32 z){ Guard g; LAY(i); l.z=z; return OK; }
struct Alpha{ bool global,pixel; u8 a0,a1,g; }; EXPORT int SetLayerAlpha(u32 dev,u32 i,const Alpha&a){ Guard g; LAY(i); l.alpha=a.global?a.g:255; return OK; } EXPORT int SetLayerBlendType(u32 dev,u32 i,int b){ Guard g; LAY(i); l.blend=(u32)b; return OK; } EXPORT int SetLayerColor(u32 dev,u32 i,const u32&c){ Guard g; LAY(i); memcpy(&l.color,&c,4); return OK; } EXPORT int SetLayerTransformMode(u32 dev,u32 i,int t){ Guard g; LAY(i); l.tr=t; return OK; }
#define ACCEPT(n) EXPORT int n(u32 dev,u32 i,...){ Guard g; LAY(i); (void)l; return OK; }
ACCEPT(SetLayerVisibleRegion) ACCEPT(SetLayerDirtyRegion)  ACCEPT(SetLayerMaskInfo) ACCEPT(SetLayerPreMulti)  ACCEPT(SetLayerCompression) ACCEPT(SetLayerColorKey) ACCEPT(SetLayerPalette)
EXPORT int SetLayerPerFrameParameter(u32 dev,u32 i,const Str&key,const Vec<u8>&v){ Guard g; LAY(i); float r; if(strcmp(key.c(),"SDRBrightnessRatio")||v.size()<4)return OK; memcpy(&r,v.b,4); float o=r>.05f&&r<.999f?1/r:0; if(o!=l.over){ static u32 said; if(said++<40)LOG(5,"layer %{public}u: white %{public}d%% above",i,(int)((o?o-1:0)*100)); } l.over=o; return OK; }
EXPORT int SetDisplayClientBuffer(u32 dev,const BufferHandle&h,int fence){ DEV; Guard g; if(fbfence>=0)close(fbfence); fbfence=fence; hasfb=nb_from(&h,&fb); return OK; }
static bool shows(const NB&n){ return d_screen(n.fmt,n.usage); }
static bool full(const Layer&l){ return !l.dst.x&&!l.dst.y&&l.dst.w==SW&&l.dst.h==SH&&(!l.crop.w||(!l.crop.x&&!l.crop.y&&l.crop.w==(int)l.nb.w&&l.crop.h==(int)l.nb.h)); }
EXPORT int PrepareDisplayLayers(u32 dev,bool&flush){ DEV; Guard g; nstack=0; bool ok=true; for(u32 i=1;i<=64&&ok;i++){ Layer&l=L[i]; if(!l.used||(l.type==DEVICE&&!l.has))continue; bool plain=l.type==7; if(l.type==CLIENT||l.type==5||l.type==6||l.tr>3||(!plain&&(!l.has||!shows(l.nb)))||nstack==MAXL){ ok=false; break; } u32 k=nstack++; while(k&&L[stack[k-1]].z>l.z){ stack[k]=stack[k-1]; k--; } stack[k]=i; }
  if(!nstack)ok=false; if(!ok)nstack=0; static u64 sig; u64 h=ok; for(u32 i=1;i<=64;i++)if(L[i].used){ Layer&l=L[i]; h=h*1000003+(u64)(l.type*64+l.has*32+l.tr)*131+l.nb.fmt+l.z*977+(u64)l.dst.w*7+(u64)l.dst.h; } if(h!=sig){ sig=h; static int said; if(said++<60)for(u32 i=1;i<=64;i++)if(L[i].used){ Layer&l=L[i]; LOG(5,"%{public}s layer %{public}u z %{public}u type %{public}d fmt %{public}u buf %{public}ux%{public}u at %{public}d,%{public}d %{public}dx%{public}d crop %{public}dx%{public}d turn %{public}d alpha %{public}u blend %{public}u has %{public}d",ok?"mac":"guest",i,l.z,l.type,l.nb.fmt,l.nb.w,l.nb.h,l.dst.x,l.dst.y,l.dst.w,l.dst.h,l.crop.w,l.crop.h,l.tr,l.alpha,l.blend,l.has); } }
  use_layer=ok; shown=0; if(ok&&nstack==1){ Layer&l=L[stack[0]]; if(l.type!=7&&!l.tr&&full(l)&&l.alpha==255&&(l.nb.fmt<24||l.nb.fmt==34||l.nb.fmt==39)){ shown=stack[0]; nstack=0; } } for(u32 i=1;i<=64;i++)L[i].wanted_client=L[i].used&&!ok&&L[i].type!=CLIENT; flush=!ok; return OK; }
EXPORT int GetDisplayCompChange(u32 dev,Vec<u32>&ids,Vec<int>&types){ DEV; Guard g; u32 n=0; for(u32 i=1;i<=64;i++)n+=L[i].wanted_client; ids.resize(n); types.resize(n); n=0; for(u32 i=1;i<=64;i++)if(L[i].wanted_client){ ids.b[n]=i; types.b[n++]=CLIENT; } return OK; }
EXPORT int Commit(u32 dev,int&fence){ DEV; fence=-1; pthread_mutex_lock(&M); Frame f={}; f.fence=-1; if(use_layer&&nstack){ for(u32 i=0;i<nstack;i++){ Layer&l=L[stack[i]]; PL&p=f.l[f.n]; if(!l.used)continue; p.nb=l.nb; p.dst[0]=l.dst.x; p.dst[1]=l.dst.y; p.dst[2]=l.dst.w; p.dst[3]=l.dst.h; p.crop[0]=l.crop.x; p.crop[1]=l.crop.y; p.crop[2]=l.crop.w?l.crop.w:(int)l.nb.w; p.crop[3]=l.crop.h?l.crop.h:(int)l.nb.h; p.alpha=l.alpha; p.blend=l.blend; p.flags=(l.type==7)|((u32)l.tr&3)<<2; p.color=l.color; f.over[f.n]=l.over; f.fences[f.n++]=l.fence; l.fence=-1; } if(f.n)f.nb=f.l[0].nb; else { pthread_mutex_unlock(&M); return OK; } }
  else if(use_layer&&shown&&L[shown].used&&L[shown].has){ f.nb=L[shown].nb; f.over[0]=L[shown].over; f.fence=L[shown].fence; L[shown].fence=-1; } else if(hasfb){ f.nb=fb; for(u32 i=1;i<=64;i++)if(L[i].used&&L[i].over>f.over[0])f.over[0]=L[i].over; f.fence=fbfence; fbfence=-1; } else { pthread_mutex_unlock(&M); return OK; }
  while(qh-qt==16)pthread_cond_wait(&CV,&M); f.seq=++X.submits; Qf[qh++&15]=f; if(!frames++)LOG(5,"first frame %{public}ux%{public}u format %{public}u",f.nb.w,f.nb.h,f.nb.fmt); pthread_cond_broadcast(&CV); fence=hand(f.seq); pthread_mutex_unlock(&M); return OK; }
// the buffer shown before is free once the frame of the latest commit is on the screen
EXPORT int GetDisplayReleaseFence(u32 dev,Vec<u32>&ids,Vec<int>&fds){ DEV; pthread_mutex_lock(&M); u32 n=0,k[64]; for(u32 i=1;i<=64;i++)if(L[i].used&&L[i].has)k[n++]=i; u64 s=X.submits; ids.resize(n); fds.resize(n); for(u32 i=0;i<n;i++){ ids.b[i]=k[i]; fds.b[i]=hand(s); } pthread_mutex_unlock(&M); return OK; }
#define NOPE(n) EXPORT int n(...){ return UNSUPPORTED; }
NOPE(CreateVirtualDisplay) NOPE(DestroyVirtualDisplay) NOPE(SetVirtualDisplayBuffer) NOPE(FastPresent) NOPE(GetDisplayIdentificationData) NOPE(GetDisplayVCPFeature) NOPE(SetDisplayVCPFeature) NOPE(GetHardwareCursorStats) NOPE(EnableHardwareCursorStats) NOPE(UpdateHardwareCursor) NOPE(SetTunnelLayerBuffer) NOPE(SetTunnelLayerId) NOPE(SetTunnelLayerPosition) NOPE(SetTunnelLayerProperty) NOPE(CommitTunnelLayer) NOPE(SetDisplayOverlayResolution) NOPE(GetLayerColor) NOPE(GetLayerAlpha) NOPE(GetLayerSize) NOPE(GetLayerColorKey) NOPE(GetLayerPalette) NOPE(GetLayerCompression) NOPE(SetLayerReadback) NOPE(InvokeLayerCmd) NOPE(GetDumpInfo) NOPE(UpdateConfig)
