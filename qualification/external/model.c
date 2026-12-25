#include "fixture.h"
#include <sys/mman.h>

void table_fill(uint32_t *t,size_t words){for(size_t i=0;i<words;i++)t[i]=(uint32_t)i*2654435761u^(uint32_t)(i>>7);}
void state_begin(state *s,uint64_t id) {
    memset(s,0,sizeof(*s));s->id=id;
    for(uint32_t i=0;i<STATE_WORDS;i++)s->word[i]=(id+1)*(i+1)*UINT64_C(0x9e3779b97f4a7c15);
}
static uint64_t mix(const uint32_t *t,uint64_t x,uint32_t rounds) {
    for(uint32_t i=0;i<rounds;i++)x=(x^t[(x>>40)%TABLE_WORDS])*UINT64_C(0xff51afd7ed558ccd)+i;
    return x;
}
/* Order matters, so a step that is lost, repeated or out of its order shows. */
void state_step(const uint32_t *t,state *s,uint32_t rounds) {
    uint64_t x=s->word[s->steps%STATE_WORDS]+s->steps;
    x=mix(t,x,rounds);
    for(uint32_t i=0;i<STATE_WORDS;i++)s->word[i]=(s->word[i]<<9|s->word[i]>>55)^(x+i);
    s->steps++;
}
uint64_t combine(const uint32_t *t,uint64_t seed,const uint64_t *input,uint32_t n,uint32_t rounds) {
    uint64_t x=seed*UINT64_C(0x9e3779b97f4a7c15)+1;
    for(uint32_t i=0;i<n;i++)x=mix(t,x*31+input[i],1);
    return mix(t,x,rounds);
}

void actor_open(actor *a,host *h,aios_resource shared,uint64_t id) {
    void *p;const void *t;size_t bytes;
    memset(a,0,sizeof(*a));a->h=h;a->rounds=32;
    host_admit(h,&a->context,sizeof(state));
    OK(aios_memory_allocate(h->memory,a->context,sizeof(state),64,&a->block,&p));
    a->s=p;state_begin(a->s,id);
    OK(aios_resource_acquire(h->directory,shared,&a->context,AIOS_RIGHT_READ,&a->reference));
    OK(aios_reference_data(h->directory,a->reference,&t,&bytes));
    a->table=t;
    OK(aios_context_set_state(h->authority,a->context,a));
}
int actor_step(void *user,aios_lane_view *lane) {
    actor *a=user;void *self;
    /* The context that is given the lane is the one whose state is about to change. */
    OK(aios_context_get_state(a->h->authority,lane->context,&self));NEED(self==a);
    NEED(atomic_fetch_add(&a->inside,1)==0);
    state_step(a->table,a->s,a->rounds);
    NEED(atomic_fetch_sub(&a->inside,1)==1);
    lane->operations=1;
    return AIOS_TASK_DONE;
}
int actor_agrees(const actor *a,uint64_t id,uint64_t steps) {
    state s;state_begin(&s,id);
    for(uint64_t i=0;i<steps;i++)state_step(a->table,&s,a->rounds);
    return !memcmp(&s,a->s,sizeof(s));
}
static void unmap(void *user,const void *address,size_t bytes) {
    table *t=user;
    NEED(address==t->words && bytes==t->bytes && !atomic_fetch_add(&t->returned,1));
    NEED(munmap(t->words,bytes)==0);
}
void table_open(table *t,host *h,size_t words) {
    memset(t,0,sizeof(*t));t->bytes=words*sizeof(uint32_t);
    void *p=mmap(NULL,t->bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);NEED(p!=MAP_FAILED);
    t->words=p;table_fill(p,words);
    NEED(mprotect(p,t->bytes,PROT_READ)==0);           /* whoever writes is found out */
    const aios_resource_spec spec={.type=7,.bytes=t->bytes,.alignment=64,.public_rights=AIOS_RIGHT_READ|AIOS_RIGHT_SHARE};
    OK(aios_resource_adopt(h->directory,&spec,&(aios_external){p,unmap,t},&t->resource,NULL));
}
void table_close(table *t,host *h) {
    CHECK(!atomic_load(&t->returned));
    OK(aios_resource_retire(h->directory,NULL,t->resource));
    CHECK(atomic_load(&t->returned)==1);
}
