package app

import (
	"encoding/json"
	sealer "github.com/webong/ext/pkg/ext-go/cengine/pledge/packages"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge/home"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge/host/store"
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/src/ctn/internal/sandboxadmission"
)

// installCTO builds the CTO program, seals it as the package ext/cto the way a release does,
// installs it into the shared store and, when approve is set, approves it for ext.sandbox.admission/v1.
func installCTO(t *testing.T, approve bool) {
	t.Helper()
	path := os.Getenv("EXT_PLEDGE_LIBRARY")
	if path == "" || runtime.GOOS == "windows" {
		t.Skip("requires the canonical C engine and a POSIX host")
	}
	if _, err := exec.LookPath("go"); err != nil {
		t.Skip("requires the go tool to build CTO")
	}
	source := t.TempDir()
	executable := filepath.Join(source, "cto")
	build := exec.Command("go", "build", "-o", executable, "github.com/webong/ext/src/cto")
	if output, err := build.CombinedOutput(); err != nil {
		t.Skipf("CTO cannot be built here (the module is outside the workspace): %v\n%s", err, output)
	}
	contracts := []pledge.Contract{
		{ContractRef: pledge.ContractRef{Name: "ext.command", Version: "v1"}, Operations: []pledge.Operation{{Name: "run", Progress: true}}},
		{ContractRef: pledge.ContractRef{Name: sandboxadmission.ContractName, Version: sandboxadmission.ContractVersion}, Operations: []pledge.Operation{{Name: sandboxadmission.OperationRun}}},
	}
	manifest, err := sealer.ExecutableManifest("ext/cto", "dev", contracts, executable)
	if err != nil {
		t.Fatal(err)
	}
	manifest.Descriptor.Identity.Revision = "command-v1"
	manifest.Metadata = map[string]json.RawMessage{"ext.command/v1": json.RawMessage(`{"commands":[{"name":"cto","transport":"socket"}]}`)}
	if err := store.WriteManifest(source, manifest); err != nil {
		t.Fatal(err)
	}
	lib, _, err := engineLibrary()
	if err != nil {
		t.Fatal(err)
	}
	root := home.Packages()
	packages, err := lib.Open("store", map[string]any{"root": root}, nil)
	if err != nil {
		t.Fatal(err)
	}
	defer packages.Close()
	if err := packages.Call("install", map[string]any{"source": source}, nil); err != nil {
		t.Fatal(err)
	}
	if !approve {
		return
	}
	var digest string
	if err := lib.Library().Call("store_digest", map[string]any{"root": root, "id": "ext/cto"}, &digest); err != nil {
		t.Fatal(err)
	}
	err = lib.Library().Call("trust_record", map[string]any{
		"path": filepath.Join(root, ".package-trust.json"), "scope": sandboxadmission.ContractName + "/" + sandboxadmission.ContractVersion, "id": "ext/cto", "digest": digest,
	}, nil)
	if err != nil {
		t.Fatal(err)
	}
}

// With no host around ctn, the engine's graph starts the installed CTO package, CTO reads the
// runner's evidence and admits it, and the runner executes: the same verdict as through ext.
func TestVerifyWithNoHostReachesCTOThroughTheGraph(t *testing.T) {
	_, install := evaluatorStore(t)
	log := install("wasm", "wasm", hostOnly, "echo ran-under-cto", true)
	installCTO(t, true)
	code, stdout, stderr := verifyWith(t, nil, "--timeout", "30s", contentFile(t, "ok.wasm", "payload"))
	if code != exitPass || !strings.Contains(stdout, "boundary=runtime") || !strings.Contains(stdout, "isolation=sandboxed") || !ran(log) {
		t.Fatalf("%d %q %q ran=%v", code, stdout, stderr, ran(log))
	}
}

func TestVerifyWithNoHostRefusesUnapprovedControl(t *testing.T) {
	_, install := evaluatorStore(t)
	log := install("wasm", "wasm", hostOnly, "exit 0", true)
	installCTO(t, false)
	code, stdout, _ := verifyWith(t, nil, contentFile(t, "x.wasm", "x"))
	if code != exitUnverified || !strings.Contains(stdout, "no control service") || !strings.Contains(stdout, "not approved") || ran(log) {
		t.Fatalf("%d %q ran=%v", code, stdout, ran(log))
	}
}

func TestVerifyWithNoHostShowsCTORefusal(t *testing.T) {
	_, install := evaluatorStore(t)
	// Evidence of a process boundary: CTO refuses it and nothing runs.
	log := install("wasm", "wasm", hostOnly, "exit 0", true, strings.Replace(validRunEvidence, `"runtime"`, `"process"`, 1))
	installCTO(t, true)
	code, stdout, _ := verifyWith(t, nil, contentFile(t, "x.wasm", "x"))
	if code != exitUnverified || ran(log) || stdout == "" {
		t.Fatalf("%d %q ran=%v", code, stdout, ran(log))
	}
}
