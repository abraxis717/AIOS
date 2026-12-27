/* Private to the Linux collector: files of this system or of a recorded one, read by the
   same code. */
#ifndef AIOS_LINUX_INVENTORY_H
#define AIOS_LINUX_INVENTORY_H
#include "../common/inventory.h"
#include "aios/topology.h"

#define SCAN_PATH 1024
#define SCAN_TEXT 65536u
#define SCAN_CACHES 16u                    /* directories of caches that a processor may have */
typedef enum {FILE_GOT=0,FILE_ABSENT,FILE_DENIED,FILE_CUT,FILE_FAILED} file_state;
typedef struct {char *names;uint32_t *at;uint32_t count;size_t bytes;file_state state;} listing;
typedef struct {char address[16];uint32_t node;} pci_place;
typedef struct {
    aios_inventory *g;
    const char *root;                      /* NULL: this system */
    char base[SCAN_PATH];                  /* sys, without links in it, to cut from resolved paths */
    char text[SCAN_TEXT];
    char line[8192];                       /* the flags of a processor are some 2000 characters */
    unsigned char *answer;                 /* limits.response_bytes, taken when a driver is asked */
    unsigned char set[AIOS_TOPOLOGY_PROCESSORS];
    uint32_t processor[AIOS_TOPOLOGY_PROCESSORS];                  /* nodes by the system's number */
    uint32_t cache[SCAN_CACHES][AIOS_TOPOLOGY_PROCESSORS];
    pci_place *pci;uint32_t pci_count;size_t pci_bytes;
    uint64_t began;
    uint32_t open;
} scan;

/* tree: "sys", "proc", "cgroup", "query" or "dev"; the text ends in 0 and has no last line feed. */
file_state scan_read(scan *,const char *tree,const char *format,...);
file_state scan_bytes(scan *,const char *path,unsigned char *out,size_t room,size_t *n);
int scan_path(const scan *,char *out,size_t room,const char *tree,const char *name);
/* Names of a directory, sorted. Release always. */
listing scan_list(scan *,const char *path);
#define scan_name(l,i) ((l)->names+(l)->at[i])
void scan_release(scan *,listing *);
/* Where a link in sys leads, from sys on: "devices/pci0000:00/0000:00:02.0". */
int scan_resolve(scan *,const char *name,char *out,size_t room);
int scan_there(scan *,const char *tree,const char *name);
int scan_late(scan *);                     /* 1: the deadline has passed; remembers it */
int scan_whole(const char *text,uint64_t *value);      /* decimal, or 0x and hexadecimal, and no more */
/* A file with one number as a fact, or why there is none. */
void scan_number(scan *,uint32_t node,const char *fact,const char *unit,const char *source,uint32_t scope,const char *format,...);
uint32_t scan_state(file_state);           /* aios_fact_state */
const char *scan_reason(file_state);
int scan_pci_address(const char *text);    /* 1: "0000:00:02.0", or with a longer domain */

void scan_graphics(scan *);                /* linux_graphics.c, after the PCI functions */

/* linux_drm.c: asks a driver. Only reads; no buffer, context or queue is made. */
typedef enum {ASK_I915_TOPOLOGY=0,ASK_I915_ENGINES,ASK_I915_MEMORY,ASK_XE_CONFIG,ASK_XE_MEMORY,ASK_XE_GTS,ASK_XE_ENGINES,ASK_XE_TOPOLOGY,ASKS} ask_what;
typedef enum {ASKED=0,ASK_DENIED,ASK_UNSUPPORTED,ASK_TOO_LONG,ASK_FAILED,ASK_NOT_BUILT} ask_state;
ask_state aios_drm_ask(const char *device,ask_what,unsigned char *out,size_t room,size_t *n);
#endif
