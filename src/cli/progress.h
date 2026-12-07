#ifndef XCORD_CLI_PROGRESS_H_
#define XCORD_CLI_PROGRESS_H_

#include <stdbool.h>
#include <stddef.h>

#include "common/log.h"

#define PROGRESS_MAX_LINES 32
#define PROGRESS_LINE_CAP 512
#define PROGRESS_META_CAP 32
#define PROGRESS_SAMPLES 32

typedef struct {
  char stamp[16];
  LogLevel level;
  char meta[PROGRESS_META_CAP];
  char text[PROGRESS_LINE_CAP];
} ProgressLine;

typedef struct {
  long long at_ms;
  long done;
} ProgressSample;

typedef struct {
  bool live;
  bool color;
  bool dirty;
  size_t max_lines;
  const char* verb;
  const char* handled_label;
  char label[PROGRESS_LINE_CAP];
  size_t index;
  size_t count;
  long done;
  long expected;
  long handled;
  long skipped;
  long failed;
  long long started_ms;
  long long target_started_ms;
  long long last_render_ms;
  long long last_summary_ms;
  size_t drawn;
  ProgressLine lines[PROGRESS_MAX_LINES];
  size_t line_head;
  size_t line_count;
  ProgressSample samples[PROGRESS_SAMPLES];
  size_t sample_count;
} Progress;

void progress_init(Progress* p, const char* verb, const char* handled_label);
void progress_begin_target(Progress* p, size_t index, size_t count,
                           const char* label);
void progress_set_expected(Progress* p, long expected);
void progress_update(Progress* p, long done, long handled, long skipped,
                     long failed, bool force);
void progress_log(Progress* p, LogLevel level, const char* fmt, ...);
void progress_log_item(Progress* p, LogLevel level, const char* meta,
                       const char* fmt, ...);
void progress_flush(Progress* p);
void progress_finish(Progress* p);
long long progress_elapsed_ms(const Progress* p);

#endif
