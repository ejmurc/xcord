#ifndef XCORD_CLI_FILTERS_H_
#define XCORD_CLI_FILTERS_H_

#include <stdbool.h>
#include <stddef.h>

#include "discord/discord.h"

typedef struct {
  DiscordSearchParams params;
  char** author_tokens;
  size_t author_count;
  char** has_tokens;
  size_t has_count;
} BuiltFilters;

bool filters_parse_duration_ms(const char* s, long long* out_ms);
char* filters_snowflake_ago(long long ms_ago);
bool filters_validate_authors(const char* csv);
bool filters_validate_has(const char* csv);
bool filters_build(const char* content, const char* authors_csv,
                   const char* has_csv, const char* max_id, const char* min_id,
                   int offset, bool newest_first, BuiltFilters* out);
void filters_free(BuiltFilters* filters);
int snowflake_compare(const char* a, const char* b);
bool csv_contains(const char* csv, const char* value);

#endif
