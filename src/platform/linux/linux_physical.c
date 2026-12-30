/* Who occupies physical memory, from /proc and /sys. */
#define _GNU_SOURCE
#include "aios/host.h"
#include "linux_host.h"
#include "linux_parse.h"
#include "../common/host_math.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TEXT 16384
#define PATHS 512
#define CLIENTS 64                     /* graphics clients that are told apart */
#define FILES 20000                    /* open files that are looked at for them */

static uint64_t kib(const char *text,const char *key,int *missing) {
    uint64_t n;
    if(aios_linux_parse_key(text,key,&n)!=0){(*missing)++;return 0;}
    return aios_host_sat_mul(n,1024);
}
static uint64_t less(uint64_t a,uint64_t b){return a>b?a-b:0;}
static int number(const char *dir,const char *name,uint64_t *out) {
    char text[64],*end;
    if(aios_linux_read(dir,name,text,sizeof(text))!=0 || !isdigit((unsigned char)text[0]))return -1;
    *out=strtoull(text,&end,0);
    return 0;
}

/* Blocks of memory that are online: near to what is installed; the firmware keeps some. */
static void installed(const char *sys,aios_physical *p) {
    char dir[PATHS],text[64];
    if((size_t)snprintf(dir,sizeof(dir),"%s/devices/system/memory",sys)>=sizeof(dir) ||
       aios_linux_read(dir,"block_size_bytes",text,sizeof(text))!=0)return;
    uint64_t size=strtoull(text,NULL,16),blocks=0;
    DIR *d=opendir(dir);if(!d)return;
    for(struct dirent *e;(e=readdir(d));) {
        if(strncmp(e->d_name,"memory",6)!=0 || !isdigit((unsigned char)e->d_name[6]))continue;
        char name[300];uint64_t on=1;
        snprintf(name,sizeof(name),"%s/online",e->d_name);
        (void)number(dir,name,&on);
        blocks+=on!=0;
    }
    closedir(d);
    if(size && blocks)aios_physical_set(p,AIOS_PHYSICAL_INSTALLED,AIOS_FIGURE_DERIVED,aios_host_sat_mul(size,blocks),size);
}
/* zram: 1 if this swap area stays in memory. One that writes back to a device does not. */
static int in_memory(const char *sys,const char *area) {
    const char *name=strrchr(area,'/');
    name=name?name+1:area;
    if(strncmp(name,"zram",4)!=0 || !isdigit((unsigned char)name[4]))return 0;
    char dir[PATHS],text[256];
    if((size_t)snprintf(dir,sizeof(dir),"%s/block/%.32s",sys,name)>=sizeof(dir))return 0;
    int rc=aios_linux_read(dir,"backing_dev",text,sizeof(text));
    return rc==1 || (rc==0 && strncmp(text,"none",4)==0);
}
static void swaps(const char *proc,const char *sys,const char *meminfo,aios_physical *p) {
    char text[TEXT];uint64_t total;
    int rc=aios_linux_read(proc,"swaps",text,sizeof(text));
    /* Absent, and no swap by the other count either: this kernel cannot swap. */
    if(rc<0 || (rc && (aios_linux_parse_key(meminfo,"SwapTotal",&total)!=0 || total)))return;
    uint64_t size[2]={0,0},used[2]={0,0};
    char *line=rc?NULL:strchr(text,'\n');      /* after the headings */
    while(line && *++line) {
        char area[256],kind[32];unsigned long long a,b;
        if(sscanf(line,"%255s %31s %llu %llu",area,kind,&a,&b)!=4)return;       /* not understood: unknown */
        int ram=in_memory(sys,area);
        size[ram]=aios_host_sat_add(size[ram],aios_host_sat_mul(a,1024));used[ram]=aios_host_sat_add(used[ram],aios_host_sat_mul(b,1024));
        if(ram)p->ram_swaps++;else p->disk_swaps++;
        line=strchr(line,'\n');
    }
    p->swap_known=1;
    aios_physical_set(p,AIOS_PHYSICAL_SWAP_DISK,AIOS_FIGURE_MEASURED,size[0],0);
    aios_physical_set(p,AIOS_PHYSICAL_SWAP_DISK_USED,AIOS_FIGURE_MEASURED,used[0],0);
    aios_physical_set(p,AIOS_PHYSICAL_SWAP_RAM,AIOS_FIGURE_MEASURED,size[1],0);
    aios_physical_set(p,AIOS_PHYSICAL_SWAP_RAM_USED,AIOS_FIGURE_MEASURED,used[1],0);
}
static void compressed(const char *sys,const char *meminfo,aios_physical *p) {
    int missing=0;
    uint64_t held=kib(meminfo,"Zswap",&missing),content=kib(meminfo,"Zswapped",&missing);
    char dir[PATHS],text[256];
    if((size_t)snprintf(dir,sizeof(dir),"%s/block",sys)>=sizeof(dir))return;
    DIR *d=opendir(dir);
    if(d) {
        for(struct dirent *e;(e=readdir(d));) {
            char name[300];unsigned long long original,stored,occupied;
            if(strncmp(e->d_name,"zram",4)!=0)continue;
            snprintf(name,sizeof(name),"%s/mm_stat",e->d_name);
            if(aios_linux_read(dir,name,text,sizeof(text))!=0 || sscanf(text,"%llu %llu %llu",&original,&stored,&occupied)!=3)continue;
            held=aios_host_sat_add(held,occupied);content=aios_host_sat_add(content,original);
        }
        closedir(d);
    }
    aios_physical_set(p,AIOS_PHYSICAL_COMPRESSED,AIOS_FIGURE_MEASURED,held,0);
    aios_physical_set(p,AIOS_PHYSICAL_COMPRESSED_CONTENT,AIOS_FIGURE_MEASURED,content,0);
}
/* Drivers that tell in /proc/<pid>/fdinfo what a client of theirs has resident in system memory.
   Only processes that this one may look into, so it is an estimate from below. */
static int client_memory(const char *proc,uint64_t *bytes) {
    struct {char device[24];unsigned long long id;} seen[CLIENTS];uint32_t clients=0,looked=0;
    *bytes=0;
    DIR *all=opendir(proc);if(!all)return 0;
    for(struct dirent *e;(e=readdir(all)) && looked<FILES && clients<CLIENTS;) {
        if(!isdigit((unsigned char)e->d_name[0]))continue;
        char dir[PATHS];
        if((size_t)snprintf(dir,sizeof(dir),"%s/%.16s/fdinfo",proc,e->d_name)>=sizeof(dir))continue;
        DIR *files=opendir(dir);if(!files)continue;
        for(struct dirent *f;(f=readdir(files)) && looked<FILES && clients<CLIENTS;) {
            char text[4096],device[24]="";uint64_t id,n,sum=0;int any=0;
            if(f->d_name[0]=='.')continue;
            looked++;
            if(aios_linux_read(dir,f->d_name,text,sizeof(text))!=0 || aios_linux_parse_key(text,"drm-client-id",&id)!=0)continue;
            (void)aios_linux_parse_text(text,"drm-pdev",device,sizeof(device));
            uint32_t i=0;
            while(i<clients && (seen[i].id!=id || strcmp(seen[i].device,device)!=0))i++;
            if(i<clients)continue;             /* another descriptor of the same */
            static const char *const keys[]={"drm-resident-system0","drm-resident-system","drm-resident-gtt","drm-resident-stolen-system0"};
            for(size_t k=0;k<sizeof(keys)/sizeof(keys[0]);k++) {
                char value[48],*unit;
                if(aios_linux_parse_text(text,keys[k],value,sizeof(value))!=0)continue;
                n=strtoull(value,&unit,10);
                while(*unit==' ')unit++;
                sum=aios_host_sat_add(sum,aios_host_sat_mul(n,strncmp(unit,"KiB",3)==0?1024:strncmp(unit,"MiB",3)==0?1048576:1));any=1;
            }
            if(!any)continue;
            strcpy(seen[clients].device,device);seen[clients++].id=id;
            *bytes=aios_host_sat_add(*bytes,sum);
        }
        closedir(files);
    }
    closedir(all);
    return clients!=0;
}
static void graphics(const char *proc,const char *sys,aios_physical *p) {
    char dir[PATHS];uint64_t total=0,used=0,shared=0;int dedicated=0,gtt=0;
    if((size_t)snprintf(dir,sizeof(dir),"%s/class/drm",sys)>=sizeof(dir))return;
    DIR *d=opendir(dir);if(!d)return;
    for(struct dirent *e;(e=readdir(d));) {
        if(strncmp(e->d_name,"card",4)!=0 || strchr(e->d_name,'-'))continue;
        char card[PATHS+64];uint64_t n;
        if((size_t)snprintf(card,sizeof(card),"%s/%.32s/device",dir,e->d_name)>=sizeof(card))continue;
        if(number(card,"mem_info_vram_total",&n)==0){total+=n;dedicated=1;}
        if(number(card,"mem_info_vram_used",&n)==0)used+=n;
        if(number(card,"mem_info_gtt_used",&n)==0){shared+=n;gtt=1;}
    }
    closedir(d);
    if(dedicated) {
        aios_physical_set(p,AIOS_PHYSICAL_GPU_DEDICATED,AIOS_FIGURE_MEASURED,total,0);
        aios_physical_set(p,AIOS_PHYSICAL_GPU_DEDICATED_USED,AIOS_FIGURE_MEASURED,used,0);
    }
    if(gtt)aios_physical_set(p,AIOS_PHYSICAL_GPU_SHARED,AIOS_FIGURE_MEASURED,shared,0);
    else if(client_memory(proc,&shared))aios_physical_set(p,AIOS_PHYSICAL_GPU_SHARED,AIOS_FIGURE_ESTIMATED,shared,shared);
}

int aios_host_physical(const aios_platform *platform,const aios_host_physical_config *c,aios_physical *out) {
    if(!platform || !platform->monotonic_ns || !out || (c && (c->size!=sizeof(*c) || (c->flags&~AIOS_HOST_PHYSICAL_QUICK))))return AIOS_INVALID;
    const char *proc=c && c->signal_root?c->signal_root:"/proc",*sys=c && c->system_root?c->system_root:"/sys";
    aios_physical_init(out);
    aios_physical p;aios_physical_init(&p);
    if(platform->monotonic_ns(platform->context,&p.timestamp_ns)!=0 || !p.timestamp_ns)return AIOS_INTERNAL;
    char text[TEXT];int missing=0,rare=0;
    if(aios_linux_read(proc,"meminfo",text,sizeof(text))!=0)return AIOS_INTERNAL;
    uint64_t total=kib(text,"MemTotal",&missing),available=kib(text,"MemAvailable",&missing),free=kib(text,"MemFree",&missing),
        anonymous=kib(text,"AnonPages",&missing),shared=kib(text,"Shmem",&missing),cached=kib(text,"Cached",&missing),
        buffers=kib(text,"Buffers",&missing),slab=kib(text,"SUnreclaim",&missing),tables=kib(text,"PageTables",&missing);
    if(missing || !total)return AIOS_INTERNAL;
    /* Stacks are taken from the area of vmalloc: the larger of the two has both. */
    uint64_t mapped=kib(text,"VmallocUsed",&rare),stacks=kib(text,"KernelStack",&rare);
    uint64_t kernel=slab+tables+(mapped>stacks?mapped:stacks)+kib(text,"Percpu",&rare)+kib(text,"SecPageTables",&rare);
    uint64_t file=less(cached+buffers,shared),known=free+anonymous+shared+file+kernel+kib(text,"SReclaimable",&rare);
    aios_physical_set(&p,AIOS_PHYSICAL_USABLE,AIOS_FIGURE_MEASURED,total,0);
    aios_physical_set(&p,AIOS_PHYSICAL_FREE,AIOS_FIGURE_MEASURED,free,0);
    aios_physical_set(&p,AIOS_PHYSICAL_AVAILABLE,AIOS_FIGURE_ESTIMATED,available,less(available,free)/2);
    aios_physical_set(&p,AIOS_PHYSICAL_ANONYMOUS,AIOS_FIGURE_MEASURED,anonymous,0);
    aios_physical_set(&p,AIOS_PHYSICAL_SHARED,AIOS_FIGURE_MEASURED,shared,0);
    aios_physical_set(&p,AIOS_PHYSICAL_FILE,AIOS_FIGURE_DERIVED,file,0);
    /* What drivers have taken page by page is in no counter: that is how far it may be off. */
    aios_physical_set(&p,AIOS_PHYSICAL_KERNEL,AIOS_FIGURE_DERIVED,kernel,less(total,known));
    aios_physical_set(&p,AIOS_PHYSICAL_RECLAIMABLE,AIOS_FIGURE_ESTIMATED,less(available,free),less(available,free)/2);
    swaps(proc,sys,text,&p);
    compressed(sys,text,&p);
    if(aios_linux_read(proc,"pressure/memory",text,sizeof(text))==0 && aios_linux_parse_psi(text,&p.stall_some_x100,&p.stall_full_x100)==0)
        p.stall_known=1;
    if(!c || !(c->flags&AIOS_HOST_PHYSICAL_QUICK)){installed(sys,&p);graphics(proc,sys,&p);}
    aios_physical_derive(&p);
    *out=p;
    return AIOS_OK;
}

int aios_host_process_started(int64_t pid,uint64_t *started) {
    if(started)*started=0;
    if(pid<=0 || !started)return AIOS_INVALID;
    char dir[48],text[1024];
    snprintf(dir,sizeof(dir),"/proc/%lld",(long long)pid);
    if(aios_linux_read(dir,"stat",text,sizeof(text))!=0)return AIOS_STALE;
    /* The name may have anything in it, but no parenthesis after its own. */
    const char *at=strrchr(text,')');
    for(int field=2;at && field<22;field++)at=strchr(at+1,' ');
    unsigned long long ticks;
    if(!at || sscanf(at," %llu",&ticks)!=1)return AIOS_INTERNAL;
    if(at && strrchr(text,')')[2]=='Z')return AIOS_STALE;       /* over, only not collected */
    *started=(uint64_t)ticks+1;                /* never 0 */
    return AIOS_OK;
}
int aios_host_process_memory(int64_t pid,uint64_t *proportional,uint64_t *private_bytes) {
    if(proportional)*proportional=0;
    if(private_bytes)*private_bytes=0;
    if(pid<=0 || !proportional || !private_bytes)return AIOS_INVALID;
    char dir[48],text[4096];uint64_t pss,clean,dirty;
    snprintf(dir,sizeof(dir),"/proc/%lld",(long long)pid);
    const char *table=NULL;
    if(aios_linux_read(dir,"smaps_rollup",text,sizeof(text))!=0 || !(table=strchr(text,'\n')) ||
       aios_linux_parse_key(table+1,"Pss",&pss)!=0 || aios_linux_parse_key(table+1,"Private_Clean",&clean)!=0 ||
       aios_linux_parse_key(table+1,"Private_Dirty",&dirty)!=0)return AIOS_REFUSED;
    *proportional=aios_host_sat_mul(pss,1024);*private_bytes=aios_host_sat_mul(clean+dirty,1024);
    return AIOS_OK;
}
