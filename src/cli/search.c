#include "search.h"
#include "common/timeutil.h"
#include "filters.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PAGES 200

static DiscordStatus search_with_retry(SSL *ssl, const char *token,
                                       const ResolvedScope *scope,
                                       const DiscordSearchParams *params,
                                       DiscordMessageList *out_list) {
    for (int attempt = 0; attempt < 15; attempt++) {
        int retry_after_ms = 0;
        DiscordStatus status;
        if (scope->is_dm) {
            status = discord_search_channel_messages(ssl, token,
                                                     scope->channel_id, params,
                                                     out_list, &retry_after_ms);
        } else if (scope->channel_id) {
            DiscordSearchParams scoped_params = *params;
            scoped_params.channel_id = scope->channel_id;
            status = discord_search_guild_messages(ssl, token, scope->guild_id,
                                                   &scoped_params, out_list,
                                                   &retry_after_ms);
        } else {
            status = discord_search_guild_messages(
                ssl, token, scope->guild_id, params, out_list, &retry_after_ms);
        }
        if (status == DISCORD_ERR_NOT_INDEXED) {
            printf("waiting for indexing to finish...\n");
            sleep_ms(retry_after_ms > 0 ? retry_after_ms : 2000);
            continue;
        }
        if (status == DISCORD_ERR_RATE_LIMITED) {
            continue;
        }
        return status;
    }
    fprintf(stderr, "gave up waiting for search to become available\n");
    return DISCORD_ERR_TRANSPORT;
}

static int append_page(DiscordMessageList *dest, DiscordMessageList *src) {
    dest->total_results = src->total_results;
    if (src->count == 0) {
        discord_message_list_free(src);
        return 1;
    }
    DiscordMessage *merged = realloc(dest->items, (dest->count + src->count) *
                                                      sizeof(DiscordMessage));
    if (!merged) {
        discord_message_list_free(src);
        return 0;
    }
    dest->items = merged;
    memcpy(dest->items + dest->count, src->items,
           src->count * sizeof(DiscordMessage));
    dest->count += src->count;
    free(src->items);
    src->items = NULL;
    src->count = 0;
    return 1;
}

static void truncate_list(DiscordMessageList *list, size_t max_count) {
    if (list->count <= max_count) {
        return;
    }
    for (size_t i = max_count; i < list->count; i++) {
        free(list->items[i].id);
        free(list->items[i].channel_id);
        free(list->items[i].author_id);
        free(list->items[i].content);
        free(list->items[i].timestamp);
    }
    list->count = max_count;
}

DiscordStatus run_search(SSL *ssl, const char *token,
                         const ResolvedScope *scope, const char *content,
                         const char *author_id, const char *has,
                         const char *older_than, const char *newer_than,
                         long limit, bool newest_first,
                         DiscordMessageList *out_list) {
    memset(out_list, 0, sizeof(*out_list));
    BuiltFilters filters;
    if (!filters_build(content, author_id, has, older_than, newer_than, 0,
                       newest_first, &filters)) {
        return DISCORD_ERR_JSON;
    }
    DiscordStatus status = DISCORD_OK;
    for (int page = 0; page < MAX_PAGES; page++) {
        DiscordMessageList part;
        status = search_with_retry(ssl, token, scope, &filters.params, &part);
        if (status != DISCORD_OK) {
            break;
        }
        size_t page_count = part.count;
        if (!append_page(out_list, &part)) {
            status = DISCORD_ERR_JSON;
            break;
        }
        printf("fetched %zu message(s) so far...\n", out_list->count);
        if (page_count == 0) {
            break;
        }
        if (limit > 0 && out_list->count >= (size_t)limit) {
            break;
        }
        if (out_list->total_results > 0 &&
            out_list->count >= (size_t)out_list->total_results) {
            break;
        }
        filters.params.offset += (int)page_count;
    }
    filters_free(&filters);
    if (status != DISCORD_OK) {
        discord_message_list_free(out_list);
        return status;
    }
    if (limit > 0) {
        truncate_list(out_list, (size_t)limit);
    }
    return DISCORD_OK;
}
