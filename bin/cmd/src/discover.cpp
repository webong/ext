#include "discover.hpp"

#include "command_graph.hpp"

namespace ext {

namespace {

Command make_command(std::shared_ptr<const PackageStore> store, std::shared_ptr<const Trust> trust,
                     const Installed& installed, const Declared& declared, bool check_plan) {
  CommandContext ctx;
  ctx.store = store.get();
  ctx.trust = trust.get();
  ctx.check_plan = check_plan;
  Command c;
  c.name = declared.name;
  c.source = kPackage;
  c.version = installed.version();
  c.run = [store, trust, ctx, installed, declared](const Args& args, Streams& io) {
    return run_package_command(ctx, installed, declared, args, io);
  };
  return c;
}

void add(Registry& reg, Command c, const std::string& what) {
  try {
    reg.add(std::move(c));
  } catch (const RegistryError& e) {
    reg.note(what + ": " + e.what());
  }
}

}  // namespace

void discover(Registry& reg, std::shared_ptr<const PackageStore> store, std::shared_ptr<const Trust> trust) {
  Listing listing;
  try {
    listing = store->list_unverified();
  } catch (const std::exception& e) {
    reg.note(std::string("packages: ") + e.what());
    return;
  }
  for (const Problem& p : listing.problems) reg.note("package " + p.id + " failed verification: " + p.status);
  for (const Installed& p : listing.packages) {
    std::vector<Declared> declared;
    try {
      declared = declare(p);
    } catch (const DeclareError& e) {
      reg.note(e.what());
      continue;
    }
    if (declared.empty()) continue;
    try {
      if (!trust->trusted_in(*store, p, kCommandScope)) {
        reg.note("package " + p.name() + " declares commands but is not trusted");
        continue;
      }
      store->load(p.name());  // the bytes still match the manifest
    } catch (const std::exception& e) {
      reg.note("package " + p.name() + ": " + e.what());
      continue;
    }
    for (const Declared& d : declared) {
      add(reg, make_command(store, trust, p, d, p.has_requirements()), "package " + p.name());
    }
  }
}

void discover_bundled(Registry& reg, const std::string& root) {
  auto store = std::make_shared<const PackageStore>(root);
  Listing listing;
  try {
    listing = store->list_unverified();
  } catch (const std::exception& e) {
    reg.note(std::string("bundled packages: ") + e.what());
    return;
  }
  for (const Problem& p : listing.problems) {
    reg.note("bundled package " + p.id + " failed verification: " + p.status);
  }
  for (const Installed& p : listing.packages) {
    try {
      store->load(p.name());
    } catch (const std::exception&) {
      continue;
    }
    std::vector<Declared> declared;
    try {
      declared = declare(p);
    } catch (const DeclareError& e) {
      reg.note(e.what());
      continue;
    }
    for (const Declared& d : declared) {
      add(reg, make_command(store, nullptr, p, d, false), "bundled package " + p.name());
    }
  }
}

}  // namespace ext
