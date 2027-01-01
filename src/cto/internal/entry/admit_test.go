package entry

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"testing"

	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	"github.com/webong/ext/src/cto/internal/sandboxadmission"
	"github.com/webong/ext/src/cto/sandbox"
)

func envelopeCases(t *testing.T) []byte {
	t.Helper()
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		data, err := os.ReadFile(filepath.Join(dir, "tests", "fixtures", "sandbox", "admission", "v1", "cases.json"))
		if err == nil {
			return data
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skip("ext.sandbox.admission/v1 fixtures are only in the repository")
		}
		dir = parent
	}
}

// cto opens the envelopes the contract allows and refuses the others before anything starts.
func TestAdmitFollowsTheEnvelopeCases(t *testing.T) {
	var suite struct {
		Envelopes []struct {
			Name     string          `json:"name"`
			Kind     string          `json:"kind"`
			Envelope json.RawMessage `json:"envelope"`
			Valid    bool            `json:"valid"`
		} `json:"envelopes"`
	}
	if err := json.Unmarshal(envelopeCases(t), &suite); err != nil {
		t.Fatal(err)
	}
	if len(suite.Envelopes) == 0 {
		t.Fatal("no envelope cases")
	}
	for _, c := range suite.Envelopes {
		t.Run(c.Kind+"/"+c.Name, func(t *testing.T) {
			if c.Kind == "response" {
				var response sandboxadmission.ResponseEnvelope[sandbox.AdmissionResult]
				err := pledge.Decode(c.Envelope, &response)
				if err == nil {
					_, err = response.Open(sandboxadmission.OperationRun)
				}
				if (err == nil) != c.Valid {
					t.Fatalf("%v, want valid %v", err, c.Valid)
				}
				return
			}
			// The runner of the cases does not exist, so a valid request gets as far as starting it.
			want := sandboxadmission.CodeInvalid
			if c.Valid {
				want = sandboxadmission.CodeUnavailable
			}
			_, err := admit(t.Context(), c.Envelope)
			var remote *pledge.RemoteError
			if !errors.As(err, &remote) || remote.Code != want {
				t.Fatalf("%v, want code %s", err, want)
			}
		})
	}
	// A field said twice, or under another spelling, is refused, not resolved.
	for name, payload := range map[string]string{
		"two claims":         `{"apiVersion":"ext.io/v1","kind":"request","verb":"execute","capability":"ext.sandbox.admission/v1","claim":"a","claim":"b","data":{}}`,
		"two sets of data":   `{"apiVersion":"ext.io/v1","kind":"request","verb":"execute","capability":"ext.sandbox.admission/v1","claim":"a","data":{},"data":{}}`,
		"something after it": `{"apiVersion":"ext.io/v1","kind":"request","verb":"execute","capability":"ext.sandbox.admission/v1","claim":"a","data":{}} {}`,
	} {
		_, err := admit(t.Context(), json.RawMessage(payload))
		var remote *pledge.RemoteError
		if !errors.As(err, &remote) || remote.Code != sandboxadmission.CodeInvalid {
			t.Errorf("%s: %v", name, err)
		}
	}
}
