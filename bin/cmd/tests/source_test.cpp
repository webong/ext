// Sources and bundles against the real engine in a throwaway ext home.
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <sstream>

#include "bundle.hpp"
#include "check.hpp"
#include "platform.hpp"
#include "engine.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "package.hpp"
#include "sha256.hpp"
#include "source.hpp"
#include "zip.hpp"

using namespace ext;

namespace {

std::string temp_dir() {
  char tmpl[] = "/tmp/ext-source-test-XXXXXX";
  return mkdtemp(tmpl);
}
void write(const std::string& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }

std::string make_package(const std::string& root, const std::string& id) {
  std::string dir = join_path(root, "src-" + std::to_string(std::hash<std::string>{}(id)));
  ext::make_directory(dir);
  write(join_path(dir, "bin"), "#!/bin/sh\nexit 0\n");
  chmod(join_path(dir, "bin").c_str(), 0700);
  Json digest_in = Json::object();
  digest_in.set("root", dir).set("path", "bin").set("tree", false);
  const std::string sha = library_call("artifact_digest", digest_in).str();
  write(join_path(dir, "ext.json"),
        R"({"apiVersion":"ext.io/v1","kind":"package","identity":{"id":")" + id +
            R"(","revision":"r1","version":"1.0.0"},"artifacts":[{"name":"main","path":"bin","sha256":")" + sha +
            R"("}],"entrypoints":[{"name":"main","runtime":"argv","artifact":"main","protocols":["ext.io.pc/v1"]}],)"
            R"("contracts":[{"name":"ext.command","version":"v1","operations":[{"name":"run","progress":true}]}]})");
  return dir;
}

int run_source(SourceManager& m, Args args, std::string* out = nullptr, std::string* err = nullptr) {
  std::ostringstream o, e;
  Streams io{o, e};
  int code = m.run(args, io);
  if (out) *out = o.str();
  if (err) *err = e.str();
  return code;
}

int run_bundle(BundleManager& m, Args args, std::string* out = nullptr, std::string* err = nullptr) {
  std::ostringstream o, e;
  Streams io{o, e};
  int code = m.run(args, io);
  if (out) *out = o.str();
  if (err) *err = e.str();
  return code;
}

}  // namespace

int main() {
  const std::string work = temp_dir();
  std::string error;
  try {
    // A catalog holding one package, then imported as a source.
    const std::string catalog = join_path(work, "catalog");
    ext::make_directory(catalog);
    PackageStore cstore(catalog);
    cstore.install(make_package(work, "demo/tool"), false);

    const std::string home = join_path(work, "home");
    SourceManager sources(home);
    std::string out, err;
    CHECK_EQ(run_source(sources, {}, &out, &err), 2);
    CHECK(contains(err, "usage: ext source add"));
    CHECK_EQ(run_source(sources, {"remove", "Bad Name"}, &out, &err), 2);
    CHECK_EQ(run_source(sources, {"inspect", "nope"}, &out, &err), 1);
    CHECK(contains(err, "source nope not found"));
    CHECK_EQ(run_source(sources, {"import-catalog", join_path(work, "empty")}, &out, &err), 1);

    CHECK_EQ(run_source(sources, {"import-catalog", catalog}, &out, &err), 0);
    CHECK(contains(out, "install: ext package install --source catalog-"));
    CHECK_EQ(run_source(sources, {"import-catalog", catalog}, &out, &err), 1);
    CHECK(contains(err, "already exists"));

    CHECK_EQ(run_source(sources, {"list"}, &out, &err), 0);
    CHECK(contains(out, "demo/tool"));
    const std::string name = out.substr(0, out.find('\t'));
    CHECK_EQ(run_source(sources, {"inspect", name}, &out, &err), 0);
    CHECK(contains(out, "\"format_version\":1"));

    // Resolve, then install the archive it names, as "package install --source" does.
    SourceArchive archive = sources.resolve(name);
    CHECK_EQ(archive.id, std::string("demo/tool"));
    CHECK(archive.location.size() > 4 && archive.location.substr(archive.location.size() - 4) == ".zip");
    PackageStore target(packages_root(join_path(work, "target")));
    Installed p = target.install_archive(archive.location, archive.sha256, archive.id);
    CHECK_EQ(p.name(), std::string("demo/tool"));
    CHECK_THROWS(target.install_archive(archive.location, std::string(64, '0'), archive.id));

    // refresh keeps the source; a changed snapshot is caught on the next load.
    CHECK_EQ(run_source(sources, {"refresh", name}, &out, &err), 0);
    CHECK(contains(out, "refresh source"));
    std::string text = *read_file(join_path(home, "sources.json"));
    // Change the digest's first character, whatever it is.
    std::string changed = text;
    const std::size_t digit = changed.find("\"sha256\": \"") + 11;
    changed[digit] = changed[digit] == '0' ? '1' : '0';
    write(join_path(home, "sources.json"), changed);
    CHECK_EQ(run_source(sources, {"list"}, &out, &err), 1);
    CHECK(contains(err, "snapshot digest changed"));
    write(join_path(home, "sources.json"), text);
    CHECK_EQ(run_source(sources, {"remove", name}, &out, &err), 0);
    CHECK_EQ(run_source(sources, {"list"}, &out, &err), 0);
    CHECK(out.empty());

    // A bundle of the same archive.
    const std::string pack = join_path(work, "pack");
    ext::make_directory(pack);
    const std::string zip = join_path(pack, "tool.zip");
    write_store_zip(cstore.list()[0].directory, zip);
    Json in = Json::object();
    in.set("root", pack).set("path", "tool.zip").set("tree", false);
    const std::string pin = library_call("artifact_digest", in).str();
    Json archive_json = Json::object();
    archive_json.set("source", "tool.zip").set("sha256", pin);
    Json item = Json::object();
    item.set("manifest", cstore.load("demo/tool").manifest).set("archive", archive_json);
    Json packages = Json::array();
    packages.push(item);
    Json bundle = Json::object();
    bundle.set("apiVersion", "ext.bundle/v1")
        .set("target", std::string(platform_os()) + "/" + platform_arch())
        .set("packages", packages);
    const std::string bundle_file = join_path(pack, "bundle.json");
    write(bundle_file, bundle.dump());

    const std::string bhome = join_path(work, "bhome");
    BundleManager bundles(bhome);
    CHECK_EQ(run_bundle(bundles, {}, &out, &err), 0);
    CHECK_EQ(run_bundle(bundles, {"plan"}, &out, &err), 2);
    CHECK_EQ(run_bundle(bundles, {"fetch", "x"}, &out, &err), 1);
    CHECK_EQ(run_bundle(bundles, {"plan", bundle_file}, &out, &err), 0);
    CHECK(contains(out, "\"digest\":\""));
    CHECK(contains(out, "demo/tool"));
    CHECK_EQ(run_bundle(bundles, {"install", bundle_file}, &out, &err), 0);
    CHECK(contains(out, "\"state\":\"complete\""));
    CHECK(contains(out, "\"completed\":[\"demo/tool\"]"));
    CHECK_EQ(PackageStore(packages_root(bhome)).load("demo/tool").name(), std::string("demo/tool"));
    // Rerunning reconciles rather than failing on the installed package.
    CHECK_EQ(run_bundle(bundles, {"install", bundle_file}, &out, &err), 0);

    // A wrong pin is refused before anything is published.
    Json bad = bundle;
    bad.ref("packages").as_array()[0].ref("archive").set("sha256", std::string(64, '1'));
    write(join_path(pack, "bad.json"), bad.dump());
    BundleManager fresh(join_path(work, "fresh"));
    CHECK_EQ(run_bundle(fresh, {"install", join_path(pack, "bad.json")}, &out, &err), 1);
    CHECK(contains(err, "prepare demo/tool"));
    CHECK(PackageStore(packages_root(join_path(work, "fresh"))).list_unverified().packages.empty());
  } catch (const std::exception& e) {
    error = e.what();
  }
  CHECK(error.empty());
  if (!error.empty()) std::fprintf(stderr, "unexpected: %s\n", error.c_str());
  remove_all(work);
  return finish();
}
