/* The programs that the tests of managed workloads run: small, local, and gone when their
   input ends unless their name says otherwise. No network, no files, nothing to install.
     workload_guest WHAT [NUMBER]
   Frames are a 32-bit little-endian length and as many bytes, read from 3 and written to 4,
   for a second link from 5 and to 6. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
static void nap(long ms){struct timespec t={ms/1000,ms%1000*1000000};while(nanosleep(&t,&t)!=0 && errno==EINTR){}}
static void say(const char *s){size_t n=strlen(s);while(n){ssize_t k=write(1,s,n);if(k<=0)exit(9);s+=k;n-=(size_t)k;}}
static int whole(int fd,unsigned char *p,uint32_t n) {
    for(uint32_t got=0;got<n;) {
        ssize_t k=read(fd,p+got,n-got);
        if(k==0)return 0;
        if(k<0){if(errno==EAGAIN){struct pollfd w={fd,POLLIN,0};poll(&w,1,-1);continue;}if(errno==EINTR)continue;return 0;}
        got+=(uint32_t)k;
    }
    return 1;
}
static uint32_t frame(int fd,unsigned char *p) {
    if(!whole(fd,p,4))return 0;
    uint32_t n=(uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
    return n && n<=4092 && whole(fd,p+4,n)?n+4:0;
}
static unsigned char packet[4096];
static void out(int fd,const void *p,size_t n) {
    while(write(fd,p,n)!=(ssize_t)n) {
        if(errno!=EAGAIN && errno!=EINTR)exit(9);
        struct pollfd w={fd,POLLOUT,0};poll(&w,1,-1);
    }
}
/* Answers what comes on both links with the same, until both have ended. */
static void echo(void) {
    struct pollfd w[2]={{3,POLLIN,0},{5,POLLIN,0}};
    if(fcntl(5,F_GETFD)<0)w[1].fd=-1;
    while(w[0].fd>=0 || w[1].fd>=0) {
        poll(w,2,-1);
        for(int i=0;i<2;i++) {
            if(w[i].fd<0 || !w[i].revents)continue;
            uint32_t n=frame(w[i].fd,packet);
            if(n)out(w[i].fd+1,packet,n);
            else {close(w[i].fd);close(w[i].fd+1);w[i].fd=-1;}
        }
    }
}
static void until_input_ends(void){while(frame(3,packet)){}}
_Noreturn static void forever(void){for(;;)pause();}
static uint64_t used_ns(void) {
    struct timespec t;clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&t);
    return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec;
}
static char *text_of(const char *path,char *to,size_t size) {
    int f=open(path,O_RDONLY|O_CLOEXEC);
    ssize_t n=f<0?-1:read(f,to,size-1);
    if(f>=0)close(f);
    to[n<0?0:n]=0;
    return to;
}
static const char *line_of(const char *text,const char *key) {
    static char line[200];
    const char *p=strstr(text,key);
    snprintf(line,sizeof(line),"%.*s",p?(int)strcspn(p,"\n"):0,p?p:"");
    return line;
}
/* Everything it can see of how it was started. */
static void report(int argc,char **argv) {
    static char text[8192];char path[64],target[64];struct rlimit r;sigset_t blocked;
    for(int i=0;i<argc;i++)printf("arg %d=[%s]\n",i,argv[i]);
    for(char **e=environ;*e;e++)printf("env [%s]\n",*e);
    for(int fd=0;fd<4096;fd++) {
        int fl=fcntl(fd,F_GETFL);struct stat s;
        if(fl<0)continue;
        snprintf(path,sizeof(path),"/proc/self/fd/%d",fd);
        ssize_t n=readlink(path,target,sizeof(target)-1);target[n<0?0:n]=0;
        fstat(fd,&s);
        printf("fd %d %s %s%s ino=%lu %s capacity=%d cloexec=%d\n",fd,S_ISFIFO(s.st_mode)?"fifo":S_ISCHR(s.st_mode)?"device":"other",
            (fl&O_ACCMODE)==O_RDONLY?"read":(fl&O_ACCMODE)==O_WRONLY?"write":"both",fl&O_NONBLOCK?" nonblocking":"",
            (unsigned long)s.st_ino,strncmp(target,"pipe:[",6)==0?"anonymous":target,
            S_ISFIFO(s.st_mode)?fcntl(fd,F_GETPIPE_SZ):0,fcntl(fd,F_GETFD));
    }
    printf("pid=%ld sid=%ld uid=%ld euid=%ld umask=%03o\n",(long)getpid(),(long)getsid(0),(long)getuid(),(long)geteuid(),(unsigned)umask(0));
    text_of("/proc/self/status",text,sizeof(text));
    printf("%s\n",line_of(text,"NoNewPrivs:"));printf("%s\n",line_of(text,"Threads:"));printf("%s\n",line_of(text,"SigIgn:"));
    printf("%s\n",line_of(text,"CapAmb:"));printf("%s\n",line_of(text,"CapEff:"));
    sigprocmask(SIG_BLOCK,NULL,&blocked);
    int any=0;for(int s=1;s<32;s++)any+=sigismember(&blocked,s)==1;
    printf("blocked=%d\n",any);
    static const struct {const char *name;int what;} limits[]={{"core",RLIMIT_CORE},{"file",RLIMIT_FSIZE},{"descriptors",RLIMIT_NOFILE},{"address",RLIMIT_AS}};
    for(int i=0;i<4;i++){getrlimit((__rlimit_resource_t)limits[i].what,&r);printf("limit %s=%llu of %llu\n",limits[i].name,(unsigned long long)r.rlim_cur,(unsigned long long)r.rlim_max);}
    int death=0;prctl(PR_GET_PDEATHSIG,&death);printf("dies_with=%d\n",death);
    printf("cwd=%s\n",getcwd(path,sizeof(path)));
    printf("cgroup=%s",text_of("/proc/self/cgroup",text,sizeof(text)));
}
int main(int argc,char **argv) {
    const char *what=argc>1?argv[1]:"";
    long n=argc>2?strtol(argv[2],NULL,10):0;
    if(!strcmp(what,"clean"))return 0;
    if(!strcmp(what,"exit"))return (int)n;
    if(!strcmp(what,"raise")){raise((int)n);return 0;}
    if(!strcmp(what,"report")){report(argc,argv);fflush(stdout);return 0;}
    if(!strcmp(what,"late")){nap(n);say("READY\n");echo();return 0;}
    if(!strcmp(what,"silent")){until_input_ends();return 0;}
    if(!strcmp(what,"echo")){say("READY\n");echo();return 0;}
    if(!strcmp(what,"close-input")){close(3);say("READY\n");forever();}
    if(!strcmp(what,"close-output")){close(4);say("READY\n");until_input_ends();return 0;}
    if(!strcmp(what,"close-diagnostics")){say("READY\n");close(1);close(2);echo();return 0;}
    if(!strcmp(what,"stubborn")){signal(SIGTERM,SIG_IGN);say("READY\n");forever();}
    if(!strcmp(what,"chatter")) {               /* n bytes on each output, and answers meanwhile */
        pid_t p=fork();
        if(p==0){
            char line[64];memset(line,'x',sizeof(line));line[63]='\n';
            for(long i=0;i<n;i+=64)if(write(1,line,64)<0 || write(2,line,64)<0)_exit(1);
            _exit(0);
        }
        echo();return p<0;
    }
    if(!strcmp(what,"eat") || !strcmp(what,"swell")) {   /* n MiB, touched one after the other, and kept; swell: slowly, and only once it is READY */
        if(what[0]=='s')say("READY\n");
        for(long i=0;i<n;i++) {
            if(what[0]=='s')nanosleep(&(struct timespec){0,20000000},NULL);
            char *p=mmap(NULL,1<<20,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
            if(p==MAP_FAILED){say("REFUSED\n");return 0;}
            memset(p,(int)i|1,1<<20);
        }
        if(what[0]=='e')say("READY\n");
        until_input_ends();return 0;
    }
    if(!strcmp(what,"fork")) {                  /* n processes that outlive it if they are let */
        long made=0;
        for(long i=0;i<n;i++) {
            pid_t p=fork();
            if(p<0)break;
            if(p==0){for(int f=0;f<64;f++)close(f);signal(SIGTERM,SIG_IGN);if(i%2)setsid();forever();}
            made++;
        }
        char line[40];snprintf(line,sizeof(line),"made=%ld\nREADY\n",made);
        say(line);until_input_ends();return 0;
    }
    if(!strcmp(what,"spin")) {                  /* says every ms of processor time that it got, n times */
        say("READY\n");
        uint64_t next=1000000;
        for(long i=0;i<n;i++){while(used_ns()<next){}next+=1000000;say(".\n");}
        return 0;
    }
    if(!strcmp(what,"raise-limit")) {           /* its own, which a program of the same user can */
        char path[600],text[512];
        text_of("/proc/self/cgroup",text,sizeof(text));
        text[strcspn(text,"\n")]=0;
        snprintf(path,sizeof(path),"/sys/fs/cgroup%s/memory.max",text+3);
        int f=open(path,O_WRONLY);
        say(f>=0 && write(f,"max",3)==3?"raised\nREADY\n":"could not\nREADY\n");
        until_input_ends();return 0;
    }
    if(!strcmp(what,"write-file")) {            /* one byte into a file of its own without a name */
        int f=memfd_create("x",0);
        if(f<0)return 2;
        return write(f,"x",1)==1?0:1;
    }
    /* The rest answers the first frame, each in its own bad way. */
    say("READY\n");
    uint32_t k=frame(3,packet);
    if(!k)return 1;
    if(!strcmp(what,"pieces")) {
        do for(uint32_t i=0;i<k;i++){out(4,packet+i,1);if(i<8)nap(1);}while((k=frame(3,packet))!=0);
        return 0;
    }
    if(!strcmp(what,"truncated")){out(4,packet,k-1);close(4);until_input_ends();return 0;}
    if(!strcmp(what,"half-prefix")){out(4,packet,2);until_input_ends();return 0;}
    if(!strcmp(what,"zero")){out(4,"\0\0\0\0",4);until_input_ends();return 0;}
    if(!strcmp(what,"oversized")){out(4,"\377\377\0\0",4);until_input_ends();return 0;}
    if(!strcmp(what,"mute")){until_input_ends();return 0;}
    if(!strcmp(what,"dies"))_exit(5);
    if(!strcmp(what,"flood")) {                 /* n frames that nobody has asked for */
        for(long i=0;i<n;i++)out(4,packet,k);
        until_input_ends();return 0;
    }
    if(!strcmp(what,"stops-reading")){say("STOPPED\n");forever();}
    return 64;
}
