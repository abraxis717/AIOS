#include "aios/api.h"
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>
static uint64_t sat_add(uint64_t a,uint64_t b) {return a>UINT64_MAX-b?UINT64_MAX:a+b;}
static uint32_t min32(uint32_t a,uint32_t b) {return a<b?a:b;}
int aios_governor_init(aios_governor *g,const aios_governor_config *cfg) {
    if(!g || !cfg || !cfg->memory_cap_bytes || !cfg->state_bytes_per_drone ||
       !cfg->scratch_bytes_per_lane || !cfg->max_drones || !cfg->max_lanes ||
       !cfg->recovery_samples || !cfg->max_batch || !isfinite(cfg->reserved_cores) ||
       !isfinite(cfg->cores_per_lane) || cfg->reserved_cores<0 || cfg->cores_per_lane<=0)return AIOS_INVALID;
    memset(g,0,sizeof(*g));g->config=*cfg;return AIOS_OK;
}
int aios_governor_evaluate(aios_governor *g,const aios_resource_sample *s,
                            const aios_resource_usage *u,uint64_t now,aios_entitlement *out) {
    if(!g || !out || !u || now==UINT64_MAX || g->generation==UINT64_MAX)return AIOS_INVALID;
    if(g->previous.generation && now<g->previous.published_ns)return AIOS_STALE;
    aios_governor next=*g;
    const aios_governor_config *c=&g->config;
    aios_entitlement e={0};
    e.generation=g->generation+1;e.published_ns=now;e.expires_ns=now+1;
    e.drain=1;
    int fresh=s && s->quality==AIOS_SAMPLE_FRESH && s->pressure==AIOS_PRESSURE_NORMAL &&
              s->timestamp_ns && s->timestamp_ns<=now && s->valid_until_ns>now &&
              isfinite(s->capacity_cores) && isfinite(s->external_busy_cores) &&
              s->capacity_cores>=0 && s->external_busy_cores>=0;
    if(fresh && s->timestamp_ns <= g->last_sample_timestamp_ns) fresh=0;
    if(fresh) {
        next.last_sample_timestamp_ns=s->timestamp_ns;
        uint64_t slack=s->available_bytes>c->host_reserve_bytes?
            s->available_bytes-c->host_reserve_bytes:0;
        e.memory_ceiling_bytes=sat_add(u->resident_bytes,sat_add(u->scratch_bytes,slack));
        if(e.memory_ceiling_bytes>c->memory_cap_bytes)e.memory_ceiling_bytes=c->memory_cap_bytes;
        e.resident_ceiling=(uint32_t)(e.memory_ceiling_bytes/c->state_bytes_per_drone);
        e.resident_ceiling=min32(e.resident_ceiling,c->max_drones);
        double available=s->capacity_cores-s->external_busy_cores-c->reserved_cores;
        uint32_t cpu_lanes=0;
        if(available>0) {
            double raw=available/c->cores_per_lane;
            cpu_lanes=raw >= (double)c->max_lanes?c->max_lanes:(raw>0?(uint32_t)raw:0);
        }
        uint64_t free_mem=e.memory_ceiling_bytes>u->resident_bytes?
            e.memory_ceiling_bytes-u->resident_bytes:0;
        uint32_t mem_lanes=(uint32_t)(free_mem/c->scratch_bytes_per_lane);
        uint32_t target=min32(c->max_lanes,min32(cpu_lanes,mem_lanes));
        target=min32(target,u->drones);
        if(u->resident_bytes>e.memory_ceiling_bytes || u->drones>e.resident_ceiling ||
           u->scratch_bytes>free_mem || u->active_lanes>target) {
            target=0;
        }
        if(target>0) {
            if(next.recovery_count<c->recovery_samples)next.recovery_count++;
            if(next.recovery_count>=c->recovery_samples && target>u->active_lanes) {
                e.lane_ceiling=target;
                e.batch_ceiling=c->max_batch;
                e.expires_ns=s->valid_until_ns;
                e.permitted=1;e.drain=0;
            }
        } else next.recovery_count=0;
    } else next.recovery_count=0;
    if(!e.permitted) {e.drain=1;e.batch_ceiling=0;e.lane_ceiling=0;}
    next.previous=e;next.generation=e.generation;
    *g=next;*out=e;return AIOS_OK;
}
