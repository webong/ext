package app

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"testing"

	"github.com/webong/ext/src/ctn/internal/sandboxadmission"
)

// The wire of ext.sandbox.admission/v1 is the contract in tests/fixtures/sandbox/admission/v1, and
// internal/sandboxadmission is generated from it. These tests hold the binding to the contract's
// cases and CTN's request to the requirements of verification.
func TestAdmissionBindingMatchesContractCases(t *testing.T) {
	var cases struct {
		Request []struct {
			Name    string          `json:"name"`
			Request json.RawMessage `json:"request"`
			Code    *string         `json:"code"`
		} `json:"request"`
		Result []struct {
			Name   string          `json:"name"`
			Result json.RawMessage `json:"result"`
		} `json:"result"`
	}
	data, err := os.ReadFile(contractCases(t))
	if err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(data, &cases); err != nil {
		t.Fatal(err)
	}
	if len(cases.Request) == 0 || len(cases.Result) == 0 {
		t.Fatal("no cases")
	}
	for _, c := range cases.Request {
		if c.Code != nil {
			continue
		}
		var request sandboxadmission.Request
		roundTrips(t, c.Name, c.Request, &request)
	}
	for _, c := range cases.Result {
		var result sandboxadmission.Result
		roundTrips(t, c.Name, c.Result, &result)
	}
}

// roundTrips decodes raw strictly into value and checks that encoding it again says the same
// thing: nothing the contract defines is lost, and nothing it does not define is added.
func roundTrips(t *testing.T, name string, raw json.RawMessage, value any) {
	t.Helper()
	decoder := json.NewDecoder(bytes.NewReader(raw))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(value); err != nil {
		t.Errorf("%s: %v", name, err)
		return
	}
	encoded, err := json.Marshal(value)
	if err != nil {
		t.Errorf("%s: %v", name, err)
		return
	}
	var want, got any
	if json.Unmarshal(raw, &want) != nil || json.Unmarshal(encoded, &got) != nil || !reflect.DeepEqual(want, got) {
		t.Errorf("%s: encoding changes the case\n  want %s\n  got  %s", name, raw, encoded)
	}
}

func TestAdmissionRequestCarriesVerificationRequirements(t *testing.T) {
	request := sandboxadmission.Request{
		Path: "/p", Args: []string{"a"}, Env: []string{"A=b"}, Dir: "/d",
		Accept: verificationBoundaries, TimeoutMs: 1, MaxOutputBytes: keptOutputBytes,
	}
	encoded, err := json.Marshal(request)
	if err != nil {
		t.Fatal(err)
	}
	var sent map[string]json.RawMessage
	if err := json.Unmarshal(encoded, &sent); err != nil {
		t.Fatal(err)
	}
	if string(sent["policy"]) != "{}" {
		t.Errorf("verification policy = %s, want the empty policy", sent["policy"])
	}
	if string(sent["accept"]) != `["runtime","confined","container","kernel"]` {
		t.Errorf("accepted boundaries = %s", sent["accept"])
	}
}

// contractCases finds the contract's cases in the repository, and skips when the module is
// tested outside it.
func contractCases(t *testing.T) string {
	t.Helper()
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		candidate := filepath.Join(dir, "tests", "fixtures", "sandbox", "admission", "v1", "cases.json")
		if _, err := os.Stat(candidate); err == nil {
			return candidate
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skip("ext.sandbox.admission/v1 fixtures are only in the repository")
		}
		dir = parent
	}
}
