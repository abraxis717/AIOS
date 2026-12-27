/* What Darwin says about a machine, turned into a graph. Contains no Darwin headers, so it
 * is built and tested on every system; darwin_inventory.c asks the questions. */
#ifndef AIOS_DARWIN_GRAPH_H
#define AIOS_DARWIN_GRAPH_H
#include "../common/inventory.h"

typedef enum {DARWIN_ABSENT = 0,DARWIN_GOT = 1,DARWIN_DENIED = -1} darwin_answer;
/* sysctl by name. A number of 0 is a number; a name that is not there is ABSENT. */
typedef struct {
    void *user;
    darwin_answer (*number)(void *,const char *name,uint64_t *);
    darwin_answer (*text)(void *,const char *name,char *,size_t);
    darwin_answer (*list)(void *,const char *name,uint64_t *,uint32_t max,uint32_t *count);
} darwin_source;
/* The machine, its processors, caches and memory. The number of the machine's node. */
uint32_t aios_darwin_machine(aios_inventory *,const darwin_source *);

/* From the IORegistry. Whatever has no property is absent: has_x is 0. */
typedef struct {
    uint64_t id,up;                        /* of the entry; of the nearest PCI device above it, or 0 */
    uint32_t vendor,device,class_code,revision,link_status,link_capabilities;
    uint8_t has_vendor,has_device,has_class,has_revision,has_status,has_capabilities;
    char place[40];                        /* "pcidebug": 0:2:0, 1:0:0(2:2) */
    char name[64],driver[96];              /* the class that is matched to it, or "" */
} darwin_pci;
typedef struct {
    uint64_t id,pci;                       /* the PCI device that it is a driver of, or 0 */
    uint64_t vram_mib,cores;
    uint32_t framebuffers,displays;        /* outputs, and those that a display is attached to */
    uint8_t has_vram,has_cores,display_side;       /* display_side: outputs without an accelerator */
    char name[96],class_name[96];
} darwin_gpu;
/* Devices have to come after the one that they are below. */
void aios_darwin_devices(aios_inventory *,uint32_t machine,const darwin_pci *,uint32_t pcis,const darwin_gpu *,uint32_t gpus);
#endif
