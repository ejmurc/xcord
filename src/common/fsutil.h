#ifndef XCORD_COMMON_FSUTIL_H_
#define XCORD_COMMON_FSUTIL_H_

#include <stddef.h>
#include <stdio.h>

int file_exists(const char* path);
int fs_write_atomic(const char* path, const char* data, size_t len);
int fs_sync(FILE* f);
long long fs_tell(FILE* f);
long long fs_file_size(const char* path);
int fs_truncate(const char* path, long long size);
int fs_remove(const char* path);

#endif
