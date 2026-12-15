#!/usr/bin/env bash
# Opt-in integration against caller-supplied, real adapter sources and local tools.
# Never fetches adapters or modifies native installations.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo"
: "${EXT_ADAPTERS:?Set EXT_ADAPTERS to a directory containing real adapter packages}"
EXT_ADAPTERS=$(cd "$EXT_ADAPTERS" && pwd -P)
export EXT_ADAPTERS
export EXT_INVENTORY_INSTALLERS=${EXT_INVENTORY_INSTALLERS:-"homebrew python"}
read -r -a installers <<< "$EXT_INVENTORY_INSTALLERS"
[[ ${#installers[@]} -ge 2 ]] || { echo 'Require at least two real installers' >&2; exit 1; }
for installer in "${installers[@]}"; do
  [[ -f "$EXT_ADAPTERS/$installer/ext.json" ]] || { echo "Missing adapter: $installer" >&2; exit 1; }
done
if [[ -n "${EXT_INVENTORY_BUILD_DIR:-}" ]]; then
  mkdir -p "$EXT_INVENTORY_BUILD_DIR"
  build=$(cd "$EXT_INVENTORY_BUILD_DIR" && pwd -P)
else
  build=$(mktemp -d "${TMPDIR:-/tmp}/ext-inventory-acceptance.XXXXXX")
  trap 'rm -rf "$build"' EXIT
fi
# Pin no workspace path into an adapter: the supplied packages are sealed and
# installed by the CLI, without building adapter code against this checkout.
cmake -S lib/plugin -B "$build/plugin" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
cmake --build "$build/plugin" --target ext_plugin_host_shared --config Release -j 4
cmake -S lib/ledger -B "$build/ledger" -DCMAKE_BUILD_TYPE=Release -DEXT_LEDGER_SHARED=ON
cmake --build "$build/ledger" --config Release -j 4
find_library() {
  local dir=$1 stem=$2 candidate
  for candidate in "lib${stem}.dylib" "lib${stem}.so" "lib${stem}.dll" "${stem}.dll" "Release/${stem}.dll"; do
    if [[ -f "$dir/$candidate" ]]; then printf '%s\n' "$dir/$candidate"; return; fi
  done
  echo "Missing library $stem in $dir" >&2; return 1
}
EXT_PLUGIN_LIBRARY=$(find_library "$build/plugin" ext_plugin_host)
EXT_LEDGER_LIBRARY=$(find_library "$build/ledger" ext_ledger)
export EXT_PLUGIN_LIBRARY EXT_LEDGER_LIBRARY
suffix=""
[[ $(go env GOOS) != windows ]] || suffix=.exe
export EXT_INVENTORY_CLI="$build/ext$suffix"
export EXT_INVENTORY_CTX="$build/ctx-package"
mkdir -p "$EXT_INVENTORY_CTX"
cp "$(bash scripts/build-ext-cli.sh "$build/cli")" "$EXT_INVENTORY_CLI"
go build -o "$EXT_INVENTORY_CTX/ctx-guest$suffix" ./src/ctx
python3 scripts/package-product.py ctx acceptance "$(go env GOOS)" "$(go env GOARCH)" "$EXT_INVENTORY_CTX/ctx-guest$suffix"
# Do not let missing prerequisites or skipped tests turn acceptance green.
go test ./src/ctx/inventory ./src/ctx/internal/app -run '^(TestInstalledInventoryAcceptance|TestPublicationFixturesOnTheLedger|TestInventoryScanAndView)$' -count=1 -timeout=10m -json |
  python3 scripts/check-go-test-results.py TestInstalledInventoryAcceptance TestPublicationFixturesOnTheLedger TestInventoryScanAndView
