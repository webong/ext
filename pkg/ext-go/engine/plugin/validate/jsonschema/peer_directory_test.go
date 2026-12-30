package jsonschema

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

// The valid cases of ext.peer.directory/v1 meet its schema. The engine's
// peer.directory.* services hold the rules a schema cannot state, and the C
// fixture checks run every case through them.
func TestPeerDirectorySchemaFixtures(t *testing.T) {
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	var root string
	for {
		candidate := filepath.Join(dir, "tests", "fixtures", "peer", "directory", "v1")
		if _, err := os.Stat(candidate); err == nil {
			root = candidate
			break
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skip("peer/directory/v1 fixtures are only in the repository")
		}
		dir = parent
	}
	rawSchema, err := os.ReadFile(filepath.Join(root, "schema.json"))
	if err != nil {
		t.Fatal(err)
	}
	var doc map[string]json.RawMessage
	if err := json.Unmarshal(rawSchema, &doc); err != nil {
		t.Fatal(err)
	}
	compileDef := func(name string) *Schema {
		t.Helper()
		wrapped, err := json.Marshal(map[string]any{"$ref": "#/$defs/" + name, "$defs": doc["$defs"]})
		if err != nil {
			t.Fatal(err)
		}
		s, err := Compile(wrapped)
		if err != nil {
			t.Fatalf("compile %s: %v", name, err)
		}
		return s
	}
	request, result := compileDef("Request"), compileDef("Result")

	rawCases, err := os.ReadFile(filepath.Join(root, "cases.json"))
	if err != nil {
		t.Fatal(err)
	}
	var suite struct {
		Request []struct {
			Name    string          `json:"name"`
			Request json.RawMessage `json:"request"`
			Code    *string         `json:"code"`
		} `json:"request"`
		Result []struct {
			Name    string          `json:"name"`
			Request json.RawMessage `json:"request"`
			Result  json.RawMessage `json:"result"`
			Code    *string         `json:"code"`
		} `json:"result"`
	}
	if err := json.Unmarshal(rawCases, &suite); err != nil {
		t.Fatal(err)
	}
	if len(suite.Request) < 10 || len(suite.Result) < 10 {
		t.Fatalf("expected >=10 request and result cases, got %d and %d", len(suite.Request), len(suite.Result))
	}
	for _, tc := range suite.Request {
		if tc.Code != nil {
			continue
		}
		t.Run("request/"+tc.Name, func(t *testing.T) {
			if err := request.Validate(tc.Request); err != nil {
				t.Fatalf("valid request fails the schema: %v", err)
			}
		})
	}
	for _, tc := range suite.Result {
		if tc.Code != nil {
			continue
		}
		t.Run("result/"+tc.Name, func(t *testing.T) {
			if err := request.Validate(tc.Request); err != nil {
				t.Fatalf("valid request fails the schema: %v", err)
			}
			if err := result.Validate(tc.Result); err != nil {
				t.Fatalf("valid result fails the schema: %v", err)
			}
		})
	}
	// A schema rule a fixture relies on: an unknown field is refused.
	for _, raw := range []string{`{"provider":"x"}`, `{"limit":65}`, `{"transports":[]}`} {
		if request.Validate(json.RawMessage(raw)) == nil {
			t.Errorf("schema accepts %s", raw)
		}
	}
}
