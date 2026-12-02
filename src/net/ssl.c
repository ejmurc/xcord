#include "ssl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/strutil.h"
#include "common/timeutil.h"
#include "err.h"
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#define DEFAULT_TIMEOUT_MS 60000
#define IO_SLICE_MS 1000
#define IDLE_RECONNECT_MS 20000

#if defined(_WIN32)
typedef SOCKET sock_t;
#define INVALID_SOCK INVALID_SOCKET
#else
typedef int sock_t;
#define INVALID_SOCK (-1)
#endif

struct NetConn {
  SSL_CTX* ctx;
  SSL* ssl;
  char* hostname;
  uint16_t port;
  int timeout_ms;
  long long last_used_ms;
  int stale;
};

int net_init(void) {
#if defined(_WIN32)
  WSADATA wsa_data;
  if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
    net_errno = NET_ECTX;
    return -1;
  }
#else
  signal(SIGPIPE, SIG_IGN);
#endif
  return 0;
}

void net_shutdown(void) {
#if defined(_WIN32)
  WSACleanup();
#endif
}

int net_last_error_is_timeout(void) {
#if defined(_WIN32)
  int err = WSAGetLastError();
  return err == WSAETIMEDOUT || err == WSAEWOULDBLOCK;
#else
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT;
#endif
}

static void close_sock(sock_t fd) {
#if defined(_WIN32)
  closesocket(fd);
#else
  close(fd);
#endif
}

static void set_io_timeout(sock_t fd, int ms) {
#if defined(_WIN32)
  DWORD timeout = (DWORD)ms;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout,
             sizeof(timeout));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout,
             sizeof(timeout));
#else
  struct timeval tv;
  tv.tv_sec = ms / 1000;
  tv.tv_usec = (ms % 1000) * 1000;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof(tv));
#endif
}

static int wait_writable(sock_t fd, int timeout_ms) {
#if defined(_WIN32)
  fd_set writable;
  FD_ZERO(&writable);
  FD_SET(fd, &writable);
  struct timeval tv;
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  return select(0, NULL, &writable, NULL, &tv) > 0;
#else
  struct pollfd pfd;
  pfd.fd = fd;
  pfd.events = POLLOUT;
  pfd.revents = 0;
  return poll(&pfd, 1, timeout_ms) > 0;
#endif
}

static int connect_with_timeout(sock_t fd, const struct sockaddr* addr,
                                socklen_t len, int timeout_ms) {
#if defined(_WIN32)
  u_long nonblocking = 1;
  ioctlsocket(fd, FIONBIO, &nonblocking);
  int rc = connect(fd, addr, (int)len);
  int in_progress = rc != 0 && WSAGetLastError() == WSAEWOULDBLOCK;
#else
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  int rc = connect(fd, addr, len);
  int in_progress = rc != 0 && errno == EINPROGRESS;
#endif
  int ok = rc == 0;
  if (!ok && in_progress && wait_writable(fd, timeout_ms)) {
    int so_error = 0;
    socklen_t so_error_len = sizeof(so_error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&so_error, &so_error_len) ==
        0) {
      ok = so_error == 0;
    }
  }
#if defined(_WIN32)
  nonblocking = 0;
  ioctlsocket(fd, FIONBIO, &nonblocking);
#else
  fcntl(fd, F_SETFL, flags);
#endif
  return ok ? 0 : -1;
}

static sock_t dial(const char* hostname, uint16_t port, int timeout_ms) {
  char port_str[6];
  snprintf(port_str, sizeof(port_str), "%u", (unsigned int)port);
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo* results = NULL;
  if (getaddrinfo(hostname, port_str, &hints, &results) != 0) {
    net_errno = NET_ERESOLVE;
    return INVALID_SOCK;
  }
  sock_t fd = INVALID_SOCK;
  for (struct addrinfo* addr = results; addr; addr = addr->ai_next) {
    fd = socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
    if (fd == INVALID_SOCK) {
      continue;
    }
    if (connect_with_timeout(fd, addr->ai_addr, (socklen_t)addr->ai_addrlen,
                             timeout_ms) == 0) {
      break;
    }
    close_sock(fd);
    fd = INVALID_SOCK;
  }
  freeaddrinfo(results);
  if (fd == INVALID_SOCK) {
    net_errno = NET_ECONNECT;
    return INVALID_SOCK;
  }
  int flag = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&flag, sizeof(flag));
  setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, (const char*)&flag, sizeof(flag));
#if defined(SO_NOSIGPIPE)
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, (const char*)&flag, sizeof(flag));
#endif
  return fd;
}

static SSL_CTX* make_ctx(void) {
  SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
  if (!ctx) {
    net_errno = NET_ECTX;
    return NULL;
  }
  SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
#if defined(SSL_OP_IGNORE_UNEXPECTED_EOF)
  SSL_CTX_set_options(ctx, SSL_OP_IGNORE_UNEXPECTED_EOF);
#endif
  SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
  if (SSL_CTX_set_default_verify_paths(ctx) != 1) {
    net_errno = NET_ECTX;
    SSL_CTX_free(ctx);
    return NULL;
  }
  return ctx;
}

static SSL* handshake(SSL_CTX* ctx, sock_t fd, const char* hostname,
                      int timeout_ms) {
  set_io_timeout(fd, timeout_ms);
  SSL* ssl = SSL_new(ctx);
  if (!ssl) {
    net_errno = NET_ESSL;
    return NULL;
  }
  SSL_set_fd(ssl, (int)fd);
  if (!SSL_set_tlsext_host_name(ssl, hostname)) {
    net_errno = NET_ESSL;
    SSL_free(ssl);
    return NULL;
  }
  X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
  X509_VERIFY_PARAM_set_hostflags(param, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
  if (!X509_VERIFY_PARAM_set1_host(param, hostname, 0)) {
    net_errno = NET_ESSL;
    SSL_free(ssl);
    return NULL;
  }
  if (SSL_connect(ssl) <= 0) {
    net_errno =
        SSL_get_verify_result(ssl) != X509_V_OK ? NET_EVERIFY : NET_EHANDSHAKE;
    SSL_free(ssl);
    return NULL;
  }
  if (SSL_get_verify_result(ssl) != X509_V_OK) {
    net_errno = NET_EVERIFY;
    SSL_free(ssl);
    return NULL;
  }
  set_io_timeout(fd, IO_SLICE_MS);
  return ssl;
}

static void drop(NetConn* conn) {
  if (!conn->ssl) {
    return;
  }
  sock_t fd = (sock_t)SSL_get_fd(conn->ssl);
  SSL_set_quiet_shutdown(conn->ssl, 1);
  SSL_shutdown(conn->ssl);
  SSL_free(conn->ssl);
  close_sock(fd);
  conn->ssl = NULL;
}

static int establish(NetConn* conn) {
  sock_t fd = dial(conn->hostname, conn->port, conn->timeout_ms);
  if (fd == INVALID_SOCK) {
    return -1;
  }
  SSL* ssl = handshake(conn->ctx, fd, conn->hostname, conn->timeout_ms);
  if (!ssl) {
    close_sock(fd);
    return -1;
  }
  conn->ssl = ssl;
  conn->stale = 0;
  conn->last_used_ms = monotonic_ms();
  return 0;
}

NetConn* net_conn_open(const char* hostname, uint16_t port, int timeout_ms) {
  if (!hostname) {
    net_errno = NET_EARGS;
    return NULL;
  }
  NetConn* conn = calloc(1, sizeof(*conn));
  if (!conn) {
    net_errno = NET_ENOMEM;
    return NULL;
  }
  conn->hostname = dup_str(hostname);
  conn->port = port;
  conn->timeout_ms = timeout_ms > 0 ? timeout_ms : DEFAULT_TIMEOUT_MS;
  conn->ctx = conn->hostname ? make_ctx() : NULL;
  if (!conn->ctx || establish(conn) != 0) {
    if (conn->hostname && !conn->ctx) {
      net_errno = net_errno == NET_OK ? NET_ECTX : net_errno;
    }
    net_conn_close(conn);
    return NULL;
  }
  return conn;
}

int net_conn_reconnect(NetConn* conn) {
  if (!conn) {
    net_errno = NET_EARGS;
    return -1;
  }
  drop(conn);
  return establish(conn);
}

void net_conn_close(NetConn* conn) {
  if (!conn) {
    return;
  }
  drop(conn);
  if (conn->ctx) {
    SSL_CTX_free(conn->ctx);
  }
  free(conn->hostname);
  free(conn);
}

SSL* net_conn_ssl(NetConn* conn) { return conn->ssl; }

const char* net_conn_hostname(const NetConn* conn) { return conn->hostname; }

int net_conn_timeout_ms(const NetConn* conn) { return conn->timeout_ms; }

void net_conn_touch(NetConn* conn) { conn->last_used_ms = monotonic_ms(); }

void net_conn_mark_stale(NetConn* conn) { conn->stale = 1; }

int net_conn_is_stale(const NetConn* conn) {
  return conn->stale || !conn->ssl ||
         monotonic_ms() - conn->last_used_ms > IDLE_RECONNECT_MS;
}
