#include <sodium.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli/cli.h"
#include "common/interrupt.h"
#include "common/timeutil.h"
#include "discord/discord.h"
#include "net/err.h"
#include "net/ratelimit.h"
#include "net/ssl.h"
#if defined(_WIN32)
#include <windows.h>
#endif

#define API_HOST "discord.com"
#define API_PORT 443
#define CONNECT_ATTEMPTS 5

typedef int (*cmd_fn)(NetConn* conn, int argc, char** argv);

typedef struct {
  const char* name;
  cmd_fn fn;
  bool needs_network;
} cli_command_t;

static const cli_command_t commands[] = {
    {"login", cmd_login, true},     {"whoami", cmd_whoami, true},
    {"guilds", cmd_guilds, true},   {"logout", cmd_logout, false},
    {"purge", cmd_purge, true},     {"channels", cmd_channels, true},
    {"archive", cmd_archive, true}, {"wizard", cmd_wizard, true},
};

static int timeout_ms_from_env(void) {
  const char* env = getenv("XCORD_TIMEOUT_MS");
  if (!env || !*env) {
    return 0;
  }
  long parsed = strtol(env, NULL, 10);
  return parsed > 0 && parsed < 3600000 ? (int)parsed : 0;
}

static NetConn* connect_with_retries(void) {
  for (int attempt = 0; attempt < CONNECT_ATTEMPTS; attempt++) {
    NetConn* conn = net_conn_open(API_HOST, API_PORT, timeout_ms_from_env());
    if (conn) {
      return conn;
    }
    fprintf(stderr, "failed to connect: %s\n", net_strerror(net_errno));
    if (attempt + 1 == CONNECT_ATTEMPTS || interrupt_requested() ||
        net_errno == NET_EVERIFY) {
      break;
    }
    sleep_ms(2000L << attempt);
  }
  return NULL;
}

int main(int argc, char** argv) {
  if (sodium_init() < 0) {
    fprintf(stderr, "failed to initialize libsodium\n");
    return 1;
  }
  if (net_init() != 0) {
    fprintf(stderr, "failed to initialize networking: %s\n",
            net_strerror(net_errno));
    return 1;
  }
  interrupt_install();
#if defined(_WIN32)
  HANDLE console_handle = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD console_mode = 0;
  if (GetConsoleMode(console_handle, &console_mode)) {
    SetConsoleMode(console_handle,
                   console_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
  }
#endif
  const char* command_name;
  int sub_argc;
  char** sub_argv;
  static char* wizard_argv[] = {(char*)"wizard", NULL};
  if (argc < 2) {
    command_name = "wizard";
    sub_argc = 1;
    sub_argv = wizard_argv;
  } else {
    command_name = argv[1];
    sub_argc = argc - 1;
    sub_argv = argv + 1;
  }
  const cli_command_t* matched = NULL;
  for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
    if (strcmp(command_name, commands[i].name) == 0) {
      matched = &commands[i];
      break;
    }
  }
  if (!matched) {
    fprintf(stderr, "unknown command: %s\ncommands:\n", command_name);
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
      fprintf(stderr, "  %s\n", commands[i].name);
    }
    net_shutdown();
    return 1;
  }
  NetConn* conn = NULL;
  if (matched->needs_network) {
    conn = connect_with_retries();
    if (!conn) {
      net_shutdown();
      return 1;
    }
  }
  int result = matched->fn(conn, sub_argc, sub_argv);
  ratelimit_cleanup();
  discord_cleanup();
  net_conn_close(conn);
  net_shutdown();
  return result;
}
