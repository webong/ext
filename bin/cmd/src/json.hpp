// A small JSON value for ext's own documents: manifests, trust records, engine
// requests and replies. Objects keep their key order so output is deterministic.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace ext {

struct JsonError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

class Json {
 public:
  using Array = std::vector<Json>;
  using Object = std::vector<std::pair<std::string, Json>>;

  Json() = default;
  Json(std::nullptr_t) {}
  Json(bool v) : v_(v) {}
  Json(int v) : v_(static_cast<std::int64_t>(v)) {}
  Json(std::int64_t v) : v_(v) {}
  Json(std::uint64_t v) : v_(static_cast<std::int64_t>(v)) {}
  Json(double v) : v_(v) {}
  Json(const char* v) : v_(std::string(v)) {}
  Json(std::string v) : v_(std::move(v)) {}
  Json(Array v) : v_(std::move(v)) {}
  Json(Object v) : v_(std::move(v)) {}

  static Json array() { return Json(Array{}); }
  static Json object() { return Json(Object{}); }

  bool is_null() const { return std::holds_alternative<std::monostate>(v_); }
  bool is_bool() const { return std::holds_alternative<bool>(v_); }
  bool is_int() const { return std::holds_alternative<std::int64_t>(v_); }
  bool is_number() const { return is_int() || std::holds_alternative<double>(v_); }
  bool is_string() const { return std::holds_alternative<std::string>(v_); }
  bool is_array() const { return std::holds_alternative<Array>(v_); }
  bool is_object() const { return std::holds_alternative<Object>(v_); }

  bool as_bool() const { return std::get<bool>(v_); }
  std::int64_t as_int() const;
  double as_double() const;
  const std::string& as_string() const { return std::get<std::string>(v_); }
  const Array& as_array() const { return std::get<Array>(v_); }
  const Object& as_object() const { return std::get<Object>(v_); }
  Array& as_array() { return std::get<Array>(v_); }
  Object& as_object() { return std::get<Object>(v_); }

  // Object lookup; null for a missing key or a non-object.
  const Json& operator[](const std::string& key) const;
  const Json* find(const std::string& key) const;
  // Insert or replace a key on an object (a null value becomes an object).
  Json& set(const std::string& key, Json value);
  // The value under key, created as null when absent (a null value becomes an object).
  Json& ref(const std::string& key);
  // Append to an array (a null value becomes an array).
  Json& push(Json value);

  // String value or fallback when absent or not a string.
  std::string str(const std::string& fallback = "") const;

  // Parses exactly one document: trailing content, duplicate keys, depth over
  // 64 and malformed UTF-8 escapes are errors.
  static Json parse(const std::string& text);
  std::string dump() const;
  // Indented as Go's json.MarshalIndent(v, "", indent) writes it: one member per line,
  // "key": value, empty arrays and objects as [] and {}.
  std::string dump_indent(const std::string& indent = "  ") const;
  // Compact text as Go's json.Marshal escapes it (<, >, & and U+2028/9 inside strings),
  // the form digests of documents shared with the Go ext are taken over.
  std::string dump_go() const;
  // dump_indent with the same escapes as dump_go: Go's MarshalIndent.
  std::string dump_indent_go(const std::string& indent = "  ") const;

  bool operator==(const Json& other) const;
  bool operator!=(const Json& other) const { return !(*this == other); }

 private:
  std::variant<std::monostate, bool, std::int64_t, double, std::string, Array, Object> v_;
};

}  // namespace ext
