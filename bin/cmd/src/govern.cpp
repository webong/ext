#include "govern.hpp"

#include <cstdio>
#include <ctime>
#include <ostream>
#include <string>
#include <vector>

#include "home.hpp"
#include "ledger.hpp"
#include "text.hpp"

namespace ext {

namespace {

const char* const kGovernUsage =
    "usage: ext package govern bind <consumer> <requirement> [--pin ID] [--json]\n"
    "       ext package govern unbind <consumer> <capability>\n"
    "       ext package govern bindings [--consumer NAME] [--json]\n"
    "       ext package govern drift [--consumer NAME] [--json]\n"
    "       ext package govern audit [--json]";

std::string now_rfc3339() {
  const std::time_t t = std::time(nullptr);
  std::tm gm{};
#ifdef _WIN32
  gmtime_s(&gm, &t);
#else
  gmtime_r(&t, &gm);
#endif
  char buf[80];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                gm.tm_year + 1900, gm.tm_mon + 1, gm.tm_mday,
                gm.tm_hour, gm.tm_min, gm.tm_sec);
  return buf;
}

LedgerObject open_ledger_rw(const PackageStore& store) {
  Json cfg = Json::object();
  cfg.set("object", "store").set("backend", "file").set("path", ledger_path(store.home()));
  return LedgerObject::open(cfg);
}

bool parse_req(const std::string& spec, Json* out, std::string* error) {
  if (spec.empty()) {
    *error = "empty requirement";
    return false;
  }
  const std::size_t colon = spec.find(':');
  const std::string main_part = (colon == std::string::npos) ? spec : spec.substr(0, colon);
  Json programs = Json::array();
  if (colon != std::string::npos) {
    const std::string list = spec.substr(colon + 1);
    std::size_t start = 0;
    while (start <= list.size()) {
      std::size_t comma = list.find(',', start);
      if (comma == std::string::npos) comma = list.size();
      std::string p = list.substr(start, comma - start);
      if (!p.empty()) programs.push(Json(p));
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

int run_bind(const PackageStore& store, const Args& args, Streams& io) {
  if (args.size() < 2) {
    io.err << kGovernUsage << '\n';
    return 2;
  }
  const std::string consumer = args[0];
  const std::string raw_req = args[1];
  std::string pin;
  bool json_out = false;
  for (std::size_t i = 2; i < args.size(); ++i) {
    if (args[i] == "--json") {
      json_out = true;
    } else if (args[i] == "--pin" && i + 1 < args.size()) {
      pin = args[++i];
    } else {
      io.err << kGovernUsage << '\n';
      return 2;
    }
  }
  Json req;
  std::string err;
  if (!parse_req(raw_req, &req, &err)) {
    io.err << "ext: package govern bind: " << err << '\n';
    return 2;
  }
  LedgerObject ledger = open_ledger_rw(store);
  Json resolve_in = Json::object();
  resolve_in.set("requirement", req).set("verify_paths", false);
  if (!pin.empty()) {
    Json pol = Json::object();
    pol.set("pin", pin);
    resolve_in.set("policy", pol);
  }
  Json resolved = ledger.call("resolve", resolve_in);
  if (resolved["status"].str() != "resolved") {
    if (json_out) io.out << resolved.dump() << '\n';
    else io.err << "ext: package govern bind: requirement \"" << raw_req << "\" is " << resolved["status"].str() << '\n';
    return 1;
  }
  const Json& detail = resolved["chosen_detail"];
  Json binding = Json::object();
  binding.set("consumer", consumer)
      .set("capability", req["capability"].str())
      .set("claim_id", resolved["chosen"].str())
      .set("installation", detail["installation"].str())
      .set("installer", detail["installer"].str())
      .set("version", detail["version"].str())
      .set("pinned", !pin.empty())
      .set("bound_at", now_rfc3339());
  if (!req["constraint"].str().empty()) binding.set("constraint", req["constraint"].str());

  Json bind_in = Json::object();
  bind_in.set("binding", binding);
  Json committed = ledger.call("govern_bind", bind_in);
  if (json_out) {
    Json out = Json::object();
    out.set("id", committed["id"].str()).set("binding", binding);
    io.out << out.dump() << '\n';
  } else {
    io.out << "bound " << consumer << " " << req["capability"].str() << " -> "
           << detail["installer"].str() << ":" << detail["installation"].str()
           << " (" << detail["version"].str() << ")\n";
  }
  return 0;
}

int run_unbind(const PackageStore& store, const Args& args, Streams& io) {
  if (args.size() != 2) {
    io.err << kGovernUsage << '\n';
    return 2;
  }
  LedgerObject ledger = open_ledger_rw(store);
  Json in = Json::object();
  in.set("consumer", args[0]).set("capability", args[1]);
  ledger.call("govern_unbind", in);
  io.out << "unbound " << args[0] << " " << args[1] << '\n';
  return 0;
}

int run_bindings(const PackageStore& store, const Args& args, Streams& io) {
  std::string consumer;
  bool json_out = false;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "--json") json_out = true;
    else if (args[i] == "--consumer" && i + 1 < args.size()) consumer = args[++i];
    else { io.err << kGovernUsage << '\n'; return 2; }
  }
  LedgerObject ledger = open_ledger_rw(store);
  Json in = Json::object();
  if (!consumer.empty()) in.set("consumer", consumer);
  Json res = ledger.call("govern_bindings", in);
  if (json_out) {
    io.out << res.dump() << '\n';
    return 0;
  }
  std::vector<Row> rows{{"CONSUMER", "CAPABILITY", "INSTALLER", "INSTALLATION", "VERSION", "PINNED"}};
  if (res["bindings"].is_array()) {
    for (const Json& b : res["bindings"].as_array()) {
      rows.push_back({b["consumer"].str(), b["capability"].str(), b["installer"].str(),
                      b["installation"].str(), b["version"].str(),
                      b["pinned"].is_bool() && b["pinned"].as_bool() ? "yes" : "no"});
    }
  }
  io.out << format_table(rows);
  return 0;
}

int run_drift(const PackageStore& store, const Args& args, Streams& io) {
  std::string consumer;
  bool json_out = false;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "--json") json_out = true;
    else if (args[i] == "--consumer" && i + 1 < args.size()) consumer = args[++i];
    else { io.err << kGovernUsage << '\n'; return 2; }
  }
  LedgerObject ledger = open_ledger_rw(store);
  Json in = Json::object();
  if (!consumer.empty()) in.set("consumer", consumer);
  Json report = ledger.call("govern_drift", in);
  if (json_out) {
    io.out << report.dump() << '\n';
  } else {
    std::vector<Row> rows{{"CONSUMER", "CAPABILITY", "STATUS", "BOUND", "CURRENT", "REASON"}};
    if (report["items"].is_array()) {
      for (const Json& it : report["items"].as_array()) {
        rows.push_back({it["consumer"].str(), it["capability"].str(), it["status"].str(),
                        it["bound_version"].str(), it["current_version"].str(), it["reason"].str()});
      }
    }
    io.out << format_table(rows);
  }
  return report["status"].str() == "ok" ? 0 : 1;
}

int run_audit(const PackageStore& store, const Trust& trust, const Args& args, Streams& io) {
  bool json_out = false;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "--json") json_out = true;
    else { io.err << kGovernUsage << '\n'; return 2; }
  }
  LedgerObject ledger = open_ledger_rw(store);
  Listing listing = store.list_unverified();
  Grants grants(store.home());

  Json pkgs = Json::array();
  for (const Installed& p : listing.packages) {
    std::string tstate = "untrusted";
    try {
      TrustState ts = trust.state_in(store, p, Trust::package_scope(p));
      if (ts == TrustState::Trusted) tstate = "trusted";
      else if (trust.recorded(p.name())) tstate = "changed";
    } catch (const std::exception&) {
      tstate = "error";
    }
    Json item = Json::object();
    item.set("id", p.name()).set("version", p.version()).set("trust", tstate);
    pkgs.push(std::move(item));
  }
  Json all_grants = grants.list();
  Json priv_view = ledger.call("privilege_view", Json::object());
  Json drift = ledger.call("govern_drift", Json::object());

  Json report = Json::object();
  report.set("packages", pkgs)
      .set("grants", all_grants)
      .set("privilege_records", priv_view["records"])
      .set("drift", drift);
  if (json_out) {
    io.out << report.dump() << '\n';
  } else {
    io.out << "packages: " << pkgs.as_array().size() << '\n'
           << "elevation grants: " << (all_grants.is_array() ? all_grants.as_array().size() : 0) << '\n'
           << "privilege events: "
           << (priv_view["records"].is_array() ? priv_view["records"].as_array().size() : 0) << '\n'
           << "bindings: " << drift["total"].as_int()
           << " (ok=" << drift["ok"].as_int()
           << ", drifted=" << drift["drifted"].as_int()
           << ", missing=" << drift["missing"].as_int()
           << ", unscanned=" << drift["unscanned"].as_int() << ")\n";
  }
  return drift["status"].str() == "ok" ? 0 : 1;
}

}  // namespace

int run_package_govern(const PackageStore& store, const Trust& trust, const Args& args, Streams& io) {
  if (args.empty()) {
    io.err << kGovernUsage << '\n';
    return 2;
  }
  const std::string sub = args[0];
  const Args rest(args.begin() + 1, args.end());
  try {
    if (sub == "bind") return run_bind(store, rest, io);
    if (sub == "unbind") return run_unbind(store, rest, io);
    if (sub == "bindings") return run_bindings(store, rest, io);
    if (sub == "drift") return run_drift(store, rest, io);
    if (sub == "audit") return run_audit(store, trust, rest, io);
    io.err << "ext: unknown govern command \"" << sub << "\"\n" << kGovernUsage << '\n';
    return 2;
  } catch (const std::exception& e) {
    io.err << "ext: package govern " << sub << ": " << e.what() << '\n';
    return 1;
  }
}

}  // namespace ext
