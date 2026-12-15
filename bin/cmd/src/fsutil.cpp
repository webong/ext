#include "fsutil.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <vector>

#include "home.hpp"

namespace ext {

std::string go_errno(int code) {
  std::string text = std::strerror(code);
  if (!text.empty() && text[0] >= 'A' && text[0] <= 'Z' && !(text.size() > 1 && text[1] >= 'A' && text[1] <= 'Z')) {
    text[0] = static_cast<char>(text[0] - 'A' + 'a');
  }
  return text;
}

namespace fs = std::filesystem;

namespace {
[[noreturn]] void fail(const std::string& what, const std::string& path) {
  throw std::runtime_error(what + " " + path + ": " + std::strerror(errno));
}
}  // namespace

std::string read_bounded(const std::string& path, std::uint64_t limit) {
  struct stat st;
  if (lstat(path.c_str(), &st) != 0) fail("open", path);
  if (!S_ISREG(st.st_mode) || static_cast<std::uint64_t>(st.st_size) > limit) {
    throw std::runtime_error("not a bounded regular file: " + path);
  }
  std::ifstream f(path, std::ios::binary);
  if (!f) fail("open", path);
  std::string data(static_cast<std::size_t>(st.st_size), '\0');
  f.read(data.data(), static_cast<std::streamsize>(data.size()));
  if (static_cast<std::size_t>(f.gcount()) != data.size()) throw std::runtime_error("short read of " + path);
  return data;
}

void write_atomic(const std::string& path, const std::string& data) {
  std::string tmpl = join_path(dir_name(path), ".tmp-XXXXXX");
  std::vector<char> name(tmpl.begin(), tmpl.end());
  name.push_back('\0');
  int fd = mkstemp(name.data());
  if (fd < 0) fail("create", tmpl);
  const std::string tmp = name.data();
  auto drop = [&] {
    close(fd);
    unlink(tmp.c_str());
  };
  std::size_t off = 0;
  while (off < data.size()) {
    ssize_t n = write(fd, data.data() + off, data.size() - off);
    if (n < 0) {
      if (errno == EINTR) continue;
      int e = errno;
      drop();
      errno = e;
      fail("write", tmp);
    }
    off += static_cast<std::size_t>(n);
  }
  if (fsync(fd) != 0) {
    int e = errno;
    drop();
    errno = e;
    fail("sync", tmp);
  }
  if (close(fd) != 0) {
    int e = errno;
    unlink(tmp.c_str());
    errno = e;
    fail("close", tmp);
  }
  if (rename(tmp.c_str(), path.c_str()) != 0) {
    int e = errno;
    unlink(tmp.c_str());
    errno = e;
    fail("rename to", path);
  }
}

std::string make_temp_dir(const std::string& prefix, const std::string& parent) {
  std::string base = parent;
  if (base.empty()) {
    const char* t = std::getenv("TMPDIR");
    base = (t && *t) ? t : "/tmp";
  }
  std::string tmpl = join_path(base, prefix + "XXXXXX");
  std::vector<char> name(tmpl.begin(), tmpl.end());
  name.push_back('\0');
  if (!mkdtemp(name.data())) fail("create temporary directory in", base);
  return name.data();
}

void remove_all(const std::string& path) {
  std::error_code ec;
  fs::remove_all(path, ec);
}

std::string clean_path(const std::string& path) {
  if (path.empty()) return ".";
  const bool rooted = path[0] == '/';
  std::vector<std::string> parts;
  std::size_t i = 0;
  while (i <= path.size()) {
    std::size_t j = path.find('/', i);
    if (j == std::string::npos) j = path.size();
    std::string part = path.substr(i, j - i);
    i = j + 1;
    if (part.empty() || part == ".") continue;
    if (part == "..") {
      if (!parts.empty() && parts.back() != "..") parts.pop_back();
      else if (!rooted) parts.push_back("..");
      continue;
    }
    parts.push_back(part);
  }
  std::string out = rooted ? "/" : "";
  for (std::size_t k = 0; k < parts.size(); ++k) out += (k ? "/" : "") + parts[k];
  return out.empty() ? "." : out;
}

std::string absolute_path(const std::string& path) {
  if (!path.empty() && path[0] == '/') return clean_path(path);
  char buf[4096];
  std::string cwd = getcwd(buf, sizeof buf) ? buf : ".";
  return clean_path(cwd + "/" + path);
}

void copy_tree(const std::string& from, const std::string& to) {
  std::error_code ec;
  for (fs::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    const std::string source = it->path().string();
    const std::string target = join_path(to, name);
    struct stat st;
    if (lstat(source.c_str(), &st) != 0) fail("stat", source);
    if (S_ISDIR(st.st_mode)) {
      if (mkdir(target.c_str(), 0700) != 0) fail("create", target);
      copy_tree(source, target);
    } else if (S_ISREG(st.st_mode)) {
      copy_new_file(source, target, std::numeric_limits<std::uint64_t>::max() / 2);
      if (chmod(target.c_str(), (st.st_mode & S_IXUSR) ? 0700 : 0600) != 0) fail("chmod", target);
    } else {
      throw std::runtime_error("cannot import " + source + ": not a regular file or directory");
    }
  }
  if (ec) throw std::runtime_error("read " + from + ": " + ec.message());
}

void copy_new_file(const std::string& from, const std::string& to, std::uint64_t limit) {
  struct stat st;
  if (stat(from.c_str(), &st) != 0) fail("open", from);
  if (!S_ISREG(st.st_mode) || static_cast<std::uint64_t>(st.st_size) > limit) {
    throw std::runtime_error("invalid archive file");
  }
  int in = open(from.c_str(), O_RDONLY);
  if (in < 0) fail("open", from);
  int out = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (out < 0) {
    int e = errno;
    close(in);
    errno = e;
    fail("create", to);
  }
  char buf[65536];
  std::uint64_t total = 0;
  bool ok = true;
  for (;;) {
    ssize_t n = read(in, buf, sizeof buf);
    if (n < 0) {
      if (errno == EINTR) continue;
      ok = false;
      break;
    }
    if (n == 0) break;
    total += static_cast<std::uint64_t>(n);
    if (total > limit) {
      close(in);
      close(out);
      unlink(to.c_str());
      throw std::runtime_error("archive exceeds limit");
    }
    for (ssize_t off = 0; off < n;) {
      ssize_t w = write(out, buf + off, static_cast<std::size_t>(n - off));
      if (w < 0) {
        if (errno == EINTR) continue;
        ok = false;
        break;
      }
      off += w;
    }
    if (!ok) break;
  }
  int e = errno;
  close(in);
  if (close(out) != 0) ok = false, e = errno;
  if (!ok) {
    unlink(to.c_str());
    errno = e;
    fail("copy", from);
  }
}

DirLock::DirLock(const std::string& dir, const std::string& what) : dir_(dir) {
  if (mkdir(dir.c_str(), 0700) != 0) {
    throw std::runtime_error(what + ": cannot take " + dir + ": " + std::strerror(errno));
  }
}

DirLock::~DirLock() { rmdir(dir_.c_str()); }

}  // namespace ext
