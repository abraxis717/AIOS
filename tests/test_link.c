/* Frames over two byte streams: every length, every way to be cut into pieces, every way to
   end, and a long random conversation against a model. */
#include "support/aios_test.h"
#include "aios/link.h"
#include <string.h>

/* A stream of bytes with room for some, which can be told to misbehave. */
#define ROOM 65536u
typedef struct {
    unsigned char b[ROOM];uint32_t head,tail,capacity;
    uint32_t piece;                    /* most bytes that one read returns; 0: all */
    int closed;                        /* the writer is gone */
    int deaf;                          /* the reader is gone */
    int fail_read,fail_write,interrupt,part;
    uint64_t reads,writes;
} stream;
static uint32_t held(const stream *s){return s->tail-s->head;}
static void push(stream *s,const void *p,uint32_t n) {
    for(uint32_t i=0;i<n;i++)s->b[s->tail++%ROOM]=((const unsigned char*)p)[i];
    MUST(held(s)<=ROOM);
}
static uint32_t pull(stream *s,void *p,uint32_t n) {
    if(n>held(s))n=held(s);
    for(uint32_t i=0;i<n;i++)((unsigned char*)p)[i]=s->b[s->head++%ROOM];
    return n;
}
typedef struct {stream *in,*out;} ends;
static int reading(void *c,void *to,uint32_t n,uint32_t *done) {
    stream *s=((ends*)c)->in;s->reads++;
    MUST(n && to);
    if(s->fail_read)return AIOS_INTERNAL;
    if(s->interrupt){s->interrupt--;return AIOS_BUSY;}
    if(!held(s)){if(!s->closed)return AIOS_BUSY;*done=0;return AIOS_OK;}
    *done=pull(s,to,s->piece && s->piece<n?s->piece:n);return AIOS_OK;
}
static int writing(void *c,const void *from,uint32_t n,uint32_t *done) {
    stream *s=((ends*)c)->out;s->writes++;
    if(s->deaf)return AIOS_LOST;
    if(s->fail_write)return AIOS_INTERNAL;
    if(s->interrupt){s->interrupt--;return AIOS_BUSY;}
    if(s->part){push(s,from,(uint32_t)s->part);*done=(uint32_t)s->part;return AIOS_OK;}
    if(held(s)+n>s->capacity)return AIOS_BUSY;
    push(s,from,n);*done=n;return AIOS_OK;
}
typedef struct {stream in,out;ends e;aios_link *l;} side;
static const aios_link_config USUAL={1,2308,1000};
static void open_side(side *s,const aios_link_config *c) {
    memset(s,0,sizeof(*s));s->in.capacity=s->out.capacity=ROOM;s->e=(ends){&s->in,&s->out};
    aios_link_io io={&s->e,reading,writing};
    MUST(aios_link_create(c,&io,&s->l)==AIOS_OK);
}
static aios_link_status status(const side *s){aios_link_status r;MUST(aios_link_get_status(s->l,&r)==AIOS_OK);return r;}
static void frame(stream *s,const void *p,uint32_t n) {
    unsigned char h[4]={(unsigned char)n,(unsigned char)(n>>8),(unsigned char)(n>>16),(unsigned char)(n>>24)};
    push(s,h,4);push(s,p,n);
}
static unsigned char big[AIOS_LINK_FRAME_MAX],got[AIOS_LINK_FRAME_MAX];

static void test_arguments(void) {
    static side s;ends e={0};
    aios_link_io io={&e,reading,writing};
    aios_link *l=(aios_link*)1;
    static const aios_link_config bad[]={{0,1,0},{2,1,0},{1,AIOS_LINK_FRAME_MAX-3,0},{1,UINT32_MAX,0}};
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++)CHECK(aios_link_create(&bad[i],&io,&l)==AIOS_INVALID && !l);
    CHECK(aios_link_create(&USUAL,NULL,&l)==AIOS_INVALID && aios_link_create(NULL,&io,&l)==AIOS_INVALID);
    CHECK(aios_link_create(&USUAL,&io,NULL)==AIOS_INVALID);
    io.read=NULL;CHECK(aios_link_create(&USUAL,&io,&l)==AIOS_INVALID);
    open_side(&s,&USUAL);
    uint32_t n=7;
    CHECK(aios_link_send(s.l,big,0,1,0)==AIOS_INVALID && aios_link_send(s.l,big,2309,1,0)==AIOS_INVALID);
    CHECK(aios_link_send(s.l,NULL,1,1,0)==AIOS_INVALID && aios_link_send(s.l,big,1,5,5)==AIOS_INVALID);
    CHECK(aios_link_receive(s.l,NULL,1,&n)==AIOS_INVALID && n==0 && aios_link_receive(s.l,got,1,NULL)==AIOS_INVALID);
    CHECK(aios_link_service(NULL,1)==AIOS_INVALID && aios_link_get_status(NULL,NULL)==AIOS_INVALID);
    CHECK(s.out.writes==0);
    aios_link_destroy(s.l);aios_link_destroy(NULL);aios_link_close(NULL);
}
/* What goes over the stream, byte by byte, and every length that is allowed. */
static void test_lengths(void) {
    static side s;uint32_t n;
    open_side(&s,&USUAL);
    CHECK(aios_link_send(s.l,"A",1,1,0)==AIOS_OK && held(&s.out)==5);
    CHECK(pull(&s.out,got,9)==5 && !memcmp(got,"\1\0\0\0A",5));
    CHECK(aios_link_send(s.l,big,2308,1,0)==AIOS_OK && s.out.writes==2);     /* one call for one frame */
    CHECK(pull(&s.out,got,4096)==2312 && !memcmp(got,"\4\11\0\0",4) && !memcmp(got+4,big,2308));
    for(uint32_t k=1;k<=2308;k++) {
        frame(&s.in,big+k%7,k);
        MUST(aios_link_service(s.l,k)==AIOS_OK && aios_link_receive(s.l,got,sizeof(got),&n)==AIOS_OK && n==k);
        MUST(!memcmp(got,big+k%7,k));
    }
    aios_link_status r=status(&s);
    CHECK(r.received==2308 && r.received_bytes==2308u*2309u/2+4*2308 && r.sent==2 && r.sent_bytes==2317 && r.condition==AIOS_LINK_OPEN);
    /* A frame that does not fit stays until it is asked for with enough room. */
    frame(&s.in,"hello",5);
    CHECK(aios_link_service(s.l,1)==AIOS_OK && aios_link_receive(s.l,got,4,&n)==AIOS_NOMEM && n==5);
    CHECK(aios_link_receive(s.l,NULL,0,&n)==AIOS_NOMEM && n==5);
    CHECK(aios_link_receive(s.l,got,5,&n)==AIOS_OK && !memcmp(got,"hello",5));
    CHECK(aios_link_receive(s.l,got,5,&n)==AIOS_BUSY && n==0);
    aios_link_destroy(s.l);
    /* A frame as large as there are any, and a protocol with one length only. */
    open_side(&s,&(aios_link_config){AIOS_LINK_FRAME_MAX-4,AIOS_LINK_FRAME_MAX-4,0});
    CHECK(aios_link_send(s.l,big,AIOS_LINK_FRAME_MAX-4,1,0)==AIOS_OK && held(&s.out)==AIOS_LINK_FRAME_MAX);
    frame(&s.in,big,AIOS_LINK_FRAME_MAX-4);
    CHECK(aios_link_service(s.l,1)==AIOS_OK && aios_link_receive(s.l,got,sizeof(got),&n)==AIOS_OK && n==AIOS_LINK_FRAME_MAX-4);
    frame(&s.in,big,24);
    CHECK(aios_link_service(s.l,1)==AIOS_LOST && status(&s).condition==AIOS_LINK_BAD_LENGTH);
    aios_link_destroy(s.l);
}
static void ends_with(const void *bytes,uint32_t n,int closed,uint32_t condition) {
    static side s;uint32_t k;
    open_side(&s,&USUAL);
    push(&s.in,bytes,n);s.in.closed=closed;
    int rc=AIOS_OK;
    for(int i=0;i<4 && rc==AIOS_OK;i++)rc=aios_link_service(s.l,1);
    CHECK(rc==AIOS_LOST && status(&s).condition==condition);
    /* For good: nothing is sent, received or even read any more. */
    uint64_t reads=s.in.reads;
    frame(&s.in,"x",1);
    CHECK(aios_link_send(s.l,"x",1,1,0)==AIOS_LOST && aios_link_receive(s.l,got,9,&k)==AIOS_LOST);
    CHECK(aios_link_service(s.l,2)==AIOS_LOST && s.in.reads==reads && s.out.writes==0);
    CHECK(status(&s).condition==condition && status(&s).received==0);
    aios_link_close(s.l);aios_link_close(s.l);
    CHECK(status(&s).condition==condition);
    aios_link_destroy(s.l);
}
static void test_ends(void) {
    ends_with("\0\0\0\0",4,0,AIOS_LINK_BAD_LENGTH);
    ends_with("\5\11\0\0",4,0,AIOS_LINK_BAD_LENGTH);                 /* 2309 */
    ends_with("\1\0\0\200",4,0,AIOS_LINK_BAD_LENGTH);
    ends_with("\377\377\377\377",4,0,AIOS_LINK_BAD_LENGTH);
    ends_with("",0,1,AIOS_LINK_HUNG_UP);
    ends_with("\1",1,1,AIOS_LINK_TRUNCATED);
    ends_with("\1\0\0\0",4,1,AIOS_LINK_TRUNCATED);
    ends_with("\3\0\0\0ab",6,1,AIOS_LINK_TRUNCATED);
    static side s;uint32_t n;
    /* The last frame before the peer closed is still delivered. */
    open_side(&s,&USUAL);
    frame(&s.in,"last",4);s.in.closed=1;
    CHECK(aios_link_service(s.l,1)==AIOS_OK && status(&s).arrived);
    CHECK(aios_link_service(s.l,1)==AIOS_OK && status(&s).condition==AIOS_LINK_OPEN);   /* one at a time */
    aios_link_close(s.l);
    CHECK(status(&s).condition==AIOS_LINK_CLOSED && aios_link_service(s.l,1)==AIOS_OK);
    CHECK(aios_link_receive(s.l,got,9,&n)==AIOS_OK && n==4 && aios_link_receive(s.l,got,9,&n)==AIOS_LOST);
    aios_link_destroy(s.l);
    open_side(&s,&USUAL);
    s.in.fail_read=1;
    CHECK(aios_link_service(s.l,1)==AIOS_LOST && status(&s).condition==AIOS_LINK_FAILED);
    aios_link_destroy(s.l);
    /* The other side no longer reads, but what it had written before arrives. */
    open_side(&s,&USUAL);
    s.out.deaf=1;frame(&s.in,"bye",3);s.in.closed=1;
    CHECK(aios_link_send(s.l,"x",1,1,0)==AIOS_LOST && status(&s).condition==AIOS_LINK_HUNG_UP && !status(&s).stored);
    CHECK(aios_link_service(s.l,1)==AIOS_OK && aios_link_receive(s.l,got,9,&n)==AIOS_OK && n==3);
    CHECK(aios_link_service(s.l,1)==AIOS_LOST && aios_link_receive(s.l,got,9,&n)==AIOS_LOST);
    CHECK(aios_link_send(s.l,"x",1,1,0)==AIOS_LOST && s.out.writes==1);
    aios_link_destroy(s.l);
}
static void test_pieces(void) {
    static side s;uint32_t n;
    /* The length alone in four pieces, the payload in as many as it has bytes. */
    for(uint32_t piece=1;piece<=9;piece++) {
        open_side(&s,&USUAL);
        s.in.piece=piece;
        for(uint32_t k=1;k<40;k++) {
            frame(&s.in,big,k);frame(&s.in,"next",4);
            int rounds=0;
            while(!status(&s).arrived){MUST(aios_link_service(s.l,1)==AIOS_OK && ++rounds<40);}
            CHECK(held(&s.in)==8);                                   /* nothing of the next one */
            CHECK(aios_link_receive(s.l,got,99,&n)==AIOS_OK && n==k && !memcmp(got,big,k));
            while(!status(&s).arrived)MUST(aios_link_service(s.l,1)==AIOS_OK);
            CHECK(aios_link_receive(s.l,got,99,&n)==AIOS_OK && n==4 && !memcmp(got,"next",4));
        }
        aios_link_destroy(s.l);
    }
    /* One byte at a time, as they come; a bounded number of reads for each call. */
    open_side(&s,&USUAL);
    static const unsigned char f[]={3,0,0,0,'a','b','c'};
    for(uint32_t i=0;i<7;i++) {
        CHECK(status(&s).partial_bytes==i && !status(&s).arrived);
        push(&s.in,f+i,1);
        CHECK(aios_link_service(s.l,1)==AIOS_OK);
    }
    CHECK(status(&s).arrived && status(&s).partial_bytes==0);
    CHECK(aios_link_receive(s.l,got,9,&n)==AIOS_OK && !memcmp(got,"abc",3));
    s.in.piece=1;s.in.reads=0;
    frame(&s.in,big,2000);
    CHECK(aios_link_service(s.l,1)==AIOS_OK && s.in.reads==8);
    aios_link_destroy(s.l);
}
static void test_backpressure(void) {
    static side s;
    open_side(&s,&USUAL);
    s.out.capacity=10;
    CHECK(aios_link_send(s.l,"12345",5,1,0)==AIOS_OK && !status(&s).stored);      /* 9 of 10 */
    CHECK(aios_link_send(s.l,"67890",5,1,0)==AIOS_OK && status(&s).stored);       /* no room: kept whole */
    CHECK(held(&s.out)==9 && status(&s).later==1);
    CHECK(aios_link_send(s.l,"x",1,1,0)==AIOS_BUSY && status(&s).refused==1);
    /* Nobody reads for a long time: the same frame, one attempt a call, nothing piles up. */
    for(uint64_t i=0;i<1000;i++)MUST(aios_link_service(s.l,i)==AIOS_OK);
    CHECK(held(&s.out)==9 && status(&s).later==1001 && status(&s).sent==1 && s.out.writes==1002);
    pull(&s.out,got,9);
    s.out.interrupt=1;                                                            /* a signal came first */
    CHECK(aios_link_service(s.l,1)==AIOS_OK && status(&s).stored && held(&s.out)==0);
    CHECK(aios_link_service(s.l,1)==AIOS_OK && !status(&s).stored && status(&s).sent==2);
    CHECK(pull(&s.out,got,99)==9 && !memcmp(got,"\5\0\0\0""67890",9));
    /* Given up before a byte of it was written: the link goes on. */
    CHECK(aios_link_send(s.l,"12345",5,1,0)==AIOS_OK && aios_link_send(s.l,"67890",5,10,20)==AIOS_OK);
    CHECK(aios_link_service(s.l,19)==AIOS_OK && status(&s).stored && aios_link_service(s.l,20)==AIOS_OK);
    CHECK(!status(&s).stored && status(&s).expired==1 && status(&s).condition==AIOS_LINK_OPEN);
    pull(&s.out,got,99);
    CHECK(aios_link_send(s.l,"after",5,30,0)==AIOS_OK && pull(&s.out,got,99)==9 && !memcmp(got+4,"after",5));
    /* Part of a frame has gone out: no second attempt can put that right. */
    s.out.part=3;s.out.writes=0;
    CHECK(aios_link_send(s.l,"12345",5,1,0)==AIOS_LOST && status(&s).condition==AIOS_LINK_SHORT_WRITE);
    CHECK(aios_link_service(s.l,2)==AIOS_LOST && aios_link_send(s.l,"1",1,1,0)==AIOS_LOST && s.out.writes==1);
    aios_link_destroy(s.l);
    /* The same if the attempt is a later one. */
    open_side(&s,&USUAL);
    s.out.capacity=3;
    CHECK(aios_link_send(s.l,"12345",5,1,0)==AIOS_OK);
    s.out.part=1;
    CHECK(aios_link_service(s.l,2)==AIOS_LOST && status(&s).condition==AIOS_LINK_SHORT_WRITE && status(&s).sent==0);
    aios_link_destroy(s.l);
    open_side(&s,&USUAL);
    s.out.fail_write=1;
    CHECK(aios_link_send(s.l,"1",1,1,0)==AIOS_LOST && status(&s).condition==AIOS_LINK_FAILED);
    aios_link_destroy(s.l);
}
static void test_time(void) {
    static side s;uint32_t n;
    open_side(&s,&USUAL);                                             /* 1000 for a frame */
    CHECK(aios_link_service(s.l,5000)==AIOS_OK);                      /* silence is no frame */
    push(&s.in,"\2\0",2);
    CHECK(aios_link_service(s.l,6000)==AIOS_OK && aios_link_service(s.l,6999)==AIOS_OK);
    push(&s.in,"\0\0ab",4);
    CHECK(aios_link_service(s.l,7000)==AIOS_OK && aios_link_receive(s.l,got,9,&n)==AIOS_OK && n==2);   /* there in time */
    push(&s.in,"\2\0\0\0a",5);
    CHECK(aios_link_service(s.l,8000)==AIOS_OK && aios_link_service(s.l,7000)==AIOS_OK);               /* a clock that went back */
    CHECK(aios_link_service(s.l,9000)==AIOS_LOST && status(&s).condition==AIOS_LINK_TOO_SLOW);
    aios_link_destroy(s.l);
}
/* Two links joined, in pieces of any size, with full streams and interruptions, against what
   was sent; beside them a pair whose reader sleeps and must not matter. */
static uint64_t seed=20261227;
static uint32_t dice(uint32_t n) {
    seed^=seed<<13;seed^=seed>>7;seed^=seed<<17;
    return (uint32_t)(seed%n);
}
static void test_conversation(void) {
    static side a,b,stuck;uint32_t n;
    open_side(&a,&USUAL);open_side(&b,&USUAL);open_side(&stuck,&USUAL);
    b.e=(ends){&a.out,&a.in};
    a.out.capacity=a.in.capacity=6000;stuck.out.capacity=100;
    uint64_t sent[2]={0,0},taken[2]={0,0},operations=0;uint32_t length[2]={0,0};
    CHECK(aios_link_send(stuck.l,big,90,1,0)==AIOS_OK && aios_link_send(stuck.l,big,90,1,0)==AIOS_OK);
    static unsigned char p[2][2308];
    side *side_of[2]={&a,&b};
    while(operations<200000) {
        uint32_t w=dice(2);side *s=side_of[w],*o=side_of[!w];
        if(!dice(20)){s->e.in->piece=dice(3)?dice(2400)+1:0;s->e.out->interrupt=(int)dice(3);}
        /* One frame under way in each direction, so that the model needs to remember one. */
        if(sent[w]==taken[w]) {
            length[w]=dice(4)?dice(200)+1:dice(2308)+1;
            for(uint32_t i=0;i<length[w];i++)p[w][i]=(unsigned char)(sent[w]*31+i);
            MUST(aios_link_send(s->l,p[w],length[w],operations,0)==AIOS_OK);
            sent[w]++;operations++;
        }
        MUST(aios_link_service(s->l,operations)==AIOS_OK && aios_link_service(o->l,operations)==AIOS_OK);
        int rc=aios_link_receive(o->l,got,sizeof(got),&n);
        if(rc==AIOS_OK){MUST(n==length[w] && !memcmp(got,p[w],n));taken[w]++;operations++;}
        else MUST(rc==AIOS_BUSY);
        MUST(aios_link_service(stuck.l,1)==AIOS_OK);
    }
    CHECK(taken[0]+taken[1]+2>=operations/2 && taken[0]>10000 && taken[1]>10000);
    aios_link_status x=status(&a),y=status(&b),z=status(&stuck);
    CHECK(x.sent==sent[0]-x.stored && y.sent==sent[1]-y.stored && x.received==taken[1]+x.arrived && y.received==taken[0]+y.arrived);
    CHECK(!x.condition && !y.condition && z.sent==1 && z.stored);
    aios_link_destroy(a.l);aios_link_destroy(b.l);aios_link_destroy(stuck.l);
    printf("operations=%" PRIu64 "\n",operations);
}
int main(void) {
    for(uint32_t i=0;i<sizeof(big);i++)big[i]=(unsigned char)(i*7+1);
    test_arguments();test_lengths();test_ends();test_pieces();test_backpressure();test_time();test_conversation();
    SUITE_END("link");
    return 0;
}
