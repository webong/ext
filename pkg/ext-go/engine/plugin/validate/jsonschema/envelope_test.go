package jsonschema

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

func TestEnvelopeSchemaFixtures(t *testing.T) {
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	var root string
	for {
		candidate := filepath.Join(dir, "tests", "fixtures", "envelope", "v1")
		if _, err := os.Stat(candidate); err == nil {
			root = candidate
			break
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skip("envelope/v1 fixtures are only in the repository")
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
	reqSchema := compileDef("Request")
	respSchema := compileDef("Response")

	rawCases, err := os.ReadFile(filepath.Join(root, "cases.json"))
	if err != nil {
		t.Fatal(err)
	}
	var suite struct {
		Cases []struct {
			Name     string          `json:"name"`
			Kind     string          `json:"kind"`
			Envelope json.RawMessage `json:"envelope"`
			Schema   json.RawMessage `json:"schema"`
			Valid    bool            `json:"valid"`
		} `json:"cases"`
	}
	if err := json.Unmarshal(rawCases, &suite); err != nil {
		t.Fatal(err)
	}
	if len(suite.Cases) < 10 {
		t.Fatalf("expected >=10 envelope cases, got %d", len(suite.Cases))
	}
	for _, tc := range suite.Cases {
		if !tc.Valid {
			continue
		}
		t.Run(tc.Name, func(t *testing.T) {
			s := reqSchema
			if tc.Kind == "response" {
				s = respSchema
			}
			if err := s.Validate(tc.Envelope); err != nil {
				t.Fatalf("valid case rejected by JSON Schema: %v", err)
			}
			if len(tc.Schema) > 0 {
				var env struct {
					Data json.RawMessage `json:"data"`
				}
				if err := json.Unmarshal(tc.Envelope, &env); err != nil {
					t.Fatal(err)
				}
				dataSchema, err := Compile(tc.Schema)
				if err != nil {
					t.Fatal(err)
				}
				if err := dataSchema.Validate(env.Data); err != nil {
					t.Fatalf("valid data rejected by capability schema: %v", err)
				}
			}
		})
	}
}
