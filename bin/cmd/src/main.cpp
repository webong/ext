// ext: manages packages and runs the commands they declare.
#include <iostream>
#include <memory>

#include "app.hpp"
#include "bridge.hpp"
#include "bundle.hpp"
#include "config.hpp"
#include "discover.hpp"
#include "home.hpp"
#include "manage.hpp"
#include "relay.hpp"
#include "resource.hpp"
#include "source.hpp"

int main(int argc, char** argv) {
  using namespace ext;
  std::ios::sync_with_stdio(false);
  Args args(argv + 1, argv + argc);
  Streams io{std::cout, std::cerr, 1, 2, 0};

  // Inside a host's reviewed scope ext only relays to the host's broker.
  if (relay_requested()) {
    const int code = run_relay(args, io);
    std::cout.flush();
    return code;
  }
  // Protocol startup must not depend on installed packages or user configuration.
  if (!args.empty() && args[0] == "bridge") {
    int code = run_bridge(Args(args.begin() + 1, args.end()), io);
    std::cout.flush();
    return code;
  }

  const std::string home = config_home();
  Registry reg;
  if (std::string dir = executable_dir(); !dir.empty()) discover_bundled(reg, join_path(dir, "ext-packages"));

  // The Go ext's builtins that are ported: source catalogs and bundles.
  reg.add({"source", kBuiltin, version(), [home](const Args& a, Streams& s) { return SourceManager(home).run(a, s); }});
  reg.add({"bundle", kBuiltin, version(), [home](const Args& a, Streams& s) { return BundleManager(home).run(a, s); }});

  RunFn package;
  try {
    auto store = std::make_shared<const PackageStore>(packages_root(home));
    auto trust = std::make_shared<Trust>(home);
    if (is_directory(store->root())) discover(reg, store, trust);
    auto manager = std::make_shared<Manager>(*store, *trust);
    package = [manager](const Args& a, Streams& s) { return manager->run(a, s); };
    auto resources = std::make_shared<ResourceManager>(*store, *trust);
    reg.add({"resource", kBuiltin, version(), [resources](const Args& a, Streams& s) { return resources->run(a, s); }});
  } catch (const std::exception& e) {
    reg.note(e.what());
    std::string message = e.what();
    package = [message](const Args&, Streams& s) {
      s.err << "ext: " << message << '\n';
      return 1;
    };
  }

  try {
    Config cfg = load_config(home);
    for (const auto& [name, source] : cfg.sources) reg.pin(name, source);
  } catch (const std::exception& e) {
    std::cerr << "ext: " << e.what() << '\n';
    return 1;
  }

  Options options;
  options.registry = &reg;
  options.package = package;
  int code = run(options, args, io);
  std::cout.flush();
  return code;
}
