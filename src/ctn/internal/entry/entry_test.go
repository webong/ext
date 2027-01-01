package entry

import (
	"bytes"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"reflect"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
)

func TestMainIsTheCommand(t *testing.T) {
	t.Setenv("EXT_COMMAND_ADDR", "")
	t.Setenv("EXT_COMMAND_TOKEN", "")
	var out, errOut bytes.Buffer
	if code := Main([]string{"--version"}, &out, &errOut); code != 0 {
		t.Fatalf("exit code %d, stderr %q", code, errOut.String())
	}
	if out.Len() == 0 {
		t.Fatal("--version wrote nothing to stdout")
	}
}

func TestHostedNeedsAConnection(t *testing.T) {
	t.Setenv("EXT_COMMAND_ADDR", "127.0.0.1:1")
	t.Setenv("EXT_COMMAND_TOKEN", "")
	var out, errOut bytes.Buffer
	if code := Main([]string{"--version"}, &out, &errOut); code != 1 {
		t.Fatalf("a guest without a token exited %d, want 1", code)
	}
	if out.Len() != 0 {
		t.Fatalf("a guest wrote to stdout: %q", out.String())
	}
}

// The guest declares what src/ctn/package.json seals into the package manifest; the handshake
// refuses a guest that differs.
func TestDescriptorIsThePackageDeclaration(t *testing.T) {
	data, err := os.ReadFile(filepath.Join("..", "..", "package.json"))
	if err != nil {
		t.Fatal(err)
	}
	var declared struct {
		Contracts []any `json:"contracts"`
		Reverse   []any `json:"reverse"`
	}
	if err := json.Unmarshal(data, &declared); err != nil {
		t.Fatal(err)
	}
	d := descriptor()
	for name, pair := range map[string][2]any{"contracts": {d.Contracts, declared.Contracts}, "reverse": {d.Reverse, declared.Reverse}} {
		raw, err := json.Marshal(pair[0])
		if err != nil {
			t.Fatal(err)
		}
		var got any
		if err := json.Unmarshal(raw, &got); err != nil {
			t.Fatal(err)
		}
		if !reflect.DeepEqual(got, pair[1]) {
			t.Errorf("%s: guest declares %s, package.json declares %v", name, raw, pair[1])
		}
	}
}

func TestVerifyServesTheContractsErrorCodes(t *testing.T) {
	t.Setenv("EXT_HOME", t.TempDir())
	file := filepath.Join(t.TempDir(), "x.wasm")
	if err := os.WriteFile(file, []byte("payload"), 0o600); err != nil {
		t.Fatal(err)
	}
	quoted, err := json.Marshal(file)
	if err != nil {
		t.Fatal(err)
	}
	in := func(data string) string {
		return `{"apiVersion":"ext.io/v1","kind":"request","verb":"verify","capability":"ext.content.verify/v1","data":` + data + `}`
	}
	for name, test := range map[string]struct{ payload, code string }{
		"malformed":     {`{"file":`, "invalid"},
		"unknown field": {in(`{"file":"/x.wasm","timeoutMs":1000,"args":[]}`), "invalid"},
		"relative":      {in(`{"file":"x.wasm","timeoutMs":1000}`), "invalid"},
		"unreadable":    {in(`{"file":"/nonexistent/x.wasm","timeoutMs":1000}`), "invalid"},
		"no evaluator":  {in(`{"file":` + string(quoted) + `,"timeoutMs":1000}`), "unavailable"},
		"no envelope":   {`{"file":` + string(quoted) + `,"timeoutMs":1000}`, "invalid"},
		"no data":       {in("null"), "invalid"},
	} {
		_, err := verify(t.Context(), json.RawMessage(test.payload))
		var remote *pledge.RemoteError
		if !errors.As(err, &remote) || remote.Code != test.code {
			t.Errorf("%s: %v, want code %s", name, err, test.code)
		}
	}
}
