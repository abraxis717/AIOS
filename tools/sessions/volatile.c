#define _GNU_SOURCE
#include "volatile.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/vfs.h>
/* Where the file system of this device keeps what is written: the option upperdir. */
static int upper_of(dev_t device,char *path,size_t size) {
    FILE *f=fopen("/proc/self/mountinfo","r");char line[8192];int found=0;
    if(!f)return 0;
    while(!found && fgets(line,sizeof(line),f)) {
        unsigned major,minor;char *at;
        if(sscanf(line,"%*u %*u %u:%u",&major,&minor)!=2 || makedev(major,minor)!=device || !(at=strstr(line,"upperdir=")))continue;
        at+=9;at[strcspn(at,",\n ")]=0;
        /* A path with an escaped sign in it is not followed: then it is not known. */
        if(*at=='/' && !strchr(at,'\\') && strlen(at)<size){strcpy(path,at);found=1;}
    }
    (void)fclose(f);return found;
}
/* The type of the file system that a path is on, by the table of mounts: the deepest mount point
 * above it, and of several on one the latest. Asks nothing of the path itself, because the layer
 * below the live system is in a directory that is closed to users. */
static int type_at(const char *path,char *type,size_t size) {
    FILE *f=fopen("/proc/self/mountinfo","r");char line[8192],point[4096];size_t best=0;
    if(!f)return 0;
    while(fgets(line,sizeof(line),f)) {
        const char *t=strstr(line," - ");
        if(sscanf(line,"%*u %*u %*s %*s %4095s",point)!=1 || !t)continue;
        const size_t n=!strcmp(point,"/")?0:strlen(point);
        if(strncmp(path,point,n)!=0 || (path[n]!='/' && path[n]) || n+1<best)continue;
        t+=3;const size_t k=strcspn(t," ");if(k>=size)continue;
        memcpy(type,t,k);type[k]=0;best=n+1;
    }
    (void)fclose(f);return best>0;
}
storage storage_of(const char *directory,int disk_swaps) {
    storage r={0,0,disk_swaps<0?-1:disk_swaps>0,"unknown"};struct statfs s;struct stat d;char upper[4096],type[64];
    if(!directory || statfs(directory,&s)!=0)return r;
    r.known=1;
    const unsigned long tmpfs=0x01021994UL,ramfs=0x858458f6UL,overlay=0x794c7630UL,t=(unsigned long)s.f_type&0xffffffffUL;
    if(t==tmpfs){r.memory=1;r.kind="tmpfs";}
    else if(t==ramfs){r.memory=1;r.kind="ramfs";r.swaps_to_disk=0;}
    else if(t==overlay) {
        r.kind="overlay";
        if(stat(directory,&d)==0 && upper_of(d.st_dev,upper,sizeof(upper)) && type_at(upper,type,sizeof(type)) && strcmp(type,"overlay")!=0) {
            r.memory=!strcmp(type,"tmpfs");
            r.kind=r.memory?"overlay on tmpfs":"overlay on a disk";
        }
    } else r.kind="other";
    return r;
}
int storage_volatile(storage s){return s.known && s.memory && s.swaps_to_disk==0;}
