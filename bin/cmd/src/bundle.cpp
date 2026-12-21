#include "bundle.hpp"

#include <algorithm>
#include <map>
#include <ostream>
#include <set>

#include "engine.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "libcmd.hpp"
#include "native.hpp"
#include "lock.hpp"
#include "package.hpp"
#include "sha256.hpp"
#include "url.hpp"

namespace ext {

namespace {

const char* const kUsage =
    "usage: ext bundle plan|inspect|install <bundle.json> \n       ext bundle fetch ... | bind ...";
constexpr std::uint64_t kMaxBundleBytes = 4u << 20;

std::pair<std::string, std::string> split_target(const std::string& target) {
  const std::size_t slash = target.find('/');
  if (slash == std::string::npos) throw std::runtime_error("bundle target must be os/arch");
  return {target.substr(0, slash), target.substr(slash + 1)};
}

Json resolve_input(const Json& manifests, const std::string& os, const std::string& arch) {
  Json in = Json::object();
  in.set("packages", manifests).set("os", os).set("arch", arch);
  return in;
}

}  // namespace

std::string bundle_archive_path(const std::string& bundle_file, const std::string& source) {
  std::optional<Url> u = parse_url(source);
  if (!u) throw std::runtime_error("archive URL does not parse");
  if (u->is_absolute()) {
    if (u->scheme != "https" || u->host().empty() || u->has_userinfo() || u->has_query || u->has_fragment) {
      throw std::runtime_error("archive requires HTTPS without credentials, query or fragment");
    }
    return u->str();
  }
  if (u->has_authority || u->has_query || u->has_fragment || source.find_first_of("\\%") != std::string::npos ||
      (!source.empty() && source[0] == '/')) {
    throw std::runtime_error("archive must be relative to the bundle or HTTPS");
  }
  const std::string clean = clean_path(source);
  if (clean == ".." || clean.rfind("../", 0) == 0) throw std::runtime_error("archive escapes bundle directory");
  return clean_path(join_path(dir_name(bundle_file), clean));
}

int BundleManager::run(const Args& args, Streams& io) {
  if (!args.empty() && (args[0] == "fetch" || args[0] == "bind")) return run_library_command(args, io, downloads_);
  if (args.empty() || args[0] == "help" || args[0] == "--help") {
    io.out << kUsage << '\n';
    return run_library_command({"help"}, io, downloads_);
  }
  if (args.size() != 2 || (args[0] != "plan" && args[0] != "inspect" && args[0] != "install")) {
    io.err << kUsage << '\n';
    return 2;
  }
  try {
    run_one(args[0], args[1], io);
  } catch (const std::exception& e) {
    io.err << "ext: bundle: " << e.what() << '\n';
    return 1;
  }
  return 0;
}

void BundleManager::run_one(const std::string& op, const std::string& file_arg, Streams& io) {
  const std::string file = absolute_path(file_arg);
  const Json data = Json::parse(read_bounded(file, kMaxBundleBytes));
  Json plan = library_call("bundle.plan", data);

  if (!data.is_object() || !data["packages"].is_array()) throw std::runtime_error("bundle has no packages");
  const std::string target = data["target"].str();
  const auto [target_os, target_arch] = split_target(target);

  Json manifests = Json::array();
  Json canonical_packages = Json::array();
  for (const Json& item : data["packages"].as_array()) {
    manifests.push(item["manifest"]);
    Json archive = Json::object();
    archive.set("source", item["archive"]["source"]).set("sha256", item["archive"]["sha256"]);
    Json entry = Json::object();
    entry.set("manifest", item["manifest"]).set("archive", archive);
    canonical_packages.push(entry);
  }
  plan = library_call("package.resolve_for", resolve_input(manifests, target_os, target_arch));

  const std::vector<NativePlan> native_plans = plan_native(data, target);
  Json canonical = Json::object();
  canonical.set("apiVersion", data["apiVersion"]).set("target", target).set("packages", canonical_packages);
  if (!native_plans.empty()) {
    Json jobs = Json::array();
    for (const Json& job : data["native"].as_array()) {
      Json j = Json::object();
      j.set("citation", job["citation"]).set("drivers", job["drivers"]).set("dir", job["dir"]);
      if (!job["package"].str().empty()) j.set("package", job["package"]);
      jobs.push(j);
    }
    canonical.set("native", jobs);
  }
  const std::string digest = sha256_hex(canonical.dump_go());

  if (op != "install") {
    Json out = Json::object();
    out.set("digest", digest).set("bundle", canonical).set("plan", plan);
    if (!native_plans.empty()) {
      Json natives = Json::array();
      for (const NativePlan& n : native_plans) natives.push(n.to_json());
      out.set("native", natives);
    }
    io.out << out.dump_go() << '\n';
    return;
  }
  const std::string host = std::string(platform_os()) + "/" + platform_arch();
  if (!canonical_packages.as_array().empty() && target != host) {
    throw std::runtime_error("bundle targets " + target + ", host is " + host);
  }

  PackageWriterLock lock(home_);
  std::string artifact_root;
  if (!native_plans.empty()) artifact_root = native_artifact_root(home_, target);
  const std::string stage = make_temp_dir(".ext-bundle-stage-", artifact_root);
  struct Cleanup {
    std::string d;
    ~Cleanup() { remove_all(d); }
  } cleanup{stage};
  PackageStore staged(join_path(stage, "packages"));

  DownloadOptions downloads = downloads_;
  downloads.timeout_seconds = 600;
  const std::vector<PreparedNative> natives = prepare_native(home_, data, native_plans, artifact_root, stage, downloads);
  std::map<std::string, Json> items;
  std::map<std::string, std::string> archives;
  std::map<std::string, std::string> pins;
  std::size_t index = 0;
  // Verify every archive and its exact pinned manifest before publishing any.
  for (const Json& item : data["packages"].as_array()) {
    const std::string id = item["manifest"]["identity"]["id"].str();
    items[id] = item;
    const std::string source = bundle_archive_path(file, item["archive"]["source"].str());
    const std::string local = join_path(stage, "archive-" + std::to_string(index++));
    const std::string pin = item["archive"]["sha256"].str();
    try {
      if (source.rfind("https://", 0) == 0) {
        download(source, local, kMaxArchiveBytes, downloads);
      } else {
        copy_new_file(source, local, kMaxArchiveBytes);
      }
      Installed actual = staged.install_archive(local, pin, id);
      if (actual.manifest != item["manifest"]) {
        throw std::runtime_error("archive manifest differs from pinned manifest for " + id);
      }
    } catch (const std::exception& e) {
      const std::string message = e.what();
      if (message.rfind("archive manifest differs", 0) == 0) throw;
      throw std::runtime_error("prepare " + id + ": " + message);
    }
    archives[id] = local;
    pins[id] = pin;
  }

  PackageStore installed(packages_root(home_));
  Json projected = Json::array();
  for (const Installed& row : installed.list()) {
    if (!items.count(row.name())) projected.push(row.manifest);
  }
  for (const Json& item : data["packages"].as_array()) projected.push(item["manifest"]);
  Json resolved;
  try {
    resolved = library_call("package.resolve_for", resolve_input(projected, platform_os(), platform_arch()));
  } catch (const std::exception& e) {
    throw std::runtime_error(std::string("bundle conflicts with installed dependencies: ") + e.what());
  }
  Json order = Json::array();
  std::map<std::string, const PreparedNative*> native_by_id;
  for (const PreparedNative& n : natives) {
    order.push(n.id);
    native_by_id[n.id] = &n;
  }
  if (resolved["order"].is_array()) {
    for (const Json& identity : resolved["order"].as_array()) {
      if (items.count(identity["id"].str())) order.push(identity["id"].str());
    }
  }
  publish(
      order, digest, artifact_root,
      [&](const std::string& id) {
        if (auto it = native_by_id.find(id); it != native_by_id.end()) {
          it->second->publish();
          return;
        }
        installed.install_archive(archives[id], pins[id], id);
      },
      io);
}

// Records progress but never treats the journal as proof that installed bytes are
// valid: a retry asks the store to reconcile every pinned package.
void BundleManager::publish(const Json& order, const std::string& digest, const std::string& artifact_root,
                            const std::function<void(const std::string&)>& install, Streams& io) {
  Json completed = Json::array();
  std::string state = "installing", error;
  auto journal = [&] {
    Json j = Json::object();
    j.set("digest", digest).set("state", state).set("completed", completed);
    if (!error.empty()) j.set("error", error);
    if (!artifact_root.empty()) j.set("artifactRoot", artifact_root);
    return j;
  };
  save_journal(journal());
  for (const Json& identity : order.as_array()) {
    const std::string& id = identity.as_string();
    try {
      install(id);
    } catch (const std::exception& e) {
      state = "partial";
      error = e.what();
      std::string saved = "<nil>";
      try {
        save_journal(journal());
      } catch (const std::exception& se) {
        saved = se.what();
      }
      throw std::runtime_error("install " + id + " after " + std::to_string(completed.as_array().size()) +
                               " items: " + e.what() + " (journal: " + saved + "); rerun the same bundle to resume");
    }
    completed.push(id);
    try {
      save_journal(journal());
    } catch (const std::exception& e) {
      throw std::runtime_error("item " + id + " published but journal failed: " + e.what() + "; rerun to reconcile");
    }
  }
  state = "complete";
  save_journal(journal());
  io.out << journal().dump_go() << '\n';
}

void BundleManager::save_journal(const Json& journal) const {
  const std::string dir = join_path(home_, "bundles");
  if (!make_dirs(dir)) throw std::runtime_error("cannot create " + dir);
  std::string id = journal["digest"].str();
  if (!journal["artifactRoot"].str().empty()) id += "-" + sha256_hex(journal["artifactRoot"].str());
  write_atomic(join_path(dir, id + ".json"), journal.dump_indent() + "\n");
}

}  // namespace ext
