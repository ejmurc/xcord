#include "ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/log.h"
#include "common/rawterm.h"
#include "common/strutil.h"

#define UI_LINE_CAP 1024
#define UI_LINE_COLS 4096

static bool color_allowed(void) {
  const char* no_color = getenv("NO_COLOR");
  return !(no_color && *no_color);
}

/* All status output goes to stderr, so color follows stderr, not stdout. */
bool ui_color(void) {
  static int cached = -1;
  if (cached < 0) {
    cached = stderr_supports_ansi() && color_allowed();
  }
  return cached != 0;
}

const char* ui_style(UiTone tone) {
  switch (tone) {
    case UI_TONE_OK:
      return "\x1b[1;32m";
    case UI_TONE_INFO:
      return "\x1b[1;36m";
    case UI_TONE_WARN:
      return "\x1b[1;33m";
    case UI_TONE_ERROR:
      return "\x1b[1;31m";
    case UI_TONE_DIM:
      return "\x1b[90m";
    default:
      return "\x1b[1m";
  }
}

const char* ui_tag(UiTone tone) {
  switch (tone) {
    case UI_TONE_OK:
      return "[+]";
    case UI_TONE_WARN:
      return "[!]";
    case UI_TONE_ERROR:
      return "[-]";
    default:
      return "[*]";
  }
}

static void format_clean(char* dst, size_t cap, const char* fmt, va_list args) {
  char raw[UI_LINE_CAP];
  vsnprintf(raw, sizeof(raw), fmt, args);
  str_display_copy(dst, cap, raw, UI_LINE_COLS, NULL);
}

void ui_status(UiTone tone, const char* fmt, ...) {
  char text[UI_LINE_CAP];
  va_list args;
  va_start(args, fmt);
  format_clean(text, sizeof(text), fmt, args);
  va_end(args);
  bool color = ui_color();
  bool dim = tone == UI_TONE_DIM;
  fprintf(stderr, "%s%s%s %s%s%s\n", color ? ui_style(tone) : "", ui_tag(tone),
          color ? UI_RESET : "", dim && color ? ui_style(UI_TONE_DIM) : "",
          text, dim && color ? UI_RESET : "");
  fflush(stderr);
}

void ui_hint(const char* fmt, ...) {
  char text[UI_LINE_CAP];
  va_list args;
  va_start(args, fmt);
  format_clean(text, sizeof(text), fmt, args);
  va_end(args);
  bool color = ui_color();
  fprintf(stderr, "%shint: %s%s\n", color ? ui_style(UI_TONE_DIM) : "", text,
          color ? UI_RESET : "");
  fflush(stderr);
}

void ui_sample(const char* date, const char* fmt, ...) {
  char text[UI_LINE_CAP];
  va_list args;
  va_start(args, fmt);
  format_clean(text, sizeof(text), fmt, args);
  va_end(args);
  bool color = ui_color();
  fprintf(stderr, "    %s%s%s  %s\n", color ? ui_style(UI_TONE_DIM) : "", date,
          color ? UI_RESET : "", text);
  fflush(stderr);
}

void ui_error(const char* fmt, ...) {
  char text[UI_LINE_CAP];
  va_list args;
  va_start(args, fmt);
  format_clean(text, sizeof(text), fmt, args);
  va_end(args);
  bool color = ui_color();
  fprintf(stderr, "%s: %serror:%s %s\n", LOG_PROGRAM_NAME,
          color ? ui_style(UI_TONE_ERROR) : "", color ? UI_RESET : "", text);
}

void ui_format_count(long value, char* buf, size_t cap) {
  char digits[32];
  snprintf(digits, sizeof(digits), "%ld", value < 0 ? 0 : value);
  size_t len = strlen(digits);
  size_t out = 0;
  for (size_t i = 0; i < len && out + 2 < cap; i++) {
    if (i > 0 && (len - i) % 3 == 0) {
      buf[out++] = ',';
    }
    buf[out++] = digits[i];
  }
  buf[out] = '\0';
}

static void append_unit(char* buf, size_t cap, long long value,
                        const char* name) {
  size_t used = strlen(buf);
  snprintf(buf + used, cap - used, "%s%lld %s%s", used ? " " : "", value, name,
           value == 1 ? "" : "s");
}

void ui_format_duration(long long seconds, char* buf, size_t cap) {
  if (seconds < 0) {
    seconds = 0;
  }
  long long days = seconds / 86400;
  long long hours = (seconds % 86400) / 3600;
  long long minutes = (seconds % 3600) / 60;
  long long secs = seconds % 60;
  buf[0] = '\0';
  if (days > 0) {
    append_unit(buf, cap, days, "day");
    if (hours > 0) {
      append_unit(buf, cap, hours, "hour");
    }
  } else if (hours > 0) {
    append_unit(buf, cap, hours, "hour");
    if (minutes > 0) {
      append_unit(buf, cap, minutes, "minute");
    }
  } else if (minutes > 0) {
    append_unit(buf, cap, minutes, "minute");
    if (secs > 0) {
      append_unit(buf, cap, secs, "second");
    }
  } else {
    append_unit(buf, cap, secs, "second");
  }
}
