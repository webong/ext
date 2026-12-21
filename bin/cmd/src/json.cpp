#include "json.hpp"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace ext {

namespace {
const Json kNull;
constexpr int kMaxDepth = 64;

class Parser {
 public:
  explicit Parser(const std::string& s) : s_(s) {}

  Json document() {
    ws();
    Json v = value(0);
    ws();
    if (i_ != s_.size()) fail("unexpected content after the document");
    return v;
  }

 private:
  const std::string& s_;
  std::size_t i_ = 0;

  [[noreturn]] void fail(const std::string& what) const {
    throw JsonError("invalid JSON at byte " + std::to_string(i_) + ": " + what);
  }
  void ws() {
    while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) ++i_;
  }
  bool eat(char c) {
    if (i_ < s_.size() && s_[i_] == c) {
      ++i_;
      return true;
    }
    return false;
  }
  void expect(const char* word) {
    for (const char* p = word; *p; ++p) {
      if (!eat(*p)) fail(std::string("expected ") + word);
    }
  }

  Json value(int depth) {
    if (depth > kMaxDepth) fail("nesting too deep");
    if (i_ >= s_.size()) fail("unexpected end");
    switch (s_[i_]) {
      case '{': return object(depth);
      case '[': return array(depth);
      case '"': return Json(string());
      case 't': expect("true"); return Json(true);
      case 'f': expect("false"); return Json(false);
      case 'n': expect("null"); return Json();
      default: return number();
    }
  }

  Json object(int depth) {
    ++i_;
    Json::Object out;
    ws();
    if (eat('}')) return Json(std::move(out));
    for (;;) {
      ws();
      if (i_ >= s_.size() || s_[i_] != '"') fail("expected an object key");
      std::string key = string();
      for (const auto& kv : out) {
        if (kv.first == key) fail("duplicate key \"" + key + "\"");
      }
      ws();
      if (!eat(':')) fail("expected ':'");
      ws();
      out.emplace_back(std::move(key), value(depth + 1));
      ws();
      if (eat(',')) continue;
      if (eat('}')) return Json(std::move(out));
      fail("expected ',' or '}'");
    }
  }

  Json array(int depth) {
    ++i_;
    Json::Array out;
    ws();
    if (eat(']')) return Json(std::move(out));
    for (;;) {
      ws();
      out.push_back(value(depth + 1));
      ws();
      if (eat(',')) continue;
      if (eat(']')) return Json(std::move(out));
      fail("expected ',' or ']'");
    }
  }

  unsigned hex4() {
    unsigned v = 0;
    for (int k = 0; k < 4; ++k) {
      if (i_ >= s_.size()) fail("short \\u escape");
      char c = s_[i_++];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
      else fail("bad \\u escape");
    }
    return v;
  }

  static void utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
      out += static_cast<char>(cp);
    } else if (cp < 0x800) {
      out += static_cast<char>(0xC0 | (cp >> 6));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += static_cast<char>(0xE0 | (cp >> 12));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (cp >> 18));
      out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    }
  }

  std::string string() {
    ++i_;  // opening quote
    std::string out;
    for (;;) {
      if (i_ >= s_.size()) fail("unterminated string");
      unsigned char c = static_cast<unsigned char>(s_[i_++]);
      if (c == '"') return out;
      if (c < 0x20) fail("control character in string");
      if (c != '\\') {
        out += static_cast<char>(c);
        continue;
      }
      if (i_ >= s_.size()) fail("unterminated escape");
      char e = s_[i_++];
      switch (e) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          unsigned cp = hex4();
          if (cp >= 0xD800 && cp < 0xDC00) {
            if (!(eat('\\') && eat('u'))) fail("lone high surrogate");
            unsigned lo = hex4();
            if (lo < 0xDC00 || lo > 0xDFFF) fail("bad low surrogate");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            fail("lone low surrogate");
          }
          utf8(out, cp);
          break;
        }
        default: fail("unknown escape");
      }
    }
  }

  Json number() {
    std::size_t start = i_;
    eat('-');
    if (i_ >= s_.size()) fail("bad number");
    if (s_[i_] == '0') {
      ++i_;
    } else if (s_[i_] >= '1' && s_[i_] <= '9') {
      while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
    } else {
      fail("unexpected character");
    }
    bool integral = true;
    if (eat('.')) {
      integral = false;
      std::size_t d = i_;
      while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
      if (i_ == d) fail("bad fraction");
    }
    if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
      integral = false;
      ++i_;
      if (i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-')) ++i_;
      std::size_t d = i_;
      while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
      if (i_ == d) fail("bad exponent");
    }
    std::string text = s_.substr(start, i_ - start);
    if (integral) {
      errno = 0;
      char* end = nullptr;
      long long v = std::strtoll(text.c_str(), &end, 10);
      if (errno == 0 && end && *end == '\0') return Json(static_cast<std::int64_t>(v));
    }
    return Json(std::strtod(text.c_str(), nullptr));
  }
};

void quote(std::string& out, const std::string& s) {
  out += '"';
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  out += '"';
}

void write(std::string& out, const Json& v) {
  if (v.is_null()) {
    out += "null";
  } else if (v.is_bool()) {
    out += v.as_bool() ? "true" : "false";
  } else if (v.is_int()) {
    out += std::to_string(v.as_int());
  } else if (v.is_number()) {
    double d = v.as_double();
    if (!std::isfinite(d)) throw JsonError("cannot encode a non-finite number");
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.17g", d);
    out += buf;
  } else if (v.is_string()) {
    quote(out, v.as_string());
  } else if (v.is_array()) {
    out += '[';
    bool first = true;
    for (const Json& e : v.as_array()) {
      if (!first) out += ',';
      first = false;
      write(out, e);
    }
    out += ']';
  } else {
    out += '{';
    bool first = true;
    for (const auto& kv : v.as_object()) {
      if (!first) out += ',';
      first = false;
      quote(out, kv.first);
      out += ':';
      write(out, kv.second);
    }
    out += '}';
  }
}
void indent_to(std::string& out, const Json& v, const std::string& indent, int depth) {
  auto newline = [&](int d) {
    out += '\n';
    for (int i = 0; i < d; ++i) out += indent;
  };
  if (v.is_array() && !v.as_array().empty()) {
    out += '[';
    bool first = true;
    for (const Json& e : v.as_array()) {
      if (!first) out += ',';
      first = false;
      newline(depth + 1);
      indent_to(out, e, indent, depth + 1);
    }
    newline(depth);
    out += ']';
  } else if (v.is_object() && !v.as_object().empty()) {
    out += '{';
    bool first = true;
    for (const auto& kv : v.as_object()) {
      if (!first) out += ',';
      first = false;
      newline(depth + 1);
      quote(out, kv.first);
      out += ": ";
      indent_to(out, kv.second, indent, depth + 1);
    }
    newline(depth);
    out += '}';
  } else {
    write(out, v);
  }
}
}  // namespace

std::string Json::dump_indent(const std::string& indent) const {
  std::string out;
  indent_to(out, *this, indent, 0);
  return out;
}

namespace {
// What the HTML-safe form adds on top of plain output: <, > and & and U+2028/9 as \u escapes.
std::string go_escape(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(text[i]);
    if (c == '<') out += "\\u003c";
    else if (c == '>') out += "\\u003e";
    else if (c == '&') out += "\\u0026";
    else if (c == 0xE2 && i + 2 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0x80 &&
             (static_cast<unsigned char>(text[i + 2]) == 0xA8 || static_cast<unsigned char>(text[i + 2]) == 0xA9)) {
      out += static_cast<unsigned char>(text[i + 2]) == 0xA8 ? "\\u2028" : "\\u2029";
      i += 2;
    } else {
      out += static_cast<char>(c);
    }
  }
  return out;
}
}  // namespace

std::string Json::dump_go() const { return go_escape(dump()); }

std::string Json::dump_indent_go(const std::string& indent) const { return go_escape(dump_indent(indent)); }

bool Json::operator==(const Json& o) const {
  if (is_number() && o.is_number()) return is_int() && o.is_int() ? as_int() == o.as_int() : as_double() == o.as_double();
  if (v_.index() != o.v_.index()) return false;
  if (is_array()) return as_array() == o.as_array();
  if (is_object()) {
    const auto& a = as_object();
    const auto& b = o.as_object();
    if (a.size() != b.size()) return false;
    for (const auto& kv : a) {
      const Json* other = o.find(kv.first);
      if (!other || !(kv.second == *other)) return false;
    }
    return true;
  }
  return v_ == o.v_;
}

std::int64_t Json::as_int() const {
  if (is_int()) return std::get<std::int64_t>(v_);
  throw JsonError("not an integer");
}

double Json::as_double() const {
  if (is_int()) return static_cast<double>(std::get<std::int64_t>(v_));
  return std::get<double>(v_);
}

const Json& Json::operator[](const std::string& key) const {
  const Json* v = find(key);
  return v ? *v : kNull;
}

const Json* Json::find(const std::string& key) const {
  if (!is_object()) return nullptr;
  for (const auto& kv : as_object()) {
    if (kv.first == key) return &kv.second;
  }
  return nullptr;
}

Json& Json::set(const std::string& key, Json value) {
  if (is_null()) v_ = Object{};
  for (auto& kv : as_object()) {
    if (kv.first == key) {
      kv.second = std::move(value);
      return *this;
    }
  }
  as_object().emplace_back(key, std::move(value));
  return *this;
}

Json& Json::ref(const std::string& key) {
  if (is_null()) v_ = Object{};
  for (auto& kv : as_object()) {
    if (kv.first == key) return kv.second;
  }
  as_object().emplace_back(key, Json());
  return as_object().back().second;
}

Json& Json::push(Json value) {
  if (is_null()) v_ = Array{};
  as_array().push_back(std::move(value));
  return *this;
}

std::string Json::str(const std::string& fallback) const { return is_string() ? as_string() : fallback; }

Json Json::parse(const std::string& text) { return Parser(text).document(); }

std::string Json::dump() const {
  std::string out;
  write(out, *this);
  return out;
}

}  // namespace ext
