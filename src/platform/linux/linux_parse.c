#include "linux_parse.h"
#include <string.h>

/* Some load stalls on memory is WARNING; all non-idle tasks stalling is
   CRITICAL. Hundredths of a percent over ten seconds. */
#define PSI_SOME_WARNING_X100  1000u
#define PSI_FULL_WARNING_X100   100u
#define PSI_FULL_CRITICAL_X100 1000u

static int number(const char **cursor,uint64_t *out) {
    const char *p=*cursor;
    while(*p==' ' || *p=='\t')p++;
    if(*p<'0' || *p>'9')return -1;
    uint64_t v=0;
    for(;*p>='0' && *p<='9';p++){
        uint64_t d=(uint64_t)(*p-'0');
        if(v>(UINT64_MAX-d)/10)return -1;
        v=v*10+d;
    }
    *cursor=p;*out=v;return 0;
}
static int ends_token(char c) {return c==0 || c==' ' || c=='\t' || c=='\n';}

int aios_linux_parse_key(const char *text,const char *key,uint64_t *out) {
    size_t n=strlen(key);
    for(const char *line=text;line && *line;){
        if(strncmp(line,key,n)==0 && (line[n]==':' || line[n]==' ' || line[n]=='\t')){
            const char *p=line+n+(line[n]==':');
            if(number(&p,out)!=0 || !ends_token(*p))return -1;
            return 0;
        }
        line=strchr(line,'\n');
        if(line)line++;
    }
    return -1;
}
int aios_linux_parse_cpu_line(const char *line,uint32_t *cpu,uint64_t *busy,uint64_t *total) {
    if(strncmp(line,"cpu",3)!=0 || line[3]<'0' || line[3]>'9')return -1;
    const char *p=line+3;
    uint64_t id,v[8]={0};
    if(number(&p,&id)!=0 || id>UINT32_MAX || (*p!=' ' && *p!='\t'))return -1;
    int n=0;
    /* guest time is already included in user; fields beyond steal are ignored. */
    while(n<8 && number(&p,&v[n])==0)n++;
    if(n<4)return -1;
    uint64_t b=v[0]+v[1]+v[2]+v[5]+v[6]+v[7];  /* steal counts against us */
    *cpu=(uint32_t)id;*busy=b;*total=b+v[3]+v[4];
    return 0;
}
/* "12.34" -> 1234, without consulting the locale's decimal point. */
static int avg10(const char *line,uint32_t *out) {
    const char *end=strchr(line,'\n');
    const char *p=strstr(line,"avg10=");
    if(!p || (end && p>end))return -1;
    p+=6;
    uint64_t whole,frac=0;
    if(*p<'0' || number(&p,&whole)!=0 || whole>10000)return -1;
    if(*p=='.'){
        p++;
        if(*p<'0' || *p>'9')return -1;
        frac=(uint64_t)(*p++-'0')*10;
        if(*p>='0' && *p<='9')frac+=(uint64_t)(*p++-'0');
        while(*p>='0' && *p<='9')p++;
    }
    if(!ends_token(*p))return -1;
    *out=(uint32_t)(whole*100+frac);return 0;
}
int aios_linux_parse_psi(const char *text,uint32_t *some,uint32_t *full) {
    const char *s=strncmp(text,"some ",5)==0?text:NULL;
    if(!s || avg10(s,some)!=0)return -1;
    *full=0;
    const char *f=strstr(text,"\nfull ");
    if(f && avg10(f+1,full)!=0)return -1;
    return 0;
}
aios_pressure aios_linux_psi_level(uint32_t some,uint32_t full) {
    if(full>=PSI_FULL_CRITICAL_X100)return AIOS_PRESSURE_CRITICAL;
    if(some>=PSI_SOME_WARNING_X100 || full>=PSI_FULL_WARNING_X100)return AIOS_PRESSURE_WARNING;
    return AIOS_PRESSURE_NORMAL;
}
int aios_linux_parse_limit(const char *text,uint64_t *bytes,int *unlimited) {
    if(strncmp(text,"max",3)==0 && ends_token(text[3])){*unlimited=1;*bytes=UINT64_MAX;return 0;}
    const char *p=text;
    if(number(&p,bytes)!=0 || !ends_token(*p))return -1;
    *unlimited=0;return 0;
}
int aios_linux_parse_cpu_max(const char *text,double *cores,int *unlimited) {
    const char *p=text;
    uint64_t quota=0,period;
    int max=strncmp(p,"max",3)==0 && ends_token(p[3]);
    if(max)p+=3;
    else if(number(&p,&quota)!=0)return -1;
    if(number(&p,&period)!=0 || !period || !ends_token(*p) || (!max && !quota))return -1;
    *unlimited=max;
    *cores=max?0.0:(double)quota/(double)period;
    return 0;
}
int aios_linux_parse_cgroup_path(const char *text,char *out,size_t size) {
    for(const char *line=text;line && *line;){
        if(strncmp(line,"0::/",4)==0){
            const char *p=line+3,*end=strchr(p,'\n');
            size_t n=end?(size_t)(end-p):strlen(p);
            if(n>=size)return -1;
            memcpy(out,p,n);out[n]=0;
            return 0;
        }
        line=strchr(line,'\n');
        if(line)line++;
    }
    return -1;
}
int aios_linux_parse_list(const char *text,unsigned char *set,uint32_t size,uint32_t *count) {
    const char *p=text;
    *count=0;
    memset(set,0,size);
    while(*p==' ' || *p=='\t')p++;
    if(!*p || *p=='\n')return 0;
    for(;;) {
        uint64_t from,to;
        if(*p<'0' || *p>'9' || number(&p,&from)!=0)return -1;
        to=from;
        if(*p=='-'){p++;if(*p<'0' || *p>'9' || number(&p,&to)!=0 || to<from)return -1;}
        if(to>UINT32_MAX/2)return -1;
        *count+=(uint32_t)(to-from+1);
        for(uint64_t i=from;i<=to && i<size;i++)set[i]=1;
        if(ends_token(*p))return 0;
        if(*p++!=',')return -1;
    }
}
int aios_linux_parse_text(const char *text,const char *key,char *out,size_t size) {
    const size_t n=strlen(key);
    for(const char *line=text;line && *line;line=strchr(line,'\n'),line=line?line+1:NULL) {
        if(strncmp(line,key,n)!=0)continue;
        const char *p=line+n;
        while(*p==' ' || *p=='\t')p++;
        if(*p++!=':')continue;
        while(*p==' ' || *p=='\t')p++;
        size_t length=strcspn(p,"\n");
        while(length && (p[length-1]==' ' || p[length-1]=='\t'))length--;
        const int cut=length>=size;
        if(cut)length=size-1;
        memcpy(out,p,length);out[length]=0;
        return cut;
    }
    return -1;
}
