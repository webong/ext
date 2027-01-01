package contracttest

import (
	"encoding/json"
	"path/filepath"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
)

// Envelopes holds a generated binding to the envelope cases of the contract in
// dir. open returns the error of reading an envelope of an operation's kind,
// request or response. The engine must accept every envelope the binding does.
func Envelopes(t *testing.T, dir string, open func(operation, kind string, envelope json.RawMessage) error) {
	t.Helper()
	var suite struct {
		Envelopes []struct {
			Name      string          `json:"name"`
			Operation string          `json:"operation"`
			Kind      string          `json:"kind"`
			Envelope  json.RawMessage `json:"envelope"`
			Valid     bool            `json:"valid"`
		} `json:"envelopes"`
	}
	read(t, filepath.Join(dir, "cases.json"), &suite)
	if len(suite.Envelopes) == 0 {
		t.Fatal("no envelope cases")
	}
	engine, err := pledge.Default()
	if err != nil {
		t.Fatal(err)
	}
	for _, c := range suite.Envelopes {
		t.Run(c.Operation+" "+c.Kind+"/"+c.Name, func(t *testing.T) {
			if err := open(c.Operation, c.Kind, c.Envelope); (err == nil) != c.Valid {
				t.Fatalf("the binding: %v, want valid %v", err, c.Valid)
			}
			if !c.Valid {
				return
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
}
