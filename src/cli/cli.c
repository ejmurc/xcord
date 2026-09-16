#include "cli.h"
#include "common/fsutil.h"
#include "common/tty.h"
#include "credentials/credentials.h"
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XCORD_APP_NAME "xcord"

int cli_credentials_exist(void) {
    char *filepath = get_credentials_filepath(XCORD_APP_NAME);
    if (!filepath) {
        return 0;
    }
    int exists = file_exists(filepath);
    free(filepath);
    return exists;
}

char *cli_load_token(void) {
    if (!cli_credentials_exist()) {
        fprintf(stderr, "not logged in, run `xcord login`\n");
        return NULL;
    }
    char *filepath = get_credentials_filepath(XCORD_APP_NAME);
    if (!filepath) {
        fprintf(stderr, "could not resolve credentials path\n");
        return NULL;
    }
    printf("passphrase: ");
    char *passphrase = get_password();
    if (!passphrase) {
        fprintf(stderr, "failed to read passphrase\n");
        free(filepath);
        return NULL;
    }
    char *token = load_credentials(filepath, passphrase);
    sodium_memzero(passphrase, strlen(passphrase));
    free(passphrase);
    free(filepath);
    if (!token) {
        fprintf(stderr, "incorrect passphrase or corrupted credentials\n");
        return NULL;
    }
    return token;
}
