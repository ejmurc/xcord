#include "rawterm.h"
#include <stdio.h>
#if defined(_WIN32)
#include <io.h>
#else
#include <signal.h>
#include <termios.h>
#include <unistd.h>
static struct termios g_oldt;
static volatile sig_atomic_t g_restore = 0;
static void restore_terminal(int sig) {
    if (g_restore)
        tcsetattr(STDIN_FILENO, TCSANOW, &g_oldt);
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif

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
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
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
        g_restore = 0;
    }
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
