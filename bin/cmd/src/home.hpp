// Where ext keeps its state, and small file helpers shared by the commands.
#pragma once

#include <optional>
#include <string>

namespace ext {

// Per-user state root: EXT_HOME, else %APPDATA%\ext on Windows, else ~/.config/ext.
std::string config_home();
// config_home()/packages, the shared installed package root.
std::string packages_root(const std::string& home);

std::string join_path(const std::string& a, const std::string& b);
std::string dir_name(const std::string& path);
// The platform names packages are selected by: darwin|linux|windows and amd64|arm64.
const char* platform_os();
const char* platform_arch();
// The directory of the running executable, or empty if it cannot be told.
std::string executable_dir();
std::string executable_path();
// The whole file, or nullopt when it does not exist; other failures throw.
std::optional<std::string> read_file(const std::string& path);
// Creates path and any missing parents (mode 0700). False when it cannot.
bool make_dirs(const std::string& path);
bool is_directory(const std::string& path);
bool is_regular_file(const std::string& path);

}  // namespace ext
