#!/usr/bin/env bash
# ext-php release, build: test the SDK and stage the package as a zip for the GitHub release. The zip's
# composer.json carries the release's version, so Composer can install it from an "artifact"
# repository. No Packagist yet.
. "$(dirname "$0")/../sdk-dist.sh"

# Version: composer.json declares none (Packagist takes it from the tag), so a dry run takes the input
(
export INPUT_VERSION="${INPUT_VERSION_DISPATCH:-}"
export REF_NAME="${GITHUB_REF_NAME:-}"
export REF_TYPE="${GITHUB_REF_TYPE:-}"
if [[ "$REF_TYPE" == tag ]]; then version="${REF_NAME#ext-php-v}"; else version="${INPUT_VERSION:-0.1.0}"; fi
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "version '$version' must look like 0.1.0" >&2; exit 1; }
echo "VERSION=$version" >>"$GITHUB_ENV"
)
ci_import_env

# Test
(
cd pkg/ext-php
composer validate --strict
php tests/run.php
)
ci_import_env

# Pack: the files git tracks, less what composer.json's archive excludes, with the version set
(
set -euo pipefail
out="$GITHUB_WORKSPACE/dist/ext-php-$VERSION"
stage="$(mktemp -d)/ext-io"
mkdir -p "$out" "$stage"
git archive --format=tar HEAD:pkg/ext-php -- . ':!tests' ':!examples' | tar -x -C "$stage"
php -r '
  $f = $argv[1];
  $j = json_decode(file_get_contents($f), true, 512, JSON_THROW_ON_ERROR);
  $j = ["name" => $j["name"], "version" => $argv[2]] + $j;
  file_put_contents($f, json_encode($j, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES) . "\n");
' "$stage/composer.json" "$VERSION"
# Not --strict: Composer warns about a version field, which an artifact repository needs.
(cd "$stage" && composer validate --no-check-publish)
(cd "$stage/.." && zip -qrX "$out/ext-io-php-$VERSION.zip" ext-io)
# The dist/ branch's tree: what the zip holds
sdk_stage_package ext-php "$stage"
unzip -l "$out/ext-io-php-$VERSION.zip" | grep -E '/(tests|examples)/' && { echo 'unexpected files in the zip' >&2; exit 1; } || true
)
ci_import_env

# Check that Composer installs the zip and the autoloader loads both namespaces
(
set -euo pipefail
work="$(mktemp -d)"
mkdir "$work/artifacts"
cp "dist/ext-php-$VERSION/ext-io-php-$VERSION.zip" "$work/artifacts/"
cat >"$work/composer.json" <<JSON
{"repositories": [{"type": "artifact", "url": "artifacts/"}], "require": {"webong/ext-io": "$VERSION"}}
JSON
(cd "$work" && composer install --quiet --no-interaction)
php -r 'require $argv[1]; var_dump(\EXT\IO\Guest\API_VERSION === "ext.io.pc/v1"); var_dump(class_exists(\EXT\IO\Host\Host::class));' \
  "$work/vendor/autoload.php" | grep -c 'bool(true)' | grep -qx 2
echo "composer installs webong/ext-io $VERSION and loads EXT\\IO\\Guest and EXT\\IO\\Host"
)
ci_import_env

# Checksums
(
cd "dist/ext-php-$VERSION"
sha256sum ./*.zip ./*.tar.gz | tee checksums.txt
)
ci_import_env

# Keep what this build ships: the workflow uploads release-out/ for the publish job.
(
mkdir -p release-out
shopt -s nullglob
found=0
for f in dist/ext-php-${VERSION}/*; do cp -R "$f" release-out/; found=1; done
[ "$found" = 1 ] || { echo "nothing to ship matched the upload paths" >&2; exit 1; }
)
