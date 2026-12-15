package app

import (
	"bytes"
	"encoding/json"
	plugin "github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
	"os"
	"path/filepath"
	"runtime"
	"testing"

	modpkg "github.com/webong/ext/pkg/ext-go/engine/plugin/host/adapter"
)

func TestAdapterDependencyEnvironment(t *testing.T)        { testAdapterDependency(t, false) }
func TestAdapterPackageDependencyEnvironment(t *testing.T) { testAdapterDependency(t, true) }
func testAdapterDependency(t *testing.T, modern bool) {
	root := t.TempDir()
	t.Setenv("EXT_HOME", filepath.Join(root, "state"))
	t.Setenv("EXT_ADAPTER_HOME", filepath.Join(root, "state", "adapters"))
	t.Setenv("EXT_BIN_DIR", filepath.Join(root, "bin"))
	write := func(name, manifest string) {
		t.Helper()
		directory := filepath.Join(root, "source", name)
		if err := os.MkdirAll(directory, 0o700); err != nil {
			t.Fatal(err)
		}
		if err := modpkg.WriteKeyValueManifest(directory, manifest); err != nil {
			t.Fatal(err)
		}
		if modern && name == "chrome" {
			pm, err := modpkg.TemplateFromKeyValues(manifest)
			if err != nil {
				t.Fatal(err)
			}
			var metadata map[string]any
			if err := json.Unmarshal(pm.Metadata[modpkg.MetadataKey], &metadata); err != nil {
				t.Fatal(err)
			}
			delete(metadata, "dependencies_"+runtime.GOOS)
			metadata["share_dependencies"] = []string{"credential:vault"}
			pm.Metadata[modpkg.MetadataKey], err = json.Marshal(metadata)
			if err != nil {
				t.Fatal(err)
			}
			pm.Requires = []packagekit.Dependency{{Provider: "vault", Contract: plugin.ContractRef{Name: plugin.AdapterContractName, Version: modpkg.APIVersion}, Operation: "share", OS: runtime.GOOS, Arch: runtime.GOARCH}}
			raw, err := json.MarshalIndent(pm, "", "  ")
			if err != nil {
				t.Fatal(err)
			}
			if err := os.WriteFile(filepath.Join(directory, "ext.json"), raw, 0600); err != nil {
				t.Fatal(err)
			}
		}
		command := "#!/bin/sh\nexit 0\n"
		if name == "chrome" {
			command = "#!/bin/sh\nprintf '%s\\n' \"$EXT_DEPENDENCY_CREDENTIAL\"\n"
		}
		if err := os.WriteFile(filepath.Join(directory, "ctx-"+name), []byte(command), 0o700); err != nil {
			t.Fatal(err)
		}
	}
	write("vault", `api_version = "2.0"
name = "vault"
runtime = "computer"
surfaces = "shell"
executable = "ctx-vault"
capabilities = "validate,doctor,share"
share_spaces = "credential"
selectable = "false"
self_contained = "true"
`)
	write("chrome", `api_version = "2.0"
name = "chrome"
runtime = "browser"
surfaces = "web"
executable = "ctx-chrome"
capabilities = "validate,doctor,share"
selector_key = "browser"
share_spaces = "browser"
dependencies_`+runtime.GOOS+` = "credential:vault@2.0"
`)
	install := func(name string) *modpkg.Adapter {
		t.Helper()
		installed, err := adapterStore().InstallSource(filepath.Join(root, "source", name), "")
		if err != nil {
			t.Fatal(err)
		}
		if err := adapterStore().Trust(installed); err != nil {
			t.Fatal(err)
		}
		return installed
	}
	install("vault")
	installed := install("chrome")
	if installed.Manifest.Dependencies["credential"].Adapter != "vault" {
		t.Fatal("browser dependency declaration was lost")
	}
	resolver, err := newResolver()
	if err != nil {
		t.Fatal(err)
	}
	if runtime.GOOS != "windows" {
		t.Setenv("EXT_DEPENDENCY_CREDENTIAL", "forged")
		var stdout, stderr bytes.Buffer
		if code := invokeAdapterIO(resolver, installed, "share", "", []string{"cookie", "read"}, "", bytes.NewReader(nil), &stdout, &stderr); code != 0 || stdout.String() != "vault\n" {
			t.Fatalf("dependency environment code=%d output=%q diagnostics=%q", code, stdout.String(), stderr.String())
		}
	}
}
