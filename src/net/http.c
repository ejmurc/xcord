#include "http.h"

#include <errno.h>
#include <openssl/err.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/interrupt.h"
#include "common/strutil.h"
#include "common/timeutil.h"
#include "err.h"

#define READER_INITIAL_CAP 16384
#define MAX_LINE_BYTES 65536
#define MAX_BODY_BYTES (64u * 1024u * 1024u)
#define MAX_ATTEMPTS 4
#define BACKOFF_BASE_MS 1000

typedef struct {
  NetConn* conn;
  char* buf;
  size_t cap;
  size_t len;
  size_t pos;
} Reader;

typedef struct {
  int status;
  long retry_after_ms;
  long rl_remaining;
  long rl_reset_ms;
  char* bucket;
  bool rl_global;
  bool rl_shared;
  bool close;
  bool chunked;
  long content_len;
} HeaderInfo;

static int write_all(NetConn* conn, const char* data, size_t len) {
  SSL* ssl = net_conn_ssl(conn);
  size_t sent = 0;
  long long deadline = monotonic_ms() + net_conn_timeout_ms(conn);
  while (sent < len) {
    ERR_clear_error();
    int n = SSL_write(ssl, data + sent, (int)(len - sent));
    if (n > 0) {
      sent += (size_t)n;
      deadline = monotonic_ms() + net_conn_timeout_ms(conn);
      continue;
    }
    int err = SSL_get_error(ssl, n);
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE ||
        (err == SSL_ERROR_SYSCALL && net_last_error_is_timeout())) {
      if (interrupt_requested()) {
        net_errno = NET_EINTR;
        return -1;
      }
      if (monotonic_ms() >= deadline) {
        net_errno = NET_ETIMEOUT;
        return -1;
      }
      continue;
    }
    net_errno = NET_EWRITE;
    return -1;
  }
  return 0;
}

static int read_some(NetConn* conn, char* buf, size_t max_len) {
  SSL* ssl = net_conn_ssl(conn);
  long long deadline = monotonic_ms() + net_conn_timeout_ms(conn);
  for (;;) {
    ERR_clear_error();
    int n = SSL_read(ssl, buf, (int)max_len);
    if (n > 0) {
      return n;
    }
    int err = SSL_get_error(ssl, n);
    if (err == SSL_ERROR_ZERO_RETURN) {
      return 0;
    }
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE ||
        (err == SSL_ERROR_SYSCALL && net_last_error_is_timeout())) {
      if (interrupt_requested()) {
        net_errno = NET_EINTR;
        return -1;
      }
      if (monotonic_ms() >= deadline) {
        net_errno = NET_ETIMEOUT;
        return -1;
      }
      continue;
    }
    net_errno = NET_EREAD;
    return -1;
  }
}

static int reader_init(Reader* r, NetConn* conn) {
  r->conn = conn;
  r->cap = READER_INITIAL_CAP;
  r->len = 0;
  r->pos = 0;
  r->buf = malloc(r->cap);
  if (!r->buf) {
    net_errno = NET_ENOMEM;
    return -1;
  }
  return 0;
}

static void reader_free(Reader* r) {
  free(r->buf);
  r->buf = NULL;
}

static int reader_fill(Reader* r) {
  if (r->pos == r->len) {
    r->pos = 0;
    r->len = 0;
  } else if (r->len == r->cap) {
    if (r->pos > 0) {
      memmove(r->buf, r->buf + r->pos, r->len - r->pos);
      r->len -= r->pos;
      r->pos = 0;
    } else {
      size_t new_cap = r->cap * 2;
      char* tmp = realloc(r->buf, new_cap);
      if (!tmp) {
        net_errno = NET_ENOMEM;
        return -1;
      }
      r->buf = tmp;
      r->cap = new_cap;
    }
  }
  int n = read_some(r->conn, r->buf + r->len, r->cap - r->len);
  if (n > 0) {
    r->len += (size_t)n;
  }
  return n;
}

static int reader_line(Reader* r, char** out_line) {
  size_t scanned = 0;
  for (;;) {
    char* start = r->buf + r->pos;
    size_t avail = r->len - r->pos;
    char* nl = memchr(start + scanned, '\n', avail - scanned);
    if (nl) {
      size_t line_len = (size_t)(nl - start);
      *nl = '\0';
      if (line_len > 0 && start[line_len - 1] == '\r') {
        start[line_len - 1] = '\0';
      }
      r->pos += line_len + 1;
      *out_line = start;
      return 0;
    }
    scanned = avail;
    if (avail > MAX_LINE_BYTES) {
      net_errno = NET_EHDRS;
      return -1;
    }
    int n = reader_fill(r);
    if (n < 0) {
      return -1;
    }
    if (n == 0) {
      net_errno = NET_EREAD;
      return -1;
    }
  }
}

static int reader_take(Reader* r, char* dst, size_t n) {
  size_t copied = 0;
  while (copied < n) {
    size_t avail = r->len - r->pos;
    if (avail == 0) {
      int got = reader_fill(r);
      if (got < 0) {
        return -1;
      }
      if (got == 0) {
        net_errno = NET_EREAD;
        return -1;
      }
      continue;
    }
    size_t chunk = avail < n - copied ? avail : n - copied;
    memcpy(dst + copied, r->buf + r->pos, chunk);
    r->pos += chunk;
    copied += chunk;
  }
  return 0;
}

static long parse_long(const char* val) { return strtol(val, NULL, 10); }

static long parse_secs_ms(const char* val) {
  return (long)(strtod(val, NULL) * 1000.0);
}

static const char* skip_ws(const char* s) {
  while (*s == ' ' || *s == '\t') {
    s++;
  }
  return s;
}

static bool header_is(const char* name, size_t name_len, const char* expect) {
  return name_len == strlen(expect) && ci_eq_n(name, expect, name_len);
}

static void apply_header(HeaderInfo* h, const char* line) {
  const char* colon = strchr(line, ':');
  if (!colon) {
    return;
  }
  size_t name_len = (size_t)(colon - line);
  const char* val = skip_ws(colon + 1);
  if (header_is(line, name_len, "Retry-After")) {
    h->retry_after_ms = parse_secs_ms(val);
  } else if (header_is(line, name_len, "X-RateLimit-Remaining")) {
    h->rl_remaining = parse_long(val);
  } else if (header_is(line, name_len, "X-RateLimit-Reset-After")) {
    h->rl_reset_ms = parse_secs_ms(val);
  } else if (header_is(line, name_len, "X-RateLimit-Bucket")) {
    char* copy = dup_str(val);
    if (copy) {
      free(h->bucket);
      h->bucket = copy;
    }
  } else if (header_is(line, name_len, "X-RateLimit-Global")) {
    h->rl_global = ci_eq_n(val, "true", 4);
  } else if (header_is(line, name_len, "X-RateLimit-Scope")) {
    h->rl_shared = ci_eq_n(val, "shared", 6);
    if (ci_eq_n(val, "global", 6)) {
      h->rl_global = true;
    }
  } else if (header_is(line, name_len, "Connection")) {
    h->close = str_contains_ci(val, "close") != 0;
  } else if (header_is(line, name_len, "Transfer-Encoding")) {
    h->chunked = str_contains_ci(val, "chunked") != 0;
  } else if (header_is(line, name_len, "Content-Length")) {
    h->content_len = parse_long(val);
  }
}

static int read_head(Reader* r, HeaderInfo* h) {
  h->status = -1;
  h->retry_after_ms = -1;
  h->rl_remaining = -1;
  h->rl_reset_ms = -1;
  h->bucket = NULL;
  h->rl_global = false;
  h->rl_shared = false;
  h->close = false;
  h->chunked = false;
  h->content_len = -1;
  char* line = NULL;
  for (;;) {
    if (reader_line(r, &line) != 0) {
      return -1;
    }
    if (*line == '\0') {
      continue;
    }
    const char* sp = strchr(line, ' ');
    if (!sp) {
      net_errno = NET_EHDRS;
      return -1;
    }
    h->status = (int)strtol(sp + 1, NULL, 10);
    if (h->status < 100 || h->status > 599) {
      net_errno = NET_EHDRS;
      return -1;
    }
    break;
  }
  for (;;) {
    if (reader_line(r, &line) != 0) {
      free(h->bucket);
      h->bucket = NULL;
      return -1;
    }
    if (*line == '\0') {
      break;
    }
    apply_header(h, line);
  }
  return 0;
}

static int grow(char** buf, size_t* cap, size_t needed) {
  if (needed <= *cap) {
    return 0;
  }
  size_t new_cap = *cap ? *cap : 4096;
  while (new_cap < needed) {
    new_cap *= 2;
  }
  char* tmp = realloc(*buf, new_cap);
  if (!tmp) {
    net_errno = NET_ENOMEM;
    return -1;
  }
  *buf = tmp;
  *cap = new_cap;
  return 0;
}

static int read_chunked(Reader* r, char** out, size_t* out_len) {
  char* body = NULL;
  size_t cap = 0;
  size_t len = 0;
  char* line = NULL;
  for (;;) {
    if (reader_line(r, &line) != 0) {
      goto fail;
    }
    char* end = NULL;
    unsigned long chunk = strtoul(line, &end, 16);
    if (end == line) {
      net_errno = NET_EHDRS;
      goto fail;
    }
    if (chunk == 0) {
      break;
    }
    if (chunk > MAX_BODY_BYTES || len + chunk > MAX_BODY_BYTES) {
      net_errno = NET_ETOOBIG;
      goto fail;
    }
    if (grow(&body, &cap, len + chunk + 1) != 0) {
      goto fail;
    }
    if (reader_take(r, body + len, chunk) != 0) {
      goto fail;
    }
    len += chunk;
    if (reader_line(r, &line) != 0) {
      goto fail;
    }
  }
  for (;;) {
    if (reader_line(r, &line) != 0) {
      goto fail;
    }
    if (*line == '\0') {
      break;
    }
  }
  if (grow(&body, &cap, len + 1) != 0) {
    goto fail;
  }
  body[len] = '\0';
  *out = body;
  *out_len = len;
  return 0;
fail:
  free(body);
  return -1;
}

static int read_fixed(Reader* r, size_t n, char** out) {
  if (n > MAX_BODY_BYTES) {
    net_errno = NET_ETOOBIG;
    return -1;
  }
  char* body = malloc(n + 1);
  if (!body) {
    net_errno = NET_ENOMEM;
    return -1;
  }
  if (reader_take(r, body, n) != 0) {
    free(body);
    return -1;
  }
  body[n] = '\0';
  *out = body;
  return 0;
}

static int read_until_close(Reader* r, char** out, size_t* out_len) {
  char* body = NULL;
  size_t cap = 0;
  size_t len = 0;
  for (;;) {
    size_t avail = r->len - r->pos;
    if (avail > 0) {
      if (len + avail > MAX_BODY_BYTES) {
        net_errno = NET_ETOOBIG;
        goto fail;
      }
      if (grow(&body, &cap, len + avail + 1) != 0) {
        goto fail;
      }
      memcpy(body + len, r->buf + r->pos, avail);
      len += avail;
      r->pos = r->len;
    }
    int n = reader_fill(r);
    if (n < 0) {
      goto fail;
    }
    if (n == 0) {
      break;
    }
  }
  if (grow(&body, &cap, len + 1) != 0) {
    goto fail;
  }
  body[len] = '\0';
  *out = body;
  *out_len = len;
  return 0;
fail:
  free(body);
  return -1;
}

static char* build_request(const http_request_t* req, const char* hostname,
                           size_t* out_len) {
  size_t body_len = req->body ? strlen(req->body) : 0;
  size_t hdrs_len = 0;
  if (req->headers) {
    for (int i = 0; req->headers[i]; i++) {
      hdrs_len += strlen(req->headers[i]) + 2;
    }
  }
  size_t ctype_len = req->content_type ? strlen(req->content_type) : 0;
  size_t cap = strlen(req->method) + strlen(req->path) + strlen(hostname) +
               ctype_len + hdrs_len + body_len + 160;
  char* buf = malloc(cap);
  if (!buf) {
    net_errno = NET_ENOMEM;
    return NULL;
  }
  size_t off = 0;
  int n = snprintf(buf, cap, "%s %s HTTP/1.1\r\nHost: %s\r\n", req->method,
                   req->path, hostname);
  if (n < 0) {
    free(buf);
    net_errno = NET_ENOMEM;
    return NULL;
  }
  off += (size_t)n;
  if (req->content_type) {
    n = snprintf(buf + off, cap - off, "Content-Type: %s\r\n",
                 req->content_type);
    off += (size_t)n;
  }
  n = snprintf(buf + off, cap - off, "Connection: keep-alive\r\n");
  off += (size_t)n;
  if (req->headers) {
    for (int i = 0; req->headers[i]; i++) {
      n = snprintf(buf + off, cap - off, "%s\r\n", req->headers[i]);
      off += (size_t)n;
    }
  }
  n = snprintf(buf + off, cap - off, "Content-Length: %zu\r\n\r\n%s", body_len,
               req->body ? req->body : "");
  if (n < 0 || off + (size_t)n >= cap) {
    free(buf);
    net_errno = NET_ENOMEM;
    return NULL;
  }
  *out_len = off + (size_t)n;
  return buf;
}

static bool status_has_no_body(int status, const char* method) {
  return (status >= 100 && status < 200) || status == 204 || status == 304 ||
         strcmp(method, "HEAD") == 0;
}

static int exchange(NetConn* conn, const http_request_t* req,
                    const char* req_buf, size_t req_len, http_response_t* resp,
                    bool* request_sent) {
  *request_sent = false;
  if (write_all(conn, req_buf, req_len) != 0) {
    return -1;
  }
  *request_sent = true;
  Reader reader;
  if (reader_init(&reader, conn) != 0) {
    return -1;
  }
  HeaderInfo h;
  if (read_head(&reader, &h) != 0) {
    reader_free(&reader);
    return -1;
  }
  char* body = NULL;
  size_t body_len = 0;
  int rc = 0;
  bool until_close = false;
  if (status_has_no_body(h.status, req->method)) {
    rc = 0;
  } else if (h.chunked) {
    rc = read_chunked(&reader, &body, &body_len);
  } else if (h.content_len >= 0) {
    if (h.content_len > 0) {
      rc = read_fixed(&reader, (size_t)h.content_len, &body);
      body_len = (size_t)h.content_len;
    }
  } else {
    until_close = true;
    rc = read_until_close(&reader, &body, &body_len);
  }
  reader_free(&reader);
  if (rc != 0) {
    free(h.bucket);
    return -1;
  }
  resp->status = h.status;
  resp->body = body_len > 0 ? body : NULL;
  if (body_len == 0) {
    free(body);
  }
  resp->body_len = body_len;
  resp->retry_after_ms = h.retry_after_ms;
  resp->rl_remaining = h.rl_remaining;
  resp->rl_reset_ms = h.rl_reset_ms;
  resp->bucket = h.bucket;
  resp->rl_global = h.rl_global;
  resp->rl_shared = h.rl_shared;
  resp->should_close = h.close || until_close;
  return 0;
}

static bool is_idempotent(const char* method) {
  return strcmp(method, "POST") != 0 && strcmp(method, "PATCH") != 0;
}

int http_request(NetConn* conn, const http_request_t* req,
                 http_response_t* resp) {
  if (!conn || !req || !req->method || !req->path || !resp) {
    net_errno = NET_EARGS;
    return -1;
  }
  const char* hostname =
      req->hostname ? req->hostname : net_conn_hostname(conn);
  size_t req_len = 0;
  char* req_buf = build_request(req, hostname, &req_len);
  if (!req_buf) {
    return -1;
  }
  bool idempotent = is_idempotent(req->method);
  int result = -1;
  for (int attempt = 0; attempt < MAX_ATTEMPTS; attempt++) {
    if (interrupt_requested()) {
      net_errno = NET_EINTR;
      break;
    }
    if (net_conn_is_stale(conn) && net_conn_reconnect(conn) != 0) {
      sleep_ms((long)BACKOFF_BASE_MS << attempt);
      continue;
    }
    memset(resp, 0, sizeof(*resp));
    resp->retry_after_ms = -1;
    resp->rl_remaining = -1;
    resp->rl_reset_ms = -1;
    bool sent = false;
    if (exchange(conn, req, req_buf, req_len, resp, &sent) == 0) {
      net_conn_touch(conn);
      if (resp->should_close) {
        net_conn_mark_stale(conn);
      }
      result = 0;
      break;
    }
    net_conn_mark_stale(conn);
    if (net_errno == NET_EINTR) {
      break;
    }
    if (sent && !idempotent) {
      break;
    }
    sleep_ms((long)BACKOFF_BASE_MS << attempt);
  }
  free(req_buf);
  return result;
}
