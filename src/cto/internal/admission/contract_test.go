package admission

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"slices"
	"testing"

	"github.com/webong/ext/pkg/ext-go/engine/plugin/validate/jsonschema"
	"github.com/webong/ext/src/cto/sandbox"
)

// The language-neutral contract of ext.sandbox.admission/v1 is tests/fixtures/sandbox/admission/v1: a JSON
// Schema, the operations and error codes, and the cases. These tests hold this implementation
// to it.

type contractFile struct {
	Contract   string `json:"contract"`
	Version    string `json:"version"`
	Operations []struct {
		Name    string `json:"name"`
		Request string `json:"request"`
		Result  string `json:"result"`
	} `json:"operations"`
	Errors []string `json:"errors"`
}

type contractCases struct {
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

func contractDir(t *testing.T) string {
	t.Helper()
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		candidate := filepath.Join(dir, "tests", "fixtures", "sandbox", "admission", "v1")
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

func readJSON(t *testing.T, path string, into any) []byte {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if into != nil {
		if err := json.Unmarshal(data, into); err != nil {
			t.Fatalf("%s: %v", path, err)
		}
	}
	return data
}

// definition returns a schema that checks a value against one definition of the contract's schema.
func definition(t *testing.T, dir, name string) *jsonschema.Schema {
	t.Helper()
	var document map[string]json.RawMessage
	readJSON(t, filepath.Join(dir, "schema.json"), &document)
	wrapped, err := json.Marshal(map[string]any{"$ref": "#/$defs/" + name, "$defs": document["$defs"]})
	if err != nil {
		t.Fatal(err)
	}
	schema, err := jsonschema.Compile(wrapped)
	if err != nil {
		t.Fatalf("schema %s: %v", name, err)
	}
	return schema
}

func TestContractDeclaration(t *testing.T) {
	dir := contractDir(t)
	var contract contractFile
	readJSON(t, filepath.Join(dir, "contract.json"), &contract)
	if contract.Contract != sandbox.AdmissionContractName || contract.Version != sandbox.AdmissionContractVersion {
		t.Fatalf("contract = %s/%s", contract.Contract, contract.Version)
	}
	if len(contract.Operations) != 1 || contract.Operations[0].Name != sandbox.AdmissionRun {
		t.Fatalf("operations = %+v", contract.Operations)
	}
	for _, name := range []string{contract.Operations[0].Request, contract.Operations[0].Result} {
		definition(t, dir, name) // compiles
	}
	// Every code Code can return is declared, and no other.
	got := []string{Code(ErrTimeout), Code(ErrCanceled), Code(ErrUnavailable), Code(sandbox.ErrInvalid), Code(sandbox.ErrDenied)}
	slices.Sort(got)
	want := slices.Clone(contract.Errors)
	slices.Sort(want)
	if !slices.Equal(got, want) {
		t.Fatalf("codes = %v, contract declares %v", got, want)
	}
}

// The schema's enums are the sandbox contract's lists: a class the Go code reports, enforces or
// refuses is one the wire accepts, and no other.
func TestSchemaVocabularyMatchesSandbox(t *testing.T) {
	dir := contractDir(t)
	var document struct {
		Defs map[string]struct {
			Enum []string `json:"enum"`
		} `json:"$defs"`
	}
	readJSON(t, filepath.Join(dir, "schema.json"), &document)
	boundaries := make([]string, len(sandbox.Boundaries))
	for i, b := range sandbox.Boundaries {
		boundaries[i] = string(b)
	}
	for name, want := range map[string][]string{
		"Boundary":     boundaries,
		"Class":        sandbox.Classes,
		"RefusalClass": sandbox.RefusalClasses,
	} {
		if got := document.Defs[name].Enum; !slices.Equal(got, want) {
			t.Errorf("schema %s = %v, sandbox has %v", name, got, want)
		}
	}
}

func TestContractCasesMatchSchemaAndImplementation(t *testing.T) {
	dir := contractDir(t)
	var cases contractCases
	readJSON(t, filepath.Join(dir, "cases.json"), &cases)
	request, result := definition(t, dir, "Request"), definition(t, dir, "Result")
	if len(cases.Request) == 0 || len(cases.Result) == 0 {
		t.Fatal("no cases")
	}
	for _, c := range cases.Request {
		schemaErr := request.Validate(c.Request)
		var decoded sandbox.AdmissionRequest
		decoder := json.NewDecoder(bytes.NewReader(c.Request))
		decoder.DisallowUnknownFields()
		decodeErr := decoder.Decode(&decoded)
		var validateErr error
		if decodeErr == nil {
			validateErr = decoded.Validate()
		}
		if c.Code == nil {
			if schemaErr != nil || decodeErr != nil || validateErr != nil {
				t.Errorf("%s: valid request rejected: schema=%v decode=%v validate=%v", c.Name, schemaErr, decodeErr, validateErr)
			}
			continue
		}
		if validateErr == nil && decodeErr == nil {
			t.Errorf("%s: the implementation accepts a request the case says fails with %s", c.Name, *c.Code)
		}
		// The schema states every bound a request has. Only the policy's canonical paths and
		// class rules are left to sandbox.Policy.Validate.
		if schemaErr == nil && c.Name != "invalid-policy" {
			t.Errorf("%s: the schema accepts a request the case says fails with %s", c.Name, *c.Code)
		}
	}
	for _, c := range cases.Result {
		if err := result.Validate(c.Result); err != nil {
			t.Errorf("%s: %v", c.Name, err)
		}
		var decoded sandbox.AdmissionResult
		decoder := json.NewDecoder(bytes.NewReader(c.Result))
		decoder.DisallowUnknownFields()
		if err := decoder.Decode(&decoded); err != nil {
			t.Errorf("%s: %v", c.Name, err)
		} else if err := decoded.Report.Validate(); err != nil {
			t.Errorf("%s: report: %v", c.Name, err)
		}
	}
}

// The sandbox contract's own cases still carry the admission wire, for the consumers that run
// that file whole. They must not drift from the contract's.
func TestSandboxCasesCarryTheSameWire(t *testing.T) {
	dir := contractDir(t)
	var cases contractCases
	readJSON(t, filepath.Join(dir, "cases.json"), &cases)
	var legacy struct {
		Request []json.RawMessage `json:"admissionRequest"`
		Result  []json.RawMessage `json:"admissionResult"`
	}
	readJSON(t, filepath.Join(dir, "..", "..", "..", "..", "..", "lib", "pledge", "testdata", "v1", "sandbox-cases.json"), &legacy)
	same := func(name string, a, b any) {
		if !reflect.DeepEqual(a, b) {
			t.Errorf("%s differ between tests/fixtures/sandbox/admission/v1 and lib/pledge/testdata/v1/sandbox-cases.json", name)
		}
	}
	decode := func(raw []json.RawMessage) []any {
		out := make([]any, len(raw))
		for i, r := range raw {
			if err := json.Unmarshal(r, &out[i]); err != nil {
				t.Fatal(err)
			}
		}
		return out
	}
	var requests, results []json.RawMessage
	for _, c := range cases.Request {
		raw, _ := json.Marshal(c)
		requests = append(requests, raw)
	}
	for _, c := range cases.Result {
		raw, _ := json.Marshal(c)
		results = append(results, raw)
	}
	same("request cases", decode(requests), decode(legacy.Request))
	same("result cases", decode(results), decode(legacy.Result))
}
