// Package inventory runs installer adapters' `inventory` operation and keeps what they report in
// the ledger (docs/adr-inventory.md). Each installer has its own namespace. A report changes it
// scope by scope: a complete scope is replaced, a partial, refused or unavailable scope only gains
// and updates records, and an unsupported scope or a scope the report leaves out is kept. A failed
// run records the failure and changes no record.
//
// The rules live in lib/ledger (inventory_namespace, inventory_record and inventory_view), so
// `ext package inventory`, CTX's actions and an embedded host share one implementation and one
// graph. This package is what Go programs use over them: it runs an installer through the
// caller's Runner, decodes the report and hands the outcome to the ledger. Nothing here grants
// trust or permission: the records are observations.
package inventory

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"sync"
	"time"

	ledger "github.com/webong/ext/pkg/ext-go/cengine/ledger"
	contract "github.com/webong/ext/src/ctx/system/service/inventory"
)

// Store is the C ledger's inventory surface. The C ledger binding's store
// (pkg/ext-go/cengine/ledger) satisfies it.
type Store interface {
	InventoryRecord(ctx context.Context, installer string, report, run json.RawMessage) error
	InventoryView(ctx context.Context, installer string) (json.RawMessage, error)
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
	evidence, err := json.Marshal(report)
	if err != nil {
		return err
	}
	return record(ctx, store, installer, evidence, Run{Status: StatusOK, At: at.UTC().Format(time.RFC3339)})
}

// RecordFailure records a failed run and changes no record.
func RecordFailure(ctx context.Context, store Store, installer, code string, at time.Time) error {
	return record(ctx, store, installer, nil, Run{Status: StatusFailed, Code: code, At: at.UTC().Format(time.RFC3339)})
}

func record(ctx context.Context, store Store, installer string, report json.RawMessage, run Run) error {
	metadata, err := json.Marshal(run)
	if err != nil {
		return err
	}
	return store.InventoryRecord(ctx, installer, report, metadata)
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
	data, err := store.InventoryView(ctx, installer)
	if err != nil {
		return view, err
	}
	if err := json.Unmarshal(data, &view); err != nil {
		return view, fmt.Errorf("inventory: stored record: %w", err)
	}
	if view.Scopes == nil {
		view.Scopes = []ScopeView{}
	}
	return view, nil
}
