#ifndef XCORD_CLI_UI_H_
#define XCORD_CLI_UI_H_

#include <stdbool.h>
#include <stddef.h>

#define UI_RESET "\x1b[0m"

typedef enum {
  UI_TONE_PLAIN,
  UI_TONE_OK,
  UI_TONE_INFO,
  UI_TONE_WARN,
  UI_TONE_ERROR,
  UI_TONE_DIM,
} UiTone;

bool ui_color(void);
const char* ui_style(UiTone tone);
const char* ui_tag(UiTone tone);
void ui_status(UiTone tone, const char* fmt, ...);
void ui_hint(const char* fmt, ...);
void ui_sample(const char* date, const char* fmt, ...);
void ui_error(const char* fmt, ...);
void ui_format_count(long value, char* buf, size_t cap);
void ui_format_duration(long long seconds, char* buf, size_t cap);

#endif
