/* The offering side of a local service.
 *
 * One thread owns the sockets, reads, and keeps the tables; lanes only write answers.
 * What both touch, the descriptor, the queue of unsent answers and whether a call has
 * ended, is under the lock of the connection. That lock is taken before the one of the
 * completion service, never after, and never held while the application is called. */
#define _GNU_SOURCE
#include "aios/service.h"
#include "aios/version.h"
#include "wire.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define NEVER UINT64_MAX
#define MS UINT64_C(1000000)
#define GREETING_NS (2000*MS)
#define HELD_NS (10*MS)                    /* between two attempts to admit a peer that waits */
#define IN_BYTES 4096u                     /* read at once; longer messages go straight to their place */
#define TURNS 64                           /* frames of one connection before the others have theirs */
typedef enum {VACANT=0,GREETING,OPEN,LEAVING} phase;
typedef struct connection connection;
struct aios_call {
    aios_service *owner;connection *from;
    uint64_t id,deadline;
    uint32_t operation,bytes,got;
    unsigned char *data;
    void *state;
    atomic_uint stop;                      /* outcome it was asked to end with */
    int used;                              /* the thread's */
    aios_request request;                  /* under the lock: written once, before the first run */
    int ended,wants;                       /* under the lock */
    uint32_t outcome;
};
struct connection {
    phase at;
    aios_peer who;
    aios_drone context;
    aios_call *calls,*filling;             /* its places; the one whose message is arriving */
    uint32_t taken,skip,piece_bytes;       /* places in use; bytes to drop */
    unsigned char *in,*ring,greeting[WIRE_HEAD+WIRE_HELLO_BYTES];
    uint32_t in_at,in_have;
    uint64_t last_id,deadline;             /* of the greeting, or the next attempt to retire */
    int stalled,more,stopping,parted,unwanted;
    int held;                              /* introduced, but the runtime has no valid measurement */
    pthread_mutex_t lock;
    int fd,broken;                         /* -1: hung up; broken: a write has shown that the peer is gone */
    uint32_t ring_at,ring_used,unfinished;
    int writing;                           /* the thread is to write what is in the ring */
};
struct aios_service {
    aios_service_config config;
    aios_platform platform;
    aios_authority *authority;aios_memory *memory;aios_fms *fms;aios_async *async;
    char name[WIRE_NAME],title[WIRE_TITLE];
    struct sockaddr_un address;
    int lock_file,listener,bell;
    uint32_t stride,ring_bytes;            /* of a message place; answer_bytes and room for every end */
    connection *connections;aios_call *calls;
    uint64_t next_connection,due,listen_again;
    pthread_t thread;
    pthread_mutex_t lock;pthread_cond_t finished;int done,joined;
    atomic_int closing,cancel;
    atomic_uint open,unfinished;
    struct {atomic_uint_fast64_t connections,refused,closed,calls,ended[4],calls_refused,pieces,bytes_in,bytes_out,held_back,violations;} count;
};
#define ADD(what,n) atomic_fetch_add_explicit(&s->count.what,(n),memory_order_relaxed)

static uint64_t clock_of(const aios_service *s) {
    uint64_t t;return s->platform.monotonic_ns(s->platform.context,&t)==0?t:0;
}
static void ring_bell(void *service) {
    const aios_service *s=service;uint64_t one=1;
    ssize_t n=write(s->bell,&one,sizeof(one));(void)n;       /* full: it is ringing already */
}

/* --- writing; the lock of the connection is held --------------------------- */
static void enqueue(const aios_service *s,connection *c,const unsigned char *data,uint32_t n) {
    uint32_t end=(c->ring_at+c->ring_used)%s->ring_bytes,first=s->ring_bytes-end;
    if(first>n)first=n;
    memcpy(c->ring+end,data,first);
    if(n>first)memcpy(c->ring,data+first,n-first);
    c->ring_used+=n;
}
/* Pieces and states leave room for the end of every unfinished call, so an end always
   has a place: a call is only taken while the queue is not beyond answer_bytes. */
static int emit(aios_service *s,connection *c,const wire_head *h,const void *data) {
    if(c->fd<0 || c->broken)return AIOS_STALE;
    const uint32_t need=WIRE_HEAD+h->bytes;
    if(h->type!=WIRE_END && (uint64_t)c->ring_used+need>s->config.answer_bytes)return AIOS_BUSY;
    unsigned char head[WIRE_HEAD];wire_put_head(head,h);
    uint32_t sent=0;
    if(!c->ring_used) {
        struct iovec v[2]={{head,WIRE_HEAD},{(void*)(uintptr_t)data,h->bytes}};
        struct msghdr m;memset(&m,0,sizeof(m));m.msg_iov=v;m.msg_iovlen=h->bytes?2:1;
        ssize_t n=sendmsg(c->fd,&m,MSG_DONTWAIT|MSG_NOSIGNAL);
        if(n<0 && errno!=EAGAIN && errno!=EINTR){c->broken=1;ring_bell(s);return AIOS_STALE;}
        if(n>0)sent=(uint32_t)n;
        if(sent==need)return AIOS_OK;
    }
    if(sent<WIRE_HEAD){enqueue(s,c,head+sent,WIRE_HEAD-sent);sent=WIRE_HEAD;}
    if(sent<need)enqueue(s,c,(const unsigned char*)data+(sent-WIRE_HEAD),need-sent);
    if(!c->writing){c->writing=1;ring_bell(s);}
    return AIOS_OK;
}
/* The last word about a call, from the lane that ran it or from the thread. */
static void finish(aios_service *s,aios_call *q,uint32_t outcome,int code) {
    connection *c=q->from;
    (void)pthread_mutex_lock(&c->lock);
    if(!q->ended) {
        /* Whoever gave up because nobody listens did not fail, even if they heard of it first. */
        if(outcome==AIOS_CALL_FAILED && (c->fd<0 || c->broken))outcome=AIOS_CALL_CANCELLED;
        q->ended=1;q->outcome=outcome;c->unfinished--;
        atomic_fetch_sub(&s->unfinished,1);ADD(ended[outcome],1);
        (void)emit(s,c,&(wire_head){0,WIRE_END,q->id,outcome,(uint32_t)code},NULL);
    }
    (void)pthread_mutex_unlock(&c->lock);
}

/* --- on a lane --------------------------------------------------------------- */
static int work(void *user,aios_lane_view *v) {
    aios_call *q=user;aios_service *s=q->owner;
    /* Whoever submitted it holds the lock until the request has its handle. */
    (void)pthread_mutex_lock(&q->from->lock);(void)pthread_mutex_unlock(&q->from->lock);
    v->operations=1;
    int code=s->config.serve(s->config.user,q,v);
    if(code==AIOS_TASK_DEFER || code==AIOS_TASK_YIELD)return code;
    if(code>0)code=AIOS_INVALID;
    unsigned stop=atomic_load(&q->stop);
    finish(s,q,!code?AIOS_CALL_DONE:stop?stop:AIOS_CALL_FAILED,code);
    return code;
}
static void inform(const aios_call *q,aios_call_info *out) {
    *out=(aios_call_info){q->id,q->operation,q->bytes,q->data,q->from->who,q->from->context,q->request,q->state};
}
int aios_call_describe(aios_call *q,aios_call_info *out) {
    if(!q || !out)return AIOS_INVALID;
    inform(q,out);return AIOS_OK;
}
int aios_call_set_state(aios_call *q,void *state) {
    if(!q)return AIOS_INVALID;
    q->state=state;return AIOS_OK;
}
int aios_call_piece_bytes(aios_call *q,uint32_t *out) {
    if(!q || !out)return AIOS_INVALID;
    *out=q->from->piece_bytes;return AIOS_OK;
}
int aios_call_answer(aios_call *q,uint32_t kind,const void *data,size_t bytes) {
    if(!q || (bytes && !data) || bytes>q->from->piece_bytes)return AIOS_INVALID;
    aios_service *s=q->owner;connection *c=q->from;
    if(atomic_load(&q->stop))return AIOS_STALE;
    (void)pthread_mutex_lock(&c->lock);
    int rc=emit(s,c,&(wire_head){(uint32_t)bytes,WIRE_PIECE,q->id,kind,0},data);
    if(rc==AIOS_BUSY)q->wants=1;
    (void)pthread_mutex_unlock(&c->lock);
    if(rc==AIOS_OK){ADD(pieces,1);ADD(bytes_out,bytes);}
    else if(rc==AIOS_BUSY)ADD(held_back,1);
    return rc;
}
int aios_service_resume(aios_service *s,aios_request r){return s?aios_async_resume(s->async,r):AIOS_INVALID;}

/* --- the thread: ending calls and connections -------------------------------- */
static void ask_to_stop(aios_service *s,aios_call *q,unsigned why) {
    unsigned none=0;
    (void)atomic_compare_exchange_strong(&q->stop,&none,why);
    (void)aios_async_cancel(s->async,q->request);
}
static void stop_calls(aios_service *s,connection *c) {
    for(uint32_t i=0;i<s->config.calls;i++)
        if(c->calls[i].used && &c->calls[i]!=c->filling)ask_to_stop(s,&c->calls[i],AIOS_CALL_CANCELLED);
}
static void vacate(aios_service *s,connection *c,int refused) {
    c->at=VACANT;
    atomic_fetch_sub(&s->open,1);
    if(refused)ADD(refused,1);else ADD(closed,1);
}
static void hang_up(connection *c) {
    (void)pthread_mutex_lock(&c->lock);
    if(c->fd>=0)(void)close(c->fd);
    c->fd=-1;c->ring_used=0;c->writing=0;
    (void)pthread_mutex_unlock(&c->lock);
}
static void leave(aios_service *s,connection *c) {
    hang_up(c);
    if(c->at==GREETING){vacate(s,c,1);return;}
    if(c->filling) {
        c->filling->used=0;c->filling=NULL;c->taken--;
        (void)pthread_mutex_lock(&c->lock);c->unfinished--;(void)pthread_mutex_unlock(&c->lock);
    }
    c->at=LEAVING;c->deadline=0;
    stop_calls(s,c);
}
/* Nothing of the peer runs or waits any more. */
static void conclude(aios_service *s,connection *c,uint64_t now) {
    if(!c->parted && s->config.disconnected)s->config.disconnected(s->config.user,&c->who,c->context);
    c->parted=1;
    int rc=aios_context_retire(s->authority,c->context);
    if(rc==AIOS_BUSY) {                    /* the application still does something in it */
        c->stopping=c->stopping<1000?c->stopping*2+10:1000;
        c->deadline=now+(uint64_t)c->stopping*MS;
        return;
    }
    vacate(s,c,c->unwanted);
}
static void refuse(int fd,int status,const char *words) {
    unsigned char m[WIRE_HEAD+WIRE_REFUSE_MAX];
    size_t n=strlen(words);if(n>WIRE_REFUSE_MAX-12)n=WIRE_REFUSE_MAX-12;
    wire_put_head(m,&(wire_head){(uint32_t)(12+n),WIRE_REFUSE,0,(uint32_t)status,0});
    wire_put32(m+WIRE_HEAD,WIRE_MAGIC);wire_put32(m+WIRE_HEAD+4,1);wire_put32(m+WIRE_HEAD+8,AIOS_SERVICE_PROTOCOL);
    memcpy(m+WIRE_HEAD+12,words,n);
    ssize_t sent=send(fd,m,WIRE_HEAD+12+n,MSG_DONTWAIT|MSG_NOSIGNAL);(void)sent;
}
static void violate(aios_service *s,connection *c,const char *words) {
    ADD(violations,1);
    (void)pthread_mutex_lock(&c->lock);
    if(!c->ring_used)refuse(c->fd,AIOS_INVALID,words);       /* between two frames, or not at all */
    (void)pthread_mutex_unlock(&c->lock);
    leave(s,c);
}
static void reap(aios_service *s) {
    aios_completion done[32];uint32_t n;
    while(aios_async_take(s->async,done,32,0,&n)==AIOS_OK)
        for(uint32_t i=0;i<n;i++) {
            aios_call *q=done[i].user;
            unsigned stop=atomic_load(&q->stop);
            /* One that was cancelled without running, or between two runs. */
            if(!q->ended)finish(s,q,done[i].outcome!=AIOS_TASK_CANCELLED?AIOS_CALL_FAILED:stop?stop:AIOS_CALL_CANCELLED,done[i].code);
            if(s->config.ended){aios_call_info f;inform(q,&f);s->config.ended(s->config.user,&f,q->outcome);}
            q->used=0;q->from->taken--;
        }
}

/* --- the thread: reading ------------------------------------------------------ */
static aios_service_state state_of(aios_service *s) {
    aios_service_state x={AIOS_SERVICE_WAITING,0,atomic_load(&s->open),s->config.connections,atomic_load(&s->unfinished),0};
    aios_entitlement e;
    if(aios_authority_snapshot(s->authority,&e,NULL,NULL)==AIOS_OK && e.permitted && e.expires_ns>clock_of(s))x.lanes=e.lane_ceiling;
    if(x.lanes)x.condition=AIOS_SERVICE_READY;
    if(atomic_load(&s->closing))x.condition=AIOS_SERVICE_CLOSING;
    return x;
}
static void put_state(unsigned char *p,const aios_service_state *x) {
    wire_put32(p,x->condition);wire_put32(p+4,x->lanes);wire_put32(p+8,x->connections);
    wire_put32(p+12,x->connection_limit);wire_put32(p+16,x->calls);wire_put32(p+20,0);
}
/* What the runtime keeps for one connection. */
static uint64_t buffers_of(const aios_service *s) {
    return IN_BYTES+s->ring_bytes+(uint64_t)s->config.calls*s->stride;
}
/* Whether the runtime cannot say at present if there is capacity, for lack of a measurement:
   the process was stopped or the machine slept, and the last one is out of date. That is
   over with the next ones. Pressure and too little memory are an answer. */
static int undecided(const aios_service *s,uint64_t now) {
    aios_entitlement e;aios_fms_status f;
    if(aios_authority_snapshot(s->authority,&e,NULL,NULL)!=AIOS_OK || !e.generation)return 0;
    if(!e.drain)return e.expires_ns<=now;
    if(!s->fms || aios_fms_get_status(s->fms,&f)!=AIOS_OK)return 0;
    return f.reason==AIOS_FMS_NO_SAMPLE || f.reason==AIOS_FMS_UNTRUSTED_SAMPLE || f.reason==AIOS_FMS_EXPIRED_SAMPLE ||
           f.reason==AIOS_FMS_REPLAYED_SAMPLE || f.reason==AIOS_FMS_RECOVERING;
}
/* Admits a peer that has introduced itself, with everything it will ever need. */
static void greet(aios_service *s,connection *c) {
    const wire_head h=wire_get_head(c->greeting);
    const unsigned char *hello=c->greeting+WIRE_HEAD;
    if(h.type!=WIRE_HELLO || h.bytes!=WIRE_HELLO_BYTES || wire_get32(hello)!=WIRE_MAGIC) {
        ADD(violations,1);refuse(c->fd,AIOS_FOREIGN,"this is an AIOS service, and that was no greeting");leave(s,c);return;
    }
    if(wire_get32(hello+4)>AIOS_SERVICE_PROTOCOL || wire_get32(hello+8)<1) {
        refuse(c->fd,AIOS_FOREIGN,"no common version of the protocol");leave(s,c);return;
    }
    const uint32_t wanted=wire_get32(hello+12);
    c->piece_bytes=wanted && wanted<s->config.message_bytes?wanted:s->config.message_bytes;
    const uint64_t buffers=buffers_of(s);
    aios_block block;void *memory=NULL;
    int rc=atomic_load(&s->closing)?AIOS_REFUSED:
        aios_context_admit(s->authority,&(aios_context_config){(buffers+63)/64*64+s->config.private_bytes},&c->context);
    if(rc!=AIOS_OK) {
        const uint64_t now=clock_of(s);
        c->held=!atomic_load(&s->closing) && now<c->deadline && undecided(s,now);
        if(c->held)return;                 /* housekeeping comes back to it */
        refuse(c->fd,AIOS_REFUSED,"no capacity for another connection at the moment");leave(s,c);return;
    }
    c->held=0;
    rc=aios_memory_allocate(s->memory,c->context,(size_t)buffers,0,&block,&memory);
    const char *why="no memory for another connection at the moment";
    if(rc==AIOS_OK && s->config.connected) {
        rc=s->config.connected(s->config.user,&c->who,c->context);
        why="the service does not want this connection";
    }
    if(rc!=AIOS_OK) {
        refuse(c->fd,rc,why);
        hang_up(c);
        c->at=LEAVING;c->parted=c->unwanted=1;c->deadline=0;  /* it was never connected */
        return;
    }
    c->in=memory;c->ring=c->in+IN_BYTES;c->in_at=c->in_have=0;
    for(uint32_t i=0;i<s->config.calls;i++)c->calls[i].data=c->ring+s->ring_bytes+(size_t)i*s->stride;
    unsigned char w[WIRE_WELCOME_BYTES];memset(w,0,sizeof(w));
    const aios_service_state now=state_of(s);
    wire_put32(w,WIRE_MAGIC);wire_put32(w+4,AIOS_SERVICE_PROTOCOL);wire_put32(w+8,s->config.message_bytes);
    wire_put32(w+12,c->piece_bytes);wire_put32(w+16,s->config.calls);wire_put64(w+24,s->config.capabilities);
    put_state(w+32,&now);
    unsigned char *names=w+32+WIRE_STATE_BYTES;
    memcpy(names,s->name,strlen(s->name));memcpy(names+WIRE_NAME,s->title,strlen(s->title));
    (void)snprintf((char*)names+WIRE_NAME+WIRE_TITLE,WIRE_SOFTWARE,"AIOS %s",aios_version());
    c->at=OPEN;
    (void)pthread_mutex_lock(&c->lock);
    (void)emit(s,c,&(wire_head){WIRE_WELCOME_BYTES,WIRE_WELCOME,0,AIOS_SERVICE_PROTOCOL,0},w);
    (void)pthread_mutex_unlock(&c->lock);
}
static void launch(aios_service *s,connection *c,aios_call *q) {
    aios_request_spec w;memset(&w,0,sizeof(w));
    w.context=c->context;w.run=work;w.user=q;w.width=1;
    w.flags=AIOS_TASK_DEFERRABLE|(s->config.flags&AIOS_SERVICE_ORDERED?AIOS_TASK_ORDERED:0);
    q->deadline=s->config.call_ns?clock_of(s)+s->config.call_ns:NEVER;
    (void)pthread_mutex_lock(&c->lock);
    int rc=aios_async_submit(s->async,&w,&q->request);
    if(rc==AIOS_OK){atomic_fetch_add(&s->unfinished,1);ADD(calls,1);ADD(bytes_in,q->bytes);}
    else {
        c->unfinished--;ADD(calls_refused,1);
        (void)emit(s,c,&(wire_head){0,WIRE_END,q->id,AIOS_CALL_REFUSED,(uint32_t)rc},NULL);
    }
    (void)pthread_mutex_unlock(&c->lock);
    if(rc!=AIOS_OK){q->used=0;c->taken--;}
    else if(q->deadline<s->due)s->due=q->deadline;
}
typedef enum {ON,STALL,GONE} verdict;
static verdict handle(aios_service *s,connection *c) {
    const wire_head h=wire_get_head(c->in+c->in_at);
    if(h.type==WIRE_CALL) {
        if(h.bytes>s->config.message_bytes || h.id<=c->last_id){violate(s,c,h.id<=c->last_id?"the numbers of calls must rise":"the message is too long");return GONE;}
        (void)pthread_mutex_lock(&c->lock);
        const int over=c->ring_used>s->config.answer_bytes,many=c->unfinished>=s->config.calls;
        (void)pthread_mutex_unlock(&c->lock);
        if(many){violate(s,c,"too many calls at once");return GONE;}
        if(over)return STALL;
        aios_call *q=NULL;
        if(atomic_load(&s->closing)) {
            (void)pthread_mutex_lock(&c->lock);
            (void)emit(s,c,&(wire_head){0,WIRE_END,h.id,AIOS_CALL_REFUSED,(uint32_t)AIOS_REFUSED},NULL);
            (void)pthread_mutex_unlock(&c->lock);
            ADD(calls_refused,1);c->skip=h.bytes;
        } else {
            for(uint32_t i=0;i<s->config.calls && !q;i++)if(!c->calls[i].used)q=&c->calls[i];
            if(!q)return STALL;            /* one has ended and is about to be taken */
            q->used=1;c->taken++;
            q->id=h.id;q->operation=h.value;q->bytes=h.bytes;q->got=0;q->state=NULL;
            q->ended=q->wants=0;q->outcome=0;atomic_store(&q->stop,0);
            c->filling=q;
            (void)pthread_mutex_lock(&c->lock);c->unfinished++;(void)pthread_mutex_unlock(&c->lock);
        }
        c->last_id=h.id;
    } else if(h.bytes) {violate(s,c,"a frame of an unknown kind");return GONE;}
    else if(h.type==WIRE_CANCEL) {
        for(uint32_t i=0;i<s->config.calls;i++) {
            aios_call *q=&c->calls[i];
            if(q->used && q->id==h.id)ask_to_stop(s,q,AIOS_CALL_CANCELLED);    /* ended already: harmless */
        }
    } else if(h.type==WIRE_ASK) {
        unsigned char m[WIRE_STATE_BYTES];const aios_service_state now=state_of(s);
        put_state(m,&now);
        (void)pthread_mutex_lock(&c->lock);
        int rc=emit(s,c,&(wire_head){WIRE_STATE_BYTES,WIRE_STATE,h.id,0,0},m);
        (void)pthread_mutex_unlock(&c->lock);
        if(rc==AIOS_BUSY)return STALL;
    } else {violate(s,c,"a frame of an unknown kind");return GONE;}
    c->in_at+=WIRE_HEAD;
    return ON;
}
/* Bytes that are there now. 0: none yet; -1: the peer has gone. */
static int64_t pull(int fd,void *to,size_t n) {
    ssize_t got=recv(fd,to,n,MSG_DONTWAIT);
    if(got>0)return got;
    return got<0 && (errno==EAGAIN || errno==EINTR)?0:-1;
}
static void take_in(aios_service *s,connection *c) {
    c->stalled=c->more=0;
    for(int turn=0;turn<TURNS;turn++) {
        uint32_t have=c->in_have-c->in_at;
        aios_call *q=c->filling;
        if(q) {
            uint32_t left=q->bytes-q->got;
            if(left && have) {
                if(have>left)have=left;
                memcpy(q->data+q->got,c->in+c->in_at,have);c->in_at+=have;q->got+=have;
            } else if(left) {
                int64_t n=pull(c->fd,q->data+q->got,left);
                if(n<0){leave(s,c);return;}
                if(!n)return;
                q->got+=(uint32_t)n;
            }
            if(q->got==q->bytes){c->filling=NULL;launch(s,c,q);}
            continue;
        }
        if(c->skip && have) {
            if(have>c->skip)have=c->skip;
            c->in_at+=have;c->skip-=have;
            continue;
        }
        if(have>=WIRE_HEAD && !c->skip) {
            verdict v=handle(s,c);
            if(v==STALL)c->stalled=1;
            if(v!=ON)return;
            continue;
        }
        if(have)memmove(c->in,c->in+c->in_at,have);
        c->in_at=0;c->in_have=have;
        int64_t n=pull(c->fd,c->in+have,IN_BYTES-have);
        if(n<0){leave(s,c);return;}
        if(!n)return;
        c->in_have+=(uint32_t)n;
    }
    c->more=1;
}
static void take_greeting(aios_service *s,connection *c) {
    int64_t n=pull(c->fd,c->greeting+c->in_have,sizeof(c->greeting)-c->in_have);
    if(n<0){leave(s,c);return;}
    c->in_have+=(uint32_t)n;
    if(c->in_have==sizeof(c->greeting))greet(s,c);
}
static void write_out(aios_service *s,connection *c) {
    int broken=0;
    (void)pthread_mutex_lock(&c->lock);
    if(c->ring_used) {
        uint32_t first=s->ring_bytes-c->ring_at;if(first>c->ring_used)first=c->ring_used;
        struct iovec v[2]={{c->ring+c->ring_at,first},{c->ring,c->ring_used-first}};
        struct msghdr m;memset(&m,0,sizeof(m));m.msg_iov=v;m.msg_iovlen=c->ring_used>first?2:1;
        ssize_t n=sendmsg(c->fd,&m,MSG_DONTWAIT|MSG_NOSIGNAL);
        if(n>0){c->ring_used-=(uint32_t)n;c->ring_at=(c->ring_at+(uint32_t)n)%s->ring_bytes;}
        else if(n<0 && errno!=EAGAIN && errno!=EINTR)broken=1;
    }
    if(!c->ring_used)c->writing=0;
    int room=c->ring_used<=s->config.answer_bytes/2;
    for(uint32_t i=0;i<s->config.calls && room && !broken;i++) {
        aios_call *q=&c->calls[i];
        if(!q->used || q==c->filling || !q->wants)continue;
        q->wants=0;(void)aios_async_resume(s->async,q->request);
    }
    (void)pthread_mutex_unlock(&c->lock);
    if(broken)leave(s,c);
}

/* --- the thread: everything else ----------------------------------------------- */
static void welcome_new(aios_service *s,uint64_t now) {
    for(int turn=0;turn<16;turn++) {
        int fd=accept4(s->listener,NULL,NULL,SOCK_CLOEXEC|SOCK_NONBLOCK);
        if(fd<0) {
            if(errno==EINTR || errno==ECONNABORTED)continue;
            /* Out of descriptors: they will still be there in a moment. */
            if(errno!=EAGAIN)s->listen_again=now+100*MS;
            return;
        }
        struct ucred who;socklen_t n=sizeof(who);
        ADD(connections,1);
        if(getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&who,&n)!=0 || (who.uid!=geteuid() && who.uid!=0)) {
            ADD(refused,1);(void)close(fd);continue;
        }
        connection *c=NULL;
        for(uint32_t i=0;i<s->config.connections && !c;i++)if(s->connections[i].at==VACANT)c=&s->connections[i];
        if(!c){ADD(refused,1);refuse(fd,AIOS_BUSY,"all connections of this service are taken");(void)close(fd);continue;}
        c->who=(aios_peer){who.uid,who.gid,who.pid,0,++s->next_connection};
        c->context=(aios_drone){0};c->filling=NULL;c->taken=c->skip=0;c->in_at=c->in_have=0;c->last_id=0;
        c->stalled=c->more=c->stopping=c->parted=c->unwanted=c->held=0;c->deadline=now+GREETING_NS;
        (void)pthread_mutex_lock(&c->lock);
        c->fd=fd;c->ring_at=c->ring_used=c->unfinished=0;c->writing=c->broken=0;
        (void)pthread_mutex_unlock(&c->lock);
        c->at=GREETING;atomic_fetch_add(&s->open,1);
    }
}
static void expire(aios_service *s,uint64_t now) {
    s->due=NEVER;
    for(uint32_t i=0;i<s->config.connections*s->config.calls;i++) {
        aios_call *q=&s->calls[i];
        if(!q->used || q==q->from->filling || atomic_load(&q->stop))continue;
        if(q->deadline<=now)ask_to_stop(s,q,AIOS_CALL_EXPIRED);
        else if(q->deadline<s->due)s->due=q->deadline;
    }
}
/* What time and earlier events have made due. Returns when to look again. */
static uint64_t housekeeping(aios_service *s,uint64_t now) {
    uint64_t next=NEVER;
    const int closing=atomic_load(&s->closing),cancel=atomic_load(&s->cancel);
    for(uint32_t i=0;i<s->config.connections;i++) {
        connection *c=&s->connections[i];
        if(c->at==GREETING && c->held)greet(s,c);           /* also the one who says no in the end */
        else if(c->at==GREETING && (closing || now>=c->deadline))leave(s,c);
        if(c->at==OPEN && (c->stalled || c->more))take_in(s,c);
        if(c->at==OPEN) {
            if(cancel && !c->stopping){c->stopping=1;stop_calls(s,c);}
            (void)pthread_mutex_lock(&c->lock);
            const int unsent=c->ring_used!=0,unfinished=c->unfinished!=0,broken=c->broken;
            (void)pthread_mutex_unlock(&c->lock);
            if(broken || (closing && (cancel?c->filling || !unfinished:!unfinished && !unsent))){c->stopping=0;leave(s,c);}
        }
        if(c->at==LEAVING && !c->taken && now>=c->deadline)conclude(s,c,now);
        if(c->at==OPEN && c->more)next=0;
        if((c->at==GREETING || (c->at==LEAVING && !c->taken)) && c->deadline<next)next=c->deadline;
        if(c->at==GREETING && c->held && now+HELD_NS<next)next=now+HELD_NS;
    }
    if(now>=s->due)expire(s,now);
    return s->due<next?s->due:next;
}
static void *attend(void *argument) {
    aios_service *s=argument;
    struct pollfd *p=calloc(s->config.connections+2,sizeof(*p));
    connection **of=calloc(s->config.connections+2,sizeof(*of));
    while(p && of) {
        if(atomic_load(&s->closing) && s->listener>=0) {
            (void)unlink(s->address.sun_path);(void)close(s->listener);s->listener=-1;
        }
        reap(s);
        uint64_t now=clock_of(s),next=housekeeping(s,now);
        nfds_t n=0;uint32_t open=0;
        p[n++]=(struct pollfd){s->bell,POLLIN,0};
        if(s->listener>=0) {
            if(now>=s->listen_again)p[n++]=(struct pollfd){s->listener,POLLIN,0};
            else if(s->listen_again<next)next=s->listen_again;
        }
        const nfds_t first=n;
        for(uint32_t i=0;i<s->config.connections;i++) {
            connection *c=&s->connections[i];
            open+=c->at!=VACANT;
            if(c->at!=GREETING && c->at!=OPEN)continue;
            (void)pthread_mutex_lock(&c->lock);
            p[n]=(struct pollfd){c->fd,(short)((c->stalled || c->held?0:POLLIN)|(c->writing?POLLOUT:0)),0};
            (void)pthread_mutex_unlock(&c->lock);
            of[n++]=c;
        }
        if(!open && s->listener<0)break;
        struct timespec pause;
        if(next!=NEVER) {
            uint64_t left=next>now?next-now:0;
            pause=(struct timespec){(time_t)(left/1000000000),(long)(left%1000000000)};
        }
        int rc=ppoll(p,n,next==NEVER?NULL:&pause,NULL);
        if(rc<=0)continue;
        now=clock_of(s);                   /* it may have slept for hours */
        if(p[0].revents){uint64_t rung;ssize_t got=read(s->bell,&rung,sizeof(rung));(void)got;}
        if(first>1 && p[1].revents)welcome_new(s,now);
        for(nfds_t i=first;i<n;i++) {
            connection *c=of[i];const short e=p[i].revents;
            if(!e)continue;
            if(c->held)leave(s,c);         /* only the end of it is reported */
            else if(c->at==GREETING)take_greeting(s,c);
            else {
                if(e&POLLOUT)write_out(s,c);
                if(c->at==OPEN && e&POLLIN)take_in(s,c);
                else if(c->at==OPEN && e&(POLLHUP|POLLERR|POLLNVAL))leave(s,c);
            }
        }
    }
    free(p);free(of);
    (void)pthread_mutex_lock(&s->lock);
    s->done=1;(void)pthread_cond_broadcast(&s->finished);
    (void)pthread_mutex_unlock(&s->lock);
    return NULL;
}

/* --- creation and end ------------------------------------------------------------ */
static int own_directory(const char *path) {
    struct stat x;
    if(mkdir(path,0700)!=0 && errno!=EEXIST)return 0;
    return lstat(path,&x)==0 && S_ISDIR(x.st_mode) && x.st_uid==geteuid() && !(x.st_mode&(S_IRWXG|S_IRWXO));
}
static int place(aios_service *s,const char *directory) {
    char d[sizeof(s->address.sun_path)],file[sizeof(d)+WIRE_NAME+8];
    int n;
    if(directory)n=*directory=='/'?snprintf(d,sizeof(d),"%s",directory):-1;
    else {
        const char *base=getenv("XDG_RUNTIME_DIR");
        n=base && *base=='/'?snprintf(d,sizeof(d),"%s/aios",base):-1;
        if(n<0 || (size_t)n>=sizeof(d) || !own_directory(d))return AIOS_REFUSED;
        n=snprintf(d,sizeof(d),"%s/aios/services",base);
    }
    if(n<0 || (size_t)n>=sizeof(d) || !own_directory(d))return AIOS_REFUSED;
    n=snprintf(s->address.sun_path,sizeof(s->address.sun_path),"%s/%s.sock",d,s->name);
    if(n<0 || (size_t)n>=sizeof(s->address.sun_path)){s->address.sun_path[0]=0;return AIOS_REFUSED;}
    /* Whoever holds the lock has the name, and whatever socket is there is a remnant. The
       kernel lets it go when its process ends, however that happens. */
    (void)snprintf(file,sizeof(file),"%s/%s.lock",d,s->name);
    s->lock_file=open(file,O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    if(s->lock_file<0){s->address.sun_path[0]=0;return AIOS_REFUSED;}
    if(flock(s->lock_file,LOCK_EX|LOCK_NB)!=0){s->address.sun_path[0]=0;return errno==EWOULDBLOCK?AIOS_BUSY:AIOS_INTERNAL;}
    (void)unlink(s->address.sun_path);
    return AIOS_OK;
}
static int start(aios_service *s) {
    s->address.sun_family=AF_UNIX;
    s->listener=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
    if(s->listener<0 || bind(s->listener,(struct sockaddr*)&s->address,sizeof(s->address))!=0 ||
       chmod(s->address.sun_path,0600)!=0 || listen(s->listener,64)!=0)return AIOS_INTERNAL;
    sigset_t all,before;                   /* signals are for the threads of the application */
    (void)sigfillset(&all);
    if(pthread_sigmask(SIG_SETMASK,&all,&before)!=0)return AIOS_INTERNAL;
    int failed=pthread_create(&s->thread,NULL,attend,s);
    (void)pthread_sigmask(SIG_SETMASK,&before,NULL);
    return failed?AIOS_INTERNAL:AIOS_OK;
}
static void dispose(aios_service *s,int started) {
    if(!started && s->address.sun_path[0])(void)unlink(s->address.sun_path);
    if(s->listener>=0)(void)close(s->listener);
    if(s->bell>=0)(void)close(s->bell);
    if(s->lock_file>=0)(void)close(s->lock_file);
    for(uint32_t i=0;s->connections && i<s->config.connections;i++)(void)pthread_mutex_destroy(&s->connections[i].lock);
    (void)pthread_cond_destroy(&s->finished);(void)pthread_mutex_destroy(&s->lock);
    free(s->calls);free(s->connections);free(s);
}
static int settle(aios_service_config *c) {
    if(!c->connections)c->connections=8;
    if(!c->calls)c->calls=4;
    if(!c->message_bytes)c->message_bytes=65536;
    if(!c->serve || c->connections>256 || c->calls>64 || c->message_bytes>AIOS_SERVICE_MESSAGE_MAX ||
       (c->answer_bytes && c->answer_bytes/2<c->message_bytes) || c->answer_bytes>(UINT32_C(1)<<30) ||
       c->flags&~AIOS_SERVICE_ORDERED || c->reserved || c->private_bytes>(UINT64_C(1)<<48))return 0;
    /* Two whole frames, also for what the service itself has to say. */
    const uint32_t least=2*(WIRE_HEAD+(c->message_bytes>WIRE_WELCOME_BYTES?c->message_bytes:WIRE_WELCOME_BYTES));
    if(!c->answer_bytes)c->answer_bytes=2*least;
    if(c->answer_bytes<least)c->answer_bytes=least;
    return 1;
}
int aios_service_create(const aios_instance_parts *p,const aios_service_config *c,aios_service **out) {
    if(out)*out=NULL;
    if(!p || !c || !out || !p->platform || !p->platform->monotonic_ns || !p->threads || !p->authority || !p->memory || !p->pool ||
       !c->name || !wire_valid_name(c->name) || (c->title && (!*c->title || strlen(c->title)>AIOS_SERVICE_TITLE_MAX)))return AIOS_INVALID;
    aios_service_config settled=*c;
    if(!settle(&settled))return AIOS_INVALID;
    aios_service *s=calloc(1,sizeof(*s));if(!s)return AIOS_NOMEM;
    pthread_condattr_t monotonic;
    if(pthread_mutex_init(&s->lock,NULL)!=0){free(s);return AIOS_INTERNAL;}
    if(pthread_condattr_init(&monotonic)!=0){(void)pthread_mutex_destroy(&s->lock);free(s);return AIOS_INTERNAL;}
    (void)pthread_condattr_setclock(&monotonic,CLOCK_MONOTONIC);
    int rc=pthread_cond_init(&s->finished,&monotonic);
    (void)pthread_condattr_destroy(&monotonic);
    if(rc!=0){(void)pthread_mutex_destroy(&s->lock);free(s);return AIOS_INTERNAL;}
    s->config=settled;s->platform=*p->platform;s->authority=p->authority;s->memory=p->memory;s->fms=p->fms;
    s->lock_file=s->listener=s->bell=-1;s->due=NEVER;
    strcpy(s->name,c->name);strcpy(s->title,c->title?c->title:c->name);
    s->config.name=s->name;s->config.title=s->title;s->config.directory=NULL;
    s->stride=(settled.message_bytes+63)/64*64;s->ring_bytes=settled.answer_bytes+settled.calls*WIRE_HEAD;
    const uint32_t all=settled.connections*settled.calls;
    connection *list=calloc(settled.connections,sizeof(*list));
    s->calls=calloc(all,sizeof(*s->calls));
    rc=AIOS_NOMEM;
    if(!list || !s->calls){free(list);goto fail;}
    for(uint32_t i=0;i<settled.connections;i++) {
        list[i].fd=-1;list[i].calls=&s->calls[i*settled.calls];
        (void)pthread_mutex_init(&list[i].lock,NULL);
    }
    s->connections=list;
    for(uint32_t i=0;i<all;i++){s->calls[i].owner=s;s->calls[i].from=&list[i/settled.calls];}
    /* Otherwise every peer would be turned away, and only they would hear why. */
    aios_memory_stats m;
    rc=aios_memory_get_stats(s->memory,&m);if(rc!=AIOS_OK)goto fail;
    if(buffers_of(s)+settled.private_bytes>m.capacity_bytes)goto fail_memory;
    rc=AIOS_INTERNAL;
    s->bell=eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK);if(s->bell<0)goto fail;
    rc=place(s,c->directory);if(rc!=AIOS_OK)goto fail;
    rc=aios_async_create(p->threads,&(aios_async_config){.capacity=all,.notify=ring_bell,.user=s},p->pool,&s->async);
    if(rc!=AIOS_OK)goto fail;
    rc=start(s);if(rc!=AIOS_OK)goto fail;
    *out=s;return AIOS_OK;
fail_memory:
    rc=AIOS_NOMEM;
fail:
    if(s->async){(void)aios_async_close(s->async,AIOS_POOL_CANCEL);(void)aios_async_destroy(s->async);}
    dispose(s,0);
    return rc;
}
int aios_service_get_state(aios_service *s,aios_service_state *out) {
    if(!s || !out)return AIOS_INVALID;
    *out=state_of(s);return AIOS_OK;
}
int aios_service_get_stats(aios_service *s,aios_service_stats *out) {
    if(!s || !out)return AIOS_INVALID;
#define GET(what) atomic_load_explicit(&s->count.what,memory_order_relaxed)
    *out=(aios_service_stats){GET(connections),GET(refused),GET(closed),GET(calls),GET(ended[AIOS_CALL_DONE]),
        GET(ended[AIOS_CALL_FAILED]),GET(ended[AIOS_CALL_CANCELLED]),GET(ended[AIOS_CALL_EXPIRED]),GET(calls_refused),
        GET(pieces),GET(bytes_in),GET(bytes_out),GET(held_back),GET(violations)};
#undef GET
    return AIOS_OK;
}
int aios_service_close(aios_service *s,int cancel,uint64_t timeout_ns) {
    if(!s)return AIOS_INVALID;
    struct timespec until;
    if(clock_gettime(CLOCK_MONOTONIC,&until)!=0)return AIOS_INTERNAL;
    if(timeout_ns>UINT64_C(1000000000000000000))timeout_ns=UINT64_C(1000000000000000000);
    const uint64_t nanoseconds=(uint64_t)until.tv_nsec+timeout_ns%1000000000;
    until.tv_sec+=(time_t)(timeout_ns/1000000000+nanoseconds/1000000000);until.tv_nsec=(long)(nanoseconds%1000000000);
    if(!s->joined) {
        if(cancel)atomic_store(&s->cancel,1);
        atomic_store(&s->closing,1);ring_bell(s);
        if(pthread_mutex_lock(&s->lock)!=0)return AIOS_INTERNAL;
        while(!s->done && pthread_cond_timedwait(&s->finished,&s->lock,&until)==0){}
        const int done=s->done;
        (void)pthread_mutex_unlock(&s->lock);
        if(!done)return AIOS_BUSY;
        if(pthread_join(s->thread,NULL)!=0)return AIOS_INTERNAL;
        s->joined=1;
    }
    /* A lane may still be on its way out of the last notification. */
    int rc=aios_async_close(s->async,AIOS_POOL_CANCEL);
    for(;rc==AIOS_OK && (rc=aios_async_destroy(s->async))==AIOS_BUSY;) {
        struct timespec now;
        if(clock_gettime(CLOCK_MONOTONIC,&now)!=0 || now.tv_sec>until.tv_sec ||
           (now.tv_sec==until.tv_sec && now.tv_nsec>=until.tv_nsec))return AIOS_BUSY;
        (void)nanosleep(&(struct timespec){0,50000},NULL);
        rc=AIOS_OK;
    }
    if(rc!=AIOS_OK)return rc;
    dispose(s,1);
    return AIOS_OK;
}
