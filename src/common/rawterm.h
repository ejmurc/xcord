#ifndef XCORD_COMMON_RAWTERM_H_
#define XCORD_COMMON_RAWTERM_H_
#include <stdbool.h>

int rawterm_enable(bool disable_line_buffering);
void rawterm_disable(void);
bool stdin_is_tty(void);
bool stdout_is_tty(void);

#endif
