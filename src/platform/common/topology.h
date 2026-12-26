/* What the readers of each system fill in, and what is decided from it alone. Private to
 * the platform layer; no header of a system, so all of it is tested everywhere. */
#ifndef AIOS_COMMON_TOPOLOGY_H
#define AIOS_COMMON_TOPOLOGY_H
#include "aios/topology.h"
struct aios_topology {
    aios_topology_info info;
    aios_processor *processor;             /* info.online of them, if AIOS_TOPOLOGY_LISTED */
    aios_topology_node node[AIOS_TOPOLOGY_NODES];
    aios_processor_class kind[AIOS_TOPOLOGY_CLASSES];
};
/* Counts what the lists say: cores, packages, allowed ones, siblings. */
void aios_topology_count(aios_topology *);
/* The system's part: 0, or -1 if it does not. Both act on the calling thread's process only. */
int aios_topology_bind_thread(const uint32_t *ids,uint32_t n);
int aios_topology_bind_memory(void *address,size_t bytes,uint32_t node);
int aios_topology_can_bind(void);
#endif
