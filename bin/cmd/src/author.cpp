#include "author.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <ostream>
#include <regex>
#include <set>

#include "canonical.hpp"
#include "engine.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "sha256.hpp"
#include "zip.hpp"

extern char** environ;

namespace ext {

namespace fs = std::filesystem;

namespace {

constexpr std::int64_t kMaxBytes = 512ll << 20;
constexpr int kMaxFiles = 4096;
constexpr std::int64_t kSourceMaxBytes = 4ll << 30;
constexpr int kSourceMaxFiles = 1 << 17;
constexpr std::int64_t kMaxArtifactBytes = 4ll << 30;
constexpr std::size_t kMaxManifestBytes = 16u << 20;
constexpr std::size_t kMaxBuildLog = 1u << 20;
constexpr int kBuildTimeoutSeconds = 10 * 60;
const std::string kZero(64, '0');

struct Options {
  std::string source, output, os, arch, manifest_path = "ext.json";
};

[[noreturn]] void fail(const std::string& text) { throw std::runtime_error(text); }
[[noreturn]] void fail_errno(const std::string& what, const std::string& path) {
  const std::string text = go_errno(errno);
  throw std::runtime_error(what + " " + path + ": " + text);
}

// ---- reading and validating a manifest ----

// The manifest is a regular file reached through plain directories.
void locate(const std::string& root, const std::string& path) {
  if (!safe_archive_path(path)) fail("invalid plugin contract: invalid package manifest layout");
  std::string current = root;
  std::size_t start = 0;
  for (;;) {
    const std::size_t slash = path.find('/', start);
    const bool last = slash == std::string::npos;
    current = join_path(current, path.substr(start, last ? std::string::npos : slash - start));
    struct stat st;
    if (lstat(current.c_str(), &st) != 0) fail_errno("lstat", current);
    if (last ? !S_ISREG(st.st_mode) : !S_ISDIR(st.st_mode)) fail("invalid plugin contract: invalid package manifest path");
    if (last) return;
    start = slash + 1;
  }
}

// Full validation with placeholders for what sealing fills in, before any artifact is opened.
Json read_manifest(const std::string& source, const std::string& manifest_path) {
  locate(source, manifest_path);
  const std::string text = read_bounded(join_path(source, manifest_path), kMaxManifestBytes);
  Json m = Json::parse(text);
  Json check = m;
  if (check["identity"]["revision"].str().empty()) check.ref("identity").set("revision", kZero);
  if (check["artifacts"].is_array()) {
    for (Json& a : check.ref("artifacts").as_array()) {
      if (a["sha256"].str().empty()) a.set("sha256", kZero);
    }
  }
  library_call("package.validate", check);
  return m;
}

// ---- copying declared artifacts ----

struct Budget {
  std::int64_t bytes = 0;
  int files = 0;
  bool source = false;  // a build's source copy rather than declared artifacts

  void copy_file(const std::string& path, const std::string& target, const std::string& rel, const struct stat& info) {
    const std::int64_t byte_limit = source ? kSourceMaxBytes : kMaxBytes;
    // The opened file must be the one the walk saw.
    struct stat walked;
    if (lstat(path.c_str(), &walked) != 0) fail_errno("lstat", path);
    if (!S_ISREG(walked.st_mode)) fail("artifact changed while copying");
    int in = open(path.c_str(), O_RDONLY | O_NOFOLLOW);
    if (in < 0) fail_errno("open", path);
    struct stat opened;
    if (fstat(in, &opened) != 0 || opened.st_ino != walked.st_ino || opened.st_dev != walked.st_dev) {
      close(in);
      fail("artifact changed while copying");
    }
    std::error_code ec;
    fs::create_directories(fs::path(target).parent_path(), ec);
    int out = open(target.c_str(), O_WRONLY | O_CREAT | O_EXCL, info.st_mode & 0777);
    if (out < 0) {
      close(in);
      fail_errno("create", target);
    }
    std::int64_t limit = byte_limit - bytes;
    if (!source && limit > kMaxArtifactBytes) limit = kMaxArtifactBytes;
    std::int64_t n = 0;
    char buffer[65536];
    bool ok = true;
    for (;;) {
      const ssize_t got = read(in, buffer, sizeof buffer);
      if (got < 0 && errno == EINTR) continue;
      if (got <= 0) {
        ok = got == 0;
        break;
      }
      n += got;
      if (n > limit) break;
      for (ssize_t off = 0; off < got;) {
        const ssize_t w = write(out, buffer + off, static_cast<std::size_t>(got - off));
        if (w < 0 && errno == EINTR) continue;
        if (w < 0) {
          ok = false;
          break;
        }
        off += w;
      }
      if (!ok) break;
    }
    const int saved = errno;
    close(in);
    const bool closed = close(out) == 0;
    bytes += n;
    if (!ok) {
      errno = saved;
      fail_errno("copy", rel);
    }
    if (!closed) fail_errno("close", target);
    if (bytes > byte_limit || n > limit) fail("package exceeds size limit");
  }

  void walk(const std::string& path, const std::string& source_root, const std::string& dest) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) fail_errno("lstat", path);
    const std::string rel = fs::path(path).lexically_relative(source_root).string();
    const std::string target = join_path(dest, rel);
    if (S_ISDIR(st.st_mode)) {
      std::error_code ec;
      fs::create_directories(target, ec);
      if (ec) fail("create " + target + ": " + ec.message());
      chmod(target.c_str(), 0700);
      std::vector<std::string> names;
      for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
        names.push_back(it->path().filename().string());
      }
      if (ec) fail("read " + path + ": " + ec.message());
      std::sort(names.begin(), names.end());
      for (const std::string& name : names) walk(join_path(path, name), source_root, dest);
      return;
    }
    if (++files > (source ? kSourceMaxFiles : kMaxFiles)) fail("too many package files");
    if (source && S_ISLNK(st.st_mode)) {
      // Recreated, never followed; sealing still refuses symlinked artifacts.
      char link[4096];
      const ssize_t n = readlink(path.c_str(), link, sizeof link);
      if (n < 0) fail_errno("readlink", path);
      std::error_code ec;
      fs::create_directories(fs::path(target).parent_path(), ec);
      if (symlink(std::string(link, static_cast<std::size_t>(n)).c_str(), target.c_str()) != 0) fail_errno("symlink", target);
      return;
    }
    if (!S_ISREG(st.st_mode)) fail("non-regular package artifact: " + rel);
    copy_file(path, target, rel, st);
  }

  // Copies relative (a file or directory below source) into dest, keeping its place.
  void copy(const std::string& source_root, const std::string& dest, const std::string& relative) {
    struct stat st;
    if (lstat(source_root.c_str(), &st) != 0) fail_errno("lstat", source_root);
    if (!S_ISDIR(st.st_mode)) fail("source must be a real directory");
    std::string current = source_root;
    std::size_t start = 0;
    for (;;) {
      const std::size_t slash = relative.find('/', start);
      const std::string part = relative.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
      if (part.empty() || part == "..") fail("unsafe artifact path");
      current = join_path(current, part);
      if (lstat(current.c_str(), &st) != 0) fail_errno("lstat", current);
      if (S_ISLNK(st.st_mode)) fail("symlink is not a package artifact: " + relative);
      if (slash == std::string::npos) break;
      start = slash + 1;
    }
    walk(current, source_root, dest);
  }
};

// ---- sealing ----

struct Prepared {
  std::string staging;
  Json manifest;
};

bool reserves(const std::string& manifest_path, const std::string& artifact_path, bool tree) {
  auto lower = [](std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
  };
  const std::string m = lower(manifest_path), a = lower(artifact_path);
  return m == a || (tree && m.rfind(a + "/", 0) == 0);
}

// Copies only declared artifacts, filters explicit targets and seals a private staging
// directory. Existing hashes and revisions are never silently replaced. The caller removes staging.
Prepared prepare(const Options& o) {
  static const std::regex target("^[a-z0-9][a-z0-9_]*$");
  if (!std::regex_match(o.os, target) || !std::regex_match(o.arch, target)) fail("invalid package target");
  Json m = read_manifest(o.source, o.manifest_path);
  Prepared out;
  out.staging = make_temp_dir("ext-package-author-");
  try {
    std::set<std::string> kept;
    Json artifacts = Json::array();
    Budget budget;
    for (const Json& original : m["artifacts"].is_array() ? m["artifacts"].as_array() : Json::Array{}) {
      Json a = original;
      if ((!a["os"].str().empty() && a["os"].str() != o.os) || (!a["arch"].str().empty() && a["arch"].str() != o.arch)) continue;
      const bool tree = a["kind"].str() == "tree";
      if (reserves(o.manifest_path, a["path"].str(), tree)) fail("artifact overlaps manifest");
      budget.copy(o.source, out.staging, a["path"].str());
      Json in = Json::object();
      in.set("root", out.staging).set("path", a["path"].str()).set("tree", tree);
      const std::string digest = library_call("artifact_digest", in).str();
      if (!a["sha256"].str().empty() && a["sha256"].str() != digest) fail("artifact " + a["name"].str() + " digest mismatch");
      a.set("sha256", digest);
      // A package is sealed for one target, and a registry index files it under that
      // target, so an artifact that names none is recorded as the target's.
      if (a["os"].str().empty()) a.set("os", o.os);
      if (a["arch"].str().empty()) a.set("arch", o.arch);
      kept.insert(a["name"].str());
      artifacts.push(a);
    }
    m.set("artifacts", artifacts);
    Json entrypoints = Json::array(), assets = Json::array();
    for (const Json& e : m["entrypoints"].is_array() ? m["entrypoints"].as_array() : Json::Array{}) {
      if (kept.count(e["artifact"].str())) entrypoints.push(e);
    }
    for (const Json& a : m["assets"].is_array() ? m["assets"].as_array() : Json::Array{}) {
      if (kept.count(a["artifact"].str())) assets.push(a);
    }
    m.set("entrypoints", entrypoints).set("assets", assets);
    if (m["identity"]["revision"].str().empty()) {
      std::string revision;
      if (entrypoints.as_array().size() == 1) {
        for (const Json& a : artifacts.as_array()) {
          if (a["name"].str() == entrypoints.as_array()[0]["artifact"].str()) revision = a["sha256"].str();
        }
      } else {
        // The default revision covers the manifest as sealed so far (an empty revision included).
        revision = sha256_hex(manifest_wire(m).dump_go());
      }
      m.ref("identity").set("revision", revision);
    }
    library_call("package.validate", m);
    const std::string path = join_path(out.staging, o.manifest_path);
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    write_atomic(path, manifest_wire(m).dump_indent_go() + "\n");
    chmod(path.c_str(), 0600);
    Json verify = Json::object();
    verify.set("manifest", m).set("root", out.staging);
    library_call("package_verify", verify);
  } catch (...) {
    remove_all(out.staging);
    throw;
  }
  out.manifest = m;
  return out;
}

// Writes a new zip. It never overwrites existing output or installs or trusts a package.
void pack(const Options& o) {
  Prepared p = prepare(o);
  struct Cleanup {
    std::string d;
    ~Cleanup() { remove_all(d); }
  } cleanup{p.staging};
  if (o.output.empty()) fail("package output is required");
  struct stat st;
  if (lstat(o.output.c_str(), &st) == 0) fail("output already exists");
  if (errno != ENOENT) fail_errno("lstat", o.output);
  std::error_code ec;
  const fs::path parent = fs::path(o.output).parent_path().empty() ? fs::path(".") : fs::path(o.output).parent_path();
  fs::create_directories(parent, ec);
  if (ec) fail("create " + parent.string() + ": " + ec.message());
  chmod(parent.c_str(), fs::status(parent).permissions() == fs::perms::none ? 0700 : static_cast<mode_t>(fs::status(parent).permissions()));
  std::string tmpl = join_path(parent.string(), ".ext-package-XXXXXX");
  std::vector<char> name(tmpl.begin(), tmpl.end());
  name.push_back('\0');
  int fd = mkstemp(name.data());
  if (fd < 0) fail_errno("create", tmpl);
  close(fd);
  const std::string temp = name.data();
  struct Remove {
    std::string f;
    ~Remove() { unlink(f.c_str()); }
  } remove_temp{temp};
  unlink(temp.c_str());  // the zip writer creates its file itself
  write_store_zip(p.staging, temp);
  // Link publishes atomically without replacing a concurrent writer's output.
  if (link(temp.c_str(), o.output.c_str()) != 0) fail_errno("link", o.output);
}

// ---- build ----

// The PATH lookup exec.Command does for a bare name.
std::string find_executable(const std::string& name) {
  if (name.find('/') != std::string::npos) return name;
  const char* path = std::getenv("PATH");
  std::string dirs = path ? path : "/usr/bin:/bin";
  for (std::size_t start = 0; start <= dirs.size();) {
    std::size_t end = dirs.find(':', start);
    if (end == std::string::npos) end = dirs.size();
    std::string dir = dirs.substr(start, end - start);
    if (dir.empty()) dir = ".";
    const std::string candidate = join_path(dir, name);
    struct stat st;
    if (stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(candidate.c_str(), X_OK) == 0) return candidate;
    start = end + 1;
  }
  fail("package build: exec: \"" + name + "\": executable file not found in $PATH\n");
}

// Runs the author's explicit command in an isolated source copy, then packs its declared
// outputs. The command is executed directly, never interpreted by an implicit shell.
void build(Options o, const Args& command) {
  if (command.empty()) fail("build requires an explicit command after --");
  read_manifest(o.source, o.manifest_path);
  const std::string stage = make_temp_dir("ext-package-build-");
  struct Cleanup {
    std::string d;
    ~Cleanup() { remove_all(d); }
  } cleanup{stage};
  Budget budget;
  budget.source = true;
  budget.copy(o.source, stage, ".");

  const std::string program = command[0].find('/') != std::string::npos && command[0][0] != '/'
                                  ? join_path(stage, command[0])
                                  : find_executable(command[0]);
  std::vector<std::string> env;
  const std::set<std::string> drop{"GOWORK", "GOOS", "GOARCH", "EXT_PACKAGE_OS", "EXT_PACKAGE_ARCH"};
  for (char** e = environ; e && *e; ++e) {
    const std::string entry = *e;
    if (!drop.count(entry.substr(0, entry.find('=')))) env.push_back(entry);
  }
  for (const std::string& add : {std::string("GOWORK=off"), "GOOS=" + o.os, "GOARCH=" + o.arch,
                                 "EXT_PACKAGE_OS=" + o.os, "EXT_PACKAGE_ARCH=" + o.arch}) {
    env.push_back(add);
  }
  std::vector<char*> envp;
  for (std::string& e : env) envp.push_back(e.data());
  envp.push_back(nullptr);
  std::vector<std::string> argv_strings = command;
  std::vector<char*> argv;
  for (std::string& a : argv_strings) argv.push_back(a.data());
  argv.push_back(nullptr);

  int output[2], status_pipe[2];
  if (pipe(output) != 0 || pipe(status_pipe) != 0) fail_errno("pipe", "");
  fcntl(status_pipe[1], F_SETFD, FD_CLOEXEC);
  const pid_t pid = fork();
  if (pid < 0) fail_errno("fork", "");
  if (pid == 0) {
    setpgid(0, 0);
    if (chdir(stage.c_str()) != 0) {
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
    execve(program.c_str(), argv.data(), envp.data());
    const int e = errno;
    (void)!write(status_pipe[1], &e, sizeof e);
    _exit(127);
  }
  setpgid(pid, pid);
  close(output[1]);
  close(status_pipe[1]);
  std::string log;
  bool truncated = false;
  bool timed_out = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kBuildTimeoutSeconds);
  for (;;) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (left <= 0) {
      timed_out = true;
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
    const std::size_t room = log.size() < kMaxBuildLog ? kMaxBuildLog - log.size() : 0;
    log.append(buffer, std::min<std::size_t>(room, static_cast<std::size_t>(n)));
    truncated = truncated || static_cast<std::size_t>(n) > room;
  }
  (void)truncated;
  close(output[0]);
  int exec_errno = 0;
  const ssize_t got = read(status_pipe[0], &exec_errno, sizeof exec_errno);
  close(status_pipe[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  kill(-pid, SIGKILL);  // nothing a build started outlives it
  if (got == static_cast<ssize_t>(sizeof exec_errno)) {
    fail("package build: fork/exec " + program + ": " + go_errno(exec_errno) + "\n" + log);
  }
  if (timed_out || WIFSIGNALED(status)) {
    fail("package build: signal: killed\n" + log);
  }
  if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
    fail("package build: exit status " + std::to_string(WEXITSTATUS(status)) + "\n" + log);
  }
  o.source = stage;
  pack(o);
}

// ---- sealing one executable ----

std::string seal_usage() {
  return "Usage of ext package pack:\n  -arch string\n    \ttarget architecture (default: current)\n"
         "  -binary string\n    \tcompiled guest executable\n  -descriptor string\n    \tguest descriptor JSON\n"
         "  -manifest string\n    \toutput package-relative manifest path (default \"ext.json\")\n"
         "  -os string\n    \ttarget operating system (default: current)\n"
         "  -output string\n    \tnew sealed package directory\n  -protocol string\n    \tdeclared contract/version\n";
}

void seal_executable(const Args& args, Streams& io, int* code) {
  std::string descriptor_path, protocol, binary, output, os = platform_os(), arch = platform_arch(), manifest_path = "ext.json";
  bool os_given = false, arch_given = false;
  std::size_t i = 0;
  for (; i < args.size(); ++i) {
    std::string a = args[i];
    if (a == "--") {
      ++i;
      break;
    }
    const std::size_t dashes = a.rfind("--", 0) == 0 ? 2 : 1;
    std::string name = a.substr(dashes), value;
    const std::size_t eq = name.find('=');
    const bool inline_value = eq != std::string::npos;
    if (inline_value) {
      value = name.substr(eq + 1);
      name = name.substr(0, eq);
    }
    std::string* target = name == "descriptor" ? &descriptor_path
                          : name == "manifest" ? &manifest_path
                          : name == "protocol" ? &protocol
                          : name == "binary"   ? &binary
                          : name == "output"   ? &output
                          : name == "os"       ? &os
                          : name == "arch"     ? &arch
                                               : nullptr;
    if (a.size() < 2 || a[0] != '-') break;  // an operand: flag parsing stops, then NArg != 0
    if (!target) {
      io.err << "flag provided but not defined: -" << name << '\n' << seal_usage();
      *code = 2;
      return;
    }
    if (!inline_value) {
      if (i + 1 >= args.size()) {
        io.err << "flag needs an argument: -" << name << '\n' << seal_usage();
        *code = 2;
        return;
      }
      value = args[++i];
    }
    *target = value;
    os_given = os_given || name == "os";
    arch_given = arch_given || name == "arch";
  }
  (void)os_given;
  (void)arch_given;
  if (i < args.size() || descriptor_path.empty() || protocol.empty() || binary.empty() || output.empty()) {
    io.err << "ext: package pack requires --descriptor, --protocol, --binary and --output\n";
    *code = 2;
    return;
  }
  Json descriptor;
  try {
    std::optional<std::string> text = read_file(descriptor_path);
    if (!text) {
      io.err << "open " << descriptor_path << ": no such file or directory\n";
      *code = 1;
      return;
    }
    if (text->size() > (1u << 20)) fail("package descriptor exceeds 1 MiB");
    descriptor = Json::parse(*text);
    // Decoded as Go decodes a plugin.Descriptor: unknown fields are refused. Whether it is
    // valid is the engine's to say, when the sealed manifest is validated.
    if (descriptor.is_object()) {
      for (const auto& [key, v] : descriptor.as_object()) {
        (void)v;
        if (key != "apiVersion" && key != "identity" && key != "contracts" && key != "reverse") {
          fail("json: unknown field \"" + key + "\"");
        }
      }
    }
  } catch (const std::exception& e) {
    io.err << "ext: invalid package descriptor: " << e.what() << '\n';
    *code = 1;
    return;
  }
  try {
    bool declared = false;
    for (const Json& c : descriptor["contracts"].as_array()) {
      declared = declared || c["name"].str() + "/" + c["version"].str() == protocol;
    }
    if (!declared) fail("invalid plugin contract");
    struct stat st;
    if (lstat(binary.c_str(), &st) != 0) fail_errno("lstat", binary);
    if (!S_ISREG(st.st_mode)) fail("invalid plugin contract");
    if (lstat(output.c_str(), &st) == 0) fail("invalid plugin contract: output directory exists");
    if (errno != ENOENT) fail_errno("lstat", output);
    const fs::path parent = fs::path(output).parent_path().empty() ? fs::path(".") : fs::path(output).parent_path();
    std::error_code ec;
    fs::create_directories(parent, ec);
    if (ec) fail("create " + parent.string() + ": " + ec.message());
    const std::string staging = make_temp_dir(".ext-package-", parent.string());
    struct Cleanup {
      std::string d;
      ~Cleanup() { remove_all(d); }
    } cleanup{staging};
    const std::string name = os == "windows" ? "provider.exe" : "provider";
    copy_new_file(binary, join_path(staging, name), static_cast<std::uint64_t>(kMaxArtifactBytes));
    chmod(join_path(staging, name).c_str(), 0700);
    Json digest_in = Json::object();
    digest_in.set("root", staging).set("path", name).set("tree", false);
    const std::string digest = library_call("artifact_digest", digest_in).str();
    Json manifest = Json::object();
    Json identity = descriptor["identity"];
    identity.set("revision", digest);
    Json artifact = Json::object();
    artifact.set("name", "main").set("path", name).set("sha256", digest).set("os", os).set("arch", arch);
    Json entry = Json::object();
    Json protocols = Json::array();
    protocols.push(protocol);
    entry.set("name", "main").set("runtime", "argv").set("artifact", "main").set("protocols", protocols);
    Json artifacts = Json::array(), entrypoints = Json::array();
    artifacts.push(artifact);
    entrypoints.push(entry);
    manifest.set("apiVersion", "ext.io/v1")
        .set("artifacts", artifacts)
        .set("entrypoints", entrypoints)
        .set("identity", identity)
        .set("contracts", descriptor["contracts"]);
    if (descriptor["reverse"].is_array()) manifest.set("reverse", descriptor["reverse"]);
    const Json wire = manifest_wire(manifest);
    library_call("package.validate", wire);
    const std::string path = join_path(staging, manifest_path);
    if (!safe_archive_path(manifest_path)) fail("invalid plugin contract");
    fs::create_directories(fs::path(path).parent_path(), ec);
    write_atomic(path, wire.dump_indent_go() + "\n");
    chmod(path.c_str(), 0600);
    if (rename(staging.c_str(), output.c_str()) != 0) fail_errno("rename", output);
    io.out << "packed " << identity["id"].str() << " in " << output << '\n';
    *code = 0;
  } catch (const std::exception& e) {
    io.err << "ext: package pack: " << e.what() << '\n';
    *code = 1;
  }
}

// ---- command line ----

// The flags "ext package pack|build|test" take after the source directory, parsed as Go's
// flag package does: -x v, --x v or --x=v, stopping at the first operand or "--".
bool parse_flags(const std::string& sub, const Args& args, Options* o, Args* rest, Streams& io) {
  const std::string usage = "Usage of ext package " + sub +
                            ":\n  -arch string\n    \ttarget architecture (default \"" + o->arch +
                            "\")\n  -manifest string\n    \tpackage-relative manifest path (default \"ext.json\")\n"
                            "  -os string\n    \ttarget operating system (default \"" + o->os +
                            "\")\n  -output string\n    \tnew package ZIP\n";
  std::size_t i = 0;
  for (; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "--") {
      ++i;
      break;
    }
    if (a.size() < 2 || a[0] != '-') break;
    const std::size_t dashes = a[1] == '-' ? 2 : 1;
    std::string name = a.substr(dashes), value;
    const std::size_t eq = name.find('=');
    const bool inline_value = eq != std::string::npos;
    if (inline_value) {
      value = name.substr(eq + 1);
      name = name.substr(0, eq);
    }
    std::string* target = name == "manifest" ? &o->manifest_path
                          : name == "output" ? &o->output
                          : name == "os"     ? &o->os
                          : name == "arch"   ? &o->arch
                                             : nullptr;
    if (!target) {
      io.err << (name == "h" || name == "help" ? "" : "flag provided but not defined: -" + name + "\n") << usage;
      return false;
    }
    if (!inline_value) {
      if (i + 1 >= args.size()) {
        io.err << "flag needs an argument: -" << name << '\n' << usage;
        return false;
      }
      value = args[++i];
    }
    *target = value;
  }
  rest->assign(args.begin() + static_cast<std::ptrdiff_t>(i), args.end());
  return true;
}

}  // namespace

int Author::run(const std::string& sub, const Args& args, Streams& io) const {
#ifdef _WIN32
  io.err << "ext: package " << sub << " is not supported on Windows yet\n";
  return 1;
#else
  if (sub == "pack" && !args.empty() && args[0].rfind("--", 0) == 0) {
    int code = 0;
    seal_executable(args, io, &code);
    return code;
  }
  if (args.empty()) {
    io.err << "ext: package " << sub << " requires a directory or package ID\n";
    return 2;
  }
  if (sub == "doctor") {
    if (args.size() != 1) {
      io.err << "usage: ext package doctor <installed-id>\n";
      return 2;
    }
    try {
      const Installed p = store_.load(args[0]);
      const bool trusted = trust_.trusted(store_, p);
      auto fits = [](const Json& a) {
        return (a["os"].str().empty() || a["os"].str() == platform_os()) && (a["arch"].str().empty() || a["arch"].str() == platform_arch());
      };
      const Json& artifacts = p.manifest["artifacts"];
      const Json& entrypoints = p.manifest["entrypoints"];
      auto count = [](const Json& v) { return v.is_array() ? v.as_array().size() : 0; };
      // A package without artifacts has nothing platform-specific to run.
      bool compatible = count(artifacts) == 0 && count(entrypoints) == 0;
      if (count(entrypoints) == 0) {
        for (const Json& a : artifacts.as_array()) compatible = compatible || fits(a);
      }
      for (const Json& e : entrypoints.is_array() ? entrypoints.as_array() : Json::Array{}) {
        for (const Json& a : artifacts.as_array()) {
          if (a["name"].str() == e["artifact"].str() && fits(a)) compatible = true;
        }
      }
      io.out << "package " << p.name() << ": integrity=valid trusted=" << (trusted ? "true" : "false")
             << " target-compatible=" << (compatible ? "true" : "false") << " contracts=" << count(p.manifest["contracts"])
             << " (no guest executed)\n";
      return trusted && compatible ? 0 : 1;
    } catch (const EngineError& e) {
      io.err << (e.code == "not_found" ? "plugin package not installed" : e.what()) << '\n';
      return 1;
    } catch (const std::exception& e) {
      io.err << e.what() << '\n';
      return 1;
    }
  }
  Options o;
  o.source = args[0];
  o.os = platform_os();
  o.arch = platform_arch();
  Args rest;
  if (!parse_flags(sub, Args(args.begin() + 1, args.end()), &o, &rest, io)) return 2;
  if (sub != "build" && !rest.empty()) {
    io.err << "unexpected package arguments\n";
    return 2;
  }
  if ((sub == "pack" || sub == "build") && o.output.empty()) {
    io.err << "ext: --output is required\n";
    return 2;
  }
  try {
    if (sub == "pack") {
      pack(o);
    } else if (sub == "build") {
      build(o, rest);
    } else {
      Prepared p = prepare(o);
      remove_all(p.staging);
      io.out << "package " << p.manifest["identity"]["id"].str() << ": manifest and declared artifacts valid for " << o.os
             << '/' << o.arch << " (no guest executed)\n";
      return 0;
    }
  } catch (const std::exception& e) {
    io.err << "ext: package " << sub << ": " << e.what() << '\n';
    return 1;
  }
  io.out << (sub == "build" ? "built" : "packed") << " package " << o.output << '\n';
  return 0;
#endif
}

}  // namespace ext
