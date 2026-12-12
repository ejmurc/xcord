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
     .description = "Max messages to archive (default 25, 0 = unlimited)"},
    {.identifier = 'O',
     .access_letters = NULL,
     .access_name = "out",
     .value_name = "PATH",
     .description = "Output file (default: xcord-archive-<timestamp>.jsonl)"},
    {.identifier = 'f',
     .access_letters = "f",
     .access_name = "force",
     .description = "Overwrite the output file if it already exists"},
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

int cmd_archive(NetConn* conn, int argc, char** argv) {
  JobArgs args;
  memset(&args, 0, sizeof(args));
  args.limit = 25;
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
      case 'O':
        args.out_path = cag_option_get_value(&context);
        break;
      case 'f':
        args.force = true;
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
        printf("Usage: xcord archive [OPTION]...\n");
        printf(
            "Search and save matching messages as JSON lines, one full "
            "message object per line. Never deletes anything.\n");
        printf(
            "Matches messages from anyone by default; use --me or --author to "
            "narrow by sender.\n");
        printf(
            "Progress is saved after every message. If the run stops for any "
            "reason, re-run the same command to resume where it left off.\n\n");
        cag_option_print(options, CAG_ARRAY_SIZE(options), stdout);
        return 0;
      case '?':
        cag_option_print_error(&context, stderr);
        return 1;
    }
  }
  if (!jobargs_reject_extra("archive", argc, argv,
                            cag_option_get_index(&context))) {
    return 1;
  }
  char* token = cli_load_token();
  if (!token) {
    return 1;
  }
  Job* job = jobargs_prepare(conn, token, JOB_ARCHIVE, &args);
  if (!job) {
    sodium_memzero(token, strlen(token));
    free(token);
    return 1;
  }
  int exit_code = job_run(conn, token, job);
  job_free(job);
  sodium_memzero(token, strlen(token));
  free(token);
  return exit_code;
}
