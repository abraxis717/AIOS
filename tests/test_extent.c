/* The free-space manager of the arena against a map of every granule: after each
 * step the extents tile the arena, nothing overlaps, and a refusal means that no
 * free range, wherever a zone ends in it, could have held the block. */
#include "core/extent.h"
#include "support/aios_test.h"
#include <stdlib.h>
#include <string.h>

#define G EXTENT_GRANULE
static uint64_t seed=88172645463325252u;
static uint64_t draw(uint64_t n) {
    seed^=seed<<13;seed^=seed>>7;seed^=seed<<17;return (seed>>32)%n;
}
static aios_extents x;static aios_extent *node;static uint32_t nodes;
static unsigned char *map;static uint64_t granules;      /* 1: in use */
static uint32_t *held;static uint32_t blocks;

static void open_arena(uint32_t most,uint64_t capacity) {
    nodes=aios_extents_nodes(most,capacity);granules=capacity/G;blocks=0;
    node=calloc(nodes,sizeof(*node));map=calloc(granules,1);held=calloc(most,sizeof(*held));
    CHECK(node && map && held);
    aios_extents_init(&x,node,most,capacity);
}
static void close_arena(void){free(node);free(map);free(held);}
static void mark(uint32_t i,int used) {
    uint64_t from=node[i].offset/G,n=node[i].size/G;
    MUST(from+n<=granules);
    for(uint64_t k=from;k<from+n;k++){MUST(map[k]==!used);map[k]=(unsigned char)used;}
}
/* The whole state, from the nodes alone. */
static void examine(void) {
    uint64_t at=0,free_bytes=0,dirty=0,zone=UINT64_MAX;uint32_t count=0,zones=0,unused=0,seen=0,left=EXTENT_NONE;
    for(uint32_t i=0;i!=EXTENT_NONE;left=i,i=node[i].right) {
        const aios_extent *e=&node[i];
        MUST(e->offset==at && e->size && e->size%G==0 && e->left==left);
        at+=e->size;seen++;
        for(uint64_t k=e->offset/G;k<at/G;k++)MUST(map[k]==e->used);
        if(!e->used){free_bytes+=e->size;count++;if(e->dirty)dirty+=e->size;}
        if(e->zoned) {
            MUST(e->offset/EXTENT_ZONE==(at-1)/EXTENT_ZONE);       /* never beyond its zone */
            if(e->offset/EXTENT_ZONE!=zone){zone=e->offset/EXTENT_ZONE;zones++;}
        }
        /* Two free neighbours only where a zone begins or ends. */
        if(left!=EXTENT_NONE && !node[left].used && !e->used)
            MUST(node[left].zoned!=e->zoned || (e->zoned && node[left].offset/EXTENT_ZONE!=e->offset/EXTENT_ZONE));
    }
    MUST(at==granules*G && free_bytes==x.free_bytes && dirty==x.dirty_bytes && count==x.free_count);
    MUST(zones==x.zones && zones<=x.max_zones);
    for(uint32_t i=x.spare;i!=EXTENT_NONE;i=node[i].next)unused++;
    MUST(seen+unused==nodes);
}
static uint32_t runs;
static uint64_t longest(uint64_t alignment) {
    uint64_t best=0;
    runs=0;
    for(uint64_t k=0;k<granules;) {
        if(map[k]){k++;continue;}
        uint64_t end=k;while(end<granules && !map[end])end++;
        runs++;
        uint64_t from=(k*G+alignment-1)/alignment*alignment;
        if(from<end*G && end*G-from>best)best=end*G-from;
        k=end;
    }
    return best;
}
static uint32_t refusals;
static uint64_t largest(void){uint32_t ranges;return aios_extents_largest(&x,&ranges);}
static int take(uint64_t size,uint64_t alignment) {
    uint32_t i=aios_extents_take(&x,size,alignment);
    if(i==EXTENT_NONE) {
        refusals++;
        MUST(longest(alignment)<size);
        return 0;
    }
    MUST(node[i].used && node[i].size==size && node[i].offset%alignment==0);
    mark(i,1);held[blocks++]=i;
    return 1;
}
static void drop(uint32_t k,int dirty) {
    uint32_t i=held[k];held[k]=held[--blocks];
    mark(i,0);
    i=aios_extents_give(&x,i,dirty);
    MUST(!node[i].used);
}
static uint64_t some_size(void) {
    uint64_t r=draw(100);
    return G*(r<60?1+draw(32):r<90?1+draw(256):1+draw(2048));
}
static void random_trace(uint32_t most,uint64_t capacity,int steps) {
    open_arena(most,capacity);
    uint32_t peak_zones=0;
    for(int s=0;s<steps;s++) {
        /* Phases that fill and phases that empty. */
        unsigned fill=(s/500)%4==3?20:65;
        if(blocks<most && draw(100)<fill)(void)take(some_size(),draw(10)?G:G<<draw(7));
        else if(blocks)drop((uint32_t)draw(blocks),(int)draw(2));
        if(draw(50)==0) {                         /* what trimming does */
            uint32_t i=0;
            for(uint64_t skip=draw(20);skip-- && node[i].right!=EXTENT_NONE;)i=node[i].right;
            if(!node[i].used) {
                aios_extents_claim(&x,i);MUST(node[i].used);mark(i,1);
                uint32_t before=blocks;
                for(int k=0;k<4 && blocks<most;k++)(void)take(some_size(),G);
                while(blocks>before)drop(blocks-1,1);
                mark(i,0);(void)aios_extents_give(&x,i,0);
            }
        }
        if(x.zones>peak_zones)peak_zones=x.zones;
        if(s%16==0) {
            examine();
            uint32_t ranges;
            MUST(aios_extents_largest(&x,&ranges)==longest(G) && ranges==runs);
        }
    }
    while(blocks)drop(blocks-1,1);
    examine();
    CHECK(x.zones<=1 && x.free_count<=3 && largest()==capacity && take(capacity,G) && !x.zones);
    drop(0,1);examine();
    CHECK((peak_zones>0)==(aios_extents_zones(most,capacity)>0));
    close_arena();
}
int main(void) {
    /* No zones where they would be a large part of the arena or of the blocks. */
    CHECK(aios_extents_zones(4096,15*EXTENT_ZONE)==0 && aios_extents_zones(4096,16*EXTENT_ZONE)==16);
    CHECK(aios_extents_zones(15,64*EXTENT_ZONE)==0 && aios_extents_zones(160,64*EXTENT_ZONE)==10);
    random_trace(64,64*G,8000);
    random_trace(512,8*EXTENT_ZONE,8000);
    random_trace(4096,16*EXTENT_ZONE,30000);
    random_trace(400,64*EXTENT_ZONE,20000);
    random_trace(4096,64*EXTENT_ZONE,20000);
    CHECK(refusals>100);

    /* Small blocks that stay leave the rest of the arena in one piece. */
    open_arena(4096,64*EXTENT_ZONE);
    while(blocks<1000 && take(8192,G))(void)take(64,G);
    examine();
    for(uint32_t k=blocks;k-->0;)if(node[held[k]].size==8192)drop(k,1);
    examine();
    uint32_t kept=blocks;
    CHECK(kept>400 && x.zones==1 && largest()>=62*EXTENT_ZONE);
    /* And if nothing else is left, a large block is cut from the free part of a zone,
       or from two of them together. */
    while(take(EXTENT_ZONE,EXTENT_ZONE)){}
    CHECK(take(EXTENT_ZONE/8,G) && node[held[blocks-1]].zoned);
    while(blocks)drop(blocks-1,1);
    examine();
    /* One whole zone taken by small blocks, then its last quarter and the first quarter
       of the next one freed: half a zone, across the edge. */
    for(int i=0;i<128;i++)CHECK(take(1024,G) && node[held[i]].zoned);
    CHECK(x.zones==2);
    uint64_t low=UINT64_MAX;
    for(uint32_t k=0;k<blocks;k++)if(node[held[k]].offset/EXTENT_ZONE<low)low=node[held[k]].offset/EXTENT_ZONE;
    while(take(EXTENT_ZONE,G)){}
    for(uint32_t k=blocks;k-->0;) {
        uint64_t at=node[held[k]].offset-low*EXTENT_ZONE;
        if(node[held[k]].size==1024 && at>=EXTENT_ZONE*3/4 && at<EXTENT_ZONE*5/4)drop(k,1);
    }
    examine();
    CHECK(largest()==EXTENT_ZONE/2);
    CHECK(take(EXTENT_ZONE/2,G) && !node[held[blocks-1]].zoned);
    examine();
    while(blocks)drop(blocks-1,1);
    examine();
    CHECK(largest()==64*EXTENT_ZONE && x.zones<=1);
    close_arena();
    printf("COUNTERS extent refusals=%" PRIu32 "\n",refusals);
    SUITE_END("extent");
    return 0;
}
