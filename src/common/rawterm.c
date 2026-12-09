#include "rawterm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
static struct termios g_oldt;
static struct sigaction g_old_int;
static struct sigaction g_old_term;
static volatile sig_atomic_t g_restore = 0;
static void restore_terminal(int sig) {
  if (g_restore) tcsetattr(STDIN_FILENO, TCSANOW, &g_oldt);
  signal(sig, SIG_DFL);
  raise(sig);
}
#endif

#define DEFAULT_ROWS 24
#define DEFAULT_COLS 80

int rawterm_enable(bool disable_line_buffering) {
#if defined(_WIN32)
  (void)disable_line_buffering;
  return 1;
#else
  if (tcgetattr(STDIN_FILENO, &g_oldt) != 0) {
    return 0;
  }
  struct sigaction sa = {0};
  sa.sa_handler = restore_terminal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, &g_old_int);
  sigaction(SIGTERM, &sa, &g_old_term);
  struct termios newt = g_oldt;
  newt.c_lflag &= (tcflag_t)~ECHO;
  if (disable_line_buffering) {
    newt.c_lflag &= (tcflag_t)~ICANON;
    newt.c_cc[VMIN] = 1;
    newt.c_cc[VTIME] = 0;
  }
  g_restore = 1;
  tcsetattr(STDIN_FILENO, TCSANOW, &newt);
  return 1;
#endif
}

void rawterm_disable(void) {
#if defined(_WIN32)
  return;
#else
  if (g_restore) {
    tcsetattr(STDIN_FILENO, TCSANOW, &g_oldt);
    sigaction(SIGINT, &g_old_int, NULL);
    sigaction(SIGTERM, &g_old_term, NULL);
    g_restore = 0;
  }
#endif
}

int rawterm_rows(void) {
#if defined(_WIN32)
  CONSOLE_SCREEN_BUFFER_INFO info;
  if (GetConsoleScreenBufferInfo(GetStdHandle(STD_ERROR_HANDLE), &info)) {
    return info.srWindow.Bottom - info.srWindow.Top + 1;
  }
  return DEFAULT_ROWS;
#else
  struct winsize ws;
  if (ioctl(STDERR_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0) {
    return (int)ws.ws_row;
  }
  return DEFAULT_ROWS;
#endif
}

int rawterm_cols(void) {
#if defined(_WIN32)
  CONSOLE_SCREEN_BUFFER_INFO info;
  if (GetConsoleScreenBufferInfo(GetStdHandle(STD_ERROR_HANDLE), &info)) {
    return info.srWindow.Right - info.srWindow.Left + 1;
  }
  return DEFAULT_COLS;
#else
  struct winsize ws;
  if (ioctl(STDERR_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
    return (int)ws.ws_col;
  }
  return DEFAULT_COLS;
#endif
}

void rawterm_flush_input(void) {
  if (!stdin_is_tty()) {
    return;
  }
#if defined(_WIN32)
  FlushConsoleInputBuffer(GetStdHandle(STD_INPUT_HANDLE));
#else
  tcflush(STDIN_FILENO, TCIFLUSH);
#endif
}

bool stdin_is_tty(void) {
#if defined(_WIN32)
  return _isatty(_fileno(stdin)) != 0;
#else
  return isatty(fileno(stdin)) != 0;
#endif
}

bool stdout_is_tty(void) {
#if defined(_WIN32)
  return _isatty(_fileno(stdout)) != 0;
#else
  return isatty(fileno(stdout)) != 0;
#endif
}

bool stderr_is_tty(void) {
#if defined(_WIN32)
  return _isatty(_fileno(stderr)) != 0;
#else
  return isatty(fileno(stderr)) != 0;
#endif
}

bool stderr_supports_ansi(void) {
  if (!stderr_is_tty()) {
    return false;
  }
  const char* term = getenv("TERM");
  return !(term && strcmp(term, "dumb") == 0);
}
