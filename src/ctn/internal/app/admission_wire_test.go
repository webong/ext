package app

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

// CTN keeps its own copy of the cto.admission/v1 wire. These tests hold it to
// CTO's fixtures: every field CTN sends is one the contract defines, every
// result the contract defines decodes into CTN's copy, and CTN's request
// carries the requirements of verification.
func TestAdmissionWireMatchesCTOFixtures(t *testing.T) {
	var cases struct {
		Requests []struct {
			Request map[string]json.RawMessage `json:"request"`
			Code    *string                    `json:"code"`
		} `json:"admissionRequest"`
		Results []struct {
			Name   string          `json:"name"`
			Result json.RawMessage `json:"result"`
		} `json:"admissionResult"`
	}
	data, err := os.ReadFile(admissionFixtures(t))
	if err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(data, &cases); err != nil {
		t.Fatal(err)
	}
	fields := map[string]bool{}
	for _, c := range cases.Requests {
		if c.Code == nil {
			for name := range c.Request {
				fields[name] = true
			}
		}
	}
	full := admissionRequest{Path: "/p", Args: []string{"a"}, Env: []string{"A=b"}, Dir: "/d", Accept: verificationBoundaries, TimeoutMs: 1, MaxOutputBytes: keptOutputBytes}
	encoded, err := json.Marshal(full)
	if err != nil {
		t.Fatal(err)
	}
	var sent map[string]json.RawMessage
	if err := json.Unmarshal(encoded, &sent); err != nil {
		t.Fatal(err)
	}
	for name := range sent {
		if !fields[name] {
			t.Errorf("CTN sends %q, which no valid request fixture has", name)
		}
	}
	if string(sent["policy"]) != "{}" {
		t.Errorf("verification policy = %s, want the empty policy", sent["policy"])
	}
	if len(cases.Results) == 0 {
		t.Fatal("no result fixtures")
	}
	for _, c := range cases.Results {
		decoder := json.NewDecoder(bytes.NewReader(c.Result))
		decoder.DisallowUnknownFields()
		var result admissionResult
		if err := decoder.Decode(&result); err != nil || len(result.Report) == 0 {
			t.Errorf("%s: %v", c.Name, err)
		}
	}
}

// admissionFixtures finds CTO's contract fixtures in the repository, and skips
// when the module is tested outside it.
func admissionFixtures(t *testing.T) string {
	t.Helper()
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		candidate := filepath.Join(dir, "src", "cto", "sandbox", "testdata", "v1", "cases.json")
		if _, err := os.Stat(candidate); err == nil {
			return candidate
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skip("cto.admission/v1 fixtures are only in the repository")
		}
		dir = parent
	}
}
