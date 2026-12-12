#ifndef XCORD_CLI_JOBARGS_H_
#define XCORD_CLI_JOBARGS_H_

#include <stdbool.h>

#include "job.h"
#include "net/ssl.h"

typedef struct {
  const char* guild;
  const char* channel;
  const char* dm;
  const char* content;
  const char* author;
  const char* has;
  const char* older_than;
  const char* newer_than;
  const char* state_path;
  const char* out_path;
  long limit;
  bool me;
  bool newest_first;
  bool restart;
  bool force;
} JobArgs;

Job* jobargs_prepare(NetConn* conn, const char* token, JobKind kind,
                     const JobArgs* args);

// Parses a --limit value: a whole number >= 0 (0 means unlimited). Prints an
// error and returns false for a missing, malformed, negative or oversized
// value, so a typo can never silently turn into "no limit".
bool jobargs_parse_limit(const char* value, long* out);

// Fails with an error if any argument remains after the options, which
// happens when a value that contains spaces was not quoted. `first_extra` is
// cag_option_get_index() once option parsing has finished.
bool jobargs_reject_extra(const char* command, int argc, char** argv,
                          int first_extra);

#endif
