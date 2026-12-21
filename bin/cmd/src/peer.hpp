// Same-user peers: a package served by another ext process, found through the ledger's
// leased registrations and reached over the socket it advertises. The engine's "peer"
// object owns the transport, authentication, leases and cancellation; this layer supplies
// the host policy it asks for (the ledger directory, review, renewal and the invocation).
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "engine.hpp"
#include "json.hpp"

namespace ext {

// A peer operation failed. code is the engine's name for it ("denied", "not_found", ...).
struct PeerError : std::runtime_error {
  PeerError(std::string code, const std::string& what) : std::runtime_error(what), code(std::move(code)) {}
  std::string code;
};

// One live registration. Its descriptor needs an exact handshake before use.
struct Peer {
  Json advertisement;  // {session: {namespace, id}, socket, descriptor}
  std::string digest;  // the ledger's digest of this complete registration

  const Json& descriptor() const { return advertisement["descriptor"]; }
  const Json& session() const { return advertisement["session"]; }
  // The package manifest this peer stands in for in a plan: its descriptor alone.
  Json manifest() const;
  // Whether it is a usable single-contract registration with a plausible session and socket.
  bool valid() const;
};

// Set by the caller to end a wait early (an interrupt).
using Cancel = const std::atomic<bool>*;

class Publication;

struct PublishOptions {
  // Identifies the host in ledger references. It does not grant access.
  std::string ns;
  // Binds the publication to an existing unique execution graph session.
  std::string session_id;
  // Each of these may refuse; they run on threads of their own and may be called concurrently.
  std::function<void()> check_review;
  std::function<void()> before_renew;
  // Handles an authorized request and returns the response (payload or error).
  std::function<Json(const Json& request, std::int64_t deadline_ms)> invoke;
};

// The file ledger cooperating hosts share. It owns no installation, application or peer.
class Directory {
 public:
  explicit Directory(std::string ledger_path);
  const std::string& path() const { return path_; }

  // The live registrations, validated by the ledger; none connected to.
  std::vector<Peer> advertisements(Cancel cancel = nullptr) const;
  // An exact handshake with the peer: its descriptor as it answers now.
  Json handshake(const Peer& peer, Cancel cancel = nullptr) const;
  // One request to the peer, validated against its advertised descriptor and checked as an answer.
  Json invoke(const Peer& peer, const Json& request, Cancel cancel = nullptr) const;
  // Advertises descriptor (one contract) and serves it until closed.
  std::unique_ptr<Publication> publish(const Json& descriptor, PublishOptions options, Cancel cancel = nullptr) const;

 private:
  Json exchange(const Json& config, Json input, std::int64_t deadline_ms, Cancel cancel) const;
  std::string path_;
};

// One socket and its ledger lease.
class Publication {
 public:
  ~Publication();
  const Json& session() const { return session_; }
  // Returns once the socket is shut down and its lease withdrawn; reports why it ended.
  void wait();
  // Disables new calls, withdraws the registration, drains within the transport deadline.
  void close();

 private:
  friend class Directory;
  Publication() = default;
  std::unique_ptr<Object> object_;
  std::unique_ptr<EventPump> pump_;
  std::thread thread_;
  std::mutex join_;  // wait() may be called from the serving thread and from a closer
  std::atomic<bool> life_{true};
  Json session_;
  std::string error_;
  std::string error_code_;
};

// Whether this platform implements the same-user peer transport.
bool peers_supported();

// Current registrations in the ledger at path, or none when this platform has no transport.
std::vector<Peer> live_peers(const std::string& ledger_path, Cancel cancel = nullptr);

}  // namespace ext
