#ifndef XCORD_CREDENTIALS_CREDENTIALS_H_
#define XCORD_CREDENTIALS_CREDENTIALS_H_

char* get_credentials_filepath(const char* appname);
char* get_job_filepath(const char* appname, const char* name);
int save_credentials(const char* filepath, const char* credentials,
                     const char* password);
char* load_credentials(const char* filepath, const char* password);

#endif
