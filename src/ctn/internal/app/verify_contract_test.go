package app

import (
	"bytes"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"slices"
	"testing"

	"github.com/webong/ext/pkg/ext-go/engine/plugin/validate/jsonschema"
	"github.com/webong/ext/src/ctn/internal/contentverify"
)

// The language-neutral contract of ext.content.verify/v1 is tests/fixtures/content/verify/v1: a JSON Schema,
// the operations and error codes, and the cases. These tests hold this implementation to it.

func verifyContractDir(t *testing.T) string {
	t.Helper()
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		candidate := filepath.Join(dir, "tests", "fixtures", "content", "verify", "v1")
		if _, err := os.Stat(candidate); err == nil {
			return candidate
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skip("ext.content.verify/v1 fixtures are only in the repository")
		}
		dir = parent
	}
}

func verifyDefinition(t *testing.T, dir, name string) *jsonschema.Schema {
	t.Helper()
	data, err := os.ReadFile(filepath.Join(dir, "schema.json"))
	if err != nil {
		t.Fatal(err)
	}
	var document map[string]json.RawMessage
	if err := json.Unmarshal(data, &document); err != nil {
		t.Fatal(err)
	}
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

func TestVerifyContractDeclaration(t *testing.T) {
	dir := verifyContractDir(t)
	data, err := os.ReadFile(filepath.Join(dir, "contract.json"))
	if err != nil {
		t.Fatal(err)
	}
	var contract struct {
		Contract   string `json:"contract"`
		Version    string `json:"version"`
		Operations []struct {
			Name, Request, Result string
		} `json:"operations"`
		Errors []string `json:"errors"`
	}
	if err := json.Unmarshal(data, &contract); err != nil {
		t.Fatal(err)
	}
	if contract.Contract != contentverify.ContractName || contract.Version != contentverify.ContractVersion {
		t.Fatalf("contract = %s/%s", contract.Contract, contract.Version)
	}
	if len(contract.Operations) != 1 || contract.Operations[0].Name != contentverify.OperationRun {
		t.Fatalf("operations = %+v", contract.Operations)
	}
	for _, name := range []string{contract.Operations[0].Request, contract.Operations[0].Result} {
		verifyDefinition(t, dir, name) // compiles
	}
	// The codes the implementation returns are the declared ones.
	want := slices.Clone(contract.Errors)
	slices.Sort(want)
	got := []string{contentverify.CodeInvalid, contentverify.CodeUnavailable, contentverify.CodeCanceled}
	slices.Sort(got)
	if !slices.Equal(got, want) {
		t.Fatalf("codes = %v, contract declares %v", got, want)
	}
}

func TestVerifyContractCases(t *testing.T) {
	dir := verifyContractDir(t)
	data, err := os.ReadFile(filepath.Join(dir, "cases.json"))
	if err != nil {
		t.Fatal(err)
	}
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
	if err := json.Unmarshal(data, &cases); err != nil {
		t.Fatal(err)
	}
	request, result := verifyDefinition(t, dir, "Request"), verifyDefinition(t, dir, "Result")
	if len(cases.Request) == 0 || len(cases.Result) == 0 {
		t.Fatal("no cases")
	}
	for _, c := range cases.Request {
		schemaErr := request.Validate(c.Request)
		var decoded contentverify.Request
		decoder := json.NewDecoder(bytes.NewReader(c.Request))
		decoder.DisallowUnknownFields()
		decodeErr := decoder.Decode(&decoded)
		var validateErr error
		if decodeErr == nil {
			validateErr = ValidateVerifyRequest(decoded)
		}
		if c.Code == nil {
			if schemaErr != nil || decodeErr != nil || validateErr != nil {
				t.Errorf("%s: valid request rejected: schema=%v decode=%v validate=%v", c.Name, schemaErr, decodeErr, validateErr)
			}
			continue
		}
		if schemaErr == nil && decodeErr == nil && validateErr == nil {
			t.Errorf("%s: accepted, but the case says it fails with %s", c.Name, *c.Code)
		}
		if schemaErr == nil && c.Name != "unknown-field" && c.Name != "empty-engine" {
			// The schema states every bound a request has, except that a decoder refuses unknown fields
			// (the schema does too, through additionalProperties) and an empty engine reads as absent.
			t.Errorf("%s: the schema accepts a request the case says fails with %s", c.Name, *c.Code)
		}
		var failure *VerifyError
		if validateErr != nil && (!errors.As(validateErr, &failure) || failure.Code != *c.Code) {
			t.Errorf("%s: validation failed with %v, want code %s", c.Name, validateErr, *c.Code)
		}
	}
	for _, c := range cases.Result {
		if err := result.Validate(c.Result); err != nil {
			t.Errorf("%s: %v", c.Name, err)
		}
		var decoded contentverify.Result
		decoder := json.NewDecoder(bytes.NewReader(c.Result))
		decoder.DisallowUnknownFields()
		if err := decoder.Decode(&decoded); err != nil {
			t.Errorf("%s: %v", c.Name, err)
		}
		if resultToExitCode(decoded.Verdict) < 0 {
			t.Errorf("%s: no exit code", c.Name)
		}
	}
}

// Verify returns a result the schema accepts, and fails with the declared codes.
func TestVerifyResultsAndFailuresFollowTheContract(t *testing.T) {
	dir := verifyContractDir(t)
	result := verifyDefinition(t, dir, "Result")
	// Without an installed evaluator nothing can be checked: unavailable, not a verdict.
	t.Setenv("EXT_HOME", t.TempDir())
	file := filepath.Join(t.TempDir(), "x.wasm")
	if err := os.WriteFile(file, []byte("payload"), 0o600); err != nil {
		t.Fatal(err)
	}
	_, err := Verify(t.Context(), contentverify.Request{File: file, TimeoutMs: 1000})
	var failure *VerifyError
	if !errors.As(err, &failure) || failure.Code != contentverify.CodeUnavailable {
		t.Fatalf("no evaluator: %v", err)
	}
	_, err = Verify(t.Context(), contentverify.Request{File: filepath.Join(t.TempDir(), "missing.wasm"), TimeoutMs: 1000})
	if !errors.As(err, &failure) || failure.Code != contentverify.CodeInvalid {
		t.Fatalf("missing file: %v", err)
	}
	_, err = Verify(t.Context(), contentverify.Request{File: "relative.wasm", TimeoutMs: 1000})
	if !errors.As(err, &failure) || failure.Code != contentverify.CodeInvalid {
		t.Fatalf("relative file: %v", err)
	}
	// A verdict the verify tests produce validates against the result definition.
	sample, _ := json.Marshal(contentverify.Result{Verdict: contentverify.VerdictPASS, File: file, Sha256: "239f59ed55e7" + string(bytes.Repeat([]byte("0"), 52))})
	if err := result.Validate(sample); err != nil {
		t.Fatal(err)
	}
}
