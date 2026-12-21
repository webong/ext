#include "libcmd.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "bindgen.hpp"
#include "citation.hpp"
#include "fetchlib.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "json.hpp"

namespace fs = std::filesystem;

namespace ext {

namespace {

const char* const kFetchFlags =
    "Usage of fetch:\n  -citation string\n    \tthe citation file; default the one ext-go.json names\n  -dir string\n    \tthe package "
    "directory to write\n  -driver string\n    \tcomma-separated drivers: cgo, c2go, purego\n  -lib string\n    \tthe library, as "
    "named in ext-go.json (plugin, ledger, ...)\n  -offline\n    \tuse only cached archives\n  -package string\n    \tthe "
    "package name; default the library name without ext_\n  -target string\n    \tcomma-separated goos/goarch targets, or \"all\" "
    "for every one the citation publishes";
const char* const kBindFlags =
    "Usage of bind:\n  -description string\n    \tthe description of the library's interface; default the one ext-go.json "
    "names\n  -dir string\n    \tthe package directory to write\n  -lib string\n    \tthe library, as named in ext-go.json "
    "(plugin, ledger, ...)\n  -package string\n    \tthe package name; default the library name without ext_";

struct Failure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// A flag error is reported, with the flags' usage, before the command's own line.
struct FlagFailure : Failure {
  FlagFailure(const std::string& message, const char* usage) : Failure(message), usage(usage) {}
  std::string usage;
};

struct LibraryConfig {
  std::string citation, description, dir, package;
  std::vector<std::string> drivers, targets;
};

struct Project {
  std::string root;
  std::string dir;
  std::map<std::string, LibraryConfig> libraries;
};

std::string first(std::initializer_list<std::string> values) {
  for (const std::string& v : values) {
    if (!v.empty()) return v;
  }
  return "";
}

std::vector<std::string> strings_of(const Json& v) {
  std::vector<std::string> out;
  if (v.is_array()) {
    for (const Json& s : v.as_array()) out.push_back(s.str());
  }
  return out;
}

// `go env <name>`, or the variable when it is set (never for GOMOD).
std::string go_env(const std::string& name) {
  if (name != "GOMOD") {
    if (const char* v = std::getenv(name.c_str()); v && *v) return v;
  }
#ifdef _WIN32
  FILE* pipe = _popen(("go env " + name + " 2>NUL").c_str(), "r");
#else
  FILE* pipe = popen(("go env " + name + " 2>/dev/null").c_str(), "r");
#endif
  if (!pipe) return "";
  std::string out;
  char buffer[512];
  while (std::fgets(buffer, sizeof buffer, pipe)) out += buffer;
#ifdef _WIN32
  const int status = _pclose(pipe);
#else
  const int status = pclose(pipe);
#endif
  if (status != 0) return "";
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
  return out;
}

Project load_project() {
  Project p;
  const std::string gomod = go_env("GOMOD");
  if (gomod.empty() || gomod == "/dev/null" || gomod == "NUL") throw Failure("fetch: run inside a Go module");
  p.root = fs::path(gomod).parent_path().string();
  if (auto text = read_file(join_path(p.root, "ext-go.json"))) {
    Json doc;
    try {
      doc = Json::parse(*text);
    } catch (const std::exception& e) {
      throw Failure(std::string("ext-go.json: ") + e.what());
    }
    p.dir = doc["dir"].str();
    if (const Json* libs = doc.find("libraries"); libs && libs->is_object()) {
      for (const auto& [name, v] : libs->as_object()) {
        LibraryConfig c;
        c.citation = v["citation"].str();
        c.description = v["description"].str();
        c.dir = v["dir"].str();
        c.package = v["package"].str();
        c.drivers = strings_of(v["drivers"]);
        c.targets = strings_of(v["targets"]);
        p.libraries[name] = c;
      }
    }
  }
  return p;
}

std::string absolute_in(const std::string& root, const std::string& path) {
  fs::path p(path);
  return (p.is_absolute() ? p : fs::path(root) / p).lexically_normal().string();
}

// Where a library's package goes: dir, the library's own, or <parent>/<name><suffix>, which must be
// inside the module.
std::string package_dir(const Project& p, const std::string& lib, const std::string& dir, const std::string& own,
                        const std::string& suffix, const std::string& what) {
  std::string out = first({dir, own});
  if (out.empty()) {
    const char* env = std::getenv("EXT_GO_DIR");
    const std::string parent = first({env ? env : "", p.dir, (fs::path("internal") / "extlib").string()});
    const std::string name = lib.rfind("ext_", 0) == 0 ? lib.substr(4) : lib;
    out = (fs::path(parent) / (name + suffix)).string();
  }
  out = absolute_in(p.root, out);
  const fs::path rel = fs::path(out).lexically_relative(p.root);
  const std::string r = rel.generic_string();
  if (rel.empty() || r == ".." || r.rfind("../", 0) == 0) {
    throw Failure(what + ": " + out + " is outside the module at " + p.root + "; the package must compile with it");
  }
  return out;
}

// -x v, --x v, -x=v and (for a switch) -x, stopping at the first operand or "--".
struct Flags {
  std::map<std::string, std::string> values;
  std::set<std::string> switches;
  std::map<std::string, std::string> strings;  // name -> value
  std::set<std::string> on;

  // Returns an error text, empty on success.
  std::string parse(const Args& args) {
    for (std::size_t i = 0; i < args.size(); ++i) {
      std::string a = args[i];
      if (a.size() < 2 || a[0] != '-') break;
      if (a == "--") break;
      std::string name = a.substr(a[1] == '-' ? 2 : 1);
      if (name.empty() || name[0] == '-' || name[0] == '=') return "bad flag syntax: " + a;
      std::string value;
      bool has_value = false;
      if (const std::size_t eq = name.find('='); eq != std::string::npos) {
        value = name.substr(eq + 1);
        name = name.substr(0, eq);
        has_value = true;
      }
      if (switches.count(name)) {
        if (!has_value || value == "true" || value == "1" || value == "t" || value == "T" || value == "TRUE" || value == "True") on.insert(name);
        else if (value == "false" || value == "0" || value == "f" || value == "F" || value == "FALSE" || value == "False") on.erase(name);
        else return "invalid boolean value \"" + value + "\" for -" + name + ": parse error";
        continue;
      }
      if (!strings.count(name)) return "flag provided but not defined: -" + name;
      if (!has_value) {
        if (i + 1 >= args.size()) return "flag needs an argument: -" + name;
        value = args[++i];
      }
      strings[name] = value;
    }
    return "";
  }
};

std::vector<std::string> list_of(const std::string& flag, const std::vector<std::string>& fallback) {
  if (flag.empty()) return fallback;
  std::vector<std::string> out;
  std::stringstream ss(flag);
  std::string item;
  while (std::getline(ss, item, ',')) {
    const std::size_t b = item.find_first_not_of(" \t\n\r");
    if (b == std::string::npos) continue;
    out.push_back(item.substr(b, item.find_last_not_of(" \t\n\r") - b + 1));
  }
  return out;
}

std::string join_list(const std::vector<std::string>& v) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i) out += (i ? ", " : "") + v[i];
  return out;
}

void run_bind(const Args& args, Streams& io) {
  Flags f;
  f.strings = {{"lib", ""}, {"description", ""}, {"dir", ""}, {"package", ""}};
  if (std::string e = f.parse(args); !e.empty()) throw FlagFailure(e, kBindFlags);
  const std::string lib = f.strings["lib"];
  if (lib.empty()) throw Failure("bind: -lib is required");
  const Project project = load_project();
  const auto it = project.libraries.find(lib);
  const LibraryConfig lc = it == project.libraries.end() ? LibraryConfig{} : it->second;
  std::string file = first({f.strings["description"], lc.description});
  if (file.empty()) throw Failure("bind: no description for " + lib + ": pass -description or name one in ext-go.json");
  file = absolute_in(project.root, file);
  std::optional<std::string> text;
  try {
    text = read_file(file);
  } catch (const std::exception& e) {
    throw Failure(e.what());
  }
  if (!text) throw Failure("open " + file + ": no such file or directory");
  Json description;
  try {
    description = Json::parse(*text);
  } catch (const std::exception& e) {
    throw Failure("bind: " + file + ": " + e.what());
  }
  std::string trimmed = lib.rfind("ext_", 0) == 0 ? lib.substr(4) : lib;
  trimmed.erase(std::remove(trimmed.begin(), trimmed.end(), '_'), trimmed.end());
  const std::string name = first({f.strings["package"], trimmed + "bind"});
  const std::string out = package_dir(project, lib, f.strings["dir"], "", "bind", "bind");
  BindOptions options;
  options.package = name;
  options.source = fs::path(file).lexically_relative(project.root).generic_string();
  std::string source;
  try {
    source = generate_binding(description, options);
  } catch (const BindError& e) {
    throw Failure(e.what());
  }
  std::error_code ec;
  fs::create_directories(out, ec);
  if (ec) throw Failure("mkdir " + out + ": " + ec.message());
  const std::string target = (fs::path(out) / (name + ".go")).string();
  {
    std::ofstream w(target, std::ios::binary | std::ios::trunc);
    w << source;
    if (!w) throw Failure("open " + target + ": cannot write");
  }
  io.out << "ext bundle: " << description["library"].str() << " binding (ABI " << description["abi_version"].as_int() << ") in "
         << target << '\n';
}

void run_fetch(const Args& args, Streams& io, const DownloadOptions& downloads) {
  Flags f;
  f.strings = {{"lib", ""}, {"citation", ""}, {"driver", ""}, {"target", ""}, {"dir", ""}, {"package", ""}};
  f.switches = {"offline"};
  if (std::string e = f.parse(args); !e.empty()) throw FlagFailure(e, kFetchFlags);
  const std::string lib = f.strings["lib"];
  if (lib.empty()) throw Failure("fetch: -lib is required");
  const Project project = load_project();
  const auto it = project.libraries.find(lib);
  const LibraryConfig lc = it == project.libraries.end() ? LibraryConfig{} : it->second;
  std::string citation_file = first({f.strings["citation"], lc.citation});
  if (citation_file.empty()) throw Failure("fetch: no citation for " + lib + ": pass -citation or name one in ext-go.json");
  citation_file = absolute_in(project.root, citation_file);
  FetchOptions o;
  try {
    o.citation = read_citation(citation_file);
  } catch (const std::exception& e) {
    throw Failure(e.what());
  }
  o.package = first({f.strings["package"], lc.package});
  o.offline = f.on.count("offline") > 0;
  o.downloads = downloads;
  o.drivers = list_of(f.strings["driver"], lc.drivers);
  if (o.drivers.empty()) o.drivers = {go_env("CGO_ENABLED") == "1" ? kDriverCGo : kDriverPureGo};
  o.targets = list_of(f.strings["target"], lc.targets);
  if (o.targets.size() == 1 && o.targets[0] == "all") {
    o.targets.clear();
    std::set<std::string> seen;
    for (const Asset& a : o.citation.assets) {
      for (const std::string& t : a.targets) {
        if (seen.insert(t).second) o.targets.push_back(t);
      }
    }
  } else if (o.targets.empty()) {
    o.targets = {go_env("GOOS") + "/" + go_env("GOARCH")};
  }
  const std::string out = package_dir(project, lib, f.strings["dir"], lc.dir, "", "fetch");
  o.dir = out;
  try {
    fetch_library(o);
  } catch (const std::exception& e) {
    throw Failure(e.what());
  }
  io.out << "ext bundle: " << o.citation.library << " " << o.citation.version << " (" << join_list(o.drivers) << ") for "
         << join_list(o.targets) << " in " << out << '\n';
}

}  // namespace

int run_library_command(const Args& args, Streams& io, const DownloadOptions& downloads) {
  try {
    if (args.empty()) throw Failure(kLibraryUsage);
    const Args rest(args.begin() + 1, args.end());
    if (args[0] == "fetch") run_fetch(rest, io, downloads);
    else if (args[0] == "bind") run_bind(rest, io);
    else if (args[0] == "help" || args[0] == "-h" || args[0] == "-help" || args[0] == "--help") io.out << kLibraryUsage << '\n';
    else throw Failure(kLibraryUsage);
  } catch (const FlagFailure& e) {
    io.err << e.what() << '\n' << e.usage << '\n' << "ext bundle: " << e.what() << '\n';
    return 1;
  } catch (const std::exception& e) {
    io.err << "ext bundle: " << e.what() << '\n';
    return 1;
  }
  return 0;
}

}  // namespace ext
