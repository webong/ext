package action

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

func TestFixtures(t *testing.T) {
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	var data []byte
	for {
		data, err = os.ReadFile(filepath.Join(dir, "tests/fixtures/system/action/v1/cases.json"))
		if err == nil {
			break
		}
		next := filepath.Dir(dir)
		if next == dir {
			t.Skip("repository fixtures unavailable")
		}
		dir = next
	}
	var fixtures struct {
		Cases []struct {
			Name, Kind string
			Input      json.RawMessage
			Valid      bool
		}
		Plan         Plan
		Verification Verification
		Remove       struct {
			Plan         Plan
			Verification Verification
		}
	}
	if err = json.Unmarshal(data, &fixtures); err != nil {
		t.Fatal(err)
	}
	for _, tc := range fixtures.Cases {
		t.Run(tc.Name, func(t *testing.T) {
			var value interface{ Validate() error }
			verb := ""
			switch tc.Kind {
			case "plan":
				value = &Plan{}
			case "prepare-request", "execute-request", "verify-request":
				verb, value = tc.Kind[:len(tc.Kind)-len("-request")], &Request{}
			case "prepare-response":
				value = &Prepared{}
			case "execute-response":
				value = &Execution{}
			case "verify-response":
				value = &Verification{}
			default:
				t.Fatal(tc.Kind)
			}
			err := Decode(tc.Input, value)
			// A request is valid only for the verb its kind names.
			if r, ok := value.(*Request); ok && err == nil && r.Verb != verb {
				err = ErrInvalid
			}
			if (err == nil) != tc.Valid {
				t.Fatalf("valid=%v: %v", tc.Valid, err)
			}
		})
	}
	if !fixtures.Verification.Satisfied(fixtures.Plan) {
		t.Fatal("complete matching evidence refused")
	}
	fixtures.Verification.Evidence.Inventory.Scopes[0].Coverage.State = "partial"
	if fixtures.Verification.Satisfied(fixtures.Plan) {
		t.Fatal("partial evidence cannot resolve an action")
	}
	fixtures.Verification.Evidence.Inventory.Scopes[0].Coverage.State = "complete"
	fixtures.Verification.Evidence.Inventory.Installations[0].Version = "wrong"
	if fixtures.Verification.Satisfied(fixtures.Plan) {
		t.Fatal("wrong version accepted")
	}

	// A removal is proven by the exact installation's absence from a complete scope.
	removed, plan := fixtures.Remove.Verification, fixtures.Remove.Plan
	if err := plan.Validate(); err != nil {
		t.Fatal(err)
	}
	if !removed.Satisfied(plan) {
		t.Fatal("complete evidence without the removed version refused")
	}
	removed.Evidence.Inventory.Scopes[0].Coverage.State = "partial"
	if removed.Satisfied(plan) {
		t.Fatal("partial evidence cannot prove a removal")
	}
	removed.Evidence.Inventory.Scopes[0].Coverage.State = "complete"
	removed.Evidence.Inventory.Installations[0].Version = plan.Expected.Version
	if removed.Satisfied(plan) {
		t.Fatal("a removal was accepted while the installation remains")
	}
}
func TestAmbiguousJSON(t *testing.T) {
	for _, data := range []string{`{"apiVersion":"ext.io/v1","apiVersion":"ext.io/v1"}`, `{} {}`, `{"APIVERSION":"ext.io/v1"}`, `{"data":{"package":"a","package":"b"}}`} {
		var p Request
		if Decode([]byte(data), &p) == nil {
			t.Fatal(data)
		}
	}
}
