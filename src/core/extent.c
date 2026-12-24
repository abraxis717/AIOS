#include "extent.h"
#include <string.h>

static uint32_t log2_floor(uint64_t v) {
    uint32_t n=0;
    for(uint32_t step=32;step;step/=2)if(v>>step){v>>=step;n+=step;}
    return n;
}
static uint32_t lowest_bit(uint64_t v){return log2_floor(v&(~v+1));}
/* Extents of 1 to 7 granules have a bin each; above, eight per power of two. */
static uint32_t bin_of(uint64_t size) {
    uint64_t g=size/EXTENT_GRANULE;
    if(g<8)return (uint32_t)g;
    uint32_t l=log2_floor(g);
    return (l-2)*8+(uint32_t)((g>>(l-3))&7);
}
static void link(aios_extents *x,uint32_t i) {
    aios_extent *e=&x->node[i];
    uint32_t b=bin_of(e->size);
    e->used=0;e->prev=EXTENT_NONE;e->next=x->bin[b];
    if(e->next!=EXTENT_NONE)x->node[e->next].prev=i;
    x->bin[b]=i;x->map[b/64]|=UINT64_C(1)<<(b%64);
    x->free_bytes+=e->size;x->free_count++;
    if(e->dirty)x->dirty_bytes+=e->size;
}
static void unlink(aios_extents *x,uint32_t i) {
    aios_extent *e=&x->node[i];
    uint32_t b=bin_of(e->size);
    if(e->prev!=EXTENT_NONE)x->node[e->prev].next=e->next;
    else {
        x->bin[b]=e->next;
        if(e->next==EXTENT_NONE)x->map[b/64]&=~(UINT64_C(1)<<(b%64));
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
    r->dirty=e->dirty;r->used=1;
    r->left=i;r->right=e->right;
    if(e->right!=EXTENT_NONE)x->node[e->right].left=n;
    e->right=n;e->size=size;
    return n;
}
void aios_extents_init(aios_extents *x,aios_extent *nodes,uint32_t count,uint64_t capacity) {
    memset(x,0,sizeof(*x));
    x->node=nodes;x->spare=EXTENT_NONE;
    for(uint32_t i=count;i-->1;)spare_put(x,i);
    for(uint32_t b=0;b<EXTENT_BINS;b++)x->bin[b]=EXTENT_NONE;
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
static uint32_t search(const aios_extents *x,uint32_t b,uint64_t size,uint64_t alignment,uint32_t limit) {
    for(uint32_t i=x->bin[b];i!=EXTENT_NONE && limit;i=x->node[i].next,limit--)
        if(fits(&x->node[i],size,alignment))return i;
    return EXTENT_NONE;
}
static uint32_t find(const aios_extents *x,uint64_t size,uint64_t alignment) {
    if(size>x->free_bytes)return EXTENT_NONE;
    uint32_t low=bin_of(size),b=bin_of(size+alignment-EXTENT_GRANULE);
    /* Close fits first, but only a few; every extent of a higher bin fits. */
    uint32_t i=search(x,b,size,alignment,4);
    if(i!=EXTENT_NONE)return i;
    for(uint32_t from=b+1,w=from/64;w<sizeof(x->map)/sizeof(x->map[0]);w++) {
        uint64_t bits=x->map[w];
        if(w==from/64)bits&=~UINT64_C(0)<<(from%64);
        if(bits)return x->bin[w*64+lowest_bit(bits)];
    }
    /* Nearly full: be exact before refusing. */
    for(;low<=b && i==EXTENT_NONE;low++)i=search(x,low,size,alignment,UINT32_MAX);
    return i;
}
uint32_t aios_extents_take(aios_extents *x,uint64_t size,uint64_t alignment) {
    uint32_t i=find(x,size,alignment);
    if(i==EXTENT_NONE)return i;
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
uint32_t aios_extents_give(aios_extents *x,uint32_t i,int dirty) {
    x->node[i].dirty=dirty!=0;
    uint32_t r=x->node[i].right,l=x->node[i].left;
    if(r!=EXTENT_NONE && !x->node[r].used){unlink(x,r);absorb(x,i);}
    if(l!=EXTENT_NONE && !x->node[l].used){unlink(x,l);absorb(x,l);i=l;}
    link(x,i);
    return i;
}
void aios_extents_claim(aios_extents *x,uint32_t i){unlink(x,i);}
uint64_t aios_extents_largest(const aios_extents *x) {
    for(uint32_t w=sizeof(x->map)/sizeof(x->map[0]);w-->0;) {
        if(!x->map[w])continue;
        uint64_t best=0;
        for(uint32_t i=x->bin[w*64+log2_floor(x->map[w])];i!=EXTENT_NONE;i=x->node[i].next)
            if(x->node[i].size>best)best=x->node[i].size;
        return best;
    }
    return 0;
}
