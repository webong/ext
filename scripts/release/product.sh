#!/usr/bin/env bash
# The release of one product (ctx, ctn or cto), tagged <product>-vX.Y.Z; each product's
# scripts/release/<product>/{build,prepare,release}.sh calls this with its name.
#
#   product.sh build <product>    the build cell: test the product, cross-compile it for every target
#                                 (CGO_ENABLED=0, its app.Version set to the tag's), and stage into release-out/ for each target the
#                                 program alone (<product>-<os>-<arch>.tar.gz, .zip on Windows) and the
#                                 sealed Ext package (<product>-package-<os>-<arch>.zip, packed by the ext
#                                 this commit builds), plus index.json, the package source that pins every
#                                 package archive by digest
#   product.sh prepare <product>  the publish job: check what dist/ holds and write checksums.txt
#   product.sh release <product>  the GitHub release, with how to install it
#
# The product's Go module is never tagged: the tag is the version of the program and its package
# (docs/adr-products-as-programs.md, "ext installs the products").
. "$(dirname "$0")/../ci/jobs/lib.sh"
set -euo pipefail

step=${1:?usage: product.sh build|prepare|release <product>}
product=${2:?usage: product.sh build|prepare|release <product>}
case "$product" in ctx|ctn|cto) ;; *) echo "product.sh: unknown product $product" >&2; exit 2 ;; esac
targets="darwin/amd64 darwin/arm64 linux/amd64 linux/arm64 windows/amd64 windows/arm64"

if [[ "${GITHUB_REF_TYPE:-}" == tag ]]; then
  version="${GITHUB_REF_NAME#"$product"-v}"
else
  version="${INPUT_VERSION_DISPATCH:-0.0.0}"
fi
[[ $version =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]] || { echo "product.sh: version $version is not X.Y.Z" >&2; exit 1; }

case "$step" in
build)
  # Test the product against the engine and ledger built from this commit.
  ci_ext_libraries
  (cd "src/$product" && go test ./...)
  # The ext that packs is built from this commit; EXT_CLI names another (a local run).
  ext=${EXT_CLI:-$(scripts/build-ext-cli.sh "$RUNNER_TEMP/ext-cli")}
  out="$PWD/release-out"
  work="$RUNNER_TEMP/product-$product"
  rm -rf "$out" "$work"
  mkdir -p "$out" "$work"
  for target in $targets; do
    os=${target%/*} arch=${target#*/}
    exe=$product
    [[ $os != windows ]] || exe=$product.exe
    program="$work/program-$os-$arch"
    mkdir -p "$program"
    (cd "src/$product" && CGO_ENABLED=0 GOOS=$os GOARCH=$arch go build -trimpath -ldflags "-s -w -X github.com/webong/ext/src/$product/internal/app.Version=$version" -o "$program/$exe" .)
    if [[ $os == windows ]]; then
      (cd "$program" && zip -q "$out/$product-$os-$arch.zip" "$exe")
    else
      tar -C "$program" -czf "$out/$product-$os-$arch.tar.gz" "$exe"
    fi
    # The package is sealed from an isolated copy: the program and the template only.
    package="$work/package-$os-$arch"
    mkdir -p "$package"
    cp "$program/$exe" "$package/$exe"
    cp "src/$product/package.json" "$package/ext.json"
    "$ext" package pack "$package" --output "$out/$product-package-$os-$arch.zip" --os "$os" --arch "$arch" --version "$version" >/dev/null
  done
  "$ext" package index "$out/index.json" "$out"/"$product"-package-*.zip >/dev/null
  echo "VERSION=$version" >>"$GITHUB_ENV"
  ls -l "$out"
  ;;
prepare)
  # Every target's program and package, and the index, came from the build cell.
  for target in $targets; do
    os=${target%/*} arch=${target#*/}
    if [[ $os == windows ]]; then program="dist/$product-$os-$arch.zip"; else program="dist/$product-$os-$arch.tar.gz"; fi
    [[ -f $program ]] || { echo "product.sh: $program is missing" >&2; exit 1; }
    [[ -f "dist/$product-package-$os-$arch.zip" ]] || { echo "product.sh: dist/$product-package-$os-$arch.zip is missing" >&2; exit 1; }
  done
  [[ -f dist/index.json ]] || { echo "product.sh: dist/index.json is missing" >&2; exit 1; }
  (cd dist && sha256sum "$product"-* index.json >checksums.txt)
  ;;
release)
  tag="$product-v$version"
  notes="$RUNNER_TEMP/notes.md"
  cat >"$notes" <<EOF
$product $version, a program built on Ext. It is installed as an Ext package, and trusting the
package places \`$product\` beside \`ext\`:

\`\`\`sh
ext source add $product https://github.com/$GITHUB_REPOSITORY/releases/download/$tag/index.json
ext package install --source $product
ext package trust ext/$product
\`\`\`

Or take the program alone (\`$product-<os>-<arch>.tar.gz\`, \`.zip\` on Windows) and put it on \`PATH\`;
it runs, but ext does not manage it. \`checksums.txt\` lists the digest of every file.
EOF
  gh release create "$tag" dist/* --verify-tag --title "$tag" --notes-file "$notes" --latest=false
  ;;
*)
  echo "product.sh: unknown step $step" >&2
  exit 2
  ;;
esac
