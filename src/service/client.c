/* The using side of a local service. Needs nothing of the runtime but its header, so a
 * program can also compile this file into itself. */
#define _GNU_SOURCE
#include "aios/client.h"
#include "wire.h"
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define SECOND UINT64_C(1000000000)
struct aios_client {
    int fd,watch;                          /* watch: an epoll set of fd, which next and event loops wait for */
    aios_service_info info;
    pthread_mutex_t lock;                  /* for all of this block */
    uint64_t last_id,*open;uint32_t unfinished;                     /* calls whose end has not been delivered */
    int asked,lost,writing;
    unsigned char *out;uint32_t out_at,out_have;                    /* rest of a frame the socket did not take */

    unsigned char *in;uint32_t in_size,in_at,in_have,consumed;      /* of whoever calls next */
    aios_service_state state;
};

static uint64_t now(void){struct timespec t;(void)clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*SECOND+(uint64_t)t.tv_nsec;}
static uint64_t after(uint64_t ns){uint64_t t=now();return ns>UINT64_MAX-t?UINT64_MAX:t+ns;}
/* 0: the time is over. */
static int await(int fd,short what,uint64_t until) {
    for(;;) {
        uint64_t t=now(),left=until>t?until-t:0;
        struct timespec pause={(time_t)(left/SECOND),(long)(left%SECOND)};
        struct pollfd p={fd,what,0};
        int rc=ppoll(&p,1,until==UINT64_MAX?NULL:&pause,NULL);
        if(rc>=0)return rc;
        if(errno!=EINTR)return 1;          /* the next operation says what is wrong */
    }
}
static int complain(char *error,size_t size,int rc,const char *format,...) {
    if(error && size){va_list v;va_start(v,format);(void)vsnprintf(error,size,format,v);va_end(v);}
    return rc;
}

/* --- connecting ------------------------------------------------------------- */
static int find(const aios_client_config *c,struct sockaddr_un *a) {
    int n=-1;
    memset(a,0,sizeof(*a));a->sun_family=AF_UNIX;
    if(c->service[0]=='/')n=snprintf(a->sun_path,sizeof(a->sun_path),"%s",c->service);
    else if(!wire_valid_name(c->service))return AIOS_INVALID;
    else if(c->directory)n=snprintf(a->sun_path,sizeof(a->sun_path),"%s/%s.sock",c->directory,c->service);
    else {
        const char *base=getenv("XDG_RUNTIME_DIR");
        if(base && *base=='/')n=snprintf(a->sun_path,sizeof(a->sun_path),"%s/aios/services/%s.sock",base,c->service);
    }
    return n<0 || (size_t)n>=sizeof(a->sun_path)?AIOS_REFUSED:AIOS_OK;
}
static int receive_all(int fd,unsigned char *to,size_t n,uint64_t until) {
    for(size_t got=0;got<n;) {
        ssize_t r=recv(fd,to+got,n-got,MSG_DONTWAIT);
        if(r>0){got+=(size_t)r;continue;}
        if(r==0 || (errno!=EAGAIN && errno!=EINTR))return AIOS_REFUSED;
        if(errno==EAGAIN && !await(fd,POLLIN,until))return AIOS_BUSY;
    }
    return AIOS_OK;
}
static void text_of(char *to,size_t size,const unsigned char *from) {
    memcpy(to,from,size);to[size-1]=0;
    for(;*to;to++)if((unsigned char)*to<' ' || *to==127)*to='?';    /* it may end on a terminal */
}
static aios_service_state state_of(const unsigned char *p) {
    return (aios_service_state){wire_get32(p),wire_get32(p+4),wire_get32(p+8),wire_get32(p+12),wire_get32(p+16),0};
}
static int greet(int fd,uint32_t piece,uint64_t until,aios_service_info *out,char *error,size_t size) {
    unsigned char m[WIRE_HEAD+WIRE_WELCOME_BYTES>WIRE_HEAD+WIRE_REFUSE_MAX?WIRE_HEAD+WIRE_WELCOME_BYTES:WIRE_HEAD+WIRE_REFUSE_MAX];
    wire_put_head(m,&(wire_head){WIRE_HELLO_BYTES,WIRE_HELLO,0,0,0});
    wire_put32(m+WIRE_HEAD,WIRE_MAGIC);wire_put32(m+WIRE_HEAD+4,1);wire_put32(m+WIRE_HEAD+8,AIOS_SERVICE_PROTOCOL);
    wire_put32(m+WIRE_HEAD+12,piece);
    /* It fits into an empty socket. If the service has turned us away already, sending
       fails and its reason can still be read. */
    (void)!send(fd,m,WIRE_HEAD+WIRE_HELLO_BYTES,MSG_NOSIGNAL);
    int rc=receive_all(fd,m,WIRE_HEAD,until);
    if(rc!=AIOS_OK)return complain(error,size,rc,rc==AIOS_BUSY?"the service did not answer in time":"the service closed the connection");
    const wire_head h=wire_get_head(m);
    if((h.type!=WIRE_WELCOME || h.bytes!=WIRE_WELCOME_BYTES) && (h.type!=WIRE_REFUSE || h.bytes<12 || h.bytes>WIRE_REFUSE_MAX))
        return complain(error,size,AIOS_FOREIGN,"what listens there is not an AIOS service");
    const unsigned char *b=m+WIRE_HEAD;
    rc=receive_all(fd,m+WIRE_HEAD,h.bytes,until);
    if(rc!=AIOS_OK || wire_get32(b)!=WIRE_MAGIC)return complain(error,size,rc!=AIOS_OK?rc:AIOS_FOREIGN,"the service did not finish its greeting");
    if(h.type==WIRE_REFUSE) {
        char words[WIRE_REFUSE_MAX+1];
        memcpy(words,b+12,h.bytes-12);words[h.bytes-12]=0;text_of(words,h.bytes-11,(unsigned char*)words);
        const int why=(int)h.value;
        if(why==AIOS_FOREIGN)return complain(error,size,why,"%s (it speaks versions %u to %u, this program %u)",words,
            wire_get32(b+4),wire_get32(b+8),AIOS_SERVICE_PROTOCOL);
        return complain(error,size,why==AIOS_BUSY?AIOS_BUSY:AIOS_REFUSED,"%s",words);
    }
    memset(out,0,sizeof(*out));
    out->protocol=wire_get32(b+4);out->message_bytes=wire_get32(b+8);out->piece_bytes=wire_get32(b+12);out->calls=wire_get32(b+16);
    out->capabilities=wire_get64(b+24);out->state=state_of(b+32);
    const unsigned char *names=b+32+WIRE_STATE_BYTES;
    text_of(out->name,sizeof(out->name),names);text_of(out->title,sizeof(out->title),names+WIRE_NAME);
    text_of(out->software,sizeof(out->software),names+WIRE_NAME+WIRE_TITLE);
    if(out->protocol!=AIOS_SERVICE_PROTOCOL || !out->message_bytes || out->message_bytes>AIOS_SERVICE_MESSAGE_MAX ||
       !out->piece_bytes || out->piece_bytes>AIOS_SERVICE_MESSAGE_MAX || (piece && out->piece_bytes>piece) || !out->calls || out->calls>64)
        return complain(error,size,AIOS_FOREIGN,"the greeting of the service makes no sense");
    return AIOS_OK;
}
int aios_client_connect(const aios_client_config *c,aios_client **out,char *error,size_t size) {
    if(out)*out=NULL;
    if(error && size)*error=0;
    if(!c || !out || !c->service || c->reserved || c->piece_bytes>AIOS_SERVICE_MESSAGE_MAX)return AIOS_INVALID;
    struct sockaddr_un a;
    int rc=find(c,&a);
    if(rc!=AIOS_OK)return complain(error,size,rc,rc==AIOS_INVALID?"not a name of a service: %s":"no place for sockets, or its path is too long: %s",c->service);
    const uint64_t until=after(c->timeout_ns?c->timeout_ns:5*SECOND);
    int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
    if(fd<0)return complain(error,size,AIOS_INTERNAL,"no socket: %s",strerror(errno));
    /* Many at once: a full queue is a matter of moments. */
    while(connect(fd,(struct sockaddr*)&a,sizeof(a))!=0) {
        if(errno==EINTR)continue;
        if(errno!=EAGAIN || now()>=until) {
            rc=errno==EAGAIN?AIOS_BUSY:AIOS_REFUSED;
            (void)complain(error,size,rc,"no service answers at %s: %s",a.sun_path,strerror(errno));
            (void)close(fd);return rc;
        }
        (void)nanosleep(&(struct timespec){0,2000000},NULL);
    }
    struct ucred who;socklen_t n=sizeof(who);
    aios_client *k=NULL;
    if(getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&who,&n)!=0 || (who.uid!=geteuid() && who.uid!=0))
        rc=complain(error,size,AIOS_FOREIGN,"the service at %s belongs to another user",a.sun_path);
    else if(!(k=calloc(1,sizeof(*k))))rc=AIOS_NOMEM;
    else rc=greet(fd,c->piece_bytes,until,&k->info,error,size);
    if(rc==AIOS_OK) {
        k->in_size=WIRE_HEAD+(k->info.piece_bytes>4096?k->info.piece_bytes:4096);
        k->in=malloc(k->in_size);k->out=malloc(WIRE_HEAD+(size_t)k->info.message_bytes);
        k->open=calloc(k->info.calls,sizeof(*k->open));
        if(!k->in || !k->out || !k->open)rc=AIOS_NOMEM;
        else if((k->watch=epoll_create1(EPOLL_CLOEXEC))<0)rc=AIOS_INTERNAL;
        else if(epoll_ctl(k->watch,EPOLL_CTL_ADD,fd,&(struct epoll_event){.events=EPOLLIN})!=0 ||
                pthread_mutex_init(&k->lock,NULL)!=0){(void)close(k->watch);rc=AIOS_INTERNAL;}
    }
    if(rc!=AIOS_OK) {
        if(k){free(k->in);free(k->out);free(k->open);free(k);}
        (void)close(fd);return rc;
    }
    k->fd=fd;*out=k;return AIOS_OK;
}
int aios_client_describe(const aios_client *k,aios_service_info *out) {
    if(!k || !out)return AIOS_INVALID;
    *out=k->info;return AIOS_OK;
}
int aios_client_descriptor(const aios_client *k,int *out) {
    if(!k || !out)return AIOS_INVALID;
    *out=k->watch;return AIOS_OK;
}

/* --- sending; the lock is held ------------------------------------------------- */
/* While a rest is left, whoever waits for events is also woken to send it. */
static void set_writing(aios_client *k,int on) {
    if(k->writing!=on)(void)epoll_ctl(k->watch,EPOLL_CTL_MOD,k->fd,&(struct epoll_event){.events=on?EPOLLIN|EPOLLOUT:EPOLLIN});
    k->writing=on;
}
/* The rest of the last frame. AIOS_BUSY: not all of it in time. */
static int flush(aios_client *k,uint64_t until) {
    while(k->out_have) {
        ssize_t n=send(k->fd,k->out+k->out_at,k->out_have,MSG_DONTWAIT|MSG_NOSIGNAL);
        if(n>=0){k->out_at+=(uint32_t)n;k->out_have-=(uint32_t)n;continue;}
        if(errno==EINTR)continue;
        if(errno!=EAGAIN){k->out_have=0;set_writing(k,0);return AIOS_REFUSED;}
        if(!await(k->fd,POLLOUT,until)){set_writing(k,1);return AIOS_BUSY;}
    }
    set_writing(k,0);
    return AIOS_OK;
}
/* All or nothing as far as the caller can tell: what the socket does not take is kept. */
static int send_frame(aios_client *k,const wire_head *h,const void *data,uint64_t until) {
    int rc=flush(k,until);if(rc!=AIOS_OK)return rc;
    unsigned char head[WIRE_HEAD];wire_put_head(head,h);
    const uint32_t all=WIRE_HEAD+h->bytes;
    for(;;) {
        struct iovec v[2]={{head,WIRE_HEAD},{(void*)(uintptr_t)data,h->bytes}};
        struct msghdr m;memset(&m,0,sizeof(m));m.msg_iov=v;m.msg_iovlen=h->bytes?2:1;
        ssize_t n=sendmsg(k->fd,&m,MSG_DONTWAIT|MSG_NOSIGNAL);
        if(n<0 && errno==EINTR)continue;
        if(n<0 && errno!=EAGAIN)return AIOS_REFUSED;
        if(n<0){if(await(k->fd,POLLOUT,until))continue;return AIOS_BUSY;}
        uint32_t sent=(uint32_t)n;k->out_at=0;k->out_have=all-sent;
        if(sent<WIRE_HEAD){memcpy(k->out,head+sent,WIRE_HEAD-sent);if(h->bytes)memcpy(k->out+WIRE_HEAD-sent,data,h->bytes);}
        else if(k->out_have)memcpy(k->out,(const unsigned char*)data+(sent-WIRE_HEAD),k->out_have);
        /* Push it out while there is time; the rest goes with the next call of anything. */
        (void)flush(k,until);
        return AIOS_OK;
    }
}
int aios_client_call(aios_client *k,uint32_t operation,const void *data,size_t bytes,uint64_t timeout_ns,uint64_t *id) {
    if(id)*id=0;
    if(!k || !id || (bytes && !data) || bytes>k->info.message_bytes)return AIOS_INVALID;
    if(pthread_mutex_lock(&k->lock)!=0)return AIOS_INTERNAL;
    int rc=k->lost?AIOS_REFUSED:k->unfinished>=k->info.calls?AIOS_BUSY:
        send_frame(k,&(wire_head){(uint32_t)bytes,WIRE_CALL,k->last_id+1,operation,0},data,timeout_ns?after(timeout_ns):0);
    if(rc==AIOS_OK){*id=++k->last_id;k->open[k->unfinished++]=*id;}
    (void)pthread_mutex_unlock(&k->lock);
    return rc;
}
static int control(aios_client *k,uint32_t type,uint64_t id) {
    /* Small: it finds room unless the service has stopped reading altogether. */
    return send_frame(k,&(wire_head){0,type,id,0,0},NULL,after(SECOND));
}
int aios_client_cancel(aios_client *k,uint64_t id) {
    if(!k)return AIOS_INVALID;
    if(pthread_mutex_lock(&k->lock)!=0)return AIOS_INTERNAL;
    int rc=!id || id>k->last_id?AIOS_FOREIGN:AIOS_STALE;
    for(uint32_t i=0;i<k->unfinished;i++)if(k->open[i]==id)rc=k->lost?AIOS_REFUSED:control(k,WIRE_CANCEL,id);
    (void)pthread_mutex_unlock(&k->lock);
    return rc;
}
int aios_client_ask(aios_client *k) {
    if(!k)return AIOS_INVALID;
    if(pthread_mutex_lock(&k->lock)!=0)return AIOS_INTERNAL;
    int rc=k->lost?AIOS_REFUSED:k->asked?AIOS_BUSY:control(k,WIRE_ASK,0);
    if(rc==AIOS_OK)k->asked=1;
    (void)pthread_mutex_unlock(&k->lock);
    return rc;
}

/* --- receiving ------------------------------------------------------------------- */
/* 1: *e is the next event. 0: the frame is not complete yet. -1: nonsense. */
static int parse(aios_client *k,aios_client_event *e) {
    if(k->in_have-k->in_at<WIRE_HEAD)return 0;
    const unsigned char *p=k->in+k->in_at;
    const wire_head h=wire_get_head(p);
    if(h.type!=WIRE_PIECE && h.type!=WIRE_END && h.type!=WIRE_STATE)return -1;          /* a refusal, too: the end */
    if(h.bytes>(h.type==WIRE_PIECE?k->info.piece_bytes:h.type==WIRE_STATE?WIRE_STATE_BYTES:0))return -1;
    if(k->in_have-k->in_at<WIRE_HEAD+h.bytes)return 0;
    if(h.type==WIRE_END && h.value>AIOS_CALL_REFUSED)return -1;      /* before the call counts as ended */
    int known=0;
    if(pthread_mutex_lock(&k->lock)!=0)return -1;
    if(h.type==WIRE_STATE){known=k->asked && h.bytes==WIRE_STATE_BYTES;k->asked=0;}
    else for(uint32_t i=0;i<k->unfinished;i++)
        if(k->open[i]==h.id) {
            known=1;
            if(h.type==WIRE_END)k->open[i]=k->open[--k->unfinished];
            break;
        }
    (void)pthread_mutex_unlock(&k->lock);
    if(!known)return -1;
    memset(e,0,sizeof(*e));e->id=h.id;
    if(h.type==WIRE_PIECE){e->type=AIOS_CLIENT_PIECE;e->kind=h.value;e->data=p+WIRE_HEAD;e->bytes=h.bytes;}
    else if(h.type==WIRE_END){e->type=AIOS_CLIENT_END;e->outcome=h.value;e->code=(int32_t)h.extra;}
    else {k->state=state_of(p+WIRE_HEAD);e->type=AIOS_CLIENT_STATE;e->data=&k->state;e->bytes=sizeof(k->state);}
    k->consumed=WIRE_HEAD+h.bytes;
    return 1;
}
/* The connection is over: every call that has no end gets one. */
static int lose(aios_client *k,aios_client_event *e) {
    if(pthread_mutex_lock(&k->lock)!=0)return AIOS_INTERNAL;
    if(!k->lost){k->lost=1;(void)shutdown(k->fd,SHUT_RDWR);}
    int rc=AIOS_REFUSED;
    if(k->unfinished) {
        memset(e,0,sizeof(*e));
        e->id=k->open[0];e->type=AIOS_CLIENT_END;e->outcome=AIOS_CALL_LOST;
        k->open[0]=k->open[--k->unfinished];
        rc=AIOS_OK;
    }
    (void)pthread_mutex_unlock(&k->lock);
    return rc;
}
int aios_client_next(aios_client *k,uint64_t timeout_ns,aios_client_event *e) {
    if(e)memset(e,0,sizeof(*e));
    if(!k || !e)return AIOS_INVALID;
    k->in_at+=k->consumed;k->consumed=0;
    const uint64_t until=timeout_ns?after(timeout_ns):0;
    for(;;) {
        int over;
        if(pthread_mutex_lock(&k->lock)!=0)return AIOS_INTERNAL;
        over=k->lost;
        if(!over)(void)flush(k,0);
        (void)pthread_mutex_unlock(&k->lock);
        if(over)return lose(k,e);
        int rc=parse(k,e);
        if(rc>0)return AIOS_OK;
        if(rc<0)return lose(k,e);
        if(k->in_at){k->in_have-=k->in_at;memmove(k->in,k->in+k->in_at,k->in_have);k->in_at=0;}
        ssize_t n=recv(k->fd,k->in+k->in_have,k->in_size-k->in_have,MSG_DONTWAIT);
        if(n>0){k->in_have+=(uint32_t)n;continue;}
        if(n==0 || (errno!=EAGAIN && errno!=EINTR))return lose(k,e);
        if(errno==EINTR)continue;
        if(!timeout_ns || !await(k->watch,POLLIN,until))return AIOS_BUSY;
    }
}
int aios_client_close(aios_client *k) {
    if(!k)return AIOS_INVALID;
    (void)close(k->watch);(void)close(k->fd);
    (void)pthread_mutex_destroy(&k->lock);
    free(k->in);free(k->out);free(k->open);free(k);
    return AIOS_OK;
}
