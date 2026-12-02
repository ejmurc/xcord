#pragma once
#include <stdbool.h>

#include "discord/discord.h"
#include "scope.h"

DiscordStatus run_search(SSL* ssl, const char* token,
                         const ResolvedScope* scope, const char* content,
                         const char* author_id, const char* has,
                         const char* older_than, const char* newer_than,
                         long limit, bool newest_first,
                         DiscordMessageList* out_list);
