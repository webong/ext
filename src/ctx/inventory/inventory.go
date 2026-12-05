// Package inventory runs installer adapters' `inventory` operation and keeps what they report in
// the ledger (docs/adr-inventory.md). Each installer has its own namespace. A report changes it
// scope by scope: a complete scope is replaced, a partial, refused or unavailable scope only gains
// and updates records, and an unsupported scope or a scope the report leaves out is kept. A failed
// run records the failure and changes no record.
//
// CTX uses it for `ctx graph scan` and `ctx inventory`; an embedded host uses it with its own
// Runner and its own ledger store. Nothing here grants trust or permission: the records are
// observations.
package inventory

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"regexp"
	"sort"
	"sync"
	"time"

	ledger "github.com/webong/ext/pkg/ext-go/engine/ledger"
	contract "github.com/webong/ext/src/ctx/system/service/inventory"
)

// Store is the part of a ledger store the inventory uses. The C ledger binding's store
// (pkg/ext-go/cengine/ledger) satisfies it.
type Store interface {
	Register(context.Context, ledger.Schema) error
	Snapshot(context.Context, string) (ledger.Snapshot, error)
	Reconcile(context.Context, ledger.Snapshot) (ledger.Commit, error)
}

// Runner runs one installer's `inventory` operation and returns what it printed. It must stop
// at the context's deadline and return an error for a non-zero exit.
type Runner func(ctx context.Context, installer string) ([]byte, error)

// ErrFailed wraps a run that produced no valid report. Code gives its contract code.
var ErrFailed = errors.New("inventory: installer run failed")

// Status values of a run.
const (
	StatusOK     = "ok"
	StatusFailed = "failed"
)

// Vertex kinds and edge types, under the installer's namespace.
const (
	kindInstaller    = "installer"
	kindScope        = "scope"
	kindInstallation = "installation"
	kindInstance     = "instance"
	edgeInScope      = "in-scope"
	edgeInstanceOf   = "instance-of"
	installerVertex  = "installer"
	schemaVersion    = "1"
	namespacePrefix  = "ctx.inventory."
)

var plainName = regexp.MustCompile(`^[a-zA-Z0-9][a-zA-Z0-9.-]{0,200}$`)

// Namespace is the ledger namespace of an installer adapter: ctx.inventory.<name>, or, for a
// name the ledger does not accept as is (an underscore, say), ctx.inventory.x-<first 16 bytes
// of the name's SHA-256 in hex>.
func Namespace(installer string) string {
	if plainName.MatchString(installer) {
		return namespacePrefix + installer
	}
	sum := sha256.Sum256([]byte(installer))
	return namespacePrefix + "x-" + hex.EncodeToString(sum[:16])
}

// Schema is the namespace schema of an installer.
func Schema(installer string) ledger.Schema {
	ns := Namespace(installer)
	k := func(name string) string { return ns + "/" + name }
	return ledger.Schema{
		Namespace: ns,
		Version:   schemaVersion,
		Kinds:     []string{k(kindInstaller), k(kindScope), k(kindInstallation), k(kindInstance)},
		Relationships: []ledger.Relationship{
			{Type: k(edgeInScope), From: k(kindInstallation), To: k(kindScope)},
			{Type: k(edgeInScope), From: k(kindInstance), To: k(kindScope)},
			{Type: k(edgeInstanceOf), From: k(kindInstance), To: k(kindInstallation)},
		},
	}
}

// Run is the outcome of one installer's last run.
type Run struct {
	Status string `json:"status"`
	Code   string `json:"code,omitempty"`
	At     string `json:"at"`
}

// Result is what Scan did for one installer.
type Result struct {
	Installer string `json:"installer"`
	Run
	Err error `json:"-"`
}

// Scan runs every installer through run, at most four at a time and each within
// contract.Timeout, and publishes each outcome. A failure to run is recorded, never published
// as an empty inventory. It returns one result per installer, in the order given; Err is set
// only when the ledger could not record the outcome.
func Scan(ctx context.Context, store Store, run Runner, installers []string, now func() time.Time) []Result {
	if now == nil {
		now = time.Now
	}
	results := make([]Result, len(installers))
	var workers sync.WaitGroup
	limit := make(chan struct{}, 4)
	for index, installer := range installers {
		workers.Add(1)
		limit <- struct{}{}
		go func(index int, installer string) {
			defer workers.Done()
			defer func() { <-limit }()
			results[index] = scanOne(ctx, store, run, installer, now)
		}(index, installer)
	}
	workers.Wait()
	return results
}

func scanOne(ctx context.Context, store Store, run Runner, installer string, now func() time.Time) Result {
	runCtx, cancel := context.WithTimeout(ctx, contract.Timeout)
	output, err := run(runCtx, installer)
	timedOut := errors.Is(runCtx.Err(), context.DeadlineExceeded)
	cancel()
	at := now().UTC()
	result := Result{Installer: installer}
	var report contract.Report
	switch {
	case timedOut:
		result.Run = Run{Status: StatusFailed, Code: "timeout"}
	case err != nil:
		result.Run = Run{Status: StatusFailed, Code: failureCode(err)}
	default:
		if report, err = contract.Decode(output); err != nil {
			result.Run = Run{Status: StatusFailed, Code: contract.Code(err)}
		} else {
			result.Run = Run{Status: StatusOK}
		}
	}
	result.At = at.Format(time.RFC3339)
	if result.Status == StatusOK {
		result.Err = Publish(ctx, store, installer, report, at)
		if result.Err != nil {
			result.Run = Run{Status: StatusFailed, Code: ledger.Code(result.Err), At: result.At}
			// A report the ledger refused (a secret-like attribute, say) leaves the records as they were.
			if err := RecordFailure(ctx, store, installer, result.Code, at); err == nil {
				result.Err = nil
			}
		}
		return result
	}
	result.Err = RecordFailure(ctx, store, installer, result.Code, at)
	return result
}

func failureCode(err error) string {
	var coded interface{ CodeName() string }
	if errors.As(err, &coded) {
		return coded.CodeName()
	}
	if code := contract.Code(err); code != "io" {
		return code
	}
	return "io"
}

// Publish applies a valid report to the installer's namespace.
func Publish(ctx context.Context, store Store, installer string, report contract.Report, at time.Time) error {
	if err := report.Validate(); err != nil {
		return err
	}
	return update(ctx, store, installer, func(prior ledger.Snapshot) (ledger.Snapshot, error) {
		return desired(installer, prior, &report, Run{Status: StatusOK, At: at.UTC().Format(time.RFC3339)})
	})
}

// RecordFailure records a failed run and changes no record.
func RecordFailure(ctx context.Context, store Store, installer, code string, at time.Time) error {
	return update(ctx, store, installer, func(prior ledger.Snapshot) (ledger.Snapshot, error) {
		return desired(installer, prior, nil, Run{Status: StatusFailed, Code: code, At: at.UTC().Format(time.RFC3339)})
	})
}

// update registers the namespace, reads it, and reconciles the state build returns. If another
// writer moved the namespace in between, it reads and builds once more.
func update(ctx context.Context, store Store, installer string, build func(ledger.Snapshot) (ledger.Snapshot, error)) error {
	if err := store.Register(ctx, Schema(installer)); err != nil {
		return err
	}
	ns := Namespace(installer)
	var err error
	for attempt := 0; attempt < 2; attempt++ {
		var prior ledger.Snapshot
		if prior, err = store.Snapshot(ctx, ns); err != nil {
			return err
		}
		var next ledger.Snapshot
		if next, err = build(prior); err != nil {
			return err
		}
		if _, err = store.Reconcile(ctx, next); err == nil || !errors.Is(err, ledger.ErrConflict) && ledger.Code(err) != "changed" {
			return err
		}
	}
	return err
}

// desired is the whole namespace after a report (or, with a nil report, after a failed run).
func desired(installer string, prior ledger.Snapshot, report *contract.Report, run Run) (ledger.Snapshot, error) {
	ns := Namespace(installer)
	kind := func(name string) string { return ns + "/" + name }
	vertices := map[string]ledger.Vertex{}
	for _, vertex := range prior.Vertices {
		vertex.Namespace, vertex.Revision, vertex.CreatedAt, vertex.UpdatedAt = "", 0, time.Time{}, time.Time{}
		vertices[vertex.ID] = vertex
	}
	vertices[installerVertex] = ledger.Vertex{ID: installerVertex, Kind: kind(kindInstaller), Attributes: map[string]any{
		"installer": installer, "last_run": run,
	}}
	if report != nil {
		if report.AllScopes {
			listed := map[string]bool{}
			for _, scope := range report.Scopes {
				listed[scope.ID] = true
			}
			for id, vertex := range vertices {
				var scope any
				switch vertex.Kind {
				case kind(kindScope):
					scope = vertex.Attributes["id"]
				case kind(kindInstallation), kind(kindInstance):
					scope = vertex.Attributes["scope"]
				default:
					continue
				}
				if name, _ := scope.(string); !listed[name] {
					delete(vertices, id)
				}
			}
		}
		for _, scope := range report.Scopes {
			if scope.Coverage.State == "complete" {
				for id, vertex := range vertices {
					if (vertex.Kind == kind(kindInstallation) || vertex.Kind == kind(kindInstance)) && vertex.Attributes["scope"] == scope.ID {
						delete(vertices, id)
					}
				}
			}
			attributes, err := record(scope)
			if err != nil {
				return ledger.Snapshot{}, err
			}
			vertices[contract.ScopeKey(installer, scope.ID)] = ledger.Vertex{ID: contract.ScopeKey(installer, scope.ID), Kind: kind(kindScope), Attributes: attributes}
		}
		for _, installation := range report.Installations {
			attributes, err := record(installation)
			if err != nil {
				return ledger.Snapshot{}, err
			}
			attributes["observed_at"] = observedAt(report, installation.Scope)
			id := contract.InstallationKey(installer, installation.Scope, installation.ID)
			vertices[id] = ledger.Vertex{ID: id, Kind: kind(kindInstallation), Attributes: attributes}
		}
		for _, instance := range report.Instances {
			attributes, err := record(instance)
			if err != nil {
				return ledger.Snapshot{}, err
			}
			attributes["observed_at"] = observedAt(report, instance.Scope)
			id := contract.InstanceKey(installer, instance.Scope, instance.ID)
			vertices[id] = ledger.Vertex{ID: id, Kind: kind(kindInstance), Attributes: attributes}
		}
	}
	next := ledger.Snapshot{Namespace: ns, Revision: prior.Revision, Vertices: []ledger.Vertex{}, Edges: []ledger.Edge{}}
	for _, vertex := range vertices {
		next.Vertices = append(next.Vertices, vertex)
	}
	sort.Slice(next.Vertices, func(i, j int) bool { return next.Vertices[i].ID < next.Vertices[j].ID })
	for _, vertex := range next.Vertices {
		if vertex.Kind != kind(kindInstallation) && vertex.Kind != kind(kindInstance) {
			continue
		}
		scope, _ := vertex.Attributes["scope"].(string)
		scopeID := contract.ScopeKey(installer, scope)
		if _, ok := vertices[scopeID]; ok {
			next.Edges = append(next.Edges, ledger.Edge{ID: edgeInScope + ":" + vertex.ID, From: vertex.ID, To: scopeID, Type: kind(edgeInScope)})
		}
		if vertex.Kind == kind(kindInstance) {
			if of, _ := vertex.Attributes["installation"].(string); of != "" {
				target := contract.InstallationKey(installer, scope, of)
				if _, ok := vertices[target]; ok {
					next.Edges = append(next.Edges, ledger.Edge{ID: edgeInstanceOf + ":" + vertex.ID, From: vertex.ID, To: target, Type: kind(edgeInstanceOf)})
				}
			}
		}
	}
	return next, nil
}

func observedAt(report *contract.Report, scope string) string {
	for _, candidate := range report.Scopes {
		if candidate.ID == scope {
			return candidate.ObservedAt
		}
	}
	return ""
}

func record(value any) (map[string]any, error) {
	data, err := json.Marshal(value)
	if err != nil {
		return nil, err
	}
	var out map[string]any
	if err := json.Unmarshal(data, &out); err != nil {
		return nil, err
	}
	return out, nil
}

// View is what the ledger holds for one installer.
type View struct {
	Installer string      `json:"installer"`
	Scanned   bool        `json:"scanned"`
	LastRun   *Run        `json:"last_run,omitempty"`
	Scopes    []ScopeView `json:"scopes"`
}

// ScopeView is one scope with its records.
type ScopeView struct {
	contract.Scope
	Key           string             `json:"key"`
	Installations []InstallationView `json:"installations"`
	Instances     []InstanceView     `json:"instances"`
}

// InstallationView is an installation with its key and the time its scope was observed.
type InstallationView struct {
	contract.Installation
	Key        string `json:"key"`
	ObservedAt string `json:"observed_at"`
}

// InstanceView is an instance with its key and the time its scope was observed.
type InstanceView struct {
	contract.Instance
	Key        string `json:"key"`
	ObservedAt string `json:"observed_at"`
}

// Read returns what the ledger holds for an installer. An installer that was never scanned
// gives a View with Scanned false.
func Read(ctx context.Context, store Store, installer string) (View, error) {
	view := View{Installer: installer, Scopes: []ScopeView{}}
	if err := store.Register(ctx, Schema(installer)); err != nil {
		return view, err
	}
	snapshot, err := store.Snapshot(ctx, Namespace(installer))
	if err != nil {
		return view, err
	}
	kind := func(name string) string { return Namespace(installer) + "/" + name }
	scopes := map[string]*ScopeView{}
	var installations []InstallationView
	var instances []InstanceView
	for _, vertex := range snapshot.Vertices {
		switch vertex.Kind {
		case kind(kindInstaller):
			var holder struct {
				LastRun Run `json:"last_run"`
			}
			if err := convert(vertex.Attributes, &holder); err != nil {
				return view, err
			}
			view.Scanned = true
			view.LastRun = &holder.LastRun
		case kind(kindScope):
			scope := &ScopeView{Key: vertex.ID, Installations: []InstallationView{}, Instances: []InstanceView{}}
			if err := convert(vertex.Attributes, &scope.Scope); err != nil {
				return view, err
			}
			scopes[scope.ID] = scope
		case kind(kindInstallation):
			item := InstallationView{Key: vertex.ID}
			if err := convert(vertex.Attributes, &item); err != nil {
				return view, err
			}
			installations = append(installations, item)
		case kind(kindInstance):
			item := InstanceView{Key: vertex.ID}
			if err := convert(vertex.Attributes, &item); err != nil {
				return view, err
			}
			instances = append(instances, item)
		}
	}
	for _, item := range installations {
		if scope := scopes[item.Scope]; scope != nil {
			scope.Installations = append(scope.Installations, item)
		}
	}
	for _, item := range instances {
		if scope := scopes[item.Scope]; scope != nil {
			scope.Instances = append(scope.Instances, item)
		}
	}
	for _, scope := range scopes {
		sort.Slice(scope.Installations, func(i, j int) bool { return scope.Installations[i].ID < scope.Installations[j].ID })
		sort.Slice(scope.Instances, func(i, j int) bool { return scope.Instances[i].ID < scope.Instances[j].ID })
		view.Scopes = append(view.Scopes, *scope)
	}
	sort.Slice(view.Scopes, func(i, j int) bool { return view.Scopes[i].ID < view.Scopes[j].ID })
	return view, nil
}

func convert(attributes map[string]any, out any) error {
	data, err := json.Marshal(attributes)
	if err != nil {
		return err
	}
	if err := json.Unmarshal(data, out); err != nil {
		return fmt.Errorf("inventory: stored record: %w", err)
	}
	return nil
}
