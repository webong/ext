#include "home.hpp"

#include <sys/stat.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <climits>
#include <vector>
#elif defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#include <climits>
#endif

namespace ext {

namespace {
const char* env(const char* name) {
  const char* v = std::getenv(name);
  return (v && *v) ? v : nullptr;
}
#if defined(_WIN32)
const char kSep = '\\';
#else
const char kSep = '/';
#endif
}  // namespace

std::string join_path(const std::string& a, const std::string& b) {
  if (a.empty()) return b;
  if (b.empty()) return a;
  if (a.back() == '/' || a.back() == kSep) return a + b;
  return a + kSep + b;
}

std::string dir_name(const std::string& path) {
  std::size_t i = path.find_last_of("/\\");
  if (i == std::string::npos) return ".";
  if (i == 0) return path.substr(0, 1);
  return path.substr(0, i);
}

const char* platform_os() {
#if defined(__APPLE__)
  return "darwin";
#elif defined(_WIN32)
  return "windows";
#else
  return "linux";
#endif
}

const char* platform_arch() {
#if defined(__aarch64__) || defined(_M_ARM64)
  return "arm64";
#else
  return "amd64";
#endif
}

std::string config_home() {
  if (const char* v = env("EXT_HOME")) return v;
#if defined(_WIN32)
  if (const char* v = env("APPDATA")) return join_path(v, "ext");
  if (const char* v = env("USERPROFILE")) return join_path(v, ".ext");
#else
  if (const char* v = env("HOME")) return join_path(join_path(v, ".config"), "ext");
#endif
  return ".ext";
}

std::string packages_root(const std::string& home) { return join_path(home, "packages"); }

std::string executable_path() {
#if defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::vector<char> buf(size + 1);
  if (_NSGetExecutablePath(buf.data(), &size) != 0) return "";
  char real[PATH_MAX];
  if (realpath(buf.data(), real)) return real;
  return buf.data();
#elif defined(_WIN32)
  char buf[MAX_PATH * 4];
  DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
  return n ? std::string(buf, n) : std::string();
#else
  char buf[PATH_MAX];
  ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
  if (n <= 0) return "";
  return std::string(buf, static_cast<std::size_t>(n));
#endif
}

std::string executable_dir() {
  std::string p = executable_path();
  return p.empty() ? p : dir_name(p);
}

std::optional<std::string> read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (errno == ENOENT || errno == ENOTDIR) return std::nullopt;
    throw std::runtime_error(path + ": " + std::strerror(errno));
  }
  std::ostringstream ss;
  ss << f.rdbuf();
  if (f.bad()) throw std::runtime_error(path + ": read failed");
  return ss.str();
}

bool make_dirs(const std::string& path) {
  if (path.empty() || is_directory(path)) return !path.empty();
  std::string parent = dir_name(path);
  if (parent != path && !make_dirs(parent)) return false;
#if defined(_WIN32)
  return CreateDirectoryA(path.c_str(), nullptr) || is_directory(path);
#else
  return mkdir(path.c_str(), 0700) == 0 || is_directory(path);
#endif
}

bool is_directory(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool is_regular_file(const std::string& path) {
  struct stat st;
  return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

}  // namespace ext
