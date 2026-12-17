#include "config.hpp"

#include "home.hpp"
#include "json.hpp"

namespace ext {

Config load_config(const std::string& home) {
  const std::string path = join_path(home, kConfigFile);
  std::optional<std::string> text;
  try {
    text = read_file(path);
  } catch (const std::exception& e) {
    throw ConfigError(e.what());
  }
  Config c;
  if (!text) return c;
  Json doc;
  try {
    doc = Json::parse(*text);
  } catch (const JsonError& e) {
    throw ConfigError(path + ": " + e.what());
  }
  if (!doc.is_object()) throw ConfigError(path + ": expected a JSON object");
  for (const auto& [key, value] : doc.as_object()) {
    if (key != "sources") throw ConfigError(path + ": unknown field \"" + key + "\"");
    if (value.is_null()) continue;
    if (!value.is_object()) throw ConfigError(path + ": \"sources\" must be an object");
    for (const auto& [name, source] : value.as_object()) {
      if (!source.is_string()) throw ConfigError(path + ": source of \"" + name + "\" must be a string");
      c.sources[name] = source.as_string();
    }
  }
  return c;
}

}  // namespace ext
