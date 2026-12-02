#pragma once
#include <openssl/ssl.h>
#include <stddef.h>

#include "discord/discord.h"

typedef struct {
  size_t deleted;
  size_t failed;
} DeleteResult;

DeleteResult delete_messages_verbose(SSL* ssl, const char* token,
                                     const DiscordMessageList* messages,
                                     size_t count);
