/* Channels and publications under concurrency: conservation of messages and
   references, order per sender, whole versions only, ports and contexts that
   disappear while others use them, and capacity falling to zero throughout. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "aios/exchange.h"
#include <pthread.h>
#include <string.h>

#define CONTEXTS 24
static rig g;static aios_exchange *x;
static uint32_t roll(uint64_t *s){*s^=*s<<13;*s^=*s>>7;*s^=*s<<17;return (uint32_t)(*s>>32);}
static void open_up(void) {
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=2;c.contexts=CONTEXTS;c.pool.queue_capacity=8;
    c.memory=(aios_memory_config){16*MIB,4096,0};c.directory=(aios_directory_config){1024,4096};
    rig_open(&g,&c);rig_capacity(&g,2);
    aios_exchange_config e={64,0};
    CHECK(aios_exchange_create(g.directory,&e,&x)==AIOS_OK);
}
static void shut(void) {
    aios_exchange_stats s;CHECK(aios_exchange_get_stats(x,&s)==AIOS_OK && !s.ports);
    CHECK(s.messages_accepted==s.messages_delivered+s.messages_discarded+s.messages_expired);
    CHECK(s.versions_published==s.versions_discarded);
    CHECK(aios_exchange_destroy(x)==AIOS_OK);
    rig_finish(&g);rig_shut(&g);
}
static void spawn(pthread_t *t,void *(*f)(void*),uintptr_t n){MUST(pthread_create(t,NULL,f,(void*)n)==0);}
static void join(pthread_t t){MUST(pthread_join(t,NULL)==0);}
static atomic_int stop;
/* Creation is refused while capacity is zero; that is the only reason accepted. */
static int make(const aios_drone *owner,size_t bytes,int value,aios_reference *f) {
    aios_resource_spec s;memset(&s,0,sizeof(s));
    s.bytes=bytes;s.flags=AIOS_RESOURCE_TRANSIENT;s.owner=*owner;
    aios_resource r;void *p;
    int rc=aios_resource_create(g.directory,&s,&r,&p);
    if(rc!=AIOS_OK){MUST(rc==AIOS_REFUSED);return 0;}
    memset(p,value,bytes);
    MUST(aios_resource_seal(g.directory,owner,r,f)==AIOS_OK);
    return 1;
}
static void whole(aios_reference f,int value) {
    const void *p;size_t n;
    MUST(aios_reference_data(g.directory,f,&p,&n)==AIOS_OK);
    const unsigned char *b=p;
    for(size_t i=0;i<n;i+=61)MUST(b[i]==(unsigned char)value);
    MUST(b[n-1]==(unsigned char)value);
}
static void *oscillate(void *u) {
    (void)u;
    uint32_t step=0;
    while(!atomic_load(&stop)){rig_capacity(&g,(uint32_t[]){2,0,1,0}[step++%4]);for(int i=0;i<3;i++)rig_nap();}
    rig_capacity(&g,2);
    return NULL;
}

/* --- 1. many senders, many receivers, one small channel --------------------- */
#define SENDERS 4
#define RECEIVERS 3
#define EACH 20000
typedef struct {uint32_t sender,number;} body;
static aios_port shared;
static atomic_uint_fast64_t received,with_reference,sum;
static atomic_uint full;
static void *sender(void *u) {
    uint32_t me=(uint32_t)(uintptr_t)u;
    uint64_t seed=me+11;
    for(uint32_t i=0;i<EACH;i++) {
        body b={me,i};
        aios_message_spec m;memset(&m,0,sizeof(m));
        m.data=&b;m.bytes=sizeof(b);m.tag=((uint64_t)me<<32)|i;
        aios_reference f;
        if(roll(&seed)%16==0 && make(&g.context[me],64+roll(&seed)%4000,(int)(i&255),&f)){m.reference=&f;m.rights=AIOS_RIGHT_READ;}
        int rc;
        while((rc=aios_channel_send(x,shared,&g.context[me],&m,NULL))==AIOS_BUSY){atomic_fetch_add(&full,1);rig_nap();}
        MUST(rc==AIOS_OK);
        atomic_fetch_add(&sum,m.tag);
    }
    return NULL;
}
static void *receiver(void *u) {
    const aios_drone *me=&g.context[8+(uintptr_t)u];
    int64_t last[SENDERS];for(int i=0;i<SENDERS;i++)last[i]=-1;
    uint64_t sequence=0;
    for(;;) {
        body b;aios_message m;
        int rc=aios_channel_receive(x,shared,me,&b,sizeof(b),&m);
        if(rc==AIOS_BUSY){rig_nap();continue;}
        if(rc==AIOS_REFUSED)return NULL;
        MUST(rc==AIOS_OK && m.bytes==sizeof(b) && m.tag==(((uint64_t)b.sender<<32)|b.number));
        /* One receiver sees the channel's order, and so each sender's. */
        MUST(m.sequence>sequence && (int64_t)b.number>last[b.sender]);
        sequence=m.sequence;last[b.sender]=b.number;
        if(m.reference.serial) {
            whole(m.reference,(int)(b.number&255));
            MUST(aios_reference_release(g.directory,me,m.reference)==AIOS_OK);
            atomic_fetch_add(&with_reference,1);
        }
        atomic_fetch_sub(&sum,m.tag);atomic_fetch_add(&received,1);
    }
}
static void many_to_many(void) {
    open_up();
    aios_channel_config c;memset(&c,0,sizeof(c));c.capacity=32;c.message_bytes=sizeof(body);
    CHECK(aios_channel_create(x,&c,&shared)==AIOS_OK);
    pthread_t s[SENDERS],r[RECEIVERS],o;
    atomic_store(&stop,0);spawn(&o,oscillate,0);
    for(uintptr_t i=0;i<RECEIVERS;i++)spawn(&r[i],receiver,i);
    for(uintptr_t i=0;i<SENDERS;i++)spawn(&s[i],sender,i);
    for(int i=0;i<SENDERS;i++)join(s[i]);
    CHECK(aios_port_close(x,NULL,shared)==AIOS_OK);
    for(int i=0;i<RECEIVERS;i++)join(r[i]);
    atomic_store(&stop,1);join(o);
    aios_port_info p;CHECK(aios_port_describe(x,shared,&p)==AIOS_OK);
    CHECK(received==SENDERS*EACH && !sum && p.accepted==received && p.delivered==received && !p.queued);
    CHECK(p.peak_queued<=32 && p.refused==full && with_reference>0);
    aios_directory_stats d=rig_directory(&g);CHECK(!d.references && !d.resources);
    printf("COUNTERS exchange_channel accepted=%" PRIu64 " delivered=%" PRIu64 " by_reference=%" PRIu64
           " refused_full=%" PRIu64 " peak_queued=%u\n",p.accepted,p.delivered,(uint64_t)with_reference,p.refused,p.peak_queued);
    CHECK(aios_port_destroy(x,NULL,shared)==AIOS_OK);
    shut();
}

/* --- 2. a publication replaced under its readers ----------------------------- */
#define VERSIONS 6000
static atomic_uint_fast64_t reads,skipped;
static void *publisher(void *u) {
    (void)u;
    for(uint32_t i=1;i<=VERSIONS;) {
        aios_reference f;uint64_t v;
        if(!make(&g.context[0],4096,(int)(i&255),&f)){rig_nap();continue;}
        MUST(aios_publication_publish(x,shared,&g.context[0],f,&v)==AIOS_OK && v==i);
        i++;
    }
    MUST(aios_port_close(x,&g.context[0],shared)==AIOS_OK);
    return NULL;
}
static void *reader(void *u) {
    const aios_drone *me=&g.context[1+(uintptr_t)u];
    uint64_t seed=(uint64_t)(uintptr_t)u+5,seen=0;
    aios_reference kept[4];uint64_t version[4]={0};
    for(;;) {
        aios_reference f;uint64_t v;
        int rc=aios_publication_acquire(x,shared,me,seen,&f,&v);
        if(rc==AIOS_REFUSED)break;
        if(rc==AIOS_BUSY){rig_nap();continue;}
        MUST(rc==AIOS_OK && v>seen);
        atomic_fetch_add(&skipped,v-seen-1);seen=v;atomic_fetch_add(&reads,1);
        /* Holds some versions long after they were replaced. */
        uint32_t k=roll(&seed)%4;
        if(version[k]) {
            whole(kept[k],(int)(version[k]&255));
            MUST(aios_reference_release(g.directory,me,kept[k])==AIOS_OK);
        }
        kept[k]=f;version[k]=v;whole(f,(int)(v&255));
    }
    MUST(seen==VERSIONS);                          /* the last one reaches everybody */
    for(int k=0;k<4;k++)if(version[k]) {
        whole(kept[k],(int)(version[k]&255));
        MUST(aios_reference_release(g.directory,me,kept[k])==AIOS_OK);
    }
    return NULL;
}
static void replaced(void) {
    open_up();
    aios_publication_config c;memset(&c,0,sizeof(c));
    c.owner=g.context[0];c.retain=2;c.rights=AIOS_RIGHT_READ;
    CHECK(aios_publication_create(x,&c,&shared)==AIOS_OK);
    pthread_t p,r[4],o;
    atomic_store(&stop,0);spawn(&o,oscillate,0);
    for(uintptr_t i=0;i<4;i++)spawn(&r[i],reader,i);
    spawn(&p,publisher,0);
    join(p);for(int i=0;i<4;i++)join(r[i]);
    atomic_store(&stop,1);join(o);
    aios_directory_stats d=rig_directory(&g);
    CHECK(d.resources==2 && d.references==2 && d.created==VERSIONS);
    CHECK(d.peak_resources<=2+1+1+4*4);            /* retained, building, replaced, kept */
    aios_exchange_stats s;CHECK(aios_exchange_get_stats(x,&s)==AIOS_OK);
    CHECK(s.versions_published==VERSIONS && s.versions_read==reads && reads+skipped==4*VERSIONS);
    printf("COUNTERS exchange_publication versions=%d reads=%" PRIu64 " skipped=%" PRIu64 " peak_resources=%u\n",
           VERSIONS,(uint64_t)reads,(uint64_t)skipped,d.peak_resources);
    CHECK(aios_port_destroy(x,&g.context[0],shared)==AIOS_OK);
    CHECK(rig_directory(&g).resources==0);
    shut();
}

/* --- 3. ports and their owners come and go under fire ------------------------ */
#define OWNERS 4
static pthread_mutex_t board=PTHREAD_MUTEX_INITIALIZER;
static aios_port posted[OWNERS*2];
static atomic_uint gone_answers,retired;
static void attention(void *user,aios_port p,uint32_t events) {
    /* Uses the port it is told about: that must stay safe to the end. */
    (void)user;(void)events;aios_port_info i;
    int rc=aios_port_describe(x,p,&i);
    MUST(rc==AIOS_OK || rc==AIOS_BUSY);
}
static void post(uint32_t k,aios_port p) {
    MUST(pthread_mutex_lock(&board)==0);posted[k]=p;MUST(pthread_mutex_unlock(&board)==0);
}
static void *owner(void *u) {
    uint32_t me=(uint32_t)(uintptr_t)u;
    uint64_t seed=me*31+7;
    aios_drone self=g.context[me];
    for(int round=0;round<400;round++) {
        aios_channel_config c;memset(&c,0,sizeof(c));
        c.owner=self;c.capacity=8;c.message_bytes=8;c.notify=attention;
        aios_publication_config q;memset(&q,0,sizeof(q));
        q.owner=self;q.retain=1+roll(&seed)%3;q.rights=AIOS_RIGHT_READ|AIOS_RIGHT_SHARE;q.notify=attention;
        aios_port box,news;
        while(aios_channel_create(x,&c,&box)!=AIOS_OK)rig_nap();
        while(aios_publication_create(x,&q,&news)!=AIOS_OK)rig_nap();
        post(me*2,box);post(me*2+1,news);
        for(uint32_t k=roll(&seed)%6;k>0;k--) {
            aios_reference f;
            if(!make(&self,256,9,&f))continue;
            MUST(aios_publication_publish(x,news,&self,f,NULL)==AIOS_OK);
            char b[8];aios_message m;
            if(aios_channel_receive(x,box,&self,b,8,&m)==AIOS_OK && m.reference.serial) {
                whole(m.reference,8);
                MUST(aios_reference_release(g.directory,&self,m.reference)==AIOS_OK);
            }
        }
        uint32_t end=roll(&seed)%3;
        if(end==0) {
            int rc;
            MUST(aios_port_close(x,&self,box)==AIOS_OK);
            while((rc=aios_port_destroy(x,&self,box))==AIOS_BUSY)rig_nap();
            MUST(rc==AIOS_OK);
            while((rc=aios_port_destroy(x,&self,news))==AIOS_BUSY)rig_nap();
            MUST(rc==AIOS_OK);
        } else {
            /* The whole context at once, with messages and versions inside. */
            int rc;
            while((rc=aios_context_retire(g.authority,self))==AIOS_BUSY)rig_nap();
            MUST(rc==AIOS_OK);atomic_fetch_add(&retired,1);
            while(aios_context_admit(g.authority,&(aios_context_config){0},&self)!=AIOS_OK)rig_nap();
        }
    }
    g.context[me]=self;
    return NULL;
}
static void *visitor(void *u) {
    const aios_drone *me=&g.context[OWNERS+(uintptr_t)u];
    uint64_t seed=(uint64_t)(uintptr_t)u*17+3;
    while(!atomic_load(&stop)) {
        uint32_t k=roll(&seed)%(OWNERS*2);
        MUST(pthread_mutex_lock(&board)==0);aios_port p=posted[k];MUST(pthread_mutex_unlock(&board)==0);
        if(!p.generation)continue;
        int rc;
        if(k%2) {
            aios_reference f;uint64_t v;
            rc=aios_publication_acquire(x,p,me,0,&f,&v);
            if(rc==AIOS_OK){whole(f,9);MUST(aios_reference_release(g.directory,me,f)==AIOS_OK);}
        } else {
            aios_message_spec m;memset(&m,0,sizeof(m));m.data="visit";m.bytes=6;
            aios_reference f;int carrying=roll(&seed)%4==0 && make(me,512,8,&f);
            if(carrying){m.reference=&f;m.rights=AIOS_RIGHT_READ;}
            rc=aios_channel_send(x,p,me,&m,NULL);
            /* Refused: it is still ours to release. */
            if(carrying && rc!=AIOS_OK)MUST(aios_reference_release(g.directory,me,f)==AIOS_OK);
        }
        MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_REFUSED || rc==AIOS_STALE);
        if(rc==AIOS_STALE)atomic_fetch_add(&gone_answers,1);
    }
    return NULL;
}
static void churn(void) {
    open_up();
    pthread_t w[OWNERS],v[3],o;
    atomic_store(&stop,0);memset(posted,0,sizeof(posted));
    spawn(&o,oscillate,0);
    for(uintptr_t i=0;i<3;i++)spawn(&v[i],visitor,i);
    for(uintptr_t i=0;i<OWNERS;i++)spawn(&w[i],owner,i);
    for(int i=0;i<OWNERS;i++)join(w[i]);
    atomic_store(&stop,1);
    for(int i=0;i<3;i++)join(v[i]);
    join(o);
    /* Every port of a retired context went with it; nothing is orphaned. */
    aios_exchange_stats s;CHECK(aios_exchange_get_stats(x,&s)==AIOS_OK);
    CHECK(s.ports_created==OWNERS*400*2 && s.peak_ports<=OWNERS*2 && !s.ports);
    CHECK(!rig_directory(&g).resources && !rig_directory(&g).references);
    CHECK(rig_class(&g,AIOS_MEMORY_COMMUNICATION).committed==0 && retired>0);
    printf("COUNTERS exchange_churn ports=%" PRIu64 " retired=%u stale_answers=%u accepted=%" PRIu64
           " delivered=%" PRIu64 " discarded=%" PRIu64 " versions=%" PRIu64 "\n",s.ports_created,(unsigned)retired,
           (unsigned)gone_answers,s.messages_accepted,s.messages_delivered,s.messages_discarded,s.versions_published);
    shut();
}
int main(void) {
    many_to_many();
    replaced();
    churn();
    for(int i=0;i<30;i++) {                        /* recreated from scratch, again and again */
        rig_config c;memset(&c,0,sizeof(c));
        c.lanes=1;c.contexts=1;c.pool.queue_capacity=1;
        c.memory=(aios_memory_config){MIB,64,0};c.directory=(aios_directory_config){4,4};
        rig_open(&g,&c);rig_capacity(&g,1);
        aios_exchange_config e={2,0};MUST(aios_exchange_create(g.directory,&e,&x)==AIOS_OK);
        aios_channel_config q;memset(&q,0,sizeof(q));q.owner=g.context[0];q.capacity=4;aios_port p;
        MUST(aios_channel_create(x,&q,&p)==AIOS_OK);
        aios_message_spec m;memset(&m,0,sizeof(m));MUST(aios_channel_send(x,p,NULL,&m,NULL)==AIOS_OK);
        MUST(aios_context_retire(g.authority,g.context[0])==AIOS_OK);g.contexts=0;
        MUST(aios_exchange_destroy(x)==AIOS_OK);
        rig_finish(&g);rig_shut(&g);
    }
    SUITE_END("exchange_stress");
    return 0;
}
