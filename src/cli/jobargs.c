#include "jobargs.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/fsutil.h"
#include "common/strutil.h"
#include "discord/discord.h"
#include "filters.h"
#include "scope.h"
#include "ui.h"

static const char* or_empty(const char* s) { return s ? s : ""; }

static char* build_key(JobKind kind, const JobArgs* a) {
  int needed =
      snprintf(NULL, 0, "%d|%s|%s|%s|%s|%s|%s|%s|%s|%d|%ld|%d", (int)kind,
               or_empty(a->guild), or_empty(a->channel), or_empty(a->dm),
               or_empty(a->content), or_empty(a->author), or_empty(a->has),
               or_empty(a->older_than), or_empty(a->newer_than), a->me ? 1 : 0,
               a->limit, a->newest_first ? 1 : 0);
  if (needed < 0) {
    return NULL;
  }
  char* key = malloc((size_t)needed + 1);
  if (!key) {
    return NULL;
  }
  snprintf(key, (size_t)needed + 1, "%d|%s|%s|%s|%s|%s|%s|%s|%s|%d|%ld|%d",
           (int)kind, or_empty(a->guild), or_empty(a->channel), or_empty(a->dm),
           or_empty(a->content), or_empty(a->author), or_empty(a->has),
           or_empty(a->older_than), or_empty(a->newer_than), a->me ? 1 : 0,
           a->limit, a->newest_first ? 1 : 0);
  return key;
}

static char* default_out_path(void) {
  time_t now = time(NULL);
  struct tm tm_buf;
#if defined(_WIN32)
  gmtime_s(&tm_buf, &now);
#else
  gmtime_r(&now, &tm_buf);
#endif
  char stamp[32];
  strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm_buf);
  size_t len = strlen(stamp) + 32;
  char* out = malloc(len);
  if (out) {
    snprintf(out, len, "xcord-archive-%s.jsonl", stamp);
  }
  return out;
}

static bool apply_filters(Job* job, NetConn* conn, const char* token,
                          const JobArgs* a) {
  if (a->author && a->me) {
    ui_error("--author and --me cannot be used together");
    return false;
  }
  if (a->author) {
    if (!filters_validate_authors(a->author)) {
      return false;
    }
    if (!job_set_string(&job->authors, a->author)) {
      return false;
    }
  }
  if (a->me) {
    char* self_id = NULL;
    char* self_username = NULL;
    DiscordStatus status =
        discord_get_current_user(conn, token, &self_id, &self_username);
    free(self_username);
    if (status != DISCORD_OK || !self_id) {
      ui_error("failed to determine your own user id for --me");
      free(self_id);
      return false;
    }
    bool ok = job_set_string(&job->authors, self_id);
    free(self_id);
    if (!ok) {
      return false;
    }
  }
  if (a->has) {
    if (!filters_validate_has(a->has) || !job_set_string(&job->has, a->has)) {
      return false;
    }
  }
  if (a->older_than) {
    long long ms;
    if (!filters_parse_duration_ms(a->older_than, &ms)) {
      ui_error("invalid duration for --older-than: %s (try 30d, 12h, 90m)",
               a->older_than);
      return false;
    }
    char* id = filters_snowflake_ago(ms);
    bool ok = id && job_set_string(&job->max_id, id);
    free(id);
    if (!ok) {
      return false;
    }
  }
  if (a->newer_than) {
    long long ms;
    if (!filters_parse_duration_ms(a->newer_than, &ms)) {
      ui_error("invalid duration for --newer-than: %s (try 7d, 24h)",
               a->newer_than);
      return false;
    }
    char* id = filters_snowflake_ago(ms);
    bool ok = id && job_set_string(&job->min_id, id);
    free(id);
    if (!ok) {
      return false;
    }
  }
  return job_set_string(&job->content, a->content);
}

bool jobargs_parse_limit(const char* value, long* out) {
  if (!value || !*value) {
    ui_error("--limit needs a number (0 for unlimited)");
    return false;
  }
  char* end = NULL;
  errno = 0;
  long parsed = strtol(value, &end, 10);
  if (end == value || *end != '\0' || errno == ERANGE || parsed < 0) {
    ui_error("invalid --limit: %s (expected a whole number, 0 for unlimited)",
             value);
    return false;
  }
  *out = parsed;
  return true;
}

bool jobargs_reject_extra(const char* command, int argc, char** argv,
                          int first_extra) {
  if (first_extra >= argc) {
    return true;
  }
  ui_error("unexpected argument: %s", argv[first_extra]);
  ui_hint(
      "quote values that contain spaces, e.g. --guild \"My Server\"; see "
      "`xcord %s --help`",
      command);
  return false;
}

Job* jobargs_prepare(NetConn* conn, const char* token, JobKind kind,
                     const JobArgs* args) {
  char* path = NULL;
  if (args->state_path) {
    path = dup_str(args->state_path);
  } else {
    char* key = build_key(kind, args);
    path = key ? job_default_path(kind, key) : NULL;
    free(key);
  }
  if (!path) {
    ui_error("could not resolve the job state path");
    return NULL;
  }
  if (args->restart && file_exists(path)) {
    fs_remove(path);
  }
  if (file_exists(path)) {
    Job* existing = job_load(path);
    if (existing && !existing->finished) {
      job_print_progress(existing, "resuming saved run");
      ui_hint("use --restart to discard it and start over");
      free(path);
      return existing;
    }
    job_free(existing);
    fs_remove(path);
  }
  ScopeStatus scope_status;
  ResolvedScope scope;
  scope_status =
      scope_resolve(conn, token, args->guild, args->channel, args->dm, &scope);
  if (scope_status != SCOPE_OK) {
    free(path);
    return NULL;
  }
  Job* job = job_new(kind, path);
  free(path);
  bool ok = job && apply_filters(job, conn, token, args) &&
            job_add_target(job, scope.guild_id, scope.guild_name,
                           scope.channel_id, scope.channel_name, scope.is_dm);
  scope_free(&scope);
  if (!ok) {
    job_free(job);
    return NULL;
  }
  job->limit = args->limit;
  job->newest_first = args->newest_first;
  if (kind == JOB_ARCHIVE) {
    char* generated = args->out_path ? NULL : default_out_path();
    const char* out = args->out_path ? args->out_path : generated;
    if (!out) {
      ui_error("failed to generate a default output path");
      job_free(job);
      return NULL;
    }
    if (!args->force && file_exists(out)) {
      ui_error("%s already exists, pass --force to overwrite", out);
      free(generated);
      job_free(job);
      return NULL;
    }
    ok = job_set_string(&job->out_path, out);
    free(generated);
    if (!ok) {
      job_free(job);
      return NULL;
    }
  }
  return job;
}
