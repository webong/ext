package appleevent

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

func TestSharedValues(t *testing.T) {
	root, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		if _, err := os.Stat(filepath.Join(root, "go.work")); err == nil {
			break
		}
		next := filepath.Dir(root)
		if next == root {
			t.Skip("shared fixtures require the repository")
		}
		root = next
	}
	data, err := os.ReadFile(filepath.Join(root, "tests/fixtures/system/appleevent/v1/values.json"))
	if err != nil {
		t.Fatal(err)
	}
	var fixtures struct {
		Cases []struct {
			Name  string          `json:"name"`
			Value json.RawMessage `json:"value"`
			Valid bool            `json:"valid"`
		} `json:"cases"`
	}
	if err := json.Unmarshal(data, &fixtures); err != nil {
		t.Fatal(err)
	}
	for _, item := range fixtures.Cases {
		t.Run(item.Name, func(t *testing.T) {
			var value Value
			err := json.Unmarshal(item.Value, &value)
			if (err == nil) != item.Valid {
				t.Fatalf("decode: %v; want valid=%v", err, item.Valid)
			}
		})
	}
}
