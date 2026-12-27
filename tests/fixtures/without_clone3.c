/* Runs a program for which clone3 does not exist, as the filter of a container has it:
     without_clone3 PROGRAM [ARGUMENT...]
   Everything else is as it is. */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc,char **argv) {
    struct sock_filter f[]={
        BPF_STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,nr)),
        BPF_JUMP(BPF_JMP|BPF_JEQ|BPF_K,SYS_clone3,0,1),
        BPF_STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO|ENOSYS),
        BPF_STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW)};
    struct sock_fprog p={sizeof(f)/sizeof(f[0]),f};
    if(argc<2)return 2;
    if(prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)!=0 || prctl(PR_SET_SECCOMP,SECCOMP_MODE_FILTER,&p)!=0){perror("seccomp");return 77;}
    if(syscall(SYS_clone3,NULL,0)!=-1 || errno!=ENOSYS){fputs("clone3 is still there\n",stderr);return 1;}
    execv(argv[1],argv+1);
    perror(argv[1]);
    return 127;
}
