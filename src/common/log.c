#include "log.h"

#include <stdarg.h>
#include <stdio.h>

#define LOG_MESSAGE_CAP 512

static LogSink g_sink = NULL;
static void* g_context = NULL;

void log_set_sink(LogSink sink, void* context) {
  g_sink = sink;
  g_context = context;
}

void log_write(LogLevel level, const char* fmt, ...) {
  char message[LOG_MESSAGE_CAP];
  va_list args;
  va_start(args, fmt);
  vsnprintf(message, sizeof(message), fmt, args);
  va_end(args);
  if (g_sink) {
    g_sink(level, message, g_context);
    return;
  }
  switch (level) {
    case LOG_WARN:
      fprintf(stderr, "%s: warning: %s\n", LOG_PROGRAM_NAME, message);
      break;
    case LOG_ERROR:
      fprintf(stderr, "%s: error: %s\n", LOG_PROGRAM_NAME, message);
      break;
    default:
      fprintf(stderr, "%s\n", message);
      break;
  }
}
