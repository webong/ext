#include "inventory.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <ostream>
#include <set>
#include <thread>

#include "engine.hpp"
#include "home.hpp"
#include "ledger.hpp"
#include "platform.hpp"

#ifndef _WIN32
extern char** environ;
#endif

namespace ext {

const char* const kInventoryUsage =
    "usage: ext package inventory [--installer NAME] [--scope ID] [--json]\n"
    "       ext package inventory scan [--installer NAME] [--json]";

namespace {

constexpr const char* kContract = "ext.adapter";
constexpr const char* kVersion = "2.0";
constexpr const char* kProtocol = "ext.adapter/2.0";
constexpr const char* kScope = "ext.adapter/2.0";  // where an adapter's trust is recorded
constexpr const char* kOperation = "inventory";
constexpr int kTimeoutSeconds = 30;
constexpr std::size_t kMaxReportBytes = 4u << 20;
constexpr unsigned kParallel = 4;

std::string now_rfc3339() {
  std::tm tm{};
  utc_time(std::time(nullptr), &tm);
  char buffer[32];
  std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buffer;
}

// ---- the installer adapters ----

bool offers_inventory(const Json& manifest) {
  for (const Json& contract : manifest["contracts"].as_array()) {
    if (contract["name"].str() != kContract) continue;
    for (const Json& operation : contract["operations"].as_array()) {
      if (operation["name"].str() == kOperation) return true;
    }
  }
  return false;
}

// An entrypoint that runs as a command of the adapter protocol: no server to start, so the
// package can be run once, as a snapshot, with the operation as its argument.
bool has_command_entrypoint(const Json& manifest) {
  for (const Json& entry : manifest["entrypoints"].as_array()) {
    if (entry["runtime"].str() != "argv") continue;
    for (const Json& protocol : entry["protocols"].as_array()) {
      if (protocol.str() == kProtocol) return true;
    }
  }
  return false;
}

struct Adapter {
  Installed package;
  bool runnable = false;  // trusted, and something this host can start
  std::string name() const { return package.name(); }
};

std::vector<Adapter> adapters(const PackageStore& store, const Trust& trust) {
  std::vector<Adapter> found;
  const Listing listing = store.list_unverified();
  for (const Installed& p : listing.packages) {
    if (!p.supports(kContract, kVersion) || !offers_inventory(p.manifest)) continue;
    Adapter adapter;
    adapter.package = p;
    // A package whose bytes no longer match what was installed is reported by the engine as an
    // error: it is simply not one this host may run.
    try {
      adapter.runnable = has_command_entrypoint(p.manifest) && !p.has_requirements() &&
                         trust.trusted_in(store, p, kScope);
    } catch (const std::exception&) {
      adapter.runnable = false;
    }
    found.push_back(std::move(adapter));
  }
  std::sort(found.begin(), found.end(), [](const Adapter& a, const Adapter& b) { return a.name() < b.name(); });
  return found;
}

// ---- running one adapter ----

struct Outcome {
  bool ok = false;
  std::string code;    // when it is not ok: the contract's code
  std::string report;  // what the adapter wrote to its standard output
};

std::vector<std::string> adapter_environment(const std::string& id) {
  static const std::set<std::string> ours{"EXT_ADAPTER_API", "EXT_ADAPTER_NAME", "EXT_ADAPTER_COMMAND",
                                          "EXT_ADAPTER_REAL_COMMAND", "EXT_PROJECT_DIR", "EXT_PROFILE"};
  std::vector<std::string> env;
  for (char** e = environ; e && *e; ++e) {
    const std::string entry = *e;
    if (!ours.count(entry.substr(0, entry.find('=')))) env.push_back(entry);
  }
  std::string project;
  if (const char* cwd = std::getenv("PWD")) project = cwd;
  env.push_back(std::string("EXT_ADAPTER_API=") + kVersion);
  env.push_back("EXT_ADAPTER_NAME=" + id);
  env.push_back("EXT_ADAPTER_COMMAND=" + id);
  env.push_back("EXT_ADAPTER_REAL_COMMAND=");
  env.push_back("EXT_PROJECT_DIR=" + project);
  env.push_back("EXT_PROFILE=");
  return env;
}

// Runs the adapter's `inventory` through the pledge library: a private copy of the package that
// was reviewed and is trusted, the exact environment given, no input, and bounds on time and
// output. This host only decides what to run and what the answer means.
Outcome run_adapter(const PackageStore& store, const Trust& trust, const std::string& id) {
  Outcome outcome;
  Json in = Json::object();
  in.set("packages_root", store.root()).set("home", store.home()).set("id", id)
      .set("layout", PackageStore::layout());
  Json approval = Json::object();
  approval.set("path", trust.path()).set("scope", kScope);
  in.set("trust", approval);
  in.set("contract", kContract).set("version", kVersion).set("protocol", kProtocol).set("operation", kOperation);
  Json environment = Json::array();
  for (const std::string& entry : adapter_environment(id)) environment.push(entry);
  in.set("environment", environment);
  in.set("timeout_ms", kTimeoutSeconds * 1000).set("max_stdout", static_cast<std::int64_t>(kMaxReportBytes))
      .set("max_stderr", 4096);
  try {
    const Json out = library_call("package_run", in);
    const std::string state = out["state"].str();
    if (state == "ok") {
      outcome.ok = true;
      outcome.report = out["stdout"].str();
    } else if (state == "timeout" || state == "too_large") {
      outcome.code = state;
    } else if (state == "invalid_output") {
      outcome.code = "invalid";
    } else {
      outcome.code = "io";
    }
  } catch (const EngineError& e) {
    // A package that is not trusted, or is not the one that was reviewed, is refused.
    outcome.code = e.code == "denied" || e.code == "mismatch" ? "denied" : "io";
  } catch (const std::exception&) {
    outcome.code = "io";
  }
  return outcome;
}

// ---- the ledger ----

LedgerObject open_ledger(const PackageStore& store) {
  Json config = Json::object();
  config.set("object", "store").set("backend", "file").set("path", ledger_path(store.home()));
  return LedgerObject::open(config);
}

// Publishes one run to the installer's namespace. The ledger library owns the namespace, the
// rules and the commit; a null report records a failed run and changes no record.
void record(LedgerObject& ledger, const std::string& installer, const Json* report, const Json& run) {
  Json in = Json::object();
  in.set("installer", installer).set("report", report ? *report : Json()).set("run", run);
  ledger.call("inventory_record", in);
}

struct Result {
  std::string installer;
  bool ok = false;
  std::string code;
  std::string at;
  std::string record_error;  // the ledger could not take the outcome
};

Json run_record(const std::string& status, const std::string& code, const std::string& at) {
  Json run = Json::object();
  run.set("status", status);
  if (!code.empty()) run.set("code", code);
  run.set("at", at);
  return run;
}

// One installer: run, decode, publish. A run that failed is recorded as such and changes no
// record, so a failed scan is never mistaken for removed software.
Result scan_one(const PackageStore& store, const Trust& trust, LedgerObject& ledger, std::mutex& ledger_mutex,
                const std::string& installer) {
  Result result;
  result.installer = installer;
  Outcome outcome = run_adapter(store, trust, installer);
  result.at = now_rfc3339();
  Json report;
  if (outcome.ok) {
    try {
      report = Json::parse(outcome.report);
      if (!report.is_object()) throw JsonError("not an object");
    } catch (const std::exception&) {
      outcome.ok = false;
      outcome.code = "invalid";
    }
  }
  std::lock_guard<std::mutex> lock(ledger_mutex);
  try {
    if (outcome.ok) {
      try {
        record(ledger, installer, &report, run_record("ok", "", result.at));
        result.ok = true;
        return result;
      } catch (const LedgerError& e) {
        // A report the ledger refuses (a secret-like attribute, say) leaves the records as they were.
        outcome.code = e.code;
      }
    }
    result.code = outcome.code.empty() ? "io" : outcome.code;
    record(ledger, installer, nullptr, run_record("failed", result.code, result.at));
  } catch (const std::exception& e) {
    result.ok = false;
    result.record_error = e.what();
  }
  return result;
}

// ---- the view ----

struct Options {
  bool scan = false;
  bool json = false;
  std::string installer, scope;
};

bool parse_options(const Args& args, Options* options) {
  std::size_t index = 0;
  if (!args.empty() && args[0] == "scan") {
    options->scan = true;
    index = 1;
  }
  for (; index < args.size(); ++index) {
    const std::string& arg = args[index];
    if (arg == "--json") {
      options->json = true;
    } else if (arg == "--installer" || (arg == "--scope" && !options->scan)) {
      if (index + 1 >= args.size() || args[index + 1].empty()) return false;
      (arg == "--installer" ? options->installer : options->scope) = args[++index];
    } else {
      return false;
    }
  }
  return true;
}

// ---- text ----

std::size_t width_of(const std::string& text) {
  std::size_t n = 0;
  for (unsigned char c : text) n += (c & 0xC0) != 0x80;
  return n;
}

// Columns of consecutive lines line up, as text/tabwriter does with two spaces of padding: a
// cell ends in a tab, the last cell of a line does not, and a column is the run of consecutive
// lines that have a cell at its index.
struct Line {
  std::vector<std::string> cells;
  std::string tail;
};

void print_table(std::ostream& out, const std::vector<Line>& lines) {
  std::size_t columns = 0;
  for (const Line& line : lines) columns = std::max(columns, line.cells.size());
  std::vector<std::vector<std::size_t>> width(lines.size(), std::vector<std::size_t>(columns, 0));
  for (std::size_t column = 0; column < columns; ++column) {
    std::size_t i = 0;
    while (i < lines.size()) {
      if (lines[i].cells.size() <= column) {
        ++i;
        continue;
      }
      std::size_t j = i, widest = 0;
      while (j < lines.size() && lines[j].cells.size() > column) widest = std::max(widest, width_of(lines[j++].cells[column]));
      for (std::size_t k = i; k < j; ++k) width[k][column] = widest + 2;
      i = j;
    }
  }
  for (std::size_t i = 0; i < lines.size(); ++i) {
    for (std::size_t column = 0; column < lines[i].cells.size(); ++column) {
      out << lines[i].cells[column] << std::string(width[i][column] - width_of(lines[i].cells[column]), ' ');
    }
    out << lines[i].tail << '\n';
  }
}

std::string dash(const std::string& value) {
  const auto first = value.find_first_not_of(" \t\r\n");
  return first == std::string::npos ? "-" : value;
}

void print_view(std::ostream& out, const Json& view, bool runnable) {
  const std::string installer = view["installer"].str();
  if (!view["scanned"].as_bool()) {
    if (!runnable) out << installer << ": not scanned (adapter not trusted or not runnable here)\n";
    else out << installer << ": not scanned yet (run ext package inventory scan)\n";
    return;
  }
  const Json& last = view["last_run"];
  if (last["status"].str() == "failed") {
    out << installer << ": last scan failed at " << last["at"].str() << " (" << last["code"].str()
        << "); showing what earlier scans saw\n";
  } else {
    out << installer << ": last scanned " << last["at"].str() << '\n';
  }
  std::vector<Line> lines;
  for (const Json& scope : view["scopes"].as_array()) {
    std::string coverage = scope["coverage"]["state"].str();
    if (!scope["coverage"]["reason"].str().empty()) coverage += " (" + scope["coverage"]["reason"].str() + ")";
    std::string where = scope["location"].str();
    if (where.empty()) where = scope["id"].str();
    Line header;
    header.cells = {"  scope " + scope["id"].str(), where, coverage, "observed " + scope["observed_at"].str()};
    header.tail = std::to_string(scope["installations"].as_array().size()) + " installed, " +
                  std::to_string(scope["instances"].as_array().size()) + " instances";
    lines.push_back(header);
    for (const Json& item : scope["installations"].as_array()) {
      Line line;
      line.cells = {"    " + item["package"].str(), dash(item["version"].str()), item["kind"].str()};
      line.tail = dash(item["provenance"]["source"].str());
      lines.push_back(line);
    }
    for (const Json& item : scope["instances"].as_array()) {
      Line line;
      line.cells = {"    " + item["id"].str(), item["state"].str(), item["kind"].str()};
      line.tail = dash(item["installation"].str());
      lines.push_back(line);
    }
  }
  print_table(out, lines);
}

int run_view(const PackageStore& store, const Trust& trust, const Options& options, Streams& io) {
  std::vector<Adapter> found = adapters(store, trust);
  std::vector<Adapter> chosen;
  for (const Adapter& adapter : found) {
    if (options.installer.empty() || adapter.name() == options.installer) chosen.push_back(adapter);
  }
  if (!options.installer.empty() && chosen.empty()) {
    io.err << "ext: no installed adapter " << options.installer << " declares inventory\n";
    return 2;
  }
  LedgerObject ledger = open_ledger(store);
  Json views = Json::array();
  std::vector<bool> runnable;
  for (const Adapter& adapter : chosen) {
    Json view_in = Json::object();
    view_in.set("installer", adapter.name());
    Json view = ledger.call("inventory_view", view_in);
    if (!options.scope.empty()) {
      Json kept = Json::array();
      for (const Json& scope : view["scopes"].as_array()) {
        if (scope["id"].str() == options.scope) kept.push(scope);
      }
      view.set("scopes", kept);
    }
    view.set("runnable", adapter.runnable);
    views.push(view);
    runnable.push_back(adapter.runnable);
  }
  if (options.json) {
    Json doc = Json::object();
    doc.set("installers", views).set("version", 1);
    io.out << doc.dump_indent_go() << '\n';
    return 0;
  }
  if (chosen.empty()) {
    io.out << "no installed adapter declares inventory\n";
    return 0;
  }
  for (std::size_t i = 0; i < views.as_array().size(); ++i) {
    if (i > 0) io.out << '\n';
    print_view(io.out, views.as_array()[i], runnable[i]);
  }
  return 0;
}

// ---- the scan ----

int run_scan(const PackageStore& store, const Trust& trust, const Options& options, Streams& io) {
  std::vector<Adapter> found = adapters(store, trust);
  std::vector<std::string> names;
  for (const Adapter& adapter : found) {
    if (!adapter.runnable) continue;
    if (options.installer.empty() || adapter.name() == options.installer) names.push_back(adapter.name());
  }
  if (!options.installer.empty() && names.empty()) {
    const bool known = std::any_of(found.begin(), found.end(), [&](const Adapter& a) { return a.name() == options.installer; });
    io.err << "ext: " << (known ? "adapter " + options.installer + " is not trusted or not runnable here"
                                 : "no installed adapter " + options.installer + " declares inventory")
           << '\n';
    return 2;
  }
  LedgerObject ledger = open_ledger(store);
  std::mutex ledger_mutex;
  std::vector<Result> results(names.size());
  std::atomic<std::size_t> next{0};
  std::vector<std::thread> workers;
  const unsigned count = static_cast<unsigned>(std::min<std::size_t>(kParallel, names.size()));
  for (unsigned w = 0; w < count; ++w) {
    workers.emplace_back([&] {
      for (std::size_t i = next++; i < names.size(); i = next++) {
        results[i] = scan_one(store, trust, ledger, ledger_mutex, names[i]);
      }
    });
  }
  for (std::thread& worker : workers) worker.join();

  bool recorded_all = true;
  std::size_t succeeded = 0;
  for (const Result& result : results) {
    if (!result.record_error.empty()) {
      recorded_all = false;
      io.err << "ext: could not record inventory of " << result.installer << ": " << result.record_error << '\n';
    } else if (!result.ok) {
      io.err << "ext: inventory unavailable for " << result.installer << " (" << result.code << "); earlier records kept\n";
    } else {
      ++succeeded;
    }
  }
  if (options.json) {
    Json list = Json::array();
    for (const Result& result : results) {
      Json item = Json::object();
      item.set("installer", result.installer).set("status", result.ok ? "ok" : "failed");
      if (!result.code.empty()) item.set("code", result.code);
      item.set("at", result.at);
      list.push(item);
    }
    Json doc = Json::object();
    doc.set("results", list).set("version", 1);
    io.out << doc.dump_indent_go() << '\n';
  } else {
    io.out << "observed the inventory of " << succeeded << " of " << results.size() << " installers\n";
  }
  return recorded_all ? 0 : 1;
}

}  // namespace

int run_package_inventory(const PackageStore& store, const Trust& trust, const Args& args, Streams& io) {
  Options options;
  if (!parse_options(args, &options)) {
    io.err << kInventoryUsage << '\n';
    return 2;
  }
  try {
    return options.scan ? run_scan(store, trust, options, io) : run_view(store, trust, options, io);
  } catch (const std::exception& e) {
    io.err << "ext: package inventory: " << e.what() << '\n';
    return 1;
  }
}

}  // namespace ext
