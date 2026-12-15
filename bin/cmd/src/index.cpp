#include "index.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <map>
#include <ostream>

#include "download.hpp"
#include "engine.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "package.hpp"
#include "sha256.hpp"
#include "zip.hpp"

namespace ext {

namespace {

namespace fs = std::filesystem;

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string archive_digest(const std::string& path) {
  struct stat st;
  if (stat(path.c_str(), &st) != 0) throw std::runtime_error("stat " + path + ": " + go_errno(errno));
  if (!S_ISREG(st.st_mode) || static_cast<std::uint64_t>(st.st_size) > kMaxArchiveBytes) {
    throw std::runtime_error(path + " is not a bounded regular archive");
  }
  return sha256_hex(read_bounded(path, kMaxArchiveBytes));
}

// The one platform a package is sealed for.
std::string target_of(const Json& manifest) {
  std::string os, arch;
  for (const Json& a : manifest["artifacts"].is_array() ? manifest["artifacts"].as_array() : Json::Array{}) {
    if (!a["os"].str().empty()) {
      if (!os.empty() && os != a["os"].str()) throw std::runtime_error("package declares more than one operating system");
      os = a["os"].str();
    }
    if (!a["arch"].str().empty()) {
      if (!arch.empty() && arch != a["arch"].str()) throw std::runtime_error("package declares more than one architecture");
      arch = a["arch"].str();
    }
  }
  if (os.empty() || arch.empty()) throw std::runtime_error("package must declare an operating system and architecture");
  return os + "/" + arch;
}

std::string write_index(std::string output, const std::vector<std::string>& archives) {
  if (archives.empty() || archives.size() > 256) throw std::runtime_error("expected 1 to 256 package archives");
  output = absolute_path(output);
  const std::string dir = dir_name(output);
  const std::string work = make_temp_dir("ext-package-index-");
  struct Cleanup {
    std::string d;
    ~Cleanup() { remove_all(d); }
  } cleanup{work};
  std::string name;
  std::map<std::string, std::pair<std::string, std::string>> packages;  // target -> url, digest
  for (std::size_t i = 0; i < archives.size(); ++i) {
    const std::string path = absolute_path(archives[i]);
    const std::string base = fs::path(path).filename().string();
    if (dir_name(path) != dir || lower(path) == lower(output) || !safe_archive_path(base) ||
        base.find_first_of(" %?#:") != std::string::npos) {
      throw std::runtime_error("archive \"" + path + "\" needs a URL-safe filename beside the index");
    }
    const std::string digest = archive_digest(path);
    // Each target gets a fresh store: identical revisions can have different manifest bytes per target.
    const std::string root = join_path(work, std::to_string(i));
    Json manifest;
    try {
      manifest = PackageStore(root).install_archive(path, digest).manifest;
    } catch (const std::exception& e) {
      throw std::runtime_error("verify " + base + ": " + e.what());
    }
    remove_all(root);
    const std::string id = manifest["identity"]["id"].str();
    if (name.empty()) {
      name = id;
    } else if (name != id) {
      throw std::runtime_error("index cannot mix different packages");
    }
    std::string target;
    try {
      target = target_of(manifest);
    } catch (const std::exception& e) {
      throw std::runtime_error("archive " + base + ": " + e.what());
    }
    if (packages.count(target)) throw std::runtime_error("index repeats platform " + target);
    packages[target] = {base, digest};
  }
  Json entries = Json::object();
  for (const auto& [target, v] : packages) {
    Json e = Json::object();
    e.set("url", v.first).set("sha256", v.second);
    entries.set(target, e);
  }
  Json index = Json::object();
  index.set("format_version", 1).set("name", name).set("packages", entries);
  library_call("catalog.validate", index);
  const std::string contents = index.dump_indent_go() + "\n";
  write_atomic(output, contents);
  chmod(output.c_str(), 0644);
  return sha256_hex(contents);
}

}  // namespace

int run_package_index(const Args& args, Streams& io) {
  if (args.size() < 2) {
    io.err << "usage: ext package index <output> <archive>...\n";
    return 2;
  }
  try {
    const std::string digest = write_index(args[0], Args(args.begin() + 1, args.end()));
    io.out << "wrote package index " << args[0] << "\nsha256: " << digest << '\n';
    return 0;
  } catch (const std::exception& e) {
    io.err << "ext: package index: " << e.what() << '\n';
    return 1;
  }
}

}  // namespace ext
