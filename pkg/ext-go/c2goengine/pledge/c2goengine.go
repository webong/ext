// Package pledge is lib/pledge translated to Go by ccgo (modernc.org/ccgo), linked into the program
// with no C compiler and no cgo. On 64-bit Linux and macOS it is the c2go driver of the engine's
// library interface: importing it registers the driver, and cengine/pledge, the one Go API of the
// engine, runs on it (Bind names it explicitly). On every platform with a translation, Windows
// included, EngineCall runs the engine's pure services.
//
// The translation exists for the platforms listed in README.md. On any other, Available is false,
// EngineCall reports plugin.ErrUnsupported and Bind reports the driver unavailable.
package pledge

import (
	"encoding/json"

	"github.com/webong/ext/pkg/ext-go/c2goengine/pledge/internal/ccgo"
)

// Available reports whether this build holds the translation.
const Available = ccgo.Available

// EngineCall runs one of the engine's pure services on bounded JSON, as cgoengine.EngineCall does.
// No plugin is executed and no policy is inferred. See lib/pledge/services.md for the services.
func EngineCall(operation string, input json.RawMessage) (json.RawMessage, error) {
	out, err := ccgo.Call(operation, input)
	if err != nil {
		return nil, err
	}
	return out, nil
}
