// Package inventory is the contract of an installer adapter's `inventory` operation
// (docs/adr-inventory.md): the report an installer gives of what it has installed, the rules
// that report follows, the graph keys of its records, and how a report changes what CTX has
// stored for that installer. The rules are held to tests/fixtures/system/inventory/v1.
//
// The package only checks and merges data. It runs no installer, touches no ledger and grants
// nothing: an installation it accepts is an observation, never permission to run or change it.
package inventory

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"sort"
	"strings"
	"time"
	"unicode/utf8"

	"github.com/webong/ext/src/ctx/system/internal/capability"
)

// Bounds of one report (tests/fixtures/system/inventory/v1, "limits").
const (
	MaxReportBytes    = 4 << 20
	MaxScopes         = 64
	MaxInstallations  = 20000
	MaxInstances      = 5000
	MaxPrograms       = 256
	MaxFieldBytes     = 1024
	Timeout           = 30 * time.Second
	currentVersion    = 1
	installationLabel = "installation"
	instanceLabel     = "instance"
	scopeLabel        = "scope"
)

// Errors, mapped to the shared codes by Code.
var (
	ErrInvalid  = errors.New("inventory: invalid report")
	ErrTooLarge = errors.New("inventory: report too large")
)

// Code returns the shared error code of err (tests/fixtures/system/codes.json), or "" for nil.
func Code(err error) string {
	switch {
	case err == nil:
		return ""
	case errors.Is(err, ErrTooLarge):
		return "too_large"
	case errors.Is(err, ErrInvalid):
		return "invalid"
	}
	return "io"
}

// Scope kinds.
const (
	ScopeSystem      = "system"
	ScopeUser        = "user"
	ScopeProject     = "project"
	ScopeEnvironment = "environment"
)

// Instance states.
const (
	InstanceRunning = "running"
	InstancePaused  = "paused"
	InstanceStopped = "stopped"
	InstanceUnknown = "unknown"
)

// Report is what an installer adapter prints for `inventory`.
type Report struct {
	Version int `json:"version"`
	// AllScopes says the report lists every scope the installer manages, so a scope it held
	// before and no longer lists is gone, with its records.
	AllScopes     bool           `json:"all_scopes,omitempty"`
	Scopes        []Scope        `json:"scopes"`
	Installations []Installation `json:"installations,omitempty"`
	Instances     []Instance     `json:"instances,omitempty"`
}

// Scope is one place the installer manages: a prefix, a user's home, a virtual environment,
// a container engine. Its coverage says how much of it the installer could see.
type Scope struct {
	ID         string   `json:"id"`
	Kind       string   `json:"kind"`
	Location   string   `json:"location,omitempty"`
	Coverage   Coverage `json:"coverage"`
	ObservedAt string   `json:"observed_at"`
}

// Coverage is a collection status (tests/fixtures/system/capability/v1).
type Coverage struct {
	State  string `json:"state"`
	Reason string `json:"reason,omitempty"`
}

// Installation is one thing the installer put in a scope, under the installer's own name for it.
type Installation struct {
	ID         string          `json:"id"`
	Scope      string          `json:"scope"`
	Kind       string          `json:"kind"`
	Package    string          `json:"package"`
	Version    string          `json:"version,omitempty"`
	Provenance *Provenance     `json:"provenance,omitempty"`
	Programs   []string        `json:"programs,omitempty"`
	Attributes json.RawMessage `json:"attributes,omitempty"`
}

// Provenance says where an installation came from.
type Provenance struct {
	Source    string `json:"source,omitempty"`
	Requested *bool  `json:"requested,omitempty"`
}

// Instance is a running or stopped copy made from an installation, such as a container.
type Instance struct {
	ID           string          `json:"id"`
	Scope        string          `json:"scope"`
	Kind         string          `json:"kind"`
	Installation string          `json:"installation,omitempty"`
	State        string          `json:"state"`
	Attributes   json.RawMessage `json:"attributes,omitempty"`
}

// Decode reads and validates one report. Unknown fields, trailing data and a report over
// MaxReportBytes are rejected.
func Decode(data []byte) (Report, error) {
	if len(data) > MaxReportBytes {
		return Report{}, ErrTooLarge
	}
	decoder := json.NewDecoder(bytes.NewReader(data))
	decoder.DisallowUnknownFields()
	var report Report
	if err := decoder.Decode(&report); err != nil {
		return Report{}, fmt.Errorf("%w: %v", ErrInvalid, err)
	}
	if _, err := decoder.Token(); err != io.EOF {
		return Report{}, fmt.Errorf("%w: trailing data", ErrInvalid)
	}
	if err := report.Validate(); err != nil {
		return Report{}, err
	}
	return report, nil
}

// Validate checks the rules of tests/fixtures/system/inventory/v1.
func (r Report) Validate() error {
	if r.Version != currentVersion {
		return invalid("version %d", r.Version)
	}
	if len(r.Scopes) > MaxScopes || len(r.Installations) > MaxInstallations || len(r.Instances) > MaxInstances {
		return ErrTooLarge
	}
	if len(r.Scopes) == 0 {
		return invalid("no scopes")
	}
	listing := map[string]bool{}
	for i, scope := range r.Scopes {
		if err := field("scope id", scope.ID); err != nil {
			return err
		}
		if _, seen := listing[scope.ID]; seen {
			return invalid("scope %d repeats an id", i)
		}
		switch scope.Kind {
		case ScopeSystem, ScopeUser, ScopeProject, ScopeEnvironment:
		default:
			return invalid("scope %d kind", i)
		}
		if len(scope.Location) > MaxFieldBytes || !utf8.ValidString(scope.Location) || hasControl(scope.Location) {
			return invalid("scope %d location", i)
		}
		if scope.Coverage.State == "exited" || !capability.Allowed(scope.Coverage.State, scope.Coverage.Reason) {
			return invalid("scope %d coverage", i)
		}
		if _, err := time.Parse(time.RFC3339, scope.ObservedAt); err != nil {
			return invalid("scope %d observed_at", i)
		}
		listing[scope.ID] = scope.Coverage.State == "complete" || scope.Coverage.State == "partial"
	}
	installations := map[[2]string]bool{}
	for i, installation := range r.Installations {
		if err := field("installation id", installation.ID); err != nil {
			return err
		}
		lists, declared := listing[installation.Scope]
		if !declared || !lists {
			return invalid("installation %d scope", i)
		}
		key := [2]string{installation.Scope, installation.ID}
		if installations[key] {
			return invalid("installation %d repeats an id in its scope", i)
		}
		installations[key] = true
		if err := field("installation kind", installation.Kind); err != nil {
			return err
		}
		if err := field("installation package", installation.Package); err != nil {
			return err
		}
		if installation.Version != "" {
			if err := field("installation version", installation.Version); err != nil {
				return err
			}
		}
		if installation.Provenance != nil && installation.Provenance.Source != "" {
			if err := field("provenance source", installation.Provenance.Source); err != nil {
				return err
			}
		}
		if len(installation.Programs) > MaxPrograms {
			return ErrTooLarge
		}
		programs := map[string]bool{}
		for _, program := range installation.Programs {
			if err := field("program", program); err != nil {
				return err
			}
			if !absolute(program) || programs[program] {
				return invalid("installation %d program", i)
			}
			programs[program] = true
		}
		if err := object(installation.Attributes); err != nil {
			return invalid("installation %d attributes", i)
		}
	}
	instances := map[[2]string]bool{}
	for i, instance := range r.Instances {
		if err := field("instance id", instance.ID); err != nil {
			return err
		}
		lists, declared := listing[instance.Scope]
		if !declared || !lists {
			return invalid("instance %d scope", i)
		}
		key := [2]string{instance.Scope, instance.ID}
		if instances[key] {
			return invalid("instance %d repeats an id in its scope", i)
		}
		instances[key] = true
		if err := field("instance kind", instance.Kind); err != nil {
			return err
		}
		if instance.Installation != "" && !installations[[2]string{instance.Scope, instance.Installation}] {
			return invalid("instance %d names an installation the report does not list in its scope", i)
		}
		switch instance.State {
		case InstanceRunning, InstancePaused, InstanceStopped, InstanceUnknown:
		default:
			return invalid("instance %d state", i)
		}
		if err := object(instance.Attributes); err != nil {
			return invalid("instance %d attributes", i)
		}
	}
	return nil
}

// InstallationKey is the graph vertex ID of an installation: the hex SHA-256 of
// "installation", the installer adapter's name, the scope ID and the installation ID, joined by
// NUL. The version is not part of it, so an upgrade in place keeps the vertex.
func InstallationKey(installer, scope, id string) string {
	return key(installationLabel, installer, scope, id)
}

// InstanceKey is the graph vertex ID of an instance, formed like InstallationKey.
func InstanceKey(installer, scope, id string) string {
	return key(instanceLabel, installer, scope, id)
}

// ScopeKey is the graph vertex ID of a scope: the hex SHA-256 of "scope", the installer
// adapter's name and the scope ID, joined by NUL.
func ScopeKey(installer, scope string) string {
	return key(scopeLabel, installer, scope)
}

func key(parts ...string) string {
	sum := sha256.Sum256([]byte(strings.Join(parts, "\x00")))
	return hex.EncodeToString(sum[:])
}

// Stored is what CTX holds for one installer, by scope.
type Stored struct {
	Scopes map[string]StoredScope `json:"scopes"`
}

// StoredScope is one scope's last coverage and the records kept for it. Installations map each
// ID to its version.
type StoredScope struct {
	Coverage      string            `json:"coverage"`
	ObservedAt    string            `json:"observed_at"`
	Installations map[string]string `json:"installations"`
	Instances     []string          `json:"instances"`
}

// Merge returns what CTX stores for an installer after a valid report, and the records the
// report removes. A scope with complete coverage is replaced by what the report lists in it, so
// what it no longer lists is removed. A scope with partial, permission-denied or unavailable
// coverage only adds and updates: nothing in it is removed. An unsupported scope keeps its
// records. A scope the report does not mention is left as it was, unless the report sets
// all_scopes: then that scope is gone and is removed with its records. A failed run (no valid
// report) changes nothing; callers simply do not call Merge.
func Merge(prior Stored, report Report) (Stored, Removed) {
	next := Stored{Scopes: map[string]StoredScope{}}
	for id, scope := range prior.Scopes {
		next.Scopes[id] = scope.clone()
	}
	var removed Removed
	if report.AllScopes {
		listed := map[string]bool{}
		for _, scope := range report.Scopes {
			listed[scope.ID] = true
		}
		for id, scope := range next.Scopes {
			if listed[id] {
				continue
			}
			removed.Scopes = append(removed.Scopes, id)
			for installation := range scope.Installations {
				removed.Installations = append(removed.Installations, ScopedID{id, installation})
			}
			for _, instance := range scope.Instances {
				removed.Instances = append(removed.Instances, ScopedID{id, instance})
			}
			delete(next.Scopes, id)
		}
	}
	for _, scope := range report.Scopes {
		current := next.Scopes[scope.ID].clone()
		current.Coverage = scope.Coverage.State
		current.ObservedAt = scope.ObservedAt
		switch scope.Coverage.State {
		case "complete":
			listed := map[string]string{}
			var instances []string
			for _, installation := range report.Installations {
				if installation.Scope == scope.ID {
					listed[installation.ID] = installation.Version
				}
			}
			for _, instance := range report.Instances {
				if instance.Scope == scope.ID {
					instances = append(instances, instance.ID)
				}
			}
			for id := range current.Installations {
				if _, kept := listed[id]; !kept {
					removed.Installations = append(removed.Installations, ScopedID{scope.ID, id})
				}
			}
			kept := map[string]bool{}
			for _, id := range instances {
				kept[id] = true
			}
			for _, id := range current.Instances {
				if !kept[id] {
					removed.Instances = append(removed.Instances, ScopedID{scope.ID, id})
				}
			}
			current.Installations = listed
			current.Instances = instances
		case "partial", "permission-denied", "unavailable":
			for _, installation := range report.Installations {
				if installation.Scope == scope.ID {
					current.Installations[installation.ID] = installation.Version
				}
			}
			for _, instance := range report.Instances {
				if instance.Scope == scope.ID {
					current.Instances = appendNew(current.Instances, instance.ID)
				}
			}
		}
		sort.Strings(current.Instances)
		next.Scopes[scope.ID] = current
	}
	removed.sort()
	return next, removed
}

// Removed lists the records a merge deleted.
type Removed struct {
	Scopes        []string   `json:"scopes,omitempty"`
	Installations []ScopedID `json:"installations,omitempty"`
	Instances     []ScopedID `json:"instances,omitempty"`
}

// ScopedID names a record by its scope and ID.
type ScopedID struct {
	Scope string `json:"scope"`
	ID    string `json:"id"`
}

func (r *Removed) sort() {
	sort.Strings(r.Scopes)
	for _, list := range [][]ScopedID{r.Installations, r.Instances} {
		sort.Slice(list, func(i, j int) bool {
			if list[i].Scope != list[j].Scope {
				return list[i].Scope < list[j].Scope
			}
			return list[i].ID < list[j].ID
		})
	}
}

func (s StoredScope) clone() StoredScope {
	out := StoredScope{Coverage: s.Coverage, ObservedAt: s.ObservedAt, Installations: map[string]string{}}
	for id, version := range s.Installations {
		out.Installations[id] = version
	}
	out.Instances = append([]string(nil), s.Instances...)
	return out
}

func appendNew(list []string, id string) []string {
	for _, existing := range list {
		if existing == id {
			return list
		}
	}
	return append(list, id)
}

func field(name, value string) error {
	if value == "" || len(value) > MaxFieldBytes || !utf8.ValidString(value) || hasControl(value) {
		return invalid("%s", name)
	}
	return nil
}

func hasControl(value string) bool {
	for _, r := range value {
		if r < 0x20 || r == 0x7f {
			return true
		}
	}
	return false
}

// absolute accepts a POSIX path or a Windows drive path, whatever the host is.
func absolute(path string) bool {
	if strings.HasPrefix(path, "/") {
		return true
	}
	return len(path) >= 3 && (path[0]|0x20) >= 'a' && (path[0]|0x20) <= 'z' && path[1] == ':' && (path[2] == '\\' || path[2] == '/')
}

func object(raw json.RawMessage) error {
	if len(raw) == 0 {
		return nil
	}
	var value map[string]json.RawMessage
	if err := json.Unmarshal(raw, &value); err != nil || value == nil {
		return ErrInvalid
	}
	return nil
}

func invalid(format string, args ...any) error {
	return fmt.Errorf("%w: "+format, append([]any{ErrInvalid}, args...)...)
}
