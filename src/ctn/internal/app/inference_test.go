package app

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge/host/store"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
	"github.com/webong/ext/src/ctn/contract/inference"
	ginference "github.com/webong/ext/src/ctn/inference"
)

func TestInferenceProviderRequiresTrustedPackage(t *testing.T) {
	source := t.TempDir()
	binary := []byte("test provider executable")
	if err := os.WriteFile(filepath.Join(source, "provider"), binary, 0o700); err != nil {
		t.Fatal(err)
	}
	sum := sha256.Sum256(binary)
	manifest := packagekit.Manifest{
		APIVersion:  packagekit.Version,
		Descriptor:  ginference.Descriptor(ginference.Identity{ID: "review", Revision: "r1", Version: "1"}),
		Artifacts:   []packagekit.Artifact{{Name: "main", Path: "provider", SHA256: hex.EncodeToString(sum[:])}},
		Entrypoints: []packagekit.Entrypoint{{Name: "main", Runtime: "argv", Artifact: "main", Protocols: []string{"ext.intelligence.inference/v1"}}},
	}
	if err := store.WriteManifest(source, manifest); err != nil {
		t.Fatal(err)
	}
	root := filepath.Join(t.TempDir(), "packages")
	t.Setenv("EXT_INT_PACKAGE_ROOT", root)
	t.Setenv("EXT_HOME", t.TempDir())
	var output, diagnostics bytes.Buffer
	if code := inferenceInstallCommand([]string{source}, &output, &diagnostics); code != 0 {
		t.Fatalf("install exit %d: %s", code, diagnostics.String())
	}
	s, err := store.New(root, store.Limits{})
	if err != nil {
		t.Fatal(err)
	}
	installed, err := s.Load("review")
	if err != nil {
		t.Fatal(err)
	}
	if output.Len() == 0 {
		t.Fatal("install did not print digest")
	}
	if _, err := resolveProvider("review"); err == nil {
		t.Fatal("untrusted provider was accepted")
	}
	digest, err := installed.Digest()
	if err != nil {
		t.Fatal(err)
	}
	output.Reset()
	diagnostics.Reset()
	if code := inferenceTrustCommand([]string{"review"}, &output, &diagnostics); code != 0 {
		t.Fatalf("trust exit %d: %s", code, diagnostics.String())
	}
	if _, err := resolveProvider("review"); err != nil {
		t.Fatalf("scoped trust did not authorize provider: %v", err)
	}
	if code := inferenceUntrustCommand([]string{"review"}, &output, &diagnostics); code != 0 {
		t.Fatalf("untrust exit %d: %s", code, diagnostics.String())
	}
	if _, err := resolveProvider("review"); err == nil {
		t.Fatal("revoked provider was accepted")
	}
	t.Setenv("EXT_INFERENCE_TRUST_REVIEW", digest)
	cfg, err := resolveProvider("review")
	if err != nil {
		t.Fatal(err)
	}
	if cfg.Path == "" || cfg.Digest != digest {
		t.Fatalf("resolved wrong package: %+v", cfg)
	}
	if err := os.WriteFile(cfg.Path, []byte("changed"), 0o700); err != nil {
		t.Fatal(err)
	}
	if _, err := resolveProvider("review"); err == nil {
		t.Fatal("tampered provider was accepted")
	}
}

func TestInferenceProviderLaunchedByTheEngine(t *testing.T) {
	config := t.TempDir()
	t.Setenv("EXT_HOME", config)
	t.Setenv("EXT_INT_PACKAGE_ROOT", filepath.Join(config, "providers"))
	t.Setenv("EXT_TEST_INFERENCE_NAME", "from the caller's environment")
	binary := filepath.Join(t.TempDir(), "inferenceguest")
	build := exec.Command("go", "build", "-o", binary, "./testdata/inferenceguest")
	if output, err := build.CombinedOutput(); err != nil {
		t.Fatalf("build guest: %v\n%s", err, output)
	}
	packageDir := filepath.Join(t.TempDir(), "package")
	var output, diagnostics bytes.Buffer
	command := func(args ...string) int {
		output.Reset()
		diagnostics.Reset()
		return inferenceCommand(args, &output, &diagnostics)
	}
	if code := command("package", "inference-fixture", "1.0.0", binary, packageDir); code != 0 {
		t.Fatalf("package = %d: %s", code, diagnostics.String())
	}
	if code := command("install", packageDir); code != 0 {
		t.Fatalf("install = %d: %s", code, diagnostics.String())
	}
	if code := command("capabilities", "--provider", "inference-fixture"); code == 0 {
		t.Fatal("untrusted provider was invoked")
	}
	if code := command("trust", "inference-fixture"); code != 0 {
		t.Fatalf("trust = %d: %s", code, diagnostics.String())
	}
	if code := command("capabilities", "--provider", "inference-fixture"); code != 0 {
		t.Fatalf("capabilities = %d: %s", code, diagnostics.String())
	}
	var info inference.ProviderInfo
	if err := json.Unmarshal(output.Bytes(), &info); err != nil || info.ID != "inference-fixture" || info.Name != "from the caller's environment" {
		t.Fatalf("capabilities = %+v, %v: %s", info, err, output.String())
	}
}
