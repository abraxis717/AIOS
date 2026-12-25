#include "extent.h"
#include <string.h>

/* v is never 0. */
#if defined(__GNUC__) && !defined(AIOS_PLAIN_C)
static inline uint32_t log2_floor(uint64_t v){return 63u-(uint32_t)__builtin_clzll(v);}
static inline uint32_t lowest_bit(uint64_t v){return (uint32_t)__builtin_ctzll(v);}
#else
static uint32_t log2_floor(uint64_t v) {
    uint32_t n=0;
    for(uint32_t step=32;step;step/=2)if(v>>step){v>>=step;n+=step;}
    return n;
}
static uint32_t lowest_bit(uint64_t v){return log2_floor(v&(~v+1));}
#endif
/* Extents of 1 to 7 granules have a bin each; above, eight per power of two. */
static uint32_t bin_of(uint64_t size) {
    uint64_t g=size/EXTENT_GRANULE;
    if(g<8)return (uint32_t)g;
    uint32_t l=log2_floor(g);
    return (l-2)*8+(uint32_t)((g>>(l-3))&7);
}
static void link(aios_extents *x,uint32_t i) {
    aios_extent *e=&x->node[i];
    aios_extent_bins *s=&x->bins[e->zoned];
    uint32_t b=bin_of(e->size);
    e->used=0;e->prev=EXTENT_NONE;e->next=s->first[b];
    if(e->next!=EXTENT_NONE)x->node[e->next].prev=i;
    s->first[b]=i;s->map[b/64]|=UINT64_C(1)<<(b%64);
    x->free_bytes+=e->size;x->free_count++;
    if(e->dirty)x->dirty_bytes+=e->size;
}
static void unlink(aios_extents *x,uint32_t i) {
    aios_extent *e=&x->node[i];
    aios_extent_bins *s=&x->bins[e->zoned];
    uint32_t b=bin_of(e->size);
    if(e->prev!=EXTENT_NONE)x->node[e->prev].next=e->next;
    else {
        s->first[b]=e->next;
        if(e->next==EXTENT_NONE)s->map[b/64]&=~(UINT64_C(1)<<(b%64));
    }
    if(e->next!=EXTENT_NONE)x->node[e->next].prev=e->prev;
    x->free_bytes-=e->size;x->free_count--;
    if(e->dirty)x->dirty_bytes-=e->size;
    e->used=1;
}
static uint32_t spare_get(aios_extents *x) {
    uint32_t i=x->spare;
    x->spare=x->node[i].next;
    return i;
}
static void spare_put(aios_extents *x,uint32_t i) {
    memset(&x->node[i],0,sizeof(x->node[i]));
    x->node[i].next=x->spare;x->spare=i;
}
/* Splits i after size bytes; returns the new right part, in no list. */
static uint32_t split(aios_extents *x,uint32_t i,uint64_t size) {
    uint32_t n=spare_get(x);
    aios_extent *e=&x->node[i],*r=&x->node[n];
    r->offset=e->offset+size;r->size=e->size-size;
    r->dirty=e->dirty;r->zoned=e->zoned;r->used=1;
    r->left=i;r->right=e->right;
    if(e->right!=EXTENT_NONE)x->node[e->right].left=n;
    e->right=n;e->size=size;
    return n;
}
uint32_t aios_extents_zones(uint32_t blocks,uint64_t capacity) {
    uint64_t most=capacity/EXTENT_ZONE;
    if(most<16)return 0;
    return most<blocks/16?(uint32_t)most:blocks/16;
}
uint32_t aios_extents_nodes(uint32_t blocks,uint64_t capacity) {
    return 2*blocks+3+2*aios_extents_zones(blocks,capacity);
}
void aios_extents_init(aios_extents *x,aios_extent *nodes,uint32_t blocks,uint64_t capacity) {
    memset(x,0,sizeof(*x));
    x->node=nodes;x->spare=EXTENT_NONE;x->max_zones=aios_extents_zones(blocks,capacity);
    for(uint32_t i=aios_extents_nodes(blocks,capacity);i-->1;)spare_put(x,i);
    for(uint32_t b=0;b<EXTENT_BINS;b++)x->bins[0].first[b]=x->bins[1].first[b]=EXTENT_NONE;
    memset(&nodes[0],0,sizeof(nodes[0]));
    nodes[0].size=capacity;nodes[0].left=nodes[0].right=EXTENT_NONE;
    link(x,0);
}
static uint64_t padding(const aios_extent *e,uint64_t alignment) {
    return (alignment-(e->offset&(alignment-1)))&(alignment-1);
}
static int fits(const aios_extent *e,uint64_t size,uint64_t alignment) {
    uint64_t pad=padding(e,alignment);
    return e->size>=size && e->size-size>=pad;
}
/* The first fitting extent of bin b, looking at no more than limit. */
static uint32_t search(const aios_extents *x,const aios_extent_bins *s,uint32_t b,uint64_t size,
                       uint64_t alignment,uint32_t limit) {
    for(uint32_t i=s->first[b];i!=EXTENT_NONE && limit;i=x->node[i].next,limit--)
        if(fits(&x->node[i],size,alignment))return i;
    return EXTENT_NONE;
}
#define WORDS (sizeof(((aios_extent_bins*)0)->map)/sizeof(uint64_t))
static uint32_t find(const aios_extents *x,int zoned,uint64_t size,uint64_t alignment) {
    const aios_extent_bins *s=&x->bins[zoned];
    if(size>x->free_bytes)return EXTENT_NONE;
    uint32_t low=bin_of(size),b=bin_of(size+alignment-EXTENT_GRANULE);
    /* Close fits first, but only a few; every extent of a higher bin fits. */
    uint32_t i=search(x,s,b,size,alignment,4);
    if(i!=EXTENT_NONE)return i;
    for(uint32_t from=b+1,w=from/64;w<WORDS;w++) {
        uint64_t bits=s->map[w];
        if(w==from/64)bits&=~UINT64_C(0)<<(from%64);
        if(bits)return s->first[w*64+lowest_bit(bits)];
    }
    /* Nearly full: be exact before refusing. */
    for(;low<=b && i==EXTENT_NONE;low++)i=search(x,s,low,size,alignment,UINT32_MAX);
    return i;
}
static uint32_t cut(aios_extents *x,uint32_t i,uint64_t size,uint64_t alignment) {
    unlink(x,i);
    uint64_t pad=padding(&x->node[i],alignment);
    if(pad) {
        uint32_t n=split(x,i,pad);
        link(x,i);i=n;
    }
    if(x->node[i].size>size)link(x,split(x,i,size));
    return i;
}
/* Merges the right neighbour of i, already unlinked, into i. */
static void absorb(aios_extents *x,uint32_t i) {
    aios_extent *e=&x->node[i];
    uint32_t n=e->right;
    const aios_extent *r=&x->node[n];
    e->size+=r->size;e->dirty|=r->dirty;e->right=r->right;
    if(e->right!=EXTENT_NONE)x->node[e->right].left=i;
    spare_put(x,n);
}
/* Neighbours that may become one: both ordinary, or of the same zone. */
static int akin(const aios_extents *x,uint32_t i,uint32_t neighbour) {
    if(neighbour==EXTENT_NONE)return 0;
    const aios_extent *a=&x->node[i],*b=&x->node[neighbour];
    return a->zoned==b->zoned && (!a->zoned || a->offset/EXTENT_ZONE==b->offset/EXTENT_ZONE);
}
/* Extent i is all there is of its zone. */
static int whole(const aios_extents *x,uint32_t i) {
    return x->node[i].zoned && !akin(x,i,x->node[i].left) && !akin(x,i,x->node[i].right);
}
/* i is in no list. Returns the node of the merged extent, in no list either. */
static uint32_t merge(aios_extents *x,uint32_t i) {
    uint32_t r=x->node[i].right,l=x->node[i].left;
    if(akin(x,i,r) && !x->node[r].used){unlink(x,r);absorb(x,i);}
    if(akin(x,i,l) && !x->node[l].used){unlink(x,l);absorb(x,l);i=l;}
    return i;
}
uint32_t aios_extents_give(aios_extents *x,uint32_t i,int dirty) {
    x->node[i].dirty=dirty!=0;
    i=merge(x,i);
    /* The last zone stays, or a lone small block would make and unmake it each time. */
    if(x->zones>1 && whole(x,i)) {
        x->node[i].zoned=0;x->zones--;
        i=merge(x,i);
    }
    link(x,i);
    return i;
}
/* Before refusing: joins what only the edges of zones keep apart. What a zone loses
   here it does not get back. */
static void join_edges(aios_extents *x) {
    for(uint32_t i=0;i!=EXTENT_NONE;i=x->node[i].right) {
        if(x->node[i].used)continue;
        for(uint32_t r;(r=x->node[i].right)!=EXTENT_NONE && !x->node[r].used;) {
            unlink(x,i);unlink(x,r);
            x->zones-=(uint32_t)(whole(x,i)+whole(x,r));
            x->node[i].zoned=0;
            absorb(x,i);link(x,i);
        }
    }
}
uint32_t aios_extents_take(aios_extents *x,uint64_t size,uint64_t alignment) {
    uint32_t i;
    if(size<=EXTENT_SMALL && alignment<=EXTENT_SMALL && x->max_zones) {
        i=find(x,1,size,alignment);
        if(i!=EXTENT_NONE)return cut(x,i,size,alignment);
        if(x->zones<x->max_zones && (i=find(x,0,EXTENT_ZONE,EXTENT_ZONE))!=EXTENT_NONE) {
            i=cut(x,i,EXTENT_ZONE,EXTENT_ZONE);
            x->node[i].zoned=1;x->zones++;
            link(x,split(x,i,size));
            return i;
        }
    }
    i=find(x,0,size,alignment);
    if(i==EXTENT_NONE && x->zones) {
        i=find(x,1,size,alignment);
        if(i==EXTENT_NONE && size<=x->free_bytes){join_edges(x);i=find(x,0,size,alignment);}
    }
    return i==EXTENT_NONE?i:cut(x,i,size,alignment);
}
void aios_extents_claim(aios_extents *x,uint32_t i){unlink(x,i);}
uint64_t aios_extents_largest(const aios_extents *x,uint32_t *ranges) {
    uint64_t best=0;
    const aios_extent_bins *s=&x->bins[0];
    uint32_t w=WORDS;
    while(w && !s->map[w-1])w--;
    if(w)for(uint32_t i=s->first[(w-1)*64+log2_floor(s->map[w-1])];i!=EXTENT_NONE;i=x->node[i].next)
        if(x->node[i].size>best)best=x->node[i].size;
    *ranges=x->free_count;
    /* Free neighbours have an edge of a zone between them, so one of them is zoned. */
    for(w=0;w<WORDS;w++)for(uint64_t bits=x->bins[1].map[w];bits;bits&=bits-1)
        for(uint32_t i=x->bins[1].first[w*64+lowest_bit(bits)];i!=EXTENT_NONE;i=x->node[i].next) {
            uint64_t run=x->node[i].size;
            uint32_t n=x->node[i].left;
            if(n!=EXTENT_NONE && !x->node[n].used && !x->node[n].zoned)--*ranges;
            for(;n!=EXTENT_NONE && !x->node[n].used;n=x->node[n].left)run+=x->node[n].size;
            n=x->node[i].right;
            if(n!=EXTENT_NONE && !x->node[n].used)--*ranges;
            for(;n!=EXTENT_NONE && !x->node[n].used;n=x->node[n].right)run+=x->node[n].size;
            if(run>best)best=run;
        }
    return best;
}
