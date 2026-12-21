// What differs between the POSIX systems and Windows, in one place: file facts without following
// links, directories, signals, running a command with its output captured, and the handles a
// child is given for its standard streams. Callers use these and never an #ifdef of their own.
#pragma once

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

// The descriptor calls (open, read, write, close, unlink, getpid and the rest) and stat: MSVC has
// them in its own headers and no unistd.h, nor ssize_t or the S_IS* tests.
#if defined(_MSC_VER)
#include <direct.h>
#include <io.h>
#include <process.h>

#include <cstddef>
using ssize_t = std::ptrdiff_t;
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#else
#include <unistd.h>
#endif

#include <cstdint>
#include <ctime>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

namespace ext {

// Files are bytes: Windows translates line endings unless it is told not to.
#ifdef _WIN32
inline constexpr int kOpenBinary = O_BINARY;
inline constexpr int kOpenNoFollow = 0;  // the walk refuses reparse points before it opens
#else
inline constexpr int kOpenBinary = 0;
inline constexpr int kOpenNoFollow = O_NOFOLLOW;
#endif

// The identity of an open file or a path: two names for one file have the same id.
struct FileId {
  std::uint64_t volume = 0;
  std::uint64_t index = 0;
  bool operator==(const FileId& o) const { return volume == o.volume && index == o.index; }
};

// What a path is, never following a symbolic link (on Windows any reparse point counts as one).
struct FileStat {
  bool exists = false;
  bool is_dir = false;
  bool is_file = false;
  bool is_symlink = false;
  std::uint64_t size = 0;
  std::int64_t mtime = 0;  // seconds since the epoch
  bool owner_exec = false;
  unsigned mode = 0644;  // the permission bits (0644 where the system has none)
};

// On failure `exists` is false and errno holds the reason (ENOENT when nothing is there).
FileStat link_stat(const std::string& path);
// The id of the file at path (without following a link) or behind a descriptor.
std::optional<FileId> path_file_id(const std::string& path);
std::optional<FileId> fd_file_id(int fd);

// Replace the trailing XXXXXX of a template with a unique name and create the file (opened for
// writing, mode 0600, descriptor returned, -1 with errno on failure) or the directory (0700).
int make_temp_file(std::string* path_template);
bool make_temp_directory(std::string* path_template);

// Creates one directory with the mode on POSIX (0700 for a private one); errno on failure.
bool make_directory(const std::string& path, unsigned mode = 0700);
// The mode of a path: a no-op on Windows, which has no such bits.
void set_mode(const std::string& path, unsigned mode);
// Flushes a descriptor's data to the disk.
bool sync_fd(int fd);
// A symbolic link's target, and creating one (Windows needs a privilege; false when refused).
std::optional<std::string> read_symlink(const std::string& path);
bool make_symlink(const std::string& target, const std::string& link);
// Gives `to` a second name of `from` that fails when `to` exists (an atomic publish).
bool publish_link(const std::string& from, const std::string& to);
// Renames `from` to `to`, replacing a file already there (Windows' rename refuses to); errno on failure.
bool replace_file(const std::string& from, const std::string& to);
// The process environment: KEY=VALUE strings, ending in a null pointer.
char** environment_strings();

// Fills out with n bytes from the system's cryptographic random source; false when it has none.
bool random_bytes(void* out, std::size_t n);
// UTC broken-down time.
bool utc_time(std::time_t t, std::tm* out);

// Reacting to an interrupt: the handler runs where signals run, so it only sets a flag.
// The previous dispositions return when the guard goes out of scope.
class SignalGuard {
 public:
  using Handler = void (*)(int);
  SignalGuard(std::initializer_list<int> signals, Handler handler);
  ~SignalGuard();
  SignalGuard(const SignalGuard&) = delete;
  SignalGuard& operator=(const SignalGuard&) = delete;

 private:
  struct Saved;
  std::vector<Saved*> saved_;
};
inline constexpr int kInterruptSignal = 2;  // SIGINT on both systems
inline constexpr int kTerminateSignal = 15;
// A write to a closed pipe or socket is an error return, not a signal.
void ignore_broken_pipe();

// An operating-system stream handle as the engine takes it: a descriptor on POSIX, a HANDLE on Windows.
using NativeHandle = std::int64_t;
// The handle behind a C descriptor (0, 1, 2 for the standard streams), or -1.
NativeHandle native_handle(int fd);

// Where the null device is, opened for reading or writing; an invalid handle (-1) on failure.
NativeHandle open_null_device();
void close_native(NativeHandle h);

// A pipe whose write end is given to a child and whose read end is pumped to a sink on a thread.
struct Pipe {
  NativeHandle read = -1;
  NativeHandle write = -1;
};
bool make_pipe(Pipe* pipe);
// Reads up to n bytes; 0 at end of stream, negative on failure.
std::int64_t read_native(NativeHandle h, char* buffer, std::size_t n);

// The directories on PATH, in order, and the name with each suffix tried (".exe" and the rest on Windows).
std::string find_in_path(const std::string& name);
// Same as find_in_path, but searches the caller-supplied PATH list rather than the current environment.
std::string find_in_path_list(const std::string& name, const std::string& path_list);
// Runs a program directly (never through a shell) with inherited stdin/stdout/stderr and the given
// environment, returning its exit status (or 128 + signal on POSIX). Sets *exec_errno if start fails.
int run_inherited(const std::string& program, const std::vector<std::string>& argv,
                  const std::vector<std::string>& env, int* exec_errno);

struct CaptureOptions {
  std::string program;            // the file to run (found already)
  std::vector<std::string> argv;  // arguments, argv[0] included
  std::vector<std::string> env;   // KEY=VALUE
  std::string cwd;
  int timeout_seconds = 0;
  std::size_t max_log = 0;
};
struct CaptureResult {
  std::string log;        // standard output and error together, at most max_log bytes
  int exec_errno = 0;     // the program could not be started
  bool killed = false;    // ended by a signal or the timeout
  int exit_code = 0;
};
// Runs a program directly (never through a shell) with no input, its output captured, in a group
// that nothing started by it outlives.
CaptureResult run_captured(const CaptureOptions& options);

}  // namespace ext
