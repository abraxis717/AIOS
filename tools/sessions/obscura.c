/* aios-obscura: lets an Obscura worker (https://github.com/h4ckf0r0day/obscura) answer the
 * frames of tools/sessions/engine.h.
 *
 * It runs in the same control group as the worker, under the same limits, so that reading what
 * the worker says about a page happens there too and not in the session keeper. The worker
 * gets commands as lines of JSON on its input; there is no debugging port and no listener of any
 * kind. It loads addresses with GET and nothing else; no text from a page is ever part of
 * a command. The worker's own protection against private addresses stays as it is.
 *
 *   aios-obscura [WORKER]      frames on 3 and 4, "READY" on the standard output */
#define _GNU_SOURCE
#include "../../src/service/json.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#ifndef AIOS_OBSCURA_WORKER
#define AIOS_OBSCURA_WORKER "/usr/lib/aios/obscura-worker"
#endif
#define FRAME 4092u
#define TEXT_MOST 131072                       /* characters of a page; with escapes still below JSON_MAX_BYTES */
#define SAY_MOST JSON_MAX_BYTES
/* The text as a person would read it, then its links, numbered. In the page, whose scripts could
 * have changed what these functions do: the answer is checked like everything else. */
static const char LOOK[]=
"(()=>{const M=131072,B=/^(P|DIV|LI|UL|OL|H[1-6]|TR|TABLE|SECTION|ARTICLE|HEADER|FOOTER|NAV|MAIN|PRE|BLOCKQUOTE|FORM|HR|DL|DT|DD|FIGURE|ASIDE)$/,"
"S=/^(SCRIPT|STYLE|NOSCRIPT|TEMPLATE|HEAD|SVG|IFRAME|OBJECT)$/i;let o='',n=0;"
"const w=(e,p,d)=>{for(let c=e.firstChild;c&&n<100000&&o.length<=M;c=c.nextSibling){n++;"
"if(c.nodeType===3){const t=p?c.data:c.data.replace(/\\s+/g,' ');o+=/\\s$/.test(o)&&!p?t.replace(/^ /,''):t}"
"else if(c.nodeType===1&&d<200){const T=c.tagName.toUpperCase();if(S.test(T)||c.hidden||(c.getAttribute&&/display:\\s*none/i.test(c.getAttribute('style')||'')))continue;"
"if(T==='BR'){o+='\\n';continue}const b=B.test(T);if(b&&o&&!o.endsWith('\\n'))o+='\\n';if(T==='LI')o+='- ';"
"w(c,p||T==='PRE',d+1);if(b&&!o.endsWith('\\n'))o+='\\n';if(/^H[1-6]$/.test(T))o+='\\n'}}};"
"if(document.body)w(document.body,false,0);const c=o.length>M;"
"let l='',k=0;for(const a of document.links){if(k>=200||l.length>20000)break;const h=String(a.href);if(!/^https?:/.test(h)||h.length>1536)continue;"
"l+='['+(++k)+'] '+(a.textContent||'').replace(/\\s+/g,' ').trim().slice(0,80)+'  '+h+'\\n'}"
"const f=s=>s.replace(/[\\u0000-\\u0008\\u000b-\\u001f\\u007f\\ud800-\\udfff]/g,m=>m>='\\ud800'?m:' ');"
"o=o.slice(0,l?M-20020:M);return {title:String(document.title||'').slice(0,300),url:String(location.href),text:f(o.trim()+(l?'\\n\\nLinks\\n'+l:'\\n')),cut:c,"
"forms:!!document.querySelector('input:not([type=hidden]),textarea,select')}})()";

static int to_worker=-1,from_worker=-1;static pid_t worker;
static char *said;static size_t have;          /* what the worker says and has not been read yet */
static char *text;static size_t length;static unsigned status;

static int send_all(int fd,const char *p,size_t n) {
    while(n){ssize_t k=write(fd,p,n);if(k<0){if(errno==EINTR)continue;return 0;}p+=k;n-=(size_t)k;}
    return 1;
}
static int read_all(int fd,unsigned char *p,size_t n) {
    while(n){ssize_t k=read(fd,p,n);if(k<0){if(errno==EINTR)continue;return 0;}if(!k)return 0;p+=k;n-=(size_t)k;}
    return 1;
}
static void answer(const void *frame,uint32_t n) {
    unsigned char b[4+FRAME];
    for(int i=0;i<4;i++)b[i]=(unsigned char)(n>>8*i);
    memcpy(b+4,frame,n);
    if(!send_all(4,(char*)b,4+n))exit(0);                                /* nobody listens any more */
}
static void sorry(const char *why) {
    char b[FRAME];b[0]='E';size_t n=strlen(why);if(n>400)n=400;
    memcpy(b+1,why,n);answer(b,(uint32_t)(1+n));
}
/* One line of the worker, or NULL if it is gone or talks without end. While waiting, the end of
   our own input ends everything: the worker dies with this process. */
static json *line(void) {
    for(;;) {
        char *end=memchr(said,'\n',have);
        if(end) {
            char why[80];json *j=aios_json_parse(said,(size_t)(end-said),why,sizeof(why));
            size_t used=(size_t)(end-said)+1;memmove(said,said+used,have-used);have-=used;
            if(!j)fprintf(stderr,"worker: %s\n",why);
            return j;
        }
        if(have==SAY_MOST){fputs("worker: more than is read\n",stderr);return NULL;}
        struct pollfd f[2]={{from_worker,POLLIN,0},{3,0,0}};
        if(poll(f,2,-1)<0){if(errno==EINTR)continue;return NULL;}
        if(f[1].revents&(POLLHUP|POLLERR))exit(0);
        ssize_t k=read(from_worker,said+have,SAY_MOST-have);
        if(k<0 && errno==EINTR)continue;
        if(k<=0){fputs("the worker has ended\n",stderr);exit(1);}
        have+=(size_t)k;
    }
}
static json *command(const char *b,size_t n) {
    if(!send_all(to_worker,b,n))exit(1);
    json *j=line();
    if(!j)exit(1);                             /* what comes next could be anything */
    return j;
}
static void escape(char *out,const char *s){for(;*s;s++){if(*s=='"' || *s=='\\')*out++='\\';*out++=*s;}*out=0;}
static const char *word(const json *j,const char *path){j=aios_json_path(j,path);return j && j->type==JSON_STRING?j->text:"";}
static int yes(const json *j,const char *path){j=aios_json_path(j,path);return j && j->type==JSON_TRUE;}
/* What the page says now, kept here until it is fetched. */
static void look(void) {
    static char b[3*sizeof(LOOK)+64];
    size_t n=(size_t)sprintf(b,"{\"cmd\":\"evaluate\",\"expression\":\"");
    escape(b+n,LOOK);n+=strlen(b+n);n+=(size_t)sprintf(b+n,"\"}\n");
    json *j=command(b,n);
    const json *t=aios_json_path(j,"result.text");
    if(!yes(j,"ok") || !t || t->type!=JSON_STRING){aios_json_free(j);sorry("the page could not be read");return;}
    const char *title=word(j,"result.title"),*url=word(j,"result.url");
    free(text);text=strdup(t->text);length=text?strlen(text):0;
    unsigned char f[FRAME];const size_t u=strlen(url);size_t k=strlen(title);
    const uint32_t flags=(yes(j,"result.cut")?2u:0u)|(yes(j,"result.forms")?4u:0u),number[3]={status,(uint32_t)length,flags};
    if(!text || u>1536){aios_json_free(j);sorry("the page could not be read");return;}
    if(k>600)k=600;
    f[0]='K';
    for(int i=0;i<3;i++)for(int s=0;s<4;s++)f[1+4*i+s]=(unsigned char)(number[i]>>8*s);
    f[13]=(unsigned char)u;f[14]=(unsigned char)(u>>8);memcpy(f+15,url,u);memcpy(f+15+u,title,k);
    aios_json_free(j);
    answer(f,(uint32_t)(15+u+k));
}
static void go(const char *url) {
    static char b[2*FRAME+64];
    for(const char *c=url;*c;c++)if(*c<=0x20 || *c>=0x7f){sorry("not an address");return;}
    size_t n=(size_t)sprintf(b,"{\"cmd\":\"navigate\",\"waitUntil\":\"load\",\"url\":\"");
    escape(b+n,url);n+=strlen(b+n);n+=(size_t)sprintf(b+n,"\"}\n");
    json *j=command(b,n);
    if(!yes(j,"ok")){const char *why=word(j,"error");sorry(why[0]?why:"it could not be loaded");aios_json_free(j);return;}
    const json *s=aios_json_path(j,"result.status");
    status=s && s->type==JSON_NUMBER && s->number>0 && s->number<1000?(unsigned)s->number:0;
    aios_json_free(j);
    look();
}
static void piece(const unsigned char *at) {
    static char b[FRAME];const size_t from=at[0]|(size_t)at[1]<<8|(size_t)at[2]<<16|(size_t)at[3]<<24;
    size_t n=from<length?length-from:0;if(n>FRAME-1)n=FRAME-1;
    b[0]='T';if(n)memcpy(b+1,text+from,n);
    answer(b,(uint32_t)(1+n));
}
int main(int n,char **a) {
    const char *program=n>1?a[1]:AIOS_OBSCURA_WORKER;int in[2],out[2];
    (void)signal(SIGPIPE,SIG_IGN);
    said=malloc(SAY_MOST);
    if(!said || pipe2(in,O_CLOEXEC) || pipe2(out,O_CLOEXEC)){perror("pipe");return 1;}
    const pid_t self=getpid();
    worker=fork();
    if(worker<0){perror("fork");return 1;}
    if(!worker) {
        (void)prctl(PR_SET_PDEATHSIG,SIGKILL);
        if(getppid()!=self)_exit(127);
        (void)signal(SIGPIPE,SIG_DFL);
        if(dup2(in[0],0)<0 || dup2(out[1],1)<0)_exit(127);
        (void)close(3);(void)close(4);
        (void)execl(program,"obscura-worker",(char*)NULL);
        perror(program);_exit(127);
    }
    (void)close(in[0]);(void)close(out[1]);to_worker=in[1];from_worker=out[0];
    json *j=command("{\"cmd\":\"title\"}\n",16);          /* it is there, and speaks as expected */
    if(!yes(j,"ok")){fputs("the worker does not understand\n",stderr);return 1;}
    aios_json_free(j);
    puts("READY");(void)fflush(stdout);
    for(;;) {
        unsigned char head[4],f[FRAME+1];
        if(!read_all(3,head,4))break;
        uint32_t size=head[0]|(uint32_t)head[1]<<8|(uint32_t)head[2]<<16|(uint32_t)head[3]<<24;
        if(!size || size>FRAME || !read_all(3,f,size))break;
        f[size]=0;
        if(f[0]=='G' && strlen((char*)f)==size)go((char*)f+1);
        else if(f[0]=='X' && size==1)look();
        else if(f[0]=='R' && size==5)piece(f+1);
        else sorry("not understood");
    }
    (void)close(to_worker);                    /* it ends when its input does; if not, it is killed */
    for(int i=0;i<20;i++){if(waitpid(worker,NULL,WNOHANG)==worker)return 0;(void)poll(NULL,0,10);}
    (void)kill(worker,SIGKILL);(void)waitpid(worker,NULL,0);
    return 0;
}
