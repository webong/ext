#!/usr/bin/env python3
"""Plans a CI run for one workflow using .github/ci/areas.json and .github/ci/releases.json.

Selection, by event:
  push to main, or the label ci:full
      every tool on every platform; on a push, an area with main_paths runs only if a changed
      file matches them
  pull_request
      tool:<name> labels choose jobs by tool. Without them, area paths, job paths and suite
      target paths select the tests. platform:<name> labels choose platforms. Linux is the
      default, and jobs can select a native runner through pr_platform_paths
  workflow_dispatch
      as a pull request, with --labels standing in for the PR's labels
  release:<package> label
      add that package's dry-run builds to its owning workflow

A job marked "lib" takes lib/pledge and lib/ledger from the run's build stage instead of building
them: each of its Linux and macOS cells depends on one build for its runner (scripts/ci/build-lib.sh),
which serves both linkages. A runner with only one such cell gets no build: that cell builds its own,
which costs less than a build job. Windows cells still build their own.

A job marked "on_request" (slow, or needing a real device session) runs only with ci:full; one
marked "push_only" only on a push to main. A cell marked "on_request" runs only with ci:full too: a
macOS cell that repeats what another cell of its job already checks there (a second linkage or
language version), so a push to main asks GitHub for fewer macOS runners at once. A job with its own "tools" runs, when tool: labels pick,
only if a picked tool is among them (so tool:swift runs the Swift cells, not the area's Go ones).

Writes "cells=<json list of cells>", "macos_cells=<json list of the macOS cells>", "builds=<json
list of build cells>" and "run=true|false" to $GITHUB_OUTPUT or stdout, and a summary table to $GITHUB_STEP_SUMMARY when it is set. Standard library only.

The macOS cells are a matrix of their own, which ci.yml runs two at a time per workflow
(max-parallel), so fewer wait at once when GitHub is short of macOS runners and cancels a job no runner
picked up; rerun.yml re-runs the ones that still miss.

A cell marked "self_hosted" may run on a self-hosted macOS runner instead of its hosted one. It does
when --self-hosted gives that runner's labels, which ci.yml passes only for a trusted run (a push, a
manual run, or a pull request from a branch of this repository) and only while the repository
variable CI_SELF_HOSTED_MACOS holds them. Such a cell keeps its name and runner, gains "runs_on" (the
labels) and "self_hosted": true, and joins the uncapped matrix: the runner takes one job at a time,
so the cap would only hold back the hosted macOS cells queued beside it. Its shared lib build is
that runner's own, since a build holds the absolute paths of the machine it was made on.

Usage: plan.py --event EVENT --workflow engine|core|base|runtime [--labels 'a,b'] [--changed FILE]
               [--self-hosted 'self-hosted,label']
       plan.py --check   (scripts exist and are named for their cells, each area names a workflow, cells are runnable)

An area is named <workflow>/<name>, and the workflow it names runs its jobs.
"""
import argparse
import fnmatch
import json
import os
import shlex
import sys

import release_plan


def platform_of(job, cell):
    if job.get("platform"):
        return job["platform"]
    runner = str(cell.get("runner") or "")
    for prefix, name in (("ubuntu", "linux"), ("macos", "macos"), ("windows", "windows")):
        if runner.startswith(prefix):
            return name
    raise SystemExit(f"cannot tell the platform of runner {runner!r}")


def matches(paths, changed):
    if paths is None:
        return True
    for name in changed:
        for pattern in paths:
            # GitHub's ** matches across directories; fnmatch's * already does.
            if fnmatch.fnmatchcase(name, pattern.replace("**", "*")):
                return True
    return False


def job_targets(area, job):
    """The suite targets of a targeted job: its own, else its area's."""
    return job.get("targets", area.get("targets", {})) if job.get("targeted") else {}


def scope_job(area, job, tools, changed, shared):
    targets = job_targets(area, job)
    job_tools = set(job.get("tools", area["tools"]))
    if tools:
        wanted = tools & job_tools
        return bool(wanted), set() if wanted - targets.keys() else wanted
    if (shared or matches(job.get("pr_paths", area.get("pr_paths")), changed)
            or matches(job.get("pr_platform_paths", []), changed)):
        return True, set()
    selected = {name for name, target in targets.items() if matches(target["paths"], changed)}
    return bool(selected), selected


def scope_cell(cell, targets, selected):
    if not selected:
        return cell
    selected_setup = {key for name in selected for key in targets[name].get("setup", [])}
    unused_setup = {key for target in targets.values() for key in target.get("setup", [])} - selected_setup
    setup = {key: value for key, value in cell["setup"].items() if key not in unused_setup}
    names = sorted(selected)
    workflow, area, *job = check_of(cell).split("/")
    area = f"{workflow}/{area}"
    details = [*job, cell["runner"], cell["vars"].get("TOOLCHAIN")]
    details.extend(cell["vars"].get(name.upper()) for name in names)
    label = ", ".join(filter(None, details))
    return dict(cell, setup=setup, vars=dict(cell["vars"], TARGETS=" ".join(names)),
                name=f"{area} ({label}) [{', '.join(names)}]")


def check_of(cell):
    """A cell's area and job, as its script under scripts/ci/jobs names them: core/go/sdk, core/rust."""
    return cell["script"].removeprefix("scripts/ci/jobs/").removesuffix(".sh")


LIB_PLATFORMS = ("linux", "macos")


def lib_key(runner):
    """The name of the build stage's artifact for a runner."""
    return f"ext-lib-{runner}"


def host_of(cell):
    """Where a cell runs: its self-hosted runner's labels, else its hosted runner."""
    return "-".join(cell["runs_on"]) if cell.get("runs_on") else cell["runner"]


def route(cell, self_hosted):
    """Sends a cell marked self_hosted to the self-hosted runner when one is given."""
    if self_hosted and cell.get("self_hosted"):
        return dict(cell, runs_on=list(self_hosted), self_hosted=True)
    return {key: value for key, value in cell.items() if key != "self_hosted"}


def export_vars(cell):
    # Export the matrix values without requiring jq or Python on the runner.
    return "; ".join(f"export MATRIX_{k}={shlex.quote(v)}" for k, v in sorted(cell["vars"].items()))


def share_lib(cells):
    """Keeps the shared lib build only on runners where two or more cells take it."""
    users = {}
    for cell in cells:
        if cell.get("lib"):
            users[cell["lib"]] = users.get(cell["lib"], 0) + 1
    for i, cell in enumerate(cells):
        if cell.get("lib") and users[cell["lib"]] < 2:
            cell = {k: v for k, v in cell.items() if k != "lib"}
            cell["vars"] = {k: v for k, v in cell["vars"].items() if k != "LIB"}
            cells[i] = dict(cell, exports=export_vars(cell))


def workflow_of(area_name):
    """The workflow an area's name starts with: core/go runs in core.yml."""
    return area_name.partition("/")[0]


def workflows(table):
    return sorted({workflow_of(name) for name in table["areas"]})


def lib_builds(cells, workflow):
    """The build stage's cells: one per runner that a selected cell takes the shared build on."""
    hosts = {}
    for cell in cells:
        if cell.get("lib"):
            hosts.setdefault(host_of(cell), cell)
    builds = []
    for host, cell in sorted(hosts.items()):
        build = {"name": f"{workflow}/lib ({host})", "runner": cell["runner"], "lib": lib_key(host)}
        if cell.get("runs_on"):
            build["runs_on"] = cell["runs_on"]
        builds.append(build)
    return builds


def plan(table, event, labels, changed, workflow, self_hosted=()):
    tools_all = set(table["tools"])
    platforms_all = set(table["platforms"])
    # A tool may go by other names (tool:js, tool:javascript and tool:ecmascript are tool:es).
    aliases = table.get("tool_aliases", {})
    tools = {aliases.get(name, name) for name in (l.split(":", 1)[1] for l in labels if l.startswith("tool:"))}
    platforms = {l.split(":", 1)[1] for l in labels if l.startswith("platform:")}
    unknown = (tools - tools_all) | (platforms - platforms_all)
    if unknown:
        raise SystemExit(f"unknown labels: {sorted(unknown)} (tools {sorted(tools_all)}, platforms {sorted(platforms_all)})")
    full = event == "push" or "ci:full" in labels
    on_request = "ci:full" in labels
    shared = matches(table["shared_paths"], changed)
    use_default_platform = not full and not platforms
    if full:
        tools, platforms = tools_all, platforms_all
    elif not platforms:
        platforms = {"linux"}
    planned = []
    areas = {}
    for name, area in table["areas"].items():
        count = 0
        for job in area["jobs"].values():
            if workflow_of(name) != workflow or (job.get("on_request") and not on_request) or (
                job.get("push_only") and event != "push"
            ):
                continue
            main_paths = job.get("main_paths", area.get("main_paths"))
            if full and event == "push" and not shared and not matches(main_paths, changed):
                continue
            wanted, selected = (True, set()) if full else scope_job(area, job, tools, changed, shared)
            if not wanted:
                continue
            cells = [cell for cell in job["cells"] if platform_of(job, cell) in platforms
                     and (on_request or not cell.get("on_request"))]
            if not cells and use_default_platform and not tools and matches(job.get("pr_platform_paths", []), changed):
                cells = job["cells"]
            for cell in cells:
                cell = {key: value for key, value in cell.items() if key != "on_request"}
                cell = route(scope_cell(cell, job_targets(area, job), selected), self_hosted)
                if job.get("lib") and platform_of(job, cell) in LIB_PLATFORMS:
                    key = lib_key(host_of(cell))
                    cell = dict(cell, lib=key, vars=dict(cell["vars"], LIB=key))
                planned.append(dict(cell, exports=export_vars(cell)))
                count += 1
        areas[name] = count
    share_lib(planned)
    return planned, areas, sorted(tools), sorted(platforms), full


def check(table):
    problems = []
    for alias, tool in table.get("tool_aliases", {}).items():
        if tool not in table["tools"] or alias in table["tools"]:
            problems.append(f"tool alias {alias} must name a tool ({tool} is {'not ' if tool not in table['tools'] else ''}one) and not be one")
    names = set()
    for name, area in table["areas"].items():
        workflow, slash, rest = name.partition("/")
        if not slash or not rest or not os.path.isfile(f".github/workflows/{workflow}.yml"):
            problems.append(f"{name}: an area is named <workflow>/<name> for a workflow in .github/workflows")
        for job_name, job in area["jobs"].items():
            # A cell's script under scripts/ci/jobs is <area>.sh when the area has one job, and
            # <area>/<job>.sh otherwise. Its check is named for the area, with the job, when there
            # are several, first in the brackets: core/go (sdk, ubuntu-latest), core/rust (ubuntu-latest).
            check_name = name if len(area["jobs"]) == 1 else f"{name}/{job_name}"
            name_prefix = f"{name} (" if len(area["jobs"]) == 1 else f"{name} ({job_name}, "
            job_tools = job.get("tools", area["tools"])
            if "group" in job:
                problems.append(f"{check_name}: a job has no group; its area's name says which workflow runs it")
            if set(job_tools) - set(area["tools"]):
                problems.append(f"{check_name}: tools {sorted(set(job_tools) - set(area['tools']))} are not area tools")
            if job.get("pr_paths", area.get("pr_paths")) is None:
                problems.append(f"{check_name}: neither the job nor its area has pr_paths")
            if job.get("lib") and not any(platform_of(job, cell) in LIB_PLATFORMS for cell in job["cells"]):
                problems.append(f"{check_name}: takes the shared lib build but has no Linux or macOS cell")
            if job.get("targeted") and not job_targets(area, job):
                problems.append(f"{check_name}: targeted job has no targets")
            for target in job_targets(area, job):
                if target not in job_tools:
                    problems.append(f"{check_name}: target {target} is not one of the job's tools")
            if job["cells"] and all(cell.get("on_request") for cell in job["cells"]):
                problems.append(f"{check_name}: every cell is on request; mark the job on_request instead")
            for cell in job["cells"]:
                platform_of(job, cell)
                if cell.get("self_hosted") and platform_of(job, cell) != "macos":
                    problems.append(f"{cell['name']}: only a macOS cell may run on the self-hosted macOS runner")
                if not cell["name"].startswith(name_prefix) or not cell["name"].endswith(")"):
                    problems.append(f"{cell['name']}: a cell of {check_name} is named {name_prefix}...)")
                if cell["script"] != f"scripts/ci/jobs/{check_name}.sh":
                    problems.append(f"{cell['name']}: script {cell['script']} is not scripts/ci/jobs/{check_name}.sh")
                if not os.path.isfile(cell["script"]):
                    problems.append(f"{cell['name']}: script {cell['script']} does not exist")
                if cell["name"] in names:
                    problems.append(f"{cell['name']}: two cells have this name")
                names.add(cell["name"])
    for problem in problems:
        print(problem, file=sys.stderr)
    return 1 if problems else 0


def split_macos(cells):
    """Splits the cells into the ones on other runners and the hosted macOS ones, which ci.yml caps."""
    capped = [cell["runner"].startswith("macos") and not cell.get("self_hosted") for cell in cells]
    return ([cell for cell, cap in zip(cells, capped) if not cap],
            [cell for cell, cap in zip(cells, capped) if cap])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--event")
    parser.add_argument("--workflow", help="plan only the areas of engine, core, base, or runtime")
    parser.add_argument("--labels", default="")
    parser.add_argument("--changed", help="file listing changed paths, separated by NUL or newline")
    parser.add_argument("--areas", default=".github/ci/areas.json")
    parser.add_argument("--check", action="store_true", help="check areas.json against the scripts")
    parser.add_argument("--self-hosted", default="",
                        help="labels of the self-hosted macOS runner for cells marked self_hosted; empty keeps them hosted")
    args = parser.parse_args()
    with open(args.areas) as f:
        table = json.load(f)
    with open(".github/ci/releases.json") as f:
        releases = json.load(f)
    if args.check:
        return max(check(table), release_plan.check(releases))
    if not args.event or args.workflow not in workflows(table):
        parser.error(f"--event and --workflow (one of {workflows(table)}) are required")
    labels = [l.strip() for l in args.labels.split(",") if l.strip()]
    changed = []
    if args.changed:
        with open(args.changed, "rb") as f:
            paths = f.read()
        entries = paths.split(b"\0") if b"\0" in paths else paths.splitlines()
        changed = [os.fsdecode(path) for path in entries if path]
    self_hosted = tuple(l.strip() for l in args.self_hosted.split(",") if l.strip())
    planned, areas, tools, platforms, full = plan(table, args.event, labels, changed, args.workflow, self_hosted)
    release_cells, packages = release_plan.dry_run_cells(releases, args.workflow, labels)
    cells = planned + release_cells
    builds = lib_builds(cells, args.workflow)
    others, macos = split_macos(cells)
    lines = [
        f"cells={json.dumps(others, separators=(',', ':'))}",
        f"macos_cells={json.dumps(macos, separators=(',', ':'))}",
        f"builds={json.dumps(builds, separators=(',', ':'))}",
        f"run={'true' if cells else 'false'}",
    ]
    out = os.environ.get("GITHUB_OUTPUT")
    if out:
        with open(out, "a") as f:
            f.write("\n".join(lines) + "\n")
    else:
        print("\n".join(lines))

    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            mode = "full run" if full else f"tools: {', '.join(tools) or 'from changed paths'}"
            f.write(f"### {args.workflow}.yml plan ({args.event}; {mode}; platforms: {', '.join(platforms)})\n\n")
            f.write("| Area | Cells |\n| --- | --- |\n")
            for name, count in areas.items():
                f.write(f"| {name} | {count} |\n")
            f.write(f"\nShared lib builds: {', '.join(host_of(b) for b in builds) or 'none'}.\n")
            routed = sum(bool(cell.get("self_hosted")) for cell in cells)
            f.write(f"\nOn the self-hosted macOS runner ({', '.join(self_hosted) or 'none configured'}): {routed} cells.\n")
            f.write(f"\nRelease dry runs: {', '.join(packages) or 'none'} ({len(release_cells)} cells).\n")
            f.write("\nUse `tool:<name>`, `platform:<name>`, `ci:full`, or `release:<package>` to change what runs.\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
