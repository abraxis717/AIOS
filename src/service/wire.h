/* The protocol of local services, version 1; docs/local-services.md. Internal. */
#ifndef AIOS_SERVICE_WIRE_H
#define AIOS_SERVICE_WIRE_H
#include <stdint.h>
#include <string.h>
#define WIRE_MAGIC UINT32_C(0x534f4941)    /* "AIOS" */
#define WIRE_HEAD 24
enum {
    WIRE_HELLO=1,                          /* peer: magic, lowest, highest version, piece bytes */
    WIRE_WELCOME=2,                        /* service: WIRE_WELCOME_BYTES below; value: version */
    WIRE_REFUSE=3,                         /* service: value: status; magic, lowest, highest, words */
    WIRE_CALL=4,                           /* peer: id, value: operation, message */
    WIRE_CANCEL=5,                         /* peer: id */
    WIRE_PIECE=6,                          /* service: id, value: kind, data */
    WIRE_END=7,                            /* service: id, value: outcome, extra: code */
    WIRE_ASK=8,                            /* peer */
    WIRE_STATE=9                           /* service: six numbers */
};
#define WIRE_HELLO_BYTES 16
#define WIRE_STATE_BYTES 24
#define WIRE_NAME 33
#define WIRE_TITLE 65
#define WIRE_SOFTWARE 30
#define WIRE_WELCOME_BYTES (32+WIRE_STATE_BYTES+WIRE_NAME+WIRE_TITLE+WIRE_SOFTWARE)
#define WIRE_REFUSE_MAX (12+160)
/* Head: bytes after it, type, 0, id, value, extra; all little-endian. */
typedef struct {uint32_t bytes,type;uint64_t id;uint32_t value,extra;} wire_head;

static inline void wire_put32(unsigned char *p,uint32_t v){for(int i=0;i<4;i++)p[i]=(unsigned char)(v>>(8*i));}
static inline uint32_t wire_get32(const unsigned char *p){return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static inline void wire_put64(unsigned char *p,uint64_t v){wire_put32(p,(uint32_t)v);wire_put32(p+4,(uint32_t)(v>>32));}
static inline uint64_t wire_get64(const unsigned char *p){return wire_get32(p)|(uint64_t)wire_get32(p+4)<<32;}
static inline void wire_put_head(unsigned char *p,const wire_head *h) {
    wire_put32(p,h->bytes);wire_put32(p+4,h->type);wire_put64(p+8,h->id);wire_put32(p+16,h->value);wire_put32(p+20,h->extra);
}
static inline wire_head wire_get_head(const unsigned char *p) {
    return (wire_head){wire_get32(p),wire_get32(p+4),wire_get64(p+8),wire_get32(p+16),wire_get32(p+20)};
}
static inline int wire_valid_name(const char *s) {
    size_t n=strlen(s);
    return n && n<WIRE_NAME && strspn(s,"abcdefghijklmnopqrstuvwxyz0123456789-")==n;
}
#endif
