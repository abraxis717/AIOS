/* The adapter for processes: control groups v2, pidfds and pipes. What the header promises
   about a program is done in new_process below, between its creation and its execve. */
#define _GNU_SOURCE
#include "aios/process.h"
#include "linux_host.h"
#include "linux_parse.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/sched.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define CGROUP2_MAGIC 0x63677270
#ifndef CLONE_INTO_CGROUP
#define CLONE_INTO_CGROUP 0x200000000ULL
#endif
#ifndef CLOSE_RANGE_CLOEXEC
#define CLOSE_RANGE_CLOEXEC (1u<<2)
#endif
#define PIDFD ((idtype_t)3)            /* P_PIDFD, which older C libraries do not name */
#define HIGH 64                        /* descriptors of the new process are below, its copies above */
#define TASKS 32u
#define TEXT 8192

typedef struct {
    int used;
    int pidfd,report,leaf;             /* -1: none */
    int to[AIOS_WORKLOAD_LINKS],from[AIOS_WORKLOAD_LINKS],out[AIOS_WORKLOAD_OUTPUTS];
    pid_t pid;
    uint32_t links;
    int child;                         /* created and not collected */
    int executing,over,stop_sent;
    uint32_t end;int32_t code;
    char name[40];                     /* of its control group */
} process;
struct aios_processes {
    aios_processes_config config;
    int group,null,events;             /* directory of the delegated group, /dev/null, epoll */
    uint32_t tasks;
    pthread_mutex_t mutex;             /* the places and the statistics */
    aios_processes_stats stats;
    process at[];
};
/* What a new process says if it cannot become the program. */
typedef struct {int32_t step,error;} complaint;

/* --- descriptors ------------------------------------------------------------------ */
static void counted(aios_processes *a,int n) {
    pthread_mutex_lock(&a->mutex);
    a->stats.descriptors=(uint32_t)((int)a->stats.descriptors+n);
    if(a->stats.descriptors>a->stats.peak_descriptors)a->stats.peak_descriptors=a->stats.descriptors;
    pthread_mutex_unlock(&a->mutex);
}
/* News about it end a wait; its end takes it off the list by itself, but copies of it may
   exist for a moment in a process that is just being created. */
static int watch(aios_processes *a,int fd,uint32_t events) {
    struct epoll_event e;memset(&e,0,sizeof(e));e.events=events|EPOLLET;
    return epoll_ctl(a->events,EPOLL_CTL_ADD,fd,&e);
}
static void shut(aios_processes *a,int *fd) {
    if(*fd<0)return;
    (void)epoll_ctl(a->events,EPOLL_CTL_DEL,*fd,NULL);
    close(*fd);*fd=-1;
    counted(a,-1);
}
static void close_two(int p[2]){for(int i=0;i<2;i++)if(p[i]>=0){close(p[i]);p[i]=-1;}}
static int set_nonblocking(int fd) {
    int f=fcntl(fd,F_GETFL);
    return f<0?-1:fcntl(fd,F_SETFL,f|O_NONBLOCK);
}

/* --- control groups ---------------------------------------------------------------- */
static int group_read(int dir,const char *name,char *text,size_t size) {
    int f=openat(dir,name,O_RDONLY|O_CLOEXEC);
    if(f<0)return -1;
    size_t got=0;ssize_t n=0;
    while(got<size-1 && ((n=read(f,text+got,size-1-got))>0 || (n<0 && errno==EINTR)))if(n>0)got+=(size_t)n;
    int e=errno;
    close(f);
    text[got]=0;errno=n<0?e:0;
    return n<0?-1:0;
}
static int group_write(int dir,const char *name,const char *text) {
    int f=openat(dir,name,O_WRONLY|O_CLOEXEC);
    if(f<0)return -1;
    ssize_t n;
    do n=write(f,text,strlen(text));while(n<0 && errno==EINTR);
    int e=errno;
    close(f);
    errno=e;
    return n<0?-1:0;
}
static int group_number(int dir,const char *name,uint64_t *out) {
    char text[64];int unlimited;
    if(group_read(dir,name,text,sizeof(text))!=0)return -1;
    return aios_linux_parse_limit(text,out,&unlimited);
}
static int has_word(const char *text,const char *word) {
    size_t n=strlen(word);
    for(const char *p=strstr(text,word);p;p=strstr(p+1,word))
        if((p==text || p[-1]==' ') && (p[n]==0 || p[n]==' ' || p[n]=='\n'))return 1;
    return 0;
}
/* The groups below this one can be limited, now or after asking for it. */
static int delegated(int dir) {
    struct statfs fs;char have[256],on[256];
    if(fstatfs(dir,&fs)!=0 || (unsigned long)fs.f_type!=CGROUP2_MAGIC)return 0;
    if(faccessat(dir,"cgroup.kill",F_OK,0)!=0)return 0;      /* the root of all groups has none either */
    if(group_read(dir,"cgroup.controllers",have,sizeof(have))!=0 || !has_word(have,"memory") || !has_word(have,"pids"))return 0;
    if(group_read(dir,"cgroup.subtree_control",on,sizeof(on))!=0)return 0;
    if((!has_word(on,"memory") || !has_word(on,"pids")) && group_write(dir,"cgroup.subtree_control","+memory +pids")!=0)return 0;
    if(has_word(have,"cpu") && !has_word(on,"cpu"))(void)group_write(dir,"cgroup.subtree_control","+cpu");
    return group_read(dir,"cgroup.subtree_control",on,sizeof(on))==0 && has_word(on,"memory") && has_word(on,"pids");
}
static int limit(int leaf,const char *name,uint64_t n,uint64_t less) {
    char text[32];uint64_t back;
    snprintf(text,sizeof(text),"%llu",(unsigned long long)n);
    if(group_write(leaf,name,text)!=0)return -1;
    if(group_number(leaf,name,&back)!=0)return -1;
    if(back>n || n-back>less){errno=ERANGE;return -1;}
    return 0;
}
static int limit_all(aios_processes *a,process *p,const aios_workload_start_info *s,const aios_launch *l) {
    uint64_t page=(uint64_t)sysconf(_SC_PAGESIZE);
    if(limit(p->leaf,"memory.max",s->ceiling_bytes,page-1)!=0)return -1;    /* whole pages */
    /* Without the file this kernel cannot swap. */
    if(limit(p->leaf,"memory.swap.max",0,0)!=0 && errno!=ENOENT)return -1;
    if(limit(p->leaf,"memory.oom.group",1,0)!=0)return -1;                  /* all of it or nothing */
    if(limit(p->leaf,"pids.max",s->tasks?s->tasks:a->tasks,0)!=0)return -1;
    if(limit(p->leaf,"cgroup.max.descendants",0,0)!=0)return -1;
    if(l->cpu_milli) {
        char text[48],back[48];
        snprintf(text,sizeof(text),"%llu 100000\n",(unsigned long long)l->cpu_milli*100);
        if(group_write(p->leaf,"cpu.max",text)!=0 || group_read(p->leaf,"cpu.max",back,sizeof(back))!=0)return -1;
        if(strcmp(text,back)!=0){errno=ERANGE;return -1;}
    }
    return 0;
}
static int make_group(aios_processes *a,process *p) {
    /* The name of one that a killed program of this number has left may still be there. */
    static atomic_uint serial;
    for(int i=0;i<16;i++) {
        snprintf(p->name,sizeof(p->name),"aios-%ld-%u",(long)getpid(),atomic_fetch_add(&serial,1));
        if(mkdirat(a->group,p->name,0755)==0) {
            p->leaf=openat(a->group,p->name,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
            if(p->leaf>=0){
                counted(a,1);
                pthread_mutex_lock(&a->mutex);a->stats.groups++;pthread_mutex_unlock(&a->mutex);
                return 0;
            }
            int e=errno;
            (void)unlinkat(a->group,p->name,AT_REMOVEDIR);errno=e;
            return -1;
        }
        if(errno!=EEXIST)return -1;
    }
    return -1;
}
static int is_there_alone(const process *p) {
    char text[64],pid[32];
    snprintf(pid,sizeof(pid),"%ld\n",(long)p->pid);
    if(group_read(p->leaf,"cgroup.procs",text,sizeof(text))!=0)return 0;
    if(strcmp(text,pid)!=0){errno=ESRCH;return 0;}
    return 1;
}

/* --- the new process --------------------------------------------------------------- */
typedef struct {
    const aios_launch *launch;
    int source[3+2*AIOS_WORKLOAD_LINKS],target[3+2*AIOS_WORKLOAD_LINKS],n;
    int gate[2],report[2];
    pid_t parent;
} birth;
/* In a copy of this program with one thread, while the others may have held any lock at the moment of
   copying, also one of the C library or of a tool that this is built with. So nothing here goes
   through a function of theirs: only system calls, on what is on the stack. It never returns, and
   every signal is blocked until the end. */
#define CALL(n,...) syscall(SYS_##n,__VA_ARGS__)
#define ALONE __attribute__((no_sanitize_thread))
_Noreturn ALONE static void leave(void){for(;;)CALL(exit_group,127);}
_Noreturn ALONE static void complain(int fd,int step) {
    complaint c={step,errno};
    CALL(write,fd,&c,sizeof(c));
    leave();
}
_Noreturn ALONE static void new_process(birth *b) {
    const aios_launch *l=b->launch;
    int report=b->report[1];char go;long n;
    CALL(close,b->gate[1]);
    do n=CALL(read,b->gate[0],&go,1);while(n<0 && errno==EINTR);
    if(n!=1)leave();                           /* it was not to be */
    if(syscall(SYS_setsid)<0)complain(report,AIOS_LAUNCH_SESSION);
    if(!(l->flags&AIOS_LAUNCH_OUTLIVES_THREAD)) {
        if(CALL(prctl,PR_SET_PDEATHSIG,SIGKILL,0,0,0)!=0)complain(report,AIOS_LAUNCH_SESSION);
        if(syscall(SYS_getppid)!=b->parent)leave();     /* it was over before */
    }
    CALL(umask,077);
    if(CALL(chdir,"/")!=0)complain(report,AIOS_LAUNCH_SESSION);
    /* First all out of the way, then each to its place, and then nothing else is left. */
    int high=(int)CALL(fcntl,report,F_DUPFD_CLOEXEC,HIGH);
    if(high<0)complain(report,AIOS_LAUNCH_DESCRIPTORS);
    report=high;
    for(int i=0;i<b->n;i++)
        if((b->source[i]=(int)CALL(fcntl,b->source[i],F_DUPFD_CLOEXEC,HIGH))<0)complain(report,AIOS_LAUNCH_DESCRIPTORS);
    uint64_t kept=0;
    for(int i=0;i<b->n;i++) {
        if(CALL(dup3,b->source[i],b->target[i],0)<0)complain(report,AIOS_LAUNCH_DESCRIPTORS);
        kept|=UINT64_C(1)<<b->target[i];
    }
    for(int i=0;i<HIGH;i++)if(!(kept&(UINT64_C(1)<<i)))CALL(close,i);
    if(CALL(close_range,(unsigned)HIGH,~0u,CLOSE_RANGE_CLOEXEC)!=0)complain(report,AIOS_LAUNCH_DESCRIPTORS);
    /* One byte of a core file is too few for one. 0 would not do where the system pipes them to a
       program of its own (systemd-coredump): then the kernel looks at no limit but this one. */
    const struct {int what;uint64_t most;} bounds[]={{RLIMIT_CORE,1},{RLIMIT_FSIZE,l->file_bytes},
        {RLIMIT_NOFILE,l->descriptors?l->descriptors:HIGH},{RLIMIT_AS,l->address_bytes?l->address_bytes:UINT64_MAX}};
    for(size_t i=0;i<sizeof(bounds)/sizeof(bounds[0]);i++) {
        uint64_t now[2],r[2]={bounds[i].most,bounds[i].most};                 /* as the kernel has them: soft, hard */
        if(bounds[i].what==RLIMIT_AS && !l->address_bytes)continue;
        if(CALL(prlimit64,0,bounds[i].what,NULL,now)!=0)complain(report,AIOS_LAUNCH_RESOURCES);
        if(now[1]<r[1])r[0]=r[1]=now[1];                                     /* a lower one stays */
        if(CALL(prlimit64,0,bounds[i].what,r,NULL)!=0)complain(report,AIOS_LAUNCH_RESOURCES);
    }
    if(CALL(prctl,PR_SET_NO_NEW_PRIVS,1,0,0,0)!=0 || CALL(prctl,PR_CAP_AMBIENT,PR_CAP_AMBIENT_CLEAR_ALL,0,0,0)!=0)
        complain(report,AIOS_LAUNCH_PRIVILEGES);
    static const uint64_t usual[8],none;       /* larger than the kernel's: the usual action, no flags, no mask */
    for(int s=1;s<=64;s++)CALL(rt_sigaction,s,usual,NULL,sizeof(none));      /* also those ignored */
    CALL(rt_sigprocmask,SIG_SETMASK,&none,NULL,sizeof(none));
    char *const nothing[]={NULL};
    CALL(execve,l->program,l->arguments,l->environment?(const void *)l->environment:nothing);
    complain(report,AIOS_LAUNCH_EXECUTE);
}
/* A copy of this process, and a descriptor of it. Only the newer call can put it into a group from
   its first moment on; where that is not wanted the older one is enough, which filters of system
   calls, such as those of containers, know better. */
static long create_in(int group,int *pidfd) {
    struct clone_args c;memset(&c,0,sizeof(c));
    c.flags=CLONE_PIDFD|CLONE_INTO_CGROUP;c.exit_signal=SIGCHLD;
    c.pidfd=(uint64_t)(uintptr_t)pidfd;c.cgroup=(uint64_t)group;
    return syscall(SYS_clone3,&c,sizeof(c));
}
static long create(int *pidfd){return syscall(SYS_clone,(unsigned long)(CLONE_PIDFD|SIGCHLD),NULL,pidfd,NULL,NULL);}
static int texts(const char *const *list) {
    uint32_t n=0;
    while(list[n])if(++n>AIOS_PROCESS_TEXTS)return 0;
    return 1;
}
static int valid(const aios_launch *l,const aios_workload_start_info *s) {
    if(!l || !l->program || l->program[0]!='/' || !l->arguments || !l->arguments[0] || !texts(l->arguments) ||
       (l->environment && !texts(l->environment)) || l->links!=s->links || l->links>AIOS_WORKLOAD_LINKS || l->reserved ||
       (l->flags&~(AIOS_LAUNCH_NONBLOCKING|AIOS_LAUNCH_OUTLIVES_THREAD)) || l->cpu_milli>1024000 || (l->cpu_milli && l->cpu_milli<10) ||
       (l->descriptors && l->descriptors<HIGH))return 0;
    uint64_t seen=7;                           /* 0, 1 and 2 are taken */
    for(uint32_t i=0;i<l->links;i++) {
        int32_t both[2]={l->link[i].input,l->link[i].output};
        for(int k=0;k<2;k++) {
            if(both[k]<0 || both[k]>=HIGH || (seen&(UINT64_C(1)<<both[k])))return 0;
            seen|=UINT64_C(1)<<both[k];
        }
    }
    return 1;
}
/* A pipe: one end is kept here, nonblocking and watched, the other is for the new process. */
static int pipe_for(aios_processes *a,int *mine,int *its,int i_read,int its_nonblocking) {
    int p[2];
    if(pipe2(p,O_CLOEXEC)!=0)return -1;
    *mine=p[!i_read];*its=p[i_read];
    counted(a,1);
    if(set_nonblocking(*mine)!=0 || (its_nonblocking && set_nonblocking(*its)!=0))return -1;
    return watch(a,*mine,i_read?EPOLLIN:EPOLLOUT);
}
static int failed(aios_processes *a,int step,int error) {
    pthread_mutex_lock(&a->mutex);
    a->stats.failed++;a->stats.failed_step=(uint32_t)step;a->stats.failed_error=error;
    pthread_mutex_unlock(&a->mutex);
    return step==AIOS_LAUNCH_ARGUMENTS?AIOS_INVALID:step==AIOS_LAUNCH_CAPACITY || error==ENOMEM || error==EAGAIN || error==EMFILE || error==ENFILE?
        AIOS_NOMEM:AIOS_INTERNAL;
}
static int start(void *context,const aios_workload_start_info *s,void **out) {
    aios_processes *a=context;const aios_launch *l=s->launch;process *p=NULL;
    *out=NULL;
    if(!valid(l,s))return failed(a,AIOS_LAUNCH_ARGUMENTS,EINVAL);
    pthread_mutex_lock(&a->mutex);
    for(uint32_t i=0;i<a->config.capacity && !p;i++)if(!a->at[i].used)p=&a->at[i];
    if(p) {
        memset(p,0,sizeof(*p));
        p->used=1;p->links=l->links;p->pidfd=p->report=p->leaf=-1;
        memset(p->to,-1,sizeof(p->to));memset(p->from,-1,sizeof(p->from));memset(p->out,-1,sizeof(p->out));
        a->stats.held++;
    }
    pthread_mutex_unlock(&a->mutex);
    if(!p)return failed(a,AIOS_LAUNCH_CAPACITY,0);
    *out=p;                                    /* from here on clear has to be called */
    int step,error,contained=a->config.containment==AIOS_CONTAIN_REQUIRED;
    birth b;memset(&b,0,sizeof(b));
    b.launch=l;b.parent=getpid();b.gate[0]=b.gate[1]=b.report[0]=b.report[1]=-1;
    step=AIOS_LAUNCH_GROUP;
    if(contained) {
        if(make_group(a,p)!=0)goto over;
        step=AIOS_LAUNCH_LIMITS;
        if(limit_all(a,p,s,l)!=0)goto over;
    } else if(l->cpu_milli){errno=ENOTSUP;goto over;}
    step=AIOS_LAUNCH_PIPES;
    b.source[0]=a->null;b.target[0]=0;b.n=1;
    for(uint32_t i=0;i<AIOS_WORKLOAD_OUTPUTS;i++) {
        b.source[b.n]=-1;b.target[b.n]=(int)i+1;b.n++;
        if(pipe_for(a,&p->out[i],&b.source[b.n-1],1,0)!=0)goto over;
    }
    int quiet=(l->flags&AIOS_LAUNCH_NONBLOCKING)!=0;
    for(uint32_t i=0;i<l->links;i++) {
        b.source[b.n]=-1;b.target[b.n]=l->link[i].input;b.n++;
        if(pipe_for(a,&p->to[i],&b.source[b.n-1],0,quiet)!=0)goto over;
        b.source[b.n]=-1;b.target[b.n]=l->link[i].output;b.n++;
        if(pipe_for(a,&p->from[i],&b.source[b.n-1],1,quiet)!=0)goto over;
    }
    if(pipe2(b.gate,O_CLOEXEC)!=0 || pipe2(b.report,O_CLOEXEC)!=0)goto over;
    p->report=b.report[0];b.report[0]=-1;counted(a,1);
    if(set_nonblocking(p->report)!=0 || watch(a,p->report,EPOLLIN)!=0)goto over;
    step=AIOS_LAUNCH_CREATE;
    sigset_t all,before;sigfillset(&all);
    pthread_sigmask(SIG_SETMASK,&all,&before);
    long pid=contained?create_in(p->leaf,&p->pidfd):create(&p->pidfd);
    if(pid==0)new_process(&b);
    error=errno;
    pthread_sigmask(SIG_SETMASK,&before,NULL);
    errno=error;
    if(pid<0){p->pidfd=-1;goto over;}
    p->pid=(pid_t)pid;p->child=1;
    counted(a,1);
    pthread_mutex_lock(&a->mutex);
    a->stats.started++;
    if(++a->stats.children>a->stats.peak_children)a->stats.peak_children=a->stats.children;
    pthread_mutex_unlock(&a->mutex);
    if(watch(a,p->pidfd,EPOLLIN)!=0)goto over;
    /* It waits. Is it where its limits are? */
    step=AIOS_LAUNCH_PLACEMENT;
    if(contained && !is_there_alone(p))goto over;
    step=0;
    if(write(b.gate[1],"",1)!=1)step=AIOS_LAUNCH_CREATE;
over:
    error=errno;
    for(int i=1;i<b.n;i++)if(b.source[i]>=0)close(b.source[i]);
    close_two(b.gate);close_two(b.report);     /* without the word it ends by itself */
    if(!step)return AIOS_OK;
    p->end=AIOS_END_NOT_STARTED;p->code=error;
    return failed(a,step,error);
}

/* --- while it is there --------------------------------------------------------------- */
static void send(const process *p,int sig){if(p->pidfd>=0)(void)syscall(SYS_pidfd_send_signal,p->pidfd,sig,NULL,0);}
/* Its end, once: seen first, so that its number still belongs to it while the rest of its
   session is killed, and then collected. */
static void collect(aios_processes *a,process *p) {
    if(!p->child)return;
    siginfo_t s;memset(&s,0,sizeof(s));
    int rc=waitid(PIDFD,(id_t)p->pidfd,&s,WEXITED|WNOHANG|WNOWAIT);
    if(rc!=0 && errno!=ECHILD)return;
    if(rc==0 && !s.si_pid)return;
    if(rc==0) {
        if(a->config.containment==AIOS_CONTAIN_NONE)(void)kill(-p->pid,SIGKILL);
        siginfo_t again;
        while(waitid(PIDFD,(id_t)p->pidfd,&again,WEXITED|WNOHANG)!=0 && errno==EINTR){}
    }
    p->child=0;p->over=1;
    pthread_mutex_lock(&a->mutex);a->stats.children--;a->stats.collected++;pthread_mutex_unlock(&a->mutex);
    if(p->end==AIOS_END_NOT_STARTED)return;    /* known already */
    if(rc!=0){p->end=AIOS_END_UNKNOWN;return;} /* the application has collected it */
    p->code=s.si_status;
    p->end=s.si_code==CLD_EXITED?AIOS_END_EXIT:s.si_status==SIGTERM && p->stop_sent?AIOS_END_ASKED:AIOS_END_SIGNAL;
}
static void listen_to_birth(aios_processes *a,process *p) {
    if(p->report<0)return;
    complaint c;ssize_t n=read(p->report,&c,sizeof(c));
    if(n<0 && (errno==EAGAIN || errno==EINTR))return;
    shut(a,&p->report);
    if(n!=(ssize_t)sizeof(c)){p->executing=1;return;}
    p->end=AIOS_END_NOT_STARTED;p->code=c.error;
    (void)failed(a,c.step,c.error);
}
static void measure(process *p,aios_workload_observation *o) {
    char text[TEXT];uint64_t n;
    if(p->child) {
        o->pid=p->pid;o->known|=AIOS_WORKLOAD_KNOWS_PID;
        char path[48];unsigned long long pages,shared;
        snprintf(path,sizeof(path),"/proc/%ld",(long)p->pid);
        if(aios_linux_read(path,"statm",text,sizeof(text))==0 && sscanf(text,"%*u %llu %llu",&pages,&shared)==2) {
            /* Without a group: pages of files, such as those of the C library, belong to all that use
               them, and are still available. Counted at each process they would be there many times. */
            if(p->leaf<0)pages=pages>shared?pages-shared:0;
            o->resident_bytes=(uint64_t)pages*(uint64_t)sysconf(_SC_PAGESIZE);o->known|=AIOS_WORKLOAD_KNOWS_RESIDENT;
        }
    }
    if(p->leaf<0)return;
    if(group_number(p->leaf,"memory.max",&n)==0){o->ceiling_bytes=n;o->known|=AIOS_WORKLOAD_KNOWS_CEILING;}
    /* What is in use before the most that was: it may grow in between. The kernel changes the two
       one after the other as well, and what has been in use was in use. */
    if(p->child && group_number(p->leaf,"memory.current",&n)==0){o->current_bytes=n;o->known|=AIOS_WORKLOAD_KNOWS_CURRENT;}
    if(group_number(p->leaf,"memory.peak",&n)==0) {
        o->peak_bytes=n>o->current_bytes?n:o->current_bytes;o->known|=AIOS_WORKLOAD_KNOWS_PEAK;
    }
    if(group_read(p->leaf,"memory.events",text,sizeof(text))==0 && aios_linux_parse_key(text,"oom_kill",&n)==0)
        o->memory_kills=n>UINT32_MAX?UINT32_MAX:(uint32_t)n;
    if(!p->child)return;
    if(group_number(p->leaf,"pids.current",&n)==0){o->tasks=(uint32_t)n;o->known|=AIOS_WORKLOAD_KNOWS_TASKS;}
    uint64_t active,inactive;
    if(group_read(p->leaf,"memory.stat",text,sizeof(text))==0 && aios_linux_parse_key(text,"inactive_file",&inactive)==0 &&
       aios_linux_parse_key(text,"active_file",&active)==0){o->cached_bytes=active+inactive;o->known|=AIOS_WORKLOAD_KNOWS_CACHED;}
}
static int observe(void *context,void *what,int measured,aios_workload_observation *o) {
    aios_processes *a=context;process *p=what;
    collect(a,p);
    listen_to_birth(a,p);                      /* after it: a complaint comes before the end */
    o->state=p->over || !p->pid?AIOS_PROCESS_OVER:p->executing?AIOS_PROCESS_RUNNING:AIOS_PROCESS_PREPARING;
    if(o->state==AIOS_PROCESS_OVER){o->end=p->end;o->code=p->code;}
    if(measured || o->state==AIOS_PROCESS_OVER)measure(p,o);
    return AIOS_OK;
}
/* What the group has used. Without one, of the first process alone. */
static int usage(void *context,void *what,aios_workload_usage *u) {
    (void)context;const process *p=what;char text[TEXT];uint64_t n;int unlimited;
    if(p->leaf<0) {
        clockid_t c;struct timespec t;
        if(p->child && clock_getcpuclockid(p->pid,&c)==0 && clock_gettime(c,&t)==0) {
            u->cpu_ns=(uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec;u->known|=AIOS_USAGE_KNOWS_CPU;
        }
        return AIOS_OK;
    }
    if(group_read(p->leaf,"cpu.stat",text,sizeof(text))==0 && aios_linux_parse_key(text,"usage_usec",&n)==0) {
        u->cpu_ns=n>UINT64_MAX/1000?UINT64_MAX:n*1000;u->known|=AIOS_USAGE_KNOWS_CPU;
    }
    if(group_read(p->leaf,"memory.stat",text,sizeof(text))==0 && aios_linux_parse_key(text,"anon",&u->anonymous_bytes)==0 &&
       aios_linux_parse_key(text,"shmem",&u->shared_bytes)==0 && aios_linux_parse_key(text,"file",&u->file_bytes)==0) {
        /* "file" has the shared pages in it. */
        u->file_bytes=u->file_bytes>u->shared_bytes?u->file_bytes-u->shared_bytes:0;
        if(aios_linux_parse_key(text,"kernel",&n)==0)u->kernel_bytes=n;
        u->known|=AIOS_USAGE_KNOWS_PARTS;
    }
    if(group_read(p->leaf,"memory.events",text,sizeof(text))==0 && aios_linux_parse_key(text,"high",&u->soft_events)==0 &&
       aios_linux_parse_key(text,"max",&u->hard_events)==0 && aios_linux_parse_key(text,"oom",&u->oom_events)==0)
        u->known|=AIOS_USAGE_KNOWS_EVENTS;
    if(group_number(p->leaf,"memory.swap.current",&n)==0){u->swap_bytes=n;u->known|=AIOS_USAGE_KNOWS_SWAP;}
    if(group_read(p->leaf,"memory.pressure",text,sizeof(text))==0 && aios_linux_parse_psi(text,&u->stall_some_x100,&u->stall_full_x100)==0)
        u->known|=AIOS_USAGE_KNOWS_STALL;
    if(group_read(p->leaf,"memory.high",text,sizeof(text))==0 && aios_linux_parse_limit(text,&n,&unlimited)==0) {
        u->soft_limit_bytes=unlimited?UINT64_MAX:n;u->known|=AIOS_USAGE_KNOWS_SOFT;
    }
    return AIOS_OK;
}
static int soft_limit(void *context,void *what,uint64_t bytes) {
    (void)context;const process *p=what;
    if(p->leaf<0)return AIOS_REFUSED;
    if(bytes==UINT64_MAX)return group_write(p->leaf,"memory.high","max")==0?AIOS_OK:AIOS_INTERNAL;
    return limit(p->leaf,"memory.high",bytes,(uint64_t)sysconf(_SC_PAGESIZE)-1)==0?AIOS_OK:AIOS_INTERNAL;
}
static void kill_all(const process *p) {
    if(p->leaf>=0)(void)group_write(p->leaf,"cgroup.kill","1");
    if(!p->child)return;
    if(p->leaf<0)(void)kill(-p->pid,SIGKILL);  /* its number is its own until it is collected */
    send(p,SIGKILL);
}
static int ask(void *context,void *what,uint32_t request) {
    aios_processes *a=context;process *p=what;
    switch(request) {
    case AIOS_ASK_END_INPUT:
        for(uint32_t i=0;i<p->links;i++)shut(a,&p->to[i]);
        return AIOS_OK;
    case AIOS_ASK_STOP:
        if(p->child){p->stop_sent=1;send(p,SIGTERM);}
        return AIOS_OK;
    case AIOS_ASK_KILL:kill_all(p);return AIOS_OK;
    case AIOS_ASK_FREEZE:case AIOS_ASK_THAW:
        if(p->leaf<0)return AIOS_REFUSED;
        return group_write(p->leaf,"cgroup.freeze",request==AIOS_ASK_FREEZE?"1":"0")==0?AIOS_OK:AIOS_INTERNAL;
    default:return AIOS_INVALID;
    }
}
static int stream_read(void *context,void *what,uint32_t stream,void *to,uint32_t bytes,uint32_t *done) {
    (void)context;const process *p=what;
    int fd=stream>=AIOS_WORKLOAD_OUTPUT+AIOS_WORKLOAD_OUTPUTS?-1:stream>=AIOS_WORKLOAD_OUTPUT?p->out[stream-AIOS_WORKLOAD_OUTPUT]:
        stream<p->links?p->from[stream]:-1;
    if(fd<0)return AIOS_LOST;
    ssize_t n=read(fd,to,bytes);
    if(n<0)return errno==EAGAIN || errno==EINTR?AIOS_BUSY:AIOS_INTERNAL;
    *done=(uint32_t)n;
    return AIOS_OK;
}
/* A pipe that nobody reads any more sends a signal which would end this program. */
static ssize_t write_quietly(int fd,const void *from,size_t bytes) {
    sigset_t pipe,before,pending;
    sigemptyset(&pipe);sigaddset(&pipe,SIGPIPE);
    int earlier=sigpending(&pending)==0 && sigismember(&pending,SIGPIPE)==1;
    if(pthread_sigmask(SIG_BLOCK,&pipe,&before)!=0){errno=EAGAIN;return -1;}
    ssize_t n=write(fd,from,bytes);
    int e=errno;
    if(n<0 && e==EPIPE && !earlier) {
        const struct timespec now={0,0};
        while(sigtimedwait(&pipe,NULL,&now)<0 && errno==EINTR){}
    }
    pthread_sigmask(SIG_SETMASK,&before,NULL);
    errno=e;
    return n;
}
static int stream_write(void *context,void *what,uint32_t stream,const void *from,uint32_t bytes,uint32_t *done) {
    (void)context;const process *p=what;
    if(stream>=p->links || p->to[stream]<0)return AIOS_LOST;
    ssize_t n=write_quietly(p->to[stream],from,bytes);
    if(n<0)return errno==EAGAIN || errno==EINTR?AIOS_BUSY:errno==EPIPE?AIOS_LOST:AIOS_INTERNAL;
    *done=(uint32_t)n;
    return AIOS_OK;
}
static int clear(void *context,void *what) {
    aios_processes *a=context;process *p=what;
    collect(a,p);
    if(p->child){kill_all(p);return AIOS_BUSY;}
    if(p->leaf>=0) {
        char text[256];uint64_t some;
        if(group_read(p->leaf,"cgroup.events",text,sizeof(text))!=0 || aios_linux_parse_key(text,"populated",&some)!=0)return AIOS_INTERNAL;
        if(some){kill_all(p);return AIOS_BUSY;}
        if(unlinkat(a->group,p->name,AT_REMOVEDIR)!=0 && errno!=ENOENT)return errno==EBUSY?AIOS_BUSY:AIOS_INTERNAL;
        shut(a,&p->leaf);
        pthread_mutex_lock(&a->mutex);a->stats.groups--;pthread_mutex_unlock(&a->mutex);
    }
    shut(a,&p->pidfd);shut(a,&p->report);
    for(uint32_t i=0;i<AIOS_WORKLOAD_LINKS;i++){shut(a,&p->to[i]);shut(a,&p->from[i]);}
    for(uint32_t i=0;i<AIOS_WORKLOAD_OUTPUTS;i++)shut(a,&p->out[i]);
    pthread_mutex_lock(&a->mutex);
    p->used=0;a->stats.held--;a->stats.cleared++;
    pthread_mutex_unlock(&a->mutex);
    return AIOS_OK;
}

/* --- all of them ------------------------------------------------------------------------ */
int aios_processes_create(const aios_processes_config *c,aios_processes **out) {
    if(out)*out=NULL;
    if(!c || !out || !c->capacity || c->capacity>AIOS_WORKLOADS_MAX || c->containment>AIOS_CONTAIN_NONE ||
       (c->containment==AIOS_CONTAIN_REQUIRED)!=(c->group!=NULL) || (c->group && c->group[0]!='/') ||
       (c->flags&~AIOS_PROCESSES_AS_ROOT) || c->reserved[0] || c->reserved[1])return AIOS_INVALID;
    if(geteuid()==0 && !(c->flags&AIOS_PROCESSES_AS_ROOT))return AIOS_REFUSED;
    size_t bytes=sizeof(aios_processes)+c->capacity*sizeof(process);
    aios_processes *a=calloc(1,bytes);if(!a)return AIOS_NOMEM;
    a->config=*c;a->config.group=NULL;a->tasks=c->tasks?c->tasks:TASKS;
    a->stats.capacity=c->capacity;a->stats.bytes=bytes;
    a->group=-1;a->null=open("/dev/null",O_RDONLY|O_CLOEXEC);a->events=epoll_create1(EPOLL_CLOEXEC);
    int rc=a->null<0 || a->events<0?AIOS_INTERNAL:AIOS_OK;
    if(rc==AIOS_OK && c->group) {
        a->group=open(c->group,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        if(a->group<0 || !delegated(a->group))rc=AIOS_REFUSED;
        if(syscall(SYS_clone3,NULL,0)<0 && errno==ENOSYS)rc=AIOS_REFUSED;     /* nothing to create: EINVAL */
    }
    if(rc==AIOS_OK && pthread_mutex_init(&a->mutex,NULL)!=0)rc=AIOS_INTERNAL;
    if(rc!=AIOS_OK) {
        if(a->null>=0)close(a->null);
        if(a->events>=0)close(a->events);
        if(a->group>=0)close(a->group);
        free(a);
        return rc;
    }
    a->stats.descriptors=a->stats.peak_descriptors=a->group>=0?3:2;
    *out=a;
    return AIOS_OK;
}
int aios_processes_adapter_sized(aios_processes *a,aios_workload_adapter *out,uint32_t size) {
    if(!a || !out || (size!=sizeof(*out) && size!=AIOS_WORKLOAD_ADAPTER_FIRST))return AIOS_INVALID;
    const aios_workload_adapter all={size,a,start,observe,ask,stream_read,stream_write,clear,usage,soft_limit};
    memcpy(out,&all,size);
    return AIOS_OK;
}
int aios_processes_adapter(aios_processes *a,aios_workload_adapter *out){return aios_processes_adapter_sized(a,out,AIOS_WORKLOAD_ADAPTER_FIRST);}
int aios_processes_wait(aios_processes *a,uint64_t timeout) {
    if(!a)return AIOS_INVALID;
    struct epoll_event e[32];
    const uint64_t ms=timeout/1000000+(timeout%1000000!=0),hour=3600000;
    int n=epoll_wait(a->events,e,32,(int)(ms<hour?ms:hour));
    return n>0?AIOS_OK:n==0 || errno==EINTR?AIOS_BUSY:AIOS_INTERNAL;
}
int aios_processes_descriptor(const aios_processes *a){return a?a->events:-1;}
int aios_processes_get_stats(aios_processes *a,aios_processes_stats *out) {
    if(!a || !out)return AIOS_INVALID;
    pthread_mutex_lock(&a->mutex);*out=a->stats;pthread_mutex_unlock(&a->mutex);
    return AIOS_OK;
}
int aios_processes_destroy(aios_processes *a) {
    if(!a)return AIOS_INVALID;
    pthread_mutex_lock(&a->mutex);
    uint32_t held=a->stats.held;
    pthread_mutex_unlock(&a->mutex);
    if(held)return AIOS_BUSY;
    close(a->null);close(a->events);
    if(a->group>=0)close(a->group);
    pthread_mutex_destroy(&a->mutex);
    free(a);
    return AIOS_OK;
}
