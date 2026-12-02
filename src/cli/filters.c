#include "filters.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "scope.h"

#define DISCORD_EPOCH_MS 1420070400000LL

static const char* const kHasValues[] = {"image", "sound",   "video",
                                         "file",  "sticker", "embed",
                                         "link",  "poll",    "snapshot"};

bool filters_parse_duration_ms(const char* s, long long* out_ms) {
  if (!s || !*s) {
    return false;
  }
  char* end = NULL;
  double value = strtod(s, &end);
  if (end == s || value < 0) {
    return false;
  }
  long long unit_ms;
  switch (*end) {
    case 's':
      unit_ms = 1000;
      break;
    case 'm':
      unit_ms = 60LL * 1000;
      break;
    case 'h':
      unit_ms = 3600LL * 1000;
      break;
    case 'd':
      unit_ms = 86400LL * 1000;
      break;
    case 'w':
      unit_ms = 7LL * 86400 * 1000;
      break;
    default:
      return false;
  }
  *out_ms = (long long)(value * (double)unit_ms);
  return true;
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
      fprintf(stderr, "--author must be a numeric user id (invalid: %s)\n",
              tokens[i]);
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
      fprintf(stderr,
              "--has must be one of image|sound|video|file|sticker|embed|link|"
              "poll|snapshot, optionally prefixed with - (invalid: %s)\n",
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
