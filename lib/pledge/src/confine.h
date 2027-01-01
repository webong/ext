#ifndef EXT_CONFINE_H
#define EXT_CONFINE_H
/* Confining the process a launch starts (docs/adr-sandboxing.md, section 4): a launch's sandbox,
 * checked against what an OS driver enforces here, and the driver the child calls before it becomes
 * the program. channel_posix.c and channel_win32.c start the child; the callers of ext_sandbox_open own policy. */
#include "sandbox_rules.h"
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
/* The platforms with a driver. EXT_CONFINE_NONE is a build without the channel that starts a confined
 * child: the C translated to Go. Everywhere else a launch with a sandbox is refused. */
#if !defined(EXT_CONFINE_NONE) && defined(__APPLE__) && TARGET_OS_OSX
#define EXT_CONFINE_SEATBELT 1
#elif !defined(EXT_CONFINE_NONE) && defined(__linux__) && !defined(__ANDROID__)
#define EXT_CONFINE_LANDLOCK 1
#elif !defined(EXT_CONFINE_NONE) && defined(_WIN32)
#define EXT_CONFINE_APPCONTAINER 1
#endif

typedef struct ext_confine_driver ext_confine_driver;
/* What a driver made ready in the parent for the child: native state, opaque to everyone else. */
typedef struct ext_confinement ext_confinement;

#ifdef _WIN32 /* where a variable's name has no case */
#define EXT_SANDBOX_PROXY_NAMES 2
#else
#define EXT_SANDBOX_PROXY_NAMES 4
#endif
/* A checked sandbox: nothing is confined yet and nothing of the OS is held. */
typedef struct ext_sandbox {
  yyjson_doc *config; /* owned; grant and the directories point into it */
  yyjson_val *grant;
  const ext_confine_driver *driver;
  char *path;
  char **environment; /* NULL-terminated: the launch's, the grant's entries, its secrets' values */
  char *proxy[EXT_SANDBOX_PROXY_NAMES]; /* in environment: the egress proxy's address, for a grant of named hosts */
  const char *runtime_dir, *x11_dir;    /* the desktop's own sockets, or NULL */
  int isolate_desktop;               /* the driver, not the caller, gives the grant its own desktop */
  int terminal;                      /* the program's side of a terminal the launch gives it, or 0; POSIX */
  int by_host;                       /* the driver leaves the program the egress proxy; else named hosts are no network */
  int report_fd;                     /* where the report goes once the child is confined, or -1; a HANDLE on Windows */
  char *report;                      /* JSON */
  size_t report_len;
} ext_sandbox;

typedef struct {
  const char *reason; /* NULL when the class is enforced */
} ext_confine_support;
struct ext_confine_driver {
  const char *name;
  /* What it enforces on this host, by ext_sandbox_classes. Probes, and changes nothing. */
  void (*capabilities)(ext_confine_support classes[EXT_SANDBOX_CLASSES]);
  /* Refuses a combination the classes cannot express; may be NULL. */
  ext_pledge_status (*check)(const ext_sandbox *);
  ext_pledge_status (*open)(const ext_sandbox *, ext_confinement **);
  /* Both NULL on Windows, where creating the process confines it (confine_appcontainer.h), and there the
   * confinement is held until the program has ended.
   * Confines the calling process, for good. It runs in a child forked from a process with threads, so
   * it only makes system calls. 0, or an errno. gate is one end of a socket pair when the grant names hosts. */
  int (*apply)(const ext_confinement *, int gate);
  /* The listening socket through which the program reaches the egress proxy, which open named with
   * ext_sandbox_proxy_at: in the parent, with the other end of gate, while the child applies. The caller
   * closes it. -1 when the child did not get that far. */
  int (*listener)(ext_confinement *, int gate);
  void (*close)(ext_confinement *);
};
/* The drivers of this OS, in a fixed order; a driver whose mechanism is missing is still one. */
extern const ext_confine_driver *const ext_confine_drivers[];
extern const size_t ext_confine_driver_count;
extern const ext_confine_driver ext_confine_seatbelt, ext_confine_landlock, ext_confine_appcontainer;

/* Checks a launch's sandbox: {grant, accept?, runner?, driver?, secrets?, desktop?, report_fd?}. path is
 * the program and environment what the launch gives it. UNSUPPORTED is a class nobody enforces, DENIED a
 * grant that does not let the program itself run. *report, when not NULL, gets the report an UNSUPPORTED
 * launch would have had, if it got that far; the caller frees it. */
ext_pledge_status ext_sandbox_open(const char *path, char *const *environment, yyjson_val *config, ext_sandbox **out, char **report);
void ext_sandbox_close(ext_sandbox *);
void ext_sandbox_proxy_at(const ext_sandbox *, unsigned port);
/* sandbox_drivers and sandbox_prepare of the library interface. */
ext_pledge_status ext_sandbox_drivers(ext_pledge_buffer *out);
ext_pledge_status ext_sandbox_prepare(yyjson_val *input, ext_pledge_buffer *out);
/* The report of a launch that took no sandbox. */
#define EXT_SANDBOX_NONE_REPORT "{\"boundary\":\"process\"}"
#endif
