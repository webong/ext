// Package trust holds the state of a package's scoped trust record, as the
// engine reports it (cengine/pledge's library service trust_state). The trust
// file itself belongs to the engine: hosts read and write it through the
// engine's trust_state, trust_record and trust_revoke services.
package trust

// State is a package's trust state within a scope.
type State uint8

const (
	// Untrusted: no record for this scope and package.
	Untrusted State = iota
	// Trusted: the recorded digest is the package's current digest.
	Trusted
	// Changed: a record exists, but for another digest; the package must be reviewed again.
	Changed
)

// String returns the engine's name for the state.
func (s State) String() string {
	switch s {
	case Untrusted:
		return "untrusted"
	case Trusted:
		return "trusted"
	case Changed:
		return "changed"
	}
	return "unknown"
}
