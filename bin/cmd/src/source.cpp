#include "source.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <ostream>
#include <regex>
#include <set>

#include "engine.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "package.hpp"
#include "sha256.hpp"
#include "url.hpp"
#include "zip.hpp"

namespace ext {

namespace {

constexpr std::uint64_t kMaxIndexBytes = 1u << 20;
constexpr std::uint64_t kMaxSourcesFile = 16u << 20;
constexpr std::size_t kMaxSources = 256;
const char* const kUsage =
    "usage: ext source add <name> <index-path-or-https-url> | list | inspect <name> | refresh <name> | remove <name> | "
    "import-catalog <directory>";

bool valid_name(const std::string& n) {
  static const std::regex re("^[a-z][a-z0-9_-]{0,63}$");
  return std::regex_match(n, re);
}

std::string location_of(const std::string& value) {
  if (value.find("://") != std::string::npos) {
    std::optional<Url> u = parse_url(value);
    if (!u || u->scheme != "https" || u->host().empty() || u->has_userinfo() || u->has_fragment || u->has_query) {
      throw std::runtime_error("source requires HTTPS without credentials, query or fragment");
    }
    return u->str();
  }
  return absolute_path(value);
}

std::string identity_of(const Json& source) { return source["index"]["name"].str(); }

std::string index_digest(const Json& index) { return sha256_hex(index.dump_go()); }

std::string host_target() { return std::string(platform_os()) + "/" + platform_arch(); }

}  // namespace

Json SourceManager::load() const {
  Json doc = Json::object();
  doc.set("version", 1).set("sources", Json::object());
  std::string text;
  const std::string path = join_path(home_, "sources.json");
  if (!is_regular_file(path)) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0 && errno == ENOENT) return doc;
  }
  text = read_bounded(path, kMaxSourcesFile);
  Json parsed = Json::parse(text);
  if (!parsed.is_object()) throw std::runtime_error("invalid source configuration");
  for (const auto& [key, value] : parsed.as_object()) {
    (void)value;
    if (key != "version" && key != "sources") throw std::runtime_error("unknown field \"" + key + "\" in sources.json");
  }
  if (!parsed["version"].is_int() || parsed["version"].as_int() != 1 || !parsed["sources"].is_object() ||
      parsed["sources"].as_object().size() > kMaxSources) {
    throw std::runtime_error("invalid source configuration");
  }
  for (const auto& [name, source] : parsed["sources"].as_object()) {
    if (!valid_name(name)) throw std::runtime_error("invalid source name");
    if (!source.is_object()) throw std::runtime_error("invalid source configuration");
    for (const auto& [key, value] : source.as_object()) {
      (void)value;
      if (key != "location" && key != "sha256" && key != "index") {
        throw std::runtime_error("unknown field \"" + key + "\" in source " + name);
      }
    }
    if (index_digest(source["index"]) != source["sha256"].str()) {
      throw std::runtime_error("source " + name + " snapshot digest changed");
    }
  }
  return parsed;
}

void SourceManager::save(const Json& doc) const {
  // Names in order, as Go writes a map.
  Json sorted = Json::object();
  std::vector<std::pair<std::string, Json>> items = doc["sources"].as_object();
  std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  for (auto& [name, source] : items) {
    Json s = Json::object();
    s.set("location", source["location"]).set("sha256", source["sha256"]).set("index", source["index"]);
    sorted.set(name, s);
  }
  Json out = Json::object();
  out.set("version", 1).set("sources", sorted);
  std::string text = out.dump_indent() + "\n";
  if (text.size() > kMaxSourcesFile) throw std::runtime_error("source configuration exceeds 16 MiB");
  write_atomic(join_path(home_, "sources.json"), text);
}

std::string SourceManager::fetch(const std::string& where) const {
  if (where.rfind("https://", 0) == 0) {
    const std::string dir = make_temp_dir("ext-source-");
    struct Cleanup {
      std::string d;
      ~Cleanup() { remove_all(d); }
    } cleanup{dir};
    const std::string path = join_path(dir, "index.json");
    // The index follows redirects as archives do: to HTTPS only, a few of them. Where its
    // archives may come from is decided by the configured URL, not by where it was redirected.
    DownloadOptions options = downloads_;
    options.timeout_seconds = 30;
    download(where, path, kMaxIndexBytes, options);
    return read_bounded(path, kMaxIndexBytes);
  }
  return read_bounded(where, kMaxIndexBytes);
}

Json SourceManager::snapshot(const std::string& where) const {
  const std::string data = fetch(where);
  Json index = library_call("catalog.validate", Json::parse(data));
  Json s = Json::object();
  s.set("location", where).set("sha256", index_digest(index)).set("index", index);
  return s;
}

int SourceManager::run(const Args& args, Streams& io) {
  if (args.empty()) {
    io.err << kUsage << '\n';
    return 2;
  }
  const std::string& op = args[0];
  if (op == "import-catalog" && args.size() == 2) {
    try {
      import_catalog(args[1], io);
    } catch (const std::exception& e) {
      io.err << "ext: source: " << e.what() << '\n';
      return 1;
    }
    return 0;
  }
  std::size_t want = 2;
  if (op == "add") want = 3;
  if (op == "list") want = 1;
  if (args.size() != want || (op != "add" && op != "list" && op != "inspect" && op != "refresh" && op != "remove")) {
    io.err << kUsage << '\n';
    return 2;
  }
  if (want > 1 && !valid_name(args[1])) {
    io.err << "invalid source name\n";
    return 2;
  }
  try {
    std::optional<DirLock> lock;
    if (op == "add" || op == "refresh" || op == "remove") {
      if (!make_dirs(home_)) throw std::runtime_error("cannot create " + home_);
      lock.emplace(join_path(home_, ".sources.lock"), "source writer lock");
    }
    Json doc = load();
    if (op == "list") {
      std::vector<std::pair<std::string, Json>> items = doc["sources"].as_object();
      std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
      for (const auto& [name, s] : items) {
        io.out << name << '\t' << identity_of(s) << '\t' << s["sha256"].str() << '\t' << s["location"].str() << '\n';
      }
      return 0;
    }
    const std::string& name = args[1];
    const Json* old = doc["sources"].find(name);
    if (op == "add" && old) throw std::runtime_error("source " + name + " already exists");
    if (op != "add" && !old) throw std::runtime_error("source " + name + " not found");
    if (op == "inspect") {
      io.out << old->dump() << '\n';
      return 0;
    }
    Json& sources = doc.ref("sources");
    if (op == "remove") {
      Json::Object kept;
      for (auto& kv : sources.as_object()) {
        if (kv.first != name) kept.push_back(kv);
      }
      sources = Json(std::move(kept));
    } else {
      std::string where = old ? (*old)["location"].str() : "";
      if (op == "add") {
        where = location_of(args[2]);
        if (sources.as_object().size() >= kMaxSources) throw std::runtime_error("source limit reached");
      }
      Json next = snapshot(where);
      if (old && identity_of(next) != identity_of(*old)) {
        throw std::runtime_error("source package identity changed; remove and add explicitly");
      }
      sources.set(name, next);
    }
    save(doc);
    io.out << op << " source " << name << '\n';
    return 0;
  } catch (const std::exception& e) {
    io.err << "ext: source: " << e.what() << '\n';
    return 1;
  }
}

SourceArchive SourceManager::resolve(const std::string& name) const {
  Json doc = load();
  const Json* s = doc["sources"].find(name);
  if (!s) throw std::runtime_error("source " + name + " not found");
  Json in = Json::object();
  in.set("index", (*s)["index"]).set("target", host_target());
  Json selected = library_call("catalog.select", in);
  SourceArchive out;
  out.location = archive_location((*s)["location"].str(), selected["url"].str());
  out.sha256 = selected["sha256"].str();
  out.id = identity_of(*s);
  return out;
}

std::string archive_location(const std::string& source, const std::string& archive) {
  std::optional<Url> ref = parse_url(archive);
  if (!ref) throw std::runtime_error("archive URL does not parse");
  if (source.rfind("https://", 0) == 0) {
    std::optional<Url> base = parse_url(source);
    if (!base) throw std::runtime_error("source URL does not parse");
    Url resolved = resolve_url(*base, *ref);
    if (resolved.scheme != "https" || resolved.host() != base->host() || resolved.has_userinfo() ||
        resolved.has_fragment || resolved.has_query) {
      throw std::runtime_error(
          "archive URL must remain on the source HTTPS origin without credentials, query or fragment");
    }
    // One origin can hold many publishers (github.com does), so an archive must also
    // sit under the directory of the configured index.
    std::string directory = base->path.substr(0, base->path.rfind('/') == std::string::npos ? 0 : base->path.rfind('/') + 1);
    std::string lower = resolved.path;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (resolved.path.rfind(directory, 0) != 0 || lower.find("%2f") != std::string::npos) {
      throw std::runtime_error("archive URL must stay under the directory of the source index");
    }
    return resolved.str();
  }
  if (ref->is_absolute() || ref->has_authority || ref->has_query || ref->has_fragment ||
      archive.find_first_of("\\%") != std::string::npos || (!archive.empty() && archive[0] == '/')) {
    throw std::runtime_error("local archive must be a relative path");
  }
  std::string clean = clean_path(archive);
  if (clean == ".." || clean.rfind("../", 0) == 0) throw std::runtime_error("archive escapes source directory");
  return clean_path(join_path(dir_name(source), clean));
}

void SourceManager::import_catalog(const std::string& dir, Streams& io) {
  const std::string root = absolute_path(dir);
  PackageStore catalog(root);
  std::vector<Installed> rows = catalog.list();
  if (rows.empty()) throw std::runtime_error("catalog contains no packages");
  if (!make_dirs(home_)) throw std::runtime_error("cannot create " + home_);
  DirLock lock(join_path(home_, ".sources.lock"), "source writer lock");
  Json doc = load();
  if (doc["sources"].as_object().size() + rows.size() > kMaxSources) throw std::runtime_error("source limit reached");
  const std::string archives = join_path(home_, "source-archives");
  if (!make_dirs(archives)) throw std::runtime_error("cannot create " + archives);
  const std::string stage = make_temp_dir("catalog-", archives);
  bool published = false;
  struct Cleanup {
    const std::string& dir;
    const bool& keep;
    ~Cleanup() {
      if (!keep) remove_all(dir);
    }
  } cleanup{stage, published};

  std::vector<std::string> names;
  Json sources = doc["sources"];
  for (const Installed& row : rows) {
    const std::string id = row.name();
    const std::string name = "catalog-" + sha256_hex(id).substr(0, 16);
    if (sources.find(name)) {
      throw std::runtime_error("source " + name + " already exists for " + id +
                               "; remove it explicitly before importing again");
    }
    const std::string where = join_path(stage, name);
    if (mkdir(where.c_str(), 0700) != 0) throw std::runtime_error("cannot create " + where);
    const std::string archive = join_path(where, "package.zip");
    write_store_zip(row.directory, archive);
    Json digest_in = Json::object();
    digest_in.set("root", where).set("path", "package.zip").set("tree", false);
    const std::string pin = library_call("artifact_digest", digest_in).str();

    // Re-extract and verify the exact bytes being registered, so a changing catalog
    // cannot turn an earlier successful list into an unverified source.
    const std::string verify = make_temp_dir("ext-source-verify-");
    try {
      PackageStore scratch(join_path(verify, "packages"));
      scratch.install_archive(archive, pin, id);
    } catch (...) {
      remove_all(verify);
      throw;
    }
    remove_all(verify);

    Json packages = Json::object();
    Json entry = Json::object();
    entry.set("url", "package.zip").set("sha256", pin);
    packages.set(host_target(), entry);
    Json index = Json::object();
    index.set("format_version", 1).set("name", id).set("packages", packages);
    const std::string index_path = join_path(where, "index.json");
    write_atomic(index_path, index.dump());
    sources.set(name, snapshot(index_path));
    names.push_back(name);
  }
  doc.set("sources", sources);
  save(doc);
  published = true;
  for (const std::string& name : names) {
    io.out << name << '\t' << identity_of(*sources.find(name)) << "\tinstall: ext package install --source " << name << '\n';
  }
}

}  // namespace ext
