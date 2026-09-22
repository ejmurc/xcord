#include "cli/cli.h"
#include "net/err.h"
#include "net/ratelimit.h"
#include "net/ssl.h"
#include <openssl/ssl.h>
#include <sodium.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#endif

typedef int (*cmd_fn)(SSL *ssl, int argc, char **argv);

typedef struct {
    const char *name;
    cmd_fn fn;
    bool needs_network;
} cli_command_t;

static const cli_command_t commands[] = {
    {"login", cmd_login, true},     {"whoami", cmd_whoami, true},
    {"guilds", cmd_guilds, true},   {"logout", cmd_logout, false},
    {"purge", cmd_purge, true},     {"channels", cmd_channels, true},
    {"archive", cmd_archive, true}, {"wizard", cmd_wizard, true},
};

int main(int argc, char **argv) {
    if (sodium_init() < 0) {
        fprintf(stderr, "failed to initialize libsodium\n");
        return 1;
    }
    if (net_init() != 0) {
        fprintf(stderr, "failed to initialize networking: %s\n",
                net_strerror(net_errno));
        return 1;
    }
#if defined(_WIN32)
    HANDLE console_handle = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD console_mode = 0;
    if (GetConsoleMode(console_handle, &console_mode)) {
        SetConsoleMode(console_handle,
                       console_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
#endif
    const char *command_name;
    int sub_argc;
    char **sub_argv;
    static char *wizard_argv[] = {(char *)"wizard", NULL};
    if (argc < 2) {
        command_name = "wizard";
        sub_argc = 1;
        sub_argv = wizard_argv;
    } else {
        command_name = argv[1];
        sub_argc = argc - 1;
        sub_argv = argv + 1;
    }
    const cli_command_t *matched = NULL;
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
    SSL_CTX *ctx = NULL;
    SSL *ssl = NULL;
    if (matched->needs_network) {
        ctx = ssl_ctx_new();
        if (!ctx) {
            fprintf(stderr, "failed to create ssl context: %s\n",
                    net_strerror(net_errno));
            net_shutdown();
            return 1;
        }
        ssl = ssl_connect(ctx, "discord.com", 443);
        if (!ssl) {
            fprintf(stderr, "failed to connect: %s\n", net_strerror(net_errno));
            SSL_CTX_free(ctx);
            net_shutdown();
            return 1;
        }
    }
    int result = matched->fn(ssl, sub_argc, sub_argv);
    ratelimit_cleanup();
    if (ssl) {
        ssl_disconnect(ssl);
    }
    if (ctx) {
        SSL_CTX_free(ctx);
    }
    net_shutdown();
    return result;
}
