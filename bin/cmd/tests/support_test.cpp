// The pure pieces source and bundle stand on: digests, URLs, paths, Go-compatible JSON text.
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>

#include "bundle.hpp"
#include "check.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "json.hpp"
#include "sha256.hpp"
#include "source.hpp"
#include "url.hpp"
#include "zip.hpp"

using namespace ext;

int main() {
  // SHA-256 vectors (FIPS 180-4), including the padding boundaries.
  CHECK_EQ(sha256_hex(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  CHECK_EQ(sha256_hex("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  CHECK_EQ(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
           std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
  CHECK_EQ(sha256_hex(std::string(1000000, 'a')),
           std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
  CHECK_EQ(sha256_hex(std::string(55, 'a')).size(), std::size_t(64));
  CHECK(sha256_hex(std::string(55, 'a')) != sha256_hex(std::string(56, 'a')));
  CHECK_EQ(sha256_hex(std::string(64, 'a')),
           std::string("ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"));

  // Go's json.Marshal escapes <, > and & and the line separators, and nothing else.
  Json o = Json::object();
  o.set("a", "<x>&y\xe2\x80\xa8z\xc3\xa9");
  CHECK_EQ(o.dump_go(), std::string("{\"a\":\"\\u003cx\\u003e\\u0026y\\u2028z\xc3\xa9\"}"));
  Json nested = Json::parse(R"({"k":[],"m":{},"n":[1,{"z":null}]})");
  CHECK_EQ(nested.dump_indent(),
           std::string("{\n  \"k\": [],\n  \"m\": {},\n  \"n\": [\n    1,\n    {\n      \"z\": null\n    }\n  ]\n}"));
  CHECK(Json::parse(R"({"a":1,"b":[1,2]})") == Json::parse(R"({"b":[1,2],"a":1})"));
  CHECK(Json::parse(R"({"a":1})") != Json::parse(R"({"a":2})"));
  CHECK(Json::parse(R"([1,2])") != Json::parse(R"([2,1])"));

  // URLs.
  std::optional<Url> base = parse_url("https://example.com/dir/index.json");
  CHECK(base.has_value());
  CHECK_EQ(base->host(), std::string("example.com"));
  CHECK_EQ(resolve_url(*base, *parse_url("pkg.zip")).str(), std::string("https://example.com/dir/pkg.zip"));
  CHECK_EQ(resolve_url(*base, *parse_url("../pkg.zip")).str(), std::string("https://example.com/pkg.zip"));
  CHECK_EQ(resolve_url(*base, *parse_url("/abs.zip")).str(), std::string("https://example.com/abs.zip"));
  CHECK_EQ(resolve_url(*base, *parse_url("https://other.example/x")).host(), std::string("other.example"));
  CHECK(parse_url("https://u:p@example.com/x")->has_userinfo());
  CHECK(!parse_url("https://exa mple.com/").has_value());

  // Where a source's archive may be.
  const std::string index = "https://example.com/pub/index.json";
  CHECK_EQ(archive_location(index, "a/b.zip"), std::string("https://example.com/pub/a/b.zip"));
  for (const char* bad : {"../other.zip", "https://evil.example/pub/a.zip", "http://example.com/pub/a.zip",
                          "a.zip?x=1", "a.zip#f", "/other/a.zip", "a%2fb.zip", "https://u@example.com/pub/a.zip"}) {
    CHECK_THROWS(archive_location(index, bad));
  }
  CHECK_EQ(archive_location("/srv/cat/index.json", "pkg/a.zip"), std::string("/srv/cat/pkg/a.zip"));
  for (const char* bad : {"../a.zip", "/etc/a.zip", "https://example.com/a.zip", "a\\b.zip", "a%2e.zip", "a.zip?x"}) {
    CHECK_THROWS(archive_location("/srv/cat/index.json", bad));
  }

  // Bundle archives are https or under the bundle's directory.
  CHECK_EQ(bundle_archive_path("/b/bundle.json", "x/a.zip"), std::string("/b/x/a.zip"));
  CHECK_EQ(bundle_archive_path("/b/bundle.json", "https://h.example/a.zip"), std::string("https://h.example/a.zip"));
  for (const char* bad : {"../a.zip", "/a.zip", "http://h.example/a.zip", "https://u:p@h.example/a.zip", "a\\b", "a%2e"}) {
    CHECK_THROWS(bundle_archive_path("/b/bundle.json", bad));
  }

  // Archive entry names.
  CHECK(safe_archive_path("a/b.txt"));
  for (const char* bad : {"", "/a", "../a", "a/../b", "a//b", "a\\b", "a:b", "a/./b", "a.", "a /b", "CON", "a/nul.txt",
                          "a/b/", "a\x01"}) {
    CHECK(!safe_archive_path(bad));
  }

  // Paths.
  CHECK_EQ(clean_path("a/./b//c/../d"), std::string("a/b/d"));
  CHECK_EQ(clean_path("../a"), std::string("../a"));
  CHECK_EQ(clean_path("/../a"), std::string("/a"));
  CHECK_EQ(clean_path(""), std::string("."));
  return finish();
}
