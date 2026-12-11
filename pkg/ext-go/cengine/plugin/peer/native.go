package peer

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	native "github.com/webong/ext/pkg/ext-go/cengine/plugin"
	"github.com/webong/ext/pkg/ext-go/engine/plugin"
	"time"
)

const callLimit = 5 * time.Second
const callMargin = 2 * time.Second
const sessionHeader = "Ext-Peer-Session"

type nativeStatus struct {
	State         string          `json:"state"`
	Code          string          `json:"code"`
	Advertisement Advertisement   `json:"advertisement"`
	Result        json.RawMessage `json:"result"`
}

func statusError(code string) error {
	switch code {
	case "", "ok":
		return nil
	case "invalid":
		return plugin.ErrInvalid
	case "denied":
		return plugin.ErrDenied
	case "mismatch":
		return plugin.ErrMismatch
	case "unsupported":
		return plugin.ErrUnsupported
	case "closed":
		return plugin.ErrClosed
	case "not_found":
		return plugin.ErrNotFound
	case "ambiguous":
		return plugin.ErrAmbiguous
	case "timeout":
		return context.DeadlineExceeded
	case "canceled":
		return context.Canceled
	default:
		return fmt.Errorf("native peer: %s", code)
	}
}
func nativeError(err error) error {
	var e *library.CodeError
	if errors.As(err, &e) {
		return statusError(e.Name)
	}
	return err
}

// directoryHandler forwards opaque operations to the selected canonical ledger.
// Registration format, pinning, filtering and lease timing belong to C.
func (d *Directory) directoryHandler(data json.RawMessage) (any, error) {
	var input struct {
		Operation string          `json:"operation"`
		Input     json.RawMessage `json:"input"`
	}
	if err := json.Unmarshal(data, &input); err != nil {
		return nil, err
	}
	switch input.Operation {
	case "peer_publish", "peer_list", "peer_withdraw":
	default:
		return nil, plugin.ErrUnsupported
	}
	store, err := d.ledger.Objects().Open("store", map[string]any{"backend": "file", "path": d.path}, nil)
	if err != nil {
		return nil, err
	}
	defer store.Close()
	var result json.RawMessage
	err = store.Call(input.Operation, input.Input, &result)
	return result, err
}
func (d *Directory) object(config map[string]any, handlers library.Handlers) (*library.Object, error) {
	engine := d.engine
	if engine == nil {
		var err error
		engine, err = native.Default()
		if err != nil {
			return nil, err
		}
	}
	if handlers == nil {
		handlers = library.Handlers{}
	}
	handlers["peer_directory"] = d.directoryHandler
	obj, err := engine.Objects().Open("peer", config, handlers)
	return obj, nativeError(err)
}
func await(ctx context.Context, obj *library.Object, ready bool) (nativeStatus, error) {
	ticker := time.NewTicker(5 * time.Millisecond)
	defer ticker.Stop()
	for {
		var status nativeStatus
		if err := obj.Call("status", nil, &status); err != nil {
			return status, nativeError(err)
		}
		switch status.State {
		case "ready":
			if ready {
				return status, nil
			}
		case "done", "closed", "failed":
			return status, statusError(status.Code)
		}
		select {
		case <-ctx.Done():
			return status, ctx.Err()
		case <-ticker.C:
		}
	}
}
func (d *Directory) exchange(ctx context.Context, config map[string]any, input map[string]any, out any) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	obj, err := d.object(config, nil)
	if err != nil {
		return err
	}
	defer obj.Close()
	timeout := callLimit + callMargin
	if deadline, ok := ctx.Deadline(); ok && time.Until(deadline) < timeout {
		timeout = time.Until(deadline)
	}
	if timeout <= 0 {
		return context.DeadlineExceeded
	}
	input["timeout_ms"] = max(int64(1), timeout.Milliseconds())
	if err := obj.Call("start", input, nil); err != nil {
		return nativeError(err)
	}
	status, err := await(ctx, obj, false)
	if err != nil {
		_ = obj.Call("stop", nil, nil)
		return err
	}
	if out != nil {
		return json.Unmarshal(status.Result, out)
	}
	return nil
}
