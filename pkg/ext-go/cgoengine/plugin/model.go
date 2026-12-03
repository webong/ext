// Package plugin is the Go entry point to the ext plugin engine. Hosts use
// canonical C sessions: linked C with ext_cengine and cgo, or the shared library
// through purego otherwise. No-cgo hosts require that library at runtime.
// Guest authoring remains language-native in the default build.
//
// The data model (descriptors, requests, responses, errors, backends) is
// defined in pkg/ext-go/engine and re-exported here so a program imports this package alone.
// Engine-only APIs (Host, Streams, Instances, NewProcess and the like) need the
// C engine build.
package plugin

import plugin "github.com/webong/ext/pkg/ext-go/engine/plugin"

// Data model, re-exported from pkg/ext-go/engine.
type (
	AdapterInvocation = plugin.AdapterInvocation
	Backend           = plugin.Backend
	BackendProfile    = plugin.BackendProfile
	Contract          = plugin.Contract
	ContractRef       = plugin.ContractRef
	Descriptor        = plugin.Descriptor
	Endpoint          = plugin.Endpoint
	Event             = plugin.Event
	GuestOptions      = plugin.GuestOptions
	Handler           = plugin.Handler
	Identity          = plugin.Identity
	Observer          = plugin.Observer
	Operation         = plugin.Operation
	Options           = plugin.Options
	RemoteError       = plugin.RemoteError
	ReverseCaller     = plugin.ReverseCaller
	ReverseOptions    = plugin.ReverseOptions
	Request           = plugin.Request
	Requirement       = plugin.Requirement
	Response          = plugin.Response
	State             = plugin.State
)

const (
	APIVersion                = plugin.APIVersion
	AdapterAPIVersion         = plugin.AdapterAPIVersion
	AdapterContractName       = plugin.AdapterContractName
	BoundaryInProcess         = plugin.BoundaryInProcess
	BoundaryProcess           = plugin.BoundaryProcess
	BoundaryConfined          = plugin.BoundaryConfined
	BoundaryRuntime           = plugin.BoundaryRuntime
	BoundaryContainer         = plugin.BoundaryContainer
	BoundaryKernel            = plugin.BoundaryKernel
	DefaultTimeout            = plugin.DefaultTimeout
	MaxFrameBytes             = plugin.MaxFrameBytes
	MaxRetryAfterMilliseconds = plugin.MaxRetryAfterMilliseconds
	StateClosed               = plugin.StateClosed
	StateDraining             = plugin.StateDraining
	StateFailed               = plugin.StateFailed
	StateReady                = plugin.StateReady
)

// Error classes. They are the same values as the contract package's, so errors.Is works
// across both packages.
var (
	ErrAmbiguous   = plugin.ErrAmbiguous
	ErrClosed      = plugin.ErrClosed
	ErrDenied      = plugin.ErrDenied
	ErrDraining    = plugin.ErrDraining
	ErrInvalid     = plugin.ErrInvalid
	ErrMismatch    = plugin.ErrMismatch
	ErrNotFound    = plugin.ErrNotFound
	ErrUnsupported = plugin.ErrUnsupported
)

// Contract helpers, re-exported from pkg/ext-go/engine.
var (
	AdapterDescriptor      = plugin.AdapterDescriptor
	ValidBoundary          = plugin.ValidBoundary
	CheckRequirements      = plugin.CheckRequirements
	Decode                 = plugin.Decode
	MatchHandshake         = plugin.MatchHandshake
	Method                 = plugin.Method
	NegotiateProtocol      = plugin.NegotiateProtocol
	ParseAdapterInvocation = plugin.ParseAdapterInvocation
	PortablePath           = plugin.PortablePath
	ReverseFrom            = plugin.ReverseFrom
	Select                 = plugin.Select
	SessionReverseFrom     = plugin.SessionReverseFrom
	WithReverse            = plugin.WithReverse
	WithSessionReverse     = plugin.WithSessionReverse
	TreeDigest             = plugin.TreeDigest
	ValidateRequest        = plugin.ValidateRequest
)

// ProcessOptions launches a reviewed executable directly, without a shell.
// Environment is explicit and never inherits the embedding process environment.
type ProcessOptions struct {
	Executable             string
	Arguments, Environment []string
}

// LaunchOptions starts a reviewed executable the way an installed package is
// run: like ProcessOptions, but with a working directory, bounded capture of
// the child's stderr and a scrubbed base environment of PATH. The environment
// entries are added to it (an entry named PATH replaces it). Executable must
// be the absolute path of a regular file.
type LaunchOptions struct {
	ProcessOptions
	// Directory is the child's working directory; empty inherits the host's.
	// It must be absolute. The C engine needs a platform with a spawn working
	// directory (macOS, glibc 2.29 or later, Windows).
	Directory string
	// StderrBytes bounds the retained stderr; zero retains 4096 bytes.
	StderrBytes int
}
