#include "platform.hpp"
#include "relay.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <io.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <signal.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <ostream>

#include "fsutil.hpp"
#include "json.hpp"

namespace ext {

namespace {

constexpr std::size_t kMaxBytes = 1u << 20;
constexpr int kTokenLength = 64;
constexpr int kDialMs = 5000;
constexpr int kTotalMs = 35000;

std::atomic<bool> g_interrupted{false};
void on_interrupt(int) { g_interrupted = true; }

// The few places a socket differs between the systems.
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
void close_socket(Socket s) { closesocket(s); }
bool set_nonblocking(Socket s) {
  u_long on = 1;
  return ioctlsocket(s, FIONBIO, &on) == 0;
}
int socket_error() {
  switch (WSAGetLastError()) {
    case WSAEWOULDBLOCK: return EAGAIN;
    case WSAEINPROGRESS: return EINPROGRESS;
    case WSAEINTR: return EINTR;
    case WSAECONNREFUSED: return ECONNREFUSED;
    case WSAECONNRESET: return ECONNRESET;
    case WSAECONNABORTED: return ECONNABORTED;
    case WSAETIMEDOUT: return ETIMEDOUT;
    case WSAENETUNREACH: return ENETUNREACH;
    case WSAEHOSTUNREACH: return EHOSTUNREACH;
    case WSAEACCES: return EACCES;
    default: return EIO;
  }
}
int socket_pending_error(Socket s) {
  int err = 0;
  int len = sizeof err;
  getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
  switch (err) {
    case 0: return 0;
    case WSAECONNREFUSED: return ECONNREFUSED;
    case WSAETIMEDOUT: return ETIMEDOUT;
    case WSAENETUNREACH: return ENETUNREACH;
    case WSAEHOSTUNREACH: return EHOSTUNREACH;
    default: return EIO;
  }
}
constexpr short kWantRead = POLLRDNORM;
constexpr short kWantWrite = POLLWRNORM;
int poll_socket(Socket s, short events, int ms) {
  WSAPOLLFD p{s, events, 0};
  return WSAPoll(&p, 1, ms);
}
struct SocketRuntime {
  SocketRuntime() {
    WSADATA data;
    started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }
  ~SocketRuntime() {
    if (started) WSACleanup();
  }
  bool started = false;
};
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
void close_socket(Socket s) { close(s); }
bool set_nonblocking(Socket s) { return fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK) == 0; }
int socket_error() { return errno; }
int socket_pending_error(Socket s) {
  int err = 0;
  socklen_t len = sizeof err;
  getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len);
  return err;
}
constexpr short kWantRead = POLLIN;
constexpr short kWantWrite = POLLOUT;
int poll_socket(Socket s, short events, int ms) {
  struct pollfd p {s, events, 0};
  return poll(&p, 1, ms);
}
struct SocketRuntime {
  bool started = true;
};
#endif

// Standard input. A signal interrupts the read on POSIX so the caller can see the interrupt.
std::int64_t read_input(char* buffer, std::size_t n) {
#ifdef _WIN32
  return read_native(native_handle(0), buffer, n);
#else
  return read(0, buffer, n);
#endif
}

const char* const kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const std::string& in) {
  std::string out;
  std::size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    const unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8) |
                       static_cast<unsigned char>(in[i + 2]);
    out += kAlphabet[v >> 18];
    out += kAlphabet[(v >> 12) & 63];
    out += kAlphabet[(v >> 6) & 63];
    out += kAlphabet[v & 63];
  }
  if (i + 1 == in.size()) {
    const unsigned v = static_cast<unsigned char>(in[i]) << 16;
    out += kAlphabet[v >> 18];
    out += kAlphabet[(v >> 12) & 63];
    out += "==";
  } else if (i + 2 == in.size()) {
    const unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8);
    out += kAlphabet[v >> 18];
    out += kAlphabet[(v >> 12) & 63];
    out += kAlphabet[(v >> 6) & 63];
    out += '=';
  }
  return out;
}

bool base64_decode(const std::string& in, std::string* out) {
  if (in.size() % 4 != 0) return false;
  out->clear();
  unsigned acc = 0;
  int bits = 0;
  std::size_t pad = 0;
  for (std::size_t i = 0; i < in.size(); ++i) {
    const char c = in[i];
    if (c == '=') {
      if (i + 2 < in.size()) return false;
      ++pad;
      continue;
    }
    if (pad) return false;
    const char* p = std::strchr(kAlphabet, c);
    if (!p || c == '\0') return false;
    acc = (acc << 6) | static_cast<unsigned>(p - kAlphabet);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out->push_back(static_cast<char>((acc >> bits) & 0xFF));
    }
  }
  return pad <= 2;
}

// Waits until fd is ready for events or the deadline passes; false on interrupt.
bool wait_fd(Socket fd, short events, std::chrono::steady_clock::time_point deadline, bool* timed_out) {
  for (;;) {
    if (g_interrupted) return false;
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    if (left <= 0) {
      *timed_out = true;
      return false;
    }
    const int r = poll_socket(fd, events, static_cast<int>(std::min<long long>(left, 100)));
    if (r > 0) return true;
    if (r < 0 && socket_error() != EINTR) return false;
  }
}

std::string lower_first(std::string s) {
  if (!s.empty() && s[0] >= 'A' && s[0] <= 'Z' && !(s.size() > 1 && s[1] >= 'A' && s[1] <= 'Z')) s[0] = static_cast<char>(s[0] - 'A' + 'a');
  return s;
}

struct Failure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

}  // namespace

bool relay_requested() {
  const char* a = std::getenv("EXT_SCOPE_ADDR");
  const char* t = std::getenv("EXT_SCOPE_TOKEN");
  return (a && *a) || (t && *t);
}

int run_relay(const Args& args, Streams& io) {
  try {
    const char* addr_env = std::getenv("EXT_SCOPE_ADDR");
    const char* token_env = std::getenv("EXT_SCOPE_TOKEN");
    const std::string address = addr_env ? addr_env : "";
    const std::string token = token_env ? token_env : "";
    const std::size_t colon = address.rfind(':');
    const std::string host = colon == std::string::npos ? "" : address.substr(0, colon);
    const std::string port_text = colon == std::string::npos ? "" : address.substr(colon + 1);
    if (host != "127.0.0.1" || port_text.empty() || port_text.find_first_not_of("0123456789") != std::string::npos ||
        token.size() != kTokenLength) {
      throw Failure("invalid command broker endpoint");
    }
    const long port = std::strtol(port_text.c_str(), nullptr, 10);
    if (port < 1 || port > 65535) throw Failure("invalid command broker endpoint");

    SignalGuard interrupt({kInterruptSignal}, on_interrupt);
    ignore_broken_pipe();
    const SocketRuntime sockets;
    if (!sockets.started) throw Failure("socket: network is unavailable");
#ifdef _WIN32
    for (int stream : {0, 1, 2}) _setmode(stream, _O_BINARY);  // the streams are bytes, not text
#endif

    std::string data;
    {
      char buffer[8192];
      for (;;) {
        const std::int64_t n = read_input(buffer, sizeof buffer);
        if (n < 0 && errno == EINTR) {
          if (g_interrupted) throw Failure("context canceled");
          continue;
        }
        if (n <= 0) break;
        data.append(buffer, static_cast<std::size_t>(n));
        if (data.size() > kMaxBytes) break;
      }
    }
    if (data.size() > kMaxBytes) throw Failure("broker input exceeds " + std::to_string(kMaxBytes) + " bytes");

    Json request = Json::object();
    Json list = Json::array();
    for (const std::string& a : args) list.push(a);
    request.set("args", list);
    if (!data.empty()) request.set("input", base64_encode(data));

    const Socket fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == kNoSocket) throw Failure(std::string("socket: ") + lower_first(std::strerror(socket_error())));
    struct Closer {
      Socket fd;
      ~Closer() { close_socket(fd); }
    } closer{fd};
    set_nonblocking(fd);
    struct sockaddr_in to {};
    to.sin_family = AF_INET;
    to.sin_port = htons(static_cast<uint16_t>(port));
    inet_pton(AF_INET, "127.0.0.1", &to.sin_addr);
    const auto start = std::chrono::steady_clock::now();
    bool timed_out = false;
    if (connect(fd, reinterpret_cast<sockaddr*>(&to), sizeof to) != 0 && socket_error() != EINPROGRESS &&
        socket_error() != EAGAIN) {
      throw Failure("dial tcp " + address + ": connect: " + lower_first(std::strerror(socket_error())));
    }
    if (!wait_fd(fd, kWantWrite, start + std::chrono::milliseconds(kDialMs), &timed_out)) {
      throw Failure(g_interrupted ? "context canceled" : "dial tcp " + address + ": i/o timeout");
    }
    const int err = socket_pending_error(fd);
    if (err != 0) throw Failure("dial tcp " + address + ": connect: " + lower_first(std::strerror(err)));

    if (const char* raw = std::getenv("EXT_SCOPE_SETTINGS"); raw && *raw) {
      if (std::strlen(raw) > kMaxBytes) throw Failure("broker settings exceed limit");
      Json settings;
      try {
        settings = Json::parse(raw);
      } catch (const std::exception& e) {
        throw Failure(std::string("invalid broker settings: ") + e.what());
      }
      if (!settings.is_object()) throw Failure("invalid broker settings: settings must be an object of strings");
      Json::Object sorted;
      for (const auto& [k, v] : settings.as_object()) {
        if (!v.is_string()) throw Failure("invalid broker settings: a setting must be a string");
        sorted.emplace_back(k, v);
      }
      std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
      if (!sorted.empty()) request.set("settings", Json(std::move(sorted)));
    }
    // A map's keys are written in order: request, then token.
    Json envelope = Json::object();
    envelope.set("request", request).set("token", token);
    const std::string wire = envelope.dump_go() + "\n";

    const auto deadline = start + std::chrono::milliseconds(kTotalMs);
    for (std::size_t off = 0; off < wire.size();) {
      if (!wait_fd(fd, kWantWrite, deadline, &timed_out)) throw Failure(g_interrupted ? "context canceled" : "i/o timeout");
      const auto n = send(fd, wire.data() + off, static_cast<int>(wire.size() - off), 0);
      if (n < 0 && (socket_error() == EAGAIN || socket_error() == EINTR)) continue;
      if (n < 0) throw Failure(std::string("write: ") + lower_first(std::strerror(socket_error())));
      off += static_cast<std::size_t>(n);
    }
    // The broker answers with one JSON value; read until it parses or the stream ends.
    std::string reply;
    Json result;
    bool complete = false;
    char buffer[8192];
    while (!complete) {
      if (!wait_fd(fd, kWantRead, deadline, &timed_out)) throw Failure(g_interrupted ? "context canceled" : "i/o timeout");
      const auto n = recv(fd, buffer, sizeof buffer, 0);
      if (n < 0 && (socket_error() == EAGAIN || socket_error() == EINTR)) continue;
      if (n <= 0) break;
      reply.append(buffer, static_cast<std::size_t>(n));
      if (reply.size() > 2 * kMaxBytes + 1) throw Failure("invalid broker response");
      try {
        result = Json::parse(reply);
        complete = true;
      } catch (const std::exception&) {
      }
    }
    if (!complete) throw Failure(reply.empty() ? "EOF" : "unexpected EOF");
    std::string output, error;
    if (!result.is_object()) throw Failure("invalid broker response");
    if (result["output"].is_string() && !base64_decode(result["output"].as_string(), &output)) throw Failure("invalid broker response");
    if (result["error"].is_string() && !base64_decode(result["error"].as_string(), &error)) throw Failure("invalid broker response");
    const std::int64_t exit_code = result["exit"].is_int() ? result["exit"].as_int() : 0;
    if (exit_code < 0 || exit_code > 255 || output.size() + error.size() > kMaxBytes) throw Failure("invalid broker response");
    io.out << output;
    io.out.flush();
    io.err << error;
    io.err.flush();
    return static_cast<int>(exit_code);
  } catch (const std::exception& e) {
    io.err << "ext: " << e.what() << '\n';
    return 1;
  }
}

}  // namespace ext
