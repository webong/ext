package nativeplugin

import (
	"context"
	"errors"
	"os"
	"path/filepath"

	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/plugin/peer"
	packagekit "github.com/webong/ext/pkg/ext-go/engine/plugin/package"
)

// LedgerPath selects the ledger used by Ext and its product hosts.
func LedgerPath(home string) string {
	if path := os.Getenv("EXT_LEDGER_PATH"); path != "" {
		return path
	}
	return filepath.Join(home, "ledger")
}

type Peer struct{ peer.Advertisement }

func (p Peer) Manifest() packagekit.Manifest {
	return packagekit.Manifest{APIVersion: packagekit.Version, Descriptor: p.Descriptor}
}

func peerDirectory(path string) (*peer.Directory, error) {
	lib, err := ledgerLibrary()
	if err != nil {
		return nil, err
	}
	return peer.NewDirectory(lib, path)
}

// LivePeers lists current advertisements. The native execution graph
// independently verifies the exact provider during its handshake.
func LivePeers(ctx context.Context, path string) ([]Peer, error) {
	if !peer.Supported() {
		return nil, nil
	}
	directory, err := peerDirectory(path)
	if err != nil {
		return nil, err
	}
	ads, err := directory.Advertisements(ctx)
	if err != nil {
		if errors.Is(err, library.ErrNotDescribed) && os.Getenv("EXT_LEDGER_PATH") == "" {
			// Existing bundled ledgers can still host local resource calls.
			return nil, nil
		}
		return nil, err
	}
	var peers []Peer
	for _, ad := range ads {
		peers = append(peers, Peer{ad})
	}
	return peers, nil
}
