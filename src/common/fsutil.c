#include "fsutil.h"

#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <io.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

int file_exists(const char* path) {
#if defined(_WIN32)
  return _access(path, 0) == 0;
#else
  return access(path, 0) == 0;
#endif
}

int fs_sync(FILE* f) {
  if (fflush(f) != 0) {
    return -1;
  }
#if defined(_WIN32)
  return _commit(_fileno(f)) == 0 ? 0 : -1;
#else
  return fsync(fileno(f)) == 0 ? 0 : -1;
#endif
}

long long fs_tell(FILE* f) {
#if defined(_WIN32)
  return (long long)_ftelli64(f);
#else
  return (long long)ftello(f);
#endif
}

long long fs_file_size(const char* path) {
#if defined(_WIN32)
  struct _stat64 st;
  if (_stat64(path, &st) != 0) {
    return -1;
  }
#else
  struct stat st;
  if (stat(path, &st) != 0) {
    return -1;
  }
#endif
  return (long long)st.st_size;
}

int fs_truncate(const char* path, long long size) {
#if defined(_WIN32)
  int fd = _open(path, _O_WRONLY | _O_BINARY);
  if (fd < 0) {
    return -1;
  }
  int rc = _chsize_s(fd, size);
  _close(fd);
  return rc == 0 ? 0 : -1;
#else
  return truncate(path, (off_t)size) == 0 ? 0 : -1;
#endif
}

int fs_remove(const char* path) { return remove(path) == 0 ? 0 : -1; }

int fs_write_atomic(const char* path, const char* data, size_t len) {
  size_t tmp_len = strlen(path) + 5;
  char* tmp = malloc(tmp_len);
  if (!tmp) {
    return -1;
  }
  snprintf(tmp, tmp_len, "%s.tmp", path);
#if defined(_WIN32)
  FILE* f = fopen(tmp, "wb");
#else
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  FILE* f = fd >= 0 ? fdopen(fd, "wb") : NULL;
  if (fd >= 0 && !f) {
    close(fd);
  }
#endif
  if (!f) {
    free(tmp);
    return -1;
  }
  int ok = fwrite(data, 1, len, f) == len && fs_sync(f) == 0;
  ok = fclose(f) == 0 && ok;
  if (ok) {
#if defined(_WIN32)
    ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    ok = rename(tmp, path) == 0;
#endif
  }
  if (!ok) {
    remove(tmp);
  }
  free(tmp);
  return ok ? 0 : -1;
}
