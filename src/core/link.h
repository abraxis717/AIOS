/* A link that lives in memory somebody else has allocated. */
#ifndef AIOS_CORE_LINK_H
#define AIOS_CORE_LINK_H
#include "aios/link.h"
struct aios_link {
    aios_link_config config;aios_link_io io;
    aios_link_status status;
    unsigned char *in,*out;            /* each AIOS_LINK_PREFIX+payload_max */
    uint32_t have,out_bytes;
    int no_input,no_output;
    uint64_t begun_ns,deadline_ns;
};
int aios_link_valid(const aios_link_config *,const aios_link_io *);
/* storage: twice AIOS_LINK_PREFIX+payload_max bytes. */
void aios_link_init(aios_link *,const aios_link_config *,const aios_link_io *,unsigned char *storage);
/* For whoever knows a reason of its own to end it. */
void aios_link_end(aios_link *,uint32_t condition);
#endif
