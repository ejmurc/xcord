#include "discord.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

#include "common/base64.h"
#include "common/interrupt.h"
#include "common/log.h"
#include "common/strbuf.h"
#include "common/strutil.h"
#include "net/err.h"
#include "net/http.h"
#include "net/ratelimit.h"

#define DEFAULT_BUILD_NUMBER 397417
#define MAX_REQUEST_HEADERS 9
#define ERROR_CODE_MFA_REQUIRED 60003
#define ERROR_CODE_ANTI_ABUSE 10008
#define ERROR_CODE_CLOUDFLARE 40333
#define ERROR_CODE_THREAD_ARCHIVED 50083
#define CHANNEL_TYPE_DM 1
#define RELATIONSHIP_FRIEND 1

static const char* host = "discord.com";
static const char* user_agent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, "
    "like Gecko) Chrome/124.0.0.0 Safari/537.36";

typedef struct {
  http_response_t http;
  yyjson_doc* doc;
  yyjson_val* root;
} discord_resp_t;

static _Thread_local int g_last_status = 0;
static _Thread_local int g_last_code = 0;
static _Thread_local char* g_last_message = NULL;
static char* g_super_header = NULL;
static char* g_fingerprint_header = NULL;

static char* json_dup_str(yyjson_val* obj, const char* key) {
  if (!obj) {
    return NULL;
  }
  const char* str = yyjson_get_str(yyjson_obj_get(obj, key));
  if (!str) {
    return NULL;
  }
  return dup_str(str);
}

static bool json_get_bool(yyjson_val* obj, const char* key) {
  if (!obj) {
    return false;
  }
  return yyjson_get_bool(yyjson_obj_get(obj, key));
}

static char* build_path(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  int needed = vsnprintf(NULL, 0, fmt, args);
  va_end(args);
  if (needed < 0) {
    return NULL;
  }
  char* out = malloc((size_t)needed + 1);
  if (!out) {
    return NULL;
  }
  va_start(args, fmt);
  vsnprintf(out, (size_t)needed + 1, fmt, args);
  va_end(args);
  return out;
}

static void set_last_message(char* message) {
  free(g_last_message);
  g_last_message = message;
}

int discord_last_http_status(void) { return g_last_status; }

int discord_last_error_code(void) { return g_last_code; }

const char* discord_last_error_message(void) { return g_last_message; }

void discord_cleanup(void) {
  free(g_super_header);
  g_super_header = NULL;
  free(g_fingerprint_header);
  g_fingerprint_header = NULL;
  set_last_message(NULL);
}

void discord_set_fingerprint(const char* fingerprint) {
  free(g_fingerprint_header);
  g_fingerprint_header =
      fingerprint ? build_path("X-Fingerprint: %s", fingerprint) : NULL;
}

static const char* super_header(void) {
  if (g_super_header) {
    return g_super_header;
  }
  long long build = DEFAULT_BUILD_NUMBER;
  const char* env = getenv("XCORD_BUILD_NUMBER");
  if (env && *env) {
    long long parsed = strtoll(env, NULL, 10);
    if (parsed > 0) {
      build = parsed;
    }
  }
  yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
  if (!doc) {
    return NULL;
  }
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_str(doc, root, "os", "Windows");
  yyjson_mut_obj_add_str(doc, root, "browser", "Chrome");
  yyjson_mut_obj_add_str(doc, root, "device", "");
  yyjson_mut_obj_add_str(doc, root, "system_locale", "en-US");
  yyjson_mut_obj_add_str(doc, root, "browser_user_agent", user_agent);
  yyjson_mut_obj_add_str(doc, root, "browser_version", "124.0.0.0");
  yyjson_mut_obj_add_str(doc, root, "os_version", "10");
  yyjson_mut_obj_add_str(doc, root, "referrer", "");
  yyjson_mut_obj_add_str(doc, root, "referring_domain", "");
  yyjson_mut_obj_add_str(doc, root, "referrer_current", "");
  yyjson_mut_obj_add_str(doc, root, "referring_domain_current", "");
  yyjson_mut_obj_add_str(doc, root, "release_channel", "stable");
  yyjson_mut_obj_add_sint(doc, root, "client_build_number", build);
  yyjson_mut_obj_add_null(doc, root, "client_event_source");
  size_t json_len = 0;
  char* json = yyjson_mut_write(doc, 0, &json_len);
  yyjson_mut_doc_free(doc);
  if (!json) {
    return NULL;
  }
  char* encoded = base64_encode((const unsigned char*)json, json_len);
  free(json);
  if (!encoded) {
    return NULL;
  }
  g_super_header = build_path("X-Super-Properties: %s", encoded);
  free(encoded);
  return g_super_header;
}

static void resp_free(discord_resp_t* resp) {
  if (resp->doc) {
    yyjson_doc_free(resp->doc);
    resp->doc = NULL;
  }
  free(resp->http.body);
  resp->http.body = NULL;
  free(resp->http.bucket);
  resp->http.bucket = NULL;
}

static const char* first_form_error(yyjson_val* node, int depth) {
  if (!node || depth > 8 || !yyjson_is_obj(node)) {
    return NULL;
  }
  yyjson_val* errors = yyjson_obj_get(node, "_errors");
  if (yyjson_is_arr(errors)) {
    const char* message =
        yyjson_get_str(yyjson_obj_get(yyjson_arr_get_first(errors), "message"));
    if (message) {
      return message;
    }
  }
  size_t idx, max;
  yyjson_val *key, *val;
  yyjson_obj_foreach(node, idx, max, key, val) {
    const char* message = first_form_error(val, depth + 1);
    if (message) {
      return message;
    }
  }
  return NULL;
}

static void record_error_details(const discord_resp_t* resp) {
  g_last_status = resp->http.status;
  g_last_code = 0;
  set_last_message(NULL);
  if (!resp->root || !yyjson_is_obj(resp->root)) {
    return;
  }
  g_last_code = (int)yyjson_get_int(yyjson_obj_get(resp->root, "code"));
  yyjson_val* captcha = yyjson_obj_get(resp->root, "captcha_key");
  if (captcha) {
    const char* service =
        yyjson_get_str(yyjson_obj_get(resp->root, "captcha_service"));
    set_last_message(
        build_path("captcha required (%s)", service ? service : "unknown"));
    return;
  }
  if (yyjson_obj_get(resp->root, "suspended_user_token")) {
    set_last_message(dup_str("account is suspended"));
    return;
  }
  const char* detail =
      first_form_error(yyjson_obj_get(resp->root, "errors"), 0);
  const char* message = yyjson_get_str(yyjson_obj_get(resp->root, "message"));
  if (detail && message) {
    set_last_message(build_path("%s: %s", message, detail));
  } else if (message) {
    set_last_message(dup_str(message));
  }
}

static DiscordStatus classify(const discord_resp_t* resp) {
  int status = resp->http.status;
  if (status >= 200 && status < 300 && status != 202) {
    return DISCORD_OK;
  }
  if (status == 202) {
    return DISCORD_ERR_NOT_INDEXED;
  }
  if (status == 429) {
    return DISCORD_ERR_RATE_LIMITED;
  }
  if (status == 401) {
    return g_last_code == ERROR_CODE_MFA_REQUIRED ? DISCORD_ERR_MFA_REQUIRED
                                                  : DISCORD_ERR_UNAUTHORIZED;
  }
  if (status == 403) {
    if (g_last_code == ERROR_CODE_ANTI_ABUSE ||
        g_last_code == ERROR_CODE_CLOUDFLARE) {
      return DISCORD_ERR_BLOCKED;
    }
    return DISCORD_ERR_FORBIDDEN;
  }
  if (status == 404) {
    return DISCORD_ERR_NOT_FOUND;
  }
  if (status == 400 && g_last_code == ERROR_CODE_THREAD_ARCHIVED) {
    return DISCORD_ERR_THREAD_ARCHIVED;
  }
  if (status >= 500) {
    return DISCORD_ERR_SERVER;
  }
  if (status == 400 && resp->root &&
      yyjson_obj_get(resp->root, "captcha_key")) {
    return DISCORD_ERR_CAPTCHA;
  }
  return DISCORD_ERR_HTTP;
}

static DiscordStatus discord_request(NetConn* conn, const char* token,
                                     const char* method, const char* path,
                                     const char* body, discord_resp_t* resp) {
  memset(resp, 0, sizeof(*resp));
  if (interrupt_requested()) {
    return DISCORD_ERR_INTERRUPTED;
  }
  const char* sp_header = super_header();
  if (!sp_header) {
    return DISCORD_ERR_JSON;
  }
  char* auth_header = token ? build_path("Authorization: %s", token) : NULL;
  if (token && !auth_header) {
    return DISCORD_ERR_JSON;
  }
  char* user_agent_header = build_path("User-Agent: %s", user_agent);
  if (!user_agent_header) {
    free(auth_header);
    return DISCORD_ERR_JSON;
  }
  const char* headers[MAX_REQUEST_HEADERS];
  int header_count = 0;
  headers[header_count++] = "Accept: application/json";
  headers[header_count++] = "Accept-Language: en-US,en;q=0.9";
  headers[header_count++] = user_agent_header;
  headers[header_count++] = "X-Discord-Locale: en-US";
  headers[header_count++] = sp_header;
  if (auth_header) {
    headers[header_count++] = auth_header;
  } else if (g_fingerprint_header) {
    headers[header_count++] = g_fingerprint_header;
  }
  headers[header_count] = NULL;
  http_request_t req;
  memset(&req, 0, sizeof(req));
  req.hostname = host;
  req.method = method;
  req.path = path;
  req.body = body;
  req.content_type = body ? "application/json" : NULL;
  req.headers = headers;
  ratelimit_wait(method, path);
  int rc = -1;
  if (!interrupt_requested()) {
    rc = http_request(conn, &req, &resp->http);
  }
  free(auth_header);
  free(user_agent_header);
  if (rc != 0) {
    g_last_status = 0;
    g_last_code = 0;
    if (interrupt_requested() || net_errno == NET_EINTR) {
      set_last_message(dup_str("interrupted"));
      return DISCORD_ERR_INTERRUPTED;
    }
    set_last_message(dup_str(net_strerror(net_errno)));
    return DISCORD_ERR_TRANSPORT;
  }
  if (resp->http.body && resp->http.body_len > 0) {
    resp->doc = yyjson_read(resp->http.body, resp->http.body_len, 0);
    if (resp->doc) {
      resp->root = yyjson_doc_get_root(resp->doc);
    }
  }
  if (resp->http.status == 429 && resp->http.retry_after_ms <= 0 &&
      resp->root) {
    double retry = yyjson_get_num(yyjson_obj_get(resp->root, "retry_after"));
    if (retry > 0) {
      resp->http.retry_after_ms = (long)(retry * 1000.0);
    }
  }
  ratelimit_update(method, path, &resp->http);
  record_error_details(resp);
  return classify(resp);
}

static char* url_encode(const char* value) {
  if (!value) {
    return NULL;
  }
  size_t len = strlen(value);
  char* out = malloc(len * 3 + 1);
  if (!out) {
    return NULL;
  }
  size_t out_idx = 0;
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)value[i];
    bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                      c == '.' || c == '~';
    if (unreserved) {
      out[out_idx++] = (char)c;
    } else {
      static const char hex[] = "0123456789ABCDEF";
      out[out_idx++] = '%';
      out[out_idx++] = hex[c >> 4];
      out[out_idx++] = hex[c & 0x0f];
    }
  }
  out[out_idx] = '\0';
  return out;
}

static int append_query_param(strbuf_t* buf, bool* first, const char* key,
                              const char* value) {
  if (!value) {
    return 0;
  }
  char* encoded = url_encode(value);
  if (!encoded) {
    return -1;
  }
  int written =
      strbuf_appendf(buf, "%s%s=%s", *first ? "?" : "&", key, encoded);
  free(encoded);
  if (written < 0) {
    return -1;
  }
  *first = false;
  return 0;
}

static int append_query_list(strbuf_t* buf, bool* first, const char* key,
                             const char* const* values, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (append_query_param(buf, first, key, values[i]) < 0) {
      return -1;
    }
  }
  return 0;
}

static int build_search_path(strbuf_t* buf, const char* base_path,
                             const DiscordSearchParams* params,
                             bool include_channel_filter) {
  if (strbuf_appendf(buf, "%s", base_path) < 0) {
    return -1;
  }
  bool first = true;
  if (!params) {
    return 0;
  }
  if (append_query_param(buf, &first, "content", params->content) < 0 ||
      append_query_list(buf, &first, "author_id", params->author_ids,
                        params->author_id_count) < 0) {
    return -1;
  }
  if (include_channel_filter &&
      append_query_param(buf, &first, "channel_id", params->channel_id) < 0) {
    return -1;
  }
  if (append_query_list(buf, &first, "has", params->has, params->has_count) <
          0 ||
      append_query_param(buf, &first, "max_id", params->max_id) < 0 ||
      append_query_param(buf, &first, "min_id", params->min_id) < 0 ||
      append_query_param(buf, &first, "sort_by", params->sort_by) < 0 ||
      append_query_param(buf, &first, "sort_order", params->sort_order) < 0) {
    return -1;
  }
  if (params->offset > 0) {
    char offset_str[16];
    snprintf(offset_str, sizeof(offset_str), "%d", params->offset);
    if (append_query_param(buf, &first, "offset", offset_str) < 0) {
      return -1;
    }
  }
  if (include_channel_filter && params->include_nsfw) {
    if (append_query_param(buf, &first, "include_nsfw", "true") < 0) {
      return -1;
    }
  }
  return 0;
}

static char* locked_parent_of(yyjson_val* threads, const char* channel_id) {
  if (!channel_id) {
    return NULL;
  }
  size_t idx, max;
  yyjson_val* thread;
  yyjson_arr_foreach(threads, idx, max, thread) {
    const char* id = yyjson_get_str(yyjson_obj_get(thread, "id"));
    if (!id || strcmp(id, channel_id) != 0) {
      continue;
    }
    yyjson_val* metadata = yyjson_obj_get(thread, "thread_metadata");
    if (json_get_bool(metadata, "archived") &&
        json_get_bool(metadata, "locked")) {
      return json_dup_str(thread, "parent_id");
    }
    return NULL;
  }
  return NULL;
}

static DiscordStatus parse_message_list(yyjson_val* root,
                                        DiscordMessageList* out_list) {
  yyjson_val* messages = yyjson_obj_get(root, "messages");
  if (!messages || !yyjson_is_arr(messages)) {
    return DISCORD_ERR_JSON;
  }
  size_t total = 0;
  size_t group_idx, group_max;
  yyjson_val* group;
  yyjson_arr_foreach(messages, group_idx, group_max, group) {
    if (yyjson_is_arr(group)) {
      total += yyjson_arr_size(group);
    }
  }
  yyjson_val* threads = yyjson_obj_get(root, "threads");
  out_list->items = NULL;
  out_list->count = 0;
  if (total > 0) {
    out_list->items = calloc(total, sizeof(DiscordMessage));
    if (!out_list->items) {
      return DISCORD_ERR_JSON;
    }
    size_t write_idx = 0;
    yyjson_arr_foreach(messages, group_idx, group_max, group) {
      if (!yyjson_is_arr(group)) {
        continue;
      }
      size_t msg_idx, msg_max;
      yyjson_val* msg;
      yyjson_arr_foreach(group, msg_idx, msg_max, msg) {
        yyjson_val* hit = yyjson_obj_get(msg, "hit");
        if (yyjson_is_bool(hit) && !yyjson_get_bool(hit)) {
          continue;
        }
        DiscordMessage* out = &out_list->items[write_idx];
        out->id = json_dup_str(msg, "id");
        if (!out->id) {
          continue;
        }
        out->channel_id = json_dup_str(msg, "channel_id");
        out->locked_parent_id = locked_parent_of(threads, out->channel_id);
        out->content = json_dup_str(msg, "content");
        out->timestamp = json_dup_str(msg, "timestamp");
        out->author_id = json_dup_str(yyjson_obj_get(msg, "author"), "id");
        out->type = (int)yyjson_get_int(yyjson_obj_get(msg, "type"));
        out->raw = yyjson_val_write(msg, 0, NULL);
        write_idx++;
      }
    }
    out_list->count = write_idx;
  }
  out_list->total_results =
      (int)yyjson_get_int(yyjson_obj_get(root, "total_results"));
  return DISCORD_OK;
}

DiscordStatus discord_get_fingerprint(NetConn* conn, char** out_fingerprint) {
  if (!conn || !out_fingerprint) {
    return DISCORD_ERR_HTTP;
  }
  *out_fingerprint = NULL;
  discord_resp_t resp;
  DiscordStatus status =
      discord_request(conn, NULL, "GET", "/api/v10/experiments", NULL, &resp);
  if (status == DISCORD_OK && resp.root) {
    *out_fingerprint = json_dup_str(resp.root, "fingerprint");
    if (!*out_fingerprint) {
      status = DISCORD_ERR_JSON;
    }
  }
  resp_free(&resp);
  return status;
}

static char* login_body(const char* email, const char* password) {
  yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
  if (!doc) {
    return NULL;
  }
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_str(doc, root, "login", email);
  yyjson_mut_obj_add_str(doc, root, "password", password);
  yyjson_mut_obj_add_bool(doc, root, "undelete", false);
  char* out = yyjson_mut_write(doc, 0, NULL);
  yyjson_mut_doc_free(doc);
  return out;
}

static char* mfa_body(const char* ticket, const char* login_instance_id,
                      const char* code) {
  yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
  if (!doc) {
    return NULL;
  }
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_str(doc, root, "ticket", ticket);
  if (login_instance_id) {
    yyjson_mut_obj_add_str(doc, root, "login_instance_id", login_instance_id);
  }
  if (code) {
    yyjson_mut_obj_add_str(doc, root, "code", code);
  }
  char* out = yyjson_mut_write(doc, 0, NULL);
  yyjson_mut_doc_free(doc);
  return out;
}

static void wipe_and_free(char* secret) {
  if (!secret) {
    return;
  }
  volatile char* p = secret;
  for (size_t i = 0; secret[i]; i++) {
    p[i] = 0;
  }
  free(secret);
}

DiscordStatus discord_login(NetConn* conn, const char* email,
                            const char* password, DiscordLoginResult* result) {
  if (!conn || !email || !password || !result) {
    return DISCORD_ERR_HTTP;
  }
  memset(result, 0, sizeof(*result));
  char* body = login_body(email, password);
  if (!body) {
    return DISCORD_ERR_JSON;
  }
  discord_resp_t resp;
  DiscordStatus status =
      discord_request(conn, NULL, "POST", "/api/v10/auth/login", body, &resp);
  wipe_and_free(body);
  if (status != DISCORD_OK) {
    resp_free(&resp);
    return status;
  }
  if (!resp.root) {
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  result->user_id = json_dup_str(resp.root, "user_id");
  if (json_get_bool(resp.root, "mfa")) {
    result->mfa_ticket = json_dup_str(resp.root, "ticket");
    result->mfa_login_instance_id =
        json_dup_str(resp.root, "login_instance_id");
    result->mfa_totp_available = json_get_bool(resp.root, "totp");
    result->mfa_sms_available = json_get_bool(resp.root, "sms");
    result->mfa_backup_available = json_get_bool(resp.root, "backup");
    result->mfa_webauthn_available =
        yyjson_get_str(yyjson_obj_get(resp.root, "webauthn")) != NULL;
    resp_free(&resp);
    return DISCORD_ERR_MFA_REQUIRED;
  }
  result->token = json_dup_str(resp.root, "token");
  yyjson_val* actions = yyjson_obj_get(resp.root, "required_actions");
  size_t idx, max;
  yyjson_val* action;
  yyjson_arr_foreach(actions, idx, max, action) {
    const char* name = yyjson_get_str(action);
    if (name && strcmp(name, "update_password") == 0) {
      result->update_password_required = true;
    }
  }
  resp_free(&resp);
  if (!result->token) {
    return DISCORD_ERR_HTTP;
  }
  return DISCORD_OK;
}

DiscordStatus discord_send_mfa_sms(NetConn* conn, const char* ticket,
                                   char** out_phone) {
  if (!conn || !ticket) {
    return DISCORD_ERR_HTTP;
  }
  if (out_phone) {
    *out_phone = NULL;
  }
  char* body = mfa_body(ticket, NULL, NULL);
  if (!body) {
    return DISCORD_ERR_JSON;
  }
  discord_resp_t resp;
  DiscordStatus status = discord_request(
      conn, NULL, "POST", "/api/v10/auth/mfa/sms/send", body, &resp);
  free(body);
  if (status == DISCORD_OK && out_phone && resp.root) {
    *out_phone = json_dup_str(resp.root, "phone");
  }
  resp_free(&resp);
  return status;
}

DiscordStatus discord_verify_mfa(NetConn* conn, const char* authenticator_type,
                                 const char* ticket,
                                 const char* login_instance_id,
                                 const char* code, DiscordLoginResult* result) {
  if (!conn || !authenticator_type || !ticket || !code || !result) {
    return DISCORD_ERR_HTTP;
  }
  memset(result, 0, sizeof(*result));
  char* body = mfa_body(ticket, login_instance_id, code);
  char* path = build_path("/api/v10/auth/mfa/%s", authenticator_type);
  if (!body || !path) {
    free(body);
    free(path);
    return DISCORD_ERR_JSON;
  }
  discord_resp_t resp;
  DiscordStatus status = discord_request(conn, NULL, "POST", path, body, &resp);
  wipe_and_free(body);
  free(path);
  if (status != DISCORD_OK) {
    resp_free(&resp);
    return status;
  }
  if (!resp.root) {
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  result->token = json_dup_str(resp.root, "token");
  resp_free(&resp);
  if (!result->token) {
    return DISCORD_ERR_HTTP;
  }
  return DISCORD_OK;
}

DiscordStatus discord_get_current_user(NetConn* conn, const char* token,
                                       char** out_user_id,
                                       char** out_username) {
  if (!conn || !token || !out_user_id || !out_username) {
    return DISCORD_ERR_HTTP;
  }
  *out_user_id = NULL;
  *out_username = NULL;
  discord_resp_t resp;
  DiscordStatus status =
      discord_request(conn, token, "GET", "/api/v10/users/@me", NULL, &resp);
  if (status != DISCORD_OK) {
    resp_free(&resp);
    return status;
  }
  if (!resp.root) {
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  *out_user_id = json_dup_str(resp.root, "id");
  *out_username = json_dup_str(resp.root, "username");
  resp_free(&resp);
  return DISCORD_OK;
}

DiscordStatus discord_get_guilds(NetConn* conn, const char* token,
                                 DiscordGuildList* out_list) {
  if (!conn || !token || !out_list) {
    return DISCORD_ERR_HTTP;
  }
  memset(out_list, 0, sizeof(*out_list));
  discord_resp_t resp;
  DiscordStatus status = discord_request(
      conn, token, "GET", "/api/v10/users/@me/guilds?limit=200", NULL, &resp);
  if (status != DISCORD_OK) {
    resp_free(&resp);
    return status;
  }
  if (!resp.root || !yyjson_is_arr(resp.root)) {
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  size_t count = yyjson_arr_size(resp.root);
  if (count == 0) {
    resp_free(&resp);
    return DISCORD_OK;
  }
  out_list->items = calloc(count, sizeof(DiscordGuild));
  if (!out_list->items) {
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  size_t idx, max;
  yyjson_val* item;
  yyjson_arr_foreach(resp.root, idx, max, item) {
    out_list->items[idx].id = json_dup_str(item, "id");
    out_list->items[idx].name = json_dup_str(item, "name");
  }
  out_list->count = count;
  resp_free(&resp);
  return DISCORD_OK;
}

DiscordStatus discord_get_guild_channels(NetConn* conn, const char* token,
                                         const char* guild_id,
                                         DiscordChannelList* out_list) {
  if (!conn || !token || !guild_id || !out_list) {
    return DISCORD_ERR_HTTP;
  }
  memset(out_list, 0, sizeof(*out_list));
  char* path = build_path("/api/v10/guilds/%s/channels", guild_id);
  if (!path) {
    return DISCORD_ERR_JSON;
  }
  discord_resp_t resp;
  DiscordStatus status = discord_request(conn, token, "GET", path, NULL, &resp);
  free(path);
  if (status != DISCORD_OK) {
    resp_free(&resp);
    return status;
  }
  if (!resp.root || !yyjson_is_arr(resp.root)) {
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  size_t count = yyjson_arr_size(resp.root);
  if (count == 0) {
    resp_free(&resp);
    return DISCORD_OK;
  }
  out_list->items = calloc(count, sizeof(DiscordChannel));
  if (!out_list->items) {
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  size_t idx, max;
  yyjson_val* item;
  yyjson_arr_foreach(resp.root, idx, max, item) {
    out_list->items[idx].id = json_dup_str(item, "id");
    out_list->items[idx].name = json_dup_str(item, "name");
    out_list->items[idx].type =
        (int)yyjson_get_int(yyjson_obj_get(item, "type"));
  }
  out_list->count = count;
  resp_free(&resp);
  return DISCORD_OK;
}

static char* dm_label(yyjson_val* channel) {
  const char* name = yyjson_get_str(yyjson_obj_get(channel, "name"));
  if (name && *name) {
    return dup_str(name);
  }
  yyjson_val* recipients = yyjson_obj_get(channel, "recipients");
  strbuf_t label = {0};
  size_t idx, max;
  yyjson_val* recipient;
  size_t used = 0;
  yyjson_arr_foreach(recipients, idx, max, recipient) {
    const char* username =
        yyjson_get_str(yyjson_obj_get(recipient, "username"));
    if (!username) {
      continue;
    }
    if (used == 4) {
      strbuf_appendf(&label, ", ...");
      break;
    }
    strbuf_appendf(&label, "%s%s", used ? ", " : "", username);
    used++;
  }
  return label.data;
}

static bool has_dm_with(yyjson_val* channels, const char* user_id) {
  size_t idx, max;
  yyjson_val* channel;
  yyjson_arr_foreach(channels, idx, max, channel) {
    if (yyjson_get_int(yyjson_obj_get(channel, "type")) != CHANNEL_TYPE_DM) {
      continue;
    }
    yyjson_val* first =
        yyjson_arr_get_first(yyjson_obj_get(channel, "recipients"));
    const char* id = yyjson_get_str(yyjson_obj_get(first, "id"));
    if (id && strcmp(id, user_id) == 0) {
      return true;
    }
  }
  return false;
}

static const char* closed_friend_id(yyjson_val* channels,
                                    yyjson_val* relationship) {
  if (yyjson_get_int(yyjson_obj_get(relationship, "type")) !=
      RELATIONSHIP_FRIEND) {
    return NULL;
  }
  const char* id = yyjson_get_str(yyjson_obj_get(relationship, "id"));
  if (!id || has_dm_with(channels, id)) {
    return NULL;
  }
  return id;
}

static size_t count_closed_friends(yyjson_val* channels,
                                   yyjson_val* relationships) {
  size_t total = 0;
  size_t idx, max;
  yyjson_val* relationship;
  yyjson_arr_foreach(relationships, idx, max, relationship) {
    if (closed_friend_id(channels, relationship)) {
      total++;
    }
  }
  return total;
}

DiscordStatus discord_get_dm_channels(NetConn* conn, const char* token,
                                      DiscordChannelList* out_list) {
  if (!conn || !token || !out_list) {
    return DISCORD_ERR_HTTP;
  }
  memset(out_list, 0, sizeof(*out_list));
  discord_resp_t resp;
  DiscordStatus status = discord_request(
      conn, token, "GET", "/api/v10/users/@me/channels", NULL, &resp);
  if (status != DISCORD_OK) {
    resp_free(&resp);
    return status;
  }
  if (!resp.root || !yyjson_is_arr(resp.root)) {
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  discord_resp_t friends;
  DiscordStatus friends_status = discord_request(
      conn, token, "GET", "/api/v10/users/@me/relationships", NULL, &friends);
  if (friends_status == DISCORD_ERR_INTERRUPTED) {
    resp_free(&friends);
    resp_free(&resp);
    return friends_status;
  }
  yyjson_val* relationships = NULL;
  if (friends_status == DISCORD_OK && friends.root &&
      yyjson_is_arr(friends.root)) {
    relationships = friends.root;
  } else {
    log_write(LOG_WARN, "could not list friends, closed DMs are omitted");
  }
  size_t count = yyjson_arr_size(resp.root);
  size_t total = count + count_closed_friends(resp.root, relationships);
  if (total == 0) {
    resp_free(&friends);
    resp_free(&resp);
    return DISCORD_OK;
  }
  out_list->items = calloc(total, sizeof(DiscordChannel));
  if (!out_list->items) {
    resp_free(&friends);
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  size_t idx, max;
  yyjson_val* item;
  yyjson_arr_foreach(resp.root, idx, max, item) {
    out_list->items[idx].id = json_dup_str(item, "id");
    out_list->items[idx].name = dm_label(item);
    out_list->items[idx].type =
        (int)yyjson_get_int(yyjson_obj_get(item, "type"));
  }
  size_t next = count;
  yyjson_val* relationship;
  yyjson_arr_foreach(relationships, idx, max, relationship) {
    const char* user_id = closed_friend_id(resp.root, relationship);
    if (!user_id) {
      continue;
    }
    DiscordChannel* out = &out_list->items[next++];
    out->recipient_id = dup_str(user_id);
    out->name = json_dup_str(yyjson_obj_get(relationship, "user"), "username");
    out->type = CHANNEL_TYPE_DM;
  }
  out_list->count = next;
  resp_free(&friends);
  resp_free(&resp);
  return DISCORD_OK;
}

static char* open_dm_body(const char* user_id) {
  yyjson_mut_doc* doc = yyjson_mut_doc_new(NULL);
  if (!doc) {
    return NULL;
  }
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_val* recipients = yyjson_mut_arr(doc);
  yyjson_mut_arr_add_str(doc, recipients, user_id);
  yyjson_mut_obj_add_val(doc, root, "recipients", recipients);
  char* out = yyjson_mut_write(doc, 0, NULL);
  yyjson_mut_doc_free(doc);
  return out;
}

DiscordStatus discord_open_dm(NetConn* conn, const char* token,
                              const char* user_id, char** out_channel_id) {
  if (!conn || !token || !user_id || !out_channel_id) {
    return DISCORD_ERR_HTTP;
  }
  *out_channel_id = NULL;
  char* body = open_dm_body(user_id);
  if (!body) {
    return DISCORD_ERR_JSON;
  }
  discord_resp_t resp;
  DiscordStatus status = discord_request(
      conn, token, "POST", "/api/v10/users/@me/channels", body, &resp);
  free(body);
  if (status != DISCORD_OK) {
    resp_free(&resp);
    return status;
  }
  if (!resp.root || !yyjson_is_obj(resp.root) ||
      yyjson_get_int(yyjson_obj_get(resp.root, "type")) != CHANNEL_TYPE_DM) {
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  *out_channel_id = json_dup_str(resp.root, "id");
  resp_free(&resp);
  return *out_channel_id ? DISCORD_OK : DISCORD_ERR_JSON;
}

static DiscordStatus search_messages(NetConn* conn, const char* token,
                                     const char* base_path,
                                     const DiscordSearchParams* params,
                                     bool include_channel_filter,
                                     DiscordMessageList* out_list,
                                     int* out_retry_after_ms) {
  memset(out_list, 0, sizeof(*out_list));
  if (out_retry_after_ms) {
    *out_retry_after_ms = 0;
  }
  strbuf_t path_buf = {0};
  if (build_search_path(&path_buf, base_path, params, include_channel_filter) <
      0) {
    strbuf_free(&path_buf);
    return DISCORD_ERR_JSON;
  }
  discord_resp_t resp;
  DiscordStatus status =
      discord_request(conn, token, "GET", path_buf.data, NULL, &resp);
  strbuf_free(&path_buf);
  if (status == DISCORD_ERR_NOT_INDEXED) {
    if (out_retry_after_ms && resp.root) {
      double retry = yyjson_get_num(yyjson_obj_get(resp.root, "retry_after"));
      *out_retry_after_ms = retry > 0 ? (int)(retry * 1000.0) : 0;
    }
    resp_free(&resp);
    return status;
  }
  if (status != DISCORD_OK) {
    resp_free(&resp);
    return status;
  }
  if (!resp.root) {
    resp_free(&resp);
    return DISCORD_ERR_JSON;
  }
  DiscordStatus parse_status = parse_message_list(resp.root, out_list);
  resp_free(&resp);
  return parse_status;
}

DiscordStatus discord_search_guild_messages(NetConn* conn, const char* token,
                                            const char* guild_id,
                                            const DiscordSearchParams* params,
                                            DiscordMessageList* out_list,
                                            int* out_retry_after_ms) {
  if (!conn || !token || !guild_id || !out_list) {
    return DISCORD_ERR_HTTP;
  }
  char* base_path = build_path("/api/v10/guilds/%s/messages/search", guild_id);
  if (!base_path) {
    return DISCORD_ERR_JSON;
  }
  DiscordStatus status = search_messages(conn, token, base_path, params, true,
                                         out_list, out_retry_after_ms);
  free(base_path);
  return status;
}

DiscordStatus discord_search_channel_messages(NetConn* conn, const char* token,
                                              const char* channel_id,
                                              const DiscordSearchParams* params,
                                              DiscordMessageList* out_list,
                                              int* out_retry_after_ms) {
  if (!conn || !token || !channel_id || !out_list) {
    return DISCORD_ERR_HTTP;
  }
  char* base_path =
      build_path("/api/v10/channels/%s/messages/search", channel_id);
  if (!base_path) {
    return DISCORD_ERR_JSON;
  }
  DiscordStatus status = search_messages(conn, token, base_path, params, false,
                                         out_list, out_retry_after_ms);
  free(base_path);
  return status;
}

DiscordStatus discord_delete_message(NetConn* conn, const char* token,
                                     const char* channel_id,
                                     const char* message_id) {
  if (!conn || !token || !channel_id || !message_id) {
    return DISCORD_ERR_HTTP;
  }
  char* path =
      build_path("/api/v10/channels/%s/messages/%s", channel_id, message_id);
  if (!path) {
    return DISCORD_ERR_JSON;
  }
  discord_resp_t resp;
  DiscordStatus status =
      discord_request(conn, token, "DELETE", path, NULL, &resp);
  free(path);
  resp_free(&resp);
  return status;
}

DiscordStatus discord_unarchive_thread(NetConn* conn, const char* token,
                                       const char* thread_id) {
  if (!conn || !token || !thread_id) {
    return DISCORD_ERR_HTTP;
  }
  char* path = build_path("/api/v10/channels/%s", thread_id);
  if (!path) {
    return DISCORD_ERR_JSON;
  }
  discord_resp_t resp;
  DiscordStatus status = discord_request(conn, token, "PATCH", path,
                                         "{\"archived\":false}", &resp);
  free(path);
  resp_free(&resp);
  return status;
}

int discord_message_type_deletable(int type) {
  switch (type) {
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 21:
    case 24:
    case 33:
    case 34:
    case 35:
    case 56:
    case 57:
    case 64:
      return 0;
    default:
      return 1;
  }
}

void discord_login_result_free(DiscordLoginResult* result) {
  if (!result) {
    return;
  }
  free(result->user_id);
  wipe_and_free(result->token);
  free(result->mfa_ticket);
  free(result->mfa_login_instance_id);
  memset(result, 0, sizeof(*result));
}

void discord_guild_list_free(DiscordGuildList* list) {
  if (!list) {
    return;
  }
  for (size_t idx = 0; idx < list->count; idx++) {
    free(list->items[idx].id);
    free(list->items[idx].name);
  }
  free(list->items);
  list->items = NULL;
  list->count = 0;
}

void discord_channel_list_free(DiscordChannelList* list) {
  if (!list) {
    return;
  }
  for (size_t idx = 0; idx < list->count; idx++) {
    free(list->items[idx].id);
    free(list->items[idx].name);
    free(list->items[idx].recipient_id);
  }
  free(list->items);
  list->items = NULL;
  list->count = 0;
}

void discord_message_free(DiscordMessage* message) {
  free(message->id);
  free(message->channel_id);
  free(message->author_id);
  free(message->content);
  free(message->timestamp);
  free(message->raw);
  free(message->locked_parent_id);
  memset(message, 0, sizeof(*message));
}

void discord_message_list_free(DiscordMessageList* list) {
  if (!list) {
    return;
  }
  for (size_t idx = 0; idx < list->count; idx++) {
    discord_message_free(&list->items[idx]);
  }
  free(list->items);
  list->items = NULL;
  list->count = 0;
}
