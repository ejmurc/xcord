#include "tty.h"
#include "rawterm.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <conio.h>
#endif
char *get_password(void) {
    size_t capacity = 64;
    size_t length = 0;
    int ch;
    char *password = malloc(capacity);
    if (!password)
        return NULL;
    fflush(stdout);
#ifdef _WIN32
    while ((ch = _getch()) != '\r') {
        if (ch == 0 || ch == 0xE0) {
            _getch();
            continue;
        }
        if (ch == 8) {
            if (length > 0)
                length--;
        } else if (ch >= 32) {
            if (length >= capacity - 1) {
                capacity *= 2;
                char *temp = realloc(password, capacity);
                if (!temp) {
                    free(password);
                    return NULL;
                }
                password = temp;
            }
            password[length++] = (char)ch;
        }
    }
#else
    int is_tty = rawterm_enable(false);
    while ((ch = getchar()) != '\n' && ch != EOF) {
        if (length >= capacity - 1) {
            capacity *= 2;
            char *temp = realloc(password, capacity);
            if (!temp) {
                if (is_tty) {
                    rawterm_disable();
                }
                free(password);
                return NULL;
            }
            password = temp;
        }
        password[length++] = (char)ch;
    }
    if (is_tty) {
        rawterm_disable();
    }
#endif
    password[length] = '\0';
    printf("\n");
    return password;
}
char *read_line(const char *prompt) {
    if (prompt) {
        printf("%s", prompt);
        fflush(stdout);
    }
    size_t capacity = 64;
    size_t length = 0;
    char *buf = malloc(capacity);
    if (!buf) {
        return NULL;
    }
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) {
        if (length + 1 >= capacity) {
            capacity *= 2;
            char *tmp = realloc(buf, capacity);
            if (!tmp) {
                free(buf);
                return NULL;
            }
            buf = tmp;
        }
        buf[length++] = (char)ch;
    }
    if (ch == EOF && length == 0) {
        free(buf);
        return NULL;
    }
    buf[length] = '\0';
    return buf;
}
void flush_stdin(void) {
    int c;
    while ((c = getchar()) != '\n' && c != EOF)
        ;
}
