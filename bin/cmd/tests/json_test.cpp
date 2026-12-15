#include "check.hpp"
#include "json.hpp"

using ext::Json;
using ext::JsonError;

int main() {
  Json v = Json::parse(R"({"a":[1,2.5,"x\u00e9\ud83d\ude00",true,null],"b":{"c":-7}})");
  CHECK(v["a"].is_array());
  CHECK_EQ(v["a"].as_array()[0].as_int(), 1);
  CHECK(v["a"].as_array()[1].is_number() && !v["a"].as_array()[1].is_int());
  CHECK_EQ(v["a"].as_array()[2].as_string(), std::string("x\xc3\xa9\xf0\x9f\x98\x80"));
  CHECK_EQ(v["b"]["c"].as_int(), -7);
  CHECK(v["missing"].is_null());
  CHECK_EQ(v["b"]["c"].str("fallback"), std::string("fallback"));

  // Output keeps key order and round-trips.
  Json o = Json::object();
  o.set("z", 1).set("a", "q\"\n\x01");
  CHECK_EQ(o.dump(), std::string(R"({"z":1,"a":"q\"\n\u0001"})"));
  CHECK_EQ(Json::parse(o.dump()).dump(), o.dump());
  o.set("z", 2);
  CHECK_EQ(o.dump(), std::string(R"({"z":2,"a":"q\"\n\u0001"})"));

  for (const char* bad : {"", "{", "[1,]", "{\"a\":1,\"a\":2}", "01", "1 2", "\"\\x\"", "\"\\ud83d\"", "nul",
                          "{\"a\"}", "[1 2]", "\"a\nb\""}) {
    CHECK_THROWS(Json::parse(bad));
  }
  std::string deep(100, '[');
  deep += std::string(100, ']');
  CHECK_THROWS(Json::parse(deep));
  return finish();
}
