/* The built-in codec beside liblz4 and libzstd, if this computer has them: size, time and
 * memory on files that are given. And whether liblz4 and ours read each other.
 *
 *     aios_codecs [--rounds N] FILE...
 *
 * Neither library is needed for anything else, and no header of them either. */
#define _GNU_SOURCE
#include "aios/codec.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MOST (256u<<10)        /* what one compressed session may have at most */
static unsigned char in[MOST],out[2*MOST],back[MOST];
static union {long double a;unsigned char b[1<<18];} scratch;
static const aios_codec *own;
static int (*lz4_c)(void *,const char *,char *,int,int,int),(*lz4_d)(const char *,char *,int,int),(*lz4_state)(void);
static size_t (*zstd_c)(void *,void *,size_t,const void *,size_t,int),(*zstd_d)(void *,void *,size_t,const void *,size_t);
static size_t (*zstd_cs)(const void *),(*zstd_ds)(const void *);
static unsigned (*zstd_bad)(size_t);
static void *cctx,*dctx;

static void *symbol(void *library,const char *name) {
    void *p=library ? dlsym(library,name) : NULL;
    if(library && !p){fprintf(stderr,"no %s\n",name);exit(1);}
    return p;
}
#define GET(f,library,name) do{void *p=symbol(library,name);memcpy(&(f),&p,sizeof(p));}while(0)

/* Which: 0 ours, 1 liblz4, 2 and 3 zstd with levels 1 and 3. */
static const char *const names[]={"built-in","liblz4","zstd -1","zstd -3"};
static uint64_t squeeze(int which,uint64_t n) {
    uint64_t done=0;
    if(which==0)return own->compress(own->context,in,n,out,sizeof(out),scratch.b,&done)==AIOS_OK ? done : 0;
    if(which==1){int r=lz4_c(scratch.b,(char *)in,(char *)out,(int)n,(int)sizeof(out),1);return r>0 ? (uint64_t)r : 0;}
    size_t r=zstd_c(cctx,out,sizeof(out),in,n,which==2 ? 1 : 3);
    return zstd_bad(r) ? 0 : r;
}
static int expand(int which,uint64_t done,uint64_t n) {
    if(which==0)return own->expand(own->context,out,done,back,n)==AIOS_OK;
    if(which==1)return lz4_d((char *)out,(char *)back,(int)done,(int)n)==(int)n;
    return zstd_d(dctx,back,n,out,done)==n;
}
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (double)t.tv_sec*1e6+(double)t.tv_nsec/1e3;}
static int order(const void *a,const void *b){double x=*(const double *)a,y=*(const double *)b;return (x>y)-(x<y);}
static double at(double *t,int n,int percent){qsort(t,(size_t)n,sizeof(*t),order);return t[(n-1)*percent/100];}

int main(int argc,char **argv) {
    int rounds=200,first=1,failed=0;
    if(argc>2 && !strcmp(argv[1],"--rounds")){rounds=atoi(argv[2]);first=3;}
    if(first>=argc || rounds<1 || rounds>100000){fprintf(stderr,"usage: %s [--rounds N] FILE...\n",argv[0]);return 2;}
    own=aios_codec_builtin();
    void *l=dlopen("liblz4.so.1",RTLD_NOW),*z=dlopen("libzstd.so.1",RTLD_NOW);
    if(l){GET(lz4_c,l,"LZ4_compress_fast_extState");GET(lz4_d,l,"LZ4_decompress_safe");GET(lz4_state,l,"LZ4_sizeofState");}
    if(z) {
        GET(zstd_c,z,"ZSTD_compressCCtx");GET(zstd_d,z,"ZSTD_decompressDCtx");GET(zstd_cs,z,"ZSTD_sizeof_CCtx");GET(zstd_ds,z,"ZSTD_sizeof_DCtx");GET(zstd_bad,z,"ZSTD_isError");
        void *(*make)(void);GET(make,z,"ZSTD_createCCtx");cctx=make();GET(make,z,"ZSTD_createDCtx");dctx=make();
        if(!cctx || !dctx)return 1;
    }
    if((l && (size_t)lz4_state()>sizeof(scratch)) || own->scratch_bytes>sizeof(scratch))return 1;
    double *a=malloc((size_t)rounds*sizeof(*a)),*b=malloc((size_t)rounds*sizeof(*b));
    if(!a || !b)return 1;
    printf("%-22s %-9s %8s %8s %6s  %9s %9s  %9s %9s  %9s %9s\n","file","codec","bytes","small","ratio","comp p50","p99 us","exp p50","p99 us","scratch c","scratch e");
    for(int f=first;f<argc;f++) {
        FILE *s=fopen(argv[f],"rb");
        if(!s){perror(argv[f]);return 1;}
        uint64_t n=fread(in,1,sizeof(in),s);fclose(s);
        const char *name=strrchr(argv[f],'/');name=name ? name+1 : argv[f];
        for(int which=0;which<4 && n;which++) {
            if((which==1 && !l) || (which>1 && !z))continue;
            uint64_t done=0;
            for(int i=0;i<rounds;i++) {
                double t=now();done=squeeze(which,n);a[i]=now()-t;
                t=now();int fine=done && expand(which,done,n);b[i]=now()-t;
                if(!fine || memcmp(in,back,(size_t)n)){fprintf(stderr,"%s: %s does not give back what it got\n",name,names[which]);failed=1;break;}
            }
            /* The format is the same: what one writes the other reads. */
            if(which<2 && l){memset(back,0,sizeof(back));if(!expand(!which,done,n) || memcmp(in,back,(size_t)n)){fprintf(stderr,"%s: not read by the other\n",name);failed=1;}}
            size_t sc=which==0 ? (size_t)own->scratch_bytes : which==1 ? (size_t)lz4_state() : zstd_cs(cctx),se=which<2 ? 0 : zstd_ds(dctx);
            double c50=at(a,rounds,50),c99=at(a,rounds,99),e50=at(b,rounds,50),e99=at(b,rounds,99);
            printf("%-22.22s %-9s %8llu %8llu %6.2f  %9.1f %9.1f  %9.1f %9.1f  %9zu %9zu\n",name,names[which],(unsigned long long)n,(unsigned long long)done,done ? (double)n/(double)done : 0,c50,c99,e50,e99,sc,se);
        }
    }
    printf("SUITE=codecs CROSS_READ=%s RESULT=%s\n",l ? (failed ? "FAIL" : "PASS") : "NOT_TESTED",failed ? "FAIL" : "PASS");
    free(a);free(b);
    return failed;
}
