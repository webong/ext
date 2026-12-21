#include <cstdlib>
#include <fstream>
#include <unistd.h>

#include "check.hpp"
#include "config.hpp"
#include "home.hpp"

using namespace ext;

int main() {
  char tmpl[] = "/tmp/ext-config-XXXXXX";
  std::string dir = mkdtemp(tmpl);
  CHECK(load_config(dir).sources.empty());  // a missing file is an empty config
  auto write = [&](const std::string& s) { std::ofstream(join_path(dir, kConfigFile)) << s; };
  write(R"({"sources":{"ctx":"package"}})");
  CHECK_EQ(load_config(dir).sources["ctx"], std::string("package"));
  for (const char* bad : {R"({"sources":)", R"({"sourcez":{}})", R"({"sources":{"ctx":1}})", "[]"}) {
    write(bad);
    CHECK_THROWS(load_config(dir));
  }
  std::remove(join_path(dir, kConfigFile).c_str());
  rmdir(dir.c_str());
  return finish();
}
