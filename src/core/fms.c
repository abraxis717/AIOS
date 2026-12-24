#include "aios/fms.h"
#include <math.h>
#include <string.h>

aios_pressure aios_fms_classify(const aios_fms_config *c,const aios_resource_sample *s) {
    if(!c || !s)return AIOS_PRESSURE_UNKNOWN;
    int reported=(int)s->pressure;
    if(reported!=AIOS_PRESSURE_NORMAL && reported!=AIOS_PRESSURE_WARNING &&
       reported!=AIOS_PRESSURE_CRITICAL)reported=AIOS_PRESSURE_UNKNOWN;
    if(reported==AIOS_PRESSURE_CRITICAL ||
       (c->critical_available_bytes && s->available_bytes<c->critical_available_bytes))
        return AIOS_PRESSURE_CRITICAL;
    if(reported==AIOS_PRESSURE_WARNING ||
       (c->warning_available_bytes && s->available_bytes<c->warning_available_bytes))
        return AIOS_PRESSURE_WARNING;
    return (aios_pressure)reported;
}

int aios_fms_policy_init(aios_fms_policy *p,const aios_fms_config *c) {
    if(!p || !c || !c->max_sample_age_ns ||
       (c->warning_available_bytes && c->critical_available_bytes>c->warning_available_bytes))
        return AIOS_INVALID;
    aios_governor g;
    int rc=aios_governor_init(&g,&c->governor);
    if(rc!=AIOS_OK)return rc;
    memset(p,0,sizeof(*p));
    p->config=*c;p->governor=g;
    p->status.recovery_required=c->governor.recovery_samples;
    return AIOS_OK;
}

static uint64_t sat_add(uint64_t a,uint64_t b) {return a>UINT64_MAX-b?UINT64_MAX:a+b;}

int aios_fms_policy_evaluate(aios_fms_policy *p,const aios_resource_sample *sample,
                             const aios_resource_usage *usage,uint64_t now,
                             aios_entitlement *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!p || !usage || !out)return AIOS_INVALID;

    aios_fms_policy next;memcpy(&next,p,sizeof(next));
    aios_resource_sample s;memset(&s,0,sizeof(s));
    aios_fms_reason reason=AIOS_FMS_NOT_EVALUATED;
    aios_pressure pressure=AIOS_PRESSURE_UNKNOWN;

    /* Qualify the telemetry before the arithmetic sees it. */
    if(!sample)reason=AIOS_FMS_NO_SAMPLE;
    else {
        s=*sample;
        uint64_t horizon=sat_add(s.timestamp_ns,p->config.max_sample_age_ns);
        if(s.valid_until_ns>horizon)s.valid_until_ns=horizon;
        pressure=aios_fms_classify(&p->config,&s);
        s.pressure=pressure;
        if(s.quality!=AIOS_SAMPLE_FRESH || !s.timestamp_ns || s.timestamp_ns>now ||
           !isfinite(s.capacity_cores) || !isfinite(s.external_busy_cores) ||
           s.capacity_cores<0 || s.external_busy_cores<0)reason=AIOS_FMS_UNTRUSTED_SAMPLE;
        else if(s.timestamp_ns<=p->governor.last_sample_timestamp_ns)
            reason=AIOS_FMS_REPLAYED_SAMPLE;
        else if(s.valid_until_ns<=now)reason=AIOS_FMS_EXPIRED_SAMPLE;
        else if(pressure!=AIOS_PRESSURE_NORMAL)reason=AIOS_FMS_PRESSURE;
        /* Recovery needs an unbroken chain: if the previous healthy evidence
           lapsed before this sample was taken, start counting again. */
        if(p->healthy_until_ns && s.timestamp_ns>=p->healthy_until_ns)
            next.governor.recovery_count=0;
    }

    int rc=aios_governor_evaluate(&next.governor,sample?&s:NULL,usage,now,out);
    if(rc!=AIOS_OK)return rc;

    int admitting=!out->drain;
    if(reason==AIOS_FMS_NOT_EVALUATED) {
        if(out->permitted)reason=AIOS_FMS_GRANTED;
        else if(admitting)reason=AIOS_FMS_ADMISSION_ONLY;
        else reason=next.governor.recovery_count?AIOS_FMS_RECOVERING:AIOS_FMS_NO_HEADROOM;
    }
    next.healthy_until_ns=next.governor.recovery_count?s.valid_until_ns:0;
    int was_admitting=p->governor.generation && !p->governor.previous.drain;
    if(was_admitting && !admitting && next.status.contractions<UINT64_MAX)
        next.status.contractions++;
    next.status.reason=reason;
    next.status.pressure=pressure;
    next.status.recovery_count=next.governor.recovery_count;
    next.status.generation=out->generation;
    if(next.status.evaluations<UINT64_MAX)next.status.evaluations++;
    memcpy(p,&next,sizeof(*p));
    return AIOS_OK;
}
