#include "darwin_normalize.h"
#include "../common/host_math.h"

uint64_t aios_darwin_available_bytes(uint64_t free_pages,uint64_t inactive_pages,
                                     uint64_t external_pages,uint64_t page_bytes) {
    uint64_t reclaimable=inactive_pages<external_pages?inactive_pages:external_pages;
    return aios_host_sat_mul(aios_host_sat_add(free_pages,reclaimable),page_bytes);
}
aios_pressure aios_darwin_pressure(int level) {
    if(level==1)return AIOS_PRESSURE_NORMAL;
    if(level==2)return AIOS_PRESSURE_WARNING;
    if(level==4)return AIOS_PRESSURE_CRITICAL;
    return AIOS_PRESSURE_UNKNOWN;
}
void aios_darwin_tick_delta(const aios_darwin_ticks *now,const aios_darwin_ticks *before,
                            uint64_t *busy,uint64_t *total) {
    uint32_t user=(uint32_t)(now->user-before->user);
    uint32_t system=(uint32_t)(now->system-before->system);
    uint32_t nice=(uint32_t)(now->nice-before->nice);
    uint32_t idle=(uint32_t)(now->idle-before->idle);
    *busy=(uint64_t)user+system+nice;
    *total=*busy+idle;
}
