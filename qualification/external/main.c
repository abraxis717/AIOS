/* external_fixture [--report FILE] [--seconds N] [STAGE...]; without a stage: all, the soak for
 * as long as said there. */
#include "fixture.h"
#include <stdarg.h>

unsigned long checks;
static FILE *out;
_Noreturn void wrong(const char *file,int line,const char *what) {
    fprintf(stderr,"FAIL %s:%d %s\n",file,line,what);fflush(NULL);
    _Exit(1);
}
void report(const char *format,...) {
    if(!out || quiet)return;
    va_list a;va_start(a,format);(void)vfprintf(out,format,a);va_end(a);
}
void say(const char *format,...) {
    if(quiet)return;
    va_list a;va_start(a,format);(void)vprintf(format,a);va_end(a);
}
int quiet;
tally requests;
void count_requests(aios_async *q) {
    aios_async_stats s;OK(aios_async_get_stats(q,&s));
    CHECK(!s.pending && !s.ready && s.taken==s.accepted && s.accepted==s.completed+s.failed+s.cancelled && !s.duplicates);
    requests.accepted+=s.accepted;requests.completed+=s.completed;requests.failed+=s.failed;
    requests.cancelled+=s.cancelled;requests.duplicates+=s.duplicates;
}
static uint32_t seconds=20;
static void soak(void){stage_soak(seconds);}
static const struct {const char *name;void (*run)(void);} stages[]={
    {"resources",stage_resources},{"contexts",stage_contexts},{"dependencies",stage_dependencies},
    {"governance",stage_governance},{"service",stage_service},
    {"matrix",stage_matrix},{"devices",stage_devices},{"device_matrix",stage_device_matrix},{"latency",stage_latency},{"soak",soak}};
#define STAGES (sizeof(stages)/sizeof(*stages))
int main(int n,char **a) {
    int chosen=0;
    if(n==4 && !strcmp(a[1],"--serve"))return serve(a[2],a[3]);
    if(aios_abi_version()!=AIOS_ABI_VERSION){fprintf(stderr,"another ABI\n");return 2;}
    for(int i=1;i<n;i++)
        if(!strcmp(a[i],"--report") && i+1<n){if(!(out=fopen(a[++i],"w"))){perror(a[i]);return 2;}}
        else if(!strcmp(a[i],"--seconds") && i+1<n)seconds=(uint32_t)strtoul(a[++i],NULL,10);
        else {
            size_t k=0;while(k<STAGES && strcmp(a[i],stages[k].name))k++;
            if(k==STAGES){fprintf(stderr,"external_fixture [--report FILE] [--seconds N] [STAGE...]\n");return 2;}
            chosen|=1<<k;
        }
    if(!chosen)chosen=(1<<STAGES)-1;
    report("{\"runtime\": \"%s\", \"abi\": %u, \"processors\": %ld",aios_version(),(unsigned)aios_abi_version(),sysconf(_SC_NPROCESSORS_ONLN));
    for(size_t k=0;k<STAGES;k++) {
        if(!(chosen&1<<k))continue;
        const unsigned long before=checks;const uint64_t t=now_ns();
        report(",\n\"%s\": {",stages[k].name);
        stages[k].run();
        report("\"assertions\": %lu, \"seconds\": %.1f}",checks-before,(double)(now_ns()-t)/1e9);
        printf("SUITE=external_%s ASSERTIONS=%lu RESULT=PASS\n",stages[k].name,checks-before);
        (void)fflush(stdout);
    }
    report(",\n\"requests\": {\"accepted\": %" PRIu64 ", \"completed\": %" PRIu64 ", \"failed\": %" PRIu64 ", \"cancelled\": %" PRIu64
           ", \"duplicates\": %" PRIu64 "},\n\"device_work\": {\"submitted\": %" PRIu64 ", \"completed\": %" PRIu64 ", \"failed\": %" PRIu64
           ", \"lost\": %" PRIu64 "}, \"peak_rss\": %" PRIu64 "\n}\n",requests.accepted,requests.completed,requests.failed,requests.cancelled,
           requests.duplicates,device_work.submitted,device_work.completed,device_work.failed,device_work.lost,measure().peak_rss);
    if(out && fclose(out)!=0){perror("report");return 2;}
    return 0;
}
