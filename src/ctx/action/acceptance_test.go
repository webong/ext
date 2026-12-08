package action

import (
	"context"
	"os"
	"testing"

	"github.com/webong/ext/pkg/ext-go/engine/plugin/host/adapter"
	"github.com/webong/ext/src/ctx/inventory"
	contract "github.com/webong/ext/src/ctx/system/service/action"
)

// The caller installs a real adapter and supplies its own disposable native intent.
// No native manager commands or adapter checkout imports belong in this test.
func TestInstalledActionAcceptance(t *testing.T) {
	path := os.Getenv("EXT_ACTION_REQUEST")
	if path == "" {
		t.Skip("requires EXT_ACTION_REQUEST and a trusted installed adapter")
	}
	h, _, _ := fixture(t)
	store := adapter.NewStore(adapter.Home())
	h.Open = func(ctx context.Context, name string) (Session, error) {
		return OpenInstalled(ctx, store, name, t.TempDir())
	}
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	var request contract.Prepare
	if err = contract.Decode(data, &request); err != nil {
		t.Fatal(err)
	}
	name := os.Getenv("EXT_ACTION_INSTALLER")
	if name == "" {
		t.Fatal("EXT_ACTION_INSTALLER required")
	}
	ctx := context.Background()
	p, err := h.Plan(ctx, name, request)
	if err != nil {
		t.Fatal(err)
	}
	if err = h.Execute(ctx, p.Proposal.Run, false); err == nil {
		t.Fatal("unapproved dispatch")
	}
	if err = h.Approve(ctx, p.Proposal.Run, p.Digest); err != nil {
		t.Fatal(err)
	}
	if err = h.Execute(ctx, p.Proposal.Run, false); err != nil {
		t.Fatal(err)
	}
	if err = h.Execute(ctx, p.Proposal.Run, true); err != nil {
		t.Fatal(err)
	}
	view, err := inventory.Read(ctx, h.Store, name)
	if err != nil {
		t.Fatal(err)
	}
	for _, scope := range view.Scopes {
		for _, row := range scope.Installations {
			if row.Package == request.Intent.Package && row.Version == request.Intent.Version && scope.ID == request.Intent.Scope {
				return
			}
		}
	}
	t.Fatal("verified installation missing from inventory")
}
