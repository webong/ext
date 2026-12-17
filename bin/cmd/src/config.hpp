// ext's own settings file, ext.json in the ext home.
#pragma once

#include <map>
#include <stdexcept>
#include <string>

namespace ext {

struct Config {
  // Pins a command to the source that runs it by default: "builtin" or "package".
  std::map<std::string, std::string> sources;
};

struct ConfigError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

constexpr const char* kConfigFile = "ext.json";

// Reads home/ext.json. A missing file is an empty config; a malformed one throws,
// so a typo never silently changes which code runs.
Config load_config(const std::string& home);

}  // namespace ext
