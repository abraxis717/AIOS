/* Linux: /proc/cpuinfo, /proc/bus/pci/devices, /dev/dri, the affinity mask, debugfs if this
 * process may read it. The collector reads sysfs, /proc/self/status and the drivers.
 * macOS: host_info and system_profiler; the collector reads sysctl and the IORegistry.
 * Both: CPUID leaf 4 (Intel) or 0x8000001d (AMD), where the processor has it. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "topology_observe.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif
#ifdef __linux__
#include <sched.h>
#endif
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif

enum {TEXT=1<<20,PAIRS=4096};
static seen_number none(const char *why){return (seen_number){why,0};}
static seen_number is(uint64_t v){return (seen_number){NULL,v};}

static int by_value(const void *a,const void *b){const uint64_t x=*(const uint64_t *)a,y=*(const uint64_t *)b;return (x>y)-(x<y);}
static uint64_t distinct(uint64_t *v,size_t n) {
    size_t k=0;
    qsort(v,n,sizeof(*v),by_value);
    for(size_t i=0;i<n;i++)k+=!i || v[i]!=v[i-1];
    return k;
}
/* The next line without its end, cut to the room; NULL after the last. */
static const char *next(const char *p,char *line,size_t room) {
    if(!*p)return NULL;
    const size_t n=strcspn(p,"\n"),k=n<room?n:room-1;
    memcpy(line,p,k);line[k]=0;
    return p+n+(p[n]!=0);
}
void seen_cpuinfo(observed *o,const char *text) {
    static uint64_t package[PAIRS],core[PAIRS];
    size_t n=0,packages=0,cores=0;uint64_t in=0;char line[128];
    for(const char *p=text;(p=next(p,line,sizeof(line)))!=NULL;) {
        const char *v=strchr(line,':');
        if(!v)continue;
        if(!strncmp(line,"processor",9) && strchr("\t :",line[9]))n++;
        else if(!strncmp(line,"physical id",11) && packages<PAIRS){in=strtoul(v+1,NULL,10);package[packages++]=in;}
        else if(!strncmp(line,"core id",7) && cores<PAIRS)core[cores++]=in<<32|strtoul(v+1,NULL,10);
    }
    o->processors=n?is(n):none("/proc/cpuinfo lists no processor");
    o->packages=packages && packages==n?is(distinct(package,packages)):none("/proc/cpuinfo has no package for each processor");
    o->cores=cores && cores==n && packages==n?is(distinct(core,cores)):none("/proc/cpuinfo has no core for each processor");
}
void seen_bus(observed *o,const char *text) {
    char line[512];
    o->pcis=0;o->no_pci=NULL;
    for(const char *p=text;(p=next(p,line,sizeof(line)))!=NULL;) {
        unsigned place,id;int columns=0;const char *last="";
        if(sscanf(line,"%x %x",&place,&id)!=2){o->no_pci="/proc/bus/pci/devices has a line that is not understood";return;}
        if(o->pcis==SEEN_PCI){o->no_pci="there are more functions than this compares";return;}
        seen_pci *f=&o->pci[o->pcis++];
        memset(f,0,sizeof(*f));f->place=place;f->vendor=id>>16;f->device=id&0xffff;
        /* 17 numbers, then the driver, if there is one. */
        for(const char *q=line+strspn(line," \t");*q;q+=strspn(q," \t")){last=q;q+=strcspn(q," \t");columns++;}
        if(columns==18)(void)snprintf(f->driver,sizeof(f->driver),"%.*s",(int)strcspn(last," \t\r"),last);
    }
}
/* system_profiler SPDisplaysDataType: "Chipset Model:" for each device, "Vendor: Intel (0x8086)"
 * and "Device ID: 0x9b41" if it is on PCI, and for each display "Resolution:". */
void seen_profiler(observed *o,const char *text) {
    uint64_t gpus=0,displays=0;uint32_t vendor=0;
    o->gpu_models=0;o->no_gpu_models=NULL;
    char whole[256];
    for(const char *p=text,*x;(p=next(p,whole,sizeof(whole)))!=NULL;) {
        const char *line=whole+strspn(whole," \t");
        if(!strncmp(line,"Chipset Model:",14)){gpus++;vendor=0;}
        else if(!strncmp(line,"Vendor:",7) && (x=strstr(line,"(0x"))!=NULL)vendor=(uint32_t)strtoul(x+1,NULL,16);
        else if(!strncmp(line,"Device ID: 0x",13) && o->gpu_models<SEEN_GPUS){o->gpu[o->gpu_models].vendor=vendor;o->gpu[o->gpu_models++].device=(uint32_t)strtoul(line+11,NULL,16);}
        else if(!strncmp(line,"Resolution:",11))displays++;
    }
    o->gpus=gpus?is(gpus):none("system_profiler names no graphics device");
    o->displays=gpus?is(displays):none("system_profiler names no graphics device");
    if(!o->gpu_models)o->no_gpu_models="system_profiler gives no PCI number for a graphics device";
}

static void caches(observed *o) {
    o->no_caches="this processor has no instruction that describes its caches";
#if defined(__x86_64__) || defined(__i386__)
    unsigned a,b,c,d,leaf=4;
    if(!__get_cpuid(0,&a,&b,&c,&d))return;
    if(b==0x68747541 || b==0x6f677948)leaf=0x8000001d;     /* Auth, Hygo */
    if(leaf==4?a<4:(!__get_cpuid(0x80000001,&a,&b,&c,&d) || !(c>>22&1)))return;
    for(unsigned i=0;i<SEEN_CACHES;i++) {
        __cpuid_count(leaf,i,a,b,c,d);
        const unsigned type=a&31;
        if(!type || type>3)break;
        const uint32_t k=o->caches++;
        o->cache[k].type=type==1?'d':type==2?'i':'u';o->cache[k].level=a>>5&7;
        o->cache[k].ways=(b>>22)+1;o->cache[k].line=(b&4095)+1;
        o->cache[k].bytes=(uint64_t)((b>>22)+1)*((b>>12&1023)+1)*((b&4095)+1)*((uint64_t)c+1);
    }
    if(o->caches)o->no_caches=NULL;
#endif
}
#ifdef __linux__
static const char *text_of(const char *root,const char *name,char *out) {
    char path[4096];size_t n=0;
    if((size_t)snprintf(path,sizeof(path),"%s/%s",root?root:"",name)>=sizeof(path))return "the path is too long";
    const int fd=open(path,O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOCTTY);
    if(fd<0)return errno==EACCES || errno==EPERM?"this process may not read it":"it is not there";
    for(ssize_t got;n<TEXT && (got=read(fd,out+n,TEXT-n))>0;)n+=(size_t)got;
    (void)close(fd);
    if(n==TEXT)return "it is larger than 1 MiB";
    out[n]=0;
    return strlen(out)==n?NULL:"it is not text";
}
static int there(const char *root,const char *name){char path[4096];(void)snprintf(path,sizeof(path),"%s/%s",root?root:"",name);return access(path,F_OK)==0;}
/* The numbers of i915 in debugfs, for one device at most. */
static void units(observed *o,const char *root,char *text) {
    static const char *const names[]={"i915_sseu_status","gt0/sseu_status"};
    o->units=none("debugfs has no numbers of an i915 device for this process; only root may look");
    uint32_t devices=0;
    for(unsigned card=0;card<8;card++)for(size_t i=0;i<2;i++) {
        char name[96];
        (void)snprintf(name,sizeof(name),"sys/kernel/debug/dri/%u/%s",card,names[i]);
        if(text_of(root,name,text))continue;
        const char *p=strstr(text,"Available EU Total:");
        if(!p)continue;
        devices++;o->units=is(strtoul(p+19,NULL,10));
        break;
    }
    if(devices>1)o->units=none("more than one i915 device has numbers in debugfs");
}
void observe(observed *o,const char *root,int virtual_machine) {
    static char text[TEXT+1];
    memset(o,0,sizeof(*o));
    const char *why=text_of(root,"proc/cpuinfo",text);
    if(why)o->processors=o->packages=o->cores=none(why);else seen_cpuinfo(o,text);
    why=text_of(root,"proc/bus/pci/devices",text);
    if(why)o->no_pci=why;else seen_bus(o,text);
    units(o,root,text);
    o->gpus=o->displays=none("the kernel has no other list of them");o->no_gpu_models="the kernel has no other list of them";
    char path[4096];
    (void)snprintf(path,sizeof(path),"%s/dev/dri",root?root:"");
    DIR *d=opendir(path);
    if(!d)o->endpoints=none(errno==ENOENT?"there is no /dev/dri":"/dev/dri could not be read");
    else {
        uint64_t n=0;
        for(struct dirent *e;(e=readdir(d))!=NULL;)n+=(!strncmp(e->d_name,"card",4) || !strncmp(e->d_name,"renderD",7));
        (void)closedir(d);o->endpoints=is(n);
    }
    o->allowed=none("a recorded machine runs no process");o->no_caches="a recorded machine has no processor to ask";
    const int lima=there(root,"run/lima-boot-done") || there(root,"mnt/lima-cidata"),box=there(root,".dockerenv") || there(root,"run/.containerenv");
    o->evidence=root?"recorded":lima?"linux-lima":virtual_machine==1?(box?"linux-virtual-container":"linux-virtual"):box?"linux-container":virtual_machine==0?"linux-physical":"linux-unknown";
    if(root)return;
    cpu_set_t *set=CPU_ALLOC(8192);
    if(set) {
        const size_t n=CPU_ALLOC_SIZE(8192);
        CPU_ZERO_S(n,set);
        o->allowed=sched_getaffinity(0,n,set)==0?is((uint64_t)CPU_COUNT_S(n,set)):none("sched_getaffinity failed");
        CPU_FREE(set);
    }
    caches(o);
}
#elif defined(__APPLE__)
void observe(observed *o,const char *root,int virtual_machine) {
    static char text[TEXT+1];
    (void)root;
    memset(o,0,sizeof(*o));
    o->evidence=virtual_machine==1?"darwin-virtual":virtual_machine==0?"darwin-native":"darwin-unknown";
    host_basic_info_data_t h;mach_msg_type_number_t n=HOST_BASIC_INFO_COUNT;
    const mach_port_t host=mach_host_self();
    if(host_info(host,HOST_BASIC_INFO,(host_info_t)&h,&n)==KERN_SUCCESS){o->processors=is((uint64_t)h.logical_cpu);o->cores=is((uint64_t)h.physical_cpu);}
    else o->processors=o->cores=none("host_info failed");
    (void)mach_port_deallocate(mach_task_self(),host);
    o->packages=none("host_info has no number of packages");o->allowed=none("macOS confines no thread to processors");
    o->endpoints=none("macOS has no device files for graphics");o->units=none("macOS documents no number of units");
    o->no_pci="macOS has no second list of all PCI functions";
    caches(o);
    /* Fixed path, fixed words, no shell of the user's: mini leaves out what identifies a machine. */
    FILE *f=popen("/usr/sbin/system_profiler SPDisplaysDataType -detailLevel mini 2>/dev/null","r");
    size_t got=0;
    if(f){got=fread(text,1,TEXT,f);text[got]=0;}
    if(f && pclose(f)==0 && got && got<TEXT)seen_profiler(o,text);
    else {o->gpus=o->displays=none("system_profiler gave no answer");o->no_gpu_models="system_profiler gave no answer";}
}
#else
#error "no observations for this system"
#endif
