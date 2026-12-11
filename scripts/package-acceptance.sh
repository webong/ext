#!/usr/bin/env bash
# Build in the workspace; execute staged CLI/guests outside it with GOWORK=off.
# This checks runtime independence, not published Go-module availability.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo"
python3 scripts/test_check_go_test_results.py
if [[ -n "${EXT_ACCEPTANCE_BUILD_DIR:-}" ]]; then
  build_dir="$EXT_ACCEPTANCE_BUILD_DIR"
  mkdir -p "$build_dir"
else
  build_dir=$(mktemp -d "${TMPDIR:-/tmp}/ext-package-acceptance.XXXXXX")
  trap 'rm -rf "$build_dir"' EXIT
fi
build_dir=$(cd "$build_dir" && pwd -P)
# Native Go/C programs on Windows need Windows paths, not MSYS /tmp paths.
if command -v cygpath >/dev/null 2>&1; then
  build_dir=$(cygpath -m "$build_dir")
  repo=$(cygpath -m "$repo")
fi
cmake -S lib/plugin -B "$build_dir/plugin" -DCMAKE_BUILD_TYPE=Release -DEXT_BUILD_SHARED=ON
cmake --build "$build_dir/plugin" --target ext_plugin_host_shared ext_store_resolve_test ext_fixtures_test ext_interface_test ext_registry_test ext_fs_write_test --config Release -j 4
library_path=""
for candidate in libext_plugin_host.dylib libext_plugin_host.so libext_plugin_host.dll ext_plugin_host.dll Release/ext_plugin_host.dll; do
  if [[ -f "$build_dir/plugin/$candidate" ]]; then library_path="$build_dir/plugin/$candidate"; break; fi
done
[[ -n "$library_path" ]] || { echo "Required C engine library missing" >&2; exit 1; }
export EXT_ACCEPTANCE_LIBRARY="$library_path"
export EXT_PLUGIN_LIBRARY="$library_path"
ledger_sqlite="${EXT_ACCEPTANCE_SQLITE:-OFF}"
cmake -S lib/ledger -B "$build_dir/ledger" -DCMAKE_BUILD_TYPE=Release -DEXT_LEDGER_SHARED=ON -DEXT_LEDGER_TESTS=ON -DEXT_LEDGER_SQLITE="$ledger_sqlite"
cmake --build "$build_dir/ledger" --config Release -j 4
ctest --test-dir "$build_dir/ledger" -C Release --output-on-failure
ledger_path=""
for candidate in libext_ledger.dylib libext_ledger.so libext_ledger.dll ext_ledger.dll Release/ext_ledger.dll; do
  if [[ -f "$build_dir/ledger/$candidate" ]]; then ledger_path="$build_dir/ledger/$candidate"; break; fi
done
[[ -n "$ledger_path" ]] || { echo "Required C ledger library missing" >&2; exit 1; }
export EXT_LEDGER_LIBRARY="$ledger_path"
cmake -S lib/agenda -B "$build_dir/agenda" -DCMAKE_BUILD_TYPE=Release -DEXT_AGENDA_SHARED=ON
cmake --build "$build_dir/agenda" --config Release -j 4
ctest --test-dir "$build_dir/agenda" -C Release --output-on-failure
agenda_path=""
for candidate in libext_agenda.dylib libext_agenda.so libext_agenda.dll ext_agenda.dll Release/ext_agenda.dll; do
  if [[ -f "$build_dir/agenda/$candidate" ]]; then agenda_path="$build_dir/agenda/$candidate"; break; fi
done
[[ -n "$agenda_path" ]] || { echo "Required C Agenda library missing" >&2; exit 1; }
ledger_backends=(file)
if [[ "$ledger_sqlite" == ON ]]; then ledger_backends+=(sqlite); fi
recovery_cases=()
graph_migration_cases=()
cli_migration_cases=()
for backend in "${ledger_backends[@]}"; do
  recovery_cases+=("TestAgendaPluginRecovery/$backend" "TestAgendaWASIRecovery/$backend")
  graph_migration_cases+=(
    "TestExtGraphPackageNamespaceMigration/$backend/fresh"
    "TestExtGraphPackageNamespaceMigration/$backend/resume-copy"
    "TestExtGraphPackageNamespaceMigration/$backend/resume-references"
  )
  cli_migration_cases+=("TestPackageGraphMigrationNative/$backend")
done
EXT_AGENDA_LIBRARY="$agenda_path" go test ./tests/crosslang -run '^(TestAgendaPluginRecovery|TestAgendaWASIRecovery)$' -count=1 -json | python3 scripts/check-go-test-results.py "${recovery_cases[@]}"

# Build with the workspace, then run the example as an application with only
# its two executables and the supplied native libraries.
agenda_example="$build_dir/agenda-example"
mkdir -p "$agenda_example"
example_suffix=""
if [[ "$(go env GOOS)" == windows ]]; then example_suffix=.exe; fi
CGO_ENABLED=0 go build -o "$agenda_example/host$example_suffix" ./examples/agenda/go/embedded-host
CGO_ENABLED=0 go build -o "$agenda_example/guest$example_suffix" ./examples/agenda/go/guest
(
  cd "$agenda_example"
  for backend in "${ledger_backends[@]}"; do
    PATH="" GOWORK=off EXT_AGENDA_LIBRARY="$agenda_path" "./host$example_suffix" -guest "./guest$example_suffix" -backend "$backend"
  done
)
# Exercise explicit approval and interrupted effects through the same public
# libraries. Native installer recipes remain opt-in and adapter-owned.
approved_example="$build_dir/approved-action-example"
mkdir -p "$approved_example"
CGO_ENABLED=0 go build -o "$approved_example/host$example_suffix" ./examples/agenda/go/approved-action
CGO_ENABLED=0 go build -o "$approved_example/guest$example_suffix" ./examples/agenda/go/artifact-guest
EXT_APPROVED_HOST="$approved_example/host$example_suffix" EXT_APPROVED_GUEST="$approved_example/guest$example_suffix" EXT_AGENDA_LIBRARY="$agenda_path" \
  go test ./examples/agenda/go/approved-action -run '^(TestApprovedArtifact|TestSnapshotInputs)$' -count=1 -timeout=5m -json | \
  python3 scripts/check-go-test-results.py TestApprovedArtifact TestSnapshotInputs

# Command guests use C-owned graphs with separate protocol and standard streams.
command_cli="$build_dir/command-ext$example_suffix"
CGO_ENABLED=0 go build -o "$command_cli" ./cmd/ext
command_cases=(TestCommandGraphCLI/binary-pipeline TestCommandGraphCLI/nested TestCommandGraphCLI/authentication TestCommandGraphCLI/exit-code TestCommandGraphCLI/deadline TestCommandGraphCLI/revoked-provider)
if [[ "$(go env GOOS)" != windows ]]; then
  command_cases+=(TestCommandGraphCLI/closed-pipeline TestCommandGraphCLI/cancellation TestCommandGraphCLI/inherited-fd)
fi
EXT_COMMAND_TEST_CLI="$command_cli" go test ./cmd/ext/internal/pkgcmd -run '^TestCommandGraphCLI$' -count=1 -timeout=3m -json | \
  python3 scripts/check-go-test-results.py "${command_cases[@]}"

# CTO keeps admission policy, while C owns admitted runners and the exec wrapper.
cto_guest="$build_dir/cto-process-guest$example_suffix"
CGO_ENABLED=0 go build -o "$cto_guest" ./src/cto/plugin
cto_cases=(TestAdmissionCLI/ok-child TestAdmissionCLI/process-child TestAdmissionCLI/slow-child TestAdmissionCLI/fail TestAdmissionCLI/silent)
if [[ "$(go env GOOS)" != windows ]]; then cto_cases+=(TestAdmissionCLI/cancellation TestAdmissionCLI/wrapper-fd); fi
EXT_CTO_TEST_CLI="$command_cli" EXT_CTO_TEST_GUEST="$cto_guest" go test ./src/cto/internal/admission -run '^TestAdmissionCLI$' -count=1 -timeout=3m -json | \
  python3 scripts/check-go-test-results.py "${cto_cases[@]}"

# Ordinary adapter commands and bridge workers use the native graph too.
# These fixtures use POSIX shells and the bridge's existing POSIX liveness pipe.
if [[ "$(go env GOOS)" != windows ]]; then
  ctx_package="$build_dir/process-ctx"
  mkdir -p "$ctx_package" "$build_dir/ext-lib"
  cp "$library_path" "$build_dir/ext-lib/"
  CGO_ENABLED=0 go build -o "$ctx_package/guest" ./src/ctx/plugin
  go run ./cmd/ext/tools/package-product ctx acceptance "$(go env GOOS)" "$(go env GOARCH)" "$ctx_package/guest"
  EXT_COMMAND_TEST_CLI="$command_cli" EXT_CTX_TEST_PACKAGE="$ctx_package" \
    go test ./src/ctx/internal/app -run '^(TestAdapterExecutionCLI|TestCTXCommandExecutionCLI)$' -count=1 -timeout=3m -json | \
    python3 scripts/check-go-test-results.py TestAdapterExecutionCLI/binary TestAdapterExecutionCLI/nested TestAdapterExecutionCLI/exit TestAdapterExecutionCLI/cancellation TestAdapterExecutionCLI/diagnostic TestAdapterExecutionCLI/revoked-provider TestCTXCommandExecutionCLI/binary TestCTXCommandExecutionCLI/shell-exit TestCTXCommandExecutionCLI/cancellation TestCTXCommandExecutionCLI/terminal
  go build -o "$build_dir/process-hashicorp" ./pkg/ext-go/hashicorp/testdata/hashicorp-guest
  go build -o "$build_dir/process-jsonline" ./tests/crosslang/testdata/go-guest
  EXT_BRIDGE_REQUIRED=1 EXT_BRIDGE_EXECUTABLE="$command_cli" EXT_BRIDGE_GUEST="$build_dir/process-hashicorp" EXT_BRIDGE_JSONLINE_GUEST="$build_dir/process-jsonline" \
    go test ./cmd/ext/internal/bridgecmd -count=1 -timeout=3m -json | \
    python3 scripts/check-go-test-results.py TestBridgeConformance TestBridgeDenialAndPin TestReverseHashicorpFrontend TestAbruptBridgeDeathCleansGuest/grpc TestAbruptBridgeDeathCleansGuest/netrpc TestNormalAndStartupFailureCleanup/disconnect TestNormalAndStartupFailureCleanup/handshake-mismatch
fi

# Resource fixtures use no platform APIs; selection still follows supported targets.
case "$(go env GOOS)" in
  darwin|windows)
    go test ./src/ctx/internal/app -run '^TestResourceProcessGraph$' -count=1 -json | python3 scripts/check-go-test-results.py TestResourceProcessGraph
    ;;
esac

# Inventory publication executes the C profile, including coverage-preserving scans.
EXT_LEDGER_LIBRARY="$ledger_path" go test ./src/ctx/inventory -run '^(TestPublicationFixturesOnTheLedger|TestGraphShape|TestRunFailures)$' -count=1 -json | \
  python3 scripts/check-go-test-results.py TestPublicationFixturesOnTheLedger TestGraphShape TestRunFailures

# CTX adapter action contract and durable approval/recovery over the native ledger.
EXT_AGENDA_LIBRARY="$agenda_path" EXT_LEDGER_LIBRARY="$ledger_path" \
  go test ./src/ctx/action ./src/ctx/system/service/action -run '^(TestApprovedAction.*|TestNativeProposalDigestCompatibility|TestFixtures|TestAmbiguousJSON)$' -count=1 -json | \
  python3 scripts/check-go-test-results.py TestApprovedActionWorkflow TestApprovedActionRefusesChangedEvidence TestApprovedActionProcessRecovery TestNativeProposalDigestCompatibility TestFixtures TestAmbiguousJSON

if [[ -n "${EXT_ACCEPTANCE_ENV_FILE:-}" ]]; then
  printf 'EXT_PLUGIN_LIBRARY=%s\nEXT_ACCEPTANCE_LIBRARY=%s\nEXT_LEDGER_LIBRARY=%s\n' "$library_path" "$library_path" "$ledger_path" >> "$EXT_ACCEPTANCE_ENV_FILE"
fi

EXT_PLUGIN_LIBRARY="$library_path" go test ./cmd/ext/internal/nativeplugin -run '^TestGraphPublicationOwnership$' -count=1 -json | python3 scripts/check-go-test-results.py TestGraphPublicationOwnership
# The Go bindings' own native tests (plugin sessions, registry, command scope, supervisor, native and
# linked ledger) are scripts/ext-go-native.sh, which core/go/native runs on each OS.
go test ./src/ctx/internal/graphapi -count=1 -json | python3 scripts/check-go-test-results.py TestCurrentStoreDoesNotReadOldSQLite
EXT_PLUGIN_LIBRARY="$library_path" go test ./src/ctx/internal/app -run '^(TestCTXRecordsSystemContextAndGraphCommandReadsIt|TestGraphProcessCLIValidation)$' -count=1 -json | python3 scripts/check-go-test-results.py TestCTXRecordsSystemContextAndGraphCommandReadsIt TestGraphProcessCLIValidation
EXT_PLUGIN_LIBRARY="$library_path" EXT_LEDGER_LIBRARY="$ledger_path" go test ./tests/crosslang -run '^TestExtGraph(AcrossLibraries|Reconciliation|LiveProcess|ProcessIdentity|PackageNamespaceMigration.*)$' -count=1 -json | python3 scripts/check-go-test-results.py \
  TestExtGraphAcrossLibraries TestExtGraphReconciliation TestExtGraphReconciliation/memory TestExtGraphReconciliation/file TestExtGraphLiveProcess TestExtGraphProcessIdentity \
  "${graph_migration_cases[@]}" \
  TestExtGraphPackageNamespaceMigrationConflict TestExtGraphPackageNamespaceMigrationConcurrent TestExtGraphPackageNamespaceMigrationReferenceOnly
go test ./cmd/ext/internal/pkgcmd -run '^TestPackageGraphMigration' -count=1 -json | python3 scripts/check-go-test-results.py \
  TestPackageGraphMigrationArguments TestPackageGraphMigrationNeedsExistingPath "${cli_migration_cases[@]}"
EXT_PLUGIN_LIBRARY="$library_path" go test ./tests/crosslang -run '^TestReviewedPackageSnapshot$' -count=1 -json | python3 scripts/check-go-test-results.py TestReviewedPackageSnapshot
resolve_test=""
for candidate in ext_store_resolve_test ext_store_resolve_test.exe Release/ext_store_resolve_test.exe; do
  if [[ -f "$build_dir/plugin/$candidate" ]]; then resolve_test="$build_dir/plugin/$candidate"; break; fi
done
[[ -n "$resolve_test" ]] || { echo "Required C entrypoint test missing" >&2; exit 1; }
mkdir "$build_dir/resolve"
"$resolve_test" "$build_dir/resolve"
fixtures_test="$(dirname "$resolve_test")/ext_fixtures_test"
[[ -f "$fixtures_test" ]] || fixtures_test="$fixtures_test.exe"
"$fixtures_test" "$repo/lib/plugin/testdata/v1"
interface_test="$(dirname "$resolve_test")/ext_interface_test"
[[ -f "$interface_test" ]] || interface_test="$interface_test.exe"
"$interface_test" "$build_dir/interface"
registry_test="$(dirname "$resolve_test")/ext_registry_test"
[[ -f "$registry_test" ]] || registry_test="$registry_test.exe"
"$registry_test" "$repo/lib/plugin/testdata/v1/registry-cases.json"
go test ./pkg/ext-go/engine/plugin/host/store -run '^TestResolveEntrypoint' -count=1
resource_cases=()
if [[ "$(go env GOOS)" != windows ]]; then
  resource_cases=(TestAdapterAcrossProducts/nested-adapter-snapshots TestResourceDiscovery/cancel-list TestResourceDiscovery/cancel-call TestResourceDependencyGraph/cancel-chain)
fi
go test ./cmd/ext -run '^(TestEndToEnd|TestAdapterAcrossProducts|TestAdapterRegistryRelease|TestLegacyAdapterPlan|TestAdapterDependencyPlan|TestProviderThroughCLibrary|TestPackagePlan|TestBundleLifecycle|TestResourceDiscovery|TestResourceDependencyGraph)$' -count=1 -json -timeout=5m | python3 scripts/check-go-test-results.py \
  TestEndToEnd TestAdapterAcrossProducts TestAdapterRegistryRelease TestLegacyAdapterPlan TestAdapterDependencyPlan TestProviderThroughCLibrary \
  TestPackagePlan TestBundleLifecycle TestResourceDiscovery TestResourceDependencyGraph TestResourceDependencyGraph/startup-failure ${resource_cases[@]+"${resource_cases[@]}"}
case "$(go env GOOS)" in
  darwin|linux)
    go test ./pkg/ext-go/cengine/plugin/peer -count=1 -timeout=1m -json | python3 scripts/check-go-test-results.py \
      TestPeerPublishConnectAndDetach TestPeerHandshakeAndExpiredLease TestPeerNativeLifecycle TestPeerNativeWireAdmission TestPeerNativeLedgerForwarding TestPeerPublicationCollisionPreservesOwner
    go test ./examples/plugins/go/plugin-peer -count=1 -timeout=1m -json | python3 scripts/check-go-test-results.py TestEmbeddedPeer
    go test ./cmd/ext -run '^TestSameMachinePeers$' -count=1 -json -timeout=2m | python3 scripts/check-go-test-results.py TestSameMachinePeers
    ;;
esac
go test ./cmd/ext/internal/resourcecmd -count=1 -json | python3 scripts/check-go-test-results.py \
  TestCanceledRequestDoesNotOpenStore TestDependencyGrants
native_graph_cases=()
if [[ "$(go env GOOS)" != windows ]]; then native_graph_cases=(TestCGraphCloseDuringStartup); fi
EXT_PLUGIN_LIBRARY="$library_path" go test ./cmd/ext/internal/nativeplugin -count=1 -json | python3 scripts/check-go-test-results.py TestGraphSnapshotCopyFailureCleansPrivateStore ${native_graph_cases[@]+"${native_graph_cases[@]}"}
EXT_PLUGIN_LIBRARY="$library_path" go test ./cmd/ext/internal/pkgcmd -run '^(TestDiscoveredCommandsRunFromPrivateSnapshots|TestCommandSnapshotSurvivesSourceRemoval)$' -count=1 -json | python3 scripts/check-go-test-results.py TestDiscoveredCommandsRunFromPrivateSnapshots TestDiscoveredCommandsRunFromPrivateSnapshots/stdio TestDiscoveredCommandsRunFromPrivateSnapshots/socket TestCommandSnapshotSurvivesSourceRemoval
go test ./cmd/ext/internal/pkgcmd -run '^(TestManageProviderLifecycle|TestMigration.*)$' -count=1 -v -timeout=5m

go test ./cmd/ext/internal/sourcecmd -count=1 -v -timeout=2m

go test ./cmd/ext/internal/bundlecmd -count=1 -json -timeout=2m | python3 scripts/check-go-test-results.py \
  TestInterruptedPublicationReconcilesEveryPackage TestNativeUpgradeRecovery \
  TestNativeUpgradeProcessLoss TestNativeBundleInstallAndReplay TestNativeBundlePlanDoesNotFetch

go test ./src/ctx/internal/adapterenv -count=1 -json | python3 scripts/check-go-test-results.py TestDeclaredDependenciesReplaceInheritedHints TestHostDispatcherReplacesInheritedHints
if [[ "$(go env GOOS)" != windows ]]; then
  go test ./src/ctx/system/service/credential/client -count=1 -json | python3 scripts/check-go-test-results.py TestGetDeclaredUsesHostProtocol TestGetDeclaredUsesProductPrefix
fi
# Browser fixtures execute POSIX shell guests; require every selected case there.
if [[ "$(go env GOOS)" != windows ]]; then
  EXT_PLUGIN_LIBRARY="$library_path" go test ./src/ctx/internal/app/browserhost -count=1 -json | python3 scripts/check-go-test-results.py \
    TestBrowserInvocationSnapshotAndReadmission TestBrowserSnapshotCancellationCleanup TestBrowserInvocationUsesDeclaredDependencies TestBrowserSnapshotRejectsUnexpectedFile \
    TestQuerySourceOrderFallbackAndTrust TestQueryCancellationAndMalformedSources \
    TestNormalizeDispatchAndPortableRoundTrip TestNormalizeRejectsInvalidOptionsResponsesAndTimeout
fi

# Shared writer coordination, including product-owned catalog setup helpers.
go test ./pkg/ext-go/core/dirlock ./cmd/ext/internal/packagelock -count=1
go test ./src/ctn/internal/app -run '^(TestProviderMutationsCoordinateWithPackageWriter|TestProviderSessionsCoordinateWithPackageWriter|TestInferenceProviderRequiresTrustedPackage|TestPerceptionProviderPackageTrustAndCall|TestModelRunThroughTrustedProviderPackage)$' -count=1 -json | python3 scripts/check-go-test-results.py \
  TestProviderMutationsCoordinateWithPackageWriter TestProviderSessionsCoordinateWithPackageWriter TestPerceptionProviderPackageTrustAndCall/cancel-owned-session TestInferenceProviderRequiresTrustedPackage TestPerceptionProviderPackageTrustAndCall TestModelRunThroughTrustedProviderPackage
EXT_PLUGIN_LIBRARY="$library_path" go test ./src/ctx/internal/app -run '^(TestCatalogWritersRespectPackageLock|TestCatalogAddInstallsPackageDependency)$' -count=1 -json | python3 scripts/check-go-test-results.py TestCatalogWritersRespectPackageLock TestCatalogAddInstallsPackageDependency

go test ./pkg/ext-go/engine/plugin/host/adapter -run '^(TestProjectDependencies|TestDeclaredShareDependencies|TestPackageShareDependenciesTarget)$' -count=1 -json | python3 scripts/check-go-test-results.py TestProjectDependencies TestDeclaredShareDependencies TestPackageShareDependenciesTarget
go test ./src/ctx/internal/arch -run '^TestEveryAdapterSourceLoadsOnEveryPlatform$' -count=1 -json | python3 scripts/check-go-test-results.py TestEveryAdapterSourceLoadsOnEveryPlatform

fs_test="$(dirname "$resolve_test")/ext_fs_write_test"
[[ -f "$fs_test" ]] || fs_test="$fs_test.exe"
"$fs_test" "$build_dir/writer-fs"

go test ./pkg/ext-go/engine/ledger/observation -run "^TestRecorderWireRecords$" -count=1 -json | python3 scripts/check-go-test-results.py TestRecorderWireRecords
