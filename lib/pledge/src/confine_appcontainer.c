/* Windows: an AppContainer of this launch's own, which the OS lets reach only what names it or is open to
 * every app container: the system's and the installed programs' files, read only, and no network. The
 * grant's paths name it while the program runs: an entry in each one's access list, taken out afterwards.
 * A job bounds what it uses and keeps it off the user's desktop. Nothing here needs an administrator.
 * A host that dies leaves the entries and an empty profile behind; they name a container nobody makes
 * again. */
#include "confine.h"
#if defined(EXT_CONFINE_APPCONTAINER)
#include "confine_appcontainer.h"
#include "channel.h"
#include "platform.h"
#include "sync.h"

#include <windows.h>
#include <aclapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define get yyjson_obj_get

/* Found at run time, so that a program linking the engine needs no more libraries for it. */
static struct {
  HRESULT(WINAPI *create)(PCWSTR, PCWSTR, PCWSTR, PSID_AND_ATTRIBUTES, DWORD, PSID *);
  HRESULT(WINAPI *remove)(PCWSTR);
  BOOL(WINAPI *token)(HANDLE, PSECURITY_CAPABILITIES, PHANDLE);
} container;
static pthread_mutex_t container_lock = PTHREAD_MUTEX_INITIALIZER;
static int container_loaded;
static int container_load(void) {
  pthread_mutex_lock(&container_lock);
  if (!container_loaded) {
    HMODULE userenv = LoadLibraryExW(L"userenv.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32), base = GetModuleHandleW(L"kernelbase.dll");
    FARPROC create = userenv ? GetProcAddress(userenv, "CreateAppContainerProfile") : NULL;
    FARPROC removes = userenv ? GetProcAddress(userenv, "DeleteAppContainerProfile") : NULL;
    FARPROC token = base ? GetProcAddress(base, "CreateAppContainerToken") : NULL;
    if (create && removes && token) {
      memcpy(&container.create, &create, sizeof create);
      memcpy(&container.remove, &removes, sizeof removes);
      memcpy(&container.token, &token, sizeof token);
    }
    container_loaded = 1;
  }
  int ok = container.token != NULL;
  pthread_mutex_unlock(&container_lock);
  return ok;
}

static void capabilities(ext_confine_support classes[EXT_SANDBOX_CLASSES]) {
  /* Missing: the firewall's rules by port need an administrator; a job counts only the processor time spent
   * outside the kernel; handles are not limited; only something that outlives the program bounds wall time;
   * nothing counts bytes written; lifecycles and desktops are the caller's. */
  static const char *const enforced[] = {"filesystem", "network.none", "network.proxy", "network.open", "process", "devices",
                                         "environment", "resources.memoryBytes", "resources.milliCpu", "resources.pids"};
  int here = container_load();
  for (int i = 0; i < EXT_SANDBOX_CLASSES; i++) classes[i].reason = "unsupported";
  for (size_t i = 0; here && i < sizeof enforced / sizeof *enforced; i++) classes[ext_sandbox_class_named(enforced[i])].reason = NULL;
}

struct ext_confinement {
  wchar_t name[64];
  int profile, winsock, children;
  PSID sid;
  HANDLE token; /* an impersonation token of the container */
  SID_AND_ATTRIBUTES capability[3];
  BYTE capability_sid[3][SECURITY_MAX_SID_SIZE];
  SECURITY_CAPABILITIES security;
  ext_socket listener;
  int64_t memory, processes, milli_cpu;
  size_t count;
  wchar_t *changed[]; /* the paths whose access lists name the container */
};

static wchar_t *wide_path(const char *path) {
  /* A path of another system, "/usr", would be one below the current drive. */
  if (path[0] == '/' || !ext_path_is_absolute(path)) return NULL;
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
  wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
  if (w) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, n);
  for (wchar_t *at = w; at && *at; at++)
    if (*at == L'/') *at = L'\\';
  return w;
}

/* Reading an access list and writing it back is two steps, and another launch may be between them. */
static HANDLE lock_files(void) {
  HANDLE lock = CreateMutexW(NULL, FALSE, L"Local\\ext.sandbox.files");
  if (!lock) return NULL;
  DWORD wait = WaitForSingleObject(lock, INFINITE);
  if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) return lock;
  CloseHandle(lock);
  return NULL;
}
static void unlock_files(HANDLE lock) {
  if (!lock) return;
  ReleaseMutex(lock);
  CloseHandle(lock);
}

/* Adds rights for the container to what path and everything below it allow; 0 takes its entries out. */
static DWORD change_access(const ext_confinement *c, wchar_t *path, DWORD rights) {
  PACL old = NULL, acl = NULL;
  PSECURITY_DESCRIPTOR descriptor = NULL;
  EXPLICIT_ACCESSW entry;
  memset(&entry, 0, sizeof entry);
  entry.grfAccessPermissions = rights;
  entry.grfAccessMode = rights ? GRANT_ACCESS : REVOKE_ACCESS;
  entry.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
  entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  entry.Trustee.TrusteeType = TRUSTEE_IS_UNKNOWN;
  entry.Trustee.ptstrName = (LPWSTR)c->sid;
  DWORD error = GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old, NULL, &descriptor);
  if (!error) error = SetEntriesInAclW(1, &entry, old, &acl);
  if (!error) error = SetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, acl, NULL);
  if (acl) LocalFree(acl);
  if (descriptor) LocalFree(descriptor);
  return error;
}
/* Whether the container has the rights already, as it has to read what Windows opens to every one. Only an
 * administrator could add an entry there. */
static int has_access(const ext_confinement *c, wchar_t *path, DWORD rights) {
  const SECURITY_INFORMATION parts = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
  PSECURITY_DESCRIPTOR descriptor = NULL;
  GENERIC_MAPPING map = {FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
  PRIVILEGE_SET privileges;
  DWORD size = sizeof privileges, granted = 0;
  BOOL allowed = FALSE;
  if (GetNamedSecurityInfoW(path, SE_FILE_OBJECT, parts, NULL, NULL, NULL, NULL, &descriptor)) return 0;
  int ok = AccessCheck(descriptor, c->token, rights, &map, &privileges, &size, &granted, &allowed) && allowed;
  LocalFree(descriptor);
  return ok;
}
static ext_pledge_status allow(ext_confinement *c, yyjson_val *entry) {
  size_t i, n;
  yyjson_val *kind;
  DWORD rights = 0;
  wchar_t *path = wide_path(yyjson_get_str(get(entry, "path")));
  if (!path) return EXT_PLEDGE_OK;
  if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) { /* what does not exist yet grants nothing */
    DWORD error = GetLastError();
    free(path);
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? EXT_PLEDGE_OK : EXT_PLEDGE_IO;
  }
  yyjson_arr_foreach(get(entry, "access"), i, n, kind)
    rights |= yyjson_equals_str(kind, "read")    ? FILE_GENERIC_READ
              : yyjson_equals_str(kind, "write") ? FILE_GENERIC_WRITE | FILE_DELETE_CHILD
                                                 : FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
  if (has_access(c, path, rights)) {
    free(path);
    return EXT_PLEDGE_OK;
  }
  /* Taken out again even when this fails: it may have got part of the way. */
  c->changed[c->count++] = path;
  return change_access(c, path, rights) ? EXT_PLEDGE_IO : EXT_PLEDGE_OK;
}

/* A program in a container may connect to this machine only where the container itself listens. So the
 * socket is made by a thread that is, for that moment, the container. */
static DWORD WINAPI listen_as_container(void *raw) {
  ext_confinement *c = raw;
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (!SetThreadToken(NULL, c->token)) return 1;
  ext_socket s = socket(AF_INET, SOCK_STREAM, 0);
  if (s != BAD_SOCKET && !bind(s, (struct sockaddr *)&a, sizeof a) && !listen(s, 64)) c->listener = s;
  else if (s != BAD_SOCKET) close_socket(s);
  return 0;
}
static ext_pledge_status open_listener(ext_confinement *c, const ext_sandbox *s) {
  WSADATA data;
  struct sockaddr_in a;
  int n = sizeof a;
  if (WSAStartup(MAKEWORD(2, 2), &data)) return EXT_PLEDGE_IO;
  c->winsock = 1;
  /* Winsock sets itself up on first use, which the container could not do. */
  ext_socket first = socket(AF_INET, SOCK_STREAM, 0);
  if (first != BAD_SOCKET) close_socket(first);
  HANDLE thread = CreateThread(NULL, 0, listen_as_container, c, 0, NULL);
  if (!thread) return EXT_PLEDGE_IO;
  WaitForSingleObject(thread, INFINITE);
  CloseHandle(thread);
  if (c->listener == BAD_SOCKET || getsockname(c->listener, (struct sockaddr *)&a, &n)) return EXT_PLEDGE_IO;
  ext_sandbox_proxy_at(s, ntohs(a.sin_port));
  return EXT_PLEDGE_OK;
}

static ext_pledge_status open_network(ext_confinement *c) {
  static const WELL_KNOWN_SID_TYPE kinds[] = {WinCapabilityInternetClientSid, WinCapabilityInternetClientServerSid, WinCapabilityPrivateNetworkClientServerSid};
  for (size_t i = 0; i < 3; i++) {
    DWORD size = SECURITY_MAX_SID_SIZE;
    if (!CreateWellKnownSid(kinds[i], NULL, c->capability_sid[i], &size)) return EXT_PLEDGE_IO;
    c->capability[i].Sid = c->capability_sid[i];
    c->capability[i].Attributes = SE_GROUP_ENABLED;
  }
  c->security.Capabilities = c->capability;
  c->security.CapabilityCount = 3;
  return EXT_PLEDGE_OK;
}

static void close_appcontainer(ext_confinement *c) {
  if (!c) return;
  if (c->listener != BAD_SOCKET) close_socket(c->listener);
  if (c->winsock) WSACleanup();
  HANDLE lock = c->count ? lock_files() : NULL;
  for (size_t i = c->count; i--;) {
    change_access(c, c->changed[i], 0);
    free(c->changed[i]);
  }
  unlock_files(lock);
  if (c->token) CloseHandle(c->token);
  if (c->sid) FreeSid(c->sid);
  /* Its folder can be in use for a moment after its last process ends. */
  for (int i = 0; c->profile && i < 20 && FAILED(container.remove(c->name)); i++) Sleep(25);
  free(c);
}
static ext_pledge_status open_appcontainer(const ext_sandbox *s, ext_confinement **out) {
  yyjson_val *files = get(s->grant, "filesystem"), *resources = get(s->grant, "resources"), *entry;
  size_t i, n;
  uint8_t random[16];
  ext_confinement *c = calloc(1, sizeof *c + yyjson_arr_size(files) * sizeof *c->changed);
  if (!c) return EXT_PLEDGE_NOMEM;
  c->listener = BAD_SOCKET;
  ext_pledge_status status = container_load() ? ext_random_bytes(random, sizeof random) : EXT_PLEDGE_UNSUPPORTED;
  size_t at = (size_t)swprintf(c->name, 64, L"ext.sandbox.");
  for (i = 0; !status && i < sizeof random; i++) at += (size_t)swprintf(c->name + at, 64 - at, L"%02x", random[i]);
  if (!status) {
    if (FAILED(container.create(c->name, c->name, L"One confined program of ext", NULL, 0, &c->sid)))
      status = EXT_PLEDGE_IO;
    else
      c->profile = 1;
  }
  c->security.AppContainerSid = c->sid;
  if (!status && !strcmp(ext_sandbox_network_mode(s->grant), "open")) status = open_network(c);
  if (!status) {
    HANDLE primary = NULL;
    if (!container.token(NULL, &c->security, &primary) ||
        !DuplicateTokenEx(primary, TOKEN_QUERY | TOKEN_IMPERSONATE, NULL, SecurityImpersonation, TokenImpersonation, &c->token))
      status = EXT_PLEDGE_IO;
    if (primary) CloseHandle(primary);
  }
  if (!status && yyjson_arr_size(files)) {
    HANDLE lock = lock_files();
    if (!lock) status = EXT_PLEDGE_IO;
    yyjson_arr_foreach(files, i, n, entry) if (!status) status = allow(c, entry);
    unlock_files(lock);
  }
  if (!status && s->by_host) status = open_listener(c, s);
  c->children = yyjson_get_bool(get(get(s->grant, "process"), "children"));
  ext_int64(get(resources, "memoryBytes"), &c->memory);
  ext_int64(get(resources, "pids"), &c->processes);
  ext_int64(get(resources, "milliCpu"), &c->milli_cpu);
  if (status) {
    close_appcontainer(c);
    return status;
  }
  *out = c;
  return EXT_PLEDGE_OK;
}

void *ext_appcontainer_capabilities(ext_confinement *c, size_t *size) {
  *size = sizeof c->security;
  return &c->security;
}
int ext_appcontainer_children(const ext_confinement *c) { return c->children; }
ext_socket ext_appcontainer_listener(ext_confinement *c) {
  ext_socket s = c->listener;
  c->listener = BAD_SOCKET;
  return s;
}
int ext_appcontainer_limit(const ext_confinement *c, void *job) {
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
  JOBOBJECT_BASIC_UI_RESTRICTIONS ui = {JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD | JOB_OBJECT_UILIMIT_WRITECLIPBOARD |
                                        JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS | JOB_OBJECT_UILIMIT_GLOBALATOMS |
                                        JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_EXITWINDOWS};
  memset(&limits, 0, sizeof limits);
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
  int64_t processes = c->children ? c->processes : 1;
  if (processes) {
    limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limits.BasicLimitInformation.ActiveProcessLimit = processes > 0x7fffffff ? 0x7fffffff : (DWORD)processes;
  }
  if (c->memory) {
    limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_JOB_MEMORY;
    limits.JobMemoryLimit = (uint64_t)c->memory > SIZE_MAX ? SIZE_MAX : (SIZE_T)c->memory;
  }
  if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits) ||
      !SetInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof ui))
    return 0;
  if (!c->milli_cpu) return 1;
  /* In hundredths of a percent of every processor together. */
  JOBOBJECT_CPU_RATE_CONTROL_INFORMATION rate;
  int64_t share = c->milli_cpu * 10 / (int64_t)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  memset(&rate, 0, sizeof rate);
  rate.ControlFlags = JOB_OBJECT_CPU_RATE_CONTROL_ENABLE | JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP;
  rate.CpuRate = share < 1 ? 1 : share > 10000 ? 10000 : (DWORD)share;
  return SetInformationJobObject(job, JobObjectCpuRateControlInformation, &rate, sizeof rate) != 0;
}
char *ext_appcontainer_local_folder(void) {
  wchar_t wide[MAX_PATH];
  char text[3 * MAX_PATH];
  DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", wide, MAX_PATH);
  if (!length || length >= MAX_PATH) wcscpy(wide, L"C:\\"); /* then the program has no folder it can write */
  return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, text, sizeof text, NULL, NULL) > 0 ? _strdup(text) : NULL;
}
const ext_confine_driver ext_confine_appcontainer = {"appcontainer", capabilities, NULL, open_appcontainer, NULL, NULL, close_appcontainer};
#else
typedef int ext_confine_appcontainer_is_windows_only;
#endif
