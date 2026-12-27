/* Whether AIOS could start the published Elpis host on this machine: four answers that are
   independent of each other. It reads, starts nothing, and looks for no program.
     aios-elpis-check [GROUP]      GROUP or AIOS_GROUP: the delegated control group
   0: the contract and the prerequisites are met. 1: something is not. */
#include "elpis_profile.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void show(const char *what,const elpis_finding *f,uint32_t n,int rc) {
    static const char *const word[]={"met","NOT MET","NOT KNOWN"};
    for(uint32_t i=0;i<n;i++)printf("  %-9s %s  (%s)\n",word[f[i].verdict],f[i].requirement,f[i].source);
    printf("%s=%s\n",what,rc==AIOS_OK?"PASS":"FAIL");
}
int main(int argc,char **argv) {
    const char *group=argc==2?argv[1]:getenv("AIOS_GROUP");
    if(argc>2 || (argc==2 && argv[1][0]!='/')){fprintf(stderr,"usage: aios-elpis-check [GROUP]\n");return 2;}
    elpis_profile p;elpis_host_facts h;
    elpis_finding contract[ELPIS_CONTRACT],host[ELPIS_PREREQUISITES];
    printf("reference: %s %s\n",ELPIS_REPOSITORY,ELPIS_COMMIT);
    int fits=elpis_profile_fill(&p,"/not/started",UINT64_C(1)<<30,ELPIS_LANDLOCK_ABI);
    if(fits==AIOS_OK)fits=elpis_contract_check(&p.spec,&p.launch,AIOS_CONTAIN_REQUIRED,contract);
    show("STATIC_CONTRACT",contract,ELPIS_CONTRACT,fits);
    int here=elpis_host_look(group,&h);
    if(here==AIOS_OK)here=elpis_host_check(&h,host);
    if(h.landlock_abi>=0)printf("  Landlock %d; delegated group: %s\n",h.landlock_abi,group?group:"none given");
    show("HOST_PREREQUISITES",host,ELPIS_PREREQUISITES,here);
    printf("SYNTHETIC_TRANSPORT=NOT_RUN by this program; it is the test elpis_transport\n"
           "LIVE_EXTERNAL_RUNTIME=NOT_RUN\n");
    return fits==AIOS_OK && here==AIOS_OK?0:1;
}
