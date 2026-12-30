/* Text that is put together or came from elsewhere. Internal to the session keeper. */
#ifndef AIOS_SESSIONS_TEXT_H
#define AIOS_SESSIONS_TEXT_H
#include <stddef.h>
#include <stdint.h>
/* Grows up to a limit; beyond it full is set and nothing more is added. */
typedef struct {char *at;size_t n,room,most;int full;} text;
void text_add(text *,const char *format,...) __attribute__((format(printf,2,3)));
/* "key":"value", with everything escaped that JSON wants escaped. key NULL: the value alone. */
void text_quote(text *,const char *key,const char *value,size_t bytes);
void text_free(text *);
/* In place: what is not valid UTF-8, or a control character other than \n and \t (these only if
 * lines is set), becomes '?'. The length stays. */
void text_clean(char *,size_t bytes,int lines);
/* The longest beginning of at most this many bytes that ends between two characters. */
size_t text_cut(const char *,size_t bytes,size_t most);
#endif
