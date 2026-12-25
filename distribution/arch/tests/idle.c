/* What an open runtime costs while nothing uses it. Prints one JSON object.
 * idle PROFILE SECONDS */
#define _GNU_SOURCE
#include <aios/instance.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

static long resident(void) {
    long total=0,pages=0;FILE *f=fopen("/proc/self/statm","r");
    if(!f || fscanf(f,"%ld %ld",&total,&pages)!=2)exit(1);
    fclose(f);return pages*sysconf(_SC_PAGESIZE);
}
static struct rusage used(void){struct rusage u;getrusage(RUSAGE_SELF,&u);return u;}
static double seconds(struct timeval t){return (double)t.tv_sec+(double)t.tv_usec/1e6;}

int main(int argc,char **argv) {
    char why[200]="usage: idle PROFILE SECONDS";aios_profile profile;aios_instance *runtime;
    aios_profile_defaults(&profile);
    if(argc!=3 || aios_profile_load(argv[1],&profile,why,sizeof(why))!=AIOS_OK){fprintf(stderr,"%s\n",why);return 2;}
    unsigned duration=(unsigned)atoi(argv[2]);
    long before=resident();
    if(aios_instance_open(&profile,&runtime)!=AIOS_OK || aios_instance_wait(runtime,UINT64_C(30000000000))!=AIOS_OK)return 1;
    struct rusage first=used();
    sleep(duration);
    struct rusage last=used();long open=resident();
    if(aios_instance_close(runtime,0)!=AIOS_OK)return 1;
    double cpu=seconds(last.ru_utime)+seconds(last.ru_stime)-seconds(first.ru_utime)-seconds(first.ru_stime);
    printf("{\"rss_bytes\": %ld, \"rss_added_bytes\": %ld, \"cpu_permille\": %.3f, \"wakeups_per_second\": %.1f, \"seconds\": %u}\n",
        open,open-before,1000*cpu/duration,(double)(last.ru_nvcsw-first.ru_nvcsw)/duration,duration);
    return 0;
}
