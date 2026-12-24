#include "aios/api.h"
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>
static uint64_t sat_add(uint64_t a,uint64_t b) {return a>UINT64_MAX-b?UINT64_MAX:a+b;}
static uint32_t min32(uint32_t a,uint32_t b) {return a<b?a:b;}
/* Clamp in 64 bits BEFORE narrowing: a quotient above UINT32_MAX must saturate
   at the configured limit, never wrap. */
static uint32_t clamp32(uint64_t v,uint32_t limit) {return v>limit?limit:(uint32_t)v;}
int aios_governor_init(aios_governor *g,const aios_governor_config *cfg) {
    if(!g || !cfg || !cfg->memory_cap_bytes || !cfg->state_bytes_per_drone ||
       !cfg->scratch_bytes_per_lane || !cfg->max_drones || !cfg->max_lanes ||
       !cfg->recovery_samples || !cfg->max_batch || !isfinite(cfg->reserved_cores) ||
       !isfinite(cfg->cores_per_lane) || cfg->reserved_cores<0 || cfg->cores_per_lane<=0)return AIOS_INVALID;
    memset(g,0,sizeof(*g));g->config=*cfg;return AIOS_OK;
}
int aios_governor_evaluate(aios_governor *g,const aios_resource_sample *s,
                            const aios_resource_usage *u,uint64_t now,aios_entitlement *out) {
    /* A failed evaluation leaves g untouched and *out zeroed (generation 0 is
       unpublishable), so an ignored error cannot republish an old grant. */
    if(out)memset(out,0,sizeof(*out));
    if(!g || !out || !u || now==UINT64_MAX)return AIOS_INVALID;
    if(g->generation==UINT64_MAX)return AIOS_OVERFLOW;
    if(g->previous.generation && now<g->previous.published_ns)return AIOS_STALE;
    aios_governor next=*g;
    const aios_governor_config *c=&g->config;
    /* memset, not an initialiser: tail padding is published too. */
    aios_entitlement e;memset(&e,0,sizeof(e));
    e.generation=g->generation+1;e.published_ns=now;e.expires_ns=now+1;
    e.drain=1;
    /* The high-water mark advances for every newer measured sample, healthy or
       not: once CRITICAL has been observed, an older NORMAL reading must not
       be able to count toward recovery. */
    int measured=s && s->quality==AIOS_SAMPLE_FRESH && s->timestamp_ns &&
                 s->timestamp_ns<=now && s->timestamp_ns>g->last_sample_timestamp_ns;
    if(measured)next.last_sample_timestamp_ns=s->timestamp_ns;
    int fresh=measured && s->pressure==AIOS_PRESSURE_NORMAL && s->valid_until_ns>now &&
              isfinite(s->capacity_cores) && isfinite(s->external_busy_cores) &&
              s->capacity_cores>=0 && s->external_busy_cores>=0;
    if(fresh) {
        uint64_t slack=s->available_bytes>c->host_reserve_bytes?
            s->available_bytes-c->host_reserve_bytes:0;
        e.memory_ceiling_bytes=sat_add(u->resident_bytes,sat_add(u->scratch_bytes,slack));
        if(e.memory_ceiling_bytes>c->memory_cap_bytes)e.memory_ceiling_bytes=c->memory_cap_bytes;
        e.resident_ceiling=clamp32(e.memory_ceiling_bytes/c->state_bytes_per_drone,c->max_drones);
        double available=s->capacity_cores-s->external_busy_cores-c->reserved_cores;
        uint32_t cpu_lanes=0;
        if(available>0) {
            double raw=available/c->cores_per_lane;
            cpu_lanes=raw >= (double)c->max_lanes?c->max_lanes:(raw>0?(uint32_t)raw:0);
        }
        uint64_t free_mem=e.memory_ceiling_bytes>u->resident_bytes?
            e.memory_ceiling_bytes-u->resident_bytes:0;
        uint32_t mem_lanes=clamp32(free_mem/c->scratch_bytes_per_lane,c->max_lanes);
        uint32_t target=min32(c->max_lanes,min32(cpu_lanes,mem_lanes));
        target=min32(target,u->drones);
        if(u->resident_bytes>e.memory_ceiling_bytes || u->drones>e.resident_ceiling ||
           u->scratch_bytes>free_mem || u->active_lanes>target) {
            target=0;
        }
        if(target>0) {
            if(next.recovery_count<c->recovery_samples)next.recovery_count++;
            /* lane_ceiling bounds TOTAL concurrent lanes, in-flight included.
               Full utilisation (active == ceiling) is not a revocation. */
            if(next.recovery_count>=c->recovery_samples) {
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
