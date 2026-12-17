// The canonical C plugin engine (lib/pledge) through its described interface:
// open an object from a JSON config, call its operations with JSON, and serve the
// events it raises. Everything the engine knows (stores, trust, the execution
// graph) is reached here; nothing is reimplemented.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include "json.hpp"

namespace ext {

// A non-zero status of the engine, with its name ("not_found", "denied", ...).
struct EngineError : std::runtime_error {
  EngineError(int status, std::string code, const std::string& what)
      : std::runtime_error(what), status(status), code(std::move(code)) {}
  int status;
  std::string code;
};

// Runs op on handle 0, the library itself (digests, trust, validation, planning).
Json library_call(const std::string& op, const Json& input = Json::object());

// One open object. Move-only; closing frees it once no call holds it.
class Object {
 public:
  // Opens the object the config describes ({"object": "store", ...}).
  static Object open(const Json& config);

  Object(Object&& other) noexcept;
  Object& operator=(Object&& other) noexcept;
  Object(const Object&) = delete;
  Object& operator=(const Object&) = delete;
  ~Object();

  // Runs one operation. An operation that returns nothing returns null.
  Json call(const std::string& op, const Json& input = Json::object());
  // Safe to call from another thread than the one in a call: the engine frees
  // the object once no call holds it, and the call returns closed.
  void close();
  std::uint64_t handle() const { return handle_; }

 private:
  explicit Object(std::uint64_t h) : handle_(h) {}
  std::atomic<std::uint64_t> handle_{0};
};

// Serves the events of one object on a thread of its own. An event that asks is
// answered with the fields the handler returns (a null result is a denial); one
// that asks nothing is handed to the handler and its result ignored.
class EventPump {
 public:
  using Handler = std::function<Json(const Json& event)>;
  // Serves the events of object's handle; the object may be closed under it.
  // With concurrent, an event that asks is handled on a thread of its own (an answer may take as
  // long as a call it relays); otherwise events are handled one at a time, in order.
  EventPump(const Object& object, Handler handler, bool concurrent = false);
  ~EventPump();
  EventPump(const EventPump&) = delete;
  EventPump& operator=(const EventPump&) = delete;

  // Returns once every event queued so far has been handled, or the object closed.
  void fence();
  // Ends the loop and wakes any blocked event wait immediately.
  void stop();

 private:
  void loop();
  void wake();
  void reply(const Json& event);
  std::uint64_t handle_;
  Handler handler_;
  bool concurrent_ = false;
  int active_ = 0;
  std::intptr_t notify_handle_ = -1;
  std::intptr_t wake_read_ = -1;
  std::intptr_t wake_write_ = -1;
  std::thread thread_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::uint64_t seen_ = 0;
  bool done_ = false;
  std::atomic<bool> stopping_{false};
};

}  // namespace ext
