package content

import (
	"bufio"
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
)

const emptyGrantReport = `{"boundary":"runtime","driver":"fixture","grant":{},"enforced":["filesystem","network.none","process","devices","environment","lifecycle.fresh"]}`

func TestAdmissionReportLeavesGuestOutputOnTheStream(t *testing.T) {
	reader := bufio.NewReader(strings.NewReader(emptyGrantReport + "\nguest output"))
	got, err := ReadAdmissionReport(reader)
	if err != nil || !got.Sandboxed() || got.Grant.HostAccess() || got.Driver != "fixture" {
		t.Fatalf("report = %+v, %v", got, err)
	}
	output, err := io.ReadAll(reader)
	if err != nil || string(output) != "guest output" {
		t.Fatalf("output = %q, %v", output, err)
	}
}

func TestReadAdmissionReportRejectsInvalidFrames(t *testing.T) {
	for _, tt := range []struct {
		name, line string
		want       error
	}{
		{"missing", "", io.EOF},
		{"partial", "{", ErrMalformedReport},
		{"oversized", strings.Repeat(" ", maxAdmissionReportBytes) + "\n", ErrMalformedReport},
		{"missing grant", `{"boundary":"runtime","enforced":[]}` + "\n", ErrMalformedReport},
		{"null grant", `{"boundary":"runtime","grant":null,"enforced":[]}` + "\n", ErrMalformedReport},
		{"unknown field", `{"boundary":"runtime","grant":{"gpu":true},"enforced":[]}` + "\n", ErrMalformedReport},
		{"trailing JSON", `{"boundary":"runtime","grant":{},"enforced":[]} {}` + "\n", ErrMalformedReport},
		{"contradictory grant", `{"boundary":"runtime","grant":{"process":{"children":true,"Children":false}},"enforced":["filesystem","network.none","process","devices","environment","lifecycle.fresh"]}` + "\n", ErrMalformedReport},
	} {
		t.Run(tt.name, func(t *testing.T) {
			if _, err := ReadAdmissionReport(bufio.NewReader(strings.NewReader(tt.line))); !errors.Is(err, tt.want) {
				t.Fatalf("ReadAdmissionReport = %v, want %v", err, tt.want)
			}
		})
	}
}

// TestAdmissionFixtures holds CTN's reader to the sandbox contract's fixtures,
// which CTO's implementation runs too. CTN never admits a report the contract
// calls invalid or not sandboxed; of the sandboxed ones it admits only those
// whose grant gives no host access.
func TestAdmissionFixtures(t *testing.T) {
	path := contractFixtures(t)
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	var cases struct {
		Report []struct {
			Name   string          `json:"name"`
			Report json.RawMessage `json:"report"`
			Code   *string         `json:"code"`
		} `json:"report"`
		Sandboxed []struct {
			Name      string          `json:"name"`
			Report    json.RawMessage `json:"report"`
			Sandboxed bool            `json:"sandboxed"`
		} `json:"sandboxed"`
	}
	if err := json.Unmarshal(data, &cases); err != nil {
		t.Fatal(err)
	}
	if len(cases.Report) == 0 || len(cases.Sandboxed) == 0 {
		t.Fatal("no report fixtures")
	}
	read := func(raw json.RawMessage) (SandboxReport, error) {
		return ReadAdmissionReport(bufio.NewReader(strings.NewReader(string(raw) + "\n")))
	}
	for _, c := range cases.Report {
		_, err := read(c.Report)
		if (c.Code == nil) != (err == nil) {
			t.Errorf("report %s: err = %v, fixture code %v", c.Name, err, c.Code)
		}
	}
	admitted := []string{}
	for _, c := range cases.Sandboxed {
		report, err := read(c.Report)
		sandboxed := err == nil && report.Sandboxed()
		if sandboxed != c.Sandboxed {
			t.Errorf("sandboxed %s = %v (%v), fixture %v", c.Name, sandboxed, err, c.Sandboxed)
		}
		if sandboxed && !report.Grant.HostAccess() {
			admitted = append(admitted, c.Name)
		}
	}
	if !slices.Equal(admitted, []string{"confined-all-enforced"}) {
		t.Errorf("admitted %v", admitted)
	}
}

// contractFixtures finds the sandbox contract's fixtures in the repository, and
// skips when the module is tested outside it.
func contractFixtures(t *testing.T) string {
	t.Helper()
	dir, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	for {
		candidate := filepath.Join(dir, "src", "cto", "sandbox", "testdata", "v1", "cases.json")
		if _, err := os.Stat(candidate); err == nil {
			return candidate
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			t.Skip("sandbox contract fixtures are only in the repository")
		}
		dir = parent
	}
}
