#!/usr/bin/env bash
# Full interoperability proof. Requires the toolchains listed by the C runner.
set -euo pipefail
cd "$(dirname "$0")/.."
build_dir="${EXT_INTEROP_BUILD_DIR:-}"
if [[ -z "$build_dir" ]]; then build_dir="$(mktemp -d "${TMPDIR:-/tmp}/ext-interop.XXXXXX")"; fi
mkdir -p "$build_dir"
build_dir="$(cd "$build_dir" && pwd -P)"
export EXT_CENGINE_BUILD_DIR="${EXT_CENGINE_BUILD_DIR:-$build_dir/lib/plugin}"
if [[ "${EXT_INTEROP_REUSE_CENGINE:-0}" != 1 ]]; then
  EXT_CENGINE_SKIP_BENCH=1 scripts/plugin-cengine.sh
fi
go_tags=(-tags "")
if [[ "${EXT_INTEROP_ENGINE:-go}" == c ]]; then
  go_tags=(-tags ext_cengine)
  if [[ "${EXT_CENGINE_LINKAGE:-static}" == dynamic ]]; then go_tags=(-tags ext_cengine,ext_cengine_shared); fi
  export CGO_LDFLAGS="${CGO_LDFLAGS:-} -L$EXT_CENGINE_BUILD_DIR/release -Wl,-rpath,$EXT_CENGINE_BUILD_DIR/release"
  export CGO_CFLAGS="${CGO_CFLAGS:-} -I$PWD/lib/plugin/include" # cgoengine carries no headers: point it at the engine's
fi
go test "${go_tags[@]}" -race -count=1 -timeout=120s ./pkg/ext-go/engine/plugin/transport/bridge ./pkg/ext-go/hashicorp/interoptest
(cd pkg/ext-go/hashicorp && go test "${go_tags[@]}" -race -count=1 -timeout=120s ./...)
# The HashiCorp half of `ext bridge` (go-plugin gRPC and net/rpc, which the Go command served) is not
# part of the C++ ext; see bin/cmd/README.md. The four-host proof through it is not run here.
echo "Interoperability artifacts: $build_dir"
