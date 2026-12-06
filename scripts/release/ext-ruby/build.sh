#!/usr/bin/env bash
# ext-ruby release, build: test the SDK and stage the two gems (ext-io, the guest, and ext-io-host, the
# host with its native extension) for the GitHub release. No RubyGems upload yet.
. "$(dirname "$0")/../sdk-dist.sh"

# Version
(
export INPUT_VERSION="${INPUT_VERSION_DISPATCH:-}"
export REF_NAME="${GITHUB_REF_NAME:-}"
export REF_TYPE="${GITHUB_REF_TYPE:-}"
declared=$(ruby -e 'require_relative "pkg/ext-ruby/lib/ext_io/plugin/version"; print ExtIO::Plugin::VERSION')
if [[ "$REF_TYPE" == tag ]]; then version="${REF_NAME#ext-ruby-v}"; else version="${INPUT_VERSION:-$declared}"; fi
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "version '$version' must look like 0.1.0" >&2; exit 1; }
[[ "$declared" == "$version" ]] || { echo "pkg/ext-ruby/lib/ext_io/plugin/version.rb says $declared but the release is $version" >&2; exit 1; }
echo "VERSION=$version" >>"$GITHUB_ENV"
)
ci_import_env

# Test
(
cd pkg/ext-ruby
ruby -w test/all.rb
)
ci_import_env

# Build the gems
(
set -euo pipefail
out="$GITHUB_WORKSPACE/dist/ext-ruby-$VERSION"
mkdir -p "$out"
cd pkg/ext-ruby
gem build ext-io.gemspec --output "$out/ext-io-$VERSION.gem"
gem build ext-io-host.gemspec --output "$out/ext-io-host-$VERSION.gem"
)
ci_import_env

# Check that the gems install and load: the host's extension builds against the checkout's header
(
set -euo pipefail
out="$GITHUB_WORKSPACE/dist/ext-ruby-$VERSION"
home="$(mktemp -d)"
export GEM_HOME="$home" GEM_PATH="$home" EXT_HOST_INCLUDE="$GITHUB_WORKSPACE/lib/plugin/include"
gem install --local --no-document "$out/ext-io-$VERSION.gem"
gem install --local --no-document "$out/ext-io-host-$VERSION.gem"
cd "$home"
ruby -e 'require "ext_io/plugin"; require "ext_io/host"; puts "loads ext_io/plugin and ext_io/host"'
)
ci_import_env

# The dist/ branch's tree: pkg/ext-ruby without its tests, with the engine header in include/, so
# Bundler can install both gems from the branch and the host's extension builds there
(
set -euo pipefail
tree="$(mktemp -d)/ext-ruby"
mkdir -p "$tree/include"
git archive --format=tar HEAD:pkg/ext-ruby -- . ':!test' | tar -x -C "$tree"
cp lib/plugin/include/ext_plugin_host.h "$tree/include/"
# Built from the tree alone, the host gem carries the header and its extension finds it.
home="$(mktemp -d)"
(cd "$tree" && gem build ext-io.gemspec --output "$home/ext-io.gem" && gem build ext-io-host.gemspec --output "$home/ext-io-host.gem")
(export GEM_HOME="$home/gems" GEM_PATH="$home/gems"; unset EXT_HOST_INCLUDE
  gem install --local --no-document "$home/ext-io.gem" "$home/ext-io-host.gem" &&
  cd "$home" && ruby -e 'require "ext_io/host"; puts "the dist tree builds ext-io-host on its own"')
sdk_stage_package ext-ruby "$tree"
)
ci_import_env

# Checksums
(
cd "dist/ext-ruby-$VERSION"
sha256sum ./*.gem ./*.tar.gz | tee checksums.txt
)
ci_import_env

# Keep what this build ships: the workflow uploads release-out/ for the publish job.
(
mkdir -p release-out
shopt -s nullglob
found=0
for f in dist/ext-ruby-${VERSION}/*; do cp -R "$f" release-out/; found=1; done
[ "$found" = 1 ] || { echo "nothing to ship matched the upload paths" >&2; exit 1; }
)
