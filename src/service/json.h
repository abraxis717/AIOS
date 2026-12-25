/* A small strict JSON reader for configuration and diagnostics. Internal. */
#ifndef AIOS_SERVICE_JSON_H
#define AIOS_SERVICE_JSON_H
#include <stddef.h>
typedef enum {JSON_NULL,JSON_FALSE,JSON_TRUE,JSON_NUMBER,JSON_STRING,JSON_ARRAY,JSON_OBJECT} json_type;
typedef struct json {
    json_type type;
    char *key,*text;                   /* text: string value, or the number as written */
    double number;
    struct json *child,*next;
    int line;
} json;
#define JSON_MAX_BYTES (1u<<20)
#define JSON_MAX_DEPTH 32
/* NULL on error; error then names line and problem. Duplicate keys are errors. */
json *aios_json_parse(const char *text,size_t length,char *error,size_t error_size);
void aios_json_free(json *);
const json *aios_json_get(const json *,const char *key);      /* NULL if absent or no object */
const json *aios_json_path(const json *,const char *dotted);  /* "pool.running" */
/* The whole file, or NULL with an error. */
char *aios_json_read_file(const char *path,size_t *length,char *error,size_t error_size);
#endif
