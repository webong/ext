#include "platform.hpp"
#include "command_graph.hpp"
#include "fsutil.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <ostream>
#include <thread>

#include "engine.hpp"
#include "home.hpp"
#include "lock.hpp"
#include "nativelib.hpp"
#include "plan.hpp"

namespace ext {

namespace {

constexpr int kDefaultTimeoutMs = 10 * 60 * 1000;
constexpr int kOutputEventsPerSecond = 10000;
constexpr int kOutputBytesPerSecond = 16 << 20;

std::atomic<bool> g_interrupted{false};
void on_interrupt(int) { g_interrupted = true; }

// A handle the child writes to. When the stream is the process's own, it passes
// straight through with no buffering and no protocol; an embedding caller's
// stream is fed from a pipe.
class OutputFd {
 public:
  OutputFd(int own_fd, std::ostream& sink, std::mutex& mu) {
    if (own_fd >= 0) {
      handle_ = native_handle(own_fd);
      if (handle_ == -1) throw std::runtime_error("cannot use a standard stream for command output");
      return;
    }
    Pipe pipe;
    if (!make_pipe(&pipe)) throw std::runtime_error("cannot create a pipe for command output");
    handle_ = pipe.write;
    const NativeHandle read_end = pipe.read;
    pump_ = std::thread([read_end, &sink, &mu] {
      char buf[8192];
      for (;;) {
        const std::int64_t n = read_native(read_end, buf, sizeof buf);
        if (n <= 0) break;
        std::lock_guard<std::mutex> lock(mu);
        sink.write(buf, static_cast<std::streamsize>(n));
        sink.flush();
      }
      close_native(read_end);
    });
    owned_ = true;
  }
  ~OutputFd() {
    if (owned_) {
      close_native(handle_);
      if (pump_.joinable()) pump_.join();
    }
  }
  OutputFd(const OutputFd&) = delete;
  OutputFd& operator=(const OutputFd&) = delete;
  NativeHandle handle() const { return handle_; }

 private:
  NativeHandle handle_ = -1;
  bool owned_ = false;
  std::thread pump_;
};

// Where the libraries the guests load are (see nativelib.hpp). A library that cannot be had is left out:
// the guest is then given no path to it, and says so itself when it needs one.
std::string shared_engine_path() {
  std::string why;
  std::optional<std::string> path = resolve_native_library(kPluginLib, &why);
  if (!path && !why.empty() && why.find("pins no release") == std::string::npos) {
    std::cerr << "ext: " << kPluginLib.name << " unavailable: " << why << '\n';
  }
  return path.value_or("");
}

// A package whose entrypoint declares the socket transport is started on the command socket, so
// the program keeps its own standard streams; any other speaks the protocol on them.
bool entrypoint_takes_socket(const Json& manifest) {
  const Json* entrypoints = manifest.find("entrypoints");
  if (!entrypoints || !entrypoints->is_array()) return false;
  for (const Json& e : entrypoints->as_array()) {
    const Json* transport = e.find("transport");
    if (transport && transport->str() == "socket") return true;
  }
  return false;
}

std::string ledger_library_path(const std::string&) {
  std::string why;
  std::optional<std::string> path = resolve_native_library(kLedgerLib, &why);
  if (!path && !why.empty() && why.find("pins no release") == std::string::npos) {
    std::cerr << "ext: " << kLedgerLib.name << " unavailable: " << why << '\n';
  }
  return path.value_or("");
}

// Agenda is optional: only a program that runs workflows (CTX's approved actions) opens it, so a
// missing copy is not reported here; the program reports it when it needs one.
std::string agenda_library_path() {
  return resolve_native_library(kAgendaLib).value_or("");
}

Json command_environment(const Installed& p, const std::string& engine_path, const std::string& ledger_path) {
  std::map<std::string, std::string> env;
  for (char** e = environment_strings(); e && *e; ++e) {
    std::string item = *e;
    std::size_t eq = item.find('=');
    if (eq == std::string::npos) continue;
    std::string key = item.substr(0, eq);
    if (key.rfind("EXT_COMMAND_", 0) == 0) continue;
    env[key] = item.substr(eq + 1);
  }
  if (!engine_path.empty()) env["EXT_PLEDGE_LIBRARY"] = engine_path;
  if (env["EXT_LEDGER_LIBRARY"].empty() && !ledger_path.empty()) env["EXT_LEDGER_LIBRARY"] = ledger_path;
  if (env["EXT_AGENDA_LIBRARY"].empty()) {
    if (const std::string agenda = agenda_library_path(); !agenda.empty()) env["EXT_AGENDA_LIBRARY"] = agenda;
  }
  env["EXT_COMMAND_ID"] = p.name();
  env["EXT_COMMAND_REVISION"] = p.revision();
  env["EXT_COMMAND_VERSION"] = p.version();
  // Where the host is, for a program that starts it again (a product that re-enters `ext`).
  env["EXT_HOST_EXECUTABLE"] = executable_path();
  Json out = Json::array();
  for (const auto& [k, v] : env) out.push(k + "=" + v);
  return out;
}

std::string current_dir() {
  std::error_code ec;
  const std::string cwd = std::filesystem::current_path(ec).string();
  return ec || cwd.empty() ? "." : cwd;
}

Json contract_ref() {
  Json c = Json::object();
  c.set("name", "ext.command").set("version", "v1");
  return c;
}

}  // namespace

std::vector<int> command_fds(const Args& args, const std::vector<std::string>& flags) {
  std::vector<int> out;
  if (flags.empty()) return out;
  auto allowed = [&](const std::string& f) {
    for (const auto& a : flags) {
      if (a == f) return true;
    }
    return false;
  };
  for (std::size_t i = 0; i < args.size(); ++i) {
    std::string flag = args[i], value;
    bool inline_value = false;
    std::size_t eq = flag.find('=');
    if (eq != std::string::npos) {
      value = flag.substr(eq + 1);
      flag = flag.substr(0, eq);
      inline_value = true;
    }
    if (!allowed(flag)) continue;
    if (!inline_value) {
      if (++i >= args.size()) throw std::runtime_error(flag + " needs a descriptor number");
      value = args[i];
    }
    char* end = nullptr;
    long n = std::strtol(value.c_str(), &end, 10);
    if (value.empty() || *end != '\0' || n < 3 || n > 64) {
      throw std::runtime_error(flag + " needs a descriptor from 3 to 64");
    }
    bool seen = false;
    for (int have : out) seen = seen || have == n;
    if (!seen) out.push_back(static_cast<int>(n));
  }
#ifdef _WIN32
  if (!out.empty()) throw std::runtime_error("inherited numeric descriptors are unavailable on Windows");
#endif
  return out;
}

int run_package_command(const CommandContext& ctx, const Installed& installed, const Declared& declared,
                        const Args& args, Streams& io) {
  const PackageStore& store = *ctx.store;
  std::mutex stream_mu;
  g_interrupted = false;
  SignalGuard interrupt({kInterruptSignal}, on_interrupt);

  std::optional<Object> graph;
  try {
    // The writer lock covers review and start only; replacing or revoking a
    // package applies to later invocations, never to the bytes already reviewed.
    PackageWriterLock lock(store.home());
    if (ctx.check_plan) check_invocation(store, installed.name());
    Installed current = store.load(installed.name());
    if (current.manifest.dump() != installed.manifest.dump()) {
      throw std::runtime_error("package changed after command discovery");
    }
    OutputFd out(io.out_fd, io.out, stream_mu);
    OutputFd err(io.err_fd, io.err, stream_mu);
    const NativeHandle null_fd = open_null_device();
    if (null_fd == -1) throw std::runtime_error("cannot open the null device");
    struct Close {
      NativeHandle fd;
      ~Close() { close_native(fd); }
    } close_null{null_fd};
    const std::vector<int> fds = command_fds(args, declared.fd_flags);

    const std::string engine_path = shared_engine_path();
    const std::string ledger_path = ledger_library_path(engine_path);
    const std::string cwd = current_dir();

    Object packages = store.open();
    // The engine accepts only manifest, directory and launch of each package.
    Json rows = Json::array();
    Json by_id = Json::object();
    const Json listing = packages.call("list");
    for (const Json& listed : listing.as_array()) {
      Json row = Json::object();
      row.set("manifest", listed["manifest"]).set("directory", listed["directory"]);
      Installed p;
      p.manifest = listed["manifest"];
      std::vector<Declared> declarations = declare(p);
      bool socket = entrypoint_takes_socket(p.manifest);
      for (const Declared& d : declarations) socket = socket || d.transport == "socket";
      const bool is_root = p.name() == installed.name();
      if (is_root) socket = declared.transport == "socket" || entrypoint_takes_socket(p.manifest);
      Json launch = Json::object();
      launch.set("kind", "process").set("working_directory", cwd);
      if (socket) {
        launch.set("kind", "command").set("environment", command_environment(p, engine_path, ledger_path));
        Json standard = Json::array();
        if (is_root) {
          standard.push(native_handle(io.in_fd >= 0 ? io.in_fd : 0)).push(out.handle()).push(err.handle());
        } else {
          standard.push(null_fd).push(err.handle()).push(err.handle());
        }
        launch.set("standard", standard);
        if (is_root && !fds.empty()) {
          Json extra = Json::array();
          for (int fd : fds) extra.push(fd);
          launch.set("extra_fds", extra);
        }
      }
      row.set("launch", launch);
      rows.push(std::move(row));
      by_id.set(p.name(), p.manifest);
    }
    const Json* root_manifest = by_id.find(installed.name());
    if (!root_manifest) throw std::runtime_error("provider " + installed.name() + " not found");

    Json config = Json::object();
    Json root = Json::object();
    root.set("identity", (*root_manifest)["identity"]).set("contract", contract_ref());
    config.set("packages", rows)
        .set("os", platform_os())
        .set("arch", platform_arch())
        .set("max_hosts", 128)
        .set("temp_root", temp_root())
        .set("root", root)
        .set("layout", PackageStore::layout());
    Json open_config = config;
    open_config.set("object", "execution_graph");
    graph.emplace(Object::open(open_config));

    std::mutex output_mu;
    std::string call_tag;
    EventPump pump(*graph, [&](const Json& event) -> Json {
      const std::string kind = event["kind"].str();
      if (kind == "reverse_authorize") {
        // C enforces the reviewed graph's declared route; a call with no parent
        // is not part of one.
        Json answer = Json::object();
        answer.set("allow", !event["data"]["request"]["parent"].str().empty());
        return answer;
      }
      if (kind == "progress") {
        const Json& data = event["data"];
        std::lock_guard<std::mutex> lock(output_mu);
        if (data["kind"].str() == "log") {
          (data["stream"].str() == "err" ? io.err : io.out) << data["text"].str();
        }
        if (data["dropped"].is_int() && data["dropped"].as_int() > 0) {
          io.err << "ext: " << data["dropped"].as_int() << " output events were dropped\n";
        }
      }
      return Json();
    });

    // A watcher turns the interrupt into the graph's close, which stops the
    // children and ends the call.
    std::atomic<bool> finished{false};
    std::thread watcher([&] {
      while (!finished) {
        if (g_interrupted) {
          graph->close();
          return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
    });
    struct Join {
      std::atomic<bool>& finished;
      std::thread& t;
      ~Join() {
        finished = true;
        if (t.joinable()) t.join();
      }
    } join_watcher{finished, watcher};

    struct CloseGraph {
      Object& g;
      ~CloseGraph() { g.close(); }
    } close_graph{*graph};

    Json plan = graph->call("plan");
    Json reviews = Json::array();
    std::vector<std::string> seen;
    for (const Json& node : plan["nodes"].as_array()) {
      const Json& identity = node["identity"];
      const std::string key = identity.dump();
      bool dup = false;
      for (const auto& s : seen) dup = dup || s == key;
      if (dup) continue;
      seen.push_back(key);
      const Json* manifest = by_id.find(identity["id"].str());
      if (!manifest || (*manifest)["identity"].dump() != key) {
        throw std::runtime_error("native plan package identity changed");
      }
      Installed p;
      p.manifest = *manifest;
      if (ctx.trust) {
        const std::string scope = p.name() == installed.name() ? std::string(kCommandScope) : Trust::package_scope(p);
        if (!ctx.trust->trusted_in(store, p, scope)) {
          throw std::runtime_error("package " + p.name() + " is not approved");
        }
      }
      Json review = Json::object();
      review.set("identity", identity).set("digest", store.digest(p.name()));
      reviews.push(review);
    }
    lock.release();  // never held while the command runs: a long command must not block installs
    Json start = Json::object();
    start.set("reviews", reviews).set("timeout_ms", 5000);
    graph->call("start", start);

    Json payload = Json::object();
    Json argv = Json::array();
    for (const std::string& a : args) argv.push(a);
    payload.set("command", declared.name).set("args", argv).set("dir", cwd);
    Json call = Json::object();
    call.set("contract", contract_ref()).set("operation", "run").set("payload", payload);
    Json input = Json::object();
    input.set("call", call).set("timeout_ms", kDefaultTimeoutMs);
    if (declared.transport != "socket") {
      Json progress = Json::object();
      progress.set("events_per_second", kOutputEventsPerSecond).set("bytes_per_second", kOutputBytesPerSecond);
      input.set("progress", progress).set("tag", "call-1");
    }

    Json result;
    try {
      result = graph->call("call", input);
    } catch (const std::exception& e) {
      // C retains the child and reaps it once. Keep a pipeline's exit status
      // (a reader that closed early) before the graph's close tears everything down.
      if (!g_interrupted) {
        auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (std::chrono::steady_clock::now() < until) {
          try {
            Json code = graph->call("process_exit");
            if (!code.is_int()) break;
            if (code.as_int() >= 0) {
              if (code.as_int() == 141) return 141;
              break;
            }
          } catch (...) {
            break;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
      }
      io.err << "ext: " << declared.name << ": " << e.what() << '\n';
      return 1;
    }
    pump.fence();
    if (result.find("error") && !result["error"].is_null()) {
      // The error's stable code leads, as it does for every error a program returns.
      const std::string code = result["error"]["code"].is_string() ? result["error"]["code"].str() : std::string();
      io.err << "ext: " << declared.name << ": " << (code.empty() ? "" : code + ": ") << result["error"]["message"].str() << '\n';
      return 1;
    }
    const Json& exit_code = result["payload"]["exit"];
    graph->close();
    pump.stop();
    return exit_code.is_int() ? static_cast<int>(exit_code.as_int()) : 0;
  } catch (const std::exception& e) {
    io.err << "ext: " << declared.name << ": " << e.what() << '\n';
    return 1;
  }
}

}  // namespace ext
