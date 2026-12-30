/* The built-in codec: round trips of many shapes and lengths, limits of room, data that are
   not its own or have been changed, and that it stays inside what it was given. */
#include "support/aios_test.h"
#include "aios/codec.h"
#include <string.h>

#define MOST (1u<<20)
#define EDGE 0xa5
static unsigned char in[MOST],out[MOST+MOST/200+64],back[MOST+16],scratch[1<<15];
static const aios_codec *c;
static uint64_t seed=88172645463325252u;
static uint32_t roll(void){seed^=seed<<13;seed^=seed>>7;seed^=seed<<17;return (uint32_t)(seed>>32);}

/* Compressed with exactly this much room, bytes around it untouched. */
static int squeeze(uint64_t n,uint64_t room,uint64_t *done) {
    memset(out+room,EDGE,16);
    int rc=c->compress(c->context,in,n,out,room,scratch,done);
    for(int i=0;i<16;i++)MUST(out[room+(unsigned)i]==EDGE);
    return rc;
}
static uint64_t round_trip(uint64_t n) {
    uint64_t done,again,room=n+n/255+16;
    MUST(squeeze(n,room,&done)==AIOS_OK && done && done<=room);
    MUST(c->verify(c->context,out,done,in,n)==AIOS_OK);
    memset(back,EDGE,sizeof(back));
    MUST(c->expand(c->context,out,done,back,n)==AIOS_OK && !memcmp(back,in,(size_t)n));
    for(int i=0;i<16;i++)MUST(back[n+(unsigned)i]==EDGE);
    /* Neither a longer nor a shorter original is in there. */
    MUST(c->expand(c->context,out,done,back,n+1)==AIOS_INVALID && (n==1 || c->expand(c->context,out,done,back,n-1)==AIOS_INVALID));
    /* It fits exactly where it fits, and in no byte less. */
    uint64_t exact=done;
    MUST(squeeze(n,exact,&again)==AIOS_OK && again==exact);
    if(exact>1)MUST(squeeze(n,exact-1,&again)==AIOS_REFUSED);
    return done;
}
static void fill(int shape,uint32_t n) {
    static const char *const words[]={"session ","window ","{\"url\":\"http://","example.org/","\"},\n","tab ","0000 "};
    for(uint32_t i=0;i<n;) {
        if(shape==0)in[i++]=0;
        else if(shape==1)in[i++]=(unsigned char)roll();
        else if(shape==2)in[i++]=(unsigned char)(roll()&3?'a':'b');
        else if(shape==3)in[i]=(unsigned char)(i&0xff),i++;
        else if(shape==4) {const char *w=words[roll()%7];while(*w && i<n)in[i++]=(unsigned char)*w++;}
        else {uint32_t run=1+roll()%600;unsigned char b=(unsigned char)roll();while(run-- && i<n)in[i++]=b;}
    }
}
int main(void) {
    c=aios_codec_builtin();
    CHECK(c && c->size==sizeof(*c) && !strcmp(c->name,"lz4-block") && c->scratch_bytes<=sizeof(scratch) && c->verify);
    uint64_t done;
    CHECK(c->compress(NULL,in,0,out,100,scratch,&done)==AIOS_REFUSED && c->compress(NULL,in,10,out,0,scratch,&done)==AIOS_REFUSED);
    for(int shape=0;shape<6;shape++) {
        for(uint32_t n=1;n<700;n++){fill(shape,n);round_trip(n);}
        static const uint32_t sizes[]={4096,65535,65536,65537,65540,131072,1000003,MOST};
        for(size_t i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++) {
            fill(shape,sizes[i]);
            uint64_t bytes=round_trip(sizes[i]);
            if(sizes[i]==MOST)printf("shape %d: %u -> %llu\n",shape,sizes[i],(unsigned long long)bytes);
            if(shape==0 || shape==3)CHECK(bytes<sizes[i]/50+300);
            if(shape==1)CHECK(bytes>=sizes[i]);         /* noise does not become smaller */
            if(shape==4)CHECK(bytes<sizes[i]*7/10);
        }
    }
    /* Changed, cut and random data: an answer, and nothing outside. */
    uint32_t bad=0,fine=0;
    for(int i=0;i<200000;i++) {
        uint32_t n=1+roll()%300;fill((int)(roll()%6),n);
        MUST(squeeze(n,n+20,&done)==AIOS_OK);
        uint32_t changes=1+roll()%4;
        while(changes--)out[roll()%done]=(unsigned char)roll();
        if(!(roll()&3))done=1+roll()%done;
        /* In allocations of the exact size, so that a sanitizer sees one byte too many. */
        unsigned char *a=malloc((size_t)done),*b=malloc(n);MUST(a && b);
        memcpy(a,out,(size_t)done);
        int rc=c->expand(NULL,a,done,b,n);
        MUST(rc==AIOS_OK || rc==AIOS_INVALID);
        int same=rc==AIOS_OK && !memcmp(b,in,n);
        MUST((c->verify(NULL,a,done,in,n)==AIOS_OK)==same);
        if(same)fine++;else bad++;
        free(a);free(b);
    }
    CHECK(bad>100000);
    printf("damaged: %u noticed, %u without effect\n",bad,fine);
    /* 40 times "a", put together by hand from the description of the format. */
    static const unsigned char theirs[]={0x1f,'a',1,0,0x0f,0x50,'a','a','a','a','a'};
    memset(in,'a',64);
    CHECK(1+4+15+15+5==40 && c->expand(NULL,theirs,sizeof(theirs),back,40)==AIOS_OK && !memcmp(back,in,40));
    static const unsigned char far[]={0x10,'a',2,0,0x10,'b'},none[]={0x10,'a',0,0,0x10,'b'};
    CHECK(c->expand(NULL,far,sizeof(far),back,6)==AIOS_INVALID && c->expand(NULL,none,sizeof(none),back,6)==AIOS_INVALID);
    SUITE_END("codec");
    return 0;
}
