package pointer

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

func TestSharedBounds(t *testing.T) {
	root, _ := os.Getwd()
	for {
		if _, err := os.Stat(filepath.Join(root, "go.work")); err == nil {
			break
		}
		next := filepath.Dir(root)
		if next == root {
			t.Skip("repository fixtures unavailable")
		}
		root = next
	}
	data, err := os.ReadFile(filepath.Join(root, "tests/fixtures/system/pointer/v1/cases.json"))
	if err != nil {
		t.Fatal(err)
	}
	var cases struct {
		Points []struct {
			Name                string
			Width, Height, X, Y int
			Valid               bool
		}
		Leases, Scroll []struct {
			Value int
			Valid bool
		}
	}
	if err := json.Unmarshal(data, &cases); err != nil {
		t.Fatal(err)
	}
	for _, c := range cases.Points {
		if got := ((Point{c.X, c.Y}).Validate(Display{Width: c.Width, Height: c.Height}) == nil); got != c.Valid {
			t.Errorf("%s: valid=%v", c.Name, got)
		}
	}
	for _, c := range cases.Leases {
		if ValidLease(c.Value) != c.Valid {
			t.Errorf("lease %d", c.Value)
		}
	}
	for _, c := range cases.Scroll {
		if ValidScroll(c.Value) != c.Valid {
			t.Errorf("scroll %d", c.Value)
		}
	}
}
