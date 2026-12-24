/* The least a program needs that uses an installed libaios. */
#include <aios/instance.h>
#include <aios/version.h>
#include <stdio.h>
#include <string.h>

#define SECOND UINT64_C(1000000000)
#define NEED(call) do {int rc_=(call);if(rc_!=AIOS_OK){fprintf(stderr,#call ": status %d\n",rc_);return 1;}} while(0)

static int square(void *user,aios_lane_view *lane) {
    int *n=user;*n*=*n;lane->operations=1;
    return AIOS_TASK_DONE;
}
int main(int argc,char **argv) {
    char why[200];int number=12;
    if(aios_abi_version()!=AIOS_ABI_VERSION){fputs("built for another ABI\n",stderr);return 1;}
    aios_profile profile;aios_profile_defaults(&profile);
    if(argc>1 && aios_profile_load(argv[1],&profile,why,sizeof(why))!=AIOS_OK){fprintf(stderr,"%s\n",why);return 1;}
    strcpy(profile.name,"consumer");

    aios_instance *runtime;aios_instance_parts part;
    NEED(aios_instance_open(&profile,&runtime));
    NEED(aios_instance_get(runtime,&part));
    NEED(aios_instance_wait(runtime,30*SECOND));
    aios_drone context;aios_request id;aios_completion done;
    NEED(aios_context_admit(part.authority,&(aios_context_config){4096},&context));
    aios_request_spec work={.context=context,.run=square,.user=&number,.width=1};
    NEED(aios_async_submit(part.async,&work,&id));
    NEED(aios_async_wait(part.async,id,30*SECOND,&done));
    NEED(aios_context_retire(part.authority,context));
    NEED(aios_instance_close(runtime,0));
    printf("C consumer: library %s, 12 squared on a lane is %d\n",aios_version(),number);
    return number==144 && done.outcome==AIOS_TASK_COMPLETED?0:1;
}
