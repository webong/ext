#!/usr/bin/env bash
# Tags one package release (<package>-vX.Y.Z) and pushes that tag alone, which starts release.yml.
#
# Before it tags, it checks what docs/module-versioning.md asks of a release tag:
#   1. the package is in .github/ci/releases.json, and the tag exists neither locally nor on the remote;
#   2. REVISION is on the remote's main;
#   3. a dry run of the package passed at REVISION: a successful manual Release run on that commit
#      with the package's build jobs (gh workflow run release.yml -f package=<package> starts one);
#   4. no Engine, Base or Runtime run on main and no Release run is queued or in progress. Each asks
#      GitHub for hosted macOS runners, and when too many wait at once GitHub cancels the ones no
#      runner picked up, so tagging while they run is what leaves a release with cancelled jobs.
#      It waits for them (up to EXT_RELEASE_WAIT minutes, default 90), or fails at once with --no-wait.
# Without --push it runs the checks and prints what it would tag: pushing a tag is irreversible, and
# tags are never moved or deleted.
#
# Usage: scripts/release-tag.sh [--push] [--no-wait] [-m MESSAGE] PACKAGE VERSION [REVISION]
#   PACKAGE    a package of .github/ci/releases.json (ext-pledge, ext, ...)
#   VERSION    X.Y.Z; the tag is the package's tag prefix followed by it
#   REVISION   the commit to tag (default: the remote's main)
#   MESSAGE    the annotated tag's message (default: "<package> vX.Y.Z")
# Environment: EXT_RELEASE_REMOTE (default origin), EXT_RELEASE_REPO (default: gh's repository),
# EXT_RELEASE_WAIT (minutes). Needs: bash, git, gh (authenticated) and python3.
set -euo pipefail
cd "$(dirname "$0")/.."

die() { echo "release-tag: $*" >&2; exit 1; }

push=no wait=yes message=
while [ $# -gt 0 ]; do
  case $1 in
    --push) push=yes; shift ;;
    --no-wait) wait=no; shift ;;
    -m) [ $# -ge 2 ] || die "-m needs a message"; message=$2; shift 2 ;;
    -*) die "unknown option $1" ;;
    *) break ;;
  esac
done
[ $# -eq 2 ] || [ $# -eq 3 ] || die "usage: $0 [--push] [--no-wait] [-m MESSAGE] PACKAGE VERSION [REVISION]"
package=$1 version=$2
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "version $version is not X.Y.Z"
remote=${EXT_RELEASE_REMOTE:-origin}
repo=${EXT_RELEASE_REPO:-$(gh repo view --json nameWithOwner -q .nameWithOwner)}
limit=${EXT_RELEASE_WAIT:-90}

prefix=$(python3 -I -c '
import json, sys
packages = json.load(open(".github/ci/releases.json"))["packages"]
p = packages.get(sys.argv[1])
print(p["tag_prefixes"][0] if p else "")' "$package")
[ -n "$prefix" ] || die "$package is not a package of .github/ci/releases.json"
tag=$prefix$version
message=${message:-"$package v$version"}

git fetch -q "$remote" main
rev=$(git rev-parse --verify "${3:-$remote/main}^{commit}")
short=$(git rev-parse --short "$rev")
git merge-base --is-ancestor "$rev" "$remote/main" || die "$short is not on $remote/main"
if git rev-parse -q --verify "refs/tags/$tag" >/dev/null; then die "tag $tag already exists locally"; fi
if [ -n "$(git ls-remote --tags "$remote" "refs/tags/$tag")" ]; then die "tag $tag already exists on $remote"; fi
echo "$tag at $short ($message)"

# 3. A passed dry run of the package on this commit: a run that holds one of the package's own build
# cells, by the names releases.json gives them (ext's are "ext CLI engine (...)", not "ext build").
cells=$(python3 -I -c '
import json, sys
print("\n".join(c["name"] for c in json.load(open(".github/ci/releases.json"))["packages"][sys.argv[1]]["build"]))' "$package")
[ -n "$cells" ] || die "$package has no build cells; its dry run is a pull request label, release:$package"
dry=
for run in $(gh api "repos/$repo/actions/workflows/release.yml/runs?event=workflow_dispatch&head_sha=$rev&status=success&per_page=50" \
  -q '.workflow_runs[].id'); do
  if gh api "repos/$repo/actions/runs/$run/jobs?per_page=100" -q '.jobs[].name' | grep -qxF "$cells"; then
    dry=$run
    break
  fi
done
[ -n "$dry" ] || die "no dry run of $package passed at $short; start one with: gh workflow run release.yml --ref main -f package=$package"
echo "dry run passed: https://github.com/$repo/actions/runs/$dry"

# 4. Nothing else asking for runners. Lists each busy run as "<workflow> <event> <branch> <url>".
busy() {
  local status
  for status in queued in_progress waiting requested pending; do
    gh api "repos/$repo/actions/runs?status=$status&per_page=100" -q '.workflow_runs[]
      | select(.name == "Release" or ((.name == "Engine" or .name == "Base" or .name == "Runtime") and .head_branch == "main" and .event == "push"))
      | "\(.name) \(.event) \(.head_branch) \(.html_url)"'
  done
}
deadline=$(( $(date +%s) + limit * 60 ))
while :; do
  running=$(busy)
  [ -n "$running" ] || break
  echo "waiting for runs that ask for the same runners:"
  printf '  %s\n' "$running"
  [ "$wait" = yes ] || die "runs are in progress; tag once they finish, or drop --no-wait to wait for them"
  [ "$(date +%s)" -lt "$deadline" ] || die "still busy after $limit minutes; nothing was tagged"
  sleep 60
done
echo "no Engine, Base or Runtime run on main and no Release run in progress"

if [ "$push" != yes ]; then
  echo "dry run: nothing was tagged. Re-run with --push to tag $tag and push it."
  exit 0
fi
git tag -a "$tag" -m "$message" "$rev"
# One tag per push: GitHub starts no workflow run for a push of more than three tags.
git push "$remote" "refs/tags/$tag" || die "push failed; the local tag remains and can be deleted with git tag -d $tag"
echo "pushed $tag; its release run: https://github.com/$repo/actions/workflows/release.yml"
