// The commands ext can run and how each one was loaded.
#pragma once

#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "command.hpp"

namespace ext {

// How a command was loaded.
using Source = std::string;
inline const Source kBuiltin = "builtin";  // compiled into ext and run in process
inline const Source kPackage = "package";  // an installed, trusted ext package run as a guest

struct Command {
  std::string name;
  Source source;
  std::string version;
  RunFn run;
};

// Why a command's entry was selected.
using Choice = std::string;
inline const Choice kByDefault = "default";  // the builtin wins over a package of the same name
inline const Choice kByPin = "pin";          // a standing choice in the ext config
inline const Choice kByFlag = "flag";        // --source for this invocation

struct RegistryError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
// Resolve was asked for a name nothing registered.
struct UnknownCommand : RegistryError {
  explicit UnknownCommand(const std::string& name) : RegistryError("registry: unknown command: " + name) {}
};

struct Entry {
  Command command;
  bool active = false;  // the entry a plain invocation runs, after pins
};

struct Resolution {
  Command command;
  Choice choice;
};

// Maps command names to the entries that can run them. A name may be registered
// once per source, so a package that declares a name a builtin already has is
// kept beside it, never silently replacing it.
class Registry {
 public:
  // Throws RegistryError for an unusable command or a name already taken for the source.
  void add(Command c);
  // Records something discovery skipped or refused, so "ext commands" can say why
  // a command is missing instead of leaving it out silently.
  void note(std::string text) { notes_.push_back(std::move(text)); }
  const std::vector<std::string>& notes() const { return notes_; }
  // Records the standing source for one command. The command need not be
  // registered yet: a pin to a source the command lacks fails at resolve time.
  void pin(const std::string& name, const Source& source);
  // A requested source (--source) wins over a pin, a pin over the default, which
  // prefers the builtin. A chosen source the command lacks is an error, never a fallback.
  Resolution resolve(const std::string& name, const Source& requested = "") const;
  // Every entry ordered by name, then source.
  std::vector<Entry> list() const;
  // The registered name nearest to name, when it is close enough to be a typo.
  bool closest(const std::string& name, std::string* out) const;

 private:
  std::map<std::string, std::vector<Command>> commands_;
  std::map<std::string, Source> pins_;
  std::vector<std::string> notes_;
};

// Edit distance where swapping two adjacent characters is one edit, so "cxt" is
// one edit from "ctx".
int distance(const std::string& a, const std::string& b);

}  // namespace ext
