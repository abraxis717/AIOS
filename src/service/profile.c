/* Runtime profiles: one table says what exists, where it goes and what is allowed. */
#include "aios/instance.h"
#include "json.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {U32,U64,REAL,FLAG,WORD} kind;
typedef struct {aios_profile p;aios_tuning t;aios_placement_config l;aios_memory_policy m;aios_sessions_config s;} settings;
/* In the order of aios_placement_policy. */
static const char *const placements[]={"system","processors","cores","node"};
static const struct field {
    const char *path;size_t at;kind kind;double low,high,unit;
} fields[]={
#define F(path,member,kind,low,high,unit) {path,offsetof(settings,p.member),kind,low,high,unit}
#define T(path,member,kind,low,high,unit) {path,offsetof(settings,t.member),kind,low,high,unit}
#define L(path,member,kind,low,high,unit) {path,offsetof(settings,l.member),kind,low,high,unit}
#define M(path,member,kind,low,high,unit) {path,offsetof(settings,m.member),kind,low,high,unit}
#define S(path,member,kind,low,high,unit) {path,offsetof(settings,s.member),kind,low,high,unit}
    F("lanes",lanes,U32,1,64,1),
    F("contexts",contexts,U32,1,65536,1),
    F("queue.ready",queue_capacity,U32,1,1048576,1),
    F("queue.deferrable",deferrable_capacity,U32,0,1048576,1),
    F("queue.completions",async_capacity,U32,1,1048576,1),
    F("objects.resources",resources,U32,1,1048576,1),
    F("objects.references",references,U32,1,1048576,1),
    F("objects.ports",ports,U32,1,65536,1),
    F("memory.arena_mib",arena_bytes,U64,1,1048576,1048576),
    F("memory.cap_mib",memory_cap_bytes,U64,1,1048576,1048576),
    F("memory.host_reserve_mib",host_reserve_bytes,U64,0,1048576,1048576),
    F("memory.scratch_kib",scratch_bytes,U64,1,1048576,1024),
    F("memory.context_kib",context_bytes,U64,1,1048576,1024),
    F("memory.warning_available_mib",warning_available_bytes,U64,0,1048576,1048576),
    F("memory.critical_available_mib",critical_available_bytes,U64,0,1048576,1048576),
    F("cpu.reserved_cores",reserved_cores,REAL,0,1024,1),
    F("cpu.cores_per_lane",cores_per_lane,REAL,0.05,64,1),
    F("sampling.interval_ms",sample_interval_ns,U64,100,60000,1e6),
    F("sampling.validity_ms",sample_validity_ns,U64,200,600000,1e6),
    F("sampling.recovery_samples",recovery_samples,U32,1,1000,1),
    F("diagnostics",diagnostics,FLAG,0,1,1),
    T("execution.spin_us",spin_ns,U64,0,1000,1000),
    T("sampling.idle_interval_ms",idle_interval_ns,U64,0,60000,1e6),
    T("sampling.watch_ms",watch_ns,U64,0,1000,1e6),
    T("sampling.pressure_events",pressure_events,FLAG,0,1,1),
    T("memory.trim_after_ms",trim_after_ns,U64,0,3600000,1e6),
    L("cpu.placement",policy,WORD,0,0,1),
    L("cpu.reserved_processors",reserved_processors,U32,0,4095,1),
    M("memory.breakers",breakers,FLAG,0,1,1),
    M("memory.refuse_disk_swap",refuse_disk_swap,FLAG,0,1,1),
    M("memory.gpu_shared_mib",gpu_shared_bytes,U64,0,65536,1048576),
    M("memory.usable_mib",usable_bytes,U64,0,16777216,1048576),
    S("sessions.capacity",sessions,U32,1,65536,1),
    S("sessions.links",links,U32,0,262144,1),
    S("sessions.descriptors",descriptors,U32,0,65536,1),
    S("sessions.descriptor_bytes",descriptor_bytes,U32,64,65536,1),
    S("sessions.store_mib",store_bytes,U64,0,65536,1048576),
    S("sessions.object_mib",object_bytes,U64,1,2047,1048576),
    S("sessions.saving_permille",saving_permille,U32,0,999,1),
    S("sessions.half_life_s",half_life_ns,U64,1,2592000,1e9),
    S("sessions.min_residency_s",min_residency_ns,U64,0,86400,1e9),
    S("sessions.restore_interval_ms",restore_interval_ns,U64,0,3600000,1e6),
#undef F
#undef T
#undef L
#undef M
#undef S
};
#define FIELDS (sizeof(fields)/sizeof(fields[0]))

void aios_profile_defaults(aios_profile *p) {
    if(!p)return;
    memset(p,0,sizeof(*p));
    strcpy(p->name,"default");
    p->lanes=2;p->contexts=32;
    p->queue_capacity=256;p->deferrable_capacity=64;p->async_capacity=128;
    p->resources=64;p->references=256;p->ports=32;
    p->arena_bytes=UINT64_C(16)<<20;p->memory_cap_bytes=UINT64_C(64)<<20;
    p->host_reserve_bytes=UINT64_C(256)<<20;
    p->scratch_bytes=65536;p->context_bytes=65536;
    p->sample_interval_ns=UINT64_C(500000000);p->sample_validity_ns=UINT64_C(2000000000);
    p->recovery_samples=2;p->diagnostics=1;
    p->reserved_cores=0;p->cores_per_lane=0.25;
}
void aios_tuning_defaults(aios_tuning *t) {
    if(!t)return;
    memset(t,0,sizeof(*t));
    t->size=sizeof(*t);
    t->pressure_events=1;t->spin_ns=20000;t->idle_interval_ns=UINT64_C(1000000000);
    t->watch_ns=5000000;t->trim_after_ns=UINT64_C(5000000000);
}
static int complain(char *error,size_t size,int line,const char *path,const char *what) {
    if(error && size) {
        if(line)(void)snprintf(error,size,"line %d: %s: %s",line,path,what);
        else (void)snprintf(error,size,"%s: %s",path,what);
    }
    return AIOS_INVALID;
}
static int known(const char *path,int section) {
    size_t n=strlen(path);
    if(!section && (!strcmp(path,"name") || !strcmp(path,"format") || !strcmp(path,"$schema") ||
                    !strcmp(path,"description")))return 1;
    for(size_t i=0;i<FIELDS;i++)
        if(section?!strncmp(fields[i].path,path,n) && fields[i].path[n]=='.':!strcmp(fields[i].path,path))return 1;
    return 0;
}
static int valid_name(const char *s) {
    size_t n=strlen(s);
    return n>0 && n<=32 && strspn(s,"abcdefghijklmnopqrstuvwxyz0123456789-")==n;
}
static int read_all(const char *text,size_t length,settings *out,char *error,size_t size) {
    json *j=aios_json_parse(text,length,error,size);
    if(!j)return AIOS_INVALID;
    settings s=*out;int rc=AIOS_OK;
    if(j->type!=JSON_OBJECT)rc=complain(error,size,j->line,"profile","must be an object");
    /* Unknown names are errors, so that a typing mistake cannot pass unnoticed. */
    for(const json *a=rc==AIOS_OK?j->child:NULL;a && rc==AIOS_OK;a=a->next) {
        if(a->type==JSON_OBJECT) {
            if(!known(a->key,1))rc=complain(error,size,a->line,a->key,"unknown section");
            for(const json *b=a->child;b && rc==AIOS_OK;b=b->next) {
                char path[96];
                if(snprintf(path,sizeof(path),"%s.%s",a->key,b->key)>=(int)sizeof(path) || !known(path,0))
                    rc=complain(error,size,b->line,b->key,"unknown setting");
            }
        } else if(!known(a->key,0))rc=complain(error,size,a->line,a->key,"unknown setting");
    }
    const json *v;
    if(rc==AIOS_OK && (v=aios_json_get(j,"format")) && (v->type!=JSON_NUMBER || v->number!=1))
        rc=complain(error,size,v->line,"format","this version understands format 1 only");
    if(rc==AIOS_OK && (v=aios_json_get(j,"name"))) {
        if(v->type!=JSON_STRING || !valid_name(v->text))
            rc=complain(error,size,v->line,"name","must be 1 to 32 of a-z, 0-9 and -");
        else strcpy(s.p.name,v->text);
    }
    for(size_t i=0;i<FIELDS && rc==AIOS_OK;i++) {
        const struct field *f=&fields[i];
        if(!(v=aios_json_path(j,f->path)))continue;
        char *at=(char*)&s+f->at,range[96];
        if(f->kind==FLAG) {
            if(v->type!=JSON_TRUE && v->type!=JSON_FALSE)rc=complain(error,size,v->line,f->path,"must be true or false");
            else {uint32_t b=v->type==JSON_TRUE;memcpy(at,&b,sizeof(b));}
            continue;
        }
        if(f->kind==WORD) {
            uint32_t w=0;const uint32_t words=sizeof(placements)/sizeof(placements[0]);
            while(w<words && (v->type!=JSON_STRING || strcmp(v->text,placements[w])))w++;
            if(w==words)rc=complain(error,size,v->line,f->path,"must be \"system\", \"processors\", \"cores\" or \"node\"");
            else memcpy(at,&w,sizeof(w));
            continue;
        }
        (void)snprintf(range,sizeof(range),"must be a%s number from %.15g to %.15g",f->kind==REAL?"":" whole",f->low,f->high);
        if(v->type!=JSON_NUMBER || !(v->number>=f->low && v->number<=f->high) ||
           (f->kind!=REAL && floor(v->number)<v->number)){rc=complain(error,size,v->line,f->path,range);continue;}
        double d=v->number*f->unit;
        if(f->kind==REAL)memcpy(at,&d,sizeof(d));
        else if(f->kind==U64){uint64_t u=(uint64_t)d;memcpy(at,&u,sizeof(u));}
        else {uint32_t u=(uint32_t)d;memcpy(at,&u,sizeof(u));}
    }
    /* What only makes sense together. */
    if(rc==AIOS_OK && s.p.sample_validity_ns<2*s.p.sample_interval_ns)
        rc=complain(error,size,0,"sampling.validity_ms","must be at least twice interval_ms, or work stops between samples");
    if(rc==AIOS_OK && s.p.arena_bytes+s.p.scratch_bytes*s.p.lanes>s.p.memory_cap_bytes)
        rc=complain(error,size,0,"memory.cap_mib","is smaller than the arena and the scratch of all lanes");
    if(rc==AIOS_OK && s.p.critical_available_bytes>s.p.warning_available_bytes && s.p.warning_available_bytes)
        rc=complain(error,size,0,"memory.critical_available_mib","is above warning_available_mib");
    if(rc==AIOS_OK && aios_json_path(j,"sampling.idle_interval_ms") && s.t.idle_interval_ns &&
       (s.t.idle_interval_ns<s.p.sample_interval_ns || s.p.sample_validity_ns<2*s.t.idle_interval_ns))
        rc=complain(error,size,0,"sampling.idle_interval_ms","must be 0, or from interval_ms to half of validity_ms");
    if(rc==AIOS_OK && s.l.reserved_processors && s.l.policy==AIOS_PLACE_SYSTEM)
        rc=complain(error,size,0,"cpu.reserved_processors","has no effect without cpu.placement");
    if(rc==AIOS_OK && s.m.refuse_disk_swap && !s.m.breakers)
        rc=complain(error,size,0,"memory.refuse_disk_swap","has no effect without memory.breakers");
    if(rc==AIOS_OK && s.m.usable_bytes && (s.m.usable_bytes>>30<1 || s.m.gpu_shared_bytes>s.m.usable_bytes/2))
        rc=complain(error,size,0,"memory.usable_mib","must be 0, or at least 1024 and twice gpu_shared_mib");
    if(rc==AIOS_OK && s.s.descriptors>s.s.sessions)
        rc=complain(error,size,0,"sessions.descriptors","is above capacity");
    aios_json_free(j);
    if(rc==AIOS_OK)*out=s;
    return rc;
}
/* The same with the text of a file, from the call that takes text. */
#define FROM_FILE(path,call) do { \
        size_t n;char *text=aios_json_read_file(path,&n,error,size); \
        if(!text)return AIOS_REFUSED; \
        const int rc=(call); \
        free(text);return rc; \
    } while(0)
int aios_profile_parse(const char *text,size_t length,aios_profile *out,char *error,size_t size) {
    return aios_profile_parse_tuned(text,length,out,NULL,error,size);
}
int aios_profile_parse_tuned(const char *text,size_t length,aios_profile *out,aios_tuning *tuning,
                             char *error,size_t size) {
    if(error && size)*error=0;
    if(!text || !out || (tuning && tuning->size!=sizeof(*tuning)))return AIOS_INVALID;
    settings s;memset(&s,0,sizeof(s));
    s.p=*out;aios_placement_defaults(&s.l);(void)aios_sessions_defaults(&s.s,sizeof(s.s));
    if(tuning)s.t=*tuning;else aios_tuning_defaults(&s.t);
    const int rc=read_all(text,length,&s,error,size);
    if(rc!=AIOS_OK)return rc;
    *out=s.p;
    if(tuning)*tuning=s.t;
    return AIOS_OK;
}
int aios_profile_load(const char *path,aios_profile *out,char *error,size_t size) {
    return aios_profile_load_tuned(path,out,NULL,error,size);
}
int aios_profile_load_tuned(const char *path,aios_profile *out,aios_tuning *tuning,char *error,size_t size) {
    if(!path || !out)return AIOS_INVALID;
    FROM_FILE(path,aios_profile_parse_tuned(text,n,out,tuning,error,size));
}
int aios_setup_defaults(aios_setup *s,uint32_t size) {
    if(!s || (size!=sizeof(*s) && size!=AIOS_SETUP_FIRST))return AIOS_INVALID;
    memset(s,0,size);
    s->size=size;
    aios_profile_defaults(&s->profile);aios_tuning_defaults(&s->tuning);aios_placement_defaults(&s->placement);
    if(size==sizeof(*s))(void)aios_sessions_defaults(&s->sessions,sizeof(s->sessions));
    return AIOS_OK;
}
int aios_setup_parse(const char *text,size_t length,aios_setup *out,char *error,size_t size) {
    if(error && size)*error=0;
    if(!text || !out || (out->size!=sizeof(*out) && out->size!=AIOS_SETUP_FIRST) || out->tuning.size!=sizeof(out->tuning))return AIOS_INVALID;
    const int all=out->size==sizeof(*out);     /* otherwise the rest is checked and dropped */
    settings s;memset(&s,0,sizeof(s));
    s.p=out->profile;s.t=out->tuning;s.l=out->placement;(void)aios_sessions_defaults(&s.s,sizeof(s.s));
    if(all){s.m=out->memory;s.s=out->sessions;}
    const int rc=read_all(text,length,&s,error,size);
    if(rc==AIOS_OK){out->profile=s.p;out->tuning=s.t;out->placement=s.l;if(all){out->memory=s.m;out->sessions=s.s;}}
    return rc;
}
int aios_setup_load(const char *path,aios_setup *out,char *error,size_t size) {
    if(!path || !out)return AIOS_INVALID;
    FROM_FILE(path,aios_setup_parse(text,n,out,error,size));
}
