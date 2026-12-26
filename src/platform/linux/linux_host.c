/* Linux collector: /proc is required; PSI and cgroup v2 are optional. */
#define _GNU_SOURCE
#include "aios/host.h"
#include "linux_parse.h"
#include "linux_host.h"
#include "../common/host_math.h"
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PATH_MAX_BYTES 1024
#define TEXT_MAX_BYTES 8192

struct aios_host_sampler {
    aios_platform platform;
    uint64_t validity_ns,min_window_ns;
    uint32_t flags;
    char signal_root[PATH_MAX_BYTES/2],group_root[PATH_MAX_BYTES/2];
    /* Previous CPU reading. */
    int primed;
    uint64_t at_ns,busy,total,self_ns,group_usec;
    char quota_dir[PATH_MAX_BYTES];
    /* What the latest sample said, and what is looked for before the next one. */
    aios_host_watch watch;int watching,limited;
    uint32_t level;aios_pressure pressure;
    uint64_t read_ns,available;               /* when memory was last read, and what it was */
    uint32_t seen;double external,capacity;
    _Atomic uint64_t alarmed_until;           /* set by a notifier */
};

static int boot_clock(void *context,uint64_t *out) {
    (void)context;
    struct timespec ts;
    if(!out || clock_gettime(CLOCK_BOOTTIME,&ts)!=0 || ts.tv_sec<0)return -1;
    *out=(uint64_t)ts.tv_sec*1000000000ull+(uint64_t)ts.tv_nsec;
    return 0;
}
int aios_host_platform(aios_platform *out) {
    int rc=aios_posix_platform(out);
    if(rc==AIOS_OK)out->monotonic_ns=boot_clock;  /* suspend ages entitlements */
    return rc;
}

/* 0 read, 1 absent, -1 present but unreadable or oversized. No stdio: a sample
   reads a dozen small files, and its buffers cost more than the reading. */
static int read_file(const char *path,char *text,size_t size) {
    int f=open(path,O_RDONLY|O_CLOEXEC);
    if(f<0)return errno==ENOENT || errno==ENOTDIR?1:-1;
    size_t got=0;ssize_t n;
    do {
        n=read(f,text+got,size-1-got);
        if(n>0)got+=(size_t)n;
    } while(got<size-1 && (n>0 || (n<0 && errno==EINTR)));
    int reason=errno;
    close(f);
    errno=reason;                /* callers distinguish a disabled signal */
    text[got]=0;
    return n!=0?-1:0;
}
int aios_linux_read(const char *dir,const char *name,char *text,size_t size) {
    char path[PATH_MAX_BYTES*2];
    int n=snprintf(path,sizeof(path),"%s/%s",dir,name);
    return n<0 || (size_t)n>=sizeof(path)?-1:read_file(path,text,size);
}

typedef struct {
    uint64_t memory_headroom;int memory_limited;
    double quota_cores;int cpu_limited;
    aios_pressure pressure;int pressure_seen;
    char quota_dir[PATH_MAX_BYTES];
    int broken;                 /* a limit exists but cannot be interpreted */
} group_state;

/* An unreadable signal (UNKNOWN) outranks NORMAL but never hides a measured
   WARNING or CRITICAL. */
static int severity(aios_pressure level) {
    return level==AIOS_PRESSURE_CRITICAL?3:level==AIOS_PRESSURE_WARNING?2:
           level==AIOS_PRESSURE_UNKNOWN?1:0;
}
static void worst(group_state *g,aios_pressure level) {
    if(!g->pressure_seen || severity(level)>severity(g->pressure))g->pressure=level;
    g->pressure_seen=1;
}
static void read_pressure(const char *dir,const char *name,group_state *g) {
    char text[TEXT_MAX_BYTES];uint32_t some,full;
    int rc=aios_linux_read(dir,name,text,sizeof(text));
    if(rc==1)return;
    /* An absent PSI file is a normal kernel configuration. A read that fails
       with EOPNOTSUPP means PSI is compiled in but disabled. */
    if(rc!=0){
        if(errno!=EOPNOTSUPP)worst(g,AIOS_PRESSURE_UNKNOWN);
        return;
    }
    if(aios_linux_parse_psi(text,&some,&full)!=0)worst(g,AIOS_PRESSURE_UNKNOWN);
    else worst(g,aios_linux_psi_level(some,full));
}

/* One cgroup directory: tighten the running minima. */
static void read_group_level(const char *dir,group_state *g) {
    char text[TEXT_MAX_BYTES];
    uint64_t limit=UINT64_MAX,value;int unlimited;
    const char *limits[2]={"memory.max","memory.high"};
    for(int i=0;i<2;i++){
        int rc=aios_linux_read(dir,limits[i],text,sizeof(text));
        if(rc==1)continue;
        if(rc!=0 || aios_linux_parse_limit(text,&value,&unlimited)!=0){g->broken=1;continue;}
        if(!unlimited && value<limit)limit=value;
    }
    if(limit!=UINT64_MAX){
        uint64_t current=0,inactive=0;
        if(aios_linux_read(dir,"memory.current",text,sizeof(text))!=0 ||
           aios_linux_parse_limit(text,&current,&unlimited)!=0 || unlimited)g->broken=1;
        else {
            /* Working set: inactive file pages are reclaimable. */
            if(aios_linux_read(dir,"memory.stat",text,sizeof(text))==0 &&
               aios_linux_parse_key(text,"inactive_file",&inactive)==0)
                current=current>inactive?current-inactive:0;
            uint64_t headroom=limit>current?limit-current:0;
            if(!g->memory_limited || headroom<g->memory_headroom)g->memory_headroom=headroom;
            g->memory_limited=1;
        }
    }
    int rc=aios_linux_read(dir,"cpu.max",text,sizeof(text));
    if(rc!=1){
        double cores;
        if(rc!=0 || aios_linux_parse_cpu_max(text,&cores,&unlimited)!=0)g->broken=1;
        else if(!unlimited && (!g->cpu_limited || cores<g->quota_cores)){
            g->quota_cores=cores;g->cpu_limited=1;
            snprintf(g->quota_dir,sizeof(g->quota_dir),"%s",dir);
        }
    }
}
/* Limits apply hierarchically: walk from our cgroup up to the root. */
static void read_groups(const aios_host_sampler *s,group_state *g) {
    char text[TEXT_MAX_BYTES],relative[PATH_MAX_BYTES/2],dir[PATH_MAX_BYTES];
    if(aios_linux_read(s->signal_root,"self/cgroup",text,sizeof(text))!=0 ||
       aios_linux_parse_cgroup_path(text,relative,sizeof(relative))!=0)return;
    if(strstr(relative,".."))relative[1]=0;        /* outside our namespace root */
    int n=snprintf(dir,sizeof(dir),"%s%s",s->group_root,relative);
    if(n<0 || (size_t)n>=sizeof(dir)){g->broken=1;return;}
    size_t root=strlen(s->group_root);
    while(strlen(dir)>root && dir[strlen(dir)-1]=='/')dir[strlen(dir)-1]=0;
    read_pressure(dir,"memory.pressure",g);
    for(;;){
        read_group_level(dir,g);
        char *slash=strrchr(dir,'/');
        if(!slash || (size_t)(slash-dir)<root)break;
        *slash=0;
    }
}

/* Busy and total ticks over the processors this process may use. */
static int read_cpu(const aios_host_sampler *s,uint64_t *busy,uint64_t *total,uint32_t *cpus) {
    cpu_set_t set;
    int restricted=!(s->flags&AIOS_HOST_IGNORE_AFFINITY) &&
                   sched_getaffinity(0,sizeof(set),&set)==0;
    char path[PATH_MAX_BYTES],line[512];
    int n=snprintf(path,sizeof(path),"%s/stat",s->signal_root);
    if(n<0 || (size_t)n>=sizeof(path))return -1;
    FILE *f=fopen(path,"r");                      /* as long as there are processors */
    if(!f)return -1;
    *busy=0;*total=0;*cpus=0;
    int bad=0;
    while(fgets(line,sizeof(line),f)){
        if(strncmp(line,"cpu",3)!=0)break;        /* cpu lines come first */
        if(line[3]==' ')continue;                 /* the all-CPU summary */
        uint32_t id;uint64_t b,t;
        if(!strchr(line,'\n') || aios_linux_parse_cpu_line(line,&id,&b,&t)!=0){bad=1;break;}
        if(restricted && (id>=CPU_SETSIZE || !CPU_ISSET(id,&set)))continue;
        *busy=aios_host_sat_add(*busy,b);*total=aios_host_sat_add(*total,t);(*cpus)++;
    }
    if(ferror(f))bad=1;
    fclose(f);
    return bad || !*cpus?-1:0;
}

int aios_host_sampler_create(const aios_platform *p,const aios_host_config *c,
                             aios_host_sampler **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!p || !p->monotonic_ns || !c || !c->validity_ns || !c->min_window_ns)return AIOS_INVALID;
    const char *signals=c->signal_root?c->signal_root:"/proc";
    const char *groups=c->group_root?c->group_root:"/sys/fs/cgroup";
    aios_host_sampler *s=calloc(1,sizeof(*s));
    if(!s)return AIOS_NOMEM;
    if(strlen(signals)>=sizeof(s->signal_root) || strlen(groups)>=sizeof(s->group_root)){
        free(s);return AIOS_INVALID;
    }
    strcpy(s->signal_root,signals);strcpy(s->group_root,groups);
    s->platform=*p;s->validity_ns=c->validity_ns;s->min_window_ns=c->min_window_ns;
    s->flags=c->flags;
    *out=s;return AIOS_OK;
}

/* Available memory, tightened by the limits in g. 0 or -1. */
static int read_memory(const aios_host_sampler *s,const group_state *g,uint64_t *available) {
    char text[TEXT_MAX_BYTES];uint64_t kib=0;
    if(aios_linux_read(s->signal_root,"meminfo",text,sizeof(text))!=0 ||
       aios_linux_parse_key(text,"MemAvailable",&kib)!=0)return -1;
    *available=aios_host_sat_mul(kib,1024);
    if(g->memory_limited && g->memory_headroom<*available)*available=g->memory_headroom;
    return 0;
}
/* Number of floors above what is available, and the distance to the next one. */
static uint32_t level_of(const aios_host_sampler *s,uint64_t available,uint64_t *distance) {
    uint32_t level=0;*distance=UINT64_MAX;
    for(int i=0;i<AIOS_HOST_FLOORS;i++) {
        uint64_t floor=s->watch.floors[i];
        if(available<floor)level++;
        else if(floor && available-floor<*distance)*distance=available-floor;
    }
    return level;
}
static void read_signals(const aios_host_sampler *s,uint64_t now,group_state *g) {
    read_pressure(s->signal_root,"pressure/memory",g);
    read_groups(s,g);
    if(now<atomic_load(&s->alarmed_until))worst(g,AIOS_PRESSURE_WARNING);
}
/* Within min_window: worse than what the latest sample said? */
static int early(aios_host_sampler *s,uint64_t now,aios_resource_sample *out,uint32_t *signals) {
    group_state g;memset(&g,0,sizeof(g));
    uint64_t available,distance;
    read_signals(s,now,&g);
    if(g.broken || read_memory(s,&g,&available)!=0)return AIOS_BUSY;    /* the next full sample says so */
    aios_pressure pressure=g.pressure_seen?g.pressure:AIOS_PRESSURE_NORMAL;
    uint32_t level=level_of(s,available,&distance);
    if(level<=s->level && severity(pressure)<=severity(s->pressure))return AIOS_BUSY;
    aios_resource_sample r;memset(&r,0,sizeof(r));
    r.timestamp_ns=now;r.valid_until_ns=aios_host_sat_add(now,s->validity_ns);
    r.available_bytes=available;r.pressure=pressure;
    r.capacity_cores=s->capacity;r.external_busy_cores=s->external;
    r.quality=(s->seen&AIOS_HOST_SIGNAL_CPU)?AIOS_SAMPLE_FRESH:AIOS_SAMPLE_PENDING;
    if(level>s->level)s->level=level;
    if(severity(pressure)>severity(s->pressure))s->pressure=pressure;
    memcpy(out,&r,sizeof(r));
    if(signals)*signals=s->seen;
    return AIOS_OK;
}
int aios_host_sampler_sample(aios_host_sampler *s,aios_resource_sample *out,
                             uint32_t *signals) {
    if(out)memset(out,0,sizeof(*out));
    if(signals)*signals=0;
    if(!s || !out)return AIOS_INVALID;
    uint64_t now;
    if(s->platform.monotonic_ns(s->platform.context,&now)!=0 || !now)return AIOS_INTERNAL;
    if(s->primed && now>=s->at_ns && now-s->at_ns<s->min_window_ns)
        return s->watching?early(s,now,out,signals):AIOS_BUSY;

    uint32_t seen=0;
    aios_resource_sample r;memset(&r,0,sizeof(r));
    r.timestamp_ns=now;r.valid_until_ns=aios_host_sat_add(now,s->validity_ns);
    r.quality=AIOS_SAMPLE_INVALID;

    group_state g;memset(&g,0,sizeof(g));
    read_signals(s,now,&g);
    r.pressure=g.pressure_seen?g.pressure:AIOS_PRESSURE_NORMAL;
    if(g.pressure_seen)seen|=AIOS_HOST_SIGNAL_PRESSURE;

    char text[TEXT_MAX_BYTES];
    int memory_ok=read_memory(s,&g,&r.available_bytes)==0;
    if(memory_ok)seen|=AIOS_HOST_SIGNAL_MEMORY|(g.memory_limited?AIOS_HOST_SIGNAL_GROUP_MEMORY:0u);

    uint64_t busy=0,total=0,self_ns=0,group_usec=0;uint32_t cpus=0;
    int cpu_ok=read_cpu(s,&busy,&total,&cpus)==0;
    if(cpu_ok && !(s->flags&AIOS_HOST_IGNORE_SELF_CPU)){
        struct timespec ts;
        if(clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&ts)!=0)cpu_ok=0;
        else self_ns=(uint64_t)ts.tv_sec*1000000000ull+(uint64_t)ts.tv_nsec;
    }
    if(cpu_ok && g.cpu_limited &&
       (aios_linux_read(g.quota_dir,"cpu.stat",text,sizeof(text))!=0 ||
        aios_linux_parse_key(text,"usage_usec",&group_usec)!=0))group_usec=0;

    /* Counters that have not advanced are not a new measurement. Say so and
       keep the baseline, unless something else must reach the FMS now. */
    if(cpu_ok && s->primed && total==s->total && memory_ok && !g.broken &&
       r.pressure==AIOS_PRESSURE_NORMAL)return AIOS_BUSY;

    if(cpu_ok){
        double capacity=(double)cpus;
        if(g.cpu_limited){
            if(g.quota_cores<capacity)capacity=g.quota_cores;
            seen|=AIOS_HOST_SIGNAL_GROUP_CPU;
        }
        r.capacity_cores=capacity;
        int same_group=strcmp(s->quota_dir,g.cpu_limited?g.quota_dir:"")==0;
        if(s->primed && now>s->at_ns && total>s->total && busy>=s->busy &&
           self_ns>=s->self_ns){
            double wall=(double)(now-s->at_ns);
            double self=(double)(self_ns-s->self_ns)/wall;
            double busy_cores=aios_host_busy_cores(busy-s->busy,total-s->total,cpus);
            double group=0.0;
            if(g.cpu_limited && same_group && s->group_usec && group_usec>=s->group_usec)
                group=(double)(group_usec-s->group_usec)*1000.0/wall-self;
            r.external_busy_cores=
                aios_host_external_cores(busy_cores,self,cpus,capacity,group);
            seen|=AIOS_HOST_SIGNAL_CPU;
        }
        /* Unchanged tick totals mean the window was too short for the kernel's
           granularity: keep the baseline and let it accumulate. */
        if(!(s->primed && total==s->total && now>s->at_ns)){
            s->primed=1;s->at_ns=now;s->busy=busy;s->total=total;
            s->self_ns=self_ns;s->group_usec=group_usec;
            strcpy(s->quota_dir,g.cpu_limited?g.quota_dir:"");
        }
    }
    if(memory_ok && cpu_ok && !g.broken)
        r.quality=(seen&AIOS_HOST_SIGNAL_CPU)?AIOS_SAMPLE_FRESH:AIOS_SAMPLE_PENDING;
    uint64_t distance;
    s->limited=g.memory_limited;s->pressure=r.pressure;s->seen=seen;
    s->level=memory_ok?level_of(s,r.available_bytes,&distance):0;
    s->available=r.available_bytes;s->read_ns=memory_ok?now:0;
    s->external=r.external_busy_cores;s->capacity=r.capacity_cores;
    memcpy(out,&r,sizeof(r));
    if(signals)*signals=seen;
    return AIOS_OK;
}
int aios_host_sampler_watch(aios_host_sampler *s,const aios_host_watch *w) {
    if(!s || (w && !w->min_look_ns))return AIOS_INVALID;
    s->watching=w!=NULL;s->level=0;
    memset(&s->watch,0,sizeof(s->watch));
    if(!w)return AIOS_OK;
    s->watch=*w;
    if(!s->watch.fall_bytes_per_s)s->watch.fall_bytes_per_s=UINT64_C(8)<<30;
    return AIOS_OK;
}
int aios_host_look(void *source,uint64_t *next) {
    aios_host_sampler *s=source;
    if(!s || !next || !s->watching)return AIOS_INVALID;
    uint64_t available=s->available,distance,now;
    if(s->platform.monotonic_ns(s->platform.context,&now)!=0)return AIOS_INTERNAL;
    /* Right after a sample its figure will do. */
    if(!s->read_ns || now<s->read_ns || now-s->read_ns>=s->watch.min_look_ns) {
        group_state g;memset(&g,0,sizeof(g));
        if(s->limited)read_groups(s,&g);
        if(g.broken || read_memory(s,&g,&available)!=0)return AIOS_INTERNAL;
    }
    uint32_t level=level_of(s,available,&distance);
    double wait=(double)distance/(double)s->watch.fall_bytes_per_s*1e9;
    *next=distance==UINT64_MAX || wait>=9e18?UINT64_MAX:(uint64_t)wait;
    if(*next<s->watch.min_look_ns)*next=s->watch.min_look_ns;
    return level>s->level;
}
void aios_linux_alarm(aios_host_sampler *s,uint64_t hold_ns) {
    uint64_t now;
    if(s->platform.monotonic_ns(s->platform.context,&now)==0)
        atomic_store(&s->alarmed_until,aios_host_sat_add(now,hold_ns));
}
int aios_host_sampler_destroy(aios_host_sampler *s) {
    if(!s)return AIOS_INVALID;
    free(s);return AIOS_OK;
}
