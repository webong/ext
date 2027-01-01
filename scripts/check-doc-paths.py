#!/usr/bin/env python3
"""Fail when a Markdown file names a repository path that does not exist.

Checks every tracked .md file for:

- relative links, [text](path), which must resolve from the file's directory;
- backticked paths, `lib/pledge/src/host.c`, whose first segment is a directory at the
  repository root or beside the file, which must exist from either place.

A path may carry a Go selector (`cengine/pledge.Open`), a line or symbol (`host.c:12`,
`adapters.go:invoke`) or a trailing slash. It is checked when its first segment is a directory at
the root or beside the file, and it may be relative to a component (`src/host.c` in a doc about
`lib/pledge`): it resolves from the root, the file's directory or its parents, or any `lib/*`,
`bin/*` or `pkg/*` component. A sentence that says the path is gone (formerly, removed,
renamed, has no ...; the line, the one before it and the two after it) is history, not a claim, and so is
a document whose status paragraph says it is historical or superseded. What is left and still
legitimate goes in ALLOW below.

    check-doc-paths.py           report and exit 1 on any missing path
    check-doc-paths.py FILE...   check only these files
"""
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Files that record history by design, and directories whose Markdown is not ours.
SKIP_FILES = {"docs/module-history.md"}
SKIP_DIRS = ("vendor/", "third_party/", "node_modules/", ".claude/")

# Paths that are never in the tree: release branches, build output and installed layouts.
# An entry ending in "/" allows every path under it; "file:path" allows one path in one file.
ALLOW = [
    "dist/",
    "lib/libext_",
    "bin/ext_",
    "bin/ext",
    "bin/ext-lib/",
    "bin/ext-packages/",
    "bin/provider.exe",
    "examples/web/extensions/dist",
    # Another repository's layout, named as it is there.
    "docs/contract-names.md:lib/blockade/",
    "docs/contract-names.md:lib/board/",
    "docs/contract-names.md:lib/jangolova/",
    "docs/resource-discovery-design.md:src/",
    # The names this ADR replaced, in its table of before and after.
    "docs/adr-contract-normalization.md:tests/fixtures/cto/",
    "docs/adr-contract-normalization.md:tests/fixtures/ctn/",
    # CTO's Go copy of the sandbox contract and its drivers, in the decisions that made and deleted them.
    "docs/adr-contract-normalization.md:src/cto/sandbox",
    "docs/adr-products-as-programs.md:src/cto/sandbox",
    "docs/adr-sandboxing.md:src/cto/sandbox",
    "docs/adr-sandboxing.md:src/cto/internal/confine",
    # Planned files, named as plans.
    "docs/adr-agent-desktop.md:src/ctx/system/device/desktop",
    # Version tags, not paths.
    "docs/module-versioning.md:pkg/ext-go/engine/v0.7.0",
    "docs/module-versioning.md:src/ctn/v",
    "docs/module-versioning.md:src/cto/v",
]

HISTORY = re.compile(
    r"\b(formerly|was|were|removed|retired|renamed|moved|moves|became|becomes|gone|deprecated|no longer|"
    r"previously|historical|superseded|replaced|until|before|has no|have no|there is no|"
    r"rejected|instead of)\b",
    re.IGNORECASE,
)
TICK = re.compile(r"`([A-Za-z0-9_.@/-]+/[A-Za-z0-9_.@/:-]*)`")
LINK = re.compile(r"\]\(([^)\s]+)\)")
FENCE = re.compile(r"^\s*(```|~~~)")


def tracked(paths):
    if paths:
        return [os.path.relpath(os.path.abspath(p), ROOT) for p in paths]
    out = subprocess.run(["git", "ls-files", "-z", "*.md"], cwd=ROOT, capture_output=True, check=True)
    return [p for p in out.stdout.decode().split("\0") if p]


def allowed(md, path):
    for entry in ALLOW:
        file, sep, rest = entry.partition(":")
        scoped = sep and file.endswith(".md")
        pattern, target = (rest, md == file) if scoped else (entry, True)
        if target and (path == pattern.rstrip("/") or path.startswith(pattern)):
            return True
    return False


def bases(base):
    out = [""]
    while base:
        out.append(base)
        base = os.path.dirname(base)
    for group in ("lib", "bin", "pkg"):
        d = os.path.join(ROOT, group)
        if os.path.isdir(d):
            out += [os.path.join(group, c) for c in sorted(os.listdir(d))]
    return out


def exists(path, base):
    path = re.sub(r":[A-Za-z0-9_-]+$", "", path).rstrip("/")
    for cand in (os.path.join(ROOT, b, path) for b in bases(base)):
        if os.path.exists(cand):
            return True
        # A Go selector or an extension the prose added: pkg/name.Func, file.go.
        head = cand
        while "." in os.path.basename(head):
            head = head.rsplit(".", 1)[0]
            if os.path.exists(head):
                return True
    return False


def candidate(path, base):
    if path.startswith(("http", "github.com/", "xallet.app/", "/", "./", "../", "~")):
        return False
    if "..." in path or re.search(r"X\.Y\.Z|\bvX\b", path):
        return False
    # Only a path that starts at the root or in the file's own directory is a claim about this
    # tree; the other bases are places to resolve it, not reasons to check `engine/pledge` or an
    # npm subpath such as `ext-web/native`.
    first = path.split("/")[0]
    return bool(first) and any(os.path.isdir(os.path.join(ROOT, b, first)) for b in ("", base))


def check(md):
    base = os.path.dirname(md)
    problems = []
    fenced = False
    with open(os.path.join(ROOT, md), encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines()
    status = re.search(r"^\s*(>\s*)?(\*\*)?Status\b.*?(?:\n\s*\n|\Z)", "\n".join(lines[:20]),
                       re.MULTILINE | re.DOTALL)
    if status and re.search(r"\b(historical|superseded)\b", status.group(0), re.IGNORECASE):
        return problems
    for n, line in enumerate(lines, 1):
            if FENCE.match(line):
                fenced = not fenced
                continue
            if fenced or HISTORY.search(" ".join(lines[max(n - 2, 0):n + 2])):
                continue
            # The text of a link is checked as the link.
            line = re.sub(r"\[[^\]]*\]\(", "](", line)
            for target in LINK.findall(line):
                target = target.split("#", 1)[0]
                if not target or re.match(r"^[a-z][a-z0-9+.-]*:", target):
                    continue
                if not os.path.exists(os.path.normpath(os.path.join(ROOT, base, target))):
                    if not allowed(md, os.path.normpath(os.path.join(base, target))):
                        problems.append(f"{md}:{n}: link to missing {target}")
            for path in TICK.findall(line):
                if candidate(path, base) and not exists(path, base) and not allowed(md, path):
                    problems.append(f"{md}:{n}: names missing `{path}`")
    return problems


def main(argv):
    problems = []
    for md in tracked(argv[1:]):
        if md in SKIP_FILES or any(part in md for part in SKIP_DIRS) or md.startswith("dist/"):
            continue
        if os.path.isfile(os.path.join(ROOT, md)):
            problems += check(md)
    for p in problems:
        print(p)
    if problems:
        print(f"\n{len(problems)} missing path(s). Fix the doc, or add a deliberate exception to "
              "ALLOW in scripts/check-doc-paths.py.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
