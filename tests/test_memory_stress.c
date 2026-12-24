/* All of memory at once: threads that admit contexts, allocate, share, pin and
 * retire them; a pool whose scratch comes from the same arena; a thread that
 * trims; an FMS that keeps changing its mind. Contents are checked on every
 * access and conservation at the end of every round. AIOS_STRESS_ROUNDS makes
 * it a soak. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include <pthread.h>
#include <string.h>

#define THREADS 4
#define OPS 6000
#define HELD 12
#define LANES 3
static rig g;
static atomic_int stop;static atomic_uint left;
static atomic_uint_fast64_t allocations,refusals,shares,retirements,tasks,trims;
typedef struct {aios_block id;unsigned char *at;size_t bytes;unsigned char mark;} item;

static uint32_t next(uint64_t *s,uint32_t n) {
    *s^=*s<<13;*s^=*s>>7;*s^=*s<<17;return (uint32_t)((*s>>32)%n);
}
typedef struct {uint32_t index;uint64_t seed;} arg;
static int touch(void *user,aios_lane_view *v) {
    (void)user;
    memset(v->scratch,(int)(v->lane+1),v->scratch_bytes);
    for(volatile int i=0;i<100;i++){}
    const unsigned char *b=v->scratch;
    for(size_t i=0;i<v->scratch_bytes;i+=97)MUST(b[i]==v->lane+1);
    atomic_fetch_add(&tasks,1);
    return AIOS_TASK_DONE;
}
static void *worker(void *argument) {
    arg *x=argument;uint64_t s=x->seed;
    aios_directory *d=g.directory;aios_memory *m=g.memory;
    item held[HELD];uint32_t count=0;
    aios_reference refs[HELD];uint32_t references=0;
    aios_drone me={0};
    for(uint32_t op=0;op<OPS;op++) {
        if(!me.generation) {
            aios_context_config c={64+next(&s,64)*1024u};
            int rc=aios_context_admit(g.authority,&c,&me);
            MUST(rc==AIOS_OK || rc==AIOS_REFUSED);
            if(rc!=AIOS_OK){rig_nap();continue;}
        }
        switch(next(&s,8)) {
        case 0: case 1: case 2: {
            if(count==HELD)break;
            item n;memset(&n,0,sizeof(n));void *p;
            n.bytes=1+next(&s,next(&s,4)?2048:24000);
            int rc=aios_memory_allocate(m,me,n.bytes,(size_t)64<<next(&s,4),&n.id,&p);
            MUST(rc==AIOS_OK || rc==AIOS_REFUSED || rc==AIOS_BUSY);
            if(rc!=AIOS_OK){atomic_fetch_add(&refusals,1);break;}
            n.at=p;n.mark=(unsigned char)(1+next(&s,255));
            for(size_t i=0;i<n.bytes;i++)MUST(!n.at[i]);
            memset(p,n.mark,n.bytes);
            held[count++]=n;atomic_fetch_add(&allocations,1);
        } break;
        case 3: case 4: {
            if(!count)break;
            uint32_t k=next(&s,count);
            for(size_t i=0;i<held[k].bytes;i++)MUST(held[k].at[i]==held[k].mark);
            MUST(aios_memory_free(m,me,held[k].id)==AIOS_OK && aios_memory_free(m,me,held[k].id)==AIOS_STALE);
            held[k]=held[--count];
        } break;
        case 5: {
            aios_resource_spec c={0,1+next(&s,9000),0,me,
                AIOS_RESOURCE_TRANSIENT|(next(&s,4)?0:AIOS_RESOURCE_PROTECT),0};
            aios_resource r;void *p;
            if(references==HELD || aios_resource_create(d,&c,&r,&p)!=AIOS_OK)break;
            memset(p,0x77,c.bytes);
            int rc=aios_resource_seal(d,&me,r,&refs[references]);
            MUST(rc==AIOS_OK || rc==AIOS_BUSY);
            if(rc==AIOS_OK){references++;atomic_fetch_add(&shares,1);}
            else MUST(aios_resource_retire(d,&me,r)==AIOS_OK);
        } break;
        case 6: {
            if(!references)break;
            uint32_t k=next(&s,references);const void *p;size_t n;
            MUST(aios_reference_data(d,refs[k],&p,&n)==AIOS_OK);
            for(size_t i=0;i<n;i+=31)MUST(((const unsigned char*)p)[i]==0x77);
            aios_reference y;int rc=aios_reference_share(d,&me,refs[k],&me,AIOS_RIGHT_READ|AIOS_RIGHT_SHARE,&y);
            MUST(rc==AIOS_OK || rc==AIOS_BUSY);
            MUST(aios_reference_release(d,&me,refs[k])==AIOS_OK);
            if(rc==AIOS_OK)refs[k]=y;else refs[k]=refs[--references];
        } break;
        default:
            if(next(&s,40)==0) {
                /* Everything still held goes with the context, pins first. */
                if(count) {
                    MUST(aios_memory_pin(m,held[0].id)==AIOS_OK && aios_context_retire(g.authority,me)==AIOS_BUSY);
                    MUST(aios_memory_unpin(m,held[0].id)==AIOS_OK);
                }
                MUST(aios_context_retire(g.authority,me)==AIOS_OK);
                if(count)MUST(aios_memory_free(m,me,held[0].id)==AIOS_STALE);
                me=(aios_drone){0};count=references=0;atomic_fetch_add(&retirements,1);
            } else {
                aios_task t=rig_task(&g,x->index,touch,NULL);aios_task_id id;
                int rc=aios_pool_submit(g.pool,&t,&id);MUST(rc==AIOS_OK || rc==AIOS_BUSY);
            }
        }
    }
    if(me.generation)MUST(aios_context_retire(g.authority,me)==AIOS_OK);
    atomic_fetch_sub(&left,1);
    return NULL;
}
static void *trimmer(void *argument) {
    (void)argument;
    while(!atomic_load(&stop)) {
        uint64_t out;
        MUST(aios_memory_trim(g.memory,&out)==AIOS_OK && aios_pool_trim(g.pool)==AIOS_OK);
        atomic_fetch_add(&trims,1);rig_nap();
    }
    return NULL;
}
int main(void) {
    const char *env=getenv("AIOS_STRESS_ROUNDS");
    long rounds=env?strtol(env,NULL,10):3;
    MUST(rounds>0 && rounds<1000000);
    uint64_t peak=0,discarded=0;uint32_t worst=0;
    for(long r=0;r<rounds;r++) {
        rig_config c={.lanes=LANES,.contexts=THREADS,.memory={2*MIB,64,0},.directory={24,64}};
        c.pool.queue_capacity=32;c.pool.scratch_bytes=16384;
        rig_open(&g,&c);rig_capacity(&g,LANES);
        atomic_store(&stop,0);atomic_store(&left,THREADS);
        pthread_t t[THREADS],trim;arg x[THREADS];
        CHECK(pthread_create(&trim,NULL,trimmer,NULL)==0);
        for(uint32_t i=0;i<THREADS;i++) {
            x[i]=(arg){i,UINT64_C(0x9e3779b97f4a7c15)*(uint64_t)(r*THREADS+i+1)};
            CHECK(pthread_create(&t[i],NULL,worker,&x[i])==0);
        }
        uint64_t s=(uint64_t)r+77;
        while(atomic_load(&left)) {
            rig_capacity(&g,next(&s,LANES+1));rig_nap();
            aios_memory_stats now;MUST(aios_memory_get_stats(g.memory,&now)==AIOS_OK);
            if(now.external_permille>worst)worst=now.external_permille;
        }
        for(int i=0;i<THREADS;i++)CHECK(pthread_join(t[i],NULL)==0);
        atomic_store(&stop,1);CHECK(pthread_join(trim,NULL)==0);
        rig_capacity(&g,LANES);
        rig_finish(&g);
        CHECK(aios_pool_trim(g.pool)==AIOS_OK && rig_memory(&g).blocks==0);
        CHECK(aios_memory_trim(g.memory,NULL)==AIOS_OK && rig_memory(&g).retained_bytes==0);
        if(rig_memory(&g).peak_allocated_bytes>peak)peak=rig_memory(&g).peak_allocated_bytes;
        discarded+=rig_memory(&g).discarded_bytes;
        rig_shut(&g);
    }
    CHECK(atomic_load(&allocations)>0 && atomic_load(&retirements)>0 && atomic_load(&shares)>0 && atomic_load(&tasks)>0);
    printf("COUNTERS memory_stress rounds=%ld allocations=%" PRIu64 " refusals=%" PRIu64 " shares=%" PRIu64
           " retirements=%" PRIu64 " tasks=%" PRIu64 " trims=%" PRIu64 " discarded=%" PRIu64
           " peak_bytes=%" PRIu64 " worst_external_permille=%" PRIu32 "\n",rounds,
           (uint64_t)atomic_load(&allocations),(uint64_t)atomic_load(&refusals),(uint64_t)atomic_load(&shares),
           (uint64_t)atomic_load(&retirements),(uint64_t)atomic_load(&tasks),(uint64_t)atomic_load(&trims),
           discarded,peak,worst);
    SUITE_END("memory_stress");
    return 0;
}
