// Tests for "ext package govern": bind, bindings, rules, drift detection, unbind, and
// unified cross-manager audit (packages, grants, privilege events, drift).
#include <unistd.h>

#include <sstream>

#include "check.hpp"
#include "fsutil.hpp"
#include "govern.hpp"
#include "home.hpp"
#include "ledger.hpp"
#include "package.hpp"
#include "platform.hpp"

using namespace ext;

namespace {

std::string temp_dir() {
  char tmpl[] = "/tmp/ext-govern-test-XXXXXX";
  return mkdtemp(tmpl);
}

}  // namespace

int main() {
  const std::string home = temp_dir();
  ext::make_directory(home);
  PackageStore store(packages_root(home));
  ext::make_directory(store.root());
  Trust trust(home);

  // Seed ledger with homebrew inventory + java claim for openjdk@17.
  Json cfg = Json::object();
  cfg.set("object", "store").set("backend", "file").set("path", ledger_path(home));
  {
    LedgerObject ledger = LedgerObject::open(cfg);
    ledger.call("inventory_record", Json::parse(
        R"({"installer":"homebrew","run":{"status":"ok","at":"2026-12-23T12:00:00Z"},)"
        R"("report":{"version":1,"all_scopes":true,)"
        R"("scopes":[{"id":"system","kind":"system","location":"/opt/homebrew","coverage":{"state":"complete"},"observed_at":"2026-12-23T12:00:00Z"}],)"
        R"("installations":[{"id":"openjdk@17","scope":"system","kind":"runtime","package":"openjdk@17","version":"17.0.13"}],)"
        R"("instances":[]}})"));
    Json inv = ledger.call("resolve_inventory", Json::object());
    const std::string inst_key = inv["installations"].as_array()[0]["vertex_id"].str();
    ledger.call("claims_record", Json::parse(
        R"json({"adapter":"java","run":{"status":"ok","at":"2026-12-23T12:00:00Z"},"report":{"version":1,"coverage":{"state":"complete"},"observed_at":"2026-12-23T12:00:00Z","claims":[{"id":"openjdk17","installation":")json" +
        inst_key +
        R"json(","capability":"jdk","version":"17.0.13","binding":{"env":{},"path":[],"programs":{}}}]}})json"));
  }

  auto run = [&](const Args& a, std::string* out_s, std::string* err_s) {
    std::ostringstream out_ss, err_ss;
    Streams io{out_ss, err_ss};
    int rc = run_package_govern(store, trust, a, io);
    if (out_s) *out_s = out_ss.str();
    if (err_s) *err_s = err_ss.str();
    return rc;
  };

  std::string out_s, err_s;
  // 1. Bind repo/app to jdk>=17,<22.
  CHECK_EQ(run({"bind", "repo/app", "jdk>=17,<22", "--json"}, &out_s, &err_s), 0);
  Json bound = Json::parse(out_s);
  CHECK_EQ(bound["binding"]["version"].str(), std::string("17.0.13"));

  // 2. List bindings.
  CHECK_EQ(run({"bindings", "--consumer", "repo/app", "--json"}, &out_s, &err_s), 0);
  CHECK_EQ(Json::parse(out_s)["bindings"].as_array().size(), std::size_t(1));

  // 3. Drift check is clean (exit 0).
  CHECK_EQ(run({"drift", "--json"}, &out_s, &err_s), 0);
  CHECK_EQ(Json::parse(out_s)["status"].str(), std::string("ok"));

  // 4. Audit is clean (exit 0).
  CHECK_EQ(run({"audit", "--json"}, &out_s, &err_s), 0);
  Json audit = Json::parse(out_s);
  CHECK_EQ(audit["drift"]["ok"].as_int(), std::int64_t(1));

  // 5. Homebrew updates openjdk@17 to 17.0.14.
  {
    LedgerObject ledger = LedgerObject::open(cfg);
    ledger.call("inventory_record", Json::parse(
        R"({"installer":"homebrew","run":{"status":"ok","at":"2026-12-23T12:05:00Z"},)"
        R"("report":{"version":1,"all_scopes":true,)"
        R"("scopes":[{"id":"system","kind":"system","location":"/opt/homebrew","coverage":{"state":"complete"},"observed_at":"2026-12-23T12:05:00Z"}],)"
        R"("installations":[{"id":"openjdk@17","scope":"system","kind":"runtime","package":"openjdk@17","version":"17.0.14"}],)"
        R"("instances":[]}})"));
    // The java adapter's rescan claims the updated installation.
    Json inv = ledger.call("resolve_inventory", Json::object());
    const std::string inst_key = inv["installations"].as_array()[0]["vertex_id"].str();
    ledger.call("claims_record", Json::parse(
        R"json({"adapter":"java","run":{"status":"ok","at":"2026-12-23T12:05:00Z"},"report":{"version":1,"coverage":{"state":"complete"},"observed_at":"2026-12-23T12:05:00Z","claims":[{"id":"openjdk17","installation":")json" +
        inst_key +
        R"json(","capability":"jdk","version":"17.0.14","binding":{"env":{},"path":[],"programs":{}}}]}})json"));
  }
  // repo/app is not pinned, and 17.0.14 is inside >=17,<22: it followed the update.
  CHECK_EQ(run({"drift", "--json"}, &out_s, &err_s), 0);
  Json report = Json::parse(out_s);
  CHECK_EQ(report["updated"].as_int(), std::int64_t(1));
  CHECK_EQ(report["items"].as_array()[0]["status"].str(), std::string("updated"));
  // The claim records no paths, so the live check has nothing missing to find.
  CHECK_EQ(report["items"].as_array()[0]["paths"].str(), std::string("ok"));

  // 6. A rule that requires a pin for every jdk consumer: repo/app now drifts, and an
  //    unpinned bind is refused before resolving.
  CHECK_EQ(run({"rule", "set", "*", "jdk"}, &out_s, &err_s), 2);
  CHECK_EQ(run({"rule", "set", "*", "jdk", "--constraint", "latest"}, &out_s, &err_s), 2);
  CHECK_EQ(run({"rule", "set", "*", "jdk", "--require-pin"}, &out_s, &err_s), 0);
  CHECK_EQ(run({"rules", "--consumer", "repo/app", "--json"}, &out_s, &err_s), 0);
  CHECK_EQ(Json::parse(out_s)["rules"].as_array().size(), std::size_t(1));
  CHECK_EQ(run({"drift", "--json"}, &out_s, &err_s), 1);
  CHECK_EQ(Json::parse(out_s)["items"].as_array()[0]["reason"].str(), std::string("pin-required"));
  CHECK_EQ(run({"audit", "--json"}, &out_s, &err_s), 1);
  CHECK_EQ(run({"bind", "repo/other", "jdk"}, &out_s, &err_s), 1);
  CHECK(err_s.find("requires a pin") != std::string::npos);

  // 7. Bound again with a pin, repo/app satisfies the rule; an update now breaks the pin.
  CHECK_EQ(run({"bind", "repo/app", "jdk>=17,<22", "--pin", "java:openjdk17"}, &out_s, &err_s), 0);
  CHECK_EQ(run({"drift"}, &out_s, &err_s), 0);
  CHECK(out_s.find("PATHS") != std::string::npos);
  {
    LedgerObject ledger = LedgerObject::open(cfg);
    ledger.call("inventory_record", Json::parse(
        R"({"installer":"homebrew","run":{"status":"ok","at":"2026-12-23T12:10:00Z"},)"
        R"("report":{"version":1,"all_scopes":true,)"
        R"("scopes":[{"id":"system","kind":"system","location":"/opt/homebrew","coverage":{"state":"complete"},"observed_at":"2026-12-23T12:10:00Z"}],)"
        R"("installations":[{"id":"openjdk@17","scope":"system","kind":"runtime","package":"openjdk@17","version":"17.0.15"}],)"
        R"("instances":[]}})"));
  }
  CHECK_EQ(run({"drift", "--json"}, &out_s, &err_s), 1);
  report = Json::parse(out_s);
  CHECK_EQ(report["drifted"].as_int(), std::int64_t(1));
  CHECK_EQ(report["items"].as_array()[0]["reason"].str(), std::string("version-changed"));
  CHECK_EQ(run({"rule", "unset", "*", "jdk"}, &out_s, &err_s), 0);

  // 8. Unbind clears drift.
  CHECK_EQ(run({"unbind", "repo/app", "jdk"}, &out_s, &err_s), 0);
  CHECK_EQ(run({"drift", "--json"}, &out_s, &err_s), 0);

  remove_all(home);
  return finish();
}
