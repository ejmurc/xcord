#include "fsutil.h"
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

int file_exists(const char *path) {
#if defined(_WIN32)
    return _access(path, 0) == 0;
#else
    return access(path, 0) == 0;
#endif
}
