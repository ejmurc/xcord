#include "jobargs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/fsutil.h"
#include "common/strutil.h"
#include "discord/discord.h"
#include "filters.h"
#include "scope.h"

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
    fprintf(stderr, "--author and --me cannot be used together\n");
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
      fprintf(stderr, "failed to determine your own user id for --me\n");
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
      fprintf(stderr,
              "invalid duration for --older-than: %s (try 30d, 12h, 90m)\n",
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
      fprintf(stderr, "invalid duration for --newer-than: %s (try 7d, 24h)\n",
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
    fprintf(stderr, "could not resolve the job state path\n");
    return NULL;
  }
  if (args->restart && file_exists(path)) {
    fs_remove(path);
  }
  if (file_exists(path)) {
    Job* existing = job_load(path);
    if (existing && !existing->finished) {
      printf("resuming saved job %s\n", path);
      job_print_progress(existing);
      printf("pass --restart to discard it and start over\n");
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
      fprintf(stderr, "failed to generate a default output path\n");
      job_free(job);
      return NULL;
    }
    if (!args->force && file_exists(out)) {
      fprintf(stderr, "%s already exists, pass --force to overwrite\n", out);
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
