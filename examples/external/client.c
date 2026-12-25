/* A program that uses the one in service.c. It has no runtime of its own.
 *
 *   client [NAME [LIMIT]] */
#define _POSIX_C_SOURCE 200809L
#include <aios/client.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SECOND UINT64_C(1000000000)
int main(int argc,char **argv) {
    const char *name=argc>1?argv[1]:"primes";
    uint64_t limit=argc>2?strtoull(argv[2],NULL,10):300000;
    /* A call that is lost has perhaps run. This one does no harm twice, so it is made again,
       by this program: the library never does that by itself. */
    for(int attempt=1;attempt<=5;attempt++) {
        char why[200];aios_client *client;aios_client_event e;uint64_t id,number;
        int rc=aios_client_connect(&(aios_client_config){.service=name},&client,why,sizeof(why));
        if(rc!=AIOS_OK) {
            fprintf(stderr,"%s\n",why);
            if(rc==AIOS_FOREIGN || rc==AIOS_INVALID)return 1;  /* waiting would not help */
            nanosleep(&(struct timespec){attempt,0},NULL);
            continue;
        }
        rc=aios_client_call(client,1,&limit,8,SECOND,&id);
        while(rc==AIOS_OK && (rc=aios_client_next(client,120*SECOND,&e))==AIOS_OK && e.type==AIOS_CLIENT_PIECE) {
            if(e.bytes!=8)continue;
            memcpy(&number,e.data,8);
            if(e.kind==1)fprintf(stderr,"... %" PRIu64 "\n",number);
            else printf("%" PRIu64 " primes below %" PRIu64 "\n",number,limit);
        }
        aios_client_close(client);
        if(rc==AIOS_OK && e.outcome==AIOS_CALL_DONE)return 0;
        if(rc==AIOS_OK && e.outcome!=AIOS_CALL_LOST){fprintf(stderr,"the call ended with outcome %u, code %d\n",e.outcome,e.code);return 1;}
        fprintf(stderr,"the service has gone; trying again\n");
    }
    return 1;
}
