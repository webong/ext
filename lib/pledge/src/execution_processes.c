/* Ordinary command nodes share the execution graph's native channel mechanics.
 * This owns process groups/jobs, exit status and reaping; callers own policy
 * and borrowed I/O handles. No guest protocol is imposed on a command. */
#include "execution_processes.h"
#include "channel.h"
#include "confine.h"
#include "services.h"
#include "sync.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#define get yyjson_obj_get
#define LIMIT 1024
struct ext_execution_processes {
  pthread_mutex_t mu;
  int closed;
  uint64_t next;
  struct {
    uint64_t id;
    ext_channel *channel;
    char *boundary; /* its report; NULL is none */
  } nodes[LIMIT];
};
ext_execution_processes *ext_execution_processes_new(void) {
  ext_execution_processes *p = calloc(1, sizeof *p);
  if (p) {
    if (pthread_mutex_init(&p->mu, NULL)) {
      free(p);
      return NULL;
    }
    p->next = 1;
  }
  return p;
}
static void release(ext_execution_processes *p, size_t slot) {
  ext_channel_destroy(p->nodes[slot].channel);
  p->nodes[slot].channel = NULL;
  free(p->nodes[slot].boundary);
  p->nodes[slot].boundary = NULL;
}
void ext_execution_processes_shutdown(ext_execution_processes *p) {
  if (!p)
    return;
  pthread_mutex_lock(&p->mu);
  p->closed = 1;
  /* Children are created after their callers; release in reverse creation
   * order. */
  for (;;) {
    size_t selected = LIMIT;
    uint64_t newest = 0;
    for (size_t i = 0; i < LIMIT; i++)
      if (p->nodes[i].channel && p->nodes[i].id > newest) {
        newest = p->nodes[i].id;
        selected = i;
      }
    if (selected == LIMIT)
      break;
    release(p, selected);
  }
  pthread_mutex_unlock(&p->mu);
}
void ext_execution_processes_free(ext_execution_processes *p) {
  if (!p)
    return;
  ext_execution_processes_shutdown(p);
  pthread_mutex_destroy(&p->mu);
  free(p);
}
static int string(yyjson_val *v, size_t limit, int empty) {
  return yyjson_is_str(v) && yyjson_get_len(v) <= limit &&
         (empty || yyjson_get_len(v)) &&
         strlen(yyjson_get_str(v)) == yyjson_get_len(v);
}
static int strings(yyjson_val *v, char **out, size_t max, size_t limit) {
  if (!yyjson_is_arr(v) || yyjson_arr_size(v) > max)
    return 0;
  for (size_t i = 0; i < yyjson_arr_size(v); i++) {
    yyjson_val *item = yyjson_arr_get(v, i);
    if (!string(item, limit, 1))
      return 0;
    out[i] = (char *)yyjson_get_str(item);
  }
  return 1;
}
static ext_pledge_status start(ext_execution_processes *p, yyjson_val *in,
                               uint64_t *id) {
  if (!EXT_FIELDS(in, "external_liveness", "artifact", "executable",
                  "arguments", "environment", "directory", "standard",
                  "extra_fds", "sandbox", "terminal") ||
      !string(get(in, "executable"), 4096, 0) ||
      !ext_path_is_absolute(yyjson_get_str(get(in, "executable"))) ||
      (get(in, "directory") && !string(get(in, "directory"), 4096, 0)))
    return EXT_PLEDGE_INVALID;
  char *args[258] = {0}, *env[257] = {0};
  int extras[62];
  ext_launch launch = {0};
  launch.command = 2;
  launch.map_extra = 1;
  if (get(in, "external_liveness") &&
      !yyjson_is_bool(get(in, "external_liveness")))
    return EXT_PLEDGE_INVALID;
  launch.external_liveness = yyjson_get_bool(get(in, "external_liveness"));
  launch.path = yyjson_get_str(get(in, "executable"));
  args[0] = (char *)launch.path;
  if (!strings(get(in, "arguments"), args + 1, 256, 4096) ||
      !strings(get(in, "environment"), env, 256, 8192))
    return EXT_PLEDGE_INVALID;
  for (size_t i = 0; env[i]; i++)
    if (!strchr(env[i], '=') || env[i][0] == '=')
      return EXT_PLEDGE_INVALID;
  launch.arguments = args;
  launch.environment = env;
  launch.directory = yyjson_get_str(get(in, "directory"));
  yyjson_val *std = get(in, "standard"), *extra = get(in, "extra_fds"),
             *terminal = get(in, "terminal");
  if (terminal) { /* instead of standard streams, and never descriptor 0 */
    int64_t n;
    if (std || !ext_int64(terminal, &n) || n < 1 || n > INTPTR_MAX)
      return EXT_PLEDGE_INVALID;
#ifndef _WIN32
    if (n > INT_MAX || !isatty((int)n))
      return EXT_PLEDGE_INVALID;
#endif
    launch.terminal = (intptr_t)n;
  } else if (!yyjson_is_arr(std) || yyjson_arr_size(std) != 3)
    return EXT_PLEDGE_INVALID;
  if ((extra && (!yyjson_is_arr(extra) || yyjson_arr_size(extra) > 62)))
    return EXT_PLEDGE_INVALID;
  for (size_t i = 0; std && i < 3; i++) {
    int64_t n;
    if (!ext_int64(yyjson_arr_get(std, i), &n) || n < 0 || n > INTPTR_MAX)
      return EXT_PLEDGE_INVALID;
#ifndef _WIN32
    if (n > INT_MAX)
      return EXT_PLEDGE_INVALID;
#endif
    launch.standard[i] = (intptr_t)n;
  }
  launch.extra_count = yyjson_arr_size(extra);
  launch.extra_fds = extras;
  for (size_t i = 0; i < launch.extra_count; i++) {
    int64_t n;
    if (!ext_int64(yyjson_arr_get(extra, i), &n) || n < 0 || n > INT_MAX)
      return EXT_PLEDGE_INVALID;
    extras[i] = (int)n;
  }
  size_t slot = 0;
  while (slot < LIMIT && p->nodes[slot].channel)
    slot++;
  if (slot == LIMIT)
    return EXT_PLEDGE_CAPACITY;
  ext_sandbox *sandbox = NULL;
  yyjson_val *confined = get(in, "sandbox");
  ext_pledge_status status = EXT_PLEDGE_OK;
  if (confined && !yyjson_is_null(confined)) {
    status = ext_sandbox_open(launch.path, env, confined, &sandbox, NULL);
    if (!status) {
#ifndef _WIN32
      sandbox->terminal = (int)launch.terminal;
#endif
      launch.sandbox = sandbox;
      launch.environment = sandbox->environment;
    }
  }
  if (!status)
    status = ext_channel_open(&launch, &p->nodes[slot].channel);
  if (!status) {
    *id = p->next++;
    p->nodes[slot].id = *id;
    if (sandbox) { /* the node outlives the sandbox it was started in */
      p->nodes[slot].boundary = sandbox->report;
      sandbox->report = NULL;
    }
  }
  ext_sandbox_close(sandbox);
  return status;
}
ext_pledge_status ext_execution_processes_call(ext_execution_processes *p,
                                               const char *op, yyjson_val *in,
                                               char **out, size_t *len) {
  ext_pledge_status status = EXT_PLEDGE_OK;
  char fixed[128];
  const char *result = fixed;
  char *report = NULL;
  pthread_mutex_lock(&p->mu);
  if (p->closed)
    status = EXT_PLEDGE_CLOSED;
  else if (!strcmp(op, "process_start")) {
    uint64_t id = 0;
    status = start(p, in, &id);
    snprintf(fixed, sizeof fixed, "%llu", (unsigned long long)id);
  } else if (!strcmp(op, "process_poll") || !strcmp(op, "process_close") ||
             !strcmp(op, "process_boundary")) {
    int64_t id = 0;
    size_t slot = 0;
    if (!EXT_FIELDS(in, "id") || !ext_int64(get(in, "id"), &id) || id < 1)
      status = EXT_PLEDGE_INVALID;
    else {
      while (slot < LIMIT &&
             (!p->nodes[slot].channel || p->nodes[slot].id != (uint64_t)id))
        slot++;
      if (slot == LIMIT)
        status = EXT_PLEDGE_NOT_FOUND;
      else if (!strcmp(op, "process_close")) {
        release(p, slot);
        result = "null";
      } else if (!strcmp(op, "process_boundary")) {
        /* Copied before the lock is let go: closing the node frees it. */
        const char *held = p->nodes[slot].boundary;
        result = report = strdup(held ? held : EXT_SANDBOX_NONE_REPORT);
        if (!report)
          status = EXT_PLEDGE_NOMEM;
      } else
        snprintf(
            fixed, sizeof fixed, "{\"pid\":%llu,\"exit\":%d}",
            (unsigned long long)ext_channel_process_id(p->nodes[slot].channel),
            ext_channel_exit_code(p->nodes[slot].channel));
    }
  } else
    status = EXT_PLEDGE_UNSUPPORTED;
  pthread_mutex_unlock(&p->mu);
  if (!status) {
    *out = report ? report : strdup(result);
    if (!*out)
      return EXT_PLEDGE_NOMEM;
    *len = strlen(*out);
  }
  return status;
}
