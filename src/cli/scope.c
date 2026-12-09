#include "scope.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/spinner.h"
#include "common/strutil.h"
#include "ui.h"

typedef struct {
  const char* id;
  const char* name;
} scope_candidate_t;

int scope_is_snowflake(const char* s) {
  size_t len = strlen(s);
  if (len < 16 || len > 20) {
    return 0;
  }
  for (size_t i = 0; i < len; i++) {
    if (s[i] < '0' || s[i] > '9') {
      return 0;
    }
  }
  return 1;
}

static const char* strip_prefix(const char* query) {
  if (query[0] == '#' || query[0] == '@') {
    return query + 1;
  }
  return query;
}

static ScopeStatus take_candidate(const scope_candidate_t* candidate,
                                  char** out_id, char** out_name) {
  *out_id = dup_str(candidate->id);
  *out_name = dup_str(candidate->name);
  if (!*out_id || !*out_name) {
    free(*out_id);
    free(*out_name);
    *out_id = NULL;
    *out_name = NULL;
    return SCOPE_ERR_TRANSPORT;
  }
  return SCOPE_OK;
}

static ScopeStatus take_snowflake(const char* query, char** out_id,
                                  char** out_name) {
  *out_id = dup_str(query);
  *out_name = dup_str(query);
  if (!*out_id || !*out_name) {
    free(*out_id);
    free(*out_name);
    *out_id = NULL;
    *out_name = NULL;
    return SCOPE_ERR_TRANSPORT;
  }
  return SCOPE_OK;
}

static ScopeStatus match_candidates(const scope_candidate_t* candidates,
                                    size_t count, const char* raw_query,
                                    const char* kind_label, char** out_id,
                                    char** out_name) {
  const char* query = strip_prefix(raw_query);
  for (size_t i = 0; i < count; i++) {
    if (candidates[i].name && str_eq_ci(candidates[i].name, query)) {
      return take_candidate(&candidates[i], out_id, out_name);
    }
  }
  size_t match_count = 0;
  size_t match_index = 0;
  for (size_t i = 0; i < count; i++) {
    if (candidates[i].name && str_contains_ci(candidates[i].name, query)) {
      match_count++;
      match_index = i;
    }
  }
  if (match_count == 1) {
    return take_candidate(&candidates[match_index], out_id, out_name);
  }
  if (match_count == 0) {
    ui_error("no %s matching \"%s\"", kind_label, raw_query);
    return SCOPE_ERR_NOT_FOUND;
  }
  ui_error("multiple %s match \"%s\":", kind_label, raw_query);
  for (size_t i = 0; i < count; i++) {
    if (candidates[i].name && str_contains_ci(candidates[i].name, query)) {
      ui_error("  %s (%s)", candidates[i].name, candidates[i].id);
    }
  }
  return SCOPE_ERR_AMBIGUOUS;
}

static ScopeStatus match_in_channel_list(const DiscordChannelList* channels,
                                         const char* query,
                                         const char* kind_label, char** out_id,
                                         char** out_name) {
  if (channels->count == 0) {
    return match_candidates(NULL, 0, query, kind_label, out_id, out_name);
  }
  scope_candidate_t* candidates =
      malloc(channels->count * sizeof(scope_candidate_t));
  if (!candidates) {
    return SCOPE_ERR_TRANSPORT;
  }
  for (size_t i = 0; i < channels->count; i++) {
    candidates[i].id = channels->items[i].id ? channels->items[i].id
                                             : channels->items[i].recipient_id;
    candidates[i].name = channels->items[i].name;
  }
  ScopeStatus result = match_candidates(candidates, channels->count, query,
                                        kind_label, out_id, out_name);
  free(candidates);
  return result;
}

ScopeStatus scope_resolve_guild(NetConn* conn, const char* token,
                                const char* query, char** out_id,
                                char** out_name) {
  if (!conn || !token || !query || !out_id || !out_name) {
    return SCOPE_ERR_INVALID_ARGS;
  }
  *out_id = NULL;
  *out_name = NULL;
  if (scope_is_snowflake(query)) {
    return take_snowflake(query, out_id, out_name);
  }
  DiscordGuildList guilds;
  spinner_start("Loading guilds");
  DiscordStatus status = discord_get_guilds(conn, token, &guilds);
  spinner_stop();
  if (status != DISCORD_OK) {
    ui_error("failed to list guilds");
    return SCOPE_ERR_TRANSPORT;
  }
  ScopeStatus result;
  if (guilds.count == 0) {
    result = match_candidates(NULL, 0, query, "guilds", out_id, out_name);
  } else {
    scope_candidate_t* candidates =
        malloc(guilds.count * sizeof(scope_candidate_t));
    if (!candidates) {
      discord_guild_list_free(&guilds);
      return SCOPE_ERR_TRANSPORT;
    }
    for (size_t i = 0; i < guilds.count; i++) {
      candidates[i].id = guilds.items[i].id;
      candidates[i].name = guilds.items[i].name;
    }
    result = match_candidates(candidates, guilds.count, query, "guilds", out_id,
                              out_name);
    free(candidates);
  }
  discord_guild_list_free(&guilds);
  return result;
}

ScopeStatus scope_resolve_channel(NetConn* conn, const char* token,
                                  const char* guild_id, const char* query,
                                  char** out_id, char** out_name) {
  if (!conn || !token || !guild_id || !query || !out_id || !out_name) {
    return SCOPE_ERR_INVALID_ARGS;
  }
  *out_id = NULL;
  *out_name = NULL;
  if (scope_is_snowflake(query)) {
    return take_snowflake(query, out_id, out_name);
  }
  DiscordChannelList channels;
  spinner_start("Loading channels");
  DiscordStatus status =
      discord_get_guild_channels(conn, token, guild_id, &channels);
  spinner_stop();
  if (status != DISCORD_OK) {
    ui_error("failed to list channels");
    return SCOPE_ERR_TRANSPORT;
  }
  ScopeStatus result =
      match_in_channel_list(&channels, query, "channels", out_id, out_name);
  discord_channel_list_free(&channels);
  return result;
}

static ScopeStatus open_closed_dm(NetConn* conn, const char* token,
                                  const DiscordChannelList* channels,
                                  char** out_id) {
  for (size_t i = 0; i < channels->count; i++) {
    const DiscordChannel* channel = &channels->items[i];
    if (channel->id || !channel->recipient_id ||
        strcmp(channel->recipient_id, *out_id) != 0) {
      continue;
    }
    char* channel_id = NULL;
    spinner_start("Opening DM");
    DiscordStatus status =
        discord_open_dm(conn, token, channel->recipient_id, &channel_id);
    spinner_stop();
    if (status != DISCORD_OK) {
      ui_error("failed to open dm");
      return SCOPE_ERR_TRANSPORT;
    }
    free(*out_id);
    *out_id = channel_id;
    return SCOPE_OK;
  }
  return SCOPE_OK;
}

ScopeStatus scope_resolve_dm(NetConn* conn, const char* token,
                             const char* query, char** out_id,
                             char** out_name) {
  if (!conn || !token || !query || !out_id || !out_name) {
    return SCOPE_ERR_INVALID_ARGS;
  }
  *out_id = NULL;
  *out_name = NULL;
  if (scope_is_snowflake(query)) {
    return take_snowflake(query, out_id, out_name);
  }
  DiscordChannelList channels;
  spinner_start("Loading DMs");
  DiscordStatus status = discord_get_dm_channels(conn, token, &channels);
  spinner_stop();
  if (status != DISCORD_OK) {
    ui_error("failed to list dms");
    return SCOPE_ERR_TRANSPORT;
  }
  ScopeStatus result =
      match_in_channel_list(&channels, query, "dms", out_id, out_name);
  if (result == SCOPE_OK) {
    result = open_closed_dm(conn, token, &channels, out_id);
  }
  if (result != SCOPE_OK) {
    free(*out_id);
    free(*out_name);
    *out_id = NULL;
    *out_name = NULL;
  }
  discord_channel_list_free(&channels);
  return result;
}

ScopeStatus scope_resolve(NetConn* conn, const char* token,
                          const char* guild_query, const char* channel_query,
                          const char* dm_query, ResolvedScope* out_scope) {
  if (!conn || !token || !out_scope) {
    return SCOPE_ERR_INVALID_ARGS;
  }
  memset(out_scope, 0, sizeof(*out_scope));
  if (dm_query) {
    if (guild_query || channel_query) {
      ui_error("--dm cannot be combined with --guild or --channel");
      return SCOPE_ERR_INVALID_ARGS;
    }
    out_scope->is_dm = true;
    return scope_resolve_dm(conn, token, dm_query, &out_scope->channel_id,
                            &out_scope->channel_name);
  }
  if (!guild_query) {
    if (channel_query) {
      ui_error("--channel requires --guild");
      return SCOPE_ERR_INVALID_ARGS;
    }
    ui_error("specify --guild, --guild with --channel, or --dm");
    return SCOPE_ERR_INVALID_ARGS;
  }
  ScopeStatus status = scope_resolve_guild(
      conn, token, guild_query, &out_scope->guild_id, &out_scope->guild_name);
  if (status != SCOPE_OK) {
    return status;
  }
  if (channel_query) {
    status =
        scope_resolve_channel(conn, token, out_scope->guild_id, channel_query,
                              &out_scope->channel_id, &out_scope->channel_name);
    if (status != SCOPE_OK) {
      free(out_scope->guild_id);
      free(out_scope->guild_name);
      out_scope->guild_id = NULL;
      out_scope->guild_name = NULL;
      return status;
    }
  }
  return SCOPE_OK;
}

void scope_free(ResolvedScope* scope) {
  if (!scope) {
    return;
  }
  free(scope->guild_id);
  free(scope->guild_name);
  free(scope->channel_id);
  free(scope->channel_name);
  memset(scope, 0, sizeof(*scope));
}
