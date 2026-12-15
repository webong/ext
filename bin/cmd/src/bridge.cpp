#include "bridge.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <ctime>
#include <deque>
#include <mutex>
#include <ostream>
#include <regex>
#include <thread>

#include "canonical.hpp"
#include "engine.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "sha256.hpp"

#ifndef _WIN32
#include <unistd.h>
#endif

namespace ext {

namespace {

constexpr std::size_t kMaxFrame = 24u << 20;
constexpr const char* kAPI = "ext.io.pc/v1";
constexpr int kStartTimeoutMs = 30000;

// The failures a bridge reports, by the text the Go ext prints for them. Anything else is
// reduced to a generic line, so a backend's own text never reaches the host.
enum class Failure { Invalid, Denied, Mismatch, Unsupported, Canceled, Deadline, Other };

struct BridgeError : std::runtime_error {
  explicit BridgeError(Failure f, const std::string& text = "") : std::runtime_error(text), failure(f) {}
  Failure failure;
};

const char* safe_text(Failure f) {
  switch (f) {
    case Failure::Invalid: return "invalid plugin contract";
    case Failure::Denied: return "plugin admission denied";
    case Failure::Mismatch: return "plugin identity or contract mismatch";
    case Failure::Unsupported: return "unsupported plugin operation";
    case Failure::Canceled: return "context canceled";
    case Failure::Deadline: return "context deadline exceeded";
    case Failure::Other: break;
  }
  return "transport or configuration failure";
}

[[noreturn]] void invalid() { throw BridgeError(Failure::Invalid); }

std::atomic<bool> g_interrupted{false};
void on_interrupt(int) { g_interrupted = true; }

// ---- configuration ----

void only_keys(const Json& object, std::initializer_list<const char*> allowed) {
  if (!object.is_object()) invalid();
  for (const auto& [key, value] : object.as_object()) {
    (void)value;
    if (std::find_if(allowed.begin(), allowed.end(), [&](const char* a) { return key == a; }) == allowed.end()) {
      invalid();
    }
  }
}

bool has_nul(const std::string& s) { return s.find('\0') != std::string::npos; }

struct Allow {
  Json identity;  // null: any
  std::string contract_name, contract_version, operation;
};

struct Config {
  std::string frontend;
  Json descriptor;
  std::vector<Allow> allow;
  // The jsonline backend: a process that speaks ext.io.pc/v1 on its standard streams.
  std::string executable, sha256;
  std::vector<std::string> arguments, environment;
  bool hashicorp_backend = false;
};

std::vector<std::string> strings_of(const Json& v, std::size_t max_items, std::size_t max_len) {
  std::vector<std::string> out;
  if (v.is_null()) return out;
  if (!v.is_array() || v.as_array().size() > max_items) invalid();
  for (const Json& s : v.as_array()) {
    if (!s.is_string() || s.as_string().size() > max_len || has_nul(s.as_string())) invalid();
    out.push_back(s.as_string());
  }
  return out;
}

Config parse_config(const std::string& text) {
  if (text.size() > kMaxFrame) invalid();
  Json doc;
  try {
    doc = Json::parse(text);
  } catch (const JsonError&) {
    invalid();
  }
  only_keys(doc, {"frontend", "jsonline", "apiVersion", "descriptor", "process", "allow"});
  Config c;
  if (doc["apiVersion"].str() != "ext.bridge/v1" || !doc["allow"].is_array() || doc["allow"].as_array().empty() ||
      doc["allow"].as_array().size() > 16384) {
    invalid();
  }
  c.descriptor = doc["descriptor"];
  try {
    library_call("descriptor.validate", c.descriptor);
  } catch (const EngineError&) {
    invalid();
  }
  for (const Json& a : doc["allow"].as_array()) {
    only_keys(a, {"identity", "contract", "operation"});
    only_keys(a["contract"], {"name", "version"});
    Allow allow;
    if (const Json* identity = a.find("identity"); identity && !identity->is_null()) {
      only_keys(*identity, {"id", "revision", "version"});
      allow.identity = *identity;
    }
    allow.contract_name = a["contract"]["name"].str();
    allow.contract_version = a["contract"]["version"].str();
    allow.operation = a["operation"].str();
    // The descriptor must offer every operation the policy would let through.
    Json requirement = Json::object();
    Json contract = Json::object();
    contract.set("name", allow.contract_name).set("version", allow.contract_version);
    requirement.set("contract", contract).set("operation", allow.operation);
    if (!allow.identity.is_null()) requirement.set("identity", allow.identity);
    Json candidates = Json::array();
    candidates.push(c.descriptor);
    Json in = Json::object();
    in.set("candidates", candidates).set("requirement", requirement);
    try {
      library_call("descriptor.select", in);
    } catch (const EngineError&) {
      // Reported as a generic failure, as the Go ext's wrapped not-found error is.
      throw BridgeError(Failure::Other);
    }
    c.allow.push_back(allow);
  }
  c.frontend = doc["frontend"].str();
  if (!c.frontend.empty() && c.frontend != "jsonline" && c.frontend != "hashicorp-grpc" &&
      c.frontend != "hashicorp-netrpc") {
    throw BridgeError(Failure::Unsupported);
  }
  const Json* jsonline = doc.find("jsonline");
  const Json* process = doc.find("process");
  if (jsonline && !jsonline->is_null()) {
    if (process && process->is_object()) {
      for (const auto& [key, value] : process->as_object()) {
        const bool empty = value.is_null() || (value.is_string() && value.as_string().empty()) ||
                           (value.is_array() && value.as_array().empty());
        if (!empty) invalid();
      }
    }
    only_keys(*jsonline, {"executable", "sha256", "arguments", "environment"});
    c.executable = (*jsonline)["executable"].str();
    c.sha256 = (*jsonline)["sha256"].str();
    static const std::regex hex64("^[0-9a-fA-F]{64}$");
    if (!std::regex_match(c.sha256, hex64) || c.executable.empty() || c.executable[0] != '/' ||
        c.executable.size() > 4096 || has_nul(c.executable)) {
      invalid();
    }
    c.arguments = strings_of((*jsonline)["arguments"], 256, 4096);
    c.environment = strings_of((*jsonline)["environment"], 256, 8192);
    std::vector<std::string> keys;
    for (const std::string& env : c.environment) {
      const std::size_t eq = env.find('=');
      if (eq == std::string::npos || eq == 0) invalid();
      const std::string key = env.substr(0, eq);
      if (std::find(keys.begin(), keys.end(), key) != keys.end()) invalid();
      keys.push_back(key);
    }
    std::transform(c.sha256.begin(), c.sha256.end(), c.sha256.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  } else {
    // A HashiCorp backend: validated as the Go ext does it, then refused at serve time.
    if (!process || !process->is_object()) invalid();
    only_keys(*process, {"executable", "sha256", "protocol", "arguments", "environment"});
    c.hashicorp_backend = true;
  }
  return c;
}

// ---- time ----

// RFC 3339 to milliseconds since the epoch; false when it is not one.
bool parse_rfc3339(const std::string& s, std::int64_t* ms) {
  static const std::regex re(
      R"(^(\d{4})-(\d{2})-(\d{2})[Tt](\d{2}):(\d{2}):(\d{2})(?:\.(\d+))?([Zz]|[+-]\d{2}:\d{2})$)");
  std::smatch m;
  if (!std::regex_match(s, m, re)) return false;
  const int year = std::stoi(m[1]), month = std::stoi(m[2]), day = std::stoi(m[3]);
  const int hour = std::stoi(m[4]), minute = std::stoi(m[5]), second = std::stoi(m[6]);
  if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) return false;
  // Days from civil (Howard Hinnant), independent of the process time zone.
  const int y = year - (month <= 2);
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + static_cast<unsigned>(day) - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const std::int64_t days = static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
  std::int64_t out = ((days * 24 + hour) * 60 + minute) * 60 + second;
  const std::string zone = m[8];
  if (zone != "Z" && zone != "z") {
    const int offset = (std::stoi(zone.substr(1, 2)) * 60 + std::stoi(zone.substr(4, 2))) * 60;
    out -= zone[0] == '-' ? -offset : offset;
  }
  out *= 1000;
  if (m[7].matched) {
    std::string frac = m[7];
    frac.resize(3, '0');
    out += std::stoi(frac.substr(0, 3));
  }
  *ms = out;
  return true;
}

std::int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// ---- frames ----

bool is_zero_identity(const Json& v) {
  if (v.is_null()) return true;
  only_keys(v, {"id", "revision", "version"});
  return v["id"].str().empty() && v["revision"].str().empty() && v["version"].str().empty();
}

bool same_identity(const Json& a, const Json& b) {
  return a["id"].str() == b["id"].str() && a["revision"].str() == b["revision"].str() &&
         a["version"].str() == b["version"].str();
}

// What a request must satisfy before domain admission: the selected descriptor.
bool request_matches(const Json& descriptor, const Json& r) {
  static const std::regex revision("^[A-Za-z0-9][A-Za-z0-9._:+/-]{0,255}$");
  if (r["apiVersion"].str() != kAPI || !std::regex_match(r["id"].str(), revision) || r["deadline"].str().empty()) {
    return false;
  }
  if (r["plugin"].is_null() || !same_identity(r["plugin"], descriptor["identity"])) return false;
  for (const Json& c : descriptor["contracts"].as_array()) {
    if (c["name"].str() != r["contract"]["name"].str() || c["version"].str() != r["contract"]["version"].str()) continue;
    for (const Json& op : c["operations"].as_array()) {
      if (op["name"].str() == r["operation"].str()) return op["surface"].str() == r["surface"].str();
    }
  }
  return false;
}

// ---- the relay ----

class Server {
 public:
  explicit Server(Config config) : config_(std::move(config)) {}
  int serve();

 private:
  void read_loop();
  bool allowed(const Json& request) const;
  void write_frame(const Json& frame);
  Json handle(const Json& request);

  Config config_;
  std::optional<Object> host_;

  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Json> requests_;
  bool gone_ = false;
  bool busy_ = false;
  std::optional<Failure> read_failure_;
  bool hello_ = false;
};

void Server::write_frame(const Json& frame) {
  std::string line = frame.dump_go();
  if (line.size() > kMaxFrame) invalid();
  line += '\n';
#ifndef _WIN32
  for (std::size_t off = 0; off < line.size();) {
    const ssize_t n = ::write(1, line.data() + off, line.size() - off);
    if (n < 0) {
      if (errno == EINTR) continue;
      throw BridgeError(Failure::Other);
    }
    off += static_cast<std::size_t>(n);
  }
#endif
}

void Server::read_loop() {
#ifndef _WIN32
  std::string buffer;
  char chunk[65536];
  auto finish = [&](std::optional<Failure> failure) {
    std::lock_guard<std::mutex> lock(mu_);
    gone_ = true;
    read_failure_ = failure;
    // A host that disconnects cancels the upstream work it started.
    if (busy_ && host_) host_->close();
    cv_.notify_all();
  };
  for (;;) {
    const ssize_t n = ::read(0, chunk, sizeof chunk);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      return finish(buffer.empty() ? std::nullopt : std::optional<Failure>(Failure::Other));
    }
    buffer.append(chunk, static_cast<std::size_t>(n));
    for (std::size_t nl; (nl = buffer.find('\n')) != std::string::npos;) {
      std::string line = buffer.substr(0, nl);
      buffer.erase(0, nl + 1);
      Json frame;
      try {
        frame = Json::parse(line);
        if (!frame.is_object()) invalid();
        // A bridge issues no reverse calls, so any other frame answers nothing.
        if (frame.find("frame")) return finish(Failure::Other);
        only_keys(frame, {"apiVersion", "id", "plugin", "contract", "operation", "surface", "deadline", "payload",
                          "progress", "parent"});
      } catch (const std::exception&) {
        return finish(Failure::Other);
      }
      std::lock_guard<std::mutex> lock(mu_);
      if (busy_) {
        gone_ = true;
        read_failure_ = Failure::Other;  // a request while a call is in flight
        if (host_) host_->close();
        cv_.notify_all();
        return;
      }
      busy_ = true;
      requests_.push_back(std::move(frame));
      cv_.notify_all();
    }
    if (buffer.size() > kMaxFrame) return finish(Failure::Invalid);
  }
#endif
}

bool Server::allowed(const Json& request) const {
  for (const Allow& a : config_.allow) {
    if (a.contract_name == request["contract"]["name"].str() &&
        a.contract_version == request["contract"]["version"].str() && a.operation == request["operation"].str() &&
        (a.identity.is_null() || same_identity(a.identity, request["plugin"]))) {
      return true;
    }
  }
  return false;
}

Json Server::handle(const Json& request) {
  const std::string id = request["id"].str();
  Json response = Json::object();
  response.set("apiVersion", kAPI).set("id", id);
  auto fail = [&](const std::string& code, const std::string& message) {
    Json error = Json::object();
    error.set("code", code).set("message", message);
    response.set("error", error);
    return response;
  };
  if (!hello_) {
    // The first frame must be the hello, and says nothing else.
    std::int64_t deadline = 0;
    const Json& contract_ref = request["contract"];
    const bool zero_contract = contract_ref.is_null() || (contract_ref["name"].str().empty() &&
                                                           contract_ref["version"].str().empty());
    const bool well_formed = request["apiVersion"].str() == kAPI && id == "hello" &&
                             request["operation"].str() == "session.hello" && is_zero_identity(request["plugin"]) &&
                             zero_contract && request["surface"].str().empty() && !request.find("payload") &&
                             request["progress"].is_null() && request["parent"].str().empty() &&
                             parse_rfc3339(request["deadline"].str(), &deadline);
    if (!well_formed) invalid();
    if (deadline <= now_ms()) throw BridgeError(Failure::Deadline);
    hello_ = true;
    response.set("payload", descriptor_wire(config_.descriptor));
    return response;
  }
  if (!request_matches(config_.descriptor, request)) {
    return fail("invalid_request", "request does not match selected contract");
  }
  std::int64_t deadline = 0;
  if (!parse_rfc3339(request["deadline"].str(), &deadline)) {
    return fail("invalid_request", "request does not match selected contract");
  }
  const std::int64_t timeout = deadline - now_ms();
  if (timeout <= 0) throw BridgeError(Failure::Deadline);
  if (!allowed(request)) return fail("permission_denied", "bridge operation denied");

  Json call = Json::object();
  Json contract = Json::object();
  contract.set("name", request["contract"]["name"]).set("version", request["contract"]["version"]);
  call.set("contract", contract).set("operation", request["operation"]);
  if (!request["surface"].str().empty()) call.set("surface", request["surface"]);
  if (const Json* payload = request.find("payload")) call.set("payload", *payload);
  Json input = Json::object();
  input.set("call", call).set("timeout_ms", timeout);
  Json result;
  try {
    result = host_->call("call", input);
  } catch (const EngineError& e) {
    if (e.code == "denied") return fail("permission_denied", "bridge operation denied");
    if (g_interrupted) throw BridgeError(Failure::Canceled);
    if (e.code == "timeout") throw BridgeError(Failure::Deadline);
    if (e.code == "closed" || e.code == "canceled") throw BridgeError(Failure::Canceled);
    throw BridgeError(Failure::Other);
  }
  if (const Json* error = result.find("error"); error && !error->is_null()) {
    Json copy = Json::object();
    copy.set("code", (*error)["code"]).set("message", (*error)["message"]);
    if ((*error)["retryAfterMilliseconds"].is_int() && (*error)["retryAfterMilliseconds"].as_int() != 0) {
      copy.set("retryAfterMilliseconds", (*error)["retryAfterMilliseconds"]);
    }
    response.set("error", copy);
    return response;
  }
  const Json* payload = result.find("payload");
  response.set("payload", payload && !payload->is_null() ? *payload : Json());
  return response;
}

int Server::serve() {
#ifdef _WIN32
  throw BridgeError(Failure::Unsupported);
#else
  // The reviewed executable's bytes are checked against the pin just before it runs.
  {
    std::string bytes;
    try {
      bytes = read_bounded(config_.executable, 1ull << 30);
    } catch (const std::exception&) {
      throw BridgeError(Failure::Denied);  // an executable that cannot be read is not admitted
    }
    if (sha256_hex(bytes) != config_.sha256) throw BridgeError(Failure::Denied);
  }
  Json arguments = Json::array(), environment = Json::array();
  for (const std::string& a : config_.arguments) arguments.push(a);
  for (const std::string& e : config_.environment) environment.push(e);
  Json backend = Json::object();
  backend.set("kind", "process")
      .set("executable", config_.executable)
      .set("arguments", arguments)
      .set("environment", environment);
  Json open = Json::object();
  open.set("object", "host")
      .set("descriptor", descriptor_wire(config_.descriptor))
      .set("backend", backend)
      .set("verify", "allow")
      .set("authorize", "allow");
  try {
    host_.emplace(Object::open(open));
  } catch (const EngineError&) {
    throw BridgeError(Failure::Other);
  }
  struct sigaction sa {};
  sa.sa_handler = on_interrupt;
  sigemptyset(&sa.sa_mask);
  struct sigaction previous {};
  sigaction(SIGINT, &sa, &previous);
  struct Restore {
    struct sigaction prev;
    ~Restore() { sigaction(SIGINT, &prev, nullptr); }
  } restore{previous};
  struct Close {
    Server& s;
    ~Close() {
      if (s.host_) s.host_->close();
    }
  } close_host{*this};

  try {
    Json start = Json::object();
    start.set("timeout_ms", kStartTimeoutMs);
    host_->call("start", start);
  } catch (const EngineError& e) {
    throw BridgeError(e.code == "mismatch" ? Failure::Mismatch : Failure::Other);
  }

  std::thread reader([this] { read_loop(); });
  reader.detach();
  // An interrupt closes the host, which ends a call in flight and its process.
  std::atomic<bool> serving{true};
  std::thread watcher([&] {
    while (serving) {
      if (g_interrupted) {
        host_->close();
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
  });
  struct Join {
    std::atomic<bool>& serving;
    std::thread& t;
    ~Join() {
      serving = false;
      if (t.joinable()) t.join();
    }
  } join_watcher{serving, watcher};
  for (;;) {
    Json request;
    {
      std::unique_lock<std::mutex> lock(mu_);
      while (requests_.empty() && !gone_ && !g_interrupted) cv_.wait_for(lock, std::chrono::milliseconds(50));
      if (g_interrupted) throw BridgeError(Failure::Canceled);
      if (requests_.empty()) break;
      request = std::move(requests_.front());
      requests_.pop_front();
    }
    Json response;
    try {
      response = handle(request);
    } catch (const BridgeError& e) {
      // A host that went away mid-call is not a failure of the bridge.
      std::lock_guard<std::mutex> lock(mu_);
      const bool cancelled = e.failure == Failure::Canceled || e.failure == Failure::Other;
      if (gone_ && !read_failure_ && cancelled && !g_interrupted) return 0;
      throw;
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      busy_ = false;  // before the response, so the next request is never early
    }
    write_frame(response);
  }
  std::lock_guard<std::mutex> lock(mu_);
  if (read_failure_) throw BridgeError(*read_failure_);
  return 0;
#endif
}

const char* kUsage = "Usage of ext bridge:\n  -config string\n    \treviewed bridge configuration (required)\n";

}  // namespace

int run_bridge(const Args& args, Streams& io) {
  try {
    std::string file;
    bool have_config = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
      std::string a = args[i];
      if (a == "-h" || a == "-help" || a == "--help") {
        io.err << kUsage;
        return 0;
      }
      if (a.size() > 1 && a[0] == '-') {
        const std::size_t dashes = a.size() > 2 && a[1] == '-' ? 2 : 1;
        std::string name = a.substr(dashes), value;
        const std::size_t eq = name.find('=');
        const bool inline_value = eq != std::string::npos;
        if (inline_value) {
          value = name.substr(eq + 1);
          name = name.substr(0, eq);
        }
        if (name == "config") {
          if (!inline_value) {
            if (i + 1 >= args.size()) {
              io.err << "flag needs an argument: -config\n" << kUsage;
              throw BridgeError(Failure::Other);
            }
            value = args[++i];
          }
          file = value;
          have_config = true;
          continue;
        }
        if (name == "watch-parent") throw BridgeError(Failure::Unsupported);
        io.err << "flag provided but not defined: -" << name << '\n' << kUsage;
        throw BridgeError(Failure::Other);
      }
      invalid();  // no positional arguments
    }
    if (!have_config || file.empty()) invalid();
    std::string text;
    try {
      text = read_bounded(absolute_path(file), kMaxFrame + 1);
    } catch (const std::exception&) {
      throw BridgeError(Failure::Other);
    }
    Config config = parse_config(text);
    if (config.frontend == "hashicorp-grpc" || config.frontend == "hashicorp-netrpc") {
      io.err << "ext bridge: stopped: the HashiCorp frontends are only available in the Go ext\n";
      return 1;
    }
    if (config.hashicorp_backend) {
      io.err << "ext bridge: stopped: HashiCorp backends are only available in the Go ext\n";
      return 1;
    }
    return Server(std::move(config)).serve();
  } catch (const BridgeError& e) {
    io.err << "ext bridge: stopped: " << safe_text(e.failure) << '\n';
    return 1;
  } catch (const std::exception&) {
    io.err << "ext bridge: stopped: " << safe_text(Failure::Other) << '\n';
    return 1;
  }
}

}  // namespace ext
