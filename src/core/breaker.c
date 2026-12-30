/* Memory circuit breakers as a value: limits, hysteresis and bounded recovery. */
#include "aios/breaker.h"
#include <stddef.h>
#include <string.h>

#define MIB (UINT64_C(1)<<20)
#define SECOND UINT64_C(1000000000)
static void bump(uint64_t *c){if(*c<UINT64_MAX)(*c)++;}

int aios_breakers_defaults(aios_breakers_config *c,uint32_t size,uint64_t usable,uint64_t gpu) {
    if(!c || size!=sizeof(*c) || usable<1024*MIB || gpu>usable/2)return AIOS_INVALID;
    memset(c,0,sizeof(*c));c->size=size;
    uint64_t e=usable/16;
    if(e<192*MIB)e=192*MIB;
    if(e>2048*MIB)e=2048*MIB;
    /* What graphics may still take is not there for programs. */
    const uint64_t trip[AIOS_BREAKER_COUNT]={e/2+gpu,e*5/2+gpu,e*3/2,e,e*5/4,e*3/2+gpu,usable-usable/4-gpu,1};
    for(int i=0;i<AIOS_BREAKER_COUNT;i++) {
        aios_breaker_limits *l=&c->limit[i];
        l->trip_bytes=trip[i];
        l->clear_bytes=i==AIOS_BREAKER_UNMANAGED?trip[i]-trip[i]/8:i==AIOS_BREAKER_SWAP?0:trip[i]+trip[i]/4;
        l->recovery_samples=i==AIOS_BREAKER_EMERGENCY?5:3;
        l->min_open_ns=i==AIOS_BREAKER_SOFT?SECOND:2*SECOND;
    }
    return AIOS_OK;
}
/* These open above their limit, the others below it. */
static int above(int i){return i==AIOS_BREAKER_UNMANAGED || i==AIOS_BREAKER_SWAP;}
static int off(const aios_breakers_config *c,int i) {
    return i!=AIOS_BREAKER_SWAP && !c->limit[i].trip_bytes && !c->limit[i].clear_bytes;
}
int aios_breakers_init(aios_breakers *b,const aios_breakers_config *c) {
    if(!b || !c || c->size!=sizeof(*c) || c->enforce_swap>1 || c->reserved)return AIOS_INVALID;
    for(int i=0;i<AIOS_BREAKER_COUNT;i++) {
        const aios_breaker_limits *l=&c->limit[i];
        if(off(c,i))continue;
        if(!l->recovery_samples || l->reserved ||
           (i!=AIOS_BREAKER_SWAP && (above(i)?l->clear_bytes>l->trip_bytes:l->clear_bytes<l->trip_bytes)))return AIOS_INVALID;
    }
    /* Each level has to be reached before the next one. */
    const aios_breaker_limits *l=c->limit;
    if((!off(c,AIOS_BREAKER_HARD) && l[AIOS_BREAKER_HARD].trip_bytes<l[AIOS_BREAKER_EMERGENCY].trip_bytes) ||
       (!off(c,AIOS_BREAKER_SOFT) && l[AIOS_BREAKER_SOFT].trip_bytes<l[AIOS_BREAKER_HARD].trip_bytes) ||
       (!off(c,AIOS_BREAKER_COMPRESSION) && l[AIOS_BREAKER_COMPRESSION].trip_bytes<l[AIOS_BREAKER_EMERGENCY].trip_bytes))return AIOS_INVALID;
    memset(b,0,sizeof(*b));b->config=*c;
    for(int i=0;i<AIOS_BREAKER_COUNT;i++)b->at[i].state=AIOS_BREAKER_OFF;
    return AIOS_OK;
}
static void become(aios_breaker_status *s,uint32_t state) {
    if(s->state==state)return;
    s->state=state;bump(&s->transitions);
}
void aios_breakers_observe(aios_breakers *b,const uint64_t value[AIOS_BREAKER_COUNT],const uint32_t known[AIOS_BREAKER_COUNT],
                           uint64_t now) {
    if(!b || !value || !known)return;
    for(int i=0;i<AIOS_BREAKER_COUNT;i++) {
        aios_breaker_status *s=&b->at[i];const aios_breaker_limits *l=&b->config.limit[i];
        if(off(&b->config,i))continue;
        int refusing=s->state==AIOS_BREAKER_OPEN || s->state==AIOS_BREAKER_RECOVERING;
        if(!known[i]) {                        /* no evidence of health, and none of trouble */
            s->streak=0;
            if(refusing)become(s,AIOS_BREAKER_OPEN);else if(s->state!=AIOS_BREAKER_OFF){become(s,AIOS_BREAKER_OFF);s->since_ns=now;}
            continue;
        }
        uint64_t v=s->value=value[i];
        int bad=i==AIOS_BREAKER_SWAP?v>0:above(i)?v>l->trip_bytes:v<l->trip_bytes;
        int well=i==AIOS_BREAKER_SWAP?!v:above(i)?v<=l->clear_bytes:v>=l->clear_bytes;
        if(!refusing) {
            if(bad){become(s,AIOS_BREAKER_OPEN);bump(&s->trips);s->streak=0;s->since_ns=now;}
            else if(s->state==AIOS_BREAKER_OFF){become(s,AIOS_BREAKER_CLOSED);s->since_ns=now;}
            continue;
        }
        if(!well) {
            s->streak=0;become(s,AIOS_BREAKER_OPEN);
            if(bad)s->since_ns=now;            /* min_open_ns counts from the last trouble */
            continue;
        }
        if(s->streak<l->recovery_samples)s->streak++;
        if(s->streak>=l->recovery_samples && now>=s->since_ns && now-s->since_ns>=l->min_open_ns) {
            become(s,AIOS_BREAKER_CLOSED);s->streak=0;s->since_ns=now;
        } else become(s,AIOS_BREAKER_RECOVERING);
    }
}
int aios_breaker_refuses(const aios_breakers *b,aios_breaker which) {
    if(!b || (unsigned)which>=AIOS_BREAKER_COUNT)return 1;
    uint32_t s=b->at[which].state;
    return s==AIOS_BREAKER_OPEN || s==AIOS_BREAKER_RECOVERING;
}
const char *aios_breaker_name(uint32_t i) {
    static const char *const names[AIOS_BREAKER_COUNT]={"admission","soft","hard","emergency","compression","restoration","unmanaged","swap"};
    return i<AIOS_BREAKER_COUNT?names[i]:"unknown";
}
const char *aios_breaker_state_name(uint32_t s) {
    static const char *const names[]={"closed","open","recovering","off"};
    return s<sizeof(names)/sizeof(names[0])?names[s]:"unknown";
}
