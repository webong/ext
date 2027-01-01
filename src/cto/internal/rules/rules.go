// Package rules asks the engine for the sandbox contract's decisions. The rules are lib/pledge's
// (docs/adr-sandboxing.md, decision 1); CTO states none of its own, and its types are the ones
// generated from the admission contract.
package rules

import (
	"encoding/json"
	"errors"
	"fmt"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/pledge"
	"github.com/webong/ext/src/cto/internal/sandboxadmission"
)

// The answers the contract gives for what may not run.
var (
	ErrInvalid     = errors.New("sandbox: invalid")
	ErrDenied      = errors.New("sandbox: denied")
	ErrUnsupported = errors.New("sandbox: class not enforced")
)

// Code returns the stable code of err, or "" for nil and for an error that is not the contract's.
func Code(err error) string {
	switch {
	case errors.Is(err, ErrInvalid):
		return "invalid"
	case errors.Is(err, ErrDenied):
		return "denied"
	case errors.Is(err, ErrUnsupported):
		return "unsupported"
	}
	return ""
}

// Error is the contract's error for one of the engine's codes, and err itself for any other.
func Error(err error) error {
	var coded *library.CodeError
	if errors.As(err, &coded) {
		for _, known := range []error{ErrInvalid, ErrDenied, ErrUnsupported} {
			if coded.Name == Code(known) {
				return known
			}
		}
	}
	return err
}

// Call runs one operation of the engine that needs no object.
func Call(op string, in, out any) error {
	lib, err := pledge.Default()
	if err != nil {
		return fmt.Errorf("the engine: %w", err)
	}
	return Error(lib.Objects().Library().Call(op, in, out))
}

// ValidateRequest checks an admission request's shape and bounds.
func ValidateRequest(r sandboxadmission.Request) error {
	return Call("sandbox.admission.request.validate", r, nil)
}

// Admit decides whether a prepared runner's report, one JSON value as the runner wrote it, meets what
// a consumer accepts: it is well formed (ErrInvalid), its boundary is accepted, it is sandboxed and its
// grant stays within the policy (ErrDenied). Only a nil error permits execution.
func Admit(report []byte, accept []sandboxadmission.Boundary, policy sandboxadmission.Policy) (sandboxadmission.Report, error) {
	var decoded sandboxadmission.Report
	if !json.Valid(report) {
		return decoded, fmt.Errorf("%w: malformed admission report", ErrInvalid)
	}
	// The engine reads the runner's own text, so a field said twice or misspelled is refused there.
	if err := Call("sandbox.report.validate", json.RawMessage(report), nil); err != nil {
		return decoded, fmt.Errorf("%w: malformed admission report", err)
	}
	in := map[string]any{"report": json.RawMessage(report), "accept": accept, "policy": policy}
	if err := Call("sandbox.admit", in, nil); err != nil {
		return decoded, refusal(err, json.RawMessage(report), accept, policy)
	}
	if err := json.Unmarshal(report, &decoded); err != nil {
		return decoded, fmt.Errorf("%w: malformed admission report", ErrInvalid)
	}
	return decoded, nil
}

// refusal says why the engine did not admit a report. The engine has decided; this only asks it which part
// was the reason.
func refusal(err error, report json.RawMessage, accept []sandboxadmission.Boundary, policy sandboxadmission.Policy) error {
	var said struct {
		Boundary string          `json:"boundary"`
		Grant    json.RawMessage `json:"grant"`
	}
	if !errors.Is(err, ErrDenied) || json.Unmarshal(report, &said) != nil {
		return err
	}
	if Call("sandbox.boundary.accept", map[string]any{"accepted": accept, "boundary": said.Boundary}, nil) != nil {
		return fmt.Errorf("%w: boundary not accepted: %s", err, said.Boundary)
	}
	var overlap struct {
		Refused []struct {
			Class string `json:"class"`
		} `json:"refused"`
	}
	if Call("sandbox.grant", map[string]any{"request": said.Grant, "policy": policy}, &overlap) == nil && len(overlap.Refused) > 0 {
		return fmt.Errorf("%w: the grant exceeds the policy (%s)", err, overlap.Refused[0].Class)
	}
	return fmt.Errorf("%w: the report is not of a sandbox", err)
}
