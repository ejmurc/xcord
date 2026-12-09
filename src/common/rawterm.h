#ifndef XCORD_COMMON_RAWTERM_H_
#define XCORD_COMMON_RAWTERM_H_
#include <stdbool.h>

int rawterm_enable(bool disable_line_buffering);
void rawterm_disable(void);
int rawterm_rows(void);
int rawterm_cols(void);
void rawterm_flush_input(void);
bool stdin_is_tty(void);
bool stdout_is_tty(void);
bool stderr_is_tty(void);
/* stderr is a terminal that understands ANSI (i.e. not TERM=dumb). */
bool stderr_supports_ansi(void);

#endif
