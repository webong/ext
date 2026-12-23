// Package action defines the language-neutral ext.action/v1 adapter contract.
// It owns no installer policy or invocation mechanics.
package action

import (
	"bytes"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"reflect"
	"regexp"
	"strings"
	"time"
	"unicode/utf8"

	inventory "github.com/webong/ext/src/ctx/system/service/inventory"
)

const APIVersion = "ext.action/v1"
const MaxBytes = 4 << 20
const MaxSourceBytes = 64 << 20
const ReadTimeout = 30 * time.Second
const ExecuteTimeout = 5 * time.Minute

// The actions an intent may name. Install and update carry a pinned source;
// remove carries neither source nor args; run may carry args.
const (
	Install = "install"
	Update  = "update"
	Remove  = "remove"
	Run     = "run"
)

// MaxArgs bounds a run's arguments; each is a text field.
const MaxArgs = 256

var ErrInvalid = errors.New("action: invalid")
var ErrTooLarge = errors.New("action: too_large")

type Source struct {
	Path   string `json:"path,omitempty"`
	URL    string `json:"url,omitempty"`
	SHA256 string `json:"sha256"`
}
type Intent struct {
	Action  string   `json:"action"`
	Scope   string   `json:"scope"`
	Package string   `json:"package"`
	Version string   `json:"version"`
	Source  *Source  `json:"source,omitempty"`
	Args    []string `json:"args,omitempty"`
}

// Sourced reports whether the action installs an artifact and so carries a
// pinned source.
func (i Intent) Sourced() bool { return i.Action == Install || i.Action == Update }

// Removes reports whether the action's verified effect is the expected
// installation's absence rather than its presence.
func (i Intent) Removes() bool { return i.Action == Remove }

type Prepare struct {
	APIVersion string `json:"apiVersion"`
	Intent     Intent `json:"intent"`
}
type Expected struct {
	ID      string `json:"id"`
	Scope   string `json:"scope"`
	Package string `json:"package"`
	Version string `json:"version"`
}
type Plan struct {
	APIVersion   string   `json:"apiVersion"`
	Intent       Intent   `json:"intent"`
	Summary      string   `json:"summary"`
	Precondition string   `json:"precondition"`
	Expected     Expected `json:"expected"`
	Privilege    string   `json:"privilege"`
}
type Invocation struct {
	APIVersion string  `json:"apiVersion"`
	Plan       Plan    `json:"plan"`
	Claim      string  `json:"claim"`
	Source     *Source `json:"source,omitempty"`
}
type Execution struct {
	APIVersion string `json:"apiVersion"`
	Outcome    string `json:"outcome"`
	// ExitCode is a run's exit status as the OS reports it. It is evidence of
	// what the program returned, not of the action's verified effect.
	ExitCode *int64 `json:"exit_code,omitempty"`
}
type Verification struct {
	APIVersion string           `json:"apiVersion"`
	Outcome    string           `json:"outcome"`
	Inventory  inventory.Report `json:"inventory"`
}

func text(s string) bool {
	return len(s) > 0 && len(s) <= 1024 && utf8.ValidString(s) && !strings.ContainsAny(s, "\x00\r\n")
}

// Paths are wire values; recognize POSIX and Windows absolute paths on every host.
var drivePath = regexp.MustCompile(`^[A-Za-z]:[\\/]`)

func absolutePath(path string) bool {
	return strings.HasPrefix(path, "/") || strings.HasPrefix(path, `\\`) || drivePath.MatchString(path)
}
func httpsURL(raw string) bool {
	if len(raw) <= 8 || len(raw) > 2048 || !utf8.ValidString(raw) || !strings.HasPrefix(raw, "https://") {
		return false
	}
	if raw[8] == '/' {
		return false
	}
	for i := 0; i < len(raw); i++ {
		if raw[i] <= 32 || raw[i] == 127 {
			return false
		}
	}
	return true
}
func (s Source) Validate() error {
	b, e := hex.DecodeString(s.SHA256)
	if e != nil || len(b) != 32 || strings.ToLower(s.SHA256) != s.SHA256 {
		return ErrInvalid
	}
	hasPath := s.Path != ""
	hasURL := s.URL != ""
	if hasPath == hasURL {
		return ErrInvalid
	}
	if hasPath {
		if !text(s.Path) || !absolutePath(s.Path) {
			return ErrInvalid
		}
		return nil
	}
	if !httpsURL(s.URL) {
		return ErrInvalid
	}
	return nil
}
func (i Intent) Validate() error {
	if !text(i.Scope) || !text(i.Package) || !text(i.Version) {
		return ErrInvalid
	}
	switch i.Action {
	case Install, Update, Remove, Run:
	default:
		return ErrInvalid
	}
	if len(i.Args) > 0 {
		if i.Action != Run || len(i.Args) > MaxArgs {
			return ErrInvalid
		}
		for _, a := range i.Args {
			if len(a) > 1024 || !utf8.ValidString(a) || strings.ContainsAny(a, "\x00\r\n") {
				return ErrInvalid
			}
		}
	}
	if !i.Sourced() {
		if i.Source != nil {
			return ErrInvalid
		}
		return nil
	}
	if i.Source == nil {
		return ErrInvalid
	}
	return i.Source.Validate()
}
func (p Prepare) Validate() error {
	if p.APIVersion != APIVersion {
		return ErrInvalid
	}
	return p.Intent.Validate()
}
func (p Plan) Validate() error {
	if p.APIVersion != APIVersion || !text(p.Summary) || !text(p.Precondition) || !text(p.Expected.ID) || p.Expected.Scope != p.Intent.Scope || p.Expected.Package != p.Intent.Package || p.Expected.Version != p.Intent.Version || (p.Privilege != "none" && p.Privilege != "elevated") {
		return ErrInvalid
	}
	return p.Intent.Validate()
}
func (i Invocation) Validate() error {
	if i.APIVersion != APIVersion || !text(i.Claim) {
		return ErrInvalid
	}
	if err := i.Plan.Validate(); err != nil {
		return err
	}
	if i.Source != nil {
		if err := i.Source.Validate(); err != nil {
			return err
		}
		if i.Plan.Intent.Source == nil || i.Source.SHA256 != i.Plan.Intent.Source.SHA256 {
			return ErrInvalid
		}
	}
	return nil
}
func (e Execution) Validate() error {
	if e.APIVersion != APIVersion || (e.Outcome != "applied" && e.Outcome != "not_applied" && e.Outcome != "unknown") {
		return ErrInvalid
	}
	if e.ExitCode != nil && (*e.ExitCode < math.MinInt32 || *e.ExitCode > math.MaxUint32) {
		return ErrInvalid
	}
	return nil
}
func (v Verification) Validate() error {
	if v.APIVersion != APIVersion || (v.Outcome != "satisfied" && v.Outcome != "not_satisfied" && v.Outcome != "unknown") || v.Inventory.AllScopes {
		return ErrInvalid
	}
	return v.Inventory.Validate()
}
func (v Verification) Satisfied(p Plan) bool {
	if v.Validate() != nil || v.Outcome != "satisfied" || len(v.Inventory.Scopes) != 1 || v.Inventory.Scopes[0].ID != p.Expected.Scope {
		return false
	}
	complete := false
	for _, s := range v.Inventory.Scopes {
		if s.ID == p.Expected.Scope && s.Coverage.State == "complete" {
			complete = true
		}
	}
	if !complete {
		return false
	}
	found := false
	for _, i := range v.Inventory.Installations {
		if i.Scope == p.Expected.Scope && i.ID == p.Expected.ID && i.Package == p.Expected.Package && i.Version == p.Expected.Version {
			found = true
		}
	}
	// A removal is proven by absence from the complete scope, every other
	// action by presence.
	return found != p.Intent.Removes()
}

// Decode rejects ambiguity before decoding into a typed contract value.
func Decode(data []byte, v interface{ Validate() error }) error {
	if len(data) > MaxBytes {
		return ErrTooLarge
	}
	if !utf8.Valid(data) {
		return ErrInvalid
	}
	d := json.NewDecoder(bytes.NewReader(data))
	if err := unique(d); err != nil {
		return fmt.Errorf("%w: %v", ErrInvalid, err)
	}
	if _, err := d.Token(); err != io.EOF {
		return ErrInvalid
	}
	var raw any
	if err := json.Unmarshal(data, &raw); err != nil {
		return ErrInvalid
	}
	if !exactFields(raw, reflect.TypeOf(v)) {
		return ErrInvalid
	}
	d = json.NewDecoder(bytes.NewReader(data))
	d.DisallowUnknownFields()
	if err := d.Decode(v); err != nil {
		return fmt.Errorf("%w: %v", ErrInvalid, err)
	}
	return v.Validate()
}
func unique(d *json.Decoder) error {
	t, e := d.Token()
	if e != nil {
		return e
	}
	delim, ok := t.(json.Delim)
	if !ok {
		return nil
	}
	switch delim {
	case '{':
		seen := map[string]bool{}
		for d.More() {
			key, e := d.Token()
			if e != nil {
				return e
			}
			s, ok := key.(string)
			if !ok || seen[s] {
				return ErrInvalid
			}
			seen[s] = true
			if e = unique(d); e != nil {
				return e
			}
		}
	case '[':
		for d.More() {
			if e = unique(d); e != nil {
				return e
			}
		}
	default:
		return ErrInvalid
	}
	_, e = d.Token()
	return e
}

// encoding/json accepts case-insensitive field names. The wire contract does not.
func exactFields(value any, t reflect.Type) bool {
	for t.Kind() == reflect.Pointer {
		t = t.Elem()
	}
	if t == reflect.TypeFor[json.RawMessage]() {
		return true
	}
	switch t.Kind() {
	case reflect.Struct:
		object, ok := value.(map[string]any)
		if !ok {
			return false
		}
		fields := map[string]reflect.Type{}
		for i := 0; i < t.NumField(); i++ {
			f := t.Field(i)
			name := strings.Split(f.Tag.Get("json"), ",")[0]
			if name != "" && name != "-" {
				fields[name] = f.Type
			}
		}
		for name, v := range object {
			ft, ok := fields[name]
			if !ok || !exactFields(v, ft) {
				return false
			}
		}
	case reflect.Slice:
		if value == nil {
			return true
		}
		rows, ok := value.([]any)
		if !ok {
			return false
		}
		for _, v := range rows {
			if !exactFields(v, t.Elem()) {
				return false
			}
		}
	}
	return true
}
