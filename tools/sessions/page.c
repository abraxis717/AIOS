#include "page.h"
#include "text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
static const char *after_scheme(const char *url) {
    return !strncasecmp(url,"http://",7)?url+7:!strncasecmp(url,"https://",8)?url+8:NULL;
}
int page_url_valid(const char *url) {
    if(!url)return 0;
    const char *p=after_scheme(url);const size_t n=strlen(url);
    if(!p || n>PAGE_URL)return 0;
    for(const char *c=url;*c;c++)if(*c<=0x20 || *c>=0x7f || *c=='"' || *c=='\\' || *c=='<' || *c=='>')return 0;
    size_t host=strcspn(p,"/?#");
    return host && *p!=':' && !memchr(p,'@',host);
}
void page_host(const char *url,char *out,size_t size) {
    const char *p=after_scheme(url);
    if(p)(void)snprintf(out,size,"%.*s",(int)strcspn(p,"/?#"),p);else *out=0;
}
/* Lines: "page 1", three numbers, then the texts, none of which can hold a line end. */
uint32_t page_write(const page_facts *f,void *to,uint32_t capacity) {
    int n=snprintf(to,capacity,"page 1\n%u %u %u\n%s\n%s\n%s\n",f->position,f->status,f->flags,f->url,f->account,f->title);
    return n>0 && (uint32_t)n<capacity?(uint32_t)n:0;
}
static const char *line(const char *at,const char *end,char *out,size_t size) {
    const char *stop=at?memchr(at,'\n',(size_t)(end-at)):NULL;
    if(!stop || (size_t)(stop-at)>=size)return NULL;
    memcpy(out,at,(size_t)(stop-at));out[stop-at]=0;
    return stop+1;
}
int page_read(const void *from,uint32_t bytes,page_facts *f) {
    const char *at=from,*end=at+bytes;char head[8],numbers[40];
    memset(f,0,sizeof(*f));
    at=line(at,end,head,sizeof(head));
    if(!at || strcmp(head,"page 1"))return 0;
    at=line(at,end,numbers,sizeof(numbers));
    if(!at || sscanf(numbers,"%u %u %u",&f->position,&f->status,&f->flags)!=3)return 0;
    at=line(at,end,f->url,sizeof(f->url));at=line(at,end,f->account,sizeof(f->account));at=line(at,end,f->title,sizeof(f->title));
    f->flags&=PAGE_FLAGS;
    return at==end && page_url_valid(f->url);
}
