/* A browser engine for tests: speaks tools/sessions/engine.h and does what the address says.
 *
 *   http://test/plain        a title and a little text, with the number of loads so far
 *   http://test/big/N        N bytes of text that compresses well
 *   http://test/noise/N      N bytes of text that does not
 *   http://test/refuse       an error of the site's
 *   http://test/moved        ends at http://test/plain
 *   http://test/form         has form fields
 *   http://test/dirt         control characters and broken UTF-8 in title and text
 *   http://test/hang         never answers          http://test/crash    dies
 *   http://test/later        answers, and dies 0.2 s afterwards
 *   http://test/eat/N        takes N MiB            http://test/junk     nonsense as an answer
 *   http://test/lie          says it is longer than it is
 *   http://test/file         kind of address that must not be accepted: answers file:///etc/passwd */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define FRAME 4092u
static char *text;static uint32_t length,said,loads,status=200,flags;
static char url[2000],title[700];
static int whole(int fd,void *p,size_t n,int out) {
    for(char *b=p;n;){ssize_t k=out?write(fd,b,n):read(fd,b,n);if(k<=0)return 0;b+=k;n-=(size_t)k;}
    return 1;
}
static void answer(const void *f,uint32_t n) {
    unsigned char b[4+FRAME];for(int i=0;i<4;i++)b[i]=(unsigned char)(n>>8*i);
    memcpy(b+4,f,n);if(!whole(4,b,4+n,1))exit(0);
}
static void put32(unsigned char *p,uint32_t v){for(int i=0;i<4;i++)p[i]=(unsigned char)(v>>8*i);}
static void report(void) {
    unsigned char f[FRAME];const size_t u=strlen(url),t=strlen(title);
    f[0]='K';put32(f+1,status);put32(f+5,said);put32(f+9,flags);f[13]=(unsigned char)u;f[14]=(unsigned char)(u>>8);
    memcpy(f+15,url,u);memcpy(f+15+u,title,t);answer(f,(uint32_t)(15+u+t));
}
static void load(const char *address) {
    const char *what=strncmp(address,"http://test/",12)?"plain":address+12;const char *n=strrchr(what,'/');
    const uint32_t size=n?(uint32_t)atoi(n+1):0;
    loads++;status=200;flags=0;snprintf(url,sizeof(url),"%.1900s",address);snprintf(title,sizeof(title),"Page %.600s",what);
    free(text);
    if(!strcmp(what,"hang"))for(;;)pause();
    if(!strcmp(what,"crash"))abort();
    if(!strcmp(what,"junk")){text=NULL;length=0;answer("Q?",2);return;}
    if(!strcmp(what,"refuse")){text=NULL;length=0;answer("Ethe site says \x1b[31mno",strlen("Ethe site says \x1b[31mno"));return;}
    if(!strncmp(what,"eat/",4)){for(uint32_t i=0;i<size;i++){char *p=malloc(1<<20);if(p)memset(p,(int)i+1,1<<20);}}
    if(!strncmp(what,"big/",4) || !strncmp(what,"noise/",6)) {
        uint32_t x=size*2654435761u+1;text=malloc((size_t)size+1);if(!text)exit(3);
        for(uint32_t i=0;i<size;i++){x^=x<<13;x^=x>>17;x^=x<<5;text[i]=what[0]=='n'?(char)(33+x%94):"the quick brown fox, line by line\n"[i%34];}
        text[size]=0;
    } else {
        if(!strcmp(what,"moved")){snprintf(url,sizeof(url),"http://test/plain");status=200;}
        if(!strcmp(what,"form"))flags=4;
        if(!strcmp(what,"file"))snprintf(url,sizeof(url),"file:///etc/passwd");
        if(!strcmp(what,"dirt")){snprintf(title,sizeof(title),"A\x1b]0;x\x07 \xff B");text=strdup("one\x1b[2J two\x07\nthree \xc3 four \xc2\x9b""5\n");}
        else if(asprintf(&text,"Text of %s, load %u.\nSecond line: \xc3\xa4\xc3\xb6\n",what,loads)<0)exit(3);
    }
    length=said=(uint32_t)strlen(text);
    if(!strcmp(what,"lie"))said=length+5000;
    if(!strcmp(what,"later"))(void)alarm(0),(void)ualarm(200000,0);
    report();
}
int main(void) {
    puts("READY");fflush(stdout);
    for(;;) {
        unsigned char h[4],f[FRAME+1];if(!whole(3,h,4,0))return 0;
        const uint32_t n=h[0]|(uint32_t)h[1]<<8|(uint32_t)h[2]<<16|(uint32_t)h[3]<<24;
        if(!n || n>FRAME || !whole(3,f,n,0))return 1;
        f[n]=0;
        if(f[0]=='G')load((char*)f+1);
        else if(f[0]=='X'){if(text)report();else answer("Enothing here",13);}
        else if(f[0]=='R') {
            const uint32_t at=f[1]|(uint32_t)f[2]<<8|(uint32_t)f[3]<<16|(uint32_t)f[4]<<24;
            uint32_t k=at<length?length-at:0;if(k>FRAME-1)k=FRAME-1;
            unsigned char t[FRAME];t[0]='T';if(k)memcpy(t+1,text+at,k);
            answer(t,1+k);
        }
    }
}
