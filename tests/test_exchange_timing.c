/* Cost of messages and publications on this host. Reported, not thresholded.
 * Every figure includes the clock reads around it. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "aios/async.h"
#include "aios/exchange.h"
#include <string.h>

#define N 20000
#define TRIPS 3000
static uint64_t v[N],w[N];
static int order(const void *a,const void *b) {
    uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b;return x<y?-1:x>y;
}
static void report(const char *name,uint64_t *t,size_t n) {
    qsort(t,n,sizeof(t[0]),order);
    printf("TIMING name=%s n=%zu p50_ns=%" PRIu64 " p95_ns=%" PRIu64 " p99_ns=%" PRIu64 "\n",
           name,n,t[n/2],t[n*95/100],t[n*99/100]);
}
#define TIME(into,call) do {uint64_t t_=rig_real_ns();int rc_=(call);(into)=rig_real_ns()-t_;MUST(rc_==AIOS_OK);} while(0)
static rig g;static aios_exchange *x;static aios_port box;
static aios_async *requests;static aios_request waiting;
static _Atomic uint64_t heard;static atomic_uint count;
static int listen(void *user,aios_lane_view *lane) {
    (void)user;(void)lane;
    uint64_t t=rig_real_ns();aios_message m;char b[64];int rc;
    while((rc=aios_channel_receive(x,box,&g.context[0],b,64,&m))==AIOS_OK){atomic_store(&heard,t);atomic_fetch_add(&count,1);}
    return rc==AIOS_REFUSED?AIOS_TASK_DONE:AIOS_TASK_DEFER;
}
static void wake(void *user,aios_port p,uint32_t e){(void)user;(void)p;(void)e;(void)aios_async_resume(requests,waiting);}
static aios_reference make(size_t bytes) {
    aios_resource_spec s;memset(&s,0,sizeof(s));s.bytes=bytes;s.flags=AIOS_RESOURCE_TRANSIENT;s.owner=g.context[0];
    aios_resource r;void *p;aios_reference f;
    MUST(aios_resource_create(g.directory,&s,&r,&p)==AIOS_OK);
    MUST(aios_resource_seal(g.directory,&g.context[0],r,&f)==AIOS_OK);
    return f;
}
int main(void) {
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=1;c.contexts=2;c.pool.queue_capacity=4;c.pool.deferrable_capacity=4;
    c.memory=(aios_memory_config){64*MIB,4096,0};c.directory=(aios_directory_config){1024,1024};
    rig_open(&g,&c);rig_capacity(&g,1);
    aios_exchange_config e={8,0};CHECK(aios_exchange_create(g.directory,&e,&x)==AIOS_OK);
    const aios_drone *a=&g.context[0],*b=&g.context[1];
    aios_channel_config q;memset(&q,0,sizeof(q));q.owner=*a;q.capacity=1024;q.message_bytes=64;
    CHECK(aios_channel_create(x,&q,&box)==AIOS_OK);
    for(int i=0;i<N;i++){uint64_t t=rig_real_ns();v[i]=rig_real_ns()-t;}
    report("clock_read_overhead",v,N);

    char text[64];memset(text,1,sizeof(text));aios_message m;
    aios_message_spec s;memset(&s,0,sizeof(s));s.data=text;s.bytes=64;
    for(int i=0;i<N;) {
        int n=0;
        for(;n<500;n++)TIME(v[i+n],aios_channel_send(x,box,b,&s,NULL));
        for(n=0;n<500;n++)TIME(w[i+n],aios_channel_receive(x,box,a,text,64,&m));
        i+=500;
    }
    report("message_send_64",v,N);report("message_receive_64",w,N);
    uint64_t t0=rig_real_ns();
    for(int i=0;i<N;i++) {
        MUST(aios_channel_send(x,box,b,&s,NULL)==AIOS_OK && aios_channel_receive(x,box,a,text,64,&m)==AIOS_OK);
    }
    uint64_t wall=rig_real_ns()-t0;
    aios_port_info info;CHECK(aios_port_describe(x,box,&info)==AIOS_OK);
    printf("COUNTERS exchange_throughput messages_per_second=%" PRIu64 " threads=1 bytes=64 peak_queued=%u"
           " storage_bytes_per_message=%" PRIu64 "\n",(uint64_t)N*UINT64_C(1000000000)/wall,info.peak_queued,
           info.storage_bytes/info.capacity);

    /* A mebibyte by reference, there and back, against copying it once. */
    aios_reference f=make(MIB);
    const void *data;size_t bytes;CHECK(aios_reference_data(g.directory,f,&data,&bytes)==AIOS_OK && bytes==MIB);
    s.bytes=0;s.data=NULL;s.rights=3;
    for(int i=0;i<N;i++) {
        s.reference=&f;
        TIME(v[i],aios_channel_send(x,box,a,&s,NULL));
        TIME(w[i],aios_channel_receive(x,box,a,NULL,0,&m));
        f=m.reference;
    }
    report("message_send_reference",v,N);report("message_receive_reference",w,N);
    void *copy=malloc(MIB);MUST(copy);
    memset(copy,1,MIB);
    for(int i=0;i<200;i++) {
        uint64_t t=rig_real_ns();memcpy(copy,data,MIB);v[i]=rig_real_ns()-t;
        volatile unsigned char *use=copy;(void)use[i];
    }
    report("memcpy_1mib",v,200);free(copy);

    aios_publication_config p;memset(&p,0,sizeof(p));p.owner=*a;p.retain=2;p.rights=AIOS_RIGHT_READ;
    aios_port news;CHECK(aios_publication_create(x,&p,&news)==AIOS_OK);
    static uint64_t release[N];
    MUST(aios_reference_release(g.directory,a,f)==AIOS_OK);
    for(int i=0;i<N;i++) {
        aios_reference fresh=make(4096),got;uint64_t version;
        TIME(v[i],aios_publication_publish(x,news,a,fresh,&version));
        TIME(w[i],aios_publication_acquire(x,news,b,version-1,&got,NULL));
        TIME(release[i],aios_reference_release(g.directory,b,got));
    }
    report("publication_publish",v,N);report("publication_acquire",w,N);report("publication_release",release,N);
    CHECK(aios_port_destroy(x,a,news)==AIOS_OK && aios_port_destroy(x,a,box)==AIOS_OK);

    /* From sending to the start of the deferred request that the message wakes. */
    aios_async_config ac;memset(&ac,0,sizeof(ac));ac.capacity=1;
    CHECK(aios_async_create(&g.ops,&ac,g.pool,&requests)==AIOS_OK);
    q.capacity=4;q.notify=wake;CHECK(aios_channel_create(x,&q,&box)==AIOS_OK);
    aios_request_spec r;memset(&r,0,sizeof(r));r.context=*a;r.run=listen;r.width=1;r.flags=AIOS_TASK_DEFERRABLE;
    CHECK(aios_async_submit(requests,&r,&waiting)==AIOS_OK);
    memset(&s,0,sizeof(s));
    for(unsigned i=0;i<TRIPS;i++) {
        rig_wait_parked(&g);
        uint64_t t=rig_real_ns();MUST(aios_channel_send(x,box,b,&s,NULL)==AIOS_OK);
        while(atomic_load(&count)<=i){}
        v[i]=atomic_load(&heard)-t;
    }
    report("message_to_parked_request",v,TRIPS);
    CHECK(aios_port_close(x,a,box)==AIOS_OK);
    aios_completion done;CHECK(aios_async_wait(requests,waiting,AIOS_WAIT_FOREVER,&done)==AIOS_OK);
    CHECK(aios_async_close(requests,AIOS_POOL_DRAIN)==AIOS_OK && aios_async_destroy(requests)==AIOS_OK);
    CHECK(aios_port_destroy(x,a,box)==AIOS_OK && aios_exchange_destroy(x)==AIOS_OK);
    rig_finish(&g);rig_shut(&g);
    SUITE_END("exchange_timing");
    return 0;
}
