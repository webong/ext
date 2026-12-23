// Tests for elevated execution: elevator selection, narrow argv, trust & grant
// enforcement, ledger intent-before / outcome-after ordering, declined prompts,
// and refusing to run when the ledger cannot record intent.
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>

#include "check.hpp"
#include "engine.hpp"
#include "fsutil.hpp"
#include "home.hpp"
#include "ledger.hpp"
#include "package.hpp"
#include "platform.hpp"
#include "privilege.hpp"

using namespace ext;

namespace {

std::string temp_dir() {
  char tmpl[] = "/tmp/ext-privilege-test-XXXXXX";
  return mkdtemp(tmpl);
}

void write_file(const std::string& path, const std::string& text) {
  std::ofstream(path, std::ios::binary) << text;
}

}  // namespace

int main() {
  // 1. Elevator selection without a TTY fails with permission-denied on macOS,
  //    and with a TTY selects sudo with -k --.
  ElevatorChoice no_tty = select_posix_elevator(false, "/usr/bin/sudo", "/nonexistent/pkexec");
  CHECK(no_tty.kind == ElevatorKind::None);
  CHECK_EQ(no_tty.reason, std::string("permission"));

  ElevatorChoice fake_sudo{ElevatorKind::Sudo, "/usr/bin/sudo", ""};
  auto sudo_argv = build_elevated_argv(fake_sudo, "/pkg/bin", {"install", "--scope", "sys"});
  CHECK_EQ(sudo_argv.size(), std::size_t(7));
  CHECK_EQ(sudo_argv[0], std::string("/usr/bin/sudo"));
  CHECK_EQ(sudo_argv[1], std::string("-k"));
  CHECK_EQ(sudo_argv[2], std::string("--"));
  CHECK_EQ(sudo_argv[3], std::string("/pkg/bin"));
  CHECK_EQ(sudo_argv[4], std::string("install"));

  ElevatorChoice fake_pkexec{ElevatorKind::Pkexec, "/usr/bin/pkexec", ""};
  auto pk_argv = build_elevated_argv(fake_pkexec, "/pkg/bin", {"install"});
  CHECK_EQ(pk_argv.size(), std::size_t(4));
  CHECK_EQ(pk_argv[0], std::string("/usr/bin/pkexec"));
  CHECK_EQ(pk_argv[1], std::string("--"));
  CHECK_EQ(pk_argv[2], std::string("/pkg/bin"));

  // 2. Full elevated execution flow against real package store, trust, grants, and ledger.
  const std::string home = temp_dir();
  ext::make_directory(home);
  PackageStore store(packages_root(home));
  ext::make_directory(store.root());

  std::string src = join_path(home, "src");
  ext::make_directory(src);
  write_file(join_path(src, "bin"), "#!/bin/sh\necho ok\n");
  chmod(join_path(src, "bin").c_str(), 0700);
  Json d_in = Json::object();
  d_in.set("root", src).set("path", "bin").set("tree", false);
  const std::string sha = library_call("artifact_digest", d_in).str();
  write_file(join_path(src, "ext.json"),
             R"({"apiVersion":"ext.io/v1","kind":"package",)"
             R"("identity":{"id":"demo/elev","revision":"r1","version":"1.0.0"},)"
             R"("artifacts":[{"name":"main","path":"bin","sha256":")" + sha + R"("}],)"
             R"("entrypoints":[{"name":"main","runtime":"argv","artifact":"main","protocols":["ext.io.pc/v1"]}],)"
             R"("contracts":[{"name":"ext.action","version":"v1","operations":[{"name":"install","privilege":"elevated"},{"name":"status"}]}]})");
  Installed p = store.install(src, false);

  Json cfg = Json::object();
  cfg.set("object", "store").set("backend", "memory");
  LedgerObject ledger = LedgerObject::open(cfg);
  Trust trust(home);
  Grants grants(home);

  int runner_calls = 0;
  ElevatorRunner ok_runner = [&](const std::string&, const std::vector<std::string>&,
                                 const std::vector<std::string>&, int) {
    runner_calls++;
    return ElevatorExecOutcome{"ok", 0, "installed\n", ""};
  };

  // Refused when untrusted.
  ElevatedRequest req{"call-1", "demo/elev", "install", "", {"pkg-a"}, {}, "ext", "alice", 5000};
  ElevatedResult r = run_elevated(store, trust, grants, ledger, req, ok_runner);
  CHECK_EQ(r.result_code, std::string("denied"));
  CHECK_EQ(runner_calls, 0);

  // Trust package, still refused without elevation grant.
  trust.trust(store, p);
  r = run_elevated(store, trust, grants, ledger, req, ok_runner);
  CHECK_EQ(r.result_code, std::string("denied"));
  CHECK_EQ(runner_calls, 0);

  // Grant elevation; now runs and records both intent and outcome in ext.privilege.
  grants.grant(store, "demo/elev", "install");
  r = run_elevated(store, trust, grants, ledger, req, ok_runner);
  CHECK_EQ(r.result_code, std::string("ok"));
  CHECK_EQ(r.exit_status, 0);
  CHECK_EQ(r.stdout_text, std::string("installed\n"));
  CHECK_EQ(runner_calls, 1);

  Json view = ledger.call("privilege_view", Json::object());
  CHECK_EQ(view["records"].as_array().size(), std::size_t(1));
  CHECK_EQ(view["records"].as_array()[0]["id"].str(), std::string("call-1"));
  CHECK_EQ(view["records"].as_array()[0]["outcome"]["result_code"].str(), std::string("ok"));

  // Declined OS prompt is recorded as a "declined" outcome.
  ElevatedRequest req2{"call-2", "demo/elev", "install", "", {"pkg-b"}, {}, "ext", "alice", 5000};
  ElevatorRunner decline_runner = [&](const std::string&, const std::vector<std::string>&,
                                      const std::vector<std::string>&, int) {
    runner_calls++;
    return ElevatorExecOutcome{"declined", 126, "", "dismissed"};
  };
  r = run_elevated(store, trust, grants, ledger, req2, decline_runner);
  CHECK_EQ(r.result_code, std::string("declined"));
  CHECK_EQ(r.exit_status, 126);
  CHECK_EQ(runner_calls, 2);

  view = ledger.call("privilege_view", Json::object());
  CHECK_EQ(view["records"].as_array().size(), std::size_t(2));
  CHECK_EQ(view["records"].as_array()[1]["outcome"]["result_code"].str(), std::string("declined"));

  // If the ledger cannot record intent (closed store), the elevator MUST NOT run.
  ledger.close();
  ElevatedRequest req3{"call-3", "demo/elev", "install", "", {"pkg-c"}, {}, "ext", "alice", 5000};
  r = run_elevated(store, trust, grants, ledger, req3, ok_runner);
  CHECK_EQ(r.result_code, std::string("error"));
  CHECK_EQ(runner_calls, 2);

  remove_all(home);
  return finish();
}
