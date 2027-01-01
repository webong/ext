package jsonschema

import (
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// The cases of ext.system.terminal/v1 against its schema. The guests run them (scripts/terminal-cases.py);
// this holds the schema, which hosts make their types from, to what the guests accept and refuse.
func TestTerminalSchemaFixtures(t *testing.T) {
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	root := ""
	for root == "" {
		if candidate := filepath.Join(dir, "tests", "fixtures", "system", "terminal", "v1"); exists(candidate) {
			root = candidate
		} else if parent := filepath.Dir(dir); parent != dir {
			dir = parent
		} else {
			t.Skip("system/terminal/v1 fixtures are only in the repository")
		}
	}
	read := func(name string, into any) {
		t.Helper()
		raw, err := os.ReadFile(filepath.Join(root, name))
		if err == nil {
			err = json.Unmarshal(raw, into)
		}
		if err != nil {
			t.Fatal(err)
		}
	}
	var doc struct {
		Defs json.RawMessage `json:"$defs"`
	}
	read("schema.json", &doc)
	define := func(name string) *Schema {
		t.Helper()
		wrapped, err := json.Marshal(map[string]any{"$ref": "#/$defs/" + name, "$defs": doc.Defs})
		if err != nil {
			t.Fatal(err)
		}
		s, err := Compile(wrapped)
		if err != nil {
			t.Fatalf("compile %s: %v", name, err)
		}
		return s
	}
	open, input := define("Open"), define("Input")
	define("DescribeRequest")
	define("Description")
	item := define("Item")

	// What a schema cannot say, or says elsewhere.
	beyond := map[string]bool{"a relative program": true}
	var suite struct {
		Open []struct {
			Name, Code string
			Parameters json.RawMessage
		}
		Session []struct {
			Name           string
			Program, Grant map[string]json.RawMessage
			Environment    []string
			Directory      *string
			Size           json.RawMessage
			Code           string
			Steps          []map[string]json.RawMessage
		}
	}
	read("cases.json", &suite)
	if len(suite.Open) < 10 || len(suite.Session) < 10 {
		t.Fatalf("expected at least 10 open and session cases, got %d and %d", len(suite.Open), len(suite.Session))
	}
	for _, tc := range suite.Open {
		wrong := tc.Code == "invalid" && !beyond[tc.Name]
		if err := open.Validate(tc.Parameters); (err != nil) != wrong {
			t.Errorf("open, %s: the schema says %v, and the code is %s", tc.Name, err, tc.Code)
		}
	}
	for _, tc := range suite.Session {
		for system, argv := range tc.Program {
			parameters := map[string]any{"argv": argv, "size": json.RawMessage(`{"columns":80,"rows":24}`)}
			if tc.Size != nil {
				parameters["size"] = tc.Size
			}
			if tc.Environment != nil {
				parameters["environment"] = tc.Environment
			}
			if tc.Directory != nil {
				parameters["directory"] = *tc.Directory
			}
			if grant, ok := tc.Grant[system]; ok {
				parameters["sandbox"] = map[string]any{"grant": grant}
			}
			raw, err := json.Marshal(parameters)
			if err != nil {
				t.Fatal(err)
			}
			if err := open.Validate(raw); err != nil {
				t.Errorf("session, %s on %s: %v", tc.Name, system, err)
			}
		}
		for _, step := range tc.Steps {
			if sent, ok := step["send"]; ok && (input.Validate(sent) == nil) == (tc.Code == "invalid") {
				t.Errorf("session, %s: %s is sent and the code is %q", tc.Name, sent, tc.Code)
			}
		}
	}
	for raw, valid := range map[string]bool{
		`{"started":{"pid":7,"boundary":{"boundary":"process"}}}`: true,
		`{"output":"aGk="}`:             true,
		`{"exit":{}}`:                   true,
		`{"exit":{"code":-1073741510}}`: true,
		`{"exit":{},"output":"aGk="}`:   false,
		`{}`:                            false,
		`{"started":{"pid":7}}`:         false,
	} {
		if err := item.Validate(json.RawMessage(raw)); (err == nil) != valid {
			t.Errorf("item %s: %v", raw, err)
		}
	}
	for raw, valid := range map[string]bool{
		`{"write":"` + strings.Repeat("A", 87384) + `"}`: true,
		`{"write":"` + strings.Repeat("A", 87388) + `"}`: false,
		`{"resize":{"columns":1,"rows":1000}}`:           true,
		`{"resize":{"columns":1}}`:                       false,
	} {
		if err := input.Validate(json.RawMessage(raw)); (err == nil) != valid {
			t.Errorf("input %.40s: %v", raw, err)
		}
	}
}

func exists(path string) bool {
	_, err := os.Stat(path)
	return err == nil
}
