#include "spinner.h"

#include <stdio.h>
#include <string.h>

#include "rawterm.h"
#if defined(_WIN32)
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

#define FRAME_INTERVAL_MS 90
#define MESSAGE_CAP 128

static const char frames[] = "|/-\\";
static char g_message[MESSAGE_CAP];
static int g_active = 0;
static int g_input_muted = 0;

static void draw(size_t frame) {
  fprintf(stderr, "\r\x1b[2K%c %s", frames[frame % (sizeof(frames) - 1)],
          g_message);
  fflush(stderr);
}

#if defined(_WIN32)
static HANDLE g_thread = NULL;
static HANDLE g_stop_event = NULL;

static unsigned __stdcall spin(void* arg) {
  (void)arg;
  size_t frame = 0;
  do {
    draw(frame++);
  } while (WaitForSingleObject(g_stop_event, FRAME_INTERVAL_MS) ==
           WAIT_TIMEOUT);
  return 0;
}

static int thread_start(void) {
  g_stop_event = CreateEvent(NULL, TRUE, FALSE, NULL);
  if (!g_stop_event) {
    return 0;
  }
  g_thread = (HANDLE)_beginthreadex(NULL, 0, spin, NULL, 0, NULL);
  if (!g_thread) {
    CloseHandle(g_stop_event);
    g_stop_event = NULL;
    return 0;
  }
  return 1;
}

static void thread_stop(void) {
  SetEvent(g_stop_event);
  WaitForSingleObject(g_thread, INFINITE);
  CloseHandle(g_thread);
  CloseHandle(g_stop_event);
  g_thread = NULL;
  g_stop_event = NULL;
}
#else
static pthread_t g_thread;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;
static int g_stop = 0;

static void* spin(void* arg) {
  (void)arg;
  size_t frame = 0;
  pthread_mutex_lock(&g_lock);
  while (!g_stop) {
    draw(frame++);
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += FRAME_INTERVAL_MS * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
      deadline.tv_sec++;
      deadline.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(&g_cond, &g_lock, &deadline);
  }
  pthread_mutex_unlock(&g_lock);
  return NULL;
}

static int thread_start(void) {
  g_stop = 0;
  return pthread_create(&g_thread, NULL, spin, NULL) == 0;
}

static void thread_stop(void) {
  pthread_mutex_lock(&g_lock);
  g_stop = 1;
  pthread_cond_signal(&g_cond);
  pthread_mutex_unlock(&g_lock);
  pthread_join(g_thread, NULL);
}
#endif

void spinner_start(const char* message) {
  if (g_active || !stderr_supports_ansi()) {
    return;
  }
  snprintf(g_message, sizeof(g_message), "%s", message ? message : "");
  g_input_muted = stdin_is_tty() && rawterm_enable(false);
  if (!thread_start()) {
    if (g_input_muted) {
      rawterm_disable();
      g_input_muted = 0;
    }
    return;
  }
  g_active = 1;
}

void spinner_stop(void) {
  if (!g_active) {
    return;
  }
  thread_stop();
  g_active = 0;
  fprintf(stderr, "\r\x1b[2K");
  fflush(stderr);
  if (g_input_muted) {
    rawterm_disable();
    g_input_muted = 0;
  }
  rawterm_flush_input();
}
