#include <cargs.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "common/tty.h"
#include "credentials/credentials.h"
#include "discord/discord.h"
#include "ui.h"

#define XCORD_APP_NAME "xcord"

static struct cag_option options[] = {{.identifier = 'h',
                                       .access_letters = "h",
                                       .access_name = "help",
                                       .description = "Show this help"}};

static char* prompt_line(const char* label) {
  fprintf(stderr, "%s", label);
  fflush(stderr);
  size_t cap = 64;
  size_t len = 0;
  char* buf = malloc(cap);
  if (!buf) {
    return NULL;
  }
  int ch;
  while ((ch = getchar()) != '\n' && ch != EOF) {
    if (len + 1 >= cap) {
      cap *= 2;
      char* tmp = realloc(buf, cap);
      if (!tmp) {
        free(buf);
        return NULL;
      }
      buf = tmp;
    }
    buf[len++] = (char)ch;
  }
  if (ch == EOF && len == 0) {
    free(buf);
    return NULL;
  }
  buf[len] = '\0';
  return buf;
}

static int method_available(const DiscordLoginResult* result,
                            const char* method) {
  if (strcmp(method, "totp") == 0) {
    return result->mfa_totp_available;
  }
  if (strcmp(method, "sms") == 0) {
    return result->mfa_sms_available;
  }
  if (strcmp(method, "backup") == 0) {
    return result->mfa_backup_available;
  }
  return 0;
}

static const char* default_mfa_method(const DiscordLoginResult* result) {
  if (result->mfa_totp_available) {
    return "totp";
  }
  if (result->mfa_sms_available) {
    return "sms";
  }
  if (result->mfa_backup_available) {
    return "backup";
  }
  return NULL;
}

static const char* choose_mfa_method(const DiscordLoginResult* result) {
  const char* fallback = default_mfa_method(result);
  int count = result->mfa_totp_available + result->mfa_sms_available +
              result->mfa_backup_available;
  if (!fallback || count < 2) {
    return fallback;
  }
  fprintf(stderr, "available methods:%s%s%s\n",
          result->mfa_totp_available ? " totp" : "",
          result->mfa_sms_available ? " sms" : "",
          result->mfa_backup_available ? " backup" : "");
  char* choice = prompt_line("method: ");
  const char* picked = fallback;
  if (choice && *choice && method_available(result, choice)) {
    picked = strcmp(choice, "totp") == 0
                 ? "totp"
                 : (strcmp(choice, "sms") == 0 ? "sms" : "backup");
  }
  free(choice);
  return picked;
}

static void report_failure(const char* what) {
  const char* msg = discord_last_error_message();
  ui_error("%s: http %d, code %d%s%s", what, discord_last_http_status(),
           discord_last_error_code(), msg ? ", " : "", msg ? msg : "");
}

int cmd_login(NetConn* conn, int argc, char** argv) {
  cag_option_context context;
  cag_option_init(&context, options, CAG_ARRAY_SIZE(options), argc, argv);
  while (cag_option_fetch(&context)) {
    switch (cag_option_get_identifier(&context)) {
      case 'h':
        printf("Usage: xcord login [OPTION]...\n");
        printf("Log in to Discord and save an encrypted local token.\n\n");
        cag_option_print(options, CAG_ARRAY_SIZE(options), stdout);
        return 0;
      case '?':
        cag_option_print_error(&context, stderr);
        return 1;
    }
  }
  char* fingerprint = NULL;
  if (discord_get_fingerprint(conn, &fingerprint) == DISCORD_OK) {
    discord_set_fingerprint(fingerprint);
  }
  free(fingerprint);
  char* email = prompt_line("email: ");
  if (!email) {
    ui_error("failed to read email");
    return 1;
  }
  fprintf(stderr, "password: ");
  char* password = get_password();
  if (!password) {
    ui_error("failed to read password");
    free(email);
    return 1;
  }
  DiscordLoginResult login_result;
  DiscordStatus status = discord_login(conn, email, password, &login_result);
  free(email);
  sodium_memzero(password, strlen(password));
  free(password);
  if (status == DISCORD_ERR_MFA_REQUIRED) {
    const char* method = choose_mfa_method(&login_result);
    if (!method) {
      ui_error("%s", login_result.mfa_webauthn_available
                         ? "this account only offers security keys, which "
                           "xcord does not support"
                         : "account requires mfa but no supported method was "
                           "reported");
      discord_login_result_free(&login_result);
      return 1;
    }
    if (strcmp(method, "sms") == 0) {
      char* phone = NULL;
      if (discord_send_mfa_sms(conn, login_result.mfa_ticket, &phone) !=
          DISCORD_OK) {
        report_failure("failed to send sms code");
        discord_login_result_free(&login_result);
        return 1;
      }
      fprintf(stderr, "code sent to %s\n", phone ? phone : "your phone");
      free(phone);
    }
    int label_len = snprintf(NULL, 0, "%s code: ", method);
    char* label = label_len >= 0 ? malloc((size_t)label_len + 1) : NULL;
    char* code = NULL;
    if (label) {
      snprintf(label, (size_t)label_len + 1, "%s code: ", method);
      code = prompt_line(label);
      free(label);
    }
    if (!code) {
      ui_error("failed to read mfa code");
      discord_login_result_free(&login_result);
      return 1;
    }
    DiscordLoginResult mfa_result;
    status = discord_verify_mfa(conn, method, login_result.mfa_ticket,
                                login_result.mfa_login_instance_id, code,
                                &mfa_result);
    free(code);
    discord_login_result_free(&login_result);
    login_result = mfa_result;
  }
  if (status != DISCORD_OK || !login_result.token) {
    report_failure("login failed");
    discord_login_result_free(&login_result);
    return 1;
  }
  fprintf(stderr, "choose a local passphrase to encrypt the saved token\n");
  fprintf(stderr, "passphrase: ");
  char* passphrase = get_password();
  if (!passphrase) {
    ui_error("failed to read passphrase");
    discord_login_result_free(&login_result);
    return 1;
  }
  fprintf(stderr, "confirm passphrase: ");
  char* confirm = get_password();
  if (!confirm) {
    ui_error("failed to read passphrase");
    sodium_memzero(passphrase, strlen(passphrase));
    free(passphrase);
    discord_login_result_free(&login_result);
    return 1;
  }
  int mismatch = strcmp(passphrase, confirm) != 0;
  sodium_memzero(confirm, strlen(confirm));
  free(confirm);
  if (mismatch) {
    ui_error("passphrases did not match");
    sodium_memzero(passphrase, strlen(passphrase));
    free(passphrase);
    discord_login_result_free(&login_result);
    return 1;
  }
  char* filepath = get_credentials_filepath(XCORD_APP_NAME);
  int save_status =
      filepath ? save_credentials(filepath, login_result.token, passphrase) : 1;
  sodium_memzero(passphrase, strlen(passphrase));
  free(passphrase);
  free(filepath);
  if (save_status != 0) {
    ui_error("failed to save credentials");
    discord_login_result_free(&login_result);
    return 1;
  }
  if (login_result.update_password_required) {
    fprintf(stderr, "discord requires you to change your password soon\n");
  }
  fprintf(stderr, "logged in as %s\n",
          login_result.user_id ? login_result.user_id : "(unknown)");
  discord_login_result_free(&login_result);
  return 0;
}
