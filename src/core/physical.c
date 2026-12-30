/* Figures of physical memory and what follows from them. */
#include "aios/physical.h"
#include <string.h>

static uint64_t add(uint64_t a,uint64_t b){return a>UINT64_MAX-b?UINT64_MAX:a+b;}
static uint64_t sub(uint64_t a,uint64_t b){return a>b?a-b:0;}

void aios_physical_init(aios_physical *p) {
    if(!p)return;
    memset(p,0,sizeof(*p));p->size=sizeof(*p);
}
void aios_physical_set(aios_physical *p,aios_physical_figure f,aios_figure_source source,uint64_t bytes,uint64_t uncertainty) {
    if(!p || (unsigned)f>=AIOS_PHYSICAL_FIGURES)return;
    p->at[f]=(aios_figure){source?bytes:0,source?uncertainty:0,(uint32_t)source,0};
}
int aios_physical_get(const aios_physical *p,aios_physical_figure f,uint64_t *bytes) {
    if(bytes)*bytes=0;
    if(!p || (unsigned)f>=AIOS_PHYSICAL_FIGURES || !p->at[f].source)return 0;
    if(bytes)*bytes=p->at[f].bytes;
    return 1;
}
#define KNOWN(f) (p->at[AIOS_PHYSICAL_##f].source!=0)
#define BYTES(f) (p->at[AIOS_PHYSICAL_##f].bytes)
#define OFF(f) (p->at[AIOS_PHYSICAL_##f].uncertainty)
void aios_physical_derive(aios_physical *p) {
    if(!p)return;
    /* Programs hold anonymous and shared pages. File pages are nobody's: whoever reads the
       file next has them too. Of those, what is ours has been charged to our groups. */
    if(KNOWN(ANONYMOUS) && KNOWN(SHARED)) {
        /* What a workload uses has been drawn in the ledger, so the larger one has both. */
        uint64_t ours=BYTES(COMMITTED)>BYTES(WORKLOADS)?BYTES(COMMITTED):BYTES(WORKLOADS);
        uint64_t all=add(BYTES(ANONYMOUS),BYTES(SHARED));
        aios_physical_set(p,AIOS_PHYSICAL_UNMANAGED,AIOS_FIGURE_DERIVED,sub(all,ours),
            add(add(OFF(ANONYMOUS),OFF(SHARED)),add(OFF(WORKLOADS),ours>all?ours-all:0)));
    } else aios_physical_set(p,AIOS_PHYSICAL_UNMANAGED,AIOS_FIGURE_UNKNOWN,0,0);
    if(KNOWN(AVAILABLE))
        aios_physical_set(p,AIOS_PHYSICAL_HEADROOM,AIOS_FIGURE_DERIVED,sub(BYTES(AVAILABLE),add(BYTES(RESERVED),BYTES(PROTECTED))),
            OFF(AVAILABLE));
    else aios_physical_set(p,AIOS_PHYSICAL_HEADROOM,AIOS_FIGURE_UNKNOWN,0,0);
}
int aios_physical_check(const aios_physical *p,uint32_t *which) {
    static const struct {uint8_t part,whole;} within[]={
        {AIOS_PHYSICAL_USABLE,AIOS_PHYSICAL_INSTALLED},{AIOS_PHYSICAL_FREE,AIOS_PHYSICAL_USABLE},
        {AIOS_PHYSICAL_AVAILABLE,AIOS_PHYSICAL_USABLE},{AIOS_PHYSICAL_KERNEL,AIOS_PHYSICAL_USABLE},
        {AIOS_PHYSICAL_ANONYMOUS,AIOS_PHYSICAL_USABLE},{AIOS_PHYSICAL_SHARED,AIOS_PHYSICAL_USABLE},
        {AIOS_PHYSICAL_FILE,AIOS_PHYSICAL_USABLE},{AIOS_PHYSICAL_COMPRESSED,AIOS_PHYSICAL_USABLE},
        {AIOS_PHYSICAL_RECLAIMABLE,AIOS_PHYSICAL_USABLE},{AIOS_PHYSICAL_GPU_SHARED,AIOS_PHYSICAL_USABLE},
        {AIOS_PHYSICAL_GPU_DEDICATED_USED,AIOS_PHYSICAL_GPU_DEDICATED},{AIOS_PHYSICAL_SWAP_DISK_USED,AIOS_PHYSICAL_SWAP_DISK},
        {AIOS_PHYSICAL_SWAP_RAM_USED,AIOS_PHYSICAL_SWAP_RAM},{AIOS_PHYSICAL_HEADROOM,AIOS_PHYSICAL_AVAILABLE}};
    static const uint8_t occupants[]={AIOS_PHYSICAL_FREE,AIOS_PHYSICAL_KERNEL,AIOS_PHYSICAL_ANONYMOUS,AIOS_PHYSICAL_SHARED,
        AIOS_PHYSICAL_FILE,AIOS_PHYSICAL_COMPRESSED};
    if(which)*which=AIOS_PHYSICAL_FIGURES;
    if(!p || p->size!=sizeof(*p))return AIOS_INVALID;
    for(size_t i=0;i<sizeof(within)/sizeof(within[0]);i++) {
        const aios_figure *a=&p->at[within[i].part],*b=&p->at[within[i].whole];
        if(a->source && b->source && sub(a->bytes,b->bytes)>add(a->uncertainty,b->uncertainty)) {
            if(which)*which=within[i].part;
            return AIOS_INVALID;
        }
    }
    if(!KNOWN(USABLE))return AIOS_OK;
    uint64_t sum=0,off=OFF(USABLE);
    for(size_t i=0;i<sizeof(occupants);i++) {
        const aios_figure *a=&p->at[occupants[i]];
        sum=add(sum,a->bytes);off=add(off,a->uncertainty);
        if(sub(sum,BYTES(USABLE))>off) {
            if(which)*which=occupants[i];
            return AIOS_INVALID;
        }
    }
    return AIOS_OK;
}
const char *aios_physical_name(uint32_t f) {
    static const char *const names[AIOS_PHYSICAL_FIGURES]={"installed","usable","free","available","kernel","anonymous","shared","file",
        "compressed","reclaimable","compressed_content","gpu_shared","gpu_dedicated","gpu_dedicated_used","swap_disk","swap_disk_used",
        "swap_ram","swap_ram_used","reserved","committed","workloads","unmanaged","protected","headroom"};
    return f<AIOS_PHYSICAL_FIGURES?names[f]:"unknown";
}
const char *aios_figure_source_name(uint32_t s) {
    static const char *const names[]={"unknown","measured","derived","estimated","declared","accounted"};
    return s<sizeof(names)/sizeof(names[0])?names[s]:"unknown";
}
