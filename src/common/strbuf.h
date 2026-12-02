#ifndef XCORD_COMMON_STRBUF_H_
#define XCORD_COMMON_STRBUF_H_

#include <stddef.h>

typedef struct {
  char* data;
  size_t size;
} strbuf_t;

int strbuf_appendf(strbuf_t* buf, const char* fmt, ...);
void strbuf_free(strbuf_t* buf);

#endif
