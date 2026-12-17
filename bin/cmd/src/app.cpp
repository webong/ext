#include "app.hpp"

#include <ostream>
#include <set>

#include "text.hpp"

namespace ext {

namespace {

constexpr const char* kPackageUnavailable = "ext: package management is not available";

// Takes a leading --source=<s> or --source <s> off args.
bool split_source(Args& args, Source& source, std::string& error) {
  if (args.empty()) return true;
  const std::string& first = args.front();
  if (first.rfind("--source=", 0) == 0) {
    source = first.substr(9);
    args.erase(args.begin());
  } else if (first == "--source") {
    if (args.size() < 2) {
      error = "--source needs a value";
      return false;
    }
    source = args[1];
    args.erase(args.begin(), args.begin() + 2);
  }
  return true;
}

int failed(const Registry& reg, const std::string& name, const RegistryError& e, std::ostream& err) {
  if (!dynamic_cast<const UnknownCommand*>(&e)) {
    err << "ext: " << e.what() << '\n';
    return 2;
  }
  std::string near;
  if (reg.closest(name, &near)) {
    err << "ext: unknown command \"" << name << "\"; did you mean \"" << near << "\"?\n";
  } else {
    err << "ext: unknown command \"" << name << "\"; run \"ext commands\" to list them\n";
  }
  return 2;
}

void usage(const Registry& reg, std::ostream& w) {
  w << "usage: ext [--source=builtin|package] <command> [args]\n"
       "       ext install <package-dir-or-archive> | install --source <name>\n"
       "       ext commands | which <command> | package ... | version | help\n"
       "       ext bridge --config <path> (plugin transport bridge)\n"
       "\ncommands:\n";
  std::set<std::string> seen;
  for (const Entry& e : reg.list()) {
    if (seen.insert(e.command.name).second) w << "  " << e.command.name << '\n';
  }
}

}  // namespace

int run(const Options& o, const Args& original, Streams& io) {
  const Registry& reg = *o.registry;
  Args args = original;
  Source source;
  std::string error;
  if (!split_source(args, source, error)) {
    io.err << "ext: " << error << '\n';
    return 2;
  }
  if (args.empty()) {
    usage(reg, io.err);
    return 2;
  }
  const std::string& verb = args[0];
  if (verb == "help" || verb == "-h" || verb == "--help") {
    usage(reg, io.out);
    return 0;
  }
  if (verb == "version" || verb == "--version") {
    io.out << "ext " << version() << '\n';
    for (const Entry& e : reg.list()) {
      io.out << e.command.name << ' ' << e.command.version << " (" << e.command.source << ")\n";
    }
    return 0;
  }
  if (verb == "package" || verb == "install") {
    if (!o.package) {
      io.err << kPackageUnavailable << '\n';
      return 2;
    }
    Args rest(args.begin() + 1, args.end());
    if (verb == "install") rest.insert(rest.begin(), "install");
    return o.package(rest, io);
  }
  if (verb == "commands") {
    std::vector<Row> rows{{"COMMAND", "SOURCE", "VERSION", "RUNS"}};
    for (const Entry& e : reg.list()) {
      rows.push_back({e.command.name, e.command.source, e.command.version, e.active ? "default" : "shadowed"});
    }
    io.out << format_table(rows);
    io.out.flush();
    for (const std::string& n : reg.notes()) io.err << "ext: " << n << '\n';
    return 0;
  }
  if (verb == "which") {
    if (args.size() != 2) {
      io.err << "ext: usage: ext [--source=builtin|package] which <command>\n";
      return 2;
    }
    Resolution r;
    try {
      r = reg.resolve(args[1], source);
    } catch (const RegistryError& e) {
      return failed(reg, args[1], e, io.err);
    }
    io.out << r.command.name << ": " << r.command.source << ' ' << r.command.version << " (chosen by " << r.choice
           << ")\n";
    for (const Entry& e : reg.list()) {
      if (e.command.name == r.command.name && e.command.source != r.command.source) {
        io.out << "also: " << e.command.source << ' ' << e.command.version << '\n';
      }
    }
    return 0;
  }
  Resolution r;
  try {
    r = reg.resolve(verb, source);
  } catch (const RegistryError& e) {
    return failed(reg, verb, e, io.err);
  }
  return r.command.run(Args(args.begin() + 1, args.end()), io);
}

}  // namespace ext
