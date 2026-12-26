/* Topology from sysfs, /proc and the control groups. Every part is optional: what is
   missing or contradicts itself is left unknown. */
#define _GNU_SOURCE
#include "linux_host.h"
#include "linux_parse.h"
#include "../common/topology.h"
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#define NONE AIOS_TOPOLOGY_NONE
#define MOST AIOS_TOPOLOGY_PROCESSORS
#define TEXT 16384
#define PATH 1024
#define NODES 1024                          /* numbers of nodes that are looked at */
typedef struct {
    aios_topology *t;
    const char *system,*signals,*groups;
    char text[TEXT];
    unsigned char set[MOST];
    uint32_t number[MOST];                  /* work space, by processor number */
} reader;

static int list(reader *r,const char *dir,const char *name,uint32_t *count) {
    return aios_linux_read(dir,name,r->text,sizeof(r->text))==0 &&
           aios_linux_parse_list(r->text,r->set,MOST,count)==0?0:-1;
}
static int of_cpu(reader *r,uint32_t id,const char *name) {
    char path[64];
    (void)snprintf(path,sizeof(path),"system/cpu/cpu%u/%s",id,name);
    return aios_linux_read(r->system,path,r->text,sizeof(r->text));
}
static int whole(const char *text,uint64_t *out) {
    int unlimited;
    return aios_linux_parse_limit(text,out,&unlimited)==0 && !unlimited?0:-1;
}
/* Numbers a set of values from 0 in the order in which they are met. */
static uint32_t ordinal(uint32_t *seen,uint32_t *n,uint32_t value) {
    for(uint32_t i=0;i<*n;i++)if(seen[i]==value)return i;
    seen[*n]=value;
    return (*n)++;
}
/* A core is the first processor of the list of those that share it. A list that does not
   contain the processor it belongs to is not worth anything. */
static int read_cores(reader *r) {
    aios_topology_info *i=&r->t->info;
    uint32_t n=0;
    for(uint32_t k=0;k<i->online;k++) {
        const uint32_t id=r->t->processor[k].id;
        uint32_t count,first=0;
        if(of_cpu(r,id,"topology/core_cpus_list")!=0 && of_cpu(r,id,"topology/thread_siblings_list")!=0)return -1;
        if(aios_linux_parse_list(r->text,r->set,MOST,&count)!=0 || !r->set[id])return -1;
        while(!r->set[first])first++;
        r->t->processor[k].core=ordinal(r->number,&n,first);
    }
    return 0;
}
static int read_packages(reader *r) {
    aios_topology_info *i=&r->t->info;
    uint32_t n=0;
    for(uint32_t k=0;k<i->online;k++) {
        uint64_t package;                   /* -1 on machines without */
        if(of_cpu(r,r->t->processor[k].id,"topology/physical_package_id")!=0 || whole(r->text,&package)!=0 ||
           package>UINT32_MAX-1)return -1;
        r->t->processor[k].package=ordinal(r->number,&n,(uint32_t)package);
    }
    return 0;
}
static void read_nodes(reader *r) {
    aios_topology *t=r->t;
    unsigned char there[NODES];uint32_t count;
    if(aios_linux_read(r->system,"system/node/online",r->text,sizeof(r->text))!=0 ||
       aios_linux_parse_list(r->text,there,NODES,&count)!=0 || !count)return;
    for(uint32_t n=0;n<NODES && t->info.nodes<AIOS_TOPOLOGY_NODES;n++) {
        char name[64];uint32_t cpus;uint64_t kib=0;
        if(!there[n])continue;
        (void)snprintf(name,sizeof(name),"system/node/node%u/cpulist",n);
        if(list(r,r->system,name,&cpus)!=0)continue;
        aios_topology_node *x=&t->node[t->info.nodes];
        x->id=n;
        for(uint32_t k=0;k<t->info.online;k++)if(r->set[t->processor[k].id])t->processor[k].node=t->info.nodes;
        (void)snprintf(name,sizeof(name),"system/node/node%u/meminfo",n);
        if(aios_linux_read(r->system,name,r->text,sizeof(r->text))==0) {
            const char *total=strstr(r->text,"MemTotal:"),*left=strstr(r->text,"MemFree:");
            if(total && aios_linux_parse_key(total,"MemTotal",&kib)==0)x->total_bytes=kib*1024;
            if(left && aios_linux_parse_key(left,"MemFree",&kib)==0)x->free_bytes=kib*1024;
        }
        t->info.nodes++;
    }
    if(t->info.nodes)t->info.known|=AIOS_TOPOLOGY_MEMORY;
}
/* Processors with two or three kinds of core list them as devices of their own (x86).
   Elsewhere each says how much it can do, relative to the best one. */
static void read_classes(reader *r) {
    static const char *const units[]={"cpu_core","cpu_atom","cpu_lowpower"};
    aios_topology *t=r->t;
    uint32_t n=0,covered=0;
    for(size_t u=0;u<sizeof(units)/sizeof(units[0]);u++) {
        char name[64];uint32_t count,members=0;
        (void)snprintf(name,sizeof(name),"%s/cpus",units[u]);
        if(list(r,r->system,name,&count)!=0)continue;
        for(uint32_t k=0;k<t->info.online;k++)
            if(r->set[t->processor[k].id] && t->processor[k].processor_class==NONE){t->processor[k].processor_class=n;members++;}
        if(!members)continue;
        (void)snprintf(t->kind[n].name,sizeof(t->kind[n].name),"%s",units[u]);
        covered+=members;n++;
    }
    if(n && covered==t->info.online){t->info.classes=n;t->info.known|=AIOS_TOPOLOGY_KINDS;return;}
    uint32_t capacity[AIOS_TOPOLOGY_CLASSES];
    memset(t->kind,0,sizeof(t->kind));n=0;
    for(uint32_t k=0;k<t->info.online;k++) {
        uint64_t c;
        t->processor[k].processor_class=NONE;
        if(of_cpu(r,t->processor[k].id,"cpu_capacity")!=0 || whole(r->text,&c)!=0 || !c || c>1024)goto unknown;
        r->number[k]=(uint32_t)c;
        uint32_t at=0;
        while(at<n && capacity[at]>c)at++;
        if(at<n && capacity[at]==c)continue;
        if(n==AIOS_TOPOLOGY_CLASSES)goto unknown;
        memmove(&capacity[at+1],&capacity[at],(n-at)*sizeof(capacity[0]));
        capacity[at]=(uint32_t)c;n++;
    }
    for(uint32_t k=0;k<t->info.online;k++)
        for(uint32_t c=0;c<n;c++)if(capacity[c]==r->number[k])t->processor[k].processor_class=c;
    for(uint32_t c=0;c<n;c++)t->kind[c].capacity=capacity[c];
    t->info.classes=n;t->info.known|=AIOS_TOPOLOGY_KINDS;
    return;
unknown:
    for(uint32_t k=0;k<t->info.online;k++)t->processor[k].processor_class=NONE;
}
/* The least of the quotas from this process's group up to the root. */
static double read_quota(reader *r) {
    char relative[PATH/2],dir[PATH];double least=0;
    if(aios_linux_read(r->signals,"self/cgroup",r->text,sizeof(r->text))!=0 ||
       aios_linux_parse_cgroup_path(r->text,relative,sizeof(relative))!=0)return 0;
    if(strstr(relative,".."))relative[1]=0;         /* outside our namespace root */
    const int n=snprintf(dir,sizeof(dir),"%s%s",r->groups,relative);
    if(n<0 || (size_t)n>=sizeof(dir))return 0;
    const size_t root=strlen(r->groups);
    while(strlen(dir)>root && dir[strlen(dir)-1]=='/')dir[strlen(dir)-1]=0;
    for(;;) {
        double cores;int unlimited;
        if(aios_linux_read(dir,"cpu.max",r->text,sizeof(r->text))==0 &&
           aios_linux_parse_cpu_max(r->text,&cores,&unlimited)==0 && !unlimited && (!(least>0) || cores<least))least=cores;
        char *slash=strrchr(dir,'/');
        if(!slash || (size_t)(slash-dir)<root)return least;
        *slash=0;
    }
}
int aios_topology_create(const aios_topology_config *c,aios_topology **out) {
    if(out)*out=NULL;
    if(!out)return AIOS_INVALID;
    reader *r=calloc(1,sizeof(*r));aios_topology *t=calloc(1,sizeof(*t));
    if(!r || !t){free(r);free(t);return AIOS_NOMEM;}
    r->t=t;
    r->system=c && c->system_root?c->system_root:"/sys/devices";
    r->signals=c && c->signal_root?c->signal_root:"/proc";
    r->groups=c && c->group_root?c->group_root:"/sys/fs/cgroup";
    aios_topology_info *i=&t->info;
    uint32_t count;uint64_t kib;
    if(list(r,r->system,"system/cpu/present",&count)==0)i->present=count;
    if(list(r,r->system,"system/cpu/online",&count)==0 && count) {
        uint32_t listed=0;
        for(uint32_t id=0;id<MOST;id++)listed+=r->set[id];
        t->processor=calloc(listed?listed:1,sizeof(*t->processor));
        if(!t->processor){free(r);free(t);return AIOS_NOMEM;}
        for(uint32_t id=0;id<MOST;id++)
            if(r->set[id])t->processor[i->online++]=(aios_processor){id,NONE,NONE,NONE,NONE,1};
        i->known|=AIOS_TOPOLOGY_LISTED;
        if(i->present<i->online)i->present=i->online;
        if(read_cores(r)==0)i->known|=AIOS_TOPOLOGY_CORES;
        else for(uint32_t k=0;k<i->online;k++)t->processor[k].core=NONE;
        if(read_packages(r)==0)i->known|=AIOS_TOPOLOGY_PACKAGES;
        else for(uint32_t k=0;k<i->online;k++)t->processor[k].package=NONE;
        read_nodes(r);
        read_classes(r);
        /* What the kernel lets this thread use, with its set of processors already in it. */
        char allowed[TEXT/4];
        if((aios_linux_read(r->signals,"thread-self/status",r->text,sizeof(r->text))==0 ||
            aios_linux_read(r->signals,"self/status",r->text,sizeof(r->text))==0) &&
           aios_linux_parse_text(r->text,"Cpus_allowed_list",allowed,sizeof(allowed))==0 &&
           aios_linux_parse_list(allowed,r->set,MOST,&count)==0 && count) {
            for(uint32_t k=0;k<i->online;k++)t->processor[k].allowed=r->set[t->processor[k].id];
            i->known|=AIOS_TOPOLOGY_ALLOWED;
        }
        aios_topology_count(t);
    }
    i->quota_cores=read_quota(r);
    (void)aios_linux_read(r->signals,"cpuinfo",r->text,sizeof(r->text));     /* cut off on a large machine */
    if(aios_linux_parse_text(r->text,"model name",i->name,sizeof(i->name))<0)i->name[0]=0;
    if(aios_linux_read(r->signals,"meminfo",r->text,sizeof(r->text))==0 &&
       aios_linux_parse_key(r->text,"MemTotal",&kib)==0)i->total_bytes=kib*1024;
    free(r);
    *out=t;return AIOS_OK;
}

int aios_topology_can_bind(void){return 1;}
int aios_topology_bind_thread(const uint32_t *ids,uint32_t n) {
    uint32_t most=0;
    for(uint32_t i=0;i<n;i++)if(ids[i]>most)most=ids[i];
    cpu_set_t *set=CPU_ALLOC(most+1);
    if(!set || !n){if(set)CPU_FREE(set);return -1;}
    const size_t bytes=CPU_ALLOC_SIZE(most+1);
    CPU_ZERO_S(bytes,set);
    for(uint32_t i=0;i<n;i++)CPU_SET_S(ids[i],bytes,set);
    const int rc=sched_setaffinity(0,bytes,set);     /* 0: the calling thread */
    CPU_FREE(set);
    return rc==0?0:-1;
}
int aios_topology_bind_memory(void *address,size_t bytes,uint32_t node) {
    enum {PREFERRED=1,BITS=8*sizeof(unsigned long)};         /* MPOL_PREFERRED of the kernel */
    unsigned long mask[NODES/BITS];
    if(node>=NODES-1)return -1;
    memset(mask,0,sizeof(mask));
    mask[node/BITS]=1ul<<(node%BITS);
    return syscall(SYS_mbind,address,bytes,PREFERRED,mask,(unsigned long)NODES,0u)==0?0:-1;
}
