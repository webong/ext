#include "registry.hpp"

#include <algorithm>

namespace ext {

namespace {
bool valid_source(const Source& s) { return s == kBuiltin || s == kPackage; }
// ext's own subcommands; a command cannot take one.
bool reserved(const std::string& n) {
  return n == "commands" || n == "which" || n == "version" || n == "help" || n == "package";
}
}  // namespace

void Registry::add(Command c) {
  if (c.name.empty() || !c.run) throw RegistryError("registry: a command needs a name and a Run function");
  if (reserved(c.name)) {
    throw RegistryError("registry: \"" + c.name + "\" is an ext subcommand and cannot be a command name");
  }
  if (!valid_source(c.source)) {
    throw RegistryError("registry: command \"" + c.name + "\" has unknown source \"" + c.source + "\"");
  }
  auto& entries = commands_[c.name];
  for (const Command& prev : entries) {
    if (prev.source == c.source) {
      throw RegistryError("registry: command \"" + c.name + "\" is already registered as " + prev.source);
    }
  }
  entries.push_back(std::move(c));
}

void Registry::pin(const std::string& name, const Source& source) {
  if (!valid_source(source)) {
    throw RegistryError("registry: cannot pin \"" + name + "\" to unknown source \"" + source + "\"");
  }
  pins_[name] = source;
}

Resolution Registry::resolve(const std::string& name, const Source& requested) const {
  auto it = commands_.find(name);
  if (it == commands_.end() || it->second.empty()) throw UnknownCommand(name);
  const auto& entries = it->second;
  auto pick = [&](const Source& s) -> const Command* {
    for (const Command& c : entries) {
      if (c.source == s) return &c;
    }
    return nullptr;
  };
  if (!requested.empty()) {
    if (!valid_source(requested)) throw RegistryError("registry: unknown source \"" + requested + "\"");
    const Command* c = pick(requested);
    if (!c) throw RegistryError("registry: command \"" + name + "\" has no " + requested + " source");
    return {*c, kByFlag};
  }
  auto pinned = pins_.find(name);
  if (pinned != pins_.end()) {
    const Command* c = pick(pinned->second);
    if (!c) {
      throw RegistryError("registry: command \"" + name + "\" is pinned to " + pinned->second +
                          " but has no such source");
    }
    return {*c, kByPin};
  }
  if (const Command* c = pick(kBuiltin)) return {*c, kByDefault};
  return {entries.front(), kByDefault};
}

std::vector<Entry> Registry::list() const {
  std::vector<Entry> out;
  for (const auto& [name, entries] : commands_) {
    const Command* active = nullptr;
    Resolution r;
    try {
      r = resolve(name);
      active = &r.command;
    } catch (const RegistryError&) {
    }
    for (const Command& c : entries) out.push_back({c, active && c.source == active->source});
  }
  std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
    if (a.command.name != b.command.name) return a.command.name < b.command.name;
    return a.command.source < b.command.source;
  });
  return out;
}

bool Registry::closest(const std::string& name, std::string* out) const {
  std::string best;
  int best_dist = static_cast<int>(name.size()) / 2 + 2;
  for (const auto& [n, entries] : commands_) {
    (void)entries;
    int d = distance(name, n);
    if (d < best_dist || (d == best_dist && !best.empty() && n < best)) {
      best = n;
      best_dist = d;
    }
  }
  if (best.empty()) return false;
  *out = best;
  return true;
}

int distance(const std::string& a, const std::string& b) {
  const std::size_t n = a.size(), m = b.size();
  std::vector<std::vector<int>> d(n + 1, std::vector<int>(m + 1));
  for (std::size_t i = 0; i <= n; ++i) d[i][0] = static_cast<int>(i);
  for (std::size_t j = 0; j <= m; ++j) d[0][j] = static_cast<int>(j);
  for (std::size_t i = 1; i <= n; ++i) {
    for (std::size_t j = 1; j <= m; ++j) {
      int cost = a[i - 1] == b[j - 1] ? 0 : 1;
      d[i][j] = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + cost});
      if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) {
        d[i][j] = std::min(d[i][j], d[i - 2][j - 2] + 1);
      }
    }
  }
  return d[n][m];
}

}  // namespace ext
