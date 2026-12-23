#include "privilege.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sstream>

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <os/log.h>
#else
#include <syslog.h>
#endif
#endif

#include "fsutil.hpp"
#include "home.hpp"
#include "sha256.hpp"

namespace ext {

namespace {

bool is_executable_file(const std::string& path) {
#ifdef _WIN32
  (void)path;
  return false;
#else
  struct stat st {};
  return !path.empty() && ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
         ::access(path.c_str(), X_OK) == 0;
#endif
}

bool process_has_tty() {
#ifdef _WIN32
  return false;
#else
  if (::isatty(STDIN_FILENO)) return true;
  int fd = ::open("/dev/tty", O_RDWR | O_CLOEXEC);
  if (fd >= 0) {
    ::close(fd);
    return true;
  }
  return false;
#endif
}

std::string current_os_user() {
#ifdef _WIN32
  const char* u = std::getenv("USERNAME");
  return (u && *u) ? std::string(u) : "unknown";
#else
  if (struct passwd* pw = ::getpwuid(::geteuid()); pw && pw->pw_name && *pw->pw_name) {
    return pw->pw_name;
  }
  const char* u = std::getenv("USER");
  return (u && *u) ? std::string(u) : "unknown";
#endif
}

std::string now_rfc3339() {
  const std::time_t t = std::time(nullptr);
  std::tm gm{};
#ifdef _WIN32
  gmtime_s(&gm, &t);
#else
  gmtime_r(&t, &gm);
#endif
  char buf[80];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                gm.tm_year + 1900, gm.tm_mon + 1, gm.tm_mday,
                gm.tm_hour, gm.tm_min, gm.tm_sec);
  return buf;
}

std::string arguments_digest(const std::vector<std::string>& args) {
  Json arr = Json::array();
  for (const std::string& a : args) arr.push(Json(a));
  return sha256_hex(arr.dump());
}

// Resolves the executable artifact path and expected SHA-256 from the manifest.
bool resolve_artifact(const Installed& p, const std::string& requested_name,
                      std::string* rel_path, std::string* expected_sha) {
  std::string name = requested_name;
  if (name.empty()) {
    const Json& eps = p.manifest["entrypoints"];
    if (eps.is_array() && !eps.as_array().empty()) {
      name = eps.as_array()[0]["artifact"].str();
    }
  }
  const Json& artifacts = p.manifest["artifacts"];
  if (!artifacts.is_array()) return false;
  for (const Json& a : artifacts.as_array()) {
    if (a["name"].str() == name && a["kind"].str() != "tree") {
      *rel_path = a["path"].str();
      *expected_sha = a["sha256"].str();
      return !rel_path->empty() && expected_sha->size() == 64;
    }
  }
  return false;
}

std::vector<std::string> build_narrow_env(const std::vector<std::string>& caller_allowlist) {
  std::vector<std::string> env;
  static const char* const kBaseVars[] = {"PATH", "HOME", "TERM", "LANG", "LC_ALL"};
  for (const char* k : kBaseVars) {
    if (const char* v = std::getenv(k); v && *v) {
      env.push_back(std::string(k) + "=" + v);
    }
  }
  for (const std::string& kv : caller_allowlist) {
    if (kv.find('=') != std::string::npos) env.push_back(kv);
  }
  return env;
}

#ifndef _WIN32
ElevatorExecOutcome run_posix_elevator(const ElevatorChoice& choice, const std::string& executable,
                                       const std::vector<std::string>& args,
                                       const std::vector<std::string>& env, int timeout_ms) {
  ElevatorExecOutcome out;
  std::vector<std::string> argv_str = build_elevated_argv(choice, executable, args);
  int out_pipe[2]{-1, -1}, err_pipe[2]{-1, -1};
  if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
    if (out_pipe[0] >= 0) { ::close(out_pipe[0]); ::close(out_pipe[1]); }
    out.result_code = "error";
    return out;
  }
  ::fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(out_pipe[1], F_SETFD, FD_CLOEXEC);
  ::fcntl(err_pipe[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(err_pipe[1], F_SETFD, FD_CLOEXEC);

  pid_t pid = ::fork();
  if (pid < 0) {
    ::close(out_pipe[0]); ::close(out_pipe[1]);
    ::close(err_pipe[0]); ::close(err_pipe[1]);
    out.result_code = "error";
    return out;
  }
  if (pid == 0) {
    ::dup2(out_pipe[1], STDOUT_FILENO);
    ::dup2(err_pipe[1], STDERR_FILENO);
    ::close(out_pipe[0]); ::close(out_pipe[1]);
    ::close(err_pipe[0]); ::close(err_pipe[1]);
    std::vector<char*> argv;
    argv.reserve(argv_str.size() + 1);
    for (std::string& s : argv_str) argv.push_back(s.data());
    argv.push_back(nullptr);
    std::vector<char*> envp;
    envp.reserve(env.size() + 1);
    std::vector<std::string> env_copy = env;
    for (std::string& s : env_copy) envp.push_back(s.data());
    envp.push_back(nullptr);
    ::execve(argv[0], argv.data(), envp.data());
    _exit(127);
  }
  ::close(out_pipe[1]);
  ::close(err_pipe[1]);
  ::fcntl(out_pipe[0], F_SETFL, O_NONBLOCK);
  ::fcntl(err_pipe[0], F_SETFL, O_NONBLOCK);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 300000);
  bool out_open = true, err_open = true, timed_out = false;
  char buf[4096];
  while (out_open || err_open) {
    auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      timed_out = true;
      ::kill(pid, SIGKILL);
      break;
    }
    int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
    struct pollfd pfds[2];
    nfds_t nfds = 0;
    if (out_open) pfds[nfds++] = {out_pipe[0], POLLIN, 0};
    if (err_open) pfds[nfds++] = {err_pipe[0], POLLIN, 0};
    int pr = ::poll(pfds, nfds, rem);
    if (pr <= 0) continue;
    for (nfds_t i = 0; i < nfds; i++) {
      if (!(pfds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
      ssize_t n = ::read(pfds[i].fd, buf, sizeof(buf));
      if (n > 0) {
        std::string& dst = (pfds[i].fd == out_pipe[0]) ? out.stdout_text : out.stderr_text;
        if (dst.size() < (4u << 20)) dst.append(buf, static_cast<std::size_t>(n));
      } else if (n == 0) {
        if (pfds[i].fd == out_pipe[0]) out_open = false;
        else err_open = false;
      }
    }
  }
  ::close(out_pipe[0]);
  ::close(err_pipe[0]);

  int status = 0;
  ::waitpid(pid, &status, 0);
  if (timed_out) {
    out.result_code = "timeout";
    out.exit_status = -1;
    return out;
  }
  if (WIFEXITED(status)) {
    out.exit_status = WEXITSTATUS(status);
    if (out.exit_status == 0) {
      out.result_code = "ok";
    } else if (choice.kind == ElevatorKind::Pkexec && (out.exit_status == 126 || out.exit_status == 127)) {
      out.result_code = "declined";
    } else {
      out.result_code = "failed";
    }
  } else {
    out.exit_status = -1;
    out.result_code = "failed";
  }
  return out;
}
#endif

}  // namespace

ElevatorChoice select_posix_elevator(bool has_tty, const std::string& sudo_path,
                                     const std::string& pkexec_path) {
#ifdef __APPLE__
  (void)pkexec_path;
  if (has_tty && is_executable_file(sudo_path)) {
    return {ElevatorKind::Sudo, sudo_path, ""};
  }
  return {ElevatorKind::None, "", "permission"};
#elif defined(__linux__)
  if (is_executable_file(pkexec_path)) {
    return {ElevatorKind::Pkexec, pkexec_path, ""};
  }
  if (has_tty && is_executable_file(sudo_path)) {
    return {ElevatorKind::Sudo, sudo_path, ""};
  }
  return {ElevatorKind::None, "", "permission"};
#else
  (void)has_tty;
  (void)sudo_path;
  (void)pkexec_path;
  return {ElevatorKind::None, "", "permission"};
#endif
}

std::vector<std::string> build_elevated_argv(const ElevatorChoice& choice, const std::string& executable,
                                             const std::vector<std::string>& args) {
  std::vector<std::string> argv;
  if (choice.kind == ElevatorKind::Sudo) {
    argv.push_back(choice.program);
    argv.push_back("-k");  // Never reuse cached sudo credentials; OS prompts every time.
    argv.push_back("--");
  } else if (choice.kind == ElevatorKind::Pkexec) {
    argv.push_back(choice.program);
    argv.push_back("--");
  } else {
    return argv;
  }
  argv.push_back(executable);
  for (const std::string& a : args) argv.push_back(a);
  return argv;
}

bool write_os_privilege_log(const std::string& intent_summary) {
#ifdef __APPLE__
  os_log_t log = os_log_create("app.xallet.ext", "privilege");
  os_log_with_type(log, OS_LOG_TYPE_DEFAULT, "%{public}s", intent_summary.c_str());
  return true;
#elif defined(__linux__)
  ::openlog("ext-privilege", LOG_PID, LOG_AUTHPRIV);
  ::syslog(LOG_NOTICE, "%s", intent_summary.c_str());
  ::closelog();
  return true;
#else
  (void)intent_summary;
  return false;
#endif
}

ElevatedResult run_elevated(const PackageStore& store, const Trust& trust, const Grants& grants,
                            LedgerObject& ledger, const ElevatedRequest& req, ElevatorRunner runner) {
  ElevatedResult res;
  if (req.call_id.empty() || req.package_id.empty() || req.operation.empty()) {
    res.result_code = "error";
    res.error = "call_id, package_id and operation are required";
    return res;
  }

  // 1. Verify package, trust, manifest declaration, and per-digest elevation grant.
  Installed p;
  std::string pkg_digest;
  try {
    p = store.load(req.package_id);
    pkg_digest = store.digest(req.package_id);
  } catch (const std::exception& e) {
    res.result_code = "denied";
    res.reason = "permission";
    res.error = e.what();
    return res;
  }
  if (!trust.trusted(store, p)) {
    res.result_code = "denied";
    res.reason = "permission";
    res.error = "package " + req.package_id + " is not trusted";
    return res;
  }
  if (!p.declares_elevated(req.operation)) {
    res.result_code = "denied";
    res.reason = "permission";
    res.error = "operation \"" + req.operation + "\" does not declare elevated privilege";
    return res;
  }
  if (!grants.granted(store, req.package_id, req.operation)) {
    res.result_code = "denied";
    res.reason = "permission";
    res.error = "no active elevation grant for " + req.package_id + " " + req.operation;
    return res;
  }

  // 2. Verify the sealed artifact digest immediately before escalation (Decision 4).
  std::string rel_path, expected_sha;
  if (!resolve_artifact(p, req.artifact_name, &rel_path, &expected_sha)) {
    res.result_code = "error";
    res.error = "executable artifact not found in manifest";
    return res;
  }
  try {
    Json d_in = Json::object();
    d_in.set("root", p.directory).set("path", rel_path).set("tree", false);
    const std::string actual_sha = library_call("artifact_digest", d_in).str();
    if (actual_sha != expected_sha) {
      res.result_code = "denied";
      res.reason = "permission";
      res.error = "artifact digest mismatch before escalation";
      return res;
    }
  } catch (const std::exception& e) {
    res.result_code = "error";
    res.error = e.what();
    return res;
  }
  const std::string executable = join_path(p.directory, rel_path);

  // 3. Select elevator when no host-supplied runner is given (Decisions 3 & 6).
  ElevatorChoice choice;
  if (!runner) {
    choice = select_posix_elevator(process_has_tty());
    if (choice.kind == ElevatorKind::None) {
      res.result_code = "denied";
      res.reason = "permission";
      res.error = "no OS elevation mechanism available (permission-denied)";
      return res;
    }
  }

  // 4. Write intent record to ext.privilege BEFORE asking the OS (Decision 5).
  // If the ledger write fails, refuse to run the operation.
  const std::string args_sha = arguments_digest(req.arguments);
  const std::string user = req.user.empty() ? current_os_user() : req.user;
  const std::string grant_ref = req.package_id + ":" + req.operation + ":" + pkg_digest;
  const std::string intent_time = now_rfc3339();
  Json intent = Json::object();
  intent.set("id", req.call_id)
      .set("package", req.package_id)
      .set("digest", pkg_digest)
      .set("operation", req.operation)
      .set("arguments_digest", args_sha)
      .set("grant", grant_ref)
      .set("user", user)
      .set("product", req.product.empty() ? "ext" : req.product)
      .set("time", intent_time);
  try {
    Json in = Json::object();
    in.set("intent", intent);
    ledger.call("privilege_record_intent", in);
  } catch (const std::exception& e) {
    res.result_code = "error";
    res.error = std::string("failed to record privilege intent in ledger: ") + e.what();
    return res;
  }

  // 5. Write intent to the OS log (Decision 9, best-effort).
  write_os_privilege_log("ext.privilege intent id=" + req.call_id + " package=" + req.package_id +
                         " operation=" + req.operation + " digest=" + pkg_digest +
                         " args_digest=" + args_sha + " user=" + user +
                         " product=" + (req.product.empty() ? "ext" : req.product));

  // 6. Escalate with narrow argv and allowlisted environment (Decisions 3 & 4).
  const std::vector<std::string> env = build_narrow_env(req.env_allowlist);
  const auto started = std::chrono::steady_clock::now();
  ElevatorExecOutcome exec_out;
  if (runner) {
    exec_out = runner(executable, req.arguments, env, req.timeout_ms);
  } else {
#ifndef _WIN32
    exec_out = run_posix_elevator(choice, executable, req.arguments, env, req.timeout_ms);
#else
    exec_out.result_code = "unsupported";
    exec_out.exit_status = -1;
#endif
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started).count();

  res.result_code = exec_out.result_code.empty() ? "error" : exec_out.result_code;
  res.exit_status = exec_out.exit_status;
  res.duration_ms = elapsed < 0 ? 0 : elapsed;
  res.stdout_text = std::move(exec_out.stdout_text);
  res.stderr_text = std::move(exec_out.stderr_text);

  // 7. Record outcome in ext.privilege (Decision 5, including declined prompts).
  Json outcome = Json::object();
  outcome.set("intent_id", req.call_id)
      .set("exit_status", static_cast<std::int64_t>(res.exit_status))
      .set("duration_ms", res.duration_ms)
      .set("result_code", res.result_code)
      .set("time", now_rfc3339());
  try {
    Json in = Json::object();
    in.set("outcome", outcome);
    ledger.call("privilege_record_outcome", in);
  } catch (const std::exception& e) {
    res.error = std::string("failed to record privilege outcome in ledger: ") + e.what();
  }
  return res;
}

}  // namespace ext
