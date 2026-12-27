/* Frames over two byte streams. The state of a direction is a count of bytes. */
#include "internal.h"
#include "link.h"
#include <string.h>

/* The length, its payload, and some for a peer that writes in pieces. */
#define READS 8

static uint32_t length_of(const unsigned char *p) {
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static void bump(uint64_t *c,uint64_t n){*c=n>UINT64_MAX-*c?UINT64_MAX:*c+n;}
int aios_link_valid(const aios_link_config *c,const aios_link_io *io) {
    return c && io && io->read && io->write && c->payload_min && c->payload_min<=c->payload_max &&
           c->payload_max<=AIOS_LINK_FRAME_MAX-AIOS_LINK_PREFIX;
}
void aios_link_init(aios_link *l,const aios_link_config *c,const aios_link_io *io,unsigned char *storage) {
    memset(l,0,sizeof(*l));
    l->config=*c;l->io=*io;l->in=storage;l->out=storage+AIOS_LINK_PREFIX+c->payload_max;
}
int aios_link_create(const aios_link_config *c,const aios_link_io *io,aios_link **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!aios_link_valid(c,io))return AIOS_INVALID;
    aios_link *l=AIOS_CALLOC(1,sizeof(*l)+2*((size_t)AIOS_LINK_PREFIX+c->payload_max));
    if(!l)return AIOS_NOMEM;
    aios_link_init(l,c,io,(unsigned char*)(l+1));
    *out=l;return AIOS_OK;
}
void aios_link_destroy(aios_link *l){if(l)AIOS_FREE(l);}
void aios_link_end(aios_link *l,uint32_t condition) {
    if(l->status.condition==AIOS_LINK_OPEN)l->status.condition=condition;
    l->no_input=l->no_output=1;
    l->status.stored=0;
    if(!l->status.arrived)l->have=0;
    l->status.partial_bytes=0;
}
void aios_link_close(aios_link *l){if(l)aios_link_end(l,AIOS_LINK_CLOSED);}

static void put(aios_link *l) {
    uint32_t done=0;
    int rc=l->io.write(l->io.context,l->out,l->out_bytes,&done);
    if(rc==AIOS_BUSY || (rc==AIOS_OK && !done)){bump(&l->status.later,1);return;}
    if(rc==AIOS_OK && done==l->out_bytes) {
        l->status.stored=0;bump(&l->status.sent,1);bump(&l->status.sent_bytes,done);
    } else if(rc==AIOS_LOST) {
        /* It may have written something before it went. */
        l->status.condition=AIOS_LINK_HUNG_UP;
        l->no_output=1;l->status.stored=0;
    } else aios_link_end(l,rc==AIOS_OK?AIOS_LINK_SHORT_WRITE:AIOS_LINK_FAILED);
}
int aios_link_send(aios_link *l,const void *payload,uint32_t bytes,uint64_t now,uint64_t deadline) {
    if(!l || !payload || bytes<l->config.payload_min || bytes>l->config.payload_max ||
       (deadline && deadline<=now))return AIOS_INVALID;
    if(l->no_output)return AIOS_LOST;
    if(l->status.stored){bump(&l->status.refused,1);return AIOS_BUSY;}
    for(int i=0;i<4;i++)l->out[i]=(unsigned char)(bytes>>8*i);
    memcpy(l->out+AIOS_LINK_PREFIX,payload,bytes);
    l->out_bytes=AIOS_LINK_PREFIX+bytes;l->deadline_ns=deadline;
    l->status.stored=1;
    put(l);
    return l->no_output?AIOS_LOST:AIOS_OK;
}
/* Asks for no more than what is missing of this frame, so that the next one stays where it is. */
static void get(aios_link *l,uint64_t now) {
    for(int i=0;i<READS;i++) {
        uint32_t whole=l->have<AIOS_LINK_PREFIX?AIOS_LINK_PREFIX:AIOS_LINK_PREFIX+length_of(l->in),done=0;
        uint32_t missing=whole-l->have;
        int rc=l->io.read(l->io.context,l->in+l->have,missing,&done);
        if(rc==AIOS_BUSY)break;
        if(rc!=AIOS_OK || done>missing){aios_link_end(l,AIOS_LINK_FAILED);return;}
        if(!done){aios_link_end(l,l->have?AIOS_LINK_TRUNCATED:AIOS_LINK_HUNG_UP);return;}
        if(!l->have)l->begun_ns=now;
        l->have+=done;
        if(l->have==AIOS_LINK_PREFIX) {
            uint32_t n=length_of(l->in);
            if(n<l->config.payload_min || n>l->config.payload_max){aios_link_end(l,AIOS_LINK_BAD_LENGTH);return;}
        } else if(l->have>AIOS_LINK_PREFIX && l->have==AIOS_LINK_PREFIX+length_of(l->in)) {
            l->status.arrived=1;l->status.partial_bytes=0;
            bump(&l->status.received,1);bump(&l->status.received_bytes,l->have);
            return;
        }
    }
    l->status.partial_bytes=l->have;
    if(l->have && l->config.frame_ns && now>=l->begun_ns && now-l->begun_ns>=l->config.frame_ns)
        aios_link_end(l,AIOS_LINK_TOO_SLOW);
}
int aios_link_service(aios_link *l,uint64_t now) {
    if(!l)return AIOS_INVALID;
    if(l->status.stored) {
        if(l->deadline_ns && now>=l->deadline_ns){l->status.stored=0;bump(&l->status.expired,1);}
        else put(l);
    }
    if(!l->no_input && !l->status.arrived)get(l,now);
    return l->status.condition==AIOS_LINK_OPEN || !l->no_input || l->status.arrived?AIOS_OK:AIOS_LOST;
}
int aios_link_receive(aios_link *l,void *payload,uint32_t capacity,uint32_t *bytes) {
    if(bytes)*bytes=0;
    if(!l || !bytes || (!payload && capacity))return AIOS_INVALID;
    if(!l->status.arrived)return l->no_input?AIOS_LOST:AIOS_BUSY;
    uint32_t n=l->have-AIOS_LINK_PREFIX;
    *bytes=n;
    if(n>capacity)return AIOS_NOMEM;
    memcpy(payload,l->in+AIOS_LINK_PREFIX,n);
    l->status.arrived=0;l->have=0;
    return AIOS_OK;
}
int aios_link_get_status(const aios_link *l,aios_link_status *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!l || !out)return AIOS_INVALID;
    *out=l->status;return AIOS_OK;
}
