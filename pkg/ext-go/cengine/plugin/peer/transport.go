package peer

import (
	"context"
	"encoding/json"
	"github.com/webong/ext/pkg/ext-go/engine/plugin"
)

type socketBackend struct {
	directory *Directory
	ad        Advertisement
	life      context.Context
	detach    context.CancelFunc
}

func (d *Directory) backend(ad Advertisement) *socketBackend {
	ad.Descriptor = ad.Descriptor.Clone()
	life, detach := context.WithCancel(context.Background())
	return &socketBackend{directory: d, ad: ad, life: life, detach: detach}
}

// Backend makes a selected ledger advertisement usable by a native execution
// graph's backend callbacks. The backend pins the active registration. The
// graph reviews the binding, compares the handshake and authorizes requests.
// Applications opening a standalone session use Connect.
func (d *Directory) Backend(ad Advertisement) (plugin.Backend, error) {
	if !ad.valid() || ad.digest == "" {
		return nil, plugin.ErrInvalid
	}
	return d.backend(ad), nil
}

func (b *socketBackend) Close() error {
	b.detach()
	return nil
}

func (b *socketBackend) Handshake(ctx context.Context) (out plugin.Descriptor, err error) {
	err = b.exchange(ctx, "/descriptor", nil, &out)
	return
}

func (b *socketBackend) Invoke(ctx context.Context, request plugin.Request) (out plugin.Response, err error) {
	if err := plugin.ValidateRequest(b.ad.Descriptor, request); err != nil {
		return out, err
	}
	ctx, cancel := context.WithDeadline(ctx, request.Deadline)
	defer cancel()
	body, err := json.Marshal(request)
	if err != nil {
		return out, err
	}
	if err := b.exchange(ctx, "/call", body, &out); err != nil {
		return out, err
	}
	return out, out.Validate(request.ID)
}

func (b *socketBackend) exchange(ctx context.Context, path string, body []byte, out any) error {
	if b.life.Err() != nil {
		return plugin.ErrClosed
	}
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	stop := context.AfterFunc(b.life, cancel)
	defer stop()
	operation := "descriptor"
	if path == "/call" {
		operation = "call"
	}
	input := map[string]any{"operation": operation}
	if len(body) > 0 {
		input["request"] = json.RawMessage(body)
	}
	return b.directory.exchange(ctx, map[string]any{"mode": "client", "advertisement": b.ad, "binding_digest": b.ad.digest}, input, out)
}
