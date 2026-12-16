package app

import (
	"github.com/webong/ext/pkg/ext-go/cgoengine/pledge"
	hosttrust "github.com/webong/ext/pkg/ext-go/engine/plugin/host/trust"
)

// packageTrust is a package trust file, read and written by the engine (lib/pledge's
// trust_state, trust_record and trust_revoke), as ext package trust writes it.
type packageTrust struct{ Path string }

func (t packageTrust) StateOf(scope, id, digest string) (hosttrust.State, error) {
	return pledge.TrustStateOf(t.Path, scope, id, digest)
}

func (t packageTrust) Record(scope, id, digest string) error {
	return pledge.TrustRecord(t.Path, scope, id, digest)
}

func (t packageTrust) Revoke(scope, id string) error { return pledge.TrustRevoke(t.Path, scope, id) }
