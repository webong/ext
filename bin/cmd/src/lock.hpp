// The package writer lock: one writer at a time over the ext home, taken through
// the engine so every ext process excludes the others. It fails at once when
// held, and a crashed writer leaves it; never remove it by age.
#pragma once

#include <optional>
#include <string>

#include "engine.hpp"

namespace ext {

class PackageWriterLock {
 public:
  // Creates the home if needed. Throws std::runtime_error when another process holds it.
  explicit PackageWriterLock(const std::string& home);
  void release() { object_.reset(); }

 private:
  std::optional<Object> object_;
};

}  // namespace ext
