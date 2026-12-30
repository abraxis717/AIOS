/* The block format of LZ4: a token (length of literals, length of the match less 4), more
 * length bytes, the literals, a distance of two bytes. The last 5 bytes are literals and no
 * match begins in the last 12, as the format asks for. Written from the description of the
 * format. */
#include "aios/codec.h"
#include "internal.h"
#include <string.h>

#define BITS 12
#define SHORTEST 4u
#define LAST 5u
#define MARGIN 12u
#define FARTHEST 65535u
typedef unsigned char byte;

static uint32_t four(const byte *p){uint32_t v;memcpy(&v,p,4);return v;}
static uint32_t spot(uint32_t v){return v*UINT32_C(2654435761)>>(32-BITS);}
static int length(byte **o,const byte *end,uint64_t n) {
    for(;n>=255;n-=255){if(*o==end)return 0;*(*o)++=255;}
    if(*o==end)return 0;
    *(*o)++=(byte)n;return 1;
}
static int sequence(byte **out,const byte *end,const byte *from,uint64_t literals,uint32_t distance,uint64_t match) {
    byte *o=*out;
    if(o==end)return 0;
    byte *token=o++;
    *token=(byte)((literals<15?literals:15)<<4);
    if(literals>=15 && !length(&o,end,literals-15))return 0;
    if((uint64_t)(end-o)<literals)return 0;
    if(literals)memcpy(o,from,(size_t)literals);
    o+=literals;
    if(match) {
        if(end-o<2)return 0;
        *o++=(byte)distance;*o++=(byte)(distance>>8);
        match-=SHORTEST;
        *token|=(byte)(match<15?match:15);
        if(match>=15 && !length(&o,end,match-15))return 0;
    }
    *out=o;return 1;
}
static int compress(void *context,const void *from,uint64_t bytes,void *to,uint64_t capacity,void *scratch,uint64_t *done) {
    (void)context;
    *done=0;
    if(!bytes || bytes>INT32_MAX || !capacity)return AIOS_REFUSED;
    const byte *base=from,*in=base,*start=base,*limit=base+bytes;
    byte *out=to;const byte *end=out+capacity;
    uint32_t *seen=scratch;                    /* places of what has been seen, plus 1 */
    memset(seen,0,(size_t)4<<BITS);
    if(bytes>MARGIN) {
        const byte *stop=limit-MARGIN;
        uint32_t misses=0;
        while(in<=stop) {
            uint32_t v=four(in),h=spot(v),at=seen[h];
            seen[h]=(uint32_t)(in-base)+1;
            const byte *old=at?base+at-1:NULL;
            if(!old || (uint64_t)(in-old)>FARTHEST || four(old)!=v) {
                in+=1+(misses++>>6);           /* what does not repeat is passed over faster and faster */
                continue;
            }
            misses=0;
            while(in>start && old>base && in[-1]==old[-1]){in--;old--;}
            uint64_t n=SHORTEST,most=(uint64_t)(limit-LAST-in);
            while(n<most && in[n]==old[n])n++;
            if(!sequence(&out,end,start,(uint64_t)(in-start),(uint32_t)(in-old),n))return AIOS_REFUSED;
            in+=n;start=in;
            if(in<=stop)seen[spot(four(in-2))]=(uint32_t)(in-2-base)+1;
        }
    }
    if(!sequence(&out,end,start,(uint64_t)(limit-start),0,0))return AIOS_REFUSED;
    *done=(uint64_t)(out-(byte*)to);
    return AIOS_OK;
}
/* to: where it goes; or NULL, and it is only compared with original, which then also serves
   as what has been expanded already. */
static int walk(const byte *p,uint64_t bytes,byte *to,const byte *original,uint64_t size) {
    const byte *end=p+bytes;
    const byte *base=to?to:original;
    uint64_t at=0;
    for(;;) {
        if(p==end)return AIOS_INVALID;
        uint32_t token=*p++;
        uint64_t n=token>>4;
        if(n==15) {
            byte more;
            do {
                if(p==end)return AIOS_INVALID;
                more=*p++;n+=more;
            } while(more==255);
        }
        if(n>(uint64_t)(end-p) || n>size-at)return AIOS_INVALID;
        if(n) {
            if(to)memcpy(to+at,p,(size_t)n);
            else if(!aios_same_bytes(original+at,p,n))return AIOS_INVALID;
        }
        p+=n;at+=n;
        if(p==end)return at==size && !(token&15)?AIOS_OK:AIOS_INVALID;
        if(end-p<2)return AIOS_INVALID;
        uint32_t distance=p[0]|(uint32_t)p[1]<<8;p+=2;
        n=(token&15)+SHORTEST;
        if((token&15)==15) {
            byte more;
            do {
                if(p==end)return AIOS_INVALID;
                more=*p++;n+=more;
            } while(more==255);
        }
        if(!distance || distance>at || n>size-at)return AIOS_INVALID;
        const byte *old=base+at-distance;
        if(!to) {
            if(!aios_same_bytes(original+at,old,n))return AIOS_INVALID;
        } else if(distance>=n)memcpy(to+at,old,(size_t)n);
        else for(uint64_t i=0;i<n;i++)to[at+i]=old[i];
        at+=n;
    }
}
static int expand(void *context,const void *from,uint64_t bytes,void *to,uint64_t size) {
    (void)context;
    return walk(from,bytes,to,NULL,size);
}
static int verify(void *context,const void *from,uint64_t bytes,const void *original,uint64_t size) {
    (void)context;
    return walk(from,bytes,NULL,original,size);
}
const aios_codec *aios_codec_builtin(void) {
    static const aios_codec lz4={sizeof(aios_codec),0,"lz4-block",NULL,(uint64_t)4<<BITS,compress,expand,verify};
    return &lz4;
}
