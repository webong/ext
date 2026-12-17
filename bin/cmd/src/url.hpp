// The slice of URLs ext's source and bundle rules need: parsing an absolute
// https/file reference, resolving a relative one against a base, and the
// policy checks (scheme, host, credentials, query, fragment).
#pragma once

#include <optional>
#include <string>

namespace ext {

struct Url {
  std::string scheme;     // lower case; empty for a relative reference
  std::string authority;  // "user@host:port" as written; empty if absent
  bool has_authority = false;
  std::string path;       // as written (still escaped)
  std::string query;      // without '?'
  bool has_query = false;
  std::string fragment;   // without '#'
  bool has_fragment = false;

  bool is_absolute() const { return !scheme.empty(); }
  std::string host() const;       // without user info and port
  bool has_userinfo() const { return authority.find('@') != std::string::npos; }
  std::string str() const;
};

// Parses a URL or reference; nullopt for text that is not one (a control
// character, a space, an empty scheme before ':', an unterminated authority).
std::optional<Url> parse_url(const std::string& text);
// RFC 3986 section 5: the reference as seen from base.
Url resolve_url(const Url& base, const Url& ref);
// An https URL with a host and without credentials or a fragment, as downloads require.
bool is_download_url(const Url& u);

}  // namespace ext
