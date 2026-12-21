// Adapts an installed ext.ledger.objects/v1 addon to lib/ledger's byte backend.
// The engine owns its process and session; the ledger owns every graph rule.
#pragma once

#include <memory>
#include <mutex>
#include <string>

#include "ext_ledger.h"
#include "execution.hpp"
#include "package.hpp"

namespace ext {

class LedgerObjectBackend {
 public:
  LedgerObjectBackend(const PackageStore& packages, const Trust& trust, const std::string& provider,
                      std::string store);
  ~LedgerObjectBackend();
  LedgerObjectBackend(const LedgerObjectBackend&) = delete;
  LedgerObjectBackend& operator=(const LedgerObjectBackend&) = delete;

  const ext_ledger_backend* backend() const { return &backend_; }

 private:
  int invoke(const char* operation, const Json& request, Json* result);
  static int get(void* user, const uint8_t hash[32], uint8_t** bytes, size_t* len);
  static void release(void*, uint8_t* bytes);
  static int put(void* user, const uint8_t hash[32], const uint8_t* bytes, size_t len);
  static int ref_read(void* user, const char* name, uint8_t out[32]);
  static int ref_cas(void* user, const char* name, const uint8_t* expected, const uint8_t desired[32]);
  static int each(void* user, int (*fn)(void*, const uint8_t hash[32], int64_t stored_unix_ms), void* arg);
  static int remove(void* user, const uint8_t hash[32]);

  std::string store_;
  std::unique_ptr<ExecutionGraph> graph_;
  std::mutex mu_;
  ext_ledger_backend backend_{};
};

}  // namespace ext
