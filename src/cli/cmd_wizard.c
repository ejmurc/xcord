#include <cargs.h>
#include <sodium.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "common/fsutil.h"
#include "common/spinner.h"
#include "common/strutil.h"
#include "common/tty.h"
#include "credentials/credentials.h"
#include "discord/discord.h"
#include "filters.h"
#include "job.h"
#include "select.h"

#define XCORD_APP_NAME "xcord"
#define WIZARD_STATE_NAME "wizard.json"

typedef enum {
  SELECT_OK = 0,
  SELECT_CANCELLED,
  SELECT_ERROR,
} SelectResult;

static struct cag_option options[] = {
    {.identifier = 'h',
     .access_letters = "h",
     .access_name = "help",
     .description = "Show this help"},
};

static const char* safe_label(const char* primary, const char* fallback) {
  if (primary) {
    return primary;
  }
  if (fallback) {
    return fallback;
  }
  return "(unknown)";
}

static bool ask_yes_no(const char* prompt, bool default_yes) {
  char full_prompt[256];
  snprintf(full_prompt, sizeof(full_prompt), "%s [%s] ", prompt,
           default_yes ? "Y/n" : "y/N");
  char* line = read_line(full_prompt);
  if (!line) {
    return false;
  }
  bool yes = default_yes ? !(line[0] == 'n' || line[0] == 'N')
                         : (line[0] == 'y' || line[0] == 'Y');
  free(line);
  return yes;
}

static void free_items(SelectItem* items, size_t count) {
  for (size_t i = 0; i < count; i++) {
    free(items[i].label);
  }
  free(items);
}

static SelectResult select_guild_targets(NetConn* conn, const char* token,
                                         Job* job) {
  DiscordGuildList guilds;
  spinner_start("Loading guilds");
  DiscordStatus guild_status = discord_get_guilds(conn, token, &guilds);
  spinner_stop();
  if (guild_status != DISCORD_OK) {
    fprintf(stderr, "failed to list guilds\n");
    return SELECT_ERROR;
  }
  if (guilds.count == 0) {
    printf("you're not in any guilds\n");
    discord_guild_list_free(&guilds);
    return SELECT_OK;
  }
  SelectItem* guild_items = calloc(guilds.count, sizeof(SelectItem));
  if (!guild_items) {
    discord_guild_list_free(&guilds);
    return SELECT_ERROR;
  }
  for (size_t i = 0; i < guilds.count; i++) {
    guild_items[i].label =
        dup_str(safe_label(guilds.items[i].name, guilds.items[i].id));
  }
  SelectResult result = SELECT_OK;
  if (interactive_multiselect("Select guild(s) to include:", guild_items,
                              guilds.count) != 0) {
    result = SELECT_CANCELLED;
  }
  for (size_t g = 0; g < guilds.count && result == SELECT_OK; g++) {
    if (!guild_items[g].selected) {
      continue;
    }
    const char* guild_label =
        safe_label(guilds.items[g].name, guilds.items[g].id);
    DiscordChannelList channels;
    char loading[300];
    snprintf(loading, sizeof(loading), "Loading channels in %s", guild_label);
    spinner_start(loading);
    DiscordStatus channel_status =
        discord_get_guild_channels(conn, token, guilds.items[g].id, &channels);
    spinner_stop();
    if (channel_status != DISCORD_OK) {
      printf("failed to list channels in %s, using the whole server\n",
             guild_label);
      memset(&channels, 0, sizeof(channels));
    }
    size_t eligible = 0;
    for (size_t c = 0; c < channels.count; c++) {
      if (channels.items[c].type == 0 || channels.items[c].type == 5) {
        eligible++;
      }
    }
    SelectItem* items = calloc(eligible + 1, sizeof(SelectItem));
    size_t* index_map = calloc(eligible + 1, sizeof(size_t));
    if (!items || !index_map) {
      free(items);
      free(index_map);
      discord_channel_list_free(&channels);
      result = SELECT_ERROR;
      break;
    }
    items[0].label = dup_str(
        "(entire server, including threads, forum posts and voice chat)");
    size_t idx = 1;
    for (size_t c = 0; c < channels.count; c++) {
      if (channels.items[c].type != 0 && channels.items[c].type != 5) {
        continue;
      }
      char label[300];
      snprintf(label, sizeof(label), "#%s",
               safe_label(channels.items[c].name, channels.items[c].id));
      items[idx].label = dup_str(label);
      index_map[idx] = c;
      idx++;
    }
    char title[300];
    snprintf(title, sizeof(title),
             "Select channel(s) in %s (none to skip):", guild_label);
    if (interactive_multiselect(title, items, eligible + 1) == 0) {
      if (items[0].selected) {
        if (!job_add_target(job, guilds.items[g].id, guilds.items[g].name, NULL,
                            NULL, false)) {
          result = SELECT_ERROR;
        }
      } else {
        for (size_t i = 1; i <= eligible && result == SELECT_OK; i++) {
          if (!items[i].selected) {
            continue;
          }
          size_t c = index_map[i];
          if (!job_add_target(job, guilds.items[g].id, guilds.items[g].name,
                              channels.items[c].id, channels.items[c].name,
                              false)) {
            result = SELECT_ERROR;
          }
        }
      }
    }
    free_items(items, eligible + 1);
    free(index_map);
    discord_channel_list_free(&channels);
  }
  free_items(guild_items, guilds.count);
  discord_guild_list_free(&guilds);
  return result;
}

static SelectResult select_dm_targets(NetConn* conn, const char* token,
                                      Job* job) {
  DiscordChannelList dms;
  spinner_start("Loading DMs");
  DiscordStatus dm_status = discord_get_dm_channels(conn, token, &dms);
  spinner_stop();
  if (dm_status != DISCORD_OK) {
    printf("failed to list DMs, skipping\n");
    return SELECT_OK;
  }
  if (dms.count == 0) {
    printf("no DM channels found\n");
    discord_channel_list_free(&dms);
    return SELECT_OK;
  }
  SelectItem* items = calloc(dms.count, sizeof(SelectItem));
  if (!items) {
    discord_channel_list_free(&dms);
    return SELECT_ERROR;
  }
  for (size_t i = 0; i < dms.count; i++) {
    items[i].label = dup_str(safe_label(dms.items[i].name, dms.items[i].id));
  }
  SelectResult result = SELECT_OK;
  if (interactive_multiselect("Select DM conversation(s) to include (none to "
                              "skip):",
                              items, dms.count) == 0) {
    for (size_t i = 0; i < dms.count && result == SELECT_OK; i++) {
      if (items[i].selected && !job_add_target(job, NULL, NULL, dms.items[i].id,
                                               dms.items[i].name, true)) {
        result = SELECT_ERROR;
      }
    }
  }
  free_items(items, dms.count);
  discord_channel_list_free(&dms);
  return result;
}

static bool set_age_limit(Job* job) {
  char* days_str =
      read_line("Only messages older than how many days? (blank = no limit): ");
  bool ok = true;
  if (days_str && days_str[0] != '\0') {
    long days = strtol(days_str, NULL, 10);
    if (days > 0) {
      char* id = filters_snowflake_ago(days * 86400LL * 1000LL);
      ok = id && job_set_string(&job->max_id, id);
      free(id);
    }
  }
  free(days_str);
  return ok;
}

static Job* try_resume(const char* state_path) {
  if (!file_exists(state_path)) {
    return NULL;
  }
  Job* saved = job_load(state_path);
  if (!saved || saved->finished || saved->kind != JOB_PURGE) {
    job_free(saved);
    fs_remove(state_path);
    return NULL;
  }
  printf("found an unfinished wizard run: ");
  job_print_progress(saved);
  if (ask_yes_no("Resume it?", true)) {
    return saved;
  }
  job_free(saved);
  fs_remove(state_path);
  return NULL;
}

int cmd_wizard(NetConn* conn, int argc, char** argv) {
  cag_option_context context;
  cag_option_init(&context, options, CAG_ARRAY_SIZE(options), argc, argv);
  while (cag_option_fetch(&context)) {
    switch (cag_option_get_identifier(&context)) {
      case 'h':
        printf("Usage: xcord wizard [OPTION]...\n");
        printf(
            "Guided flow: pick guilds and channels, then delete every message "
            "YOU sent there.\n");
        printf("Always scoped to your own messages, never anyone else's.\n");
        printf(
            "Progress is saved continuously; run the wizard again to resume an "
            "interrupted run.\n\n");
        cag_option_print(options, CAG_ARRAY_SIZE(options), stdout);
        return 0;
      case '?':
        cag_option_print_error(&context, stdout);
        return 1;
    }
  }
  char* token = cli_load_token();
  if (!token) {
    return 1;
  }
  char* state_path = get_job_filepath(XCORD_APP_NAME, WIZARD_STATE_NAME);
  char* self_id = NULL;
  char* self_username = NULL;
  Job* job = NULL;
  int exit_code = 1;
  if (!state_path) {
    fprintf(stderr, "could not resolve the job state path\n");
    goto cleanup;
  }
  if (discord_get_current_user(conn, token, &self_id, &self_username) !=
          DISCORD_OK ||
      !self_id) {
    fprintf(stderr, "failed to determine your own user id\n");
    goto cleanup;
  }
  printf(
      "\x1b[35m=== xcord wizard: purge everything you've ever sent, guided "
      "===\x1b[0m\n");
  printf("logged in as %s (%s)\n", self_username ? self_username : "(unknown)",
         self_id);
  printf(
      "this ONLY ever matches messages YOU authored - never anyone else's\n\n");
  job = try_resume(state_path);
  if (!job) {
    job = job_new(JOB_PURGE, state_path);
    if (!job || !job_set_string(&job->authors, self_id)) {
      fprintf(stderr, "out of memory\n");
      goto cleanup;
    }
    SelectResult selected = select_guild_targets(conn, token, job);
    if (selected == SELECT_OK && ask_yes_no("Also include your DMs?", false)) {
      selected = select_dm_targets(conn, token, job);
    }
    if (selected == SELECT_CANCELLED) {
      printf("cancelled\n");
      exit_code = 0;
      goto cleanup;
    }
    if (selected == SELECT_ERROR) {
      fprintf(stderr, "failed while building selection\n");
      goto cleanup;
    }
    if (job->target_count == 0) {
      printf("nothing selected, exiting\n");
      exit_code = 0;
      goto cleanup;
    }
    if (!set_age_limit(job)) {
      fprintf(stderr, "out of memory\n");
      goto cleanup;
    }
    printf("\nchecking %zu target(s)...\n", job->target_count);
    long total = 0;
    if (job_preview(conn, token, job, 0, &total) != JOB_EXIT_OK && total == 0) {
      fprintf(stderr, "could not estimate matches, aborting\n");
      goto cleanup;
    }
    if (total == 0) {
      printf("nothing to delete\n");
      exit_code = 0;
      goto cleanup;
    }
    printf(
        "\x1b[33mthis will permanently delete about %ld message(s). this "
        "cannot be undone.\x1b[0m\n",
        total);
    char* confirmation = read_line(
        "Type DELETE (all caps) to proceed, anything else to cancel: ");
    bool confirmed = confirmation && strcmp(confirmation, "DELETE") == 0;
    free(confirmation);
    if (!confirmed) {
      printf("cancelled, nothing was deleted\n");
      exit_code = 0;
      goto cleanup;
    }
  }
  printf(
      "starting deletion, pace is intentionally slow (tune with "
      "XCORD_RATE_DELAY_MS/XCORD_RATE_JITTER_MS), press Ctrl+C to pause\n");
  exit_code = job_run(conn, token, job);
cleanup:
  job_free(job);
  free(state_path);
  free(self_id);
  free(self_username);
  sodium_memzero(token, strlen(token));
  free(token);
  return exit_code;
}
