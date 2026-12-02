#include "interrupt.h"

#include <signal.h>

static volatile sig_atomic_t interrupted = 0;

static void handle_signal(int signum) {
  interrupted = 1;
  signal(signum, SIG_DFL);
}

void interrupt_install(void) {
  signal(SIGINT, handle_signal);
  signal(SIGTERM, handle_signal);
}

int interrupt_requested(void) { return interrupted != 0; }
