#include "peer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cctype>
#include <ctime>
#include <map>
#include <regex>

#include "fsutil.hpp"
#include "home.hpp"
#include "ledger.hpp"

namespace ext {

namespace {

constexpr std::int64_t kCallLimitMs = 5000;
constexpr std::int64_t kCallMarginMs = 2000;

using Clock = std::chrono::steady_clock;

[[noreturn]] void raise(const std::string& code) {
  static const std::map<std::string, std::string> messages = {
      {"invalid", "invalid plugin contract"},          {"denied", "plugin admission denied"},
      {"mismatch", "plugin identity or contract mismatch"}, {"unsupported", "unsupported plugin operation"},
      {"closed", "plugin session closed"},             {"not_found", "no matching plugin"},
      {"ambiguous", "multiple matching plugins"},      {"timeout", "context deadline exceeded"},
      {"canceled", "context canceled"}};
  const auto it = messages.find(code);
  throw PeerError(code, it != messages.end() ? it->second : "native peer: " + code);
}

Json answer_payload(Json payload) {
  Json a = Json::object();
  a.set("payload", std::move(payload));
  return a;
}

Json answer_error(const std::string& code, const std::string& message) {
  Json e = Json::object();
  e.set("code", code).set("message", message);
  Json a = Json::object();
  a.set("error", e);
  return a;
}

// Forwards the ledger operations the peer object asks for to the shared file ledger.
Json directory_answer(const std::string& path, const Json& event) {
  const Json& data = event["data"];
  const std::string op = data["operation"].str();
  if (op != "peer_publish" && op != "peer_list" && op != "peer_withdraw") return answer_error("unsupported", "unsupported plugin operation");
  try {
    Json config = Json::object();
    config.set("object", "store").set("backend", "file").set("path", path);
    LedgerObject store = LedgerObject::open(config);
    Json input = data["input"].is_object() ? data["input"] : Json::object();
    return answer_payload(store.call(op, input));
  } catch (const LedgerError& e) {
    return answer_error(e.code, e.what());
  } catch (const std::exception& e) {
    return answer_error("failed", e.what());
  }
}

// RFC 3339 with an optional fraction and a Z or numeric offset, in unix milliseconds.
std::int64_t parse_deadline_ms(const std::string& text) {
  int y, mo, d, h, mi, s;
  int consumed = 0;
  if (std::sscanf(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &s, &consumed) != 6) {
    throw PeerError("invalid", "invalid plugin contract");
  }
  std::size_t i = static_cast<std::size_t>(consumed);
  std::int64_t millis = 0;
  if (i < text.size() && text[i] == '.') {
    ++i;
    int digits = 0;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
      if (digits < 3) millis = millis * 10 + (text[i] - '0');
      ++digits;
      ++i;
    }
    for (; digits < 3; ++digits) millis *= 10;
  }
  std::int64_t offset = 0;
  if (i < text.size() && (text[i] == '+' || text[i] == '-')) {
    int oh = 0, om = 0;
    if (std::sscanf(text.c_str() + i + 1, "%2d:%2d", &oh, &om) != 2) throw PeerError("invalid", "invalid plugin contract");
    offset = (oh * 60 + om) * 60 * (text[i] == '-' ? -1 : 1);
  }
  // Days from civil (proleptic Gregorian), so no time zone database is consulted.
  y -= mo <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153u * static_cast<unsigned>(mo + (mo > 2 ? -3 : 9)) + 2) / 5 + static_cast<unsigned>(d) - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const std::int64_t days = static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
  return ((days * 24 + h) * 60 + mi) * 60 * 1000 + static_cast<std::int64_t>(s) * 1000 - offset * 1000 + millis;
}

std::int64_t now_unix_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Polls the peer object until it is ready (when ready is wanted) or has finished.
Json await(Object& object, bool ready, Cancel cancel, const std::atomic<bool>* life, Clock::time_point limit) {
  for (;;) {
    Json status;
    try {
      status = object.call("status");
    } catch (const EngineError& e) {
      raise(e.code);
    }
    const std::string state = status["state"].str();
    if (state == "ready" && ready) return status;
    if (state == "done" || state == "closed" || state == "failed") {
      const std::string code = status["code"].str();
      if (!code.empty() && code != "ok") raise(code);
      return status;
    }
    if ((cancel && *cancel) || (life && !*life)) raise("canceled");
    if (Clock::now() > limit) raise("timeout");
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

}  // namespace

bool peers_supported() {
#if defined(__APPLE__) || defined(__linux__) || defined(_WIN32)
  return true;
#else
  return false;
#endif
}

Json Peer::manifest() const {
  Json m = Json::object();
  m.set("apiVersion", "ext.io/v1").set("kind", "package").set("identity", descriptor()["identity"]).set("contracts", descriptor()["contracts"]);
  if (descriptor().find("reverse")) m.set("reverse", descriptor()["reverse"]);
  return m;
}

bool Peer::valid() const {
  static const std::regex session_id("^[A-Za-z0-9][A-Za-z0-9._:+/-]{0,255}$");
  const Json& contracts = descriptor()["contracts"];
  const Json& reverse = descriptor()["reverse"];
  if (!contracts.is_array() || contracts.as_array().size() != 1) return false;
  if (reverse.is_array() && !reverse.as_array().empty()) return false;
  try {
    library_call("descriptor.validate", descriptor());
  } catch (const std::exception&) {
    return false;
  }
  return std::regex_match(session()["id"].str(), session_id) && !session()["namespace"].str().empty() &&
         !advertisement["socket"].str().empty() && advertisement["socket"].str()[0] == '/';
}

Directory::Directory(std::string ledger_path) : path_(absolute_path(ledger_path)) {}

Json Directory::exchange(const Json& config, Json input, std::int64_t deadline_ms, Cancel cancel) const {
  Json open = config;
  open.set("object", "peer");
  Object object = Object::open(open);
  const std::string path = path_;
  EventPump pump(
      object,
      [path](const Json& event) -> Json {
        if (event["kind"].str() != "peer_directory") return answer_error("denied", "peer host did not approve");
        return directory_answer(path, event);
      },
      true);
  struct Done {
    Object& o;
    EventPump& p;
    ~Done() {
      o.close();
      p.stop();
    }
  } done{object, pump};

  std::int64_t timeout = kCallLimitMs + kCallMarginMs;
  if (deadline_ms > 0) timeout = std::min<std::int64_t>(timeout, deadline_ms - now_unix_ms());
  if (timeout <= 0) raise("timeout");
  input.set("timeout_ms", std::max<std::int64_t>(1, timeout));
  try {
    object.call("start", input);
  } catch (const EngineError& e) {
    raise(e.code);
  }
  const auto limit = Clock::now() + std::chrono::milliseconds(timeout);
  Json status;
  try {
    status = await(object, false, cancel, nullptr, limit);
  } catch (const PeerError&) {
    try {
      object.call("stop");
    } catch (...) {
    }
    throw;
  }
  return status["result"];
}

std::vector<Peer> Directory::advertisements(Cancel cancel) const {
  Json input = Json::object();
  input.set("operation", "list");
  Json config = Json::object();
  config.set("mode", "directory");
  const Json wire = exchange(config, input, 0, cancel);
  std::vector<Peer> out;
  for (const Json& a : wire.is_array() ? wire.as_array() : Json::Array{}) {
    Peer p;
    p.advertisement = Json::object();
    p.advertisement.set("session", a["session"]).set("socket", a["socket"]).set("descriptor", a["descriptor"]);
    p.digest = a["binding_digest"].str();
    out.push_back(std::move(p));
  }
  return out;
}

Json Directory::handshake(const Peer& peer, Cancel cancel) const {
  if (!peer.valid() || peer.digest.empty()) throw PeerError("invalid", "invalid plugin contract");
  Json config = Json::object();
  config.set("mode", "client").set("advertisement", peer.advertisement).set("binding_digest", peer.digest);
  Json input = Json::object();
  input.set("operation", "descriptor");
  return exchange(config, input, 0, cancel);
}

Json Directory::invoke(const Peer& peer, const Json& request, Cancel cancel) const {
  if (!peer.valid() || peer.digest.empty()) throw PeerError("invalid", "invalid plugin contract");
  try {
    Json check = Json::object();
    check.set("descriptor", peer.descriptor()).set("request", request);
    library_call("request.validate", check);
  } catch (const EngineError& e) {
    raise(e.code);
  }
  const std::int64_t deadline = parse_deadline_ms(request["deadline"].str());
  Json config = Json::object();
  config.set("mode", "client").set("advertisement", peer.advertisement).set("binding_digest", peer.digest);
  Json input = Json::object();
  input.set("operation", "call").set("request", request);
  Json response = exchange(config, input, deadline, cancel);
  try {
    Json check = Json::object();
    check.set("response", response).set("requestID", request["id"]);
    library_call("response.validate", check);
  } catch (const EngineError& e) {
    raise(e.code);
  }
  return response;
}

std::unique_ptr<Publication> Directory::publish(const Json& descriptor, PublishOptions options, Cancel cancel) const {
  if (!options.invoke) raise("denied");
  if (cancel && *cancel) raise("canceled");
  std::unique_ptr<Publication> p(new Publication());
  Publication* self = p.get();
  const std::string path = path_;
  auto policy = [self](const std::function<void()>& fn) -> Json {
    if (!self->life_) return answer_error("canceled", "context canceled");
    try {
      if (fn) fn();
    } catch (const std::exception& e) {
      return answer_error("denied", e.what());
    }
    return answer_payload(Json());
  };
  auto handler = [self, path, policy, options](const Json& event) -> Json {
    const std::string kind = event["kind"].str();
    if (kind == "peer_directory") return directory_answer(path, event);
    if (kind == "peer_review") return policy(options.check_review);
    if (kind == "peer_renew") return policy(options.before_renew);
    if (kind == "peer_invoke") {
      if (!self->life_) return answer_error("canceled", "context canceled");
      const Json& data = event["data"];
      const std::int64_t deadline = data["deadline_ms"].is_number() ? data["deadline_ms"].as_int() : 0;
      if (deadline > 0 && deadline <= now_unix_ms()) return answer_error("timeout", "context deadline exceeded");
      try {
        Json response = options.invoke(data["request"], deadline);
        response.set("apiVersion", "ext.io.pc/v1").set("id", data["request"]["id"]);
        return answer_payload(response);
      } catch (const PeerError& e) {
        return answer_error(e.code, e.what());
      } catch (const std::exception& e) {
        return answer_error("failed", e.what());
      }
    }
    return answer_error("denied", "peer host did not approve");
  };

  Json config = Json::object();
  config.set("object", "peer").set("mode", "server").set("namespace", options.ns).set("descriptor", descriptor);
  if (!options.session_id.empty()) config.set("session_id", options.session_id);
  p->object_ = std::make_unique<Object>(Object::open(config));
  p->pump_ = std::make_unique<EventPump>(*p->object_, handler, true);
  auto fail = [&](const std::string& code) {
    p->life_ = false;
    p->object_->close();
    p->pump_->stop();
    raise(code);
  };
  try {
    p->object_->call("start");
  } catch (const EngineError& e) {
    fail(e.code);
  }
  Json ready;
  try {
    ready = await(*p->object_, true, cancel, &p->life_, Clock::now() + std::chrono::seconds(30));
  } catch (const PeerError& e) {
    fail(e.code);
  }
  p->session_ = ready["advertisement"]["session"];
  p->thread_ = std::thread([self, cancel] {
    Object& object = *self->object_;
    try {
      await(object, false, nullptr, &self->life_, Clock::time_point::max());
    } catch (const PeerError& e) {
      self->error_ = e.what();
      self->error_code_ = e.code;
    }
    if (!self->life_) {
      try {
        object.call("stop");
      } catch (...) {
      }
      try {
        await(object, false, nullptr, nullptr, Clock::now() + std::chrono::milliseconds(kCallLimitMs + kCallMarginMs));
        self->error_.clear();
        self->error_code_.clear();
      } catch (const PeerError& e) {
        self->error_ = e.what();
        self->error_code_ = e.code;
      }
    }
    (void)cancel;
  });
  return p;
}

Publication::~Publication() {
  life_ = false;
  std::lock_guard<std::mutex> lock(join_);
  if (thread_.joinable()) thread_.join();
  if (object_) object_->close();
  if (pump_) pump_->stop();
}

void Publication::wait() {
  {
    std::lock_guard<std::mutex> lock(join_);
    if (thread_.joinable()) thread_.join();
    if (object_) object_->close();
    if (pump_) pump_->stop();
  }
  if (!error_.empty()) throw PeerError(error_code_, error_);
}

void Publication::close() {
  life_ = false;
  wait();
}

std::vector<Peer> live_peers(const std::string& ledger_path, Cancel cancel) {
  if (!peers_supported()) return {};
  return Directory(ledger_path).advertisements(cancel);
}

}  // namespace ext
