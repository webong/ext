#!/usr/bin/env bash
# The Go bindings of the C libraries, required to run against the real lib/pledge and lib/ledger:
# the plugin sessions and registry, the command scope, the supervisor, the native ledger, and the
# same ledger through a linked cgo driver. Each named test must pass, not skip
# (scripts/check-go-test-results.py), so a missing library fails instead of skipping quietly.
#
# Environment:
#   EXT_PLEDGE_BUILD_DIR  an existing Release build of lib/pledge with its shared library
#                         (EXT_BUILD_SHARED=ON), as CI's shared lib build provides
#   EXT_LEDGER_BUILD_DIR  an existing Release build of lib/ledger with its shared library
#   EXT_GO_NATIVE_BUILD_DIR  where to build either one that is not given (default: a temporary directory)
#
# Usage: scripts/ext-go-native.sh
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo"
build_dir="${EXT_GO_NATIVE_BUILD_DIR:-}"
if [[ -z "$build_dir" ]]; then
  build_dir=$(mktemp -d "${TMPDIR:-/tmp}/ext-go-native.XXXXXX")
  trap 'rm -rf "$build_dir"' EXIT
fi
mkdir -p "$build_dir"
build_dir=$(cd "$build_dir" && pwd -P)
# Native Go/C programs on Windows need Windows paths, not MSYS /tmp paths.
if command -v cygpath >/dev/null 2>&1; then
  build_dir=$(cygpath -m "$build_dir")
  repo=$(cygpath -m "$repo")
fi

plugin="${EXT_PLEDGE_BUILD_DIR:-}"
if [[ -z "$plugin" ]]; then
  plugin="$build_dir/plugin"
  cmake -S lib/pledge -B "$plugin" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
  cmake --build "$plugin" --target ext_pledge_host_shared --config Release -j 4
fi
ledger="${EXT_LEDGER_BUILD_DIR:-}"
if [[ -z "$ledger" ]]; then
  ledger="$build_dir/ledger"
  cmake -S lib/ledger -B "$ledger" -DCMAKE_BUILD_TYPE=Release -DEXT_LEDGER_SHARED=ON
  cmake --build "$ledger" --config Release -j 4
fi
library_path=""
for candidate in libext_pledge_host.dylib libext_pledge_host.so libext_pledge_host.dll ext_pledge_host.dll Release/ext_pledge_host.dll; do
  if [[ -f "$plugin/$candidate" ]]; then library_path="$plugin/$candidate"; break; fi
done
[[ -n "$library_path" ]] || { echo "Required C engine library missing in $plugin" >&2; exit 1; }
ledger_path=""
for candidate in libext_ledger.dylib libext_ledger.so libext_ledger.dll ext_ledger.dll Release/ext_ledger.dll; do
  if [[ -f "$ledger/$candidate" ]]; then ledger_path="$ledger/$candidate"; break; fi
done
[[ -n "$ledger_path" ]] || { echo "Required C ledger library missing in $ledger" >&2; exit 1; }
export EXT_PLEDGE_LIBRARY="$library_path" EXT_LEDGER_LIBRARY="$ledger_path"

# The plugin binding: one Go API (cengine/pledge) held to the same checks (pledgetest) through
# each driver of the engine's interface, purego here and the linked C library below.
go test ./pkg/ext-go/cengine/pledge -count=1 -json | python3 scripts/check-go-test-results.py TestPuregoDriver/Engine/SessionErrorCauses TestPuregoDriver/Engine/ProcessObserverEvents TestPuregoDriver/RegistryReleasesClosedTargets TestPuregoDriver/SessionPreservesCallerContextAndTransportError
go test ./pkg/ext-go/cgoengine/pledge -run '^TestSharedLibrarySessionServesReverseCallsAndProgress$' -count=1 -json | python3 scripts/check-go-test-results.py TestSharedLibrarySessionServesReverseCallsAndProgress
go test ./pkg/ext-go/cengine/pledge/host -count=1 -json | python3 scripts/check-go-test-results.py TestRegistryCases
EXT_PLEDGE_BUILD="$(dirname "$library_path")" go test ./pkg/ext-go/cengine/library -run "^TestCommandScopeDescription$" -count=1 -json | python3 scripts/check-go-test-results.py TestCommandScopeDescription
process_cases=(TestCommandNodes/binary-stdio TestCommandNodes/exit TestCommandNodes/cancellation TestCommandNodes/closed TestCommandNodes/start-failure TestCommandNodes/writer-error)
if [[ "$(go env GOOS)" != windows ]]; then process_cases+=(TestCommandNodes/extra-file); fi
go test ./pkg/ext-go/cengine/pledge/processgraph -count=1 -json | \
  python3 scripts/check-go-test-results.py "${process_cases[@]}" TestCommandPipe

go test ./pkg/ext-go/cengine/pledge/host/commandscope -count=1 -json | python3 scripts/check-go-test-results.py TestNativeCommandScope
EXT_PLEDGE_BUILD="$(dirname "$library_path")" go test ./pkg/ext-go/cengine/library -run '^TestDescribedPackageWriter$' -count=1 -timeout=2m

# The ledger binding: the supervisor, the native ledger, and the same ledger through a linked C
# driver. No fallback allowed.
go test ./pkg/ext-go/cengine/ledger/supervisor -run '^TestNativeSupervisor$' -count=1 -json | python3 scripts/check-go-test-results.py TestNativeSupervisor
go test ./pkg/ext-go/cengine/ledger -run '^(TestNativeTransactionFingerprints|TestNativeAttributeValidation|TestNativeShellSearchPath|TestNativeRecorderAndAdapterContexts|TestNativeProcessAndCancellation|TestNativeClose|TestNativeStoreConformance)$' -count=1 -json | python3 scripts/check-go-test-results.py TestNativeTransactionFingerprints TestNativeAttributeValidation TestNativeShellSearchPath TestNativeRecorderAndAdapterContexts TestNativeProcessAndCancellation TestNativeClose TestNativeStoreConformance TestNativeStoreConformance/memory TestNativeStoreConformance/file
ledger_link="$ledger_path"
ledger_run_path="$PATH"
case "$(go env GOOS)" in
  darwin|linux) ledger_link="$ledger_link -Wl,-rpath,$(dirname "$ledger_path")" ;;
  # Windows has no rpath: the linked test binary finds ext_ledger.dll through PATH.
  windows) ledger_run_path="$(dirname "$ledger_path"):$PATH"
    if command -v cygpath >/dev/null 2>&1; then ledger_run_path="$(cygpath -u "$(dirname "$ledger_path")"):$PATH"; fi ;;
esac
PATH="$ledger_run_path" CGO_ENABLED=1 CGO_CFLAGS="-I$repo/lib/ledger/include" CGO_LDFLAGS="$ledger_link" go test -tags ext_ledger_cgo ./pkg/ext-go/cgoengine/ledger -run '^(TestLinkedLedgerConformance|TestDefaultChoosesTheLinkedLedger)$' -count=1 -json | python3 scripts/check-go-test-results.py TestLinkedLedgerConformance TestDefaultChoosesTheLinkedLedger
pledge_link="$library_path"
pledge_run_path="$PATH"
case "$(go env GOOS)" in
  darwin|linux) pledge_link="$pledge_link -Wl,-rpath,$(dirname "$library_path")" ;;
  windows) pledge_run_path="$(dirname "$library_path"):$PATH"
    if command -v cygpath >/dev/null 2>&1; then pledge_run_path="$(cygpath -u "$(dirname "$library_path")"):$PATH"; fi ;;
esac
# RunPackage runs POSIX shell scripts, so it skips on Windows.
linked_cases=(TestLinkedDriver/Engine/SessionErrorCauses TestLinkedDriver/Engine/ProcessObserverEvents TestLinkedDriver/RegistryReleasesClosedTargets TestLinkedDriver/PackageWriter TestDefaultChoosesTheLinkedDriver)
if [[ "$(go env GOOS)" != windows ]]; then linked_cases+=(TestLinkedDriver/RunPackage); fi
PATH="$pledge_run_path" CGO_ENABLED=1 CGO_CFLAGS="-I$repo/lib/pledge/include" CGO_LDFLAGS="$pledge_link" go test -tags ext_pledge_cgo ./pkg/ext-go/cgoengine/pledge/linked -run '^(TestLinkedDriver|TestDefaultChoosesTheLinkedDriver)$' -count=1 -json | python3 scripts/check-go-test-results.py "${linked_cases[@]}"
echo "ext-go native binding tests passed"
