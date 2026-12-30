/* A web page without a browser: what is kept of it so that it can be opened again.
 *
 * It holds no cookie, password or token of its own accord, and an address that carries a
 * name or password is refused. What a site puts into an address is part of the address. */
#ifndef AIOS_SESSIONS_PAGE_H
#define AIOS_SESSIONS_PAGE_H
#include <stddef.h>
#include <stdint.h>
#define PAGE_URL 1536u
#define PAGE_TITLE 160u
#define PAGE_ACCOUNT 48u
/* What is lost, or was, when the page is made anew. */
#define PAGE_ENGINE_LOST 1u            /* its browser ended without being asked to */
#define PAGE_TRUNCATED   2u            /* its text was longer than is kept */
#define PAGE_FORMS       4u            /* it had form fields; what was typed there is not kept */
#define PAGE_FLAGS       7u
typedef struct {
    char url[PAGE_URL+1];              /* http or https */
    char title[PAGE_TITLE+1];
    char account[PAGE_ACCOUNT+1];      /* name of the separate store of the browser that has the
                                          user's sign-ins, if there is one; never the contents */
    uint32_t position;                 /* how far it has been read, in bytes of its text */
    uint32_t status;                   /* of HTTP, when it was last loaded; 0: none */
    uint32_t flags;
} page_facts;
/* 1 if it may be kept and opened: http or https with a host, no user or password, printable
 * ASCII, not too long. */
int page_url_valid(const char *url);
/* The host, with its port, of a valid one: up to size-1 bytes. */
void page_host(const char *url,char *out,size_t size);
/* To and from a descriptor of the session graph. 0 if it does not fit or is not one. */
uint32_t page_write(const page_facts *,void *to,uint32_t capacity);
int page_read(const void *from,uint32_t bytes,page_facts *);
#endif
