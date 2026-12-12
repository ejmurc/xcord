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
#include "ui.h"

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
    ui_error("failed to list guilds");
    return SELECT_ERROR;
  }
  if (guilds.count == 0) {
    ui_status(UI_TONE_DIM, "you are not in any guilds");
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
      ui_status(UI_TONE_WARN,
                "could not list channels in %s, using the whole server",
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
    ui_status(UI_TONE_WARN, "could not list DMs, skipping them");
    return SELECT_OK;
  }
  if (dms.count == 0) {
    ui_status(UI_TONE_DIM, "no DM channels found");
    discord_channel_list_free(&dms);
    return SELECT_OK;
  }
  SelectItem* items = calloc(dms.count, sizeof(SelectItem));
  if (!items) {
    discord_channel_list_free(&dms);
    return SELECT_ERROR;
  }
  for (size_t i = 0; i < dms.count; i++) {
    const char* name = safe_label(dms.items[i].name, dms.items[i].id);
    if (dms.items[i].id) {
      items[i].label = dup_str(name);
      continue;
    }
    char label[256];
    snprintf(label, sizeof(label), "%s (closed)", name);
    items[i].label = dup_str(label);
  }
  SelectResult result = SELECT_OK;
  if (interactive_multiselect("Select DM conversation(s) to include (none to "
                              "skip):",
                              items, dms.count) == 0) {
    for (size_t i = 0; i < dms.count && result == SELECT_OK; i++) {
      if (!items[i].selected) {
        continue;
      }
      char* opened = NULL;
      const char* channel_id = dms.items[i].id;
      if (!channel_id) {
        spinner_start("Opening DM");
        DiscordStatus open_status =
            discord_open_dm(conn, token, dms.items[i].recipient_id, &opened);
        spinner_stop();
        if (open_status == DISCORD_ERR_INTERRUPTED) {
          result = SELECT_CANCELLED;
          break;
        }
        if (open_status != DISCORD_OK) {
          ui_status(UI_TONE_WARN, "could not open DM with %s, skipping it",
                    safe_label(dms.items[i].name, dms.items[i].recipient_id));
          continue;
        }
        channel_id = opened;
      }
      if (!job_add_target(job, NULL, NULL, channel_id, dms.items[i].name,
                          true)) {
        result = SELECT_ERROR;
      }
      free(opened);
    }
  }
  free_items(items, dms.count);
  discord_channel_list_free(&dms);
  return result;
}

static bool is_blank(const char* s) {
  while (*s == ' ' || *s == '\t') {
    s++;
  }
  return *s == '\0';
}

// Asks how old a message must be to be deleted, until the answer is either
// blank (no limit) or something the duration parser understands. A bare
// number means days.
static bool set_age_limit(Job* job) {
  for (;;) {
    char* answer = read_line(
        "Only messages older than how long? e.g. 90, 30d, 6 months, 1 year "
        "(blank = no limit): ");
    if (!answer || is_blank(answer)) {
      free(answer);
      return true;
    }
    long long age_ms;
    bool valid = filters_parse_age_ms(answer, &age_ms);
    if (!valid) {
      ui_error(
          "could not read \"%s\" as a length of time (try 90, 30d, "
          "6 months or 1 year)",
          answer);
    }
    free(answer);
    if (!valid) {
      continue;
    }
    if (age_ms == 0) {
      return true;
    }
    char* id = filters_snowflake_ago(age_ms);
    bool ok = id && job_set_string(&job->max_id, id);
    free(id);
    return ok;
  }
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
  job_print_progress(saved, "unfinished run found");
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
            "interrupted run.\n");
        printf(
            "Pacing is intentionally slow; tune it with XCORD_RATE_DELAY_MS "
            "and XCORD_RATE_JITTER_MS. Press Ctrl+C to pause.\n\n");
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
  char* state_path = get_job_filepath(XCORD_APP_NAME, WIZARD_STATE_NAME);
  char* self_id = NULL;
  char* self_username = NULL;
  Job* job = NULL;
  int exit_code = 1;
  if (!state_path) {
    ui_error("could not resolve the job state path");
    goto cleanup;
  }
  if (discord_get_current_user(conn, token, &self_id, &self_username) !=
          DISCORD_OK ||
      !self_id) {
    ui_error("failed to determine your own user id");
    goto cleanup;
  }
  ui_status(UI_TONE_OK, "signed in as %s",
            self_username ? self_username : self_id);
  job = try_resume(state_path);
  if (!job) {
    job = job_new(JOB_PURGE, state_path);
    if (!job || !job_set_string(&job->authors, self_id)) {
      ui_error("out of memory");
      goto cleanup;
    }
    SelectResult selected = select_guild_targets(conn, token, job);
    if (selected == SELECT_OK && ask_yes_no("Also include your DMs?", false)) {
      selected = select_dm_targets(conn, token, job);
    }
    if (selected == SELECT_CANCELLED) {
      ui_status(UI_TONE_DIM, "cancelled, nothing was changed");
      exit_code = 0;
      goto cleanup;
    }
    if (selected == SELECT_ERROR) {
      ui_error("failed while building selection");
      goto cleanup;
    }
    if (job->target_count == 0) {
      ui_status(UI_TONE_DIM, "nothing selected");
      exit_code = 0;
      goto cleanup;
    }
    if (!set_age_limit(job)) {
      ui_error("out of memory");
      goto cleanup;
    }
    ui_status(UI_TONE_INFO, "scanning %zu target%s", job->target_count,
              job->target_count == 1 ? "" : "s");
    long total = 0;
    if (job_preview(conn, token, job, 0, &total) != JOB_EXIT_OK && total == 0) {
      ui_error("could not estimate matches, aborting");
      goto cleanup;
    }
    if (total == 0) {
      ui_status(UI_TONE_DIM, "nothing to delete");
      exit_code = 0;
      goto cleanup;
    }
    char total_text[32];
    ui_format_count(total, total_text, sizeof(total_text));
    char cutoff[16];
    if (job->max_id &&
        filters_snowflake_date(job->max_id, cutoff, sizeof(cutoff))) {
      ui_status(UI_TONE_WARN,
                "about %s messages sent before %s will be permanently "
                "deleted, this cannot be undone",
                total_text, cutoff);
    } else {
      ui_status(UI_TONE_WARN,
                "about %s messages, from any date, will be permanently "
                "deleted, this cannot be undone",
                total_text);
    }
    char* confirmation = read_line("Type DELETE to confirm: ");
    bool confirmed = confirmation && strcmp(confirmation, "DELETE") == 0;
    free(confirmation);
    if (!confirmed) {
      ui_status(UI_TONE_DIM, "cancelled, nothing was deleted");
      exit_code = 0;
      goto cleanup;
    }
  }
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
