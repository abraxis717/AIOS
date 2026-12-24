/* Every way creating the arena, the directory or the exchange can fail, and handles at the end
 * of their generations, on the fault-injecting core. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "support/fault_alloc.h"
#include "aios/exchange.h"
#include <string.h>

#define GENERATIONS 4u       /* AIOS_RESOURCE_ and AIOS_EXCHANGE_GENERATION_LIMIT in this build */
#define SEQUENCES 20u        /* AIOS_EXCHANGE_SEQUENCE_LIMIT */
static int fail_mutex;
static int (*mutex_create)(void *,void **);
static int mutexes_left=-1;                        /* then fail; -1: no limit */
static int flaky_mutex(void *c,void **out) {
    if(fail_mutex || !mutexes_left){*out=NULL;return -1;}
    if(mutexes_left>0)mutexes_left--;
    return mutex_create(c,out);
}
static void creation(void) {
    rig g;rig_open_base(&g,&(rig_config){.lanes=1,.contexts=1});
    const aios_memory_config c={MIB,8,0};const aios_directory_config dc={4,4};
    aios_ledger_class before=rig_class(&g,AIOS_MEMORY_ALL),now;
    long live=fault_alloc_live();
#define CLEAN() do { \
        now=rig_class(&g,AIOS_MEMORY_ALL); \
        CHECK(now.committed==before.committed && now.reserved==0 && fault_alloc_live()==live); \
    } while(0)
    aios_memory *m;
    for(long ok=0;ok<4;ok++) {
        fault_alloc_fail_after(ok);
        CHECK(aios_memory_create(&g.memory_ops,&c,g.authority,&m)==AIOS_NOMEM && !m);
        CLEAN();
    }
    fault_alloc_fail_after(-1);
    atomic_store(&rig_fail_acquire,1);
    CHECK(aios_memory_create(&g.memory_ops,&c,g.authority,&m)==AIOS_NOMEM && !m);CLEAN();
    CHECK(aios_memory_create(&g.memory_ops,&c,g.authority,&g.memory)==AIOS_OK);
    before=rig_class(&g,AIOS_MEMORY_ALL);live=fault_alloc_live();
    aios_directory *d;
    for(long ok=0;ok<4;ok++) {
        fault_alloc_fail_after(ok);
        CHECK(aios_directory_create(g.memory,&dc,&d)==AIOS_NOMEM && !d);CLEAN();
    }
    fault_alloc_fail_after(-1);
    CHECK(aios_directory_create(g.memory,&(aios_directory_config){0,1},&d)==AIOS_INVALID);
    CHECK(aios_directory_create(g.memory,&(aios_directory_config){1,0},&d)==AIOS_INVALID);
    CHECK(aios_directory_create(NULL,&dc,&d)==AIOS_INVALID);
    CHECK(aios_directory_create(g.memory,&dc,&g.directory)==AIOS_OK);
    CHECK(aios_directory_create(g.memory,&dc,&d)==AIOS_BUSY && !d);
    CHECK(aios_memory_destroy(g.memory)==AIOS_BUSY);
    /* Steady operation never touches the heap. */
    rig_capacity(&g,1);
    unsigned long total=fault_alloc_total();
    aios_drone x;aios_context_config cc={4096};
    for(int i=0;i<3;i++) {
        aios_block b;void *p;aios_resource r;aios_reference f;
        CHECK(aios_context_admit(g.authority,&cc,&x)==AIOS_OK);
        CHECK(aios_memory_allocate(g.memory,x,100,0,&b,&p)==AIOS_OK);
        aios_resource_spec s={0,64,0,x,AIOS_RESOURCE_TRANSIENT,0};
        CHECK(aios_resource_create(g.directory,&s,&r,&p)==AIOS_OK && aios_resource_seal(g.directory,&x,r,&f)==AIOS_OK);
        CHECK(aios_context_retire(g.authority,x)==AIOS_OK);
    }
    CHECK(fault_alloc_total()==total);
    rig_shut_base(&g);
}
static void mutexes(void) {
    /* The platform is copied into the authority, so the hook goes in first. */
    aios_platform p;CHECK(aios_posix_platform(&p)==AIOS_OK);
    mutex_create=p.mutex_create;p.mutex_create=flaky_mutex;
    aios_authority *a;aios_registry *r;aios_ledger *l;aios_memory *m;aios_directory *d;
    CHECK(aios_authority_create(&p,&a)==AIOS_OK && aios_registry_create(&p,4,&r)==AIOS_OK);
    aios_memory_ops ops;CHECK(aios_posix_memory(&ops)==AIOS_OK && aios_posix_memory(NULL)==AIOS_INVALID);
    const aios_memory_config c={MIB,8,0};
    CHECK(aios_memory_create(&ops,&c,a,&m)==AIOS_INVALID);                  /* nothing bound */
    CHECK(aios_registry_bind(r,a)==AIOS_OK && aios_memory_create(&ops,&c,a,&m)==AIOS_INVALID);
    CHECK(aios_ledger_create(&p,64,64*MIB,&l)==AIOS_OK && aios_ledger_bind(l,a)==AIOS_OK);
    fail_mutex=1;CHECK(aios_memory_create(&ops,&c,a,&m)==AIOS_INTERNAL && !m);
    fail_mutex=0;CHECK(aios_memory_create(&ops,&c,a,&m)==AIOS_OK);
    fail_mutex=1;CHECK(aios_directory_create(m,&(aios_directory_config){1,1},&d)==AIOS_INTERNAL && !d);
    fail_mutex=0;
    /* The exchange has one of its own and one per port. */
    CHECK(aios_directory_create(m,&(aios_directory_config){1,1},&d)==AIOS_OK);
    for(int ok=0;ok<4;ok++) {
        aios_exchange *x;mutexes_left=ok;
        int rc=aios_exchange_create(d,&(aios_exchange_config){2,0},&x);
        CHECK(ok<3?rc==AIOS_INTERNAL && !x:rc==AIOS_OK && aios_directory_destroy(d)==AIOS_BUSY &&
              aios_exchange_destroy(x)==AIOS_OK);
    }
    mutexes_left=-1;
    CHECK(aios_directory_destroy(d)==AIOS_OK);
    /* Ledger and registry cannot be pulled out from under it. */
    CHECK(aios_ledger_destroy(l)==AIOS_BUSY && aios_registry_destroy(r)==AIOS_BUSY && aios_authority_destroy(a)!=AIOS_OK);
    CHECK(aios_memory_destroy(m)==AIOS_OK);
    CHECK(aios_ledger_destroy(l)==AIOS_OK && aios_registry_destroy(r)==AIOS_OK);
    /* A ledger too small for the bookkeeping. */
    CHECK(aios_registry_create(&p,4,&r)==AIOS_OK && aios_registry_bind(r,a)==AIOS_OK);
    CHECK(aios_ledger_create(&p,64,1024,&l)==AIOS_OK && aios_ledger_bind(l,a)==AIOS_OK);
    CHECK(aios_memory_create(&ops,&c,a,&m)==AIOS_REFUSED && !m);
    CHECK(aios_ledger_destroy(l)==AIOS_OK && aios_registry_destroy(r)==AIOS_OK);
    CHECK(aios_authority_close(a)==AIOS_OK && aios_authority_destroy(a)==AIOS_OK);
}
static void generations(void) {
    rig g;rig_open_base(&g,&(rig_config){.lanes=1,.contexts=1,.memory={MIB,8,0},.directory={2,4}});
    rig_capacity(&g,1);
    aios_resource_spec s={0,64,0,{0},0,AIOS_RIGHT_READ};
    aios_resource r[2*GENERATIONS],x;void *p;aios_reference f;
    for(uint32_t i=0;i<2*GENERATIONS;i++) {
        CHECK(aios_resource_create(g.directory,&s,&r[i],&p)==AIOS_OK && r[i].generation<=GENERATIONS);
        CHECK(aios_resource_retire(g.directory,NULL,r[i])==AIOS_OK);
    }
    /* Both slots are spent. No old handle can ever name something new. */
    CHECK(aios_resource_create(g.directory,&s,&x,&p)==AIOS_BUSY && !p);
    for(uint32_t i=0;i<2*GENERATIONS;i++)
        CHECK(aios_resource_acquire(g.directory,r[i],NULL,AIOS_RIGHT_READ,&f)==AIOS_STALE);
    CHECK(rig_class(&g,AIOS_MEMORY_SHARED_IMMUTABLE).committed==0);
    rig_shut_base(&g);
}
static atomic_uint ran;
static int run(void *user,aios_lane_view *v) {
    (void)user;memset(v->scratch,1,v->scratch_bytes);atomic_fetch_add(&ran,1);return AIOS_TASK_DONE;
}
static void pool(void) {
    rig_config c={.lanes=2,.contexts=2,.memory={MIB,8,0}};
    c.pool.workers=2;c.pool.queue_capacity=4;c.pool.scratch_bytes=1024;
    rig g;rig_open_base(&g,&c);
    aios_ledger_class before=rig_class(&g,AIOS_MEMORY_ALL),now;
    long live=fault_alloc_live();
    aios_pool *p;
    for(long ok=0;ok<7;ok++) {
        fault_alloc_fail_after(ok);
        CHECK(aios_pool_create(&g.ops,&c.pool,g.authority,&p)==AIOS_NOMEM && !p);CLEAN();
    }
    fault_alloc_fail_after(-1);
    CHECK(aios_pool_create(&g.ops,&c.pool,g.authority,&g.pool)==AIOS_OK);
    CHECK(aios_memory_destroy(g.memory)==AIOS_BUSY);
    unsigned long total=fault_alloc_total();
    rig_capacity(&g,2);
    for(uint32_t i=0;i<4;i++) {
        aios_task t=rig_task(&g,i%2,run,NULL);aios_task_id id;
        CHECK(aios_pool_submit(g.pool,&t,&id)==AIOS_OK);
    }
    CHECK(aios_pool_wait_idle(g.pool,RIG_LIMIT_NS)==AIOS_OK && atomic_load(&ran)==4);
    CHECK(fault_alloc_total()==total);
    CHECK(aios_pool_close(g.pool,AIOS_POOL_DRAIN)==AIOS_OK);
    rig_shut(&g);
}
static void exchange(void) {
    rig_config c={.lanes=1,.contexts=1,.memory={MIB,32,0},.directory={4,8}};
    rig g;rig_open_base(&g,&c);rig_capacity(&g,1);
    aios_ledger_class before=rig_class(&g,AIOS_MEMORY_ALL),now;
    long live=fault_alloc_live();
    aios_exchange *x;const aios_exchange_config e={2,0};
    for(long ok=0;ok<4;ok++) {
        fault_alloc_fail_after(ok);
        CHECK(aios_exchange_create(g.directory,&e,&x)==AIOS_NOMEM && !x);CLEAN();
    }
    fault_alloc_fail_after(-1);
    CHECK(aios_exchange_create(g.directory,&e,&x)==AIOS_OK);
    unsigned long total=fault_alloc_total();
    /* Numbers end instead of starting again: messages first. */
    aios_channel_config q;memset(&q,0,sizeof(q));q.capacity=1;
    aios_port p,last;CHECK(aios_channel_create(x,&q,&p)==AIOS_OK);
    aios_resource_spec s;memset(&s,0,sizeof(s));s.bytes=64;s.flags=AIOS_RESOURCE_TRANSIENT;
    aios_resource r;aios_reference f;void *w;aios_message got;
    CHECK(aios_resource_create(g.directory,&s,&r,&w)==AIOS_OK && aios_resource_seal(g.directory,NULL,r,&f)==AIOS_OK);
    aios_message_spec m;memset(&m,0,sizeof(m));m.reference=&f;m.rights=3;uint64_t number;
    for(uint64_t i=1;i<=SEQUENCES;i++) {
        CHECK(aios_channel_send(x,p,NULL,&m,&number)==AIOS_OK && number==i);
        CHECK(aios_channel_receive(x,p,NULL,NULL,0,&got)==AIOS_OK && got.sequence==i);
        f=got.reference;
    }
    CHECK(aios_channel_send(x,p,NULL,&m,&number)==AIOS_OVERFLOW && !number);
    /* The refused reference is still good, for a publication that ends likewise. */
    aios_publication_config pc;memset(&pc,0,sizeof(pc));pc.retain=2;pc.rights=3;
    aios_port news;CHECK(aios_publication_create(x,&pc,&news)==AIOS_OK);
    for(uint64_t i=1;i<=SEQUENCES;i++) {
        aios_reference copy;
        CHECK(aios_reference_share(g.directory,NULL,f,NULL,3,&copy)==AIOS_OK);
        CHECK(aios_publication_publish(x,news,NULL,copy,&number)==AIOS_OK && number==i);
    }
    CHECK(aios_publication_publish(x,news,NULL,f,&number)==AIOS_OVERFLOW);
    CHECK(aios_publication_acquire_version(x,news,NULL,SEQUENCES,&got.reference)==AIOS_OK);
    CHECK(aios_reference_release(g.directory,NULL,got.reference)==AIOS_OK && aios_reference_release(g.directory,NULL,f)==AIOS_OK);
    CHECK(aios_port_destroy(x,NULL,news)==AIOS_OK && rig_directory(&g).resources==0);
    /* Then the slot: used up, it is never issued again, and old handles stay stale. */
    last=p;
    for(uint32_t i=1;i<GENERATIONS;i++) {
        CHECK(aios_port_destroy(x,NULL,p)==AIOS_OK);
        CHECK(aios_channel_create(x,&q,&p)==AIOS_OK && p.slot==last.slot && p.generation==i+1);
        CHECK(aios_port_close(x,NULL,last)==AIOS_STALE);last=p;
    }
    CHECK(aios_port_destroy(x,NULL,p)==AIOS_OK);
    aios_port other;CHECK(aios_channel_create(x,&q,&other)==AIOS_OK && other.slot!=p.slot);
    CHECK(aios_channel_create(x,&q,&p)==AIOS_BUSY && aios_port_destroy(x,NULL,other)==AIOS_OK);
    CHECK(fault_alloc_total()==total);                 /* nothing came from the heap */
    CHECK(aios_exchange_destroy(x)==AIOS_OK);CLEAN();
    rig_shut_base(&g);
}
int main(void) {
    creation();mutexes();generations();pool();exchange();
    CHECK(fault_alloc_live()==0);
    SUITE_END("memory_faults");
    return 0;
}
