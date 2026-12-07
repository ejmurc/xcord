#ifndef XCORD_COMMON_STRUTIL_H_
#define XCORD_COMMON_STRUTIL_H_
#include <stdbool.h>
#include <stddef.h>

char* dup_str(const char* s);
int ci_eq_n(const char* a, const char* b, size_t n);
int str_eq_ci(const char* a, const char* b);
int str_contains_ci(const char* haystack, const char* needle);
size_t str_display_copy(char* dst, size_t cap, const char* src, size_t max_cols,
                        bool* truncated);
size_t str_display_cols(const char* s);
void* find_bytes(const void* haystack, size_t haystack_len, const void* needle,
                 size_t needle_len);

#endif
