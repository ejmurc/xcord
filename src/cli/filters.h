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

// Parses a length of time such as "30d", "12 hours", "6 months" or "1 year".
// A number and a unit are both required; anything after the unit is an error.
// A month is 30 days and a year is 365 days.
bool filters_parse_duration_ms(const char* s, long long* out_ms);
// Like filters_parse_duration_ms, but a bare number counts as days ("90").
bool filters_parse_age_ms(const char* s, long long* out_ms);
char* filters_snowflake_ago(long long ms_ago);
// Writes the local calendar date (YYYY-MM-DD) a snowflake was created on.
bool filters_snowflake_date(const char* id, char* buf, size_t cap);
bool filters_validate_authors(const char* csv);
bool filters_validate_has(const char* csv);
bool filters_build(const char* content, const char* authors_csv,
                   const char* has_csv, const char* max_id, const char* min_id,
                   int offset, bool newest_first, BuiltFilters* out);
void filters_free(BuiltFilters* filters);
int snowflake_compare(const char* a, const char* b);
bool csv_contains(const char* csv, const char* value);

#endif
