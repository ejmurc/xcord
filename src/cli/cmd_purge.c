#include <cargs.h>
#include <sodium.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "discord/discord.h"
#include "job.h"
#include "jobargs.h"
#include "ui.h"

static struct cag_option options[] = {
    {.identifier = 'g',
     .access_letters = "g",
     .access_name = "guild",
     .value_name = "NAME",
     .description = "Target guild (name or id)"},
    {.identifier = 'c',
     .access_letters = "c",
     .access_name = "channel",
     .value_name = "NAME",
     .description = "Target channel within --guild"},
    {.identifier = 'd',
     .access_letters = "d",
     .access_name = "dm",
     .value_name = "NAME",
     .description = "Target DM/group DM (name or id)"},
    {.identifier = 'C',
     .access_letters = NULL,
     .access_name = "content",
     .value_name = "TEXT",
     .description = "Only messages containing this text"},
    {.identifier = 'a',
     .access_letters = NULL,
     .access_name = "author",
     .value_name = "ID[,ID...]",
     .description = "Only messages from these numeric user id(s)"},
    {.identifier = 'm',
     .access_letters = NULL,
     .access_name = "me",
     .description = "Only messages from you (shortcut for --author=<your id>)"},
    {.identifier = 'A',
     .access_letters = NULL,
     .access_name = "all-authors",
     .description = "Include other people's messages (default: only yours; "
                    "deleting theirs needs Manage Messages in a server)"},
    {.identifier = 'H',
     .access_letters = NULL,
     .access_name = "has",
     .value_name = "TYPE[,TYPE...]",
     .description = "image|video|file|link|embed|sound|sticker|poll|snapshot, "
                    "prefix with - to negate"},
    {.identifier = 'o',
     .access_letters = NULL,
     .access_name = "older-than",
     .value_name = "DURATION",
     .description = "e.g. 30d, 12h, 90m (fixed when the job is created)"},
    {.identifier = 'n',
     .access_letters = NULL,
     .access_name = "newer-than",
     .value_name = "DURATION",
     .description = "e.g. 7d, 24h (fixed when the job is created)"},
    {.identifier = 'l',
     .access_letters = NULL,
     .access_name = "limit",
     .value_name = "N",
     .description = "Max messages to process (default 25, 0 = unlimited)"},
    {.identifier = 'y',
     .access_letters = "y",
     .access_name = "confirm",
     .description = "Actually delete (default: preview only)"},
    {.identifier = 'N',
     .access_letters = NULL,
     .access_name = "newest-first",
     .description = "Process newest matches first instead of oldest first"},
    {.identifier = 'S',
     .access_letters = NULL,
     .access_name = "state",
     .value_name = "PATH",
     .description = "Job state file used to resume (default: derived from "
                    "the arguments)"},
    {.identifier = 'R',
     .access_letters = NULL,
     .access_name = "restart",
     .description = "Discard saved progress for this job and start over"},
    {.identifier = 'h',
     .access_letters = "h",
     .access_name = "help",
     .description = "Show this help"},
};

int cmd_purge(NetConn* conn, int argc, char** argv) {
  JobArgs args;
  memset(&args, 0, sizeof(args));
  args.limit = 25;
  bool confirm = false;
  bool all_authors = false;
  cag_option_context context;
  cag_option_init(&context, options, CAG_ARRAY_SIZE(options), argc, argv);
  while (cag_option_fetch(&context)) {
    switch (cag_option_get_identifier(&context)) {
      case 'g':
        args.guild = cag_option_get_value(&context);
        break;
      case 'c':
        args.channel = cag_option_get_value(&context);
        break;
      case 'd':
        args.dm = cag_option_get_value(&context);
        break;
      case 'C':
        args.content = cag_option_get_value(&context);
        break;
      case 'a':
        args.author = cag_option_get_value(&context);
        break;
      case 'm':
        args.me = true;
        break;
      case 'A':
        all_authors = true;
        break;
      case 'H':
        args.has = cag_option_get_value(&context);
        break;
      case 'o':
        args.older_than = cag_option_get_value(&context);
        break;
      case 'n':
        args.newer_than = cag_option_get_value(&context);
        break;
      case 'l':
        if (!jobargs_parse_limit(cag_option_get_value(&context), &args.limit)) {
          return 1;
        }
        break;
      case 'y':
        confirm = true;
        break;
      case 'N':
        args.newest_first = true;
        break;
      case 'S':
        args.state_path = cag_option_get_value(&context);
        break;
      case 'R':
        args.restart = true;
        break;
      case 'h':
        printf("Usage: xcord purge [OPTION]...\n");
        printf(
            "Search and delete messages matching filters. Without --confirm, "
            "only previews.\n");
        printf(
            "Only your own messages are matched by default. Use --all-authors "
            "to include other people's, or --author to pick specific users.\n");
        printf(
            "Progress is saved after every message. If the run stops for any "
            "reason, re-run the same command to resume where it left off.\n");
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
  if (!jobargs_reject_extra("purge", argc, argv,
                            cag_option_get_index(&context))) {
    return 1;
  }
  if (all_authors && (args.me || args.author)) {
    ui_error("--all-authors cannot be combined with --me or --author");
    return 1;
  }
  bool own_by_default = !all_authors && !args.me && !args.author;
  if (own_by_default) {
    args.me = true;
  }
  char* token = cli_load_token();
  if (!token) {
    return 1;
  }
  Job* job = jobargs_prepare(conn, token, JOB_PURGE, &args);
  if (!job) {
    sodium_memzero(token, strlen(token));
    free(token);
    return 1;
  }
  if (own_by_default) {
    ui_hint(
        "matching your own messages only; pass --all-authors to include "
        "other people's");
  }
  int exit_code;
  if (!confirm) {
    exit_code = job_preview(conn, token, job, 5, NULL);
    ui_status(UI_TONE_WARN,
              "dry run, re-run with --confirm to delete these messages");
  } else {
    exit_code = job_run(conn, token, job);
  }
  job_free(job);
  sodium_memzero(token, strlen(token));
  free(token);
  return exit_code;
}
