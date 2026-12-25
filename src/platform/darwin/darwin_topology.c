/* Topology from sysctl. Darwin says how many cores of each kind there are, but not which
   logical processor is which, and does not let a program choose: placement is refused. */
#include "../common/topology.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>

static uint32_t number(const char *name) {
    int value=0;size_t size=sizeof(value);
    return sysctlbyname(name,&value,&size,NULL,0)==0 && value>0?(uint32_t)value:0;
}
static void text(const char *name,char *out,size_t size) {
    size_t n=size-1;
    if(sysctlbyname(name,out,&n,NULL,0)!=0)n=0;
    out[n<size?n:size-1]=0;
}
int aios_topology_create(const aios_topology_config *c,aios_topology **out) {
    (void)c;
    if(out)*out=NULL;
    if(!out)return AIOS_INVALID;
    aios_topology *t=calloc(1,sizeof(*t));if(!t)return AIOS_NOMEM;
    aios_topology_info *i=&t->info;
    i->present=number("hw.logicalcpu_max");i->online=number("hw.logicalcpu");
    if(i->present<i->online)i->present=i->online;
    i->allowed=i->online;
    i->cores=number("hw.physicalcpu");
    if(i->cores){i->known|=AIOS_TOPOLOGY_CORES;i->allowed_cores=i->cores;i->smt=i->online>i->cores?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO;}
    i->packages=number("hw.packages");if(i->packages)i->known|=AIOS_TOPOLOGY_PACKAGES;
    /* One level on machines with one kind of core; absent before macOS 12. */
    const uint32_t levels=number("hw.nperflevels");
    for(uint32_t k=0;k<levels && k<AIOS_TOPOLOGY_CLASSES;k++) {
        char name[48];
        (void)snprintf(name,sizeof(name),"hw.perflevel%u.logicalcpu",k);t->kind[k].processors=number(name);
        (void)snprintf(name,sizeof(name),"hw.perflevel%u.physicalcpu",k);t->kind[k].cores=number(name);
        (void)snprintf(name,sizeof(name),"hw.perflevel%u.name",k);text(name,t->kind[k].name,sizeof(t->kind[k].name));
        i->classes=k+1;i->known|=AIOS_TOPOLOGY_KINDS;
    }
    text("machdep.cpu.brand_string",i->name,sizeof(i->name));
    uint64_t bytes=0;size_t size=sizeof(bytes);
    if(sysctlbyname("hw.memsize",&bytes,&size,NULL,0)==0)i->total_bytes=bytes;
    *out=t;return AIOS_OK;
}
int aios_topology_can_bind(void){return 0;}
int aios_topology_bind_thread(const uint32_t *ids,uint32_t n){(void)ids;(void)n;return -1;}
int aios_topology_bind_memory(void *address,size_t bytes,uint32_t node){(void)address;(void)bytes;(void)node;return -1;}
