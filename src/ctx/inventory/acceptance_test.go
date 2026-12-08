package inventory_test

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"strings"
	"sync"
	"testing"
	"time"

	native "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/adapter"
	"github.com/webong/ext/src/ctx/inventory"
	contract "github.com/webong/ext/src/ctx/system/service/inventory"
)

// TestInstalledInventoryAcceptance is opt-in: scripts/inventory-acceptance.sh builds
// the CLI and CTX package. Adapters come from the caller, never from Ext's CI.
func TestInstalledInventoryAcceptance(t *testing.T) {
	cli := os.Getenv("EXT_INVENTORY_CLI")
	if cli == "" {
		t.Skip("run scripts/inventory-acceptance.sh with EXT_ADAPTERS")
	}
	sources, product := os.Getenv("EXT_ADAPTERS"), os.Getenv("EXT_INVENTORY_CTX")
	names := strings.Fields(os.Getenv("EXT_INVENTORY_INSTALLERS"))
	if sources == "" || product == "" || len(names) < 2 {
		t.Fatal("requires adapter sources, CTX package and at least two installers")
	}
	seen := map[string]bool{}
	for _, name := range names {
		if name == "." || filepath.Base(name) != name || seen[name] {
			t.Fatalf("invalid or duplicate installer %q", name)
		}
		seen[name] = true
	}
	// Keep native-library locations, but never inherit a caller's Ext package
	// store, broker credentials, configured program selection or graph policy.
	for _, entry := range os.Environ() {
		key, _, _ := strings.Cut(entry, "=")
		if strings.HasPrefix(key, "EXT_") && key != "EXT_PLUGIN_LIBRARY" && key != "EXT_LEDGER_LIBRARY" {
			t.Setenv(key, "")
		}
	}
	work := t.TempDir()
	t.Chdir(work)
	home := filepath.Join(work, "home")
	ledgerPath := filepath.Join(work, "cli-ledger")
	t.Setenv("EXT_HOME", home)
	t.Setenv("EXT_ADAPTER_HOME", "")
	t.Setenv("EXT_LEDGER_PATH", ledgerPath)
	t.Setenv("GOWORK", "off")
	run := func(args ...string) []byte {
		t.Helper()
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Minute)
		defer cancel()
		cmd := exec.CommandContext(ctx, cli, args...)
		cmd.Dir = work
		var out, stderr bytes.Buffer
		cmd.Stdout, cmd.Stderr = &out, &stderr
		if err := cmd.Run(); err != nil {
			t.Fatalf("ext %v: %v\n%s\n%s", args, err, &out, &stderr)
		}
		if stderr.Len() > 0 {
			t.Logf("ext %v stderr: %s", args, &stderr)
		}
		return out.Bytes()
	}
	run("package", "install", product)
	run("package", "trust", "ext/ctx")
	for _, name := range names {
		archive := filepath.Join(work, name+".zip")
		run("package", "pack", filepath.Join(sources, name), "--output", archive)
		archiveBytes, err := os.ReadFile(archive)
		if err != nil {
			t.Fatal(err)
		}
		digest := fmt.Sprintf("%x", sha256.Sum256(archiveBytes))
		t.Logf("sealed %s archive sha256=%s", name, digest)
		run("package", "install", archive, "--sha256", digest)
		// Installation must not imply execution approval.
		if out := run("package", "verify", name); !bytes.Contains(out, []byte("trusted=false")) {
			t.Fatalf("new package already trusted: %s", out)
		}
		run("package", "trust", name)
	}
	readCLI := func(name string) inventory.View {
		t.Helper()
		var doc struct {
			Installers []inventory.View `json:"installers"`
		}
		data := run("ctx", "inventory", "--installer", name, "--json")
		if err := json.Unmarshal(data, &doc); err != nil || len(doc.Installers) != 1 {
			t.Fatalf("inventory view: %v: %s", err, data)
		}
		return doc.Installers[0]
	}
	for _, name := range names {
		if readCLI(name).Scanned {
			t.Fatalf("%s: inventory view unexpectedly scanned", name)
		}
	}
	t.Logf("CLI scan: %s", run("ctx", "graph", "scan"))
	baseline := map[string]inventory.View{}
	for _, name := range names {
		v := readCLI(name)
		count := 0
		for _, scope := range v.Scopes {
			count += len(scope.Installations)
		}
		if !v.Scanned || v.LastRun == nil || v.LastRun.Status != inventory.StatusOK || count == 0 {
			t.Fatalf("%s: require successful real nonempty inventory, got %s", name, mustJSON(v))
		}
		baseline[name] = v
		t.Logf("CLI %s: %d installations in %d scopes", name, count, len(v.Scopes))
	}
	lib, err := library.Open(os.Getenv("EXT_LEDGER_LIBRARY"))
	if err != nil {
		t.Fatal(err)
	}
	bound, err := native.Bind(lib)
	if err != nil {
		t.Fatal(err)
	}
	open := func(path string) *native.NativeStore {
		t.Helper()
		s, err := bound.OpenStore(context.Background(), "file", path, native.Options{})
		if err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { _ = s.Close() })
		return s
	}
	// This host uses public libraries only. Its store and execution policy are
	// independent of the CLI. The isolated installed store has no concurrent writers.
	installed := adapter.NewStore(filepath.Join(home, "packages"))
	reports := map[string][]byte{}
	var mu sync.Mutex
	runner := func(ctx context.Context, name string) ([]byte, error) {
		a, err := installed.Load(name)
		if err != nil {
			return nil, err
		}
		trusted, err := installed.IsTrusted(a)
		if err != nil {
			return nil, err
		}
		if !trusted {
			return nil, fmt.Errorf("untrusted package %s", name)
		}
		command, err := a.CommandContext(ctx, adapter.Invocation{Operation: "inventory", Project: work})
		if err != nil {
			return nil, err
		}
		command.Dir, command.WaitDelay = work, 2*time.Second
		output := &boundedReport{}
		var stderr bytes.Buffer
		command.Stdout, command.Stderr = output, &stderr
		if err := command.Run(); err != nil {
			return nil, fmt.Errorf("%s: %w: %s", name, err, &stderr)
		}
		if output.overflow {
			return nil, fmt.Errorf("%s: oversized report", name)
		}
		mu.Lock()
		reports[name] = append([]byte(nil), output.Bytes()...)
		mu.Unlock()
		return output.Bytes(), nil
	}
	scan := func(s inventory.Store, r inventory.Runner, selected []string, want string) {
		t.Helper()
		for _, result := range inventory.Scan(context.Background(), s, r, selected, nil) {
			if result.Err != nil || result.Status != want {
				t.Fatalf("scan %s: %+v", result.Installer, result)
			}
		}
	}
	embeddedPath := filepath.Join(work, "embedded-ledger")
	embedded := open(embeddedPath)
	scan(embedded, runner, names, inventory.StatusOK)
	embedded.Close()
	embedded = open(embeddedPath)
	for _, name := range names {
		got, err := inventory.Read(context.Background(), embedded, name)
		if err != nil {
			t.Fatal(err)
		}
		if !reflect.DeepEqual(records(got), records(baseline[name])) {
			t.Fatalf("%s: CLI and reopened embedded store disagree\nCLI: %v\nembedded: %v", name, records(baseline[name]), records(got))
		}
	}
	embedded.Close()
	// Inject incomplete evidence at the Runner boundary using a real captured
	// report, not a replacement adapter or a fabricated native tool installation.
	// No real installation is changed. The CLI then reads the same durable store.
	for _, name := range names {
		var report contract.Report
		if err := json.Unmarshal(reports[name], &report); err != nil {
			t.Fatal(err)
		}
		for i := range report.Scopes {
			if report.Scopes[i].Coverage.State == "complete" || report.Scopes[i].Coverage.State == "partial" {
				report.Scopes[i].Coverage.State = "partial"
				report.Scopes[i].Coverage.Reason = ""
			}
		}
		report.Installations = nil
		report.Instances = nil
		data, err := json.Marshal(report)
		if err != nil {
			t.Fatal(err)
		}
		s := open(ledgerPath)
		scan(s, func(context.Context, string) ([]byte, error) { return data, nil }, []string{name}, inventory.StatusOK)
		s.Close()
		got := readCLI(name)
		if !reflect.DeepEqual(records(got), records(baseline[name])) {
			t.Fatalf("%s: partial scan removed or changed records", name)
		}
		partial := false
		for _, scope := range got.Scopes {
			partial = partial || scope.Coverage.State == "partial"
		}
		if !partial {
			t.Fatalf("%s: CLI did not expose partial coverage", name)
		}
		s = open(ledgerPath)
		scan(s, func(context.Context, string) ([]byte, error) {
			return nil, fmt.Errorf("acceptance: adapter unavailable")
		}, []string{name}, inventory.StatusFailed)
		s.Close()
		got = readCLI(name)
		if got.LastRun == nil || got.LastRun.Status != inventory.StatusFailed || !reflect.DeepEqual(records(got), records(baseline[name])) {
			t.Fatalf("%s: failed scan did not preserve records and report failure", name)
		}
		t.Logf("%s: partial and failed scans preserved records across store reopen and CLI read", name)
	}
}

// Compare identities, versions, provenance and instance relationships, ignoring
// observation timestamps and coverage, which legitimately change on each scan.
func records(v inventory.View) map[string]string {
	result := map[string]string{}
	for _, scope := range v.Scopes {
		for _, item := range scope.Installations {
			data, _ := json.Marshal(item.Installation)
			result["installation/"+item.Key] = string(data)
		}
		for _, item := range scope.Instances {
			data, _ := json.Marshal(item.Instance)
			result["instance/"+item.Key] = string(data)
		}
	}
	return result
}

type boundedReport struct {
	bytes.Buffer
	overflow bool
}

func (b *boundedReport) Write(p []byte) (int, error) {
	if b.Len()+len(p) > contract.MaxReportBytes {
		b.overflow = true
		return len(p), nil
	}
	return b.Buffer.Write(p)
}

func mustJSON(v any) string { data, _ := json.Marshal(v); return string(data) }
