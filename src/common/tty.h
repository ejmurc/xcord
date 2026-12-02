#ifndef XCORD_COMMON_TTY_H_
#define XCORD_COMMON_TTY_H_

char* get_password(void);
char* read_line(const char* prompt);
void flush_stdin(void);

#endif
