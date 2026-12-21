package ledger_test

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"runtime"
	"testing"
)

func resolveFixturesPath(t *testing.T) string {
	t.Helper()
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		candidate := filepath.Join(dir, "tests", "fixtures", "system", "resolve", "v1", "cases.json")
		if _, err := os.Stat(candidate); err == nil {
			return candidate
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skip("resolve fixtures not found above working directory")
		}
		dir = parent
	}
}

func TestResolveFixtures(t *testing.T) {
	g := open(t)
	raw, err := os.ReadFile(resolveFixturesPath(t))
	if err != nil {
		t.Fatal(err)
	}
	var doc struct {
		Cases []struct {
			ID          string            `json:"id"`
			Requirement json.RawMessage   `json:"requirement"`
			Policy      json.RawMessage   `json:"policy"`
			Claims      []json.RawMessage `json:"claims"`
			Expected    struct {
				Status   string            `json:"status"`
				Chosen   *string           `json:"chosen"`
				Rule     *string           `json:"rule"`
				Effects  []any             `json:"effects"`
				Binding  map[string]any    `json:"binding"`
				Excluded map[string]string `json:"excluded"`
			} `json:"expected"`
		} `json:"cases"`
	}
	if err := json.Unmarshal(raw, &doc); err != nil {
		t.Fatal(err)
	}
	ctx := context.Background()
	for _, tc := range doc.Cases {
		for _, reversed := range []bool{false, true} {
			claims := append([]json.RawMessage(nil), tc.Claims...)
			if reversed {
				for i, j := 0, len(claims)-1; i < j; i, j = i+1, j-1 {
					claims[i], claims[j] = claims[j], claims[i]
				}
			}
			in, err := json.Marshal(map[string]any{
				"requirement": tc.Requirement,
				"policy":      tc.Policy,
				"claims":      claims,
			})
			if err != nil {
				t.Fatal(err)
			}
			out, err := g.Store.ResolveSelect(ctx, in)
			if err != nil {
				t.Fatalf("%s (reversed=%v): %v", tc.ID, reversed, err)
			}
			var got struct {
				Status   string            `json:"status"`
				Chosen   *string           `json:"chosen"`
				Rule     *string           `json:"rule"`
				Effects  []any             `json:"effects"`
				Binding  map[string]any    `json:"binding"`
				Excluded map[string]string `json:"excluded"`
			}
			if err := json.Unmarshal(out, &got); err != nil {
				t.Fatalf("%s: unmarshal %s: %v", tc.ID, out, err)
			}
			if got.Status != tc.Expected.Status {
				t.Errorf("%s (reversed=%v): status=%q want %q", tc.ID, reversed, got.Status, tc.Expected.Status)
			}
			if !reflect.DeepEqual(got.Chosen, tc.Expected.Chosen) {
				t.Errorf("%s (reversed=%v): chosen=%v want %v", tc.ID, reversed, got.Chosen, tc.Expected.Chosen)
			}
			if !reflect.DeepEqual(got.Rule, tc.Expected.Rule) {
				t.Errorf("%s (reversed=%v): rule=%v want %v", tc.ID, reversed, got.Rule, tc.Expected.Rule)
			}
			if len(got.Effects) != 0 {
				t.Errorf("%s (reversed=%v): effects=%v want empty", tc.ID, reversed, got.Effects)
			}
			if tc.Expected.Binding != nil && !reflect.DeepEqual(got.Binding, tc.Expected.Binding) {
				t.Errorf("%s (reversed=%v): binding=%v want %v", tc.ID, reversed, got.Binding, tc.Expected.Binding)
			}
			wantExcluded := tc.Expected.Excluded
			if wantExcluded == nil {
				wantExcluded = map[string]string{}
			}
			if !reflect.DeepEqual(got.Excluded, wantExcluded) {
				t.Errorf("%s (reversed=%v): excluded=%v want %v", tc.ID, reversed, got.Excluded, wantExcluded)
			}
		}
	}
}

func TestResolveEmbeddedHostWorkflow(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("POSIX executable bit check")
	}
	g := open(t)
	ctx := context.Background()
	tmp := t.TempDir()
	binDir := filepath.Join(tmp, "bin")
	if err := os.MkdirAll(binDir, 0o755); err != nil {
		t.Fatal(err)
	}
	javaPath := filepath.Join(binDir, "java")
	javacPath := filepath.Join(binDir, "javac")
	for _, p := range []string{javaPath, javacPath} {
		if err := os.WriteFile(p, []byte("#!/bin/sh\nexit 0\n"), 0o755); err != nil {
			t.Fatal(err)
		}
	}

	invReport, _ := json.Marshal(map[string]any{
		"version": 1,
		"scopes": []any{map[string]any{
			"id":          "prefix",
			"kind":        "system",
			"location":    tmp,
			"coverage":    map[string]any{"state": "complete"},
			"observed_at": "2026-12-21T00:00:00Z",
		}},
		"installations": []any{map[string]any{
			"id":         "formula/openjdk@17",
			"scope":      "prefix",
			"kind":       "formula",
			"package":    "openjdk@17",
			"version":    "17.0.13",
			"programs":   []string{javaPath, javacPath},
			"attributes": map[string]any{"linked": false, "root": tmp},
		}},
		"instances": []any{},
	})
	runOK := json.RawMessage(`{"status":"ok","at":"2026-12-21T00:00:00Z"}`)
	if err := g.Store.InventoryRecord(ctx, "homebrew", invReport, runOK); err != nil {
		t.Fatal(err)
	}

	invOut, err := g.Store.ResolveInventory(ctx)
	if err != nil {
		t.Fatal(err)
	}
	var invPayload struct {
		Installations []struct {
			ID       string `json:"id"`
			VertexID string `json:"vertex_id"`
		} `json:"installations"`
	}
	if err := json.Unmarshal(invOut, &invPayload); err != nil {
		t.Fatal(err)
	}
	if len(invPayload.Installations) != 1 || invPayload.Installations[0].VertexID == "" {
		t.Fatalf("unexpected resolve_inventory: %s", invOut)
	}
	vertexID := invPayload.Installations[0].VertexID

	claimsReport, _ := json.Marshal(map[string]any{
		"version":     1,
		"coverage":    map[string]any{"state": "complete"},
		"observed_at": "2026-12-21T00:01:00Z",
		"claims": []any{map[string]any{
			"id":           "openjdk17",
			"installation": vertexID,
			"capability":   "jdk",
			"version":      "17.0.13",
			"binding": map[string]any{
				"env":      map[string]string{"JAVA_HOME": "{root}"},
				"path":     []string{"{root}/bin"},
				"programs": map[string]string{"java": "{root}/bin/java", "javac": "{root}/bin/javac"},
			},
		}},
	})
	if err := g.Store.ClaimsRecord(ctx, "java", claimsReport, runOK); err != nil {
		t.Fatal(err)
	}

	resOut, err := g.Store.Resolve(ctx, json.RawMessage(`{"requirement":{"capability":"jdk","constraint":">=17"}}`))
	if err != nil {
		t.Fatal(err)
	}
	var res struct {
		Status  string `json:"status"`
		Chosen  string `json:"chosen"`
		Binding struct {
			Env map[string]string `json:"env"`
		} `json:"binding"`
	}
	if err := json.Unmarshal(resOut, &res); err != nil {
		t.Fatal(err)
	}
	if res.Status != "resolved" || res.Chosen != "java:openjdk17" || res.Binding.Env["JAVA_HOME"] != tmp {
		t.Fatalf("unexpected resolve output: %s", resOut)
	}

	// Removing javac on disk causes live verification to exclude the claim without deleting it.
	if err := os.Remove(javacPath); err != nil {
		t.Fatal(err)
	}
	resOut, err = g.Store.Resolve(ctx, json.RawMessage(`{"requirement":{"capability":"jdk","constraint":">=17"}}`))
	if err != nil {
		t.Fatal(err)
	}
	var after struct {
		Status   string            `json:"status"`
		Excluded map[string]string `json:"excluded"`
	}
	if err := json.Unmarshal(resOut, &after); err != nil {
		t.Fatal(err)
	}
	if after.Status != "unsatisfied" || after.Excluded["java:openjdk17"] != "path-missing" {
		t.Fatalf("expected path-missing after removal, got: %s", resOut)
	}
}
