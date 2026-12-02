#ifndef XCORD_CLI_SELECT_H_
#define XCORD_CLI_SELECT_H_
#include <stddef.h>

typedef struct {
  char* label;
  int selected;
} SelectItem;

int interactive_multiselect(const char* title, SelectItem* items, size_t count);

#endif
