#include "filters.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "scope.h"
#include "ui.h"

#define DISCORD_EPOCH_MS 1420070400000LL

static const char* const kHasValues[] = {"image", "sound",   "video",
                                         "file",  "sticker", "embed",
                                         "link",  "poll",    "snapshot"};

#define MS_PER_SECOND 1000LL
#define MS_PER_MINUTE (60LL * MS_PER_SECOND)
#define MS_PER_HOUR (60LL * MS_PER_MINUTE)
#define MS_PER_DAY (24LL * MS_PER_HOUR)
// Anything longer than this (about 31,700 years) is a typo, not an age.
#define MAX_DURATION_MS 1e15

static const struct {
  const char* name;
  long long unit_ms;
} kDurationUnits[] = {
    {"s", MS_PER_SECOND},        {"sec", MS_PER_SECOND},
    {"secs", MS_PER_SECOND},     {"second", MS_PER_SECOND},
    {"seconds", MS_PER_SECOND},  {"m", MS_PER_MINUTE},
    {"min", MS_PER_MINUTE},      {"mins", MS_PER_MINUTE},
    {"minute", MS_PER_MINUTE},   {"minutes", MS_PER_MINUTE},
    {"h", MS_PER_HOUR},          {"hr", MS_PER_HOUR},
    {"hrs", MS_PER_HOUR},        {"hour", MS_PER_HOUR},
    {"hours", MS_PER_HOUR},      {"d", MS_PER_DAY},
    {"day", MS_PER_DAY},         {"days", MS_PER_DAY},
    {"w", 7 * MS_PER_DAY},       {"wk", 7 * MS_PER_DAY},
    {"wks", 7 * MS_PER_DAY},     {"week", 7 * MS_PER_DAY},
    {"weeks", 7 * MS_PER_DAY},   {"mo", 30 * MS_PER_DAY},
    {"month", 30 * MS_PER_DAY},  {"months", 30 * MS_PER_DAY},
    {"y", 365 * MS_PER_DAY},     {"yr", 365 * MS_PER_DAY},
    {"yrs", 365 * MS_PER_DAY},   {"year", 365 * MS_PER_DAY},
    {"years", 365 * MS_PER_DAY},
};

static bool word_is(const char* word, size_t len, const char* name) {
  if (strlen(name) != len) {
    return false;
  }
  for (size_t i = 0; i < len; i++) {
    if (tolower((unsigned char)word[i]) != name[i]) {
      return false;
    }
  }
  return true;
}

static bool scale_duration(double value, long long unit_ms, long long* out_ms) {
  double total = value * (double)unit_ms;
  if (!isfinite(total) || total < 0 || total > MAX_DURATION_MS) {
    return false;
  }
  *out_ms = (long long)total;
  return true;
}

static const char* skip_space(const char* s) {
  while (isspace((unsigned char)*s)) {
    s++;
  }
  return s;
}

bool filters_parse_duration_ms(const char* s, long long* out_ms) {
  if (!s) {
    return false;
  }
  s = skip_space(s);
  char* end = NULL;
  double value = strtod(s, &end);
  if (end == s || !isfinite(value) || value < 0) {
    return false;
  }
  const char* word = skip_space(end);
  const char* word_end = word;
  while (isalpha((unsigned char)*word_end)) {
    word_end++;
  }
  size_t word_len = (size_t)(word_end - word);
  if (word_len == 0 || *skip_space(word_end) != '\0') {
    return false;
  }
  for (size_t i = 0; i < sizeof(kDurationUnits) / sizeof(kDurationUnits[0]);
       i++) {
    if (word_is(word, word_len, kDurationUnits[i].name)) {
      return scale_duration(value, kDurationUnits[i].unit_ms, out_ms);
    }
  }
  return false;
}

bool filters_parse_age_ms(const char* s, long long* out_ms) {
  if (filters_parse_duration_ms(s, out_ms)) {
    return true;
  }
  if (!s) {
    return false;
  }
  s = skip_space(s);
  char* end = NULL;
  double days = strtod(s, &end);
  if (end == s || !isfinite(days) || days < 0 || *skip_space(end) != '\0') {
    return false;
  }
  return scale_duration(days, MS_PER_DAY, out_ms);
}

bool filters_snowflake_date(const char* id, char* buf, size_t cap) {
  if (!id || !*id) {
    return false;
  }
  char* end = NULL;
  errno = 0;
  unsigned long long snowflake = strtoull(id, &end, 10);
  if (*end != '\0' || errno == ERANGE) {
    return false;
  }
  time_t seconds =
      (time_t)(((snowflake >> 22) + (unsigned long long)DISCORD_EPOCH_MS) /
               1000);
  struct tm tm_buf;
#if defined(_WIN32)
  localtime_s(&tm_buf, &seconds);
#else
  localtime_r(&seconds, &tm_buf);
#endif
  return strftime(buf, cap, "%Y-%m-%d", &tm_buf) > 0;
}

char* filters_snowflake_ago(long long ms_ago) {
  long long now_ms = (long long)time(NULL) * 1000;
  long long cutoff_discord_ms = now_ms - ms_ago - DISCORD_EPOCH_MS;
  if (cutoff_discord_ms < 0) {
    cutoff_discord_ms = 0;
  }
  unsigned long long snowflake = (unsigned long long)cutoff_discord_ms << 22;
  int needed = snprintf(NULL, 0, "%llu", snowflake);
  if (needed < 0) {
    return NULL;
  }
  char* out = malloc((size_t)needed + 1);
  if (!out) {
    return NULL;
  }
  snprintf(out, (size_t)needed + 1, "%llu", snowflake);
  return out;
}

static char** split_csv(const char* s, size_t* out_count) {
  size_t count = 1;
  for (const char* p = s; *p; p++) {
    if (*p == ',') {
      count++;
    }
  }
  char** tokens = calloc(count, sizeof(char*));
  if (!tokens) {
    return NULL;
  }
  size_t idx = 0;
  const char* start = s;
  for (const char* p = s;; p++) {
    if (*p == ',' || *p == '\0') {
      size_t len = (size_t)(p - start);
      char* tok = malloc(len + 1);
      if (!tok) {
        for (size_t i = 0; i < idx; i++) {
          free(tokens[i]);
        }
        free(tokens);
        return NULL;
      }
      memcpy(tok, start, len);
      tok[len] = '\0';
      tokens[idx++] = tok;
      if (*p == '\0') {
        break;
      }
      start = p + 1;
    }
  }
  *out_count = idx;
  return tokens;
}

static void free_tokens(char** tokens, size_t count) {
  for (size_t i = 0; i < count; i++) {
    free(tokens[i]);
  }
  free(tokens);
}

static bool is_valid_has(const char* token) {
  if (*token == '-') {
    token++;
  }
  for (size_t i = 0; i < sizeof(kHasValues) / sizeof(kHasValues[0]); i++) {
    if (strcmp(token, kHasValues[i]) == 0) {
      return true;
    }
  }
  return false;
}

bool filters_validate_authors(const char* csv) {
  size_t count = 0;
  char** tokens = split_csv(csv, &count);
  if (!tokens) {
    return false;
  }
  bool ok = true;
  for (size_t i = 0; i < count && ok; i++) {
    if (!scope_is_snowflake(tokens[i])) {
      ui_error("--author must be a numeric user id (invalid: %s)", tokens[i]);
      ok = false;
    }
  }
  free_tokens(tokens, count);
  return ok;
}

bool filters_validate_has(const char* csv) {
  size_t count = 0;
  char** tokens = split_csv(csv, &count);
  if (!tokens) {
    return false;
  }
  bool ok = true;
  for (size_t i = 0; i < count && ok; i++) {
    if (!is_valid_has(tokens[i])) {
      ui_error(
          "--has must be one of image|sound|video|file|sticker|embed|link|"
          "poll|snapshot, optionally prefixed with - (invalid: %s)",
          tokens[i]);
      ok = false;
    }
  }
  free_tokens(tokens, count);
  return ok;
}

bool filters_build(const char* content, const char* authors_csv,
                   const char* has_csv, const char* max_id, const char* min_id,
                   int offset, bool newest_first, BuiltFilters* out) {
  memset(out, 0, sizeof(*out));
  if (authors_csv && *authors_csv) {
    out->author_tokens = split_csv(authors_csv, &out->author_count);
    if (!out->author_tokens) {
      return false;
    }
  }
  if (has_csv && *has_csv) {
    out->has_tokens = split_csv(has_csv, &out->has_count);
    if (!out->has_tokens) {
      filters_free(out);
      return false;
    }
  }
  out->params.content = content;
  out->params.author_ids = (const char* const*)out->author_tokens;
  out->params.author_id_count = out->author_count;
  out->params.has = (const char* const*)out->has_tokens;
  out->params.has_count = out->has_count;
  out->params.max_id = max_id;
  out->params.min_id = min_id;
  out->params.offset = offset;
  out->params.include_nsfw = true;
  out->params.sort_by = "timestamp";
  out->params.sort_order = newest_first ? "desc" : "asc";
  return true;
}

void filters_free(BuiltFilters* filters) {
  free_tokens(filters->author_tokens, filters->author_count);
  free_tokens(filters->has_tokens, filters->has_count);
  memset(filters, 0, sizeof(*filters));
}

int snowflake_compare(const char* a, const char* b) {
  while (*a == '0' && a[1]) {
    a++;
  }
  while (*b == '0' && b[1]) {
    b++;
  }
  size_t len_a = strlen(a);
  size_t len_b = strlen(b);
  if (len_a != len_b) {
    return len_a < len_b ? -1 : 1;
  }
  int cmp = strcmp(a, b);
  return cmp < 0 ? -1 : (cmp > 0 ? 1 : 0);
}

bool csv_contains(const char* csv, const char* value) {
  if (!csv || !value) {
    return false;
  }
  size_t count = 0;
  char** tokens = split_csv(csv, &count);
  if (!tokens) {
    return false;
  }
  bool found = false;
  for (size_t i = 0; i < count && !found; i++) {
    found = strcmp(tokens[i], value) == 0;
  }
  free_tokens(tokens, count);
  return found;
}
