#include "text.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int room(text *t,size_t more) {
    if(t->full)return 0;
    if(t->n+more+1<=t->room)return 1;
    size_t want=t->room?t->room:1024;
    while(want<t->n+more+1)want*=2;
    if(want>t->most)want=t->most;
    char *p=want>=t->n+more+1?realloc(t->at,want):NULL;
    if(!p){t->full=1;return 0;}
    t->at=p;t->room=want;return 1;
}
void text_add(text *t,const char *format,...) {
    va_list v,w;va_start(v,format);va_copy(w,v);
    int n=vsnprintf(NULL,0,format,v);va_end(v);
    if(n>=0 && room(t,(size_t)n)){(void)vsnprintf(t->at+t->n,(size_t)n+1,format,w);t->n+=(size_t)n;}
    else t->full=1;
    va_end(w);
}
void text_quote(text *t,const char *key,const char *value,size_t bytes) {
    if(key)text_add(t,"\"%s\":",key);
    if(!room(t,6*bytes+2))return;
    char *o=t->at+t->n;*o++='"';
    for(size_t i=0;i<bytes;i++) {
        unsigned char c=(unsigned char)value[i];
        if(c=='"' || c=='\\'){*o++='\\';*o++=(char)c;}
        else if(c=='\n'){*o++='\\';*o++='n';}
        else if(c=='\t'){*o++='\\';*o++='t';}
        else if(c<0x20 || c==0x7f)*o++='?';
        else *o++=(char)c;
    }
    *o++='"';*o=0;t->n=(size_t)(o-t->at);
}
void text_free(text *t){free(t->at);memset(t,0,sizeof(*t));}
/* Bytes of the character that begins here, or 0 if none does. */
static size_t character(const unsigned char *p,size_t left) {
    if(p[0]<0x80)return 1;
    size_t n=p[0]>=0xc2 && p[0]<0xe0?2:p[0]>=0xe0 && p[0]<0xf0?3:p[0]>=0xf0 && p[0]<0xf5?4:0;
    if(!n || n>left)return 0;
    for(size_t i=1;i<n;i++)if((p[i]&0xc0)!=0x80)return 0;
    if((p[0]==0xe0 && p[1]<0xa0) || (p[0]==0xed && p[1]>0x9f) || (p[0]==0xf0 && p[1]<0x90) || (p[0]==0xf4 && p[1]>0x8f))return 0;
    return n;
}
void text_clean(char *s,size_t bytes,int lines) {
    unsigned char *p=(unsigned char*)s;
    for(size_t i=0;i<bytes;) {
        size_t n=character(p+i,bytes-i);
        if(!n || ((p[i]<0x20 || p[i]==0x7f) && !(lines && (p[i]=='\n' || p[i]=='\t'))) ||
           (n==2 && p[i]==0xc2 && p[i+1]<0xa0)){          /* C1 controls: a terminal may obey them */
            for(size_t k=n?n:1;k;k--)p[i++]='?';
            continue;
        }
        i+=n;
    }
}
size_t text_cut(const char *s,size_t bytes,size_t most) {
    if(bytes<=most)return bytes;
    while(most && ((unsigned char)s[most]&0xc0)==0x80)most--;
    return most;
}
