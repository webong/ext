// Package action defines the language-neutral ext.action/v1 adapter contract.
// The adapter exchanges are ext.io/v1 envelopes naming the ext.action/v1
// capability; the approved Plan record keeps apiVersion ext.action/v1.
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

// APIVersion is the capability the envelopes name and the Plan record's version.
const APIVersion = "ext.action/v1"

// Capability is the envelope's capability field.
const Capability = APIVersion

// EnvelopeVersion is the apiVersion of every adapter exchange.
const EnvelopeVersion = "ext.io/v1"

// The envelope verbs an action uses. observe is not one of them.
const (
	VerbPrepare = "prepare"
	VerbExecute = "execute"
	VerbVerify  = "verify"
)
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

// ErrUnsupported is an adapter's prepare outcome "unsupported": it does not
// offer this action for this scope or package.
var ErrUnsupported = errors.New("action: unsupported")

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

type Expected struct {
	ID      string `json:"id"`
	Scope   string `json:"scope"`
	Package string `json:"package"`
	Version string `json:"version"`
}

// Plan is the approved record: what Agenda digests and the operator approves.
// The host builds it from the request's intent and the adapter's prepare
// response; it is not itself an adapter exchange.
type Plan struct {
	APIVersion   string   `json:"apiVersion"`
	Intent       Intent   `json:"intent"`
	Summary      string   `json:"summary"`
	Precondition string   `json:"precondition"`
	Expected     Expected `json:"expected"`
	Privilege    string   `json:"privilege"`
}

// Data is a request's capability data: the intent, and for execute and verify
// the approved plan's precondition and expected installation.
type Data struct {
	Action       string    `json:"action"`
	Scope        string    `json:"scope"`
	Package      string    `json:"package"`
	Version      string    `json:"version"`
	Source       *Source   `json:"source,omitempty"`
	Args         []string  `json:"args,omitempty"`
	Precondition string    `json:"precondition,omitempty"`
	Expected     *Expected `json:"expected,omitempty"`
}

func (d Data) Intent() Intent {
	return Intent{Action: d.Action, Scope: d.Scope, Package: d.Package, Version: d.Version, Source: d.Source, Args: d.Args}
}

// Request is an ext.io/v1 request for one action phase. prepare carries only
// the intent; execute and verify carry the committed claim too, and execute's
// source is the host's private local snapshot.
type Request struct {
	APIVersion string `json:"apiVersion"`
	Kind       string `json:"kind"`
	Verb       string `json:"verb"`
	Capability string `json:"capability"`
	Claim      string `json:"claim,omitempty"`
	Data       Data   `json:"data"`
}

// PrepareRequest asks an adapter to plan the intent.
func PrepareRequest(i Intent) Request {
	return Request{APIVersion: EnvelopeVersion, Kind: "request", Verb: VerbPrepare, Capability: Capability,
		Data: Data{Action: i.Action, Scope: i.Scope, Package: i.Package, Version: i.Version, Source: i.Source, Args: i.Args}}
}

// Request asks an adapter to execute or verify the approved plan under claim.
// source replaces the approved source (execute's private snapshot); nil keeps it.
func (p Plan) Request(verb, claim string, source *Source) Request {
	r := PrepareRequest(p.Intent)
	r.Verb, r.Claim = verb, claim
	if source != nil {
		r.Data.Source = source
	}
	expected := p.Expected
	r.Data.Precondition, r.Data.Expected = p.Precondition, &expected
	return r
}

// Prepared is an adapter's prepare response: ok with the plan's precondition,
// expected installation, privilege (none when omitted) and data.summary, or
// unsupported or unknown with nothing else.
type Prepared struct {
	APIVersion   string    `json:"apiVersion"`
	Kind         string    `json:"kind"`
	Verb         string    `json:"verb"`
	Outcome      string    `json:"outcome"`
	Precondition string    `json:"precondition,omitempty"`
	Expected     *Expected `json:"expected,omitempty"`
	Privilege    string    `json:"privilege,omitempty"`
	Data         *Summary  `json:"data,omitempty"`
}
type Summary struct {
	Summary string `json:"summary"`
}

// Execution is an adapter's execute response. Even applied does not finish a
// run: only verification resolves it.
type Execution struct {
	APIVersion string         `json:"apiVersion"`
	Kind       string         `json:"kind"`
	Verb       string         `json:"verb"`
	Outcome    string         `json:"outcome"`
	Data       *ExecutionData `json:"data,omitempty"`
}
type ExecutionData struct {
	// ExitCode is a run's exit status as the OS reports it. It is evidence of
	// what the program returned, not of the action's verified effect.
	ExitCode *int64 `json:"exit_code,omitempty"`
}

// Verification is an adapter's verify response, its inventory report as
// evidence. The report's scopes carry coverage, so the envelope's coverage
// field is not used.
type Verification struct {
	APIVersion string    `json:"apiVersion"`
	Kind       string    `json:"kind"`
	Verb       string    `json:"verb"`
	Outcome    string    `json:"outcome"`
	Evidence   *Evidence `json:"evidence,omitempty"`
}
type Evidence struct {
	Inventory inventory.Report `json:"inventory"`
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
func expectedFor(e Expected, i Intent) bool {
	return text(e.ID) && e.Scope == i.Scope && e.Package == i.Package && e.Version == i.Version
}
func (p Plan) Validate() error {
	if p.APIVersion != APIVersion || !text(p.Summary) || !text(p.Precondition) || !expectedFor(p.Expected, p.Intent) || (p.Privilege != "none" && p.Privilege != "elevated") {
		return ErrInvalid
	}
	return p.Intent.Validate()
}
func (r Request) Validate() error {
	if r.APIVersion != EnvelopeVersion || r.Kind != "request" || r.Capability != Capability {
		return ErrInvalid
	}
	intent := r.Data.Intent()
	if err := intent.Validate(); err != nil {
		return err
	}
	switch r.Verb {
	case VerbPrepare:
		if r.Claim != "" || r.Data.Precondition != "" || r.Data.Expected != nil {
			return ErrInvalid
		}
		return nil
	case VerbExecute, VerbVerify:
	default:
		return ErrInvalid
	}
	if !text(r.Claim) || !text(r.Data.Precondition) || r.Data.Expected == nil || !expectedFor(*r.Data.Expected, intent) {
		return ErrInvalid
	}
	if r.Verb == VerbExecute && r.Data.Source != nil && r.Data.Source.Path == "" {
		return ErrInvalid
	}
	return nil
}
func response(version, kind, verb, want string) bool {
	return version == EnvelopeVersion && kind == "response" && verb == want
}
func (p Prepared) Validate() error {
	if !response(p.APIVersion, p.Kind, p.Verb, VerbPrepare) {
		return ErrInvalid
	}
	switch p.Outcome {
	case "ok":
	case "unsupported", "unknown":
		if p.Precondition != "" || p.Expected != nil || p.Privilege != "" || p.Data != nil {
			return ErrInvalid
		}
		return nil
	default:
		return ErrInvalid
	}
	if !text(p.Precondition) || p.Expected == nil || p.Data == nil || !text(p.Data.Summary) || (p.Privilege != "" && p.Privilege != "none" && p.Privilege != "elevated") {
		return ErrInvalid
	}
	e := p.Expected
	if !text(e.ID) || !text(e.Scope) || !text(e.Package) || !text(e.Version) {
		return ErrInvalid
	}
	return nil
}

// Plan builds the approved record for intent from an ok response. The expected
// installation must be the intent's: preparation may not retarget it.
func (p Prepared) Plan(i Intent) (Plan, error) {
	if err := p.Validate(); err != nil {
		return Plan{}, err
	}
	switch p.Outcome {
	case "ok":
	case "unsupported":
		return Plan{}, fmt.Errorf("%w: %s of %s in %s", ErrUnsupported, i.Action, i.Package, i.Scope)
	default:
		return Plan{}, errors.New("action: the adapter could not prepare the action")
	}
	privilege := p.Privilege
	if privilege == "" {
		privilege = "none"
	}
	plan := Plan{APIVersion: APIVersion, Intent: i, Summary: p.Data.Summary, Precondition: p.Precondition, Expected: *p.Expected, Privilege: privilege}
	return plan, plan.Validate()
}
func (e Execution) Validate() error {
	if !response(e.APIVersion, e.Kind, e.Verb, VerbExecute) || (e.Outcome != "applied" && e.Outcome != "not_applied" && e.Outcome != "unknown") {
		return ErrInvalid
	}
	if e.Data != nil && e.Data.ExitCode != nil && (*e.Data.ExitCode < math.MinInt32 || *e.Data.ExitCode > math.MaxUint32) {
		return ErrInvalid
	}
	return nil
}
func (v Verification) Validate() error {
	if !response(v.APIVersion, v.Kind, v.Verb, VerbVerify) || (v.Outcome != "satisfied" && v.Outcome != "not_satisfied" && v.Outcome != "unknown") {
		return ErrInvalid
	}
	if v.Evidence == nil {
		if v.Outcome == "satisfied" {
			return ErrInvalid
		}
		return nil
	}
	if v.Evidence.Inventory.AllScopes {
		return ErrInvalid
	}
	return v.Evidence.Inventory.Validate()
}
func (v Verification) Satisfied(p Plan) bool {
	if v.Validate() != nil || v.Outcome != "satisfied" {
		return false
	}
	report := v.Evidence.Inventory
	if len(report.Scopes) != 1 || report.Scopes[0].ID != p.Expected.Scope || report.Scopes[0].Coverage.State != "complete" {
		return false
	}
	found := false
	for _, i := range report.Installations {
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
