#include "strutil.h"

#include <stdlib.h>
#include <string.h>

char* dup_str(const char* s) {
  size_t n = strlen(s) + 1;
  char* copy = malloc(n);
  if (!copy) {
    return NULL;
  }
  memcpy(copy, s, n);
  return copy;
}

static char to_lower_ascii(char c) {
  if (c >= 'A' && c <= 'Z') {
    return (char)(c - 'A' + 'a');
  }
  return c;
}

int ci_eq_n(const char* a, const char* b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (to_lower_ascii(a[i]) != to_lower_ascii(b[i])) {
      return 0;
    }
  }
  return 1;
}

int str_eq_ci(const char* a, const char* b) {
  while (*a && *b) {
    if (to_lower_ascii(*a) != to_lower_ascii(*b)) {
      return 0;
    }
    a++;
    b++;
  }
  return *a == '\0' && *b == '\0';
}

int str_contains_ci(const char* haystack, const char* needle) {
  size_t needle_len = strlen(needle);
  if (needle_len == 0) {
    return 1;
  }
  for (const char* h = haystack; *h; h++) {
    size_t i = 0;
    while (i < needle_len && h[i] &&
           to_lower_ascii(h[i]) == to_lower_ascii(needle[i])) {
      i++;
    }
    if (i == needle_len) {
      return 1;
    }
  }
  return 0;
}

void* find_bytes(const void* haystack, size_t haystack_len, const void* needle,
                 size_t needle_len) {
  if (needle_len == 0 || needle_len > haystack_len) {
    return NULL;
  }
  const unsigned char* h = haystack;
  const unsigned char* n = needle;
  size_t last = haystack_len - needle_len;
  for (size_t i = 0; i <= last; i++) {
    if (memcmp(h + i, n, needle_len) == 0) {
      return (void*)(h + i);
    }
  }
  return NULL;
}

static size_t utf8_decode(const unsigned char* s, unsigned int* cp) {
  unsigned char lead = s[0];
  size_t len;
  unsigned int value;
  unsigned int minimum;
  if (lead < 0x80) {
    *cp = lead;
    return 1;
  }
  if (lead >= 0xC2 && lead <= 0xDF) {
    len = 2;
    value = (unsigned int)(lead & 0x1F);
    minimum = 0x80;
  } else if ((lead & 0xF0) == 0xE0) {
    len = 3;
    value = (unsigned int)(lead & 0x0F);
    minimum = 0x800;
  } else if (lead >= 0xF0 && lead <= 0xF4) {
    len = 4;
    value = (unsigned int)(lead & 0x07);
    minimum = 0x10000;
  } else {
    return 0;
  }
  for (size_t i = 1; i < len; i++) {
    if ((s[i] & 0xC0) != 0x80) {
      return 0;
    }
    value = (value << 6) | (unsigned int)(s[i] & 0x3F);
  }
  if (value < minimum || value > 0x10FFFF ||
      (value >= 0xD800 && value <= 0xDFFF)) {
    return 0;
  }
  *cp = value;
  return len;
}

static int codepoint_width(unsigned int cp) {
  if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) {
    return -1;
  }
  if (cp == 0x2028 || cp == 0x2029 || (cp >= 0x202A && cp <= 0x202E) ||
      (cp >= 0x2066 && cp <= 0x2069)) {
    return -1;
  }
  if ((cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x200B && cp <= 0x200F) ||
      (cp >= 0x20D0 && cp <= 0x20FF) || (cp >= 0xFE00 && cp <= 0xFE0F) ||
      cp == 0xFEFF) {
    return 0;
  }
  if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
      (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
      (cp >= 0xFE30 && cp <= 0xFE6F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
      (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1FAFF) ||
      (cp >= 0x20000 && cp <= 0x3FFFD)) {
    return 2;
  }
  return 1;
}

size_t str_display_copy(char* dst, size_t cap, const char* src, size_t max_cols,
                        bool* truncated) {
  if (truncated) {
    *truncated = false;
  }
  if (cap == 0) {
    return 0;
  }
  size_t written = 0;
  size_t cols = 0;
  const unsigned char* s = (const unsigned char*)(src ? src : "");
  while (*s) {
    unsigned int cp = 0;
    size_t len = utf8_decode(s, &cp);
    char replacement = '\0';
    size_t out_len = len;
    int width = 1;
    if (len == 0) {
      replacement = '?';
      len = 1;
      out_len = 1;
    } else {
      width = codepoint_width(cp);
      if (width < 0) {
        replacement = ' ';
        width = 1;
        out_len = 1;
      }
    }
    if (cols + (size_t)width > max_cols || written + out_len + 1 > cap) {
      if (truncated) {
        *truncated = true;
      }
      break;
    }
    if (replacement) {
      dst[written] = replacement;
    } else {
      memcpy(dst + written, s, out_len);
    }
    written += out_len;
    cols += (size_t)width;
    s += len;
  }
  dst[written] = '\0';
  return written;
}

size_t str_display_cols(const char* s) {
  size_t cols = 0;
  const unsigned char* p = (const unsigned char*)(s ? s : "");
  while (*p) {
    unsigned int cp = 0;
    size_t len = utf8_decode(p, &cp);
    if (len == 0) {
      cols++;
      p++;
      continue;
    }
    int width = codepoint_width(cp);
    cols += width < 0 ? 1 : (size_t)width;
    p += len;
  }
  return cols;
}
