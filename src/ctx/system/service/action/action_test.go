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
			switch tc.Kind {
			case "prepare":
				value = &Prepare{}
			case "plan":
				value = &Plan{}
			case "invocation":
				value = &Invocation{}
			case "execution":
				value = &Execution{}
			case "verification":
				value = &Verification{}
			default:
				t.Fatal(tc.Kind)
			}
			if err := Decode(tc.Input, value); (err == nil) != tc.Valid {
				t.Fatalf("valid=%v: %v", tc.Valid, err)
			}
		})
	}
	if !fixtures.Verification.Satisfied(fixtures.Plan) {
		t.Fatal("complete matching evidence refused")
	}
	fixtures.Verification.Inventory.Scopes[0].Coverage.State = "partial"
	if fixtures.Verification.Satisfied(fixtures.Plan) {
		t.Fatal("partial evidence cannot resolve an action")
	}
	fixtures.Verification.Inventory.Scopes[0].Coverage.State = "complete"
	fixtures.Verification.Inventory.Installations[0].Version = "wrong"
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
	removed.Inventory.Scopes[0].Coverage.State = "partial"
	if removed.Satisfied(plan) {
		t.Fatal("partial evidence cannot prove a removal")
	}
	removed.Inventory.Scopes[0].Coverage.State = "complete"
	removed.Inventory.Installations[0].Version = plan.Expected.Version
	if removed.Satisfied(plan) {
		t.Fatal("a removal was accepted while the installation remains")
	}
}
func TestAmbiguousJSON(t *testing.T) {
	for _, data := range []string{`{"apiVersion":"ext.action/v1","apiVersion":"ext.action/v1"}`, `{} {}`, `{"APIVERSION":"ext.action/v1"}`, `{"intent":{"package":"a","package":"b"}}`} {
		var p Prepare
		if Decode([]byte(data), &p) == nil {
			t.Fatal(data)
		}
	}
}
