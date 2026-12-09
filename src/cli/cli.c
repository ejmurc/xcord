#include "cli.h"

#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/fsutil.h"
#include "common/tty.h"
#include "credentials/credentials.h"
#include "ui.h"

#define XCORD_APP_NAME "xcord"

int cli_credentials_exist(void) {
  char* filepath = get_credentials_filepath(XCORD_APP_NAME);
  if (!filepath) {
    return 0;
  }
  int exists = file_exists(filepath);
  free(filepath);
  return exists;
}

char* cli_load_token(void) {
  if (!cli_credentials_exist()) {
    ui_error("not logged in, run `xcord login`");
    return NULL;
  }
  char* filepath = get_credentials_filepath(XCORD_APP_NAME);
  if (!filepath) {
    ui_error("could not resolve credentials path");
    return NULL;
  }
  fprintf(stderr, "passphrase: ");
  char* passphrase = get_password();
  if (!passphrase) {
    ui_error("failed to read passphrase");
    free(filepath);
    return NULL;
  }
  char* token = load_credentials(filepath, passphrase);
  sodium_memzero(passphrase, strlen(passphrase));
  free(passphrase);
  free(filepath);
  if (!token) {
    ui_error("incorrect passphrase or corrupted credentials");
    return NULL;
  }
  return token;
}
