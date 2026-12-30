/* The first and only system program of the machine that contained_vm.py starts: provides what
   systemd's delegation provides, a control group that an ordinary user may divide, runs the
   programs of /run.list in it as that user, says how each ended, and switches the machine off.
   There is no disk, no network and no other user program. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#define GROUP "/sys/fs/cgroup/delegated"
#define USER 1000

_Noreturn static void off(int bad) {
    printf("MACHINE %s\n",bad?"FAILED":"DONE");
    fflush(stdout);sync();
    reboot(RB_POWER_OFF);
    for(;;)pause();
}
static void need(int ok,const char *what){if(!ok){printf("cannot %s: %s\n",what,strerror(errno));off(1);}}
static int put(const char *path,const char *text) {
    int f=open(path,O_WRONLY|O_CLOEXEC);
    if(f<0)return 0;
    ssize_t n=write(f,text,strlen(text));int e=errno;
    close(f);errno=e;
    return n==(ssize_t)strlen(text);
}
static char *get(const char *path) {
    static char text[4096];int f=open(path,O_RDONLY|O_CLOEXEC);
    ssize_t n=f<0?0:read(f,text,sizeof(text)-1);
    if(f>=0)close(f);
    text[n<0?0:n]=0;text[strcspn(text,"\n")]=0;
    return text;
}
static void give(const char *path){need(chown(path,USER,USER)==0,path);}
int main(void) {
    setvbuf(stdout,NULL,_IOLBF,0);
    need(mount("proc","/proc","proc",0,NULL)==0 && mount("sys","/sys","sysfs",0,NULL)==0,"mount proc and sys");
    (void)mount("dev","/dev","devtmpfs",0,NULL);
    need(mount("cgroup2","/sys/fs/cgroup","cgroup2",0,"nsdelegate")==0,"mount cgroup2");
    need(mount("tmp","/tmp","tmpfs",0,"size=16m,mode=1777")==0,"mount tmp");
    /* The loopback address, for programs that serve themselves; there is no other device. */
    struct ifreq lo={.ifr_name="lo",.ifr_flags=IFF_UP|IFF_RUNNING};int net=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
    if(net>=0){(void)ioctl(net,SIOCSIFFLAGS,&lo);close(net);}
    struct utsname u;uname(&u);
    printf("KERNEL %s %s %s\n",u.sysname,u.release,u.machine);
    printf("CONTROLLERS %s\n",get("/sys/fs/cgroup/cgroup.controllers"));
    printf("SWAPS %s\n",get("/proc/swaps"));
    printf("LANDLOCK %ld\n",syscall(SYS_landlock_create_ruleset,NULL,0,1u));
    need(put("/sys/fs/cgroup/cgroup.subtree_control","+memory +pids +cpu"),"enable controllers");
    need(mkdir(GROUP,0755)==0,"make the group");
    give(GROUP);give(GROUP "/cgroup.procs");give(GROUP "/cgroup.subtree_control");give(GROUP "/cgroup.threads");
    FILE *list=fopen("/run.list","r");
    need(list!=NULL,"read the list");
    char line[512];int bad=0,first=1;
    while(fgets(line,sizeof(line),list)) {
        char *word[17];int n=0;
        for(char *p=strtok(line," \n");p && n<16;p=strtok(NULL," \n"))word[n++]=p;
        word[n]=NULL;
        if(!n)continue;
        printf("RUN %s\n",word[0]);
        pid_t pid=fork();
        if(pid==0) {
            need(put(first?GROUP "/cgroup.procs":GROUP "/supervisor/cgroup.procs","0"),"enter the group");
            need(setgroups(0,NULL)==0 && setresgid(USER,USER,USER)==0 && setresuid(USER,USER,USER)==0,"become the user");
            /* From here on what aios-run --delegate does. */
            if(first) {
                need(mkdir(GROUP "/supervisor",0755)==0 && mkdir(GROUP "/workloads",0755)==0,"divide the group");
                need(put(GROUP "/supervisor/cgroup.procs","0"),"move aside");
                need(put(GROUP "/cgroup.subtree_control","+memory +pids +cpu"),"pass the controllers on");
            }
            char *environment[]={"AIOS_GROUP=" GROUP "/workloads","AIOS_GUEST=/bin/workload_guest",
                "AIOS_ELPIS_GUEST=/bin/elpis_contract_guest","AIOS_WEB_GUEST=/bin/web_engine_guest","HOME=/","PATH=/bin",NULL};
            execve(word[0],word,environment);
            need(0,word[0]);
        }
        /* What a program has left behind comes to the first process when it ends, as everywhere. */
        int status,adopted=0;
        for(pid_t one;(one=waitpid(-1,&status,0))!=pid;adopted++)need(one>0,"wait");
        int code=WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);
        bad|=code!=0;first=0;
        printf("RESULT %s %d\n",word[0],code);
        /* Nothing that it has started is still there. */
        while((pid=waitpid(-1,NULL,WNOHANG))>0)adopted++;
        const int living=pid==0,groups=strcmp(get(GROUP "/workloads/cgroup.stat"),"nr_descendants 0")!=0;
        printf("LEFT living=%d groups=%d (collected of others: %d)\n",living,groups,adopted);
        bad|=living || groups;
    }
    off(bad);
}
