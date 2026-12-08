package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	plugin "github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/store"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

func invokeHost(t *testing.T, root string, want int, args ...string) []byte {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), time.Minute)
	defer cancel()
	command := exec.CommandContext(ctx, os.Getenv("EXT_APPROVED_HOST"), append([]string{"-state", root}, args...)...)
	command.Dir = filepath.Dir(root)
	for _, entry := range os.Environ() {
		key, _, _ := strings.Cut(entry, "=")
		if key == "GOWORK" {
			continue
		}
		if strings.HasPrefix(key, "EXT_") && key != "EXT_PLUGIN_LIBRARY" && key != "EXT_LEDGER_LIBRARY" && key != "EXT_AGENDA_LIBRARY" {
			continue
		}
		command.Env = append(command.Env, entry)
	}
	command.Env = append(command.Env, "GOWORK=off")
	var out, stderr bytes.Buffer
	command.Stdout, command.Stderr = &out, &stderr
	err := command.Run()
	code := 0
	if err != nil {
		if e, ok := err.(*exec.ExitError); ok {
			code = e.ExitCode()
		} else {
			t.Fatal(err)
		}
	}
	if code != want {
		t.Fatalf("host %v: exit %d want %d\n%s\n%s", args, code, want, &out, &stderr)
	}
	return out.Bytes()
}
func approvePlan(t *testing.T, root, path string) string {
	t.Helper()
	data := invokeHost(t, root, 0, "-request", path, "plan")
	var response struct {
		Digest string `json:"approval_digest"`
	}
	if err := json.Unmarshal(data, &response); err != nil {
		t.Fatal(err)
	}
	if len(response.Digest) != 64 {
		t.Fatalf("invalid proposal: %s", data)
	}
	return response.Digest
}
func TestApprovedArtifact(t *testing.T) {
	if os.Getenv("EXT_APPROVED_HOST") == "" || os.Getenv("EXT_APPROVED_GUEST") == "" {
		t.Skip("run scripts/approved-action-acceptance.sh")
	}
	for _, scenario := range []string{"normal", "after-effect", "before-effect", "changed-input", "changed-package", "changed-destination"} {
		t.Run(scenario, func(t *testing.T) {
			root := t.TempDir()
			state := filepath.Join(root, "state")
			source := filepath.Join(root, "source")
			destination := filepath.Join(root, "destination")
			content := []byte("reviewed artifact\n")
			if err := os.WriteFile(source, content, 0600); err != nil {
				t.Fatal(err)
			}
			dir := filepath.Join(root, "package")
			if err := os.Mkdir(dir, 0700); err != nil {
				t.Fatal(err)
			}
			guest := filepath.Join(dir, filepath.Base(os.Getenv("EXT_APPROVED_GUEST")))
			binary, err := os.ReadFile(os.Getenv("EXT_APPROVED_GUEST"))
			if err != nil {
				t.Fatal(err)
			}
			if err = os.WriteFile(guest, binary, 0700); err != nil {
				t.Fatal(err)
			}
			contract := plugin.ContractRef{Name: "example.artifact", Version: "v1"}
			m, err := packagekit.ExecutableManifest("example/artifact", "", []plugin.Contract{{ContractRef: contract, Operations: []plugin.Operation{{Name: "inspect"}, {Name: "execute"}, {Name: "verify"}}}}, guest)
			if err != nil {
				t.Fatal(err)
			}
			if err = store.WriteManifest(dir, m); err != nil {
				t.Fatal(err)
			}
			packageDigest, err := plugin.DirectoryDigest(dir)
			if err != nil {
				t.Fatal(err)
			}
			sum := fmt.Sprintf("%x", sha256.Sum256(content))
			payload, _ := json.Marshal(map[string]string{"source": source, "destination": destination, "sha256": sum})
			r := request{Package: dir, Manifest: "plugin.json", PackageDigest: packageDigest, Transport: "process", Contract: contract, Inspect: call{Operation: "inspect", Payload: payload}, Execute: call{Operation: "execute", Payload: payload}, Verify: call{Operation: "verify", Payload: payload}, Before: "absent", After: sum, Inputs: []pin{{source, sum}}}
			path := filepath.Join(root, "request.json")
			data, _ := json.Marshal(r)
			if err = os.WriteFile(path, data, 0600); err != nil {
				t.Fatal(err)
			}
			approved := approvePlan(t, state, path)
			invokeHost(t, state, 1, "execute")
			invokeHost(t, state, 1, "-approve", string(bytes.Repeat([]byte("0"), 64)), "approve")
			if _, err = os.Stat(destination); !os.IsNotExist(err) {
				t.Fatal("action happened without approval")
			}
			invokeHost(t, state, 0, "-approve", approved, "approve")
			invokeHost(t, state, 0, "-approve", approved, "approve") // signal replay
			switch scenario {
			case "changed-input":
				os.WriteFile(source, []byte("changed"), 0600)
				invokeHost(t, state, 1, "execute")
				if _, err = os.Stat(destination); !os.IsNotExist(err) {
					t.Fatal("changed input executed")
				}
				return
			case "changed-package":
				os.WriteFile(guest, []byte("changed"), 0700)
				invokeHost(t, state, 1, "execute")
				if _, err = os.Stat(destination); !os.IsNotExist(err) {
					t.Fatal("changed package executed")
				}
				return
			case "changed-destination":
				os.WriteFile(destination, []byte("someone else's file"), 0600)
				invokeHost(t, state, 1, "execute")
				got, _ := os.ReadFile(destination)
				if string(got) != "someone else's file" {
					t.Fatal("overwrote changed destination")
				}
				return
			case "before-effect":
				invokeHost(t, state, 77, "-interrupt", "before-effect", "execute")
				invokeHost(t, state, 1, "resume")
				invokeHost(t, state, 1, "execute")
				if _, err = os.Stat(destination); !os.IsNotExist(err) {
					t.Fatal("uncertain action was repeated")
				}
				return
			case "after-effect":
				invokeHost(t, state, 77, "-interrupt", "after-effect", "execute")
			default:
				invokeHost(t, state, 0, "execute")
			}
			before, err := os.Stat(destination)
			if err != nil {
				t.Fatal(err)
			}
			invokeHost(t, state, 0, "resume")
			invokeHost(t, state, 0, "resume")
			after, err := os.Stat(destination)
			if err != nil {
				t.Fatal(err)
			}
			got, err := os.ReadFile(destination)
			if err != nil || !bytes.Equal(got, content) || !os.SameFile(before, after) || !before.ModTime().Equal(after.ModTime()) {
				t.Fatal("recovery changed or repeated the effect")
			}
			var snapshot struct {
				Vertices []struct {
					ID         string
					Attributes map[string]any
				}
			}
			if err = json.Unmarshal(invokeHost(t, state, 0, "status"), &snapshot); err != nil {
				t.Fatal(err)
			}
			found := false
			for _, v := range snapshot.Vertices {
				if v.ID == "run/action" && v.Attributes["state"] == "completed" {
					found = true
				}
			}
			if !found {
				t.Fatal("run not durably completed")
			}
		})
	}
}

// The adapter owner supplies a reviewed recipe and a disposable installation
// scope. Ext has no package-manager-specific commands or fixture layouts here.
func TestApprovedAdapter(t *testing.T) {
	path := os.Getenv("EXT_ACTION_REQUEST")
	if path == "" {
		t.Skip("adapter owner must supply EXT_ACTION_REQUEST")
	}
	if os.Getenv("EXT_ADAPTERS") == "" || os.Getenv("EXT_APPROVED_HOST") == "" {
		t.Fatal("requires explicit adapter opt-in and built host")
	}
	effect := os.Getenv("EXT_ACTION_EFFECT_PATH")
	if effect == "" {
		t.Fatal("requires effect file to detect repeated installation")
	}
	root := filepath.Join(t.TempDir(), "state")
	approved := approvePlan(t, root, path)
	invokeHost(t, root, 1, "execute")
	invokeHost(t, root, 0, "-approve", approved, "approve")
	invokeHost(t, root, 77, "-interrupt", "after-effect", "execute")
	before, err := os.Stat(effect)
	if err != nil {
		t.Fatal(err)
	}
	invokeHost(t, root, 0, "resume")
	invokeHost(t, root, 0, "resume")
	after, err := os.Stat(effect)
	if err != nil {
		t.Fatal(err)
	}
	if !os.SameFile(before, after) || !before.ModTime().Equal(after.ModTime()) {
		t.Fatal("recovery repeated installation")
	}
}

func TestSnapshotInputs(t *testing.T) {
	root := t.TempDir()
	source := filepath.Join(root, "artifact.whl")
	original := []byte("approved bytes")
	if err := os.WriteFile(source, original, 0600); err != nil {
		t.Fatal(err)
	}
	pins := []pin{{source, fmt.Sprintf("%x", sha256.Sum256(original))}}
	c, cleanup, err := snapshotInputs(root, call{Arguments: []string{source}}, pins)
	if err != nil {
		t.Fatal(err)
	}
	defer cleanup()
	if c.Arguments[0] == source {
		t.Fatal("execution still references mutable input")
	}
	if err = os.WriteFile(source, []byte("changed after snapshot"), 0600); err != nil {
		t.Fatal(err)
	}
	got, err := os.ReadFile(c.Arguments[0])
	if err != nil || !bytes.Equal(got, original) {
		t.Fatal("private input changed with source")
	}
	if _, _, err = snapshotInputs(root, call{Arguments: []string{source}}, pins); err == nil {
		t.Fatal("accepted changed source")
	}
	if err = os.WriteFile(source, original, 0600); err != nil {
		t.Fatal(err)
	}
	if _, _, err = snapshotInputs(root, call{Arguments: []string{"--path=" + source}}, pins); err == nil {
		t.Fatal("accepted an expression retaining the mutable path")
	}
}
