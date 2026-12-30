#define _GNU_SOURCE
#include "volatile.h"
#include <sys/vfs.h>
storage storage_of(const char *directory,int disk_swaps) {
    storage r={0,0,disk_swaps<0?-1:disk_swaps>0,"unknown"};struct statfs s;
    if(!directory || statfs(directory,&s)!=0)return r;
    r.known=1;
    const unsigned long t=(unsigned long)s.f_type&0xffffffffUL;
    if(t==0x01021994UL){r.memory=1;r.kind="tmpfs";}
    else if(t==0x858458f6UL){r.memory=1;r.kind="ramfs";r.swaps_to_disk=0;}
    /* Its upper layer may be either; the kernel does not say which. */
    else r.kind=t==0x794c7630UL?"overlay":"other";
    return r;
}
int storage_volatile(storage s){return s.known && s.memory && s.swaps_to_disk==0;}
