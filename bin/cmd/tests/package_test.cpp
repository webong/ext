// The package layer against the real engine: a throwaway ext home, a sealed
// package installed into it, trust recorded and revoked, commands declared.
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <functional>

#include "check.hpp"
#include "platform.hpp"
#include "command_graph.hpp"
#include "engine.hpp"
#include "home.hpp"
#include "package.hpp"
#include "plan.hpp"

using namespace ext;

namespace {

std::string temp_dir() {
  char tmpl[] = "/tmp/ext-package-test-XXXXXX";
  return mkdtemp(tmpl);
}

void write(const std::string& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }

// A sealed package with one entrypoint and the ext.command contract.
std::string make_package(const std::string& root, const std::string& id, const std::string& commands) {
  std::string dir = join_path(root, "src-" + std::to_string(std::hash<std::string>{}(id)));
  ext::make_directory(dir);
  write(join_path(dir, "bin"), "#!/bin/sh\nexit 0\n");
  chmod(join_path(dir, "bin").c_str(), 0700);
  Json digest_in = Json::object();
  digest_in.set("root", dir).set("path", "bin").set("tree", false);
  const std::string sha = library_call("artifact_digest", digest_in).str();
  std::string metadata = commands.empty() ? "" : R"("metadata":{"ext.command/v1":)" + commands + "},";
  write(join_path(dir, "ext.json"),
        R"({"apiVersion":"ext.io/v1","kind":"package",)" + metadata +
            R"("identity":{"id":")" + id + R"(","revision":"r1","version":"1.2.3"},)" +
            R"("artifacts":[{"name":"main","path":"bin","sha256":")" + sha + R"("}],)" +
            R"("entrypoints":[{"name":"main","runtime":"argv","artifact":"main","protocols":["ext.io.pc/v1"]}],)" +
            R"("contracts":[{"name":"ext.command","version":"v1","operations":[{"name":"run","progress":true}]}]})");
  return dir;
}

}  // namespace

int main() {
  const std::string home = temp_dir();
  PackageStore store(packages_root(home));

  // A missing store is empty and opening it creates nothing.
  CHECK(store.list_unverified().packages.empty());
  CHECK(!is_directory(store.root()));

  // The engine seals a package's digests into its manifest on install: sources
  // carry an empty sha256 until a build seals them.
  const std::string src = make_package(home, "demo/tool", R"({"commands":[{"name":"tool","summary":"x"}]})");
  Json seal = Json::object();
  seal.set("root", src);
  std::string error;
  try {
    ext::make_directory(home);
    ext::make_directory(store.root());
    Installed p = store.install(src, false);
    CHECK_EQ(p.name(), std::string("demo/tool"));
    CHECK_EQ(p.version(), std::string("1.2.3"));
    CHECK(p.supports("ext.command", "v1"));
    CHECK_EQ(p.contract_names(), std::string("ext.command/v1"));
    std::vector<Declared> d = declare(p);
    CHECK_EQ(d.size(), std::size_t(1));
    CHECK_EQ(d[0].name, std::string("tool"));

    Trust trust(home);
    CHECK(!trust.trusted(store, p));
    CHECK(trust.recorded("demo/tool") == nullptr);
    trust.trust(store, p);
    CHECK(trust.trusted(store, p));
    CHECK(trust.trusted_in(store, p, kCommandScope));
    CHECK(trust.recorded("demo/tool") != nullptr);
    Trust again(home);  // the ledger is on disk, not in memory
    CHECK(again.trusted(store, p));
    again.revoke("demo/tool");
    CHECK(!again.trusted(store, p));
    CHECK(again.recorded("demo/tool") == nullptr);

    Listing listing = store.list_unverified();
    CHECK_EQ(listing.packages.size(), std::size_t(1));
    CHECK(listing.problems.empty());
    CHECK_EQ(store.load("demo/tool").name(), std::string("demo/tool"));
    CHECK_THROWS(store.install(src, false));  // install never replaces
    CHECK_EQ(resolve_plan(store)["status"].str(), std::string("ok"));
    store.remove("demo/tool");
    CHECK(store.list_unverified().packages.empty());
  } catch (const std::exception& e) {
    error = e.what();
  }
  CHECK(error.empty());
  if (!error.empty()) std::fprintf(stderr, "unexpected: %s\n", error.c_str());

  // Declarations: bad ones are refused with the package named.
  auto declare_of = [&](const std::string& commands) {
    Installed p;
    p.manifest = Json::parse(R"({"identity":{"id":"p","revision":"r"},"contracts":[{"name":"ext.command","version":"v1"}],"metadata":{"ext.command/v1":)" +
                             commands + "}}");
    return declare(p);
  };
  CHECK(declare_of(R"({"commands":[]})").empty());
  CHECK_THROWS(declare_of(R"({"commands":[{"name":"Bad"}]})"));
  CHECK_THROWS(declare_of(R"({"commands":[{"name":"a"},{"name":"a"}]})"));
  CHECK_THROWS(declare_of(R"({"commands":[{"name":"a","transport":"pipe"}]})"));
  CHECK_THROWS(declare_of(R"({"commands":[{"name":"a","fdFlags":["--x"]}]})"));
  CHECK_THROWS(declare_of(R"({"commands":[{"name":"a","transport":"socket","fdFlags":["x"]}]})"));
  CHECK_THROWS(declare_of(R"({"commands":[{"name":"a","bogus":1}]})"));
  CHECK_EQ(declare_of(R"({"commands":[{"name":"a","transport":"socket","fdFlags":["--fd"]}]})")[0].fd_flags.size(),
           std::size_t(1));

  // Descriptor flags: only the declared ones, only 3..64.
  CHECK(command_fds({"--fd", "5", "x"}, {"--fd"}) == std::vector<int>({5}));
  CHECK(command_fds({"--fd=7", "--fd", "7"}, {"--fd"}) == std::vector<int>({7}));
  CHECK(command_fds({"--other", "9"}, {"--fd"}).empty());
  CHECK(command_fds({"--fd", "5"}, {}).empty());
  CHECK_THROWS(command_fds({"--fd", "2"}, {"--fd"}));
  CHECK_THROWS(command_fds({"--fd", "65"}, {"--fd"}));
  CHECK_THROWS(command_fds({"--fd"}, {"--fd"}));
  return finish();
}
