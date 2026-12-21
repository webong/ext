#include "graph.hpp"

#include "platform.hpp"


#include <chrono>
#include <ostream>

#include "engine.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "ledger.hpp"
#include "ledger_objects.hpp"
#include "lock.hpp"

namespace ext {

namespace {

const char* const kUsage = "usage: ext package graph migrate --store <path> [--backend=file|sqlite | --provider <id>]";

using Clock = std::chrono::steady_clock;

// The milliseconds left of the deadline, as the ledger takes them.
std::int64_t remaining_ms(Clock::time_point deadline) {
  const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
  if (left <= 0) throw std::runtime_error("context deadline exceeded");
  return left;
}

Json migrate(const PackageStore& packages, const Trust& trust, const std::string& backend,
             const std::string& provider, const std::string& path) {
  struct stat st;
  if (provider.empty()) {
    if (stat(path.c_str(), &st) != 0) throw std::runtime_error("stat " + path + ": " + go_errno(errno));
    if (backend == "file" && !S_ISDIR(st.st_mode)) throw std::runtime_error("file Ledger path \"" + path + "\" must be a directory");
    if (backend == "sqlite" && (!S_ISREG(st.st_mode) || st.st_size == 0)) {
      throw std::runtime_error("SQLite Ledger path \"" + path + "\" must be a nonempty regular file");
    }
  }
  const auto deadline = Clock::now() + std::chrono::minutes(5);

  Json in = Json::object();
  in.set("packages", Json::array()).set("os", platform_os()).set("arch", platform_arch());
  const Json projection = library_call("package.graph", in);
  const Json& schema = projection["schema"];
  if (schema["namespace"].str() != "ext.package") {
    throw std::runtime_error("the installed Plugin library projects \"" + schema["namespace"].str() + "\", expected ext.package");
  }
  if (!provider.empty()) {
    PackageWriterLock lock(packages.home());
    LedgerObjectBackend adapter(packages, trust, provider, path);
    ext_ledger_store* raw = nullptr;
    const int opened = ext_ledger_store_open_backend(nullptr, adapter.backend(), nullptr, &raw);
    if (opened != EXT_LEDGER_OK) throw std::runtime_error("open addon Ledger: " + std::string(ext_ledger_code_name(opened)));
    struct Close {
      ext_ledger_store* store;
      ~Close() { ext_ledger_store_close(store); }
    } close{raw};
    const std::string text = schema.dump();
    char* out = nullptr;
    std::size_t len = 0;
    const int status = ext_ledger_store_migrate_namespace(raw, nullptr, "ext.plugin", text.data(), text.size(), &out, &len);
    if (status != EXT_LEDGER_OK) throw std::runtime_error("migrate addon Ledger: " + std::string(ext_ledger_code_name(status)));
    Json result;
    try {
      result = Json::parse(std::string(out, len));
    } catch (...) {
      ext_ledger_free(out);
      throw;
    }
    ext_ledger_free(out);
    return result;
  }
  auto open_store = [&](const std::string& kind) {
    Json config = Json::object();
    config.set("object", "store").set("backend", kind).set("path", path).set("timeout_ms", remaining_ms(deadline));
    return LedgerObject::open(config);
  };
  if (backend == "file") {
    // A read-only open tells an existing store from an empty directory without creating a ledger there.
    try {
      open_store("reader");
    } catch (const std::exception& e) {
      throw std::runtime_error("open existing Ledger \"" + path + "\": " + e.what());
    }
  }
  LedgerObject db = [&] {
    try {
      return open_store(backend);
    } catch (const std::exception& e) {
      throw std::runtime_error("open Ledger \"" + path + "\": " + e.what());
    }
  }();
  Json call = Json::object();
  call.set("from", "ext.plugin").set("schema", schema).set("timeout_ms", remaining_ms(deadline));
  return db.call("migrate_namespace", call);
}

}  // namespace

int run_package_graph(const PackageStore& packages, const Trust& trust, const Args& args, Streams& io) {
  if (args.size() == 1 && (args[0] == "help" || args[0] == "--help" || args[0] == "-h")) {
    io.out << kUsage << '\n';
    return 0;
  }
  if (args.empty() || args[0] != "migrate") {
    io.err << kUsage << '\n';
    return 2;
  }
  std::string path, backend = "file", provider;
  bool backend_set = false;
  bool bad = false;
  std::size_t i = 1;
  for (; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "--") {
      ++i;
      break;
    }
    if (a.size() < 2 || a[0] != '-') break;
    const std::size_t dashes = a[1] == '-' ? 2 : 1;
    std::string name = a.substr(dashes), value;
    const std::size_t eq = name.find('=');
    const bool inline_value = eq != std::string::npos;
    if (inline_value) {
      value = name.substr(eq + 1);
      name = name.substr(0, eq);
    }
    if (name == "h" || name == "help") {
      io.err << kUsage << "\n  -backend string\n    \tBuilt-in Ledger backend (file or sqlite; default file)\n"
             << "  -provider string\n    \tInstalled object storage addon ID\n"
             << "  -store string\n    \tLedger directory or addon store location\n";
      return 0;
    }
    std::string* target = name == "store" ? &path : name == "backend" ? &backend : name == "provider" ? &provider : nullptr;
    if (!target) {
      io.err << "flag provided but not defined: -" << name << '\n';
      bad = true;
      break;
    }
    if (!inline_value) {
      if (i + 1 >= args.size()) {
        io.err << "flag needs an argument: -" << name << '\n';
        bad = true;
        break;
      }
      value = args[++i];
    }
    *target = value;
    if (name == "backend") backend_set = true;
  }
  if (bad || i < args.size() || path.empty() || (backend != "file" && backend != "sqlite") ||
      (!provider.empty() && backend_set)) {
    io.err << kUsage << "\n  -backend string\n    \tBuilt-in Ledger backend (file or sqlite; default file)\n"
           << "  -provider string\n    \tInstalled object storage addon ID\n"
           << "  -store string\n    \tLedger directory or addon store location\n";
    return 2;
  }
  try {
    const Json r = migrate(packages, trust, backend, provider, path);
    Json out = Json::object();
    for (const char* key : {"copied_vertices", "copied_edges", "rewritten_references", "removed_vertices", "removed_edges"}) {
      out.set(key, r[key]);
    }
    io.out << out.dump_go() << '\n';
    return 0;
  } catch (const std::exception& e) {
    io.err << "ext: package graph migrate: " << e.what() << '\n';
    return 1;
  }
}

}  // namespace ext
