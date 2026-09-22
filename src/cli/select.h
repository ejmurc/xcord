#pragma once
#include <stddef.h>

typedef struct {
    char *label;
    int selected;
} SelectItem;

int interactive_multiselect(const char *title, SelectItem *items, size_t count);
