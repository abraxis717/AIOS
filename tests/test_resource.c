/* Shared immutable resources: references, rights, retirement, protection. */
#define _DEFAULT_SOURCE
#include "support/aios_test.h"
#include "support/test_rig.h"
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>

#define R AIOS_RIGHT_READ
#define RS (AIOS_RIGHT_READ|AIOS_RIGHT_SHARE)
static const rig_config CFG={.lanes=1,.contexts=3,.memory={4*1024*1024,64,0},.private_bytes=4096,
                             .directory={8,16}};
static uint64_t shared(rig *g){return rig_class(g,AIOS_MEMORY_SHARED_IMMUTABLE).committed;}
static aios_resource make(rig *g,const aios_drone *owner,size_t bytes,uint32_t flags,uint32_t rights,
                          aios_reference *first,unsigned char **data) {
    aios_resource_spec s={42,bytes,0,owner?*owner:(aios_drone){0},flags,rights};
    aios_resource r;void *p;
    MUST(aios_resource_create(g->directory,&s,&r,&p)==AIOS_OK);
    memset(p,0x5a,bytes);
    MUST(aios_resource_seal(g->directory,owner,r,first)==AIOS_OK);
    if(data)*data=p;
    return r;
}
static void lifecycle(void) {
    rig g;rig_open_base(&g,&CFG);
    aios_directory *d=g.directory;aios_drone *c=g.context;
    aios_resource_spec s={7,1000,0,{0},0,RS};
    aios_resource r;void *w;aios_reference f[4];
    CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_REFUSED && !w);          /* no entitlement yet */
    rig_capacity(&g,1);
    CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_OK && (uintptr_t)w%64==0);
    CHECK(shared(&g)==1024);
    aios_resource_info info;
    CHECK(aios_resource_describe(d,r,&info)==AIOS_OK && info.type==7 && info.bytes==1000 &&
          info.state==AIOS_RESOURCE_BUILDING && !info.references && info.public_rights==RS);
    CHECK(aios_resource_acquire(d,r,&c[0],R,&f[0])==AIOS_BUSY && !f[0].serial);     /* not visible */
    CHECK(aios_resource_seal(d,&c[0],r,NULL)==AIOS_FOREIGN);
    memset(w,9,1000);
    CHECK(aios_resource_seal(d,NULL,r,NULL)==AIOS_OK && aios_resource_seal(d,NULL,r,NULL)==AIOS_INVALID);
    /* Many references, one allocation, one charge. */
    const void *p[3];size_t n;
    for(int i=0;i<3;i++) {
        CHECK(aios_resource_acquire(d,r,&c[i],RS,&f[i])==AIOS_OK);
        CHECK(aios_reference_data(d,f[i],&p[i],&n)==AIOS_OK && p[i]==w && n==1000);
    }
    CHECK(shared(&g)==1024 && rig_directory(&g).references==3 && rig_directory(&g).resources==1);
    CHECK(aios_reference_release(d,&c[1],f[0])==AIOS_FOREIGN && aios_reference_release(d,NULL,f[0])==AIOS_FOREIGN);
    CHECK(aios_registry_retire(g.registry,c[0])==AIOS_BUSY);
    /* References survive pressure and need no entitlement. */
    rig_capacity(&g,0);
    CHECK(aios_resource_acquire(d,r,NULL,R,&f[3])==AIOS_OK && aios_reference_release(d,NULL,f[3])==AIOS_OK);
    CHECK(aios_reference_data(d,f[0],&p[0],&n)==AIOS_OK && ((const unsigned char*)p[0])[999]==9);
    CHECK(aios_reference_release(d,NULL,f[3])==AIOS_STALE && aios_reference_data(d,f[3],&p[0],&n)==AIOS_STALE && !p[0]);
    /* Retired: no new reference by name, the old ones keep it alive and may be shared. */
    CHECK(aios_resource_retire(d,&c[0],r)==AIOS_FOREIGN);
    CHECK(aios_resource_retire(d,NULL,r)==AIOS_BUSY && aios_resource_retire(d,NULL,r)==AIOS_BUSY);
    CHECK(aios_resource_acquire(d,r,&c[0],R,&f[3])==AIOS_REFUSED);
    CHECK(aios_reference_share(d,&c[0],f[0],&c[2],R,&f[3])==AIOS_OK && f[3].rights==R);
    CHECK(aios_reference_release(d,&c[0],f[0])==AIOS_OK && aios_reference_release(d,&c[1],f[1])==AIOS_OK);
    CHECK(aios_reference_pin(d,f[2])==AIOS_OK && aios_reference_release(d,&c[2],f[2])==AIOS_BUSY);
    CHECK(aios_context_retire(g.authority,c[2])==AIOS_BUSY && rig_directory(&g).references==2);
    CHECK(aios_reference_unpin(d,f[2])==AIOS_OK && aios_reference_unpin(d,f[2])==AIOS_INVALID);
    CHECK(aios_reference_release(d,&c[2],f[2])==AIOS_OK && shared(&g)==1024);
    CHECK(aios_reference_release(d,&c[2],f[3])==AIOS_OK && shared(&g)==0);
    CHECK(aios_resource_retire(d,NULL,r)==AIOS_STALE && aios_resource_describe(d,r,&info)==AIOS_STALE);
    /* The slot is reused under a new generation. */
    rig_capacity(&g,1);
    aios_resource again=make(&g,NULL,64,0,R,NULL,NULL);
    CHECK(again.slot==r.slot && again.generation>r.generation);
    CHECK(aios_resource_acquire(d,r,NULL,R,&f[0])==AIOS_STALE);
    aios_resource bad=again;bad.generation++;CHECK(aios_resource_acquire(d,bad,NULL,R,&f[0])==AIOS_FOREIGN);
    bad=again;bad.slot=99;CHECK(aios_resource_acquire(d,bad,NULL,R,&f[0])==AIOS_FOREIGN);
    bad=again;bad.directory_id++;CHECK(aios_resource_acquire(d,bad,NULL,R,&f[0])==AIOS_FOREIGN);
    CHECK(aios_directory_destroy(d)==AIOS_BUSY && aios_resource_retire(d,NULL,again)==AIOS_OK);
    rig_shut_base(&g);
}
static void rights(void) {
    rig g;rig_open_base(&g,&CFG);rig_capacity(&g,1);
    aios_directory *d=g.directory;aios_drone *c=g.context;
    aios_resource_spec s={0,8,0,{0},0,0};aios_resource r;void *w;aios_reference a,b,x;
    CHECK(aios_resource_create(NULL,&s,&r,&w)==AIOS_INVALID && aios_resource_create(d,NULL,&r,&w)==AIOS_INVALID);
    s.public_rights=4;CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_INVALID);
    s.public_rights=0;s.flags=4;CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_INVALID);
    s.flags=AIOS_RESOURCE_TRANSIENT;s.public_rights=R;CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_INVALID);
    s.flags=0;s.bytes=0;CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_INVALID);
    s.bytes=SIZE_MAX;CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_INVALID);
    s.bytes=8*MIB;CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_REFUSED);  /* larger than the arena */
    CHECK(shared(&g)==0 && rig_class(&g,AIOS_MEMORY_SHARED_IMMUTABLE).reserved==0);
    s.bytes=8;s.owner=c[0];s.owner.generation++;
    CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_FOREIGN && shared(&g)==0);
    /* Owned by context 0, readable by others, shareable by nobody else. */
    r=make(&g,&c[0],100,0,R,&a,NULL);
    CHECK(a.rights==RS && aios_resource_acquire(d,r,&c[1],RS,&x)==AIOS_REFUSED);
    CHECK(aios_resource_acquire(d,r,&c[1],0,&x)==AIOS_INVALID && aios_resource_acquire(d,r,&c[1],8|R,&x)==AIOS_INVALID);
    CHECK(aios_resource_acquire(d,r,&c[1],R,&b)==AIOS_OK);
    b.rights=RS;                                            /* the copy is not authority */
    CHECK(aios_reference_share(d,&c[1],b,&c[2],R,&x)==AIOS_REFUSED);
    CHECK(aios_reference_share(d,&c[0],a,&c[2],R,&x)==AIOS_OK && x.rights==R);
    CHECK(aios_resource_retire(d,&c[1],r)==AIOS_FOREIGN);
    CHECK(aios_registry_retire(g.registry,c[0])==AIOS_BUSY);
    /* The owner leaves; readers are not disturbed. */
    CHECK(aios_context_retire(g.authority,c[0])==AIOS_OK);
    const void *p;size_t n;
    CHECK(aios_reference_data(d,b,&p,&n)==AIOS_OK && ((const unsigned char*)p)[99]==0x5a);
    CHECK(aios_resource_acquire(d,r,&c[1],R,&a)==AIOS_REFUSED);
    aios_context_status st;
    CHECK(aios_context_get_status(g.authority,c[1],&st)==AIOS_OK && st.references==1);
    CHECK(aios_context_retire(g.authority,c[1])==AIOS_OK && shared(&g)==128);
    CHECK(aios_context_retire(g.authority,c[2])==AIOS_OK && shared(&g)==0);
    aios_context_config cfg={4096};
    for(int i=0;i<3;i++)CHECK(aios_context_admit(g.authority,&cfg,&c[i])==AIOS_OK);
    /* Transient: gone with the last reference, unreachable by name. */
    s=(aios_resource_spec){1,64,0,c[0],AIOS_RESOURCE_TRANSIENT,0};
    CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_OK && aios_resource_seal(d,&c[0],r,NULL)==AIOS_INVALID);
    CHECK(aios_resource_seal(d,&c[0],r,&a)==AIOS_OK && aios_resource_acquire(d,r,NULL,R,&x)==AIOS_REFUSED);
    CHECK(aios_reference_share(d,&c[0],a,&c[1],RS,&b)==AIOS_OK);
    CHECK(aios_reference_release(d,&c[0],a)==AIOS_OK && shared(&g)==64);
    CHECK(aios_reference_release(d,&c[1],b)==AIOS_OK && shared(&g)==0);
    /* A context may leave while still building, or owning without references. */
    CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_OK);
    make(&g,&c[0],64,0,R,NULL,NULL);
    CHECK(shared(&g)==128 && aios_context_retire(g.authority,c[0])==AIOS_OK && shared(&g)==0);
    CHECK(aios_context_admit(g.authority,&cfg,&c[0])==AIOS_OK);
    rig_shut_base(&g);
}
static void exhaustion(void) {
    rig g;rig_open_base(&g,&CFG);rig_capacity(&g,1);
    aios_directory *d=g.directory;
    aios_resource r[8],x;aios_reference f[16],y;void *w;
    for(int i=0;i<8;i++)r[i]=make(&g,NULL,64,0,R,NULL,NULL);
    aios_resource_spec s={0,64,0,{0},0,0};
    CHECK(aios_resource_create(d,&s,&x,&w)==AIOS_BUSY && !x.generation && shared(&g)==512);
    for(int i=0;i<16;i++)CHECK(aios_resource_acquire(d,r[i%8],&g.context[i%3],R,&f[i])==AIOS_OK);
    CHECK(aios_resource_acquire(d,r[0],&g.context[0],R,&y)==AIOS_BUSY && !y.serial);
    CHECK(aios_reference_release(d,&g.context[0],f[0])==AIOS_OK);
    CHECK(aios_resource_acquire(d,r[0],&g.context[0],R,&f[0])==AIOS_OK);
    aios_directory_stats st=rig_directory(&g);
    CHECK(st.peak_resources==8 && st.peak_references==16 && st.refusals==2 && st.resource_bytes==512);
    for(int i=0;i<8;i++)CHECK(aios_resource_retire(d,NULL,r[i])==AIOS_BUSY);
    rig_shut_base(&g);             /* the contexts give the references back */
}
static void protection(void) {
    rig g;rig_open_base(&g,&CFG);rig_capacity(&g,1);
    aios_directory *d=g.directory;
    size_t page=g.memory_ops.granularity;
    aios_resource_spec s={0,100,0,g.context[0],AIOS_RESOURCE_PROTECT,R};
    aios_resource r;void *w;aios_reference f,spare[16];
    atomic_store(&rig_protects,0);
    CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_OK && (uintptr_t)w%page==0 && shared(&g)==page);
    /* The host refuses: writable as before, and the reference is not issued. */
    atomic_store(&rig_fail_protect,1);
    CHECK(aios_resource_seal(d,&g.context[0],r,&f)==AIOS_INTERNAL && !f.serial);
    memset(w,3,100);
    /* No reference to be had: likewise. */
    aios_resource other=make(&g,NULL,8,0,R,NULL,NULL);
    for(int i=0;i<16;i++)CHECK(aios_resource_acquire(d,other,NULL,R,&spare[i])==AIOS_OK);
    CHECK(aios_resource_seal(d,&g.context[0],r,&f)==AIOS_BUSY);
    memset(w,4,100);
    for(int i=0;i<16;i++)CHECK(aios_reference_release(d,NULL,spare[i])==AIOS_OK);
    CHECK(aios_resource_retire(d,NULL,other)==AIOS_OK);
    CHECK(atomic_load(&rig_protects)==2);
    CHECK(aios_resource_seal(d,&g.context[0],r,&f)==AIOS_OK && atomic_load(&rig_protects)==3);
    const void *p;size_t n;
    CHECK(aios_reference_data(d,f,&p,&n)==AIOS_OK && ((const unsigned char*)p)[99]==4);
    CHECK(aios_context_retire(g.authority,g.context[0])==AIOS_OK && atomic_load(&rig_protects)==4);
    aios_context_config cfg={4096};aios_block b;void *q;
    CHECK(aios_context_admit(g.authority,&cfg,&g.context[0])==AIOS_OK);
    CHECK(aios_memory_allocate(g.memory,g.context[0],4096,0,&b,&q)==AIOS_OK);   /* writable again */
    memset(q,1,4096);
    /* Abandoned before sealing. */
    s.owner=(aios_drone){0};
    CHECK(aios_resource_create(d,&s,&r,&w)==AIOS_OK && aios_resource_retire(d,NULL,r)==AIOS_OK);
    rig_shut_base(&g);
}
/* Readers acquire, check and release while owners publish and retire. */
#define THREADS 4
#define ROUNDS 3000
static rig shared_rig;
static uint64_t directory_id;                               /* written before published */
static _Atomic uint64_t published;                          /* slot and generation */
static atomic_uint_fast64_t reads;static atomic_int stop;
static void *reader(void *argument) {
    aios_drone me=*(aios_drone*)argument;
    aios_directory *d=shared_rig.directory;
    while(!atomic_load(&stop)) {
        uint64_t at=atomic_load(&published);
        if(!at)continue;
        aios_resource r={directory_id,(uint32_t)at,(uint32_t)(at>>32)};
        aios_reference f,copy;const void *p;size_t n;
        int rc=aios_resource_acquire(d,r,&me,RS,&f);
        MUST(rc==AIOS_OK || rc==AIOS_STALE || rc==AIOS_REFUSED);
        if(rc!=AIOS_OK)continue;
        MUST(aios_reference_share(d,&me,f,&me,R,&copy)==AIOS_OK && aios_reference_release(d,&me,f)==AIOS_OK);
        MUST(aios_reference_data(d,copy,&p,&n)==AIOS_OK);
        const unsigned char *b=p;
        for(size_t i=1;i<n;i+=61)MUST(b[i]==b[0] && b[0]);
        MUST(aios_reference_release(d,&me,copy)==AIOS_OK);
        atomic_fetch_add(&reads,1);
    }
    return NULL;
}
static void contention(void) {
    rig_config c=CFG;c.contexts=THREADS;
    rig_open_base(&shared_rig,&c);rig_capacity(&shared_rig,1);
    aios_directory *d=shared_rig.directory;
    pthread_t t[THREADS];
    for(int i=0;i<THREADS;i++)CHECK(pthread_create(&t[i],NULL,reader,&shared_rig.context[i])==0);
    aios_resource old={0};
    for(uint32_t i=1;i<=ROUNDS || atomic_load(&reads)<ROUNDS;i++) {
        aios_resource_spec s={i,4096,0,{0},0,RS};aios_resource r;void *w;
        int rc;
        while((rc=aios_resource_create(d,&s,&r,&w))==AIOS_BUSY)rig_nap();   /* readers hold the rest */
        MUST(rc==AIOS_OK);
        memset(w,(int)(1+i%255),4096);
        MUST(aios_resource_seal(d,NULL,r,NULL)==AIOS_OK);
        if(!directory_id)directory_id=r.directory_id;
        atomic_store(&published,(uint64_t)r.generation<<32|r.slot);
        if(old.generation){rc=aios_resource_retire(d,NULL,old);MUST(rc==AIOS_OK || rc==AIOS_BUSY);}
        old=r;
    }
    atomic_store(&stop,1);
    for(int i=0;i<THREADS;i++)CHECK(pthread_join(t[i],NULL)==0);
    CHECK(aios_resource_retire(d,NULL,old)==AIOS_OK);
    aios_directory_stats s=rig_directory(&shared_rig);
    CHECK(s.resources==0 && s.references==0 && shared(&shared_rig)==0);
    printf("COUNTERS shared_contention resources=%" PRIu64 " references=%" PRIu64 " reads=%" PRIu64 "\n",
           s.created,s.acquired,(uint64_t)atomic_load(&reads));
    rig_shut_base(&shared_rig);
}
/* Memory of somebody else: never touched, given back once. */
typedef struct {atomic_uint calls;const void *address;size_t bytes;aios_directory *d;aios_resource id;int seen;} lender;
static void take_back(void *user,const void *address,size_t bytes) {
    lender *l=user;
    MUST(address==l->address && bytes==l->bytes);
    atomic_fetch_add(&l->calls,1);
    /* No lock is held, and the resource is gone already. */
    if(l->d){aios_resource_info info;l->seen=aios_resource_describe(l->d,l->id,&info);}
}
static aios_external_stats external(rig *g) {
    aios_external_stats e;MUST(aios_directory_get_external_stats(g->directory,&e)==AIOS_OK);
    MUST(e.adopted-e.released<=rig_directory(g).resources);
    return e;
}
static void adoption(void) {
    rig g;rig_open_base(&g,&CFG);
    aios_directory *d=g.directory;aios_drone *c=g.context;
    /* Not even readable: the runtime has no business looking at it. */
    size_t size=65536;
    unsigned char *page=mmap(NULL,size,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    MUST(page!=MAP_FAILED);
    lender l;memset(&l,0,sizeof(l));l.address=page;l.bytes=size;l.d=d;
    aios_external e={page,take_back,&l},borrowed={page+1,NULL,NULL};
    aios_resource_spec s={5,size,4096,{0},0,R};
    aios_resource r,q;aios_reference f[4],x;const void *p;size_t n;
    /* Wrong calls change nothing and give nothing back. */
    CHECK(aios_resource_adopt(NULL,&s,&e,&r,NULL)==AIOS_INVALID && aios_resource_adopt(d,&s,&e,NULL,NULL)==AIOS_INVALID);
    aios_external no=e;no.address=NULL;CHECK(aios_resource_adopt(d,&s,&no,&r,NULL)==AIOS_INVALID);
    CHECK(aios_resource_adopt(d,&s,&borrowed,&r,NULL)==AIOS_INVALID);                  /* alignment */
    aios_resource_spec bad=s;bad.flags=AIOS_RESOURCE_PROTECT;CHECK(aios_resource_adopt(d,&bad,&e,&r,NULL)==AIOS_INVALID);
    bad=s;bad.bytes=SIZE_MAX;CHECK(aios_resource_adopt(d,&bad,&e,&r,NULL)==AIOS_INVALID);
    bad=s;bad.flags=AIOS_RESOURCE_TRANSIENT;CHECK(aios_resource_adopt(d,&bad,&e,&r,&x)==AIOS_INVALID);
    /* Without entitlement, without a charge, usable at once. */
    uint64_t committed=rig_class(&g,AIOS_MEMORY_CLASS_COUNT-1).committed+shared(&g);
    CHECK(aios_resource_adopt(d,&s,&e,&r,NULL)==AIOS_OK);l.id=r;
    CHECK(rig_class(&g,AIOS_MEMORY_CLASS_COUNT-1).committed+shared(&g)==committed && !rig_directory(&g).resource_bytes);
    CHECK(external(&g).bytes==size && external(&g).adopted==1);
    for(int i=0;i<3;i++)CHECK(aios_resource_acquire(d,r,&c[i],R,&f[i])==AIOS_OK);
    CHECK(aios_reference_data(d,f[0],&p,&n)==AIOS_OK && p==page && n==size);
    CHECK(aios_reference_pin(d,f[0])==AIOS_OK && aios_reference_release(d,&c[0],f[0])==AIOS_BUSY);
    CHECK(aios_resource_retire(d,NULL,r)==AIOS_BUSY && !atomic_load(&l.calls));
    CHECK(aios_directory_destroy(d)==AIOS_BUSY);
    CHECK(aios_reference_unpin(d,f[0])==AIOS_OK && aios_reference_release(d,&c[0],f[0])==AIOS_OK);
    CHECK(aios_context_retire(g.authority,c[1])==AIOS_OK && !atomic_load(&l.calls));
    /* The last one is let go by the end of a context. */
    CHECK(aios_context_retire(g.authority,c[2])==AIOS_OK && atomic_load(&l.calls)==1 && l.seen==AIOS_STALE);
    CHECK(external(&g).bytes==0 && external(&g).released==1 && external(&g).peak_bytes==size);
    CHECK(aios_resource_retire(d,NULL,r)==AIOS_STALE && atomic_load(&l.calls)==1);
    /* Owned by a context: goes with it. Transient: goes with its reference. Borrowed: nobody is told. */
    rig_capacity(&g,1);
    l.d=NULL;s.owner=c[0];
    CHECK(aios_resource_adopt(d,&s,&e,&r,NULL)==AIOS_OK);
    aios_resource_spec t={6,100,0,{0},AIOS_RESOURCE_TRANSIENT,0};
    CHECK(aios_resource_adopt(d,&t,&borrowed,&q,&x)==AIOS_OK && x.rights==RS);
    CHECK(aios_resource_acquire(d,q,NULL,R,&f[3])==AIOS_REFUSED);
    CHECK(aios_context_retire(g.authority,c[0])==AIOS_OK && atomic_load(&l.calls)==2);
    CHECK(aios_reference_release(d,NULL,x)==AIOS_OK && aios_resource_retire(d,NULL,q)==AIOS_STALE);
    /* The limit, and slots or references that run out. */
    s.owner=(aios_drone){0};
    CHECK(aios_directory_limit_external(d,size+10)==AIOS_OK && aios_directory_limit_external(NULL,0)==AIOS_INVALID);
    CHECK(aios_resource_adopt(d,&s,&e,&r,NULL)==AIOS_OK);
    aios_resource_spec small={6,11,0,{0},0,R};
    CHECK(aios_resource_adopt(d,&small,&borrowed,&q,NULL)==AIOS_REFUSED && !q.generation && external(&g).refusals==1);
    small.bytes=1;aios_resource many[8];int k=0;
    while(aios_resource_adopt(d,&small,&borrowed,&many[k],NULL)==AIOS_OK)k++;
    CHECK(k==7 && aios_resource_adopt(d,&small,&borrowed,&q,NULL)==AIOS_BUSY);
    CHECK(aios_resource_retire(d,NULL,many[--k])==AIOS_OK);
    aios_reference all[16];
    for(int i=0;i<16;i++)CHECK(aios_resource_acquire(d,r,NULL,R,&all[i])==AIOS_OK);
    aios_directory_stats before=rig_directory(&g);
    CHECK(aios_resource_adopt(d,&small,&borrowed,&q,&x)==AIOS_BUSY && !q.generation && !x.serial);
    CHECK(rig_directory(&g).resources==before.resources && rig_directory(&g).created==before.created &&
          rig_directory(&g).destroyed==before.destroyed && external(&g).bytes==size+6);
    for(int i=0;i<16;i++)CHECK(aios_reference_release(d,NULL,all[i])==AIOS_OK);
    while(k)CHECK(aios_resource_retire(d,NULL,many[--k])==AIOS_OK);
    CHECK(aios_resource_retire(d,NULL,r)==AIOS_OK && atomic_load(&l.calls)==3);
    CHECK(external(&g).bytes==0 && external(&g).adopted==external(&g).released);
    CHECK(munmap(page,size)==0);
    aios_context_config again={CFG.private_bytes};
    for(int i=0;i<3;i++)CHECK(aios_context_admit(g.authority,&again,&c[i])==AIOS_OK);
    rig_shut_base(&g);
}
/* Many threads let go at once: one of them, and only one, is the last. */
typedef struct {rig *g;aios_reference mine;pthread_barrier_t *start;} letting;
static void *let_go(void *argument) {
    letting *t=argument;
    pthread_barrier_wait(t->start);
    MUST(aios_reference_release(t->g->directory,NULL,t->mine)==AIOS_OK);
    return NULL;
}
static void last_one_out(void) {
    rig g;rig_open_base(&g,&CFG);
    static const char text[]="not a copy";
    for(int round=0;round<300;round++) {
        lender l;memset(&l,0,sizeof(l));l.address=text;l.bytes=sizeof(text);
        aios_external e={text,take_back,&l};
        aios_resource_spec s={1,sizeof(text),0,{0},0,R};aios_resource r;
        MUST(aios_resource_adopt(g.directory,&s,&e,&r,NULL)==AIOS_OK);
        pthread_barrier_t start;MUST(!pthread_barrier_init(&start,NULL,5));
        letting t[4];pthread_t id[4];
        for(int i=0;i<4;i++) {
            t[i]=(letting){&g,{0},&start};
            MUST(aios_resource_acquire(g.directory,r,NULL,R,&t[i].mine)==AIOS_OK);
            MUST(!pthread_create(&id[i],NULL,let_go,&t[i]));
        }
        pthread_barrier_wait(&start);
        int rc=aios_resource_retire(g.directory,NULL,r);
        MUST(rc==AIOS_OK || rc==AIOS_BUSY);
        for(int i=0;i<4;i++)MUST(!pthread_join(id[i],NULL));
        MUST(!pthread_barrier_destroy(&start));
        MUST(atomic_load(&l.calls)==1);
    }
    CHECK(external(&g).adopted==300 && external(&g).released==300);
    rig_shut_base(&g);
}
int main(void) {
    lifecycle();rights();exhaustion();protection();contention();
    adoption();last_one_out();
    SUITE_END("resource");
    return 0;
}
