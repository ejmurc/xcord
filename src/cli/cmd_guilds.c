#include <cargs.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "common/spinner.h"
#include "discord/discord.h"
#include "ui.h"

static struct cag_option options[] = {{.identifier = 'h',
                                       .access_letters = "h",
                                       .access_name = "help",
                                       .description = "Show this help"}};

int cmd_guilds(NetConn* conn, int argc, char** argv) {
  cag_option_context context;
  cag_option_init(&context, options, CAG_ARRAY_SIZE(options), argc, argv);
  while (cag_option_fetch(&context)) {
    switch (cag_option_get_identifier(&context)) {
      case 'h':
        printf("Usage: xcord guilds [OPTION]...\n");
        printf("List the guilds (servers) your account is a member of.\n\n");
        cag_option_print(options, CAG_ARRAY_SIZE(options), stdout);
        return 0;
      case '?':
        cag_option_print_error(&context, stderr);
        return 1;
    }
  }
  char* token = cli_load_token();
  if (!token) {
    return 1;
  }
  DiscordGuildList guilds;
  spinner_start("Loading guilds");
  DiscordStatus status = discord_get_guilds(conn, token, &guilds);
  spinner_stop();
  sodium_memzero(token, strlen(token));
  free(token);
  if (status != DISCORD_OK) {
    ui_error("failed to list guilds");
    return 1;
  }
  for (size_t i = 0; i < guilds.count; i++) {
    printf("%s  %s\n", guilds.items[i].id,
           guilds.items[i].name ? guilds.items[i].name : "(unnamed)");
  }
  discord_guild_list_free(&guilds);
  return 0;
}
