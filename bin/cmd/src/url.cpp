#include "url.hpp"

#include <algorithm>
#include <vector>

namespace ext {

namespace {

bool valid_text(const std::string& s) {
  for (unsigned char c : s) {
    if (c <= 0x20 || c == 0x7f) return false;
  }
  return true;
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

// RFC 3986 5.2.4.
std::string remove_dot_segments(const std::string& in) {
  const bool rooted = !in.empty() && in[0] == '/';
  std::vector<std::string> segments;
  for (std::size_t i = rooted ? 1 : 0; i <= in.size();) {
    std::size_t j = in.find('/', i);
    if (j == std::string::npos) j = in.size();
    segments.push_back(in.substr(i, j - i));
    i = j + 1;
  }
  std::vector<std::string> out;
  bool trailing = false;
  for (std::size_t k = 0; k < segments.size(); ++k) {
    const std::string& seg = segments[k];
    const bool last = k + 1 == segments.size();
    if (seg == "..") {
      if (!out.empty()) out.pop_back();
      trailing = last;
    } else if (seg == ".") {
      trailing = last;
    } else {
      out.push_back(seg);
      trailing = false;
    }
  }
  std::string r = rooted ? "/" : "";
  for (std::size_t k = 0; k < out.size(); ++k) r += (k ? "/" : "") + out[k];
  if (trailing && !out.empty()) r += "/";
  return r;
}

}  // namespace

std::string Url::host() const {
  std::string a = authority;
  if (auto at = a.rfind('@'); at != std::string::npos) a = a.substr(at + 1);
  if (!a.empty() && a[0] == '[') {
    auto end = a.find(']');
    return end == std::string::npos ? a : a.substr(0, end + 1);
  }
  if (auto colon = a.rfind(':'); colon != std::string::npos) a = a.substr(0, colon);
  return a;
}

std::string Url::str() const {
  std::string s;
  if (!scheme.empty()) s += scheme + ":";
  if (has_authority) s += "//" + authority;
  s += path;
  if (has_query) s += "?" + query;
  if (has_fragment) s += "#" + fragment;
  return s;
}

std::optional<Url> parse_url(const std::string& text) {
  if (!valid_text(text)) return std::nullopt;
  Url u;
  std::string rest = text;
  if (auto h = rest.find('#'); h != std::string::npos) {
    u.has_fragment = true;
    u.fragment = rest.substr(h + 1);
    rest.resize(h);
  }
  if (auto q = rest.find('?'); q != std::string::npos) {
    u.has_query = true;
    u.query = rest.substr(q + 1);
    rest.resize(q);
  }
  auto colon = rest.find(':');
  auto slash = rest.find('/');
  if (colon != std::string::npos && (slash == std::string::npos || colon < slash)) {
    std::string scheme = rest.substr(0, colon);
    if (scheme.empty() || !std::isalpha(static_cast<unsigned char>(scheme[0]))) return std::nullopt;
    for (unsigned char c : scheme) {
      if (!std::isalnum(c) && c != '+' && c != '-' && c != '.') return std::nullopt;
    }
    u.scheme = lower(scheme);
    rest = rest.substr(colon + 1);
  }
  if (rest.rfind("//", 0) == 0) {
    auto end = rest.find('/', 2);
    u.has_authority = true;
    u.authority = rest.substr(2, end == std::string::npos ? std::string::npos : end - 2);
    rest = end == std::string::npos ? "" : rest.substr(end);
  }
  u.path = rest;
  return u;
}

Url resolve_url(const Url& base, const Url& ref) {
  Url t;
  if (ref.is_absolute()) {
    t = ref;
    t.path = remove_dot_segments(ref.path);
    return t;
  }
  t.scheme = base.scheme;
  if (ref.has_authority) {
    t.authority = ref.authority;
    t.has_authority = true;
    t.path = remove_dot_segments(ref.path);
    t.query = ref.query;
    t.has_query = ref.has_query;
  } else {
    t.authority = base.authority;
    t.has_authority = base.has_authority;
    if (ref.path.empty()) {
      t.path = base.path;
      t.query = ref.has_query ? ref.query : base.query;
      t.has_query = ref.has_query || base.has_query;
    } else {
      if (ref.path[0] == '/') {
        t.path = remove_dot_segments(ref.path);
      } else {
        std::string merged = base.has_authority && base.path.empty()
                                 ? "/" + ref.path
                                 : base.path.substr(0, base.path.rfind('/') == std::string::npos ? 0 : base.path.rfind('/') + 1) + ref.path;
        t.path = remove_dot_segments(merged);
      }
      t.query = ref.query;
      t.has_query = ref.has_query;
    }
  }
  t.fragment = ref.fragment;
  t.has_fragment = ref.has_fragment;
  return t;
}

bool is_download_url(const Url& u) {
  return u.scheme == "https" && !u.host().empty() && !u.has_userinfo() && !u.has_fragment;
}

}  // namespace ext
