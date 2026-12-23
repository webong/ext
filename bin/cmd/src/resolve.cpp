#include "resolve.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <ostream>
#include <set>
#include <sstream>
#include <thread>

#include "engine.hpp"
#include "home.hpp"
#include "ledger.hpp"
#include "platform.hpp"

namespace ext {

const char* const kClaimsUsage =
    "usage: ext package claims [--adapter NAME] [--json]\n"
    "       ext package claims scan [--adapter NAME] [--json]";

const char* const kResolveUsage =
    "usage: ext package resolve [REQUIREMENT...] [--file PATH] [--pin ID] [--require-pin] "
    "[--prefer-installer NAME]... [--json]\n"
    "       ext package resolve [REQUIREMENT...] [--file PATH] [--pin ID] [--require-pin] "
    "[--prefer-installer NAME]... --exec -- COMMAND [ARGS...]";

namespace {

constexpr const char* kContract = "ext.adapter";
constexpr const char* kVersion = "2.0";
constexpr const char* kProtocol = "ext.adapter/2.0";
constexpr const char* kScope = "ext.adapter/2.0";
constexpr const char* kOperation = "claims";
constexpr int kTimeoutSeconds = 30;
constexpr std::size_t kMaxReportBytes = 4u << 20;
constexpr std::size_t kMaxReqFileBytes = 1u << 20;
constexpr unsigned kParallel = 4;

std::string now_rfc3339() {
  std::tm tm{};
  utc_time(std::time(nullptr), &tm);
  char buffer[32];
  std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buffer;
}

bool offers_claims(const Json& manifest) {
  for (const Json& contract : manifest["contracts"].as_array()) {
    if (contract["name"].str() != kContract) continue;
    for (const Json& operation : contract["operations"].as_array()) {
      if (operation["name"].str() == kOperation) return true;
    }
  }
  return false;
}

bool has_command_entrypoint(const Json& manifest) {
  for (const Json& entry : manifest["entrypoints"].as_array()) {
    if (entry["runtime"].str() != "argv") continue;
    for (const Json& protocol : entry["protocols"].as_array()) {
      if (protocol.str() == kProtocol) return true;
    }
  }
  return false;
}

struct ClaimAdapter {
  Installed package;
  bool runnable = false;
  std::string name() const { return package.name(); }
};

std::vector<ClaimAdapter> claiming_adapters(const PackageStore& store, const Trust& trust) {
  std::vector<ClaimAdapter> found;
  const Listing listing = store.list_unverified();
  for (const Installed& p : listing.packages) {
    if (!p.supports(kContract, kVersion) || !offers_claims(p.manifest)) continue;
    ClaimAdapter adapter;
    adapter.package = p;
    try {
      adapter.runnable = has_command_entrypoint(p.manifest) && !p.has_requirements() &&
                         trust.trusted_in(store, p, kScope);
    } catch (const std::exception&) {
      adapter.runnable = false;
    }
    found.push_back(std::move(adapter));
  }
  std::sort(found.begin(), found.end(), [](const ClaimAdapter& a, const ClaimAdapter& b) {
    return a.name() < b.name();
  });
  return found;
}

LedgerObject open_ledger_rw(const PackageStore& store) {
  Json config = Json::object();
  config.set("object", "store").set("backend", "file").set("path", ledger_path(store.home()));
  return LedgerObject::open(config);
}

// Read-only store open: never creates or modifies files on disk when no ledger exists yet.
LedgerObject open_ledger_ro(const PackageStore& store) {
  const std::string path = ledger_path(store.home());
  Json config = Json::object();
  config.set("object", "store");
  if (link_stat(path).exists) {
    config.set("backend", "reader").set("path", path);
  } else {
    config.set("backend", "memory");
  }
  return LedgerObject::open(config);
}

// ---- running one claiming adapter ----

struct ClaimOutcome {
  bool ok = false;
  std::string code;
  std::string report;
};

ClaimOutcome run_claim_adapter(const PackageStore& store, const Trust& trust, const std::string& id,
                               const std::string& inventory_json) {
  ClaimOutcome outcome;
  Json in = Json::object();
  in.set("packages_root", store.root()).set("home", store.home()).set("id", id)
      .set("layout", PackageStore::layout());
  Json approval = Json::object();
  approval.set("path", trust.path()).set("scope", kScope);
  in.set("trust", approval);
  in.set("contract", kContract).set("version", kVersion).set("protocol", kProtocol).set("operation", kOperation);
  Json environment = Json::array();
  for (char** e = environment_strings(); e && *e; ++e) {
    if (**e != '=') environment.push(std::string(*e));
  }
  in.set("environment", environment);
  Json adapter = Json::object();
  if (const char* project = std::getenv("PWD")) adapter.set("project", std::string(project));
  in.set("adapter", adapter);
  in.set("stdin", inventory_json);
  in.set("timeout_ms", kTimeoutSeconds * 1000)
      .set("max_stdout", static_cast<std::int64_t>(kMaxReportBytes))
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
    outcome.code = e.code == "denied" || e.code == "mismatch" ? "denied" : "io";
  } catch (const std::exception&) {
    outcome.code = "io";
  }
  return outcome;
}

Json run_record(const std::string& status, const std::string& code, const std::string& at) {
  Json run = Json::object();
  run.set("status", status);
  if (!code.empty()) run.set("code", code);
  run.set("at", at);
  return run;
}

void record_claims(LedgerObject& ledger, const std::string& adapter, const Json* report, const Json& run) {
  Json in = Json::object();
  in.set("adapter", adapter).set("report", report ? *report : Json()).set("run", run);
  ledger.call("claims_record", in);
}

struct ClaimScanResult {
  std::string adapter;
  bool ok = false;
  std::string code;
  std::string at;
  std::string record_error;
};

ClaimScanResult scan_one_claimant(const PackageStore& store, const Trust& trust, LedgerObject& ledger,
                                  std::mutex& ledger_mutex, const std::string& adapter,
                                  const std::string& inventory_json) {
  ClaimScanResult result;
  result.adapter = adapter;
  ClaimOutcome outcome = run_claim_adapter(store, trust, adapter, inventory_json);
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
        record_claims(ledger, adapter, &report, run_record("ok", "", result.at));
        result.ok = true;
        return result;
      } catch (const LedgerError& e) {
        outcome.code = e.code;
      }
    }
    result.code = outcome.code.empty() ? "io" : outcome.code;
    record_claims(ledger, adapter, nullptr, run_record("failed", result.code, result.at));
  } catch (const std::exception& e) {
    result.ok = false;
    result.record_error = e.what();
  }
  return result;
}

// ---- claims command ----

struct ClaimsOptions {
  bool scan = false;
  bool json = false;
  std::string adapter;
};

bool parse_claims_options(const Args& args, ClaimsOptions* options) {
  std::size_t index = 0;
  if (!args.empty() && args[0] == "scan") {
    options->scan = true;
    index = 1;
  }
  for (; index < args.size(); ++index) {
    const std::string& arg = args[index];
    if (arg == "--json") {
      options->json = true;
    } else if (arg == "--adapter") {
      if (index + 1 >= args.size() || args[index + 1].empty()) return false;
      options->adapter = args[++index];
    } else {
      return false;
    }
  }
  return true;
}

void print_claims_view(std::ostream& out, const Json& view, bool runnable) {
  const std::string adapter = view["adapter"].str();
  if (!view["scanned"].as_bool()) {
    if (!runnable) out << adapter << ": not scanned (adapter not trusted or not runnable here)\n";
    else out << adapter << ": not scanned yet (run ext package claims scan)\n";
    return;
  }
  const Json& last = view["last_run"];
  if (last["status"].str() == "failed") {
    out << adapter << ": last scan failed at " << last["at"].str() << " (" << last["code"].str()
        << "); showing what earlier scans saw\n";
  } else {
    std::string cov = view["coverage"]["state"].str();
    if (!view["coverage"]["reason"].str().empty()) cov += " (" + view["coverage"]["reason"].str() + ")";
    out << adapter << ": last scanned " << last["at"].str() << " (" << (cov.empty() ? "complete" : cov) << ")\n";
  }
  for (const Json& claim : view["claims"].as_array()) {
    out << "  " << claim["id"].str() << "  " << claim["capability"].str() << "  " << claim["version"].str()
        << "  installation=" << claim["installation"].str() << '\n';
  }
}

int run_claims_view(const PackageStore& store, const Trust& trust, const ClaimsOptions& options, Streams& io) {
  std::vector<ClaimAdapter> found = claiming_adapters(store, trust);
  std::vector<ClaimAdapter> chosen;
  for (const ClaimAdapter& a : found) {
    if (options.adapter.empty() || a.name() == options.adapter) chosen.push_back(a);
  }
  if (!options.adapter.empty() && chosen.empty()) {
    io.err << "ext: no installed adapter " << options.adapter << " declares claims\n";
    return 2;
  }
  LedgerObject ledger = open_ledger_ro(store);
  Json views = Json::array();
  std::vector<bool> runnable;
  for (const ClaimAdapter& a : chosen) {
    Json in = Json::object();
    in.set("adapter", a.name());
    Json view = ledger.call("claims_view", in);
    view.set("runnable", a.runnable);
    views.push(view);
    runnable.push_back(a.runnable);
  }
  if (options.json) {
    Json doc = Json::object();
    doc.set("adapters", views).set("version", 1);
    io.out << doc.dump_indent_go() << '\n';
    return 0;
  }
  if (chosen.empty()) {
    io.out << "no installed adapter declares claims\n";
    return 0;
  }
  for (std::size_t i = 0; i < views.as_array().size(); ++i) {
    if (i > 0) io.out << '\n';
    print_claims_view(io.out, views.as_array()[i], runnable[i]);
  }
  return 0;
}

int run_claims_scan(const PackageStore& store, const Trust& trust, const ClaimsOptions& options, Streams& io) {
  std::vector<ClaimAdapter> found = claiming_adapters(store, trust);
  std::vector<std::string> names;
  for (const ClaimAdapter& a : found) {
    if (!a.runnable) continue;
    if (options.adapter.empty() || a.name() == options.adapter) names.push_back(a.name());
  }
  if (!options.adapter.empty() && names.empty()) {
    const bool known = std::any_of(found.begin(), found.end(), [&](const ClaimAdapter& a) {
      return a.name() == options.adapter;
    });
    io.err << "ext: "
           << (known ? "adapter " + options.adapter + " is not trusted or not runnable here"
                     : "no installed adapter " + options.adapter + " declares claims")
           << '\n';
    return 2;
  }
  LedgerObject ledger = open_ledger_rw(store);
  const std::string inventory_json = ledger.call("resolve_inventory", Json::object()).dump();
  std::mutex ledger_mutex;
  std::vector<ClaimScanResult> results(names.size());
  std::atomic<std::size_t> next{0};
  std::vector<std::thread> workers;
  const unsigned count = static_cast<unsigned>(std::min<std::size_t>(kParallel, names.size()));
  for (unsigned w = 0; w < count; ++w) {
    workers.emplace_back([&] {
      for (std::size_t i = next++; i < names.size(); i = next++) {
        results[i] = scan_one_claimant(store, trust, ledger, ledger_mutex, names[i], inventory_json);
      }
    });
  }
  for (std::thread& worker : workers) worker.join();

  bool recorded_all = true;
  std::size_t succeeded = 0;
  for (const ClaimScanResult& result : results) {
    if (!result.record_error.empty()) {
      recorded_all = false;
      io.err << "ext: could not record claims of " << result.adapter << ": " << result.record_error << '\n';
    } else if (!result.ok) {
      io.err << "ext: claims unavailable for " << result.adapter << " (" << result.code << "); earlier records kept\n";
    } else {
      ++succeeded;
    }
  }
  if (options.json) {
    Json list = Json::array();
    for (const ClaimScanResult& result : results) {
      Json item = Json::object();
      item.set("adapter", result.adapter).set("status", result.ok ? "ok" : "failed");
      if (!result.code.empty()) item.set("code", result.code);
      item.set("at", result.at);
      list.push(item);
    }
    Json doc = Json::object();
    doc.set("results", list).set("version", 1);
    io.out << doc.dump_indent_go() << '\n';
  } else {
    io.out << "observed claims of " << succeeded << " of " << results.size() << " adapters\n";
  }
  return recorded_all ? 0 : 1;
}

// ---- resolve command ----

struct ResolveOptions {
  bool json = false;
  bool exec = false;
  bool require_pin = false;
  std::string file;
  std::string package_id;
  std::string pin;
  std::vector<std::string> prefer_installers;
  std::vector<std::string> raw_requirements;
  std::vector<std::string> command;
};

bool parse_resolve_options(const Args& args, ResolveOptions* o, std::string* error) {
  bool in_command = false;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (in_command) {
      o->command.push_back(arg);
      continue;
    }
    if (arg == "--") {
      in_command = true;
      continue;
    }
    if (arg == "--json") {
      o->json = true;
    } else if (arg == "--exec") {
      o->exec = true;
    } else if (arg == "--require-pin") {
      o->require_pin = true;
    } else if (arg == "--file") {
      if (i + 1 >= args.size() || args[i + 1].empty()) {
        *error = "--file requires a path";
        return false;
      }
      o->file = args[++i];
    } else if (arg == "--package") {
      if (i + 1 >= args.size() || args[i + 1].empty()) {
        *error = "--package requires an installed package id";
        return false;
      }
      o->package_id = args[++i];
    } else if (arg == "--pin") {
      if (i + 1 >= args.size() || args[i + 1].empty()) {
        *error = "--pin requires a claim or installation ID";
        return false;
      }
      o->pin = args[++i];
    } else if (arg == "--prefer-installer") {
      if (i + 1 >= args.size() || args[i + 1].empty()) {
        *error = "--prefer-installer requires an installer name";
        return false;
      }
      o->prefer_installers.push_back(args[++i]);
    } else if (arg.rfind("--", 0) == 0) {
      *error = "unknown flag " + arg;
      return false;
    } else {
      o->raw_requirements.push_back(arg);
    }
  }
  if (o->json && o->exec) {
    *error = "--json and --exec cannot be combined";
    return false;
  }
  if (o->exec && o->command.empty()) {
    *error = "--exec requires a command after --";
    return false;
  }
  if (!o->exec && !o->command.empty()) {
    *error = "command arguments require --exec";
    return false;
  }
  if (o->raw_requirements.empty() && o->file.empty()) {
    *error = "at least one requirement or --file is required";
    return false;
  }
  return true;
}

bool parse_requirement_spec(const std::string& spec, Json* out, std::string* error) {
  if (spec.empty()) {
    *error = "empty requirement";
    return false;
  }
  std::string main_part = spec;
  Json programs = Json::array();
  const std::size_t colon = spec.rfind(':');
  if (colon != std::string::npos) {
    main_part = spec.substr(0, colon);
    const std::string list = spec.substr(colon + 1);
    if (list.empty()) {
      *error = "empty program list in requirement \"" + spec + "\"";
      return false;
    }
    for (std::size_t start = 0; start <= list.size();) {
      std::size_t comma = list.find(',', start);
      if (comma == std::string::npos) comma = list.size();
      const std::string prog = list.substr(start, comma - start);
      if (prog.empty()) {
        *error = "empty program name in requirement \"" + spec + "\"";
        return false;
      }
      programs.push(prog);
      if (comma == list.size()) break;
      start = comma + 1;
    }
  }
  std::string capability = main_part;
  std::string constraint;
  const std::size_t op_pos = main_part.find_first_of("><=^~");
  if (op_pos != std::string::npos) {
    capability = main_part.substr(0, op_pos);
    constraint = main_part.substr(op_pos);
  }
  if (capability.empty()) {
    *error = "missing capability name in requirement \"" + spec + "\"";
    return false;
  }
  Json req = Json::object();
  req.set("capability", capability);
  if (!constraint.empty()) req.set("constraint", constraint);
  if (!programs.as_array().empty()) req.set("programs", programs);
  *out = std::move(req);
  return true;
}

struct FileSpec {
  std::vector<Json> requirements;
  std::map<std::string, std::string> pins;
  std::vector<std::string> installers;
  bool require_pin = false;
};

FileSpec load_requirements_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("cannot read " + path + ": " + std::strerror(errno));
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string body = ss.str();
  if (body.size() > kMaxReqFileBytes) throw std::runtime_error(path + ": file too large");
  Json doc = Json::parse(body);
  if (!doc.is_object() || doc["version"].as_int() != 1 || !doc["requirements"].is_array()) {
    throw std::runtime_error(path + ": expected version 1 requirements object");
  }
  FileSpec spec;
  for (const Json& req : doc["requirements"].as_array()) {
    if (!req.is_object()) throw std::runtime_error(path + ": requirement must be an object");
    spec.requirements.push_back(req);
  }
  if (doc["policy"].is_object()) {
    const Json& pol = doc["policy"];
    if (pol["require_pin"].is_bool()) spec.require_pin = pol["require_pin"].as_bool();
    if (pol["installers"].is_array()) {
      for (const Json& inst : pol["installers"].as_array()) {
        if (!inst.str().empty()) spec.installers.push_back(inst.str());
      }
    }
    if (pol["pins"].is_object()) {
      for (const auto& [cap, pin] : pol["pins"].as_object()) {
        if (!pin.str().empty()) spec.pins[cap] = pin.str();
      }
    }
  }
  return spec;
}

std::string format_requirement(const Json& req) {
  std::string out = req["capability"].str();
  if (!req["constraint"].str().empty()) out += req["constraint"].str();
  if (req["programs"].is_array() && !req["programs"].as_array().empty()) {
    out += ":";
    const auto& progs = req["programs"].as_array();
    for (std::size_t i = 0; i < progs.size(); ++i) {
      if (i > 0) out += ",";
      out += progs[i].str();
    }
  }
  return out;
}

void print_resolution(std::ostream& out, const Json& item) {
  const Json& req = item["requirement"];
  const std::string status = item["status"].str();
  out << format_requirement(req) << ": " << status;
  if (status == "resolved") {
    out << " (" << item["rule"].str() << " -> " << item["chosen"].str() << ")\n";
    const Json& detail = item["chosen_detail"];
    if (detail.is_object()) {
      out << "  installation: " << detail["installation"].str()
          << " (installer=" << detail["installer"].str()
          << ", scope=" << detail["scope_kind"].str()
          << ", version=" << detail["version"].str()
          << ", coverage=" << detail["coverage"].str() << ")\n";
    }
    const Json& binding = item["binding"];
    if (binding.is_object()) {
      if (binding["env"].is_object()) {
        for (const auto& [k, v] : binding["env"].as_object()) {
          out << "  env " << k << "=" << v.str() << '\n';
        }
      }
      if (binding["path"].is_array()) {
        for (const Json& p : binding["path"].as_array()) {
          out << "  path " << p.str() << '\n';
        }
      }
      if (binding["programs"].is_object()) {
        for (const auto& [name, path] : binding["programs"].as_object()) {
          out << "  program " << name << "=" << path.str() << '\n';
        }
      }
    }
  } else {
    out << '\n';
    const Json& searched = item["searched"];
    if (searched.is_object()) {
      const std::size_t n_inst = searched["installers"].is_array() ? searched["installers"].as_array().size() : 0;
      const std::size_t n_cl = searched["claimants"].is_array() ? searched["claimants"].as_array().size() : 0;
      const std::int64_t n_tot = searched["total_claims"].is_number() ? searched["total_claims"].as_int() : 0;
      out << "  searched: " << n_inst << " installers, " << n_cl << " claimants, " << n_tot << " claims\n";
    }
    const Json& fallback = item["install_fallback"];
    if (fallback.is_array() && !fallback.as_array().empty()) {
      out << "  install fallback (ext.action/v1):";
      for (const Json& f : fallback.as_array()) out << ' ' << f["package"].str();
      out << '\n';
    }
  }
  if (item["alternatives"].is_array() && !item["alternatives"].as_array().empty()) {
    out << "  alternatives:\n";
    for (const Json& a : item["alternatives"].as_array()) {
      out << "    - " << a["id"].str() << " (installer=" << a["installer"].str()
          << ", scope=" << a["scope_kind"].str() << ", version=" << a["version"].str() << ")\n";
    }
  }
  if (item["excluded"].is_object() && !item["excluded"].as_object().empty()) {
    out << "  excluded:\n";
    for (const auto& [cid, reason] : item["excluded"].as_object()) {
      out << "    - " << cid << ": " << reason.str() << '\n';
    }
  }
}

int exec_with_bindings(const std::vector<Json>& resolved_items, const std::vector<std::string>& command,
                       Streams& io) {
  std::map<std::string, std::string> env_map;
  for (char** e = environment_strings(); e && *e; ++e) {
    std::string entry = *e;
    std::size_t eq = entry.find('=');
    if (eq == std::string::npos || eq == 0) continue;
    env_map[entry.substr(0, eq)] = entry.substr(eq + 1);
  }

  std::vector<std::string> prepended_paths;
  std::set<std::string> seen_paths;
  std::map<std::string, std::string> bound_programs;
  for (const Json& item : resolved_items) {
    const Json& binding = item["binding"];
    if (!binding.is_object()) continue;
    if (binding["env"].is_object()) {
      for (const auto& [k, v] : binding["env"].as_object()) {
        env_map[k] = v.str();
      }
    }
    if (binding["path"].is_array()) {
      for (const Json& p : binding["path"].as_array()) {
        const std::string dir = p.str();
        if (!dir.empty() && seen_paths.insert(dir).second) prepended_paths.push_back(dir);
      }
    }
    if (binding["programs"].is_object()) {
      for (const auto& [name, path] : binding["programs"].as_object()) {
        if (!path.str().empty() && !bound_programs.count(name)) bound_programs[name] = path.str();
      }
    }
  }

#ifdef _WIN32
  constexpr char kPathSep = ';';
#else
  constexpr char kPathSep = ':';
#endif
  if (!prepended_paths.empty()) {
    std::string combined;
    for (std::size_t i = 0; i < prepended_paths.size(); ++i) {
      if (i > 0) combined += kPathSep;
      combined += prepended_paths[i];
    }
    const auto it = env_map.find("PATH");
    if (it != env_map.end() && !it->second.empty()) {
      combined += kPathSep;
      combined += it->second;
    }
    env_map["PATH"] = combined;
  }

  std::vector<std::string> env_vec;
  env_vec.reserve(env_map.size());
  for (const auto& [k, v] : env_map) env_vec.push_back(k + "=" + v);

  std::string program = command[0];
  const bool has_sep = program.find('/') != std::string::npos
#ifdef _WIN32
                       || program.find('\\') != std::string::npos
#endif
      ;
  if (!has_sep) {
    const auto prog_it = bound_programs.find(program);
    if (prog_it != bound_programs.end()) {
      program = prog_it->second;
    } else {
      const auto path_it = env_map.find("PATH");
      const std::string found = find_in_path_list(program, path_it != env_map.end() ? path_it->second : "");
      if (found.empty()) {
        io.err << "ext: package resolve --exec: command not found: " << command[0] << '\n';
        return 127;
      }
      program = found;
    }
  }

  int exec_errno = 0;
  const int rc = run_inherited(program, command, env_vec, &exec_errno);
  if (exec_errno != 0) {
    io.err << "ext: package resolve --exec: " << program << ": " << std::strerror(exec_errno) << '\n';
    return 127;
  }
  return rc;
}

}  // namespace

int run_package_claims(const PackageStore& store, const Trust& trust, const Args& args, Streams& io) {
  ClaimsOptions options;
  if (!parse_claims_options(args, &options)) {
    io.err << kClaimsUsage << '\n';
    return 2;
  }
  try {
    return options.scan ? run_claims_scan(store, trust, options, io)
                        : run_claims_view(store, trust, options, io);
  } catch (const std::exception& e) {
    io.err << "ext: package claims: " << e.what() << '\n';
    return 1;
  }
}

int run_package_resolve(const PackageStore& store, const Args& args, Streams& io) {
  ResolveOptions options;
  std::string error;
  if (!parse_resolve_options(args, &options, &error)) {
    io.err << "ext: package resolve: " << error << '\n' << kResolveUsage << '\n';
    return 2;
  }
  try {
    FileSpec file_spec;
    if (!options.file.empty()) file_spec = load_requirements_file(options.file);

    std::vector<Json> requirements = file_spec.requirements;
    if (!options.package_id.empty()) {
      Installed pkg = store.load(options.package_id);
      const Json& creqs = pkg.manifest["capabilityRequirements"];
      if (creqs.is_array()) {
#ifdef __APPLE__
        const std::string host_os = "darwin";
#elif defined(_WIN32)
        const std::string host_os = "windows";
#else
        const std::string host_os = "linux";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
        const std::string host_arch = "arm64";
#else
        const std::string host_arch = "amd64";
#endif
        for (const Json& cr : creqs.as_array()) {
          const std::string req_os = cr["os"].str();
          const std::string req_arch = cr["arch"].str();
          if (!req_os.empty() && req_os != host_os) continue;
          if (!req_arch.empty() && req_arch != host_arch) continue;
          Json req = Json::object();
          req.set("capability", cr["capability"].str());
          if (!cr["constraint"].str().empty()) req.set("constraint", cr["constraint"].str());
          if (cr["programs"].is_array() && !cr["programs"].as_array().empty()) {
            req.set("programs", cr["programs"]);
          }
          requirements.push_back(std::move(req));
        }
      }
    }
    for (const std::string& raw : options.raw_requirements) {
      Json req;
      if (!parse_requirement_spec(raw, &req, &error)) {
        io.err << "ext: package resolve: " << error << '\n';
        return 2;
      }
      requirements.push_back(std::move(req));
    }
    if (requirements.empty()) {
      io.err << "ext: package resolve: no requirements declared\n";
      return 2;
    }

    LedgerObject ledger = open_ledger_ro(store);
    std::vector<Json> results;
    bool any_unsatisfied = false;
    bool any_ambiguous = false;
    for (const Json& req : requirements) {
      Json policy = Json::object();
      const std::string cap = req["capability"].str();
      if (!options.pin.empty()) {
        policy.set("pin", options.pin);
      } else if (file_spec.pins.count(cap)) {
        policy.set("pin", file_spec.pins[cap]);
      }
      if (options.require_pin || file_spec.require_pin) policy.set("require_pin", true);

      std::vector<std::string> pref = options.prefer_installers;
      for (const std::string& inst : file_spec.installers) {
        if (std::find(pref.begin(), pref.end(), inst) == pref.end()) pref.push_back(inst);
      }
      if (!pref.empty()) {
        Json arr = Json::array();
        for (const std::string& inst : pref) arr.push(inst);
        policy.set("installers", arr);
      }

      Json in = Json::object();
      in.set("requirement", req).set("policy", policy).set("verify_paths", true);
      Json answer = ledger.call("resolve", in);
      answer.set("requirement", req);
      const std::string status = answer["status"].str();
      if (status == "unsatisfied") {
        any_unsatisfied = true;
        Json fallback = Json::array();
        try {
          Listing listing = store.list_unverified();
          for (const Installed& pkg : listing.packages) {
            bool has_action = false;
            const Json& contracts = pkg.manifest["contracts"];
            if (contracts.is_array()) {
              for (const Json& c : contracts.as_array()) {
                if (c["name"].str() != "ext.adapter" || c["version"].str() != "2.0") continue;
                const Json& ops = c["operations"];
                if (!ops.is_array()) continue;
                for (const Json& op : ops.as_array()) {
                  if (op["name"].str() == "action") has_action = true;
                }
              }
            }
            if (has_action) {
              Json entry = Json::object();
              entry.set("package", pkg.name()).set("contract", "ext.action/v1");
              fallback.push(std::move(entry));
            }
          }
        } catch (const std::exception&) {
        }
        if (!fallback.as_array().empty()) answer.set("install_fallback", std::move(fallback));
      } else if (status == "ambiguous") any_ambiguous = true;
      results.push_back(std::move(answer));
    }

    const std::string overall = any_unsatisfied ? "unsatisfied" : (any_ambiguous ? "ambiguous" : "resolved");
    if (options.exec) {
      if (overall != "resolved") {
        for (const Json& item : results) {
          if (item["status"].str() != "resolved") print_resolution(io.err, item);
        }
        return 1;
      }
      return exec_with_bindings(results, options.command, io);
    }

    if (options.json) {
      Json arr = Json::array();
      for (const Json& item : results) arr.push(item);
      Json doc = Json::object();
      doc.set("version", 1).set("status", overall).set("effects", Json::array()).set("results", arr);
      io.out << doc.dump_indent_go() << '\n';
    } else {
      for (std::size_t i = 0; i < results.size(); ++i) {
        if (i > 0) io.out << '\n';
        print_resolution(io.out, results[i]);
      }
    }
    return overall == "resolved" ? 0 : 1;
  } catch (const LedgerError& e) {
    io.err << "ext: package resolve: " << e.what() << '\n';
    return e.code == "invalid" ? 2 : 1;
  } catch (const std::exception& e) {
    io.err << "ext: package resolve: " << e.what() << '\n';
    return 1;
  }
}

}  // namespace ext
