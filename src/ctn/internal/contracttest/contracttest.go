// Package contracttest holds ctn's Go types to a contract in tests/fixtures: its
// operations, its schema and its cases. Only tests import it.
package contracttest

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"slices"
	"strings"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/validate/jsonschema"
	"github.com/webong/ext/src/ctn/internal/envelope"
)

// Type binds a definition of the schema to the Go type that carries it.
type Type struct {
	Go reflect.Type
	// Validate checks a value against the rules of the definition. Nil when the
	// implementation checks none, so only the schema refuses an invalid case.
	Validate func(any) error
}

// Of is the binding of a type whose rules, if any, are its Validate method.
func Of[T any]() Type {
	bound := Type{Go: reflect.TypeFor[T]()}
	if bound.Go.Implements(reflect.TypeFor[interface{ Validate() error }]()) {
		bound.Validate = func(v any) error { return v.(interface{ Validate() error }).Validate() }
	}
	return bound
}

// With is the binding of a type whose rules are validate.
func With[T any](validate func(T) error) Type {
	return Type{Go: reflect.TypeFor[T](), Validate: func(v any) error { return validate(v.(T)) }}
}

// Dir finds a directory of tests/fixtures. The test is skipped outside the repository.
func Dir(t *testing.T, path ...string) string {
	t.Helper()
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		candidate := filepath.Join(append([]string{dir, "tests", "fixtures"}, path...)...)
		if _, err := os.Stat(candidate); err == nil {
			return candidate
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skipf("tests/fixtures/%s is only in the repository", strings.Join(path, "/"))
		}
		dir = parent
	}
}

func read(t *testing.T, path string, into any) {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(data, into); err != nil {
		t.Fatalf("%s: %v", path, err)
	}
}

// Errors returns the codes the contract in dir declares.
func Errors(t *testing.T, dir string) []string {
	t.Helper()
	var contract struct {
		Errors []string `json:"errors"`
	}
	read(t, filepath.Join(dir, "contract.json"), &contract)
	return contract.Errors
}

// Check holds an implementation to the contract in dir. protocol is the name and
// version it declares ("ext.intelligence.tensor/v1") and operations are its operations, in
// order. types binds every definition that is an object or an array.
func Check(t *testing.T, dir, protocol string, operations []plugin.Operation, types map[string]Type) {
	t.Helper()
	var contract struct {
		Contract   string `json:"contract"`
		Version    string `json:"version"`
		Envelope   string `json:"envelope"`
		Operations []struct{ Name, Verb, Request, Result string }
	}
	read(t, filepath.Join(dir, "contract.json"), &contract)
	if name := contract.Contract + "/" + contract.Version; name != protocol {
		t.Errorf("the contract is %s, ctn declares %s", name, protocol)
	}
	if contract.Envelope != envelope.Version {
		t.Errorf("the envelope is %q, ctn uses %s", contract.Envelope, envelope.Version)
	}
	var want, got []string
	for _, operation := range operations {
		got = append(got, envelope.Verb(operation)+" "+operation.Name)
	}
	for _, operation := range contract.Operations {
		want = append(want, operation.Verb+" "+operation.Name)
		for _, name := range []string{operation.Request, operation.Result} {
			if _, bound := types[name]; !bound {
				t.Errorf("%s: %s is not bound to a Go type", operation.Name, name)
			}
		}
	}
	if !slices.Equal(got, want) {
		t.Errorf("operations are %v, the contract has %v", got, want)
	}

	var document struct {
		Defs map[string]json.RawMessage `json:"$defs"`
	}
	read(t, filepath.Join(dir, "schema.json"), &document)
	schemas := map[string]*jsonschema.Schema{}
	for name, definition := range document.Defs {
		wrapped, err := json.Marshal(map[string]any{"$ref": "#/$defs/" + name, "$defs": document.Defs})
		if err != nil {
			t.Fatal(err)
		}
		if schemas[name], err = jsonschema.Compile(wrapped); err != nil {
			t.Fatalf("schema %s: %v", name, err)
		}
		checkFields(t, name, definition, types)
	}

	var suite struct {
		Cases []struct {
			Name       string          `json:"name"`
			Definition string          `json:"definition"`
			Value      json.RawMessage `json:"value"`
			Valid      bool            `json:"valid"`
			Rule       bool            `json:"rule"`
		} `json:"cases"`
		Envelopes []struct {
			Name      string          `json:"name"`
			Operation string          `json:"operation"`
			Kind      string          `json:"kind"`
			Envelope  json.RawMessage `json:"envelope"`
			Valid     bool            `json:"valid"`
		} `json:"envelopes"`
	}
	read(t, filepath.Join(dir, "cases.json"), &suite)
	if len(suite.Cases) == 0 || len(suite.Envelopes) == 0 {
		t.Fatal("no cases")
	}
	name, version, _ := strings.Cut(protocol, "/")
	for _, c := range suite.Envelopes {
		t.Run(c.Operation+" "+c.Kind+"/"+c.Name, func(t *testing.T) {
			i := slices.IndexFunc(operations, func(o plugin.Operation) bool { return o.Name == c.Operation })
			if i < 0 {
				t.Fatalf("no operation %s", c.Operation)
			}
			data, err := openEnvelope(c.Kind, c.Envelope, plugin.ContractRef{Name: name, Version: version}, operations[i])
			if (err == nil) != c.Valid {
				t.Fatalf("ctn: %v", err)
			}
			if !c.Valid {
				return
			}
			definition := contract.Operations[i].Request
			if c.Kind == "response" {
				definition = contract.Operations[i].Result
			}
			if err := schemas[definition].Validate(data); err != nil {
				t.Errorf("data: %v", err)
			}
			engine, err := pledge.Default()
			if err != nil {
				t.Fatal(err)
			}
			input, err := json.Marshal(map[string]any{"kind": c.Kind, "envelope": c.Envelope})
			if err != nil {
				t.Fatal(err)
			}
			if _, err := engine.EngineCall("envelope.validate", input); err != nil {
				t.Errorf("the engine refuses it: %v", err)
			}
		})
	}
	for _, c := range suite.Cases {
		t.Run(c.Definition+"/"+c.Name, func(t *testing.T) {
			schema, bound := schemas[c.Definition], types[c.Definition]
			if schema == nil || bound.Go == nil {
				t.Fatalf("%s has no schema or no Go type", c.Definition)
			}
			schemaErr := schema.Validate(c.Value)
			if (schemaErr == nil) != (c.Valid || c.Rule) {
				t.Errorf("schema: %v", schemaErr)
			}
			value := reflect.New(bound.Go)
			decoder := json.NewDecoder(bytes.NewReader(c.Value))
			decoder.DisallowUnknownFields()
			err := decoder.Decode(value.Interface())
			if err == nil && bound.Validate != nil {
				err = bound.Validate(value.Elem().Interface())
			}
			if !c.Valid {
				if err == nil && (c.Rule || bound.Validate != nil) {
					t.Error("ctn accepts it")
				}
				return
			}
			if err != nil {
				t.Fatalf("ctn refuses it: %v", err)
			}
			// What ctn sends is what the contract allows.
			encoded, err := json.Marshal(value.Interface())
			if err != nil {
				t.Fatal(err)
			}
			if err := schema.Validate(encoded); err != nil {
				t.Errorf("ctn encodes it as %s: %v", encoded, err)
			}
		})
	}
}

// openEnvelope returns the data of an envelope ctn accepts for the operation.
func openEnvelope(kind string, raw json.RawMessage, contract plugin.ContractRef, operation plugin.Operation) (json.RawMessage, error) {
	if kind == "request" {
		var request envelope.Request[json.RawMessage]
		if err := plugin.Decode(raw, &request); err != nil {
			return nil, err
		}
		if err := request.Check(contract, operation); err != nil {
			return nil, err
		}
		return *request.Data, nil
	}
	var response envelope.Response[json.RawMessage]
	if err := plugin.Decode(raw, &response); err != nil {
		return nil, err
	}
	if err := response.Check(operation); err != nil {
		return nil, err
	}
	return *response.Data, nil
}

// checkFields compares a definition's properties with the Go type's JSON fields.
func checkFields(t *testing.T, name string, definition json.RawMessage, types map[string]Type) {
	t.Helper()
	var node struct {
		Type       string                     `json:"type"`
		Properties map[string]json.RawMessage `json:"properties"`
	}
	if err := json.Unmarshal(definition, &node); err != nil {
		t.Fatal(err)
	}
	if node.Type != "object" && node.Type != "array" {
		return
	}
	bound, ok := types[name]
	if !ok {
		t.Errorf("%s is not bound to a Go type", name)
		return
	}
	if node.Type == "array" {
		return
	}
	var want, got []string
	for property := range node.Properties {
		want = append(want, property)
	}
	for i := range bound.Go.NumField() {
		tag, _, _ := strings.Cut(bound.Go.Field(i).Tag.Get("json"), ",")
		got = append(got, tag)
	}
	slices.Sort(want)
	slices.Sort(got)
	if !slices.Equal(got, want) {
		t.Errorf("%s has the fields %v, %s has %v", name, want, bound.Go, got)
	}
}
