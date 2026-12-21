#include "engine.hpp"

#include <chrono>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

#include "ext_pledge_host.h"

namespace ext {

namespace {

[[noreturn]] void fail(int status, const std::string& context) {
  const char* name = ext_pledge_code_name(status);
  std::string code = name ? name : "unknown";
  throw EngineError(status, code, "ext_pledge " + context + ": " + code);
}

Json call_raw(std::uint64_t handle, const std::string& op, const Json& input) {
  const std::string in = input.dump();
  char* out = nullptr;
  std::size_t out_len = 0;
  int status = ext_pledge_call(handle, op.c_str(), in.data(), in.size(), &out, &out_len);
  if (status != EXT_PLEDGE_OK) fail(status, op);
  std::string text = out ? std::string(out, out_len) : std::string("null");
  if (out) ext_pledge_free(out);
  if (text.empty()) return Json();
  return Json::parse(text);
}

}  // namespace

Json library_call(const std::string& op, const Json& input) { return call_raw(0, op, input); }

Object Object::open(const Json& config) {
  const std::string text = config.dump();
  std::uint64_t handle = 0;
  int status = ext_pledge_open(text.data(), text.size(), &handle);
  if (status != EXT_PLEDGE_OK) {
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
  if (h == 0) throw EngineError(EXT_PLEDGE_CLOSED, "closed", "ext_pledge " + op + ": closed");
  return call_raw(h, op, input);
}

void Object::close() {
  if (handle_ == 0) return;
  std::uint64_t h = handle_.exchange(0);
  if (h != 0) ext_pledge_close(h);
}

EventPump::EventPump(const Object& object, Handler handler, bool concurrent)
    : handle_(object.handle()), handler_(std::move(handler)), concurrent_(concurrent) {
  // Obtain and duplicate the object's OS readiness descriptor so EventPump owns
  // its own handle/fd even if the caller closes the object before stop().
  try {
    Json fd_json = call_raw(handle_, "notify_fd", Json::object());
    if (fd_json.is_int() && fd_json.as_int() >= 0) {
#ifdef _WIN32
      HANDLE dup_event = nullptr;
      HANDLE wake_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      if (wake_event && DuplicateHandle(GetCurrentProcess(),
                                        reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(fd_json.as_int())),
                                        GetCurrentProcess(), &dup_event, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        notify_handle_ = reinterpret_cast<std::intptr_t>(dup_event);
        wake_read_ = reinterpret_cast<std::intptr_t>(wake_event);
      } else {
        if (wake_event) CloseHandle(wake_event);
        if (dup_event) CloseHandle(dup_event);
      }
#else
      int dup_fd = fcntl(static_cast<int>(fd_json.as_int()), F_DUPFD_CLOEXEC, 3);
      int pfd[2] = {-1, -1};
      if (dup_fd >= 0 && pipe(pfd) == 0 && fcntl(pfd[0], F_SETFD, FD_CLOEXEC) == 0 &&
          fcntl(pfd[1], F_SETFD, FD_CLOEXEC) == 0 &&
          fcntl(pfd[0], F_SETFL, fcntl(pfd[0], F_GETFL) | O_NONBLOCK) == 0 &&
          fcntl(pfd[1], F_SETFL, fcntl(pfd[1], F_GETFL) | O_NONBLOCK) == 0) {
        notify_handle_ = dup_fd;
        wake_read_ = pfd[0];
        wake_write_ = pfd[1];
      } else {
        if (dup_fd >= 0) close(dup_fd);
        if (pfd[0] >= 0) close(pfd[0]);
        if (pfd[1] >= 0) close(pfd[1]);
      }
#endif
    }
  } catch (...) {
    // Objects without notify_fd gracefully fall back to bounded polling.
  }
  thread_ = std::thread([this] { loop(); });
}

EventPump::~EventPump() { stop(); }

void EventPump::wake() {
#ifdef _WIN32
  if (wake_read_ >= 0) SetEvent(reinterpret_cast<HANDLE>(wake_read_));
#else
  if (wake_write_ >= 0) {
    char b = 1;
    ssize_t ignored = write(static_cast<int>(wake_write_), &b, 1);
    (void)ignored;
  }
#endif
}

void EventPump::stop() {
  stopping_ = true;
  wake();
  if (thread_.joinable()) thread_.join();
#ifdef _WIN32
  if (notify_handle_ >= 0) {
    CloseHandle(reinterpret_cast<HANDLE>(notify_handle_));
    notify_handle_ = -1;
  }
  if (wake_read_ >= 0) {
    CloseHandle(reinterpret_cast<HANDLE>(wake_read_));
    wake_read_ = -1;
  }
#else
  if (notify_handle_ >= 0) {
    close(static_cast<int>(notify_handle_));
    notify_handle_ = -1;
  }
  if (wake_read_ >= 0) {
    close(static_cast<int>(wake_read_));
    wake_read_ = -1;
  }
  if (wake_write_ >= 0) {
    close(static_cast<int>(wake_write_));
    wake_write_ = -1;
  }
#endif
  // Answers still being worked out finish before the handler's captures go away.
  std::unique_lock<std::mutex> lock(mu_);
  cv_.wait(lock, [&] { return active_ == 0; });
}

void EventPump::loop() {
  const bool use_notify = (notify_handle_ >= 0 && wake_read_ >= 0);
  Json poll_req = Json::object();
  poll_req.set("timeout_ms", use_notify ? 0 : 250).set("max", 64);
  while (!stopping_) {
    if (use_notify) {
#ifdef _WIN32
      HANDLE handles[2] = {reinterpret_cast<HANDLE>(notify_handle_), reinterpret_cast<HANDLE>(wake_read_)};
      DWORD r = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
      if (stopping_ || r == WAIT_OBJECT_0 + 1) break;
      if (r != WAIT_OBJECT_0) break;
#else
      struct pollfd pfds[2] = {
          {static_cast<int>(notify_handle_), POLLIN, 0},
          {static_cast<int>(wake_read_), POLLIN, 0},
      };
      int r = poll(pfds, 2, -1);
      if (r < 0) {
        if (errno == EINTR) continue;
        break;
      }
      if (stopping_ || (pfds[1].revents & POLLIN)) break;
#endif
    }
    Json events;
    try {
      events = call_raw(handle_, "events", poll_req);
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
