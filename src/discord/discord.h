#ifndef XCORD_DISCORD_DISCORD_H_
#define XCORD_DISCORD_DISCORD_H_

#include <stdbool.h>
#include <stddef.h>

#include "net/ssl.h"

typedef enum {
  DISCORD_OK = 0,
  DISCORD_ERR_TRANSPORT,
  DISCORD_ERR_HTTP,
  DISCORD_ERR_JSON,
  DISCORD_ERR_MFA_REQUIRED,
  DISCORD_ERR_RATE_LIMITED,
  DISCORD_ERR_NOT_INDEXED,
  DISCORD_ERR_UNAUTHORIZED,
  DISCORD_ERR_FORBIDDEN,
  DISCORD_ERR_BLOCKED,
  DISCORD_ERR_NOT_FOUND,
  DISCORD_ERR_SERVER,
  DISCORD_ERR_CAPTCHA,
  DISCORD_ERR_INTERRUPTED,
  DISCORD_ERR_THREAD_ARCHIVED,
} DiscordStatus;

typedef struct {
  char* user_id;
  char* token;
  char* mfa_ticket;
  char* mfa_login_instance_id;
  bool mfa_totp_available;
  bool mfa_sms_available;
  bool mfa_backup_available;
  bool mfa_webauthn_available;
  bool update_password_required;
} DiscordLoginResult;

typedef struct {
  char* id;
  char* name;
} DiscordGuild;

typedef struct {
  DiscordGuild* items;
  size_t count;
} DiscordGuildList;

typedef struct {
  char* id;
  char* name;
  int type;
  char* recipient_id;
} DiscordChannel;

typedef struct {
  DiscordChannel* items;
  size_t count;
} DiscordChannelList;

typedef struct {
  char* id;
  char* channel_id;
  char* author_id;
  char* content;
  char* timestamp;
  char* raw;
  char* locked_parent_id;
  int type;
} DiscordMessage;

typedef struct {
  DiscordMessage* items;
  size_t count;
  int total_results;
} DiscordMessageList;

typedef struct {
  const char* content;
  const char* const* author_ids;
  size_t author_id_count;
  const char* channel_id;
  const char* const* has;
  size_t has_count;
  const char* max_id;
  const char* min_id;
  int offset;
  bool include_nsfw;
  const char* sort_by;
  const char* sort_order;
} DiscordSearchParams;

int discord_last_http_status(void);
int discord_last_error_code(void);
const char* discord_last_error_message(void);

DiscordStatus discord_get_fingerprint(NetConn* conn, char** out_fingerprint);
void discord_set_fingerprint(const char* fingerprint);

DiscordStatus discord_login(NetConn* conn, const char* email,
                            const char* password, DiscordLoginResult* result);
DiscordStatus discord_send_mfa_sms(NetConn* conn, const char* ticket,
                                   char** out_phone);
DiscordStatus discord_verify_mfa(NetConn* conn, const char* authenticator_type,
                                 const char* ticket,
                                 const char* login_instance_id,
                                 const char* code, DiscordLoginResult* result);

DiscordStatus discord_get_current_user(NetConn* conn, const char* token,
                                       char** out_user_id, char** out_username);

DiscordStatus discord_get_guilds(NetConn* conn, const char* token,
                                 DiscordGuildList* out_list);
DiscordStatus discord_get_guild_channels(NetConn* conn, const char* token,
                                         const char* guild_id,
                                         DiscordChannelList* out_list);
DiscordStatus discord_get_dm_channels(NetConn* conn, const char* token,
                                      DiscordChannelList* out_list);
DiscordStatus discord_open_dm(NetConn* conn, const char* token,
                              const char* user_id, char** out_channel_id);

DiscordStatus discord_search_guild_messages(NetConn* conn, const char* token,
                                            const char* guild_id,
                                            const DiscordSearchParams* params,
                                            DiscordMessageList* out_list,
                                            int* out_retry_after_ms);
DiscordStatus discord_search_channel_messages(NetConn* conn, const char* token,
                                              const char* channel_id,
                                              const DiscordSearchParams* params,
                                              DiscordMessageList* out_list,
                                              int* out_retry_after_ms);

DiscordStatus discord_delete_message(NetConn* conn, const char* token,
                                     const char* channel_id,
                                     const char* message_id);

DiscordStatus discord_unarchive_thread(NetConn* conn, const char* token,
                                       const char* thread_id);

int discord_message_type_deletable(int type);

void discord_login_result_free(DiscordLoginResult* result);
void discord_guild_list_free(DiscordGuildList* list);
void discord_channel_list_free(DiscordChannelList* list);
void discord_message_free(DiscordMessage* message);
void discord_message_list_free(DiscordMessageList* list);
void discord_cleanup(void);

#endif
