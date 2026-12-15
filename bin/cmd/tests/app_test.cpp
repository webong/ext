#include <sstream>

#include "app.hpp"
#include "check.hpp"

using namespace ext;

namespace {

Registry make() {
  Registry r;
  auto echo = [](const Args& a, Streams& io) {
    for (std::size_t i = 0; i < a.size(); ++i) io.out << (i ? " " : "") << a[i];
    io.out << '\n';
    return 7;
  };
  r.add({"ctx", kBuiltin, "1.0", echo});
  r.add({"ctn", kPackage, "2.0", echo});
  r.add({"ctx", kPackage, "3.0", [](const Args&, Streams& io) {
           io.out << "package ctx\n";
           return 9;
         }});
  return r;
}

struct Result {
  int code;
  std::string out, err;
};

Result exec(const Args& args, RunFn package = nullptr) {
  Registry r = make();
  std::ostringstream out, err;
  Streams io{out, err};
  Options o;
  o.registry = &r;
  o.package = std::move(package);
  int code = run(o, args, io);
  return {code, out.str(), err.str()};
}

}  // namespace

int main() {
  {
    Result r = exec({"ctx", "--flag", "x"});
    CHECK_EQ(r.code, 7);
    CHECK_EQ(r.out, std::string("--flag x\n"));
  }
  {
    Result r = exec({"commands"});
    for (const char* want : {"ctx", "builtin", "1.0", "ctn", "package", "2.0", "3.0", "shadowed", "default"}) {
      CHECK(contains(r.out, want));
    }
    CHECK(contains(r.out, "COMMAND  SOURCE   VERSION  RUNS\n"));
    r = exec({"which", "ctn"});
    CHECK_EQ(r.code, 0);
    CHECK_EQ(r.out, std::string("ctn: package 2.0 (chosen by default)\n"));
  }
  {
    Result r = exec({"cxt"});
    CHECK_EQ(r.code, 2);
    CHECK(contains(r.err, "did you mean \"ctx\""));
    r = exec({"which", "nothing-like-it"});
    CHECK_EQ(r.code, 2);
    CHECK(contains(r.err, "ext commands"));
  }
  {
    Result r = exec({"version"});
    CHECK(r.out.rfind(std::string("ext ") + version() + "\n", 0) == 0);
    CHECK(contains(r.out, "ctx 1.0 (builtin)"));
  }
  {
    Result r = exec({});
    CHECK_EQ(r.code, 2);
    CHECK(r.out.empty());
    CHECK(contains(r.err, "usage: ext"));
    r = exec({"help"});
    CHECK_EQ(r.code, 0);
    CHECK(contains(r.out, "commands:\n  ctn\n  ctx\n"));
  }
  {
    Args got;
    RunFn pkg = [&](const Args& a, Streams&) {
      got = a;
      return 7;
    };
    CHECK_EQ(exec({"install", "./coreml"}, pkg).code, 7);
    CHECK(got == Args({"install", "./coreml"}));
    CHECK_EQ(exec({"install", "--source", "coreml"}, pkg).code, 7);
    CHECK(got == Args({"install", "--source", "coreml"}));
    CHECK_EQ(exec({"package", "list"}, pkg).code, 7);
    CHECK(got == Args({"list"}));
    CHECK_EQ(exec({"package", "list"}).code, 2);  // no package management
  }
  {
    CHECK_EQ(exec({"ctx", "x"}).code, 7);
    CHECK_EQ(exec({"--source=package", "ctx"}).code, 9);
    CHECK_EQ(exec({"--source", "package", "ctx"}).code, 9);
    Result r = exec({"which", "ctx"});
    CHECK(contains(r.out, "ctx: builtin 1.0 (chosen by default)"));
    CHECK(contains(r.out, "also: package 3.0"));
    r = exec({"--source=builtin", "no-such"});
    CHECK_EQ(r.code, 2);
    CHECK(contains(r.err, "unknown command"));
    CHECK_EQ(exec({"--source=package", "ctn", "y"}).code, 7);
    r = exec({"--source=bogus", "ctx"});
    CHECK_EQ(r.code, 2);
    CHECK(contains(r.err, "unknown source"));
    r = exec({"--source"});
    CHECK_EQ(r.code, 2);
    CHECK(contains(r.err, "needs a value"));
  }
  return finish();
}
