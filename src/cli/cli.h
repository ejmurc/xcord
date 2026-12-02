#ifndef XCORD_CLI_CLI_H_
#define XCORD_CLI_CLI_H_
#include "net/ssl.h"

char* cli_load_token(void);
int cli_credentials_exist(void);

int cmd_login(NetConn* conn, int argc, char** argv);
int cmd_whoami(NetConn* conn, int argc, char** argv);
int cmd_guilds(NetConn* conn, int argc, char** argv);
int cmd_logout(NetConn* conn, int argc, char** argv);
int cmd_purge(NetConn* conn, int argc, char** argv);
int cmd_channels(NetConn* conn, int argc, char** argv);
int cmd_archive(NetConn* conn, int argc, char** argv);
int cmd_wizard(NetConn* conn, int argc, char** argv);

#endif
