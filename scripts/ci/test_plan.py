import collections
import contextlib
import copy
import io
import json
import unittest
from pathlib import Path

from plan import check, lib_builds, plan, split_macos, workflows
from release_plan import DEFAULT_WORKFLOW, build_cells, dry_run_cells

# Runtime has one area per language SDK, plus the cross-language interop, beside the native platform areas.
LANGUAGES = ["go", "rust", "zig", "es", "swift", "java", "python", "ruby", "php", "lua", "dotnet"]
# The host-case language name of each JSON-line area.
HOSTS = {"go": "go", "python": "python", "ruby": "ruby", "php": "php", "lua": "lua", "dotnet": "csharp"}
# The Runtime jobs that use lib/pledge or lib/ledger builds: they take them from the build stage.
NATIVE_AREAS = {"runtime/darwin", "runtime/android", "runtime/windows", "runtime/linux", "runtime/web", "runtime/publish"}
LIB_JOBS = {"runtime/go/sdk", "runtime/go/native", "runtime/go/hosts", "runtime/rust", "runtime/zig", "runtime/swift", "runtime/es/engine", "runtime/es/sdk", "runtime/python/examples",
            "runtime/interop/go-engine", "runtime/interop/c-engine"} | {f"runtime/{language}/hosts" for language in ("python", "ruby", "php", "lua", "dotnet")}


def job_of(cell):
    """The area and job a cell belongs to, as its script names them: runtime/go/sdk, runtime/rust."""
    return cell["script"].removeprefix("scripts/ci/jobs/").removesuffix(".sh")


class CIPlanTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.areas = json.loads(Path(".github/ci/areas.json").read_text())
        cls.releases = json.loads(Path(".github/ci/releases.json").read_text())

    def cells(self, paths=(), labels=(), event="pull_request", workflow=None):
        names = (workflow,) if workflow else workflows(self.areas)
        return [
            cell
            for workflow in names
            for cell in plan(self.areas, event, labels, paths, workflow)[0]
        ]

    def jobs(self, paths=(), labels=(), event="pull_request", workflow=None):
        return {job_of(cell) for cell in self.cells(paths, labels, event, workflow)}

    def test_runtime_has_an_area_per_language(self):
        self.assertEqual(
            {name for name in self.areas["areas"] if name.startswith("runtime/")} - NATIVE_AREAS,
            {f"runtime/{language}" for language in LANGUAGES} | {"runtime/interop"},
        )

    def test_ruby_change_only_runs_ruby(self):
        for paths, labels in [
            (["pkg/ext-ruby/lib/ext_io/host.rb"], []),
            ([], ["tool:ruby"]),
        ]:
            with self.subTest(paths=paths, labels=labels):
                cells = self.cells(paths, labels)
                self.assertEqual({job_of(cell) for cell in cells}, {"runtime/ruby/sdk", "runtime/ruby/hosts"})
                for cell in cells:
                    if job_of(cell) == "runtime/ruby/hosts":
                        self.assertEqual(cell["vars"]["TARGETS"], "ruby")
                        self.assertEqual(set(cell["setup"]), {"go", "go_cache", "ruby"})

    def test_other_package_changes_stay_scoped(self):
        cases = {
            "pkg/ext-php/src/Host.php": {"runtime/php/sdk", "runtime/php/hosts"},
            "pkg/ext-lua/ext_io/host.lua": {"runtime/lua/sdk", "runtime/lua/rock", "runtime/lua/hosts"},
            "pkg/ext-dotnet/EXT.IO.Guest/Guest.cs": {"runtime/dotnet/sdk", "runtime/dotnet/hosts"},
            "pkg/ext-python/ext_io/guest/guest.py": {"runtime/python/sdk", "runtime/python/hosts", "runtime/python/examples", "base/cmd"},
            "examples/test-runner/host.py": {"runtime/python/examples"},
            "pkg/ext-ts/test.mjs": {"runtime/es/sdk"},
            "pkg/ext-rust/src/lib.rs": {"runtime/rust", "runtime/interop/go-engine", "runtime/interop/c-engine", "runtime/android/wamr-jdk"},
            "pkg/ext-zig/src/root.zig": {"runtime/zig", "runtime/interop/go-engine", "runtime/interop/c-engine"},
            "pkg/ext-android/plugin/src/main/java/X.java": {"runtime/java", "runtime/interop/go-engine", "runtime/interop/c-engine", "runtime/android/wamr-jdk",
                                                             "runtime/android/package"},
            "pkg/ext-web/test.mjs": {"runtime/web"},
        }
        for path, expected in cases.items():
            with self.subTest(path=path):
                self.assertEqual(self.jobs([path]), expected)

    def test_es_tool_answers_to_its_other_names(self):
        es = self.cells([], ["tool:es"])
        self.assertIn("runtime/es/sdk", {job_of(cell) for cell in es})
        for name in ("js", "javascript", "ecmascript"):
            with self.subTest(name=name):
                self.assertEqual(self.cells([], [f"tool:{name}"]), es)
        with self.assertRaisesRegex(SystemExit, "unknown labels"):
            self.cells([], ["tool:typescript"])
        table = copy.deepcopy(self.areas)
        table["tool_aliases"]["node"] = "deno"
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(check(table), 1)

    def test_language_sdk_checks_belong_to_runtime(self):
        for paths, labels, job in [
            (["pkg/ext-python/ext_io/guest/guest.py"], [], "runtime/python/sdk"),
            (["pkg/ext-ts/test.mjs"], [], "runtime/es/sdk"),
            ([], ["tool:python"], "runtime/python/sdk"),
            ([], ["tool:es"], "runtime/es/sdk"),
        ]:
            with self.subTest(paths=paths, labels=labels):
                self.assertIn(job, self.jobs(paths, labels, workflow="runtime"))
                self.assertEqual(self.jobs(paths, labels, workflow="engine"), set())

    def test_each_language_runs_only_its_own_host_cases(self):
        for language, host in HOSTS.items():
            for job in ("hosts", "hosts-windows"):
                with self.subTest(language=language, job=job):
                    cells = self.areas["areas"][f"runtime/{language}"]["jobs"][job]["cells"]
                    self.assertTrue(cells)
                    self.assertTrue(all(cell["vars"]["TARGETS"] == host for cell in cells))
                    for cell in cells:
                        # No toolchain of another host language is set up.
                        others = {"python", "ruby", "lua", "php", "dotnet"} - {"dotnet" if host == "csharp" else host}
                        self.assertFalse(others & cell["setup"].keys(), cell["name"])

    def test_shared_changes_and_full_runs_keep_every_host(self):
        for paths, labels, event in [
            (["lib/pledge/testdata/v1/host-cases.json"], [], "pull_request"),
            ([], ["ci:full"], "pull_request"),
            (["pkg/ext-ruby/lib/ext_io/host.rb"], [], "push"),
        ]:
            with self.subTest(paths=paths, labels=labels, event=event):
                jobs = self.jobs(paths, labels, event)
                self.assertIn("runtime/go/purego", jobs)
                self.assertTrue({f"runtime/{language}/hosts" for language in HOSTS} <= jobs)

    def test_linked_languages_keep_their_linkage_cells(self):
        for name in ("runtime/rust", "runtime/zig", "runtime/es", "runtime/interop"):
            with self.subTest(area=name):
                area = self.areas["areas"][name]
                job = area["jobs"][{"runtime/es": "engine", "runtime/interop": "c-engine"}[name]] if name in ("runtime/es", "runtime/interop") \
                    else next(iter(area["jobs"].values()))
                # A Windows cell builds its own engine and has no linkage (runtime/zig (windows-latest)).
                cells = {(cell["vars"]["LINKAGE"], cell["runner"]) for cell in job["cells"] if "LINKAGE" in cell["vars"]}
                self.assertEqual(cells, {(linkage, runner) for linkage in ("static", "dynamic")
                                         for runner in ("ubuntu-latest", "macos-latest")})

    def test_the_go_engine_suite_runs_once_per_os(self):
        jobs = self.areas["areas"]["runtime/interop"]["jobs"]
        go = jobs["go-engine"]["cells"]
        self.assertEqual(sorted(cell["runner"] for cell in go), ["macos-latest", "ubuntu-latest"])
        self.assertFalse(any("LINKAGE" in cell["vars"] for cell in go))
        self.assertEqual(jobs["go-engine"]["pr_paths"][:-1], jobs["c-engine"]["pr_paths"][:-1])

    def test_cells_on_request_wait_for_ci_full(self):
        held = {cell["name"] for area in self.areas["areas"].values() for job in area["jobs"].values()
                if not job.get("on_request") for cell in job["cells"] if cell.get("on_request")}
        self.assertTrue(held)
        push = self.cells([".github/ci/areas.json"], event="push")
        full = self.cells([".github/ci/areas.json"], ["ci:full"])
        self.assertFalse(held & {cell["name"] for cell in push})
        self.assertLessEqual(held, {cell["name"] for cell in full})
        self.assertFalse(any("on_request" in cell for cell in push + full))
        # A push asks GitHub for a bounded number of macOS runners at once.
        self.assertLessEqual(sum(cell["runner"].startswith("macos") for cell in push), 25)
        table = copy.deepcopy(self.areas)
        for cell in table["areas"]["runtime/swift"]["jobs"]["swift"]["cells"]:
            cell["on_request"] = True
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(check(table), 1)

    def test_macos_cells_run_in_their_own_matrix(self):
        # The workflow caps the macOS matrix, so its cells must all be macOS and the other matrix none.
        full = self.cells([".github/ci/areas.json"], ["ci:full"])
        others, macos = split_macos(full)
        self.assertTrue(macos)
        self.assertTrue(all(cell["runner"].startswith("macos") for cell in macos))
        self.assertFalse(any(cell["runner"].startswith("macos") for cell in others))
        self.assertEqual(len(others) + len(macos), len(full))
        self.assertIn("macos-15-intel", {cell["runner"] for cell in macos})

    def test_base_tests_each_product_on_its_own(self):
        self.assertEqual({name for name in self.areas["areas"] if name.startswith("base/")},
                         {"base/ext", "base/cmd", "base/ctx", "base/ctn", "base/cto"})
        cases = {
            "src/ctx/internal/app/app.go": {"base/ctx", "base/ext"},
            "src/ctx/web/manage/cookie/cookie.go": {"base/ctx", "base/ext"},
            "src/ctn/contract/model/model.go": {"base/ctn", "base/ext"},
            "src/cto/internal/app/app.go": {"base/cto", "base/ext"},
            "bin/cmd/src/main.cpp": {"base/ext", "base/cmd"},
            "examples/web/go/plugin-webview/main.go": {"base/ctx"},
        }
        for path, expected in cases.items():
            with self.subTest(path=path):
                self.assertEqual(self.jobs([path], workflow="base"), expected)
        # A product change runs no language SDK job (the platform areas keep their own path rules).
        self.assertFalse({job for job in self.jobs(["src/ctx/internal/app/app.go"], workflow="runtime")
                          if job.split("/")[1] in LANGUAGES + ["interop"]})
        # The products' module tests left the platform guests (runtime/linux/guests, runtime/windows/guests).
        native = "\n".join(Path(f"scripts/ci/jobs/runtime/{os}/guests.sh").read_text() for os in ("linux", "windows"))
        for module in ("src/ctx", "src/ctn", "src/cto"):
            self.assertNotIn(f"cd {module}", native)
            self.assertNotIn(f" {module} ", native.partition("for module in")[2].partition(";")[0] + " ")
        # On Linux and macOS the product cells share their runner's lib build.
        cells = self.cells(["lib/pledge/src/host.c"], ["platform:linux", "platform:macos"], workflow="base")
        builds = {build["runner"] for build in lib_builds(cells, "base")}
        self.assertEqual(builds, {"ubuntu-latest", "macos-latest"})
        for cell in cells:
            if job_of(cell) in {"base/ctx", "base/ctn", "base/cto"}:
                self.assertEqual(cell.get("lib"), f"ext-lib-{cell['runner']}")
        # The ext release's dry run belongs to Base.
        self.assertEqual(dry_run_cells(self.releases, "base", ["release:ext"])[1], ["ext"])
        self.assertEqual(dry_run_cells(self.releases, "runtime", ["release:ext"])[1], [])

    def test_go_bindings_run_against_the_native_libraries_on_each_os(self):
        job = self.areas["areas"]["runtime/go"]["jobs"]["native"]
        self.assertEqual({cell["runner"] for cell in job["cells"]}, {"ubuntu-latest", "macos-latest", "windows-latest"})
        for path in ("pkg/ext-go/cengine/ledger/ledger.go", "lib/ledger/src/store.c", "scripts/ext-go-native.sh"):
            with self.subTest(path=path):
                self.assertIn("runtime/go/native", self.jobs([path], workflow="runtime"))
        script = Path("scripts/ext-go-native.sh").read_text()
        acceptance = Path("scripts/package-acceptance.sh").read_text()
        native = "\n".join(Path(f"scripts/ci/jobs/runtime/{os}/guests.sh").read_text() for os in ("linux", "windows"))
        # Each required binding test runs in exactly one place: ext-go-native.sh, not package acceptance.
        for test in ("TestPuregoDriver/Engine/SessionErrorCauses", "TestLinkedDriver", "TestSharedLibrarySessionServesReverseCallsAndProgress", "TestRegistryCases",
                     "TestCommandScopeDescription", "TestNativeCommandScope", "TestCommandNodes", "TestDescribedPackageWriter",
                     "TestNativeSupervisor", "TestNativeStoreConformance", "TestLinkedLedgerConformance"):
            with self.subTest(test=test):
                self.assertIn(test, script)
                self.assertNotIn(test, acceptance)
        self.assertIn("scripts/ext-go-native.sh", Path(job["cells"][0]["script"]).read_text())
        # The platform guests' jobs keep only the guests: no ext-go modules, no ledger volume.
        self.assertNotIn("pkg/ext-go/engine", native)
        self.assertNotIn("ledger_volume", native)
        for os, runner in (("linux", "ubuntu-latest"), ("windows", "windows-latest")):
            self.assertEqual([cell["runner"] for cell in self.areas["areas"][f"runtime/{os}"]["jobs"]["guests"]["cells"]], [runner])
        # ExtHostResources's tests run in runtime/swift with the whole pkg/ext-darwin package.
        self.assertNotIn("ExtHostResourcesTests", Path("scripts/ci/jobs/runtime/darwin/swift.sh").read_text())
        self.assertIn("swift test --package-path pkg/ext-darwin --scratch-path", Path("scripts/plugin-crosslang.sh").read_text())

    def test_swift_runs_shared_peer_cases(self):
        for path in ("lib/pledge/testdata/v1/peer-cases.json", "scripts/check-peer-cases.py",
                     "scripts/peer-cases-macos.sh", "tests/crosslang/testdata/peer-swift/Package.swift",
                     "pkg/ext-go/cengine/pledge/peer/native.go"):
            with self.subTest(path=path):
                self.assertIn("runtime/swift", self.jobs([path], ["platform:macos"], workflow="runtime"))
        self.assertIn("scripts/peer-cases-macos.sh", Path("scripts/ci/jobs/runtime/swift.sh").read_text())

    def test_app_owned_webview_changes_select_macos_swift(self):
        for path in ("examples/plugins/go/plugin-peer/main.go",
                     "examples/web/swift/peer-webview/Package.swift",
                     "pkg/ext-darwin/Sources/ExtWebWorkspacePeer/AppWebViewHost.swift",
                     "pkg/ext-darwin/web/Sources/ExtWebKit/AttachedWebView.swift",
                     "scripts/webview-peer-macos.sh", "src/ctx/web/contract/webview_peer.go",
                     "tests/crosslang/webview_peer_test.go", "tests/fixtures/web/app-view/v1/wire.json"):
            with self.subTest(path=path):
                cells = self.cells([path], workflow="runtime")
                swift = [cell for cell in cells if job_of(cell) == "runtime/swift"]
                self.assertEqual([cell["runner"] for cell in swift], ["macos-latest"])
        self.assertIn("scripts/webview-peer-macos.sh", Path("scripts/ci/jobs/runtime/swift.sh").read_text())

    def test_apple_event_contracts_select_their_swift_tests(self):
        for path in ("pkg/ext-darwin/Sources/ExtAppleEventPeer/AppleEventCommandHost.swift",
                     "pkg/ext-darwin/Tests/ExtAppleEventPeerTests/AppleEventCommandHostTests.swift",
                     "tests/fixtures/system/appleevent/v1/values.json"):
            with self.subTest(path=path):
                self.assertIn("runtime/swift", self.jobs([path], workflow="runtime"))
        for path in ("pkg/ext-darwin/act/capture/surface/Sources/ExtSurface/AppleEvent.swift",
                     "pkg/ext-darwin/act/capture/surface/Tests/ExtSurfaceTests/AppleEventTests.swift",
                     "tests/fixtures/system/appleevent/v1/values.json"):
            with self.subTest(path=path):
                self.assertIn("runtime/darwin/swift", self.jobs([path], workflow="runtime"))

    def test_display_pointer_contracts_select_native_and_sdk_tests(self):
        for path in ("pkg/ext-darwin/Sources/ExtPointerPeer/DisplayPointerHost.swift",
                     "pkg/ext-darwin/Tests/ExtPointerPeerTests/DisplayPointerHostTests.swift",
                     "tests/fixtures/system/pointer/v1/cases.json"):
            with self.subTest(path=path):
                self.assertIn("runtime/swift", self.jobs([path], workflow="runtime"))
        for path in ("pkg/ext-darwin/act/capture/surface/Sources/ExtSurface/DisplayPointer.swift",
                     "pkg/ext-darwin/act/capture/surface/Tests/ExtSurfaceTests/DisplayPointerTests.swift",
                     "tests/fixtures/system/pointer/v1/cases.json", "scripts/pointer-provider.sh"):
            with self.subTest(path=path):
                self.assertIn("runtime/darwin/swift", self.jobs([path], workflow="runtime"))
        for path in ("pkg/ext-windows/act/capture/surface/DisplayPointer.cs",
                     "pkg/ext-windows/act/capture/surface/Tests/DisplayPointerNativeFixture.cs",
                     "tests/fixtures/system/pointer/v1/cases.json", "scripts/pointer-provider.sh"):
            with self.subTest(path=path):
                self.assertIn("runtime/windows/desktop", self.jobs([path], workflow="runtime"))

    def test_mobile_web_modules_run_in_their_platform_build(self):
        jobs = self.jobs(["pkg/ext-darwin/web/Sources/ExtWeb/Cookie.swift"])
        self.assertIn("runtime/darwin/package", jobs)
        self.assertNotIn("runtime/android/package", jobs)
        jobs = self.jobs(["pkg/ext-android/web/src/main/java/X.java"])
        self.assertIn("runtime/android/package", jobs)
        self.assertNotIn("runtime/darwin/package", jobs)
        # A change to the Go rules or the shared fixtures checks both ports.
        for path in ("src/ctx/web/manage/cookie/cookie.go", "tests/fixtures/web/cookie.json"):
            with self.subTest(path=path):
                self.assertTrue({"runtime/darwin/package", "runtime/android/package"} <= self.jobs([path]))
        areas = self.areas["areas"]
        self.assertIn("scripts/web-differential.sh android",
                      Path(areas["runtime/android"]["jobs"]["package"]["cells"][0]["script"]).read_text())
        ios = Path(areas["runtime/darwin"]["jobs"]["package"]["cells"][0]["script"]).read_text()
        self.assertIn("scripts/web-differential.sh ios", ios)
        self.assertIn("scripts/web-workspace-ios.sh", ios)

    def test_platform_android_runs_the_mobile_peer_example_in_the_emulator(self):
        peers, wamr = "runtime/android/peers-emulator", "runtime/android/wamr-emulator"
        for path in ("examples/mobile-peers/android/caller/src/main/java/X.java",
                     "pkg/ext-android/src/android/java/io/ext/peer/android/ExtBinderPeerClient.java",
                     "scripts/mobile-peers-android.sh"):
            with self.subTest(path=path):
                # The label asks for it; without the label it is not run, as for any Android cell.
                self.assertIn(peers, self.jobs([path], ["platform:android"]))
                self.assertNotIn(wamr, self.jobs([path], ["platform:android"]))
                self.assertNotIn(peers, self.jobs([path]))
                self.assertIn(peers, self.jobs([path], event="push"))
        # A change elsewhere in the SDK leaves the peer example out, and the WAMR suite stays on request.
        wasm = "pkg/ext-android/src/main/java/io/ext/wasm/wamr/WamrPluginHost.java"
        self.assertNotIn(peers, self.jobs([wasm], ["platform:android"]))
        self.assertNotIn(wamr, self.jobs([wasm], ["platform:android"]))
        self.assertIn(wamr, self.jobs([wasm], ["ci:full"]))
        jobs = self.areas["areas"]["runtime/android"]["jobs"]
        device = Path(jobs["peers-emulator"]["cells"][0]["android_emulator"]).read_text()
        self.assertIn("scripts/mobile-peers-android.sh", device)
        self.assertNotIn("scripts/mobile-peers-android.sh",
                         Path(jobs["wamr-emulator"]["cells"][0]["android_emulator"]).read_text())

    def test_ios_mobile_peers_run_in_the_simulator_on_the_self_hosted_mac(self):
        peers, swift = "runtime/darwin/peers-simulator", "runtime/darwin/swift"
        for path in ("examples/mobile-peers/ios/Relay/SealedCall.swift",
                     "examples/mobile-peers/handoff/ios/Caller/CallerApp.swift",
                     "pkg/ext-darwin/Sources/ExtPeerMobile/AppGroupPeer.swift",
                     "scripts/mobile-peers-ios.sh", "scripts/mobile-peers-handoff-ios.sh"):
            with self.subTest(path=path):
                # A change to them runs the Simulator job with no label, and no longer the job that
                # also drives the Mac's clipboard and pointer.
                self.assertIn(peers, self.jobs([path]))
                self.assertNotIn(swift, self.jobs([path]))
                self.assertIn(peers, self.jobs([path], ["platform:ios"]))
        self.assertNotIn(peers, self.jobs(["pkg/ext-darwin/act/clipboard/Package.swift"]))
        # It is an iOS cell on a macOS runner, and it goes to the self-hosted Mac when one is given.
        routed = plan(self.areas, "pull_request", [], ["scripts/mobile-peers-ios.sh"], "runtime", ("self-hosted", "ext-mac"))[0]
        cell = next(cell for cell in routed if job_of(cell) == peers)
        self.assertEqual(cell["runs_on"], ["self-hosted", "ext-mac"])
        self.assertNotIn("lib", cell)
        # The job script holds the Mac's lock and makes its own iPhone; the job it came from runs neither example.
        script = Path(cell["script"]).read_text()
        for step in ("shlock", "simctl create", "scripts/mobile-peers-ios.sh", "scripts/mobile-peers-handoff-ios.sh",
                     "-only-testing:ExtPeerMobileTests"):
            self.assertIn(step, script)
        swift_script = Path("scripts/ci/jobs/runtime/darwin/swift.sh").read_text()
        for step in ("scripts/mobile-peers-ios.sh", "scripts/mobile-peers-handoff-ios.sh", "ExtPeerMobileTests"):
            self.assertNotIn(step, swift_script)

    def test_peer_contract_fixtures_run_every_implementation(self):
        # tests/fixtures/peer holds ext.peer.directory/v1, which the C engine, the Go schema check
        # and the Swift and Java SDKs each run.
        jobs = self.jobs(["tests/fixtures/peer/directory/v1/cases.json"])
        self.assertTrue({"engine/pledge/posix", "runtime/java", "runtime/go/sdk", "runtime/darwin/peers-simulator"} <= jobs, jobs)

    def test_platform_specific_changes_use_their_runner(self):
        path = "pkg/ext-windows/web/EXT.IO.Windows.Web.csproj"
        cells = self.cells([path])
        self.assertTrue(cells)
        self.assertTrue(all(cell["runner"].startswith("windows") for cell in cells))
        self.assertEqual(self.cells([path], ["platform:linux"]), [])
        self.assertEqual(self.cells(["docs/ci.md"]), [])

    def test_engine_c_changes_build_with_msvc(self):
        # The Windows release archives of the three engine libraries are built with MSVC, so a PR that
        # changes their C sources builds them with it too, and a failure there fails the run.
        for lib, path in (("pledge", "lib/pledge/src/host.c"), ("ledger", "lib/ledger/src/store.c"),
                          ("agenda", "lib/agenda/src/agenda.c")):
            with self.subTest(lib=lib):
                cells = [cell for cell in self.cells([path]) if job_of(cell) == f"engine/{lib}/windows-msvc"]
                self.assertEqual(len(cells), 1)
                self.assertFalse(cells[0].get("continue_on_error"))
        self.assertNotIn("engine/pledge/windows-msvc", self.jobs(["lib/pledge/README.md"]))
        self.assertNotIn("engine/pledge/windows-msvc", self.jobs(["lib/pledge/src/host.c"], ["platform:linux"]))

    def test_main_never_cancels_a_run(self):
        for name in workflows(self.areas):
            text = Path(f".github/workflows/{name}.yml").read_text()
            self.assertIn("github.event_name == 'push' && github.sha", text)
            self.assertIn("cancel-in-progress: ${{ github.event_name != 'push' }}", text)

    def test_areas_are_named_for_their_workflow(self):
        self.assertEqual(check(self.areas), 0)
        self.assertEqual(workflows(self.areas), ["base", "engine", "runtime"])
        for name, area in self.areas["areas"].items():
            for job_name, job in area["jobs"].items():
                with self.subTest(area=name, job=job_name):
                    self.assertNotIn("group", job)
                    prefix = name if len(area["jobs"]) == 1 else f"{name}/{job_name}"
                    named = f"{name} (" if len(area["jobs"]) == 1 else f"{name} ({job_name}, "
                    for cell in job["cells"]:
                        self.assertTrue(cell["name"].startswith(named), cell["name"])
                        self.assertEqual(cell["script"], f"scripts/ci/jobs/{prefix}.sh")
        # Every planned cell runs in the workflow its name starts with, on every kind of run.
        for event, labels in [("push", []), ("pull_request", ["ci:full"])]:
            for workflow in workflows(self.areas):
                with self.subTest(event=event, labels=labels, workflow=workflow):
                    cells = self.cells([".github/ci/areas.json"], labels, event, workflow)
                    self.assertTrue(cells)
                    self.assertTrue(all(cell["name"].startswith(f"{workflow}/") for cell in cells))

    def test_check_rejects_an_area_in_another_workflow(self):
        for mutate in [
            lambda t: t["areas"]["runtime/go"]["jobs"]["sdk"].update(group="runtimes"),
            lambda t: t["areas"].update({"cores/go": t["areas"].pop("runtime/go")}),
            lambda t: t["areas"]["engine/ledger"]["jobs"]["posix"]["cells"][0].update(name="ledger/posix (x)"),
            lambda t: t["areas"]["runtime/web"]["jobs"]["web"]["cells"][0].update(
                script="scripts/ci/jobs/runtime/rust.sh"),
            lambda t: t["areas"].update({"darwin": t["areas"].pop("runtime/darwin")}),
        ]:
            table = copy.deepcopy(self.areas)
            mutate(table)
            with self.subTest(mutate=mutate), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(check(table), 1)

    def test_ledger_change_runs_every_language_job(self):
        language_jobs = {
            name if len(area["jobs"]) == 1 else f"{name}/{job_name}"
            for name, area in self.areas["areas"].items() if name.startswith("runtime/") and name not in NATIVE_AREAS
            for job_name, job in area["jobs"].items()
            if not job.get("on_request") and not job.get("push_only")
        }
        for path in ["lib/ledger/src/store.c", "lib/ledger/include/ext_ledger.h"]:
            with self.subTest(path=path):
                every_platform = ["platform:linux", "platform:macos", "platform:windows"]
                jobs = self.jobs([path], every_platform, workflow="runtime")
                self.assertEqual({job for job in jobs if job.rsplit("/", 1)[0] not in NATIVE_AREAS
                                  and job not in NATIVE_AREAS}, language_jobs)
                self.assertEqual(self.jobs([path], workflow="engine"),
                                 {"engine/ledger/posix", "engine/ledger/windows-msvc", "engine/embed"})
                # No native platform job: those run for their own paths.
                self.assertFalse({job for job in self.jobs([path], workflow="runtime")
                                  if job in NATIVE_AREAS or job.rsplit("/", 1)[0] in NATIVE_AREAS})

    def test_shared_utilities_run_agenda_and_plugin_consumers(self):
        for event in ("pull_request", "push"):
            labels = [f"platform:{platform}" for platform in self.areas["platforms"]]
            expected = self.jobs(["lib/pledge/src/pledge_sha256.c", "lib/agenda/src/agenda.c"], labels, event)
            self.assertLessEqual({"engine/agenda/posix", "engine/pledge/posix", "engine/c2go/translate",
                                  "runtime/rust", "runtime/zig", "base/ext", "runtime/android/wamr-jdk"}, expected)
            for path in ("util/yyjson/yyjson.c", "util/sha256/sha256.c"):
                with self.subTest(path=path, event=event):
                    self.assertEqual(self.jobs([path], labels, event), expected)

    def test_core_jobs_take_the_lib_build_of_their_runner(self):
        for event, labels, paths in [("push", [], [".github/ci/areas.json"]), ("pull_request", ["ci:full"], []),
                                     ("pull_request", [], ["lib/pledge/src/host.c"])]:
            with self.subTest(event=event, labels=labels, paths=paths):
                cells = self.cells(paths, labels, event, "runtime")
                builds = lib_builds(cells, "runtime")
                built = {build["lib"]: build["runner"] for build in builds}
                self.assertEqual(len(built), len(builds))
                self.assertTrue(all(build["name"] == f"runtime/lib ({build['runner']})" for build in builds))
                takers = collections.Counter(cell["runner"] for cell in cells
                                             if job_of(cell) in LIB_JOBS and not cell["runner"].startswith("windows"))
                for cell in cells:
                    job = job_of(cell)
                    posix = not cell["runner"].startswith("windows")
                    if job in LIB_JOBS and posix and takers[cell["runner"]] >= 2:
                        # Each cell, of either linkage, depends on the one build of its own runner.
                        self.assertEqual(built.get(cell.get("lib")), cell["runner"], cell["name"])
                        self.assertEqual(cell["vars"]["LIB"], cell["lib"])
                        self.assertIn(f"export MATRIX_LIB={cell['lib']}", cell["exports"])
                    else:
                        self.assertNotIn("lib", cell, cell["name"])
                # No build is planned that no cell uses.
                self.assertEqual(set(built), {cell["lib"] for cell in cells if cell.get("lib")})
        # On a full run every Linux and macOS cell of these jobs shares its runner's build.
        full = self.cells([], ["ci:full"], "pull_request", "runtime")
        self.assertTrue(all(cell.get("lib") for cell in full
                            if job_of(cell) in LIB_JOBS and not cell["runner"].startswith("windows")))
        self.assertEqual({job_of(cell) for cell in full if cell.get("lib")}, LIB_JOBS)
        # A runner with one such cell gets no build: the Ruby host cases build their own.
        ruby = self.cells(["pkg/ext-ruby/lib/ext_io/host.rb"], workflow="runtime")
        self.assertEqual(lib_builds(ruby, "runtime"), [])
        self.assertFalse(any("lib" in cell or "LIB" in cell["vars"] for cell in ruby))
        for workflow in ("engine",):
            self.assertEqual(lib_builds(self.cells([".github/ci/areas.json"], [], "push", workflow), workflow), [])

    def test_release_cells_route_to_the_self_hosted_runner_only_when_given(self):
        labels = ("self-hosted", "ext-mac")
        for name, package in self.releases["packages"].items():
            marked = {cell["name"] for cell in package["build"] if cell.get("self_hosted")}
            with self.subTest(package=name):
                hosted = build_cells(package, "")
                routed = build_cells(package, "", labels)
                self.assertFalse(any("self_hosted" in cell or "runs_on" in cell for cell in hosted))
                self.assertEqual([cell["name"] for cell in hosted], [cell["name"] for cell in routed])
                for cell in routed:
                    if cell["name"] in marked:
                        self.assertEqual(cell["runs_on"], list(labels))
                        self.assertTrue(cell["runner"].startswith("macos"))
                    else:
                        self.assertNotIn("runs_on", cell)
        # The engine and CLI builds of the ext release are among them; an Intel cell never is.
        ext = {cell["name"]: cell for cell in build_cells(self.releases["packages"]["ext"], "", labels)}
        self.assertIn("runs_on", ext["ext CLI engine (macos-universal)"])
        pledge = {cell["name"]: cell for cell in build_cells(self.releases["packages"]["ext-pledge"], "", labels)}
        self.assertNotIn("runs_on", pledge["ext-pledge c2go (darwin-amd64)"])
        # A pull request's dry run is routed the same way, and only with the runner given.
        cells, _ = dry_run_cells(self.releases, "base", ["release:ext"], labels)
        self.assertTrue(any("runs_on" in cell for cell in cells))
        cells, _ = dry_run_cells(self.releases, "base", ["release:ext"])
        self.assertFalse(any("runs_on" in cell or "self_hosted" in cell for cell in cells))

    def test_self_hosted_cells_get_a_home_of_their_own_before_any_setup(self):
        root = Path(__file__).resolve().parents[2]
        for name in ("ci/workflow.yml", "workflows/release.yml"):
            with self.subTest(workflow=name):
                text = (root / ".github" / name).read_text()
                # The job that takes the routed cells: its steps up to the first setup.
                steps = text[text.index("runs-on: ${{ matrix.runs_on || matrix.runner }}"):]
                before = steps[:steps.index("uses: ./.github/actions/setup")]
                self.assertIn("if: matrix.self_hosted\n", before)
                self.assertIn('echo "HOME=$RUNNER_TEMP/home" >>"$GITHUB_ENV"', before)

    def test_self_hosted_cells_route_only_when_a_runner_is_given(self):
        labels = ("self-hosted", "ext-mac")
        marked = {cell["name"] for area in self.areas["areas"].values() for job in area["jobs"].values()
                  for cell in job["cells"] if cell.get("self_hosted")}
        self.assertTrue(marked)
        for workflow in ("engine", "runtime", "base"):
            with self.subTest(workflow=workflow):
                hosted = plan(self.areas, "push", [], [".github/ci/areas.json"], workflow)[0]
                routed = plan(self.areas, "push", [], [".github/ci/areas.json"], workflow, labels)[0]
                # Without a runner nothing changes: no cell carries the flag or other labels.
                self.assertFalse(any("self_hosted" in cell or "runs_on" in cell for cell in hosted))
                self.assertEqual([cell["name"] for cell in hosted], [cell["name"] for cell in routed])
                for cell in routed:
                    if cell["name"] in marked:
                        self.assertEqual(cell["runs_on"], list(labels), cell["name"])
                        self.assertTrue(cell["self_hosted"])
                        # Its name and hosted runner stay, so its check keeps its name.
                        self.assertTrue(cell["runner"].startswith("macos"))
                    else:
                        self.assertNotIn("runs_on", cell, cell["name"])
                        self.assertNotIn("self_hosted", cell, cell["name"])
                # The routed cells leave the capped macOS matrix; the hosted macOS cells stay in it.
                others, macos = split_macos(routed)
                self.assertFalse(any(cell.get("self_hosted") for cell in macos))
                self.assertTrue(all(cell in others for cell in routed if cell.get("self_hosted")))
                # A self-hosted cell builds the libraries itself: a build holds the absolute paths
                # of the runner directory it was made in. The hosted cells keep the shared build.
                self.assertFalse(any("lib" in cell or "LIB" in cell["vars"] for cell in routed if cell.get("self_hosted")))
                self.assertFalse(any("runs_on" in build for build in lib_builds(routed, workflow)))
        core = plan(self.areas, "push", [], [".github/ci/areas.json"], "runtime", labels)[0]
        self.assertIn("ext-lib-macos-latest", {cell.get("lib") for cell in core if not cell.get("self_hosted")})
        # Only a macOS cell may be marked.
        table = copy.deepcopy(self.areas)
        table["areas"]["runtime/go"]["jobs"]["hosts"]["cells"][0]["self_hosted"] = True
        self.assertFalse(table["areas"]["runtime/go"]["jobs"]["hosts"]["cells"][0]["runner"].startswith("macos"))
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(check(table), 1)

    def test_check_rejects_a_lib_job_without_posix_cells(self):
        table = copy.deepcopy(self.areas)
        table["areas"]["runtime/go"]["jobs"]["hosts-windows"]["lib"] = True
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(check(table), 1)

    def test_cells_are_named_for_their_area(self):
        names = {cell["name"] for cell in self.cells(labels=["ci:full"])}
        self.assertIn("runtime/go (sdk, ubuntu-latest)", names)
        self.assertIn("runtime/rust (static, ubuntu-latest)", names)
        self.assertFalse({name for name in names if name.partition(" ")[0].count("/") != 1})
        # A PR that runs part of a suite names the parts it chose after the brackets.
        table = copy.deepcopy(self.areas)
        job = table["areas"]["runtime/go"]["jobs"]["hosts"]
        job.update(targeted=True, targets={"go": {"paths": ["pkg/ext-go/x/**"]}, "c": {"paths": ["lib/x/**"]}})
        cells = plan(table, "pull_request", [], ["pkg/ext-go/x/y.go"], "runtime")[0]
        hosts = [cell for cell in cells if cell["script"] == "scripts/ci/jobs/runtime/go/hosts.sh"]
        self.assertIn("runtime/go (hosts, ubuntu-latest) [go]", {cell["name"] for cell in hosts})

    def test_release_labels_route_to_one_owner(self):
        packages = self.releases["packages"]
        labels = [f"release:{name}" for name in packages]
        for workflow in workflows(self.areas):
            with self.subTest(workflow=workflow):
                self.assertEqual(dry_run_cells(self.releases, workflow, []), ([], []))
                cells, chosen = dry_run_cells(self.releases, workflow, labels)
                expected = {name for name, package in packages.items()
                            if package.get("workflow", DEFAULT_WORKFLOW) == workflow}
                self.assertEqual(set(chosen), expected)
                self.assertEqual(len(cells), sum(len(packages[name]["build"]) or 1 for name in chosen))
        with self.assertRaisesRegex(SystemExit, "unknown release packages"):
            dry_run_cells(self.releases, "runtime", ["release:unknown"])
