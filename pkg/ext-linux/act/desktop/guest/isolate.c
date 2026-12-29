/* What docs/adr-agent-desktop.md, section 3, asks of a Linux provider. */
#define _GNU_SOURCE
#include "guest.h"

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/landlock.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static bool put(const char *path, const char *text) {
  int fd = open(path, O_WRONLY | O_CLOEXEC);
  if (fd < 0) return false;
  bool ok = write(fd, text, strlen(text)) == (ssize_t)strlen(text);
  close(fd);
  return ok;
}

/* Covers a directory with an empty one. One that is not there needs no cover. */
static bool mask(const char *path) {
  struct stat info;
  if (!path || *path != '/' || stat(path, &info) || !S_ISDIR(info.st_mode)) return true;
  return !mount("tmpfs", path, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=4k,mode=0555");
}

/* Gives the desktop an X11 socket directory of its own. It can only cover one that is there, so where
 * no X server ever ran this makes it as an X server would. */
static bool own_x11(const char *owner) {
  static const char path[] = "/tmp/.X11-unix";
  struct stat info;
  if (!mkdir(path, 01777)) chmod(path, 01777); /* whatever the umask is */
  if (lstat(path, &info) || !S_ISDIR(info.st_mode)) return true; /* then nothing runs X11 programs */
  return !mount("tmpfs", path, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, owner);
}

/* A program of the same user could otherwise reach the masked sockets through /proc/<pid>/root of a
 * process outside, because Linux allows that wherever it allows ptrace. A Landlock domain limits
 * ptrace to itself whatever it handles, so this handles as little as it can: on ABI 6 only the
 * scopes, which leave programs free to mount inside namespaces of their own, as browsers do. */
static bool scope(void) {
  struct landlock_ruleset_attr rules = {0};
  long abi = syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
  if (abi < 1) return false;
  size_t size = sizeof rules;
  if (abi >= 6) rules.scoped = LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET | LANDLOCK_SCOPE_SIGNAL;
  else rules.handled_access_fs = LANDLOCK_ACCESS_FS_MAKE_BLOCK, size = sizeof rules.handled_access_fs;
  int fd = (int)syscall(SYS_landlock_create_ruleset, &rules, size, 0);
  if (fd < 0) return false;
  bool ok = !syscall(SYS_landlock_restrict_self, fd, 0);
  close(fd);
  return ok;
}

/* The mounts are only covers while nobody here can remove them. */
static bool drop_capabilities(void) {
  struct __user_cap_header_struct head = {.version = _LINUX_CAPABILITY_VERSION_3};
  struct __user_cap_data_struct none[2] = {0};
  for (int cap = 0; prctl(PR_CAPBSET_READ, cap) >= 0; cap++)
    if (prctl(PR_CAPBSET_DROP, cap)) return false;
  return !syscall(SYS_capset, &head, none);
}

const char *isolate(const char *runtime_dir) {
  unsigned uid = getuid(), gid = getgid();
  char map[64], user_dir[64], options[96];
  if (unshare(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWIPC)) return "this system does not allow private namespaces";
  snprintf(map, sizeof map, "%u %u 1", uid, uid);
  if (!put("/proc/self/setgroups", "deny") || !put("/proc/self/uid_map", map)) return "the user namespace could not be set up";
  snprintf(map, sizeof map, "%u %u 1", gid, gid);
  if (!put("/proc/self/gid_map", map)) return "the user namespace could not be set up";
  /* Ubuntu's AppArmor allows the namespace and then refuses this. */
  if (mount("", "/", "", MS_REC | MS_PRIVATE, "")) return "this system does not allow mounts in a private namespace";

  snprintf(user_dir, sizeof user_dir, "/run/user/%u", uid);
  snprintf(options, sizeof options, "mode=0700,uid=%u,gid=%u", uid, gid);
  const char *display = getenv("WAYLAND_DISPLAY");
  if (!mask(getenv("XDG_RUNTIME_DIR")) || !mask(user_dir) || !own_x11(options) ||
      (display && *display == '/' && !access(display, F_OK) && mount("/dev/null", display, "", MS_BIND, "")) ||
      mount("tmpfs", runtime_dir, "tmpfs", MS_NOSUID | MS_NODEV, options))
    return "the user's session could not be hidden";
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || !scope()) return "this kernel has no Landlock";
  if (!drop_capabilities()) return "capabilities could not be dropped";
  /* The programs share this process's user and Landlock domain, so this is what keeps them from
   * tracing it. */
  if (prctl(PR_SET_DUMPABLE, 0)) return "the desktop could not be protected from its programs";
  return NULL;
}
