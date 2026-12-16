#include "fsutil.hpp"

#include <fcntl.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <vector>

#include "home.hpp"
#include "platform.hpp"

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
  const FileStat st = link_stat(path);
  if (!st.exists) fail("open", path);
  if (!st.is_file || st.size > limit) {
    throw std::runtime_error("not a bounded regular file: " + path);
  }
  std::ifstream f(path, std::ios::binary);
  if (!f) fail("open", path);
  std::string data(static_cast<std::size_t>(st.size), '\0');
  f.read(data.data(), static_cast<std::streamsize>(data.size()));
  if (static_cast<std::size_t>(f.gcount()) != data.size()) throw std::runtime_error("short read of " + path);
  return data;
}

void write_atomic(const std::string& path, const std::string& data) {
  std::string tmpl = join_path(dir_name(path), ".tmp-XXXXXX");
  std::string tmp = tmpl;
  int fd = make_temp_file(&tmp);
  if (fd < 0) fail("create", tmpl);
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
  if (!sync_fd(fd)) {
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
  if (!replace_file(tmp, path)) {
    int e = errno;
    unlink(tmp.c_str());
    errno = e;
    fail("rename to", path);
  }
}

std::string temp_root() {
  for (const char* name : {"TMPDIR", "TMP", "TEMP"}) {
    if (const char* v = std::getenv(name); v && *v) return v;
  }
  std::error_code ec;
  const std::string temp = fs::temp_directory_path(ec).string();
  return ec || temp.empty() ? "/tmp" : temp;
}

std::string make_temp_dir(const std::string& prefix, const std::string& parent) {
  const std::string base = parent.empty() ? temp_root() : parent;
  std::string name = join_path(base, prefix + "XXXXXX");
  if (!make_temp_directory(&name)) fail("create temporary directory in", base);
  return name;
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

bool is_absolute_path(const std::string& path) {
  return !path.empty() && (path[0] == '/' || fs::path(path).is_absolute());
}

std::string absolute_path(const std::string& path) {
  if (is_absolute_path(path)) return clean_path(path);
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
    const FileStat st = link_stat(source);
    if (!st.exists) fail("stat", source);
    if (st.is_dir) {
      if (!make_directory(target, 0700)) fail("create", target);
      copy_tree(source, target);
    } else if (st.is_file) {
      copy_new_file(source, target, std::numeric_limits<std::uint64_t>::max() / 2);
      set_mode(target, st.owner_exec ? 0700 : 0600);
    } else {
      throw std::runtime_error("cannot import " + source + ": not a regular file or directory");
    }
  }
  if (ec) throw std::runtime_error("read " + from + ": " + ec.message());
}

void copy_new_file(const std::string& from, const std::string& to, std::uint64_t limit) {
  std::error_code status_error;
  const auto kind = fs::status(from, status_error);
  if (status_error) {
    errno = ENOENT;
    fail("open", from);
  }
  if (kind.type() != fs::file_type::regular || fs::file_size(from, status_error) > limit) {
    throw std::runtime_error("invalid archive file");
  }
  int in = open(from.c_str(), O_RDONLY | kOpenBinary);
  if (in < 0) fail("open", from);
  int out = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | kOpenBinary, 0600);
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
  if (!make_directory(dir, 0700)) {
    throw std::runtime_error(what + ": cannot take " + dir + ": " + std::strerror(errno));
  }
}

DirLock::~DirLock() { rmdir(dir_.c_str()); }

}  // namespace ext
