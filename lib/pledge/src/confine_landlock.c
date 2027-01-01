/* Linux: Landlock for the filesystem, a seccomp filter for the network, new processes and the high-risk
 * system calls, no_new_privs and resource limits; and, for a grant of a desktop of its own or of named
 * hosts, private user, mount and network namespaces. Everything that opens, reads or allocates is done in the parent.
 * The child, forked from a process with threads, makes system calls only, and the program inherits all
 * of it. None of it can be undone. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "confine.h"
#if defined(EXT_CONFINE_LANDLOCK)
#include "confine_rlimit.h"

#include <elf.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define get yyjson_obj_get

/* Stated here so that the build needs no headers as new as the kernel it may run on. Calls from 424 on
 * have one number on every architecture. */
#define LL_CREATE_RULESET 444
#define LL_ADD_RULE 445
#define LL_RESTRICT_SELF 446
enum {
  FS_EXECUTE = 1 << 0, FS_WRITE_FILE = 1 << 1, FS_READ_FILE = 1 << 2, FS_READ_DIR = 1 << 3, FS_REMOVE_DIR = 1 << 4,
  FS_REMOVE_FILE = 1 << 5, FS_MAKE_CHAR = 1 << 6, FS_MAKE_DIR = 1 << 7, FS_MAKE_REG = 1 << 8, FS_MAKE_SOCK = 1 << 9,
  FS_MAKE_FIFO = 1 << 10, FS_MAKE_BLOCK = 1 << 11, FS_MAKE_SYM = 1 << 12, FS_REFER = 1 << 13, FS_TRUNCATE = 1 << 14,
  FS_IOCTL_DEV = 1 << 15,
  SCOPE_ABSTRACT_UNIX_SOCKET = 1 << 0, SCOPE_SIGNAL = 1 << 1
};
struct ruleset_attr {
  uint64_t handled_fs, handled_net, scoped;
};
struct path_beneath_attr {
  uint64_t allowed;
  int32_t parent;
} __attribute__((packed));
#ifndef SECCOMP_RET_KILL_PROCESS
#define SECCOMP_RET_KILL_PROCESS 0x80000000U
#endif

#if defined(__x86_64__) && defined(__ILP32__)
#define ARCH 0 /* x32: its calls are the ones the filter kills */
#elif defined(__x86_64__)
#define ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__) && defined(__AARCH64EL__)
#define ARCH AUDIT_ARCH_AARCH64
#else
#define ARCH 0 /* no filter: what it enforces is reported missing */
#endif

/* No program may make these, whatever it is granted: they debug or read other processes, change mounts,
 * namespaces or the kernel, load programs into it, or (io_uring) do I/O this filter never sees. */
static const uint32_t high_risk[] = {
    __NR_ptrace, __NR_process_vm_readv, __NR_process_vm_writev, __NR_mount, __NR_umount2, __NR_pivot_root, __NR_chroot,
    428 /* open_tree */, 429 /* move_mount */, 430 /* fsopen */, 431 /* fsconfig */, 432 /* fsmount */, 433 /* fspick */,
    442 /* mount_setattr */, __NR_setns, __NR_unshare, __NR_bpf, __NR_perf_event_open, __NR_userfaultfd, __NR_kexec_load,
#ifdef __NR_kexec_file_load
    __NR_kexec_file_load,
#endif
    __NR_reboot, __NR_init_module, __NR_finit_module, __NR_delete_module, __NR_swapon, __NR_swapoff, __NR_acct, __NR_quotactl,
    __NR_keyctl, __NR_add_key, __NR_request_key, __NR_open_by_handle_at, __NR_name_to_handle_at,
    425 /* io_uring_setup */, 426 /* io_uring_enter */, 427 /* io_uring_register */};
#define CLONE3 435

static int landlock_abi(void) {
  long v = syscall(LL_CREATE_RULESET, NULL, 0, 1 /* LANDLOCK_CREATE_RULESET_VERSION */);
  return v < 0 ? 0 : (int)v;
}
static int seccomp_available(void) { return ARCH && prctl(PR_GET_SECCOMP, 0, 0, 0, 0) >= 0; }

/* "id id 1": the user keeps their own identity, and nobody else has one. */
typedef struct {
  char uid[48], gid[48];
} id_maps;
static void id_maps_of(id_maps *m) {
  snprintf(m->uid, sizeof m->uid, "%u %u 1", (unsigned)geteuid(), (unsigned)geteuid());
  snprintf(m->gid, sizeof m->gid, "%u %u 1", (unsigned)getegid(), (unsigned)getegid());
}
static int put_file(const char *path, const char *text) {
  int fd = open(path, O_WRONLY | O_CLOEXEC), error = 0;
  if (fd < 0) return errno;
  ssize_t n = write(fd, text, strlen(text));
  if (n != (ssize_t)strlen(text)) error = n < 0 ? errno : EIO;
  close(fd);
  return error;
}
/* Gives the calling process, which has one thread, a user and a mount namespace of its own, and a network
 * one unless network is set. */
static int private_namespaces(const id_maps *maps, int network) {
  int error;
  if (unshare(CLONE_NEWUSER | CLONE_NEWNS | (network ? 0 : CLONE_NEWNET))) return errno;
  /* Without this an unprivileged process may not map its group. Kernels before 3.19 lack the file. */
  if ((error = put_file("/proc/self/setgroups", "deny")) && error != ENOENT) return error;
  if ((error = put_file("/proc/self/uid_map", maps->uid)) || (error = put_file("/proc/self/gid_map", maps->gid))) return error;
  return mount("", "/", "", MS_REC | MS_PRIVATE, NULL) ? errno : 0;
}
static int mask(const char *directory) {
  return mount("tmpfs", directory, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=4k,mode=0555") ? errno : 0;
}

/* Whether an unprivileged process may make those namespaces and mount in them. Some distributions let it
 * make them and then refuse the mount (AppArmor's restriction on Ubuntu), so a child tries both. */
static const char *namespaces_reason;
static pthread_once_t namespaces_once = PTHREAD_ONCE_INIT;
static void probe_namespaces(void) {
  id_maps maps;
  int status = 0;
  id_maps_of(&maps);
  pid_t child = fork();
  if (!child) {
    int error = private_namespaces(&maps, 0);
    if (!error) error = mask("/");
    _exit(!error ? 0 : error == EPERM || error == EACCES ? 2 : 3);
  }
  while (child > 0 && waitpid(child, &status, 0) < 0 && errno == EINTR) {
  }
  namespaces_reason = child < 0 || !WIFEXITED(status) ? "unsupported" : !WEXITSTATUS(status) ? NULL : WEXITSTATUS(status) == 2 ? "permission" : "unsupported";
}

static void capabilities(ext_confine_support classes[EXT_SANDBOX_CLASSES]) {
  /* Missing: Landlock's port rules cover TCP only, and a port on every host; CPU share and process
   * count need a cgroup; only something that outlives the program bounds wall time; RLIMIT_FSIZE bounds
   * each file, not the total; lifecycles are the caller's, as the user's session is. */
  static const char *const always[] = {"network.open", "environment", "resources.memoryBytes", "resources.cpuTimeMs", "resources.openFiles"};
  for (int i = 0; i < EXT_SANDBOX_CLASSES; i++) classes[i].reason = "unsupported";
#define ENFORCED(name) (classes[ext_sandbox_class_named(name)].reason = NULL)
  for (size_t i = 0; i < sizeof always / sizeof *always; i++) ENFORCED(always[i]);
  int files = landlock_abi() >= 1, calls = seccomp_available();
  if (files) ENFORCED("filesystem"), ENFORCED("devices");
  if (calls) ENFORCED("network.none"), ENFORCED("process");
#undef ENFORCED
  if (files && calls) {
    pthread_once(&namespaces_once, probe_namespaces);
    classes[ext_sandbox_class_named("desktop.own")].reason = namespaces_reason;
    /* A network of its own, whose loopback holds the egress proxy's socket and nothing else. */
    classes[ext_sandbox_class_named("network.proxy")].reason = namespaces_reason;
  }
}

static int open_network(const ext_sandbox *s) { return !strcmp(ext_sandbox_network_mode(s->grant), "open"); }
/* An open network reaches the host's abstract sockets unless Landlock scopes them. */
static ext_pledge_status check(const ext_sandbox *s) {
  return s->isolate_desktop && open_network(s) && landlock_abi() < 6 ? EXT_PLEDGE_UNSUPPORTED : EXT_PLEDGE_OK;
}

#define MAX_FILTER 160
#define PROXY_PORT 3128 /* in a new network, so it is free */
struct ext_confinement {
  int ruleset, abi;
  ext_confine_limits limits;
  struct sock_filter filter[MAX_FILTER];
  unsigned short filter_length;
  int isolate, network, by_host;
  id_maps maps;
  char *hidden[2]; /* the user's runtime directories, which the program must not see */
  size_t hidden_count;
  char *x11; /* what stands in for /tmp/.X11-unix, or NULL to hide it */
  int has_x11;
};

/* A program's classic BPF: kill a call made through another architecture's table, refuse the high-risk
 * ones, then
 *  - without a network, refuse socket() for every domain, AF_UNIX included: Landlock does not mediate
 *    connecting to a named Unix socket, so that would reach local daemons. socketpair() stays: its
 *    sockets have no name and reach nothing. With a desktop of its own, whose namespaces hide every
 *    socket of the host, AF_UNIX is allowed, to reach that desktop. With named hosts the internet domains
 *    are, in a network that has only the egress proxy;
 *  - without children, refuse fork and vfork, clone3 with ENOSYS so that the C library falls back to
 *    clone, and clone unless it makes a thread.
 * Everything else is allowed: files are Landlock's, and resources are limits. */
static void build_filter(ext_confinement *c, yyjson_val *grant) {
  struct sock_filter *f = c->filter;
#define STMT(code, k) (*f++ = (struct sock_filter)BPF_STMT(code, k))
#define JUMP(code, k, yes, no) (*f++ = (struct sock_filter)BPF_JUMP(code, k, yes, no))
#define LOAD(at) STMT(BPF_LD | BPF_W | BPF_ABS, at)
#define REFUSE(nr, error) (JUMP(BPF_JMP | BPF_JEQ | BPF_K, nr, 0, 1), STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (error)))
  const uint32_t nr = offsetof(struct seccomp_data, nr), arch = offsetof(struct seccomp_data, arch),
                 arg0 = offsetof(struct seccomp_data, args); /* the low half first: these are little-endian */
  LOAD(arch);
  JUMP(BPF_JMP | BPF_JEQ | BPF_K, ARCH, 1, 0);
  STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
  LOAD(nr);
#if defined(__x86_64__)
  /* x32 calls share this table with bit 30 set. */
  JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1);
  STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
#endif
  for (size_t i = 0; i < sizeof high_risk / sizeof *high_risk; i++) REFUSE(high_risk[i], EPERM);
  int own = !strcmp(ext_sandbox_desktop_mode(grant), "own");
  if (!c->network && (own || c->by_host)) {
    /* Both halves of the domain are checked. Another call skips all eight, its number still loaded. */
    JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_socket, 0, 8);
    LOAD(arg0 + 4);
    JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 4);
    LOAD(arg0);
    JUMP(BPF_JMP | BPF_JEQ | BPF_K, own ? AF_UNIX : AF_INET, 3, 0);
    JUMP(BPF_JMP | BPF_JEQ | BPF_K, c->by_host ? AF_INET : AF_UNIX, 2, 0);
    JUMP(BPF_JMP | BPF_JEQ | BPF_K, c->by_host ? AF_INET6 : AF_UNIX, 1, 0);
    STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES);
    STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
  } else if (!c->network)
    REFUSE(__NR_socket, EACCES);
  if (!yyjson_get_bool(get(get(grant, "process"), "children"))) {
#ifdef __NR_fork
    REFUSE(__NR_fork, EPERM);
#endif
#ifdef __NR_vfork
    REFUSE(__NR_vfork, EPERM);
#endif
    REFUSE(CLONE3, ENOSYS);
    JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 0, 3);
    LOAD(arg0);
    JUMP(BPF_JMP | BPF_JSET | BPF_K, CLONE_THREAD, 1, 0);
    STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
  }
  STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
#undef STMT
#undef JUMP
#undef LOAD
#undef REFUSE
  c->filter_length = (unsigned short)(f - c->filter);
}

/* Every right the kernel's Landlock knows is denied unless a rule allows it. No rule makes a device. */
static uint64_t handled(int abi) {
  return ((FS_MAKE_SYM << 1) - 1) | (abi >= 2 ? FS_REFER : 0) | (abi >= 3 ? FS_TRUNCATE : 0) | (abi >= 5 ? FS_IOCTL_DEV : 0);
}
enum { READ = 1, WRITE = 2, EXECUTE = 4, CONTROL = 8 /* a device */ };
/* A rule for a file may not carry a directory's rights. */
static uint64_t rights(int access, int directory) {
  uint64_t r = 0;
  if (access & (READ | EXECUTE)) r |= FS_READ_FILE | (directory ? FS_READ_DIR : 0);
  if (access & EXECUTE) r |= FS_EXECUTE;
  if (access & CONTROL) r |= FS_IOCTL_DEV;
  if (access & WRITE)
    r |= FS_WRITE_FILE | FS_TRUNCATE |
         (directory ? FS_REMOVE_DIR | FS_REMOVE_FILE | FS_MAKE_DIR | FS_MAKE_REG | FS_MAKE_SOCK | FS_MAKE_FIFO | FS_MAKE_SYM | FS_REFER : 0);
  return r;
}
/* System calls only: the child uses it too. */
static ext_pledge_status allow(int ruleset, int abi, const char *path, int access) {
  struct stat st;
  int target = open(path, O_PATH | O_CLOEXEC);
  if (target < 0) return errno == ENOENT ? EXT_PLEDGE_OK : EXT_PLEDGE_IO; /* what does not exist yet grants nothing */
  struct path_beneath_attr rule = {0, target};
  int bad = fstat(target, &st);
  if (!bad && (rule.allowed = rights(access, S_ISDIR(st.st_mode)) & handled(abi)))
    bad = syscall(LL_ADD_RULE, ruleset, 1 /* LANDLOCK_RULE_PATH_BENEATH */, &rule, 0) != 0;
  close(target);
  return bad ? EXT_PLEDGE_IO : EXT_PLEDGE_OK;
}

/* The loader a dynamically linked program names (PT_INTERP), into out; empty for anything else. The
 * kernel opens it to execute it, so that one file is executable as well. */
static void interpreter(const char *path, char *out, size_t size) {
#if __SIZEOF_POINTER__ == 8
  Elf64_Ehdr h;
  Elf64_Phdr p;
#else
  Elf32_Ehdr h;
  Elf32_Phdr p;
#endif
  *out = 0;
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return;
  if (pread(fd, &h, sizeof h, 0) == (ssize_t)sizeof h && !memcmp(h.e_ident, ELFMAG, SELFMAG) && h.e_phentsize == sizeof p)
    for (int i = 0; i < h.e_phnum && pread(fd, &p, sizeof p, (off_t)(h.e_phoff + (size_t)i * sizeof p)) == (ssize_t)sizeof p; i++) {
      if (p.p_type != PT_INTERP) continue;
      if (p.p_filesz && p.p_filesz < size && pread(fd, out, p.p_filesz, (off_t)p.p_offset) == (ssize_t)p.p_filesz)
        out[p.p_filesz] = 0;
      else
        *out = 0;
      break;
    }
  close(fd);
}

static ext_pledge_status build_ruleset(ext_confinement *c, const ext_sandbox *s) {
  /* What a dynamically linked program needs to start: the loader, the system's libraries and their cache.
   * Read only, in every ruleset and not part of the grant. */
  static const char *const base[] = {"/usr/lib", "/usr/lib64", "/usr/lib32", "/lib", "/lib64", "/lib32", "/etc/ld.so.cache", "/etc/ld.so.conf",
                                     "/etc/ld.so.conf.d", "/sys/kernel/mm/transparent_hugepage"};
  /* Programs write to /dev/null as a matter of course, and writing to the others changes nothing anyone sees. */
  static const char *const devices[] = {"/dev/null", "/dev/zero", "/dev/random", "/dev/urandom"};
  int abi = landlock_abi();
  if (abi < 1) return EXT_PLEDGE_UNSUPPORTED; /* accepted unenforced, or this would not run */
  struct ruleset_attr attr = {handled(abi), 0, 0};
  size_t size = sizeof attr.handled_fs;
  /* Signals reach the program and what it started. Before ABI 6 nothing keeps them from the user's
   * other processes. */
  if (abi >= 6) attr.scoped = SCOPE_SIGNAL, size = sizeof attr;
  if (s->isolate_desktop && c->network) attr.scoped |= SCOPE_ABSTRACT_UNIX_SOCKET, size = sizeof attr;
  int ruleset = (int)syscall(LL_CREATE_RULESET, &attr, size, 0);
  if (ruleset < 0) return EXT_PLEDGE_IO;
  /* Above every descriptor the launch gives the child. */
  c->abi = abi;
  c->ruleset = fcntl(ruleset, F_DUPFD_CLOEXEC, 65);
  close(ruleset);
  if (c->ruleset < 0) return EXT_PLEDGE_IO;
  ext_pledge_status status = EXT_PLEDGE_OK;
  for (size_t i = 0; !status && i < sizeof base / sizeof *base; i++) status = allow(c->ruleset, abi, base[i], READ);
  for (size_t i = 0; !status && i < sizeof devices / sizeof *devices; i++) status = allow(c->ruleset, abi, devices[i], READ | WRITE);
  char loader[4096];
  interpreter(s->path, loader, sizeof loader);
  if (!status && *loader) status = allow(c->ruleset, abi, loader, READ | EXECUTE);
  size_t i, n, j, m;
  yyjson_val *entry, *kind;
  yyjson_arr_foreach(get(s->grant, "filesystem"), i, n, entry) {
    int access = 0;
    yyjson_arr_foreach(get(entry, "access"), j, m, kind)
      access |= yyjson_equals_str(kind, "read") ? READ : yyjson_equals_str(kind, "write") ? WRITE : EXECUTE;
    if (!status) status = allow(c->ruleset, abi, yyjson_get_str(get(entry, "path")), access);
  }
  char name[128];
  if (!status && s->terminal && !ttyname_r(s->terminal, name, sizeof name)) { /* its own, by both its names */
    status = allow(c->ruleset, abi, "/dev/tty", READ | WRITE | CONTROL);
    if (!status) status = allow(c->ruleset, abi, name, READ | WRITE | CONTROL);
  }
  if (!status && s->runtime_dir) status = allow(c->ruleset, abi, s->runtime_dir, READ | WRITE);
  if (!status && s->x11_dir) status = allow(c->ruleset, abi, s->x11_dir, READ | WRITE);
  return status;
}

static int is_directory(const char *path) {
  struct stat st;
  return !stat(path, &st) && S_ISDIR(st.st_mode);
}
static int below(const char *path, const char *parent) {
  size_t n = strlen(parent);
  return !strncmp(path, parent, n) && (!path[n] || path[n] == '/');
}
/* The user's own runtime directories are hidden, and the desktop's sockets stand in for X11's. A desktop
 * whose sockets are inside what is hidden is refused, since the program could not reach it. */
static ext_pledge_status plan_mounts(ext_confinement *c, const ext_sandbox *s) {
  char user[64];
  const char *candidates[2] = {getenv("XDG_RUNTIME_DIR"), user};
  char *runtime = realpath(s->runtime_dir, NULL), *x11 = s->x11_dir ? realpath(s->x11_dir, NULL) : NULL;
  ext_pledge_status status = runtime && is_directory(runtime) && (!s->x11_dir || x11) ? EXT_PLEDGE_OK : EXT_PLEDGE_IO;
  snprintf(user, sizeof user, "/run/user/%u", (unsigned)geteuid());
  for (int i = 0; !status && i < 2; i++) {
    char *real = candidates[i] && candidates[i][0] == '/' ? realpath(candidates[i], NULL) : NULL;
    if (!real || !strcmp(real, "/") || !is_directory(real) || (c->hidden_count && !strcmp(real, c->hidden[0]))) {
      free(real);
      continue;
    }
    c->hidden[c->hidden_count++] = real;
    if (below(runtime, real) || (x11 && below(x11, real))) status = EXT_PLEDGE_INVALID;
  }
  c->has_x11 = is_directory("/tmp/.X11-unix");
  c->x11 = x11;
  free(runtime);
  return status;
}

static void close_landlock(ext_confinement *c) {
  if (!c) return;
  if (c->ruleset >= 0) close(c->ruleset);
  for (size_t i = 0; i < c->hidden_count; i++) free(c->hidden[i]);
  free(c->x11);
  free(c);
}
static ext_pledge_status open_landlock(const ext_sandbox *s, ext_confinement **out) {
  ext_confinement *c = calloc(1, sizeof *c);
  if (!c) return EXT_PLEDGE_NOMEM;
  c->ruleset = -1;
  c->network = open_network(s);
  c->isolate = s->isolate_desktop;
  c->by_host = s->by_host;
  ext_confine_limits_of(s->grant, &c->limits);
  if (ARCH) build_filter(c, s->grant);
  ext_pledge_status status = EXT_PLEDGE_OK;
  id_maps_of(&c->maps);
  if (c->by_host) ext_sandbox_proxy_at(s, PROXY_PORT);
  if (c->isolate) status = plan_mounts(c, s);
  if (!status) status = build_ruleset(c, s);
  if (status) {
    close_landlock(c);
    return status;
  }
  *out = c;
  return EXT_PLEDGE_OK;
}

/* Brings up the loopback of the child's own network, listens on it, and hands the socket to the parent:
 * it stays in this network, while the proxy that accepts from it connects from the host's. */
static int hand_over_listener(int gate) {
  struct ifreq loopback = {0};
  struct sockaddr_in a = {0};
  int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), error = 0;
  if (fd < 0) return errno;
  memcpy(loopback.ifr_name, "lo", 3);
  loopback.ifr_flags = IFF_UP | IFF_RUNNING;
  a.sin_family = AF_INET;
  a.sin_port = htons(PROXY_PORT);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  union {
    struct cmsghdr header;
    char space[CMSG_SPACE(sizeof(int))];
  } control = {0};
  char byte = 0;
  struct iovec data = {&byte, 1};
  struct msghdr m = {0};
  m.msg_iov = &data, m.msg_iovlen = 1, m.msg_control = control.space, m.msg_controllen = sizeof control.space;
  struct cmsghdr *h = CMSG_FIRSTHDR(&m);
  h->cmsg_level = SOL_SOCKET, h->cmsg_type = SCM_RIGHTS, h->cmsg_len = CMSG_LEN(sizeof fd);
  memcpy(CMSG_DATA(h), &fd, sizeof fd);
  if (ioctl(fd, SIOCSIFFLAGS, &loopback) || bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 64) || sendmsg(gate, &m, MSG_NOSIGNAL) != 1)
    error = errno ? errno : EIO;
  close(fd);
  return error;
}
static int listener(ext_confinement *c, int gate) {
  union {
    struct cmsghdr header;
    char space[CMSG_SPACE(sizeof(int))];
  } control = {0};
  char byte;
  struct iovec data = {&byte, 1};
  struct msghdr m = {0};
  int fd = -1;
  ssize_t n;
  (void)c;
  m.msg_iov = &data, m.msg_iovlen = 1, m.msg_control = control.space, m.msg_controllen = sizeof control.space;
  while ((n = recvmsg(gate, &m, MSG_CMSG_CLOEXEC)) < 0 && errno == EINTR) {
  }
  struct cmsghdr *h = n == 1 ? CMSG_FIRSTHDR(&m) : NULL;
  if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS && h->cmsg_len == CMSG_LEN(sizeof fd)) memcpy(&fd, CMSG_DATA(h), sizeof fd);
  return fd;
}

static int apply(const ext_confinement *c, int gate) {
  int error = c->isolate || c->by_host ? private_namespaces(&c->maps, c->network) : 0;
  if (!error && c->by_host) error = hand_over_listener(gate);
  for (size_t i = 0; !error && i < c->hidden_count; i++) error = mask(c->hidden[i]);
  if (!error && c->isolate && c->has_x11)
    error = !c->x11 ? mask("/tmp/.X11-unix") : mount(c->x11, "/tmp/.X11-unix", "", MS_BIND, NULL) ? errno : 0;
  if (error) return error;
  /* The program reads about itself, as its loader and runtime do. Only the child can name that directory:
   * in the parent /proc/self is the host's own. */
  if (allow(c->ruleset, c->abi, "/proc/self", READ)) return errno ? errno : EPERM;
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || syscall(LL_RESTRICT_SELF, c->ruleset, 0)) return errno;
  if ((error = ext_confine_limits_apply(&c->limits)) || (error = ext_confine_limit(RLIMIT_AS, c->limits.memory))) return error;
  struct sock_fprog program = {c->filter_length, (struct sock_filter *)c->filter};
  return ARCH && prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program, 0, 0) ? errno : 0;
}
const ext_confine_driver ext_confine_landlock = {"landlock", capabilities, check, open_landlock, apply, listener, close_landlock};
#else
typedef int ext_confine_landlock_is_linux_only;
#endif
