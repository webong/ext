import contextlib
import copy
import io
import json
import unittest
from pathlib import Path

from plan import check, plan
from release_plan import DEFAULT_WORKFLOW, dry_run_cells


class CIPlanTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.areas = json.loads(Path(".github/ci/areas.json").read_text())
        cls.releases = json.loads(Path(".github/ci/releases.json").read_text())

    def cells(self, paths=(), labels=(), event="pull_request", workflow=None):
        workflows = (workflow,) if workflow else self.areas["workflows"]
        return [
            cell
            for workflow in workflows
            for cells in plan(self.areas, event, labels, paths, workflow)[0].values()
            for cell in cells
        ]

    def test_ruby_change_only_runs_ruby(self):
        for paths, labels in [
            (["pkg/ext-ruby/lib/ext_io/host.rb"], []),
            ([], ["tool:ruby"]),
        ]:
            with self.subTest(paths=paths, labels=labels):
                cells = self.cells(paths, labels)
                self.assertTrue(any(cell["name"].startswith("core/jsonline/ruby") for cell in cells))
                hosts = [cell for cell in cells if cell["name"].partition(" ")[0] == "core/jsonline/hosts"]
                self.assertTrue(hosts)
                for cell in hosts:
                    self.assertEqual(cell["vars"]["TARGETS"], "ruby")
                    self.assertEqual(set(cell["setup"]), {"go", "go_cache", "ruby"})
                self.assertTrue(all(cell["name"].startswith(("core/jsonline/ruby ", "core/jsonline/hosts ")) for cell in cells))

    def test_other_package_changes_stay_scoped(self):
        cases = {
            "pkg/ext-php/src/Host.php": ("core/jsonline/hosts [php]", "core/jsonline/php"),
            "pkg/ext-lua/ext_io/host.lua": ("core/jsonline/hosts [lua]", "core/jsonline/lua", "core/jsonline/lua-rock"),
            "pkg/ext-dotnet/ExtIO/Plugin.cs": ("core/jsonline/hosts [csharp]", "core/jsonline/dotnet"),
            "pkg/ext-python/ext_io/plugin.py": ("core/jsonline/hosts [python]", "core/jsonline/language-sdks [python]"),
            "pkg/ext-ts/test.mjs": ("core/jsonline/language-sdks [javascript]",),
            "pkg/ext-web/test.mjs": ("runtime/web-js",),
        }
        for path, expected in cases.items():
            with self.subTest(path=path):
                jobs = {cell["name"].partition(" (")[0] for cell in self.cells([path])}
                self.assertEqual(jobs, set(expected))

    def test_language_sdk_checks_belong_to_core(self):
        script = "scripts/ci/jobs/core/jsonline/language-sdks.sh"
        for paths, labels, target in [
            (["pkg/ext-python/ext_io/plugin.py"], [], "python"),
            (["pkg/ext-ts/test.mjs"], [], "javascript"),
            ([], ["tool:python"], "python"),
            ([], ["tool:javascript"], "javascript"),
        ]:
            with self.subTest(paths=paths, labels=labels):
                core = self.cells(paths, labels, workflow="core")
                self.assertEqual([cell["vars"]["TARGETS"] for cell in core if cell["script"] == script], [target])
                runtime = self.cells(paths, labels, workflow="runtime")
                self.assertFalse(any(cell["script"] == script for cell in runtime))

    def test_areas_are_named_for_their_workflow(self):
        self.assertEqual(check(self.areas), 0)
        owner = {group: workflow for workflow, groups in self.areas["workflows"].items() for group in groups}
        expected = {
            "engine": {"engine/plugin", "engine/ledger", "engine/c2go"},
            "core": {"core/go", "core/linked", "core/jsonline", "core/web"},
            "runtime": {"runtime/native", "runtime/wamr", "runtime/web-js", "runtime/dotnet-windows"},
        }
        self.assertEqual(set(self.areas["areas"]), set().union(*expected.values()))
        for name, area in self.areas["areas"].items():
            workflow = name.partition("/")[0]
            for job_name, job in area["jobs"].items():
                with self.subTest(area=name, job=job_name):
                    self.assertIn(name, expected[owner[job["group"]]])
                    for cell in job["cells"]:
                        self.assertTrue(cell["name"].startswith(f"{name} (" if len(area["jobs"]) == 1 else f"{name}/{job_name} ("))
                        self.assertTrue(cell["script"].startswith(f"scripts/ci/jobs/{name}"))
        # Every planned cell runs in the workflow its name starts with, on every kind of run.
        for event, labels in [("push", []), ("pull_request", ["ci:full"])]:
            for workflow in self.areas["workflows"]:
                with self.subTest(event=event, labels=labels, workflow=workflow):
                    cells = self.cells([".github/ci/areas.json"], labels, event, workflow)
                    self.assertTrue(cells)
                    self.assertTrue(all(cell["name"].startswith(f"{workflow}/") for cell in cells))

    def test_check_rejects_an_area_in_another_workflow(self):
        for mutate in [
            lambda t: t["areas"]["core/go"]["jobs"]["go"].update(group="runtimes"),
            lambda t: t["areas"]["engine/ledger"]["jobs"]["posix"]["cells"][0].update(name="ledger/posix (x)"),
            lambda t: t["areas"]["runtime/web-js"]["jobs"]["web-js"]["cells"][0].update(
                script="scripts/ci/jobs/core/go.sh"),
            lambda t: t["areas"].update({"native": t["areas"].pop("runtime/native")}),
        ]:
            table = copy.deepcopy(self.areas)
            mutate(table)
            with self.subTest(mutate=mutate), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(check(table), 1)

    def test_linkage_cells_are_static_and_dynamic(self):
        cells = self.areas["areas"]["core/linked"]["jobs"]["linked"]["cells"]
        self.assertEqual({cell["name"].partition(" (")[2].partition(",")[0] for cell in cells}, {"static", "dynamic"})

    def test_ledger_change_runs_every_core_job(self):
        core_jobs = {
            name if len(area["jobs"]) == 1 else f"{name}/{job_name}"
            for name, area in self.areas["areas"].items() if name.startswith("core/")
            for job_name, job in area["jobs"].items()
            if not job.get("on_request") and not job.get("push_only")
        }
        for path in ["lib/ledger/src/store.c", "lib/ledger/include/ext_ledger.h"]:
            with self.subTest(path=path):
                linux = self.cells([path], ["platform:linux", "platform:macos", "platform:windows"], workflow="core")
                ran = {cell["name"].partition(" (")[0] for cell in linux}
                self.assertEqual(ran, core_jobs)
                # The full suites run, not a target's part of one.
                self.assertFalse(any("TARGETS" in cell["vars"] for cell in linux))
                engine = {cell["name"].partition(" (")[0] for cell in self.cells([path], workflow="engine")}
                self.assertEqual(engine, {"engine/ledger/posix", "engine/ledger/sqlite"})
                self.assertEqual(self.cells([path], workflow="runtime"), [])

    def test_multiple_hosts_share_each_runner(self):
        cells = self.cells(["pkg/ext-ruby/lib/ext_io.rb", "pkg/ext-python/ext_io/plugin.py"])
        hosts = [cell for cell in cells if cell["name"].partition(" ")[0] == "core/jsonline/hosts"]
        self.assertTrue(hosts)
        for cell in hosts:
            self.assertEqual(cell["vars"]["TARGETS"], "python ruby")
            self.assertEqual(set(cell["setup"]), {"go", "go_cache", "python", "ruby"})

    def test_shared_changes_and_full_runs_keep_full_host_suite(self):
        for paths, labels, event in [
            (["lib/plugin/testdata/v1/host-cases.json"], [], "pull_request"),
            ([], ["ci:full"], "pull_request"),
            (["pkg/ext-ruby/lib/ext_io/host.rb"], [], "push"),
        ]:
            with self.subTest(paths=paths, labels=labels, event=event):
                cells = self.cells(paths, labels, event)
                self.assertTrue(any(cell["name"].startswith("core/jsonline/go-purego") for cell in cells))
                hosts = [cell for cell in cells if cell["name"].partition(" ")[0] == "core/jsonline/hosts"]
                self.assertTrue(hosts)
                for cell in hosts:
                    self.assertNotIn("TARGETS", cell["vars"])
                    self.assertTrue({"python", "ruby", "lua", "php", "dotnet"} <= cell["setup"].keys())

    def test_platform_specific_changes_use_their_runner(self):
        path = "pkg/ext-windows/web/Ext.Web.Windows.csproj"
        cells = self.cells([path])
        self.assertTrue(cells)
        self.assertTrue(all(cell["runner"].startswith("windows") for cell in cells))
        self.assertEqual(self.cells([path], ["platform:linux"]), [])
        self.assertEqual(self.cells(["docs/ci.md"]), [])

    def test_release_labels_route_to_one_owner(self):
        packages = self.releases["packages"]
        labels = [f"release:{name}" for name in packages]
        for workflow in self.areas["workflows"]:
            with self.subTest(workflow=workflow):
                self.assertEqual(dry_run_cells(self.releases, workflow, []), ([], []))
                cells, chosen = dry_run_cells(self.releases, workflow, labels)
                expected = {name for name, package in packages.items()
                            if package.get("workflow", DEFAULT_WORKFLOW) == workflow}
                self.assertEqual(set(chosen), expected)
                self.assertEqual(len(cells), sum(len(packages[name]["build"]) or 1 for name in chosen))
        with self.assertRaisesRegex(SystemExit, "unknown release packages"):
            dry_run_cells(self.releases, "core", ["release:unknown"])
