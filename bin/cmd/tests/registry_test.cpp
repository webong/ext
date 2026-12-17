#include "check.hpp"
#include "registry.hpp"

using namespace ext;

namespace {
Command cmd(const std::string& name, const Source& s, const std::string& v = "1") {
  return {name, s, v, [](const Args&, Streams&) { return 0; }};
}
}  // namespace

int main() {
  Registry r;
  r.add(cmd("ctx", kBuiltin));
  CHECK_THROWS(r.add(cmd("ctx", kBuiltin)));                 // duplicate source
  CHECK_THROWS(r.add(cmd("", kBuiltin)));                    // no name
  CHECK_THROWS(r.add(Command{"x", kBuiltin, "1", nullptr}));  // no Run
  CHECK_THROWS(r.add(cmd("which", kBuiltin)));               // reserved
  CHECK_THROWS(r.add(cmd("package", kPackage)));             // reserved
  CHECK_THROWS(r.add(cmd("y", "wasm")));                     // unknown source
  r.add(cmd("ctx", kPackage, "3"));
  r.add(cmd("ctn", kPackage, "2"));

  CHECK_EQ(r.resolve("ctx").command.source, kBuiltin);
  CHECK_EQ(r.resolve("ctx").choice, kByDefault);
  CHECK_EQ(r.resolve("ctn").command.source, kPackage);  // only package: used by default
  CHECK_EQ(r.resolve("ctx", kPackage).choice, kByFlag);
  r.pin("ctx", kPackage);
  CHECK_EQ(r.resolve("ctx").command.source, kPackage);
  CHECK_EQ(r.resolve("ctx").choice, kByPin);
  CHECK_EQ(r.resolve("ctx", kBuiltin).command.source, kBuiltin);  // the flag beats the pin

  // Never falls back.
  CHECK_THROWS(r.resolve("ctn", kBuiltin));
  Registry r2;
  r2.add(cmd("a", kPackage));
  r2.pin("a", kBuiltin);
  CHECK_THROWS(r2.resolve("a"));
  CHECK_THROWS(r2.pin("a", "bogus"));
  CHECK_THROWS(r2.resolve("a", "bogus"));
  bool unknown = false;
  try {
    r.resolve("nope");
  } catch (const UnknownCommand&) {
    unknown = true;
  }
  CHECK(unknown);

  auto list = r.list();
  CHECK_EQ(list.size(), std::size_t(3));
  CHECK_EQ(list[0].command.name, std::string("ctn"));
  CHECK_EQ(list[1].command.source, kBuiltin);  // ctx builtin, then package
  CHECK(!list[1].active);                       // pinned to package
  CHECK(list[2].active);

  std::string near;
  Registry t;
  t.add(cmd("ctx", kBuiltin));
  t.add(cmd("ctn", kBuiltin));
  CHECK(t.closest("cxt", &near) && near == "ctx");  // a swap is one edit
  CHECK(!t.closest("zzzzzzzz", &near));
  CHECK_EQ(distance("kitten", "sitting"), 3);
  CHECK_EQ(distance("ctx", "cxt"), 1);
  return finish();
}
