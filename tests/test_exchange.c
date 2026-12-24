/* Channels, publications and the directory's transfer calls, one behaviour at a
   time, with every reference accounted for at the end. */
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "aios/async.h"
#include "aios/exchange.h"
#include <string.h>

static rig g;static aios_exchange *x;
static void open_with(uint32_t ports,uint32_t contexts) {
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=contexts<2?1:2;c.contexts=contexts;c.pool.queue_capacity=32;c.pool.deferrable_capacity=8;
    c.memory=(aios_memory_config){4*MIB,1024,0};c.directory=(aios_directory_config){64,256};
    rig_open(&g,&c);rig_capacity(&g,c.lanes);
    aios_exchange_config e={ports,0};x=NULL;
    CHECK(aios_exchange_create(g.directory,&e,&x)==AIOS_OK && x);
}
static aios_exchange_stats stats(void) {
    aios_exchange_stats s;MUST(aios_exchange_get_stats(x,&s)==AIOS_OK);
    MUST(s.messages_accepted==s.messages_delivered+s.messages_discarded+s.messages_expired+s.messages_queued);
    MUST(s.versions_published==s.versions_discarded+s.versions_retained);
    MUST(s.ports_created==s.ports_destroyed+s.ports);
    MUST(rig_class(&g,AIOS_MEMORY_COMMUNICATION).committed>=s.storage_bytes);
    return s;
}
static void shut(void) {
    aios_exchange_stats s=stats();
    CHECK(!s.ports && !s.messages_queued && !s.versions_retained && !s.storage_bytes);
    CHECK(rig_class(&g,AIOS_MEMORY_COMMUNICATION).committed==0);
    CHECK(aios_directory_destroy(g.directory)==AIOS_BUSY && aios_exchange_destroy(x)==AIOS_OK);
    rig_finish(&g);rig_shut(&g);
}
static aios_port channel(const aios_drone *owner,uint32_t capacity,uint32_t bytes) {
    aios_channel_config c;memset(&c,0,sizeof(c));
    if(owner)c.owner=*owner;
    c.capacity=capacity;c.message_bytes=bytes;
    aios_port p;CHECK(aios_channel_create(x,&c,&p)==AIOS_OK && p.generation);
    return p;
}
static int send_text(aios_port p,const aios_drone *from,const char *text) {
    aios_message_spec m;memset(&m,0,sizeof(m));
    m.data=text;m.bytes=strlen(text)+1;
    return aios_channel_send(x,p,from,&m,NULL);
}
/* A sealed resource whose bytes all equal value, and its first reference. */
static aios_reference make(const aios_drone *owner,size_t bytes,int value,uint32_t flags,aios_resource *out) {
    aios_resource_spec s;memset(&s,0,sizeof(s));
    s.type=77;s.bytes=bytes;s.flags=flags;if(owner)s.owner=*owner;
    aios_resource r;void *p;aios_reference f;
    CHECK(aios_resource_create(g.directory,&s,&r,&p)==AIOS_OK);
    memset(p,value,bytes);
    CHECK(aios_resource_seal(g.directory,owner,r,&f)==AIOS_OK);
    if(out)*out=r;
    return f;
}
static int value_of(aios_reference f) {
    const void *p;size_t n;
    CHECK(aios_reference_data(g.directory,f,&p,&n)==AIOS_OK && n);
    const unsigned char *b=p;
    CHECK(b[0]==b[n-1]);
    return b[0];
}

static void test_arguments(void) {
    open_with(3,2);
    aios_exchange *y=(aios_exchange*)1;
    aios_exchange_config e={3,0};
    CHECK(aios_exchange_create(g.directory,&e,&y)==AIOS_BUSY && !y);          /* one only */
    e.ports=0;CHECK(aios_exchange_create(g.directory,&e,&y)==AIOS_INVALID);
    e.ports=65537;CHECK(aios_exchange_create(g.directory,&e,&y)==AIOS_INVALID);
    e=(aios_exchange_config){3,1};CHECK(aios_exchange_create(g.directory,&e,&y)==AIOS_INVALID);
    CHECK(aios_exchange_create(NULL,&e,&y)==AIOS_INVALID && aios_exchange_create(g.directory,&e,NULL)==AIOS_INVALID);
    aios_port p;aios_channel_config c;memset(&c,0,sizeof(c));
    CHECK(aios_channel_create(x,&c,&p)==AIOS_INVALID);                         /* no capacity */
    c.capacity=4;c.message_bytes=AIOS_MESSAGE_INLINE_MAX+1;CHECK(aios_channel_create(x,&c,&p)==AIOS_INVALID);
    c.message_bytes=16;c.capacity=65537;CHECK(aios_channel_create(x,&c,&p)==AIOS_INVALID);
    c.capacity=65536;CHECK(aios_channel_create(x,&c,&p)==AIOS_REFUSED && !p.generation);  /* no room */
    c.capacity=4;c.owner=g.context[0];c.owner.generation++;
    CHECK(aios_channel_create(x,&c,&p)==AIOS_FOREIGN);
    CHECK(rig_class(&g,AIOS_MEMORY_COMMUNICATION).committed==0);               /* all undone */
    aios_publication_config q;memset(&q,0,sizeof(q));q.rights=AIOS_RIGHT_READ;
    CHECK(aios_publication_create(x,&q,&p)==AIOS_INVALID);
    q.retain=9;CHECK(aios_publication_create(x,&q,&p)==AIOS_INVALID);
    q.retain=1;q.rights=AIOS_RIGHT_SHARE;CHECK(aios_publication_create(x,&q,&p)==AIOS_INVALID);
    /* Every port taken. */
    aios_port a=channel(NULL,4,16),b=channel(&g.context[0],4,16);
    q.rights=AIOS_RIGHT_READ;CHECK(aios_publication_create(x,&q,&p)==AIOS_OK);
    c.owner=g.context[0];aios_port none;CHECK(aios_channel_create(x,&c,&none)==AIOS_BUSY);
    /* Handles of the wrong kind, or never issued. */
    aios_message_spec m;memset(&m,0,sizeof(m));aios_message r;char buffer[16];
    aios_reference f;memset(&f,0,sizeof(f));
    CHECK(aios_channel_send(x,p,NULL,&m,NULL)==AIOS_FOREIGN);
    CHECK(aios_channel_receive(x,p,NULL,buffer,16,&r)==AIOS_FOREIGN);
    CHECK(aios_publication_publish(x,a,NULL,f,NULL)==AIOS_FOREIGN);
    CHECK(aios_publication_acquire(x,a,NULL,0,&f,NULL)==AIOS_FOREIGN);
    CHECK(aios_publication_acquire_version(x,p,NULL,0,&f)==AIOS_INVALID);
    aios_port odd=a;odd.exchange_id++;CHECK(aios_channel_send(x,odd,NULL,&m,NULL)==AIOS_FOREIGN);
    odd=a;odd.generation++;CHECK(aios_channel_send(x,odd,NULL,&m,NULL)==AIOS_FOREIGN);
    odd=a;odd.slot=3;CHECK(aios_channel_send(x,odd,NULL,&m,NULL)==AIOS_FOREIGN);
    m.bytes=1;CHECK(aios_channel_send(x,a,NULL,&m,NULL)==AIOS_INVALID);        /* no data */
    m.data=buffer;memset(buffer,0,16);m.bytes=17;CHECK(aios_channel_send(x,a,NULL,&m,NULL)==AIOS_INVALID);
    m.bytes=0;m.reserved=1;CHECK(aios_channel_send(x,a,NULL,&m,NULL)==AIOS_INVALID);
    m.reserved=0;aios_drone ghost=g.context[0];ghost.generation++;
    CHECK(aios_channel_send(x,a,&ghost,&m,NULL)==AIOS_FOREIGN);
    CHECK(aios_channel_receive(x,a,&ghost,buffer,16,&r)==AIOS_FOREIGN);
    CHECK(aios_exchange_destroy(x)==AIOS_BUSY);
    /* Only the owner, or the application for it, may end a port. */
    CHECK(aios_port_destroy(x,&g.context[1],b)==AIOS_FOREIGN && aios_port_close(x,&g.context[0],a)==AIOS_FOREIGN);
    CHECK(aios_port_destroy(x,&g.context[0],b)==AIOS_OK && aios_port_destroy(x,NULL,b)==AIOS_STALE);
    CHECK(aios_port_destroy(x,NULL,a)==AIOS_OK && aios_port_destroy(x,NULL,p)==AIOS_OK);
    aios_exchange_stats s=stats();
    CHECK(s.messages_accepted==0 && s.ports_created==3 && s.peak_ports==3);
    shut();
}

static void test_channel(void) {
    open_with(4,3);
    aios_drone *c=g.context;
    aios_port box=channel(&c[0],3,32);
    char buffer[32];aios_message m;
    CHECK(aios_channel_receive(x,box,&c[0],buffer,32,&m)==AIOS_BUSY);
    CHECK(send_text(box,&c[1],"one")==AIOS_OK && send_text(box,&c[2],"two")==AIOS_OK && send_text(box,NULL,"three")==AIOS_OK);
    /* Full: refused, nothing overwritten. */
    CHECK(send_text(box,&c[1],"four")==AIOS_BUSY && stats().messages_refused==1);
    CHECK(aios_channel_receive(x,box,&c[1],buffer,32,&m)==AIOS_FOREIGN);       /* not its box */
    CHECK(aios_channel_receive(x,box,&c[0],buffer,3,&m)==AIOS_OVERFLOW && m.bytes==4);
    CHECK(aios_channel_receive(x,box,&c[0],buffer,32,&m)==AIOS_OK);
    CHECK(!strcmp(buffer,"one") && m.sequence==1 && m.sender.slot==c[1].slot && !m.reference.serial);
    CHECK(send_text(box,&c[1],"four")==AIOS_OK);                               /* around the end */
    const char *expect[]={"two","three","four"};
    for(int i=0;i<3;i++) {
        CHECK(aios_channel_receive(x,box,&c[0],buffer,32,&m)==AIOS_OK && !strcmp(buffer,expect[i]));
        CHECK(m.sequence==(uint64_t)i+2 && (i!=1 || !m.sender.generation));
    }
    /* Everything but creation works at zero entitlement, and nothing is lost. */
    CHECK(send_text(box,&c[1],"kept")==AIOS_OK);
    CHECK(rig_capacity(&g,0).drain);
    CHECK(send_text(box,&c[2],"sent at zero")==AIOS_OK);
    aios_channel_config cfg;memset(&cfg,0,sizeof(cfg));cfg.capacity=1;aios_port no;
    CHECK(aios_channel_create(x,&cfg,&no)==AIOS_REFUSED);
    CHECK(aios_channel_receive(x,box,&c[0],buffer,32,&m)==AIOS_OK && !strcmp(buffer,"kept"));
    rig_capacity(&g,2);
    /* Closed: no more in, the rest still out, then a different answer than empty. */
    CHECK(aios_port_close(x,&c[0],box)==AIOS_OK && aios_port_close(x,&c[0],box)==AIOS_OK);
    CHECK(send_text(box,&c[1],"late")==AIOS_REFUSED);
    CHECK(aios_channel_receive(x,box,&c[0],buffer,32,&m)==AIOS_OK && !strcmp(buffer,"sent at zero"));
    CHECK(aios_channel_receive(x,box,&c[0],buffer,32,&m)==AIOS_REFUSED);
    CHECK(aios_port_destroy(x,&c[0],box)==AIOS_OK && send_text(box,&c[1],"later")==AIOS_STALE);
    /* A channel of the application serves any context. */
    aios_port work=channel(NULL,8,0);
    aios_message_spec tagged;memset(&tagged,0,sizeof(tagged));
    for(uint64_t i=0;i<3;i++){tagged.tag=100+i;CHECK(aios_channel_send(x,work,&c[0],&tagged,NULL)==AIOS_OK);}
    for(uint64_t i=0;i<3;i++)
        CHECK(aios_channel_receive(x,work,&c[i],NULL,0,&m)==AIOS_OK && m.tag==100+i && !m.bytes);
    aios_port_info info;
    CHECK(aios_port_describe(x,work,&info)==AIOS_OK && info.kind==AIOS_PORT_CHANNEL && info.latest==3);
    CHECK(info.peak_queued==3 && info.queued==0 && info.capacity==8 && !info.closed && info.storage_bytes>0);
    CHECK(aios_port_destroy(x,NULL,work)==AIOS_OK);
    shut();
}

/* Messages past their time are dropped, never delivered, and free their place. */
static void test_expiry(void) {
    open_with(1,1);
    aios_port box=channel(NULL,2,8);
    aios_message_spec m;memset(&m,0,sizeof(m));aios_message r;char b[8];
    uint64_t now=atomic_load(&rig_clock);
    aios_reference f=make(NULL,256,1,AIOS_RESOURCE_TRANSIENT,NULL);
    m.expires_ns=now+10;m.reference=&f;m.rights=AIOS_RIGHT_READ;
    CHECK(aios_channel_send(x,box,NULL,&m,NULL)==AIOS_OK);
    m.reference=NULL;m.expires_ns=0;m.tag=5;
    CHECK(aios_channel_send(x,box,NULL,&m,NULL)==AIOS_OK && aios_channel_send(x,box,NULL,&m,NULL)==AIOS_BUSY);
    CHECK(rig_directory(&g).resources==1);
    atomic_fetch_add(&rig_clock,11);
    CHECK(aios_channel_send(x,box,NULL,&m,NULL)==AIOS_OK);                    /* in its place */
    CHECK(rig_directory(&g).resources==0 && stats().messages_expired==1);
    CHECK(aios_channel_receive(x,box,NULL,b,8,&r)==AIOS_OK && r.tag==5 && r.sequence==2);
    m.expires_ns=atomic_load(&rig_clock)+1;CHECK(aios_channel_send(x,box,NULL,&m,NULL)==AIOS_OK);
    CHECK(aios_channel_receive(x,box,NULL,b,8,&r)==AIOS_OK);
    atomic_fetch_add(&rig_clock,5);
    CHECK(aios_channel_receive(x,box,NULL,b,8,&r)==AIOS_BUSY && stats().messages_expired==2);
    CHECK(aios_port_destroy(x,NULL,box)==AIOS_OK);
    shut();
}

/* Large data by reference: held by exactly one side at any time. */
static void test_references(void) {
    open_with(2,3);
    aios_drone *c=g.context;
    aios_port box=channel(&c[1],2,8);
    aios_resource id;
    aios_reference f=make(&c[0],100000,42,AIOS_RESOURCE_TRANSIENT,&id),old=f,other;
    aios_message_spec m;memset(&m,0,sizeof(m));m.reference=&f;m.rights=AIOS_RIGHT_READ;m.tag=9;
    CHECK(aios_channel_send(x,box,&c[2],&m,NULL)==AIOS_FOREIGN);              /* not the holder */
    CHECK(aios_reference_pin(g.directory,f)==AIOS_OK);
    CHECK(aios_channel_send(x,box,&c[0],&m,NULL)==AIOS_BUSY);
    CHECK(aios_reference_unpin(g.directory,f)==AIOS_OK);
    m.rights=0;CHECK(aios_channel_send(x,box,&c[0],&m,NULL)==AIOS_INVALID);
    m.rights=AIOS_RIGHT_READ;
    CHECK(value_of(f)==42 && !stats().messages_accepted);                      /* still the sender's */
    CHECK(aios_channel_send(x,box,&c[0],&m,NULL)==AIOS_OK);
    CHECK(aios_reference_release(g.directory,&c[0],old)==AIOS_STALE);          /* gone from the sender */
    CHECK(aios_channel_send(x,box,&c[0],&m,NULL)==AIOS_STALE);
    aios_message r;char b[8];
    CHECK(aios_channel_receive(x,box,&c[1],b,8,&r)==AIOS_OK && r.reference.serial && r.tag==9);
    CHECK(r.reference.rights==AIOS_RIGHT_READ && value_of(r.reference)==42);
    aios_resource which;aios_resource_info info;
    CHECK(aios_reference_describe(g.directory,r.reference,&which,&info)==AIOS_OK);
    CHECK(info.type==77 && info.bytes==100000 && which.slot==id.slot && info.references==1);
    /* Without the right to pass it on it stays where it is. */
    m.reference=&r.reference;
    CHECK(aios_channel_send(x,box,&c[1],&m,NULL)==AIOS_REFUSED);
    CHECK(aios_reference_transfer(g.directory,&c[1],r.reference,&c[2],AIOS_RIGHT_READ,&other)==AIOS_REFUSED);
    CHECK(aios_reference_release(g.directory,&c[1],r.reference)==AIOS_OK && !rig_directory(&g).resources);
    /* A direct transfer, and a refused one that changes nothing. */
    f=make(&c[0],64,7,0,&id);
    aios_drone ghost=c[2];ghost.generation++;
    CHECK(aios_reference_transfer(g.directory,&c[0],f,&ghost,AIOS_RIGHT_READ,&other)==AIOS_FOREIGN && value_of(f)==7);
    CHECK(aios_reference_transfer(g.directory,&c[0],f,&c[2],3,&other)==AIOS_OK && other.rights==3);
    CHECK(aios_reference_data(g.directory,f,&(const void*){NULL},&(size_t){0})==AIOS_STALE);
    /* The resource itself changes owner: the old one may retire, data and all. */
    CHECK(aios_resource_transfer(g.directory,&c[1],id,&c[1])==AIOS_FOREIGN);
    CHECK(aios_resource_transfer(g.directory,&c[0],id,&ghost)==AIOS_FOREIGN);
    CHECK(aios_resource_transfer(g.directory,&c[0],id,&c[1])==AIOS_OK);
    CHECK(aios_resource_retire(g.directory,&c[0],id)==AIOS_FOREIGN);
    CHECK(aios_context_retire(g.authority,c[0])==AIOS_OK && value_of(other)==7);
    CHECK(aios_resource_retire(g.directory,&c[1],id)==AIOS_BUSY);
    CHECK(aios_resource_transfer(g.directory,&c[1],id,NULL)==AIOS_REFUSED);
    CHECK(aios_reference_release(g.directory,&c[2],other)==AIOS_OK && !rig_directory(&g).resources);
    /* Undelivered references go with the port. */
    for(int i=0;i<2;i++) {
        f=make(&c[2],64,i,AIOS_RESOURCE_TRANSIENT,NULL);m.reference=&f;
        CHECK(aios_channel_send(x,box,&c[2],&m,NULL)==AIOS_OK);
    }
    CHECK(rig_directory(&g).resources==2 && aios_port_destroy(x,&c[1],box)==AIOS_OK);
    CHECK(!rig_directory(&g).resources && stats().messages_discarded==2);
    g.context[0]=g.context[2];g.contexts=2;
    shut();
}

static void test_publication(void) {
    open_with(2,3);
    aios_drone *c=g.context;
    aios_publication_config q;memset(&q,0,sizeof(q));
    q.owner=c[0];q.retain=2;q.rights=AIOS_RIGHT_READ;
    aios_port p;CHECK(aios_publication_create(x,&q,&p)==AIOS_OK);
    aios_reference r1,r2,f;uint64_t v;
    CHECK(aios_publication_acquire(x,p,&c[1],0,&r1,&v)==AIOS_BUSY && !v);     /* nothing yet */
    f=make(&c[0],5000,1,AIOS_RESOURCE_TRANSIENT,NULL);
    CHECK(aios_publication_publish(x,p,&c[1],f,&v)==AIOS_FOREIGN);
    CHECK(aios_publication_publish(x,p,&c[0],f,&v)==AIOS_OK && v==1);
    CHECK(aios_publication_publish(x,p,&c[0],f,&v)==AIOS_STALE && !v);        /* published once */
    CHECK(aios_publication_acquire(x,p,&c[1],0,&r1,&v)==AIOS_OK && v==1 && value_of(r1)==1);
    CHECK(aios_publication_acquire(x,p,&c[1],1,&r2,&v)==AIOS_BUSY);           /* nothing newer */
    for(int i=2;i<=4;i++) {
        f=make(&c[0],5000,i,AIOS_RESOURCE_TRANSIENT,NULL);
        CHECK(aios_publication_publish(x,p,&c[0],f,&v)==AIOS_OK && v==(uint64_t)i);
    }
    /* Version 1 is no longer retained, but its reader still has it, unchanged; 2 is
       gone altogether. */
    CHECK(value_of(r1)==1 && rig_directory(&g).resources==3);
    CHECK(aios_publication_acquire_version(x,p,&c[2],1,&r2)==AIOS_STALE);
    CHECK(aios_publication_acquire_version(x,p,&c[2],2,&r2)==AIOS_STALE);
    CHECK(aios_publication_acquire_version(x,p,&c[2],3,&r2)==AIOS_OK && value_of(r2)==3);
    CHECK(aios_reference_release(g.directory,&c[2],r2)==AIOS_OK);
    CHECK(aios_publication_acquire_version(x,p,&c[2],5,&r2)==AIOS_BUSY);
    CHECK(aios_publication_acquire(x,p,&c[2],1,&r2,&v)==AIOS_OK && v==4 && value_of(r2)==4);
    CHECK(aios_reference_release(g.directory,&c[1],r1)==AIOS_OK && rig_directory(&g).resources==2);
    /* Readers may read, not pass on, when the publication says so. */
    CHECK(aios_reference_share(g.directory,&c[2],r2,&c[1],AIOS_RIGHT_READ,&r1)==AIOS_REFUSED);
    /* At zero: what exists can still be published and read. */
    f=make(&c[0],64,5,AIOS_RESOURCE_TRANSIENT,NULL);
    CHECK(rig_capacity(&g,0).drain);
    CHECK(aios_publication_publish(x,p,&c[0],f,&v)==AIOS_OK && v==5);
    CHECK(aios_publication_acquire(x,p,&c[1],4,&r1,&v)==AIOS_OK && value_of(r1)==5);
    rig_capacity(&g,2);
    CHECK(aios_port_close(x,&c[0],p)==AIOS_OK);
    f=make(&c[0],64,6,AIOS_RESOURCE_TRANSIENT,NULL);
    CHECK(aios_publication_publish(x,p,&c[0],f,&v)==AIOS_REFUSED);
    CHECK(aios_reference_release(g.directory,&c[0],f)==AIOS_OK);              /* still its own */
    CHECK(aios_publication_acquire(x,p,&c[1],5,&f,&v)==AIOS_REFUSED);         /* never newer */
    CHECK(aios_publication_acquire_version(x,p,&c[1],6,&f)==AIOS_REFUSED);
    aios_port_info info;CHECK(aios_port_describe(x,p,&info)==AIOS_OK);
    CHECK(info.kind==AIOS_PORT_PUBLICATION && info.latest==5 && info.queued==2 && info.discarded==3 && info.closed);
    CHECK(aios_port_destroy(x,&c[0],p)==AIOS_OK);
    CHECK(value_of(r1)==5 && value_of(r2)==4 && rig_directory(&g).resources==2);
    CHECK(aios_reference_release(g.directory,&c[1],r1)==AIOS_OK && aios_reference_release(g.directory,&c[2],r2)==AIOS_OK);
    aios_exchange_stats s=stats();
    CHECK(s.versions_published==5 && s.versions_read==4 && s.versions_discarded==5);
    shut();
}

/* Retiring a context takes its ports with it; what it sent stays. */
static void test_retirement(void) {
    open_with(8,3);
    aios_drone *c=g.context;
    aios_port mine=channel(&c[0],4,8),other=channel(&c[1],4,8),second=channel(&c[0],4,8);
    aios_publication_config q;memset(&q,0,sizeof(q));q.owner=c[0];q.retain=1;q.rights=AIOS_RIGHT_READ;
    aios_port news;CHECK(aios_publication_create(x,&q,&news)==AIOS_OK);
    aios_reference f=make(&c[0],64,3,AIOS_RESOURCE_TRANSIENT,NULL),reader;
    CHECK(aios_publication_publish(x,news,&c[0],f,NULL)==AIOS_OK);
    CHECK(aios_publication_acquire(x,news,&c[2],0,&reader,NULL)==AIOS_OK);
    aios_message_spec m;memset(&m,0,sizeof(m));m.rights=AIOS_RIGHT_READ;
    f=make(&c[0],64,4,AIOS_RESOURCE_TRANSIENT,NULL);m.reference=&f;
    CHECK(aios_channel_send(x,other,&c[0],&m,NULL)==AIOS_OK);                 /* from the retiring one */
    f=make(&c[1],64,5,AIOS_RESOURCE_TRANSIENT,NULL);
    CHECK(aios_channel_send(x,mine,&c[1],&m,NULL)==AIOS_OK);                  /* to it */
    CHECK(send_text(second,&c[1],"lost")==AIOS_OK);
    CHECK(aios_registry_retire(g.registry,c[0])==AIOS_BUSY);
    CHECK(rig_capacity(&g,0).drain);                                          /* also at zero */
    CHECK(aios_context_retire(g.authority,c[0])==AIOS_OK);
    aios_exchange_stats s=stats();
    CHECK(s.ports==1 && s.messages_discarded==2 && s.messages_queued==1);
    CHECK(send_text(mine,&c[1],"x")==AIOS_STALE && send_text(second,&c[1],"x")==AIOS_STALE);
    CHECK(aios_publication_acquire(x,news,&c[2],0,&f,NULL)==AIOS_STALE && value_of(reader)==3);
    aios_message r;
    CHECK(aios_channel_receive(x,other,&c[1],NULL,0,&r)==AIOS_OK && value_of(r.reference)==4);
    CHECK(r.sender.slot==c[0].slot && r.sender.generation==c[0].generation);  /* known, though gone */
    CHECK(aios_reference_release(g.directory,&c[1],r.reference)==AIOS_OK);
    CHECK(aios_reference_release(g.directory,&c[2],reader)==AIOS_OK && !rig_directory(&g).resources);
    CHECK(send_text(other,&c[0],"x")==AIOS_STALE);                            /* a retired sender */
    rig_capacity(&g,2);
    /* A successor in the same registry slot has none of it. */
    CHECK(aios_context_admit(g.authority,&(aios_context_config){0},&c[0])==AIOS_OK);
    CHECK(aios_port_destroy(x,&c[0],other)==AIOS_FOREIGN && aios_port_destroy(x,&c[1],other)==AIOS_OK);
    shut();
}

/* Notifications: when, how often, and that they can act. */
typedef struct {atomic_uint readable,writable,closed;aios_port reenter;int retire;atomic_uint hold;atomic_int inside;} listener;
static void hear(void *user,aios_port p,uint32_t events) {
    listener *l=user;
    MUST(p.generation && events);
    if(events&AIOS_PORT_READABLE)atomic_fetch_add(&l->readable,1);
    if(events&AIOS_PORT_WRITABLE)atomic_fetch_add(&l->writable,1);
    if(events&AIOS_PORT_CLOSED)atomic_fetch_add(&l->closed,1);
    if(l->reenter.generation)MUST(send_text(l->reenter,NULL,"relay")==AIOS_OK);
    if(l->retire) {                                /* neither is allowed from here */
        MUST(aios_context_retire(g.authority,g.context[0])==AIOS_BUSY);
        MUST(aios_port_destroy(x,NULL,p)==AIOS_BUSY);
    }
}
static void test_notification(void) {
    open_with(3,2);
    listener l;memset(&l,0,sizeof(l));
    aios_channel_config c;memset(&c,0,sizeof(c));
    c.owner=g.context[0];c.capacity=2;c.message_bytes=8;c.notify=hear;c.user=&l;
    aios_port box,quiet=channel(NULL,8,8);CHECK(aios_channel_create(x,&c,&box)==AIOS_OK);
    char b[8];aios_message m;
    l.reenter=quiet;
    CHECK(send_text(box,NULL,"a")==AIOS_OK && l.readable==1);
    CHECK(send_text(box,NULL,"b")==AIOS_OK && l.readable==1);                 /* already told */
    CHECK(aios_channel_receive(x,quiet,NULL,b,8,&m)==AIOS_OK && !strcmp(b,"relay"));
    CHECK(aios_channel_receive(x,box,NULL,b,8,&m)==AIOS_OK && l.writable==1);
    CHECK(aios_channel_receive(x,box,NULL,b,8,&m)==AIOS_OK && l.writable==1);
    l.retire=1;
    CHECK(send_text(box,NULL,"c")==AIOS_OK && l.readable==2);
    /* The refused retirement left everything as it was. */
    CHECK(send_text(box,NULL,"d")==AIOS_OK && stats().messages_queued==4);
    l.retire=0;
    CHECK(aios_port_close(x,NULL,box)==AIOS_OK && aios_port_close(x,NULL,box)==AIOS_OK && l.closed==1);
    CHECK(stats().notifications==4);
    CHECK(aios_context_retire(g.authority,g.context[0])==AIOS_OK);
    g.context[0]=g.context[1];g.contexts=1;
    CHECK(aios_port_destroy(x,NULL,quiet)==AIOS_OK);
    shut();
}

/* The pattern the documentation recommends: a deferred request that a message
   wakes, holding neither a lane nor a worker while the box is empty. */
static aios_async *requests;static aios_request reader_request;
static aios_port inbox;static atomic_uint received;
static int read_box(void *user,aios_lane_view *v) {
    (void)user;(void)v;
    char b[8];aios_message m;int rc;
    while((rc=aios_channel_receive(x,inbox,&g.context[0],b,8,&m))==AIOS_OK)atomic_fetch_add(&received,1);
    return rc==AIOS_REFUSED?AIOS_TASK_DONE:AIOS_TASK_DEFER;
}
static void wake_reader(void *user,aios_port p,uint32_t events) {
    (void)user;(void)p;(void)events;
    int rc=aios_async_resume(requests,reader_request);
    MUST(rc==AIOS_OK || rc==AIOS_BUSY || rc==AIOS_REFUSED);
}
static void test_deferred_reader(void) {
    open_with(1,2);
    aios_async_config a;memset(&a,0,sizeof(a));a.capacity=2;
    CHECK(aios_async_create(&g.ops,&a,g.pool,&requests)==AIOS_OK);
    aios_channel_config c;memset(&c,0,sizeof(c));
    c.owner=g.context[0];c.capacity=4;c.message_bytes=8;c.notify=wake_reader;
    CHECK(aios_channel_create(x,&c,&inbox)==AIOS_OK);
    aios_request_spec q;memset(&q,0,sizeof(q));
    q.context=g.context[0];q.run=read_box;q.width=1;q.flags=AIOS_TASK_DEFERRABLE;
    CHECK(aios_async_submit(requests,&q,&reader_request)==AIOS_OK);
    for(unsigned i=0;i<200;i++) {
        while(send_text(inbox,&g.context[1],"ping")==AIOS_BUSY)rig_nap();
        if(i%16==0)AWAIT(atomic_load(&received)==i+1);
    }
    CHECK(aios_port_close(x,NULL,inbox)==AIOS_OK);
    aios_completion done;
    CHECK(aios_async_wait(requests,reader_request,AIOS_WAIT_FOREVER,&done)==AIOS_OK);
    CHECK(done.outcome==AIOS_TASK_COMPLETED && atomic_load(&received)==200);
    CHECK(aios_async_close(requests,AIOS_POOL_DRAIN)==AIOS_OK && aios_async_destroy(requests)==AIOS_OK);
    CHECK(aios_port_destroy(x,NULL,inbox)==AIOS_OK);
    shut();
}
int main(void) {
    test_arguments();
    test_channel();
    test_expiry();
    test_references();
    test_publication();
    test_retirement();
    test_notification();
    test_deferred_reader();
    SUITE_END("exchange");
    return 0;
}
