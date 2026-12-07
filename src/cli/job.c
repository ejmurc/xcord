#include "job.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <yyjson.h>

#include "common/fsutil.h"
#include "common/interrupt.h"
#include "common/log.h"
#include "common/rawterm.h"
#include "common/strutil.h"
#include "common/timeutil.h"
#include "credentials/credentials.h"
#include "discord/discord.h"
#include "filters.h"
#include "progress.h"
#include "ui.h"

#define XCORD_APP_NAME "xcord"
#define STATE_VERSION 1
#define MAX_INDEX_WAITS 240
#define MAX_RATE_RETRIES 200
#define MAX_TRANSIENT_RETRIES 8
#define MAX_CONSECUTIVE_FAILURES 10
#define DEFAULT_INDEX_WAIT_MS 5000
#define MAX_BACKOFF_MS 60000
#define EMPTY_PAGE_RECHECKS 2
#define PREVIEW_COLS 60

typedef enum {
  OUTCOME_DONE,
  OUTCOME_SKIPPED,
  OUTCOME_LOCKED,
  OUTCOME_FAILED,
  OUTCOME_FATAL,
  OUTCOME_INTERRUPTED,
} Outcome;

typedef enum {
  TARGET_FINISHED,
  TARGET_LIMIT,
  TARGET_ERROR,
  TARGET_FATAL,
  TARGET_INTERRUPTED,
} TargetResult;

typedef struct {
  char** items;
  size_t count;
} IdSet;

typedef struct {
  NetConn* conn;
  const char* token;
  Job* job;
  FILE* out;
  Progress progress;
  long target_done;
  long target_expected;
  int consecutive_failures;
  IdSet locked_threads;
  IdSet locked_parents;
  char fatal_message[256];
} Runner;

bool job_set_string(char** field, const char* value) {
  char* copy = value ? dup_str(value) : NULL;
  if (value && !copy) {
    return false;
  }
  free(*field);
  *field = copy;
  return true;
}

static void target_clear(JobTarget* t) {
  free(t->guild_id);
  free(t->guild_name);
  free(t->channel_id);
  free(t->channel_name);
  free(t->cursor);
  free(t->error);
  memset(t, 0, sizeof(*t));
}

Job* job_new(JobKind kind, const char* path) {
  Job* job = calloc(1, sizeof(*job));
  if (!job) {
    return NULL;
  }
  job->kind = kind;
  if (!job_set_string(&job->path, path)) {
    free(job);
    return NULL;
  }
  return job;
}

void job_free(Job* job) {
  if (!job) {
    return;
  }
  for (size_t i = 0; i < job->target_count; i++) {
    target_clear(&job->targets[i]);
  }
  free(job->targets);
  free(job->path);
  free(job->content);
  free(job->authors);
  free(job->has);
  free(job->max_id);
  free(job->min_id);
  free(job->out_path);
  free(job);
}

bool job_add_target(Job* job, const char* guild_id, const char* guild_name,
                    const char* channel_id, const char* channel_name,
                    bool is_dm) {
  JobTarget* grown =
      realloc(job->targets, (job->target_count + 1) * sizeof(JobTarget));
  if (!grown) {
    return false;
  }
  job->targets = grown;
  JobTarget* t = &job->targets[job->target_count];
  memset(t, 0, sizeof(*t));
  t->is_dm = is_dm;
  if (!job_set_string(&t->guild_id, guild_id) ||
      !job_set_string(&t->guild_name, guild_name) ||
      !job_set_string(&t->channel_id, channel_id) ||
      !job_set_string(&t->channel_name, channel_name)) {
    target_clear(t);
    return false;
  }
  job->target_count++;
  return true;
}

static void add_opt_str(yyjson_mut_doc* doc, yyjson_mut_val* obj,
                        const char* key, const char* value) {
  if (value) {
    yyjson_mut_obj_add_str(doc, obj, key, value);
  }
}

bool job_save(const Job* job) {
  yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
  if (!doc) {
    return false;
  }
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_int(doc, root, "version", STATE_VERSION);
  yyjson_mut_obj_add_str(doc, root, "kind",
                         job->kind == JOB_PURGE ? "purge" : "archive");
  yyjson_mut_val* filters = yyjson_mut_obj_add_obj(doc, root, "filters");
  add_opt_str(doc, filters, "content", job->content);
  add_opt_str(doc, filters, "authors", job->authors);
  add_opt_str(doc, filters, "has", job->has);
  add_opt_str(doc, filters, "max_id", job->max_id);
  add_opt_str(doc, filters, "min_id", job->min_id);
  yyjson_mut_obj_add_bool(doc, filters, "newest_first", job->newest_first);
  yyjson_mut_obj_add_int(doc, root, "limit", job->limit);
  yyjson_mut_obj_add_int(doc, root, "processed", job->processed);
  add_opt_str(doc, root, "out_path", job->out_path);
  yyjson_mut_obj_add_int(doc, root, "out_bytes", job->out_bytes);
  yyjson_mut_obj_add_bool(doc, root, "finished", job->finished);
  yyjson_mut_val* targets = yyjson_mut_obj_add_arr(doc, root, "targets");
  for (size_t i = 0; i < job->target_count; i++) {
    const JobTarget* t = &job->targets[i];
    yyjson_mut_val* obj = yyjson_mut_arr_add_obj(doc, targets);
    add_opt_str(doc, obj, "guild_id", t->guild_id);
    add_opt_str(doc, obj, "guild_name", t->guild_name);
    add_opt_str(doc, obj, "channel_id", t->channel_id);
    add_opt_str(doc, obj, "channel_name", t->channel_name);
    yyjson_mut_obj_add_bool(doc, obj, "is_dm", t->is_dm);
    add_opt_str(doc, obj, "cursor", t->cursor);
    add_opt_str(doc, obj, "error", t->error);
    yyjson_mut_obj_add_bool(doc, obj, "done", t->done);
    yyjson_mut_obj_add_int(doc, obj, "processed", t->processed);
    yyjson_mut_obj_add_int(doc, obj, "deleted", t->deleted);
    yyjson_mut_obj_add_int(doc, obj, "archived", t->archived);
    yyjson_mut_obj_add_int(doc, obj, "skipped", t->skipped);
    yyjson_mut_obj_add_int(doc, obj, "failed", t->failed);
  }
  size_t len = 0;
  char* json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, &len);
  yyjson_mut_doc_free(doc);
  if (!json) {
    return false;
  }
  int rc = fs_write_atomic(job->path, json, len);
  free(json);
  return rc == 0;
}

static long get_long(yyjson_val* obj, const char* key) {
  return (long)yyjson_get_sint(yyjson_obj_get(obj, key));
}

static bool get_string(char** dst, yyjson_val* obj, const char* key) {
  const char* value = yyjson_get_str(yyjson_obj_get(obj, key));
  return job_set_string(dst, value);
}

Job* job_load(const char* path) {
  yyjson_doc* doc = yyjson_read_file(path, 0, NULL, NULL);
  if (!doc) {
    return NULL;
  }
  yyjson_val* root = yyjson_doc_get_root(doc);
  Job* job = NULL;
  if (!yyjson_is_obj(root) ||
      yyjson_get_sint(yyjson_obj_get(root, "version")) != STATE_VERSION) {
    yyjson_doc_free(doc);
    return NULL;
  }
  const char* kind = yyjson_get_str(yyjson_obj_get(root, "kind"));
  if (!kind) {
    yyjson_doc_free(doc);
    return NULL;
  }
  job = job_new(strcmp(kind, "archive") == 0 ? JOB_ARCHIVE : JOB_PURGE, path);
  if (!job) {
    yyjson_doc_free(doc);
    return NULL;
  }
  yyjson_val* filters = yyjson_obj_get(root, "filters");
  bool ok = get_string(&job->content, filters, "content") &&
            get_string(&job->authors, filters, "authors") &&
            get_string(&job->has, filters, "has") &&
            get_string(&job->max_id, filters, "max_id") &&
            get_string(&job->min_id, filters, "min_id") &&
            get_string(&job->out_path, root, "out_path");
  job->newest_first = yyjson_get_bool(yyjson_obj_get(filters, "newest_first"));
  job->limit = get_long(root, "limit");
  job->processed = get_long(root, "processed");
  job->out_bytes = yyjson_get_sint(yyjson_obj_get(root, "out_bytes"));
  job->finished = yyjson_get_bool(yyjson_obj_get(root, "finished"));
  size_t idx, max;
  yyjson_val* item;
  yyjson_arr_foreach(yyjson_obj_get(root, "targets"), idx, max, item) {
    if (!ok) {
      break;
    }
    ok = job_add_target(job, yyjson_get_str(yyjson_obj_get(item, "guild_id")),
                        yyjson_get_str(yyjson_obj_get(item, "guild_name")),
                        yyjson_get_str(yyjson_obj_get(item, "channel_id")),
                        yyjson_get_str(yyjson_obj_get(item, "channel_name")),
                        yyjson_get_bool(yyjson_obj_get(item, "is_dm")));
    if (!ok) {
      break;
    }
    JobTarget* t = &job->targets[job->target_count - 1];
    ok = get_string(&t->cursor, item, "cursor") &&
         get_string(&t->error, item, "error");
    t->done = yyjson_get_bool(yyjson_obj_get(item, "done"));
    t->processed = get_long(item, "processed");
    t->deleted = get_long(item, "deleted");
    t->archived = get_long(item, "archived");
    t->skipped = get_long(item, "skipped");
    t->failed = get_long(item, "failed");
  }
  yyjson_doc_free(doc);
  if (!ok || job->target_count == 0) {
    job_free(job);
    return NULL;
  }
  return job;
}

char* job_default_path(JobKind kind, const char* key) {
  uint64_t hash = 1469598103934665603ULL;
  for (const char* p = key; *p; p++) {
    hash ^= (unsigned char)*p;
    hash *= 1099511628211ULL;
  }
  char name[64];
  snprintf(name, sizeof(name), "%s-%016llx.json",
           kind == JOB_PURGE ? "purge" : "archive", (unsigned long long)hash);
  return get_job_filepath(XCORD_APP_NAME, name);
}

bool job_remaining(const Job* job, size_t* remaining, size_t* total) {
  size_t left = 0;
  for (size_t i = 0; i < job->target_count; i++) {
    if (!job->targets[i].done) {
      left++;
    }
  }
  if (remaining) {
    *remaining = left;
  }
  if (total) {
    *total = job->target_count;
  }
  return left > 0 && !job->finished;
}

static void totals(const Job* job, long* deleted, long* archived, long* skipped,
                   long* failed) {
  *deleted = *archived = *skipped = *failed = 0;
  for (size_t i = 0; i < job->target_count; i++) {
    *deleted += job->targets[i].deleted;
    *archived += job->targets[i].archived;
    *skipped += job->targets[i].skipped;
    *failed += job->targets[i].failed;
  }
}

void job_print_progress(const Job* job, const char* verb) {
  long deleted, archived, skipped, failed;
  totals(job, &deleted, &archived, &skipped, &failed);
  size_t remaining, total;
  job_remaining(job, &remaining, &total);
  char handled[32];
  char skipped_text[32];
  char failed_text[32];
  ui_format_count(job->kind == JOB_PURGE ? deleted : archived, handled,
                  sizeof(handled));
  ui_format_count(skipped, skipped_text, sizeof(skipped_text));
  ui_format_count(failed, failed_text, sizeof(failed_text));
  if (job->kind == JOB_PURGE) {
    ui_status(
        UI_TONE_INFO,
        "%s: %zu of %zu target%s left (%s deleted, %s skipped, %s failed)",
        verb, remaining, total, total == 1 ? "" : "s", handled, skipped_text,
        failed_text);
  } else {
    ui_status(UI_TONE_INFO,
              "%s: %zu of %zu target%s left (%s archived, %s skipped)", verb,
              remaining, total, total == 1 ? "" : "s", handled, skipped_text);
  }
}

static const char* target_label(const JobTarget* t) {
  if (t->channel_name) {
    return t->channel_name;
  }
  if (t->channel_id) {
    return t->channel_id;
  }
  if (t->guild_name) {
    return t->guild_name;
  }
  return t->guild_id ? t->guild_id : "(unknown)";
}

static void log_line(Runner* r, LogLevel level, const char* fmt, ...) {
  char message[PROGRESS_LINE_CAP];
  va_list args;
  va_start(args, fmt);
  vsnprintf(message, sizeof(message), fmt, args);
  va_end(args);
  progress_log(&r->progress, level, "%s", message);
}

static void log_item(Runner* r, LogLevel level, const char* meta,
                     const char* fmt, ...) {
  char message[PROGRESS_LINE_CAP];
  va_list args;
  va_start(args, fmt);
  vsnprintf(message, sizeof(message), fmt, args);
  va_end(args);
  progress_log_item(&r->progress, level, meta, "%s", message);
}

static void message_date(const DiscordMessage* m, char* buf, size_t cap) {
  const char* ts = m->timestamp;
  bool valid = ts && strlen(ts) >= 10 && ts[4] == '-' && ts[7] == '-';
  if (!valid || cap < 11) {
    snprintf(buf, cap, "%s", "");
    return;
  }
  memcpy(buf, ts, 10);
  buf[10] = '\0';
}

static void progress_sink(LogLevel level, const char* message, void* context) {
  progress_log((Progress*)context, level, "%s", message);
}

static void backoff(int attempt) {
  long ms = 2000L << (attempt < 5 ? attempt : 5);
  sleep_ms(ms > MAX_BACKOFF_MS ? MAX_BACKOFF_MS : ms);
}

static DiscordStatus fetch_page(Runner* r, const JobTarget* t,
                                DiscordMessageList* out) {
  const Job* job = r->job;
  const char* max_id = job->max_id;
  const char* min_id = job->min_id;
  if (t->cursor) {
    if (job->newest_first) {
      max_id = t->cursor;
    } else {
      min_id = t->cursor;
    }
  }
  BuiltFilters filters;
  if (!filters_build(job->content, job->authors, job->has, max_id, min_id, 0,
                     job->newest_first, &filters)) {
    return DISCORD_ERR_JSON;
  }
  DiscordStatus status = DISCORD_ERR_TRANSPORT;
  int transient = 0;
  int indexing = 0;
  int limited = 0;
  for (;;) {
    int retry_ms = 0;
    DiscordSearchParams params = filters.params;
    if (t->is_dm) {
      status = discord_search_channel_messages(r->conn, r->token, t->channel_id,
                                               &params, out, &retry_ms);
    } else {
      params.channel_id = t->channel_id;
      status = discord_search_guild_messages(r->conn, r->token, t->guild_id,
                                             &params, out, &retry_ms);
    }
    if (status == DISCORD_OK) {
      break;
    }
    if (status == DISCORD_ERR_NOT_INDEXED) {
      if (++indexing > MAX_INDEX_WAITS) {
        break;
      }
      long wait = retry_ms > 0 ? retry_ms : DEFAULT_INDEX_WAIT_MS;
      if (indexing == 1 || indexing % 6 == 0) {
        log_line(r, LOG_WARN, "waiting for discord to index %s (%ld s)",
                 target_label(t), wait / 1000);
      }
      sleep_ms(wait);
      continue;
    }
    if (status == DISCORD_ERR_RATE_LIMITED) {
      if (++limited > MAX_RATE_RETRIES) {
        break;
      }
      continue;
    }
    if (status == DISCORD_ERR_SERVER || status == DISCORD_ERR_TRANSPORT) {
      if (++transient > MAX_TRANSIENT_RETRIES) {
        break;
      }
      log_line(r, LOG_WARN, "search failed (%s), retrying",
               discord_last_error_message() ? discord_last_error_message()
                                            : "transient error");
      backoff(transient);
      continue;
    }
    break;
  }
  filters_free(&filters);
  return status;
}

static int compare_asc(const void* a, const void* b) {
  return snowflake_compare(((const DiscordMessage*)a)->id,
                           ((const DiscordMessage*)b)->id);
}

static int compare_desc(const void* a, const void* b) {
  return compare_asc(b, a);
}

static void advance_cursor(const Job* job, JobTarget* t, const char* id) {
  if (t->cursor) {
    int cmp = snowflake_compare(id, t->cursor);
    if (job->newest_first ? cmp >= 0 : cmp <= 0) {
      return;
    }
  }
  job_set_string(&t->cursor, id);
}

static bool author_allowed(const Job* job, const DiscordMessage* m) {
  if (!job->authors || !*job->authors) {
    return true;
  }
  return m->author_id && csv_contains(job->authors, m->author_id);
}

static bool id_set_has(const IdSet* set, const char* id) {
  for (size_t i = 0; id && i < set->count; i++) {
    if (strcmp(set->items[i], id) == 0) {
      return true;
    }
  }
  return false;
}

static void id_set_add(IdSet* set, const char* id) {
  if (!id || id_set_has(set, id)) {
    return;
  }
  char** grown = realloc(set->items, (set->count + 1) * sizeof(*set->items));
  if (!grown) {
    return;
  }
  set->items = grown;
  char* copy = dup_str(id);
  if (copy) {
    set->items[set->count++] = copy;
  }
}

static void id_set_free(IdSet* set) {
  for (size_t i = 0; i < set->count; i++) {
    free(set->items[i]);
  }
  free(set->items);
  set->items = NULL;
  set->count = 0;
}

static bool is_locked(const Runner* r, const DiscordMessage* m) {
  return id_set_has(&r->locked_threads, m->channel_id) ||
         id_set_has(&r->locked_parents, m->locked_parent_id);
}

static Outcome delete_one(Runner* r, const DiscordMessage* m,
                          const char** note) {
  int transient = 0;
  int limited = 0;
  bool reopened = false;
  *note = NULL;
  for (;;) {
    DiscordStatus status =
        discord_delete_message(r->conn, r->token, m->channel_id, m->id);
    if (status == DISCORD_ERR_THREAD_ARCHIVED && !reopened) {
      status = discord_unarchive_thread(r->conn, r->token, m->channel_id);
      if (status == DISCORD_OK) {
        reopened = true;
        continue;
      }
      if (status == DISCORD_ERR_FORBIDDEN) {
        *note = discord_last_error_message();
        return OUTCOME_LOCKED;
      }
    }
    switch (status) {
      case DISCORD_OK:
        return OUTCOME_DONE;
      case DISCORD_ERR_NOT_FOUND:
        *note = "already gone";
        return OUTCOME_DONE;
      case DISCORD_ERR_RATE_LIMITED:
        if (++limited > MAX_RATE_RETRIES) {
          snprintf(r->fatal_message, sizeof(r->fatal_message),
                   "still rate limited after %d attempts", limited - 1);
          return OUTCOME_FATAL;
        }
        continue;
      case DISCORD_ERR_SERVER:
      case DISCORD_ERR_TRANSPORT:
        if (++transient > MAX_TRANSIENT_RETRIES) {
          snprintf(r->fatal_message, sizeof(r->fatal_message),
                   "giving up after repeated errors: %s",
                   discord_last_error_message() ? discord_last_error_message()
                                                : "unknown");
          return OUTCOME_FATAL;
        }
        backoff(transient);
        continue;
      case DISCORD_ERR_UNAUTHORIZED:
        snprintf(r->fatal_message, sizeof(r->fatal_message),
                 "token rejected by discord, run `xcord login` again");
        return OUTCOME_FATAL;
      case DISCORD_ERR_BLOCKED:
        snprintf(r->fatal_message, sizeof(r->fatal_message),
                 "request blocked by discord anti-abuse (http %d, code %d)",
                 discord_last_http_status(), discord_last_error_code());
        return OUTCOME_FATAL;
      case DISCORD_ERR_INTERRUPTED:
        return OUTCOME_INTERRUPTED;
      default:
        *note = discord_last_error_message();
        return OUTCOME_FAILED;
    }
  }
}

static bool archive_one(Runner* r, const DiscordMessage* m) {
  if (!m->raw) {
    return false;
  }
  size_t len = strlen(m->raw);
  if (fwrite(m->raw, 1, len, r->out) != len || fputc('\n', r->out) == EOF ||
      fs_sync(r->out) != 0) {
    return false;
  }
  r->job->out_bytes = fs_tell(r->out);
  return true;
}

static void preview_text(const DiscordMessage* m, char* buf, size_t cap) {
  str_display_copy(buf, cap, m->content, PREVIEW_COLS, NULL);
}

static void item_done(Runner* r, bool force) {
  long deleted, archived, skipped, failed;
  totals(r->job, &deleted, &archived, &skipped, &failed);
  r->target_done++;
  progress_update(&r->progress, r->target_done,
                  r->job->kind == JOB_PURGE ? deleted : archived, skipped,
                  failed, force);
}

static TargetResult run_target(Runner* r, JobTarget* t) {
  Job* job = r->job;
  int empty_rechecks = 0;
  bool announced = false;
  for (;;) {
    if (interrupt_requested()) {
      return TARGET_INTERRUPTED;
    }
    if (job->limit > 0 && job->processed >= job->limit) {
      return TARGET_LIMIT;
    }
    progress_flush(&r->progress);
    DiscordMessageList page;
    DiscordStatus status = fetch_page(r, t, &page);
    if (status == DISCORD_ERR_INTERRUPTED) {
      return TARGET_INTERRUPTED;
    }
    if (status != DISCORD_OK) {
      const char* msg = discord_last_error_message();
      if (status == DISCORD_ERR_FORBIDDEN || status == DISCORD_ERR_NOT_FOUND) {
        char text[256];
        snprintf(text, sizeof(text), "no access (http %d%s%s)",
                 discord_last_http_status(), msg ? ": " : "", msg ? msg : "");
        job_set_string(&t->error, text);
        t->done = true;
        return TARGET_ERROR;
      }
      snprintf(r->fatal_message, sizeof(r->fatal_message),
               "search failed: http %d%s%s", discord_last_http_status(),
               msg ? ": " : "", msg ? msg : "");
      return TARGET_FATAL;
    }
    if (page.count == 0) {
      int total = page.total_results;
      discord_message_list_free(&page);
      if (total > 0 && empty_rechecks < EMPTY_PAGE_RECHECKS) {
        empty_rechecks++;
        sleep_ms(DEFAULT_INDEX_WAIT_MS);
        continue;
      }
      t->done = true;
      return TARGET_FINISHED;
    }
    empty_rechecks = 0;
    long matches = page.total_results > 0 ? (long)page.total_results : 0;
    if ((long)page.count > matches) {
      matches = (long)page.count;
    }
    if (job->limit > 0) {
      long allowance = job->limit - job->processed;
      matches = matches < allowance ? matches : (allowance > 0 ? allowance : 0);
    }
    r->target_expected = r->target_done + matches;
    progress_set_expected(&r->progress, r->target_expected);
    if (!announced) {
      log_line(r, LOG_INFO, "%s: discord reports about %d match(es)",
               target_label(t), page.total_results);
      announced = true;
    }
    qsort(page.items, page.count, sizeof(DiscordMessage),
          job->newest_first ? compare_desc : compare_asc);
    TargetResult result = TARGET_FINISHED;
    bool stop = false;
    for (size_t i = 0; i < page.count && !stop; i++) {
      const DiscordMessage* m = &page.items[i];
      if (interrupt_requested()) {
        result = TARGET_INTERRUPTED;
        break;
      }
      if (job->limit > 0 && job->processed >= job->limit) {
        result = TARGET_LIMIT;
        break;
      }
      char preview[72];
      preview_text(m, preview, sizeof(preview));
      char date[16];
      message_date(m, date, sizeof(date));
      if (!author_allowed(job, m) ||
          (job->kind == JOB_PURGE &&
           (!discord_message_type_deletable(m->type) || is_locked(r, m)))) {
        t->skipped++;
        t->processed++;
        job->processed++;
        advance_cursor(job, t, m->id);
        item_done(r, false);
        continue;
      }
      if (job->kind == JOB_PURGE) {
        const char* note = NULL;
        Outcome outcome = delete_one(r, m, &note);
        if (outcome == OUTCOME_INTERRUPTED) {
          result = TARGET_INTERRUPTED;
          break;
        }
        if (outcome == OUTCOME_FATAL) {
          result = TARGET_FATAL;
          break;
        }
        if (outcome == OUTCOME_DONE) {
          r->consecutive_failures = 0;
          t->deleted++;
          log_item(r, LOG_OK, date, "%s%s%s%s",
                   *preview ? preview : "(no text)", note ? "  (" : "",
                   note ? note : "", note ? ")" : "");
        } else if (outcome == OUTCOME_LOCKED) {
          id_set_add(&r->locked_threads, m->channel_id);
          id_set_add(&r->locked_parents, m->locked_parent_id);
          t->skipped++;
          log_item(r, LOG_WARN, date,
                   "can't reopen thread (%s), skipping its messages  (%s)",
                   note ? note : "forbidden", m->channel_id);
        } else {
          t->failed++;
          log_item(r, LOG_ERROR, date, "%s  (%s/%s)",
                   note ? note : "unknown error",
                   m->channel_id ? m->channel_id : "?", m->id);
          if (++r->consecutive_failures >= MAX_CONSECUTIVE_FAILURES) {
            snprintf(r->fatal_message, sizeof(r->fatal_message),
                     "%d consecutive failures, stopping to avoid invalid "
                     "request limits",
                     r->consecutive_failures);
            result = TARGET_FATAL;
            advance_cursor(job, t, m->id);
            t->processed++;
            job->processed++;
            item_done(r, true);
            break;
          }
        }
      } else {
        if (!archive_one(r, m)) {
          snprintf(r->fatal_message, sizeof(r->fatal_message),
                   "failed to write archive file");
          result = TARGET_FATAL;
          break;
        }
        t->archived++;
        log_item(r, LOG_OK, date, "%s", *preview ? preview : "(no text)");
      }
      t->processed++;
      job->processed++;
      advance_cursor(job, t, m->id);
      item_done(r, true);
      if (!job_save(job)) {
        snprintf(r->fatal_message, sizeof(r->fatal_message),
                 "failed to save job state to %s", job->path);
        result = TARGET_FATAL;
        break;
      }
    }
    discord_message_list_free(&page);
    if (result != TARGET_FINISHED) {
      return result;
    }
    job_save(job);
  }
}

static bool prepare_output(Runner* r) {
  Job* job = r->job;
  if (job->kind != JOB_ARCHIVE) {
    return true;
  }
  if (!job->out_path) {
    ui_error("archive job has no output path");
    return false;
  }
  if (file_exists(job->out_path)) {
    long long size = fs_file_size(job->out_path);
    if (size < job->out_bytes) {
      ui_error("%s is shorter than recorded in the job state", job->out_path);
      return false;
    }
    if (size > job->out_bytes &&
        fs_truncate(job->out_path, job->out_bytes) != 0) {
      ui_error("failed to truncate %s", job->out_path);
      return false;
    }
  } else if (job->out_bytes > 0) {
    ui_error("%s is missing but the job state expects %lld bytes",
             job->out_path, job->out_bytes);
    return false;
  }
  r->out = fopen(job->out_path, "ab");
  if (!r->out) {
    ui_error("failed to open %s for writing", job->out_path);
    return false;
  }
  return true;
}

int job_run(NetConn* conn, const char* token, Job* job) {
  Runner runner;
  memset(&runner, 0, sizeof(runner));
  runner.conn = conn;
  runner.token = token;
  runner.job = job;
  progress_init(&runner.progress,
                job->kind == JOB_PURGE ? "purging" : "archiving",
                job->kind == JOB_PURGE ? "deleted" : "archived");
  if (!prepare_output(&runner)) {
    return JOB_EXIT_ERROR;
  }
  if (!job_save(job)) {
    ui_error("failed to save job state to %s", job->path);
    if (runner.out) {
      fclose(runner.out);
    }
    return JOB_EXIT_ERROR;
  }
  int exit_code = JOB_EXIT_OK;
  bool stopped_early = false;
  log_set_sink(progress_sink, &runner.progress);
  for (size_t i = 0; i < job->target_count && !stopped_early; i++) {
    JobTarget* t = &job->targets[i];
    if (t->done) {
      continue;
    }
    char label[PROGRESS_LINE_CAP];
    const char* tlabel = target_label(t);
    if (t->guild_name && strcmp(t->guild_name, tlabel) != 0) {
      snprintf(label, sizeof(label), "%s / %s", t->guild_name, tlabel);
    } else {
      snprintf(label, sizeof(label), "%s", tlabel);
    }
    runner.target_done = 0;
    runner.target_expected = 0;
    progress_begin_target(&runner.progress, i + 1, job->target_count, label);
    TargetResult result = run_target(&runner, t);
    job_save(job);
    switch (result) {
      case TARGET_FINISHED:
        break;
      case TARGET_LIMIT:
        stopped_early = true;
        job->finished = true;
        break;
      case TARGET_ERROR:
        log_line(&runner, LOG_ERROR, "skipping %s: %s", target_label(t),
                 t->error ? t->error : "error");
        exit_code = JOB_EXIT_ERROR;
        break;
      case TARGET_FATAL:
        log_line(&runner, LOG_ERROR, "stopped: %s", runner.fatal_message);
        exit_code = JOB_EXIT_ERROR;
        stopped_early = true;
        break;
      case TARGET_INTERRUPTED:
        exit_code = JOB_EXIT_INTERRUPTED;
        stopped_early = true;
        break;
    }
  }
  progress_finish(&runner.progress);
  log_set_sink(NULL, NULL);
  id_set_free(&runner.locked_threads);
  id_set_free(&runner.locked_parents);
  long long elapsed_ms = progress_elapsed_ms(&runner.progress);
  if (runner.out) {
    fclose(runner.out);
  }
  size_t remaining = 0;
  job_remaining(job, &remaining, NULL);
  if (exit_code != JOB_EXIT_INTERRUPTED && remaining == 0) {
    job->finished = true;
  }
  job_save(job);
  long deleted, archived, skipped, failed;
  totals(job, &deleted, &archived, &skipped, &failed);
  char handled[32];
  char skipped_text[32];
  char failed_text[32];
  char elapsed[32];
  ui_format_count(job->kind == JOB_PURGE ? deleted : archived, handled,
                  sizeof(handled));
  ui_format_count(skipped, skipped_text, sizeof(skipped_text));
  ui_format_count(failed, failed_text, sizeof(failed_text));
  ui_format_duration(elapsed_ms / 1000, elapsed, sizeof(elapsed));
  const char* verb = job->finished                       ? "finished"
                     : exit_code == JOB_EXIT_INTERRUPTED ? "paused"
                                                         : "stopped";
  UiTone tone = job->finished                       ? UI_TONE_OK
                : exit_code == JOB_EXIT_INTERRUPTED ? UI_TONE_WARN
                                                    : UI_TONE_ERROR;
  if (job->kind == JOB_PURGE) {
    ui_status(tone, "%s: %s deleted, %s skipped, %s failed in %s", verb,
              handled, skipped_text, failed_text, elapsed);
  } else {
    ui_status(tone, "%s: %s archived, %s skipped in %s, saved to %s", verb,
              handled, skipped_text, elapsed,
              job->out_path ? job->out_path : "?");
  }
  if (!job->finished) {
    ui_hint("progress saved, run the same command again to resume");
  }
  return exit_code;
}

int job_preview(NetConn* conn, const char* token, const Job* job,
                size_t sample_lines, long* out_total) {
  Runner runner;
  memset(&runner, 0, sizeof(runner));
  runner.conn = conn;
  runner.token = token;
  runner.job = (Job*)job;
  long total = 0;
  int exit_code = JOB_EXIT_OK;
  for (size_t i = 0; i < job->target_count; i++) {
    const JobTarget* t = &job->targets[i];
    if (t->done) {
      continue;
    }
    DiscordMessageList page;
    DiscordStatus status = fetch_page(&runner, t, &page);
    if (status == DISCORD_ERR_INTERRUPTED) {
      return JOB_EXIT_INTERRUPTED;
    }
    if (status != DISCORD_OK) {
      const char* msg = discord_last_error_message();
      ui_error("search failed for %s: http %d%s%s", target_label(t),
               discord_last_http_status(), msg ? ": " : "", msg ? msg : "");
      exit_code = JOB_EXIT_ERROR;
      continue;
    }
    char found[32];
    ui_format_count(page.total_results, found, sizeof(found));
    ui_status(page.total_results > 0 ? UI_TONE_INFO : UI_TONE_DIM,
              "%s: about %s message%s", target_label(t), found,
              page.total_results == 1 ? "" : "s");
    total += page.total_results;
    for (size_t k = 0; k < page.count && k < sample_lines; k++) {
      char preview[72];
      preview_text(&page.items[k], preview, sizeof(preview));
      char date[16];
      message_date(&page.items[k], date, sizeof(date));
      ui_sample(date, "%s", *preview ? preview : "(no text)");
    }
    discord_message_list_free(&page);
  }
  if (out_total) {
    *out_total = total;
  }
  return exit_code;
}
