#ifndef XCORD_NET_SSL_H_
#define XCORD_NET_SSL_H_

#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <stdint.h>

typedef struct NetConn NetConn;

int net_init(void);
void net_shutdown(void);

NetConn* net_conn_open(const char* hostname, uint16_t port, int timeout_ms);
int net_conn_reconnect(NetConn* conn);
void net_conn_close(NetConn* conn);

SSL* net_conn_ssl(NetConn* conn);
const char* net_conn_hostname(const NetConn* conn);
int net_conn_timeout_ms(const NetConn* conn);
void net_conn_touch(NetConn* conn);
void net_conn_mark_stale(NetConn* conn);
int net_conn_is_stale(const NetConn* conn);

int net_last_error_is_timeout(void);

#endif
