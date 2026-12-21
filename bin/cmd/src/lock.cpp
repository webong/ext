#include "lock.hpp"

#include <stdexcept>

#include "home.hpp"

namespace ext {

PackageWriterLock::PackageWriterLock(const std::string& home) {
  if (!make_dirs(home)) throw std::runtime_error("cannot create " + home);
  Json config = Json::object();
  config.set("object", "package_writer").set("root", home);
  try {
    object_.emplace(Object::open(config));
  } catch (const EngineError& e) {
    if (e.code == "exists") {
      throw std::runtime_error("package writer is busy: another ext process is changing packages");
    }
    throw;
  }
}

}  // namespace ext
