package inventory

import (
	"encoding/json"
	"errors"
	"fmt"
	"reflect"
	"strings"
	"testing"

	"github.com/webong/ext/src/ctx/system/internal/fixtures"
)

type cases struct {
	Version int    `json:"version"`
	Area    string `json:"area"`
	About   string `json:"about"`
	Limits  struct {
		ReportBytes             int `json:"report_bytes"`
		Scopes                  int `json:"scopes"`
		Installations           int `json:"installations"`
		Instances               int `json:"instances"`
		ProgramsPerInstallation int `json:"programs_per_installation"`
		FieldBytes              int `json:"field_bytes"`
		TimeoutSeconds          int `json:"timeout_seconds"`
	} `json:"limits"`
	ScopeKinds     []string `json:"scope_kinds"`
	InstanceStates []string `json:"instance_states"`
	Reports        []struct {
		Name   string          `json:"name"`
		Report json.RawMessage `json:"report"`
		Code   *string         `json:"code"`
	} `json:"reports"`
	Keys []struct {
		Name      string `json:"name"`
		Kind      string `json:"kind"`
		Installer string `json:"installer"`
		Scope     string `json:"scope"`
		ID        string `json:"id"`
		Key       string `json:"key"`
	} `json:"keys"`
	Publication []struct {
		Name  string `json:"name"`
		Steps []struct {
			Report  json.RawMessage `json:"report"`
			Failed  string          `json:"failed"`
			Code    *string         `json:"code"`
			State   Stored          `json:"state"`
			Removed Removed         `json:"removed"`
		} `json:"steps"`
	} `json:"publication"`
}

func load(t *testing.T) cases {
	t.Helper()
	var c cases
	fixtures.Load(t, "inventory", 1, &c)
	return c
}

func TestFixtureLimits(t *testing.T) {
	c := load(t)
	got := []int{c.Limits.ReportBytes, c.Limits.Scopes, c.Limits.Installations, c.Limits.Instances, c.Limits.ProgramsPerInstallation, c.Limits.FieldBytes, c.Limits.TimeoutSeconds}
	want := []int{MaxReportBytes, MaxScopes, MaxInstallations, MaxInstances, MaxPrograms, MaxFieldBytes, int(Timeout.Seconds())}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("limits %v, want %v", got, want)
	}
	if !reflect.DeepEqual(c.ScopeKinds, []string{ScopeSystem, ScopeUser, ScopeProject, ScopeEnvironment}) {
		t.Fatalf("scope kinds %v", c.ScopeKinds)
	}
	if !reflect.DeepEqual(c.InstanceStates, []string{InstanceRunning, InstancePaused, InstanceStopped, InstanceUnknown}) {
		t.Fatalf("instance states %v", c.InstanceStates)
	}
}

func TestFixtureReports(t *testing.T) {
	c := load(t)
	codes := fixtures.Codes(t)
	for _, tc := range c.Reports {
		t.Run(tc.Name, func(t *testing.T) {
			_, err := Decode(tc.Report)
			expect(t, codes, tc.Code, err)
		})
	}
}

func TestFixtureKeys(t *testing.T) {
	seen := map[string]string{}
	for _, tc := range load(t).Keys {
		var got string
		switch tc.Kind {
		case "installation":
			got = InstallationKey(tc.Installer, tc.Scope, tc.ID)
		case "instance":
			got = InstanceKey(tc.Installer, tc.Scope, tc.ID)
		case "scope":
			got = ScopeKey(tc.Installer, tc.Scope)
		default:
			t.Fatalf("%s: kind %q", tc.Name, tc.Kind)
		}
		if got != tc.Key {
			t.Errorf("%s: key %s, want %s", tc.Name, got, tc.Key)
		}
		if other, dup := seen[got]; dup {
			t.Errorf("%s and %s share a key", tc.Name, other)
		}
		seen[got] = tc.Name
	}
}

func TestFixturePublication(t *testing.T) {
	codes := fixtures.Codes(t)
	for _, tc := range load(t).Publication {
		t.Run(tc.Name, func(t *testing.T) {
			stored := Stored{Scopes: map[string]StoredScope{}}
			for i, step := range tc.Steps {
				var removed Removed
				var err error
				if step.Failed != "" {
					err = failure(step.Failed)
				} else {
					var report Report
					if report, err = Decode(step.Report); err == nil {
						stored, removed = Merge(stored, report)
					}
				}
				if step.Code == nil && err != nil || step.Code != nil && err == nil {
					t.Fatalf("step %d: error %v, want code %v", i, err, step.Code)
				}
				if step.Code != nil {
					if !codes[*step.Code] {
						t.Fatalf("step %d: code %q is not in codes.json", i, *step.Code)
					}
					if got := failureCode(err); got != *step.Code {
						t.Fatalf("step %d: code %q, want %q", i, got, *step.Code)
					}
				}
				if !sameStored(stored, step.State) {
					t.Fatalf("step %d: state %s, want %s", i, show(stored), show(step.State))
				}
				if !reflect.DeepEqual(normal(removed), normal(step.Removed)) {
					t.Fatalf("step %d: removed %s, want %s", i, show(removed), show(step.Removed))
				}
			}
		})
	}
}

func TestOversizedReports(t *testing.T) {
	big := make([]byte, MaxReportBytes+1)
	if _, err := Decode(big); Code(err) != "too_large" {
		t.Fatalf("oversized bytes: %v", err)
	}
	scopes := make([]string, MaxScopes+1)
	for i := range scopes {
		scopes[i] = fmt.Sprintf(`{"id":"s%d","kind":"user","coverage":{"state":"complete"},"observed_at":"2026-12-03T10:00:00Z"}`, i)
	}
	report := `{"version":1,"scopes":[` + strings.Join(scopes, ",") + `]}`
	if _, err := Decode([]byte(report)); Code(err) != "too_large" {
		t.Fatalf("too many scopes: %v", err)
	}
	programs := make([]string, MaxPrograms+1)
	for i := range programs {
		programs[i] = fmt.Sprintf(`"/bin/p%d"`, i)
	}
	report = `{"version":1,"scopes":[{"id":"s","kind":"user","coverage":{"state":"complete"},"observed_at":"2026-12-03T10:00:00Z"}],` +
		`"installations":[{"id":"a","scope":"s","kind":"k","package":"a","programs":[` + strings.Join(programs, ",") + `]}]}`
	if _, err := Decode([]byte(report)); Code(err) != "too_large" {
		t.Fatalf("too many programs: %v", err)
	}
	long := strings.Repeat("a", MaxFieldBytes+1)
	report = `{"version":1,"scopes":[{"id":"` + long + `","kind":"user","coverage":{"state":"complete"},"observed_at":"2026-12-03T10:00:00Z"}]}`
	if _, err := Decode([]byte(report)); Code(err) != "invalid" {
		t.Fatalf("long field: %v", err)
	}
}

var errTimeout = errors.New("inventory: installer timed out")

func failure(code string) error {
	if code == "timeout" {
		return errTimeout
	}
	return fmt.Errorf("unknown failure %q", code)
}

func failureCode(err error) string {
	if errors.Is(err, errTimeout) {
		return "timeout"
	}
	return Code(err)
}

func expect(t *testing.T, codes map[string]bool, want *string, err error) {
	t.Helper()
	if want == nil {
		if err != nil {
			t.Fatalf("rejected: %v", err)
		}
		return
	}
	if !codes[*want] {
		t.Fatalf("code %q is not in codes.json", *want)
	}
	if err == nil {
		t.Fatalf("accepted, want %s", *want)
	}
	if got := Code(err); got != *want {
		t.Fatalf("code %q (%v), want %s", got, err, *want)
	}
}

func sameStored(a, b Stored) bool {
	if len(a.Scopes) != len(b.Scopes) {
		return false
	}
	for id, x := range a.Scopes {
		y, ok := b.Scopes[id]
		if !ok || x.Coverage != y.Coverage || x.ObservedAt != y.ObservedAt {
			return false
		}
		if len(x.Installations) != len(y.Installations) || len(x.Instances) != len(y.Instances) {
			return false
		}
		for k, v := range x.Installations {
			if w, ok := y.Installations[k]; !ok || w != v {
				return false
			}
		}
		for i := range x.Instances {
			if x.Instances[i] != y.Instances[i] {
				return false
			}
		}
	}
	return true
}

func normal(r Removed) Removed {
	if len(r.Scopes) == 0 {
		r.Scopes = nil
	}
	if len(r.Installations) == 0 {
		r.Installations = nil
	}
	if len(r.Instances) == 0 {
		r.Instances = nil
	}
	return r
}

func show(v any) string {
	data, _ := json.Marshal(v)
	return string(data)
}
