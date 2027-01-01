#ifndef EXT_CONFINE_RLIMIT_H
#define EXT_CONFINE_RLIMIT_H
/* The bounds a resource limit holds exactly, on both POSIX drivers. */
#include "confine.h"
#include <errno.h>
#include <sys/resource.h>

typedef struct {
  int64_t open_files, cpu_ms, memory; /* 0: no bound */
} ext_confine_limits;

static inline void ext_confine_limits_of(yyjson_val *grant, ext_confine_limits *l) {
  yyjson_val *resources = yyjson_obj_get(grant, "resources");
  *l = (ext_confine_limits){0, 0, 0};
  ext_int64(yyjson_obj_get(resources, "openFiles"), &l->open_files);
  ext_int64(yyjson_obj_get(resources, "cpuTimeMs"), &l->cpu_ms);
  ext_int64(yyjson_obj_get(resources, "memoryBytes"), &l->memory);
}
static inline int ext_confine_limit(int resource, int64_t value) {
  struct rlimit limit = {(rlim_t)value, (rlim_t)value};
  return value && setrlimit(resource, &limit) ? errno : 0;
}
/* CPU time is in whole seconds, rounded up. Memory is the caller's to apply where the OS enforces it. */
static inline int ext_confine_limits_apply(const ext_confine_limits *l) {
  int error = ext_confine_limit(RLIMIT_NOFILE, l->open_files);
  return error ? error : ext_confine_limit(RLIMIT_CPU, l->cpu_ms / 1000 + (l->cpu_ms % 1000 != 0));
}
#endif
