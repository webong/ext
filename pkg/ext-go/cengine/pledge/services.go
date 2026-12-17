package pledge

import (
	"encoding/json"
	"strings"

	engine "github.com/webong/ext/pkg/ext-go/engine/plugin"
)

// EngineCall runs one of the engine's pure services (descriptor.validate, schema.check,
// endpoint.check, ...) on bounded JSON, as cgoengine.EngineCall does. No plugin is executed and no
// policy is inferred. See lib/pledge/services.md for the services.
func (lib *Library) EngineCall(operation string, input json.RawMessage) (json.RawMessage, error) {
	if len(input) == 0 || strings.IndexByte(operation, 0) >= 0 {
		return nil, engine.ErrInvalid
	}
	var out json.RawMessage
	if err := lib.api.Library().Call(operation, input, &out); err != nil {
		return nil, engineError(err)
	}
	return out, nil
}
