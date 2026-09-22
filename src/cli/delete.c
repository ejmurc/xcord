#include "delete.h"
#include "common/rawterm.h"
#include <stdbool.h>
#include <stdio.h>
#include <time.h>

static void print_time_prefix(bool color) {
    time_t now = time(NULL);
    struct tm tm_buf;
#if defined(_WIN32)
    localtime_s(&tm_buf, &now);
#else
    localtime_r(&now, &tm_buf);
#endif
    char buf[16];
    strftime(buf, sizeof(buf), "%H:%M:%S", &tm_buf);
    if (color) {
        printf("\x1b[90m[%s]\x1b[0m ", buf);
    } else {
        printf("[%s] ", buf);
    }
}

static int delete_with_retry(SSL *ssl, const char *token,
                             const char *channel_id, const char *message_id) {
    for (int attempt = 0; attempt < 5; attempt++) {
        DiscordStatus status =
            discord_delete_message(ssl, token, channel_id, message_id);
        if (status == DISCORD_OK) {
            return 1;
        }
        if (status != DISCORD_ERR_RATE_LIMITED) {
            return 0;
        }
    }
    return 0;
}

DeleteResult delete_messages_verbose(SSL *ssl, const char *token,
                                     const DiscordMessageList *messages,
                                     size_t count) {
    DeleteResult result;
    result.deleted = 0;
    result.failed = 0;
    bool color = stdout_is_tty();
    for (size_t i = 0; i < count; i++) {
        const DiscordMessage *msg = &messages->items[i];
        print_time_prefix(color);
        if (color) {
            printf(
                "\x1b[36m-> DELETE /api/v10/channels/%s/messages/%s\x1b[0m\n",
                msg->channel_id ? msg->channel_id : "?",
                msg->id ? msg->id : "?");
        } else {
            printf("-> DELETE /api/v10/channels/%s/messages/%s\n",
                   msg->channel_id ? msg->channel_id : "?",
                   msg->id ? msg->id : "?");
        }
        print_time_prefix(color);
        if (color) {
            printf("\x1b[90m   author=%s ts=%s \"%.60s\"\x1b[0m\n",
                   msg->author_id ? msg->author_id : "?",
                   msg->timestamp ? msg->timestamp : "?",
                   msg->content ? msg->content : "");
        } else {
            printf("   author=%s ts=%s \"%.60s\"\n",
                   msg->author_id ? msg->author_id : "?",
                   msg->timestamp ? msg->timestamp : "?",
                   msg->content ? msg->content : "");
        }
        int ok = delete_with_retry(ssl, token, msg->channel_id, msg->id);
        if (ok) {
            result.deleted++;
        } else {
            result.failed++;
        }
        print_time_prefix(color);
        if (color) {
            printf("%s<- %s\x1b[0m (%zu/%zu processed, %zu failed)\n",
                   ok ? "\x1b[32m" : "\x1b[31m", ok ? "204 OK" : "FAILED",
                   i + 1, count, result.failed);
        } else {
            printf("<- %s (%zu/%zu processed, %zu failed)\n",
                   ok ? "204 OK" : "FAILED", i + 1, count, result.failed);
        }
    }
    return result;
}
