#include "engine.hpp"

#include <chrono>
#include <utility>

#include "ext_plugin_host.h"

namespace ext {

namespace {

[[noreturn]] void fail(int status, const std::string& context) {
  const char* name = ext_plugin_code_name(status);
  std::string code = name ? name : "unknown";
  throw EngineError(status, code, "ext_plugin " + context + ": " + code);
}

Json call_raw(std::uint64_t handle, const std::string& op, const Json& input) {
  const std::string in = input.dump();
  char* out = nullptr;
  std::size_t out_len = 0;
  int status = ext_plugin_call(handle, op.c_str(), in.data(), in.size(), &out, &out_len);
  if (status != EXT_PLUGIN_OK) fail(status, op);
  std::string text = out ? std::string(out, out_len) : std::string("null");
  if (out) ext_plugin_free(out);
  if (text.empty()) return Json();
  return Json::parse(text);
}

}  // namespace

Json library_call(const std::string& op, const Json& input) { return call_raw(0, op, input); }

Object Object::open(const Json& config) {
  const std::string text = config.dump();
  std::uint64_t handle = 0;
  int status = ext_plugin_open(text.data(), text.size(), &handle);
  if (status != EXT_PLUGIN_OK) {
    const Json* kind = config.find("object");
    fail(status, "open " + (kind ? kind->str() : std::string("object")));
  }
  return Object(handle);
}

Object::Object(Object&& other) noexcept : handle_(other.handle_.exchange(0)) {}

Object& Object::operator=(Object&& other) noexcept {
  if (this != &other) {
    close();
    handle_ = other.handle_.exchange(0);
  }
  return *this;
}

Object::~Object() { close(); }

Json Object::call(const std::string& op, const Json& input) {
  std::uint64_t h = handle_;
  if (h == 0) throw EngineError(EXT_PLUGIN_CLOSED, "closed", "ext_plugin " + op + ": closed");
  return call_raw(h, op, input);
}

void Object::close() {
  if (handle_ == 0) return;
  std::uint64_t h = handle_.exchange(0);
  if (h != 0) ext_plugin_close(h);
}

EventPump::EventPump(const Object& object, Handler handler, bool concurrent)
    : handle_(object.handle()), handler_(std::move(handler)), concurrent_(concurrent) {
  thread_ = std::thread([this] { loop(); });
}

EventPump::~EventPump() { stop(); }

void EventPump::stop() {
  stopping_ = true;
  if (thread_.joinable()) thread_.join();
  // Answers still being worked out finish before the handler's captures go away.
  std::unique_lock<std::mutex> lock(mu_);
  cv_.wait(lock, [&] { return active_ == 0; });
}

void EventPump::loop() {
  Json poll = Json::object();
  poll.set("timeout_ms", 250).set("max", 64);
  while (!stopping_) {
    Json events;
    try {
      events = call_raw(handle_, "events", poll);
    } catch (const EngineError& e) {
      if (e.code == "closed" || e.code == "not_found") break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    } catch (const std::exception&) {
      continue;
    }
    if (!events.is_array()) continue;
    for (const Json& event : events.as_array()) {
      const Json& ticket = event["ticket"];
      if (ticket.is_int() && ticket.as_int() != 0 && concurrent_) {
        // An event that asks may block for as long as a call it relays; it must not hold up the others.
        {
          std::lock_guard<std::mutex> lock(mu_);
          ++active_;
        }
        std::thread([this, event] {
          reply(event);
          std::lock_guard<std::mutex> lock(mu_);
          --active_;
          cv_.notify_all();
        }).detach();
      } else {
        reply(event);
      }
      const Json& seq = event["seq"];
      if (seq.is_int() && seq.as_int() > 0) {
        std::lock_guard<std::mutex> lock(mu_);
        if (static_cast<std::uint64_t>(seq.as_int()) > seen_) seen_ = static_cast<std::uint64_t>(seq.as_int());
        cv_.notify_all();
      }
    }
  }
  std::lock_guard<std::mutex> lock(mu_);
  done_ = true;
  cv_.notify_all();
}

// Hands one event to the handler and, when it asks, sends the answer back with its ticket.
void EventPump::reply(const Json& event) {
  Json answer;
  try {
    answer = handler_(event);
  } catch (...) {
    answer = Json();
  }
  const Json& ticket = event["ticket"];
  if (ticket.is_int() && ticket.as_int() != 0) {
    if (!answer.is_object()) {
      answer = Json::object();
      answer.set("allow", false);
    }
    answer.set("ticket", ticket);
    try {
      call_raw(handle_, "answer", answer);
    } catch (...) {
      // The engine stopped waiting or the object is closing: nobody to answer.
    }
  }
}

void EventPump::fence() {
  std::uint64_t last = 0;
  try {
    Json seq = call_raw(handle_, "sequence", Json::object());
    if (!seq.is_int()) return;
    last = static_cast<std::uint64_t>(seq.as_int());
  } catch (...) {
    return;
  }
  std::unique_lock<std::mutex> lock(mu_);
  cv_.wait(lock, [&] { return seen_ >= last || done_; });
}

}  // namespace ext
