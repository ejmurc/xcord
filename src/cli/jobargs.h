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

#endif
