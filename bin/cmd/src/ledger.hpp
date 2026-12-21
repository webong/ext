// The ledger (lib/ledger), the graph store other ext processes observe, through its C
// interface. Linked in; the ledger's records, rules and storage are its own.
#pragma once

#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "json.hpp"

namespace ext {

struct LedgerError : std::runtime_error {
  LedgerError(int status, std::string code, const std::string& what)
      : std::runtime_error(what), status(status), code(std::move(code)) {}
  int status;
  std::string code;
};

// Runs op on the library itself (handle 0).
Json ledger_library_call(const std::string& op, const Json& input = Json::object());

class LedgerObject {
 public:
  // {"object":"store","backend":"file"|"reader"|"sqlite"|"memory","path":...}
  static LedgerObject open(const Json& config);
  LedgerObject(LedgerObject&& other) noexcept;
  LedgerObject& operator=(LedgerObject&& other) noexcept;
  LedgerObject(const LedgerObject&) = delete;
  LedgerObject& operator=(const LedgerObject&) = delete;
  ~LedgerObject();

  Json call(const std::string& op, const Json& input = Json::object());
  void close();
  std::uint64_t handle() const { return handle_; }

 private:
  explicit LedgerObject(std::uint64_t h) : handle_(h) {}
  std::atomic<std::uint64_t> handle_{0};
};

// The directory the ledger lives in: EXT_LEDGER_PATH, else <home>/ledger.
std::string ledger_path(const std::string& home);

}  // namespace ext
