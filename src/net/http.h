#ifndef XCORD_NET_HTTP_H_
#define XCORD_NET_HTTP_H_

#include <stdbool.h>
#include <stddef.h>

#include "ssl.h"

typedef struct {
  const char* hostname;
  const char* method;
  const char* path;
  const char* body;
  const char* content_type;
  const char** headers;
} http_request_t;

typedef struct {
  int status;
  char* body;
  size_t body_len;
  long retry_after_ms;
  long rl_remaining;
  long rl_reset_ms;
  char* bucket;
  bool rl_global;
  bool rl_shared;
  bool should_close;
} http_response_t;

int http_request(NetConn* conn, const http_request_t* req,
                 http_response_t* resp);

#endif
