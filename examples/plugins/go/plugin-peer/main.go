// plugin-peer publishes one reviewed operation from an independent Go Ext host.
package main

import (
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"
	"os/signal"
	"syscall"

	"github.com/webong/ext/pkg/ext-go/cengine/ledger"
	"github.com/webong/ext/pkg/ext-go/cengine/library"
	"github.com/webong/ext/pkg/ext-go/cengine/plugin/peer"
	"github.com/webong/ext/pkg/ext-go/cgoengine/plugin"
)

func main() {
	flags := flag.NewFlagSet(os.Args[0], flag.ExitOnError)
	ledgerLibrary := flags.String("ledger-library", os.Getenv("EXT_LEDGER_LIBRARY"), "path to the shared Ext ledger library")
	path := flags.String("ledger", "", "path to the shared file ledger")
	flags.Parse(os.Args[1:])
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	if err := serve(ctx, *ledgerLibrary, *path); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func serve(ctx context.Context, libraryPath, ledgerPath string) error {
	if libraryPath == "" || ledgerPath == "" {
		return errors.New("--ledger-library and --ledger are required")
	}
	native, err := library.Open(libraryPath)
	if err != nil {
		return err
	}
	lib, err := ledger.Bind(native)
	if err != nil {
		return err
	}
	directory, err := peer.NewDirectory(lib, ledgerPath)
	if err != nil {
		return err
	}
	contract := plugin.ContractRef{Name: "example.embedded", Version: "v1"}
	descriptor := plugin.Descriptor{
		APIVersion: plugin.APIVersion,
		Identity:   plugin.Identity{ID: "example/embedded-go", Revision: "fixture-1"},
		Contracts: []plugin.Contract{{
			ContractRef: contract,
			Operations:  []plugin.Operation{{Name: "status"}},
		}},
	}
	guest, err := plugin.NewGuest(descriptor, plugin.GuestOptions{
		Handler: func(context.Context, plugin.Request) (json.RawMessage, error) {
			return json.RawMessage(`{"owner":"go"}`), nil
		},
	})
	if err != nil {
		return err
	}
	defer guest.Destroy()
	publication, err := directory.Publish(ctx, descriptor, peer.PublishOptions{
		Namespace: "example.go",
		Authorize: func(_ context.Context, request plugin.Request) error {
			// Sharing this non-sensitive status is the Go owner's policy.
			if request.Contract != contract || request.Operation != "status" {
				return plugin.ErrDenied
			}
			return nil
		},
		Invoke: guest.Invoke,
	})
	if err != nil {
		return err
	}
	defer publication.Close()
	fmt.Println("ready")
	select {
	case <-ctx.Done():
		return publication.Close()
	case <-publication.Done():
		return publication.Wait()
	}
}
