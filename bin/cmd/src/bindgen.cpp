#include "bindgen.hpp"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <vector>

// GCC and Clang check a format string against its arguments; MSVC has no such attribute.
#if defined(__GNUC__)
#define EXT_PRINTF_FORMAT(f, a) __attribute__((format(printf, f, a)))
#else
#define EXT_PRINTF_FORMAT(f, a)
#endif

namespace ext {

namespace {

[[noreturn]] void fail(const std::string& message) { throw BindError(message); }

// A Go string literal for the strings a description holds.
std::string quote(const std::string& s) {
  std::string out = "\"";
  for (std::size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\t': out += "\\t"; break;
      case '\r': out += "\\r"; break;
      case '\a': out += "\\a"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\v': out += "\\v"; break;
      default:
        if (c < 0x20 || c == 0x7f) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\x%02x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out + "\"";
}

std::vector<std::string> fields_of(const std::string& text) {
  std::vector<std::string> out;
  std::string word;
  for (char c : text) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (!word.empty()) out.push_back(std::move(word)), word.clear();
    } else {
      word += c;
    }
  }
  if (!word.empty()) out.push_back(word);
  return out;
}

std::vector<std::string> wrap(const std::string& text, std::size_t width) {
  std::vector<std::string> lines;
  std::string line;
  for (const std::string& w : fields_of(text)) {
    if (!line.empty() && line.size() + 1 + w.size() > width) {
      lines.push_back(line);
      line = w;
      continue;
    }
    if (!line.empty()) line += " ";
    line += w;
  }
  if (!line.empty()) lines.push_back(line);
  return lines;
}

std::string about_suffix(const std::string& about) { return about.empty() ? "" : " " + about; }

const std::map<std::string, std::string>& initialisms() {
  static const std::map<std::string, std::string> m = {{"id", "ID"},   {"ids", "IDs"}, {"abi", "ABI"},
                                                       {"json", "JSON"}, {"url", "URL"}, {"os", "OS"},
                                                       {"ms", "MS"},   {"sha256", "SHA256"}};
  return m;
}

// An exported Go name for a description's name: descriptor.validate is DescriptorValidate,
// list_unverified ListUnverified, timeout_ms TimeoutMS.
std::string go_name(const std::string& s) {
  std::string out, part;
  auto flush = [&] {
    if (part.empty()) return;
    std::string lowered = part;
    for (char& c : lowered) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (auto it = initialisms().find(lowered); it != initialisms().end()) {
      out += it->second;
    } else {
      part[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(part[0])));
      out += part;
    }
    part.clear();
  };
  for (char c : s) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (std::isalnum(u) || u >= 0x80) part += c;
    else flush();
  }
  flush();
  if (out.empty() || !(std::isalpha(static_cast<unsigned char>(out[0])) || static_cast<unsigned char>(out[0]) >= 0x80)) {
    out = "X" + out;
  }
  return out;
}

// A JSON Schema, as far as the generator reads it.
struct Schema {
  bool type_present = false;  // a non-null "type"
  Json type;
  bool properties_present = false;
  std::map<std::string, Json> properties;
  std::vector<std::string> required;
  const Json* items = nullptr;
  bool enum_present = false;
  std::vector<Json> enumeration;
  bool const_present = false;  // a non-null "const"
};

// json.Unmarshal into the generator's schema struct: false when the raw value cannot be one.
bool parse_schema(const Json* raw, Schema& s) {
  if (!raw) return false;
  if (raw->is_null()) return true;
  if (!raw->is_object()) return false;
  bool ok = true;
  for (const auto& [key, value] : raw->as_object()) {
    std::string k = key;
    for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (k == "type") {
      if (!value.is_null()) s.type_present = true, s.type = value;
    } else if (k == "properties") {
      if (value.is_null()) continue;
      if (!value.is_object()) {
        ok = false;
        continue;
      }
      s.properties_present = true;
      for (const auto& [pk, pv] : value.as_object()) s.properties[pk] = pv;
    } else if (k == "required") {
      if (value.is_null()) continue;
      if (!value.is_array()) {
        ok = false;
        continue;
      }
      for (const Json& r : value.as_array()) {
        if (r.is_string()) s.required.push_back(r.as_string());
        else if (r.is_null()) s.required.push_back("");
        else ok = false;
      }
    } else if (k == "items") {
      s.items = &value;
    } else if (k == "enum") {
      if (value.is_null()) continue;
      if (!value.is_array()) {
        ok = false;
        continue;
      }
      s.enum_present = true;
      s.enumeration = value.as_array();
    } else if (k == "const") {
      if (!value.is_null()) s.const_present = true;
    }
  }
  return ok;
}

std::string scalar(const Schema& s) {
  std::string t = s.type_present && s.type.is_string() ? s.type.as_string() : "";
  if (t.empty() && !s.enumeration.empty() && s.enumeration[0].is_string()) return "string";
  if (t == "string") return "string";
  if (t == "integer") return "int64";
  if (t == "number") return "float64";
  if (t == "boolean") return "bool";
  if (t == "array") {
    Schema items;
    if (parse_schema(s.items, items) && items.type_present && items.type.is_string() && items.type.as_string() == "string") {
      return "[]string";
    }
    return "[]json.RawMessage";
  }
  return "json.RawMessage";
}

bool ends_with(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

struct Op {
  std::string about;
  const Json* input = nullptr;
  const Json* output = nullptr;
  std::vector<std::string> raises;
};
struct Event {
  std::string about, answer;
};
struct Object {
  std::string about;
  const Json* config = nullptr;
  std::map<std::string, Op> operations;
  std::map<std::string, Event> events;
};

Object read_object(const Json& j) {
  Object o;
  if (!j.is_object()) return o;
  o.about = j["about"].str();
  o.config = j.find("config");
  if (const Json* ops = j.find("operations"); ops && ops->is_object()) {
    for (const auto& [name, v] : ops->as_object()) {
      Op op;
      op.about = v["about"].str();
      op.input = v.find("input");
      op.output = v.find("output");
      if (const Json* r = v.find("raises"); r && r->is_array()) {
        for (const Json& e : r->as_array()) op.raises.push_back(e.str());
      }
      o.operations[name] = op;
    }
  }
  if (const Json* ev = j.find("events"); ev && ev->is_object()) {
    for (const auto& [name, v] : ev->as_object()) o.events[name] = Event{v["about"].str(), v["answer"].str()};
  }
  return o;
}

class Generator {
 public:
  std::string run(const Json& d, const BindOptions& o) {
    static const std::regex identifier("^[a-z][a-z0-9]*$");
    if (!std::regex_match(o.package, identifier)) fail("bind: package name " + quote(o.package));
    const std::string library = d["library"].str();
    const std::int64_t abi = d["abi_version"].is_int() ? d["abi_version"].as_int() : 0;
    if (library.empty() || abi == 0) fail("bind: the description names no library or ABI version");
    const Json* objects = d.find("objects");
    if (!objects || !objects->is_object() || !objects->find("library")) fail("bind: the description has no library object");
    std::map<std::string, Object> kinds;
    for (const auto& [kind, v] : objects->as_object()) kinds[kind] = read_object(v);
    const Object& root = kinds["library"];
    const std::string abi_text = std::to_string(abi);

    printf("// Code generated by \"ext bundle bind\" from the description of %s (ABI %s)", library.c_str(), abi_text.c_str());
    if (!o.source.empty()) printf(" in %s", o.source.c_str());
    printf(". DO NOT EDIT.\n\n");
    if (!d["about"].str().empty()) comment("", "Package " + o.package + " is the generated binding of " + library + ": " + d["about"].str());
    printf("package %s\n\n", o.package.c_str());
    printf("import (\n\t\"encoding/json\"\n\n\t\"github.com/webong/ext/pkg/ext-go/cengine/library\"\n)\n\n");
    printf("var _ json.RawMessage\n\n");
    printf("// Prefix and ABIVersion name the library interface this binding was generated from.\n");
    printf("const (\n\tPrefix     = %s\n\tABIVersion = %s\n)\n\n", quote(library).c_str(), abi_text.c_str());

    comment("", "Library is handle 0 of " + library + ", the library itself." + about_suffix(root.about));
    printf("type Library struct {\n\td *library.Described\n\to *library.Object\n}\n\n");
    printf("// Bind binds %s's interface in lib and reads its description.\n", library.c_str());
    printf("func Bind(lib *library.Library) (*Library, error) {\n");
    printf("\tifc, err := library.BindInterface(lib, Prefix, ABIVersion)\n\tif err != nil {\n\t\treturn nil, err\n\t}\n");
    printf("\td, err := library.Describe(ifc)\n\tif err != nil {\n\t\treturn nil, err\n\t}\n");
    printf("\treturn &Library{d: d, o: d.Library()}, nil\n}\n\n");
    printf("// Described is the library's own description, as the library serves it.\n");
    printf("func (x *Library) Described() *library.Described { return x.d }\n\n");
    operations("Library", "library", root);

    for (const auto& [kind, about] : kinds) {
      if (kind == "library") continue;
      const std::string name = go_name(kind);
      comment("", name + " is a " + kind + " object of " + library + "." + about_suffix(about.about));
      printf("type %s struct{ o *library.Object }\n\n", name.c_str());
      const std::string config = schema_type(name + "Config", about.config, true);
      if (!about.events.empty()) {
        std::vector<std::string> names;
        for (const auto& [e, v] : about.events) names.push_back(e);
        handlers(name + "Handlers", "the events of a " + kind, about.events, names);
        printf("// Open%s opens a %s, with handlers for its events; an event without one is denied (or, when\n// it asks nothing, dropped).\n",
               name.c_str(), kind.c_str());
        printf("func (x *Library) Open%s(config %s, handlers %sHandlers) (*%s, error) {\n", name.c_str(), config.c_str(), name.c_str(), name.c_str());
        printf("\to, err := x.d.Open(%s, config, handlers.handlers())\n", quote(kind).c_str());
      } else {
        printf("// Open%s opens a %s.\n", name.c_str(), kind.c_str());
        printf("func (x *Library) Open%s(config %s) (*%s, error) {\n", name.c_str(), config.c_str(), name.c_str());
        printf("\to, err := x.d.Open(%s, config, nil)\n", quote(kind).c_str());
      }
      printf("\tif err != nil {\n\t\treturn nil, err\n\t}\n\treturn &%s{o}, nil\n}\n\n", name.c_str());
      printf("// Close closes the %s.\nfunc (x *%s) Close() error { return x.o.Close() }\n\n", kind.c_str(), name.c_str());
      printf("// Handle is the %s's handle, as another object's config names it.\nfunc (x *%s) Handle() uint64 { return x.o.Handle() }\n\n",
             kind.c_str(), name.c_str());
      operations(name, kind, about);
    }
    body_ += decls_;
    while (body_.size() > 1 && body_[body_.size() - 1] == '\n' && body_[body_.size() - 2] == '\n') body_.pop_back();
    return body_;
  }

 private:
  std::string body_, decls_;
  std::map<std::string, std::string> types_;

  void printf(const char* format, ...) EXT_PRINTF_FORMAT(2, 3) {
    va_list args;
    va_start(args, format);
    va_list copy;
    va_copy(copy, args);
    const int n = std::vsnprintf(nullptr, 0, format, copy);
    va_end(copy);
    std::string text(static_cast<std::size_t>(n), '\0');
    std::vsnprintf(text.data(), text.size() + 1, format, args);
    va_end(args);
    body_ += text;
  }

  void comment(const std::string& indent, const std::string& text) {
    for (const std::string& line : wrap(text, 96)) body_ += indent + "// " + line + "\n";
  }

  void operations(const std::string& receiver, const std::string& kind, const Object& about) {
    for (const auto& [op, od] : about.operations) {
      std::string method = go_name(op);
      if (method == "Close" || method == "Open" || method == "Described") method += "Operation";
      const std::string in = schema_type(receiver + method + "Input", od.input, false);
      const std::string out = schema_type(receiver + method + "Output", od.output, false);
      const std::string in_arg = "in " + in;
      std::string call = "in";
      if (in == "json.RawMessage") {
        call = "raw(in)";
        ensure_raw();
      }
      const std::string doc = method + " runs " + op + " on the " + kind + "." + about_suffix(od.about);
      emit_method(receiver, method, in_arg, out, op, call, "", doc);
      std::vector<std::string> raises;
      for (const std::string& e : od.raises) {
        if (about.events.count(e)) raises.push_back(e);
      }
      if (!raises.empty()) {
        const std::string handlers_name = receiver + method + "Handlers";
        handlers(handlers_name, "the events " + op + " raises for one call", about.events, raises);
        emit_method(receiver, method + "With", in_arg + ", handlers " + handlers_name, out, op, call, "handlers.handlers()",
                    method + "With is " + method + " with handlers for the events this call raises, delivered before it returns.");
      }
    }
  }

  void emit_method(const std::string& receiver, const std::string& method, const std::string& params, const std::string& out,
                   const std::string& op, const std::string& in, std::string handlers, const std::string& doc) {
    comment("", doc);
    if (handlers.empty()) handlers = "nil";
    if (out.empty()) {
      printf("func (x *%s) %s(%s) error {\n\treturn x.o.CallWith(%s, %s, nil, %s)\n}\n\n", receiver.c_str(), method.c_str(),
             params.c_str(), quote(op).c_str(), in.c_str(), handlers.c_str());
      return;
    }
    printf("func (x *%s) %s(%s) (%s, error) {\n\tvar out %s\n\terr := x.o.CallWith(%s, %s, &out, %s)\n\treturn out, err\n}\n\n",
           receiver.c_str(), method.c_str(), params.c_str(), out.c_str(), out.c_str(), quote(op).c_str(), in.c_str(), handlers.c_str());
  }

  void handlers(const std::string& name, const std::string& what, const std::map<std::string, Event>& events,
                const std::vector<std::string>& kinds) {
    printf("// %s serve %s. A nil one is no handler.\n", name.c_str(), what.c_str());
    printf("type %s struct {\n", name.c_str());
    for (const std::string& k : kinds) {
      const Event& e = events.at(k);
      const std::string field = go_name(k);
      if (e.answer == "allow") {
        comment("\t", field + " answers " + k + ": nil allows." + about_suffix(e.about));
        printf("\t%s func(data json.RawMessage) error\n", field.c_str());
      } else if (e.answer == "result") {
        comment("\t", field + " answers " + k +
                          " with a payload, or an error passed on as the public error when it marshals to an object with a code." +
                          about_suffix(e.about));
        printf("\t%s func(data json.RawMessage) (any, error)\n", field.c_str());
      } else {
        comment("\t", field + " is told of " + k + "." + about_suffix(e.about));
        printf("\t%s func(data json.RawMessage)\n", field.c_str());
      }
    }
    printf("}\n\n");
    printf("func (h %s) handlers() library.Handlers {\n\tm := library.Handlers{}\n", name.c_str());
    for (const std::string& k : kinds) {
      const std::string field = go_name(k);
      printf("\tif f := h.%s; f != nil {\n", field.c_str());
      const std::string& answer = events.at(k).answer;
      if (answer == "allow") {
        printf("\t\tm[%s] = func(d json.RawMessage) (any, error) { return nil, f(d) }\n", quote(k).c_str());
      } else if (answer == "result") {
        printf("\t\tm[%s] = f\n", quote(k).c_str());
      } else {
        printf("\t\tm[%s] = func(d json.RawMessage) (any, error) { f(d); return nil, nil }\n", quote(k).c_str());
      }
      printf("\t}\n");
    }
    printf("\treturn m\n}\n\n");
  }

  void ensure_raw() {
    if (!types_["raw()"].empty()) return;
    types_["raw()"] = "raw";
    decls_ +=
        "// raw is an input given as JSON: nil sends {}.\nfunc raw(in json.RawMessage) any {\n\tif len(in) == 0 {\n\t\treturn nil\n\t}\n\treturn in\n}\n\n";
  }

  // The Go type for a JSON Schema: a struct named name when it names properties, a scalar for a
  // scalar type, json.RawMessage otherwise. An output that is anything ({}) or nothing is "" (the
  // method returns only an error). For a config, a const property is left out.
  std::string schema_type(const std::string& name, const Json* raw, bool config) {
    Schema s;
    if (!raw || !parse_schema(raw, s)) return ends_with(name, "Output") ? "" : "json.RawMessage";
    if (!s.type_present && !s.enum_present && !s.properties_present && ends_with(name, "Output")) return "";
    if (s.properties.empty()) return scalar(s);
    if (auto it = types_.find(name); it != types_.end()) return it->second;
    types_[name] = name;
    std::set<std::string> required(s.required.begin(), s.required.end());
    struct Field {
      std::string name, type, tag;
    };
    std::vector<Field> fields;
    for (const auto& [p, pv] : s.properties) {
      Schema ps;
      parse_schema(&pv, ps);
      if (config && ps.const_present) continue;
      const std::string field = go_name(p);
      std::string t = schema_type(name + field, &pv, false);
      if (t.empty()) t = "json.RawMessage";
      std::string tag = p;
      if (!required.count(p)) {
        tag += ",omitempty";
        auto known = types_.find(t);
        if (known != types_.end() && known->second == t) t = "*" + t;  // an optional object: omitempty leaves a nil one out
      }
      fields.push_back({field, t, tag});
    }
    std::string b = "// " + name + " is the JSON object the description gives for it.\ntype " + name + " struct {\n";
    // The columns of one struct are aligned, as gofmt aligns them.
    std::size_t name_width = 0, type_width = 0;
    for (const Field& f : fields) name_width = std::max(name_width, f.name.size()), type_width = std::max(type_width, f.type.size());
    for (const Field& f : fields) {
      b += "\t" + f.name + std::string(name_width - f.name.size() + 1, ' ') + f.type + std::string(type_width - f.type.size() + 1, ' ') +
           "`json:" + quote(f.tag) + "`\n";
    }
    b += "}\n\n";
    decls_ += b;
    return name;
  }
};

}  // namespace

std::string generate_binding(const Json& description, const BindOptions& options) {
  return Generator().run(description, options);
}

}  // namespace ext
