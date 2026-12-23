package plugin

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

func TestPrivilegeFixtures(t *testing.T) {
	path := filepath.Join("..", "..", "..", "..", "lib", "pledge", "testdata", "v1", "privilege-cases.json")
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("read %s: %v", path, err)
	}
	var suite struct {
		Descriptors []struct {
			Name       string `json:"name"`
			Valid      bool   `json:"valid"`
			Descriptor string `json:"descriptor"`
		} `json:"descriptors"`
		Handshakes []struct {
			Name     string `json:"name"`
			Match    bool   `json:"match"`
			Selected string `json:"selected"`
			Actual   string `json:"actual"`
		} `json:"handshakes"`
	}
	if err := json.Unmarshal(data, &suite); err != nil {
		t.Fatal(err)
	}
	if len(suite.Descriptors) == 0 || len(suite.Handshakes) == 0 {
		t.Fatal("empty privilege fixture suite")
	}
	for _, tc := range suite.Descriptors {
		t.Run("descriptor/"+tc.Name, func(t *testing.T) {
			var d Descriptor
			err := Decode([]byte(tc.Descriptor), &d)
			if err == nil {
				err = d.Validate()
			}
			if (err == nil) != tc.Valid {
				t.Fatalf("got err=%v, want valid=%v", err, tc.Valid)
			}
		})
	}
	for _, tc := range suite.Handshakes {
		t.Run("handshake/"+tc.Name, func(t *testing.T) {
			var sel, act Descriptor
			if err := Decode([]byte(tc.Selected), &sel); err != nil {
				t.Fatal(err)
			}
			if err := Decode([]byte(tc.Actual), &act); err != nil {
				t.Fatal(err)
			}
			err := MatchHandshake(sel, act)
			if (err == nil) != tc.Match {
				t.Fatalf("got err=%v, want match=%v", err, tc.Match)
			}
		})
	}
}
