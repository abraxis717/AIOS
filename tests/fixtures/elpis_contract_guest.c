/* Stands in for the published Elpis cognitive host, to try the way it wants to be started
   and spoken to. It is not that program, shares no code with it and knows nothing: it was
   written from the published contract (docs/elpis-compatibility.md), checks for itself what
   that one's guard checks, and answers INSPECT and STATUS with made-up numbers.

   It takes no arguments, because that one takes none. The environment tells it what to leave
   out where a machine cannot provide it, and which mistakes to make:
     SKIP=identity,resources,landlock     BEHAVE=...     TICKS=n */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static const char *skip,*behave;
static int is(const char *s){return !strcmp(behave,s);}
static void need(int ok,const char *what){if(!ok){dprintf(2,"CONTRACT NOT MET: %s\n",what);_exit(125);}}
static const char *text(const char *path) {
    static char t[65536];size_t n=0;ssize_t k;
    int f=open(path,O_RDONLY|O_CLOEXEC);
    if(f<0)return "";
    while(n<sizeof(t)-1 && (k=read(f,t+n,sizeof(t)-1-n))>0)n+=(size_t)k;
    close(f);t[n]=0;return t;
}
static unsigned long long number(const char *path) {           /* a decimal number and nothing else */
    char *end;const char *t=text(path);unsigned long long v=strtoull(t,&end,10);
    return *t>='0' && *t<='9' && !strcmp(end,"\n")?v:~0ull;
}
/* An end of an anonymous pipe, in the right direction. */
static int pipe_end(int fd,int access_mode,int lane,struct stat *s) {
    char path[32],name[64];
    int flags=fcntl(fd,F_GETFL);
    if(flags<0 || fstat(fd,s)!=0 || !S_ISFIFO(s->st_mode) || (flags&O_ACCMODE)!=access_mode)return 0;
    if(lane && (!(flags&O_NONBLOCK) || (flags&(O_DIRECT|O_ASYNC)) || fpathconf(fd,_PC_PIPE_BUF)<2312))return 0;
    snprintf(path,sizeof(path),"/proc/self/fd/%d",fd);
    ssize_t n=readlink(path,name,sizeof(name)-1);
    if(n<0)return 0;
    name[n]=0;
    unsigned long long inode;char last;
    return sscanf(name,"pipe:[%llu%c",&inode,&last)==2 && last==']';
}
static void guard(int argc) {
    struct stat s[7];
    need(argc==1,"no arguments");
    if(!strstr(skip,"identity")) {
        need(getuid()!=0 && geteuid()==getuid() && getegid()==getgid(),"an ordinary user");
        const char *t=text("/proc/self/status");
        need(strstr(t,"CapEff:\t0000000000000000\n") && strstr(t,"CapPrm:\t0000000000000000\n"),"no capabilities");
    }
    int tasks=0;DIR *d=opendir("/proc/self/task");
    need(d!=NULL,"/proc");
    for(struct dirent *e;(e=readdir(d))!=NULL;)tasks+=e->d_name[0]!='.';
    closedir(d);need(tasks==1,"one task");
    if(!strstr(skip,"resources")) {
        char group[4200],path[4300];
        const char *t=text("/proc/self/cgroup"),*end=strchr(t,'\n');
        need(!strncmp(t,"0::/",4) && end && !end[1],"control groups v2 alone");
        snprintf(group,sizeof(group),"/sys/fs/cgroup%.*s",(int)(end-t-3),t+3);
        snprintf(path,sizeof(path),"%s/memory.max",group);
        unsigned long long most=number(path);
        need(most>=128ull<<20 && most<=4ull<<30,"a limit of 128 MiB to 4 GiB");
        snprintf(path,sizeof(path),"%s/memory.swap.max",group);need(number(path)==0,"no swap allowed");
        snprintf(path,sizeof(path),"%s/memory.swap.current",group);need(number(path)==0,"no swap used");
        t=text("/proc/swaps");end=strchr(t,'\n');need(end && !end[1],"a machine without swap");
    }
    for(int fd=1;fd<=6;fd++) {
        need(pipe_end(fd,fd==3 || fd==5?O_RDONLY:O_WRONLY,fd>=3,&s[fd]),"a pipe in the right direction");
        for(int j=1;j<fd;j++)need(s[j].st_dev!=s[fd].st_dev || s[j].st_ino!=s[fd].st_ino,"six different pipes");
    }
    /* One mapping per line: every one private. */
    for(const char *t=text("/proc/self/maps");*t;) {
        char may[5]="";
        need(sscanf(t,"%*s %4s",may)==1 && may[3]=='p',"private mappings");
        t=strchr(t,'\n');need(t!=NULL,"/proc");t++;
    }
    const struct rlimit none={0,0};
    need(signal(SIGPIPE,SIG_IGN)!=SIG_ERR && setrlimit(RLIMIT_CORE,&none)==0 && setrlimit(RLIMIT_FSIZE,&none)==0 &&
         prctl(PR_SET_DUMPABLE,0,0,0,0)==0 && prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)==0,"its own limits");
    need(syscall(SYS_close_range,7u,~0u,0u)==0,"closing the other descriptors");
    close(0);
    long abi=syscall(SYS_landlock_create_ruleset,NULL,0,1u);
    if(!strstr(skip,"landlock"))need(abi>=5,"Landlock 5");
    dprintf(1,"GUARD_ARMED=PASS ABI=%ld\n",abi);
}

typedef struct {int in,out,over;uint32_t used,want,queued;unsigned char rx[2312],tx[2312];uint64_t next;} lane;
static void put(unsigned char *p,int n,uint64_t v){while(n--){*p++=(unsigned char)v;v>>=8;}}
static uint64_t get(const unsigned char *p,int n){uint64_t v=0;while(n--)v=v<<8|p[n];return v;}
static void end(lane *l){if(!l->over){close(l->in);close(l->out);l->over=1;}}
static void coordinate(unsigned char *p) {
    memset(p,0x11,32);put(p+32,8,7);put(p+40,8,3);memset(p+48,0x22,32);put(p+80,8,9);put(p+88,8,UINT64_C(0x0102030405060708));
}
static void answer(lane *l,uint32_t bytes) {
    put(l->tx,4,bytes);
    if(is("too-long"))put(l->tx,4,2309);
    l->queued=bytes+4;
}
/* 0: this lane is over. */
static int inspect(lane *l,const unsigned char *q,uint32_t n) {
    static const unsigned char zero[8];
    if(n!=32 || memcmp(q,"ELQ1",4) || get(q+4,2)!=1 || get(q+6,2)!=1 || get(q+8,4) || get(q+12,4) || get(q+16,8)!=l->next ||
       l->next>4096 || memcmp(q+24,zero,8))return 0;
    unsigned char *a=l->tx+4;uint32_t status=is("stale")?3:is("proposed")?1:0;
    memset(a,0,160);memcpy(a,"ELR1",4);put(a+4,2,1);put(a+6,2,is("other-operation")?4:1);
    put(a+8,4,status?0:128);put(a+12,4,status);put(a+16,8,l->next+(uint64_t)is("other-number"));
    coordinate(a+32);put(a+128,4,16);put(a+132,4,5);put(a+136,4,4);put(a+140,4,2);put(a+144,8,12345);
    answer(l,status?32:160);l->next++;
    return 1;
}
static int status(lane *l,const unsigned char *q,uint32_t n) {
    if(n!=24 || memcmp(q,"ELO1",4) || get(q+4,2)!=1 || get(q+6,2)!=1 || get(q+8,8)!=l->next || l->next>4096 || get(q+16,8))return 0;
    unsigned char *a=l->tx+4;
    memset(a,0,128);memcpy(a,"EOR1",4);put(a+4,2,1);put(a+6,2,1);put(a+16,8,l->next+(uint64_t)is("other-number"));
    if(is("unavailable"))put(a+8,4,6);else coordinate(a+32);
    answer(l,128);l->next++;
    return 1;
}
static void flush(lane *l) {
    if(l->over || !l->queued)return;
    ssize_t n=write(l->out,l->tx,l->queued);
    if(n<0 && (errno==EAGAIN || errno==EINTR))return;
    if(n!=(ssize_t)l->queued)end(l);
    l->queued=0;
}
/* At most one read. */
static void receive(lane *l,int (*handle)(lane *,const unsigned char *,uint32_t)) {
    if(l->over || l->queued)return;
    ssize_t n=read(l->in,l->rx+l->used,l->want-l->used);
    if(n<0 && (errno==EAGAIN || errno==EINTR))return;
    if(n<=0){end(l);return;}
    l->used+=(uint32_t)n;
    if(l->used==4 && l->want==4) {
        uint64_t size=get(l->rx,4);
        if(!size || size>2308){end(l);return;}
        l->want=4+(uint32_t)size;
    }
    if(l->want==4 || l->used<l->want)return;
    if(is("mute") || handle(l,l->rx+4,l->want-4)){l->used=0;l->want=4;}
    else end(l);
}
int main(int argc,char **argv) {
    (void)argv;
    skip=getenv("SKIP")?getenv("SKIP"):"";behave=getenv("BEHAVE")?getenv("BEHAVE"):"";
    const char *limit=getenv("TICKS");
    guard(argc);
    static lane m={.in=3,.out=4,.want=4,.next=1},o={.in=5,.out=6,.want=4,.next=1};
    for(long ticks=limit?atol(limit):65536;ticks>0;ticks--) {
        struct pollfd p[4]={{m.over?-1:3,m.queued?0:POLLIN,0},{m.over?-1:4,m.queued?POLLOUT:0,0},
                            {o.over?-1:5,o.queued?0:POLLIN,0},{o.over?-1:6,o.queued?POLLOUT:0,0}};
        if(poll(p,4,100)<0 && errno!=EINTR)return 1;
        if((p[0].revents|p[1].revents)&(POLLERR|POLLHUP|POLLNVAL))end(&m);
        if((p[2].revents|p[3].revents)&(POLLERR|POLLHUP|POLLNVAL))end(&o);
        if(m.over && o.over){dprintf(1,"HOST_LOOP_CLOSE=PASS\n");return 0;}
        flush(&m);flush(&o);receive(&m,inspect);receive(&o,status);flush(&m);flush(&o);
    }
    return 1;
}
