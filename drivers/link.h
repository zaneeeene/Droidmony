// Buffers come from the Android app (those that can be shown) or from the kernel's dma-buf heap;
// fences are from a KGSL timeline or sync source (Adreno) or from a clock of our own (Mali, kbase.h), real sync files that the GPU and Android understand.
#pragma once
#include "disp.h"
#include "kbase.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/eventfd.h>
#include <sys/un.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#include <dlfcn.h>
#ifdef SYSTEM_NEW
void*operator new(size_t n); void operator delete(void*p)noexcept;
#else
void*operator new(size_t n){ return calloc(1,n); } void operator delete(void*p)noexcept{ free(p); } void operator delete(void*p,size_t)noexcept{ free(p); }
#endif
#define EXPORT extern "C" __attribute__((visibility("default")))
struct Lock { u32 v=0; void lock(){ for(int i=0;__atomic_exchange_n(&v,1,__ATOMIC_ACQUIRE);i++)if(i>200)sched_yield(); } void unlock(){ __atomic_store_n(&v,0,__ATOMIC_RELEASE); } };
struct NB { u32 id; u64 off,size; u32 w,h,stride,fmt; u64 usage; }; // off: the inode, which names a dma-buf in every process
struct PL { NB nb; int dst[4],crop[4]; u32 alpha,blend,flags,color; };
struct BufferHandle { int fd,width,stride,height,size,format; u64 usage; void*virAddr; u64 phyAddr; u32 reserveFds,reserveInts; int reserve[]; };
// KGSL SYNCSOURCE_CREATE, CREATE_FENCE and SIGNAL_FENCE use these layouts.
struct SyncSource { u32 id,pad[3]; };
struct SourceFence { u32 id; int fd; u32 pad[4]; };
struct PendingFence { u64 seq; int fd; PendingFence*next; };
struct Ctx { int s=-1,kgsl=-1; Kbase mali; u32 tl=0; bool use_source=false; u32 source_id=0; PendingFence*pending=nullptr; u64 submits=0,done=0; int swfd[128]; u64 swseq[128]; u32 swat=0; }; static Ctx X; static Lock Xl; // swseq/swfd: our own timeline fences (see fences())
static u64 now(){ timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec*1000000000ull+t.tv_nsec; }
static bool d_send(int s,const DMsg&m,size_t n,const int*fds,int nf){ iovec v={(void*)&m,n}; alignas(8) char c[CMSG_SPACE(4*(D_MAXL+1))]; msghdr h; memset(&h,0,sizeof h); h.msg_iov=&v; h.msg_iovlen=1; if(nf){ memset(c,0,sizeof c); h.msg_control=c; h.msg_controllen=CMSG_SPACE(4*nf); cmsghdr*q=CMSG_FIRSTHDR(&h); q->cmsg_level=SOL_SOCKET; q->cmsg_type=SCM_RIGHTS; q->cmsg_len=CMSG_LEN(4*nf); memcpy(CMSG_DATA(q),fds,4*nf); } ssize_t r; do r=sendmsg(s,&h,MSG_NOSIGNAL); while(r<0&&errno==EINTR); return r==(ssize_t)n; }
static bool d_recv(int s,DMsg&m,int*fd){ iovec v={&m,sizeof m}; alignas(8) char c[CMSG_SPACE(16)]; msghdr h; memset(&h,0,sizeof h); h.msg_iov=&v; h.msg_iovlen=1; h.msg_control=c; h.msg_controllen=sizeof c; ssize_t r; do r=recvmsg(s,&h,MSG_CMSG_CLOEXEC); while(r<0&&errno==EINTR); if(fd)*fd=-1; if(r<(ssize_t)D_HEAD)return false; for(cmsghdr*q=CMSG_FIRSTHDR(&h);q;q=CMSG_NXTHDR(&h,q))if(q->cmsg_type==SCM_RIGHTS){ int f; memcpy(&f,CMSG_DATA(q),4); if(fd)*fd=f; else close(f); } return true; }
static int d_connect(){ int s=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0); if(s<0)return -1; sockaddr_un a; memset(&a,0,sizeof a); a.sun_family=AF_UNIX; strcpy(a.sun_path,MSHDISP); if(connect(s,(sockaddr*)&a,offsetof(sockaddr_un,sun_path)+strlen(MSHDISP)+1)){ close(s); return -1; } return s; }
static bool up(){ if(X.s>=0)return true; Xl.lock(); if(X.s<0)X.s=d_connect(); Xl.unlock(); return X.s>=0; }
static bool nb_from(const BufferHandle*h,NB*n){ struct stat st; if(!h||h->fd<0||fstat(h->fd,&st))return false; *n=NB{1,(u64)st.st_ino,(u64)h->size,(u32)h->width,(u32)h->height,(u32)h->stride,(u32)h->format,h->usage}; return true; }
// ---- fences ----
struct KtCreate { u64 seqno; u32 id,pad; }; struct KtVal { u64 seqno; u32 tl,pad; }; struct KtSignal { u64 p; u32 count,size; }; struct KtGet { u64 seqno; u32 tl; int fd; };
// Older KGSL kernels have independent sync files instead of timelines.
// The display handshake runs under the composer's lock before any frames.
static bool fences(){
  if(X.tl||X.use_source||X.mali.fd>=0)return true;
  if(X.kgsl<0)X.kgsl=open("/dev/kgsl-3d0",O_RDWR|O_CLOEXEC);
  if(X.kgsl<0){
    if(kb_start(X.mali))return true;
    // msh: job-manager Mali whose kernel refuses the JM handshake in kb_start (MT6833 r38, step>=2 = device opened): timeline fences become userspace eventfds, created in seq_fd and signalled in seq_done; PanVK's JM backend waits on foreign fences on the CPU.
    if(X.mali.step>=2){ X.mali.fd=-2; X.tl=~0u; return true; }
    return false;
  }
  KtCreate timeline={};
  if(!ioctl(X.kgsl,_IOWR(9,0x58,KtCreate),&timeline)){
    X.tl=timeline.id;
    return X.tl!=0;
  }
  if(errno!=ENOTTY&&errno!=EINVAL&&errno!=EOPNOTSUPP&&errno!=ENOSYS)return false;
  SyncSource source={};
  if(ioctl(X.kgsl,_IOWR(9,0x40,SyncSource),&source))return false;
  X.source_id=source.id; X.use_source=true;
  return true;
}
// One private fd per frame, a duplicate for each layer.
// Xl is held from the done check until the fence is queued. Otherwise a
// completion arriving during creation could leave a fence waiting forever.
static int source_fd(u64 seq){
  for(auto*p=X.pending;p;p=p->next)if(p->seq==seq)return fcntl(p->fd,F_DUPFD_CLOEXEC,0);
  auto*p=(PendingFence*)malloc(sizeof(PendingFence));
  if(!p)return -1;
  SourceFence f={X.source_id,-1,{}};
  if(ioctl(X.kgsl,_IOWR(9,0x42,SourceFence),&f)||f.fd<0){ free(p); return -1; }
  fcntl(f.fd,F_SETFD,FD_CLOEXEC);
  *p={seq,f.fd,X.pending}; X.pending=p;
  return fcntl(f.fd,F_DUPFD_CLOEXEC,0);
}
// D_DONE can skip frames. Retry transient failures on the next acknowledgement.
static void source_done(){
  for(auto**at=&X.pending;*at;){
    auto*p=*at;
    if(p->seq>X.done){ at=&p->next; continue; }
    SourceFence f={X.source_id,p->fd,{}};
    int r;
    do r=ioctl(X.kgsl,_IOWR(9,0x43,SourceFence),&f); while(r<0&&errno==EINTR);
    if(r<0&&errno!=EBADF&&errno!=EINVAL){ at=&p->next; continue; }
    *at=p->next; close(p->fd); free(p);
  }
}
static int seq_fd(u64 seq){
  if(__atomic_load_n(&X.done,__ATOMIC_ACQUIRE)>=seq)return -1;
  if(X.mali.fd==-2){
    Xl.lock();
    int fd=-1;
    if(seq>X.done){
      int e=eventfd(0,EFD_CLOEXEC);
      int o=e>=0?fcntl(e,F_DUPFD_CLOEXEC,0):-1;
      if(o>=0){ u32 i=X.swat++&127; if(X.swseq[i])close(X.swfd[i]); X.swseq[i]=seq; X.swfd[i]=o; fd=e; }
      else if(e>=0)close(e);
    }
    Xl.unlock();
    return fd;
  }
  if(X.mali.fd>=0||X.use_source){
    Xl.lock();
    int fd=-1;
    if(seq>X.done)fd=X.mali.fd>=0?kb_fence(X.mali,seq):source_fd(seq);
    Xl.unlock();
    return fd;
  }
  KtGet g={seq,X.tl,-1}; if(ioctl(X.kgsl,_IOWR(9,0x5C,KtGet),&g))return -1; return g.fd;
}
static void seq_done(u64 seq){
  Xl.lock();
  bool on=seq>X.done;
  if(on)__atomic_store_n(&X.done,seq,__ATOMIC_RELEASE);
  if(on&&X.mali.fd>=0)kb_done(X.mali,seq);
  if(on&&X.mali.fd==-2)for(int i=0;i<128;i++)if(X.swseq[i]&&X.swseq[i]<=seq){ u64 v=1; ssize_t r=write(X.swfd[i],&v,sizeof v); (void)r; close(X.swfd[i]); X.swseq[i]=0; X.swfd[i]=0; }
  if(X.use_source)source_done();
  Xl.unlock();
  if(on&&X.kgsl>=0&&X.tl){ KtVal v={seq,X.tl,0}; KtSignal s={(u64)&v,1,sizeof v}; ioctl(X.kgsl,_IOW(9,0x5B,KtSignal),&s); }
}
// ---- buffers ----
struct HeapAlloc { u64 len; u32 fd,fd_flags; u64 heap_flags; };
// Older Android kernels expose the system heap through ION. Heap IDs vary by device.
struct IonHeap { char name[32]; u32 type,id,reserved[3]; };
struct IonQuery { u32 count,pad; u64 heaps; u32 reserved[2]; };
struct IonAlloc { u64 len; u32 mask,flags,fd,pad; };
static int open_heap(u32&mask){
  int h=open("/dev/dma_heap/system",O_RDONLY|O_CLOEXEC);
  if(h>=0||errno!=ENOENT)return h;
  h=open("/dev/ion",O_RDONLY|O_CLOEXEC);
  if(h<0)return -1;
  IonHeap heaps[32]={}; IonQuery q={32,0,(u64)heaps,{}};
  if(!ioctl(h,_IOWR('I',8,IonQuery),&q)){
    for(u32 i=0;i<q.count&&i<32;i++){
      if(heaps[i].id<32&&!strncmp(heaps[i].name,"system",32)){
        mask=1u<<heaps[i].id; return h;
      }
    }
    errno=ENODEV;
  }
  int e=errno; close(h); errno=e; return -1;
}
static int heap_alloc(u64 n){
  static int h=-1; static u32 mask=0; static Lock lock;
  lock.lock(); if(h<0)h=open_heap(mask); int fd=h; lock.unlock();
  if(fd<0)return -1;
  n=(n+4095)&~4095ull;
  if(mask){
    IonAlloc a={n,mask,1,0,0}; // ION_FLAG_CACHED, paired with cpu_sync
    return ioctl(fd,_IOWR('I',0,IonAlloc),&a)?-1:(int)a.fd;
  }
  HeapAlloc a={n,0,O_RDWR|O_CLOEXEC,0};
  return ioctl(fd,_IOWR('H',0,HeapAlloc),&a)?-1:(int)a.fd;
}
static int ask_alloc(DMsg&m){ if(!up())return -1; int fd=-1; static Lock l; l.lock(); bool ok=d_send(X.s,m,D_HEAD,nullptr,0)&&d_recv(X.s,m,&fd)&&fd>=0; l.unlock(); return ok?fd:-1; }
static int plain_alloc(u64 n){ int fd=heap_alloc(n); if(fd>=0)return fd; DMsg m; memset(&m,0,D_HEAD); m.type=D_PLAIN; m.size=(n+4095)&~4095ull; return ask_alloc(m); }
static int screen_alloc(u32 w,u32 h,u32 fmt,u64 usage,u32 stride,u64 size){ if(!d_screen(fmt,usage))return -1; DMsg m; memset(&m,0,D_HEAD); m.type=D_ALLOC; m.w=(int)w; m.h=(int)h; m.fmt=fmt; m.usage=usage; m.stride=stride; m.size=size; return ask_alloc(m); }
static void screen_free(int fd,u32 fmt,u64 usage){ struct stat st; if(X.s<0||!d_screen(fmt,usage)||fstat(fd,&st))return; DMsg m; memset(&m,0,D_HEAD); m.type=D_FREE; m.seq=(u64)st.st_ino; d_send(X.s,m,D_HEAD,nullptr,0); }
struct BufSync { u64 flags; }; static void cpu_sync(int fd,bool end){ BufSync s={3ull|(end?4:0)}; ioctl(fd,_IOW('b',0,BufSync),&s); }
