#!/usr/bin/env bash
# Verify archives and assemble the metadata for the tagged release.
. "$(dirname "$0")/../../ci/jobs/lib.sh"

version="${GITHUB_REF_NAME#ext-agenda-v}"
[[ "$GITHUB_REF_NAME" == ext-agenda-v* && "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || {
  echo "expected an ext-agenda-vX.Y.Z tag" >&2
  exit 1
}

(
cd dist
cat ./ext-agenda-"$version"-*.sha256 >checksums.txt
sha256sum -c checksums.txt
archives=(./ext-agenda-"$version"-*.tar.gz)
[[ ${#archives[@]} -eq 5 ]] || { echo "expected five platform archives" >&2; exit 1; }
)

python3 -I scripts/library-citation.py scripts/release/ext-agenda/citation.json "$version" "$GITHUB_REF_NAME" dist
cp lib/agenda/interface.json dist/ext_agenda.interface.json
rm dist/ext-agenda-"$version"-*.sha256
