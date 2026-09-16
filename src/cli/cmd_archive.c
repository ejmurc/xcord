#include "cli.h"
#include "common/fsutil.h"
#include "discord/discord.h"
#include "scope.h"
#include "search.h"
#include <cargs.h>
#include <errno.h>
#include <sodium.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <yyjson.h>

static struct cag_option options[] = {
    {.identifier = 'g',
     .access_letters = "g",
     .access_name = "guild",
     .value_name = "NAME",
     .description = "Target guild (name or id)"},
    {.identifier = 'c',
     .access_letters = "c",
     .access_name = "channel",
     .value_name = "NAME",
     .description = "Target channel within --guild"},
    {.identifier = 'd',
     .access_letters = "d",
     .access_name = "dm",
     .value_name = "NAME",
     .description = "Target DM/group DM (name or id)"},
    {.identifier = 'C',
     .access_letters = NULL,
     .access_name = "content",
     .value_name = "TEXT",
     .description = "Only messages containing this text"},
    {.identifier = 'a',
     .access_letters = NULL,
     .access_name = "author",
     .value_name = "ID[,ID...]",
     .description = "Only messages from these numeric user id(s)"},
    {.identifier = 'm',
     .access_letters = NULL,
     .access_name = "me",
     .description = "Only messages from you (shortcut for --author=<your id>)"},
    {.identifier = 'H',
     .access_letters = NULL,
     .access_name = "has",
     .value_name = "TYPE",
     .description = "image|video|file|link|embed|sound"},
    {.identifier = 'o',
     .access_letters = NULL,
     .access_name = "older-than",
     .value_name = "DURATION",
     .description = "e.g. 30d, 12h, 90m"},
    {.identifier = 'n',
     .access_letters = NULL,
     .access_name = "newer-than",
     .value_name = "DURATION",
     .description = "e.g. 7d, 24h"},
    {.identifier = 'l',
     .access_letters = NULL,
     .access_name = "limit",
     .value_name = "N",
     .description = "Max messages to fetch, paginating automatically (default "
                    "25, 0 = unlimited)"},
    {.identifier = 'O',
     .access_letters = NULL,
     .access_name = "out",
     .value_name = "PATH",
     .description = "Output file (default: xcord-archive-<timestamp>.json)"},
    {.identifier = 'f',
     .access_letters = "f",
     .access_name = "force",
     .description = "Overwrite the output file if it already exists"},
    {.identifier = 'N',
     .access_letters = NULL,
     .access_name = "newest-first",
     .description = "Fetch newest matches first instead of oldest first"},
    {.identifier = 'h',
     .access_letters = "h",
     .access_name = "help",
     .description = "Show this help"},
};

static char *default_out_path(void) {
    time_t now = time(NULL);
    struct tm tm_buf;
#if defined(_WIN32)
    gmtime_s(&tm_buf, &now);
#else
    gmtime_r(&now, &tm_buf);
#endif
    char stamp[32];
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm_buf);
    int needed = snprintf(NULL, 0, "xcord-archive-%s.json", stamp);
    if (needed < 0) {
        return NULL;
    }
    char *out = malloc((size_t)needed + 1);
    if (!out) {
        return NULL;
    }
    snprintf(out, (size_t)needed + 1, "xcord-archive-%s.json", stamp);
    return out;
}

static bool write_json(const char *path, const DiscordMessageList *messages,
                       size_t count) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        fprintf(stderr, "out of memory building archive\n");
        return false;
    }
    yyjson_mut_val *root = yyjson_mut_arr(doc);
    yyjson_mut_doc_set_root(doc, root);
    for (size_t i = 0; i < count; i++) {
        yyjson_mut_val *obj = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_strcpy(
            doc, obj, "id", messages->items[i].id ? messages->items[i].id : "");
        yyjson_mut_obj_add_strcpy(
            doc, obj, "channel_id",
            messages->items[i].channel_id ? messages->items[i].channel_id : "");
        yyjson_mut_obj_add_strcpy(
            doc, obj, "author_id",
            messages->items[i].author_id ? messages->items[i].author_id : "");
        yyjson_mut_obj_add_strcpy(
            doc, obj, "content",
            messages->items[i].content ? messages->items[i].content : "");
        yyjson_mut_obj_add_strcpy(
            doc, obj, "timestamp",
            messages->items[i].timestamp ? messages->items[i].timestamp : "");
        yyjson_mut_arr_add_val(root, obj);
    }
    size_t written_len = 0;
    char *json_str = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, &written_len);
    if (!json_str) {
        fprintf(stderr, "failed to serialize archive\n");
        yyjson_mut_doc_free(doc);
        return false;
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "failed to open %s for writing: %s\n", path,
                strerror(errno));
        free(json_str);
        yyjson_mut_doc_free(doc);
        return false;
    }
    bool ok = fwrite(json_str, 1, written_len, f) == written_len;
    if (!ok) {
        fprintf(stderr, "failed writing to %s\n", path);
    }
    fclose(f);
    free(json_str);
    yyjson_mut_doc_free(doc);
    return ok;
}

int cmd_archive(SSL *ssl, int argc, char **argv) {
    const char *guild_arg = NULL;
    const char *channel_arg = NULL;
    const char *dm_arg = NULL;
    const char *content_arg = NULL;
    const char *author_arg = NULL;
    const char *has_arg = NULL;
    const char *older_than_arg = NULL;
    const char *newer_than_arg = NULL;
    const char *out_arg = NULL;
    long limit = 25;
    bool me = false;
    bool force = false;
    bool newest_first = false;
    cag_option_context context;
    cag_option_init(&context, options, CAG_ARRAY_SIZE(options), argc, argv);
    while (cag_option_fetch(&context)) {
        const char *value;
        switch (cag_option_get_identifier(&context)) {
        case 'g':
            guild_arg = cag_option_get_value(&context);
            break;
        case 'c':
            channel_arg = cag_option_get_value(&context);
            break;
        case 'd':
            dm_arg = cag_option_get_value(&context);
            break;
        case 'C':
            content_arg = cag_option_get_value(&context);
            break;
        case 'a':
            author_arg = cag_option_get_value(&context);
            break;
        case 'm':
            me = true;
            break;
        case 'H':
            has_arg = cag_option_get_value(&context);
            break;
        case 'o':
            older_than_arg = cag_option_get_value(&context);
            break;
        case 'n':
            newer_than_arg = cag_option_get_value(&context);
            break;
        case 'l':
            value = cag_option_get_value(&context);
            limit = value ? strtol(value, NULL, 10) : 0;
            break;
        case 'O':
            out_arg = cag_option_get_value(&context);
            break;
        case 'f':
            force = true;
            break;
        case 'N':
            newest_first = true;
            break;
        case 'h':
            printf("Usage: xcord archive [OPTION]...\n");
            printf("Search and save matching messages to a JSON file. Never "
                   "deletes anything.\n");
            printf("Matches messages from anyone by default; use --me or "
                   "--author to narrow by sender.\n");
            printf(
                "Fetches up to 25 matches by default, paginating "
                "automatically; raise --limit or set it to 0 for no cap.\n\n");
            cag_option_print(options, CAG_ARRAY_SIZE(options), stdout);
            return 0;
        case '?':
            cag_option_print_error(&context, stdout);
            return 1;
        }
    }
    if (author_arg && me) {
        fprintf(stderr, "--author and --me cannot be used together\n");
        return 1;
    }
    char *generated_path = out_arg ? NULL : default_out_path();
    const char *final_out_path = out_arg ? out_arg : generated_path;
    if (!final_out_path) {
        fprintf(stderr, "failed to generate a default output path\n");
        return 1;
    }
    if (!force && file_exists(final_out_path)) {
        fprintf(stderr, "%s already exists, pass --force to overwrite\n",
                final_out_path);
        free(generated_path);
        return 1;
    }
    char *token = cli_load_token();
    if (!token) {
        free(generated_path);
        return 1;
    }
    ResolvedScope scope;
    ScopeStatus scope_status =
        scope_resolve(ssl, token, guild_arg, channel_arg, dm_arg, &scope);
    if (scope_status != SCOPE_OK) {
        free(generated_path);
        sodium_memzero(token, strlen(token));
        free(token);
        return 1;
    }
    DiscordMessageList messages;
    DiscordStatus status;
    if (me) {
        char *self_id = NULL;
        char *self_username = NULL;
        DiscordStatus whoami_status =
            discord_get_current_user(ssl, token, &self_id, &self_username);
        if (whoami_status != DISCORD_OK || !self_id) {
            fprintf(stderr, "failed to determine your own user id for --me\n");
            scope_free(&scope);
            free(generated_path);
            sodium_memzero(token, strlen(token));
            free(token);
            return 1;
        }
        status = run_search(ssl, token, &scope, content_arg, self_id, has_arg,
                            older_than_arg, newer_than_arg, limit, newest_first,
                            &messages);
        free(self_id);
        free(self_username);
    } else {
        status = run_search(ssl, token, &scope, content_arg, author_arg,
                            has_arg, older_than_arg, newer_than_arg, limit,
                            newest_first, &messages);
    }
    scope_free(&scope);
    sodium_memzero(token, strlen(token));
    free(token);
    if (status != DISCORD_OK) {
        const char *msg = discord_last_error_message();
        fprintf(stderr, "search failed: http %d%s%s\n",
                discord_last_http_status(), msg ? ": " : "", msg ? msg : "");
        free(generated_path);
        return 1;
    }
    size_t count = messages.count;
    printf("%zu message(s) matched (discord reports %d total)\n", count,
           messages.total_results);
    if (messages.total_results > 0 &&
        (size_t)messages.total_results > messages.count) {
        printf("note: discord reports more results than were fetched; raise "
               "--limit (or set it to 0) to fetch more\n");
    }
    bool ok = write_json(final_out_path, &messages, count);
    discord_message_list_free(&messages);
    if (!ok) {
        free(generated_path);
        return 1;
    }
    printf("wrote %zu message(s) to %s\n", count, final_out_path);
    free(generated_path);
    return 0;
}
