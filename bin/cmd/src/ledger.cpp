#include "ledger.hpp"

#include <cstdlib>

#include "ext_ledger.h"
#include "home.hpp"

namespace ext {

namespace {

[[noreturn]] void fail(int status, const std::string& context) {
  const char* name = ext_ledger_code_name(status);
  const std::string code = name ? name : "unknown";
  throw LedgerError(status, code, "ext_ledger " + context + ": " + code);
}

Json call_raw(std::uint64_t handle, const std::string& op, const Json& input) {
  const std::string in = input.dump();
  char* out = nullptr;
  std::size_t out_len = 0;
  const int status = ext_ledger_call(handle, op.c_str(), in.data(), in.size(), &out, &out_len);
  if (status != EXT_LEDGER_OK) fail(status, op);
  std::string text = out ? std::string(out, out_len) : std::string("null");
  if (out) ext_ledger_free(out);
  if (text.empty()) return Json();
  return Json::parse(text);
}

}  // namespace

Json ledger_library_call(const std::string& op, const Json& input) { return call_raw(0, op, input); }

LedgerObject LedgerObject::open(const Json& config) {
  const std::string text = config.dump();
  std::uint64_t handle = 0;
  const int status = ext_ledger_open(text.data(), text.size(), &handle);
  if (status != EXT_LEDGER_OK) {
    const Json* kind = config.find("object");
    fail(status, "open " + (kind ? kind->str() : std::string("object")));
  }
  return LedgerObject(handle);
}

LedgerObject::LedgerObject(LedgerObject&& other) noexcept : handle_(other.handle_.exchange(0)) {}

LedgerObject& LedgerObject::operator=(LedgerObject&& other) noexcept {
  if (this != &other) {
    close();
    handle_ = other.handle_.exchange(0);
  }
  return *this;
}

LedgerObject::~LedgerObject() { close(); }

Json LedgerObject::call(const std::string& op, const Json& input) {
  const std::uint64_t h = handle_;
  if (h == 0) throw LedgerError(EXT_LEDGER_NOT_FOUND, "not_found", "ext_ledger " + op + ": closed");
  return call_raw(h, op, input);
}

void LedgerObject::close() {
  const std::uint64_t h = handle_.exchange(0);
  if (h != 0) ext_ledger_close(h);
}

std::string ledger_path(const std::string& home) {
  const char* path = std::getenv("EXT_LEDGER_PATH");
  if (path && *path) return path;
  return join_path(home, "ledger");
}

}  // namespace ext
