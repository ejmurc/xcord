#include "progress.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/rawterm.h"
#include "common/strbuf.h"
#include "common/strutil.h"
#include "common/timeutil.h"
#include "ui.h"

#define DEFAULT_LOG_LINES 8
#define RENDER_INTERVAL_MS 50
#define SAMPLE_WINDOW_MS 60000
#define MIN_SAMPLE_SPAN_MS 1000
#define SUMMARY_INTERVAL_MS 60000
#define MIN_COLS 40
#define BAR_WIDTH 30
#define STAMP_COLS 8
#define HEADER_ROWS 3
#define STATS_CAP 160
#define COUNTS_CAP 320
#define HINT "Ctrl+C to pause"

static size_t configured_lines(void) {
  const char* env = getenv("XCORD_LOG_LINES");
  if (!env || !*env) {
    return DEFAULT_LOG_LINES;
  }
  char* end = NULL;
  long parsed = strtol(env, &end, 10);
  if (end == env || parsed < 0) {
    return DEFAULT_LOG_LINES;
  }
  return parsed > PROGRESS_MAX_LINES ? PROGRESS_MAX_LINES : (size_t)parsed;
}

static void format_stamp(char* buf, size_t cap) {
  time_t now = time(NULL);
  struct tm tm_buf;
#if defined(_WIN32)
  localtime_s(&tm_buf, &now);
#else
  localtime_r(&now, &tm_buf);
#endif
  strftime(buf, cap, "%H:%M:%S", &tm_buf);
}

static const char* paint(const Progress* p, UiTone tone) {
  return p->color ? ui_style(tone) : "";
}

static const char* unpaint(const Progress* p) {
  return p->color ? UI_RESET : "";
}

static void fit_line(char* dst, size_t cap, const char* src, size_t cols) {
  bool truncated = false;
  str_display_copy(dst, cap, src, cols, &truncated);
  if (truncated && cols > 3) {
    size_t used = str_display_copy(dst, cap, src, cols - 3, NULL);
    if (used + 4 <= cap) {
      memcpy(dst + used, "...", 4);
    }
  }
}

static double current_rate(const Progress* p, long long now) {
  if (p->sample_count == 0) {
    return 0.0;
  }
  const ProgressSample* first = &p->samples[0];
  long long span = now - first->at_ms;
  long gained = p->done - first->done;
  if (span < MIN_SAMPLE_SPAN_MS || gained <= 0) {
    return 0.0;
  }
  return (double)gained * 1000.0 / (double)span;
}

static double fraction_done(const Progress* p) {
  if (p->expected <= 0) {
    return 0.0;
  }
  double fraction = (double)p->done / (double)p->expected;
  return fraction > 1.0 ? 1.0 : fraction;
}

static void format_remaining(const Progress* p, long long now, char* buf,
                             size_t cap) {
  double rate = current_rate(p, now);
  if (p->expected > 0 && p->done >= p->expected) {
    snprintf(buf, cap, "almost done");
  } else if (rate <= 0.0 || p->expected <= 0) {
    snprintf(buf, cap, "estimating time left");
  } else {
    char span[48];
    ui_format_duration(
        (long long)((double)(p->expected - p->done) / rate + 0.5), span,
        sizeof(span));
    snprintf(buf, cap, "about %s left", span);
  }
}

static void format_progress(const Progress* p, long long now, char* buf,
                            size_t cap) {
  char done[32];
  char expected[32];
  char remaining[96];
  ui_format_count(p->done, done, sizeof(done));
  format_remaining(p, now, remaining, sizeof(remaining));
  if (p->expected > 0) {
    ui_format_count(p->expected, expected, sizeof(expected));
    snprintf(buf, cap, "%3d%%  %s of %s, %s", (int)(fraction_done(p) * 100.0),
             done, expected, remaining);
  } else {
    snprintf(buf, cap, "%s processed", done);
  }
}

static void append_bar(strbuf_t* out, const Progress* p, size_t width) {
  double fraction = fraction_done(p);
  size_t inner = width - 2;
  size_t filled = (size_t)(fraction * (double)inner);
  strbuf_appendf(out, "[");
  for (size_t i = 0; i < inner; i++) {
    if (i < filled) {
      strbuf_appendf(out, "%s=%s", paint(p, UI_TONE_OK), unpaint(p));
    } else if (i == filled && fraction > 0.0 && fraction < 1.0) {
      strbuf_appendf(out, "%s>%s", paint(p, UI_TONE_OK), unpaint(p));
    } else {
      strbuf_appendf(out, " ");
    }
  }
  strbuf_appendf(out, "]");
}

static void begin_row(strbuf_t* out) { strbuf_appendf(out, "\x1b[2K\r"); }

static void end_row(strbuf_t* out, const Progress* p) {
  strbuf_appendf(out, "%s\n", unpaint(p));
}

static UiTone level_tone(LogLevel level) {
  switch (level) {
    case LOG_OK:
      return UI_TONE_OK;
    case LOG_WARN:
      return UI_TONE_WARN;
    case LOG_ERROR:
      return UI_TONE_ERROR;
    default:
      return UI_TONE_INFO;
  }
}

static void render_title(strbuf_t* out, const Progress* p, size_t width) {
  char plain[PROGRESS_LINE_CAP + 64];
  char fit[PROGRESS_LINE_CAP + 64];
  snprintf(plain, sizeof(plain), "%s %s (%zu/%zu)", p->verb, p->label, p->index,
           p->count);
  size_t avail = width > 4 ? width - 4 : 0;
  fit_line(fit, sizeof(fit), plain, avail);
  begin_row(out);
  strbuf_appendf(out, "%s%s%s %s", paint(p, UI_TONE_INFO), ui_tag(UI_TONE_INFO),
                 unpaint(p), fit);
  if (str_display_cols(fit) + strlen(HINT) + 3 <= avail) {
    strbuf_appendf(out, "%s  -  %s%s", paint(p, UI_TONE_DIM), HINT, unpaint(p));
  }
  end_row(out, p);
}

static void render_bar_row(strbuf_t* out, const Progress* p, long long now,
                           size_t width) {
  char text[STATS_CAP];
  char fit[STATS_CAP];
  format_progress(p, now, text, sizeof(text));
  begin_row(out);
  if (width >= BAR_WIDTH + 2 + 20) {
    append_bar(out, p, BAR_WIDTH);
    fit_line(fit, sizeof(fit), text, width - BAR_WIDTH - 2);
    strbuf_appendf(out, " %s", fit);
  } else {
    fit_line(fit, sizeof(fit), text, width);
    strbuf_appendf(out, "%s", fit);
  }
  end_row(out, p);
}

static void render_counts_row(strbuf_t* out, const Progress* p, long long now,
                              size_t width) {
  char handled[32];
  char skipped[32];
  char failed[32];
  char elapsed[48];
  char rate_text[32];
  char plain[COUNTS_CAP];
  char fit[COUNTS_CAP];
  ui_format_count(p->handled, handled, sizeof(handled));
  ui_format_count(p->skipped, skipped, sizeof(skipped));
  ui_format_count(p->failed, failed, sizeof(failed));
  ui_format_duration((now - p->started_ms) / 1000, elapsed, sizeof(elapsed));
  double rate = current_rate(p, now);
  if (rate <= 0.0) {
    rate_text[0] = '\0';
  } else if (rate >= 10.0) {
    snprintf(rate_text, sizeof(rate_text), "%.0f msg/s, ", rate);
  } else if (rate >= 1.0) {
    snprintf(rate_text, sizeof(rate_text), "%.1f msg/s, ", rate);
  } else {
    snprintf(rate_text, sizeof(rate_text), "%.2f msg/s, ", rate);
  }
  snprintf(plain, sizeof(plain), "%s %s, %s skipped, %s failed (%s%s elapsed)",
           handled, p->handled_label, skipped, failed, rate_text, elapsed);
  begin_row(out);
  if (str_display_cols(plain) <= width) {
    strbuf_appendf(out, "%s %s, %s skipped, ", handled, p->handled_label,
                   skipped);
    strbuf_appendf(out, "%s%s failed%s",
                   paint(p, p->failed > 0 ? UI_TONE_ERROR : UI_TONE_PLAIN),
                   failed, unpaint(p));
    strbuf_appendf(out, "%s (%s%s elapsed)%s", paint(p, UI_TONE_DIM), rate_text,
                   elapsed, unpaint(p));
  } else {
    fit_line(fit, sizeof(fit), plain, width);
    strbuf_appendf(out, "%s", fit);
  }
  end_row(out, p);
}

static void render_log_row(strbuf_t* out, const Progress* p,
                           const ProgressLine* line, size_t width) {
  char fit[PROGRESS_LINE_CAP];
  UiTone tone = level_tone(line->level);
  size_t prefix = STAMP_COLS + 1 + 3 + 1;
  size_t avail = width > prefix ? width - prefix : 0;
  size_t meta_cols = str_display_cols(line->meta);
  bool show_meta = meta_cols > 0 && avail > meta_cols + 10;
  size_t text_avail = show_meta ? avail - meta_cols - 1 : avail;
  fit_line(fit, sizeof(fit), line->text, text_avail);
  begin_row(out);
  strbuf_appendf(out, "%s%s%s %s%s%s ", paint(p, UI_TONE_DIM), line->stamp,
                 unpaint(p), paint(p, tone), ui_tag(tone), unpaint(p));
  if (show_meta) {
    strbuf_appendf(out, "%s%s%s ", paint(p, UI_TONE_DIM), line->meta,
                   unpaint(p));
  }
  bool loud = line->level == LOG_WARN || line->level == LOG_ERROR;
  strbuf_appendf(out, "%s%s", loud ? paint(p, tone) : "", fit);
  end_row(out, p);
}

static void render(Progress* p) {
  long long now = monotonic_ms();
  int raw_cols = rawterm_cols();
  int rows = rawterm_rows();
  size_t cols = raw_cols > MIN_COLS ? (size_t)raw_cols : MIN_COLS;
  size_t width = cols - 1;
  size_t log_rows =
      rows > HEADER_ROWS + 1 ? (size_t)(rows - HEADER_ROWS - 1) : 0;
  if (log_rows > p->max_lines) {
    log_rows = p->max_lines;
  }
  if (log_rows > p->line_count) {
    log_rows = p->line_count;
  }
  strbuf_t out = {0};
  if (p->drawn > 0) {
    strbuf_appendf(&out, "\x1b[%zuA", p->drawn);
  }
  render_title(&out, p, width);
  render_bar_row(&out, p, now, width);
  render_counts_row(&out, p, now, width);
  size_t first = p->line_count - log_rows;
  for (size_t i = 0; i < log_rows; i++) {
    render_log_row(&out, p,
                   &p->lines[(p->line_head + first + i) % PROGRESS_MAX_LINES],
                   width);
  }
  strbuf_appendf(&out, "\x1b[J");
  if (out.data) {
    fwrite(out.data, 1, out.size, stderr);
  }
  fflush(stderr);
  strbuf_free(&out);
  p->drawn = HEADER_ROWS + log_rows;
  p->dirty = false;
  p->last_render_ms = now;
}

void progress_init(Progress* p, const char* verb, const char* handled_label) {
  memset(p, 0, sizeof(*p));
  p->live = stderr_supports_ansi();
  p->color = p->live && ui_color();
  p->max_lines = configured_lines();
  p->verb = verb;
  p->handled_label = handled_label;
  p->started_ms = monotonic_ms();
}

void progress_begin_target(Progress* p, size_t index, size_t count,
                           const char* label) {
  long long now = monotonic_ms();
  p->done = 0;
  p->expected = 0;
  p->index = index;
  p->count = count;
  p->target_started_ms = now;
  p->last_summary_ms = now;
  p->samples[0].at_ms = now;
  p->samples[0].done = 0;
  p->sample_count = 1;
  str_display_copy(p->label, sizeof(p->label), label, PROGRESS_LINE_CAP, NULL);
  if (p->live) {
    render(p);
  } else {
    ui_status(UI_TONE_INFO, "%s %s (%zu/%zu)", p->verb, p->label, index, count);
  }
}

void progress_set_expected(Progress* p, long expected) {
  p->expected = expected;
  p->dirty = true;
}

static void push_sample(Progress* p, long long now) {
  if (p->sample_count == PROGRESS_SAMPLES) {
    memmove(&p->samples[0], &p->samples[1],
            (PROGRESS_SAMPLES - 1) * sizeof(ProgressSample));
    p->sample_count--;
  }
  p->samples[p->sample_count].at_ms = now;
  p->samples[p->sample_count].done = p->done;
  p->sample_count++;
  while (p->sample_count > 2 && now - p->samples[0].at_ms > SAMPLE_WINDOW_MS) {
    memmove(&p->samples[0], &p->samples[1],
            (p->sample_count - 1) * sizeof(ProgressSample));
    p->sample_count--;
  }
}

void progress_update(Progress* p, long done, long handled, long skipped,
                     long failed, bool force) {
  long long now = monotonic_ms();
  p->done = done;
  p->handled = handled;
  p->skipped = skipped;
  p->failed = failed;
  if (p->expected < done) {
    p->expected = done;
  }
  push_sample(p, now);
  if (!p->live) {
    if (p->expected > 0 && now - p->last_summary_ms >= SUMMARY_INTERVAL_MS) {
      char stats[STATS_CAP];
      char stamp[16];
      format_progress(p, now, stats, sizeof(stats));
      format_stamp(stamp, sizeof(stamp));
      fprintf(stderr, "%s [*] %s\n", stamp, stats);
      fflush(stderr);
      p->last_summary_ms = now;
    }
    return;
  }
  if (force || now - p->last_render_ms >= RENDER_INTERVAL_MS) {
    render(p);
  } else {
    p->dirty = true;
  }
}

static void log_entry(Progress* p, LogLevel level, const char* meta,
                      const char* text) {
  char stamp[16];
  format_stamp(stamp, sizeof(stamp));
  if (!p->live) {
    static const char* const tags[] = {"[*]", "[+]", "[!]", "[-]"};
    char clean[PROGRESS_LINE_CAP];
    char clean_meta[PROGRESS_META_CAP];
    str_display_copy(clean, sizeof(clean), text, PROGRESS_LINE_CAP, NULL);
    str_display_copy(clean_meta, sizeof(clean_meta), meta, PROGRESS_META_CAP,
                     NULL);
    fprintf(stderr, "%s %s %s%s%s\n", stamp, tags[level], clean_meta,
            *clean_meta ? " " : "", clean);
    fflush(stderr);
    return;
  }
  size_t slot = (p->line_head + p->line_count) % PROGRESS_MAX_LINES;
  if (p->line_count == PROGRESS_MAX_LINES) {
    p->line_head = (p->line_head + 1) % PROGRESS_MAX_LINES;
  } else {
    p->line_count++;
  }
  ProgressLine* line = &p->lines[slot];
  snprintf(line->stamp, sizeof(line->stamp), "%s", stamp);
  line->level = level;
  str_display_copy(line->meta, sizeof(line->meta), meta, PROGRESS_META_CAP,
                   NULL);
  str_display_copy(line->text, sizeof(line->text), text, PROGRESS_LINE_CAP,
                   NULL);
  render(p);
}

void progress_log(Progress* p, LogLevel level, const char* fmt, ...) {
  char text[PROGRESS_LINE_CAP];
  va_list args;
  va_start(args, fmt);
  vsnprintf(text, sizeof(text), fmt, args);
  va_end(args);
  log_entry(p, level, "", text);
}

void progress_log_item(Progress* p, LogLevel level, const char* meta,
                       const char* fmt, ...) {
  char text[PROGRESS_LINE_CAP];
  va_list args;
  va_start(args, fmt);
  vsnprintf(text, sizeof(text), fmt, args);
  va_end(args);
  log_entry(p, level, meta ? meta : "", text);
}

void progress_flush(Progress* p) {
  if (p->live && p->dirty) {
    render(p);
  }
}

void progress_finish(Progress* p) {
  if (p->live) {
    render(p);
    p->drawn = 0;
  }
}

long long progress_elapsed_ms(const Progress* p) {
  return monotonic_ms() - p->started_ms;
}
