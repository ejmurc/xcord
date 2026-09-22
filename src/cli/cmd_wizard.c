#include "cli.h"
#include "common/strutil.h"
#include "common/tty.h"
#include "delete.h"
#include "discord/discord.h"
#include "scope.h"
#include "search.h"
#include "select.h"
#include <cargs.h>
#include <sodium.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct cag_option options[] = {
    {.identifier = 'h',
     .access_letters = "h",
     .access_name = "help",
     .description = "Show this help"},
};

typedef struct {
    char *guild_id;
    char *guild_name;
    char *channel_id;
    char *channel_name;
    bool is_dm;
} WizardTarget;

static const char *safe_label(const char *primary, const char *fallback) {
    if (primary) {
        return primary;
    }
    if (fallback) {
        return fallback;
    }
    return "(unknown)";
}

static int add_target(WizardTarget **targets, size_t *len, size_t *cap,
                      const char *guild_id, const char *guild_name,
                      const char *channel_id, const char *channel_name,
                      bool is_dm) {
    if (*len >= *cap) {
        size_t new_cap = *cap ? *cap * 2 : 8;
        WizardTarget *tmp = realloc(*targets, new_cap * sizeof(WizardTarget));
        if (!tmp) {
            return 0;
        }
        *targets = tmp;
        *cap = new_cap;
    }
    WizardTarget *t = &(*targets)[*len];
    t->guild_id = guild_id ? dup_str(guild_id) : NULL;
    t->guild_name = guild_name ? dup_str(guild_name) : NULL;
    t->channel_id = channel_id ? dup_str(channel_id) : NULL;
    t->channel_name = channel_name ? dup_str(channel_name) : NULL;
    t->is_dm = is_dm;
    if ((guild_id && !t->guild_id) || (guild_name && !t->guild_name) ||
        (channel_id && !t->channel_id) || (channel_name && !t->channel_name)) {
        free(t->guild_id);
        free(t->guild_name);
        free(t->channel_id);
        free(t->channel_name);
        return 0;
    }
    (*len)++;
    return 1;
}

static void free_targets(WizardTarget *targets, size_t count) {
    for (size_t i = 0; i < count; i++) {
        free(targets[i].guild_id);
        free(targets[i].guild_name);
        free(targets[i].channel_id);
        free(targets[i].channel_name);
    }
    free(targets);
}

static bool ask_yes_no(const char *prompt) {
    char full_prompt[256];
    snprintf(full_prompt, sizeof(full_prompt), "%s [y/N] ", prompt);
    char *line = read_line(full_prompt);
    if (!line) {
        return false;
    }
    bool yes = line[0] == 'y' || line[0] == 'Y';
    free(line);
    return yes;
}

static int append_target_results(DiscordMessageList *dest,
                                 DiscordMessageList *src) {
    dest->total_results += src->total_results;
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

int cmd_wizard(SSL *ssl, int argc, char **argv) {
    cag_option_context context;
    cag_option_init(&context, options, CAG_ARRAY_SIZE(options), argc, argv);
    while (cag_option_fetch(&context)) {
        switch (cag_option_get_identifier(&context)) {
        case 'h':
            printf("Usage: xcord wizard [OPTION]...\n");
            printf("Guided flow: pick guilds and channels, then delete every "
                   "message YOU sent there.\n");
            printf(
                "Always scoped to your own messages, never anyone else's.\n\n");
            cag_option_print(options, CAG_ARRAY_SIZE(options), stdout);
            return 0;
        case '?':
            cag_option_print_error(&context, stdout);
            return 1;
        }
    }
    char *token = cli_load_token();
    if (!token) {
        return 1;
    }
    char *self_id = NULL;
    char *self_username = NULL;
    if (discord_get_current_user(ssl, token, &self_id, &self_username) !=
            DISCORD_OK ||
        !self_id) {
        fprintf(stderr, "failed to determine your own user id\n");
        sodium_memzero(token, strlen(token));
        free(token);
        return 1;
    }
    printf("\x1b[35m=== xcord wizard: purge everything you've ever sent, "
           "guided ===\x1b[0m\n");
    printf("logged in as %s (%s)\n",
           self_username ? self_username : "(unknown)", self_id);
    printf("this ONLY ever matches messages YOU authored - never anyone "
           "else's\n\n");
    DiscordGuildList guilds;
    if (discord_get_guilds(ssl, token, &guilds) != DISCORD_OK) {
        fprintf(stderr, "failed to list guilds\n");
        free(self_id);
        free(self_username);
        sodium_memzero(token, strlen(token));
        free(token);
        return 1;
    }
    if (guilds.count == 0) {
        printf("you're not in any guilds\n");
        discord_guild_list_free(&guilds);
        free(self_id);
        free(self_username);
        sodium_memzero(token, strlen(token));
        free(token);
        return 0;
    }
    SelectItem *guild_items = calloc(guilds.count, sizeof(SelectItem));
    if (!guild_items) {
        fprintf(stderr, "out of memory\n");
        discord_guild_list_free(&guilds);
        free(self_id);
        free(self_username);
        sodium_memzero(token, strlen(token));
        free(token);
        return 1;
    }
    for (size_t i = 0; i < guilds.count; i++) {
        guild_items[i].label =
            dup_str(safe_label(guilds.items[i].name, guilds.items[i].id));
        guild_items[i].selected = 0;
    }
    int cancelled =
        interactive_multiselect("Select guild(s) to include:", guild_items,
                                guilds.count) != 0;
    WizardTarget *targets = NULL;
    size_t targets_len = 0;
    size_t targets_cap = 0;
    int out_of_memory = 0;
    if (!cancelled) {
        for (size_t g = 0; g < guilds.count && !out_of_memory; g++) {
            if (!guild_items[g].selected) {
                continue;
            }
            DiscordChannelList channels;
            if (discord_get_guild_channels(ssl, token, guilds.items[g].id,
                                           &channels) != DISCORD_OK) {
                printf("failed to list channels in %s, skipping\n",
                       safe_label(guilds.items[g].name, guilds.items[g].id));
                continue;
            }
            size_t eligible_count = 0;
            for (size_t c = 0; c < channels.count; c++) {
                if (channels.items[c].type == 0 ||
                    channels.items[c].type == 5) {
                    eligible_count++;
                }
            }
            if (eligible_count == 0) {
                printf("no text channels in %s, skipping\n",
                       safe_label(guilds.items[g].name, guilds.items[g].id));
                discord_channel_list_free(&channels);
                continue;
            }
            SelectItem *channel_items =
                calloc(eligible_count, sizeof(SelectItem));
            size_t *channel_index_map = calloc(eligible_count, sizeof(size_t));
            if (!channel_items || !channel_index_map) {
                free(channel_items);
                free(channel_index_map);
                discord_channel_list_free(&channels);
                out_of_memory = 1;
                break;
            }
            size_t idx = 0;
            for (size_t c = 0; c < channels.count; c++) {
                if (channels.items[c].type != 0 &&
                    channels.items[c].type != 5) {
                    continue;
                }
                char label[300];
                snprintf(
                    label, sizeof(label), "#%s",
                    safe_label(channels.items[c].name, channels.items[c].id));
                channel_items[idx].label = dup_str(label);
                channel_items[idx].selected = 0;
                channel_index_map[idx] = c;
                idx++;
            }
            char title[300];
            snprintf(title, sizeof(title),
                     "Select channel(s) in %s (none to skip):",
                     safe_label(guilds.items[g].name, guilds.items[g].id));
            int channel_cancelled =
                interactive_multiselect(title, channel_items, eligible_count) !=
                0;
            if (!channel_cancelled) {
                for (size_t i = 0; i < eligible_count; i++) {
                    if (!channel_items[i].selected) {
                        continue;
                    }
                    size_t c = channel_index_map[i];
                    if (!add_target(&targets, &targets_len, &targets_cap,
                                    guilds.items[g].id, guilds.items[g].name,
                                    channels.items[c].id,
                                    channels.items[c].name, false)) {
                        out_of_memory = 1;
                        break;
                    }
                }
            }
            for (size_t i = 0; i < eligible_count; i++) {
                free(channel_items[i].label);
            }
            free(channel_items);
            free(channel_index_map);
            discord_channel_list_free(&channels);
        }
    }
    for (size_t i = 0; i < guilds.count; i++) {
        free(guild_items[i].label);
    }
    free(guild_items);
    discord_guild_list_free(&guilds);
    if (cancelled) {
        printf("cancelled\n");
        free_targets(targets, targets_len);
        free(self_id);
        free(self_username);
        sodium_memzero(token, strlen(token));
        free(token);
        return 0;
    }
    if (out_of_memory) {
        fprintf(stderr, "out of memory while building selection\n");
        free_targets(targets, targets_len);
        free(self_id);
        free(self_username);
        sodium_memzero(token, strlen(token));
        free(token);
        return 1;
    }
    if (ask_yes_no("Also include your DMs?")) {
        DiscordChannelList dms;
        if (discord_get_dm_channels(ssl, token, &dms) == DISCORD_OK) {
            if (dms.count == 0) {
                printf("no DM channels found\n");
            } else {
                SelectItem *dm_items = calloc(dms.count, sizeof(SelectItem));
                if (!dm_items) {
                    out_of_memory = 1;
                } else {
                    for (size_t i = 0; i < dms.count; i++) {
                        dm_items[i].label = dup_str(
                            safe_label(dms.items[i].name, dms.items[i].id));
                        dm_items[i].selected = 0;
                    }
                    int dm_cancelled =
                        interactive_multiselect("Select DM conversation(s) to "
                                                "include (none to skip):",
                                                dm_items, dms.count) != 0;
                    if (!dm_cancelled) {
                        for (size_t i = 0; i < dms.count; i++) {
                            if (!dm_items[i].selected) {
                                continue;
                            }
                            if (!add_target(&targets, &targets_len,
                                            &targets_cap, NULL, NULL,
                                            dms.items[i].id, dms.items[i].name,
                                            true)) {
                                out_of_memory = 1;
                                break;
                            }
                        }
                    }
                    for (size_t i = 0; i < dms.count; i++) {
                        free(dm_items[i].label);
                    }
                    free(dm_items);
                }
            }
            discord_channel_list_free(&dms);
        } else {
            printf("failed to list DMs, skipping\n");
        }
    }
    if (out_of_memory) {
        fprintf(stderr, "out of memory while building selection\n");
        free_targets(targets, targets_len);
        free(self_id);
        free(self_username);
        sodium_memzero(token, strlen(token));
        free(token);
        return 1;
    }
    if (targets_len == 0) {
        printf("nothing selected, exiting\n");
        free_targets(targets, targets_len);
        free(self_id);
        free(self_username);
        sodium_memzero(token, strlen(token));
        free(token);
        return 0;
    }
    char *days_str = read_line(
        "Only messages older than how many days? (blank = no limit): ");
    char older_than[32];
    older_than[0] = '\0';
    if (days_str && days_str[0] != '\0') {
        long days = strtol(days_str, NULL, 10);
        if (days > 0) {
            snprintf(older_than, sizeof(older_than), "%ldd", days);
        }
    }
    free(days_str);
    printf("\nsearching %zu target(s), this will take a while at the current "
           "pace...\n",
           targets_len);
    DiscordMessageList all_messages;
    memset(&all_messages, 0, sizeof(all_messages));
    int search_failed = 0;
    for (size_t i = 0; i < targets_len && !search_failed; i++) {
        ResolvedScope target_scope;
        memset(&target_scope, 0, sizeof(target_scope));
        target_scope.guild_id = targets[i].guild_id;
        target_scope.guild_name = targets[i].guild_name;
        target_scope.channel_id = targets[i].channel_id;
        target_scope.channel_name = targets[i].channel_name;
        target_scope.is_dm = targets[i].is_dm;
        const char *label =
            safe_label(targets[i].channel_name, targets[i].channel_id);
        printf("[%zu/%zu] searching %s%s%s...\n", i + 1, targets_len,
               targets[i].guild_name ? targets[i].guild_name : "",
               targets[i].guild_name ? "/" : "", label);
        DiscordMessageList part;
        DiscordStatus status = run_search(
            ssl, token, &target_scope, NULL, self_id, NULL,
            older_than[0] ? older_than : NULL, NULL, 0, false, &part);
        if (status != DISCORD_OK) {
            const char *msg = discord_last_error_message();
            fprintf(stderr, "search failed for %s: http %d%s%s\n", label,
                    discord_last_http_status(), msg ? ": " : "",
                    msg ? msg : "");
            search_failed = 1;
            break;
        }
        printf("  -> %zu message(s)\n", part.count);
        if (!append_target_results(&all_messages, &part)) {
            fprintf(stderr, "out of memory merging results\n");
            search_failed = 1;
        }
    }
    if (search_failed) {
        discord_message_list_free(&all_messages);
        free_targets(targets, targets_len);
        free(self_id);
        free(self_username);
        sodium_memzero(token, strlen(token));
        free(token);
        return 1;
    }
    printf("\ntotal: %zu message(s) across %zu target(s)\n", all_messages.count,
           targets_len);
    if (all_messages.count == 0) {
        printf("nothing to delete\n");
        discord_message_list_free(&all_messages);
        free_targets(targets, targets_len);
        free(self_id);
        free(self_username);
        sodium_memzero(token, strlen(token));
        free(token);
        return 0;
    }
    printf("\x1b[33mthis will permanently delete %zu message(s). this cannot "
           "be undone.\x1b[0m\n",
           all_messages.count);
    char *confirmation = read_line(
        "Type DELETE (all caps) to proceed, anything else to cancel: ");
    int confirmed = confirmation && strcmp(confirmation, "DELETE") == 0;
    free(confirmation);
    if (!confirmed) {
        printf("cancelled, nothing was deleted\n");
        discord_message_list_free(&all_messages);
        free_targets(targets, targets_len);
        free(self_id);
        free(self_username);
        sodium_memzero(token, strlen(token));
        free(token);
        return 0;
    }
    printf("starting deletion, pace is intentionally slow (tune with "
           "XCORD_RATE_DELAY_MS/XCORD_RATE_JITTER_MS)\n");
    DeleteResult result =
        delete_messages_verbose(ssl, token, &all_messages, all_messages.count);
    printf("done: %zu deleted, %zu failed\n", result.deleted, result.failed);
    discord_message_list_free(&all_messages);
    free_targets(targets, targets_len);
    free(self_id);
    free(self_username);
    sodium_memzero(token, strlen(token));
    free(token);
    return result.failed > 0 ? 1 : 0;
}
