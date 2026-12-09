#ifndef XCORD_COMMON_LOG_H_
#define XCORD_COMMON_LOG_H_

/* Prefix for errors and warnings, as in `xcord: error: ...`. */
#define LOG_PROGRAM_NAME "xcord"

typedef enum {
  LOG_INFO,
  LOG_OK,
  LOG_WARN,
  LOG_ERROR,
} LogLevel;

typedef void (*LogSink)(LogLevel level, const char* message, void* context);

void log_set_sink(LogSink sink, void* context);
void log_write(LogLevel level, const char* fmt, ...);

#endif
