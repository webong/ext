#define _GNU_SOURCE
#include "session_posix.h"

#include <signal.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(__linux__) && !defined(__ANDROID__)
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#define EXT_HAVE_PROCESSES 1
#elif defined(__APPLE__) && TARGET_OS_OSX
#include <libproc.h>
#define EXT_HAVE_PROCESSES 1
#endif

#if defined(EXT_HAVE_PROCESSES)
typedef struct {
  pid_t pid, parent, session;
  int ours;
} process;
typedef struct {
  process *items;
  size_t count, size;
} processes;
static int add(processes *all, process p) {
  if (all->count == all->size) {
    size_t size = all->size ? all->size * 2 : 512;
    process *grown = realloc(all->items, size * sizeof *grown);
    if (!grown) return 0;
    all->items = grown;
    all->size = size;
  }
  all->items[all->count++] = p;
  return 1;
}

/* The processes that are not over yet. */
#if defined(__linux__)
static void list(processes *all) {
  DIR *directory = opendir("/proc");
  if (!directory) return;
  for (struct dirent *entry; (entry = readdir(directory));) {
    char path[32], text[512], state;
    pid_t pid = (pid_t)atol(entry->d_name);
    int parent, session;
    if (pid < 1) continue;
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) continue;
    ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    text[n > 0 ? n : 0] = 0;
    char *name_end = strrchr(text, ')'); /* the name can hold anything */
    if (!name_end || sscanf(name_end + 1, " %c %d %*d %d", &state, &parent, &session) != 3 || state == 'Z' || state == 'X') continue;
    if (!add(all, (process){pid, (pid_t)parent, (pid_t)session, 0})) break;
  }
  closedir(directory);
}
#else
static void list(processes *all) {
  int room = proc_listallpids(NULL, 0) + 64;
  pid_t *pids = room > 64 ? malloc((size_t)room * sizeof *pids) : NULL;
  int count = pids ? proc_listallpids(pids, (int)((size_t)room * sizeof *pids)) : 0;
  for (int i = 0; i < count; i++) {
    struct proc_bsdshortinfo info;
    if (pids[i] < 1 || proc_pidinfo(pids[i], PROC_PIDT_SHORTBSDINFO, 0, &info, sizeof info) != (int)sizeof info) continue; /* over, or another user's */
    if (!add(all, (process){pids[i], (pid_t)info.pbsi_ppid, getsid(pids[i]), 0})) break;
  }
  free(pids);
}
#endif

void ext_session_kill(pid_t leader) {
  /* The sessions of what was found: one below the leader may have made its own, and outlive its parent. */
  pid_t sessions[256] = {leader};
  size_t session_count = 1;
  for (int round = 0; round < 200; round++) {
    processes all = {0};
    list(&all);
    int more = 1, left = 0;
    while (more) {
      more = 0;
      for (size_t i = 0; i < all.count; i++) {
        process *p = &all.items[i];
        int ours = p->pid == leader;
        for (size_t j = 0; !ours && j < session_count; j++) ours = p->session == sessions[j];
        for (size_t j = 0; !ours && j < all.count; j++) ours = all.items[j].ours && all.items[j].pid == p->parent;
        if (!ours || p->ours) continue;
        more = p->ours = 1;
        size_t j = 0;
        while (j < session_count && sessions[j] != p->session) j++;
        if (j == session_count && p->session > 1 && j < sizeof sessions / sizeof *sessions) sessions[session_count++] = p->session;
      }
    }
    for (size_t i = 0; i < all.count; i++)
      if (all.items[i].ours && all.items[i].pid != getpid() && !kill(all.items[i].pid, SIGKILL)) left = 1;
    free(all.items);
    if (!left) return;
    struct timespec pause = {0, 5000000};
    nanosleep(&pause, NULL);
  }
}
#else
void ext_session_kill(pid_t leader) { kill(-leader, SIGKILL); }
#endif
