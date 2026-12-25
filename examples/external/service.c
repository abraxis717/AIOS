/* A program that offers what it can do to other programs of the same user.
 *
 *   service [NAME]      until it gets SIGINT or SIGTERM
 *
 * Operation 1 counts the primes below the number it is sent (8 bytes, little-endian) and
 * says on the way how far it is; try ./client, or: aiosctl service NAME */
#define _POSIX_C_SOURCE 200809L
#include <aios/service.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECOND UINT64_C(1000000000)
enum {COUNT=1,RESULT=0,PROGRESS=1};
/* A call in progress. It outlives a run, because a run ends when the peer does not keep up
   or when it has had its turn. */
typedef struct {uint64_t limit,at,found,said;} job;

static int count(void *user,aios_call *call,aios_lane_view *lane) {
    aios_call_info c;job *j;(void)user;
    if(aios_call_describe(call,&c)!=AIOS_OK || c.operation!=COUNT || c.bytes!=8)return -1;
    if(!(j=c.state)) {
        if(!(j=calloc(1,sizeof(*j))))return -2;
        memcpy(&j->limit,c.data,8);j->at=2;
        if(aios_call_set_state(call,j)!=AIOS_OK){free(j);return -2;}
    }
    lane->operations=1;
    for(uint64_t end=j->at+20000;j->at<j->limit;j->at++) {
        if(j->at==end)return AIOS_TASK_YIELD;                   /* others want the lane as well */
        if(aios_lane_cancel_requested(lane))return -3;
        uint64_t d=2;while(d*d<=j->at && j->at%d)d++;
        j->found+=d*d>j->at;
        if(j->at-j->said>=50000) {
            int rc=aios_call_answer(call,PROGRESS,&j->at,8);
            if(rc==AIOS_BUSY){j->said=j->at;continue;}         /* it is only progress: drop it */
            if(rc!=AIOS_OK)return -3;
            j->said=j->at;
        }
    }
    int rc=aios_call_answer(call,RESULT,&j->found,8);
    return rc==AIOS_BUSY?AIOS_TASK_DEFER:rc;                   /* the result is not: once there is room */
}
static void ended(void *user,const aios_call_info *c,uint32_t outcome) {
    static const char *const how[]={"done","failed","cancelled","expired"};(void)user;
    printf("call %llu of process %d: %s\n",(unsigned long long)c->id,(int)c->peer.pid,how[outcome]);
    (void)fflush(stdout);free(c->state);
}
int main(int argc,char **argv) {
    sigset_t end;int got;
    sigemptyset(&end);sigaddset(&end,SIGINT);sigaddset(&end,SIGTERM);
    sigprocmask(SIG_BLOCK,&end,NULL);                          /* before any thread exists */
    aios_profile profile;aios_profile_defaults(&profile);
    aios_instance *runtime;aios_instance_parts part;aios_service *service;
    int rc=aios_instance_open(&profile,&runtime);
    if(rc!=AIOS_OK || (rc=aios_instance_get(runtime,&part))!=AIOS_OK){fprintf(stderr,"no runtime: %d\n",rc);return 1;}
    aios_service_config config={.name=argc>1?argv[1]:"primes",.title="Counts primes",.connections=4,.message_bytes=4096,
                                .call_ns=60*SECOND,.serve=count,.ended=ended};
    rc=aios_service_create(&part,&config,&service);
    if(rc!=AIOS_OK){fprintf(stderr,rc==AIOS_BUSY?"another program offers %s\n":"%s cannot be offered\n",config.name);return 1;}
    printf("%s is offered\n",config.name);(void)fflush(stdout);
    sigwait(&end,&got);
    while((rc=aios_service_close(service,1,SECOND))==AIOS_BUSY){}
    if(rc==AIOS_OK)rc=aios_instance_close(runtime,1);
    printf("closed %s\n",rc==AIOS_OK?"cleanly":"with an error");
    return rc!=AIOS_OK;
}
