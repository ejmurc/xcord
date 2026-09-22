#include "select.h"
#include "common/rawterm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <conio.h>
#endif

typedef enum {
    KEY_UP,
    KEY_DOWN,
    KEY_SPACE,
    KEY_ENTER,
    KEY_CANCEL,
    KEY_OTHER,
} key_t;

static key_t read_key(void) {
#ifdef _WIN32
    int ch = _getch();
    if (ch == 0 || ch == 0xE0) {
        int ch2 = _getch();
        if (ch2 == 72) {
            return KEY_UP;
        }
        if (ch2 == 80) {
            return KEY_DOWN;
        }
        return KEY_OTHER;
    }
    if (ch == ' ') {
        return KEY_SPACE;
    }
    if (ch == '\r' || ch == '\n') {
        return KEY_ENTER;
    }
    if (ch == 3 || ch == 27 || ch == 'q') {
        return KEY_CANCEL;
    }
    return KEY_OTHER;
#else
    int ch = getchar();
    if (ch == EOF) {
        return KEY_CANCEL;
    }
    if (ch == 27) {
        int ch2 = getchar();
        if (ch2 == '[') {
            int ch3 = getchar();
            if (ch3 == 'A') {
                return KEY_UP;
            }
            if (ch3 == 'B') {
                return KEY_DOWN;
            }
            return KEY_OTHER;
        }
        return KEY_CANCEL;
    }
    if (ch == ' ') {
        return KEY_SPACE;
    }
    if (ch == '\r' || ch == '\n') {
        return KEY_ENTER;
    }
    if (ch == 3 || ch == 'q') {
        return KEY_CANCEL;
    }
    return KEY_OTHER;
#endif
}

static void render(const char *title, SelectItem *items, size_t count,
                   size_t cursor, int first_draw) {
    if (!first_draw) {
        printf("\x1b[%zuA", count + 2);
    }
    printf("\x1b[2K\r%s\n", title);
    printf(
        "\x1b[2K\r(space: toggle, enter: confirm, up/down: move, q: cancel)\n");
    for (size_t i = 0; i < count; i++) {
        printf("\x1b[2K\r%s [%s] %s\n", i == cursor ? ">" : " ",
               items[i].selected ? "x" : " ", items[i].label);
    }
    fflush(stdout);
}

static void fallback_multiselect(const char *title, SelectItem *items,
                                 size_t count) {
    printf("%s\n", title);
    printf("(non-interactive input detected - type numbers separated by "
           "commas, 'all', or leave blank for none)\n");
    for (size_t i = 0; i < count; i++) {
        printf("  %zu) %s\n", i + 1, items[i].label);
    }
    printf("> ");
    fflush(stdout);
    size_t capacity = 128;
    size_t length = 0;
    char *line = malloc(capacity);
    if (!line) {
        return;
    }
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF) {
        if (length + 1 >= capacity) {
            capacity *= 2;
            char *tmp = realloc(line, capacity);
            if (!tmp) {
                free(line);
                return;
            }
            line = tmp;
        }
        line[length++] = (char)ch;
    }
    line[length] = '\0';
    if (length == 0) {
        free(line);
        return;
    }
    for (char *p = line; *p; p++) {
        if (*p >= 'A' && *p <= 'Z') {
            *p = (char)(*p - 'A' + 'a');
        }
    }
    if (strstr(line, "all")) {
        for (size_t i = 0; i < count; i++) {
            items[i].selected = 1;
        }
        free(line);
        return;
    }
    char *token = strtok(line, ",");
    while (token) {
        long idx = strtol(token, NULL, 10);
        if (idx >= 1 && (size_t)idx <= count) {
            items[(size_t)idx - 1].selected = 1;
        }
        token = strtok(NULL, ",");
    }
    free(line);
}

int interactive_multiselect(const char *title, SelectItem *items,
                            size_t count) {
    if (count == 0) {
        return 0;
    }
    if (!stdin_is_tty() || !stdout_is_tty()) {
        fallback_multiselect(title, items, count);
        return 0;
    }
    if (!rawterm_enable(true)) {
        fallback_multiselect(title, items, count);
        return 0;
    }
    size_t cursor = 0;
    render(title, items, count, cursor, 1);
    for (;;) {
        key_t key = read_key();
        if (key == KEY_UP) {
            cursor = cursor == 0 ? count - 1 : cursor - 1;
        } else if (key == KEY_DOWN) {
            cursor = cursor == count - 1 ? 0 : cursor + 1;
        } else if (key == KEY_SPACE) {
            items[cursor].selected = !items[cursor].selected;
        } else if (key == KEY_ENTER) {
            rawterm_disable();
            return 0;
        } else if (key == KEY_CANCEL) {
            rawterm_disable();
            return -1;
        }
        render(title, items, count, cursor, 0);
    }
}
