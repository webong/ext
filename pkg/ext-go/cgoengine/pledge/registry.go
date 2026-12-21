package pledge

import native "github.com/webong/ext/pkg/ext-go/cengine/pledge"

// ErrRegistryExists is returned by a GuestRegistry for a contract that is already
// registered, or a reverse operation that is already routed. It is cengine/pledge's.
var ErrRegistryExists = native.ErrRegistryExists

// A GuestRegistry composes plugins through their host: a reverse call one session's
// plugin makes is served by a forward call to another session, along an edge
// declared with Route. It is the C engine's registry (cengine/pledge.Registry), which
// answers lib/pledge/testdata/v1/registry-cases.json.
//
// A session is a source when it is opened with the registry's OpenProcess, and
// a target once Register names the contract it serves. A target is unregistered
// when its session ends. A GuestRegistry is safe for concurrent use.
