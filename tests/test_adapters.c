/* S1E: collector parsing and normalization. Pure code, run on every OS. */
#include "platform/common/host_math.h"
#include "platform/darwin/darwin_normalize.h"
#include "platform/linux/linux_parse.h"
#include "support/aios_test.h"
#include <string.h>

static void test_linux_keys(void) {
    const char *meminfo="MemTotal:       16000000 kB\nMemFree:  10 kB\n"
                        "MemAvailableX: 1 kB\nMemAvailable:    1234 kB\n";
    uint64_t v=0;
    CHECK(aios_linux_parse_key(meminfo,"MemAvailable",&v)==0 && v==1234);
    CHECK(aios_linux_parse_key(meminfo,"MemTotal",&v)==0 && v==16000000);
    CHECK(aios_linux_parse_key(meminfo,"SwapTotal",&v)==-1);
    CHECK(aios_linux_parse_key("usage_usec 42\nuser_usec 7\n","usage_usec",&v)==0 && v==42);
    CHECK(aios_linux_parse_key("MemAvailable: -3 kB\n","MemAvailable",&v)==-1);
    CHECK(aios_linux_parse_key("MemAvailable: 12x\n","MemAvailable",&v)==-1);
    CHECK(aios_linux_parse_key("MemAvailable: 99999999999999999999 kB\n","MemAvailable",&v)==-1);
}
static void test_linux_cpu_lines(void) {
    uint32_t cpu;uint64_t busy,total;
    CHECK(aios_linux_parse_cpu_line("cpu3 10 1 5 80 4 2 3 7 100 100\n",&cpu,&busy,&total)==0);
    CHECK(cpu==3 && busy==28 && total==112);    /* guest columns are not re-added */
    CHECK(aios_linux_parse_cpu_line("cpu12 1 2 3 4\n",&cpu,&busy,&total)==0);
    CHECK(cpu==12 && busy==6 && total==10);
    CHECK(aios_linux_parse_cpu_line("cpu  1 2 3 4\n",&cpu,&busy,&total)==-1);
    CHECK(aios_linux_parse_cpu_line("cpu0 1 2 3\n",&cpu,&busy,&total)==-1);
    CHECK(aios_linux_parse_cpu_line("intr 1 2 3 4\n",&cpu,&busy,&total)==-1);
}
static void test_linux_psi(void) {
    uint32_t some,full;
    const char *psi="some avg10=12.34 avg60=0.00 avg300=0.00 total=1\n"
                    "full avg10=0.5 avg60=0.00 avg300=0.00 total=0\n";
    CHECK(aios_linux_parse_psi(psi,&some,&full)==0 && some==1234 && full==50);
    CHECK(aios_linux_parse_psi("some avg10=100.00 total=1\n",&some,&full)==0 &&
          some==10000 && full==0);
    CHECK(aios_linux_parse_psi("",&some,&full)==-1);
    CHECK(aios_linux_parse_psi("some avg60=1.00\n",&some,&full)==-1);
    CHECK(aios_linux_parse_psi("some avg10=1,5 total=1\n",&some,&full)==-1);
    CHECK(aios_linux_parse_psi("some avg10=0.00\nfull avg10=x\n",&some,&full)==-1);
    CHECK(aios_linux_psi_level(0,0)==AIOS_PRESSURE_NORMAL);
    CHECK(aios_linux_psi_level(999,99)==AIOS_PRESSURE_NORMAL);
    CHECK(aios_linux_psi_level(1000,0)==AIOS_PRESSURE_WARNING);
    CHECK(aios_linux_psi_level(0,100)==AIOS_PRESSURE_WARNING);
    CHECK(aios_linux_psi_level(5000,1000)==AIOS_PRESSURE_CRITICAL);
}
static void test_linux_cgroup_text(void) {
    uint64_t v;int unlimited;double cores;char path[64];
    CHECK(aios_linux_parse_limit("max\n",&v,&unlimited)==0 && unlimited);
    CHECK(aios_linux_parse_limit("4096\n",&v,&unlimited)==0 && !unlimited && v==4096);
    CHECK(aios_linux_parse_limit("maximum",&v,&unlimited)==-1);
    CHECK(aios_linux_parse_limit("",&v,&unlimited)==-1);
    CHECK(aios_linux_parse_cpu_max("max 100000\n",&cores,&unlimited)==0 && unlimited);
    CHECK(aios_linux_parse_cpu_max("150000 100000\n",&cores,&unlimited)==0 &&
          !unlimited && cores==1.5);
    CHECK(aios_linux_parse_cpu_max("0 100000\n",&cores,&unlimited)==-1);
    CHECK(aios_linux_parse_cpu_max("100000 0\n",&cores,&unlimited)==-1);
    CHECK(aios_linux_parse_cpu_max("100000\n",&cores,&unlimited)==-1);
    CHECK(aios_linux_parse_cgroup_path("1:cpu:/x\n0::/a/b\n",path,sizeof(path))==0 &&
          strcmp(path,"/a/b")==0);
    CHECK(aios_linux_parse_cgroup_path("0::/\n",path,sizeof(path))==0 && strcmp(path,"/")==0);
    CHECK(aios_linux_parse_cgroup_path("1:cpu:/x\n",path,sizeof(path))==-1);
    CHECK(aios_linux_parse_cgroup_path("0::/abcdef\n",path,4)==-1);
}
static void test_external_cores(void) {
    /* No quota: everyone else on our processors. */
    CHECK(aios_host_external_cores(3.0,1.0,8,8.0,0.0)==2.0);
    CHECK(aios_host_external_cores(0.5,1.0,8,8.0,0.0)==0.0);  /* never negative */
    CHECK(aios_host_external_cores(9.0,0.0,8,8.0,0.0)==8.0);
    /* Quota of 2 on 8 processors: 3 busy elsewhere still leaves us our 2. */
    CHECK(aios_host_external_cores(3.0,0.0,8,2.0,0.0)==0.0);
    CHECK(aios_host_external_cores(7.0,0.0,8,2.0,0.0)==1.0);
    CHECK(aios_host_external_cores(8.0,0.0,8,2.0,0.0)==2.0);
    /* Other processes charged to the same quota count directly. */
    CHECK(aios_host_external_cores(1.5,0.0,8,2.0,1.5)==1.5);
    CHECK(aios_host_external_cores(1.5,0.0,8,2.0,5.0)==2.0);
    CHECK(aios_host_busy_cores(50,100,4)==2.0);
    CHECK(aios_host_busy_cores(200,100,4)==4.0);
    CHECK(aios_host_busy_cores(1,0,4)==0.0);
    CHECK(aios_host_sat_add(UINT64_MAX,1)==UINT64_MAX);
    CHECK(aios_host_sat_mul(UINT64_MAX/2,3)==UINT64_MAX);
    CHECK(aios_host_sat_mul(3,4)==12 && aios_host_sat_mul(3,0)==0);
}
static void test_darwin(void) {
    CHECK(aios_darwin_available_bytes(10,5,3,4096)==13*4096);
    CHECK(aios_darwin_available_bytes(10,2,30,4096)==12*4096);
    CHECK(aios_darwin_available_bytes(UINT64_MAX,1,1,4096)==UINT64_MAX);
    CHECK(aios_darwin_pressure(1)==AIOS_PRESSURE_NORMAL);
    CHECK(aios_darwin_pressure(2)==AIOS_PRESSURE_WARNING);
    CHECK(aios_darwin_pressure(4)==AIOS_PRESSURE_CRITICAL);
    CHECK(aios_darwin_pressure(0)==AIOS_PRESSURE_UNKNOWN);
    CHECK(aios_darwin_pressure(3)==AIOS_PRESSURE_UNKNOWN);
    aios_darwin_ticks before={UINT32_MAX-4,100,1000,0},now={5,110,1020,0};
    uint64_t busy,total;
    aios_darwin_tick_delta(&now,&before,&busy,&total);   /* user wrapped */
    CHECK(busy==20 && total==40);
}
int main(void) {
    test_linux_keys();test_linux_cpu_lines();test_linux_psi();
    test_linux_cgroup_text();test_external_cores();test_darwin();
    SUITE_END("adapters");
    return 0;
}
