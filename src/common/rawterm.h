#pragma once
#include <stdbool.h>

int rawterm_enable(bool disable_line_buffering);
void rawterm_disable(void);
bool stdin_is_tty(void);
bool stdout_is_tty(void);
