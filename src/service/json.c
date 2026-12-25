#include "json.h"
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {const char *at,*end;char *error;size_t error_size;int line,failed;} reader;

static void fail(reader *r,const char *format,...) {
    if(r->failed)return;
    r->failed=1;
    if(!r->error || !r->error_size)return;
    int n=snprintf(r->error,r->error_size,"line %d: ",r->line);
    if(n<0 || (size_t)n>=r->error_size)return;
    va_list v;va_start(v,format);
    (void)vsnprintf(r->error+n,r->error_size-(size_t)n,format,v);
    va_end(v);
}
static void space(reader *r) {
    for(;r->at<r->end;r->at++) {
        if(*r->at=='\n')r->line++;
        else if(*r->at!=' ' && *r->at!='\t' && *r->at!='\r')return;
    }
}
static int hex4(reader *r,unsigned *out) {
    unsigned v=0;
    if(r->end-r->at<4)return 0;
    for(int i=0;i<4;i++) {
        char c=*r->at++;v<<=4;
        if(c>='0' && c<='9')v|=(unsigned)(c-'0');
        else if(c>='a' && c<='f')v|=(unsigned)(c-'a'+10);
        else if(c>='A' && c<='F')v|=(unsigned)(c-'A'+10);
        else return 0;
    }
    *out=v;return 1;
}
static char *string(reader *r) {
    if(r->at>=r->end || *r->at!='"'){fail(r,"expected a string in double quotes");return NULL;}
    r->at++;
    const char *stop=r->at;
    while(stop<r->end && *stop!='"')stop+=*stop=='\\' && stop+1<r->end?2:1;
    if(stop>=r->end){fail(r,"string without end");return NULL;}
    char *s=malloc((size_t)(stop-r->at)+1),*o=s;       /* escapes only ever shrink */
    if(!s){fail(r,"out of memory");return NULL;}
    while(r->at<r->end && *r->at!='"') {
        unsigned char c=(unsigned char)*r->at++;
        if(c<0x20){fail(r,"control character in a string");break;}
        if(c!='\\'){*o++=(char)c;continue;}
        if(r->at>=r->end)break;
        c=(unsigned char)*r->at++;
        switch(c) {
        case '"':case '\\':case '/':*o++=(char)c;break;
        case 'b':*o++='\b';break;
        case 'f':*o++='\f';break;
        case 'n':*o++='\n';break;
        case 'r':*o++='\r';break;
        case 't':*o++='\t';break;
        case 'u': {
            unsigned u,low;
            if(!hex4(r,&u)){fail(r,"bad \\u escape");break;}
            if(u>=0xD800 && u<0xDC00) {
                if(r->end-r->at<2 || r->at[0]!='\\' || r->at[1]!='u'){fail(r,"half of a surrogate pair");break;}
                r->at+=2;
                if(!hex4(r,&low) || low<0xDC00 || low>0xDFFF){fail(r,"half of a surrogate pair");break;}
                u=0x10000+((u-0xD800)<<10)+(low-0xDC00);
            } else if((u>=0xDC00 && u<0xE000) || !u){fail(r,"bad \\u escape");break;}
            if(u<0x80)*o++=(char)u;
            else if(u<0x800){*o++=(char)(0xC0|u>>6);*o++=(char)(0x80|(u&63));}
            else if(u<0x10000){*o++=(char)(0xE0|u>>12);*o++=(char)(0x80|((u>>6)&63));*o++=(char)(0x80|(u&63));}
            else {*o++=(char)(0xF0|u>>18);*o++=(char)(0x80|((u>>12)&63));*o++=(char)(0x80|((u>>6)&63));*o++=(char)(0x80|(u&63));}
            break;
        }
        default:fail(r,"unknown escape \\%c",c);
        }
        if(r->failed)break;
    }
    if(r->failed || r->at>=r->end){fail(r,"string without end");free(s);return NULL;}
    r->at++;*o=0;return s;
}
static int digits(reader *r){const char *s=r->at;while(r->at<r->end && *r->at>='0' && *r->at<='9')r->at++;return r->at>s;}
static json *value(reader *r,int depth);
static json *container(reader *r,json *v,int depth) {
    char close=*r->at++=='{'?'}':']';
    json **tail=&v->child;
    v->type=close=='}'?JSON_OBJECT:JSON_ARRAY;
    space(r);
    if(r->at<r->end && *r->at==close){r->at++;return v;}
    while(!r->failed) {
        char *key=NULL;
        space(r);
        if(close=='}') {
            key=string(r);if(!key)break;
            for(const json *c=v->child;c;c=c->next)if(!strcmp(c->key,key))fail(r,"\"%.40s\" appears twice",key);
            space(r);
            if(!r->failed && (r->at>=r->end || *r->at!=':'))fail(r,"expected : after \"%.40s\"",key);
            if(r->failed){free(key);break;}
            r->at++;
        }
        json *c=value(r,depth+1);
        if(!c){free(key);break;}
        c->key=key;*tail=c;tail=&c->next;
        space(r);
        if(r->at<r->end && *r->at==','){r->at++;continue;}
        if(r->at<r->end && *r->at==close){r->at++;return v;}
        fail(r,"expected , or %c",close);
    }
    aios_json_free(v);return NULL;
}
static json *value(reader *r,int depth) {
    space(r);
    if(depth>JSON_MAX_DEPTH){fail(r,"nested too deeply");return NULL;}
    if(r->at>=r->end){fail(r,"unexpected end");return NULL;}
    json *v=calloc(1,sizeof(*v));
    if(!v){fail(r,"out of memory");return NULL;}
    v->line=r->line;
    char c=*r->at;
    if(c=='{' || c=='[')return container(r,v,depth);
    static const struct {const char *word;json_type type;} words[]={{"true",JSON_TRUE},{"false",JSON_FALSE},{"null",JSON_NULL}};
    for(int i=0;i<3;i++) {
        size_t n=strlen(words[i].word);
        if((size_t)(r->end-r->at)>=n && !memcmp(r->at,words[i].word,n)){r->at+=n;v->type=words[i].type;return v;}
    }
    if(c=='"') {
        v->type=JSON_STRING;v->text=string(r);
        if(v->text)return v;
    } else if(c=='-' || (c>='0' && c<='9')) {
        const char *s=r->at;int ok;
        if(c=='-')r->at++;
        if(r->at<r->end && *r->at=='0'){r->at++;ok=1;}else ok=digits(r);
        if(ok && r->at<r->end && *r->at=='.'){r->at++;ok=digits(r);}
        if(ok && r->at<r->end && (*r->at=='e' || *r->at=='E')) {
            r->at++;if(r->at<r->end && (*r->at=='+' || *r->at=='-'))r->at++;
            ok=digits(r);
        }
        size_t n=(size_t)(r->at-s);
        if(ok && n<64 && (v->text=malloc(n+1))) {
            memcpy(v->text,s,n);v->text[n]=0;
            v->type=JSON_NUMBER;v->number=strtod(v->text,NULL);
            if(isfinite(v->number))return v;
        }
        fail(r,"not a number");
    } else fail(r,"unexpected '%c'",c>=32 && c<127?c:'?');
    aios_json_free(v);return NULL;
}
json *aios_json_parse(const char *text,size_t length,char *error,size_t error_size) {
    reader r={text,text+length,error,error_size,1,0};
    if(error && error_size)*error=0;
    if(length>JSON_MAX_BYTES){fail(&r,"larger than 1 MiB");return NULL;}
    json *v=value(&r,0);
    if(v){space(&r);if(r.at<r.end){fail(&r,"text after the end");aios_json_free(v);v=NULL;}}
    return v;
}
void aios_json_free(json *v) {
    while(v) {                         /* depth is bounded by the parser */
        json *next=v->next;
        aios_json_free(v->child);free(v->key);free(v->text);free(v);
        v=next;
    }
}
const json *aios_json_get(const json *v,const char *key) {
    if(!v || v->type!=JSON_OBJECT)return NULL;
    for(v=v->child;v;v=v->next)if(!strcmp(v->key,key))return v;
    return NULL;
}
const json *aios_json_path(const json *v,const char *path) {
    char part[64];
    while(v && *path) {
        size_t n=strcspn(path,".");
        if(n>=sizeof(part))return NULL;
        memcpy(part,path,n);part[n]=0;
        v=aios_json_get(v,part);
        path+=n;if(*path)path++;
    }
    return v;
}
char *aios_json_read_file(const char *path,size_t *length,char *error,size_t error_size) {
    FILE *f=fopen(path,"rb");char *b=NULL;size_t n=0;
    if(f && (b=malloc(JSON_MAX_BYTES+2))) {
        errno=0;n=fread(b,1,JSON_MAX_BYTES+1,f);
        if(!ferror(f)){(void)fclose(f);b[n]=0;*length=n;return b;}
    }
    if(error && error_size)(void)snprintf(error,error_size,"%s: %s",path,strerror(errno?errno:EIO));
    free(b);if(f)(void)fclose(f);
    return NULL;
}
