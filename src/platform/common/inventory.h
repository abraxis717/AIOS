/* How a collector fills a snapshot. Private to the platform layer; no header of a system,
 * so the parts that only turn answers into a graph are built and tested everywhere.
 *
 * Text named "constant" has to live as long as the program; keys and values are copied.
 * Nothing here fails loudly: without room a node is AIOS_INVENTORY_NONE, everything about
 * that node is ignored, and the snapshot says that something was left out. */
#ifndef AIOS_COMMON_INVENTORY_H
#define AIOS_COMMON_INVENTORY_H
#include "aios/inventory.h"
#include <stddef.h>
#define NONE AIOS_INVENTORY_NONE

typedef struct {
    const char *name,*text,*unit,*source,*reason;
    uint64_t value;
    uint32_t next;
    uint8_t state,scope;
} graph_fact;
typedef struct {
    const char *key,*label,*by,*restriction;
    uint32_t parent,child,last_child,next,fact,last_fact,children,relations,facts;
    uint8_t kind,address;
} graph_node;
typedef struct graph_text {struct graph_text *next;size_t used,size;char at[];} graph_text;
struct aios_inventory {
    aios_inventory_info info;
    aios_inventory_limits limits;
    graph_node *node;graph_fact *fact;aios_relation *relation;
    uint32_t *hash;                        /* nodes by kind, container and key, plus 1 */
    graph_text *text;
    uint32_t room_nodes,room_facts,room_relations,room_hash;
    uint32_t part;                         /* AIOS_INVENTORY_CUT_* of what is being read */
};
/* Puts the defaults in. 0, or -1 if one is beyond its largest value. */
int aios_graph_limits(const aios_inventory_limits *,aios_inventory_limits *out);
aios_inventory *aios_graph_open(const aios_inventory_limits *);
/* The hash over all; no more changes. 0, or -1 if the text form would be too long. */
int aios_graph_close(aios_inventory *);
/* Memory beside the graph that a collector uses: so that it is counted. */
void aios_graph_work(aios_inventory *,size_t more,size_t less);

/* The container has to exist already, so there are no circles. The same kind, container
   and key again give the node that is there. label: constant. */
uint32_t aios_graph_node(aios_inventory *,uint32_t kind,uint32_t parent,const char *key,const char *label);
void aios_graph_address(aios_inventory *,uint32_t id,uint32_t how,const char *by,const char *restriction);   /* constants */
/* A fact replaces an earlier one of the name only if that had no value and this has one. */
void aios_graph_number(aios_inventory *,uint32_t id,const char *name,uint64_t value,const char *unit,const char *source,uint32_t scope);
void aios_graph_text(aios_inventory *,uint32_t id,const char *name,const char *value,const char *source,uint32_t scope);
void aios_graph_derived(aios_inventory *,uint32_t id,const char *name,uint64_t value,const char *unit,const char *source,uint32_t scope,const char *reason);
void aios_graph_derived_text(aios_inventory *,uint32_t id,const char *name,const char *value,const char *source,uint32_t scope,const char *reason);
void aios_graph_missing(aios_inventory *,uint32_t id,const char *name,uint32_t state,const char *source,uint32_t scope,const char *reason);
void aios_graph_relate(aios_inventory *,uint32_t kind,uint32_t from,uint32_t to,uint32_t value);
void aios_graph_cut(aios_inventory *);
/* The fact, or NULL if there is none or it has no value. */
const graph_fact *aios_graph_known(const aios_inventory *,uint32_t id,const char *name);
/* Whether a fact is known and has this number. */
int aios_graph_is(const aios_inventory *,uint32_t id,const char *name,uint64_t value);

/* Numbers from set bits as "0-3,8". -1 if it does not fit. */
int aios_graph_set_text(const unsigned char *set,uint32_t size,char *out,size_t room);

/* --- answers of drivers: bytes in, nodes out. None of them trusts a length. ----- */
/* device: the GPU's node. 0, or -1 if the answer is malformed, and then nothing is added
   but the fact that it was. */
int aios_i915_topology(aios_inventory *,uint32_t device,const unsigned char *b,size_t n);
int aios_i915_engines(aios_inventory *,uint32_t device,const unsigned char *b,size_t n);
int aios_i915_memory(aios_inventory *,uint32_t device,uint32_t machine_memory,const unsigned char *b,size_t n);
int aios_xe_config(aios_inventory *,uint32_t device,const unsigned char *b,size_t n);
int aios_xe_gts(aios_inventory *,uint32_t device,const unsigned char *b,size_t n);          /* before the next two */
int aios_xe_engines(aios_inventory *,uint32_t device,const unsigned char *b,size_t n);
int aios_xe_topology(aios_inventory *,uint32_t device,const unsigned char *b,size_t n);
int aios_xe_memory(aios_inventory *,uint32_t device,uint32_t machine_memory,const unsigned char *b,size_t n);
#endif
