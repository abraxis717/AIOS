/* What this machine has of the prerequisites. Reads, and changes nothing. */
#define _GNU_SOURCE
#include "elpis_profile.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <unistd.h>

static int text_of(const char *path,char *to,size_t size) {
    int f=open(path,O_RDONLY|O_CLOEXEC);if(f<0)return -1;
    size_t got=0;ssize_t n;
    while(got<size-1 && (n=read(f,to+got,size-1-got))>0)got+=(size_t)n;
    close(f);to[got]=0;
    return 0;
}
static int lines(const char *s){int n=0;for(;*s;s++)n+=*s=='\n';return n;}
static int capabilities(const char *text,const char *key,unsigned long long *out) {
    const char *p=strstr(text,key);
    return p && sscanf(p+strlen(key),"%llx",out)==1?0:-1;
}
int elpis_host_look(const char *group,elpis_host_facts *h) {
    if(!h)return AIOS_INVALID;
    char text[8192],path[PATH_MAX];struct utsname u;
    h->linux_x86_64=uname(&u)!=0?-1:!strcmp(u.sysname,"Linux") && !strcmp(u.machine,"x86_64") && sizeof(void*)==8;
    h->ordinary_user=getuid()!=0 && geteuid()==getuid() && getegid()==getgid();
    unsigned long long effective,permitted;
    h->no_capabilities=text_of("/proc/self/status",text,sizeof(text))!=0 || capabilities(text,"CapEff:",&effective)!=0 ||
        capabilities(text,"CapPrm:",&permitted)!=0?-1:!effective && !permitted;
    h->only_cgroup2=text_of("/proc/self/cgroup",text,sizeof(text))!=0?-1:!strncmp(text,"0::/",4) && lines(text)==1;
    h->group_memory=h->group_swap=-1;
    if(group && snprintf(path,sizeof(path),"%s/cgroup.controllers",group)<(int)sizeof(path)) {
        h->group_memory=text_of(path,text,sizeof(text))==0 && strstr(text,"memory")!=NULL;
        snprintf(path,sizeof(path),"%s/memory.swap.max",group);
        h->group_swap=access(path,F_OK)==0;
    }
    h->swaps=text_of("/proc/swaps",text,sizeof(text))!=0 || !lines(text)?-1:lines(text)-1;
    long abi=syscall(SYS_landlock_create_ruleset,NULL,0,1u);      /* asks for the version only */
    h->landlock_abi=abi<0?0:(int)abi;
    /* Filters of its own, with an error number and with an end as the answer. */
    h->seccomp=text_of("/proc/sys/kernel/seccomp/actions_avail",text,sizeof(text))!=0?0:strstr(text,"kill_process") && strstr(text,"errno");
    /* An empty range is an error of another kind than a missing call. */
    h->close_range=syscall(SYS_close_range,2u,1u,0u)!=0 && errno==EINVAL;
    int p[2];
    h->pipe_buf=-1;
    if(pipe2(p,O_CLOEXEC)==0){h->pipe_buf=(int)fpathconf(p[1],_PC_PIPE_BUF);close(p[0]);close(p[1]);}
    return AIOS_OK;
}
