#include "platform.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <fcntl.h>
#include <io.h>
#include <signal.h>
#include <sys/stat.h>
#include <windows.h>
#include <bcrypt.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace ext {

namespace {

// A name for the six X's of a template that cannot be guessed.
void fill_random(std::string* path_template) {
  static const char alphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
  static std::mutex mu;
  static std::mt19937_64 engine{std::random_device{}()};
  std::lock_guard<std::mutex> lock(mu);
  const std::size_t n = path_template->size();
  for (std::size_t i = n - 6; i < n; ++i) (*path_template)[i] = alphabet[engine() % (sizeof alphabet - 1)];
}

bool has_template_suffix(const std::string& t) { return t.size() >= 6 && t.compare(t.size() - 6, 6, "XXXXXX") == 0; }

}  // namespace

char** environment_strings() {
#ifdef _WIN32
  return _environ;
#else
  return environ;
#endif
}

bool random_bytes(void* out, std::size_t n) {
#ifdef _WIN32
  return BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
#else
  const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  auto* p = static_cast<unsigned char*>(out);
  while (n > 0) {
    const ssize_t r = ::read(fd, p, n);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) {
      ::close(fd);
      return false;
    }
    p += r;
    n -= static_cast<std::size_t>(r);
  }
  ::close(fd);
  return true;
#endif
}

int make_temp_file(std::string* path_template) {
  if (!has_template_suffix(*path_template)) {
    errno = EINVAL;
    return -1;
  }
  const std::string original = *path_template;
  for (int attempt = 0; attempt < 100; ++attempt) {
    *path_template = original;
    fill_random(path_template);
    const int fd = open(path_template->c_str(), O_WRONLY | O_CREAT | O_EXCL | kOpenBinary, 0600);
    if (fd >= 0 || errno != EEXIST) return fd;
  }
  return -1;
}

bool make_temp_directory(std::string* path_template) {
  if (!has_template_suffix(*path_template)) {
    errno = EINVAL;
    return false;
  }
  const std::string original = *path_template;
  for (int attempt = 0; attempt < 100; ++attempt) {
    *path_template = original;
    fill_random(path_template);
    if (make_directory(*path_template, 0700)) return true;
    if (errno != EEXIST) return false;
  }
  return false;
}

#ifdef _WIN32

namespace {

NativeHandle to_native(HANDLE h) { return static_cast<NativeHandle>(reinterpret_cast<std::intptr_t>(h)); }
HANDLE to_handle(NativeHandle h) { return reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(h)); }

std::wstring widen(const std::string& s) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

int errno_of(DWORD error) {
  switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_NETPATH: return ENOENT;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION: return EACCES;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS: return EEXIST;
    case ERROR_DIRECTORY: return ENOTDIR;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY: return ENOMEM;
    default: return EIO;
  }
}

std::int64_t unix_seconds(const FILETIME& ft) {
  ULARGE_INTEGER u;
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  return static_cast<std::int64_t>(u.QuadPart / 10000000ULL) - 11644473600LL;
}

std::optional<FileId> id_of_handle(HANDLE h) {
  BY_HANDLE_FILE_INFORMATION info;
  if (!GetFileInformationByHandle(h, &info)) return std::nullopt;
  FileId id;
  id.volume = info.dwVolumeSerialNumber;
  id.index = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
  return id;
}

// A command line quoted so CommandLineToArgvW reads the arguments back.
std::wstring quote_argument(const std::wstring& a) {
  if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
  std::wstring out = L"\"";
  std::size_t backslashes = 0;
  for (wchar_t c : a) {
    if (c == L'\\') {
      ++backslashes;
      continue;
    }
    if (c == L'"') out.append(backslashes * 2 + 1, L'\\'), out += L'"';
    else out.append(backslashes, L'\\'), out += c;
    backslashes = 0;
  }
  out.append(backslashes * 2, L'\\');
  return out + L"\"";
}

}  // namespace

FileStat link_stat(const std::string& path) {
  FileStat st;
  WIN32_FILE_ATTRIBUTE_DATA data;
  if (!GetFileAttributesExW(widen(path).c_str(), GetFileExInfoStandard, &data)) {
    errno = errno_of(GetLastError());
    return st;
  }
  st.exists = true;
  st.is_symlink = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
  st.is_dir = !st.is_symlink && (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  st.is_file = !st.is_symlink && !st.is_dir;
  st.size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
  st.mtime = unix_seconds(data.ftLastWriteTime);
  st.owner_exec = false;
  st.mode = st.is_dir ? 0755 : 0644;
  return st;
}

std::optional<FileId> path_file_id(const std::string& path) {
  HANDLE h = CreateFileW(widen(path).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h == INVALID_HANDLE_VALUE) return std::nullopt;
  auto id = id_of_handle(h);
  CloseHandle(h);
  return id;
}

std::optional<FileId> fd_file_id(int fd) {
  const intptr_t h = _get_osfhandle(fd);
  if (h == -1) return std::nullopt;
  return id_of_handle(to_handle(h));
}

bool make_directory(const std::string& path, unsigned) {
  if (CreateDirectoryW(widen(path).c_str(), nullptr)) return true;
  errno = errno_of(GetLastError());
  return false;
}

void set_mode(const std::string&, unsigned) {}

bool sync_fd(int fd) { return _commit(fd) == 0; }

std::optional<std::string> read_symlink(const std::string&) { return std::nullopt; }

bool make_symlink(const std::string& target, const std::string& link) {
  const DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
  const bool directory = link_stat(target).is_dir;
  if (CreateSymbolicLinkW(widen(link).c_str(), widen(target).c_str(), flags | (directory ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0))) return true;
  errno = errno_of(GetLastError());
  return false;
}

bool publish_link(const std::string& from, const std::string& to) {
  if (CreateHardLinkW(widen(to).c_str(), widen(from).c_str(), nullptr)) return true;
  errno = errno_of(GetLastError());
  return false;
}

bool replace_file(const std::string& from, const std::string& to) {
  if (MoveFileExW(widen(from).c_str(), widen(to).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
  errno = errno_of(GetLastError());
  return false;
}

bool utc_time(std::time_t t, std::tm* out) { return gmtime_s(out, &t) == 0; }

struct SignalGuard::Saved {
  int signal;
  void (*previous)(int);
};

SignalGuard::SignalGuard(std::initializer_list<int> signals, Handler handler) {
  for (int s : signals) saved_.push_back(new Saved{s, ::signal(s, handler)});
}

SignalGuard::~SignalGuard() {
  for (Saved* s : saved_) {
    ::signal(s->signal, s->previous);
    delete s;
  }
}

void ignore_broken_pipe() {}

NativeHandle native_handle(int fd) { return static_cast<NativeHandle>(static_cast<std::intptr_t>(_get_osfhandle(fd))); }

NativeHandle open_null_device() {
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE h = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
  return h == INVALID_HANDLE_VALUE ? -1 : to_native(h);
}

void close_native(NativeHandle h) {
  if (h != -1) CloseHandle(to_handle(h));
}

bool make_pipe(Pipe* pipe) {
  HANDLE r, w;
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  if (!CreatePipe(&r, &w, &sa, 0)) return false;
  SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);  // only the write end goes to the child
  pipe->read = to_native(r);
  pipe->write = to_native(w);
  return true;
}

std::int64_t read_native(NativeHandle h, char* buffer, std::size_t n) {
  DWORD got = 0;
  if (!ReadFile(to_handle(h), buffer, static_cast<DWORD>(n), &got, nullptr)) {
    return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1;
  }
  return static_cast<std::int64_t>(got);
}

std::string find_in_path_list(const std::string& name, const std::string& path_list) {
  const char* ext_list = std::getenv("PATHEXT");
  std::vector<std::string> suffixes{""};
  std::string exts = ext_list && *ext_list ? ext_list : ".COM;.EXE;.BAT;.CMD";
  for (std::size_t s = 0; s <= exts.size();) {
    std::size_t e = exts.find(';', s);
    if (e == std::string::npos) e = exts.size();
    if (e > s) suffixes.push_back(exts.substr(s, e - s));
    s = e + 1;
  }
  for (std::size_t start = 0; start <= path_list.size();) {
    std::size_t end = path_list.find(';', start);
    if (end == std::string::npos) end = path_list.size();
    std::string dir = path_list.substr(start, end - start);
    if (dir.empty()) dir = ".";
    for (const std::string& suffix : suffixes) {
      const std::string candidate = dir + "\\" + name + suffix;
      const FileStat st = link_stat(candidate);
      if (st.exists && st.is_file) return candidate;
    }
    start = end + 1;
  }
  return "";
}

std::string find_in_path(const std::string& name) {
  const char* path = std::getenv("PATH");
  return find_in_path_list(name, path ? path : "");
}

int run_inherited(const std::string& program, const std::vector<std::string>& argv,
                  const std::vector<std::string>& env, int* exec_errno) {
  if (exec_errno) *exec_errno = 0;
  std::wstring command;
  for (std::size_t i = 0; i < argv.size(); ++i) command += (i ? L" " : L"") + quote_argument(widen(argv[i]));
  std::wstring environment;
  for (const std::string& e : env) environment += widen(e) + L'\0';
  environment += L'\0';
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(widen(program).c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_UNICODE_ENVIRONMENT,
                      environment.data(), nullptr, &si, &pi)) {
    if (exec_errno) *exec_errno = errno_of(GetLastError());
    return 127;
  }
  CloseHandle(pi.hThread);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  return static_cast<int>(code);
}

CaptureResult run_captured(const CaptureOptions& o) {
  CaptureResult result;
  Pipe output;
  if (!make_pipe(&output)) {
    result.exec_errno = EIO;
    return result;
  }
  const NativeHandle null_in = open_null_device();
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
  }
  std::wstring command;
  for (std::size_t i = 0; i < o.argv.size(); ++i) command += (i ? L" " : L"") + quote_argument(widen(o.argv[i]));
  std::wstring environment;
  for (const std::string& e : o.env) environment += widen(e) + L'\0';
  environment += L'\0';
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = to_handle(null_in);
  si.hStdOutput = to_handle(output.write);
  si.hStdError = to_handle(output.write);
  PROCESS_INFORMATION pi{};
  const bool started = CreateProcessW(widen(o.program).c_str(), command.data(), nullptr, nullptr, TRUE,
                                      CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                      environment.data(), o.cwd.empty() ? nullptr : widen(o.cwd).c_str(), &si, &pi);
  const DWORD start_error = started ? 0 : GetLastError();
  close_native(output.write);
  close_native(null_in);
  if (!started) {
    result.exec_errno = errno_of(start_error);
    close_native(output.read);
    if (job) CloseHandle(job);
    return result;
  }
  if (job) AssignProcessToJobObject(job, pi.hProcess);
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);

  std::mutex mu;
  std::thread reader([&] {
    char buffer[8192];
    for (;;) {
      const std::int64_t n = read_native(output.read, buffer, sizeof buffer);
      if (n <= 0) break;
      std::lock_guard<std::mutex> lock(mu);
      const std::size_t room = result.log.size() < o.max_log ? o.max_log - result.log.size() : 0;
      result.log.append(buffer, std::min<std::size_t>(room, static_cast<std::size_t>(n)));
    }
  });
  const DWORD waited = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(o.timeout_seconds) * 1000);
  if (waited == WAIT_TIMEOUT) result.killed = true;
  // Nothing a build started outlives it: ending the job also closes every pipe end it held.
  if (job) TerminateJobObject(job, 1);
  else if (waited == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  result.exit_code = static_cast<int>(code);
  CloseHandle(pi.hProcess);
  if (job) CloseHandle(job);
  reader.join();
  close_native(output.read);
  return result;
}

#else  // POSIX

FileStat link_stat(const std::string& path) {
  FileStat st;
  struct stat sb;
  if (lstat(path.c_str(), &sb) != 0) return st;
  st.exists = true;
  st.is_dir = S_ISDIR(sb.st_mode);
  st.is_file = S_ISREG(sb.st_mode);
  st.is_symlink = S_ISLNK(sb.st_mode);
  st.size = static_cast<std::uint64_t>(sb.st_size);
  st.mtime = static_cast<std::int64_t>(sb.st_mtime);
  st.owner_exec = (sb.st_mode & S_IXUSR) != 0;
  st.mode = static_cast<unsigned>(sb.st_mode & 0777);
  return st;
}

std::optional<FileId> path_file_id(const std::string& path) {
  struct stat sb;
  if (lstat(path.c_str(), &sb) != 0) return std::nullopt;
  return FileId{static_cast<std::uint64_t>(sb.st_dev), static_cast<std::uint64_t>(sb.st_ino)};
}

std::optional<FileId> fd_file_id(int fd) {
  struct stat sb;
  if (fstat(fd, &sb) != 0) return std::nullopt;
  return FileId{static_cast<std::uint64_t>(sb.st_dev), static_cast<std::uint64_t>(sb.st_ino)};
}

bool make_directory(const std::string& path, unsigned mode) { return mkdir(path.c_str(), static_cast<mode_t>(mode)) == 0; }

void set_mode(const std::string& path, unsigned mode) { (void)!chmod(path.c_str(), static_cast<mode_t>(mode)); }

bool sync_fd(int fd) { return fsync(fd) == 0; }

std::optional<std::string> read_symlink(const std::string& path) {
  char link[4096];
  const ssize_t n = readlink(path.c_str(), link, sizeof link);
  if (n < 0) return std::nullopt;
  return std::string(link, static_cast<std::size_t>(n));
}

bool make_symlink(const std::string& target, const std::string& link) { return symlink(target.c_str(), link.c_str()) == 0; }

bool publish_link(const std::string& from, const std::string& to) { return link(from.c_str(), to.c_str()) == 0; }

bool replace_file(const std::string& from, const std::string& to) { return rename(from.c_str(), to.c_str()) == 0; }

bool utc_time(std::time_t t, std::tm* out) { return gmtime_r(&t, out) != nullptr; }

struct SignalGuard::Saved {
  int signal;
  struct sigaction previous;
};

SignalGuard::SignalGuard(std::initializer_list<int> signals, Handler handler) {
  for (int s : signals) {
    struct sigaction sa {};
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    auto* saved = new Saved{s, {}};
    sigaction(s, &sa, &saved->previous);
    saved_.push_back(saved);
  }
}

SignalGuard::~SignalGuard() {
  for (Saved* s : saved_) {
    sigaction(s->signal, &s->previous, nullptr);
    delete s;
  }
}

void ignore_broken_pipe() { signal(SIGPIPE, SIG_IGN); }

NativeHandle native_handle(int fd) { return fd; }

NativeHandle open_null_device() { return open("/dev/null", O_RDWR); }

void close_native(NativeHandle h) {
  if (h >= 0) close(static_cast<int>(h));
}

bool make_pipe(Pipe* pipe) {
  int p[2];
  if (::pipe(p) != 0) return false;
  pipe->read = p[0];
  pipe->write = p[1];
  return true;
}

std::int64_t read_native(NativeHandle h, char* buffer, std::size_t n) {
  for (;;) {
    const ssize_t got = read(static_cast<int>(h), buffer, n);
    if (got < 0 && errno == EINTR) continue;
    return got;
  }
}

std::string find_in_path_list(const std::string& name, const std::string& path_list) {
  for (std::size_t start = 0; start <= path_list.size();) {
    std::size_t end = path_list.find(':', start);
    if (end == std::string::npos) end = path_list.size();
    std::string dir = path_list.substr(start, end - start);
    if (dir.empty()) dir = ".";
    const std::string candidate = dir + "/" + name;
    struct stat st;
    if (stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(candidate.c_str(), X_OK) == 0) return candidate;
    start = end + 1;
  }
  return "";
}

std::string find_in_path(const std::string& name) {
  const char* path = std::getenv("PATH");
  return find_in_path_list(name, path ? path : "/usr/bin:/bin");
}

int run_inherited(const std::string& program, const std::vector<std::string>& argv,
                  const std::vector<std::string>& env, int* exec_errno) {
  if (exec_errno) *exec_errno = 0;
  std::vector<std::string> env_copy = env;
  std::vector<char*> envp;
  for (std::string& e : env_copy) envp.push_back(e.data());
  envp.push_back(nullptr);
  std::vector<std::string> args_copy = argv;
  std::vector<char*> argp;
  for (std::string& a : args_copy) argp.push_back(a.data());
  argp.push_back(nullptr);

  int status_pipe[2];
  if (pipe(status_pipe) != 0) {
    if (exec_errno) *exec_errno = errno;
    return 127;
  }
  fcntl(status_pipe[1], F_SETFD, FD_CLOEXEC);
  const pid_t pid = fork();
  if (pid < 0) {
    if (exec_errno) *exec_errno = errno;
    close(status_pipe[0]);
    close(status_pipe[1]);
    return 127;
  }
  if (pid == 0) {
    close(status_pipe[0]);
    execve(program.c_str(), argp.data(), envp.data());
    const int e = errno;
    (void)!write(status_pipe[1], &e, sizeof e);
    _exit(127);
  }
  close(status_pipe[1]);
  int child_errno = 0;
  const ssize_t got = read(status_pipe[0], &child_errno, sizeof child_errno);
  close(status_pipe[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (got == static_cast<ssize_t>(sizeof child_errno)) {
    if (exec_errno) *exec_errno = child_errno;
    return 127;
  }
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  return 1;
}

CaptureResult run_captured(const CaptureOptions& o) {
  CaptureResult result;
  std::vector<std::string> env = o.env;
  std::vector<char*> envp;
  for (std::string& e : env) envp.push_back(e.data());
  envp.push_back(nullptr);
  std::vector<std::string> args = o.argv;
  std::vector<char*> argv;
  for (std::string& a : args) argv.push_back(a.data());
  argv.push_back(nullptr);

  int output[2], status_pipe[2];
  if (pipe(output) != 0 || pipe(status_pipe) != 0) {
    result.exec_errno = errno;
    return result;
  }
  fcntl(status_pipe[1], F_SETFD, FD_CLOEXEC);
  const pid_t pid = fork();
  if (pid < 0) {
    result.exec_errno = errno;
    return result;
  }
  if (pid == 0) {
    setpgid(0, 0);
    if (!o.cwd.empty() && chdir(o.cwd.c_str()) != 0) {
      const int e = errno;
      (void)!write(status_pipe[1], &e, sizeof e);
      _exit(127);
    }
    dup2(output[1], 1);
    dup2(output[1], 2);
    close(output[0]);
    close(output[1]);
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0) dup2(devnull, 0);
    execve(o.program.c_str(), argv.data(), envp.data());
    const int e = errno;
    (void)!write(status_pipe[1], &e, sizeof e);
    _exit(127);
  }
  setpgid(pid, pid);
  close(output[1]);
  close(status_pipe[1]);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(o.timeout_seconds);
  for (;;) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (left <= 0) {
      result.killed = true;
      kill(-pid, SIGKILL);
      break;
    }
    struct pollfd p {output[0], POLLIN, 0};
    const int ready = poll(&p, 1, static_cast<int>(std::min<std::int64_t>(left, 1000)));
    if (ready < 0 && errno == EINTR) continue;
    if (ready <= 0) continue;
    char buffer[8192];
    const ssize_t n = read(output[0], buffer, sizeof buffer);
    if (n <= 0) break;  // every writer has closed
    const std::size_t room = result.log.size() < o.max_log ? o.max_log - result.log.size() : 0;
    result.log.append(buffer, std::min<std::size_t>(room, static_cast<std::size_t>(n)));
  }
  close(output[0]);
  int exec_errno = 0;
  const ssize_t got = read(status_pipe[0], &exec_errno, sizeof exec_errno);
  close(status_pipe[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  kill(-pid, SIGKILL);  // nothing a build started outlives it
  if (got == static_cast<ssize_t>(sizeof exec_errno)) result.exec_errno = exec_errno;
  if (WIFSIGNALED(status)) result.killed = true;
  if (WIFEXITED(status)) result.exit_code = WEXITSTATUS(status);
  return result;
}

#endif

}  // namespace ext
