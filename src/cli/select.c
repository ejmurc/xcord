#include "select.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/rawterm.h"
#include "common/strbuf.h"
#include "common/strutil.h"
#ifdef _WIN32
#include <conio.h>
#else
#include <errno.h>
#include <poll.h>
#include <unistd.h>
#endif

#define FRAME_OVERHEAD 5
#define MIN_VIEWPORT 3
#define LABEL_CAP 1024
#define LABEL_MARGIN 8
#define MIN_LABEL_COLS 8
#define ESC_TIMEOUT_MS 25
#define CSI_MAX_BYTES 16
#define PARAM_MAX 1000
#define READ_TIMEOUT (-2)
#define SYNC_BEGIN "\x1b[?2026h"
#define SYNC_END "\x1b[?2026l"

typedef enum {
  KEY_UP,
  KEY_DOWN,
  KEY_PAGE_UP,
  KEY_PAGE_DOWN,
  KEY_HOME,
  KEY_END,
  KEY_SPACE,
  KEY_ENTER,
  KEY_CANCEL,
  KEY_OTHER,
} Key;

#ifndef _WIN32
static int read_byte(int timeout_ms) {
  if (timeout_ms >= 0) {
    struct pollfd pfd = {.fd = STDIN_FILENO, .events = POLLIN};
    int ready;
    do {
      ready = poll(&pfd, 1, timeout_ms);
    } while (ready < 0 && errno == EINTR);
    if (ready <= 0) {
      return READ_TIMEOUT;
    }
  }
  unsigned char byte;
  ssize_t got;
  do {
    got = read(STDIN_FILENO, &byte, 1);
  } while (got < 0 && errno == EINTR);
  return got == 1 ? byte : EOF;
}

static Key key_from_final(int final, int param) {
  switch (final) {
    case 'A':
      return KEY_UP;
    case 'B':
      return KEY_DOWN;
    case 'H':
      return KEY_HOME;
    case 'F':
      return KEY_END;
    case '~':
      switch (param) {
        case 1:
        case 7:
          return KEY_HOME;
        case 4:
        case 8:
          return KEY_END;
        case 5:
          return KEY_PAGE_UP;
        case 6:
          return KEY_PAGE_DOWN;
        default:
          return KEY_OTHER;
      }
    default:
      return KEY_OTHER;
  }
}

static Key read_escape(void) {
  int ch = read_byte(ESC_TIMEOUT_MS);
  if (ch == READ_TIMEOUT || ch == EOF) {
    return KEY_CANCEL;
  }
  if (ch == 'O') {
    return key_from_final(read_byte(ESC_TIMEOUT_MS), 0);
  }
  if (ch != '[') {
    return KEY_OTHER;
  }
  int param = 0;
  bool in_first_param = true;
  for (int i = 0; i < CSI_MAX_BYTES; i++) {
    ch = read_byte(ESC_TIMEOUT_MS);
    if (ch >= '0' && ch <= '9') {
      if (in_first_param && param < PARAM_MAX) {
        param = param * 10 + (ch - '0');
      }
    } else if (ch >= 0x20 && ch <= 0x3F) {
      in_first_param = false;
    } else if (ch >= 0x40 && ch <= 0x7E) {
      return key_from_final(ch, param);
    } else {
      return KEY_OTHER;
    }
  }
  return KEY_OTHER;
}
#endif

static Key read_key(void) {
#ifdef _WIN32
  int ch = _getch();
  if (ch == 0 || ch == 0xE0) {
    int ch2 = _getch();
    switch (ch2) {
      case 72:
        return KEY_UP;
      case 80:
        return KEY_DOWN;
      case 73:
        return KEY_PAGE_UP;
      case 81:
        return KEY_PAGE_DOWN;
      case 71:
        return KEY_HOME;
      case 79:
        return KEY_END;
      default:
        return KEY_OTHER;
    }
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
  int ch = read_byte(-1);
  if (ch == EOF) {
    return KEY_CANCEL;
  }
  if (ch == 27) {
    return read_escape();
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

typedef struct {
  size_t cursor;
  size_t top;
  size_t drawn;
} ViewState;

static size_t viewport_size(size_t count) {
  int rows = rawterm_rows();
  size_t available = rows > FRAME_OVERHEAD + MIN_VIEWPORT
                         ? (size_t)(rows - FRAME_OVERHEAD)
                         : MIN_VIEWPORT;
  return count < available ? count : available;
}

static void scroll_into_view(ViewState* view, size_t count, size_t viewport) {
  if (view->cursor < view->top) {
    view->top = view->cursor;
  } else if (view->cursor >= view->top + viewport) {
    view->top = view->cursor - viewport + 1;
  }
  if (view->top + viewport > count) {
    view->top = count - viewport;
  }
}

static void fit_cols(char* dst, size_t cap, const char* src, size_t limit) {
  bool truncated = false;
  str_display_copy(dst, cap, src, limit, &truncated);
  if (truncated && limit > 3) {
    size_t used = str_display_copy(dst, cap, src, limit - 3, NULL);
    if (used + 4 <= cap) {
      memcpy(dst + used, "...", 4);
    }
  }
}

static size_t terminal_cols(size_t margin) {
  int cols = rawterm_cols();
  return cols > (int)(margin + MIN_LABEL_COLS) ? (size_t)cols - margin
                                               : MIN_LABEL_COLS;
}

static void render(const char* title, const SelectItem* items, size_t count,
                   ViewState* view) {
  size_t viewport = viewport_size(count);
  int scrolling = count > viewport;
  scroll_into_view(view, count, viewport);
  strbuf_t frame = {0};
  strbuf_appendf(&frame, SYNC_BEGIN);
  if (view->drawn > 0) {
    strbuf_appendf(&frame, "\x1b[%zuA", view->drawn);
  }
  size_t lines = 2;
  char head[LABEL_CAP];
  fit_cols(head, sizeof(head), title, terminal_cols(1));
  strbuf_appendf(&frame, "\r%s\x1b[K\n", head);
  fit_cols(head, sizeof(head),
           "(space: toggle, enter: confirm, arrows/pgup/pgdn: move, q: cancel)",
           terminal_cols(1));
  strbuf_appendf(&frame, "\r%s\x1b[K\n", head);
  if (scrolling) {
    if (view->top > 0) {
      strbuf_appendf(&frame, "\r  ... %zu more above\x1b[K\n", view->top);
    } else {
      strbuf_appendf(&frame, "\r\x1b[K\n");
    }
    lines++;
  }
  for (size_t i = view->top; i < view->top + viewport; i++) {
    char label[LABEL_CAP];
    fit_cols(label, sizeof(label), items[i].label, terminal_cols(LABEL_MARGIN));
    strbuf_appendf(&frame, "\r%s [%s] %s\x1b[K\n",
                   i == view->cursor ? ">" : " ", items[i].selected ? "x" : " ",
                   label);
    lines++;
  }
  if (scrolling) {
    size_t below = count - (view->top + viewport);
    if (below > 0) {
      strbuf_appendf(&frame, "\r  ... %zu more below\x1b[K\n", below);
    } else {
      strbuf_appendf(&frame, "\r\x1b[K\n");
    }
    lines++;
  }
  strbuf_appendf(&frame, "\x1b[J" SYNC_END);
  view->drawn = lines;
  if (frame.data) {
    fwrite(frame.data, 1, frame.size, stderr);
  }
  fflush(stderr);
  strbuf_free(&frame);
}

static void fallback_multiselect(const char* title, SelectItem* items,
                                 size_t count) {
  fprintf(stderr, "%s\n", title);
  fprintf(stderr,
          "(non-interactive input detected - type numbers separated by "
          "commas, 'all', or leave blank for none)\n");
  for (size_t i = 0; i < count; i++) {
    char label[LABEL_CAP];
    str_display_copy(label, sizeof(label), items[i].label, LABEL_CAP, NULL);
    fprintf(stderr, "  %zu) %s\n", i + 1, label);
  }
  fprintf(stderr, "> ");
  fflush(stderr);
  size_t capacity = 128;
  size_t length = 0;
  char* line = malloc(capacity);
  if (!line) {
    return;
  }
  int ch;
  while ((ch = getchar()) != '\n' && ch != EOF) {
    if (length + 1 >= capacity) {
      capacity *= 2;
      char* tmp = realloc(line, capacity);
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
  for (char* p = line; *p; p++) {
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
  char* token = strtok(line, ",");
  while (token) {
    long idx = strtol(token, NULL, 10);
    if (idx >= 1 && (size_t)idx <= count) {
      items[(size_t)idx - 1].selected = 1;
    }
    token = strtok(NULL, ",");
  }
  free(line);
}

int interactive_multiselect(const char* title, SelectItem* items,
                            size_t count) {
  if (count == 0) {
    return 0;
  }
  if (!stdin_is_tty() || !stderr_supports_ansi()) {
    fallback_multiselect(title, items, count);
    return 0;
  }
  if (!rawterm_enable(true)) {
    fallback_multiselect(title, items, count);
    return 0;
  }
  ViewState view = {0, 0, 0};
  render(title, items, count, &view);
  for (;;) {
    Key key = read_key();
    size_t page = viewport_size(count);
    if (key == KEY_UP) {
      view.cursor = view.cursor == 0 ? count - 1 : view.cursor - 1;
    } else if (key == KEY_DOWN) {
      view.cursor = view.cursor == count - 1 ? 0 : view.cursor + 1;
    } else if (key == KEY_PAGE_UP) {
      view.cursor = view.cursor > page ? view.cursor - page : 0;
    } else if (key == KEY_PAGE_DOWN) {
      view.cursor = view.cursor + page < count ? view.cursor + page : count - 1;
    } else if (key == KEY_HOME) {
      view.cursor = 0;
    } else if (key == KEY_END) {
      view.cursor = count - 1;
    } else if (key == KEY_SPACE) {
      items[view.cursor].selected = !items[view.cursor].selected;
    } else if (key == KEY_ENTER) {
      rawterm_disable();
      return 0;
    } else if (key == KEY_CANCEL) {
      rawterm_disable();
      return -1;
    }
    render(title, items, count, &view);
  }
}
