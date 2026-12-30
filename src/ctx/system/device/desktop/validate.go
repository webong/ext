package desktop

import (
	"errors"
	"fmt"
)

// ErrInvalid reports a request or response that breaks the rules of
// tests/fixtures/system/surface/v1/desktop.json.
var ErrInvalid = errors.New("invalid desktop value")

// Code is the stable error code of err for another language to match: invalid. It is empty for an
// error this package does not define.
func Code(err error) string {
	if errors.Is(err, ErrInvalid) {
		return CodeInvalid
	}
	return ""
}

func invalid(format string, args ...any) error {
	return fmt.Errorf("%w: "+format, append([]any{ErrInvalid}, args...)...)
}
