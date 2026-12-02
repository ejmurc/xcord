#include "timeutil.h"

#include "interrupt.h"
#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

#define SLEEP_SLICE_MS 200

long long monotonic_ms(void) {
#if defined(_WIN32)
  return (long long)GetTickCount64();
#else
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return 0;
  }
  return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

static void sleep_slice(long ms) {
#if defined(_WIN32)
  Sleep((DWORD)ms);
#else
  struct timespec ts;
  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (ms % 1000) * 1000000L;
  nanosleep(&ts, NULL);
#endif
}

void sleep_ms(long ms) {
  if (ms <= 0) {
    return;
  }
  long long deadline = monotonic_ms() + ms;
  while (!interrupt_requested()) {
    long long remaining = deadline - monotonic_ms();
    if (remaining <= 0) {
      return;
    }
    sleep_slice(remaining < SLEEP_SLICE_MS ? (long)remaining : SLEEP_SLICE_MS);
  }
}
