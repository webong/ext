package app

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"

	modpkg "github.com/webong/ext/pkg/ext-go/engine/plugin/host/adapter"
	"github.com/webong/ext/src/ctx/internal/config"
	systemgraph "github.com/webong/ext/src/ctx/internal/graphapi"
)

// installInventoryAdapter installs and trusts a scripted installer whose `inventory` prints
// the file at report (or exits 3 when it is missing).
func installInventoryAdapter(t *testing.T, root, name, report string) {
	t.Helper()
	source := filepath.Join(root, "src-"+name)
	if err := os.MkdirAll(source, 0o700); err != nil {
		t.Fatal(err)
	}
	manifest := `api_version = "2.0"
name = "` + name + `"
runtime = "computer"
surfaces = "shell"
executable = "ctx-` + name + `"
capabilities = "inventory,validate,run,doctor"
role = "installer"
selectable = "false"
`
	script := "#!/bin/sh\n[ \"$1\" = inventory ] || exit 0\n[ -f '" + report + "' ] || exit 3\ncat '" + report + "'\n"
	if err := modpkg.WriteKeyValueManifest(source, manifest); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(source, "ctx-"+name), []byte(script), 0o700); err != nil {
		t.Fatal(err)
	}
	store := adapterStore()
	installed, err := store.Install(source)
	if err != nil {
		t.Fatal(err)
	}
	if err := store.Trust(installed); err != nil {
		t.Fatal(err)
	}
}

// TestInventoryScanAndView runs a scripted installer through scanInventory and reads it back
// with `ctx inventory`: a complete scan, then partial and failed scans that keep records.
func TestInventoryScanAndView(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("the scripted adapter is a POSIX shell script")
	}
	if os.Getenv("EXT_LEDGER_LIBRARY") == "" {
		t.Skip("requires EXT_LEDGER_LIBRARY")
	}
	root := t.TempDir()
	t.Setenv("EXT_HOME", filepath.Join(root, "state"))
	t.Setenv("EXT_ADAPTER_HOME", filepath.Join(root, "state", "adapters"))
	t.Setenv("EXT_LEDGER_PATH", filepath.Join(root, "ledger"))
	report := filepath.Join(root, "report.json")
	if err := os.WriteFile(report, []byte(`{"version":1,
		"scopes":[{"id":"prefix","kind":"system","location":"/opt/homebrew","coverage":{"state":"complete"},"observed_at":"2026-12-03T10:00:00Z"}],
		"installations":[{"id":"formula/php@8.3","scope":"prefix","kind":"formula","package":"php@8.3","version":"8.3.12","provenance":{"source":"homebrew/core","requested":true}}]}`), 0o600); err != nil {
		t.Fatal(err)
	}
	installInventoryAdapter(t, root, "fakebrew", report)
	installInventoryAdapter(t, root, "secondinstaller", report)
	resolver, err := config.NewResolver(root, root, filepath.Join(root, "config.toml"))
	if err != nil {
		t.Fatal(err)
	}
	scan := func() {
		t.Helper()
		system, err := systemgraph.Open(configHomePath())
		if err != nil {
			t.Fatal(err)
		}
		defer system.Close()
		results, err := scanInventory(resolver, system)
		if err != nil {
			t.Fatal(err)
		}
		if len(results) != 2 {
			t.Fatalf("want two installers, got %+v", results)
		}
		for _, result := range results {
			if result.Err != nil {
				t.Fatal(result.Err)
			}
			if _, err := os.Stat(report); err == nil && result.Status != "ok" {
				t.Fatalf("parallel installer scan failed: %+v", result)
			}
		}
	}
	view := func(args ...string) (string, int) {
		t.Helper()
		var out, errOut bytes.Buffer
		args = append([]string{"--installer", "fakebrew"}, args...)
		code := inventoryCommand(args, &out, &errOut)
		return out.String() + errOut.String(), code
	}

	if out, code := view(); code != 0 || !strings.Contains(out, "fakebrew: not scanned yet") {
		t.Fatalf("before a scan: %d %s", code, out)
	}
	scan()
	out, code := view()
	if code != 0 || !strings.Contains(out, "fakebrew: last scanned") || !strings.Contains(out, "php@8.3") || !strings.Contains(out, "homebrew/core") {
		t.Fatalf("after a scan: %d %s", code, out)
	}
	// An incomplete scope omits the installed package. Running the actual
	// scanner must retain it while exposing the new coverage to the caller.
	if err := os.WriteFile(report, []byte(`{"version":1,
		"scopes":[{"id":"prefix","kind":"system","location":"/opt/homebrew","coverage":{"state":"partial"},"observed_at":"2026-12-03T11:00:00Z"}],
		"installations":[]}`), 0o600); err != nil {
		t.Fatal(err)
	}
	scan()
	out, code = view("--json")
	if code != 0 || !strings.Contains(out, `"state": "partial"`) || !strings.Contains(out, `"package": "php@8.3"`) || !strings.Contains(out, "homebrew/core") {
		t.Fatalf("partial scan must preserve installation and provenance: %d %s", code, out)
	}
	if err := os.Remove(report); err != nil {
		t.Fatal(err)
	}
	scan()
	out, code = view("--json")
	if code != 0 {
		t.Fatalf("json: %d %s", code, out)
	}
	var document struct {
		Version    int `json:"version"`
		Installers []struct {
			Installer string `json:"installer"`
			Scanned   bool   `json:"scanned"`
			LastRun   struct {
				Status string `json:"status"`
				Code   string `json:"code"`
			} `json:"last_run"`
			Scopes []struct {
				ID            string `json:"id"`
				Installations []struct {
					Package string `json:"package"`
					Key     string `json:"key"`
				} `json:"installations"`
			} `json:"scopes"`
		} `json:"installers"`
	}
	if err := json.Unmarshal([]byte(out), &document); err != nil {
		t.Fatalf("%v: %s", err, out)
	}
	if len(document.Installers) != 1 {
		t.Fatalf("%s", out)
	}
	got := document.Installers[0]
	if got.LastRun.Status != "failed" || got.LastRun.Code != "io" || len(got.Scopes) != 1 || len(got.Scopes[0].Installations) != 1 || got.Scopes[0].Installations[0].Package != "php@8.3" {
		t.Fatalf("a failed run must keep the records: %s", out)
	}
	if out, code := view("--installer", "nothing"); code != 2 {
		t.Fatalf("unknown installer: %d %s", code, out)
	}
	if out, code := view("--scope"); code != 2 {
		t.Fatalf("missing scope: %d %s", code, out)
	}
}
