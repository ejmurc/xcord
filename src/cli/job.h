#ifndef XCORD_CLI_JOB_H_
#define XCORD_CLI_JOB_H_

#include <stdbool.h>
#include <stddef.h>

#include "net/ssl.h"

typedef enum {
  JOB_PURGE = 0,
  JOB_ARCHIVE = 1,
} JobKind;

typedef struct {
  char* guild_id;
  char* guild_name;
  char* channel_id;
  char* channel_name;
  bool is_dm;
  char* cursor;
  char* error;
  bool done;
  long processed;
  long deleted;
  long archived;
  long skipped;
  long failed;
} JobTarget;

typedef struct {
  JobKind kind;
  char* path;
  char* content;
  char* authors;
  char* has;
  char* max_id;
  char* min_id;
  bool newest_first;
  long limit;
  long processed;
  char* out_path;
  long long out_bytes;
  bool finished;
  JobTarget* targets;
  size_t target_count;
} Job;

#define JOB_EXIT_OK 0
#define JOB_EXIT_ERROR 1
#define JOB_EXIT_INTERRUPTED 130

Job* job_new(JobKind kind, const char* path);
void job_free(Job* job);
bool job_set_string(char** field, const char* value);
bool job_add_target(Job* job, const char* guild_id, const char* guild_name,
                    const char* channel_id, const char* channel_name,
                    bool is_dm);
bool job_save(const Job* job);
Job* job_load(const char* path);
char* job_default_path(JobKind kind, const char* key);
bool job_remaining(const Job* job, size_t* remaining, size_t* total);
void job_print_progress(const Job* job, const char* verb);
int job_run(NetConn* conn, const char* token, Job* job);
int job_preview(NetConn* conn, const char* token, const Job* job,
                size_t sample_lines, long* out_total);

#endif
