/* Managed workloads as real processes, without control groups: how a program is started, how
   it ends, what goes over the pipes, what is left. Limits on memory are not tested here and
   nothing here says that they work: that is process_contained, which needs a delegated group. */
#define _GNU_SOURCE
#include "support/aios_test.h"
#include "support/process_rig.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

static process_rig r;
#define T r.t
#define SECOND UINT64_C(1000000000)
static aios_processes_stats stats(void){aios_processes_stats s;MUST(aios_processes_get_stats(r.p,&s)==AIOS_OK);return s;}
static int has(const char *text,const char *what) {
    if(strstr(text,what))return 1;
    fprintf(stderr,"no \"%s\" in:\n%s",what,text);
    return 0;
}
static void test_configuration(void) {
    aios_processes *p=(aios_processes*)1;
    const uint32_t root=geteuid()==0?AIOS_PROCESSES_AS_ROOT:0;
    static const aios_processes_config bad[]={{0,1,NULL,0,0,{0,0}},{1025,1,NULL,0,0,{0,0}},{1,2,NULL,0,0,{0,0}},{1,0,NULL,0,0,{0,0}},
        {1,1,"/x",0,0,{0,0}},{1,0,"relative",0,0,{0,0}},{1,1,NULL,0,2,{0,0}},{1,1,NULL,0,0,{1,0}}};
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++)CHECK(aios_processes_create(&bad[i],&p)==AIOS_INVALID && !p);
    CHECK(aios_processes_create(NULL,&p)==AIOS_INVALID && aios_processes_create(&bad[0],NULL)==AIOS_INVALID);
    aios_processes_config c={1,AIOS_CONTAIN_NONE,NULL,0,0,{0,0}};
    if(root)CHECK(aios_processes_create(&c,&p)==AIOS_REFUSED && !p);
    c.flags=root;
    /* Containment that this directory cannot give is refused, not left out. */
    static const char *const no_group[]={"/","/tmp","/proc","/nonexistent","/dev/null"};
    c.containment=AIOS_CONTAIN_REQUIRED;
    uint32_t before=open_descriptors();
    for(unsigned i=0;i<5;i++){c.group=no_group[i];CHECK(aios_processes_create(&c,&p)==AIOS_REFUSED && !p);}
    CHECK(open_descriptors()==before);
    CHECK(aios_processes_destroy(NULL)==AIOS_INVALID && aios_processes_wait(NULL,0)==AIOS_INVALID && aios_processes_descriptor(NULL)==-1);
}
/* A program made before the adapter grew has room for the first size and no more. */
static void test_adapter(void) {
    aios_processes *p;CHECK(aios_processes_create(&(aios_processes_config){.capacity=1,.containment=AIOS_CONTAIN_NONE,.flags=geteuid()==0?AIOS_PROCESSES_AS_ROOT:0},&p)==AIOS_OK);
    aios_workload_adapter a;unsigned char *b=(unsigned char *)&a;int untouched=1;
    memset(&a,0xee,sizeof(a));CHECK(aios_processes_adapter(p,&a)==AIOS_OK && a.size==AIOS_WORKLOAD_ADAPTER_FIRST && a.context==p && a.start && a.clear);
    for(size_t i=AIOS_WORKLOAD_ADAPTER_FIRST;i<sizeof(a);i++)untouched&=b[i]==0xee;
    CHECK(untouched && aios_processes_adapter_sized(p,&a,sizeof(a))==AIOS_OK && a.size==sizeof(a) && a.usage && a.soft_limit);
    memset(&a,0xee,sizeof(a));CHECK(aios_processes_adapter_sized(p,&a,sizeof(a)+8)==AIOS_INVALID && b[0]==0xee && aios_processes_adapter(p,NULL)==AIOS_INVALID);
    CHECK(aios_processes_destroy(p)==AIOS_OK);
}
static void start_fails(const aios_launch *l,int rc,uint32_t step,int error) {
    aios_workload_spec s=guest_spec();aios_workload h;
    aios_ledger_class before=rig_class(&r.g,AIOS_MEMORY_ALL);uint32_t fds=open_descriptors();uint64_t cleared=stats().cleared;
    s.links=2;
    int got=guest_start(&r,&s,l,&h);
    if(got!=rc)fprintf(stderr,"start: %d, not %d\n",got,rc);
    CHECK(got==rc);
    aios_workload_snapshot q=guest_over(&r,h);
    CHECK(q.state==AIOS_WORKLOAD_FAILED && q.cause==AIOS_CAUSE_NOT_STARTED && q.end==AIOS_END_NOT_STARTED);
    CHECK(stats().failed_step==step && stats().failed_error==error && stats().held==0 && q.code==(step==AIOS_LAUNCH_ARGUMENTS?0:error));
    CHECK(stats().cleared==cleared+(step!=AIOS_LAUNCH_ARGUMENTS));
    aios_ledger_class now=rig_class(&r.g,AIOS_MEMORY_ALL);
    CHECK(now.reserved==before.reserved && now.committed==before.committed && open_descriptors()==fds && children()==0);
}
static void test_launch(void) {
    const aios_launch good=*guest_launch("clean",NULL,2);aios_launch l;
#define WRONG(change) do {l=good;change;start_fails(&l,AIOS_INVALID,AIOS_LAUNCH_ARGUMENTS,EINVAL);} while(0)
    start_fails(NULL,AIOS_INVALID,AIOS_LAUNCH_ARGUMENTS,EINVAL);
    WRONG(l.program="workload_guest");WRONG(l.program=NULL);WRONG(l.arguments=NULL);WRONG(l.flags=4);WRONG(l.reserved=1);
    WRONG(l.links=1);WRONG(l.descriptors=63);WRONG(l.cpu_milli=9);
    static const char *many[AIOS_PROCESS_TEXTS+2],*none[1];
    for(unsigned i=0;i<=AIOS_PROCESS_TEXTS;i++)many[i]="x=";
    WRONG(l.arguments=many);WRONG(l.environment=many);WRONG(l.arguments=none);
    /* Descriptors: taken by the usual three, twice, both directions the same, too high, negative. */
    WRONG(l.link[0].input=0);WRONG(l.link[0].output=2);WRONG(l.link[1].input=3);WRONG(l.link[1].output=5);
    WRONG(l.link[0].output=3);WRONG(l.link[1].input=64);WRONG(l.link[1].output=-1);
    CHECK(stats().started==0);
    /* Limits that need a group are not silently ignored without one. */
    l=good;l.cpu_milli=500;start_fails(&l,AIOS_INTERNAL,AIOS_LAUNCH_GROUP,ENOTSUP);
    CHECK(stats().started==0);
    many[AIOS_PROCESS_TEXTS]=NULL;l=good;l.arguments=l.environment=many;     /* as many as there may be */
    aios_workload_spec s=guest_spec();aios_workload h;
    s.links=2;s.ready=AIOS_READY_AT_ONCE;s.ready_line=NULL;
    CHECK(guest_start(&r,&s,&l,&h)==AIOS_OK && guest_until(&r,h,AIOS_WORKLOAD_RUNNING).pid);
    CHECK(aios_workload_drain(T,h,SECOND*5,0)==AIOS_OK && guest_over(&r,h).code==1);
    /* The new process finds out, and says which step it was. */
    static const struct {const char *path;int error;} programs[]={{"/nonexistent/program",ENOENT},{"/etc",EACCES},{"/etc/passwd",EACCES},{"/etc/passwd/x",ENOTDIR}};
    for(int i=0;i<4;i++) {
        l=good;l.program=programs[i].path;
        CHECK(guest_start(&r,&s,&l,&h)==AIOS_OK);
        aios_workload_snapshot q=guest_over(&r,h);
        CHECK(q.state==AIOS_WORKLOAD_FAILED && q.cause==AIOS_CAUSE_NOT_STARTED && q.code==programs[i].error);
        CHECK(stats().failed_step==AIOS_LAUNCH_EXECUTE && stats().failed_error==programs[i].error && stats().held==0);
    }
}
/* What a program sees of its start, by its own report. */
static void test_surroundings(void) {
    static const char odd[]="$(id) `id` ; rm -rf * | \"quoted\" 'single' \\ \t~ > /tmp/x &";
    static const char *arguments[]={"any name","report",odd,"",NULL},*environment[]={"ONLY=this one","TWO=$HOME",NULL};
    aios_launch l=*guest_launch("report",NULL,2);
    l.arguments=arguments;l.environment=environment;l.descriptors=100;l.flags=AIOS_LAUNCH_NONBLOCKING;
    /* Things that must not get through: open files, a variable, a blocked and an ignored signal. */
    int leak[3]={open("/dev/null",O_RDWR),dup2(0,57),dup2(0,300)};
    CHECK(leak[0]>=0 && setenv("SECRET_OF_THE_PARENT","1",1)==0);
    sigset_t s,old;sigemptyset(&s);sigaddset(&s,SIGUSR1);sigaddset(&s,SIGTERM);
    pthread_sigmask(SIG_BLOCK,&s,&old);
    void (*before)(int)=signal(SIGUSR2,SIG_IGN);
    aios_workload_spec w=guest_spec();aios_workload h;
    w.links=2;w.ready=AIOS_READY_AT_ONCE;w.ready_line=NULL;
    CHECK(guest_start(&r,&w,&l,&h)==AIOS_OK);
    pthread_sigmask(SIG_SETMASK,&old,NULL);signal(SIGUSR2,before);
    long pid=0;
    for(;;){aios_workload_snapshot q=guest_look(&r,h);if(q.pid)pid=(long)q.pid;if(q.state>=AIOS_WORKLOAD_ENDED)break;MUST(aios_workload_step(T,h,NULL)==AIOS_OK);}
    CHECK(guest_look(&r,h).cause==AIOS_CAUSE_COMPLETED && pid);
    const char *text=guest_said(&r,h,0);char line[200];
    snprintf(line,sizeof(line),"arg 2=[%s]\n",odd);
    CHECK(has(text,"arg 0=[any name]\narg 1=[report]\n") && has(text,line) && has(text,"arg 3=[]\nenv [ONLY=this one]\nenv [TWO=$HOME]\nfd 0 device read "));
    CHECK(!strstr(text,"SECRET"));
    CHECK(has(text,"/dev/null capacity=0 cloexec=0\nfd 1 fifo write ino=") && has(text,"\nfd 2 fifo write ino=") && has(text,"\nfd 3 fifo read nonblocking ino="));
    CHECK(has(text,"\nfd 4 fifo write nonblocking ino=") && has(text,"\nfd 5 fifo read nonblocking ino=") && has(text,"\nfd 6 fifo write nonblocking ino="));
    unsigned long ino[6];int fds=0;
    for(const char *p=text;(p=strstr(p,"\nfd "))!=NULL;p++) {
        if(fds && fds<7){const char *q=strstr(p,"ino=");ino[fds-1]=strtoul(q+4,NULL,10);CHECK(strstr(q,"anonymous") && strstr(q,"cloexec=0"));}
        fds++;
    }
    CHECK(fds==7);                             /* 0 to 6, and nothing else */
    for(int i=0;i<6;i++)for(int k=0;k<i;k++)CHECK(ino[i]!=ino[k]);
    snprintf(line,sizeof(line),"\npid=%ld sid=%ld uid=%ld euid=%ld umask=077\n",pid,pid,(long)getuid(),(long)geteuid());
    CHECK(has(text,line) && has(text,"NoNewPrivs:\t1\n") && has(text,"Threads:\t1\n") && has(text,"SigIgn:\t0000000000000000\n"));
    CHECK(has(text,"CapAmb:\t0000000000000000\n") && has(text,"\nblocked=0\n"));
    /* One byte, so that neither a file nor a program of the system gets a core. Where this process may
       have less itself (sudo starts everything with 0) it stays at that, and nobody can raise it again. */
    struct rlimit mine;CHECK(getrlimit(RLIMIT_CORE,&mine)==0);
    const unsigned core=mine.rlim_max<1?0:1;
    printf("COUNTERS process core_limit_inherited=%lld given=%u\n",(long long)mine.rlim_max,core);
    snprintf(line,sizeof(line),"limit core=%u of %u\nlimit file=0 of 0\nlimit descriptors=100 of 100\n",core,core);
    CHECK(has(text,line));
    CHECK(has(text,"\ndies_with=9\ncwd=/\n") && guest_said(&r,h,1)[0]==0);
    CHECK(aios_workload_retire(T,h)==AIOS_OK);
    close(leak[0]);close(57);close(300);
    /* Blocking ends unless it is asked for the other kind; ours do not block in any case. */
    l=*guest_launch("report",NULL,2);l.address_bytes=512*MIB;l.flags=AIOS_LAUNCH_OUTLIVES_THREAD;
    CHECK(guest_start(&r,&w,&l,&h)==AIOS_OK);guest_until(&r,h,AIOS_WORKLOAD_ENDED);
    text=guest_said(&r,h,0);
    CHECK(has(text,"\nfd 3 fifo read ino=") && has(text,"\nfd 6 fifo write ino=") && has(text,"limit address=536870912 of 536870912\n") && has(text,"dies_with=0\n"));
    CHECK(!strstr(text,"env [") && aios_workload_retire(T,h)==AIOS_OK);
}
static aios_workload_snapshot life(const char *what,const char *number,uint32_t stop,uint64_t ready_ns,uint64_t grace,int escalate) {
    aios_workload_spec s=guest_spec();aios_workload h;
    s.stop=stop;s.ready_ns=ready_ns;
    MUST(guest_start(&r,&s,guest_launch(what,number,1),&h)==AIOS_OK);
    for(int asked=0;;) {
        aios_workload_snapshot q=guest_look(&r,h);
        if(q.state>=AIOS_WORKLOAD_ENDED)return guest_over(&r,h);
        if(q.state==AIOS_WORKLOAD_RUNNING && !asked){MUST(aios_workload_drain(T,h,grace,escalate)==AIOS_OK);asked=1;}
        guest_step(&r,h);
    }
}
static void ended(aios_workload_snapshot q,uint32_t state,uint32_t cause,uint32_t end,int32_t code) {
    if(q.state!=state || q.cause!=cause || q.end!=end || q.code!=code)fprintf(stderr,"state %u cause %u end %u code %d\n",q.state,q.cause,q.end,q.code);
    CHECK(q.state==state && q.cause==cause && q.end==end && q.code==code);
}
static void test_lives(void) {
    const uint32_t input=AIOS_STOP_BY_INPUT,sig=AIOS_STOP_BY_SIGNAL;const uint64_t ms=1000000;
    uint32_t fds=open_descriptors();
    ended(life("echo",NULL,input,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_ENDED,AIOS_CAUSE_COMPLETED,AIOS_END_EXIT,0);
    ended(life("echo",NULL,sig,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_ENDED,AIOS_CAUSE_STOPPED,AIOS_END_ASKED,SIGTERM);
    ended(life("late","150",input,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_ENDED,AIOS_CAUSE_COMPLETED,AIOS_END_EXIT,0);
    ended(life("late","5000",input,100*ms,10*SECOND,0),AIOS_WORKLOAD_FAILED,AIOS_CAUSE_NOT_READY,AIOS_END_SIGNAL,SIGKILL);
    ended(life("silent",NULL,input,100*ms,10*SECOND,0),AIOS_WORKLOAD_FAILED,AIOS_CAUSE_NOT_READY,AIOS_END_SIGNAL,SIGKILL);
    ended(life("clean",NULL,input,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_FAILED,AIOS_CAUSE_NOT_READY,AIOS_END_EXIT,0);
    ended(life("exit","77",input,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_FAILED,AIOS_CAUSE_EXIT_CODE,AIOS_END_EXIT,77);
    ended(life("raise","11",input,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_FAILED,AIOS_CAUSE_SIGNAL,AIOS_END_SIGNAL,SIGSEGV);
    ended(life("raise","15",input,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_FAILED,AIOS_CAUSE_SIGNAL,AIOS_END_SIGNAL,SIGTERM);   /* not ours */
    ended(life("stubborn",NULL,input|sig,10*SECOND,100*ms,1),AIOS_WORKLOAD_FAILED,AIOS_CAUSE_OVERDUE,AIOS_END_SIGNAL,SIGKILL);
    ended(life("close-input",NULL,input|sig,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_ENDED,AIOS_CAUSE_STOPPED,AIOS_END_ASKED,SIGTERM);
    ended(life("close-output",NULL,input,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_ENDED,AIOS_CAUSE_COMPLETED,AIOS_END_EXIT,0);
    ended(life("close-diagnostics",NULL,input,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_ENDED,AIOS_CAUSE_COMPLETED,AIOS_END_EXIT,0);
    /* It may not write a file. */
    ended(life("write-file",NULL,input,10*SECOND,10*SECOND,0),AIOS_WORKLOAD_FAILED,AIOS_CAUSE_SIGNAL,AIOS_END_SIGNAL,SIGXFSZ);
    CHECK(open_descriptors()==fds && children()==0);
    /* Ended while it starts, at each of several moments. */
    for(int i=0;i<60;i++) {
        aios_workload_spec s=guest_spec();aios_workload h;s.stop=input|sig;
        MUST(guest_start(&r,&s,guest_launch("late","20",1),&h)==AIOS_OK);
        for(int k=0;k<i%6;k++)MUST(aios_workload_step(T,h,NULL)==AIOS_OK);
        MUST((i&1?aios_workload_terminate(T,h):aios_workload_drain(T,h,5*SECOND,1))==AIOS_OK);
        aios_workload_snapshot q=guest_over(&r,h);
        MUST(q.state==AIOS_WORKLOAD_ENDED && (q.cause==AIOS_CAUSE_TERMINATED || q.cause==AIOS_CAUSE_STOPPED || q.cause==AIOS_CAUSE_COMPLETED));
    }
    CHECK(open_descriptors()==fds && children()==0);
    /* A limit of its own is met by the program, which copes. */
    aios_workload_spec s=guest_spec();aios_workload h;
    aios_launch l=*guest_launch("eat","64",1);l.address_bytes=32*MIB;
    CHECK(guest_start(&r,&s,&l,&h)==AIOS_OK);
    aios_workload_snapshot q;
    while((q=guest_look(&r,h)).state<AIOS_WORKLOAD_ENDED)MUST(aios_workload_step(T,h,NULL)==AIOS_OK);
    CHECK(!strcmp(guest_said(&r,h,0),"REFUSED\n") && q.code==0 && aios_workload_retire(T,h)==AIOS_OK);
    /* Its session goes with it, also what it has left there; what has left the session is not
       found without a group. That is why containment is the default. */
    h=guest_running(&r,NULL,"fork","1");
    CHECK(has(guest_said(&r,h,0),"made=1\n"));
    CHECK(aios_workload_drain(T,h,5*SECOND,1)==AIOS_OK && guest_over(&r,h).cause==AIOS_CAUSE_COMPLETED);
    CHECK(children()==0);
}
static void ask(aios_workload h,uint32_t link,const void *p,uint32_t n,uint64_t ns) {
    for(;;) {
        int rc=aios_workload_send(T,h,link,p,n,ns);
        if(rc==AIOS_OK)return;
        MUST(rc==AIOS_BUSY);(void)aios_processes_wait(r.p,1000000);
    }
}
static int hear(aios_workload h,uint32_t link,void *p,uint32_t size,uint32_t *n) {
    for(;;) {
        int rc=aios_workload_receive(T,h,link,p,size,n);
        if(rc!=AIOS_BUSY)return rc;
        guest_step(&r,h);
    }
}
static unsigned char out[4200],in[4096];
static void bad_peer(const char *what,uint32_t condition,int rc) {
    uint32_t n;aios_workload h=guest_running(&r,NULL,what,"3");
    rig_sample(&r.g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
    MUST(aios_workload_send(T,h,0,out,100,UINT64_C(300000000))==AIOS_OK);
    int got=hear(h,0,in,sizeof(in),&n);
    aios_workload_snapshot q=guest_look(&r,h);
    if(got!=rc || q.link[0].condition!=condition)fprintf(stderr,"%s: %d, link %u\n",what,got,q.link[0].condition);
    CHECK(got==rc && q.link[0].condition==condition && q.outstanding==0);
    CHECK(aios_workload_send(T,h,0,out,1,SECOND)==(q.state==AIOS_WORKLOAD_RUNNING?AIOS_LOST:AIOS_INVALID));   /* no second try, no reconnection */
    if(q.state==AIOS_WORKLOAD_RUNNING)MUST(aios_workload_drain(T,h,2*SECOND,1)==AIOS_OK);
    (void)guest_over(&r,h);
}
static void test_links(void) {
    uint32_t n;
    aios_workload_spec two=guest_spec();two.links=2;
    aios_workload h=guest_running(&r,&two,"echo",NULL);
    rig_sample(&r.g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
    static const uint32_t lengths[]={1,2,3,4,5,24,128,160,511,512,2307,2308,4091,4092};
    for(unsigned i=0;i<sizeof(lengths)/sizeof(lengths[0]);i++)for(uint32_t link=0;link<2;link++) {
        ask(h,link,out+i,lengths[i],SECOND*5);
        MUST(hear(h,link,in,sizeof(in),&n)==AIOS_OK && n==lengths[i] && !memcmp(in,out+i,n));
    }
    CHECK(guest_look(&r,h).link[0].received==14 && guest_look(&r,h).link[1].sent==14);
    CHECK(aios_workload_drain(T,h,5*SECOND,0)==AIOS_OK && guest_over(&r,h).cause==AIOS_CAUSE_COMPLETED);
    /* A byte at a time. */
    h=guest_running(&r,NULL,"pieces",NULL);
    rig_sample(&r.g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
    for(uint32_t k=1;k<200;k+=37){ask(h,0,out,k,SECOND*5);MUST(hear(h,0,in,sizeof(in),&n)==AIOS_OK && n==k && !memcmp(in,out,n));}
    CHECK(aios_workload_drain(T,h,5*SECOND,0)==AIOS_OK && guest_over(&r,h).cause==AIOS_CAUSE_COMPLETED);
    bad_peer("truncated",AIOS_LINK_TRUNCATED,AIOS_LOST);
    bad_peer("half-prefix",AIOS_LINK_TOO_SLOW,AIOS_EXPIRED);
    bad_peer("zero",AIOS_LINK_BAD_LENGTH,AIOS_LOST);
    bad_peer("oversized",AIOS_LINK_BAD_LENGTH,AIOS_LOST);
    bad_peer("mute",AIOS_LINK_TOO_SLOW,AIOS_EXPIRED);
    bad_peer("dies",AIOS_LINK_HUNG_UP,AIOS_LOST);
    /* Its input is closed: writing there would end this program by a signal. */
    CHECK(signal(SIGPIPE,SIG_DFL)!=SIG_ERR);
    h=guest_running(&r,NULL,"close-input",NULL);
    rig_sample(&r.g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(aios_workload_send(T,h,0,out,10,SECOND)==AIOS_LOST && guest_look(&r,h).link[0].condition==AIOS_LINK_HUNG_UP);
    CHECK(guest_look(&r,h).state==AIOS_WORKLOAD_RUNNING && aios_workload_terminate(T,h)==AIOS_OK);guest_over(&r,h);
    /* More than anybody has asked for: it is stopped by the pipe, and nothing is stored for it. */
    h=guest_running(&r,NULL,"flood","500");
    rig_sample(&r.g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
    ask(h,0,out,4000,SECOND*5);
    for(int i=0;i<20;i++){MUST(aios_workload_step(T,h,NULL)==AIOS_OK);rig_nap();}
    CHECK(guest_look(&r,h).link[0].received==1);
    for(int i=0;i<500;i++)MUST(hear(h,0,in,sizeof(in),&n)==AIOS_OK && n==4000 && !memcmp(in,out,n));
    CHECK(aios_workload_drain(T,h,5*SECOND,0)==AIOS_OK && guest_over(&r,h).cause==AIOS_CAUSE_COMPLETED);
    /* It stops reading: one frame waits, the others are refused, the time runs out, and the
       other link and the other workload go on. */
    h=guest_running(&r,NULL,"stops-reading",NULL);
    aios_workload other=guest_running(&r,&two,"echo",NULL);
    rig_sample(&r.g,2,2048*MIB,AIOS_PRESSURE_NORMAL);
    uint32_t sent=1;
    MUST(aios_workload_send(T,h,0,out,4092,0)==AIOS_OK);
    while(!strstr(guest_said(&r,h,0),"STOPPED"))guest_step(&r,h);          /* it takes one, and no more */
    while(guest_look(&r,h).link[0].later==0 && sent<100){MUST(aios_workload_send(T,h,0,out,4092,0)==AIOS_OK);sent++;}
    CHECK(sent<100 && guest_look(&r,h).outstanding==1 && aios_workload_send(T,h,0,out,4092,0)==AIOS_BUSY);
    for(int i=0;i<200;i++) {
        ask(other,(uint32_t)i&1,out,50,SECOND*5);MUST(hear(other,(uint32_t)i&1,in,sizeof(in),&n)==AIOS_OK && n==50);
        MUST(aios_workload_step(T,h,NULL)==AIOS_OK);
    }
    CHECK(guest_look(&r,h).link[0].later>=200 && guest_look(&r,h).link[0].sent==sent-1);
    while(guest_look(&r,h).outstanding){MUST(aios_workload_step(T,h,NULL)==AIOS_OK);rig_nap();}
    CHECK(guest_look(&r,h).link[0].expired==1 && guest_look(&r,h).link[0].condition==AIOS_LINK_OPEN);
    CHECK(aios_workload_terminate(T,h)==AIOS_OK && aios_workload_terminate(T,other)==AIOS_OK);guest_over(&r,h);guest_over(&r,other);
}
static void test_diagnostics(void) {
    /* 4 MB on each output while it answers: the newest is kept, the rest counted, nobody waits. */
    aios_workload_spec s=guest_spec();s.ready=AIOS_READY_AT_ONCE;s.ready_line=NULL;
    aios_workload h=guest_running(&r,&s,"chatter","4000000");uint32_t n,answers=0;
    rig_sample(&r.g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
    aios_workload_snapshot q;
    do {
        ask(h,0,out,64,SECOND*5);MUST(hear(h,0,in,sizeof(in),&n)==AIOS_OK && n==64);answers++;
        q=guest_look(&r,h);
    } while(q.output_bytes[0]<4000000 || q.output_bytes[1]<4000000);
    CHECK(answers>10 && q.output_bytes[0]==4000000 && q.dropped_bytes[0]==4000000-16384 && q.dropped_lines[1]==62500-256);
    CHECK(strlen(guest_said(&r,h,1))==16384);
    CHECK(aios_workload_drain(T,h,5*SECOND,0)==AIOS_OK && guest_over(&r,h).cause==AIOS_CAUSE_COMPLETED);
    /* Nobody looks at them at all: only the program itself waits, and it can still be ended. */
    h=guest_running(&r,&s,"chatter","4000000");
    rig_nap();
    CHECK(aios_workload_terminate(T,h)==AIOS_OK && guest_over(&r,h).cause==AIOS_CAUSE_TERMINATED);
}
static void test_measurements(void) {
    aios_workload h=guest_running(&r,NULL,"eat","20");
    aios_workload_snapshot q;
    do {MUST(aios_workload_step(T,h,NULL)==AIOS_OK);rig_nap();q=guest_look(&r,h);} while(q.resident_bytes<20*MIB);
    CHECK(q.resident_bytes<64*MIB && q.drawn_bytes==q.resident_bytes && q.reserved_bytes==64*MIB);
    /* Nothing else is known here, and so nothing else is said. */
    CHECK(q.known==(AIOS_WORKLOAD_KNOWS_PID|AIOS_WORKLOAD_KNOWS_RESIDENT) && !q.ceiling_bytes && !q.current_bytes && !q.peak_bytes);
    CHECK(aios_workload_freeze(T,h,1)==AIOS_REFUSED && !guest_look(&r,h).frozen);
    CHECK(aios_workload_drain(T,h,5*SECOND,0)==AIOS_OK);guest_over(&r,h);
}
/* The rest of the program: its signals, its descriptors, its own waiting, its threads. */
static void *starter(void *argument) {
    aios_workload *h=argument;aios_workload_spec s=guest_spec();s.ready=AIOS_READY_AT_ONCE;s.ready_line=NULL;
    aios_launch l=*guest_launch("silent",NULL,1);
    MUST(guest_start(&r,&s,&l,&h[0])==AIOS_OK);l.flags=AIOS_LAUNCH_OUTLIVES_THREAD;MUST(guest_start(&r,&s,&l,&h[1])==AIOS_OK);
    guest_until(&r,h[0],AIOS_WORKLOAD_RUNNING);guest_until(&r,h[1],AIOS_WORKLOAD_RUNNING);
    return NULL;
}
static void test_neighbours(void) {
    /* Few descriptors: whichever cannot be had, nothing stays open and nothing stays reserved. */
    struct rlimit old,few;CHECK(getrlimit(RLIMIT_NOFILE,&old)==0);
    uint32_t have=open_descriptors();few=old;
    int failures=0,done=0;
    for(uint32_t more=0;!done;more++) {
        aios_workload_spec s=guest_spec();aios_workload h;aios_launch l=*guest_launch("echo",NULL,2);
        s.links=2;MUST(more<40 && aios_workload_register(T,&s,&h)==AIOS_OK && aios_workload_admit(T,h)==AIOS_OK);
        few.rlim_cur=have+more;MUST(setrlimit(RLIMIT_NOFILE,&few)==0);
        int rc=aios_workload_start(T,h,&l);
        MUST(setrlimit(RLIMIT_NOFILE,&old)==0);
        if(rc==AIOS_OK) {                      /* here, but its own copies above 64 may not fit */
            aios_workload_snapshot q;
            do {MUST(aios_workload_step(T,h,NULL)==AIOS_OK);q=guest_look(&r,h);} while(q.state==AIOS_WORKLOAD_STARTING);
            CHECK(q.state!=AIOS_WORKLOAD_FAILED || q.cause==AIOS_CAUSE_NOT_STARTED);
            CHECK(stats().failed_step==AIOS_LAUNCH_DESCRIPTORS || q.state==AIOS_WORKLOAD_RUNNING || q.state==AIOS_WORKLOAD_CLEARING);
            done=1;
            if(q.state==AIOS_WORKLOAD_RUNNING)MUST(aios_workload_terminate(T,h)==AIOS_OK);
        } else {CHECK(rc==AIOS_NOMEM && (stats().failed_step==AIOS_LAUNCH_PIPES || stats().failed_step==AIOS_LAUNCH_CREATE));failures++;}
        guest_over(&r,h);
        CHECK(open_descriptors()==have && children()==0 && stats().held==0);
    }
    CHECK(failures>=15);
    /* The application collects every child it finds: then how it ended is not known. */
    aios_workload h=guest_running(&r,NULL,"echo",NULL);
    pid_t pid=(pid_t)guest_look(&r,h).pid;int status;
    CHECK(kill(pid,SIGKILL)==0 && waitpid(-1,&status,0)==pid);
    aios_workload_snapshot q=guest_over(&r,h);
    CHECK(q.state==AIOS_WORKLOAD_FAILED && q.cause==AIOS_CAUSE_UNKNOWN && q.end==AIOS_END_UNKNOWN);
    /* It ends with the thread that started it, or not. */
    aios_workload both[2];pthread_t t;
    CHECK(pthread_create(&t,NULL,starter,both)==0 && pthread_join(t,NULL)==0);
    q=guest_over(&r,both[0]);
    CHECK(q.cause==AIOS_CAUSE_SIGNAL && q.code==SIGKILL && guest_look(&r,both[1]).state==AIOS_WORKLOAD_RUNNING);
    MUST(aios_workload_step(T,both[1],NULL)==AIOS_OK && guest_look(&r,both[1]).state==AIOS_WORKLOAD_RUNNING);
    CHECK(aios_workload_drain(T,both[1],5*SECOND,0)==AIOS_OK && guest_over(&r,both[1]).cause==AIOS_CAUSE_COMPLETED);
}
/* Seen from outside: when this program is killed, nothing that it has started stays. What loses its
   parent comes to this process, not to the first one of the system: that of a container may collect
   nothing, and here it is seen what ended them. */
static void test_orphans(void) {
    int p[2];CHECK(pipe(p)==0 && children()==0 && prctl(PR_SET_CHILD_SUBREAPER,1,0,0,0)==0);
    pid_t me=fork();
    MUST(me>=0);
    if(me==0) {
        close(p[0]);
        process_rig own;rig_processes_open(&own,NULL,2,1);
        pid_t made[2];
        for(int i=0;i<2;i++) {
            aios_workload_spec s=guest_spec();s.ready_ns=UINT64_MAX;
            aios_workload h=guest_running(&own,&s,"stubborn",NULL);
            made[i]=(pid_t)guest_look(&own,h).pid;
        }
        if(write(p[1],made,sizeof(made))!=sizeof(made))_exit(1);
        for(;;)pause();
    }
    close(p[1]);
    pid_t made[2];CHECK(read(p[0],made,sizeof(made))==(ssize_t)sizeof(made) && kill(made[0],0)==0 && kill(made[1],0)==0);
    CHECK(kill(me,SIGKILL)==0 && waitpid(me,NULL,0)==me);
    for(int i=0;i<2;i++) {
        int status=0;pid_t got;
        AWAIT((got=waitpid(made[i],&status,WNOHANG))!=0);
        CHECK(got==made[i] && WIFSIGNALED(status) && WTERMSIG(status)==SIGKILL && kill(made[i],0)!=0 && errno==ESRCH);
    }
    CHECK(waitpid(-1,NULL,WNOHANG)==-1 && errno==ECHILD && prctl(PR_SET_CHILD_SUBREAPER,0,0,0,0)==0);
    close(p[0]);
}
int main(void) {
    for(unsigned i=0;i<sizeof(out);i++)out[i]=(unsigned char)(i*31+7);
    test_configuration();test_adapter();
    uint32_t fds=open_descriptors();
    rig_processes_open(&r,NULL,4,2);
    test_launch();test_surroundings();test_lives();test_links();test_diagnostics();test_measurements();test_neighbours();
    CHECK(stats().peak_children<=4 && stats().peak_descriptors<=3+4*10 && children()==0);
    rig_processes_shut(&r);
    CHECK(open_descriptors()==fds);
    test_orphans();
    SUITE_END("process");
    return 0;
}
