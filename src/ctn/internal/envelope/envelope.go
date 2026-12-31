// Package envelope carries the calls of the ext.intelligence.* contracts in
// ext.io/v1 envelopes (docs/adr-contract-normalization.md): a request names the
// contract and a verb, a response its outcome, and the operation's own value is
// their data.
//
// An operation keeps its name in the call, which is what the engine routes and
// authorizes. A failed call has no envelope: it fails with an error code of the
// contract.
package envelope

import (
	"context"
	"crypto/rand"
	"errors"
	"fmt"

	plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin/guest/author"
)

// Version is the apiVersion of an envelope.
const Version = "ext.io/v1"

const outcomeOK = "ok"

// ErrInvalid reports an envelope that is not one of the operation's.
var ErrInvalid = errors.New("invalid ext.io/v1 envelope")

// Request is an operation's request as it travels.
type Request[Data any] struct {
	APIVersion string `json:"apiVersion"`
	Kind       string `json:"kind"`
	Verb       string `json:"verb"`
	Capability string `json:"capability"`
	Claim      string `json:"claim,omitempty"`
	Data       *Data  `json:"data"`
}

// Response is an operation's result as it travels.
type Response[Data any] struct {
	APIVersion string `json:"apiVersion"`
	Kind       string `json:"kind"`
	Verb       string `json:"verb"`
	Outcome    string `json:"outcome"`
	Data       *Data  `json:"data"`
}

// Verb is the verb of an operation: observe when it only reads, else execute.
func Verb(operation plugin.Operation) string {
	if operation.Surface == "observation" {
		return "observe"
	}
	return "execute"
}

func capability(contract plugin.ContractRef) string { return contract.Name + "/" + contract.Version }

// Check reports whether the envelope is a request of the operation.
func (r Request[Data]) Check(contract plugin.ContractRef, operation plugin.Operation) error {
	switch verb := Verb(operation); {
	case r.APIVersion != Version || r.Kind != "request" || r.Data == nil:
		return fmt.Errorf("%w: not a request with data", ErrInvalid)
	case r.Capability != capability(contract):
		return fmt.Errorf("%w: capability %q is not %s", ErrInvalid, r.Capability, capability(contract))
	case r.Verb != verb:
		return fmt.Errorf("%w: %s is %s, not %q", ErrInvalid, operation.Name, verb, r.Verb)
	case (verb == "execute") != validClaim(r.Claim):
		return fmt.Errorf("%w: execute needs a claim and observe has none", ErrInvalid)
	}
	return nil
}

// Check reports whether the envelope is a result of the operation.
func (r Response[Data]) Check(operation plugin.Operation) error {
	if r.APIVersion != Version || r.Kind != "response" || r.Verb != Verb(operation) || r.Outcome != outcomeOK || r.Data == nil {
		return fmt.Errorf("%w: not a result of %s", ErrInvalid, operation.Name)
	}
	return nil
}

// validClaim is the engine's rule: 1 to 1024 bytes without control characters.
func validClaim(claim string) bool {
	for i := range len(claim) {
		if claim[i] < 0x20 || claim[i] == 0x7f {
			return false
		}
	}
	return claim != "" && len(claim) <= 1024
}

// NewClaim is a claim for one piece of work: a call, or a session with every
// call made in it.
func NewClaim() string { return rand.Text() }

func wire[I, O any](method author.Method[I, O]) author.Method[Request[I], Response[O]] {
	return author.Method[Request[I], Response[O]]{
		Contract: method.Contract, Operation: method.Operation,
		ValidateInput: func(r Request[I]) error {
			if err := r.Check(method.Contract, method.Operation); err != nil || method.ValidateInput == nil {
				return err
			}
			return method.ValidateInput(*r.Data)
		},
		ValidateOutput: func(r Response[O]) error {
			if err := r.Check(method.Operation); err != nil || method.ValidateOutput == nil {
				return err
			}
			return method.ValidateOutput(*r.Data)
		},
	}
}

// Register serves an operation on a guest.
func Register[I, O any](registry *author.Registry, method author.Method[I, O], handle func(context.Context, I) (O, error)) error {
	return author.Register(registry, wire(method), func(ctx context.Context, _ plugin.Request, request Request[I]) (Response[O], error) {
		output, err := handle(ctx, *request.Data)
		return Response[O]{APIVersion: Version, Kind: "response", Verb: Verb(method.Operation), Outcome: outcomeOK, Data: &output}, err
	})
}

// Call runs an operation of a guest. A request that only observes leaves the claim out.
func Call[I, O any](ctx context.Context, caller author.Caller, claim string, method author.Method[I, O], input I) (O, error) {
	request := Request[I]{APIVersion: Version, Kind: "request", Verb: Verb(method.Operation), Capability: capability(method.Contract), Claim: claim, Data: &input}
	if request.Verb == "observe" {
		request.Claim = ""
	}
	response, err := author.Call(ctx, caller, wire(method), request)
	if err != nil {
		var none O
		return none, err
	}
	return *response.Data, nil
}
