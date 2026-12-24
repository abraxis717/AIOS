/* Lane scratch from an arena: steady state, exclusivity, contraction, recovery. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include <string.h>

#define BYTES 8192
typedef struct {atomic_int entered,release,done;void *scratch;uint32_t lane;} gate;
static int hold(void *user,aios_lane_view *v) {
    gate *x=user;
    x->scratch=v->scratch;x->lane=v->lane;
    memset(v->scratch,(int)v->lane+1,v->scratch_bytes);
    atomic_store(&x->entered,1);
    while(!atomic_load(&x->release))rig_nap();
    const unsigned char *b=v->scratch;
    for(size_t i=0;i<v->scratch_bytes;i++)MUST(b[i]==v->lane+1);
    return AIOS_TASK_DONE;
}
static int quick(void *user,aios_lane_view *v) {
    (void)user;((unsigned char*)v->scratch)[BYTES-1]=1;v->operations=1;return AIOS_TASK_DONE;
}
static void finished(void *user,aios_task_id id,aios_task_outcome o,int code) {
    (void)id;(void)code;MUST(o==AIOS_TASK_COMPLETED);
    if(user)atomic_store(&((gate*)user)->done,1);
}
static aios_task_id submit(rig *g,uint32_t c,aios_task_run run,void *user) {
    aios_task t=rig_task(g,c,run,user);t.done=finished;
    aios_task_id id;MUST(aios_pool_submit(g->pool,&t,&id)==AIOS_OK);
    return id;
}
static rig_config config(uint32_t lanes,uint64_t arena,uint32_t blocks) {
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=lanes;c.contexts=8;c.pool.queue_capacity=64;c.pool.scratch_bytes=BYTES;
    c.memory.arena_bytes=arena;c.memory.max_blocks=blocks;
    return c;
}
static uint64_t scratch(rig *g){return rig_class(g,AIOS_MEMORY_LANE_SCRATCH).committed;}
static void steady(void) {
    rig g;rig_config c=config(1,MIB,16);rig_open(&g,&c);rig_capacity(&g,1);
    submit(&g,0,quick,NULL);
    CHECK(aios_pool_wait_idle(g.pool,RIG_LIMIT_NS)==AIOS_OK);
    aios_ledger_usage before,after;
    uint64_t blocks=rig_memory(&g).allocations;
    CHECK(aios_ledger_get_usage(g.ledger,&before)==AIOS_OK && blocks==1);
    for(uint32_t round=0;round<100;round++) {
        for(uint32_t i=0;i<50;i++)submit(&g,i%8,quick,NULL);
        MUST(aios_pool_wait_idle(g.pool,RIG_LIMIT_NS)==AIOS_OK);
    }
    /* 5000 tasks of 8 contexts later, nothing more has been allocated. */
    CHECK(aios_ledger_get_usage(g.ledger,&after)==AIOS_OK && after.reservations==before.reservations);
    CHECK(rig_memory(&g).allocations==blocks && rig_stats(&g).scratch_created==1);
    CHECK(scratch(&g)==BYTES && rig_stats(&g).completed==5001);
    rig_finish(&g);rig_shut(&g);
}
static void contraction(void) {
    rig g;rig_config c=config(4,MIB,16);rig_open(&g,&c);rig_capacity(&g,4);
    gate x[4];memset(x,0,sizeof(x));
    for(uint32_t i=0;i<4;i++)submit(&g,i,hold,&x[i]);
    for(int i=0;i<4;i++)AWAIT(atomic_load(&x[i].entered));
    for(int i=0;i<4;i++)for(int j=0;j<i;j++)CHECK(x[i].scratch!=x[j].scratch && x[i].lane!=x[j].lane);
    for(int i=0;i<4;i++)CHECK((uintptr_t)x[i].scratch%64==0);
    CHECK(scratch(&g)==4*BYTES && rig_stats(&g).scratch_idle==0);
    /* In use: contraction leaves it alone. Two finish: theirs is freed. */
    rig_capacity(&g,1);
    CHECK(aios_pool_trim(g.pool)==AIOS_OK && scratch(&g)==4*BYTES);
    atomic_store(&x[0].release,1);atomic_store(&x[1].release,1);
    AWAIT(scratch(&g)==2*BYTES);
    CHECK(!atomic_load(&x[2].done) && !atomic_load(&x[3].done));
    rig_capacity(&g,0);
    atomic_store(&x[2].release,1);atomic_store(&x[3].release,1);
    AWAIT(scratch(&g)==0);
    AWAIT(rig_stats(&g).workers_parked==4);
    CHECK(rig_stats(&g).scratch_reclaimed==4 && rig_memory(&g).blocks==0);
    uint64_t out;
    CHECK(aios_memory_trim(g.memory,&out)==AIOS_OK && out>=4*BYTES && rig_memory(&g).retained_bytes==0);
    /* Work accepted meanwhile gets scratch again after recovery. */
    submit(&g,0,quick,NULL);
    CHECK(rig_stats(&g).ready==1 && scratch(&g)==0);
    rig_capacity(&g,1);
    CHECK(aios_pool_wait_idle(g.pool,RIG_LIMIT_NS)==AIOS_OK);
    CHECK(scratch(&g)==BYTES && rig_stats(&g).scratch_created==5);
    rig_finish(&g);rig_shut(&g);
}
static void exhaustion(void) {
    /* Room for one buffer besides a private block: the second lane waits, and
       takes over when there is room. */
    rig g;rig_config c=config(2,2*BYTES,4);c.contexts=2;c.private_bytes=BYTES;rig_open(&g,&c);
    rig_capacity(&g,2);
    aios_block b;void *p;
    CHECK(aios_memory_allocate(g.memory,g.context[0],BYTES,0,&b,&p)==AIOS_OK);
    gate x[2];memset(x,0,sizeof(x));
    submit(&g,0,hold,&x[0]);AWAIT(atomic_load(&x[0].entered));
    submit(&g,1,hold,&x[1]);
    AWAIT(rig_stats(&g).scratch_failures==1 && rig_stats(&g).workers_parked==1);
    CHECK(!atomic_load(&x[1].entered) && rig_stats(&g).ready==1);
    CHECK(aios_memory_free(g.memory,g.context[0],b)==AIOS_OK);
    rig_capacity(&g,2);                             /* asked again with every publication */
    AWAIT(atomic_load(&x[1].entered));
    CHECK(x[0].scratch!=x[1].scratch && rig_memory(&g).free_bytes==0);
    atomic_store(&x[0].release,1);atomic_store(&x[1].release,1);
    rig_finish(&g);rig_shut(&g);
}
int main(void) {
    steady();contraction();exhaustion();
    SUITE_END("scratch");
    return 0;
}
